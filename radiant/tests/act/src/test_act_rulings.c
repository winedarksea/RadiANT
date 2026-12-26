/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The owner rulings of 2026-12-19 on radiant_act_core and
 * radiant_act_controller:
 *
 * - page 48 trust: a new session id is a candidate until a tagged answer
 *   under it confirms it, and a command refused *stale session* under
 *   another id is resent only then. A forged page 48 and a forged untagged
 *   refusal no longer make a command run twice; a genuine restart still
 *   resends, after Request Control; a command in a known session goes out
 *   and is answered exactly as before.
 * - the communication-loss keep-alive: any controller whose role may
 *   command motion while riding (rider remote, bike coordinator, head unit)
 *   keeps *safe position after T* from firing; a configuration app does not.
 * - R15 as owner ruling 23 left it: a *pressed* never answered when page
 *   48 shows a new id fails with *restart* like any procedure of the old
 *   session and is never sent again (it may have run before the restart:
 *   a lost tap over a double shift).
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_profile_actuator.h>

#include "test_kind.h"

#define PERIOD_MS 250

static const uint8_t K_SLOT[16] = {
	0x5A, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
	0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
};

static struct {
	struct radiant_act_core core;
	struct test_kind kind;
	struct radiant_act_config cfg;
	struct radiant_act_ctl ctl;
	int64_t now;
	uint32_t rng;
	int sends;
	bool deaf;               /* the controller hears nothing */
} r;

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	r.rng ^= r.rng << 13;
	r.rng ^= r.rng >> 17;
	r.rng ^= r.rng << 5;
	return bits >= 32 ? r.rng : (r.rng & ((1u << bits) - 1u));
}

/* io.send: the controller's resend goes to the component. */
static void send(void *user, const uint8_t burst[24], uint32_t counter)
{
	(void)user;
	(void)counter;
	r.sends++;
	radiant_act_radiant_receive(&r.core, r.now, burst, 24);
}

static const struct radiant_act_io IO = { .random = rnd };
static const struct radiant_act_ctl_io CTL_IO = { .send = send };

static void start(uint8_t comm_loss, uint16_t t_s)
{
	memset(&r, 0, sizeof(r));
	r.rng = 0x7F4A7C15u;
	r.now = 1000;
	test_kind_config(&r.cfg);
	r.cfg.comm_loss = comm_loss;
	r.cfg.comm_loss_t_s = t_s;
	zassert_ok(radiant_act_core_init(&r.core, &r.cfg, &test_kind_ops,
					 &r.kind, &IO, r.now));
}

static void step_to(int64_t t)
{
	while (r.now < t) {
		r.now += (t - r.now) < 5 ? (t - r.now) : 5;
		radiant_act_advance(&r.core, r.now);
	}
}

/* One message of the component, heard by the controller unless deaf. */
static void message(void)
{
	struct radiant_act_tx tx;
	uint8_t buf[16];

	radiant_act_radiant_message(&r.core, r.now, &tx);
	memcpy(buf, tx.packets[0], 8);
	if (tx.npackets == 2) {
		memcpy(&buf[8], tx.packets[1], 8);
	}
	if (!r.deaf) {
		(void)radiant_act_ctl_hear(&r.ctl, r.now, buf,
					   8u * tx.npackets, NULL);
	}
	step_to(r.now + PERIOD_MS);
}

static void messages(int n)
{
	for (int i = 0; i < n; i++) {
		message();
	}
}

static int paired_as(uint8_t role)
{
	int slot = radiant_act_pair_radiant(&r.core, r.now, K_SLOT,
					    RADIANT_ACT_ROUTE_APP, role, false);

	zassert_true(slot >= 0, "pair_radiant %d", slot);
	radiant_act_ctl_init(&r.ctl, K_SLOT, (uint8_t)slot,
			     r.core.device_type, r.cfg.devnum, 0, &CTL_IO);
	messages(2);     /* page 48 first: the controller learns the session */
	zassert_true(r.ctl.have_session);
	return slot;
}

