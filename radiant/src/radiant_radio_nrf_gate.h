/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_radio_nrf_gate.h - who owns the RADIO right now.
 *
 * Provenance: clean-room. Written from nrfxlib's mpsl_timeslot.h and from the
 * existing structure of radiant_radio_nrf.c. Nothing here derives from sdk-ant.
 *
 * WHAT THIS IS. radiant_radio_nrf.c turns a struct radiant_rx_req into RADIO
 * registers, a TIMER compare and two (D)PPI connections. When a second
 * protocol stack is on the chip, exactly one thing changes: the radio is no
 * longer ours whenever we want it. That is this file - a seam INSIDE the
 * backend rather than a second backend beside it, so the direct path compiles
 * to the same machine code as before (see radiant_radio_nrf_gate_direct.c)
 * and an A/B run isn't the only evidence it's safe.
 *
 * THE ORDER OF EVENTS, WHICH IS THE WHOLE CONTRACT. An arm call has two
 * halves separated by this interface:
 *
 *   1. VALIDATE AND STAGE. Everything that is a pure function of the request
 *      (every EINVAL/ENOTSUP an arm call must answer synchronously) happens
 *      before the gate is consulted, touching no peripheral.
 *   2. gate_acquire(). Asks for the air.
 *      - GATE_GRANTED: programme now. Always true on the direct backend.
 *      - GATE_PENDING: a reservation was placed. Programme nothing yet;
 *        radiant_nrf_gate_on_grant() fires when the air arrives, or
 *        radiant_nrf_gate_on_denied() if it does not.
 *      - GATE_DENIED: the arm call fails RADIANT_RADIO_EDENIED immediately.
 *   3. PROGRAMME. RADIO configuration, TIMER compares and (D)PPI enables -
 *      all in one step, none of it before the gate says yes.
 *
 * WHY EVEN THE RADIO CONFIGURATION WAITS. MODE, FREQUENCY, PCNF0/1, BASE0/1,
 * PREFIX0/1 and PACKETPTR are the same registers the other stack's live
 * operation is using; writing them outside a grant corrupts their frame, not
 * ours. And the compare specifically can't be programmed early either: the
 * GPPI connection fires TASKS_RXEN regardless of ownership, so an armed
 * compare on a request that then gets BLOCKED enables the receiver inside
 * another stack's event - no error anywhere, just a lost packet in a
 * protocol nobody is watching.
 *
 * WHAT IS DELIBERATELY ABSENT. No MPSL type or symbol appears above the
 * backend or in this file, which keeps the TI CC26xx path open (its
 * equivalent is RF-driver command scheduling, not a timeslot API - this
 * interface just asks "may I have the air between these two instants").
 * No queue either: at most one operation exists at a time, and MPSL answers
 * -NRF_EAGAIN to a second request while a session is not IDLE - the mapping
 * is 1:1.
 */

#ifndef RADIANT_RADIO_NRF_GATE_H_
#define RADIANT_RADIO_NRF_GATE_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_radio_hal.h>

