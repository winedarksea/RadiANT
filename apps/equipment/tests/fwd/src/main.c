/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/equipment/tests/fwd - the forwarding link of src/eq_fwd.c between two
 * gear changer cores: the primary rear (device 3) and its front member
 * (device 4), as kind_shifting.c joins them with
 * CONFIG_EQUIPMENT_SHIFTING_LINK. The channel is the primary's: at each of
 * its slots the primary sends a burst (or its broadcast), and the member
 * answers in the reply slot. Either direction can lose what it carries.
 *
 * Provenance: this project's own specification (docs/radiant-shifting.md
 * 3.6, 9; docs/radiant-actuator.md 12.10, 13.1). No ANT+ document was read
 * for it.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_profile_actuator.h>

#include "eq_fwd.h"

#define SLOT_MS 8              /* the awake grid's slot, about 120 Hz */
#define MEMBER_DEVNUM 4242u
#define REAR_DEVNUM 1717u      /* the primary's own channel */

static const uint8_t K_SLOT[16] = {
	0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
	0x98, 0xA9, 0xBA, 0xCB, 0xDC, 0xED, 0xFE, 0x0F,
};
static const uint8_t ADDR[6] = { 1, 2, 3, 4, 5, 0xC0 };

struct side {
	struct radiant_act_core core;
	struct radiant_act_shifting gc;
	struct radiant_act_shifting_config sc;
	struct radiant_act_config cfg;
	uint32_t rng;
};

static struct side rear;
static struct side front;
static struct eq_fwd_primary pri;
static struct eq_fwd_member mem;
static int64_t now;
static uint8_t seq;
static int lever;              /* the rear's BLE lever slot */
static bool lose_down;         /* the primary's bursts are lost */
static bool lose_up;           /* the member's answers are lost */
static uint8_t lose_up_page;   /* only the member's upstream page this */
static uint8_t *keep_up;       /* a copy of the member's next answer goes here */
static int bursts_heard;       /* complete bursts the member got */
static uint32_t persisted;
/* Forwarding as CONFIG_EQUIPMENT_SHIFTING_RELAY does it: page 62, one part in
 * each slot, `parts_lost` of 100 of them lost. */
static bool in_parts;
static uint32_t parts_lost;
static int parts_sent;
/* A lever or a head unit follows the primary's channel too and acknowledges a
 * burst at the same time as the member: the primary hears neither, repeats
 * the first packet and gives up. */
static bool third_slave;
/* The front's listening lock, fed from every burst the member got as
 * kind_shifting.c feeds it: the master its channel tracked was `heard_from`. */
static struct eq_fwd_lock lock;
static uint16_t heard_from;
static int lock_changes;

static uint32_t rnd(void *user, uint8_t bits)
{
	struct side *s = user;

	s->rng ^= s->rng << 13;
	s->rng ^= s->rng >> 17;
	s->rng ^= s->rng << 5;
	return bits >= 32 ? s->rng : (s->rng & ((1u << bits) - 1u));
}

static const struct radiant_act_io REAR_IO = { .user = &rear, .random = rnd };
static const struct radiant_act_io FRONT_IO = { .user = &front, .random = rnd };

static int persist(void *user, uint32_t end)
{
	(void)user;
	persisted = end;
	return 0;
}

