/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_shifting.c - the gear changer (kind 7, device type 0x67) on
 * apps/equipment: the board half of
 * radiant/src/profiles/radiant_act_shifting.c (docs/radiant-shifting.md).
 *
 * Provenance: this project's own specification; the devices are
 * tools/ec_reference.py's shift-rear-primary (device 3),
 * shift-front-other-maker (device 4) and shift-hub (device 5). No ANT+
 * document was read for it.
 *
 * The mechanism is simulated: a gear takes the declared shift time and
 * completes with the basis *assumed* (the protocol ops' model). On the
 * channel the kind runs the 273/8190 standby grid: 120 Hz awake for 30 min
 * after a wake (a command, a press, `eq gear wake` standing for the
 * optional IMU), then the 4 Hz standby beacon. The shell:
 *
 *   eq gear                        gear, target, count, trim, counters, group
 *   eq gear impact                 an impact release (position unknown)
 *   eq gear auto <gear> [reason]   an automatic shift (mode automatic only)
 *   eq gear protect <mask>         gears the protection refuses (bit n: gear n)
 *   eq gear hear <gear> [age ms]   a member's page 1 heard (front trim, 3.7)
 *   eq gear wake                   a motion wake (the optional IMU)
 *   eq gear time                   when the last step of one gear began, by this
 *                                  board's clock
 *   eq gear link on|off            the in-process front member reachable
 *
 * Device 4 with CONFIG_EQUIPMENT_SHIFTING_LISTEN hears the rear's page 1 on
 * a slave channel (3.7): at 8190 counts, at 273 once it sees a shift, back
 * to 8190 once it loses the rear. With CONFIG_EQUIPMENT_SHIFTING_LINK, once
 * grouped it listens to the grouped rear only: the first burst its
 * coordinator slot's key verifies locks the channel to that rear's device
 * number ("eq/glst", eq_fwd.h), until a regrouping or an ungrouping.
 *
 * With CONFIG_EQUIPMENT_BLE the GATT service gets Gear Changer Data
 * (0x0170): read, and notified when it changes.
 *
 * With CONFIG_EQUIPMENT_SHIFTING_LINK the primary's front member is
 * another board, reached over RadiANT (src/eq_fwd.c):
 *
 *   eq gear coordinator                     (device 4) a coordinator slot
 *                                           for the primary: prints its
 *                                           slot and key
 *   eq gear member <devnum> <slot> <key>    (device 3) the member: device
 *                                           number, that slot and key
 *
 * With CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR the two are grouped by their
 * buttons instead (src/eq_gpair.c, shifting 3.6.1):
 *
 *   eq gear pair            (device 4) the configuration window; (device 3)
 *                           the pairing action that groups them
 *
 * With CONFIG_EQUIPMENT_SHIFTING_LEADER a second master channel runs the
 * stock ANT+ Shifting leader (device type 0x22, shifting section 9).
 */
#if defined(CONFIG_EQUIPMENT_KIND_SHIFTING)

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>

#include <radiant/radiant_act_shifting.h>

#include "eq_app.h"
#include "eq_evq.h"
#include "eq_kind.h"

static struct radiant_act_shifting gc;
static struct radiant_act_core *core;
static uint32_t protect_mask;

#if defined(CONFIG_EQUIPMENT_SHIFTING_HUB)
static const struct radiant_act_shifting_gear hub_table[] = {
	{ 1, 527 }, { 1, 644 }, { 1, 748 }, { 1, 851 },
	{ 1, 975 }, { 1, 1092 }, { 1, 1218 }, { 1, 1360 },
};
#endif

static void device(struct radiant_act_shifting_config *sc)
{
	radiant_act_shifting_config_defaults(sc);
#if defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
	sc->type = RADIANT_ACT_SHIFTING_FRONT;
	sc->max_gears = 2;
	sc->gear_count = 2;
	sc->gear = 0;
	sc->trim_steps = 3;
	sc->accepts_routed = true;
	sc->stationary_shift = false;
#elif defined(CONFIG_EQUIPMENT_SHIFTING_HUB)
	sc->type = RADIANT_ACT_SHIFTING_HUB;
	sc->max_gears = 14;
	sc->gear_count = 8;
	sc->gear = 0;
	sc->shift_time_ms = 150;
	sc->stationary_shift = true;
	sc->table = hub_table;
	sc->table_n = ARRAY_SIZE(hub_table);
#else
	sc->type = RADIANT_ACT_SHIFTING_REAR;
	sc->gear_count = 12;
	sc->gear = 4;
	sc->primary = true;
	sc->max_per_command = 3;
	sc->stationary_shift = false;
#endif
}

static bool protect(void *user, uint8_t g)
{
	ARG_UNUSED(user);
	return g < 32u && ((protect_mask >> g) & 1u) != 0u;
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
/* The in-process front member: two gears, a move takes 100 ms. */
static struct sim_front {
	bool reachable;
	uint8_t gear;
	uint32_t n;
	bool moving;
	uint8_t to;
	int64_t t0;
	uint8_t state;
	uint8_t reason;
	uint8_t seen[8];
	size_t seen_len;
	int64_t seen_age;
} front = { .reachable = true };

static bool front_send(void *user, const uint8_t *body, size_t len,
		       int64_t max_age_ms, uint32_t *handle)
{
	struct sim_front *f = user;
	int to = -1;

	if (!f->reachable || len < 1u) {
		return false;
	}
	f->seen_len = MIN(len, sizeof(f->seen));
	memcpy(f->seen, body, f->seen_len);
	f->seen_age = max_age_ms;
	f->n++;
	*handle = f->n;
	switch (body[0]) {
	case RADIANT_ACT_SHIFTING_OP_SHIFT:
		to = len >= 3u ? f->gear + (int8_t)body[2] : -1;
		break;
	case RADIANT_ACT_SHIFTING_OP_TOGGLE:
		to = 1 - f->gear;
		break;
	case RADIANT_ACT_SHIFTING_OP_SET_GEAR:
		to = len >= 2u ? body[1] : -1;
		break;
	default:
		break;
	}
	f->moving = false;
	if (to < 0 || to > 1) {
		f->state = RADIANT_ACT_REJECTED;
		f->reason = RADIANT_ACT_R_OUT_OF_RANGE;
	} else if (to == f->gear) {
		f->state = RADIANT_ACT_COMPLETED;
		f->reason = RADIANT_ACT_BASIS_ALREADY;
	} else {
		f->moving = true;
		f->to = (uint8_t)to;
		f->t0 = eq_now();
		f->state = RADIANT_ACT_EXECUTING;
		f->reason = RADIANT_ACT_R_NONE;
	}
	return true;
}

static bool front_result(void *user, uint32_t handle, uint8_t *state,
			 uint8_t *reason)
{
	struct sim_front *f = user;

	if (handle != f->n) {
		return false;
	}
	if (f->moving && eq_now() - f->t0 >= 100) {
		f->moving = false;
		f->gear = f->to;
		f->state = RADIANT_ACT_COMPLETED;
		f->reason = RADIANT_ACT_BASIS_ASSUMED;
	}
	*state = f->state;
	*reason = f->reason;
	return true;
}

static bool front_retransmit(void *user, uint32_t handle)
{
	struct sim_front *f = user;

	ARG_UNUSED(handle);
	return f->reachable;
}

static const struct radiant_act_shifting_link front_link = {
	.send = front_send,
	.result = front_result,
	.retransmit = front_retransmit,
};
#endif /* CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT */

/* ── Device 4: the rear's page 1, heard directly (3.7) ────────────────── */

#if defined(CONFIG_EQUIPMENT_SHIFTING_LISTEN)
#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

#define LST_CH 1u

/* a page or a burst packet is data, the others are state events (eq_evq.h) */
enum lst_what {
	LST_PAGE, LST_LOST, LST_CLOSED,
	LST_BURST, LST_UP_OK, LST_UP_FAIL, LST_UP_NEXT, /* the link's */
};

struct lst_ev {
	uint8_t what;
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
	uint8_t seq;
	uint8_t last;
#endif
	uint8_t body[8];
};

EQ_EVQ_DEFINE(lst_q, struct lst_ev, 8);
static uint16_t lst_period;      /* the period open (0: not open) */
static uint16_t lst_open_dn;     /* the device number it was opened with */
static uint16_t lst_want = RADIANT_ACT_PERIOD_STANDBY;
static int lst_last_count = -1;  /* the rear's last shift count heard */
static uint32_t lst_heard;
static int lst_rc;

static void lst_open_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(lst_open_work, lst_open_fn);
static uint16_t lst_devnum(void);
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
static void lst_exclude(uint16_t dn);
static void lst_skip_begin(void);
static void lst_search(void);
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_ANSWER_OWN)
static bool lst_answers(void *ctx, uint8_t ch, const uint8_t payload[8]);
#endif

static void lst_open_fn(struct k_work *w)
{
	int rc;

	ARG_UNUSED(w);
	(void)radiant_ant_channel_unassign(LST_CH);
#if defined(CONFIG_EQUIPMENT_SHIFTING_ANSWER_OWN)
	(void)radiant_ant_answer_filter_set(LST_CH, lst_answers, NULL);
#endif
	rc = radiant_ant_channel_assign(LST_CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE,
					0u, 0u);
	if (rc == 0) {
		lst_open_dn = lst_devnum();
		rc = radiant_ant_channel_id_set(LST_CH, lst_open_dn,
						RADIANT_ACT_SHIFTING_DEVICE_TYPE,
						EQ_TRANS_TYPE);
	}
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
	if (rc == 0) {
		lst_exclude(lst_open_dn);
	}
#endif
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(LST_CH, lst_want);
	}
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	if (rc == 0 && lst_want == RADIANT_ACT_PERIOD_AWAKE) {
		/* the rear's every slot; at 8190 counts it hears one slot of the
		 * pattern again and again, which needs nothing */
		rc = radiant_ant_fast_offset_set(LST_CH, true);
	}
#endif
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(LST_CH, EQ_RF_CHANNEL);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_search_timeout_set(LST_CH, 0xFFu);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_open(LST_CH);
	}
	lst_rc = rc;
	if (rc == 0) {
		lst_period = lst_want;
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
		lst_skip_begin();
		lst_search();
#endif
	} else {
		lst_period = 0;
		(void)k_work_reschedule(&lst_open_work, K_SECONDS(5));
	}
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
static bool lst_tracking;

/* The search has found nothing: perhaps the own beacon is where the rear's
 * is. Once a search: a rear that is off is no reason to go on moving. */
static void lst_deaf_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	if (!lst_tracking) {
		eq_glue_step_away(eq_lock());
		eq_unlock();
	}
}
static K_WORK_DELAYABLE_DEFINE(lst_deaf_work, lst_deaf_fn);

#define LST_SILENT_MS 20
static uint8_t lst_silent;
static void lst_silent_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(lst_silent_work, lst_silent_fn);

/* The channel starts to search: not behind the own beacon. */
static void lst_search(void)
{
	lst_silent = 0u;
	(void)k_work_reschedule(&lst_silent_work, K_MSEC(LST_SILENT_MS));
	eq_glue_pull_in(eq_lock());
	eq_unlock();
	eq_kick();
	(void)k_work_reschedule(&lst_deaf_work, K_MSEC(EQ_GLUE_DEAF_MS));
}
#endif

/* A change of period: close; the reopen follows EVENT_CHANNEL_CLOSED. */
static void lst_follow(uint16_t period)
{
	lst_want = period;
	if (lst_period != 0u && lst_period != period) {
		(void)radiant_ant_channel_close(LST_CH);
	}
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
#include <zephyr/settings/settings.h>

#include "eq_fwd.h"

/* The member's end of the link (under the core lock), and the upstream
 * message with the radio (the eq work item only). */
static struct eq_fwd_member mem = { .slot = 0xFF };
#if defined(CONFIG_EQUIPMENT_SHIFTING_ANSWER_OWN)
/* Radio interrupt: one byte of `mem` is read, without the lock. */
static bool lst_answers(void *ctx, uint8_t ch, const uint8_t payload[8])
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(ch);
	return eq_fwd_member_wants(&mem, payload);
}
#endif
/* The rear the listening channel follows once grouped (under the core
 * lock; eq_fwd.h): stored as "eq/glst" by lst_lock_fn. */
static struct eq_fwd_lock lst_lock = { .slot = 0xFF };
static bool lst_unlocked;        /* under the core lock: search again */
static bool lst_store;           /* under the core lock: store the lock */
static int lst_lock_rc;
#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
#include "eq_gpair.h"
/* Which coordinator slot is the primary's (under the core lock; eq_gpair.h),
 * stored as "eq/gfol" by lst_lock_fn; and the lock on the rear of the slot
 * before it, for when the new grouping fails. Until the new rear is heard,
 * "eq/glst" is that one's. */
static struct eq_gpair_follow gp_f = { .cur = 0xFF, .prev = 0xFF };
static bool gp_f_store;
static struct eq_fwd_lock gp_prev_lock = { .slot = 0xFF };
#endif
/* The rears skipped while grouped and not locked (under the core lock;
 * eq_fwd.h, owner ruling 31), and whether the channel tracks a master (the
 * system work queue only, as the channel's other work). */
static struct eq_fwd_skip lst_skip = { .slot = 0xFF };
/* 273 or 8190 counts (eq_fwd.h's pace); on the system work queue only. */
static struct eq_fwd_pace lst_pace;
static uint32_t lst_skips;
/* What the channel heard (`eq gear heard`; the system work queue only).
 * alone: times it was found (again) and then heard LST_ALONE bursts begin with
 * no broadcast and no whole burst, so its slots are not the primary's. */
#define LST_ALONE 3u
static struct {
	uint32_t found, lost, broadcasts, begun, whole, alone, again;
	uint32_t silent;        /* found by a burst the radio stack dropped */
	uint8_t run;            /* bursts begun since found, 0xFF: on the grid */
} lst_n;
static uint8_t up_blk[16];
static bool up_busy;
static bool up_blk1_pending;
static int64_t up_t;
/* An upstream message with no end after this long with the primary heard (a block
 * the radio would not take): the channel closes. Longer than every try of a burst at
 * 8190 counts. A second message before the first one's end would take that end for
 * its own. */
#define UP_STUCK_MS 3000

/* The lock changed: store it (or delete it), and after an unlock (or the
 * skipped rears let go) close the channel, which reopens searching for any
 * rear (lst_open_fn). On the system work queue, as the channel's other
 * work. */
static void lst_lock_fn(struct k_work *w)
{
	struct eq_fwd_lock k;
	bool reopen;
	bool store;
#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
	struct eq_gpair_follow f;
	bool f_store;
#endif

	ARG_UNUSED(w);
	(void)eq_lock();
#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
	f = gp_f;
	f_store = gp_f_store;
	gp_f_store = false;
#endif
	k = lst_lock;
	reopen = lst_unlocked;
	lst_unlocked = false;
	store = lst_store;
	lst_store = false;
	eq_unlock();
#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
	if (f_store) {
		(void)settings_save_one("eq/gfol", &f, sizeof(f));
	}
#endif
	if (store) {
		lst_lock_rc = k.devnum != 0u
				      ? settings_save_one("eq/glst", &k, sizeof(k))
				      : settings_delete("eq/glst");
	}
	if (reopen && lst_period != 0u) {
		(void)radiant_ant_channel_close(LST_CH);
	}
}

static K_WORK_DEFINE(lst_lock_work, lst_lock_fn);

/* Grouped but not locked EQ_FWD_SKIP_MS on: reopen skipping the rear the
 * channel tracks, which is not the member's own (eq_fwd_skip_check(),
 * owner ruling 31). Only a channel opened on the wildcard: a configured or
 * a locked rear is never skipped. On the system work queue. */
static void lst_skip_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(lst_skip_work, lst_skip_fn);

static void lst_skip_fn(struct k_work *w)
{
	enum eq_fwd_skip_do act;
	uint16_t dn = 0u;
	int64_t wait;

	ARG_UNUSED(w);
	if (lst_period == 0u || lst_open_dn != 0u) {
		return;                  /* the reopen starts it again */
	}
	if (lst_tracking) {
		uint8_t type;
		uint8_t tt;

		if (radiant_ant_channel_id_get(LST_CH, &dn, &type, &tt) != 0) {
			dn = 0u;
		}
	}
	(void)eq_lock();
	if (core->window == RADIANT_ACT_WINDOW_APP) {
		/* a rear is about to group: a search now would take the air of
		 * the own beacon, which that rear looks for */
		eq_fwd_skip_start(&lst_skip, eq_now());
	}
	act = eq_fwd_skip_check(&lst_skip, &lst_lock, mem.slot, eq_now(), dn,
				&wait);
	eq_unlock();
	if (act != EQ_FWD_SKIP_NONE) {
		lst_skips++;
		/* reopens with the skipped rears excluded (lst_exclude) */
		if (radiant_ant_channel_close(LST_CH) != 0) {
			(void)k_work_reschedule(&lst_skip_work,
						K_MSEC(EQ_FWD_SKIP_MS));
		}
	} else if (wait >= 0) {
		(void)k_work_reschedule(&lst_skip_work, K_MSEC(wait));
	}
}

/* The channel opened, found a rear or lost it: EQ_FWD_SKIP_MS again. */
static void lst_skip_begin(void)
{
	(void)eq_lock();
	eq_fwd_skip_start(&lst_skip, eq_now());
	eq_unlock();
	(void)k_work_reschedule(&lst_skip_work, K_MSEC(EQ_FWD_SKIP_MS));
}

/* A message from the master: the channel tracks one (again). */
static void lst_found(void)
{
	if (!lst_tracking) {
		lst_n.found++;
		lst_n.run = 0u;
		lst_tracking = true;
		up_t = k_uptime_get();  /* a message held meanwhile goes out now */
		lst_skip_begin();
	}
}

