/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A motion in flight when the lock, a degrading fault or a low battery
 * arrives (radiant_act_end_motion_for; owner ruling 2026-12-19: fail it only
 * if that is the safer outcome, the kind's choice and in the end the
 * manufacturer's):
 *
 * - the gear changer FINISHES a shift already in motion (a derailleur
 *   stopped between two sprockets drops the chain), and still refuses the
 *   next one;
 * - the tire STOPS an inflation (a pressure held is safe);
 * - radiant_act_motion_policy(), defined here as a product would, turns
 *   either default round, and with no override returns the kind's default.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_core.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_act_tire.h>
#include <radiant/radiant_profile_actuator.h>

#include "fixture.h"

/* ── The manufacturer's hook ────────────────────────────────────────────── */

enum policy { P_KIND, P_KEEP, P_STOP };

static enum policy policy;
static int policy_calls;
static bool policy_saw_default;

bool radiant_act_motion_policy(struct radiant_act_core *c,
			       const struct radiant_act_proc *p, uint8_t reason,
			       bool kind_default)
{
	(void)c;
	(void)p;
	(void)reason;
	policy_calls++;
	policy_saw_default = kind_default;
	switch (policy) {
	case P_KEEP:
		return true;
	case P_STOP:
		return false;
	default:
		return kind_default;
	}
}

/* ── A rear gear changer (the model's make("gear_changer", 11 gears)) ───── */

static const uint8_t ADDR[6] = { 1, 2, 3, 4, 5, 0xC0 };

static struct {
	struct radiant_act_core core;
	struct radiant_act_shifting gc;
	struct radiant_act_shifting_config sc;
	struct radiant_act_config cfg;
	int64_t now;
	uint32_t rng;
	uint8_t seq;
	int slot;
} g;

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	g.rng ^= g.rng << 13;
	g.rng ^= g.rng >> 17;
	g.rng ^= g.rng << 5;
	return bits >= 32 ? g.rng : (g.rng & ((1u << bits) - 1u));
}

static const struct radiant_act_io G_IO = { .random = rnd };

static void g_advance(int64_t ms)
{
	int64_t end = g.now + ms;

	while (g.now < end) {
		g.now += (end - g.now) < 5 ? (end - g.now) : 5;
		radiant_act_advance(&g.core, g.now);
	}
}