static void side_start(struct side *s, const struct radiant_act_io *io,
		       uint16_t devnum)
{
	zassert_ok(radiant_act_shifting_init(&s->gc, &s->sc));
	radiant_act_config_defaults(&s->cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
	radiant_act_shifting_configure(&s->sc, &s->cfg);
	s->cfg.devnum = devnum;
	s->cfg.has_radiant = true;
	zassert_ok(radiant_act_core_init(&s->core, &s->cfg,
					 &radiant_act_shifting_ops, &s->gc, io,
					 now));
	radiant_act_shifting_start(&s->core);
}

/* The member: a two-gear front at gear 0 taking routed commands, with the
 * primary's coordinator slot given by the app route. */
static void front_start(uint32_t rng)
{
	int slot;

	memset(&front, 0, sizeof(front));
	front.rng = rng;
	radiant_act_shifting_config_defaults(&front.sc);
	front.sc.type = RADIANT_ACT_SHIFTING_FRONT;
	front.sc.max_gears = 2;
	front.sc.gear_count = 2;
	front.sc.gear = 0;
	front.sc.trim_steps = 3;
	front.sc.accepts_routed = true;
	side_start(&front, &FRONT_IO, MEMBER_DEVNUM);
	slot = radiant_act_pair_radiant(&front.core, now, K_SLOT,
					RADIANT_ACT_ROUTE_APP,
					RADIANT_ACT_ROLE_COORDINATOR, false);
	zassert_true(slot >= 0, "pair_radiant %d", slot);
	radiant_act_shifting_set_primary_slot(&front.core, (uint8_t)slot);
	eq_fwd_member_init(&mem, (uint8_t)slot);
}

static void setup(void)
{
	uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	struct radiant_act_proc *p;
	uint8_t cp = 0;

	now = 1000;
	seq = 0;
	lose_down = false;
	lose_up = false;
	lose_up_page = 0;
	keep_up = NULL;
	bursts_heard = 0;
	persisted = 0;
	in_parts = false;
	parts_lost = 0;
	parts_sent = 0;
	third_slave = false;
	memset(&lock, 0, sizeof(lock));
	lock.slot = 0xFF;
	heard_from = REAR_DEVNUM;
	lock_changes = 0;
	memset(&rear, 0, sizeof(rear));
	rear.rng = 0x2468ACE1u;
	radiant_act_shifting_config_defaults(&rear.sc);
	rear.sc.type = RADIANT_ACT_SHIFTING_REAR;
	rear.sc.gear_count = 12;
	rear.sc.gear = 4;
	rear.sc.primary = true;
	rear.sc.max_per_command = 3;
	side_start(&rear, &REAR_IO, REAR_DEVNUM);
	front_start(0x13579BDFu);
	eq_fwd_primary_init(&pri, K_SLOT, mem.slot, MEMBER_DEVNUM, 0, persist,
			    NULL);
	zassert_ok(radiant_act_shifting_attach_member(
		&rear.core, 1, RADIANT_ACT_SHIFTING_FRONT, true, &eq_fwd_link,
		&pri));

	zassert_ok(radiant_act_open_window(&rear.core, now,
					   RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	lever = radiant_act_ble_pair(&rear.core, now, ADDR);
	zassert_true(lever >= 0, "pair %d", lever);
	p = radiant_act_ble_command(&rear.core, now, (uint8_t)lever, request,
				    sizeof(request), &cp);
	zassert_not_null(p, "Request Control: cp %u", cp);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
}

/* One slot of the primary's channel and its reply slot. */
static void slot(void)
{
	uint8_t burst[24];
	uint8_t up[16];
	uint8_t len;

	now += SLOT_MS;
	eq_fwd_primary_time(&pri, now);
	radiant_act_advance(&rear.core, now);
	radiant_act_advance(&front.core, now);
	eq_fwd_member_poll(&mem, &front.core, now);
	if (in_parts) {
		if (eq_fwd_primary_part(&pri, now, burst)) {
			parts_sent++;
			if (!lose_down && rnd(&rear, 16) % 100u >= parts_lost) {
				(void)eq_fwd_member_part(&mem, &front.core, now, burst);
			}
		}
	} else if (eq_fwd_primary_take(&pri, now, burst) && third_slave) {
		(void)eq_fwd_member_burst(&mem, &front.core, now, 0u, false, burst);
	} else if (pri.flight != 0u && !lose_down) {
		for (uint8_t i = 0; i < 3u; i++) {
			struct radiant_act_proc *p =
				eq_fwd_member_burst(&mem, &front.core, now, i,
						    i == 2u, &burst[8u * i]);

			if (eq_fwd_lock_learn(&lock, mem.slot, p, heard_from)) {
				lock_changes++;
			}
		}
		bursts_heard++;
	}
	/* the radio gives a lost one up after its five retries */
	pri.flight_t -= lose_down || third_slave ? 21 : 0;
	eq_fwd_primary_sent(&pri, now, !lose_down && !third_slave);
	if (eq_fwd_member_take(&mem, up, &len)) {
		bool lost = lose_up ||
			    (lose_up_page != 0u && len == 8u && up[0] == lose_up_page);

		if (keep_up != NULL && len == 16u) {
			memcpy(keep_up, up, 16);
			keep_up = NULL;
		}
		if (!lost) {
			eq_fwd_primary_hear(&pri, now, up, len);
		}
		eq_fwd_member_sent(&mem, !lost);
	}
}

static void slots_for(int64_t ms)
{
	int64_t end = now + ms;

	while (now < end) {
		slot();
	}
}

static struct radiant_act_proc *press(uint8_t function)
{
	uint8_t b[7];
	size_t len;
	uint8_t cp = 0;

	seq++;
	len = radiant_act_shifting_input_body(seq, 2, function,
					      RADIANT_ACT_ACTION_PRESSED, seq,
					      0, b);

	return radiant_act_ble_command(&rear.core, now, (uint8_t)lever, b, len,
				       &cp);
}

static void expect(const struct radiant_act_proc *p, uint8_t state,
		   uint8_t reason)
{
	zassert_not_null(p);
	zassert_equal(p->state, state, "state %u, want %u (reason %u)",
		      p->state, state, p->reason);
	zassert_equal(p->reason, reason, "reason %u, want %u", p->reason,
		      reason);
}

ZTEST_SUITE(eq_fwd, NULL, NULL, NULL, NULL, NULL);

/* The member's page 48 reaches the primary in its reply slots: the link
 * has a session, takes the slot's control session (Request Control), and
 * the member's state pages come with it. */
ZTEST(eq_fwd, test_session_learnt_from_the_member)
{
	const uint8_t *p1;
	const uint8_t *p2;

	setup();
	zassert_false(pri.ctl.have_session);
	slots_for(12 * SLOT_MS);
	zassert_true(pri.ctl.have_session);
	zassert_equal(pri.ctl.session_id, front.core.session_id);
	zassert_true(eq_fwd_primary_ready(&pri), "Request Control answered");
	eq_fwd_primary_member_pages(&pri, now, 1000, &p1, &p2);
	zassert_not_null(p1);
	zassert_not_null(p2);
	zassert_equal(p1[0], 1);
	zassert_equal(p2[0], 2);
}

/* A front press at the rear: the rear forwards it, the front shifts, and
 * the verified answer completes the rear's procedure. */
ZTEST(eq_fwd, test_front_press_forwarded_over_the_air)
{
	struct radiant_act_proc *p;

	setup();
	slots_for(12 * SLOT_MS);
	p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	expect(p, RADIANT_ACT_PENDING, RADIANT_ACT_R_WAIT_MEMBER);
	slots_for(400);
	expect(p, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
	zassert_equal(front.gc.gear, 1, "the front moved");
	zassert_equal(rear.gc.gear, 4, "the rear did not");
	zassert_equal(pri.n.commands, 1);
	zassert_true(pri.n.results >= 1);
	zassert_true(mem.n.received >= 2, "Request Control and the shift");
	zassert_equal(front.gc.shift_count & 0x0F, 1, "run once, however often sent");
	zassert_true(persisted > 0, "the counter block was stored first");
	zassert_false(eq_fwd_primary_busy(&pri));
}

/* Bench 2026-12-23: a front that resumed its session after a restart without
 * the slot's control session refused every forwarded press as *stale session*,
 * for as long as it ran: its session id was the one the rear knew. The refusal
 * makes the rear ask for control again, and the next press is run. */
ZTEST(eq_fwd, test_control_lost_in_the_same_session_is_asked_again)
{
	struct radiant_act_proc *p;

	setup();
	slots_for(12 * SLOT_MS);
	zassert_true(eq_fwd_primary_ready(&pri));
	front.core.slots[mem.slot].session_active = false;
	p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(400);
	expect(p, RADIANT_ACT_REJECTED, RADIANT_ACT_R_STALE_SESSION);
	zassert_true(front.core.slots[mem.slot].session_active, "asked again");
	zassert_true(eq_fwd_primary_ready(&pri));
	p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(400);
	expect(p, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
	zassert_equal(front.gc.gear, 1);
}

/* The same refusal heard again, late or replayed, after control was given
 * again: it changes nothing. */
ZTEST(eq_fwd, test_a_replayed_refusal_does_not_take_control)
{
	uint8_t up[16];

	setup();
	slots_for(12 * SLOT_MS);
	front.core.slots[mem.slot].session_active = false;
	keep_up = up;
	(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(400);
	zassert_is_null(keep_up, "the refusal was heard");
	zassert_true(eq_fwd_primary_ready(&pri));
	eq_fwd_primary_hear(&pri, now, up, sizeof(up));
	zassert_true(eq_fwd_primary_ready(&pri));
}

/* A front that never keeps the control session: one Request Control for each
 * refused press, none of the link's own accord. */
ZTEST(eq_fwd, test_control_lost_for_good_does_not_loop)
{
	uint32_t asked = 0;
	uint32_t last;

	setup();
	slots_for(12 * SLOT_MS);
	last = pri.rc_counter;
	for (int k = 0; k < 5; k++) {
		int64_t end = now + 4000;
		struct radiant_act_proc *p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);

		while (now < end) {
			front.core.slots[mem.slot].session_active = false;
			slot();
			if (pri.rc_counter != last) {
				last = pri.rc_counter;
				asked++;
			}
		}
		expect(p, RADIANT_ACT_REJECTED, RADIANT_ACT_R_STALE_SESSION);
	}
	zassert_equal(asked, 5, "%u", asked);
}

/* The front begins a new session while a press is under way that it refused
 * as stale in the old one, the refusal still unheard: the press ends, and the
 * next one is run. */
ZTEST(eq_fwd, test_new_session_while_a_refused_press_is_under_way)
{
	struct radiant_act_proc *p;

	setup();
	slots_for(12 * SLOT_MS);
	front.core.slots[mem.slot].session_active = false;
	lose_up = true;
	p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(3 * SLOT_MS);
	front_start(0x5A5A1234u);
	lose_up = false;
	slots_for(3000);
	zassert_true(radiant_act_state_terminal(p->state));
	zassert_equal(front.gc.gear, 0, "not run in the new session");
	zassert_true(eq_fwd_primary_ready(&pri));
	p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(400);
	expect(p, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
}

/* Bench 2026-12-23, round 24: the radio acknowledged page 48 and the primary
 * did not keep it. The member says it again until a command comes, and then
 * no more. */
ZTEST(eq_fwd, test_page_48_goes_again_until_a_command_comes)
{
	uint32_t told;

	setup();
	eq_fwd_member_poll(&mem, &front.core, now);
	for (int i = 0; i < 3; i++) {           /* page 48, 1 and 2 */
		uint8_t up[16];
		uint8_t len;

		zassert_true(eq_fwd_member_take(&mem, up, &len));
		zassert_equal(up[0], i == 0 ? RADIANT_ACT_PAGE_DISCOVERY : i);
		eq_fwd_member_sent(&mem, true);
	}
	slots_for(EQ_FWD_TELL_MS - 2 * SLOT_MS);
	zassert_false(pri.ctl.have_session);
	slots_for(200);
	zassert_true(pri.ctl.have_session);
	zassert_true(eq_fwd_primary_ready(&pri));
	told = (uint32_t)mem.told_t;
	slots_for(3 * EQ_FWD_TELL_MAX_MS);
	zassert_equal((uint32_t)mem.told_t, told, "said once more only");
}

/* No page 48 from the member yet: the command cannot be sent, and the
 * press fails *member missing* at once. */
ZTEST(eq_fwd, test_no_session_is_member_missing)
{
	struct radiant_act_proc *p;

	setup();
	lose_up = true;
	slots_for(12 * SLOT_MS);
	zassert_false(pri.ctl.have_session);
	p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(SLOT_MS);
	expect(p, RADIANT_ACT_FAILED, RADIANT_ACT_R_MEMBER_MISSING);
	zassert_equal(bursts_heard, 0);
	zassert_equal(front.gc.gear, 0);
}

/* The answers are lost for a while: the primary sends the burst again every
 * EQ_FWD_ANSWER_MS, the member runs it once and answers each copy, and the press
 * completes once an answer gets through. */
ZTEST(eq_fwd, test_lost_answers_resent_and_run_once)
{
	struct radiant_act_proc *p;

	setup();
	slots_for(12 * SLOT_MS);
	lose_up = true;
	p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(300);
	zassert_between_inclusive(bursts_heard, 4, 5, "with Request Control: %d", bursts_heard);
	expect(p, RADIANT_ACT_PENDING, RADIANT_ACT_R_WAIT_MEMBER);
	lose_up = false;
	slots_for(400);
	expect(p, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
	zassert_equal(front.gc.gear, 1, "one shift, not one per copy");
	zassert_equal(front.gc.shift_count & 0x0F, 1);
}

/* A press whose first burst had to wait for its slot (the grid, an answer
 * expected, Bluetooth) says how old it is: the member counts its age from
 * there. */
ZTEST(eq_fwd, test_first_burst_says_its_age)
{
	uint8_t burst[24];

	setup();
	slots_for(12 * SLOT_MS);
	(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	now += 200;
	zassert_true(eq_fwd_primary_take(&pri, now, burst));
	zassert_equal(burst[0], RADIANT_ACT_PAGE_COMMAND);
	/* 1280 ms less the 1000 ms of a press and the flight, and its age */
	zassert_equal(burst[1] >> 4, radiant_act_max_age_code(1280));
	zassert_equal(burst[7],
		      radiant_act_age_so_far_byte(280 + EQ_FWD_FLIGHT_MS + 200),
		      "age %u", burst[7]);
}

/* A press lives 1000 ms from when the rear took it, not 640: a burst built
 * just inside that runs, one built after it is refused, and none is built once
 * the time is over. The flight is taken off, so no shift begins later. */
ZTEST(eq_fwd, test_forwarded_press_lives_its_whole_time)
{
	static const int at[] = { 0, 630, 700, 830, 840, 850, 900, 990, 1000 };

	for (size_t i = 0; i < ARRAY_SIZE(at); i++) {
		struct radiant_act_proc *p = NULL;
		uint8_t burst[24];

		setup();
		slots_for(12 * SLOT_MS);
		(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
		now += at[i];
		zassert_true(eq_fwd_primary_take(&pri, now, burst), "%d ms", at[i]);
		radiant_act_advance(&front.core, now);
		for (uint8_t k = 0; k < 3u; k++) {
			p = eq_fwd_member_burst(&mem, &front.core, now, k, k == 2u,
						&burst[8u * k]);
		}
		zassert_not_null(p);
		zassert_equal(p->state == RADIANT_ACT_EXPIRED,
			      at[i] > 1000 - EQ_FWD_FLIGHT_MS, "%d ms: state %u",
			      at[i], p->state);
	}
	setup();
	slots_for(12 * SLOT_MS);
	(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	now += 1001;
	{
		uint8_t burst[24];

		zassert_false(eq_fwd_primary_take(&pri, now, burst), "over");
	}
}

/* A controller may give a press a longer maximum age: forwarded, it lives
 * 1000 ms all the same. */
ZTEST(eq_fwd, test_forwarded_press_lives_no_longer_than_1000_ms)
{
	uint8_t body[5];
	size_t len = radiant_act_shifting_shift_body(1, 1, 0xFF, body);

	body[len++] = RADIANT_ACT_CR_FORWARDED << 4;
	for (int k = 0; k < 2; k++) {
		struct radiant_act_proc *p = NULL;
		uint8_t burst[24];
		uint32_t handle;

		setup();
		slots_for(12 * SLOT_MS);
		eq_fwd_primary_time(&pri, now);
		zassert_true(eq_fwd_link.send(&pri, body, len, 5120, &handle));
		now += k == 0 ? 840 : 850;
		zassert_true(eq_fwd_primary_take(&pri, now, burst));
		radiant_act_advance(&front.core, now);
		for (uint8_t i = 0; i < 3u; i++) {
			p = eq_fwd_member_burst(&mem, &front.core, now, i, i == 2u,
						&burst[8u * i]);
		}
		zassert_not_null(p);
		zassert_equal(p->state == RADIANT_ACT_EXPIRED, k == 1, "%d: state %u", k,
			      p->state);
	}
}

/* The bursts are lost: nothing reaches the member, and the rear gives up
 * after its 2 s (asked again once at 1 s). */
ZTEST(eq_fwd, test_lost_bursts_time_out)
{
	struct radiant_act_proc *p;

	setup();
	slots_for(12 * SLOT_MS);
	lose_down = true;
	p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(1500);
	expect(p, RADIANT_ACT_PENDING, RADIANT_ACT_R_WAIT_MEMBER);
	slots_for(700);
	expect(p, RADIANT_ACT_FAILED, RADIANT_ACT_R_TIMEOUT);
	zassert_equal(front.gc.gear, 0);
	lose_down = false;
	slots_for(500);
	zassert_equal(front.gc.gear, 0, "never run late");
}

/* The front was heard (its session is known) and is gone before it answered
 * Request Control. Every burst takes a slot of the rear's own channel, so
 * the asking is bounded: a try is two steps of 30 slots with broadcasts between
 * its bursts, and the tries come further and further apart. Before 2026-12-22 it filled two slots in three
 * for as long as the front was away. */
ZTEST(eq_fwd, test_absent_front_is_asked_less_and_less)
{
	uint32_t sent;
	uint32_t first;
	int64_t t0;

	setup();
	lose_down = true;
	slots_for(12 * SLOT_MS);
	zassert_true(pri.ctl.have_session);
	lose_up = true;                 /* gone */
	slots_for(1300);
	first = pri.n.sent;
	zassert_true(first >= 10u, "a try is several bursts: %u", first);
	zassert_true(first <= 20u, "a try is bounded: %u", first);
	slots_for(60000);               /* the waits grow to the longest */
	sent = pri.n.sent;
	zassert_true(sent <= 6u * 20u, "the first minute: %u bursts", sent);
	slots_for(60000);
	zassert_true(pri.n.sent - sent <= 2u * 20u, "a minute later: %u",
		     pri.n.sent - sent);
	zassert_false(eq_fwd_primary_ready(&pri));

	/* It wakes: it finds this channel and sends its pages, and is taken
	 * at once whatever was left of the wait. */
	lose_down = false;
	lose_up = false;
	t0 = now;
	while (now - t0 < 10000 && !eq_fwd_primary_ready(&pri)) {
		slot();
	}
	zassert_true(now - t0 <= EQ_FWD_REFRESH_MS + 500, "picked up after %d ms",
		     (int)(now - t0));
}

/* A front that is heard but never gets the command (a one-way link) is
 * asked at a bounded rate too, and the rear keeps the most of its slots. */
ZTEST(eq_fwd, test_heard_front_that_never_answers_is_bounded)
{
	uint32_t sent;
	int64_t t0;

	setup();
	lose_down = true;
	slots_for(20000);
	sent = pri.n.sent;
	slots_for(60000);
	sent = pri.n.sent - sent;
	zassert_true(sent >= 9u * 10u, "still asked: %u", sent);
	zassert_true(sent <= 11u * 20u, "at most one slot in twelve: %u", sent);
	lose_down = false;
	t0 = now;
	while (now - t0 < 10000 && !eq_fwd_primary_ready(&pri)) {
		slot();
	}
	zassert_true(now - t0 <= 6500);
}

/* A link so slow that each answer comes after the next try has begun: the
 * answer to an earlier Request Control opens the control session, and one to
 * an earlier Set Controller Role confirms the grouping. */
ZTEST(eq_fwd, test_late_answers_to_the_links_commands_count)
{
	struct {
		int64_t at;
		uint8_t len;
		uint8_t up[16];
	} q[64];
	size_t head = 0;
	size_t tail = 0;
	const int64_t t0 = 1000;

	setup();
	/* as after a grouping whose Set Role went unanswered */
	eq_fwd_primary_verify_role(&pri);
	while (now - t0 < 15000 && !eq_fwd_primary_ready(&pri)) {
		uint8_t burst[24];
		uint8_t up[16];
		uint8_t len;

		now += SLOT_MS;
		eq_fwd_primary_time(&pri, now);
		radiant_act_advance(&front.core, now);
		eq_fwd_member_poll(&mem, &front.core, now);
		if (eq_fwd_primary_take(&pri, now, burst)) {
			for (uint8_t i = 0; i < 3u; i++) {
				(void)eq_fwd_member_burst(&mem, &front.core, now, i,
							  i == 2u, &burst[8u * i]);
			}
		}
		eq_fwd_primary_sent(&pri, now, true);
		if (eq_fwd_member_take(&mem, up, &len)) {
			eq_fwd_member_sent(&mem, true);
			if (len == 16u || up[0] == RADIANT_ACT_PAGE_DISCOVERY) {
				zassert_true(tail - head < ARRAY_SIZE(q));
				q[tail % ARRAY_SIZE(q)].at = now + 1800;
				q[tail % ARRAY_SIZE(q)].len = len;
				memcpy(q[tail % ARRAY_SIZE(q)].up, up, 16);
				tail++;
			}
		}
		if (head != tail && q[head % ARRAY_SIZE(q)].at <= now) {
			eq_fwd_primary_hear(&pri, now, q[head % ARRAY_SIZE(q)].up,
					    q[head % ARRAY_SIZE(q)].len);
			head++;
		}
	}
	zassert_true(eq_fwd_primary_ready(&pri));
	zassert_equal(EQ_FWD_VERIFY_OK, eq_fwd_primary_verified(&pri));
	zassert_true(now - t0 < 8000, "after %d ms", (int)(now - t0));
}

/* The member restarts (a new session): its page 48 goes up again, the
 * primary takes the new session, and the next press runs. */
ZTEST(eq_fwd, test_member_restart_new_session)
{
	struct radiant_act_proc *p;
	uint32_t old;

	setup();
	slots_for(12 * SLOT_MS);
	old = pri.ctl.session_id;
	front_start(0x0BADF00Du);
	slots_for(12 * SLOT_MS);
	zassert_not_equal(front.core.session_id, old);
	zassert_equal(pri.ctl.session_id, front.core.session_id);
	zassert_true(eq_fwd_primary_ready(&pri), "control again");
	p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(400);
	expect(p, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
	zassert_equal(front.gc.gear, 1);
}

/* The 0x22 leader's front side comes from the member's relayed pages:
 * after a forwarded shift the leader shows front gear 1 of 2. */
ZTEST(eq_fwd, test_leader_front_from_the_relayed_pages)
{
	struct radiant_act_shifting_leader l;
	const uint8_t *p1;
	const uint8_t *p2;

	setup();
	slots_for(12 * SLOT_MS);
	(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(600);
	eq_fwd_primary_member_pages(&pri, now, 2000, &p1, &p2);
	zassert_not_null(p1);
	radiant_act_shifting_leader(&rear.core, p1, p2, &l);
	zassert_equal(l.gear_rear, 4);
	zassert_equal(l.total_rear, 12);
	zassert_equal(l.gear_front, 1);
	zassert_equal(l.total_front, 2);
}

/* Review 11: a steady front gear stays known to the 0x22 leader. The
 * member sends its pages 1 and 2 again every EQ_FWD_REFRESH_MS though
 * nothing changes, so after 4 s, and 10 s, the leader still reads front
 * gear 1 of 2 with its 3 s staleness rule; real loss still expires it. */
ZTEST(eq_fwd, test_leader_front_stays_known_while_steady)
{
	struct radiant_act_shifting_leader l;
	const uint8_t *p1;
	const uint8_t *p2;

	setup();
	slots_for(12 * SLOT_MS);
	(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(600);
	for (int i = 0; i < 2; i++) {
		slots_for(i == 0 ? 4000 : 6000);
		eq_fwd_primary_member_pages(&pri, now, 3000, &p1, &p2);
		zassert_not_null(p1, "page 1 fresh after %d s", i == 0 ? 4 : 10);
		zassert_not_null(p2);
		radiant_act_shifting_leader(&rear.core, p1, p2, &l);
		zassert_equal(front.gc.gear, 1);
		zassert_equal(l.gear_front, 1, "front gear, not unknown");
		zassert_equal(l.total_front, 2);
	}
	/* the member's answers stop: after 3 s the front reads unknown */
	lose_up = true;
	slots_for(3100);
	eq_fwd_primary_member_pages(&pri, now, 3000, &p1, &p2);
	zassert_is_null(p1, "a lost member still expires");
	zassert_is_null(p2);
	radiant_act_shifting_leader(&rear.core, p1, p2, &l);
	zassert_equal(l.gear_front, 7u, "7 unknown");
}

/* Review 11: each relayed page has its own age. With page 2 lost and page
 * 1 still arriving, page 1 stays and page 2 expires; page 1 does not
 * refresh page 2's age. */
ZTEST(eq_fwd, test_member_pages_age_apart)
{
	const uint8_t *p1;
	const uint8_t *p2;

	setup();
	slots_for(12 * SLOT_MS);
	slots_for(600);
	eq_fwd_primary_member_pages(&pri, now, 3000, &p1, &p2);
	zassert_not_null(p1);
	zassert_not_null(p2);
	lose_up_page = 2u;
	slots_for(3500);
	eq_fwd_primary_member_pages(&pri, now, 3000, &p1, &p2);
	zassert_not_null(p1, "page 1 still refreshed");
	zassert_is_null(p2, "page 2 older than 3 s");
	lose_up_page = 0u;
	slots_for(1500);
	eq_fwd_primary_member_pages(&pri, now, 3000, &p1, &p2);
	zassert_not_null(p2, "page 2 back with its next refresh");
}

/* A queued upstream message the radio could not deliver is tried again,
 * then given up; a lost page 48 is queued once more. */
ZTEST(eq_fwd, test_member_upstream_retries)
{
	uint8_t up[16];
	uint8_t len;

	setup();
	eq_fwd_member_poll(&mem, &front.core, now);
	zassert_true(eq_fwd_member_take(&mem, up, &len));
	zassert_equal(len, 8);
	zassert_equal(up[0], RADIANT_ACT_PAGE_DISCOVERY);
	zassert_false(eq_fwd_member_take(&mem, up, &len), "one at a time");
	for (unsigned int i = 0; i < EQ_FWD_UP_TRIES; i++) {
		eq_fwd_member_sent(&mem, false);
		if (i + 1u < EQ_FWD_UP_TRIES) {
			zassert_true(eq_fwd_member_take(&mem, up, &len));
			zassert_equal(up[0], RADIANT_ACT_PAGE_DISCOVERY);
		}
	}
	zassert_equal(mem.n.up_failed, 1);
	zassert_false(mem.told);
	eq_fwd_member_poll(&mem, &front.core, now);
	zassert_true(mem.told, "page 48 queued again");
}

/* ── The front's listening lock (shifting 3.7) ──────────────────────────── */

/* Ungrouped, the listening channel takes any rear (the configured one, 0
 * the first found). The first burst of the primary's coordinator slot,
 * verified under its key (here its Request Control), locks it to the rear
 * that sent it; later bursts from it change nothing. */
ZTEST(eq_fwd, test_listen_lock_learnt_from_the_primary)
{
	setup();
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), 0u, "not grouped yet");
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 55u), 55u, "the configured rear");
	slots_for(12 * SLOT_MS);
	zassert_true(eq_fwd_primary_ready(&pri));
	zassert_equal(lock_changes, 1);
	zassert_equal(lock.slot, mem.slot);
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), REAR_DEVNUM);
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 55u), REAR_DEVNUM,
		      "the lock over the configured rear");
	(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(400);
	zassert_equal(lock_changes, 1, "the same rear again: nothing to store");
}

/* What does not lock: a burst under another key (a rear grouped with some
 * other front, or none), a procedure of another slot, a master not known. */
ZTEST(eq_fwd, test_listen_lock_only_by_the_primarys_key)
{
	static const uint8_t K_OTHER[16] = {
		0xA5, 0x5A, 0xA5, 0x5A, 0xA5, 0x5A, 0xA5, 0x5A,
		0xA5, 0x5A, 0xA5, 0x5A, 0xA5, 0x5A, 0xA5, 0x5A,
	};
	static const uint8_t body[4] = {
		RADIANT_ACT_OP_REQUEST_CONTROL, 0xFFu, 0xFDu, 0xFFu,
	};
	struct radiant_act_ctl other;
	struct radiant_act_proc fake;
	struct radiant_act_proc *p = NULL;
	uint8_t burst[24];
	uint32_t counter;

	setup();
	radiant_act_ctl_init(&other, K_OTHER, mem.slot, RADIANT_ACT_SHIFTING_DEVICE_TYPE,
			     MEMBER_DEVNUM, 0, NULL);
	zassert_ok(radiant_act_ctl_set_session(&other, front.core.session_id));
	zassert_ok(radiant_act_ctl_command(&other, now, body, sizeof(body), 0, burst,
					   &counter));
	for (uint8_t i = 0; i < 3u; i++) {
		p = eq_fwd_member_burst(&mem, &front.core, now, i, i == 2u, &burst[8u * i]);
	}
	zassert_is_null(p, "not verified under the slot's key");
	zassert_false(eq_fwd_lock_learn(&lock, mem.slot, p, 2828u));

	memset(&fake, 0, sizeof(fake));
	fake.slot = (uint8_t)(mem.slot + 1u);
	fake.transport = RADIANT_ACT_TRANSPORT_RADIANT;
	fake.has_counter = true;
	zassert_false(eq_fwd_lock_learn(&lock, mem.slot, &fake, 2828u), "another slot");
	fake.slot = mem.slot;
	zassert_false(eq_fwd_lock_learn(&lock, mem.slot, &fake, 0u), "no master known");
	zassert_false(eq_fwd_lock_learn(&lock, 0xFFu, &fake, 2828u), "not grouped");
	fake.transport = RADIANT_ACT_TRANSPORT_BLE;
	zassert_false(eq_fwd_lock_learn(&lock, mem.slot, &fake, 2828u), "not over RadiANT");
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), 0u);
	radiant_act_ctl_destroy(&other);
}

/* A regrouping (a new coordinator slot) or an ungrouping (none) lets the
 * lock go: the channel searches for any rear again and the new primary's
 * first verified burst locks it anew. The same slot keeps it. */
ZTEST(eq_fwd, test_listen_lock_let_go_on_regroup)
{
	uint8_t old_slot;
	int slot;

	setup();
	slots_for(12 * SLOT_MS);
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), REAR_DEVNUM);
	zassert_false(eq_fwd_lock_follow(&lock, mem.slot), "the same grouping");
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), REAR_DEVNUM);
	zassert_true(eq_fwd_lock_follow(&lock, 0xFFu), "ungrouped");
	zassert_equal(eq_fwd_lock_devnum(&lock, 0xFFu, 0u), 0u);
	zassert_false(eq_fwd_lock_follow(&lock, 0xFFu), "nothing left to let go");

	/* regrouped with a rear of another device number, by the shell */
	old_slot = mem.slot;
	(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	slots_for(400);
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), REAR_DEVNUM,
		      "locked again by the next burst");
	slot = radiant_act_pair_radiant(&front.core, now, K_SLOT, RADIANT_ACT_ROUTE_APP,
					RADIANT_ACT_ROLE_COORDINATOR, false);
	zassert_true(slot >= 0 && (uint8_t)slot != old_slot, "slot %d", slot);
	eq_fwd_member_init(&mem, (uint8_t)slot);
	zassert_true(eq_fwd_lock_follow(&lock, mem.slot), "a new grouping");
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), 0u, "any rear again");
	eq_fwd_primary_init(&pri, K_SLOT, mem.slot, MEMBER_DEVNUM, persisted, persist, NULL);
	heard_from = 2828u;
	lock_changes = 0;
	slots_for(24 * SLOT_MS);
	zassert_equal(lock_changes, 1);
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), 2828u);
}