/* It heard a frame outside a burst: the period may change here, which closes
 * the channel and would end a burst half way. */
static void lst_pace_fn(struct k_work *w)
{
	bool standby = radiant_act_standby(&eq_lock()->core);

	ARG_UNUSED(w);
	eq_unlock();
	if (lst_tracking && lst_period == 273u && eq_fwd_pace_off_grid(&lst_pace)) {
		eq_fwd_pace_awake(&lst_pace);
		lst_n.again++;
		lst_want = 273u;
		(void)radiant_ant_channel_close(LST_CH);
		return;
	}
	if (lst_tracking &&
	    eq_fwd_pace_heard(&lst_pace, eq_now(), lst_period == 273u, standby)) {
		lst_follow(273u);
	}
}
/* After the last packet of a burst: once its acknowledgement has gone out.
 * After any other: once no more can be coming (a repeat is 3.7 ms later). */
#define LST_PACE_LAST K_MSEC(3)
#define LST_PACE_MORE K_MSEC(25)
static K_WORK_DELAYABLE_DEFINE(lst_pace_work, lst_pace_fn);

/* A search can find the rear by a burst's first packet and give the app
 * nothing: beside Bluetooth the packet comes too late for its acknowledgement,
 * and the radio stack drops it, but follows the slot it came in. When it was a
 * repeated packet that is no slot of the rear's, and at 8190 counts nothing was
 * heard for 2 s, 8 missed slots (bench 2026-12-23: 4 presses in a row). A burst
 * is a rear awake, so search again at 273. */
static void lst_silent_fn(struct k_work *w)
{
	uint8_t st = 0u;

	if (lst_tracking || lst_period == 0u) {
		return;
	}
	if (radiant_ant_channel_status_get(LST_CH, &st) != 0 ||
	    (st & RADIANT_WIRE_STATUS_CHANNEL_STATE_MASK) !=
		    RADIANT_WIRE_STATUS_TRACKING_CHANNEL) {
		lst_silent = 0u;
	} else if (++lst_silent > 1u) {
		/* twice: a message found with it has had its time to arrive */
		lst_n.silent++;
		eq_fwd_pace_awake(&lst_pace);
		lst_want = 273u;
		(void)radiant_ant_channel_close(LST_CH);
		return;
	}
	(void)k_work_reschedule(k_work_delayable_from_work(w),
				K_MSEC(LST_SILENT_MS));
}

/* The opening channel's exclusion list: the rears skipped, when it searches
 * on the wildcard; none otherwise. */
BUILD_ASSERT(EQ_FWD_SKIP_MAX <= 4u,
	     "a channel's exclusion list holds 4 on either backend");

static void lst_exclude(uint16_t dn)
{
	struct eq_fwd_skip s;
	uint8_t n = 0u;

	(void)eq_lock();
	s = lst_skip;
	eq_unlock();
	lst_tracking = false;
	for (uint8_t i = 0u; dn == 0u && i < s.n; i++) {
		/* [devnum_lo, devnum_hi, device type, trans type], 0 any */
		const uint8_t id[4] = {
			(uint8_t)(s.dn[i] & 0xFFu), (uint8_t)(s.dn[i] >> 8), 0u, 0u,
		};

		if (radiant_ant_id_list_add(LST_CH, id, n) == 0) {
			n++;
		}
	}
	(void)radiant_ant_id_list_config(LST_CH, n, n != 0u ? 1u : 0u);
}

/* The member's slot is now `slot` (under the core lock): a lock learnt under
 * another slot (a regrouping, an ungrouping) is let go, and so are the rears
 * skipped (0xFF: a new grouping, whatever the slot). */
static void lst_member_slot(uint8_t slot)
{
	int64_t now = eq_now();
	bool skipped = eq_fwd_skip_follow(&lst_skip, slot, now);

	skipped = eq_fwd_skip_follow(&lst_skip, mem.slot, now) || skipped;
	eq_lock()->relayed_slot = 0xFFu; /* until a burst comes under it */
	eq_unlock();
	if (eq_fwd_lock_follow(&lst_lock, slot)) {
		lst_unlocked = true;
		lst_store = true;
		(void)k_work_submit(&lst_lock_work);
	} else if (skipped) {
		lst_unlocked = true;     /* the exclusion list goes */
		(void)k_work_submit(&lst_lock_work);
	}
	/* grouped: its own rear has EQ_FWD_SKIP_MS from now */
	(void)k_work_reschedule(&lst_skip_work, K_MSEC(EQ_FWD_SKIP_MS));
}

static int lst_lock_load_cb(const char *key, size_t len,
			    settings_read_cb read_cb, void *cb_arg, void *param)
{
	struct eq_fwd_lock k;

	ARG_UNUSED(key);
	ARG_UNUSED(param);
	if (len == sizeof(k) && read_cb(cb_arg, &k, sizeof(k)) == sizeof(k)) {
		lst_lock = k;
	}
	return 0;
}

/* The primary's coordinator slot, as stored (the app route). */
static __maybe_unused uint8_t coordinator_slot(const struct radiant_act_core *c)
{
	for (uint8_t i = 0; i < c->cfg.table_size; i++) {
		const struct radiant_act_slot *s = &c->slots[i];

		if (s->used && s->role == RADIANT_ACT_ROLE_COORDINATOR &&
		    s->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
			return s->index;
		}
	}
	return 0xFF;
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
/* ── Device 4: grouping by buttons, the front's side (3.6.1) ────────────── */
#define GPAIR_FRONT 1
#include <zephyr/logging/log.h>

LOG_MODULE_DECLARE(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);

/* Under the core lock: whether a primary joined since the last window opened
 * by `eq gear pair`, or one did and its slot is gone again, so that the
 * grouping before it goes on. */
static bool gp_joined;
static bool gp_back;
static uint8_t gp_rev;           /* the table revision last looked at */
static void gp_window_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(gp_window_work, gp_window_fn);

/* The slot followed changed (gp_f): the listening channel lets the rear of the
 * old one go and searches, for any rear or, back at the old grouping, for its
 * own again. Under the core lock. */
static void mem_moved(struct radiant_act_core *c, enum eq_gpair_followed how)
{
	struct eq_fwd_lock was = lst_lock;

	radiant_act_shifting_set_primary_slot(c, gp_f.cur);
	eq_fwd_member_init(&mem, gp_f.cur);
	mem.unlocked = true;
	/* 0xFF: a new grouping, though it may have the old one's index */
	lst_member_slot(0xFFu);
	if (how == EQ_GPAIR_F_JOINED) {
		if (gp_f.prev == 0xFFu) {
			gp_prev_lock.devnum = 0u;
		} else if (was.devnum != 0u && was.slot == gp_f.prev) {
			gp_prev_lock = was;
		}
		lst_store = lst_store && gp_prev_lock.devnum == 0u;
		lst_skip.old = gp_prev_lock.devnum;
	} else {
		if (how == EQ_GPAIR_F_BACK && gp_prev_lock.devnum != 0u &&
		    gp_prev_lock.slot == gp_f.cur) {
			lst_lock = gp_prev_lock;
		}
		gp_prev_lock.devnum = 0u;
		lst_store = true;
	}
	lst_unlocked = true;
	gp_f_store = true;
	(void)k_work_submit(&lst_lock_work);
}

/* A grouping just made (Set Controller Role on the rear's new slot), or a
 * removed one: which slot is the primary's now (eq_gpair_follow()). Only a new
 * one is shown as *joined*. */
static void mem_follow(struct eq_glue *g)
{
	enum eq_gpair_followed how;

	gp_rev = g->core.state_rev;
	how = eq_gpair_follow(&gp_f, &g->core);
	g->followed_lent = eq_gpair_follow_lent(&gp_f, &g->core);
	if (how == EQ_GPAIR_F_SAME) {
		return;
	}
	mem_moved(&g->core, how);
	gp_joined = how == EQ_GPAIR_F_JOINED;
	gp_back = how == EQ_GPAIR_F_BACK;
	if (gp_joined) {
		eq_glue_joined(g, eq_now());
		LOG_INF("gear grouping: joined, the primary's slot is %u", mem.slot);
	} else if (gp_back) {
		LOG_WRN("gear grouping: the new rear gave up, old group kept "
			"(slot %u)", mem.slot);
	} else {
		LOG_INF("gear grouping: no primary");
	}
}

/* The table changed: looked at now, not at the next message of a rear. The
 * listening channel may be searching for an old rear that is not there, and
 * would hear nothing until the new one is followed. */
static void gp_table_fn(struct k_work *w)
{
	struct eq_glue *g = eq_lock();
	bool ended;

	ARG_UNUSED(w);
	mem_follow(g);
	ended = eq_glue_silent_window(g, eq_now());
	eq_unlock();
	if (ended) {
		eq_kick();      /* the slot rate follows now */
		(void)k_work_reschedule(&gp_window_work, K_NO_WAIT);
	}
}

static K_WORK_DEFINE(gp_table_work, gp_table_fn);

/* While the window is open, twice a second: whether a grouping that began in it
 * went silent (owner ruling 112). radiant's event thread only. */
#define GP_LOOK_MS 500u

static bool gp_window_look(void)
{
	static uint32_t t;
	uint32_t now = k_uptime_get_32();

	if (core->window != RADIANT_ACT_WINDOW_APP || now - t < GP_LOOK_MS) {
		return false;
	}
	t = now;
	return true;
}

/* A command under the slot followed, verified: the grouping works, and the one
 * before it is over. Under the core lock. */
static void mem_proven(void)
{
	if (eq_gpair_follow_proven(&gp_f)) {
		gp_prev_lock.devnum = 0u;
		gp_f_store = true;
		(void)k_work_submit(&lst_lock_work);
	}
}

/* `p` ran, verified under its slot's key, while the slot followed was a guess: that
 * rear is the primary. Its channel is the one tracked, so nothing is searched again.
 * Under the core lock. */
static void mem_decided(struct radiant_act_core *c, const struct radiant_act_proc *p)
{
	if (p != NULL && p->has_counter && eq_gpair_follow_use(&gp_f, c, p->slot)) {
		mem.slot = gp_f.cur;    /* what waits to go up stays */
		radiant_act_shifting_set_primary_slot(c, gp_f.cur);
		LOG_INF("gear grouping: the primary's slot is %u, by its command",
			mem.slot);
	}
}

static int gp_f_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			void *cb_arg, void *param)
{
	struct eq_gpair_follow f;

	ARG_UNUSED(key);
	ARG_UNUSED(param);
	if (len == sizeof(f) && read_cb(cb_arg, &f, sizeof(f)) == sizeof(f)) {
		gp_f = f;
	}
	return 0;
}

/* At boot, the table and "eq/glst" restored: the slot followed before, or one
 * whose grouping was made just before the restart. */
static void mem_restore(struct radiant_act_core *c)
{
	(void)settings_load_subtree_direct("eq/gfol", gp_f_load_cb, NULL);
	gp_f_store = eq_gpair_follow(&gp_f, c) != EQ_GPAIR_F_SAME;
	/* several, and none known: the one the rear was last heard on */
	if (lst_lock.devnum != 0u) {
		(void)eq_gpair_follow_use(&gp_f, c, lst_lock.slot);
	}
	eq_lock()->followed_lent = eq_gpair_follow_lent(&gp_f, c);
	eq_unlock();
	gp_rev = c->state_rev;
	if (gp_f.prev != 0xFFu && lst_lock.devnum != 0u &&
	    lst_lock.slot == gp_f.prev) {
		gp_prev_lock = lst_lock;
		lst_lock.devnum = 0u;
		lst_lock.slot = 0xFFu;
	}
	radiant_act_shifting_set_primary_slot(c, gp_f.cur);
	eq_fwd_member_init(&mem, gp_f.cur);
	lst_member_slot(gp_f.cur);
	lst_skip.old = gp_prev_lock.devnum;
	if (gp_f_store) {
		(void)k_work_submit(&lst_lock_work);
	}
}

/* The front's button: its configuration window, for the rear to group; or
 * (`start` false) that window ends. */
static int gp_window(bool start)
{
	struct eq_glue *g = eq_lock();
	int rc = 0;

	if (start) {
		/* RADIANT_ACT_LOCAL: at the component, which confirms stationary */
		rc = radiant_act_open_window(&g->core, eq_now(), RADIANT_ACT_WINDOW_APP,
					     RADIANT_ACT_LOCAL);
		if (rc == 0) {
			gp_joined = false;
			gp_back = false;
			if (lst_skip.n != 0u) {
				/* the rear skipped may be the one to group with (it
				 * was reset): no search for another meanwhile */
				lst_skip.n = 0u;
				eq_fwd_skip_start(&lst_skip, eq_now());
				lst_unlocked = true;
				(void)k_work_submit(&lst_lock_work);
			}
		}
	} else {
		radiant_act_close_window(&g->core, eq_now());
	}
	eq_unlock();
	eq_kick();
	if (start && rc == 0) {
		/* the window, then at most 10 s of a pending slot (28.1.6), and
		 * 2 s for the join after it */
		(void)k_work_reschedule(&gp_window_work,
					K_MSEC(RADIANT_ACT_WINDOW_MS + 12000));
	}
	return rc;
}

static void gp_window_fn(struct k_work *w)
{
	bool joined;
	uint8_t slot;

	ARG_UNUSED(w);
	(void)eq_lock();
	joined = gp_joined;
	slot = mem.slot;
	eq_unlock();
	if (!joined) {
		LOG_WRN("gear grouping: the window ended, no primary joined%s",
			slot != 0xFFu ? ", old group kept" : "");
	}
}
#endif

/* A reset removed every slot (eq_reset.c): no primary, no rear listened to, and
 * nothing of either stored. The listening channel searches for any rear, which
 * is what an ungrouped front does. On the system work queue. */
static int mem_forget(void)
{
	int64_t now = eq_now();
	int rc = 0;

	(void)eq_lock();
#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
	eq_gpair_follow_init(&gp_f);
	gp_rev = core->state_rev;
	gp_f_store = false;             /* deleted below, not stored empty */
	gp_joined = false;
	gp_back = false;
	memset(&gp_prev_lock, 0, sizeof(gp_prev_lock));
	gp_prev_lock.slot = 0xFFu;
#endif
	radiant_act_shifting_set_primary_slot(core, 0xFFu);
	eq_fwd_member_init(&mem, 0xFFu);
	mem.unlocked = true;
	memset(&lst_lock, 0, sizeof(lst_lock));
	lst_lock.slot = 0xFFu;
	eq_fwd_skip_init(&lst_skip, now);
	lst_store = true;
	lst_unlocked = true;
	eq_unlock();
#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
	(void)k_work_cancel_delayable(&gp_window_work);
	rc = settings_delete("eq/gfol");
#endif
	lst_lock_fn(NULL);              /* deletes "eq/glst", opens it again */
	return rc != 0 ? rc : lst_lock_rc;
}

static void mem_done(bool ok)
{
	if (!up_busy) {
		return;
	}
	up_busy = false;
	up_blk1_pending = false;
	(void)eq_lock();
	eq_fwd_member_sent(&mem, ok);
	eq_unlock();
}

/* The reply slot after a message from the primary: what goes up. */
static void mem_reply(void)
{
	struct eq_glue *g;
	uint8_t len = 0;
	bool have;
	int rc;

	if (up_busy) {
		if (k_uptime_get() - up_t > UP_STUCK_MS) {
			up_t = k_uptime_get();
			lst_want = lst_period;
			(void)radiant_ant_channel_close(LST_CH); /* LST_CLOSED ends it */
		}
		return;
	}
	g = eq_lock();
#if defined(GPAIR_FRONT)
	mem_follow(g);
#endif
	mem.unlocked = lst_open_dn == 0u &&
		       eq_fwd_lock_devnum(&lst_lock, mem.slot, 0u) == 0u;
	eq_fwd_member_poll(&mem, &g->core, eq_now());
	have = eq_fwd_member_take(&mem, up_blk, &len);
	eq_unlock();
	if (!have) {
		return;
	}
	if (len == 8u) {
		rc = radiant_ant_acknowledge_message_tx(LST_CH, 8u, up_blk);
	} else {
		rc = radiant_ant_burst_tx(LST_CH, 8u, up_blk,
					  RADIANT_ANT_BURST_SEGMENT_START);
		if (rc == 0 &&
		    radiant_ant_burst_tx(LST_CH, 8u, &up_blk[8],
					 RADIANT_ANT_BURST_SEGMENT_END) != 0) {
			up_blk1_pending = true; /* after NEXT_DATA_BLOCK */
		}
	}
	up_busy = true;
	up_t = k_uptime_get();
	if (rc != 0) {
		mem_done(false);
	}
}

/* Before a burst or a part heard from the rear `dn` (under the core lock). */
static void mem_from(uint16_t dn)
{
	mem.strange = mem.slot != 0xFFu &&
		      (dn == 0u || eq_fwd_lock_devnum(&lst_lock, mem.slot, 0u) != dn);
	mem.unlocked = lst_open_dn == 0u &&
		       eq_fwd_lock_devnum(&lst_lock, mem.slot, 0u) == 0u;
#if defined(GPAIR_FRONT)
	mem.guess = (gp_f.guess & EQ_GPAIR_GUESS_CUR) != 0u;
#endif
}

/* It gave `p`, NULL: nothing (under the core lock). */
static void mem_ran(struct eq_glue *g, const struct radiant_act_proc *p, uint16_t dn)
{
	if (p != NULL) {
		eq_retain();
		eq_kick();
#if defined(GPAIR_FRONT)
		mem_decided(&g->core, p);
		if (p->slot == mem.slot &&
		    !eq_gpair_follow_prev_lent(&gp_f, &g->core)) {
			mem_proven();
		}
#endif
	}
	if (eq_fwd_lock_learn(&lst_lock, mem.slot, p, dn)) {
		eq_fwd_skip_clear(&lst_skip);
		lst_store = true;
		(void)k_work_submit(&lst_lock_work);
	}
	/* the primary hears its answers on its own channel */
	g->relayed_slot = eq_fwd_lock_devnum(&lst_lock, mem.slot, 0u) != 0u
				  ? mem.slot : 0xFFu;
}