static uint32_t send_body(const uint8_t *body, size_t len)
{
	uint8_t burst[24];
	uint32_t counter;

	zassert_ok(radiant_act_ctl_command(&r.ctl, r.now, body, len, 0, burst,
					   &counter));
	radiant_act_radiant_receive(&r.core, r.now, burst, 24);
	return counter;
}

/* The number of messages until `counter` is answered terminal (40 max). */
static int wait_result(uint32_t counter, uint8_t want_state)
{
	uint8_t state = RADIANT_ACT_STATE_NONE;
	uint8_t reason = 0;
	int n = 0;

	for (; n < 40; n++) {
		if (radiant_act_ctl_result(&r.ctl, counter, &state, &reason) &&
		    radiant_act_state_terminal(state)) {
			break;
		}
		message();
	}
	zassert_equal(state, want_state, "counter %u state %u reason %u",
		      counter, state, reason);
	return n;
}

static const uint8_t RC[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 90, 0 };

static void request_control(void)
{
	(void)wait_result(send_body(RC, sizeof(RC)), RADIANT_ACT_COMPLETED);
}

static uint32_t move_to(uint8_t target)
{
	uint8_t body[2] = { RADIANT_ACT_OP_MOVE_TO, target };

	return send_body(body, sizeof(body));
}

static void hear(const uint8_t page[8])
{
	(void)radiant_act_ctl_hear(&r.ctl, r.now, page, 8, NULL);
}

/* An untagged *rejected: stale session* naming `counter`, as anyone can send
 * it (14.1 check 4: no tag). */
static void forged_stale(uint8_t slot, uint32_t counter)
{
	struct radiant_act_p33 st = {
		.state = RADIANT_ACT_REJECTED,
		.reason = RADIANT_ACT_R_STALE_SESSION,
		.progress = 0xFF, .remaining = 0xFF,
		.reason_class = 15,
		.slot = slot,
		.procedure = (uint16_t)counter,
	};
	uint8_t page[8];

	radiant_act_p33_encode(&st, page);
	hear(page);
}

static void forged_p48(uint32_t sid)
{
	struct radiant_act_p48 p48 = { .kind = 0 };
	uint8_t page[8];

	p48.session_id = sid;
	radiant_act_p48_encode(&p48, page);
	hear(page);
}

ZTEST_SUITE(act_rulings, NULL, NULL, NULL, NULL, NULL);

/* ── Page 48 trust (C2/C3) ──────────────────────────────────────────────── */

/* The attack: a command runs, its answer is not heard, and a forged untagged
 * refusal and a forged page 48 with another id follow. Before the ruling the
 * controller resent it under the forged id, then (refused, the real page 48
 * back) under the real one: the component ran it twice. Now the forged id
 * is only a candidate, nothing is resent, and when the real id is confirmed
 * by a tagged answer the command is asked again under its own counter, which
 * the component answers from its result: it ran once. */
ZTEST(act_rulings, test_forged_page48_does_not_run_twice)
{
	uint32_t real;
	uint32_t n;
	uint8_t state = 0;
	uint8_t reason = 0;
	uint8_t burst[24];
	int slot;

	start(RADIANT_ACT_COMM_HOLD, 30);
	slot = paired_as(RADIANT_ACT_ROLE_RIDER);
	request_control();
	real = r.core.session_id;

	r.deaf = true;                   /* its answer is lost */
	n = move_to(70);
	messages(2);
	zassert_equal(r.kind.handled, 1);
	zassert_false(radiant_act_ctl_result(&r.ctl, n, NULL, NULL));

	forged_stale((uint8_t)slot, n);
	forged_p48(real ^ 0x5A5A5A5Au);
	zassert_equal(r.sends, 0, "resent under a forged id");
	zassert_false(r.ctl.confirmed);
	/* nothing goes for the held command until the session is confirmed */
	zassert_equal(radiant_act_ctl_retransmit(&r.ctl, r.now, n, burst),
		      -ENOENT);

	/* the real page 48 comes back (its id is the component's own); the
	 * tagged answer to Request Control confirms it */
	r.deaf = false;
	forged_p48(real);
	zassert_equal(r.ctl.session_id, real);
	zassert_equal(r.sends, 0);
	request_control();
	zassert_true(r.ctl.confirmed);
	/* asked again at once under its own counter (io.send), not resent */
	zassert_equal(r.sends, 1);
	zassert_equal(r.kind.handled, 1, "ran twice");

	/* asked again under its own counter: answered, not run */
	zassert_ok(radiant_act_ctl_retransmit(&r.ctl, r.now, n, burst));
	radiant_act_radiant_receive(&r.core, r.now, burst, 24);
	(void)wait_result(n, RADIANT_ACT_COMPLETED);
	zassert_true(radiant_act_ctl_result(&r.ctl, n, &state, &reason));
	zassert_equal(r.kind.handled, 1, "ran twice");
}