/* The stored record ("eq/glst") is the struct as it is: 4 bytes. Loaded
 * against the front's coordinator slot at boot, it holds for that slot and
 * is let go for any other. */
ZTEST(eq_fwd, test_listen_lock_stored_record)
{
	struct eq_fwd_lock k = { .devnum = REAR_DEVNUM, .slot = 3u };

	zassert_equal(sizeof(k), 4u, "the stored record's size");
	zassert_false(eq_fwd_lock_follow(&k, 3u));
	zassert_equal(eq_fwd_lock_devnum(&k, 3u, 0u), REAR_DEVNUM);
	zassert_equal(eq_fwd_lock_devnum(&k, 4u, 0u), 0u, "not for another slot");
	zassert_true(eq_fwd_lock_follow(&k, 4u));
	zassert_equal(k.devnum, 0u);
	zassert_equal(k.slot, 0xFFu);
}

/* â”€â”€ Skipping a rear that is not the front's own (owner ruling 31) â”€â”€â”€â”€â”€â”€â”€ */

#define FOREIGN_DEVNUM 2828u   /* a rear of another bike, in reach */

static struct eq_fwd_skip skip;

/* The front grouped at `now`, its channel open on the wildcard. */
static void skip_start(void)
{
	eq_fwd_skip_init(&skip, now);
	zassert_false(eq_fwd_skip_follow(&skip, mem.slot, now), "nothing skipped yet");
}

