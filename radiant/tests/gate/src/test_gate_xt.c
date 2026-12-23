/* SPDX-License-Identifier: Apache-2.0 */
/*
 * EC plan 3a: bursts and fast masters on MPSL.
 *
 * CONFIG_RADIANT_GATE_MPSL_EXTEND: a fixed-class grant (a transmit or a
 * tracked window) is grown on demand when an operation armed into it carries a
 * follow-on reserve past its end. Without it a burst's follow-ons can never
 * outlive the first grant, so a multi-packet burst failed at its second packet
 * on MPSL builds, both ways. What these pin:
 *   - an outbound burst (data, ACK window, data, ...) and an inbound one
 *     (window, our ACK, next window, ...) run three packets past the first
 *     grant, one ACTION_EXTEND per step, each for exactly the shortfall;
 *   - a refused extension leaves the grant as it was: the operation on the air
 *     is not aborted, the follow-on past the grant is refused synchronously,
 *     the grant ends at its own compare and the next placement works;
 *   - nothing is asked when the follow-on fits, for an elastic grant (its own
 *     chain), after a release, past MPSL's ceiling or too near the grant's end.
 *
 * CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD: a transmit alone may be placed on a
 * short lead; a run of refused short placements, or a contended elastic lead,
 * withdraws it for a while.
 *
 * Compiled into the radiant.gate.ext scenario; every other gate case runs
 * there too, against the same gate. In radiant.gate.txg (TX_GROW) the cases
 * that start from a transmit grant holding its whole follow-on are compiled
 * out: there that grant holds it only once START's extension is granted,
 * which test_gate_txg.c pins.
 */

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <mpsl_timeslot.h>

#include "radiant_radio_nrf_gate.h"

#include "../../fake_radio.h"
#include "../fake_mpsl.h"
#include "../fake_swi.h"
#include "../gate_probe.h"

#if defined(CONFIG_RADIANT_GATE_MPSL_EXTEND) || \
	defined(CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD)

#define WORK_MS 20
/* After a short-notice placement: under its 3 ms + DEADLINE_SLACK_US backstop. */
#define SHORT_WORK_MS 5

/* The gate's margins, pinned (radiant_radio_nrf_gate_mpsl.c). */
#define HEAD_US       250u
#define TAIL_US       250u
#define FIXED_END_US  750u
#define REL_LEAD_US   30u
#define XT_SLACK      100u

/* A burst's timing, as radiant_burst.c arms it (radiant_transfer.h). */
#define LEAD_US       500000u
#define FRAME_US      400u  /* a transmit's air, t_sync to t_to */
#define RX_TAIL_US    300u  /* a window's t_to past its close */
#define REPLY_US      2190u /* data t_sync to the ACK (slot turnaround) */
#define IN_REPLY_US   1560u /* inbound data to our ACK */
#define NEXT_US       1550u /* ACK to the next packet */
#define GUARD_US      250u
/* Follow-ons: a data packet's (its ACK window), an ACK window's in a burst
 * (the next packet), our inbound ACK's (the next window), a next window's
 * (our ACK of it). */
#define FO_DATA_US    (REPLY_US + GUARD_US + RX_TAIL_US)
#define FO_ACKWIN_US  NEXT_US
#define FO_INACK_US   (NEXT_US + GUARD_US + RX_TAIL_US)
#define FO_NEXTWIN_US (IN_REPLY_US + GUARD_US + RX_TAIL_US)

static struct gate_probe    p;
static struct gate_probe_xt x;
static radiant_time_t       anchor;

static void init_gate(void)
{
	zassert_equal(RADIANT_RADIO_OK_RC, gate_init(), "gate_init failed");
	zassert_true(fake_mpsl_is_open(), "no session was opened");
	k_msleep(WORK_MS);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_START),
		      "the bootstrap slot was not handed straight back");
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	gate_shutdown();
	k_msleep(WORK_MS);
	fake_radio_bring_up();
	fake_mpsl_reset();
	fake_backend_reset();
	fake_swi_reset();
	gate_probe_reset_elastic();
	init_gate();
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	gate_shutdown();
	k_msleep(WORK_MS);
}

