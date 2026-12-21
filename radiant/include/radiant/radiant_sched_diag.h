/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sched_diag.h - BENCH DIAGNOSTIC: who took a lost slot.
 *
 * CONFIG_RADIANT_SCHED_DIAG (default n). Owner ruling 74: diagnose first, no
 * behaviour change. Counters only; nothing here decides anything.
 *
 * Three writers, in this order for one lost request:
 *
 *   1. radiant_sched.c, just before it reports a request MISSED, ABORTED,
 *      DENIED or FAILED, records what it knows about why
 *      (radiant_sched_diag_loss()): the outcome and the WINNER, the operation
 *      or party that had the radio instead.
 *   2. The owner's done() callback (radiant_ant.c's api_sched_done()) says
 *      what the lost request was for (radiant_sched_diag_role()): a tracked
 *      window, a transfer's operation, a master's transmit, or other. That
 *      call charges the loss and its winner to the channel's tables.
 *   3. An outgoing transfer that ends RADIANT_TRANSFER_FAIL_RADIO
 *      (radiant_sched_diag_xfer_fail()): counted by sub-reason, and queued
 *      as one event for a rate-limited log line printed from thread context.
 *
 * Every entry point may run in the radio interrupt or in a pass under
 * radiant_event_crit_enter(), never in a zero-latency interrupt (the MPSL
 * signal handler hands off before it reaches the scheduler). Each takes the
 * crit section itself for its few stores. Nothing logs; the owner prints
 * from its thread (radiant_sched_diag_take(), radiant_sched_diag_event_pop()).
 *
 * The winner is the scheduler's best knowledge at the moment of the loss:
 *   - a window or transmit that EXPIRED (MISSED) behind an armed operation:
 *     that operation; after one that ended in the same pass: that one;
 *     with nothing armed or just ended: NONE (it was posted, or the pass
 *     ran, too late);
 *   - an arm the backend refused ETIME: the operation that ended in the same
 *     pass, if any, else LATE;
 *   - an operation PREEMPTED in flight (ABORTED by the scheduler): the
 *     request that made want_preempt() take the radio;
 *   - an operation the owner itself replaced (a merged window cut by one
 *     member's re-post): REPOST, with that member's channel;
 *   - the armed operation lost by the backend (no terminal): STALE;
 *   - DENIED (refused or never granted by an arbiter: on the MPSL build the
 *     other stack, Thread/802.15.4 or BLE, or a flash write's timeslot):
 *     ARBITER;
 *   - ABORTED or FAILED delivered by the backend itself (an MPSL grant that
 *     ended under the operation, a grant too late to programme): BACKEND.
 * A winner that is an operation of the victim's own channel (a merged window
 * it is a member of, or its own previous operation) is OWN.
 */

#ifndef RADIANT_SCHED_DIAG_H_
#define RADIANT_SCHED_DIAG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_sched.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Who had the radio instead. Printed by name (radiant_sched_diag_win_name()). */
enum radiant_sched_diag_win {
	RADIANT_SCHED_DIAG_WIN_NONE = 0, /* nothing identifiable */
	RADIANT_SCHED_DIAG_WIN_RX,       /* another channel's bounded receive (ch = leader) */
	RADIANT_SCHED_DIAG_WIN_TX,       /* another channel's transmit */
	RADIANT_SCHED_DIAG_WIN_SCAN,     /* a continuous receive: a search sweep */
	RADIANT_SCHED_DIAG_WIN_ED,       /* an energy-detect chunk */
	RADIANT_SCHED_DIAG_WIN_OWN,      /* an operation carrying this channel itself */
	RADIANT_SCHED_DIAG_WIN_ARBITER,  /* DENIED: another stack held the air */
	RADIANT_SCHED_DIAG_WIN_BACKEND,  /* the backend ended or refused it */
	RADIANT_SCHED_DIAG_WIN_LATE,     /* arm refused ETIME, nothing before it */
	RADIANT_SCHED_DIAG_WIN_STALE,    /* the armed operation lost its terminal */
	RADIANT_SCHED_DIAG_WIN_REPOST,   /* a member re-posted over a shared window */
	RADIANT_SCHED_DIAG_WIN_COUNT
};

/* What the lost request was for, as its owner says (radiant_sched_diag_role()). */
enum radiant_sched_diag_role {
	RADIANT_SCHED_DIAG_ROLE_TRACK = 0, /* a tracked receive window (rxpath collided/denied) */
	RADIANT_SCHED_DIAG_ROLE_XFER,      /* a transfer's transmit or acknowledgement window */
	RADIANT_SCHED_DIAG_ROLE_MTX,       /* a master's slot transmit */
	RADIANT_SCHED_DIAG_ROLE_OTHER,     /* search chunk, master turnaround, anything else */
	RADIANT_SCHED_DIAG_ROLE_COUNT
};

/* The lost outcomes, in table order. */
enum radiant_sched_diag_why {
	RADIANT_SCHED_DIAG_WHY_MISSED = 0,
	RADIANT_SCHED_DIAG_WHY_ABORTED,
	RADIANT_SCHED_DIAG_WHY_DENIED,
	RADIANT_SCHED_DIAG_WHY_FAILED,
	RADIANT_SCHED_DIAG_WHY_COUNT
};

/* Why an outgoing transfer ended RADIANT_TRANSFER_FAIL_RADIO. */
enum radiant_sched_diag_sub {
	/* The data packet's transmit was lost (MISSED/ABORTED/DENIED/FAILED):
	 * that packet never went on air. */
	RADIANT_SCHED_DIAG_SUB_TX = 0,
	/* The packet went out; its acknowledgement window was lost. */
	RADIANT_SCHED_DIAG_SUB_ACKWIN,
	/* Ended outside a terminal the scheduler reported: the engine's next
	 * request (the acknowledgement window after a sent packet, or the next
	 * packet after an acknowledgement) was refused at post. */
	RADIANT_SCHED_DIAG_SUB_ARM,
	/* The stuck-transfer watchdog ended it. */
	RADIANT_SCHED_DIAG_SUB_WATCHDOG,
	/* A slave's pending acknowledged message refused at its opener. */
	RADIANT_SCHED_DIAG_SUB_ACKDATA,
	RADIANT_SCHED_DIAG_SUB_COUNT
};

/* How many winners per (channel, role) are kept by identity in an interval;
 * the rest are counted in `win_rest`. */
#define RADIANT_SCHED_DIAG_TOP 4u
/* Events queued for the log; one more is counted as dropped. */
#define RADIANT_SCHED_DIAG_RING 8u

/* The scheduler's record of one lost request (radiant_sched_diag_loss()). */
struct radiant_sched_diag_loss {
	uint8_t why;    /* enum radiant_sched_done */
	uint8_t win;    /* enum radiant_sched_diag_win */
	uint8_t win_ch; /* the winner's channel, or RADIANT_SCHED_CH_NONE */
	uint8_t fresh;  /* not yet charged by radiant_sched_diag_role() */
};

struct radiant_sched_diag_top {
	uint8_t  win;
	uint8_t  ch;
	uint16_t n;
};

/* One channel's interval, as radiant_sched_diag_take() hands it out. Only the
 * TRACK and XFER roles keep winners: those are the two the rxpath line's
 * collided and radio= counts come from. */
struct radiant_sched_diag_chan {
	uint16_t lost[RADIANT_SCHED_DIAG_ROLE_COUNT][RADIANT_SCHED_DIAG_WHY_COUNT];
	struct radiant_sched_diag_top top[2][RADIANT_SCHED_DIAG_TOP];
	uint16_t win_rest[2];
	uint16_t fail[RADIANT_SCHED_DIAG_SUB_COUNT];
	/* Packets of failed transfers that had gone on air (acknowledged ones
	 * plus the failing one when its window was what was lost). */
	uint16_t fail_pkts_on_air;
};

/* One FAIL_RADIO, for the event log line. */
struct radiant_sched_diag_event {
	uint32_t t_ms;   /* radio clock / 1000 at the failure */
	uint8_t  ch;
	uint8_t  sub;    /* enum radiant_sched_diag_sub */
	uint8_t  why;    /* enum radiant_sched_done of the loss, if one was fresh */
	uint8_t  win;    /* enum radiant_sched_diag_win */
	uint8_t  win_ch;
	uint8_t  acked;  /* packets the peer acknowledged before the failure */
	uint8_t  on_air; /* packets that went on air: acked, plus the failing one
			  * if its acknowledgement window was what was lost */
	uint8_t  has_loss; /* why/win came from this failure's own loss record */
};

/* Forget everything (a stack reset, or a test's setup). */
void radiant_sched_diag_reset(void);

/* The scheduler: channel `ch`'s request is about to be reported `why` (not
 * OK), and `win`/`win_ch` had the radio. */
void radiant_sched_diag_loss(uint8_t ch, enum radiant_sched_done why,
			     enum radiant_sched_diag_win win, uint8_t win_ch);

/* The owner: the loss its done() callback is handling was for `role`. Charges
 * the loss (and, for TRACK and XFER, its winner) to `ch`. A `why` of OK is
 * ignored. */
void radiant_sched_diag_role(uint8_t ch, enum radiant_sched_diag_role role,
			     enum radiant_sched_done why);

/* The last loss recorded for `ch`. False if none was ever recorded. */
bool radiant_sched_diag_last(uint8_t ch, struct radiant_sched_diag_loss *out);

/* An outgoing transfer on `ch` ended FAIL_RADIO. `from_loss` says the failure
 * is this channel's most recent loss record's (a terminal the scheduler
 * reported), so its winner is quoted; false for a refusal at post. */
void radiant_sched_diag_xfer_fail(uint8_t ch, enum radiant_sched_diag_sub sub,
				  uint8_t acked, uint8_t on_air, bool from_loss,
				  uint32_t t_ms);

/* Copy channel `ch`'s interval out and clear it. Returns whether anything
 * was counted. */
bool radiant_sched_diag_take(uint8_t ch, struct radiant_sched_diag_chan *out);

/* The oldest queued event, removed. False when the ring is empty. */
bool radiant_sched_diag_event_pop(struct radiant_sched_diag_event *out);

/* Events that found the ring full, since the last call (cleared by it). */
uint32_t radiant_sched_diag_events_dropped(void);

/* Short names for the log line. Never NULL. */
const char *radiant_sched_diag_win_name(uint8_t win);
const char *radiant_sched_diag_sub_name(uint8_t sub);
const char *radiant_sched_diag_why_name(uint8_t why);

/* Format one channel's interval into `buf` (always terminated). Returns the
 * length written. Pure: the owner prints it. */
size_t radiant_sched_diag_format(uint8_t ch, const struct radiant_sched_diag_chan *c,
				 char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_SCHED_DIAG_H_ */
