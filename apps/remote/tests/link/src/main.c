/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote's kernel-free half (rm_link.c) on native_sim, end to end
 * against apps/equipment's (eq_glue.c and the stub kind) over a simulated
 * channel: the pairing window, the join (Request Control, *not
 * configured*, the description, Request Control again), `ri` inputs that
 * move the stub, a lost acknowledgement, the stored pairing after a reboot
 * of the remote, and a new session at the component.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "eq_glue.h"
#include "kind_stub.h"
#include "rm_link.h"

#define DEVNUM    0x5151u
#define PERIOD_MS 250     /* the stub's 8192 counts */

static const struct rm_control CONTROLS[] = {
	{ 0u, RADIANT_ACT_FN_INCREASE },
	{ 1u, RADIANT_ACT_FN_DECREASE },
	{ 2u, RADIANT_ACT_FN_PRIMARY },
	{ 3u, RADIANT_ACT_FN_MODE },
};

static struct eq_glue g;
static struct rm_link l;
static int64_t now;
static uint32_t rng = 0x13579BDFu;
static uint8_t pair_side;  /* the remote's CONFIG_REMOTE_SIDE */

/* The air: what the remote queued for the next reply slot. */
static struct {
	bool frame;
	uint8_t f[8];
	bool burst;
	uint8_t b[24];
	int drop_next;          /* acknowledgements to lose */
	int sent_frames;
	int sent_bursts;
	struct rm_pairing stored;
	int persists;
	bool fail_persist;      /* the record cannot be written */
	bool refuse;            /* the radio refuses every start */
	bool away;              /* the component is away: the radio searches, takes no burst
				 * and gives back what it holds */
	bool refuse_on_drop;    /* ... from the first lost acknowledgement on */
	int ri_frames;          /* page 35 frames delivered */
	int released_frames;    /* ... of them *released* */
	uint8_t last_age;       /* the age code of the last page 35 delivered */
	uint16_t last_counter_lo; /* ... and its counter's low 12 bits */
	bool no48;              /* the remote misses page 48 until it asks */
	bool never48;           /* ... or for ever */
	bool lose_tagged;       /* it misses every tagged answer */
	int lose_answers;       /* ... or so many of them to a removal */
	int lost_removals;
	int captured;           /* page 35 frames to come that another component's
				 * radio acknowledges: they do not arrive */
	enum { ALL, ENDS, ALREADY } hears; /* of the tagged pages 33: only *completed*,
				* or only that with the basis *already* */
	bool late_tagged;       /* it hears each one a message late */
	uint8_t late_n;
	uint8_t late[16];
	int asks70;             /* page 70 frames delivered */
} air;

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return bits >= 32 ? rng : (rng & ((1u << bits) - 1u));
}

static int send_frame(void *user, const uint8_t frame[8])
{
	(void)user;
	if (air.refuse || air.frame || air.burst) {
		return -EBUSY;
	}
	memcpy(air.f, frame, 8);
	air.frame = true;
	return 0;
}

static int send_burst(void *user, const uint8_t burst[24])
{
	(void)user;
	if (air.away || air.frame || air.burst) {
		return -EBUSY;
	}
	memcpy(air.b, burst, 24);
	air.burst = true;
	return 0;
}

static int persist(void *user, const struct rm_pairing *p)
{
	(void)user;
	if (air.fail_persist) {
		return -EIO;
	}
	air.stored = *p;
	air.persists++;
	return 0;
}

static const struct rm_io RM_IO = {
	.send_frame = send_frame, .send_burst = send_burst, .persist = persist,
};

/* The component's slot records in flash, written as eq_store.c does: the
 * core only notes the record, and it is packed after (component_store()). */
static struct {
	struct eq_nvm_slot slot[RADIANT_ACT_SLOTS];
	uint32_t have;
	uint32_t dirty;
	int writes;
} flash;

static int component_note(void *user, uint8_t record, uint8_t index)
{
	(void)user;
	if (record == RADIANT_ACT_NVM_SLOT) {
		flash.dirty |= BIT(index);
	}
	return 0;
}

static void component_store(void)
{
	for (uint8_t i = 0; i < RADIANT_ACT_SLOTS; i++) {
		if ((flash.dirty & BIT(i)) != 0u) {
			eq_nvm_slot_pack(&g.core.slots[i], &flash.slot[i]);
			flash.have |= BIT(i);
			flash.writes++;
		}
	}
	flash.dirty = 0u;
}

static void component_start(void)
{
	static const struct radiant_act_io io = {
		.random = rnd, .nvm_write = component_note,
	};
	struct radiant_act_config cfg;

	eq_glue_config(&eq_kind, &cfg);
	cfg.devnum = DEVNUM;
	zassert_ok(eq_glue_init(&g, &eq_kind, &cfg, &io, now));
	zassert_ok(eq_kind.init(&g.core));
}

static bool missed(const struct radiant_act_tx *tx)
{
	if (tx->npackets == 2u && air.lose_answers != 0 &&
	    radiant_act_used_slots(&g.core) == 0u) {
		air.lose_answers--;
		air.lost_removals++;
		return true;
	}
	if (tx->npackets == 2u && air.hears != ALL &&
	    tx->packets[0][0] == RADIANT_ACT_PAGE_STATUS &&
	    ((tx->packets[0][1] & 0x0Fu) != RADIANT_ACT_COMPLETED ||
	     (air.hears == ALREADY && tx->packets[0][4] != RADIANT_ACT_BASIS_ALREADY))) {
		return true;
	}
	if (tx->npackets == 2u) {
		return air.lose_tagged;
	}
	return (air.no48 || air.never48) &&
	       tx->packets[0][0] == RADIANT_ACT_PAGE_DISCOVERY;
}

/* One channel period: the component's message, the remote hears it, and
 * whatever the remote queued goes in the reply slot. */
static void period(bool remote_listens)
{
	struct radiant_act_tx tx;
	uint8_t buf[16];

	if (air.late_n != 0u) {
		rm_link_hear(&l, now, DEVNUM, air.late, air.late_n);
		air.late_n = 0u;
	}
	if (eq_glue_slot(&g, now, &tx) && remote_listens) {
		memcpy(buf, tx.packets[0], 8);
		if (tx.npackets == 2u) {
			memcpy(&buf[8], tx.packets[1], 8);
		}
		if (missed(&tx)) {
			/* its content alone: the reply slot is still there */
		} else if (tx.npackets == 2u && air.late_tagged) {
			memcpy(air.late, buf, 16);
			air.late_n = 16u;
		} else {
			rm_link_hear(&l, now, DEVNUM, buf, 8u * tx.npackets);
		}
		if (air.frame) {
			air.frame = false;
			air.sent_frames++;
			if (air.f[0] == RADIANT_ACT_PAGE_INPUT) {
				struct radiant_act_p35 h;

				(void)radiant_act_p35_decode(air.f, &h);
				air.ri_frames++;
				air.released_frames += h.action == RADIANT_ACT_ACTION_RELEASED;
				air.last_age = h.age_code;
				air.last_counter_lo = h.counter_lo;
			}
			if (air.f[0] == RADIANT_ACT_PAGE_REQUEST) {
				air.asks70++;
				air.no48 = false;
			}
			if (air.captured > 0 && air.f[0] == RADIANT_ACT_PAGE_INPUT) {
				air.captured--;
				rm_link_sent(&l, now, true);
			} else if (air.drop_next > 0) {
				/* it arrived, the acknowledgement did not */
				(void)eq_glue_frame(&g, now, air.f);
				air.drop_next--;
				air.refuse = air.refuse || air.refuse_on_drop;
				rm_link_sent(&l, now, false);
			} else {
				(void)eq_glue_frame(&g, now, air.f);
				rm_link_sent(&l, now, true);
			}
		} else if (air.burst) {
			air.burst = false;
			air.sent_bursts++;
			(void)eq_glue_burst(&g, now, 0, false, &air.b[0]);
			(void)eq_glue_burst(&g, now, 1, false, &air.b[8]);
			(void)eq_glue_burst(&g, now, 2, true, &air.b[16]);
			rm_link_sent(&l, now, true);
		}
	}
	component_store();
	now += PERIOD_MS;
	radiant_act_advance(&g.core, now);
	rm_link_tick(&l, now);
}