static void mem_synced(void)
{
	(void)eq_lock();
	eq_fwd_member_synced(&mem);
	eq_unlock();
}
#endif /* CONFIG_EQUIPMENT_SHIFTING_LINK */

/* The rear to listen to: once grouped, the grouped rear (eq_fwd.h's lock);
 * else CONFIG_EQUIPMENT_SHIFTING_REAR_DEVNUM (0: the first found). */
static uint16_t lst_devnum(void)
{
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
	uint16_t dn;

	(void)eq_lock();
	dn = eq_fwd_lock_devnum(&lst_lock, mem.slot,
				CONFIG_EQUIPMENT_SHIFTING_REAR_DEVNUM);
	eq_unlock();
	return dn;
#else
	return CONFIG_EQUIPMENT_SHIFTING_REAR_DEVNUM;
#endif
}

static void lst_fn(struct k_work *w)
{
	struct lst_ev e;

	ARG_UNUSED(w);
	while (eq_evq_get(&lst_q, &e, K_NO_WAIT) == 0) {
		struct eq_glue *g;
		int count;

		switch (e.what) {
		case LST_CLOSED:
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
			/* the end of a message with the radio comes before the
			 * close: one that still waits has none to come */
			mem_done(false);
			mem_synced();
			eq_fwd_pace_closed(&lst_pace);
#endif
			lst_period = 0;
			(void)k_work_reschedule(&lst_open_work, K_NO_WAIT);
			break;
		case LST_LOST:
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
			mem_synced();
			lst_n.lost++;
			lst_tracking = false;
			eq_fwd_pace_lost(&lst_pace, eq_now(), lst_period == 273u);
			lst_skip_begin();
			lst_search();
#endif
			lst_last_count = -1;
			if (lst_period != 0u && lst_devnum() != lst_open_dn) {
				/* opened before the lock was learnt: the search
				 * goes on for the locked rear only, not for any
				 * rear that happens to transmit page 1 nearby */
				lst_want = RADIANT_ACT_PERIOD_STANDBY;
				(void)radiant_ant_channel_close(LST_CH);
			} else {
				lst_follow(RADIANT_ACT_PERIOD_STANDBY);
			}
			break;
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
		case LST_BURST: {
			struct radiant_act_proc *p;
			uint16_t dn = 0u;

			eq_fwd_pace_burst(&lst_pace, e.seq, e.last != 0u, e.body);
			lst_found();
			if (e.last != 0u) {
				lst_n.whole++;
				lst_n.run = 0xFFu;
			} else if (e.seq == 0u) {
				lst_n.begun++;
				if (lst_n.run < LST_ALONE &&
				    ++lst_n.run == LST_ALONE) {
					lst_n.alone++;
				}
			}
			(void)k_work_reschedule(
				&lst_pace_work,
				e.last != 0u ? LST_PACE_LAST
				: lst_period == 273u && eq_fwd_pace_off_grid(&lst_pace)
					? K_MSEC(EQ_FWD_REPEAT_MS)
					: LST_PACE_MORE);
			if (e.last != 0u) {
				uint8_t type;
				uint8_t tt;

				/* the master tracked, for the lock */
				if (radiant_ant_channel_id_get(LST_CH, &dn, &type,
							       &tt) != 0) {
					dn = 0u;
				}
			}
			g = eq_lock();
#if defined(GPAIR_FRONT)
			mem_follow(g);
#endif
			mem_from(dn);
			p = eq_fwd_member_burst(&mem, &g->core, eq_now(), e.seq,
						e.last != 0u, e.body);
			mem_ran(g, p, dn);
			eq_unlock();
			if (e.last != 0u) {
				mem_reply();
			}
			break;
		}
		case LST_UP_OK:
		case LST_UP_FAIL:
			mem_done(e.what == LST_UP_OK);
			break;
		case LST_UP_NEXT:
			if (up_blk1_pending &&
			    radiant_ant_burst_tx(LST_CH, 8u, &up_blk[8],
						 RADIANT_ANT_BURST_SEGMENT_END) == 0) {
				up_blk1_pending = false;
			}
			break;
#endif
		default:
#if defined(CONFIG_EQUIPMENT_SHIFTING_RELAY)
			if (e.body[0] == EQ_FWD_PAGE) {
				struct radiant_act_proc *p;
				uint16_t dn;
				uint8_t type;
				uint8_t tt;

				eq_fwd_pace_awake(&lst_pace);
				if (radiant_ant_channel_id_get(LST_CH, &dn, &type,
							       &tt) != 0) {
					dn = 0u;
				}
				g = eq_lock();
#if defined(GPAIR_FRONT)
				mem_follow(g);
#endif
				mem_from(dn);
				p = eq_fwd_member_part(&mem, &g->core, eq_now(),
						       e.body);
				if (p != NULL) {
					lst_n.whole++;
					mem_ran(g, p, dn);
				}
				eq_unlock();
			}
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
			if (e.body[0] == RADIANT_ACT_PAGE_STATUS) {
				/* results of commands: not from standby */
				eq_fwd_pace_awake(&lst_pace);
			}
			lst_found();
			lst_n.broadcasts++;
			lst_n.run = 0xFFu;
			eq_fwd_pace_broadcast(&lst_pace);
			if (lst_period == RADIANT_ACT_PERIOD_STANDBY) {
				eq_glue_step_aside(eq_lock(), eq_now());
				eq_unlock();
			}
			lst_pace_fn(NULL);
#endif
			if (e.body[0] != 1u) {
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
				mem_reply();     /* any message: a reply slot */
#endif
				break;           /* only page 1 carries the gear */
			}
			lst_heard++;
			g = eq_lock();
			radiant_act_shifting_hear_member(&g->core, eq_now(), e.body,
							 0);
			eq_unlock();
			count = e.body[6] & 0x0F;
			if (lst_last_count >= 0 && count != lst_last_count) {
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
				eq_fwd_pace_awake(&lst_pace);
#endif
				lst_follow(273u);   /* it shifted: awake */
			}
			lst_last_count = count;
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
			mem_reply();
#endif
			break;
		}
	}
}

static K_WORK_DEFINE(lst_work, lst_fn);

static bool lst_message(const struct radiant_ant_msg *msg)
{
	struct lst_ev e = { 0 };

#if defined(GPAIR_FRONT)
	/* any event: the own beacon gives four a second at least */
	if (core != NULL && (core->state_rev != gp_rev || gp_window_look())) {
		(void)k_work_submit(&gp_table_work);
	}
#endif
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID) {
		if (msg->len < RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE ||
		    msg->data[0] != LST_CH) {
			return false;
		}
		if (msg->data[1] != RADIANT_WIRE_MESG_EVENT_ID) {
			return true;
		}
		if (msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			e.what = LST_CLOSED;
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH) {
			e.what = LST_LOST;
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED) {
			e.what = LST_UP_OK;
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED) {
			e.what = LST_UP_FAIL;
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_NEXT_DATA_BLOCK) {
			e.what = LST_UP_NEXT;
#endif
		} else {
			return true;
		}
	} else if (msg->len >= 9u &&
		   (msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK) == LST_CH) {
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
		if (msg->id == RADIANT_WIRE_MESG_BURST_DATA_ID) {
			e.what = LST_BURST;
			e.seq = (uint8_t)((msg->data[0] >>
					   RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) &
					  RADIANT_WIRE_BURST_HEADER_SEQ_MASK);
			e.last = (msg->data[0] & RADIANT_WIRE_BURST_HEADER_LAST) != 0u;
			memcpy(e.body, &msg->data[1], 8u);
			goto post;
		}
#endif
		if (msg->id != RADIANT_WIRE_MESG_BROADCAST_DATA_ID) {
			return true;
		}
		e.what = LST_PAGE;
		memcpy(e.body, &msg->data[1], 8u);
	} else {
		return false;
	}
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK)
post:
#endif
	(void)eq_evq_put(&lst_q, &e, e.what != LST_PAGE && e.what != LST_BURST);
	(void)k_work_submit(&lst_work);
	return true;
}

static void lst_opened(void)
{
	(void)k_work_reschedule(&lst_open_work, K_NO_WAIT);
}
#endif /* CONFIG_EQUIPMENT_SHIFTING_LISTEN */

/* ── Device 3: the member over RadiANT (CONFIG_EQUIPMENT_SHIFTING_LINK) ── */

#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_REAR)
#define FWD_PRIMARY 1
#include <zephyr/settings/settings.h>
#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

#include "eq_fwd.h"

#define FWD_CH 0u                /* the component's own channel */

/* The member as `eq gear member` gave it ("eq/gfwd"): its device number,
 * the coordinator slot it holds for this primary, the slot's key and the
 * first counter not yet reserved. */
struct fwd_rec {
	uint16_t devnum;
	uint8_t slot;
	uint8_t key[16];
	uint32_t end;
};

struct fwd_up {
	uint8_t len;
	uint8_t data[16];
};

static struct eq_fwd_primary fwd;  /* under the core lock */
static struct fwd_rec fwd_rec;
static bool fwd_have;
static int fwd_store_rc;
/* Under the core lock: the record is a grouping by buttons whose Set Role
 * went unanswered (EQ_GPAIR_UNCONFIRMED, "eq/gver" holds its slot): the
 * link confirms it with the front before it forwards (review finding 04). */
static bool fwd_unverified;
static bool fwd_verify_told;
/* Under the core lock. The slot of the grouping before an unconfirmed one, at
 * the same front (in "eq/gver" too, 0xFF none): it is the grouping again when
 * the new one is not confirmed. */
static uint8_t fwd_prev_slot = 0xFF;
/* Under the core lock: the one of the two that is lent (eq_gpair_old_lent(); the
 * third byte of "eq/gver", 0xFF none). Neither may be the coordinator, so the link
 * sets the role, and the record is never given up. */
static uint8_t fwd_lent_slot = 0xFF;
/* Under the core lock. The rider was told that the grouping failed (fwd_undo()):
 * the old slot is the only one to go on with, and this is how many more times the
 * new one is removed for it when it is still at the front (fwd_undo_step()). */
#define FWD_UNDO_TRIES 3u
static uint8_t fwd_undo_n;
/* Under the core lock: the slots left at the front go first, on its own channel,
 * where it does not hear this one (eq_gpair_after()). */
static bool fwd_waits;
/* The front follows another slot: said, and the other slot tried. */
static bool fwd_taken_told;
static bool fwd_other_tried;
static bool fwd_kept;            /* the last grouping failed, this one stayed */
/* An old slot may be left at this front: when to remove it over the link (0:
 * not), and how many more times to try. */
#define FWD_CLEAN_MS    1000
#define FWD_CLEAN_AGAIN_MS 60000
#define FWD_CLEAN_TRIES 5u
static int64_t fwd_clean_t;
static uint8_t fwd_clean_n;
static bool fwd_away;            /* and one at the front before this one */

static void fwd_clean(int64_t t)
{
	fwd_clean_t = t;
	fwd_clean_n = FWD_CLEAN_TRIES;
}
K_MSGQ_DEFINE(fwd_q, sizeof(struct fwd_up), 8, 4);
static uint32_t fwd_dropped;
/* radiant's event thread only: a tagged page 33 burst being taken */
static uint8_t fwd_buf[16];
static uint8_t fwd_n;
static bool fwd_mine;

/* The controller's counter block, stored before it is used (io.persist);
 * under the core lock, from the eq thread or the shell. */
static int fwd_persist(void *user, uint32_t end)
{
	ARG_UNUSED(user);
	fwd_rec.end = end;
	fwd_store_rc = settings_save_one("eq/gfwd", &fwd_rec, sizeof(fwd_rec));
	return fwd_store_rc;
}

static int fwd_load_cb(const char *key, size_t len, settings_read_cb read_cb,
		       void *cb_arg, void *param)
{
	ARG_UNUSED(key);
	ARG_UNUSED(param);
	if (len == sizeof(fwd_rec) &&
	    read_cb(cb_arg, &fwd_rec, sizeof(fwd_rec)) == sizeof(fwd_rec)) {
		fwd_have = true;
	}
	return 0;
}

/* Under the core lock: the link asks the front to confirm the slot. */
static void fwd_verify(void)
{
	eq_fwd_primary_verify_role(&fwd);
	fwd.vr_room = fwd_lent_slot != 0xFFu && fwd_lent_slot == fwd_rec.slot;
}

/* Under the core lock. */
static void fwd_start(struct radiant_act_core *c)
{
	bool has_kept = fwd.has_kept;
	int64_t kept_t = fwd.kept_t;

	eq_fwd_primary_init(&fwd, fwd_rec.key, fwd_rec.slot, fwd_rec.devnum,
			    fwd_rec.end, fwd_persist, NULL);
	fwd.clock = eq_now;
	/* the channel's slots stay where they are, whoever the member is */
	fwd.has_kept = has_kept;
	fwd.kept_t = kept_t;
	if (fwd_unverified) {
		fwd_verify();
	}
	(void)radiant_act_shifting_attach_member(c, 1, RADIANT_ACT_SHIFTING_FRONT,
						 true, &eq_fwd_link, &fwd);
}

/* What "eq/gver" held at the start. */
enum fwd_ver { FWD_VER_NONE, FWD_VER_OK, FWD_VER_OTHER, FWD_VER_BAD };

static int fwd_ver_load_cb(const char *key, size_t len,
			   settings_read_cb read_cb, void *cb_arg, void *param)
{
	uint8_t v[3] = { 0xFF, 0xFF, 0xFF };
	enum fwd_ver *ver = param;

	ARG_UNUSED(key);
	if (!fwd_have) {
		*ver = FWD_VER_OTHER;
	} else if (len < 1u || len > sizeof(v) ||
		   read_cb(cb_arg, v, len) != (ssize_t)len) {
		/* There is a mark. As a lent slot: its role is asked for, which does
		 * no harm when it has it, and the record is never given up. */
		*ver = FWD_VER_BAD;
		fwd_unverified = true;
		fwd_lent_slot = fwd_rec.slot;
	} else if (v[0] == fwd_rec.slot ||
		   /* one is lent: also when "eq/gfwd" changed to the other just
		    * before the restart */
		   (v[2] != 0xFFu && v[1] == fwd_rec.slot)) {
		*ver = FWD_VER_OK;
		fwd_unverified = true;
		fwd_prev_slot = v[0] == fwd_rec.slot ? v[1] : v[0];
		fwd_lent_slot = v[2];
	} else {
		*ver = FWD_VER_OTHER;
	}
	return 0;
}

/* A record that needs no confirmation (under the core lock). True: "eq/gver" is to
 * be deleted. */
static bool fwd_sure(void)
{
	bool was = fwd_unverified;

	fwd_unverified = false;
	fwd_verify_told = false;
	fwd_prev_slot = 0xFFu;
	fwd_lent_slot = 0xFFu;
	return was;
}

static __maybe_unused void fwd_verified(void)
{
	if (fwd_sure()) {
		(void)settings_delete("eq/gver");
	}
}