ZTEST_SUITE(radiant_gate_xt, NULL, NULL, before, after, NULL);

static void assert_invariant(void)
{
	gate_probe_read(&p);
	zassert_equal(p.granted, p.grant_end_calls, "a hand-back was missed");
	zassert_false(p.hw_held, "the radio is still on loan");
	zassert_equal(0u, fake_mpsl_viol_end_when_ended(), "ended twice");
	zassert_equal(0u, fake_mpsl_viol_action_no_slot(), "action outside a slot");
	zassert_equal(0u, fake_mpsl_viol_low_prio_action(), "action from low priority");
}

/* The clock to t, and MPSL_TIMER0's count to the grant's own time. */
static void clock_to(radiant_time_t t)
{
	fake_radio_advance_to(t);
	fake_mpsl_timer0.counter = (uint32_t)(t - anchor);
}

/* Place a fixed-class operation LEAD_US out and take its grant, the clock at
 * the grant's start. Returns its t_from. */
static radiant_time_t fixed_grant(enum gate_op op, uint32_t len_us,
				  uint16_t follow_on_us)
{
	const radiant_time_t from = radiant_radio_now() + LEAD_US;

	zassert_equal(GATE_PENDING,
		      gate_acquire(op, from, from + len_us, follow_on_us,
				   RADIANT_GATE_PRIO_HIGH),
		      "the operation was not placed");
	k_msleep(WORK_MS);
	fake_radio_advance_to(from - HEAD_US);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_START), NULL);
	anchor = from - HEAD_US;
	gate_probe_read(&p);
	zassert_false(p.extendable, "a high-priority operation went elastic");
	return from;
}

/* Hand the grant back and let the compare end it. */
static void release_and_end(void)
{
	gate_release();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
}

#if defined(CONFIG_RADIANT_GATE_MPSL_EXTEND)

/*
 * Arm [t_from, t_to] into the held grant with a follow-on, as a burst's next
 * step is armed from the last one's completion. It must be served from held
 * air. If its follow-on runs past the grant, the gate must provoke TIMER0 at
 * once, ask for exactly the shortfall, and hold the air once MPSL agrees.
 */
static void in_grant_step(enum gate_op op, radiant_time_t t_from,
			  radiant_time_t t_to, uint16_t follow_on_us)
{
	const radiant_time_t want =
		t_to + follow_on_us + TAIL_US + XT_SLACK;
	uint64_t end_before;
	uint32_t asked_before;
	uint32_t len_before;

	clock_to(t_from - 600u);
	gate_probe_xt_read(&x);
	end_before = x.grant_end;
	asked_before = x.xt_asked;
	gate_probe_read(&p);
	len_before = p.granted_len_us;

	zassert_equal(GATE_GRANTED,
		      gate_acquire(op, t_from, t_to, follow_on_us,
				   RADIANT_GATE_PRIO_HIGH),
		      "the burst's next step was not served from held air");
	if (want <= end_before) {
		gate_probe_xt_read(&x);
		zassert_false(x.xt_provoked, "asked for air already held");
		return;
	}
	gate_probe_xt_read(&x);
	zassert_true(x.xt_provoked, "no extension asked for the follow-on");
	zassert_equal(fake_mpsl_timer0.counter + REL_LEAD_US, fake_mpsl_timer0.cc[0],
		      "the provoking compare is not just ahead of the count");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_EXTEND,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0),
		      "the provoked compare did not ask MPSL");
	zassert_equal((uint32_t)(want - end_before), fake_mpsl_last_extend_us(),
		      "the extension is not the shortfall");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_EXTEND_SUCCEEDED), NULL);
	gate_probe_xt_read(&x);
	gate_probe_read(&p);
	zassert_equal(asked_before + 1u, x.xt_asked, NULL);
	zassert_equal(want, x.grant_end, "the grant did not grow to the follow-on");
	zassert_equal(len_before + (uint32_t)(want - end_before), p.granted_len_us,
		      NULL);
	zassert_equal(p.granted_len_us - FIXED_END_US, fake_mpsl_timer0.cc[0],
		      "the ending compare did not move with the grant");
	zassert_equal(want - TAIL_US, gate_held_until(),
		      "held_until does not show the extension");
}