static void periods(int n)
{
	for (int i = 0; i < n; i++) {
		period(true);
	}
}

static void pair(void)
{
	uint8_t scalar[32];

	for (int i = 0; i < 32; i++) {
		scalar[i] = (uint8_t)rnd(NULL, 8);
	}
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, NULL);
	l.side = pair_side;
	zassert_ok(rm_link_pair(&l, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar,
				g.core.device_type, 8192u));
	zassert_true(rm_link_candidate(&l, now, DEVNUM));
	for (int i = 0; i < 1200 && l.state != RM_READY && l.state != RM_FAILED; i++) {
		period(true);
	}
	zassert_equal(l.state, RM_READY, "state %d", l.state);
}

/* A tap: pressed and released within one period. The stub runs at 4 Hz,
 * so a press held across a period reaches the component's 500 ms hold
 * delay with its release still queued behind a *held*, and repeats. */
static int press(uint8_t index, int hold_periods)
{
	int rc = rm_link_input(&l, now, index, true);

	periods(hold_periods);
	if (rc == 0) {
		rc = rm_link_input(&l, now, index, false);
	}
	periods(8);
	return rc;
}

static void before(void *f)
{
	(void)f;
	memset(&air, 0, sizeof(air));
	memset(&flash, 0, sizeof(flash));
	pair_side = 0u;
	now = 1000;
	component_start();
}

ZTEST_SUITE(rm_link, NULL, NULL, before, NULL, NULL);

ZTEST(rm_link, test_period_per_device_type)
{
	zassert_equal(rm_period_for(0x73, 1), RADIANT_ACT_PERIOD_STANDBY);
	zassert_equal(rm_period_for(0x67, 1), RADIANT_ACT_PERIOD_STANDBY);
	zassert_equal(rm_period_for(0x63, 1), 4096);
	zassert_equal(rm_period_for(0x62, 1), 8192);
	zassert_equal(rm_period_for(0x7D, 1234), 1234);
}

/* The channel opens at the awake rate for the standby-grid kinds, whatever
 * else it is at its message period, and a record without one falls back. */
ZTEST(rm_link, test_channel_period)
{
	struct rm_pairing p = { .period = RADIANT_ACT_PERIOD_STANDBY };

	zassert_equal(rm_channel_period(&p, 1), RADIANT_ACT_PERIOD_AWAKE);
	p.period = 4096u;
	zassert_equal(rm_channel_period(&p, 1), 4096);
	p.period = 0u;
	zassert_equal(rm_channel_period(&p, 8192), 8192);
}

/* The window, the join with its description, and the slot at the
 * component: rider, keyed, its description revision held. */
ZTEST(rm_link, test_pair_and_join)
{
	const struct radiant_act_slot *s;

	pair();
	zassert_true(air.stored.valid, "the pairing is stored");
	zassert_equal(air.stored.devnum, DEVNUM);
	zassert_equal(radiant_act_used_slots(&g.core), 1);
	s = &g.core.slots[l.p.slot];
	zassert_true(s->used && s->has_key);
	zassert_false(s->pending, "Request Control confirmed the slot");
	zassert_true(s->session_active);
	zassert_true(s->has_desc_rev);
	zassert_equal(s->desc_rev, 1);
	zassert_true(air.sent_bursts >= 3, "RC, the description, RC");
}

/* A one-button gear pod states its side in record 0 byte 3 bits 0-1, under
 * the number of controls (docs/radiant-shifting.md 3.5). */
ZTEST(rm_link, test_description_states_the_side)
{
	const struct radiant_act_slot *s;

	pair_side = 2u;
	pair();
	s = &g.core.slots[l.p.slot];
	zassert_true(s->desc_have & 1u, "record 0 held");
	zassert_equal(s->desc[0][2] & 3u, 2u, "right");
	zassert_equal((s->desc[0][2] >> 2) & 0x1Fu, ARRAY_SIZE(CONTROLS));
}

/* Increase and Decrease step the stub through `ri` frames. */
ZTEST(rm_link, test_inputs_move_the_stub)
{
	pair();
	zassert_equal(stub_state()->position, 0);
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1, "Increase steps +1");
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 2);
	zassert_ok(press(1, 0));
	zassert_equal(stub_state()->position, 1, "Decrease steps -1");
	zassert_true(l.n.results >= 3);
}

static void long_press_entry(void)
{
	memcpy(g.core.input_map[0],
	       ((const uint8_t[5]){ (uint8_t)(l.p.slot | RADIANT_ACT_PAT_LONG << 6),
				    CONTROLS[0].id, 0xFF, RADIANT_ACT_A_STEP, 0xFF }), 5);
	g.core.map_used = 1u;
}

/* The *pressed* never arrives, though a radio acknowledged it, and the *released* comes
 * past the long press time. *Expired* is no success: the rider is told, once. */
ZTEST(rm_link, test_a_lost_long_press_is_shown)
{
	uint32_t confirmed;

	pair();
	long_press_entry();
	confirmed = l.n.confirmed;
	air.captured = 1;
	zassert_ok(rm_link_input(&l, now, 0, true));
	periods(1);
	air.refuse = true;      /* no *held* gets away */
	periods(1);
	air.refuse = false;
	/* two of its periods, and then some */
	now += 60;
	zassert_ok(rm_link_input(&l, now, 0, false));
	periods(10);
	zassert_equal(stub_state()->position, 0, "nothing ran");
	zassert_equal(l.last_state, RADIANT_ACT_EXPIRED, "state %u", l.last_state);
	zassert_equal(l.n.confirmed, confirmed);
	zassert_equal(l.n.unconfirmed, 1u);
	zassert_true(rm_link_take_failed(&l));
	zassert_false(rm_link_take_failed(&l));
}

/* A long press whose keep-alives and *released* came late: the component runs
 * nothing and says *expired*, and this remote counts it as refused and tells the rider,
 * though the *pressed* had been answered (it waited). */
ZTEST(rm_link, test_late_long_press_is_refused)
{
	uint32_t refused;
	uint32_t confirmed;
	uint8_t state = RADIANT_ACT_STATE_NONE;

	pair();
	long_press_entry();
	refused = l.n.refused;
	confirmed = l.n.confirmed;
	zassert_ok(rm_link_input(&l, now, 0, true));
	periods(1);
	air.refuse = true;
	now += 60; /* past 3 keep-alive intervals, before the long press time */
	radiant_act_advance(&g.core, now);
	periods(2);
	zassert_ok(rm_link_input(&l, now, 0, false));
	air.refuse = false;
	periods(6);
	zassert_equal(stub_state()->position, 0, "nothing ran");
	zassert_equal(air.released_frames, 1);
	/* the counters of a new pairing start at 1: its low bits are all of it */
	zassert_true(radiant_act_ctl_result(&l.ctl, air.last_counter_lo, &state, NULL));
	zassert_equal(state, RADIANT_ACT_EXPIRED, "state %u", state);
	zassert_true(l.n.refused > refused);
	zassert_equal(l.n.confirmed, confirmed);
	zassert_equal(l.n.not_run, 1u);
	zassert_equal(l.n.presses, l.n.confirmed + l.n.unconfirmed + l.n.given_up + l.n.not_run);
	zassert_true(rm_link_take_failed(&l), "the rider is told");
	zassert_ok(press(0, 0));
	zassert_false(rm_link_take_failed(&l));
	zassert_equal(stub_state()->position, 1, "pressed again, it runs");
}

/* A lost acknowledgement: the same frame again, run once. */
ZTEST(rm_link, test_lost_ack_runs_once)
{
	pair();
	air.drop_next = 1;
	zassert_ok(rm_link_input(&l, now, 0, true));
	periods(2); /* the press, then the same press again */
	zassert_true(l.n.failed >= 1);
	zassert_true(air.sent_frames >= 2);
	zassert_equal(stub_state()->position, 1, "the repeat is answered, not run again");
	/* The release, queued behind the repeat, lands at the 500 ms hold
	 * delay of this 4 Hz stub: not asserted here. */
	zassert_ok(rm_link_input(&l, now, 0, false));
	periods(8);
}