/* A forged untagged refusal for a command already answered (tagged) is not
 * a reason to resend it, whatever page 48 says next. */
ZTEST(act_rulings, test_answered_command_is_never_resent)
{
	uint32_t n;
	int slot;

	start(RADIANT_ACT_COMM_HOLD, 30);
	slot = paired_as(RADIANT_ACT_ROLE_RIDER);
	request_control();
	n = move_to(40);
	(void)wait_result(n, RADIANT_ACT_COMPLETED);
	forged_stale((uint8_t)slot, n);
	forged_p48(r.core.session_id ^ 1u);
	forged_p48(r.core.session_id);
	request_control();
	zassert_equal(r.sends, 0);
	zassert_equal(r.kind.handled, 1);
}

/* A genuine restart: the command sent under the old id is refused stale,
 * page 48 shows the new id, and the resend goes once Request Control under
 * the new id is answered (tagged): at the earliest moment it could be
 * accepted, since a new session refuses every command before Request
 * Control. */
ZTEST(act_rulings, test_restart_resends_after_control)
{
	struct radiant_act_tx tx;
	uint8_t stale[8];
	uint8_t p48[8];
	bool have_stale = false;
	bool have_48 = false;
	uint32_t old;
	uint32_t n;

	start(RADIANT_ACT_COMM_HOLD, 30);
	(void)paired_as(RADIANT_ACT_ROLE_RIDER);
	request_control();
	old = r.core.session_id;
	radiant_act_power_loss(&r.core, r.now, 0);
	zassert_not_equal(r.core.session_id, old);
	{
		/* a maximum age of 5.12 s (code 10): the resend waits for the
		 * refusal, page 48 and Request Control */
		uint8_t body[2] = { RADIANT_ACT_OP_MOVE_TO, 55 };
		uint8_t burst[24];

		zassert_ok(radiant_act_ctl_command(&r.ctl, r.now, body,
						   sizeof(body), 10, burst,
						   &n));
		radiant_act_radiant_receive(&r.core, r.now, burst, 24);
	}
	r.deaf = true;
	for (int i = 0; i < 40 && !(have_stale && have_48); i++) {
		radiant_act_radiant_message(&r.core, r.now, &tx);
		if (tx.page == RADIANT_ACT_PAGE_STATUS && tx.npackets == 1 &&
		    tx.packets[0][4] == RADIANT_ACT_R_STALE_SESSION) {
			memcpy(stale, tx.packets[0], 8);
			have_stale = true;
		}
		if (tx.page == RADIANT_ACT_PAGE_DISCOVERY) {
			memcpy(p48, tx.packets[0], 8);
			have_48 = true;
		}
		step_to(r.now + PERIOD_MS);
	}
	r.deaf = false;
	zassert_true(have_stale && have_48);
	hear(stale);
	hear(p48);
	zassert_equal(r.ctl.session_id, r.core.session_id);
	zassert_equal(r.sends, 0, "resent before the id was confirmed");
	zassert_equal(r.kind.handled, 0);

	/* Request Control under the new id; its tagged answer confirms */
	request_control();
	zassert_true(r.ctl.confirmed);
	zassert_equal(r.sends, 1, "resent once confirmed");
	zassert_false(radiant_act_ctl_result(&r.ctl, n, NULL, NULL));
	(void)wait_result(r.ctl.counter - 1, RADIANT_ACT_COMPLETED);
	zassert_equal(r.kind.handled, 1);
	zassert_equal(r.kind.position, 55);
}