static enum eq_fwd_skip_do skip_at(int64_t t, uint16_t tracked, int64_t *wait)
{
	return eq_fwd_skip_check(&skip, &lock, mem.slot, t, tracked, wait);
}

/* Grouped and not locked, a foreign rear tracked: nothing is skipped
 * before EQ_FWD_SKIP_MS, and the wait says when to ask again. A channel
 * that only now found its rear gets the time again. */
ZTEST(eq_fwd, test_listen_skip_none_before_the_time)
{
	int64_t wait = 0;

	setup();
	skip_start();
	zassert_equal(skip_at(now + EQ_FWD_SKIP_MS - 1, FOREIGN_DEVNUM, &wait),
		      EQ_FWD_SKIP_NONE);
	zassert_equal(wait, 1);
	eq_fwd_skip_start(&skip, now + 5000);   /* found a rear 5 s on */
	zassert_equal(skip_at(now + EQ_FWD_SKIP_MS, FOREIGN_DEVNUM, &wait),
		      EQ_FWD_SKIP_NONE);
	zassert_equal(wait, 5000);
	zassert_equal(skip.n, 0u);
}

/* Grouped and still not locked EQ_FWD_SKIP_MS on: the rear tracked is
 * skipped (the channel reopens excluding it), and the next one tracked
 * gets its own EQ_FWD_SKIP_MS. */