#if !defined(CONFIG_RADIANT_GATE_MPSL_TX_GROW)
ZTEST(radiant_gate_xt, test_outbound_burst_runs_past_the_first_grant)
{
	radiant_time_t t = fixed_grant(GATE_OP_TX, FRAME_US, FO_DATA_US);
	const radiant_time_t first_end = t + FRAME_US + FO_DATA_US + TAIL_US;

	gate_probe_xt_read(&x);
	zassert_equal(first_end, x.grant_end, NULL);

	for (uint32_t k = 0u; k < 3u; k++) {
		const radiant_time_t ack = t + REPLY_US;

		/* The ACK window, then the next data packet. */
		in_grant_step(GATE_OP_RX, ack - GUARD_US, ack + GUARD_US + RX_TAIL_US,
			      FO_ACKWIN_US);
		t = ack + NEXT_US;
		in_grant_step(GATE_OP_TX, t, t + FRAME_US, FO_DATA_US);
	}
	zassert_true(t > first_end, "the third packet is not past the first grant");
	gate_probe_xt_read(&x);
	zassert_equal(6u, x.xt_ok, NULL);
	zassert_equal(0u, x.xt_failed, NULL);
	zassert_equal(0u, fake_backend()->on_denied, NULL);
	release_and_end();
	assert_invariant();
}

#endif /* !CONFIG_RADIANT_GATE_MPSL_TX_GROW */

ZTEST(radiant_gate_xt, test_inbound_burst_runs_past_the_first_grant)
{
	/* The window that hears the first packet, as a tracked window with the
	 * reserve for our ACK. */
	radiant_time_t open = fixed_grant(GATE_OP_RX, 500u + RX_TAIL_US, FO_NEXTWIN_US);
	const radiant_time_t first_end = open + 500u + RX_TAIL_US + FO_NEXTWIN_US + TAIL_US;
	radiant_time_t data = open + 200u;

	for (uint32_t k = 0u; k < 3u; k++) {
		const radiant_time_t ack = data + IN_REPLY_US;

		in_grant_step(GATE_OP_TX, ack, ack + FRAME_US, FO_INACK_US);
		/* The next packet's window, ack + 1300..1800. */
		in_grant_step(GATE_OP_RX, ack + NEXT_US - GUARD_US,
			      ack + NEXT_US + GUARD_US + RX_TAIL_US, FO_NEXTWIN_US);
		data = ack + NEXT_US;
	}
	zassert_true(data > first_end, "the third packet is not past the first grant");
	gate_probe_xt_read(&x);
	zassert_equal(6u, x.xt_ok, NULL);
	release_and_end();
	assert_invariant();
}

#if !defined(CONFIG_RADIANT_GATE_MPSL_TX_GROW)
ZTEST(radiant_gate_xt, test_a_refused_extension_ends_the_burst_cleanly)
{
	const radiant_time_t t = fixed_grant(GATE_OP_TX, FRAME_US, FO_DATA_US);
	const radiant_time_t ack = t + REPLY_US;
	const radiant_time_t next = ack + NEXT_US;
	radiant_time_t held;
	uint32_t       cc_end;
	uint32_t       aborts;

	clock_to(ack - GUARD_US - 600u);
	held = gate_held_until();
	cc_end = fake_mpsl_timer0.cc[0];
	aborts = fake_radio_abort_calls();
	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_RX, ack - GUARD_US,
				   ack + GUARD_US + RX_TAIL_US, FO_ACKWIN_US,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_EXTEND,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	/* Refused: not an END. The ACK window keeps the air it was granted. */
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_EXTEND_FAILED),
		      "a refused extension ended the grant under a live window");
	gate_probe_read(&p);
	gate_probe_xt_read(&x);
	zassert_true(p.granted_flag, "the grant was dropped");
	zassert_true(x.xt_refused, NULL);
	zassert_equal(1u, x.xt_failed, NULL);
	zassert_equal(0u, p.extends_failed, "counted as an elastic refusal");
	zassert_equal(aborts, fake_radio_abort_calls(), "the live window was aborted");
	zassert_equal(cc_end, fake_mpsl_timer0.cc[0],
		      "the grant's own end compare was not restored");
	zassert_equal(held, gate_held_until(), "held air grew without MPSL");

	/* The next packet lies past the grant: refused at once, synchronously,
	 * and nothing more is asked of MPSL. */
	clock_to(next - 600u);
	zassert_equal(GATE_DENIED,
		      gate_acquire(GATE_OP_TX, next, next + FRAME_US, FO_DATA_US,
				   RADIANT_GATE_PRIO_HIGH),
		      "the packet past a refused extension was not refused");
	gate_probe_xt_read(&x);
	zassert_false(x.xt_provoked, "asked again after a refusal");
	zassert_equal(1u, x.xt_asked, NULL);

	/* The grant ends at its own compare, and the gate recovers. */
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
	(void)fixed_grant(GATE_OP_TX, FRAME_US, FO_DATA_US);
	gate_probe_xt_read(&x);
	zassert_false(x.xt_refused, "a refusal outlived its grant");
	release_and_end();
	assert_invariant();
}