/* The normal command path is untouched: in a known session a command goes
 * out at once and is answered at the same message, confirmed or not (the
 * gate is on the resend after a session change only), with nothing sent
 * besides it. */
ZTEST(act_rulings, test_normal_command_timing_unchanged)
{
	int took[2];

	for (int confirmed = 0; confirmed < 2; confirmed++) {
		start(RADIANT_ACT_COMM_HOLD, 30);
		(void)paired_as(RADIANT_ACT_ROLE_RIDER);
		zassert_false(r.ctl.confirmed, "a candidate until answered");
		request_control();
		zassert_true(r.ctl.confirmed);
		r.ctl.confirmed = confirmed != 0;
		took[confirmed] = wait_result(move_to(60), RADIANT_ACT_COMPLETED);
		zassert_equal(r.sends, 0);
		zassert_equal(r.kind.handled, 1);
	}
	zassert_equal(took[0], took[1], "%d messages vs %d", took[0], took[1]);
}

/* ── The communication-loss keep-alive ──────────────────────────────────── */

/* Commands every second from a slot of `role` for 8 s, T = 2 s: true if the
 * component fell back meanwhile. A rider's remote is paired and was heard at
 * the start: without one to lose nothing falls back (owner ruling 121). */
static bool falls_back_with(uint8_t role)
{
	bool fell = false;
	struct radiant_act_p70 req = {
		.command_type = RADIANT_ACT_REQ_DATA_PAGE, .serial = 0xFFFF,
		.descriptor_1 = 0xFF, .descriptor_2 = 0xFF, .page = 1,
		.times = 1,
	};
	uint8_t page[8];
	uint8_t body[8];

	start(RADIANT_ACT_COMM_SAFE_AFTER_T, 2);
	(void)paired_as(RADIANT_ACT_ROLE_RIDER);
	request_control();
	r.core.wake48 = true;           /* for the second one to hear */
	(void)paired_as(role);
	request_control();
	zassert_ok(radiant_act_p70_encode(&req, page));
	body[0] = RADIANT_ACT_OP_QUERY;
	memcpy(&body[1], &page[1], 7);
	for (int s = 0; s < 8; s++) {
		(void)send_body(body, sizeof(body));
		messages(4);
		fell = fell || r.core.at_fallback;
	}
	return fell;
}

ZTEST(act_rulings, test_motion_roles_keep_comm_loss_alive)
{
	zassert_false(falls_back_with(RADIANT_ACT_ROLE_RIDER), "rider");
	zassert_false(falls_back_with(RADIANT_ACT_ROLE_HEAD_UNIT), "head unit");
	zassert_false(falls_back_with(RADIANT_ACT_ROLE_COORDINATOR),
		      "coordinator");
	/* motion only when not riding, or only in service mode: not a
	 * keep-alive (OWNER-PENDING in docs/radiant-actuator.md section 9) */
	zassert_true(falls_back_with(RADIANT_ACT_ROLE_CONFIG_APP), "config app");
	zassert_true(falls_back_with(RADIANT_ACT_ROLE_SERVICE), "service tool");
}

/* Silence from every controller still falls back after T. */
ZTEST(act_rulings, test_head_unit_silent_falls_back)
{
	start(RADIANT_ACT_COMM_SAFE_AFTER_T, 2);
	(void)paired_as(RADIANT_ACT_ROLE_HEAD_UNIT);
	request_control();
	zassert_false(r.core.at_fallback);
	messages(12);
	zassert_true(r.core.at_fallback);
}

/* ── The room kept by role on Set Controller Role (12.20) ──────────────── */

/* Fill the table with riders until `left` slots stay free. */
static void riders_until(uint8_t left)
{
	uint8_t key[16];

	memset(r.core.cfg.room, 0, sizeof(r.core.cfg.room));
	r.core.cfg.room[RADIANT_ACT_ROLE_RIDER] = 2;
	r.core.cfg.room[RADIANT_ACT_ROLE_CONFIG_APP] = 1;
	for (uint8_t i = 0; r.core.cfg.table_size -
			    radiant_act_used_slots(&r.core) > left; i++) {
		memset(key, 0x30 + i, sizeof(key));
		zassert_true(radiant_act_pair_radiant(&r.core, r.now, key,
						      RADIANT_ACT_ROUTE_APP,
						      RADIANT_ACT_ROLE_RIDER,
						      false) >= 0);
	}
}

