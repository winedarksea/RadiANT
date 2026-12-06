/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Who owns the ANT+ channel, and when the node goes to sleep.
 *
 * WHAT IT REPLACED. ant_suppression_update() in main.c closed and reopened the
 * channel on its own, with a bare `ant_open` bool that flipped the moment a
 * close was ACCEPTED - not when it finished at EVENT_CHANNEL_CLOSED - and
 * nothing else in the node was allowed to touch the channel. Off-body standby
 * is a second reason to close it, so there is now one owner with one rule:
 *
 *     want_open = !asleep && !(suppress_when_connected && ble_connected)
 *
 * and a channel state that follows the stack (CLOSED -> OPEN on an accepted
 * open; OPEN -> CLOSING on a close request, back to OPEN if it is refused;
 * CLOSING -> CLOSED only at EVENT_CHANNEL_CLOSED).
 *
 * OFF-BODY STANDBY (CONFIG_HRM_OFF_BODY_STANDBY). Contact lost for the grace
 * period (CONFIG_HRM_OFF_BODY_GRACE_S) puts the node to sleep: the step
 * returns HRM_SB_ENTER once, which main.c turns into "BLE collectors
 * disconnected, advertising stopped, the source suspended", and want_open goes
 * false, so the channel closes. The grace is what lets every collector see
 * the invalid heart rate first: ANT+ byte 7 = 0 and the BLE Measurement's
 * "contact not detected" go out from the moment contact is lost, for the whole
 * grace. Contact back while asleep returns HRM_SB_LEAVE once and the channel
 * reopens; the publish snapshot's armed/stale logic produces the first valid
 * rate from the first fresh report, as after any contact regain.
 *
 * THE NODE TICK STOPS while asleep with the channel CLOSED
 * (hrm_standby_ticking()). Only the contact source stays alive, and
 * hrm_standby_contact() says when a report needs the tick restarted.
 *
 * CUMULATIVE OPERATING TIME (ANT+ page 1) counts awake time only. The HRM
 * device profile (rev 2.5, 6.5.2; and the 2009-era page 1 text) defines it as
 * "the total time that the heart rate monitor has been ACTIVE since the last
 * battery change", and 4.1 describes a monitor that "sleeps when not in use":
 * standby is not active time. It is accumulated as uptime deltas over awake
 * steps, never as a count of ticks, so a late tick costs nothing and a sleep
 * of any length (past the 49.7-day uint32 ms wrap included) adds nothing.
 *
 * ONE CONTEXT, NO KERNEL. Every function is called from the system workqueue
 * (the node tick and the sensor worker); nothing is locked. Times are
 * uint32_t ms of uptime, compared modularly. apps/hrm_ble/tests/standby runs
 * this file unmodified on native_sim.
 */

#ifndef HRM_STANDBY_H_
#define HRM_STANDBY_H_

#include <stdbool.h>
#include <stdint.h>

enum hrm_ch_state {
	HRM_CH_CLOSED = 0,
	HRM_CH_OPEN,
	HRM_CH_CLOSING,
};

struct hrm_standby_cfg {
	/* Off-body standby enabled (CONFIG_HRM_OFF_BODY_STANDBY, and a source
	 * able to report a regain while suspended). */
	bool standby;
	/* How long contact must stay lost before the node sleeps. */
	uint32_t grace_ms;
	/* CONFIG_HRM_SUPPRESS_ANT_WHEN_CONNECTED. */
	bool suppress_when_connected;
};

struct hrm_standby {
	struct hrm_standby_cfg cfg;
	enum hrm_ch_state ch;
	bool contact;        /* the last contact level reported */
	uint32_t lost_ms;    /* when contact was lost (valid while !contact) */
	bool asleep;
	bool ble_connected;
	uint64_t op_ms;      /* awake time, ms (boot included) */
	uint32_t op_mark_ms; /* the last awake step's uptime */
};

/* Actions a step asks of the caller. Several may be set at once; carry them
 * out in the order ENTER/LEAVE first, then CLOSE/OPEN. */
#define HRM_SB_OPEN_ANT  0x01u /* call open; then hrm_standby_ch_opened() if accepted */
#define HRM_SB_CLOSE_ANT 0x02u /* hrm_standby_ch_closing(), call close, _ch_close_refused() if refused */
#define HRM_SB_ENTER     0x04u /* off-body standby begins: BLE off, source suspended */
#define HRM_SB_LEAVE     0x08u /* standby ends: source resumed, BLE advertising again */

/* Contact detected, channel CLOSED, awake. `now_ms` is uptime: the time before
 * it counts as operating time (the node was running since boot). */
void hrm_standby_init(struct hrm_standby *s, const struct hrm_standby_cfg *cfg,
		      uint32_t now_ms);

/*
 * A contact report (repeats are harmless). Returns true when the caller must
 * run a step now rather than wait for the next tick - a regain while asleep,
 * when there is no tick to wait for.
 */
bool hrm_standby_contact(struct hrm_standby *s, bool detected, uint32_t now_ms);

/* The BLE link state, for the suppression rule. */
void hrm_standby_ble(struct hrm_standby *s, bool connected);

/* One decision: standby entry/exit, then the channel. Returns HRM_SB_* bits.
 * Also advances the operating time. */
uint32_t hrm_standby_step(struct hrm_standby *s, uint32_t now_ms);

/* The rule above, as it stands. */
bool hrm_standby_want_open(const struct hrm_standby *s);

/* Channel feedback. */
void hrm_standby_ch_opened(struct hrm_standby *s);       /* open accepted */
void hrm_standby_ch_closing(struct hrm_standby *s);      /* close about to be requested */
void hrm_standby_ch_close_refused(struct hrm_standby *s); /* ...and it was refused */
void hrm_standby_ch_closed(struct hrm_standby *s);       /* EVENT_CHANNEL_CLOSED */

static inline bool hrm_standby_asleep(const struct hrm_standby *s)
{
	return s->asleep;
}

/* Whether the node tick must keep running: awake, or asleep with a channel
 * not yet CLOSED (a close in flight, or a refused one to retry). */
bool hrm_standby_ticking(const struct hrm_standby *s);

/* Cumulative operating time in seconds: awake time only. While awake it
 * includes the time since the last step. */
uint32_t hrm_standby_operating_s(const struct hrm_standby *s, uint32_t now_ms);

#endif /* HRM_STANDBY_H_ */