/* The remote reboots: its stored pairing, session and counter block. */
ZTEST(rm_link, test_stored_pairing_resumes)
{
	struct rm_pairing saved;

	pair();
	zassert_ok(press(0, 0));
	saved = air.stored;
	zassert_true(saved.counter_end > l.ctl.counter - 1u, "the block was stored before use");

	rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, &saved);
	zassert_equal(l.state, RM_READY);
	zassert_true(l.ctl.counter >= saved.counter_end, "a restart begins past the block");
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 2);
}

/* The component power-cycles: a new session. The remote's first input
 * fails its tag under the old one, and the remote hears page 48. Changed by
 * owner ruling 23 (2026-12-19): the press went to the radio, so its fate is
 * unknown (it may have run before a restart), and it is no longer sent
 * again under the new id, nor is its release; the rider presses again, and
 * that input runs, once. */
ZTEST(rm_link, test_new_session_at_component)
{
	struct eq_nvm_slot rec;
	uint8_t slot;

	pair();
	slot = l.p.slot;
	eq_nvm_slot_pack(&g.core.slots[slot], &rec);
	component_start();
	zassert_ok(eq_nvm_slot_apply(&g.core, slot, &rec));
	(void)press(0, 0);
	zassert_equal(l.ctl.session_id, g.core.session_id);
	periods(8);
	zassert_equal(stub_state()->position, 0, "not sent again (%u, sent %d)",
		      stub_state()->position, air.sent_frames);
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1, "the next input runs, once");
}

/* The component restarts with what it stored. */
static void component_reboot(void)
{
	component_start();
	for (uint8_t i = 0; i < RADIANT_ACT_SLOTS; i++) {
		if ((flash.have & BIT(i)) != 0u) {
			zassert_ok(eq_nvm_slot_apply(&g.core, i, &flash.slot[i]));
		}
	}
}

/* A remote paired in a window works after the component's reboot, from the
 * record the component stored itself (bench, 2026-12-22: stored as pending,
 * it refused every press for ever). Presses store nothing. */
ZTEST(rm_link, test_paired_remote_survives_a_component_reboot)
{
	int writes;

	pair();
	zassert_false(flash.slot[l.p.slot].pending, "stored as confirmed");
	zassert_equal(flash.slot[l.p.slot].desc_rev, 1);
	writes = flash.writes;
	zassert_ok(press(0, 0));
	zassert_equal(flash.writes, writes, "no write per press");

	component_reboot();
	(void)press(0, 0);              /* finds the new session (ruling 23) */
	periods(20);
	zassert_equal(l.state, RM_READY);
	zassert_false(l.rejoin, "Request Control answered");
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1, "the press runs");
}

/* A component that lost the description, or stored the slot without it
 * (firmware before 2026-12-22): *not configured*, and the remote describes
 * itself again (16.4), at each such restart. */
ZTEST(rm_link, test_description_goes_again_when_the_component_lost_it)
{
	pair();
	for (int i = 0; i < 2; i++) {
		struct eq_nvm_slot *r = &flash.slot[l.p.slot];

		memset(r->desc, 0, sizeof(r->desc));
		r->desc_have = 0;
		r->has_desc_rev = 0;
		component_reboot();
		(void)press(0, 0);
		periods(40);
		zassert_equal(l.state, RM_READY, "%d: state %d", i, l.state);
		zassert_true(g.core.slots[l.p.slot].has_desc_rev);
		zassert_ok(press(0, 0));
		zassert_equal(stub_state()->position, 1);
	}
}

/* Ruling 23: a press known not to have run goes again. The radio refused
 * the press and its release (never handed over) when page 48 told the new
 * id: they are made again under it, with their age, and run once. */
ZTEST(rm_link, test_unsent_press_is_made_again)
{
	struct eq_nvm_slot rec;
	uint8_t slot;
	uint32_t expired;

	pair();
	slot = l.p.slot;
	eq_nvm_slot_pack(&g.core.slots[slot], &rec);
	component_start();
	zassert_ok(eq_nvm_slot_apply(&g.core, slot, &rec));
	air.refuse = true;
	zassert_ok(rm_link_input(&l, now, 0, true));
	zassert_ok(rm_link_input(&l, now, 0, false));
	expired = l.n.expired;
	for (int i = 0; i < 30 && !l.rejoin; i++) {
		period(true);
	}
	zassert_true(l.rejoin, "page 48 heard");
	zassert_equal(l.n.expired, expired, "nothing given up");
	air.refuse = false;
	periods(8);
	zassert_equal(stub_state()->position, 1, "made again, run once (%u)",
		      stub_state()->position);
	periods(8);
	zassert_equal(stub_state()->position, 1);
}

/* The queued *pressed* and *released* inputs (not the Request Control or a
 * keep-alive), in order: control << 8 | action. */
static uint8_t gestures(uint16_t out[RM_QUEUE])
{
	uint8_t n = 0u;

	for (uint8_t k = 0; k < l.q_n; k++) {
		const struct rm_item *it = &l.q[(l.q_head + k) % RM_QUEUE];

		if (it->kind == RM_ITEM_RI && it->action != 2u) {
			out[n++] = (uint16_t)((it->control << 8) | it->action);
		}
	}
	return n;
}

/* The component restarts with inputs queued and never handed to the radio,
 * up to its new page 48. */
static void restart_with_radio_refusing(void)
{
	struct eq_nvm_slot rec;
	uint8_t slot = l.p.slot;

	eq_nvm_slot_pack(&g.core.slots[slot], &rec);
	component_start();
	zassert_ok(eq_nvm_slot_apply(&g.core, slot, &rec));
}

/* Review d55671e7 finding 06: A down, B down, A up, none handed over when
 * page 48 tells the new id. Each gesture is made again with its own
 * release: A's release follows A's press though B's falls between them
 * (it was lost, and the component had to time A out). */
ZTEST(rm_link, test_remake_interleaved_gestures)
{
	uint32_t expired;
	uint16_t g3[RM_QUEUE];

	pair();
	air.refuse = true;
	zassert_ok(rm_link_input(&l, now, 0, true));   /* A down */
	zassert_ok(rm_link_input(&l, now, 1, true));   /* B down */
	zassert_ok(rm_link_input(&l, now, 0, false));  /* A up */
	zassert_equal(l.q_n, 3u);
	restart_with_radio_refusing();
	expired = l.n.expired;
	for (int i = 0; i < 30 && !l.rejoin; i++) {
		period(true);
	}
	zassert_true(l.rejoin, "page 48 heard");
	zassert_equal(gestures(g3), 3u, "A down, B down, A up made again");
	zassert_equal(g3[0], 0x0001u);
	zassert_equal(g3[1], 0x0101u);
	zassert_equal(g3[2], 0x0000u, "A's release, in order");
	zassert_equal(l.n.expired, expired, "nothing given up");
	air.refuse = false;
	periods(4);
	zassert_equal(air.released_frames, 1, "A's release went");
	zassert_false(l.down[0]);
	zassert_true(l.down[1], "B is still held");
	zassert_ok(rm_link_input(&l, now, 1, false));
	periods(4);
	zassert_equal(air.released_frames, 2, "B's release went");
	zassert_equal(l.q_n, 0u);
}

/* Review d55671e7 finding 06: two quick taps of A queued before the new
 * page 48 stay two taps, each with its own press id (they collapsed into
 * one, with nothing counted as given up). */
ZTEST(rm_link, test_remake_two_taps_stay_two)
{
	uint32_t expired;
	uint16_t g4[RM_QUEUE];
	uint8_t ids[2];
	uint8_t nid = 0u;

	pair();
	air.refuse = true;
	zassert_ok(rm_link_input(&l, now, 0, true));
	now += 40;
	zassert_ok(rm_link_input(&l, now, 0, false));
	now += 60;
	zassert_ok(rm_link_input(&l, now, 0, true));
	now += 40;
	zassert_ok(rm_link_input(&l, now, 0, false));
	zassert_equal(l.q_n, 4u);
	restart_with_radio_refusing();
	expired = l.n.expired;
	for (int i = 0; i < 30 && !l.rejoin; i++) {
		period(true);
	}
	zassert_true(l.rejoin, "page 48 heard");
	zassert_equal(gestures(g4), 4u, "both taps made again");
	zassert_equal(g4[0], 0x0001u);
	zassert_equal(g4[1], 0x0000u);
	zassert_equal(g4[2], 0x0001u);
	zassert_equal(g4[3], 0x0000u);
	for (uint8_t k = 0; k < l.q_n; k++) {
		const struct rm_item *it = &l.q[(l.q_head + k) % RM_QUEUE];

		if (it->kind == RM_ITEM_RI && it->action == 1u && nid < 2u) {
			ids[nid++] = it->press;
		}
	}
	zassert_equal(nid, 2u);
	zassert_not_equal(ids[0], ids[1], "each with its own press id");
	air.refuse = false;
	periods(16);
	zassert_equal(l.n.expired, expired);
	zassert_equal(air.released_frames, 2);
	zassert_equal(stub_state()->position, 2, "two taps, two steps (%u)",
		      stub_state()->position);
	zassert_equal(l.q_n, 0u);
}