/* The grouping goes from RAM, and the member with it. Under the core lock. */
static void fwd_drop(void)
{
	radiant_act_shifting_detach_member(core, 1);
	radiant_act_ctl_destroy(&fwd.ctl);
	memset(&fwd, 0, sizeof(fwd));
	fwd_have = false;
	fwd_unverified = false;
	fwd_verify_told = false;
	fwd_prev_slot = 0xFFu;
	fwd_lent_slot = 0xFFu;
	fwd_clean_t = 0;
	radiant_sec_wipe(&fwd_rec, sizeof(fwd_rec));
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
static void gp_verify_fn(struct k_work *w);
static K_WORK_DEFINE(gp_verify_work, gp_verify_fn);

static bool gp_link_take(int64_t now, uint8_t out[24]);
static bool gp_link_done(int64_t now, bool ok);
static void gp_link_hear(int64_t now, const uint8_t *data, uint8_t len);

static bool fwd_undoes(void)
{
	return fwd_undo_n != 0u && fwd_unverified && fwd_lent_slot == fwd_rec.slot;
}

/* The slots left at this front may go now. Their front is the one that answers. */
static bool fwd_cleans(int64_t now)
{
	return fwd_clean_t != 0 && now >= fwd_clean_t &&
	       (eq_fwd_primary_ready(&fwd) || (fwd_undoes() && fwd.rc_done));
}

/* Something of the link for gp_verify_fn (under the eq thread's calls). */
static bool fwd_asks(int64_t now)
{
	return (fwd_unverified && !fwd_verify_told &&
		eq_fwd_primary_verified(&fwd) != EQ_FWD_VERIFY_PENDING) ||
	       (eq_fwd_primary_taken(&fwd) && !fwd_taken_told) ||
	       fwd.stranger_seen || fwd_cleans(now);
}
#endif

void eq_kind_burst_done(int64_t now, bool ok)
{
#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
	if (gp_link_done(now, ok)) {
		return;
	}
#endif
	eq_fwd_primary_sent(&fwd, now, ok);
}

int32_t eq_kind_burst_wait(int64_t now)
{
	return fwd_have && !IS_ENABLED(CONFIG_EQUIPMENT_SHIFTING_RELAY)
		       ? eq_fwd_primary_wait(&fwd, now) : -1;
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_RELAY)
bool eq_kind_page_take(int64_t now, uint8_t page[8])
{
	bool go = fwd_have && !fwd_waits;
	bool have;

#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
	/* The removal of an old slot goes this way too: a front grouped before may
	 * still follow this channel, and would acknowledge a burst as well. */
	if (go && !eq_fwd_primary_lent(&fwd, now)) {
		uint8_t cmd[24];

		(void)gp_link_done(now, true);
		if (gp_link_take(now, cmd)) {
			(void)eq_fwd_primary_lend(&fwd, now, cmd);
		}
	}
#endif
	have = go && eq_fwd_primary_part(&fwd, now, page);
	/* the parts need the fast slots, for the link's own commands too */
	eq_lock()->fast_until = go && (eq_fwd_primary_busy(&fwd) ||
				       eq_fwd_primary_lent(&fwd, now))
					? now + 500 : 0;
	eq_unlock();
	return have;
}
#endif

bool eq_kind_burst_take(int64_t now, uint8_t out[24])
{
	bool have;

	if (eq_glue_kept(eq_lock(), now)) {
		eq_fwd_primary_standby(&fwd, now);
	}
	eq_unlock();
	if (IS_ENABLED(CONFIG_EQUIPMENT_SHIFTING_RELAY)) {
		ARG_UNUSED(out);
		have = false;           /* eq_kind_page_take() */
	} else {
		have = fwd_have && !fwd_waits && eq_fwd_primary_take(&fwd, now, out);
	}

#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
	if (eq_fwd_primary_ready(&fwd)) {
		fwd_taken_told = false;
		fwd_other_tried = false;
	}
	if (fwd_have && fwd_asks(now)) {
		(void)k_work_submit(&gp_verify_work);
	}
	if (!IS_ENABLED(CONFIG_EQUIPMENT_SHIFTING_RELAY)) {
		have = have || gp_link_take(now, out);
	}
#endif
	return have;
}

static void fwd_fn(struct k_work *w)
{
	struct fwd_up u;

	ARG_UNUSED(w);
	while (k_msgq_get(&fwd_q, &u, K_NO_WAIT) == 0) {
		(void)eq_lock();
		/* not while a grouping holds it (gp_start): a command it
		 * rebuilt would take counters the old slot's own steps, or the
		 * record of that slot, start from */
		if (fwd_have && fwd.ready) {
			eq_fwd_primary_hear(&fwd, eq_now(), u.data, u.len);
#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
			gp_link_hear(eq_now(), u.data, u.len);
#endif
		}
		eq_unlock();
		eq_kick();
	}
}

static K_WORK_DEFINE(fwd_work, fwd_fn);

static void fwd_post(const uint8_t *data, uint8_t len)
{
	struct fwd_up u = { .len = len };

	memcpy(u.data, data, len);
	if (k_msgq_put(&fwd_q, &u, K_NO_WAIT) != 0) {
		fwd_dropped++;
	}
	(void)k_work_submit(&fwd_work);
}

/* The member's answers on the primary's channel: page 48, page 1 and 2 as
 * acknowledged data, the tagged page 33 as a 2-packet burst. A controller's
 * own frames and page 32 bursts go on to the core. */
static bool fwd_message(const struct radiant_ant_msg *msg)
{
	uint8_t seq;

	if (msg->len < 9u ||
	    (msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK) != FWD_CH) {
		return false;
	}
	if (msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
	    msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID) {
		uint8_t page = msg->data[1];

		if (page != RADIANT_ACT_PAGE_STATE && page != 2u &&
		    page != RADIANT_ACT_PAGE_DISCOVERY) {
			return false;
		}
		fwd_post(&msg->data[1], 8u);
		return true;
	}
	if (msg->id != RADIANT_WIRE_MESG_BURST_DATA_ID) {
		return false;
	}
	seq = (uint8_t)((msg->data[0] >> RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) &
			RADIANT_WIRE_BURST_HEADER_SEQ_MASK);
	if (seq == 0u) {
		fwd_mine = msg->data[1] == RADIANT_ACT_PAGE_STATUS;
		fwd_n = 0;
	}
	if (!fwd_mine) {
		return false;
	}
	if (fwd_n < 2u && seq == fwd_n) {
		memcpy(&fwd_buf[8u * fwd_n], &msg->data[1], 8u);
		fwd_n++;
	} else {
		fwd_n = 3u;             /* a packet missing: not this one */
	}
	if ((msg->data[0] & RADIANT_WIRE_BURST_HEADER_LAST) != 0u) {
		if (fwd_n == 2u) {
			fwd_post(fwd_buf, 16u);
		}
		fwd_mine = false;
	}
	return true;
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
/* ── Device 3: grouping by buttons, the rear as the pairer (3.6.1) ──────── */
#define GPAIR_REAR 1
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>

#include "eq_gpair.h"

LOG_MODULE_DECLARE(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);

#define GP_CH      1u            /* the search channel, while grouping */
#define GP_NET     0u            /* the component's network */
#define GP_TICK_MS 100

enum gp_what { GP_PAGE, GP_BURST, GP_SENT, GP_FAILED, GP_NEXT, GP_LOST,
	       GP_CLOSED };

struct gp_ev {
	uint8_t what;
	uint8_t seq;
	uint8_t last;
	uint8_t body[8];
};

EQ_EVQ_DEFINE(gp_q, struct gp_ev, 8);
static struct eq_gpair gp;       /* under the core lock */
static bool gp_paused;           /* under the core lock: fwd held for it */
/* Under the core lock: a slot at this rear's own front is being removed over
 * the link, not the search channel. That one needs the front's fast beacon; the
 * link reaches the front at any time. A press goes before it. */
static bool gp_link;
static bool gp_link_out;         /* the burst out is this one's */
/* Its next burst, made ahead by the gp work item (gp_link_make()): that may store a
 * counter block, and nothing that is asked for every slot may wait for flash. */
static bool gp_link_ready;
static uint8_t gp_link_burst[24];
static uint8_t gp_turn;          /* which other front's slot goes next */
static int gp_store_rc;
static int gp_left_rc;           /* under the core lock: storing "eq/gleft" */
/* The gp work item only. */
static enum eq_gpair_state gp_shown;
static bool gp_cleaning;
static bool gp_open;
static bool gp_closing;
static int gp_rc;
static uint16_t gp_master;       /* the master tracked, 0 not known yet */
static uint16_t gp_target;       /* the one its search is for, 0 any */
static uint8_t gp_in[16];
static uint8_t gp_in_n;
/* The channel stays open this long after a burst was heard on it: its last packet
 * is still to be acknowledged, and the front waits for that. */
#define GP_LINGER_MS 50
static int64_t gp_in_t;
/* gp_out is the radio's from an accepted transmit until its end */
static uint8_t gp_out[24];
static uint8_t gp_next = 3u;
static bool gp_owned;

static int gp_left_flush(void);
static void gp_fn(struct k_work *w);
static K_WORK_DEFINE(gp_work, gp_fn);
static void gp_tick_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(gp_tick_work, gp_tick_fn);

static void gp_tick_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	(void)k_work_submit(&gp_work);
}

static bool gp_message(const struct radiant_ant_msg *msg)
{
	struct gp_ev e = { 0 };

	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID) {
		if (msg->len < RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE ||
		    msg->data[0] != GP_CH) {
			return false;
		}
		if (msg->data[1] != RADIANT_WIRE_MESG_EVENT_ID) {
			return true;
		}
		switch (msg->data[2]) {
		case RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED:
			e.what = GP_SENT;
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED:
			e.what = GP_FAILED;
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_NEXT_DATA_BLOCK:
			e.what = GP_NEXT;
			break;
		case RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH:
			e.what = GP_LOST;
			break;
		case RADIANT_WIRE_EVENT_CHANNEL_CLOSED:
			e.what = GP_CLOSED;
			break;
		default:
			return true;
		}
	} else if (msg->len >= 9u &&
		   (msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK) == GP_CH) {
		if (msg->id == RADIANT_WIRE_MESG_BURST_DATA_ID) {
			e.what = GP_BURST;
			e.seq = (uint8_t)((msg->data[0] >>
					   RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) &
					  RADIANT_WIRE_BURST_HEADER_SEQ_MASK);
			e.last = (msg->data[0] & RADIANT_WIRE_BURST_HEADER_LAST) != 0u;
		} else if (msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
			   msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID) {
			e.what = GP_PAGE;
		} else {
			return true;
		}
		memcpy(e.body, &msg->data[1], 8u);
	} else {
		return false;
	}
	(void)eq_evq_put(&gp_q, &e, e.what != GP_PAGE && e.what != GP_BURST);
	(void)k_work_submit(&gp_work);
	return true;
}

/* Wildcard device number, the gear changer's device type, any transmission
 * type, at the awake slot: a reply slot every 8.3 ms, and the tagged answers
 * of the join, which take one slot each, are heard. Page 60 would be met at
 * 8190 counts too: it is repeated over its step (28.1.1). Proximity and a
 * lowered power (28.1.2). */
static int gp_chan_open(void)
{
	uint16_t ex[EQ_ID_LIST_MAX];
	const uint16_t *list;
	uint16_t target;
	uint8_t n;
	int rc;

	(void)eq_lock();
	/* the front before this grouping, to remove its slot: that one only */
	target = eq_gpair_target(&gp);
	/* the 4 most recent: an older one is refused in gp_heard() */
	n = target == 0u ? eq_gpair_excluded_radio(&gp, &list) : 0u;
	if (n != 0u) {
		memcpy(ex, list, sizeof(ex[0]) * n);
	}
	eq_unlock();
	(void)radiant_ant_channel_unassign(GP_CH);
	rc = radiant_ant_channel_assign(GP_CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE,
					GP_NET, 0u);
	if (rc == 0) {
		rc = radiant_ant_channel_id_set(GP_CH, target,
						RADIANT_ACT_SHIFTING_DEVICE_TYPE,
						0u);
	}
	for (uint8_t i = 0; rc == 0 && i < n; i++) {
		uint8_t id[4] = { (uint8_t)ex[i], (uint8_t)(ex[i] >> 8),
				  RADIANT_ACT_SHIFTING_DEVICE_TYPE, 0u };

		rc = radiant_ant_id_list_add(GP_CH, id, i);
	}
	if (rc == 0 && n != 0u) {
		rc = radiant_ant_id_list_config(GP_CH, n, 1u); /* exclude */
	}
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(GP_CH,
						    RADIANT_ACT_PERIOD_AWAKE);
	}
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	if (rc == 0) {
		rc = radiant_ant_fast_offset_set(GP_CH, true); /* as the front */
	}
#endif
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(GP_CH, EQ_RF_CHANNEL);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_search_timeout_set(GP_CH, 12u); /* 30 s */
	}
	if (rc == 0) {
		/* best effort: a radio that cannot lower its power or filter
		 * by RSSI still groups, only from further away */
		(void)radiant_ant_channel_radio_tx_power_set(
			GP_CH, target == 0u ? CONFIG_EQUIPMENT_SHIFTING_PAIR_TX_LEVEL
					    : 3u, 0u);
		if (target == 0u && CONFIG_EQUIPMENT_SHIFTING_PAIR_PROX_BIN != 0 &&
		    radiant_ant_prox_search_set(
			    GP_CH, CONFIG_EQUIPMENT_SHIFTING_PAIR_PROX_BIN,
			    0u) != 0) {
			LOG_WRN("gear grouping: no proximity search here");
		}
		rc = radiant_ant_channel_open(GP_CH);
	}
	if (rc != 0) {
		(void)radiant_ant_channel_unassign(GP_CH);
		return rc;
	}
	gp_open = true;
	gp_target = target;
	gp_closing = false;
	gp_master = 0u;
	gp_in_n = 0u;
	return 0;
}

static void gp_chan_close(void)
{
	if (radiant_ant_channel_close(GP_CH) == 0) {
		gp_closing = true;
	} else {
		/* a search that timed out is closed already */
		(void)radiant_ant_channel_unassign(GP_CH);
		gp_open = false;
	}
}

/* The end of what gp_out carried. */
static void gp_ended(int64_t now, bool ok)
{
	if (!gp_owned) {
		return;
	}
	gp_owned = false;
	gp_next = 3u;
	(void)eq_lock();
	eq_gpair_sent(&gp, now, ok);
	eq_unlock();
}

static void gp_feed(void)
{
	while (gp_owned && gp_next < 3u) {
		uint8_t seg = gp_next == 2u ? RADIANT_ANT_BURST_SEGMENT_END
					    : RADIANT_ANT_BURST_SEGMENT_CONTINUE;

		if (radiant_ant_burst_tx(GP_CH, 8u, &gp_out[8u * gp_next],
					 seg) != 0) {
			return;  /* the rest after NEXT_DATA_BLOCK */
		}
		gp_next++;
	}
}

static void gp_send(int64_t now, uint8_t len)
{
	int rc;

	if (len == 8u) {
		rc = radiant_ant_acknowledge_message_tx(GP_CH, 8u, gp_out);
	} else {
		rc = radiant_ant_burst_tx(GP_CH, 8u, gp_out,
					  RADIANT_ANT_BURST_SEGMENT_START);
	}
	gp_owned = true;
	gp_next = len == 24u ? 1u : 3u;
	if (rc != 0) {
		gp_owned = false;
		gp_next = 3u;
		(void)eq_lock();
		eq_gpair_refused(&gp, now);
		eq_unlock();
	} else if (len == 24u) {
		gp_feed();
	}
}

/* A message of the master: who it is, then the pairer hears it, and what
 * goes in the reply slot. */
static void gp_heard(int64_t now, const uint8_t *data, uint8_t len)
{
	uint8_t out = 0;
	bool away;
	bool ok;

	if (gp_closing) {
		return;
	}
	if (gp_master == 0u) {
		uint16_t dn;
		uint8_t type;
		uint8_t tt;

		if (radiant_ant_channel_id_get(GP_CH, &dn, &type, &tt) != 0 ||
		    dn == 0u) {
			return;
		}
		(void)eq_lock();
		ok = eq_gpair_candidate(&gp, now, dn);
		eq_unlock();
		if (!ok) {
			gp_chan_close(); /* reopened without it */
			return;
		}
		gp_master = dn;
	}
	(void)eq_lock();
	eq_gpair_hear(&gp, now, gp_master, data, len);
	if (!gp_owned) {
		out = eq_gpair_take(&gp, now, gp_out);
	}
	away = gp.away;
	eq_unlock();
	if (out != 0u && away && gp_left_flush() != 0) {
		out = 0u;       /* no counter that is not stored */
		(void)eq_lock();
		eq_gpair_cancel(&gp);
		eq_unlock();
	}
	if (out != 0u) {
		gp_send(now, out);
	}
}

/* The slots of failed and replaced groupings a front may still hold
 * ("eq/gleft", owner rulings 100 and 102): 1 to EQ_GPAIR_LEFT_MAX records as "eq/gfwd" has them, the
 * oldest first; no key, none. Read when a grouping starts and kept in RAM
 * only while it runs. */
struct gp_left {
	struct eq_gpair_old rec[EQ_GPAIR_LEFT_MAX];
	uint8_t n;
};

static int gp_left_load_cb(const char *key, size_t len,
			   settings_read_cb read_cb, void *cb_arg, void *param)
{
	struct fwd_rec r[EQ_GPAIR_LEFT_MAX];
	struct gp_left *l = param;

	ARG_UNUSED(key);
	if (len != 0u && len <= sizeof(r) && len % sizeof(r[0]) == 0u &&
	    read_cb(cb_arg, r, len) == (ssize_t)len) {
		l->n = (uint8_t)(len / sizeof(r[0]));
		for (uint8_t i = 0; i < l->n; i++) {
			l->rec[i].devnum = r[i].devnum;
			l->rec[i].slot = r[i].slot;
			memcpy(l->rec[i].key, r[i].key, sizeof(r[i].key));
			l->rec[i].end = r[i].end;
		}
	}
	radiant_sec_wipe(r, sizeof(r));
	return 0;
}

/* Under the core lock: records still to be stored (gp_left_flush()), which are the
 * ones that count. */
static struct gp_left gp_left_next;
static bool gp_left_due;
/* Held, and taken before the core lock, by who changes the stored grouping with the
 * core lock let go: the gp work items, against the shell's gp_start() and
 * cmd_member(). So nobody reads a list while a newer one is written, whose counters
 * would be used twice then. */
static K_MUTEX_DEFINE(gp_mutex);

/* The list. `let_go`: without the core lock while it reads, so the radio's slots go
 * on. */
static void gp_left_load(struct gp_left *l, bool let_go)
{
	if (gp_left_due) {
		*l = gp_left_next;
		return;
	}
	memset(l, 0, sizeof(*l));
	if (let_go) {
		eq_unlock();
	}
	(void)settings_load_subtree_direct("eq/gleft", gp_left_load_cb, l);
	if (let_go) {
		(void)eq_lock();
	}
}

static int gp_left_save(const struct eq_gpair_old *left, uint8_t n)
{
	struct fwd_rec r[EQ_GPAIR_LEFT_MAX] = { 0 };
	int rc;

	if (n == 0u) {
		return settings_delete("eq/gleft");
	}
	for (uint8_t i = 0; i < n; i++) {
		r[i].devnum = left[i].devnum;
		r[i].slot = left[i].slot;
		memcpy(r[i].key, left[i].key, sizeof(r[i].key));
		r[i].end = left[i].end;
	}
	rc = settings_save_one("eq/gleft", r, sizeof(r[0]) * n);
	radiant_sec_wipe(r, sizeof(r));
	return rc;
}

/* eq_gpair_persist_left_t of gp_release(); under the core lock. The gp work item
 * stores it, and lets no burst go that needs it before (gp_link_make(),
 * gp_heard()). */
static int gp_left_later(void *user, const struct eq_gpair_old *left, uint8_t n)
{
	ARG_UNUSED(user);
	radiant_sec_wipe(&gp_left_next, sizeof(gp_left_next));
	memcpy(gp_left_next.rec, left, sizeof(left[0]) * n);
	gp_left_next.n = n;
	gp_left_due = true;
	(void)k_work_submit(&gp_work);
	return 0;
}