/* Review finding 1: MPSL's refusal lands after the grant's own end compare
 * would have fired. Returning NONE with that compare behind the count would
 * leave nothing to end the grant (an overstay assert): it ends now instead. */
ZTEST(radiant_gate_xt, test_a_refusal_after_the_end_compare_ends_the_grant)
{
	const radiant_time_t t = fixed_grant(GATE_OP_TX, FRAME_US, FO_DATA_US);

	clock_to(t + REPLY_US - GUARD_US - 600u);
	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_RX, t + REPLY_US - GUARD_US,
				   t + REPLY_US + GUARD_US + RX_TAIL_US, FO_ACKWIN_US,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_EXTEND,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	gate_probe_xt_read(&x);
	zassert_equal(fake_mpsl_timer0.cc[0], (uint32_t)(x.grant_end - anchor),
		      "the end compare was not put back while MPSL answers");
	fake_mpsl_timer0.counter = fake_mpsl_timer0.cc[0] + 10u;
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_EXTEND_FAILED),
		      "a refusal past the end compare left the grant running");
	k_msleep(WORK_MS);
	assert_invariant();
}

/* The same for a grant released while MPSL answered: its compare is behind
 * by the time the extension is granted. */
ZTEST(radiant_gate_xt, test_a_grant_released_while_extending_still_ends)
{
	const radiant_time_t t = fixed_grant(GATE_OP_TX, FRAME_US, FO_DATA_US);

	clock_to(t + REPLY_US - GUARD_US - 600u);
	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_RX, t + REPLY_US - GUARD_US,
				   t + REPLY_US + GUARD_US + RX_TAIL_US, FO_ACKWIN_US,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_EXTEND,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	gate_release();
	fake_mpsl_timer0.counter = fake_mpsl_timer0.cc[0] + 10u;
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_EXTEND_SUCCEEDED),
		      "a released grant with a lost compare was left running");
	k_msleep(WORK_MS);
	assert_invariant();
}

ZTEST(radiant_gate_xt, test_nothing_is_asked_when_the_follow_on_fits)
{
	const radiant_time_t t = fixed_grant(GATE_OP_TX, FRAME_US, FO_DATA_US);
	const uint32_t writes = fake_mpsl_timer0.cc_writes[0];

	clock_to(t + REPLY_US - GUARD_US - 600u);
	/* An acknowledged message's window: no follow-on. */
	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_RX, t + REPLY_US - GUARD_US,
				   t + REPLY_US + GUARD_US + RX_TAIL_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	gate_probe_xt_read(&x);
	zassert_false(x.xt_provoked, NULL);
	zassert_equal(0u, x.xt_want_len_us, NULL);
	zassert_equal(writes, fake_mpsl_timer0.cc_writes[0], "the compare moved");
	release_and_end();
	assert_invariant();
}

#endif /* !CONFIG_RADIANT_GATE_MPSL_TX_GROW */