/* A press lost to a restart and older than its maximum age is not sent
 * again either (none is since ruling 23): the rider has moved on. */
ZTEST(rm_link, test_new_session_old_press_expires)
{
	struct eq_nvm_slot rec;
	uint8_t slot;

	pair();
	slot = l.p.slot;
	eq_nvm_slot_pack(&g.core.slots[slot], &rec);
	component_start();
	zassert_ok(eq_nvm_slot_apply(&g.core, slot, &rec));
	zassert_ok(rm_link_input(&l, now, 0, true));
	zassert_ok(rm_link_input(&l, now, 0, false));
	/* the remote does not listen for 2 s: the press is lost and old */
	for (int i = 0; i < 8; i++) {
		period(false);
	}
	/* page 48 (discovery, at least once per 64 messages) tells the new id */
	periods(80);
	zassert_equal(l.ctl.session_id, g.core.session_id);
	zassert_equal(stub_state()->position, 0, "a press past 1 s is not sent again");
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1);
}

/* After the component's new session the remote asks Request Control again
 * in the background; an input meanwhile is sent at once, not refused, and
 * the core takes it as opening the slot's control session (owner ruling
 * 2026-12-19: no added latency). */
ZTEST(rm_link, test_input_while_rejoining)
{
	struct eq_nvm_slot rec;
	uint8_t slot;
	int i;

	pair();
	slot = l.p.slot;
	eq_nvm_slot_pack(&g.core.slots[slot], &rec);
	component_start();
	zassert_ok(eq_nvm_slot_apply(&g.core, slot, &rec));
	for (i = 0; i < 16 && !l.rejoin; i++) {
		period(true);
	}
	zassert_true(l.rejoin, "page 48 heard: Request Control again");
	zassert_equal(l.state, RM_READY, "inputs are not held back");
	zassert_ok(rm_link_input(&l, now, 0, true));
	zassert_ok(rm_link_input(&l, now, 0, false));
	periods(8);
	zassert_equal(stub_state()->position, 1);
	zassert_false(l.rejoin, "Request Control answered");
}

/* An input with no session is refused (-EAGAIN), never sent, and leaves no
 * control down: the remote asks for page 48 instead, and the next input
 * goes through. */
ZTEST(rm_link, test_input_without_session)
{
	struct rm_pairing saved;
	int frames;

	pair();
	saved = air.stored;
	saved.have_session = 0u;
	rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, &saved);
	zassert_equal(l.state, RM_READY);
	zassert_false(l.ctl.have_session);
	frames = air.sent_frames;
	zassert_equal(rm_link_input(&l, now, 0, true), -EAGAIN);
	zassert_false(l.down[0], "no held or released may follow it");
	zassert_true(l.n.session_asks >= 1u);
	zassert_ok(rm_link_input(&l, now, 0, false), "a release of nothing");
	periods(6);
	zassert_true(l.ctl.have_session, "page 48 heard");
	zassert_equal(stub_state()->position, 0, "the refused press never ran");
	zassert_true(air.sent_frames > frames, "the page 70 ask went out");
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1);
}

/* A control held: *held* frames at the keep-alive interval while it is
 * down, none after the release. */
ZTEST(rm_link, test_hold_then_release)
{
	uint32_t frames;

	pair();
	frames = l.n.frames;
	zassert_ok(rm_link_input(&l, now, 2, true));
	periods(6);
	zassert_true(l.n.frames >= frames + 4u, "the press and its helds (%u)",
		     l.n.frames - frames);
	zassert_ok(rm_link_input(&l, now, 2, false));
	periods(8);
	zassert_false(rm_link_busy(&l));
	frames = l.n.frames;
	periods(8);
	zassert_equal(l.n.frames, frames, "nothing after the release");
	zassert_equal(l.n.expired, 0u);
}

static bool component_holds(void)
{
	for (uint8_t i = 0; i < RADIANT_ACT_GESTURES; i++) {
		if (g.core.gestures[i].used) {
			return true;
		}
	}
	return false;
}

/* Control 0 goes down and stays down. After hold_max_ms the lever has nothing left to do,
 * and the component's gesture is over with no step of its own. Then it is let go. */
static void stuck(int steps)
{
	int64_t t0 = now;
	uint32_t frames;

	zassert_equal(l.hold_max_ms, 60000u);
	zassert_ok(rm_link_input(&l, now, 0, true));
	while (!rm_link_idle(&l)) {
		zassert_true(now - t0 < 60000 + 4 * PERIOD_MS, "it has no end");
		period(true);
	}
	zassert_true(now - t0 >= 60000, "%d ms", (int)(now - t0));
	zassert_equal(stub_state()->position, steps, "%d", stub_state()->position);
	frames = l.n.frames;
	periods(8);
	zassert_false(component_holds());
	periods(240);
	zassert_ok(rm_link_input(&l, now, 0, false));
	periods(8);
	zassert_equal(l.n.frames, frames, "nothing more goes for that press");
	zassert_equal(air.released_frames, 0);
	zassert_equal(stub_state()->position, steps, "%d", stub_state()->position);
	zassert_false(rm_link_take_failed(&l));
}

ZTEST(rm_link, test_a_stuck_button_has_an_end)
{
	pair();
	stuck(3);               /* the most one hold gives */
	zassert_ok(press(1, 0));
	zassert_equal(stub_state()->position, 2);
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 3, "let go: it works again");
}

/* With a double press entry the component waits for the *released*, however long, and
 * would then run the short press. */
ZTEST(rm_link, test_a_stuck_button_is_no_short_press)
{
	pair();
	memcpy(g.core.input_map[0],
	       ((const uint8_t[5]){ (uint8_t)(l.p.slot | RADIANT_ACT_PAT_DOUBLE << 6),
				    CONTROLS[0].id, 0xFF, RADIANT_ACT_A_STEP, 0xFF }), 5);
	g.core.map_used = 1u;
	stuck(0);
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1, "let go: it works again");
}

/* The component loses power inside the window: the pairing fails, nothing
 * is stored, and inputs are refused. */
ZTEST(rm_link, test_pairing_fails_when_window_lost)
{
	uint8_t scalar[32];
	int i;

	memset(scalar, 0x5A, sizeof(scalar));
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, NULL);
	zassert_ok(rm_link_pair(&l, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar,
				g.core.device_type, 8192u));
	zassert_true(rm_link_candidate(&l, now, DEVNUM));
	radiant_act_power_loss(&g.core, now, 0);
	zassert_equal(g.core.window, RADIANT_ACT_WINDOW_CLOSED);
	for (i = 0; i < 1200 && l.state == RM_PAIRING; i++) {
		period(true);
	}
	zassert_equal(l.state, RM_FAILED, "state %d", l.state);
	zassert_false(air.stored.valid, "nothing stored");
	zassert_equal(radiant_act_used_slots(&g.core), 0);
	zassert_equal(rm_link_input(&l, now, 0, true), -ENOTCONN);
}

/* Unpaired, an input is refused at once and nothing is sent. */
/* The candidate has no window: it is left after 2.5 s, the radio half is
 * told once, and the pairing no longer names it, so the next search is for
 * any other one. */