ZTEST(eq_fwd, test_listen_skip_after_the_time)
{
	int64_t t;
	int64_t wait = 0;

	setup();
	skip_start();
	t = now + EQ_FWD_SKIP_MS;
	zassert_equal(skip_at(t, FOREIGN_DEVNUM, &wait), EQ_FWD_SKIP_NEXT);
	zassert_equal(skip.n, 1u);
	zassert_equal(skip.dn[0], FOREIGN_DEVNUM);
	zassert_equal(wait, EQ_FWD_SKIP_MS);
	zassert_equal(skip_at(t + 1, 3939u, &wait), EQ_FWD_SKIP_NONE,
		      "the next rear has its own time");
	zassert_equal(skip_at(t + EQ_FWD_SKIP_MS, 3939u, &wait), EQ_FWD_SKIP_NEXT);
	zassert_equal(skip.n, 2u);
	zassert_equal(skip.dn[1], 3939u);
}

/* Locked to its own rear (its Request Control verified): nothing is ever
 * skipped, and the wait says not to ask until something changes. */
ZTEST(eq_fwd, test_listen_skip_none_once_locked)
{
	int64_t wait = 0;

	setup();
	skip_start();
	slots_for(12 * SLOT_MS);
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), REAR_DEVNUM);
	zassert_equal(skip_at(now + 6 * EQ_FWD_SKIP_MS, REAR_DEVNUM, &wait),
		      EQ_FWD_SKIP_NONE);
	zassert_equal(wait, -1);
	zassert_equal(skip.n, 0u);
}

/* The rears skipped are let go once the lock is learnt (the app clears
 * the set; a check under the lock empties it too). */
ZTEST(eq_fwd, test_listen_skip_set_clears_on_lock)
{
	int64_t wait = 0;

	setup();
	lose_down = true;               /* tracking a foreign rear: no burst */
	skip_start();
	zassert_equal(skip_at(now + EQ_FWD_SKIP_MS, FOREIGN_DEVNUM, &wait),
		      EQ_FWD_SKIP_NEXT);
	zassert_equal(skip_at(now + 2 * EQ_FWD_SKIP_MS, 3939u, &wait),
		      EQ_FWD_SKIP_NEXT);
	zassert_equal(skip.n, 2u);
	lose_down = false;              /* its own rear, found */
	slots_for(2000);
	zassert_equal(lock_changes, 1);
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), REAR_DEVNUM);
	zassert_equal(skip_at(now, REAR_DEVNUM, &wait), EQ_FWD_SKIP_NONE);
	zassert_equal(skip.n, 0u, "a check under the lock empties the set");

	skip.dn[0] = FOREIGN_DEVNUM;
	skip.n = 1u;
	eq_fwd_skip_clear(&skip);
	zassert_equal(skip.n, 0u);
}

/* A regrouping or an ungrouping lets the skipped rears go (the channel's
 * exclusion list with them), and a new grouping has EQ_FWD_SKIP_MS from
 * when it was made. The same grouping keeps them. */
ZTEST(eq_fwd, test_listen_skip_set_clears_on_regroup)
{
	int64_t t;
	int64_t wait = 0;
	uint8_t old_slot;

	setup();
	skip_start();
	t = now + EQ_FWD_SKIP_MS;
	zassert_equal(skip_at(t, FOREIGN_DEVNUM, &wait), EQ_FWD_SKIP_NEXT);
	zassert_false(eq_fwd_skip_follow(&skip, mem.slot, t), "the same grouping");
	zassert_equal(skip.n, 1u);

	old_slot = mem.slot;
	mem.slot = (uint8_t)(old_slot + 1u);   /* regrouped */
	zassert_true(eq_fwd_skip_follow(&skip, mem.slot, t + 100), "regrouped");
	zassert_equal(skip.n, 0u);
	zassert_equal(skip.slot, mem.slot);
	zassert_equal(skip_at(t + 100 + EQ_FWD_SKIP_MS - 1, 3939u, &wait),
		      EQ_FWD_SKIP_NONE, "the time runs from the regrouping");
	zassert_equal(skip_at(t + 100 + EQ_FWD_SKIP_MS, 3939u, &wait),
		      EQ_FWD_SKIP_NEXT);
	zassert_equal(skip.n, 1u);

	/* a check after an unseen regrouping lets them go as well */
	mem.slot = old_slot;
	zassert_equal(skip_at(t + 30000, 3939u, &wait), EQ_FWD_SKIP_NONE);
	zassert_equal(skip.n, 0u);

	zassert_equal(skip_at(t + 50000, 3939u, &wait), EQ_FWD_SKIP_NEXT);
	zassert_true(eq_fwd_skip_follow(&skip, 0xFFu, t + 50001), "ungrouped");
	zassert_equal(skip.n, 0u);
	zassert_false(eq_fwd_skip_follow(&skip, 0xFFu, t + 50002));
}

/* Never locked out of its own rear. Its own rear tracked while its bursts
 * did not get through is skipped like any; with every rear in reach then
 * skipped, a search that finds nothing for EQ_FWD_SKIP_MS empties the set,
 * so its own rear is found again and locks. A fifth rear to skip starts
 * the set again (a full cycle) rather than growing past the list. */
ZTEST(eq_fwd, test_listen_skip_wraps_to_its_own_rear)
{
	int64_t wait = 0;

	setup();
	lose_down = true;
	skip_start();
	slots_for(EQ_FWD_SKIP_MS);
	zassert_equal(lock_changes, 0);
	zassert_equal(skip_at(now, REAR_DEVNUM, &wait), EQ_FWD_SKIP_NEXT,
		      "its own rear, unheard, skipped");
	zassert_equal(skip.n, 1u);
	zassert_equal(skip_at(now + EQ_FWD_SKIP_MS - 1, 0u, &wait), EQ_FWD_SKIP_NONE);
	zassert_equal(skip_at(now + EQ_FWD_SKIP_MS, 0u, &wait), EQ_FWD_SKIP_AGAIN,
		      "nothing left to find: start over");
	zassert_equal(skip.n, 0u);
	now += EQ_FWD_SKIP_MS;
	lose_down = false;
	slots_for(2000);
	zassert_equal(lock_changes, 1);
	zassert_equal(eq_fwd_lock_devnum(&lock, mem.slot, 0u), REAR_DEVNUM);

	/* a searching channel with nothing skipped has nothing to start over */
	memset(&lock, 0, sizeof(lock));
	lock.slot = 0xFFu;
	skip_start();
	zassert_equal(skip_at(now + EQ_FWD_SKIP_MS, 0u, &wait), EQ_FWD_SKIP_NONE);
	zassert_equal(wait, EQ_FWD_SKIP_MS);

	/* five foreign rears: the fifth starts the set again */
	for (uint16_t i = 0u; i < EQ_FWD_SKIP_MAX; i++) {
		now += EQ_FWD_SKIP_MS;
		zassert_equal(skip_at(now, (uint16_t)(3000u + i), &wait),
			      EQ_FWD_SKIP_NEXT);
	}
	zassert_equal(skip.n, EQ_FWD_SKIP_MAX);
	now += EQ_FWD_SKIP_MS;
	zassert_equal(skip_at(now, 3999u, &wait), EQ_FWD_SKIP_NEXT);
	zassert_equal(skip.n, 1u);
	zassert_equal(skip.dn[0], 3999u);
}

/* Not grouped: the channel takes any rear, as before; nothing is skipped
 * however long it follows one. */
ZTEST(eq_fwd, test_listen_skip_none_when_not_grouped)
{
	int64_t wait = 0;

	setup();
	eq_fwd_skip_init(&skip, now);
	zassert_equal(eq_fwd_skip_check(&skip, &lock, 0xFFu, now + 60000,
					FOREIGN_DEVNUM, &wait),
		      EQ_FWD_SKIP_NONE);
	zassert_equal(wait, -1);
	zassert_equal(skip.n, 0u);
}

/* ── What the radio makes of a burst (shifting 3.6, 5.1.1) ──────────────── */

/* A command waiting, and the link as the bench has it. */
static void forwarded(void)
{
	setup();
	slots_for(40 * SLOT_MS);
	zassert_not_null(press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER));
}

/* The member has it: its answer rides the reply slot of a broadcast, so the
 * primary sends none for EQ_FWD_ANSWER_MS, and then the burst once more. */
ZTEST(eq_fwd, test_acknowledged_burst_leaves_the_answer_its_slots)
{
	uint8_t b[24];
	int64_t t0;

	forwarded();
	zassert_true(eq_fwd_primary_take(&pri, now, b));
	eq_fwd_primary_sent(&pri, now, true);
	for (t0 = now; now < t0 + EQ_FWD_ANSWER_MS; now += SLOT_MS) {
		zassert_false(eq_fwd_primary_take(&pri, now, b), "after %d ms", (int)(now - t0));
	}
	zassert_true(eq_fwd_primary_take(&pri, now, b), "never again");
}

/* Nobody had it: at once again, and from the third on with room for a member
 * that searches to find a broadcast. */
ZTEST(eq_fwd, test_failed_bursts_leave_broadcasts_between_them)
{
	uint8_t b[24];

	forwarded();
	for (unsigned int i = 1u; i <= 6u; i++) {
		zassert_true(eq_fwd_primary_take(&pri, now, b), "burst %u", i);
		now += 3 * SLOT_MS;
		eq_fwd_primary_sent(&pri, now, false);
		for (unsigned int k = 0; i >= EQ_FWD_GAP_AFTER && k < EQ_FWD_GAP_SLOTS; k++) {
			zassert_false(eq_fwd_primary_take(&pri, now, b), "burst %u, slot %u", i, k);
			now += SLOT_MS;
		}
	}
}