/* eq_gpair_persist_left_t; under the core lock. */
static int gp_left_store(void *user, const struct eq_gpair_old *left, uint8_t n)
{
	ARG_UNUSED(user);
	gp_left_due = false;
	radiant_sec_wipe(&gp_left_next, sizeof(gp_left_next));
	gp_left_rc = gp_left_save(left, n);
	return gp_left_rc;
}

/* The same with gp_mutex held, and the core lock let go while it writes. */
static int gp_left_write(const struct gp_left *l)
{
	int rc;

	gp_left_due = false;
	radiant_sec_wipe(&gp_left_next, sizeof(gp_left_next));
	eq_unlock();
	rc = gp_left_save(l->rec, l->n);
	(void)eq_lock();
	gp_left_rc = rc;
	return rc;
}

/* The gp work item, without the core lock while it writes: the radio's slots go on.
 * 0, or the error of the store. */
static int gp_left_flush(void)
{
	struct gp_left l;
	int rc = 0;

	(void)k_mutex_lock(&gp_mutex, K_FOREVER);
	(void)eq_lock();
	while (gp_left_due && rc == 0) {
		l = gp_left_next;
		rc = gp_left_write(&l);
	}
	eq_unlock();
	(void)k_mutex_unlock(&gp_mutex);
	radiant_sec_wipe(&l, sizeof(l));
	return rc;
}

static bool gp_left_is(const struct eq_gpair_old *l, const struct fwd_rec *r)
{
	return l->devnum == r->devnum && l->slot == r->slot &&
	       memcmp(l->key, r->key, sizeof(l->key)) == 0;
}

/* `in` replaces the grouping by hand (`eq gear member`). A power loss can
 * leave a grouping in "eq/gleft" too, its end there standing still while the
 * link counts on: the higher end is the one to go on from, for the record
 * coming in and for the one going out. Not 0: that end is not stored, and the
 * record going out must stay. Under the core lock. */
static int gp_left_by_hand(struct fwd_rec *in)
{
	struct gp_left l;
	bool changed = false;
	int rc = 0;

	gp_left_load(&l, false);
	for (uint8_t i = 0; i < l.n; i++) {
		if (fwd_have && gp_left_is(&l.rec[i], &fwd_rec)) {
			l.rec[i].end = MAX(l.rec[i].end,
					   MAX(fwd.ctl.reserved_end, fwd_rec.end));
			changed = true;
		}
		if (gp_left_is(&l.rec[i], in)) {
			in->end = MAX(in->end, l.rec[i].end);
		}
	}
	if (changed) {
		rc = gp_left_store(NULL, l.rec, l.n);
	}
	radiant_sec_wipe(&l, sizeof(l));
	return rc;
}

/* The grouping on `slot` waits for the front to confirm it; `prev` is the slot to
 * go back to: from now on, and what "eq/gver" has for it. Under the core lock. */
static void fwd_mark(uint8_t v[3], uint8_t slot, uint8_t prev)
{
	fwd_unverified = true;
	fwd_verify_told = false;
	fwd_prev_slot = prev;
	v[0] = slot;
	v[1] = prev;
	v[2] = fwd_lent_slot;
}

/* The grouping stored does. */
static int fwd_unsure(uint8_t prev)
{
	uint8_t v[3];

	fwd_mark(v, fwd_rec.slot, prev);
	return settings_save_one("eq/gver", v, sizeof(v));
}

/* The grouping that lent the stored slot failed, and the rider is told: "eq/gver"
 * names no other slot from here on, so a restart does not finish the new one.
 * Under the core lock. */
static void fwd_undo(void)
{
	fwd_undo_n = FWD_UNDO_TRIES;
	fwd_other_tried = false;
	fwd_clean(eq_now() + FWD_CLEAN_MS);
	(void)fwd_unsure(0xFFu);
}

/* eq_gpair.h `lend`, under the core lock: from here on the stored group needs its
 * role back, unless the new one is made. */
static int gp_lend(void *user)
{
	uint8_t was = fwd_lent_slot;
	int rc;

	ARG_UNUSED(user);
	fwd_lent_slot = fwd_rec.slot;
	fwd_undo_n = 0u;
	fwd_other_tried = false;
	rc = fwd_unsure(gp.ctl.slot);
	if (rc != 0) {
		fwd_lent_slot = was;    /* confirmed again: it does no harm */
	}
	return rc;
}

/* The grouping made: what `eq gear member` stores, and forwarding starts
 * on it (under the core lock). Not stored: it runs from RAM, and the first
 * counter block it reserves stores it (fwd_persist). `unconfirmed`: its
 * Set Role went unanswered (EQ_GPAIR_UNCONFIRMED); "eq/gver" says so until
 * the link confirms it. */
static void gp_apply(const struct eq_gpair_old *res, bool unconfirmed)
{
	struct fwd_rec r = {
		.devnum = res->devnum, .slot = res->slot, .end = res->end,
	};
	uint32_t sid;
	bool controlled;
	/* its mark before it, as in fwd_swap(). Not when the old record is in the
	 * same slot of another front, which the mark would then be for. */
	bool first = !fwd_have || fwd_rec.slot != r.slot;

	memcpy(r.key, res->key, sizeof(r.key));
	if (unconfirmed && first) {
		uint8_t v[3];

		fwd_mark(v, r.slot, eq_gpair_prev_slot(&gp));
		(void)settings_save_one("eq/gver", v, sizeof(v));
	}
	gp_store_rc = settings_save_one("eq/gfwd", &r, sizeof(r));
	fwd_rec = r;
	fwd_have = true;
	fwd_kept = false;
	fwd_taken_told = false;
	fwd_other_tried = unconfirmed && fwd_lent_slot == 0xFFu;
	fwd_clean_t = 0;
	if (unconfirmed && !first) {
		(void)fwd_unsure(eq_gpair_prev_slot(&gp));
	} else if (!unconfirmed) {
		fwd_verified();
	}
	fwd_start(core);
	/* The front said its session once, and to a rear that was still
	 * grouping. A confirmed grouping asks for control all the same: the
	 * front learns from it which rear to listen to. */
	if (eq_gpair_session(&gp, &sid, &controlled)) {
		eq_fwd_primary_session(&fwd, sid, controlled && unconfirmed);
	}
	memset(&r, 0, sizeof(r));
}

/* An unconfirmed grouping the front never confirmed in time (owner ruling
 * 41): the record goes, in RAM and stored, and the rear is ungrouped, so
 * the next `eq gear pair` is a first grouping with no old slot to replace.
 * The front may hold the slot all the same: it is a leftover from here on,
 * which that grouping removes (ruling 100). Not 0: the leftover could not be
 * stored, and nothing is cleared, as the record is then all that names the
 * slot. Under the core lock and gp_mutex; it lets the first go while it writes. */
static int fwd_clear(void)
{
	struct eq_gpair_old rec = {
		.devnum = fwd_rec.devnum, .slot = fwd_rec.slot,
		.end = MAX(fwd.ctl.reserved_end, fwd_rec.end),
	};
	struct gp_left l;
	int rc;

	fwd.ready = false;      /* it takes no counter past rec.end meanwhile */
	memcpy(rec.key, fwd_rec.key, sizeof(rec.key));
	gp_left_load(&l, true);
	l.n = eq_gpair_left_put(l.rec, l.n, &rec);
	rc = gp_left_write(&l);
	radiant_sec_wipe(&l, sizeof(l));
	radiant_sec_wipe(&rec, sizeof(rec));
	if (rc != 0) {
		fwd.ready = true;
		return rc;
	}
	fwd_drop();
	eq_unlock();
	rc = settings_delete("eq/gfwd"); /* first: else it looks confirmed */
	(void)settings_delete("eq/gver");
	(void)eq_lock();
	fwd_store_rc = rc;
	return 0;
}

/* The grouping and the record of slot `slot` (0xFF: the newest) at the same
 * front change places: the rear holds both keys, and the front follows one of
 * them. `unsure`: the front is to confirm the one that comes in. False: there
 * is no such record. Under the core lock, which it lets go while it writes, and
 * gp_mutex. The link stands still from the start, and goes on when all is stored. */
static bool fwd_swap(uint8_t slot, bool unsure)
{
	struct eq_gpair_old out = {
		.devnum = fwd_rec.devnum, .slot = fwd_rec.slot,
		.end = MAX(fwd.ctl.reserved_end, fwd_rec.end),
	};
	struct fwd_rec r = { 0 };
	struct eq_gpair_old in;
	struct gp_left l;
	struct gp_left both;
	bool known = fwd.ctl.have_session;
	uint32_t sid = fwd.ctl.session_id;
	uint8_t ver[3];
	int rc;

	fwd.ready = false;
	memcpy(out.key, fwd_rec.key, sizeof(out.key));
	gp_left_load(&l, true);
	both = l;
	if (!eq_gpair_left_take(l.rec, &l.n, out.devnum, slot, &in)) {
		fwd.ready = true;
		radiant_sec_wipe(&l, sizeof(l));
		radiant_sec_wipe(&both, sizeof(both));
		radiant_sec_wipe(&out, sizeof(out));
		return false;
	}
	l.n = eq_gpair_left_put(l.rec, l.n, &out);
	if (both.n < EQ_GPAIR_LEFT_MAX) {
		/* a power loss in between loses neither */
		both.n = eq_gpair_left_put(both.rec, both.n, &out);
		(void)gp_left_write(&both);
	}
	r.devnum = in.devnum;
	r.slot = in.slot;
	r.end = in.end;
	memcpy(r.key, in.key, sizeof(r.key));
	/* the mark of the one that comes in before it, and it before the mark of the
	 * other goes: a power loss leaves none that looks confirmed and is not */
	fwd_mark(ver, r.slot, out.slot);
	eq_unlock();
	if (unsure) {
		(void)settings_save_one("eq/gver", ver, sizeof(ver));
	}
	rc = settings_save_one("eq/gfwd", &r, sizeof(r));
	if (!unsure) {
		(void)settings_delete("eq/gver");
	}
	(void)eq_lock();
	fwd_store_rc = rc;
	(void)gp_left_write(&l);
	fwd_rec = r;
	if (!unsure) {
		(void)fwd_sure();
	}
	fwd_clean(eq_now() + FWD_CLEAN_MS);
	radiant_act_ctl_destroy(&fwd.ctl);
	fwd_start(core);
	if (known) {
		eq_fwd_primary_session(&fwd, sid, false);
	}
	radiant_sec_wipe(&l, sizeof(l));
	radiant_sec_wipe(&both, sizeof(both));
	radiant_sec_wipe(&out, sizeof(out));
	radiant_sec_wipe(&in, sizeof(in));
	radiant_sec_wipe(&r, sizeof(r));
	return true;
}

/* Remove the slots left at this front, or (`here` false) at others, one of
 * which was just heard on this channel. Not while riding: it takes the search
 * channel for some seconds. Under the core lock and gp_mutex; it lets the first go
 * while it reads. */
static bool gp_release(bool here)
{
	bool begun;
	const struct eq_gpair_old cur = {
		.devnum = fwd_rec.devnum, .slot = fwd_rec.slot,
	};
	struct eq_gpair_old c = cur;
	struct gp_left l;
	uint16_t dn = here ? fwd_rec.devnum : 0u;

	if (radiant_act_activity(core) == RADIANT_ACT_ACTIVE &&
	    !(here && fwd_undoes())) {
		fwd_clean_t = here ? eq_now() + FWD_CLEAN_AGAIN_MS : fwd_clean_t;
		return false;
	}
	memcpy(c.key, fwd_rec.key, sizeof(c.key));
	gp_left_load(&l, true);
	/* the newest first, then in turn: the page heard names no front */
	for (uint8_t i = 0; i < l.n && dn == 0u; i++) {
		uint16_t d = l.rec[l.n - 1u - (uint8_t)(gp_turn + i) % l.n].devnum;

		dn = d != fwd_rec.devnum ? d : 0u;
	}
	gp_turn += here ? 0u : 1u;
	begun = dn != 0u && eq_gpair_release(&gp, dn, &c, l.rec, l.n,
					     gp_left_later, NULL);
	if (begun) {
		LOG_INF("gear grouping: removing a slot no longer used at front #%u", dn);
		gp_link = here;
		gp_link_ready = false;
		if (here) {
			eq_gpair_linked(&gp, eq_now(), fwd.ctl.session_id);
		}
		(void)k_work_submit(&gp_work);
	}
	radiant_sec_wipe(&l, sizeof(l));
	radiant_sec_wipe(&c, sizeof(c));
	return begun;
}

static bool gp_link_take(int64_t now, uint8_t out[24])
{
	bool have;

	(void)eq_lock();
	have = gp_link && gp_link_ready && eq_gpair_active(&gp) &&
	       eq_fwd_primary_room(&fwd, now);
	if (have) {
		memcpy(out, gp_link_burst, sizeof(gp_link_burst));
		gp_link_ready = false;
		gp_link_out = true;
	}
	eq_unlock();
	return have;
}

/* The gp work item: the burst for gp_link_take(), when what it needs is stored. */
static void gp_link_make(void)
{
	uint8_t len = 0;
	int rc;

	(void)eq_lock();
	if (gp_link && !gp_link_ready && !gp_link_out && eq_gpair_active(&gp)) {
		len = eq_gpair_take(&gp, eq_now(), gp_link_burst);
		if (len != 0u && len != 24u) {
			eq_gpair_sent(&gp, eq_now(), false); /* page 70: not here */
		}
	}
	eq_unlock();
	rc = gp_left_flush();
	(void)eq_lock();
	if (gp_link && rc != 0) {
		eq_gpair_cancel(&gp);   /* no counter that is not stored */
	} else if (gp_link && len == 24u) {
		gp_link_ready = true;
	}
	eq_unlock();
}

static bool gp_link_done(int64_t now, bool ok)
{
	bool mine;

	(void)eq_lock();
	mine = gp_link_out;
	gp_link_out = false;
	if (mine && gp_link) {
		eq_gpair_sent(&gp, now, ok);
	}
	eq_unlock();
	return mine;
}

/* Under the core lock. */
static void gp_link_hear(int64_t now, const uint8_t *data, uint8_t len)
{
	if (gp_link) {
		eq_gpair_hear(&gp, now, fwd_rec.devnum, data, len);
		(void)k_work_submit(&gp_work); /* the next step at once */
	}
}

/* The front refused this slot: it follows another. When the rear holds a slot
 * of a grouping that failed there, the front may have made that one after all;
 * else another rear has it. Under the core lock; true when it is said. */
static bool fwd_taken(int64_t now)
{
	if (!fwd_other_tried) {
		if (fwd.cmd_t != 0 &&
		    now - fwd.cmd_t <= RADIANT_ACT_SHIFTING_FORWARD_TIMEOUT_MS) {
			return false;   /* the kind still asks for its result */
		}
		fwd_other_tried = true;
		if (fwd_swap(0xFFu, true)) {
			LOG_INF("gear grouping: the front follows another slot: "
				"trying slot %u", fwd_rec.slot);
			return false;
		}
	}
	fwd_taken_told = true;
	return true;
}

/* After fwd_undo() the front has the old slot and does not give it its role: it still
 * has the new one, and follows it when its Set Role ran. That one is removed over the
 * link while the old one is asked on. True when that began. Under the core lock and
 * gp_mutex. */
static bool fwd_undo_step(void)
{
	if (!fwd_undoes() || !fwd.rc_done) {
		return false;
	}
	fwd_undo_n--;
	fwd_clean_t = 0;
	if (!gp_release(true)) {
		return false;
	}
	fwd_verify();
	return true;
}

/* What the link found out: an unconfirmed grouping is confirmed or does not
 * work, the front follows another rear, or an old front was heard. */