ZTEST(rm_link, test_dropped_candidate_is_told_once)
{
	uint8_t scalar[32];

	memset(scalar, 0x5A, sizeof(scalar));
	rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, NULL);
	zassert_ok(rm_link_pair(&l, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar,
				g.core.device_type, 8192u));
	zassert_equal(rm_link_take_dropped(&l), 0u);
	zassert_true(rm_link_candidate(&l, now, DEVNUM));
	zassert_equal(l.p.devnum, DEVNUM);
	zassert_equal(rm_link_take_dropped(&l), 0u);
	periods(12);
	zassert_equal(l.state, RM_PAIRING);
	zassert_equal(l.p.devnum, 0u);
	zassert_equal(rm_link_take_dropped(&l), DEVNUM);
	zassert_equal(rm_link_take_dropped(&l), 0u);
	zassert_false(rm_link_candidate(&l, now, DEVNUM));
	zassert_true(rm_link_candidate(&l, now, DEVNUM + 1u));
}

ZTEST(rm_link, test_unpaired_input_refused)
{
	rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 1u, NULL);
	zassert_equal(rm_link_input(&l, now, 0, true), -ENOTCONN);
	zassert_false(rm_link_busy(&l));
	zassert_equal(rm_link_input(&l, now, 9, true), -EINVAL);
}

/* Review 03: the radio refuses to start for 2 s around a 50 ms tap. The
 * tap is past its maximum age before the radio is free: nothing of it is
 * handed over, the control is not left down, and the next press works. */
ZTEST(rm_link, test_busy_radio_never_sends_a_late_tap)
{
	pair();
	air.refuse = true;
	zassert_ok(rm_link_input(&l, now, 0, true));
	zassert_ok(rm_link_input(&l, now + 50, 0, false));
	periods(8);
	air.refuse = false;
	periods(8);
	zassert_equal(stub_state()->position, 0, "the late tap never moved the stub");
	zassert_equal(air.ri_frames, 0, "nothing of it went to the radio");
	zassert_equal(l.n.expired, 2u, "the press and its release");
	zassert_false(l.down[0]);
	zassert_false(rm_link_busy(&l));
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1, "a fresh press goes");
}

/* Review 03: an input queued behind a transfer the radio holds past the
 * input's maximum age is dropped when that transfer completes, not handed
 * over; a press dropped unsent leaves no hold behind it. */
ZTEST(rm_link, test_input_expires_behind_a_slow_transfer)
{
	pair();
	zassert_ok(rm_link_input(&l, now, 0, true));
	zassert_true(air.frame, "the first press is with the radio");
	zassert_ok(rm_link_input(&l, now, 1, true));
	for (int i = 0; i < 6; i++) {
		period(false); /* the radio holds the first frame 1.5 s */
	}
	/* released before the first press lands, so the component sees a
	 * tap (a hold would repeat at its 500 ms hold delay) */
	zassert_ok(rm_link_input(&l, now, 0, false));
	period(true);
	periods(8);
	zassert_equal(stub_state()->position, 1, "Increase ran, the late Decrease never");
	zassert_true(l.n.expired >= 1u);
	zassert_false(l.down[1], "the dropped press holds nothing");
	zassert_ok(rm_link_input(&l, now, 1, false), "a release of nothing");
	periods(4);
	zassert_equal(stub_state()->position, 1);
	zassert_false(rm_link_busy(&l));
}

/* Review 03: a retry that is still inside its age goes with the age it has
 * when it is handed over, under its own counter (the component verifies
 * it and answers the repeat; test_lost_ack_runs_once shows it runs once).
 * Control 2 (Primary) has no default action on the stub: no hold repeat. */
ZTEST(rm_link, test_retry_carries_its_age)
{
	uint32_t counter_lo;

	pair();
	air.drop_next = 1;
	air.refuse_on_drop = true;
	zassert_ok(rm_link_input(&l, now, 2, true));
	period(true); /* arrives, its acknowledgement lost, the radio busy */
	zassert_equal(air.ri_frames, 1);
	zassert_equal(air.last_age, 0u, "the first copy at once");
	counter_lo = air.last_counter_lo;
	period(true);
	air.refuse = false;
	air.refuse_on_drop = false;
	period(true); /* handed over 500 ms after the press */
	zassert_equal(air.ri_frames, 2);
	zassert_equal(air.last_counter_lo, counter_lo, "the same counter");
	zassert_equal(air.last_age, 5u, "500 ms, in 100 ms units");
	zassert_equal(l.n.expired, 0u);
	zassert_ok(rm_link_input(&l, now, 2, false));
	periods(8);
	zassert_false(rm_link_busy(&l));
}

/* Review 03: a press the component may have seen (it went, its
 * acknowledgements did not come back) keeps its release after it expires,
 * so the component's gesture ends. */
ZTEST(rm_link, test_seen_press_keeps_its_release)
{
	pair();
	air.drop_next = 5;
	air.lose_tagged = true;         /* an answered press is not repeated */
	zassert_ok(rm_link_input(&l, now, 2, true));
	periods(5);
	air.lose_tagged = false;
	zassert_true(l.n.expired >= 1u, "the press expired unacknowledged");
	zassert_true(l.down[2], "the component may hold it");
	zassert_ok(rm_link_input(&l, now, 2, false));
	periods(8);
	zassert_true(air.released_frames >= 1, "the release went");
	zassert_false(rm_link_busy(&l));
}

/* Review 09, as owner ruling 23 (2026-12-19) left it: the component
 * restarts while a control is held. Page 48's new id drops the old
 * session's unsent frames (its keep-alives); the release during the rejoin
 * clears the hold, and nothing more is sent for it; a fresh press holds
 * again. Changed by ruling 23: the release is no longer sent under the new
 * id, where it would run as a short press for a press of unknown fate. */
ZTEST(rm_link, test_release_while_rejoining)
{
	struct eq_nvm_slot rec;
	uint8_t slot;
	int frames;
	int released;

	pair();
	zassert_ok(rm_link_input(&l, now, 2, true));
	periods(2);
	slot = l.p.slot;
	eq_nvm_slot_pack(&g.core.slots[slot], &rec);
	component_start();
	zassert_ok(eq_nvm_slot_apply(&g.core, slot, &rec));
	for (int i = 0; i < 30 && !l.rejoin; i++) {
		period(true);
	}
	zassert_true(l.rejoin, "page 48 heard: Request Control again");
	zassert_equal(l.state, RM_READY, "inputs are not held back");
	for (uint8_t k = 0; k < l.q_n; k++) {
		const struct rm_item *it = &l.q[(l.q_head + k) % RM_QUEUE];

		zassert_false(it->kind == RM_ITEM_RI && !(k == 0u && l.busy) &&
			      it->session != l.ctl.session_id,
			      "no frame of the old session left to send");
	}
	released = air.released_frames;
	zassert_ok(rm_link_input(&l, now, 2, false));
	zassert_false(l.down[2]);
	periods(20);
	zassert_false(l.rejoin, "Request Control answered");
	zassert_equal(air.released_frames, released,
		      "no release for a press of the old session");
	zassert_equal(stub_state()->position, 0, "nothing ran for it");
	frames = air.ri_frames;
	periods(20);
	zassert_equal(air.ri_frames, frames, "no keep-alive for the old hold");
	zassert_false(rm_link_busy(&l));
	zassert_ok(rm_link_input(&l, now, 2, true));
	periods(4);
	zassert_true(air.ri_frames >= frames + 3, "a fresh press holds");
	zassert_ok(rm_link_input(&l, now, 2, false));
	periods(8);
	zassert_false(rm_link_busy(&l));
}

/* Review 09: a release while the link is not ready clears the local hold
 * and its unsent keep-alives, though it cannot be sent. */
ZTEST(rm_link, test_release_outside_ready_clears_hold)
{
	pair();
	air.refuse = true;
	zassert_ok(rm_link_input(&l, now, 2, true));
	periods(2); /* keep-alives queue behind the press */
	l.state = RM_JOINING;
	zassert_equal(rm_link_input(&l, now, 2, false), -ENOTCONN);
	zassert_false(l.down[2]);
	for (uint8_t k = 0; k < l.q_n; k++) {
		const struct rm_item *it = &l.q[(l.q_head + k) % RM_QUEUE];

		zassert_false(it->kind == RM_ITEM_RI && it->action == 2u, "no keep-alive left");
	}
}

/* ── An input nobody answers (bench, 2026-12-23) ────────────────────────── */