/* A burst the radio gives up at once was never on the air: it waits a slot,
 * and the slot the standby beacon kept stays free of the next ones however
 * often that happens. */
ZTEST(eq_fwd, test_burst_never_sent_is_no_failure)
{
	uint8_t b[24];
	unsigned int n = 0;
	int64_t kept;

	forwarded();
	kept = now;
	eq_fwd_primary_standby(&pri, kept);
	for (int k = 0; k < 90; k++) {
		int in = (k + 1) % 30;  /* the slot it would begin in */
		int64_t t = kept + k * 8331 / 1000 + 1;
		bool took = eq_fwd_primary_take(&pri, t, b);

		zassert_false(took && (in == 28 || in == 29), "over the kept slot, %d", k);
		if (took) {
			n++;
			eq_fwd_primary_sent(&pri, t + 1, false);
			zassert_false(eq_fwd_primary_take(&pri, t + 2, b), "not at once");
		}
		zassert_equal(pri.out[0].failed, 0u);
	}
	zassert_true(n > EQ_FWD_KEPT_BURSTS, "%u", n);
	now = kept + 800;
	zassert_true(eq_fwd_primary_take(&pri, now, b));
	eq_fwd_primary_sent(&pri, now + 21, false);
	zassert_equal(pri.out[0].failed, 1u, "this one was");
}

/* The slots before the kept one carry broadcasts, and Bluetooth can have the
 * radio for the last of them, which then says nothing. The burst for the kept
 * slot is taken by time instead. */
ZTEST(eq_fwd, test_burst_for_the_kept_slot_needs_no_slot_before_it)
{
	uint8_t b[24];
	int64_t kept;

	forwarded();
	zassert_equal(eq_fwd_primary_wait(&pri, now), -1, "no kept slot known");
	kept = now;
	eq_fwd_primary_standby(&pri, kept);
	for (int k = 27; k <= 28; k++) {
		int64_t t = kept + k * 8331 / 1000 + 1;
		int32_t wait;

		zassert_false(eq_fwd_primary_take(&pri, t, b), "slot %d", k + 1);
		wait = eq_fwd_primary_wait(&pri, t);
		zassert_true(wait > 0, "%d", wait);
		zassert_within(t + wait, kept + 250 - EQ_FWD_KEPT_LEAD_MS, 1);
		if (k == 28) {
			zassert_true(eq_fwd_primary_take(&pri, t + wait, b));
			zassert_equal(eq_fwd_primary_wait(&pri, t + wait), -1, "in flight");
		}
	}
	setup();
	eq_fwd_primary_standby(&pri, now);
	zassert_equal(eq_fwd_primary_wait(&pri, now + 226), -1, "nothing to send");
}

/* From the third burst nobody acknowledged on, broadcasts follow each one, so
 * that a member that searches finds a slot of the grid and not a repeated
 * packet; and the kept slot is still the first packet's in every step. */
ZTEST(eq_fwd, test_broadcasts_between_bursts_beside_the_kept_slot)
{
	uint8_t b[24];
	int64_t kept;
	int begun[40];
	unsigned int n = 0;

	forwarded();
	kept = now;
	eq_fwd_primary_standby(&pri, kept);
	/* `k`: the slot that has just gone by; a burst takes the next three */
	for (int k = 0; k < 110; k++) {
		int64_t t = kept + k * 8331 / 1000 + 1;

		if (!eq_fwd_primary_take(&pri, t, b)) {
			zassert_not_equal((k + 1) % 30, 0, "the kept slot, %d", k + 1);
			continue;
		}
		begun[n++] = k + 1;
		eq_fwd_primary_sent(&pri, t + 22, false);
		k += 2;
	}
	zassert_true(n >= 10u, "%u", n);
	for (unsigned int i = EQ_FWD_GAP_AFTER; i < n; i++) {
		if (begun[i] % 30 != 0) {
			zassert_true(begun[i] - begun[i - 1] >= 3 + (int)EQ_FWD_GAP_SLOTS,
				     "%d after %d", begun[i], begun[i - 1]);
		}
	}
}

/* The primary's other channel, the 0x22 leader, is sent away from beside the
 * standby beacon, and stays where it is put for minutes. */
ZTEST(eq_fwd, test_other_channel_keeps_clear_of_the_standby_beacon)
{
	const int64_t kept = 1000000;
	int64_t t = kept + 100000;      /* a whole number of steps later */
	int32_t wait;

	setup();
	zassert_equal(eq_fwd_primary_other(&pri, t), -1, "no standby beacon yet");
	eq_fwd_primary_standby(&pri, kept);
	t = kept + 24993;               /* 100 steps of 249.93 ms */
	for (int off = -124; off <= 124; off++) {
		bool beside = off >= -EQ_FWD_OTHER_BEFORE_MS && off <= EQ_FWD_OTHER_AFTER_MS;

		wait = eq_fwd_primary_other(&pri, t + off);
		zassert_equal(wait >= 0, beside, "at %d ms: %d", off, wait);
		if (!beside) {
			continue;
		}
		zassert_within(off + wait, EQ_FWD_OTHER_AT_MS, 1, "at %d ms: %d", off, wait);
		zassert_equal(eq_fwd_primary_other(&pri, t + off + wait), -1);
		/* 8192 counts against 30 slots of 273: 70 us a step more */
		zassert_equal(eq_fwd_primary_other(&pri, t + off + wait + 2400 * 250), -1,
			      "ten minutes on");
	}
	pri.ready = false;              /* a grouping runs */
	zassert_equal(eq_fwd_primary_other(&pri, t), -1);
}

/* Out of standby the member listens at the slot the standby beacon kept: the
 * bursts, three slots each, begin there and never lie over it. The end of a
 * failed burst comes 21 ms after its start, not a whole slot. */
ZTEST(eq_fwd, test_bursts_begin_at_the_slot_standby_kept)
{
	const int64_t us = 8331;

	for (int64_t wake = 1; wake < 30; wake++) {
		int64_t kept;
		uint32_t at = 0u;
		int64_t k = wake;

		forwarded();
		kept = now * 1000;
		eq_fwd_primary_standby(&pri, now);
		while (k < 57) {
			uint8_t b[24];
			int64_t ask = kept + (k - 1) * us + 1000;

			if (!eq_fwd_primary_take(&pri, ask / 1000, b)) {
				k++;
				continue;
			}
			at += k % 30 == 0;
			zassert_false(k % 30 > 27, "wake %d: slots %d to %d", (int)wake, (int)k,
				      (int)k + 2);
			k += 3;
			eq_fwd_primary_sent(&pri, (kept + (k - 3) * us + 21140) / 1000, false);
		}
		zassert_equal(1u, at, "wake %d: %u bursts began there", (int)wake, at);
	}
}

/* The same command again while its answer still waits for a slot: one answer. */
ZTEST(eq_fwd, test_repeats_queue_one_answer)
{
	uint8_t b[24];
	uint8_t tagged = 0;

	forwarded();
	zassert_true(eq_fwd_primary_take(&pri, now, b));
	for (int n = 0; n < 10; n++) {
		for (uint8_t i = 0; i < 3u; i++) {
			(void)eq_fwd_member_burst(&mem, &front.core, now, i, i == 2u, &b[8u * i]);
		}
		eq_fwd_member_poll(&mem, &front.core, now);
		now += SLOT_MS;
		radiant_act_advance(&front.core, now);
	}
	for (uint8_t i = 0; i < mem.up_n; i++) {
		tagged += mem.up[i].len == 16u;
	}
	zassert_equal(1, tagged, "%u answers wait", tagged);
	zassert_equal(0, mem.n.up_dropped);
}

/* The member's pages change with the shift the answer is about: the answer
 * goes first, and page 48, which it is verified against, before both. */
ZTEST(eq_fwd, test_answers_go_before_state_pages)
{
	uint8_t up[16];
	uint8_t len;
	uint8_t b[24];

	forwarded();
	mem.has_last = false;
	eq_fwd_member_poll(&mem, &front.core, now);
	zassert_equal(2, mem.up_n, "page 1 and 2");
	zassert_true(eq_fwd_primary_take(&pri, now, b));
	for (uint8_t i = 0; i < 3u; i++) {
		(void)eq_fwd_member_burst(&mem, &front.core, now, i, i == 2u, &b[8u * i]);
	}
	eq_fwd_member_poll(&mem, &front.core, now);
	zassert_true(eq_fwd_member_take(&mem, up, &len));
	zassert_equal(16, len, "page %u first", up[0]);
	eq_fwd_member_sent(&mem, true);
	mem.told = false;
	eq_fwd_member_poll(&mem, &front.core, now);
	zassert_true(eq_fwd_member_take(&mem, up, &len));
	zassert_equal(RADIANT_ACT_PAGE_DISCOVERY, up[0]);
	eq_fwd_member_sent(&mem, true);
	zassert_true(eq_fwd_member_take(&mem, up, &len));
	zassert_equal(1, up[0]);
}

/* The listening period: 273 as soon as the primary is found; 8190 once it was
 * lost there at once (it is in standby), then tried less and less; and 273
 * again when it shows that it is awake. */
ZTEST(eq_fwd, test_pace_tries_the_awake_rate)
{
	struct eq_fwd_pace p = { 0 };
	int64_t t = 1000;

	zassert_true(eq_fwd_pace_heard(&p, t, false, false));
	eq_fwd_pace_closed(&p);
	for (int64_t wait = EQ_FWD_SLOW_MS; wait <= EQ_FWD_SLOW_MAX_MS; wait *= 2) {
		zassert_false(eq_fwd_pace_heard(&p, t, true, false));
		t += 70;
		eq_fwd_pace_lost(&p, t, true);
		zassert_false(eq_fwd_pace_heard(&p, t + wait - 1, false, false));
		t += wait;
		zassert_true(eq_fwd_pace_heard(&p, t, false, false), "after %d ms", (int)wait);
	}
	/* it holds: the next loss is a new one */
	zassert_false(eq_fwd_pace_heard(&p, t, true, false));
	t += EQ_FWD_FAST_HELD_MS;
	zassert_false(eq_fwd_pace_heard(&p, t, true, false));
	eq_fwd_pace_lost(&p, t, true);
	zassert_true(eq_fwd_pace_heard(&p, t, false, false));
}