static uint32_t set_role(int slot, uint8_t role)
{
	uint8_t body[3] = { RADIANT_ACT_OP_SET_ROLE, (uint8_t)slot, role };

	return send_body(body, sizeof(body));
}

/* Follow-up accepted 2026-12-19: a configuration app taking the last free
 * slot and making itself a coordinator would leave none for the app room
 * kept: refused *controllers full*, and the slot keeps its role. */
ZTEST(act_rulings, test_set_role_refused_when_it_takes_the_kept_room)
{
	uint8_t state = 0;
	uint8_t reason = 0;
	uint32_t n;
	int slot;

	start(RADIANT_ACT_COMM_HOLD, 30);
	riders_until(1);
	zassert_equal(radiant_act_room_for(&r.core, RADIANT_ACT_ROLE_CONFIG_APP),
		      1);
	slot = paired_as(RADIANT_ACT_ROLE_CONFIG_APP);
	request_control();
	n = set_role(slot, RADIANT_ACT_ROLE_COORDINATOR);
	(void)wait_result(n, RADIANT_ACT_REJECTED);
	zassert_true(radiant_act_ctl_result(&r.ctl, n, &state, &reason));
	zassert_equal(reason, RADIANT_ACT_R_CONTROLLERS_FULL);
	zassert_equal(radiant_act_slot_of(&r.core, (uint8_t)slot)->role,
		      RADIANT_ACT_ROLE_CONFIG_APP);
	/* the same role again is no change, and goes */
	(void)wait_result(set_role(slot, RADIANT_ACT_ROLE_CONFIG_APP),
			  RADIANT_ACT_COMPLETED);
}

/* With an app already in its room the same change fits, and goes. */
ZTEST(act_rulings, test_set_role_allowed_when_the_room_is_held)
{
	uint8_t key[16];
	int slot;

	start(RADIANT_ACT_COMM_HOLD, 30);
	riders_until(2);
	memset(key, 0x77, sizeof(key));
	zassert_true(radiant_act_pair_radiant(&r.core, r.now, key,
					      RADIANT_ACT_ROUTE_APP,
					      RADIANT_ACT_ROLE_CONFIG_APP,
					      false) >= 0);
	zassert_equal(radiant_act_room_for(&r.core, RADIANT_ACT_ROLE_CONFIG_APP),
		      1);
	slot = paired_as(RADIANT_ACT_ROLE_CONFIG_APP);
	request_control();
	(void)wait_result(set_role(slot, RADIANT_ACT_ROLE_COORDINATOR),
			  RADIANT_ACT_COMPLETED);
	zassert_equal(radiant_act_slot_of(&r.core, (uint8_t)slot)->role,
		      RADIANT_ACT_ROLE_COORDINATOR);
}

/* ── R15 as owner ruling 23 left it ─────────────────────────────────────── */

/* Changed by ruling 23 (2026-12-19): a press sent just as the component
 * restarted, its answer never heard, was held and sent again under the
 * confirmed id (R15). Its fate is unknown (it may have run, its answer lost
 * to the restart), so it now fails with *restart* at once, as every
 * procedure of the old session does, and nothing goes again. */
ZTEST(act_rulings, test_press_of_unknown_fate_is_not_sent_again)
{
	uint8_t frame[8];
	uint32_t n;
	uint32_t old;
	uint8_t state = 0;
	uint8_t reason = 0;

	start(RADIANT_ACT_COMM_HOLD, 30);
	(void)paired_as(RADIANT_ACT_ROLE_RIDER);
	request_control();
	old = r.core.session_id;
	radiant_act_power_loss(&r.core, r.now, 0);
	zassert_not_equal(r.core.session_id, old);
	zassert_ok(radiant_act_ctl_ri(&r.ctl, r.now, 3,
				      RADIANT_ACT_ACTION_PRESSED, 0x15, 0,
				      frame, &n));
	step_to(r.now + 100);
	forged_p48(r.core.session_id);   /* the restart's page 48, a candidate */
	zassert_true(radiant_act_ctl_result(&r.ctl, n, &state, &reason));
	zassert_equal(state, RADIANT_ACT_FAILED);
	zassert_equal(reason, RADIANT_ACT_R_RESTART);
	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		zassert_false(r.ctl.procs[i].used && r.ctl.procs[i].held,
			      "nothing held");
	}
	request_control();
	zassert_true(r.ctl.confirmed);
	zassert_equal(r.sends, 0, "nothing sent again");
	zassert_equal(r.ctl.counter, n + 2u, "one new counter: Request Control");
}