/* The component restarts and its first page 48 goes by while the remote's
 * channel is closed; the next one comes only when it is asked for. */
static void cold_restart(void)
{
	component_reboot();
	for (int i = 0; i < 8; i++) {
		period(false);
	}
	air.no48 = true;
	zassert_not_equal(l.ctl.session_id, g.core.session_id);
}

/* The fault: every press went out under the old session, was acknowledged by
 * the radio and dropped, for ever. The first press is lost, and it is not
 * sent again (ruling 23), but the remote asks for page 48 and the second
 * one runs. The channel stays wanted all that time. */
ZTEST(rm_link, test_unanswered_press_asks_for_the_session)
{
	uint32_t asks;

	pair();
	asks = l.n.session_asks;
	cold_restart();
	zassert_ok(rm_link_input(&l, now, 0, true));
	zassert_ok(rm_link_input(&l, now, 0, false));
	for (int i = 0; i < 6 && l.ctl.session_id != g.core.session_id; i++) {
		period(true);
		zassert_true(rm_link_busy(&l), "the channel stays open (%d)", i);
	}
	zassert_equal(l.ctl.session_id, g.core.session_id, "asked, and heard");
	zassert_equal(l.n.session_asks, asks + 1u);
	zassert_equal(l.n.unheard, 1u);
	periods(12);
	zassert_false(l.rejoin);
	zassert_equal(stub_state()->position, 0, "the lost press never runs");
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1, "the second press runs, once");
	periods(20);
	zassert_equal(stub_state()->position, 1);
	zassert_equal(l.n.session_asks, asks + 1u, "not asked again");
	zassert_false(rm_link_busy(&l));
}

/* The same with the control held across it: its *held* go on under the new
 * session, where they renew nothing, and its release is not sent. */
ZTEST(rm_link, test_unanswered_hold_runs_nothing)
{
	int released;

	pair();
	cold_restart();
	zassert_ok(rm_link_input(&l, now, 0, true));
	periods(16);
	zassert_equal(l.ctl.session_id, g.core.session_id);
	released = air.released_frames;
	zassert_ok(rm_link_input(&l, now, 0, false));
	periods(8);
	zassert_equal(air.released_frames, released);
	zassert_equal(stub_state()->position, 0, "no step for a press of unknown fate");
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1);
}

/* Answers that arrive cost nothing: no page 70, in taps and in a hold, also
 * when each comes a message late. */
ZTEST(rm_link, test_answered_presses_ask_nothing)
{
	uint32_t asks;

	pair();
	periods(8);
	asks = l.n.session_asks;
	for (int late = 0; late < 2; late++) {
		air.late_tagged = late != 0;
		for (int i = 0; i < 10; i++) {
			zassert_ok(press((uint8_t)(i & 1), 0));
			zassert_false(rm_link_busy(&l));
		}
		zassert_ok(press(2, 12));
	}
	zassert_equal(l.n.session_asks, asks);
	zassert_equal(air.asks70, 0);
	zassert_equal(l.n.unheard, 0u);
	zassert_equal(stub_state()->position, 0);
}

/* The answer alone is lost, the session is the same: the press ran once, the
 * remote asks once, and page 48 with the id it knows changes nothing. */
ZTEST(rm_link, test_lost_answer_never_runs_twice)
{
	uint32_t asks;

	pair();
	asks = l.n.session_asks;
	air.no48 = true;
	air.lose_tagged = true;
	zassert_ok(press(0, 0));
	zassert_equal(l.n.session_asks, asks + 1u, "%u", l.n.session_asks - asks);
	zassert_equal(stub_state()->position, 1);
	air.lose_tagged = false;
	periods(20);
	zassert_equal(stub_state()->position, 1, "run once");
	zassert_false(l.rejoin, "the same session");
	zassert_false(rm_link_busy(&l));
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 2);
	zassert_equal(l.n.session_asks, asks + 1u);
}

/* Whether a tap ran, and whether it was shown as failed. Of its frames, the *pressed* or
 * both are acknowledged by somebody and do not arrive. */
static void tap_is(uint8_t index, int captured, bool runs, bool shown)
{
	int was = stub_state()->position;
	uint32_t bad = l.n.unconfirmed + l.n.given_up + l.n.not_run;

	air.captured = captured;
	zassert_ok(rm_link_input(&l, now, index, true));
	zassert_ok(rm_link_input(&l, now, index, false));
	periods(10);
	zassert_equal(air.captured, 0);
	zassert_equal(stub_state()->position - was, !runs ? 0 : index == 0u ? 1 : -1,
		      "press %u: ran %d", l.press_id[index], stub_state()->position - was);
	zassert_equal(l.n.unconfirmed + l.n.given_up + l.n.not_run - bad, shown ? 1u : 0u,
		      "press %u: shown %u", l.press_id[index],
		      l.n.unconfirmed + l.n.given_up + l.n.not_run - bad);
	zassert_equal(rm_link_take_failed(&l), shown);
	zassert_false(rm_link_busy(&l));
}

#define GOOD       0, true, false
#define NOT_HEARD  2, false, true

/* Page 35 has 2 bits of the press id. After three presses the component did not accept, the
 * *released* of the fourth has the bits of the newest it did, and is answered *already*: if
 * its *pressed* was lost, the tap did not run, and the rider is told. After any other number
 * it runs. The other controls do not matter, nor does a wrap of the id. */
ZTEST(rm_link, test_a_released_taken_for_another_press)
{
	static const int before_it[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 255 };

	pair();
	for (size_t i = 0; i < 2u * ARRAY_SIZE(before_it); i++) {
		int n = before_it[i / 2u];
		bool taken = n % 4 == 3;

		air.hears = (i & 1u) != 0u ? ENDS : ALL;
		tap_is(0, GOOD);
		tap_is(0, GOOD);
		tap_is(1, GOOD);
		for (int k = 0; k < n; k++) {
			tap_is(0, NOT_HEARD);
		}
		tap_is(1, 1, true, false);
		tap_is(0, 1, !taken, taken);
		tap_is(0, GOOD);
	}
}

/* The *pressed* ran and its answers are lost: *already* to its *released* confirms it, as
 * long as no more than two in a row before it were not accepted. After three it might be
 * the case above. */
ZTEST(rm_link, test_already_confirms_within_three_presses)
{
	pair();
	for (int n = 0; n < 5; n++) {
		tap_is(0, GOOD);
		for (int k = 0; k < n; k++) {
			tap_is(0, NOT_HEARD);
		}
		air.hears = ALREADY;
		tap_is(0, 0, true, n >= 3);
		air.hears = ALL;
	}
}

/* The remote restarts within the session: its ids begin anew and the component's do not. In
 * one alignment of four its first tap does not run when the *pressed* is lost. */
ZTEST(rm_link, test_a_restarted_remote_knows_no_press)
{
	for (int taps = 1; taps <= 8; taps++) {
		struct rm_pairing saved;

		before(NULL);
		pair();
		for (int k = 0; k < taps; k++) {
			tap_is(0, GOOD);
		}
		saved = air.stored;
		rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, &saved);
		if (taps > 4) {
			/* it ran, and nobody can know */
			air.hears = ALREADY;
			tap_is(0, 0, true, true);
			air.hears = ALL;
			continue;
		}
		tap_is(0, 1, taps % 4 != 1, taps % 4 == 1);
		tap_is(0, GOOD);
		tap_is(0, 1, true, false);
	}
}

/* A new session: the component has accepted nothing, so the first tap is as good as after
 * an accepted one, and one that is taken as it is runs after any number. */
ZTEST(rm_link, test_a_new_session_has_no_press_to_mistake)
{
	for (int n = 0; n < 6; n++) {
		before(NULL);
		pair();
		tap_is(0, GOOD);
		component_reboot();
		(void)press(0, 0);
		periods(8);
		zassert_equal(l.ctl.session_id, g.core.session_id);
		(void)rm_link_take_failed(&l);
		for (int k = 0; k < n; k++) {
			tap_is(0, NOT_HEARD);
		}
		if (n < 4) {
			air.hears = ALREADY;
			tap_is(0, 0, true, false);
			air.hears = ALL;
		} else {
			tap_is(0, 1, true, false);
		}
	}
	/* a tap of before, never handed over and made again, is its first press */
	before(NULL);
	pair();
	air.refuse = true;
	zassert_ok(rm_link_input(&l, now, 0, true));
	zassert_ok(rm_link_input(&l, now, 0, false));
	component_reboot();
	air.hears = ALREADY;
	for (int k = 0; k < 30 && !l.rejoin; k++) {
		period(true);
	}
	zassert_true(l.rejoin);
	air.refuse = false;
	periods(20);
	zassert_equal(stub_state()->position, 1);
	zassert_equal(l.n.confirmed, 1u);
	zassert_false(rm_link_take_failed(&l));
}