/* A member in standby does not try, unless the primary is awake. */
ZTEST(eq_fwd, test_pace_in_standby_waits_for_a_sign)
{
	struct eq_fwd_pace p = { 0 };

	zassert_false(eq_fwd_pace_heard(&p, 1000, false, true));
	eq_fwd_pace_awake(&p);
	zassert_true(eq_fwd_pace_heard(&p, 1100, false, true));
	zassert_false(eq_fwd_pace_heard(&p, 1200, true, true));
	eq_fwd_pace_lost(&p, 1300, true);
	zassert_false(eq_fwd_pace_heard(&p, 99999, false, true), "lost: no longer a sign");
}

/* The link's own commands also come from a primary in standby: they are no
 * sign that it is awake, and leave the wait after a loss as it was. */
ZTEST(eq_fwd, test_pace_link_commands_are_no_sign)
{
	struct eq_fwd_pace p = { 0 };
	uint8_t pkt[8] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 0xFF, 0xFF };

	zassert_true(eq_fwd_pace_heard(&p, 1000, false, false));
	eq_fwd_pace_closed(&p);
	zassert_false(eq_fwd_pace_heard(&p, 1100, true, false));
	eq_fwd_pace_lost(&p, 1200, true);
	eq_fwd_pace_burst(&p, 1u, true, pkt);
	zassert_false(eq_fwd_pace_heard(&p, 1300, false, false));
	pkt[0] = RADIANT_ACT_OP_SET_ROLE;
	eq_fwd_pace_burst(&p, 1u, false, pkt);
	eq_fwd_pace_burst(&p, 2u, true, pkt);
	zassert_false(eq_fwd_pace_heard(&p, 1400, false, false));
	pkt[0] = RADIANT_ACT_SHIFTING_OP_SHIFT;
	eq_fwd_pace_burst(&p, 1u, false, pkt);
	eq_fwd_pace_burst(&p, 2u, true, pkt);
	zassert_true(eq_fwd_pace_heard(&p, 1500, false, false), "a shift: awake");
	eq_fwd_pace_lost(&p, 1600, true);
	/* only first packets come: the way out of the wrong slot */
	eq_fwd_pace_burst(&p, 0u, false, pkt);
	zassert_true(eq_fwd_pace_heard(&p, 1700, false, false), "broken off");
}

/* Ruling 111: on the rear's channel the front acknowledges the rear's commands
 * to its own slot, whole ones and repeats, and nothing that is a lever's. */