ZTEST(radiant_gate_xt, test_an_elastic_grant_keeps_its_own_chain)
{
	const radiant_time_t from = radiant_radio_now() + LEAD_US;

	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, from, from + 40000u, 0u,
				   RADIANT_GATE_PRIO_NORMAL), NULL);
	k_msleep(WORK_MS);
	fake_radio_advance_to(from - HEAD_US);
	anchor = from - HEAD_US;
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_START), NULL);
	clock_to(from + 1000u);
	(void)gate_acquire(GATE_OP_TX, from + 2000u, from + 2400u, FO_DATA_US,
			   RADIANT_GATE_PRIO_HIGH);
	gate_probe_xt_read(&x);
	zassert_false(x.xt_provoked, "a fixed-grant extension on an elastic grant");
	zassert_equal(0u, x.xt_want_len_us, NULL);
	release_and_end();
	assert_invariant();
}

#if !defined(CONFIG_RADIANT_GATE_MPSL_TX_GROW)
ZTEST(radiant_gate_xt, test_a_release_while_provoked_ends_the_grant)
{
	const radiant_time_t t = fixed_grant(GATE_OP_TX, FRAME_US, FO_DATA_US);

	clock_to(t + REPLY_US - GUARD_US - 600u);
	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_RX, t + REPLY_US - GUARD_US,
				   t + REPLY_US + GUARD_US + RX_TAIL_US, FO_ACKWIN_US,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	gate_probe_xt_read(&x);
	zassert_true(x.xt_provoked, NULL);
	gate_release();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0),
		      "a released grant asked for an extension");
	k_msleep(WORK_MS);
	gate_probe_xt_read(&x);
	zassert_equal(0u, x.xt_asked, NULL);
	assert_invariant();
}

#endif /* !CONFIG_RADIANT_GATE_MPSL_TX_GROW */

ZTEST(radiant_gate_xt, test_nothing_is_asked_past_the_ceiling)
{
	/* A 90 ms tracked window, then near its end a follow-on that would take
	 * the timeslot past MPSL_TIMESLOT_LENGTH_MAX_US. */
	const radiant_time_t from = fixed_grant(GATE_OP_RX, 90000u, 0u);

	clock_to(from + 84000u);
	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_RX, from + 85000u, from + 86000u, 60000u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	gate_probe_xt_read(&x);
	zassert_false(x.xt_provoked, NULL);
	zassert_true(x.xt_refused, NULL);
	zassert_equal(1u, x.xt_capped, NULL);
	release_and_end();
	assert_invariant();
}

#if !defined(CONFIG_RADIANT_GATE_MPSL_TX_GROW)
ZTEST(radiant_gate_xt, test_nothing_is_asked_too_near_the_end)
{
	const radiant_time_t t = fixed_grant(GATE_OP_TX, FRAME_US, FO_DATA_US);
	uint32_t             cc_end = fake_mpsl_timer0.cc[0];
	const radiant_time_t from = t + FRAME_US + 100u;

	/* The count within the guard of the grant's own end compare. A request
	 * that still fits the grant is served; its follow-on is not asked for. */
	fake_radio_advance_to(from - 10u);
	fake_mpsl_timer0.counter = cc_end - 100u;
	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_RX, from, from + 200u, 4000u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	gate_probe_xt_read(&x);
	zassert_false(x.xt_provoked, NULL);
	zassert_equal(1u, x.xt_late, NULL);
	zassert_equal(cc_end, fake_mpsl_timer0.cc[0], "the end compare moved");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
}

ZTEST(radiant_gate_xt, test_a_provoke_that_loses_the_race_restores_the_end)
{
	const radiant_time_t t = fixed_grant(GATE_OP_TX, FRAME_US, FO_DATA_US);
	const uint32_t       cc_end = fake_mpsl_timer0.cc[0];

	clock_to(t + REPLY_US - GUARD_US - 600u);
	/* The count overtakes the provoking compare between the two captures. */
	fake_mpsl_timer0.counter_step = 2u * REL_LEAD_US;
	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_RX, t + REPLY_US - GUARD_US,
				   t + REPLY_US + GUARD_US + RX_TAIL_US, FO_ACKWIN_US,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	fake_mpsl_timer0.counter_step = 0u;
	gate_probe_xt_read(&x);
	zassert_false(x.xt_provoked, NULL);
	zassert_true(x.xt_refused, NULL);
	zassert_equal(cc_end, fake_mpsl_timer0.cc[0],
		      "the grant's end compare was not put back");
	release_and_end();
	assert_invariant();
}