/* A forged page 48 after a press that ran with its answer lost: the press is
 * not made again under either id, the forged id confirms nothing, and the
 * press made under it gets the component's own page 48. */
ZTEST(rm_link, test_forged_page_48_is_left_again)
{
	struct radiant_act_p48 p48 = { .kind = 0u };
	uint8_t page[8];

	pair();
	air.never48 = true;
	air.lose_tagged = true;
	zassert_ok(rm_link_input(&l, now, 0, true));
	zassert_ok(rm_link_input(&l, now, 0, false));
	periods(2);
	zassert_equal(stub_state()->position, 1);
	p48.session_id = g.core.session_id ^ 0x00A50000u;
	radiant_act_p48_encode(&p48, page);
	rm_link_hear(&l, now, DEVNUM, page, sizeof(page));
	zassert_equal(l.ctl.session_id, p48.session_id);
	zassert_false(l.ctl.confirmed, "a candidate");
	air.lose_tagged = false;
	air.never48 = false;
	air.no48 = true;
	zassert_ok(rm_link_input(&l, now, 0, true));
	zassert_ok(rm_link_input(&l, now, 0, false));
	periods(2);
	zassert_false(l.ctl.confirmed, "still one");
	zassert_equal(air.asks70, 0);
	periods(16);
	zassert_true(air.asks70 >= 1);
	zassert_equal(l.ctl.session_id, g.core.session_id, "its own again");
	zassert_true(l.ctl.confirmed);
	zassert_equal(stub_state()->position, 1, "nothing ran twice, nothing late");
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 2);
}

/* A stranger's page 48s write nothing to flash, also when the component's own answers
 * come between them. A session is stored once, when a tagged answer has confirmed it. */
ZTEST(rm_link, test_forged_page_48_wears_no_flash)
{
	struct radiant_act_p48 p48 = { .kind = 0u };
	struct rm_pairing saved;
	uint8_t page[8];
	uint32_t was;
	int persists;

	pair();
	zassert_ok(press(0, 0));
	was = g.core.session_id;
	zassert_equal(air.stored.session_id, was);
	persists = air.persists;
	for (uint32_t i = 1; i <= 20u; i++) {
		p48.session_id = was ^ (i << 8);
		radiant_act_p48_encode(&p48, page);
		rm_link_hear(&l, now, DEVNUM, page, sizeof(page));
		p48.session_id = was;
		radiant_act_p48_encode(&p48, page);
		rm_link_hear(&l, now, DEVNUM, page, sizeof(page));
		periods(8);
	}
	zassert_true(l.ctl.confirmed, "answers came");
	zassert_equal(l.ctl.session_id, was);
	zassert_equal(air.persists, persists, "%d writes", air.persists - persists);

	/* the component starts again, and so does the lever before any answer */
	component_reboot();
	p48.session_id = g.core.session_id;
	radiant_act_p48_encode(&p48, page);
	rm_link_hear(&l, now, DEVNUM, page, sizeof(page));
	zassert_equal(l.ctl.session_id, g.core.session_id);
	zassert_equal(air.persists, persists);
	zassert_equal(air.stored.session_id, was);
	saved = air.stored;
	rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, &saved);
	rm_link_hear(&l, now, DEVNUM, page, sizeof(page));
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1, "the first press runs");
	periods(8);
	zassert_equal(air.stored.session_id, g.core.session_id);
	zassert_true(air.persists <= persists + 2, "the counter block, and the session");
}

/* Review of 26189c71: the join behind a restart is refused while an input
 * waits for its answer. Nothing asks in that state, so nothing may keep the
 * channel wanted either: it stayed open until the remote was reset. */
ZTEST(rm_link, test_a_failed_join_ends_the_wait)
{
	pair();
	air.never48 = true;
	air.lose_tagged = true;
	zassert_ok(press(0, 0));
	zassert_true(l.unheard);
	l.state = RM_FAILED;
	l.rejoin = false;
	periods(16);
	zassert_false(l.unheard);
	zassert_false(rm_link_busy(&l), "the channel may close");
}

/* Neither an answer nor page 48 ever comes: three asks, a second apart, and
 * the channel may close; presses every second do not ask faster. */
ZTEST(rm_link, test_asks_are_limited)
{
	uint32_t asks;
	int64_t t0;

	pair();
	asks = l.n.session_asks;
	air.never48 = true;
	air.lose_tagged = true;
	zassert_ok(press(0, 0));
	periods(8);
	zassert_equal(l.n.session_asks, asks + 3u, "%u", l.n.session_asks - asks);
	zassert_false(rm_link_busy(&l), "given up");
	periods(8);
	zassert_equal(l.n.session_asks, asks + 3u);
	asks = l.n.session_asks;
	t0 = now;
	for (int i = 0; i < 10; i++) {
		zassert_ok(rm_link_input(&l, now, 2, true));
		zassert_ok(rm_link_input(&l, now, 2, false));
		periods(4);
	}
	zassert_true(l.n.session_asks - asks <= (uint32_t)((now - t0) / 1000), "%u in %d ms",
		     l.n.session_asks - asks, (int)(now - t0));
}

/* ── Leaving (owner ruling 114) ─────────────────────────────────────────── */

/* Until the link has left, in ms. */
static int64_t left_ms(bool listens)
{
	int64_t t0 = now;

	while (l.state == RM_LEAVING && now - t0 < 10000) {
		zassert_true(rm_link_busy(&l), "the channel stays open");
		period(listens);
	}
	zassert_equal(l.state, RM_UNPAIRED);
	zassert_false(rm_link_busy(&l));
	return now - t0;
}

ZTEST(rm_link, test_leave_frees_the_slot)
{
	uint8_t k[16] = { 1u };
	int persists;

	zassert_true(radiant_act_pair_radiant(&g.core, now, k, RADIANT_ACT_ROUTE_APP,
					      RADIANT_ACT_ROLE_RIDER, false) >= 0);
	pair();
	zassert_equal(radiant_act_used_slots(&g.core), 2);
	persists = air.persists;
	zassert_ok(rm_link_input(&l, now, 0u, true));
	rm_link_leave(&l, now);
	zassert_equal(air.stored.valid, 0u, "a power loss from here: not paired");
	zassert_equal(rm_link_input(&l, now, 0u, false), 0);
	zassert_equal(rm_link_input(&l, now, 0u, true), -ENOTCONN);
	zassert_true(left_ms(true) <= RM_LEAVE_MS);
	zassert_equal(l.left, RM_LEFT_FREED);
	zassert_equal(radiant_act_used_slots(&g.core), 1, "its own, and no other");
	zassert_true(g.core.slots[0].used);
	zassert_equal(air.persists, persists + 1, "one write");
	zassert_equal(air.stored.valid, 0u);
	zassert_equal(l.p.devnum, 0u);
	periods(20);
	zassert_equal(l.state, RM_UNPAIRED);
	rm_link_leave(&l, now);
	zassert_equal(l.left, RM_LEFT_NOTHING);
	zassert_equal(l.state, RM_UNPAIRED);
}

ZTEST(rm_link, test_leave_out_of_range)
{
	int64_t ms;

	pair();
	rm_link_leave(&l, now);
	ms = left_ms(false);
	zassert_true(ms >= RM_LEAVE_MS && ms <= RM_LEAVE_MS + 2 * PERIOD_MS, "%d ms", (int)ms);
	zassert_equal(l.left, RM_LEFT_UNHEARD);
	zassert_equal(radiant_act_used_slots(&g.core), 1, "the component does not know");
	zassert_equal(air.stored.valid, 0u);
}