#ifdef __cplusplus
extern "C" {
#endif

enum gate_rc {
	/* The air is ours from now until at least t_to. Programme immediately.
	 * The direct gate returns this and nothing else (the low-power gate,
	 * radiant_radio_nrf_lp.c, also answers GATE_PENDING while it sleeps). */
	GATE_GRANTED = 0,
	/*
	 * A reservation has been placed and its outcome is not yet known. The
	 * arm call still returns success, and exactly one of
	 * radiant_nrf_gate_on_grant() / radiant_nrf_gate_on_denied() follows.
	 *
	 * That's deliberate: min_arm_lead_us is a GUARANTEE (arming inside it
	 * fails ETIME rather than running late) while grant latency has an
	 * unbounded tail, and radiant_burst.c requires min_arm_lead_us to stay
	 * below 1310us to allow acknowledged data. So arbitration uncertainty
	 * reaches the core as DENIAL, never as lead.
	 */
	GATE_PENDING,
	/*
	 * No air, and none coming, for an otherwise-reachable instant. The arm
	 * call fails RADIANT_RADIO_EDENIED synchronously rather than only as an
	 * event, because radiant_transfer.c arms the acknowledged-data reply
	 * from INSIDE the receive callback, 1.56ms before the frame must be on
	 * the air - too late to place a request and hear back, and no retry
	 * exists.
	 */
	GATE_DENIED,
};

enum gate_op {
	GATE_OP_RX = 0,
	GATE_OP_TX,
	GATE_OP_ED,
};

/*
 * Ask for the air between t_from and t_to, inclusive of everything the
 * backend has to do at either edge.
 *
 * t_from is already the instant the hardware must be programmed by (caller
 * has subtracted ramp-up and address airtime), so a gate adds only its own
 * margins, at both ends:
 *
 *   HEAD. Under a timeslot the compare and (D)PPI can't be touched until the
 *   grant starts, so the grant must start before t_from by
 *   ARM_SETUP_US + RAMP_UP_US + AIR_LEAD_WORST_US.
 *
 *   TAIL. The dangerous half - overstaying ASSERTS rather than losing a
 *   window - and can't be a fixed number: MPSL schedules on LFCLK/GRTC while
 *   this backend's close runs on an HFCLK-derived 1MHz TIMER, so the tail
 *   must cover RADIO_DISABLE_MAX_US plus clock error accumulated over the
 *   whole grant. Get this wrong and the field failure is a dongle asserting
 *   once an hour under a busy Thread network.
 *
 * follow_on_us is struct radiant_rx_req::follow_on_us verbatim - air the
 * core may still need for one follow-on operation after this one ends. A
 * gate that reserves it MUST release it as soon as it knows the follow-on
 * isn't coming (see gate_release) - the difference between costing the other
 * stack's SCHEDULER and costing its AIR. A reservation is made only when a
 * request is placed. An arm served from a grant already held (an in-grant
 * follow-on) needs only its own air, t_from..t_to plus the tail, inside that
 * grant; its follow_on_us is clipped at the grant's end, because a fixed grant
 * never grows. A further follow-on into the clipped air is refused. With
 * CONFIG_RADIANT_GATE_MPSL_EXTEND the MPSL gate instead asks to grow the grant
 * by the clipped part at once; if MPSL refuses, the clip stands.
 *
 * prio is RADIANT_GATE_PRIO_*. It ranks our own requests against each other
 * and nothing else - do not add levels believing they outrank another stack.
 */
#define RADIANT_GATE_PRIO_NORMAL 0u  /* scans, energy detect - the elastic work */
#define RADIANT_GATE_PRIO_HIGH   1u  /* tracked slots and transmits */

enum gate_rc gate_acquire(enum gate_op op, radiant_time_t t_from,
			  radiant_time_t t_to, uint16_t follow_on_us,
			  uint8_t prio);

/*
 * This operation is over; give back anything still held.
 *
 * Called from the terminal path of every operation, including an aborted
 * one, and REQUIRED to be called promptly, not merely eventually - on an
 * empty tracked window the follow_on reserve is ~2ms of the other stack's
 * schedule that we've just stopped needing, four times a second per sensor.
 *
 * Idempotent and safe to call when nothing is held (the abort path does so
 * without knowing).
 */
void gate_release(void);

/*
 * True while a grant is held that the core may still arm into: the air
 * follow_on_us reserved has not been given back. What lets the backend hand a
 * held grant from an operation that just ended to the follow-on its completion
 * arms (radiant_radio_nrf.c, "THE GRANT HANDOFF"), instead of releasing it
 * first and then asking 1.56 ms ahead for air no arbiter can place that late.
 *
 * Always false on the direct gate: nothing is ever held, so nothing is handed.
 */
bool gate_held(void);

/*
 * radiant_radio_held_until() for this gate: where the held grant's usable air
 * ends (an in-grant arm must end its air by then), or 0 with none held.
 * Always 0 on the direct gate, where the backend owns the radio.
 */
radiant_time_t gate_held_until(void);

/*
 * Forget a reservation still waiting to be granted, without touching a grant
 * that is held. For aborting a staged operation while the release of the held
 * grant is owed (radiant_radio_nrf.c, THE GRANT HANDOFF): gate_release() only
 * forgets a pending request when nothing is held, so the deferred release
 * would leave it - and its backstop - in place, and every placement after it
 * refused until the orphan grant arrives. No-op on the direct gate.
 */
void gate_forget_pending(void);

/*
 * Try to grow the current grant by us microseconds. False if the arbiter
 * refused - an extension is granted only when nothing else is scheduled in
 * the extended region, which is the arbiter enforcing "the sweep is the
 * elastic consumer" (ADR 0013) rather than a constant guessing at it.
 *
 * A refusal leaves the grant live, so the caller closes its window cleanly
 * and reports RADIANT_RADIO_STATUS_ABORTED, which search accounting already
 * treats as "credit what was actually listened to". This is NOT a denial -
 * the two signals must stay distinct.
 *
 * Always false on the direct gate: the radio was never anyone else's, so no
 * window is ever cut short.
 */
bool gate_extend(uint32_t us);

/* Lifecycle, mirroring radiant_radio_init() / _disable(). */
int  gate_init(void);
void gate_shutdown(void);

/*
 * Longest single operation this gate can cover, in microseconds, or 0 for
 * unbounded. Reported as caps.max_window_us, so the scheduler bounds its
 * REQUEST by it instead of the gate silently shortening a grant.
 */
uint32_t gate_max_window_us(void);

/*
 * How far ahead of `now` a NEW reservation must be placed, in microseconds,
 * or 0 for "the hardware's own arm lead and nothing more". Reported as
 * caps.min_arm_lead_us so radiant_sched.c's arming pass leaves room for the
 * gate to ask and be answered. 0 on the direct gate (nobody to ask).
 *
 * Does NOT apply to an operation following one already in flight: the
 * acknowledged-data reply is armed inside the receive callback into air
 * follow_on_us already reserved, so it needs no reservation and is bound by
 * caps.min_arm_lead_in_grant_us instead. Conflating the two would refuse
 * acknowledged data on every arbitrated build - see radiant_burst.c.
 */
uint32_t gate_min_arm_lead_us(void);

#if defined(CONFIG_RADIANT_GATE_MPSL_D2)
/*
 * ADR 0018 candidate (d2): book the air for a committed operation that will be
 * armed later, in a timeslot session other than the one the operation now
 * armed is using. t_from/t_to/follow_on_us exactly as the later
 * gate_acquire() for that operation will pass them; that acquire is then
 * staged behind the booking (GATE_PENDING) if its air lies inside the booked
 * air, or refused (GATE_DENIED) if MPSL refused the booking.
 * docs/evidence/adr18-eval/d2.md.
 */
#define GATE_BOOK_OK       0
#define GATE_BOOK_EBUSY   (-1)  /* no free session */
#define GATE_BOOK_EDENIED (-2)  /* too near, no anchor yet, or too long */
#define GATE_BOOK_ENOTSUP (-3)  /* the second session is not open */
int  gate_book(radiant_time_t t_from, radiant_time_t t_to, uint16_t follow_on_us);
/* gate_book() with tail_us more air past the follow-on (ADR 0021 decision 5).
 * If MPSL refuses it, it is placed once more without the tail. */
int  gate_book_tail(radiant_time_t t_from, radiant_time_t t_to, uint16_t follow_on_us,
		    uint16_t tail_us);
/* True when two sessions are open and booking works (caps.booking). */
bool gate_booking(void);
/* The gate's current elastic lead (placement lead plus head margin), or 0
 * when booking is off, for caps.min_arm_lead_elastic_us. The backend adds its
 * own ARM_LEAD_US. Called from the gate whenever the value changes. */
void radiant_nrf_gate_set_elastic_lead(uint32_t us);
/* For caps.scan_tail_us (ADR 0021 decision 5); 0 for none. */
void radiant_nrf_gate_set_scan_tail(uint32_t us);
/* A booking's start is close and no operation has been armed into it. */
void radiant_nrf_gate_on_booking_due(void);
#endif
#if defined(CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD)
/* The gate's short transmit lead (placement lead plus head margin), or 0 while
 * it is withdrawn, for caps.min_arm_lead_tx_us (EC plan 3a). The backend adds
 * its own ARM_LEAD_US. Signal-safe: writes the caps struct only. */
void radiant_nrf_gate_set_tx_lead(uint32_t us);
#endif
#if defined(CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD_RX)
/* The same for caps.min_arm_lead_rx_us (ADR 0021 decision 16). */
void radiant_nrf_gate_set_rx_lead(uint32_t us);
#endif

/* ---------------------------------------------------------------------------
 * The other direction: what a gate calls back into radiant_radio_nrf.c.
 *
 * All three are safe to call from an interrupt or a cooperative thread.
 * radiant_nrf_gate_on_denied() is why radiant_radio_hal.h's callback-context
 * guarantee was amended: MPSL delivers BLOCKED/CANCELLED from
 * mpsl_low_priority_process(), so a DENIED terminal is the first HAL event
 * that can reach the core outside the radio interrupt.
 * ---------------------------------------------------------------------------
 */

/*
 * TRUE WHILE THIS THREAD OF CONTROL IS INSIDE A HIGH-PRIORITY MPSL SIGNAL.
 *
 * Which is to say: true while running in a ZERO-LATENCY interrupt, where no
 * kernel API may be called and no Zephyr lock excludes anything (bug 27, and
 * the (a) split that followed it - docs/evidence/p4-coexistence-bugs.md).
 *
 * The backend uses it to decide whether a completion may be handed to the core
 * inline or has to go on the trampoline's queue. It is deliberately not
 * `k_is_in_isr()`: the trampoline's own handler is an ISR too, and so is any
 * other ordinary interrupt, and both of those are contexts where calling the
 * core directly is correct. The only context that is not is this one.
 *
 * Reads as a plain bool because the flag is only ever written by the
 * high-priority half of the signal callback, which cannot preempt itself. The
 * low-priority signals (BLOCKED, SESSION_IDLE and the rest) run in MPSL's
 * cooperative thread and leave it alone.
 *
 * Always false on the direct backend, where there is no such context.
 *
 * DECLARED UNCONDITIONALLY, deliberately: every arm calls it, so any build
 * that saw this behind a config guard would see no declaration at all.
 */
bool gate_in_signal(void);

/*
 * THE GRANT GENERATION (arbitrated build only; declared unconditionally like
 * gate_in_signal(), defined by the MPSL gate alone).
 *
 * A counter the gate moves at every SIGNAL_START and at every end of a
 * timeslot's loan of the radio (each hand-back, every ACTION_END, and the
 * low-priority backstops). It is odd from SIGNAL_START until the first
 * hand-back of that timeslot, and even otherwise, and never takes the same odd
 * value twice (short of 2^31 timeslots).
 *
 * The backend reads it at an arm's claim and again at the start of the arm's
 * register span, under radiant_swi_zli_lock(): an arm that finds it changed,
 * or even, was preempted by the end of its grant (or by the next START) and
 * writes nothing (AN ARM PREEMPTED BY THE GRANT'S END, radiant_radio_nrf.c).
 * Written only from the zero-latency signal or under radiant_swi_zli_lock(),
 * so a reader under that lock sees a stable value. One load, zero-latency
 * safe.
 */
uint32_t gate_grant_gen(void);
#define GATE_GEN_LIVE(gen) (((gen) & 1u) != 0u)

/*
 * Whether a grant (or the gate's denial) is still owed for the staged
 * operation's request (the MPSL gate's g.pending). False once MPSL refused it
 * (BLOCKED, CANCELLED, SESSION_CLOSED), its deadline expired, or its START
 * arrived. The backend reads it under radiant_swi_zli_lock() to settle a
 * denial that landed while an arm was staging (arm_settle_staged(),
 * radiant_radio_nrf.c). Arbitrated build only, declared unconditionally.
 */
bool gate_request_pending(void);

/* The air arrived. Programme the staged operation and let the hardware run. */
void radiant_nrf_gate_on_grant(void);

/* The air did not arrive and will not. Deliver the staged operation's terminal
 * event with RADIANT_RADIO_STATUS_DENIED and free the slot. */
void radiant_nrf_gate_on_denied(void);

/*
 * Finish a grant whose programming failed, from THREAD context.
 *
 * radiant_nrf_gate_on_grant() runs inside the grant's own signal callback and
 * must return promptly, so on failure it only records the fact; the gate
 * calls this once the timeslot has been handed back. No-op when nothing
 * failed.
 */
void radiant_nrf_gate_finish_failed(void);

/*
 * THE RADIO INTERRUPT, DELIVERED BY THE ARBITER INSTEAD OF BY THE NVIC.
 *
 * radiant_radio_nrf.c connects its handler to RADIO_0_IRQn, but inside an
 * MPSL timeslot that vector is MPSL's: the RADIO interrupt arrives at the
 * timeslot signal callback as MPSL_TIMESLOT_SIGNAL_RADIO and the connected
 * handler is never entered. Without this call a receive window under the
 * MPSL gate arms correctly, runs its full length, and then never ends - END
 * and DISABLED both fire with nothing listening.
 *
 * No-op in the direct build, where the NVIC delivers straight to the
 * connected handler and this is never called.
 */
void radiant_nrf_gate_on_radio_irq(void);

/*
 * THE GRANT IS OVER. GIVE THE PERIPHERAL BACK AS IT WAS LENT.
 *
 * Called on every path that ends a timeslot, before ACTION_END is returned,
 * including paths with no terminal event, because the peripheral must be
 * handed back regardless. Clears RADIO->INTENSET: on a direct build the
 * interrupt mask is set once at enable and left forever since the RADIO is
 * always ours, but under arbitration those bits staying set while the OTHER
 * stack transmits raises interrupts nobody scheduled - fatal to the
 * SoftDevice Controller, which asserts within milliseconds of the first
 * advertising event.
 *
 * No-op in the direct build, where no grant ever ends.
 */
void radiant_nrf_gate_on_grant_end(void);

/*
 * Clear the NVIC pending state of the RADIO vector MPSL owns, if this timeslot's
 * radiant_nrf_gate_on_grant() took the radio; returns whether it was pending. The
 * gate calls it from the zero-latency signal context as the last radio act before
 * returning ACTION_END, and nowhere else: a RADIO event latched while the timeslot
 * was being ended would otherwise be taken by MPSL after the timeslot has closed,
 * which asserts (69:108). One register read and one write. Defined by the
 * arbitrated (MPSL) build only.
 */
bool radiant_nrf_gate_radio_irq_unpend(void);

/*
 * A timeslot has started (SIGNAL_START, before any path that may call
 * radiant_nrf_gate_on_grant()). Forgets whether an earlier timeslot took the
 * radio, so radiant_nrf_gate_radio_irq_unpend() answers for this one only, even
 * after a timeslot that ended without a high-priority ACTION_END. One store,
 * zero-latency safe. Defined by the arbitrated (MPSL) build only.
 */
void radiant_nrf_gate_on_slot_start(void);

#if defined(CONFIG_RADIANT_NRF_LOW_POWER)
/*
 * CONFIG_RADIANT_NRF_LOW_POWER on the arbitrated (MPSL) build, power plan pass
 * B6 (radiant_radio_nrf_lp.c, its LP_MPSL section). Between timeslots the
 * backend's radio TIMER is stopped and its timebase runs on the GRTC; every
 * timeslot is requested XTAL_GUARANTEED, so the HFXO is MPSL's to start.
 *
 * radiant_nrf_gate_lp_slot_start(): SIGNAL_START, before anything reads the
 * clock or touches the radio. The backend starts its TIMER from zero on the
 * GRTC's current tick (the re-anchor). r_start is where the gate asked MPSL to
 * start this timeslot, for the START cross-check stat, or 0 for a timeslot
 * with no meaningful requested start (the bootstrap, the elastic class).
 *
 * radiant_nrf_gate_lp_slot_end(): the timeslot is over. From the ACTION_END
 * funnel (backstop false) as the very last act, after every hand-back, abort
 * and RADIO vector clear - radio_disable_now() returns at once on a stopped
 * TIMER, so no radio work may follow it. From the low-priority backstops and
 * gate_shutdown() with backstop true: a TIMER still running there is a
 * missed release and is counted. Idempotent: a no-op if already stopped.
 *
 * Both are zero-latency safe (PRIMASK and register reads only). Declared only
 * with the option, so the gate's object is unchanged without it.
 */
void radiant_nrf_gate_lp_slot_start(radiant_time_t r_start);
void radiant_nrf_gate_lp_slot_end(bool backstop);
#endif

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_RADIO_NRF_GATE_H_ */