#endif /* !CONFIG_RADIANT_GATE_MPSL_TX_GROW */

#endif /* CONFIG_RADIANT_GATE_MPSL_EXTEND */

#if defined(CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD)

#define SHORT_LEAD_US CONFIG_RADIANT_GATE_MPSL_SHORT_LEAD_US
#define SHORT_MIN_US  ((SHORT_LEAD_US * 3u) / 4u)

/* Place a transmit (or a window) `notice` from now. */
static enum gate_rc place_at(enum gate_op op, uint32_t notice)
{
	const radiant_time_t from = radiant_radio_now() + notice;

	return gate_acquire(op, from, from + FRAME_US, 0u, RADIANT_GATE_PRIO_HIGH);
}

/* A short-notice transmit placed, then refused by MPSL. */
static void short_tx_blocked(void)
{
	gate_probe_refresh_anchor(0u);
	zassert_equal(GATE_PENDING, place_at(GATE_OP_TX, SHORT_LEAD_US), NULL);
	k_msleep(SHORT_WORK_MS);
	(void)fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
}

ZTEST(radiant_gate_xt, test_the_short_lead_is_published_at_init)
{
	zassert_equal(SHORT_LEAD_US + HEAD_US, fake_backend()->tx_lead_us,
		      "caps.min_arm_lead_tx_us was not published");
	gate_shutdown();
	zassert_equal(0u, fake_backend()->tx_lead_us,
		      "a closed gate still offers the short lead");
}

ZTEST(radiant_gate_xt, test_only_a_transmit_is_placed_on_the_short_lead)
{
#if !defined(CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD_RX)
	zassert_equal(GATE_DENIED, place_at(GATE_OP_RX, SHORT_LEAD_US),
		      "a window was placed on the transmit lead");
#endif
	zassert_equal(GATE_PENDING, place_at(GATE_OP_TX, SHORT_LEAD_US),
		      "a transmit was refused on its short lead");
	gate_probe_xt_read(&x);
	zassert_equal(1u, x.sl_placed, NULL);
	k_msleep(SHORT_WORK_MS);
	(void)fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	/* Below the short floor, refused as before. */
	gate_probe_refresh_anchor(0u);
	zassert_equal(GATE_DENIED, place_at(GATE_OP_TX, SHORT_MIN_US),
		      "a transmit below the short floor was placed");
	/* With full notice it is an ordinary placement. */
	zassert_equal(GATE_PENDING, place_at(GATE_OP_TX, LEAD_US), NULL);
	gate_probe_xt_read(&x);
	zassert_equal(1u, x.sl_placed, "a full-notice transmit counted as short");
	k_msleep(WORK_MS);
	(void)fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	assert_invariant();
}