/* It ran, and its answer was lost every time: not claimed. */
ZTEST(rm_link, test_leave_answers_lost)
{
	pair();
	air.lose_tagged = true;
	rm_link_leave(&l, now);
	(void)left_ms(true);
	zassert_equal(l.left, RM_LEFT_UNHEARD);
}

/* The slot went and the first answers were lost (bench, 2026-12-23, 3 of 8): the
 * same command again is answered again, and it is said right. */
ZTEST(rm_link, test_leave_first_answers_lost)
{
	for (int n = 1; n <= 2; n++) {
		pair();
		air.lose_answers = n;
		air.lost_removals = 0;
		rm_link_leave(&l, now);
		zassert_true(left_ms(true) <= RM_LEAVE_MS);
		zassert_equal(air.lost_removals, n);
		zassert_equal(l.left, RM_LEFT_FREED, "%d lost", n);
		zassert_equal(radiant_act_used_slots(&g.core), 0);
	}
}

ZTEST(rm_link, test_leave_after_a_component_restart)
{
	pair();
	component_reboot();
	zassert_equal(radiant_act_used_slots(&g.core), 1);
	rm_link_leave(&l, now);
	(void)left_ms(true);
	zassert_equal(l.left, RM_LEFT_FREED);
	zassert_equal(radiant_act_used_slots(&g.core), 0);
}

/* Without the removal the ninth pairing finds a full table. */
ZTEST(rm_link, test_pairing_again_and_again_never_fills_the_table)
{
	for (int i = 0; i < 20; i++) {
		pair();
		zassert_equal(radiant_act_used_slots(&g.core), 1, "pairing %d", i);
		rm_link_leave(&l, now);
		(void)left_ms(true);
		zassert_equal(l.left, RM_LEFT_FREED, "pairing %d", i);
		zassert_equal(radiant_act_used_slots(&g.core), 0);
	}
}

/* The counter block cannot be stored: presses run while the stored block lasts, then
 * none goes, so no counter comes twice after a restart. Once it can, they go again. */
ZTEST(rm_link, test_no_counter_beyond_the_stored_block)
{
	uint32_t end;
	int refused = 0;

	pair();
	end = air.stored.counter_end;
	air.fail_persist = true;
	for (uint32_t i = 0; i < 2u * RADIANT_ACT_CTL_BLOCK; i++) {
		int rc = press(0, 0);

		zassert_true(rc == 0 || rc == -EIO, "%d", rc);
		refused += rc != 0;
		zassert_true(l.ctl.counter <= end, "counter %u, stored up to %u", l.ctl.counter, end);
	}
	zassert_true(refused > 0);
	zassert_equal(air.stored.counter_end, end);
	zassert_equal(l.p.counter_end, end);

	air.fail_persist = false;
	zassert_ok(rm_link_input(&l, now, 0, true));
	zassert_true(air.stored.counter_end > end);
}

/* Forgotten in the middle of a pairing: its private key does not stay in RAM. */
ZTEST(rm_link, test_forget_while_pairing_wipes_the_private_key)
{
	static const uint8_t none[32];
	uint8_t scalar[32];

	for (int leave = 0; leave < 2; leave++) {
		memset(scalar, 0x5A, sizeof(scalar));
		rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, NULL);
		zassert_ok(rm_link_pair(&l, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar,
					g.core.device_type, 8192u));
		zassert_true(memcmp(l.pairer.scalar, none, 32) != 0);
		if (leave != 0) {
			rm_link_leave(&l, now);
		} else {
			rm_link_forget(&l);
		}
		zassert_mem_equal(l.pairer.scalar, none, 32);
	}
}

/* ── A component that goes away in the rejoin ───────────────────────────── */

/* A quarter of a second with the component away. */
static void away(void)
{
	air.away = true;
	if (air.frame || air.burst) {
		air.frame = false;
		air.burst = false;
		rm_link_sent(&l, now, false);
	}
	now += PERIOD_MS;
	radiant_act_advance(&g.core, now);
	rm_link_tick(&l, now);
}

/* The channel closes in RM_REJOIN_MS, counted from `t0`, and the pairing stays. */
static void rejoin_ends(int64_t t0)
{
	while (rm_link_busy(&l)) {
		zassert_true(now - t0 <= RM_REJOIN_MS + PERIOD_MS, "still busy after %d ms",
			     (int)(now - t0));
		away();
	}
	zassert_true(now - t0 >= RM_REJOIN_MS - PERIOD_MS, "it had %d ms", (int)(now - t0));
	zassert_true(rm_link_idle(&l));
	zassert_equal(l.state, RM_READY);
	zassert_true(l.p.valid != 0u && air.stored.valid != 0u, "the pairing stays");
	for (int i = 0; i < 40; i++) {
		away();
		zassert_true(rm_link_idle(&l), "and it stays quiet");
	}
	air.away = false;
}

/* The component restarts, is heard once and goes: the channel stayed open for ever. The
 * next press asks for the control session again, and runs. */
ZTEST(rm_link, test_a_rejoin_has_an_end)
{
	pair();
	for (int restarts = 1; restarts <= 2; restarts++) {
		component_reboot();
		for (int i = 0; i < 16 && !l.rejoin; i++) {
			period(true);
		}
		zassert_true(l.rejoin);
		rejoin_ends(now);
		zassert_ok(rm_link_input(&l, now, 0, true));
		zassert_true(l.rejoin, "with the press");
		zassert_ok(rm_link_input(&l, now, 0, false));
		periods(20);
		zassert_equal(stub_state()->position, 1);
		zassert_false(l.rejoin, "Request Control answered");
		zassert_equal(l.state, RM_READY);
		zassert_true(rm_link_idle(&l));
	}
}

/* The same while the component is given the description it lost. */
ZTEST(rm_link, test_a_description_sent_again_has_an_end)
{
	struct eq_nvm_slot *r;

	pair();
	r = &flash.slot[l.p.slot];
	memset(r->desc, 0, sizeof(r->desc));
	r->desc_have = 0;
	r->has_desc_rev = 0;
	component_reboot();
	for (int i = 0; i < 40 && l.state != RM_JOINING; i++) {
		period(true);
	}
	zassert_equal(l.state, RM_JOINING);
	rejoin_ends(l.rejoin_t);
	zassert_ok(press(0, 0));
	periods(40);
	zassert_equal(l.state, RM_READY);
	zassert_false(l.rejoin);
	zassert_true(g.core.slots[l.p.slot].has_desc_rev, "described");
	/* the press came before the description: the component does not know the control
	 * and takes it as an event (16.5), which moves nothing */
	zassert_equal(stub_state()->position, 0);
	zassert_ok(press(0, 0));
	zassert_equal(stub_state()->position, 1);
}

/* Anybody can send a page 48. One after the other gives the rejoin no more time. */
ZTEST(rm_link, test_page_48s_do_not_extend_the_rejoin)
{
	struct radiant_act_p48 p48 = { .kind = 0u };
	uint8_t page[8];
	int64_t t0 = now;

	pair();
	for (uint32_t i = 1; i == 1u || rm_link_busy(&l); i++) {
		if (i == 1u) {
			t0 = now;
		}
		zassert_true(now - t0 <= RM_REJOIN_MS + PERIOD_MS, "%d ms", (int)(now - t0));
		p48.session_id = g.core.session_id ^ (i << 8);
		radiant_act_p48_encode(&p48, page);
		rm_link_hear(&l, now, DEVNUM, page, sizeof(page));
		zassert_true(l.rejoin);
		away();
	}
	air.away = false;
}

/* A forgotten record that could not be blanked: the channel closes, and the tries that
 * are left are work with a time. */
ZTEST(rm_link, test_not_idle_while_a_record_waits)
{
	pair();
	periods(8);
	zassert_true(rm_link_idle(&l));
	air.fail_persist = true;
	rm_link_forget(&l);
	zassert_false(rm_link_busy(&l));
	zassert_false(rm_link_idle(&l));
	for (int i = 0; i < 4; i++) {
		now += PERIOD_MS;
		rm_link_tick(&l, now);
	}
	zassert_false(rm_link_idle(&l));
	air.fail_persist = false;
	now += RM_BLANK_RETRY_MS;
	rm_link_tick(&l, now);
	zassert_true(rm_link_idle(&l));
	zassert_equal(air.stored.valid, 0u, "blank");
}