static void gp_verify_fn(struct k_work *w)
{
	uint8_t v;
	uint16_t dn;
	uint8_t slot;
	bool timed_out = false;
	bool back = false;
	bool lent;
	bool other = false;
	bool unmark = false;
	int64_t now = eq_now();

	ARG_UNUSED(w);
	(void)k_mutex_lock(&gp_mutex, K_FOREVER);
	(void)eq_lock();
	v = eq_fwd_primary_verified(&fwd);
	dn = fwd_rec.devnum;
	slot = fwd_rec.slot;
	/* a grouping running now replaces it, or restarts the wait: asked again
	 * at the next slot */
	if (!fwd_have || !fwd_asks(now) || eq_gpair_active(&gp) ||
	    eq_gpair_finished(&gp)) {
		eq_unlock();
		(void)k_mutex_unlock(&gp_mutex);
		return;
	}
	if (!fwd_unverified || fwd_verify_told || v == EQ_FWD_VERIFY_PENDING) {
		bool taken = eq_fwd_primary_taken(&fwd) && !fwd_taken_told &&
			     fwd_taken(now);

		if (fwd.stranger_seen) {
			fwd.stranger_seen = false;
			(void)gp_release(false);
		} else if (fwd_undoes()) {
			if (fwd_cleans(now)) {
				(void)fwd_undo_step();
			}
		} else if (fwd_clean_t != 0 && now >= fwd_clean_t) {
			fwd_clean_t = 0;
			if (!gp_release(true) && fwd_away && fwd_clean_t == 0) {
				fwd_away = false;
				(void)gp_release(false);
			}
		}
		eq_unlock();
		(void)k_mutex_unlock(&gp_mutex);
		if (taken) {
			LOG_WRN("gear grouping: front #%u follows another rear "
				"now; group again to take it back", dn);
		}
		return;
	}
	lent = fwd_lent_slot != 0xFFu;
	if (v == EQ_FWD_VERIFY_FAILED && lent) {
		/* The front holds one slot or both, and may be off for long: the
		 * wait has no end, and stores nothing. A front that is heard all
		 * that time and does not take this slot is asked with the other. */
		bool late = eq_fwd_primary_verify_timed_out(&fwd);

		if (!late && fwd_undo_step()) {
			eq_unlock();
			(void)k_mutex_unlock(&gp_mutex);
			return;
		}
		if (!fwd_other_tried &&
		    (!late || (fwd_prev_slot != 0xFFu && fwd.n.heard != 0u &&
			       now - fwd.heard_t < EQ_FWD_VERIFY_QUIET_MS))) {
			other = fwd_swap(fwd_prev_slot, true);
		}
		if (late && !other) {
			fwd_verify();
			eq_unlock();
			(void)k_mutex_unlock(&gp_mutex);
			LOG_WRN("gear grouping: not grouped, front #%u does not "
				"answer: when it is near and this goes on, group "
				"again", dn);
			return;
		}
		fwd_other_tried = true;
		fwd_verify_told = !other;       /* kept: tried again at boot */
	} else if (v == EQ_FWD_VERIFY_FAILED && fwd_prev_slot != 0xFFu &&
	    fwd_swap(fwd_prev_slot, false)) {
		fwd_kept = true;
		fwd_other_tried = true; /* not back and forth */
		back = true;
	} else if (v == EQ_FWD_VERIFY_FAILED &&
		   eq_fwd_primary_verify_timed_out(&fwd)) {
		timed_out = fwd_clear() == 0;
		fwd_verify_told = !timed_out;
	} else if (v == EQ_FWD_VERIFY_FAILED) {
		fwd_verify_told = true;  /* kept: verified again at boot */
	} else {
		fwd_kept = lent && fwd_lent_slot == fwd_rec.slot;
		unmark = fwd_sure();    /* after a power loss it is asked again */
		fwd_clean(now);
	}
	eq_unlock();
	if (unmark) {
		(void)settings_delete("eq/gver");
	}
	(void)k_mutex_unlock(&gp_mutex);
	if (other) {
		LOG_WRN("gear grouping: the front did not take slot %u: trying slot %u",
			slot, fwd_rec.slot);
	} else if (lent && v == EQ_FWD_VERIFY_FAILED) {
		LOG_ERR("gear grouping: the gear changers are NOT grouped any more: "
			"group them again");
	} else if (back) {
		LOG_ERR("gear grouping: failed, the front did not confirm slot %u: "
			"old group kept (slot %u)", slot, fwd_rec.slot);
	} else if (timed_out) {
		LOG_ERR("gear grouping: the front did not confirm slot %u in "
			"time: the pairing must be repeated (record cleared)",
			slot);
	} else if (v == EQ_FWD_VERIFY_FAILED) {
		LOG_ERR("gear grouping: the front did not confirm slot %u: "
			"the pairing must be repeated", slot);
	} else {
		LOG_INF("gear grouping: confirmed, member #%u slot %u", dn, slot);
	}
}

static void gp_step(int64_t now)
{
	struct eq_gpair_old res;
	enum eq_gpair_state st;
	bool active;
	bool reopen;
	bool was_quiet;
	bool cleaning;
	bool lingers;
	bool kept_old;
	bool lent;
	bool was_link = false;
	uint8_t removed;
	uint8_t kept;

	(void)eq_lock();
	st = eq_gpair_tick(&gp, now);
	if ((st == EQ_GPAIR_GROUPED || st == EQ_GPAIR_UNCONFIRMED) &&
	    eq_gpair_result(&gp, &res)) {
		gp_paused = false;
		gp_apply(&res, st == EQ_GPAIR_UNCONFIRMED);
		if (gp_store_rc == 0) {
			/* else a reboot loses the grouping: its slot is then
			 * a leftover */
			eq_gpair_kept(&gp);
		}
		if (st == EQ_GPAIR_GROUPED) {
			/* The old slot goes now, while the front answers here;
			 * at another front only once the link works: that takes
			 * air, and the rider waits for the link */
#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
			if ((gp.test & EQ_GPAIR_TEST_OLD) == 0u)
#endif
			{
				fwd_away = gp.old_kept &&
					   gp.old_rec.devnum != fwd_rec.devnum;
				gp_turn = 0;
			}
		}
		fwd_waits = eq_gpair_after(&gp);
		if (!fwd_waits && st == EQ_GPAIR_GROUPED) {
			fwd_clean(now + FWD_CLEAN_MS);
		}
		memset(&res, 0, sizeof(res));
	} else if (!eq_gpair_running(&gp) && gp_paused) {
		/* the old grouping goes on, from the end its record holds: the
		 * old slot's own steps may have used counters past the RAM
		 * counter of fwd, and stored their block there (fwd_persist) */
		gp_paused = false;
		if (fwd_have && fwd_lent_slot == fwd_rec.slot) {
			fwd_undo();
		}
		/* a lent slot gets its role back first (fwd_start()) */
		fwd_kept = fwd_have && fwd_lent_slot == 0xFFu;
		if (fwd_have) {
			bool known = fwd.ctl.have_session;
			uint32_t sid = fwd.ctl.session_id;

			fwd_start(core);
			if (known) {
				/* the front does not say it again soon */
				eq_fwd_primary_session(&fwd, sid, false);
			}
		}
	}
	active = eq_gpair_active(&gp);
	fwd_waits = fwd_waits && active;
	if (gp_link) {
		was_link = true;
		gp_link = active;
		active = false;         /* no channel, and no quiet */
	}
	if (!eq_gpair_active(&gp) && gp_cleaning) {
		/* what it did not reach at this front goes over the link */
		if (!was_link) {
			fwd_clean(now + FWD_CLEAN_MS);
		} else if (fwd_clean_n > 1u) {
			fwd_clean_n--;
			fwd_clean_t = now + FWD_CLEAN_AGAIN_MS;
		}
	}
	/* Its own slots at 120 Hz take the air its search channel needs: at
	 * the standby rate while it groups, and as before when it ends, however
	 * it ends (3.6.1). The result is shown at once, and the clean-up takes at
	 * most EQ_GPAIR_CLEAN_MS more (ruling 100), EQ_GPAIR_OTHER_MS at a front
	 * it was grouped with before. */
	lingers = !active && gp_open && !gp_closing && now - gp_in_t < GP_LINGER_MS;
	active = active || lingers;
	fwd_waits = fwd_waits || lingers;
	was_quiet = core->quiet;
	radiant_act_set_quiet(core, now, active);
	/* the pairer dropped its candidate (28.1.2), or the clean-up goes on at
	 * another front, or it still searches for one that no longer matters */
	reopen = !lingers &&
		 (gp_master == 0u ? eq_gpair_target(&gp) != gp_target :
		  eq_gpair_searching(&gp) ||
		  (eq_gpair_target(&gp) != 0u && eq_gpair_target(&gp) != gp_master));
	kept_old = fwd_kept;
	lent = fwd_lent_slot != 0xFFu;
	cleaning = gp.cleaning;
	removed = gp.n_removed;
	kept = gp.n_kept;
	eq_unlock();
	if (was_quiet != active) {
		eq_kick();      /* the slot rate follows now, not at a tick */
	}
	if (st != gp_shown) {
		gp_shown = st;
		if (st == EQ_GPAIR_GROUPED) {
			LOG_INF("gear grouping: grouped, member #%u slot %u "
				"(store %d)", fwd_rec.devnum, fwd_rec.slot,
				gp_store_rc);
		} else if (st == EQ_GPAIR_UNCONFIRMED) {
			LOG_WRN("gear grouping: member #%u slot %u, %s",
				fwd_rec.devnum, fwd_rec.slot,
				eq_gpair_state_name(st));
		} else if (!eq_gpair_running(&gp) && lent) {
			LOG_WRN("gear grouping: %s, and the front has to take the "
				"old group back: no front shifts until then",
				eq_gpair_state_name(st));
		} else if (!eq_gpair_running(&gp) && kept_old) {
			LOG_WRN("gear grouping: %s, old group kept: member #%u "
				"slot %u", eq_gpair_state_name(st),
				fwd_rec.devnum, fwd_rec.slot);
		} else {
			LOG_INF("gear grouping: %s", eq_gpair_state_name(st));
		}
	}
	if (gp_cleaning && !cleaning && (!active || lingers)) {
		LOG_INF("gear grouping: cleaned up, %u slot%s removed, %u kept "
			"for the next grouping (store %d)", removed,
			removed == 1u ? "" : "s", kept, gp_left_rc);
	}
	gp_cleaning = cleaning;
	if (active) {
		if (reopen && gp_open && !gp_closing) {
			gp_chan_close();
		} else if (!gp_open) {
			gp_rc = gp_chan_open();
		}
		(void)k_work_reschedule(&gp_tick_work,
					K_MSEC(lingers ? GP_LINGER_MS : GP_TICK_MS));
	} else {
		if (gp_open && !gp_closing) {
			gp_chan_close();
		}
		if (cleaning) {         /* over the link */
			(void)k_work_reschedule(&gp_tick_work, K_MSEC(GP_TICK_MS));
		}
	}
}

static void gp_fn(struct k_work *w)
{
	struct gp_ev e;

	ARG_UNUSED(w);
	while (eq_evq_get(&gp_q, &e, K_NO_WAIT) == 0) {
		int64_t now = eq_now();

		switch (e.what) {
		case GP_PAGE:
			gp_heard(now, e.body, 8u);
			break;
		case GP_BURST:
			/* a tagged page and its tag packet (14.3) */
			if (e.seq == 0u) {
				gp_in_n = 0u;
			}
			if (gp_in_n < 2u && e.seq == gp_in_n) {
				memcpy(&gp_in[8u * gp_in_n], e.body, 8u);
				gp_in_n++;
			} else {
				gp_in_n = 3u;
			}
			if (e.last != 0u) {
				gp_in_t = now;
				if (gp_in_n == 2u) {
					gp_heard(now, gp_in, 16u);
				}
				gp_in_n = 0u;
			}
			break;
		case GP_SENT:
		case GP_FAILED:
			gp_ended(now, e.what == GP_SENT);
			break;
		case GP_NEXT:
			gp_feed();
			break;
		case GP_LOST:
			gp_master = 0u;         /* who it finds next is asked */
			break;
		case GP_CLOSED:
			(void)radiant_ant_channel_unassign(GP_CH);
			gp_open = false;
			gp_closing = false;
			gp_master = 0u;
			gp_ended(now, false);   /* whatever was out is lost */
			break;
		default:
			break;
		}
	}
	gp_step(eq_now());
	gp_link_make();
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
static uint8_t gp_test;         /* EQ_GPAIR_TEST_*, for the next one */
#endif

/* The rear's short press and `eq gear pair`: confirm stationary, hold the old
 * grouping's link, close a window open here, and start. */
static int gp_start(void)
{
	struct eq_gpair_old old;
	struct gp_left left;
	uint8_t scalar[32];
	struct eq_glue *g;
	int64_t now;
	int rc;

	if (sys_csrand_get(scalar, sizeof(scalar)) != 0) {
		return -EIO;
	}
	(void)k_mutex_lock(&gp_mutex, K_FOREVER);
	g = eq_lock();
	/* a clean-up still going on gives way: what it had left is stored; a
	 * grouping made and not applied yet (gp_step) does not */
	if (eq_gpair_running(&gp) || eq_gpair_finished(&gp) || g->core.windows_held) {
		rc = g->core.windows_held ? -EIO : -EALREADY;
		eq_unlock();
		(void)k_mutex_unlock(&gp_mutex);
		radiant_sec_wipe(scalar, sizeof(scalar));
		return rc;
	}
	now = eq_now();
	radiant_act_confirm_stationary(&g->core, now);
	fwd_kept = false;
	fwd_waits = false;
	gp_link = false;
	gp_link_ready = false;
	if (fwd_have) {
		/* its controller stops; the old slot's own counters go on
		 * from where it stopped */
		old.devnum = fwd_rec.devnum;
		old.slot = fwd_rec.slot;
		memcpy(old.key, fwd_rec.key, sizeof(old.key));
		old.end = fwd.ctl.reserved_end > fwd_rec.end
				  ? fwd.ctl.reserved_end
				  : fwd_rec.end;
		fwd.ready = false;
		gp_paused = true;
	}
	rc = eq_gpair_start(&gp, now, scalar, radiant_act_activity(&g->core),
			    fwd_have ? &old : NULL, fwd_persist, NULL);
	if (rc == 0) {
		/* with one for a remote open here, 2 of 3 groupings failed (bench,
		 * 2026-12-23) */
		radiant_act_close_window(&g->core, now);
		gp_left_load(&left, false);
		eq_gpair_leftovers(&gp, left.rec, left.n, gp_left_store, NULL);
		radiant_sec_wipe(&left, sizeof(left));
		gp.lend = gp_lend;
		if (fwd_unverified) {
			eq_gpair_keep(&gp, fwd_prev_slot); /* the front may follow it */
		}
#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
		gp.test = gp_test;
		gp_test = 0u;
#endif
	}
	if (rc != 0 && gp_paused) {
		gp_paused = false;
		fwd.ready = true;
		fwd_kept = fwd_lent_slot == 0xFFu;
	}
	eq_unlock();
	(void)k_mutex_unlock(&gp_mutex);
	memset(&old, 0, sizeof(old));
	radiant_sec_wipe(scalar, sizeof(scalar));
	eq_kick();
	(void)k_work_submit(&gp_work);
	return rc;
}

/* The rear's short press: group, or stop a grouping as `eq gear pair stop` does. */
static int gp_button(bool start)
{
	if (start) {
		return gp_start();
	}
	(void)eq_lock();
	eq_gpair_cancel(&gp);
	eq_unlock();
	(void)k_work_submit(&gp_work);
	return 0;
}

static bool gp_busy(void)
{
	bool busy;

	(void)eq_lock();
	busy = eq_gpair_running(&gp);
	eq_unlock();
	return busy;
}
#endif /* CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR */

/* A reset (eq_reset.c): a grouping under way ends where it is, the group and the
 * slots left at other fronts are forgotten, and so are their stored records. The
 * front keeps the slot it gave this rear: nobody has its key any more, and it
 * goes with a reset there or an app. On the system work queue, as all channel
 * work of the grouping. */
static int fwd_forget(void)
{
	int rc;
	int rc2;

#if defined(GPAIR_REAR)
	(void)k_mutex_lock(&gp_mutex, K_FOREVER);
#endif
	(void)eq_lock();
#if defined(GPAIR_REAR)
	eq_gpair_wipe(&gp);
	radiant_sec_wipe(&gp, sizeof(gp));      /* idle */
	gp_paused = false;
	gp_link = false;
	gp_link_ready = false;
	gp_left_due = false;
	radiant_sec_wipe(&gp_left_next, sizeof(gp_left_next));
	radiant_sec_wipe(gp_link_burst, sizeof(gp_link_burst));
	gp_cleaning = false;
	fwd_undo_n = 0u;
	fwd_waits = false;
	fwd_taken_told = false;
	fwd_other_tried = false;
	fwd_kept = false;
	fwd_away = false;
#endif
	fwd_drop();
	eq_unlock();
	rc = settings_delete("eq/gfwd");        /* first: else it looks confirmed */
	rc2 = settings_delete("eq/gver");
	rc = rc != 0 ? rc : rc2;
#if defined(GPAIR_REAR)
	rc2 = settings_delete("eq/gleft");
	rc = rc != 0 ? rc : rc2;
	(void)k_mutex_unlock(&gp_mutex);
	(void)k_work_submit(&gp_work);          /* closes the search channel */
#endif
	return rc;
}
#endif /* CONFIG_EQUIPMENT_SHIFTING_LINK && CONFIG_EQUIPMENT_SHIFTING_REAR */

/* ── The stock 0x22 leader (CONFIG_EQUIPMENT_SHIFTING_LEADER, section 9) ── */

#if defined(CONFIG_EQUIPMENT_SHIFTING_LEADER)
#include <radiant/radiant_ant.h>
#include <radiant/radiant_profile_shift.h>
#include <radiant/radiant_wire.h>

#define LDR_CH  2u
#define LDR_NET 0u               /* the component's network (ANT+ key) */
/* The member's pages older than this read unknown on page 1. */
#define LDR_MEMBER_STALE_MS 3000

enum ldr_what { LDR_OPEN, LDR_SLOT, LDR_RX, LDR_CLOSED };

struct ldr_ev {
	uint8_t what;
	union {
		uint8_t body[8];
		int64_t t;      /* LDR_SLOT, LDR_CLOSED: when */
	};
};

EQ_EVQ_DEFINE(ldr_q, struct ldr_ev, 8);
static struct radiant_profile_shift ldr;  /* the ldr work item only */
static uint32_t ldr_events_seen;
static int ldr_rc = -EAGAIN;
static bool ldr_ready;           /* the profile is set up */
static bool ldr_moving;          /* closed to open elsewhere (ldr_move) */
static uint32_t ldr_moves;
static uint32_t ldr_slots;

/* The leader's fields from the gear changer now, under the core lock, and
 * its auxiliary input events since the last call. */
static void ldr_update(void)
{
	struct radiant_act_shifting_leader l;
	struct radiant_profile_shift_status st = { 0 };
	struct radiant_profile_shift_trim tr = { 0 };
	uint8_t ev_type[RADIANT_ACT_EVENT_RING];
	uint8_t ev_id[RADIANT_ACT_EVENT_RING];
	const uint8_t *mp1 = NULL;
	const uint8_t *mp2 = NULL;
	struct eq_glue *g;
	uint8_t nev = 0;
	uint32_t fresh;

	g = eq_lock();
#if defined(FWD_PRIMARY)
	if (fwd_have) {
		eq_fwd_primary_member_pages(&fwd, eq_now(), LDR_MEMBER_STALE_MS,
					    &mp1, &mp2);
	}
#elif defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
	uint8_t sp1[8];
	struct radiant_act_shifting_p1 f = {
		.gear = front.gear, .requested_gear = 0xFF, .gear_count = 2,
	};

	if (front.reachable) {
		radiant_act_shifting_p1_encode(&f, sp1);
		mp1 = sp1;
	}
#endif
	radiant_act_shifting_leader(&g->core, mp1, mp2, &l);
	fresh = g->core.events_total - ldr_events_seen;
	ldr_events_seen = g->core.events_total;
	if (fresh > g->core.ring_n) {
		fresh = g->core.ring_n;
	}
	for (uint32_t i = g->core.ring_n - fresh; i < g->core.ring_n; i++) {
		const uint8_t *e = g->core.ring[(g->core.ring_head + i) %
						RADIANT_ACT_EVENT_RING];

		if (radiant_act_shifting_leader_event(e, &ev_type[nev],
						      &ev_id[nev])) {
			nev++;
		}
	}
	eq_unlock();

	st.gear_rear = l.gear_rear;
	st.gear_front = l.gear_front;
	st.total_rear = l.total_rear;
	st.total_front = l.total_front;
	st.invalid_in_rear = l.invalid_in_rear;
	st.invalid_out_rear = l.invalid_out_rear;
	st.invalid_in_front = l.invalid_in_front;
	st.invalid_out_front = l.invalid_out_front;
	st.fail_rear = l.fail_rear;
	st.fail_front = l.fail_front;
	(void)radiant_profile_shift_set_status(&ldr, &st);
	if (l.trim && ldr.cfg.trim) {
		tr.max_rear = l.max_rear;
		tr.max_front = l.max_front;
		tr.trim_rear = l.trim_rear;
		tr.trim_front = l.trim_front;
		(void)radiant_profile_shift_set_trim(&ldr, &tr);
	}
	for (uint8_t i = 0; i < nev; i++) {
		(void)radiant_profile_shift_add_event(&ldr, ev_type[i], ev_id[i]);
	}
}

static void ldr_send(void)
{
	uint8_t body[8];

	ldr_update();
	(void)radiant_profile_shift_next(&ldr, body);
	if (radiant_ant_broadcast_message_tx(LDR_CH, 8u, body) == 0) {
		ldr_slots++;
	}
}

static int ldr_profile(void)
{
	struct radiant_profile_shift_cfg cfg = {
		.api_level = 1,
		.events = true,
		.functions = false,
		.trim = gc.cfg.trim_steps != 0u,
		.n_components = 1,
	};
	int rc;

	/* OWNER-PENDING: one component, this gear changer (a hub has no entry
	 * in Table 21: *system*); the member's identity is not heard, so it
	 * is not listed. */
	cfg.comp[0].component_id =
		gc.cfg.type == RADIANT_ACT_SHIFTING_REAR
			? RADIANT_PROFILE_SHIFT_COMP_REAR_DERAILLEUR
			: RADIANT_PROFILE_SHIFT_COMP_SYSTEM;
	cfg.comp[0].id = (struct radiant_profile_common_id){
		.hw_revision = 1,
		.manufacturer_id = 255,  /* the development ID */
		.model_number = RADIANT_ACT_SHIFTING_DEVICE_TYPE,
		.sw_revision_main = 1,
		.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8,
		.serial_number = eq_devnum(),
	};
	rc = radiant_profile_shift_init(&ldr, &cfg);
	if (rc == 0) {
		(void)eq_lock();
		ldr_events_seen = core->events_total;
		eq_unlock();
		ldr_ready = true;
	}
	return rc;
}

static int ldr_open(void)
{
	int rc = ldr_ready ? 0 : ldr_profile();

	if (rc == 0) {
		(void)radiant_ant_channel_unassign(LDR_CH);
		rc = radiant_ant_channel_assign(LDR_CH,
						RADIANT_WIRE_CHANNEL_TYPE_MASTER,
						LDR_NET, 0u);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_id_set(LDR_CH, eq_devnum(),
						RADIANT_PROFILE_SHIFT_DEVICE_TYPE,
						RADIANT_PROFILE_SHIFT_TRANS_TYPE);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(LDR_CH,
						    RADIANT_PROFILE_SHIFT_PERIOD);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(LDR_CH,
							RADIANT_PROFILE_SHIFT_RF_FREQ);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_open(LDR_CH);
	}
	if (rc == 0) {
		ldr_send();     /* the first payload once it is open */
	}
	return rc;
}

static void ldr_retry_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(ldr_retry_work, ldr_retry_fn);

/* The beacon went out at `t`, or its channel closed then. One that drifted
 * beside this gear changer's own standby beacon is closed and opened again
 * clear of it: a master's first slot comes one period after its open, so the
 * time of the open is its place. Its observers search once. */
static void ldr_move(int64_t t, bool closed)
{
#if defined(FWD_PRIMARY)
	int32_t wait;

	(void)eq_lock();
	wait = fwd_have ? eq_fwd_primary_other(&fwd, t) : -1;
	eq_unlock();
	if (closed) {
		wait = MAX(wait - (int32_t)(eq_now() - t), 0);
		(void)k_work_reschedule(&ldr_retry_work, K_MSEC(wait));
	} else if (wait >= 0 && !ldr_moving &&
		   radiant_ant_channel_close(LDR_CH) == 0) {
		ldr_moving = true;
		ldr_moves++;
		/* if its CHANNEL_CLOSED is lost */
		(void)k_work_reschedule(&ldr_retry_work, K_SECONDS(5));
	}
#else
	ARG_UNUSED(t);
	ARG_UNUSED(closed);
#endif
}

static void ldr_fn(struct k_work *w)
{
	struct ldr_ev e;

	ARG_UNUSED(w);
	while (eq_evq_get(&ldr_q, &e, K_NO_WAIT) == 0) {
		switch (e.what) {
		case LDR_OPEN:
			ldr_moving = false;
			ldr_rc = ldr_open();
			if (ldr_rc != 0) {
				(void)k_work_reschedule(&ldr_retry_work,
							K_SECONDS(5));
			}
			break;
		case LDR_SLOT:
			if (ldr_rc == 0 && !ldr_moving) {
				ldr_send();
				ldr_move(e.t, false);
			}
			break;
		case LDR_CLOSED:
			if (ldr_moving) {
				ldr_move(e.t, true);
			}
			break;
		default:
			if (ldr_rc == 0) {
				(void)radiant_profile_shift_rx(&ldr, e.body);
			}
			break;
		}
	}
}

static K_WORK_DEFINE(ldr_work, ldr_fn);

static void ldr_post(const struct ldr_ev *e)
{
	(void)eq_evq_put(&ldr_q, e, e->what == LDR_OPEN || e->what == LDR_CLOSED);
	(void)k_work_submit(&ldr_work);
}

static void ldr_retry_fn(struct k_work *w)
{
	struct ldr_ev e = { .what = LDR_OPEN };

	ARG_UNUSED(w);
	ldr_post(&e);
}

static bool ldr_message(const struct radiant_ant_msg *msg)
{
	struct ldr_ev e = { 0 };

	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID) {
		if (msg->len < RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE ||
		    msg->data[0] != LDR_CH) {
			return false;
		}
		if (msg->data[1] == RADIANT_WIRE_MESG_EVENT_ID &&
		    (msg->data[2] == RADIANT_WIRE_EVENT_TX ||
		     msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_CLOSED)) {
			e.what = msg->data[2] == RADIANT_WIRE_EVENT_TX ? LDR_SLOT
								       : LDR_CLOSED;
			e.t = eq_now();
			ldr_post(&e);
		}
		return true;
	}
	if (msg->len < 9u ||
	    (msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK) != LDR_CH) {
		return false;
	}
	if (msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
	    msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID) {
		e.what = LDR_RX;
		memcpy(e.body, &msg->data[1], 8u);
		ldr_post(&e);
	}
	return true;
}
#endif /* CONFIG_EQUIPMENT_SHIFTING_LEADER */