/* A page 35 frame has no session byte to refuse (14.4): an untagged
 * *rejected: stale session* naming its counter is not about it, so it is
 * never held or resent on one. */
ZTEST(act_rulings, test_refusal_naming_a_press_is_ignored)
{
	uint8_t frame[8];
	uint32_t n;
	int slot;

	start(RADIANT_ACT_COMM_HOLD, 30);
	slot = paired_as(RADIANT_ACT_ROLE_RIDER);
	request_control();
	zassert_ok(radiant_act_ctl_ri(&r.ctl, r.now, 3,
				      RADIANT_ACT_ACTION_PRESSED, 0x15, 0,
				      frame, &n));
	forged_stale((uint8_t)slot, n);
	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		zassert_false(r.ctl.procs[i].used && r.ctl.procs[i].stale);
	}
}

/* 14.4: a page 35 frame's 2 bits. With no matching press open, P's own bits
 * mean P on *released* and *held* and 4 ahead of it on *pressed*. */
ZTEST(act_rulings, test_ri_press_id_reading)
{
	static const uint8_t actions[] = { RADIANT_ACT_ACTION_RELEASED,
					   RADIANT_ACT_ACTION_PRESSED,
					   RADIANT_ACT_ACTION_HELD };

	for (int p = 0; p < 256; p++) {
		for (int a = 0; a < 3; a++) {
			bool pressed = actions[a] == RADIANT_ACT_ACTION_PRESSED;

			for (int d = 1; d <= 4; d++) {
				uint8_t q = (uint8_t)(p + d);
				uint8_t want = d == 4 && !pressed ? (uint8_t)p : q;

				zassert_equal(radiant_act_ri_press_id(
						      q & 3u, actions[a], true,
						      (uint8_t)p, false, 0),
					      want, "P %d + %d action %u", p, d,
					      actions[a]);
			}
		}
		/* the open press first, then P although another is open */
		zassert_equal(radiant_act_ri_press_id((uint8_t)(p - 1) & 3u,
						      RADIANT_ACT_ACTION_RELEASED,
						      true, (uint8_t)p, true,
						      (uint8_t)(p - 1)),
			      (uint8_t)(p - 1));
		zassert_equal(radiant_act_ri_press_id((uint8_t)p & 3u,
						      RADIANT_ACT_ACTION_RELEASED,
						      true, (uint8_t)p, true,
						      (uint8_t)(p - 1)),
			      (uint8_t)p);
	}
	/* a new session, no P: the id is the 2 bits themselves */
	for (uint8_t low2 = 0; low2 < 4u; low2++) {
		for (int a = 0; a < 3; a++) {
			zassert_equal(radiant_act_ri_press_id(low2, actions[a],
							      false, 0, false, 0),
				      low2);
		}
	}
}

/* A *held* is not a press: it is never sent again (its state is the
 * lever's now, sent fresh by the remote). */
ZTEST(act_rulings, test_held_is_not_resent)
{
	uint8_t frame[8];
	uint32_t n;

	start(RADIANT_ACT_COMM_HOLD, 30);
	(void)paired_as(RADIANT_ACT_ROLE_RIDER);
	request_control();
	radiant_act_power_loss(&r.core, r.now, 0);
	zassert_ok(radiant_act_ctl_ri(&r.ctl, r.now, 3,
				      RADIANT_ACT_ACTION_HELD, 0x15, 0,
				      frame, &n));
	forged_p48(r.core.session_id);
	request_control();
	zassert_true(r.ctl.confirmed);
	zassert_equal(r.sends, 0);
}