static void g_start(void)
{
	static const uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	struct radiant_act_proc *p;
	uint8_t cp = 0;

	memset(&g, 0, sizeof(g));
	g.rng = 0x2468ACE1u;
	g.now = 1000;
	radiant_act_shifting_config_defaults(&g.sc);
	g.sc.gear_count = 11;
	g.sc.gear = 4;
	zassert_ok(radiant_act_shifting_init(&g.gc, &g.sc));
	radiant_act_config_defaults(&g.cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
	radiant_act_shifting_configure(&g.sc, &g.cfg);
	zassert_ok(radiant_act_core_init(&g.core, &g.cfg,
					 &radiant_act_shifting_ops, &g.gc,
					 &G_IO, g.now));
	radiant_act_shifting_start(&g.core);
	zassert_ok(radiant_act_open_window(&g.core, g.now,
					   RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	g.slot = radiant_act_ble_pair(&g.core, g.now, ADDR);
	zassert_true(g.slot >= 0, "pair %d", g.slot);
	p = radiant_act_ble_command(&g.core, g.now, (uint8_t)g.slot, request,
				    sizeof(request), &cp);
	zassert_not_null(p);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
	radiant_act_confirm_stationary(&g.core, g.now);
}

static struct radiant_act_proc *g_shift(int8_t n)
{
	uint8_t b[4];
	uint8_t cp = 0;
	size_t len = radiant_act_shifting_shift_body(++g.seq, n, 0xFF, b);

	return radiant_act_ble_command(&g.core, g.now, (uint8_t)g.slot, b, len,
				       &cp);
}

/* A three-gear shift that has started: 4 -> 7. */
static struct radiant_act_proc *g_shift_in_motion(void)
{
	struct radiant_act_proc *p = g_shift(3);

	zassert_not_null(p);
	g_advance(g.sc.shift_time_ms / 2u);
	zassert_false(radiant_act_proc_terminal(p), "state %u", p->state);
	return p;
}

static const struct radiant_act_fault DEGRADING = {
	.severity = 2, .part = 3, .failure = 1,
};

static void g_cause(uint8_t reason)
{
	switch (reason) {
	case RADIANT_ACT_R_LOCKED:
		radiant_act_lock_now(&g.core, RADIANT_ACT_LOCAL);
		break;
	case RADIANT_ACT_R_FAULT:
		radiant_act_raise_fault(&g.core, &DEGRADING, true);
		break;
	default:
		radiant_act_set_battery(&g.core, 1);
		break;
	}
}

static void before(void *f)
{
	(void)f;
	policy = P_KIND;
	policy_calls = 0;
	policy_saw_default = false;
}

ZTEST_SUITE(act_motion, NULL, NULL, before, NULL, NULL);

/* The gear changer's default: the shift in motion finishes, under each of the
 * three causes, and the next shift is refused by the same gate. */
ZTEST(act_motion, test_shift_in_motion_finishes)
{
	static const uint8_t why[] = {
		RADIANT_ACT_R_LOCKED, RADIANT_ACT_R_FAULT, RADIANT_ACT_R_BATTERY,
	};

	for (size_t i = 0; i < ARRAY_SIZE(why); i++) {
		struct radiant_act_proc *p;
		struct radiant_act_proc *next;

		g_start();
		p = g_shift_in_motion();
		g_cause(why[i]);
		zassert_true(policy_calls > 0, "cause %u: no decision", why[i]);
		zassert_true(policy_saw_default, "cause %u: kind default stop",
			     why[i]);
		zassert_false(radiant_act_proc_terminal(p), "cause %u: ended %u/%u",
			      why[i], p->state, p->reason);
		g_advance(4 * g.sc.shift_time_ms);
		zassert_equal(p->state, RADIANT_ACT_COMPLETED,
			      "cause %u: state %u reason %u", why[i], p->state,
			      p->reason);
		zassert_equal(g.gc.gear, 7, "cause %u: gear %u", why[i],
			      g.gc.gear);
		next = g_shift(1);
		zassert_not_null(next);
		zassert_equal(next->state, RADIANT_ACT_BLOCKED,
			      "cause %u: the next shift %u/%u", why[i],
			      next->state, next->reason);
		zassert_equal(next->reason, why[i]);
	}
}

/* A manufacturer that would rather stop it: the motion ends *failed* with the
 * cause, between gears. */
ZTEST(act_motion, test_manufacturer_stops_a_shift)
{
	struct radiant_act_proc *p;

	g_start();
	p = g_shift_in_motion();
	policy = P_STOP;
	g_cause(RADIANT_ACT_R_FAULT);
	zassert_equal(p->state, RADIANT_ACT_FAILED, "state %u", p->state);
	zassert_equal(p->reason, RADIANT_ACT_R_FAULT);
	g_advance(4 * g.sc.shift_time_ms);
	zassert_true(g.gc.gear < 7, "gear %u: went on", g.gc.gear);
}

/* ── The tire (reference device 5 of ../act_tire) ───────────────────────── */

/* The tire's default: a fault stops the inflation, *failed: fault*. */
ZTEST(act_motion, test_tire_change_stops)
{
	struct radiant_act_proc *p;

	tf_init(5, NULL);
	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	zassert_equal(p->state, RADIANT_ACT_EXECUTING, "state %u", p->state);
	tf_advance(500);
	radiant_act_raise_fault(&tf.core, &DEGRADING, true);
	zassert_true(policy_calls > 0);
	zassert_false(policy_saw_default, "the tire's default goes on");
	zassert_equal(p->state, RADIANT_ACT_FAILED, "state %u", p->state);
	zassert_equal(p->reason, RADIANT_ACT_R_FAULT);
}

/* A manufacturer that keeps it going: the inflation continues. */
ZTEST(act_motion, test_manufacturer_keeps_a_tire_change)
{
	struct radiant_act_proc *p;
	uint16_t before_p;

	tf_init(5, NULL);
	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	tf_advance(500);
	policy = P_KEEP;
	radiant_act_raise_fault(&tf.core, &DEGRADING, true);
	zassert_equal(p->state, RADIANT_ACT_EXECUTING, "state %u reason %u",
		      p->state, p->reason);
	before_p = radiant_act_tire_pressure(&tf.core);
	tf_advance(500);
	zassert_true(radiant_act_tire_pressure(&tf.core) > before_p,
		     "pressure %u, was %u", radiant_act_tire_pressure(&tf.core),
		     before_p);
}