#if defined(CONFIG_EQUIPMENT_SHIFTING_LISTEN) || defined(FWD_PRIMARY) || \
	defined(CONFIG_EQUIPMENT_SHIFTING_LEADER)
static bool ant_message(const struct radiant_ant_msg *msg)
{
#if defined(CONFIG_EQUIPMENT_SHIFTING_LISTEN)
	if (lst_message(msg)) {
		return true;
	}
#endif
#if defined(FWD_PRIMARY)
	if (fwd_message(msg)) {
		return true;
	}
#endif
#if defined(GPAIR_REAR)
	if (gp_message(msg)) {
		return true;
	}
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LEADER)
	if (ldr_message(msg)) {
		return true;
	}
#endif
	return false;
}

static void ant_opened(void)
{
#if defined(FWD_PRIMARY)
	/* the member listens to the standby beacon, and the 0x22 leader keeps
	 * clear of it: the same slots each time */
	eq_lock()->keeps_slot = true;
	eq_unlock();
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
	/* the primary's commands come on its own channel */
	eq_lock()->coordinator_elsewhere = true;
	eq_unlock();
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LISTEN)
	lst_opened();
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LEADER)
	{
		struct ldr_ev e = { .what = LDR_OPEN };

		ldr_post(&e);
	}
#endif
}
#define GC_ANT_OPENED  ant_opened
#define GC_ANT_MESSAGE ant_message
#else
#define GC_ANT_OPENED  NULL
#define GC_ANT_MESSAGE NULL
#endif

#if defined(CONFIG_EQUIPMENT_BLE)
#include <radiant/radiant_ble_ecomp.h>

/* Read under the service's lock, which is the app's core lock. */
static int ble_data(void *user, uint8_t which, uint8_t *out, size_t cap)
{
	ARG_UNUSED(user);
	if (which != 0u || core == NULL) {
		return 0;
	}
	return radiant_act_shifting_data(core, out, cap);
}

static const struct radiant_ble_ecomp_kind gc_ble = { .data = ble_data };

/* Gear Changer Data notified when it changed: the kind's notify hook (under
 * the core lock) schedules this; it reads the value under the lock and
 * notifies outside it, at most every CONFIG_EQUIPMENT_SHIFTING_DATA_MS. */
static void data_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(data_work, data_fn);

static void data_fn(struct k_work *w)
{
	static uint8_t last[RADIANT_ACT_SHIFTING_DATA_MAX];
	static int last_n;
	static int64_t last_t = -CONFIG_EQUIPMENT_SHIFTING_DATA_MS;
	uint8_t v[RADIANT_ACT_SHIFTING_DATA_MAX];
	struct eq_glue *g;
	int64_t now = k_uptime_get();
	int n;

	ARG_UNUSED(w);
	if (now - last_t < CONFIG_EQUIPMENT_SHIFTING_DATA_MS) {
		(void)k_work_reschedule(&data_work,
					K_MSEC(CONFIG_EQUIPMENT_SHIFTING_DATA_MS -
					       (now - last_t)));
		return;
	}
	g = eq_lock();
	n = g->core.cfg.has_ble
		    ? radiant_act_shifting_data(&g->core, v, sizeof(v))
		    : 0;
	eq_unlock();
	if (n > 0 && (n != last_n || memcmp(v, last, (size_t)n) != 0) &&
	    radiant_ble_ecomp_svc_notify_data(0, v, (size_t)n) == 0) {
		memcpy(last, v, (size_t)n);
		last_n = n;
		last_t = now;
	}
}

static void notify(void *user, const uint8_t *v, size_t len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(v);
	ARG_UNUSED(len);
	(void)k_work_schedule(&data_work, K_NO_WAIT);
}
#define GC_BLE (&gc_ble)
#else
#define GC_BLE NULL
#endif /* CONFIG_EQUIPMENT_BLE */

static void configure(struct radiant_act_config *cfg)
{
	struct radiant_act_shifting_config sc;

	device(&sc);
	radiant_act_shifting_configure(&sc, cfg);
	/* the gear changer's state before the core starts (its kind_state) */
	if (radiant_act_shifting_init(&gc, &sc) != 0) {
		memset(&gc, 0, sizeof(gc));
	}
	gc.protection = protect;
#if defined(CONFIG_EQUIPMENT_BLE)
	gc.notify = notify;
#endif
}

static int init(struct radiant_act_core *c)
{
	if (gc.cfg.max_gears == 0u) {
		return -EINVAL; /* radiant_act_shifting_init refused it */
	}
	core = c;
	radiant_act_shifting_start(c);
#if defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
	(void)radiant_act_shifting_attach_member(c, 1, RADIANT_ACT_SHIFTING_FRONT,
						 true, &front_link, &front);
#endif
#if defined(FWD_PRIMARY)
	enum fwd_ver ver = FWD_VER_NONE;

	(void)settings_load_subtree_direct("eq/gfwd", fwd_load_cb, NULL);
	(void)settings_load_subtree_direct("eq/gver", fwd_ver_load_cb, &ver);
	if (ver == FWD_VER_OTHER) {
		(void)settings_delete("eq/gver"); /* else it may fit a later one */
	}
#if defined(GPAIR_REAR)
	if (ver == FWD_VER_OTHER || ver == FWD_VER_BAD) {
		LOG_WRN("gear grouping: the mark \"not confirmed\" %s",
			ver == FWD_VER_BAD
				? "cannot be read: the front is asked"
				: "is of another grouping: deleted");
	}
#endif
	if (fwd_have) {
		fwd_start(c);
#if defined(GPAIR_REAR)
		if (fwd_lent_slot == fwd_rec.slot && fwd_prev_slot == 0xFFu) {
			/* the rider was told: the old one, and no other */
			fwd_undo_n = ver == FWD_VER_OK ? FWD_UNDO_TRIES : 0u;
		} else if (fwd_lent_slot == fwd_rec.slot) {
			/* A restart while it was lent. The new slot first: when
			 * its Set Role ran the front follows it, and is slow to
			 * say so to the old one. When not, it gets the role */
			(void)fwd_swap(fwd_prev_slot, true);
		}
		fwd_clean(eq_now() + (fwd_undoes() ? 1 : 10) * FWD_CLEAN_MS);
#endif
	}
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
	{
		(void)settings_load_subtree_direct("eq/glst", lst_lock_load_cb,
						   NULL);
#if defined(GPAIR_FRONT)
		mem_restore(c);
#else
		uint8_t slot = coordinator_slot(c);

		radiant_act_shifting_set_primary_slot(c, slot);
		eq_fwd_member_init(&mem, slot);
		lst_member_slot(slot);
#endif
	}
#endif
	return 0;
}

const struct eq_kind eq_kind = {
	.name = "gear changer",
	.kind = RADIANT_ACT_KIND_GEAR_CHANGER,
	.device_type = RADIANT_ACT_SHIFTING_DEVICE_TYPE,
	.ops = &radiant_act_shifting_ops,
	.state = &gc,
	.configure = configure,
	.init = init,
	.ble = GC_BLE,
	.ant_opened = GC_ANT_OPENED,
	.ant_message = GC_ANT_MESSAGE,
#if defined(GPAIR_REAR)
	.second = gp_button,
	.pairing = gp_busy,
#elif defined(GPAIR_FRONT)
	.second = gp_window,
#endif
#if defined(FWD_PRIMARY)
	.forget = fwd_forget,
#elif defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
	.forget = mem_forget,
#endif
};

#if defined(CONFIG_EQUIPMENT_SHELL)
#include <zephyr/shell/shell.h>

static int num_arg(const struct shell *sh, const char *s, unsigned long max,
		   unsigned long *out)
{
	char *end;
	unsigned long v = strtoul(s, &end, 0);

	if (end == s || *end != '\0' || v > max) {
		shell_error(sh, "a number 0-%lu", max);
		return -EINVAL;
	}
	*out = v;
	return 0;
}

/* Copied under eq_lock() and printed after eq_unlock(), as eq_shell.c:
 * shell_print() blocks while the console's host does not read, and the
 * radio's thread takes the same lock for every slot. */