ZTEST(eq_fwd, test_the_front_wants_only_commands_to_its_slot)
{
	uint8_t page[8] = { RADIANT_ACT_PAGE_COMMAND };
	uint8_t burst[24];

	setup();
	slots_for(12 * SLOT_MS);
	zassert_true(mem.slot < 15u);
	(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	zassert_true(eq_fwd_primary_take(&pri, now, burst));
	zassert_true(eq_fwd_member_wants(&mem, burst), "the rear's own burst");
	for (unsigned int v = 0; v < 256u; v++) {
		page[1] = (uint8_t)v;
		page[0] = RADIANT_ACT_PAGE_COMMAND;
		zassert_equal(eq_fwd_member_wants(&mem, page), (v & 0x0Fu) == mem.slot,
			      "%u", v);
		page[0] = RADIANT_ACT_PAGE_STATUS;
		zassert_false(eq_fwd_member_wants(&mem, page), "an answer, %u", v);
		page[0] = 51u;          /* a tagged parameter page */
		zassert_false(eq_fwd_member_wants(&mem, page));
	}
	eq_fwd_member_init(&mem, 0xFFu);
	page[0] = RADIANT_ACT_PAGE_COMMAND;
	for (unsigned int v = 0; v < 256u; v++) {
		page[1] = (uint8_t)v;
		zassert_false(eq_fwd_member_wants(&mem, page), "not grouped");
	}
}

/* Found by the first packet of a burst that broke off: perhaps a repeat, which
 * is not on the primary's grid. A broadcast or a whole burst says it is. */
ZTEST(eq_fwd, test_a_primary_found_by_a_repeat_is_searched_again)
{
	const uint8_t head[8] = { RADIANT_ACT_PAGE_COMMAND };
	struct eq_fwd_pace p = { 0 };

	zassert_false(eq_fwd_pace_off_grid(&p));
	eq_fwd_pace_burst(&p, 0u, false, head);
	zassert_true(eq_fwd_pace_off_grid(&p));
	eq_fwd_pace_closed(&p);
	zassert_false(eq_fwd_pace_off_grid(&p), "a new search");

	eq_fwd_pace_broadcast(&p);
	eq_fwd_pace_burst(&p, 0u, false, head);
	zassert_false(eq_fwd_pace_off_grid(&p), "on the grid: only a lost packet");
	eq_fwd_pace_lost(&p, 1000, true);
	eq_fwd_pace_burst(&p, 0u, false, head);
	zassert_true(eq_fwd_pace_off_grid(&p), "found again after a loss");

	eq_fwd_pace_closed(&p);
	eq_fwd_pace_burst(&p, 0u, false, head);
	eq_fwd_pace_burst(&p, 1u, false, head);
	eq_fwd_pace_burst(&p, 2u, true, head);
	zassert_false(eq_fwd_pace_off_grid(&p));
	eq_fwd_pace_burst(&p, 0u, false, head);
	zassert_false(eq_fwd_pace_off_grid(&p), "a whole burst was heard");
}

/* Bench 2026-12-23: with a lever on the rear's channel 1 of 30 front presses
 * was run. Bursts need one acknowledgement; parts need none. */
ZTEST(eq_fwd, test_parts_reach_the_front_beside_a_third_slave)
{
	for (int k = 0; k < 2; k++) {
		struct radiant_act_proc *p;

		setup();
		slots_for(12 * SLOT_MS);
		zassert_true(eq_fwd_primary_ready(&pri));
		third_slave = true;
		in_parts = k == 1;
		p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
		slots_for(2500);
		if (in_parts) {
			expect(p, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
			zassert_equal(front.gc.shift_count & 0x0F, 1, "run once");
			zassert_true(parts_sent <= 15, "%d", parts_sent);
			zassert_false(eq_fwd_primary_busy(&pri));
		} else {
			expect(p, RADIANT_ACT_FAILED, RADIANT_ACT_R_TIMEOUT);
			zassert_equal(front.gc.gear, 0);
		}
	}
}

/* The link's own Request Control goes in parts too, and three parts in ten
 * lost: every press is run, once. */
ZTEST(eq_fwd, test_parts_of_several_passes_make_a_command)
{
	setup();
	in_parts = true;
	parts_lost = 30u;
	slots_for(1000);
	zassert_true(eq_fwd_primary_ready(&pri));
	for (int k = 0; k < 60; k++) {
		struct radiant_act_proc *p =
			press((k & 1) == 0 ? RADIANT_ACT_SHIFTING_FN_FRONT_HARDER
					   : RADIANT_ACT_SHIFTING_FN_FRONT_EASIER);

		slots_for(1200);
		expect(p, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
		zassert_equal(front.gc.gear, (k & 1) == 0 ? 1 : 0, "%d", k);
		zassert_equal(front.gc.shift_count & 0x0F, (k + 1) & 0x0F, "%d", k);
	}
}

/* Parts of two copies are never put together, not even when the copy's number
 * has come round, and a page with a reserved bit is not one. */
ZTEST(eq_fwd, test_parts_of_two_copies_do_not_mix)
{
	uint8_t page[EQ_FWD_PARTS][8];
	uint32_t received;

	setup();
	slots_for(12 * SLOT_MS);
	(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	for (int i = 0; i < (int)EQ_FWD_PARTS; i++) {
		zassert_true(eq_fwd_primary_part(&pri, now, page[i]));
		zassert_equal(page[i][0], EQ_FWD_PAGE);
		zassert_equal(page[i][1] & 0x0F, i);
		zassert_equal(page[i][1] >> 4, page[0][1] >> 4);
	}
	received = mem.n.received;
	for (int i = 0; i < 3; i++) {
		zassert_is_null(eq_fwd_member_part(&mem, &front.core, now, page[i]));
	}
	page[3][1] ^= 0x20;             /* another copy's */
	zassert_is_null(eq_fwd_member_part(&mem, &front.core, now, page[3]));
	page[3][1] ^= 0x20;
	zassert_is_null(eq_fwd_member_part(&mem, &front.core, now, page[3]));
	for (int i = 0; i < 3; i++) {
		zassert_is_null(eq_fwd_member_part(&mem, &front.core, now + 1440, page[i]));
	}
	page[0][1] |= 0x08;
	zassert_is_null(eq_fwd_member_part(&mem, &front.core, now + 1440, page[0]));
	zassert_equal(mem.n.received, received);
	zassert_equal(front.gc.gear, 0);
}

/* Beside Bluetooth the front may hear only every second, third or fourth slot,
 * and the rear may send only every fourth (bench 2026-12-23: 4 presses of 25
 * lost). With four parts in turn a front at one slot in two or four heard the
 * same parts for ever. */
ZTEST(eq_fwd, test_parts_reach_a_front_that_hears_one_slot_in_n)
{
	for (int n = 1; n <= 4; n++) {
		for (int at = 0; at < n; at++) {
			for (int late = 0; late <= 1; late++) {
				struct radiant_act_proc *p;

				setup();
				slots_for(12 * SLOT_MS);
				zassert_true(eq_fwd_primary_ready(&pri));
				in_parts = true;
				lose_down = late != 0;
				p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
				/* late: past the passes back to back */
				slots_for(late * 40 * SLOT_MS);
				for (int i = 0; i < 8 * n; i++) {
					lose_down = i % n != at;
					slot();
				}
				lose_down = true;
				slots_for(300);
				lose_down = false;
				zassert_equal(front.gc.shift_count & 0x0F, 1,
					      "1 in %d, at %d, late %d", n, at, late);
				slots_for(800);
				expect(p, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
			}
		}
	}
}

/* A rear without a short lead sends one part in 34 ms, and the front misses
 * every third: they still add up, as one copy lives longer than a pass. */
ZTEST(eq_fwd, test_parts_of_a_slow_rear_add_up)
{
	uint8_t page[8];

	for (int miss = 0; miss < 3; miss++) {
		int64_t t0;

		setup();
		slots_for(12 * SLOT_MS);
		(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
		t0 = now;
		for (int i = 0; front.gc.shift_count == 0u && now - t0 < 1000; i++) {
			radiant_act_advance(&rear.core, now);
			radiant_act_advance(&front.core, now);
			if (eq_fwd_primary_part(&pri, now, page) && i % 3 != miss) {
				(void)eq_fwd_member_part(&mem, &front.core, now, page);
			}
			now += 34;
			radiant_act_advance(&front.core, now);
		}
		zassert_equal(front.gc.shift_count & 0x0F, 1, "%d", miss);
		zassert_true(now - t0 <= 300, "after %d ms", (int)(now - t0));
	}
}

/* A front that runs the first of two presses but whose answers are lost: the
 * first goes on to its end, and the second still arrives in its time. */
ZTEST(eq_fwd, test_a_press_behind_an_unheard_answer_still_runs)
{
	for (int gap = 7; gap <= 100; gap++) {
		struct radiant_act_proc *b;
		int64_t t1;

		setup();
		slots_for(12 * SLOT_MS);
		in_parts = true;
		lose_up = true;
		(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
		slots_for(gap * SLOT_MS);
		b = press(RADIANT_ACT_SHIFTING_FN_FRONT_EASIER);
		t1 = now;
		while ((front.gc.shift_count & 0x0F) < 2u && now - t1 < 2000) {
			slot();
		}
		zassert_true(now - t1 <= 1000, "%d: %d ms", gap, (int)(now - t1));
		lose_up = false;
		slots_for(500);
		expect(b, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
	}
}

/* Two commands at once, and a front that hears two slots in three: it gets both.
 * With turns from the start it got the second one first, and then refused the
 * first for its counter. */
ZTEST(eq_fwd, test_parts_of_two_commands_side_by_side)
{
	static const uint8_t body[] = {
		RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 0xFF, 0xFF,
	};
	uint8_t page[8];
	uint32_t received, handle;

	setup();
	slots_for(12 * SLOT_MS);
	received = mem.n.received;
	zassert_true(eq_fwd_link.send(&pri, body, sizeof(body), 1000, &handle));
	zassert_true(eq_fwd_link.send(&pri, body, sizeof(body), 1000, &handle));
	for (int i = 0; i < 60; i++) {
		if (eq_fwd_primary_part(&pri, now, page) && i % 3 != 1) {
			(void)eq_fwd_member_part(&mem, &front.core, now, page);
		}
		now += SLOT_MS;
	}
	zassert_true(mem.n.received >= received + 2u, "%u of %u", mem.n.received - received,
		     pri.n.commands);
}

/* Two presses while the front sleeps: however long it takes to wake, it gets the
 * first one first, and runs both. With turns after six passes (250 ms) it often had
 * the second one first. Later than here the second one can expire while it waits
 * at the front for the first to end: a copy says the age it will have. */
ZTEST(eq_fwd, test_two_presses_from_standby_keep_their_order)
{
	const int last = (1000 - EQ_FWD_FLIGHT_MS - EQ_FWD_COPY_MS) / SLOT_MS - 10;

	for (int gap = 7; gap <= 40; gap += 11) {
		for (int gone = gap; gone <= last; gone++) {
			struct radiant_act_proc *a, *b;

			setup();
			slots_for(12 * SLOT_MS);
			in_parts = true;
			lose_down = true;
			a = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
			slots_for(gap * SLOT_MS);
			b = press(RADIANT_ACT_SHIFTING_FN_FRONT_EASIER);
			slots_for((gone - gap) * SLOT_MS);
			lose_down = false;
			slots_for(1200);
			zassert_equal(front.gc.shift_count & 0x0F, 2, "%d, %d", gap, gone);
			expect(a, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
			expect(b, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
		}
	}
}

/* However late the parts get through, the front begins no shift more than
 * 1000 ms after the rear took the press; until shortly before, it does. */
ZTEST(eq_fwd, test_parts_run_no_press_later_than_1000_ms)
{
	for (int gone = 0; gone <= 1100; gone += 10) {
		struct radiant_act_proc *p;
		int64_t t0;

		setup();
		slots_for(12 * SLOT_MS);
		in_parts = true;
		lose_down = true;
		p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
		t0 = now;
		slots_for(gone);
		lose_down = false;
		while (now - t0 < 2500 && front.gc.shift_count == 0u) {
			slot();
		}
		if (front.gc.shift_count != 0u) {
			zassert_true(now - t0 <= 1000, "%d: after %d ms", gone,
				     (int)(now - t0));
		} else {
			zassert_true(gone >= 600, "%d ms: not run", gone);
			slots_for(1000);
			zassert_true(radiant_act_state_terminal(p->state));
		}
	}
}

/* The parts of a press end EQ_FWD_FLIGHT_MS before its 1000 ms are over, however
 * often the kind or the controller asks for it again: the front refuses it then,
 * and they would take the slots of a new press. */
ZTEST(eq_fwd, test_parts_of_a_press_end_with_it)
{
	uint8_t page[8];
	uint32_t handle;
	int64_t t0;

	for (int k = 0; k < 2; k++) {
		struct radiant_act_proc *p;

		setup();
		slots_for(12 * SLOT_MS);
		in_parts = true;
		lose_down = k == 0;     /* never heard, or the end not answered */
		p = press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
		t0 = now;
		while (k == 1 && pri.n.results < 2u) {
			slot();
		}
		zassert_false(radiant_act_state_terminal(p->state));
		lose_up = true;
		slots_for(1000 - EQ_FWD_FLIGHT_MS - (now - t0));
		zassert_true(parts_sent > 0);
		parts_sent = 0;
		slots_for(2500);
		zassert_equal(parts_sent, 0, "%d: %d", k, parts_sent);
		expect(p, RADIANT_ACT_FAILED, RADIANT_ACT_R_TIMEOUT);
	}

	/* and the controller's own way to send it again */
	setup();
	slots_for(12 * SLOT_MS);
	{
		static const uint8_t body[] = {
			RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 0xFF, 0xFF,
		};

		zassert_true(eq_fwd_link.send(&pri, body, sizeof(body), 1000, &handle));
	}
	t0 = now;
	zassert_true(eq_fwd_primary_part(&pri, now, page));
	now = t0 + 1000 - EQ_FWD_FLIGHT_MS;
	zassert_false(eq_fwd_primary_part(&pri, now, page));
	zassert_false(eq_fwd_primary_busy(&pri));
	pri.ctl.io.send(pri.ctl.io.user, pri.out[0].burst, handle);
	zassert_true(eq_fwd_primary_busy(&pri));
	zassert_false(eq_fwd_primary_part(&pri, now, page));
	zassert_false(eq_fwd_primary_busy(&pri));
}

/* A front that listens at 8190 counts may hear only the slot the standby beacon
 * kept. While a press waits for it that slot has a part, also when the channel's
 * own pages have others: one of those there cost it 250 ms, and two the press. */
ZTEST(eq_fwd, test_the_kept_slot_has_a_part)
{
	for (int wake = 0; wake < 30; wake++) {
		uint8_t page[8];
		int64_t kept;
		int own = 0;

		setup();
		slots_for(12 * SLOT_MS);
		in_parts = true;
		(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
		kept = now;
		eq_fwd_primary_standby(&pri, kept);
		for (int k = wake; k < 100; k++) {
			bool part = eq_fwd_primary_part(&pri, kept + k * 8331 / 1000 + 1, page);

			own += part ? 0 : 1;
			zassert_true(part || (k + 1) % 30 != 0, "wake %d, slot %d", wake, k + 1);
		}
		zassert_true(own > 0, "%d", wake);
	}
}

/* A front that is gone does not take the channel's own pages away for good:
 * after EQ_FWD_PASSES passes EQ_FWD_PASS_GAP slots of them follow each, and a
 * press that nobody answers ends. */
ZTEST(eq_fwd, test_parts_leave_slots_to_the_channel)
{
	int first;

	setup();
	slots_for(12 * SLOT_MS);
	in_parts = true;
	lose_down = true;
	(void)press(RADIANT_ACT_SHIFTING_FN_FRONT_HARDER);
	parts_sent = 0;
	slots_for((int)(EQ_FWD_PASSES * EQ_FWD_PARTS) * SLOT_MS);
	zassert_equal(parts_sent, EQ_FWD_PASSES * EQ_FWD_PARTS);
	parts_sent = 0;
	slots_for(70 * SLOT_MS);
	zassert_equal(parts_sent, 50, "%d", parts_sent);
	slots_for(3000);
	first = parts_sent;
	slots_for(1000);
	zassert_equal(parts_sent, first, "over");
}