ZTEST(radiant_gate_xt, test_a_run_of_refusals_withdraws_the_short_lead)
{
	for (uint32_t i = 0u; i + 1u < CONFIG_RADIANT_GATE_MPSL_SHORT_LEAD_RUN; i++) {
		short_tx_blocked();
	}
	gate_probe_xt_read(&x);
	zassert_true(x.sl_on, "withdrawn too early");

	/* A granted short transmit breaks the run. */
	gate_probe_refresh_anchor(0u);
	{
		const radiant_time_t from = radiant_radio_now() + SHORT_LEAD_US;

		zassert_equal(GATE_PENDING,
			      gate_acquire(GATE_OP_TX, from, from + FRAME_US, 0u,
					   RADIANT_GATE_PRIO_HIGH), NULL);
		k_msleep(SHORT_WORK_MS);
		fake_radio_advance_to(from - HEAD_US);
		zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
			      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_START), NULL);
		release_and_end();
	}
	for (uint32_t i = 0u; i + 1u < CONFIG_RADIANT_GATE_MPSL_SHORT_LEAD_RUN; i++) {
		short_tx_blocked();
	}
	gate_probe_xt_read(&x);
	zassert_true(x.sl_on, "a granted transmit did not break the run");

	short_tx_blocked();
	gate_probe_xt_read(&x);
	zassert_false(x.sl_on, "the run of refusals did not withdraw it");
	zassert_equal(1u, x.sl_withdrawn, NULL);
	zassert_equal(0u, fake_backend()->tx_lead_us, "the withdrawal was not published");
	gate_probe_refresh_anchor(0u);
	zassert_equal(GATE_DENIED, place_at(GATE_OP_TX, SHORT_LEAD_US),
		      "a withdrawn short lead still placed");

	/* Tried again once the withdrawal lapses. */
	fake_radio_advance(2000000u);
	gate_probe_refresh_anchor(0u);
	zassert_equal(GATE_PENDING, place_at(GATE_OP_TX, SHORT_LEAD_US),
		      "the short lead never came back");
	zassert_equal(SHORT_LEAD_US + HEAD_US, fake_backend()->tx_lead_us, NULL);
	k_msleep(SHORT_WORK_MS);
	(void)fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	assert_invariant();
}

#if defined(CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD_RX)
/* ADR 0021 decision 16: a tracked window on the short lead. */
static void short_rx_blocked(void)
{
	gate_probe_refresh_anchor(0u);
	zassert_equal(GATE_PENDING, place_at(GATE_OP_RX, SHORT_LEAD_US), NULL);
	k_msleep(SHORT_WORK_MS);
	(void)fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
}

ZTEST(radiant_gate_xt, test_slrx_a_tracked_window_is_placed)
{
	zassert_equal(SHORT_LEAD_US + HEAD_US, fake_backend()->rx_lead_us, NULL);
	short_rx_blocked();
	gate_probe_refresh_anchor(0u);
	zassert_equal(GATE_DENIED, place_at(GATE_OP_RX, SHORT_MIN_US), NULL);
	gate_probe_xt_read(&x);
	zassert_equal(0u, x.sl_placed, "a window counted as a transmit");
	assert_invariant();
}

ZTEST(radiant_gate_xt, test_slrx_sixteen_refusals_withdraw_it)
{
	for (uint32_t i = 0u; i < 15u; i++) {
		short_rx_blocked();
	}
	gate_probe_xt_read(&x);
	zassert_true(x.sl_on, "withdrawn too early");
	short_rx_blocked();
	gate_probe_xt_read(&x);
	zassert_false(x.sl_on, "sixteen refusals did not withdraw it");
	zassert_equal(0u, fake_backend()->rx_lead_us, NULL);
	zassert_equal(0u, fake_backend()->tx_lead_us, NULL);
	gate_probe_refresh_anchor(0u);
	zassert_equal(GATE_DENIED, place_at(GATE_OP_RX, SHORT_LEAD_US), NULL);
	assert_invariant();
}
#endif /* CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD_RX */

#if defined(CONFIG_RADIANT_GATE_MPSL_D2)
ZTEST(radiant_gate_xt, test_a_contended_elastic_lead_withdraws_the_short_lead)
{
	/* Three refused elastic extensions in a row: the elastic lead goes
	 * CONTENDED (ADR 0021), and the short transmit lead goes with it. */
	for (uint32_t i = 0u; i < 3u; i++) {
		const radiant_time_t from = radiant_radio_now() + LEAD_US;

		zassert_equal(GATE_PENDING,
			      gate_acquire(GATE_OP_RX, from, from + 40000u, 0u,
					   RADIANT_GATE_PRIO_NORMAL), NULL);
		k_msleep(WORK_MS);
		zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
			      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_START), NULL);
		zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_EXTEND,
			      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
		zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
			      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_EXTEND_FAILED),
			      NULL);
		k_msleep(WORK_MS);
	}
	gate_probe_xt_read(&x);
	zassert_false(x.sl_on, "a contended arbiter kept the short lead");
	zassert_equal(0u, fake_backend()->tx_lead_us, NULL);
	assert_invariant();
}
#endif

#endif /* CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD */

#endif /* EXTEND || ADAPTIVE_LEAD */