static int cmd_gear(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_shifting_p1 p1;
	struct radiant_act_shifting_p2 p2;
	uint8_t raw[8];
	struct eq_glue *g;
	int trim;
	bool position_lost;
#if defined(FWD_PRIMARY)
	bool f_have;
	uint16_t f_devnum;
	uint8_t f_slot;
	const char *f_state;
	int64_t f_silent;
	struct eq_fwd_counts f_n;
	int f_store_rc;
#if defined(GPAIR_REAR)
	const char *g_state;
	bool g_kept;
	struct gp_left g_left;
	bool g_cleaning;
	bool g_open;
	int g_rc;
	uint32_t g_dropped;
#endif
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
	uint8_t m_slot;
	struct eq_fwd_counts m_n;
	uint16_t m_rear;
	bool m_locked;
	int m_lock_rc;
	uint8_t m_skipped;
	uint32_t m_skips;
#if defined(GPAIR_FRONT)
	bool w_open;
	int64_t w_left;
	bool w_joined;
	bool w_back;
#endif
#endif

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	radiant_act_shifting_page1_raw(&g->core, raw);
	(void)radiant_act_shifting_p1_decode(raw, &p1);
	radiant_act_shifting_page2_raw(&g->core, raw);
	(void)radiant_act_shifting_p2_decode(raw, &p2);
	trim = radiant_act_shifting_front_trim(&g->core, eq_now());
	position_lost = gc.position_lost;
#if defined(FWD_PRIMARY)
	f_have = fwd_have;
	f_devnum = fwd_rec.devnum;
	f_slot = fwd_rec.slot;
	f_state = fwd_have && !fwd.ready ? "held, a grouping is under way"
		  : eq_fwd_primary_taken(&fwd)
			  ? "the front follows another rear: group again"
		  : eq_fwd_primary_ready(&fwd) ? "ready"
		  : fwd_lent_slot != 0xFFu && fwd_verify_told
			  ? "NOT grouped any more: group again"
		  : fwd_lent_slot != 0xFFu
			  ? "not grouped until the front answers"
		  : eq_fwd_primary_verified(&fwd) == EQ_FWD_VERIFY_FAILED
			  ? "not confirmed: group again"
		  : eq_fwd_primary_verified(&fwd) == EQ_FWD_VERIFY_PENDING
			  ? "confirming the grouping"
		  : fwd.ctl.have_session ? "asking control"
					 : "no session";
	f_silent = fwd.n.heard == 0u ? -1 : (eq_now() - fwd.heard_t) / 1000;
	f_n = fwd.n;
	f_store_rc = fwd_store_rc;
#if defined(GPAIR_REAR)
	g_state = eq_gpair_state_name(gp.state);
	g_kept = fwd_kept && !eq_gpair_running(&gp);
	g_cleaning = gp.cleaning;
	g_open = gp_open;
	g_rc = gp_rc;
	g_dropped = gp_q.dropped;
#endif
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
	m_slot = mem.slot;
	m_n = mem.n;
	m_rear = eq_fwd_lock_devnum(&lst_lock, mem.slot,
				    CONFIG_EQUIPMENT_SHIFTING_REAR_DEVNUM);
	m_locked = eq_fwd_lock_devnum(&lst_lock, mem.slot, 0u) != 0u;
	m_lock_rc = lst_lock_rc;
	m_skipped = lst_skip.n;
	m_skips = lst_skips;
#if defined(GPAIR_FRONT)
	w_left = core->window_until - eq_now();
	w_open = core->window == RADIANT_ACT_WINDOW_APP && w_left > 0;
	w_joined = gp_joined;
	w_back = gp_back;
#endif
#endif
	eq_unlock();

	shell_print(sh, "gear %u of %u, requested %u%s, mode %u%s%s, shifts %u, "
		    "last state %u", p1.gear, p1.gear_count, p1.requested_gear,
		    p1.moving ? " moving" : "", p1.mode, p1.fault ? ", fault" : "",
		    position_lost ? ", position unknown" : "",
		    p1.shift_count, p1.last_procedure);
	shell_print(sh, "trim %d, refused easier %u harder %u, failed %u, "
		    "source %u, heard gear %d", p2.trim, p2.refused_easier,
		    p2.refused_harder, p2.failed, p2.source, trim);
#if defined(CONFIG_EQUIPMENT_SHIFTING_LISTEN)
	shell_print(sh, "listening: period %u, %u pages heard, %u dropped, "
		    "open rc %d", lst_period, lst_heard, lst_q.dropped, lst_rc);
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
	shell_print(sh, "front member: gear %u%s, %u sent", front.gear,
		    front.reachable ? "" : " (unreachable)", front.n);
#endif
#if defined(FWD_PRIMARY)
	if (f_have) {
		shell_print(sh, "member #%u slot %u: %s, %u forwarded, %u bursts, "
			    "%u heard, %u results, %u refused, store %d",
			    f_devnum, f_slot, f_state, f_n.commands, f_n.sent,
			    f_n.heard, f_n.results, f_n.refused, f_store_rc);
		if (f_silent < 0) {
			shell_print(sh, "front not heard yet");
		} else if (f_silent * 1000 >= EQ_FWD_SILENT_MS) {
			shell_print(sh, "front not heard for %lld s",
				    (long long)f_silent);
		}
	} else {
		shell_print(sh, "no member: eq gear member <devnum> <slot> <key>");
	}
#if defined(GPAIR_REAR)
	shell_print(sh, "grouping: %s%s%s, search channel %s (rc %d), %u dropped",
		    g_state, g_kept ? ", old group kept" : "",
		    g_cleaning ? " (cleaning up)" : "",
		    g_open ? "open" : "closed", g_rc, g_dropped);
	(void)eq_lock();
	gp_left_load(&g_left, true);
	eq_unlock();
	for (uint8_t i = 0; i < g_left.n; i++) {
		shell_print(sh, "leftover: front #%u slot %u, removed at the next "
			    "grouping with it", g_left.rec[i].devnum,
			    g_left.rec[i].slot);
	}
	radiant_sec_wipe(&g_left, sizeof(g_left));
#endif
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
	shell_print(sh, "primary's slot %u: %u commands, %u sent up, %u failed, "
		    "%u dropped", m_slot, m_n.received, m_n.relayed,
		    m_n.up_failed, m_n.up_dropped);
	shell_print(sh, "listening to rear #%u%s (store %d)", m_rear,
		    m_locked ? ", locked to the grouped rear" : "", m_lock_rc);
	shell_print(sh, "rears skipped: %u now, %u reopens (not locked %d s on)",
		    m_skipped, m_skips, EQ_FWD_SKIP_MS / 1000);
#if defined(GPAIR_FRONT)
	if (w_open) {
		shell_print(sh, "grouping: app window open, %lld s left",
			    (long long)(w_left / 1000));
	} else {
		shell_print(sh, "grouping: %s",
			    w_joined ? "joined"
			    : w_back ? "failed, old group kept"
				     : "no window");
	}
#endif
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LEADER)
	shell_print(sh, "0x22 leader: open rc %d, %u slots, %u dropped", ldr_rc,
		    ldr_slots, ldr_q.dropped);
#endif
	return 0;
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
static int cmd_heard(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "rear found %u, lost %u; %u broadcasts, %u bursts begun, "
		    "%u whole", lst_n.found, lst_n.lost, lst_n.broadcasts,
		    lst_n.begun, lst_n.whole);
	shell_print(sh, "found off its grid %u, searched again %u, found and silent %u",
		    lst_n.alone, lst_n.again, lst_n.silent);
	return 0;
}
#endif

/* One short line, so that a script that asks can tell this clock's time from
 * when the line comes (tools/offset_bench.py). */
static int cmd_time(const struct shell *sh, size_t argc, char **argv)
{
	int64_t now;
	int64_t began;
	bool none;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	(void)eq_lock();
	now = eq_now();
	/* once it has ended, step_t is one gear's time after it began */
	began = gc.step_t - (gc.has_step_t ? 0 : (int64_t)gc.cfg.shift_time_ms);
	none = !gc.has_step_t && gc.step_t == 0;
	eq_unlock();
	if (none) {
		shell_print(sh, "no shift since the start, now %lld ms", (long long)now);
		return 0;
	}
	shell_print(sh, "began %lld now %lld ms", (long long)began, (long long)now);
	return 0;
}

static int cmd_impact(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	(void)eq_lock();
	radiant_act_shifting_impact(core, eq_now());
	eq_unlock();
	eq_kick();
	shell_print(sh, "impact release: position unknown until RECOVER");
	return 0;
}

static int cmd_auto(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long gear;
	unsigned long why = 1;
	bool ok;

	if (num_arg(sh, argv[1], 0xFF, &gear) != 0 ||
	    (argc > 2 && num_arg(sh, argv[2], 0xFF, &why) != 0)) {
		return -EINVAL;
	}
	(void)eq_lock();
	ok = radiant_act_shifting_automatic(core, eq_now(), (uint8_t)gear,
					    (uint8_t)why);
	eq_unlock();
	eq_kick();
	shell_print(sh, "automatic shift to %lu: %s", gear,
		    ok ? "taken" : "refused (not automatic, an override, a "
				   "guard, or out of range)");
	return 0;
}

static int cmd_protect(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long m;

	ARG_UNUSED(argc);
	if (num_arg(sh, argv[1], 0xFFFFFFFFul, &m) != 0) {
		return -EINVAL;
	}
	(void)eq_lock();
	protect_mask = (uint32_t)m;
	eq_unlock();
	return 0;
}

static int cmd_hear(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_shifting_p1 p = {
		.requested_gear = 0xFF, .gear_count = 12,
	};
	unsigned long gear;
	unsigned long age = 0;
	uint8_t raw[8];

	if (num_arg(sh, argv[1], 0xFC, &gear) != 0 ||
	    (argc > 2 && num_arg(sh, argv[2], 600000, &age) != 0)) {
		return -EINVAL;
	}
	p.gear = (uint8_t)gear;
	radiant_act_shifting_p1_encode(&p, raw);
	(void)eq_lock();
	radiant_act_shifting_hear_member(core, eq_now(), raw, (int64_t)age);
	eq_unlock();
	return 0;
}

static int cmd_wake(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(sh);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	(void)eq_lock();
	radiant_act_wake(core, eq_now(), true);
	eq_unlock();
	eq_kick();
	return 0;
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
static int cmd_link(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	if (strcmp(argv[1], "on") != 0 && strcmp(argv[1], "off") != 0) {
		shell_error(sh, "on or off");
		return -EINVAL;
	}
	(void)eq_lock();
	front.reachable = strcmp(argv[1], "on") == 0;
	eq_unlock();
	return 0;
}
#endif

#if defined(FWD_PRIMARY)
static int hex_key(const struct shell *sh, const char *s, uint8_t key[16])
{
	if (strlen(s) != 32u || hex2bin(s, 32u, key, 16u) != 16u) {
		shell_error(sh, "a key of 32 hex digits");
		return -EINVAL;
	}
	return 0;
}

static int cmd_member(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long dn;
	unsigned long slot;
	struct fwd_rec r = { 0 };
	int rc = 0;

	ARG_UNUSED(argc);
	if (num_arg(sh, argv[1], 0xFFFF, &dn) != 0 ||
	    num_arg(sh, argv[2], RADIANT_ACT_SLOTS - 1, &slot) != 0 ||
	    hex_key(sh, argv[3], r.key) != 0) {
		return -EINVAL;
	}
	r.devnum = (uint16_t)dn;
	r.slot = (uint8_t)slot;
#if defined(GPAIR_REAR)
	(void)k_mutex_lock(&gp_mutex, K_FOREVER);
#endif
	(void)eq_lock();
#if defined(GPAIR_REAR)
	/* it holds the old record, and its counters are still stored there */
	if (eq_gpair_active(&gp) || eq_gpair_finished(&gp)) {
		eq_unlock();
		(void)k_mutex_unlock(&gp_mutex);
		memset(&r, 0, sizeof(r));
		shell_error(sh, "refused: grouping or cleaning up; wait, or "
			    "`eq gear pair stop` (twice)");
		return -EBUSY;
	}
#endif
	if (fwd_have && fwd_rec.devnum == r.devnum && fwd_rec.slot == r.slot &&
	    memcmp(fwd_rec.key, r.key, sizeof(r.key)) == 0) {
		/* the same pairing again: its counters go on, never back
		 * (the member refuses a counter it has had) */
		r.end = fwd_rec.end;
	}
#if defined(GPAIR_REAR)
	rc = gp_left_by_hand(&r);
#endif
	if (rc == 0) {
		rc = settings_save_one("eq/gfwd", &r, sizeof(r));
	}
	if (rc == 0) {
		fwd_rec = r;
		fwd_have = true;
		fwd_verified();          /* factory pairing: as given */
#if defined(GPAIR_REAR)
		fwd_kept = false;
		fwd_taken_told = false;
		fwd_other_tried = false;
#endif
		fwd_start(core);
	}
	eq_unlock();
#if defined(GPAIR_REAR)
	(void)k_mutex_unlock(&gp_mutex);
#endif
	memset(&r, 0, sizeof(r));
	if (rc != 0) {
		shell_error(sh, "not stored (%d)", rc);
		return rc;
	}
	shell_print(sh, "member #%lu, slot %lu: forwarding once it answers",
		    dn, slot);
	return 0;
}
#endif

#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
#include <zephyr/random/random.h>
#include <zephyr/sys/util.h>

/* A bike coordinator slot for the primary (the app route): a fresh key,
 * printed once for `eq gear member` on the primary.
 * OWNER-PENDING: the specification groups a primary and its member by
 * buttons over RadiANT (section 28 with the primary as the pairer); this
 * hands the slot's key over by hand (the app route) instead. */
static int cmd_coordinator(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t key[16];
	char hex[33];
	int slot;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (sys_csrand_get(key, sizeof(key)) != 0) {
		shell_error(sh, "no CSPRNG");
		return -EIO;
	}
	(void)eq_lock();
	slot = radiant_act_pair_radiant(core, eq_now(), key,
					RADIANT_ACT_ROUTE_APP,
					RADIANT_ACT_ROLE_COORDINATOR, false);
#if defined(GPAIR_FRONT)
	mem_follow(eq_lock());
	eq_unlock();
#else
	if (slot >= 0) {
		radiant_act_shifting_set_primary_slot(core, (uint8_t)slot);
		eq_fwd_member_init(&mem, (uint8_t)slot);
		/* a new grouping: any lock goes, even one learnt under this
		 * slot index before it was removed and given out again */
		lst_member_slot(0xFFu);
	}
#endif
	eq_unlock();
	if (slot < 0) {
		memset(key, 0, sizeof(key));
		shell_error(sh, "refused (%d)", slot);
		return -EIO;
	}
	(void)bin2hex(key, sizeof(key), hex, sizeof(hex));
	memset(key, 0, sizeof(key));
	shell_print(sh, "on the primary: eq gear member %u %d %s", eq_devnum(),
		    slot, hex);
	memset(hex, 0, sizeof(hex));
	return 0;
}
#endif

#if defined(GPAIR_REAR)
/* The rear's button: look for the front's open app window and group;
 * `eq gear pair stop` ends a grouping under way (the old one goes on, and the
 * attempt's slot is removed; a second one ends that too). With
 * CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST, `eq gear pair fail [role] [silent]
 * [old]` starts one that fails on purpose (`old`: that leaves its old slot).
 */
static int cmd_gpair(const struct shell *sh, size_t argc, char **argv)
{
	enum eq_gpair_state st;
	bool done;
	int rc;

#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
	if (argc > 1 && strcmp(argv[1], "fail") == 0) {
		uint8_t test = EQ_GPAIR_TEST_FAIL;

		for (size_t i = 2; i < argc; i++) {
			if (strcmp(argv[i], "role") == 0) {
				test &= (uint8_t)~EQ_GPAIR_TEST_FAIL;
				test |= EQ_GPAIR_TEST_ROLE;
			} else if (strcmp(argv[i], "silent") == 0) {
				test |= EQ_GPAIR_TEST_SILENT;
			} else if (strcmp(argv[i], "old") == 0) {
				test &= (uint8_t)~EQ_GPAIR_TEST_FAIL;
				test |= EQ_GPAIR_TEST_OLD;
			} else {
				shell_error(sh, "fail [role] [silent] [old]");
				return -EINVAL;
			}
		}
		(void)eq_lock();
		gp_test = test;
		eq_unlock();
		argc = 1;
	}
#endif
	if (argc > 1) {
		if (strcmp(argv[1], "stop") != 0 || argc > 2) {
			shell_error(sh, "stop, or nothing");
			return -EINVAL;
		}
		(void)eq_lock();
		done = eq_gpair_finished(&gp);
		eq_gpair_cancel(&gp);
		eq_unlock();
		(void)k_work_submit(&gp_work);
		shell_print(sh, done ? "too late: grouped already"
				     : "grouping stopped");
		return 0;
	}
	rc = gp_start();
	(void)eq_lock();
	st = gp.state;
#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
	gp_test = 0u;           /* refused: not for a later one */
#endif
	eq_unlock();
	if (rc == -EALREADY) {
		shell_print(sh, "grouping: %s", eq_gpair_state_name(st));
		return 0;
	}
	if (rc != 0) {
		shell_error(sh, "grouping refused: %s (%d)",
			    eq_gpair_state_name(st), rc);
		return rc;
	}
	shell_print(sh, "grouping: looking for the front's window for %d s "
		    "(`eq gear pair` on the front first); `eq gear` shows it",
		    RADIANT_ACT_PAIRER_READY_MS / 1000);
	return 0;
}
#elif defined(GPAIR_FRONT)
/* The front's button: its configuration window, for the rear to group. */
static int cmd_gpair(const struct shell *sh, size_t argc, char **argv)
{
	int rc;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	rc = gp_window(true);
	if (rc != 0) {
		shell_error(sh, "window refused (%d)", rc);
		return rc;
	}
	shell_print(sh, "grouping: app window open for %u s; now `eq gear pair` "
		    "on the rear", RADIANT_ACT_WINDOW_MS / 1000u);
	return 0;
}
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(gear_cmds,
	SHELL_CMD(impact, NULL, "an impact release", cmd_impact),
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
	SHELL_CMD_ARG(heard, NULL, "what the listening channel heard", cmd_heard, 1, 0),
#endif
	SHELL_CMD_ARG(auto, NULL, "<gear> [reason]: an automatic shift",
		      cmd_auto, 2, 1),
	SHELL_CMD_ARG(protect, NULL, "<mask>: gears the protection refuses",
		      cmd_protect, 2, 0),
	SHELL_CMD_ARG(hear, NULL, "<gear> [age ms]: a member's page 1 heard",
		      cmd_hear, 2, 1),
	SHELL_CMD(wake, NULL, "a motion wake (IMU)", cmd_wake),
	SHELL_CMD(time, NULL, "when the last step of one gear began", cmd_time),
#if defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
	SHELL_CMD_ARG(link, NULL, "on|off: the front member reachable",
		      cmd_link, 2, 0),
#endif
#if defined(FWD_PRIMARY)
	SHELL_CMD_ARG(member, NULL,
		      "<devnum> <slot> <key>: the front member over RadiANT",
		      cmd_member, 4, 0),
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_LINK) && defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
	SHELL_CMD(coordinator, NULL,
		  "a coordinator slot for the primary: its slot and key",
		  cmd_coordinator),
#endif
#if defined(GPAIR_REAR) || defined(GPAIR_FRONT)
	SHELL_CMD_ARG(pair, NULL,
		      "[stop]: group the front and the rear by buttons (front "
		      "first)",
		      cmd_gpair, 1,
		      IS_ENABLED(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST) ? 4 : 1),
#endif
	SHELL_SUBCMD_SET_END);
SHELL_SUBCMD_ADD((eq), gear, &gear_cmds,
		 "the gear changer: gear, target, counters, group", cmd_gear, 1,
		 0);
#endif /* CONFIG_EQUIPMENT_SHELL */

#endif /* CONFIG_EQUIPMENT_KIND_SHIFTING */
