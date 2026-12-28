/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The gear changer kind (radiant_act_shifting.c) on radiant_act_core: the
 * cases of docs/radiant-shifting.md and of the model's GearChangerTests
 * (tools/test_ant_component.py), written out against the C API. The
 * random transcripts are test_shifting_parity.c's; the bytes are
 * test_shifting_vectors.c's.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_profile_actuator.h>
#include "../../act_rx_sweep.h"

static const uint8_t ADDR[6] = { 1, 2, 3, 4, 5, 0xC0 };
static const uint8_t ADDR2[6] = { 6, 7, 8, 9, 10, 0xC0 };

struct fake_member {
	bool reachable;
	bool answer;            /* a result for the newest handle */
	uint8_t state;
	uint8_t reason;
	uint8_t n;
	uint8_t body[8];
	size_t len;
	int64_t max_age;
};

struct fx {
	struct radiant_act_core core;
	struct radiant_act_shifting gc;
	struct radiant_act_shifting_config sc;
	struct radiant_act_config cfg;
	int64_t now;
	uint32_t rng;
	int notifies;
	uint8_t note[RADIANT_ACT_SHIFTING_DATA_MAX];
	size_t note_len;
	uint32_t protect_mask;
	int params_saved;       /* times the parameters were to be stored */
	uint8_t seq;
	int slot;
	struct fake_member member;
};

static struct fx fx;

static uint32_t rnd(void *user, uint8_t bits)
{
	struct fx *f = user;

	f->rng ^= f->rng << 13;
	f->rng ^= f->rng >> 17;
	f->rng ^= f->rng << 5;
	return bits >= 32 ? f->rng : (f->rng & ((1u << bits) - 1u));
}

static void note(void *user, const uint8_t *v, size_t len)
{
	struct fx *f = user;

	f->notifies++;
	memcpy(f->note, v, len);
	f->note_len = len;
}

static bool protect(void *user, uint8_t g)
{
	struct fx *f = user;

	return g < 32u && ((f->protect_mask >> g) & 1u) != 0u;
}

static int nvm(void *user, uint8_t record, uint8_t index)
{
	struct fx *f = user;

	(void)index;
	f->params_saved += record == RADIANT_ACT_NVM_PARAMS;
	return 0;
}

static const struct radiant_act_io IO = {
	.user = &fx, .random = rnd, .nvm_write = nvm,
};

static bool m_send(void *user, const uint8_t *body, size_t len,
		   int64_t max_age_ms, uint32_t *handle)
{
	struct fake_member *m = user;

	if (!m->reachable) {
		return false;
	}
	zassert_true(len <= sizeof(m->body));
	memcpy(m->body, body, len);
	m->len = len;
	m->max_age = max_age_ms;
	m->n++;
	*handle = m->n;
	return true;
}

static bool m_result(void *user, uint32_t handle, uint8_t *state,
		     uint8_t *reason)
{
	struct fake_member *m = user;

	if (!m->answer || handle != m->n) {
		return false;
	}
	*state = m->state;
	*reason = m->reason;
	return true;
}

static bool m_retransmit(void *user, uint32_t handle)
{
	struct fake_member *m = user;

	(void)handle;
	return m->reachable;
}

static const struct radiant_act_shifting_link LINK = {
	.send = m_send, .result = m_result, .retransmit = m_retransmit,
};

/* The model's make("gear_changer", gear_count=11, gear=4): a configured
 * 11-gear rear at gear 4. */
static void defaults(void)
{
	memset(&fx, 0, sizeof(fx));
	fx.rng = 0x2468ACE1u;
	fx.now = 1000;
	radiant_act_shifting_config_defaults(&fx.sc);
	fx.sc.gear_count = 11;
	fx.sc.gear = 4;
}

static void begin(void)
{
	zassert_ok(radiant_act_shifting_init(&fx.gc, &fx.sc));
	fx.gc.notify = note;
	fx.gc.notify_user = &fx;
	fx.gc.protection = protect;
	fx.gc.protection_user = &fx;
	radiant_act_config_defaults(&fx.cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
	radiant_act_shifting_configure(&fx.sc, &fx.cfg);
	zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg,
					 &radiant_act_shifting_ops, &fx.gc, &IO,
					 fx.now));
	radiant_act_shifting_start(&fx.core);
}

static void step_to(int64_t t)
{
	while (fx.now < t) {
		fx.now += (t - fx.now) < 5 ? (t - fx.now) : 5;
		radiant_act_advance(&fx.core, fx.now);
	}
}

static void advance(int64_t ms)
{
	step_to(fx.now + ms);
}

/* A bond on BLE in `window` and Request Control: the slot. */
static int pair(uint8_t window, const uint8_t addr[6])
{
	static const uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	struct radiant_act_proc *p;
	uint8_t cp = 0;
	int slot;

	zassert_ok(radiant_act_open_window(&fx.core, fx.now, window,
					   RADIANT_ACT_LOCAL));
	slot = radiant_act_ble_pair(&fx.core, fx.now, addr);
	zassert_true(slot >= 0, "pair %d", slot);
	p = radiant_act_ble_command(&fx.core, fx.now, (uint8_t)slot, request,
				    sizeof(request), &cp);
	zassert_not_null(p, "Request Control: cp %u", cp);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED, "Request Control: %u/%u",
		      p->state, p->reason);
	return slot;
}

static void start(void)
{
	begin();
	fx.slot = pair(RADIANT_ACT_WINDOW_REMOTE, ADDR);
}

static struct radiant_act_proc *cmd_on(int slot, const uint8_t *body,
				       size_t len, uint8_t *cp)
{
	uint8_t dummy;

	return radiant_act_ble_command(&fx.core, fx.now, (uint8_t)slot, body,
				       len, cp != NULL ? cp : &dummy);
}

static struct radiant_act_proc *cmd(const uint8_t *body, size_t len)
{
	return cmd_on(fx.slot, body, len, NULL);
}

static struct radiant_act_proc *shift(int8_t n)
{
	uint8_t b[4];
	size_t len = radiant_act_shifting_shift_body(++fx.seq, n, 0xFF, b);

	return cmd(b, len);
}

static struct radiant_act_proc *set_gear(uint8_t g)
{
	uint8_t b[3];
	size_t len = radiant_act_shifting_set_gear_body(g, 0xFF, b);

	return cmd(b, len);
}

static struct radiant_act_proc *input(uint8_t control, uint8_t function,
				      uint8_t action, uint8_t press_id)
{
	uint8_t b[7];
	size_t len = radiant_act_shifting_input_body(++fx.seq, control,
						      function, action,
						      press_id, 0, b);

	return cmd(b, len);
}

static void tap(uint8_t control, uint8_t function, uint8_t press_id)
{
	(void)input(control, function, RADIANT_ACT_ACTION_PRESSED, press_id);
	(void)input(control, function, RADIANT_ACT_ACTION_RELEASED, press_id);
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

static int events(uint8_t code, uint8_t last[8])
{
	int n = 0;

	for (uint8_t i = 0; i < fx.core.ring_n; i++) {
		const uint8_t *e = fx.core.ring[(fx.core.ring_head + i) %
						RADIANT_ACT_EVENT_RING];

		if (e[3] == code) {
			n++;
			if (last != NULL) {
				memcpy(last, e, 8);
			}
		}
	}
	return n;
}

static struct radiant_act_shifting_p2 page2(void)
{
	uint8_t raw[8];
	struct radiant_act_shifting_p2 p;

	radiant_act_shifting_page2_raw(&fx.core, raw);
	zassert_ok(radiant_act_shifting_p2_decode(raw, &p));
	return p;
}

static struct radiant_act_shifting_p1 page1(void)
{
	uint8_t raw[8];
	struct radiant_act_shifting_p1 p;

	radiant_act_shifting_page1_raw(&fx.core, raw);
	zassert_ok(radiant_act_shifting_p1_decode(raw, &p));
	return p;
}

static void set_param(int slot, uint8_t pid, uint8_t value, uint8_t state,
		      uint8_t reason)
{
	const uint8_t b[3] = { RADIANT_ACT_OP_SET_PARAMETER, pid, value };

	expect(cmd_on(slot, b, sizeof(b), NULL), state, reason);
}

/* ── 3.9: steps, limits, the wait ────────────────────────────────────────── */

ZTEST(act_shifting, test_not_configured)
{
	defaults();
	fx.sc.gear_count = 0xFF;
	start();
	zassert_equal(radiant_act_shifting_count(&fx.core), -1);
	expect(shift(1), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_NOT_CONFIGURED);
}

ZTEST(act_shifting, test_quick_taps_add_to_the_target)
{
	struct radiant_act_proc *a, *b;

	defaults();
	start();
	a = shift(1);
	expect(a, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(30);
	b = shift(1);
	expect(b, RADIANT_ACT_ACCEPTED, RADIANT_ACT_R_NONE);
	zassert_equal(fx.gc.target, 6);
	advance(500);
	zassert_equal(fx.gc.gear, 6);
	zassert_equal(a->state, RADIANT_ACT_COMPLETED);
	zassert_equal(b->state, RADIANT_ACT_COMPLETED);
	zassert_equal(fx.gc.target, -1);
	zassert_equal(page1().shift_count, 2);
}

ZTEST(act_shifting, test_limits)
{
	defaults();
	start();
	fx.gc.gear = 10;
	/* a command at the limit: rejected, not counted (5.2) */
	expect(shift(1), RADIANT_ACT_REJECTED, RADIANT_ACT_R_OUT_OF_RANGE);
	expect(set_gear(11), RADIANT_ACT_REJECTED, RADIANT_ACT_R_OUT_OF_RANGE);
	zassert_equal(page2().refused_harder, 0);
}

ZTEST(act_shifting, test_direct_press_at_the_limit_is_blocked_and_counted)
{
	defaults();
	start();
	fx.gc.gear = 10;
	tap(0, RADIANT_ACT_SHIFTING_FN_HARDER, 1);
	advance(300);
	zassert_equal(fx.gc.gear, 10);
	zassert_equal(page2().refused_harder, 1);
	zassert_equal(page2().refused_easier, 0);
}

ZTEST(act_shifting, test_reverse_tap_cancels_waiting)
{
	struct radiant_act_proc *w, *r;

	defaults();
	start();
	(void)shift(1);
	w = shift(1);
	r = shift(-1);
	expect(w, RADIANT_ACT_CANCELLED, RADIANT_ACT_R_REVERSED);
	expect(r, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ALREADY);
	advance(300);
	zassert_equal(fx.gc.gear, 5);
}

ZTEST(act_shifting, test_the_wait_is_bounded_busy_event_17)
{
	uint8_t e[8];

	defaults();
	start();          /* two waiting steps */
	(void)shift(1);
	expect(shift(1), RADIANT_ACT_ACCEPTED, RADIANT_ACT_R_NONE);
	expect(shift(1), RADIANT_ACT_ACCEPTED, RADIANT_ACT_R_NONE);
	expect(shift(1), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_BUSY);
	zassert_equal(events(RADIANT_ACT_SHIFTING_EV_BUSY, e), 1);
	zassert_equal(e[5], 8, "the gear it would have reached");
	advance(1000);
	zassert_equal(fx.gc.gear, 7);
}

ZTEST(act_shifting, test_protection_blocks_event_18)
{
	uint8_t e[8];

	defaults();
	start();
	fx.protect_mask = 1u << 5;
	expect(shift(1), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_PROTECTION);
	zassert_equal(events(RADIANT_ACT_SHIFTING_EV_PROTECTION, e), 1);
	zassert_equal(e[5], 5);
	expect(set_gear(5), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_PROTECTION);
	expect(shift(-1), RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
}

ZTEST(act_shifting, test_set_gear_supersedes)
{
	struct radiant_act_proc *a, *w, *g;

	defaults();
	start();
	a = shift(1);
	w = shift(1);
	g = set_gear(8);
	zassert_equal(w->state, RADIANT_ACT_SUPERSEDED);
	zassert_equal(a->state, RADIANT_ACT_SUPERSEDED);
	expect(g, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(1000);
	zassert_equal(fx.gc.gear, 8);
	zassert_equal(g->state, RADIANT_ACT_COMPLETED);
	/* the gear it has: completed, already */
	expect(set_gear(8), RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ALREADY);
}

ZTEST(act_shifting, test_a_step_after_stop_follows_the_stopped_move)
{
	static const uint8_t stop[] = { RADIANT_ACT_OP_STOP };
	struct radiant_act_proc *late;

	defaults();
	start();
	(void)set_gear(8);
	advance(30);
	(void)cmd(stop, sizeof(stop));
	zassert_equal(fx.gc.target, 5);
	late = shift(1);
	expect(late, RADIANT_ACT_ACCEPTED, RADIANT_ACT_R_NONE);
	advance(500);
	zassert_equal(late->state, RADIANT_ACT_COMPLETED);
	zassert_equal(fx.gc.gear, 6);
	zassert_equal(fx.gc.target, -1);
}

/* 3.2: the gear changer at `gear`, then its count set below that by a
 * configuration app, which is accepted. */
static void outside(uint8_t gear, uint8_t count)
{
	defaults();
	fx.sc.gear = gear;
	begin();
	radiant_act_confirm_stationary(&fx.core, fx.now);
	fx.slot = pair(RADIANT_ACT_WINDOW_APP, ADDR);
	set_param(fx.slot, RADIANT_ACT_SHIFTING_P_GEAR_COUNT, count,
		  RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(radiant_act_shifting_count(&fx.core), count);
}

ZTEST(act_shifting, test_steps_from_above_the_gear_count)
{
	struct radiant_act_proc *p;

	outside(4, 2);
	zassert_equal(page1().gear, 4, "the gear it has");
	zassert_equal(page1().gear_count, 2);
	/* away from the range: refused, a press is counted */
	expect(shift(1), RADIANT_ACT_REJECTED, RADIANT_ACT_R_OUT_OF_RANGE);
	tap(0, RADIANT_ACT_SHIFTING_FN_HARDER, 1);
	zassert_equal(page2().refused_harder, 1);
	/* towards it: one gear, still outside */
	p = shift(-1);
	expect(p, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(300);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
	zassert_equal(fx.gc.gear, 3);
	tap(0, RADIANT_ACT_SHIFTING_FN_EASIER, 2);
	advance(300);
	zassert_equal(fx.gc.gear, 2);
	zassert_equal(page2().refused_easier, 0);
	/* past the easiest gear is no way back */
	expect(shift(-3), RADIANT_ACT_REJECTED, RADIANT_ACT_R_OUT_OF_RANGE);
	(void)shift(-1);
	advance(300);
	zassert_equal(fx.gc.gear, 1);
	expect(shift(1), RADIANT_ACT_REJECTED, RADIANT_ACT_R_OUT_OF_RANGE);

	/* quick taps: the one that waits is checked again, and ends outside */
	outside(5, 2);
	(void)shift(-1);
	expect(shift(-1), RADIANT_ACT_ACCEPTED, RADIANT_ACT_R_NONE);
	advance(500);
	zassert_equal(fx.gc.gear, 3);
	zassert_equal(page1().shift_count, 2);
}

/* 3.2: the count set while a shift runs. The move ends at its gear, a step
 * that waits to go further is refused, and one towards the range runs. */
ZTEST(act_shifting, test_gear_count_lowered_during_a_shift)
{
	struct radiant_act_proc *w;

	outside(4, 11);
	(void)set_gear(6);
	w = shift(1);
	expect(w, RADIANT_ACT_ACCEPTED, RADIANT_ACT_R_NONE);
	set_param(fx.slot, RADIANT_ACT_SHIFTING_P_GEAR_COUNT, 3,
		  RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	advance(500);
	expect(w, RADIANT_ACT_BLOCKED, RADIANT_ACT_R_AT_LIMIT);
	zassert_equal(fx.gc.gear, 6);
	expect(shift(-1), RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(300);
	zassert_equal(fx.gc.gear, 5);
}

/* 3.2: TOGGLE from above two gears goes to gear 0. It went to 1 - gear, which
 * no gear is: the shift never ended. */
ZTEST(act_shifting, test_toggle_from_above_the_gear_count)
{
	struct radiant_act_proc *p;
	uint8_t b[3];

	outside(4, 2);
	p = cmd(b, radiant_act_shifting_toggle_body(1, 0xFF, b));
	expect(p, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(30000);   /* less than the app's 60 s of *stationary* */
	zassert_false(page1().moving, "at gear %u, for gear %d after 30 s",
		      fx.gc.gear, p->data[0]);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
	zassert_equal(fx.gc.gear, 0);
	zassert_equal(page1().shift_count, 4);   /* straight down */
	p = cmd(b, radiant_act_shifting_toggle_body(2, 0xFF, b));
	expect(p, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(300);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
	zassert_equal(fx.gc.gear, 1);

	/* the target decides, as for any toggle: here gear 3, on its way */
	outside(4, 2);
	(void)shift(-1);
	(void)cmd(b, radiant_act_shifting_toggle_body(3, 0xFF, b));
	advance(500);
	zassert_equal(fx.gc.gear, 0);
}

/* ── TOGGLE, RECOVER, TRIM ──────────────────────────────────────────────── */

ZTEST(act_shifting, test_toggle_needs_two_gears)
{
	uint8_t b[3];
	size_t len;
	uint8_t cp = 0;
	struct radiant_act_proc *p;

	defaults();
	start();
	len = radiant_act_shifting_toggle_body(1, 0xFF, b);
	p = cmd_on(fx.slot, b, len, &cp);
	zassert_true(p == NULL ? cp == RADIANT_ACT_CP_NOT_SUPPORTED
			       : p->reason == RADIANT_ACT_R_NOT_SUPPORTED,
		     "cp %u", cp);

	defaults();
	fx.sc.type = RADIANT_ACT_SHIFTING_TWO_SPEED;
	fx.sc.gear_count = 2;
	fx.sc.gear = 0;
	start();
	len = radiant_act_shifting_toggle_body(1, 0xFF, b);
	p = cmd(b, len);
	expect(p, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(300);
	zassert_equal(fx.gc.gear, 1);
}

ZTEST(act_shifting, test_impact_and_recover)
{
	static const uint8_t rec[] = { RADIANT_ACT_SHIFTING_OP_RECOVER };

	defaults();
	start();
	radiant_act_shifting_impact(&fx.core, fx.now);
	zassert_true(radiant_act_fault_bit(&fx.core));
	expect(shift(1), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_POSITION_UNKNOWN);
	expect(cmd(rec, sizeof(rec)), RADIANT_ACT_COMPLETED,
	       RADIANT_ACT_BASIS_ESTIMATED);
	advance(500);
	expect(shift(1), RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(500);
	/* RECOVER with the position known: already */
	expect(cmd(rec, sizeof(rec)), RADIANT_ACT_COMPLETED,
	       RADIANT_ACT_BASIS_ALREADY);
}

/* Review 01: RECOVER clears the impact's own fault and no other. A sensor
 * fault raised before the impact keeps its record, the degraded mode and
 * its motion gate; a shift goes once that fault itself clears. */
ZTEST(act_shifting, test_recover_keeps_an_unrelated_fault)
{
	static const uint8_t rec[] = { RADIANT_ACT_SHIFTING_OP_RECOVER };
	const struct radiant_act_fault sensor = { 2u, 4u, 3u, 0xFFu };
	struct radiant_act_proc *p;

	defaults();
	start();
	radiant_act_raise_fault(&fx.core, &sensor, true);
	expect(shift(1), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_FAULT);
	radiant_act_shifting_impact(&fx.core, fx.now);
	zassert_equal(fx.core.nfaults, 2);
	/* ruling 22: not working, mechanism, disconnected (2.14) */
	zassert_true(fx.core.faults[0].part == 5u || fx.core.faults[1].part == 5u);
	for (uint8_t i = 0; i < 2u; i++) {
		if (fx.core.faults[i].part == 5u) {
			zassert_equal(fx.core.faults[i].severity, 2u);
			zassert_equal(fx.core.faults[i].failure, 3u);
		}
	}
	expect(cmd(rec, sizeof(rec)), RADIANT_ACT_COMPLETED,
	       RADIANT_ACT_BASIS_ESTIMATED);
	zassert_false(fx.gc.position_lost, "the mechanism re-engaged");
	zassert_equal(fx.core.nfaults, 1, "only the impact fault cleared");
	zassert_equal(fx.core.faults[0].part, 4u, "the sensor fault stays");
	zassert_equal(fx.core.mode, RADIANT_ACT_MODE_DEGRADED);
	p = shift(1);
	advance(500);
	expect(p, RADIANT_ACT_BLOCKED, RADIANT_ACT_R_FAULT);
	zassert_equal(fx.gc.gear, 4, "no shift past the sensor fault");
	zassert_true(radiant_act_clear_fault(&fx.core, &sensor));
	zassert_equal(fx.core.mode, RADIANT_ACT_MODE_MANUAL);
	p = shift(1);
	advance(500);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
	zassert_equal(fx.gc.gear, 5);
}

ZTEST(act_shifting, test_impact_during_a_shift_counts_a_failed_shift)
{
	struct radiant_act_proc *a, *w;

	defaults();
	start();
	a = shift(1);
	w = shift(1);
	radiant_act_shifting_impact(&fx.core, fx.now);
	expect(a, RADIANT_ACT_FAILED, RADIANT_ACT_R_POSITION_UNKNOWN);
	expect(w, RADIANT_ACT_FAILED, RADIANT_ACT_R_POSITION_UNKNOWN);
	zassert_equal(page2().failed, 1);
	zassert_equal(fx.gc.target, -1);
}

ZTEST(act_shifting, test_page2_counters_restart_with_a_new_session)
{
	defaults();
	start();
	fx.gc.refused_harder = 3;
	fx.gc.failed = 2;
	radiant_act_power_loss(&fx.core, fx.now, 0);
	zassert_equal(page2().refused_harder, 0);
	zassert_equal(page2().failed, 0);
	zassert_false(page2().automatic_seen);
}

ZTEST(act_shifting, test_trim_parameter_is_the_trim)
{
	int app;
	uint8_t b[4];
	int64_t v;

	defaults();
	fx.sc.type = RADIANT_ACT_SHIFTING_FRONT;
	fx.sc.gear_count = 2;
	fx.sc.gear = 0;
	fx.sc.trim_steps = 3;
	begin();
	radiant_act_confirm_stationary(&fx.core, fx.now);
	app = pair(RADIANT_ACT_WINDOW_APP, ADDR);
	fx.slot = app;
	set_param(app, RADIANT_ACT_SHIFTING_P_TRIM, 4, RADIANT_ACT_REJECTED,
		  RADIANT_ACT_R_OUT_OF_RANGE);
	set_param(app, RADIANT_ACT_SHIFTING_P_TRIM, 2, RADIANT_ACT_COMPLETED,
		  RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(fx.gc.trim, 2);
	expect(cmd(b, radiant_act_shifting_trim_body(1, -1, 0xFF, b)),
	       RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	zassert_true(radiant_act_param(&fx.core, RADIANT_ACT_SHIFTING_P_TRIM,
				       &v));
	zassert_equal(v, 1);
	zassert_equal(page2().trim, 1);
	expect(cmd(b, radiant_act_shifting_trim_body(2, 3, 0xFF, b)),
	       RADIANT_ACT_REJECTED, RADIANT_ACT_R_OUT_OF_RANGE);

	/* a rear without trim */
	defaults();
	begin();
	radiant_act_confirm_stationary(&fx.core, fx.now);
	app = pair(RADIANT_ACT_WINDOW_APP, ADDR);
	set_param(app, RADIANT_ACT_SHIFTING_P_TRIM, 1, RADIANT_ACT_REJECTED,
		  RADIANT_ACT_R_NOT_SUPPORTED);
	zassert_equal(page2().trim, -126, "0x82: no trim (5.2)");
}

/* 5.5: a restored parameter 18 is the trim, on page 2 too. One beyond the trim
 * steps of this gear changer, or at one without trim, is 0 in all of them. */
ZTEST(act_shifting, test_a_restored_trim_is_the_trim)
{
	static const struct {
		uint8_t steps;
		int8_t stored;
		int8_t want;
	} T[] = { { 3, 2, 2 }, { 3, -3, -3 }, { 3, 4, 0 }, { 3, -4, 0 }, { 0, 2, 0 } };

	for (size_t i = 0; i < ARRAY_SIZE(T); i++) {
		int64_t v = 99;

		defaults();
		fx.sc.trim_steps = T[i].steps;
		zassert_ok(radiant_act_shifting_init(&fx.gc, &fx.sc));
		radiant_act_config_defaults(&fx.cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
		radiant_act_shifting_configure(&fx.sc, &fx.cfg);
		zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg,
						 &radiant_act_shifting_ops, &fx.gc,
						 &IO, fx.now));
		/* as eq_nvm_params_apply(): parameter 18 is the kind's third */
		fx.core.params[10 + 2] = T[i].stored;
		radiant_act_shifting_start(&fx.core);
		zassert_true(radiant_act_param(&fx.core, RADIANT_ACT_SHIFTING_P_TRIM,
					       &v));
		zassert_equal(v, T[i].want, "%zu: parameter 18 is %d", i, (int)v);
		zassert_equal(fx.gc.trim, T[i].want, "%zu: trim %d", i, fx.gc.trim);
		zassert_equal(page2().trim, T[i].steps != 0u ? T[i].want : -126,
			      "%zu: page 2 %d", i, page2().trim);
	}
}

/* 5.5: the steps of one adjustment are stored once, 5 s after the last, in
 * standby too. A parameter write is stored at once and leaves nothing waiting. */
ZTEST(act_shifting, test_trim_is_stored_once_after_the_last_step)
{
	uint8_t b[4];
	int app;

	defaults();
	fx.sc.trim_steps = 3;
	begin();
	fx.core.cfg.awake_ms = 1000;
	radiant_act_confirm_stationary(&fx.core, fx.now);
	app = pair(RADIANT_ACT_WINDOW_APP, ADDR);
	fx.slot = app;
	fx.params_saved = 0;
	for (uint8_t i = 1; i <= 3u; i++) {
		expect(cmd(b, radiant_act_shifting_trim_body(i, 1, 0xFF, b)),
		       RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
		if (i < 3u) {
			advance(4000);
		}
	}
	advance(4990);
	zassert_equal(fx.params_saved, 0, "stored while the rider may go on");
	zassert_true(radiant_act_standby(&fx.core));
	advance(20);
	zassert_equal(fx.params_saved, 1, "%d", fx.params_saved);
	advance(20000);
	zassert_equal(fx.params_saved, 1, "%d", fx.params_saved);

	/* refused: nothing to store */
	expect(cmd(b, radiant_act_shifting_trim_body(4, 1, 0xFF, b)),
	       RADIANT_ACT_REJECTED, RADIANT_ACT_R_OUT_OF_RANGE);
	advance(10000);
	zassert_equal(fx.params_saved, 1, "%d", fx.params_saved);

	expect(cmd(b, radiant_act_shifting_trim_body(5, -1, 0xFF, b)),
	       RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	advance(1000);
	set_param(app, RADIANT_ACT_SHIFTING_P_TRIM, 1, RADIANT_ACT_COMPLETED,
		  RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(fx.params_saved, 2, "%d", fx.params_saved);
	advance(20000);
	zassert_equal(fx.params_saved, 2, "%d", fx.params_saved);
	zassert_equal(page2().trim, 1);
}

ZTEST(act_shifting, test_low_battery_parameter)
{
	int app;

	defaults();
	start();
	radiant_act_confirm_stationary(&fx.core, fx.now);
	app = pair(RADIANT_ACT_WINDOW_APP, ADDR2);
	set_param(app, RADIANT_ACT_SHIFTING_P_LOW_BATTERY, 30,
		  RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	/* owner rulings 44 and 45: 25 % is low, a warning, and the shift is
	 * taken; the derived critical threshold follows parameter 26 (30 / 2
	 * = 15) and refuses under it */
	zassert_equal(radiant_act_critical_threshold(&fx.core), 15);
	radiant_act_set_battery(&fx.core, 25);
	zassert_true(radiant_act_battery_low(&fx.core));
	expect(shift(1), RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(500);
	radiant_act_set_battery(&fx.core, 14);
	expect(shift(1), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_BATTERY);
}

/* Parameter 26 starts at the maker's threshold, not at the table's 10 %. One
 * restored from storage wins over it, in the parameter and in the guards,
 * also when a fault started a new session before radiant_act_shifting_start(). */
ZTEST(act_shifting, test_low_battery_starts_at_the_makers)
{
	int64_t v = 0;

	for (int restored = 0; restored < 2; restored++) {
		int64_t want = restored != 0 ? 30 : 20;

		defaults();
		zassert_ok(radiant_act_shifting_init(&fx.gc, &fx.sc));
		radiant_act_config_defaults(&fx.cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
		radiant_act_shifting_configure(&fx.sc, &fx.cfg);
		fx.cfg.low_battery = 20;
		zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg,
						 &radiant_act_shifting_ops, &fx.gc,
						 &IO, fx.now));
		if (restored != 0) {
			/* as eq_nvm_params_apply(): the core's array, where
			 * parameter 26 is the gear changer's eleventh */
			fx.core.params[10 + 10] = 30;
			radiant_act_new_session(&fx.core, 2);
		}
		radiant_act_shifting_start(&fx.core);
		zassert_true(radiant_act_param(&fx.core,
					       RADIANT_ACT_SHIFTING_P_LOW_BATTERY, &v));
		zassert_equal(v, want, "parameter 26 is %d", (int)v);
		radiant_act_set_battery(&fx.core, (uint8_t)want);
		zassert_false(radiant_act_battery_low(&fx.core));
		radiant_act_set_battery(&fx.core, (uint8_t)(want - 1));
		zassert_true(radiant_act_battery_low(&fx.core));
	}
}

/* Owner ruling 45: an explicit critical threshold (the manufacturer's)
 * stays below the low one when parameter 26 lowers it: clamped to low - 1;
 * a low raised again gives the explicit value back. */
ZTEST(act_shifting, test_r45_explicit_critical_under_parameter_26)
{
	int app;

	defaults();
	start();
	fx.core.cfg.critical_battery = 8;
	radiant_act_confirm_stationary(&fx.core, fx.now);
	app = pair(RADIANT_ACT_WINDOW_APP, ADDR2);
	zassert_equal(radiant_act_critical_threshold(&fx.core), 8);
	set_param(app, RADIANT_ACT_SHIFTING_P_LOW_BATTERY, 6,
		  RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(radiant_act_critical_threshold(&fx.core), 5);
	radiant_act_set_battery(&fx.core, 5);
	expect(shift(1), RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(500);
	radiant_act_set_battery(&fx.core, 4);
	expect(shift(1), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_BATTERY);
	set_param(app, RADIANT_ACT_SHIFTING_P_LOW_BATTERY, 40,
		  RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(radiant_act_critical_threshold(&fx.core), 8);
}

/* Owner ruling 44: a shift in progress when the battery becomes critical
 * finishes (a derailleur between sprockets drops the chain); new shifts
 * are refused. The automation's shift is refused already at low. */
ZTEST(act_shifting, test_r44_shift_in_flight_finishes_at_critical)
{
	struct radiant_act_proc *p;

	defaults();
	start();
	p = shift(1);
	expect(p, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	radiant_act_set_battery(&fx.core, 3);
	expect(p, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(500);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED, "%u", p->state);
	zassert_equal(fx.gc.gear, 5);
	expect(shift(1), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_BATTERY);
	expect(shift(-1), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_BATTERY);
	radiant_act_set_battery(&fx.core, 8);
	zassert_true(radiant_act_set_mode(&fx.core, RADIANT_ACT_MODE_AUTOMATIC,
					  RADIANT_ACT_LOCAL, 0));
	zassert_false(radiant_act_shifting_automatic(&fx.core, fx.now, 7, 1),
		      "low: the automation waits");
	radiant_act_set_battery(&fx.core, 80);
	zassert_true(radiant_act_shifting_automatic(&fx.core, fx.now, 7, 1));
}

/* ── 3.8: automation ────────────────────────────────────────────────────── */

ZTEST(act_shifting, test_automatic_shift_guards)
{
	uint8_t e[8];

	defaults();
	start();
	zassert_false(radiant_act_shifting_automatic(&fx.core, fx.now, 6, 1),
		      "manual mode");
	zassert_true(radiant_act_set_mode(&fx.core, RADIANT_ACT_MODE_AUTOMATIC,
					  RADIANT_ACT_LOCAL, 0));
	zassert_false(radiant_act_shifting_automatic(&fx.core, fx.now, 11, 1),
		      "out of range");
	fx.protect_mask = 1u << 7;
	zassert_false(radiant_act_shifting_automatic(&fx.core, fx.now, 7, 1),
		      "protected");
	radiant_act_local_teach(&fx.core, fx.now, 0);   /* 16.6 */
	(void)radiant_act_set_mode(&fx.core, RADIANT_ACT_MODE_AUTOMATIC,
				   RADIANT_ACT_LOCAL, 0);
	zassert_false(radiant_act_shifting_automatic(&fx.core, fx.now, 6, 3),
		      "in teach");
	radiant_act_local_teach(&fx.core, fx.now, 3);
	zassert_true(radiant_act_shifting_automatic(&fx.core, fx.now, 6, 3));
	zassert_equal(events(RADIANT_ACT_EV_AUTOMATIC_CHANGE, e), 1);
	zassert_equal(e[4], 3);
	zassert_equal(e[5], 4);
	zassert_equal(e[6], 6);
	advance(500);
	zassert_equal(fx.gc.gear, 6);
	radiant_act_shifting_impact(&fx.core, fx.now);
	zassert_false(radiant_act_shifting_automatic(&fx.core, fx.now, 5, 1),
		      "position lost");
}

/* ── Section 10: Gear Changer Data ──────────────────────────────────────── */

ZTEST(act_shifting, test_data_notified_on_change)
{
	struct radiant_act_shifting_data d;
	uint8_t v[RADIANT_ACT_SHIFTING_DATA_MAX];
	int n;

	defaults();
	start();
	n = radiant_act_shifting_data(&fx.core, v, sizeof(v));
	zassert_true(n >= (int)RADIANT_ACT_SHIFTING_DATA_FIXED, "%d", n);
	zassert_ok(radiant_act_shifting_data_decode(v, (size_t)n, &d));
	zassert_equal(d.gear, 4);
	zassert_equal(d.gear_count, 11);
	(void)shift(1);
	advance(300);
	zassert_true(fx.notifies > 0);
	zassert_ok(radiant_act_shifting_data_decode(fx.note, fx.note_len, &d));
	zassert_equal(d.gear, 5);
	n = fx.notifies;
	advance(1000);
	zassert_equal(fx.notifies, n, "no change, no notification");
}

/* ── 3.5: the default input map ─────────────────────────────────────────── */

ZTEST(act_shifting, test_input_functions_step)
{
	defaults();
	start();
	tap(0, RADIANT_ACT_SHIFTING_FN_HARDER, 1);
	advance(300);
	zassert_equal(fx.gc.gear, 5);
	tap(1, RADIANT_ACT_SHIFTING_FN_EASIER, 2);
	advance(300);
	zassert_equal(fx.gc.gear, 4);
	/* a front press on a lone rear: no action (event 16) */
	tap(2, RADIANT_ACT_SHIFTING_FN_FRONT_HARDER, 3);
	zassert_equal(events(RADIANT_ACT_SHIFTING_EV_NO_ACTION, NULL), 1);
	advance(300);
	zassert_equal(fx.gc.gear, 4);
}

/* OWNER-PENDING: first-press-id */
/* After a session change there is no previous press id: the first press
 * is new whatever its id (the model). */
ZTEST(act_shifting, test_first_press_after_a_new_session_is_new)
{
	static const uint8_t request[] = { 0x00, 0xFF, 90, 0 };

	defaults();
	start();
	tap(0, RADIANT_ACT_SHIFTING_FN_HARDER, 1);
	advance(300);
	zassert_equal(fx.gc.gear, 5);
	radiant_act_power_loss(&fx.core, fx.now, 0);
	advance(100);
	expect(cmd(request, sizeof(request)), RADIANT_ACT_COMPLETED,
	       RADIANT_ACT_R_NONE);
	tap(0, RADIANT_ACT_SHIFTING_FN_HARDER, 1);
	advance(300);
	zassert_equal(fx.gc.gear, 6, "the same id after the restart is new");
}

/* ── 3.4 on page 35 (actuator 14.4) ─────────────────────────────────────── */

static const uint8_t RI_KEY[16] = { 0x35, 0x01, 0x02, 0x03 };
static struct radiant_act_ctl ri_ctl;

/* A RadiANT lever whose control 0 is *harder* and 1 *easier*, by the map. */
static void ri_start(void)
{
	static const struct radiant_act_ctl_io none;
	uint8_t s;

	defaults();
	begin();
	fx.slot = radiant_act_pair_radiant(&fx.core, fx.now, RI_KEY,
					   RADIANT_ACT_ROUTE_APP,
					   RADIANT_ACT_ROLE_RIDER, false);
	zassert_true(fx.slot >= 0, "pair_radiant %d", fx.slot);
	s = (uint8_t)fx.slot;
	radiant_act_ctl_init(&ri_ctl, RI_KEY, s, fx.core.device_type,
			     fx.cfg.devnum, 0, &none);
	zassert_ok(radiant_act_ctl_set_session(&ri_ctl, fx.core.session_id));
	memcpy(fx.core.input_map[0],
	       ((const uint8_t[5]){ s, 0, 0xFF, RADIANT_ACT_A_STEP, 1 }), 5);
	memcpy(fx.core.input_map[1],
	       ((const uint8_t[5]){ s, 1, 0xFF, RADIANT_ACT_A_STEP, 0xFF }), 5);
	fx.core.map_used = 3u;
}

static struct radiant_act_proc *ri(uint8_t control, uint8_t action,
				   uint8_t press_id, uint32_t age_ms)
{
	uint8_t frame[8];
	uint32_t counter;
	struct radiant_act_proc *p;

	zassert_ok(radiant_act_ctl_ri(&ri_ctl, fx.now, control, action,
				      press_id, age_ms, frame, &counter));
	p = radiant_act_radiant_receive(&fx.core, fx.now, frame, sizeof(frame));
	zassert_not_null(p, "the frame was dropped");
	return p;
}

ZTEST(act_shifting, test_ri_late_release_is_no_second_shift)
{
	ri_start();
	(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
	advance(400);              /* past 3 keep-alive intervals */
	zassert_equal(fx.gc.gear, 5);
	/* its *held*, then its *released*, late: answered, nothing moves */
	expect(ri(0, RADIANT_ACT_ACTION_HELD, 5, 0), RADIANT_ACT_COMPLETED,
	       RADIANT_ACT_BASIS_ALREADY);
	expect(ri(0, RADIANT_ACT_ACTION_RELEASED, 5, 400), RADIANT_ACT_COMPLETED,
	       RADIANT_ACT_BASIS_ALREADY);
	advance(300);
	zassert_equal(fx.gc.gear, 5, "one press, one shift");
	(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 5, 700);
	advance(300);
	zassert_equal(fx.gc.gear, 5, "nor under a new counter");
	(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 6, 0);
	(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 6, 80);
	advance(300);
	zassert_equal(fx.gc.gear, 6, "the next press shifts");
}

/* The second press of a double ends its gesture at once: its *released*,
 * not late at all, finds no press open. */
ZTEST(act_shifting, test_ri_double_press_release_is_no_tap)
{
	ri_start();
	memcpy(fx.core.input_map[1],
	       ((const uint8_t[5]){ (uint8_t)(fx.slot |
					      RADIANT_ACT_PAT_DOUBLE << 6),
				    0, 0xFF, RADIANT_ACT_A_GOTO, 8 }), 5);
	for (uint8_t q = 1; q <= 2; q++) {
		(void)ri(0, RADIANT_ACT_ACTION_PRESSED, q, 0);
		advance(60);
		(void)ri(0, RADIANT_ACT_ACTION_RELEASED, q, 60);
		advance(60);
	}
	advance(2000);
	zassert_equal(fx.gc.gear, 8, "gear %u", fx.gc.gear);
}

/* Both presses of a chord used up, the keep-alives lost, then both let go. */
ZTEST(act_shifting, test_ri_chord_late_releases_are_no_taps)
{
	ri_start();
	memcpy(fx.core.input_map[2],
	       ((const uint8_t[5]){ (uint8_t)(fx.slot |
					      RADIANT_ACT_PAT_CHORD << 6),
				    0, 0xF1, RADIANT_ACT_A_GOTO, 8 }), 5);
	fx.core.map_used = 7u;
	(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 1, 0);
	advance(20);
	(void)ri(1, RADIANT_ACT_ACTION_PRESSED, 1, 0);
	advance(500);
	(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 1, 520);
	advance(100);
	(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 1, 620);
	(void)ri(1, RADIANT_ACT_ACTION_RELEASED, 1, 600);
	advance(2000);
	zassert_equal(fx.gc.gear, 8, "gear %u", fx.gc.gear);
}

/* A lost *pressed* with its *released* heard is one tap, with 0-2 whole
 * presses unheard before it; after exactly 3 its bits are P's and the tap is
 * lost. The press after it always shifts. */
ZTEST(act_shifting, test_ri_lost_press_is_one_tap)
{
	for (uint8_t unheard = 0; unheard <= 3; unheard++) {
		uint8_t q = (uint8_t)(6u + unheard);
		uint8_t want = unheard < 3u ? 6u : 5u;

		ri_start();
		(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
		(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 5, 80);
		advance(300);
		zassert_equal(fx.gc.gear, 5);
		(void)ri(0, RADIANT_ACT_ACTION_RELEASED, q, 80);
		advance(300);
		zassert_equal(fx.gc.gear, want, "%u unheard: gear %u", unheard,
			      fx.gc.gear);
		(void)ri(0, RADIANT_ACT_ACTION_PRESSED, (uint8_t)(q + 1u), 0);
		(void)ri(0, RADIANT_ACT_ACTION_RELEASED, (uint8_t)(q + 1u), 80);
		advance(300);
		zassert_equal(fx.gc.gear, want + 1u);
	}
}

/* A press that waits for a pattern and whose gesture ends with nothing run:
 * its own *released* is still its one short press (3.4 rule 5). */

/* Control 0 of `slot`: a press steps, `pattern` goes to gear 9; with `chord`
 * 0 and 1 together go to gear 8. */
static void wait_map(int slot, uint8_t pattern, bool chord)
{
	uint8_t s = (uint8_t)slot;

	memcpy(fx.core.input_map[0],
	       ((const uint8_t[5]){ s, 0, 0xFF, RADIANT_ACT_A_STEP, 1 }), 5);
	memcpy(fx.core.input_map[1],
	       ((const uint8_t[5]){ (uint8_t)(s | pattern << 6), 0, 0xFF,
				    RADIANT_ACT_A_GOTO, 9 }), 5);
	memcpy(fx.core.input_map[2],
	       ((const uint8_t[5]){ (uint8_t)(s | RADIANT_ACT_PAT_CHORD << 6),
				    0, 0xF1, RADIANT_ACT_A_GOTO, 8 }), 5);
	fx.core.map_used = chord ? 7u : 3u;
}

/* The late *released* of press 5, twice: the gears it moved. */
static int late_release(uint32_t age_ms)
{
	uint8_t gear = fx.gc.gear;

	for (int i = 0; i < 2; i++) {
		(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 5, age_ms);
		advance(500);
	}
	return (int)fx.gc.gear - (int)gear;
}

ZTEST(act_shifting, test_undecided_press_runs_at_its_release)
{
	static const uint8_t patterns[] = { RADIANT_ACT_PAT_LONG,
					    RADIANT_ACT_PAT_DOUBLE };

	for (size_t i = 0; i < ARRAY_SIZE(patterns); i++) {
		ri_start();
		wait_map(fx.slot, patterns[i], false);
		(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
		advance(400);              /* past 3 keep-alive intervals */
		zassert_equal(fx.gc.gear, 4, "it did nothing yet");
		(void)ri(0, RADIANT_ACT_ACTION_HELD, 5, 0);
		advance(100);
		zassert_equal(late_release(400), 1, "pattern %u", patterns[i]);
		(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 6, 0);
		advance(80);
		(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 6, 80);
		advance(1000);
		zassert_equal(fx.gc.gear, 6, "the next is a tap");
		/* past its maximum age: its last word all the same */
		(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 9, 0);
		advance(400);
		zassert_equal(late_release(1100), 0);
		zassert_equal(late_release(400), 0);
	}
}

/* The whole press id of BLE and page 32: the same, and an older id is used. */
ZTEST(act_shifting, test_undecided_press_with_a_whole_id)
{
	uint8_t b[7];

	defaults();
	start();
	wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
	(void)input(0, RADIANT_ACT_SHIFTING_FN_HARDER,
		    RADIANT_ACT_ACTION_PRESSED, 200);
	advance(400);
	zassert_equal(fx.gc.gear, 4);
	for (uint8_t q = 199; q <= 200; q++) {
		for (int i = 0; i < 2; i++) {
			size_t len = radiant_act_shifting_input_body(
				++fx.seq, 0, RADIANT_ACT_SHIFTING_FN_HARDER,
				RADIANT_ACT_ACTION_RELEASED, q, 45, b);

			(void)cmd(b, len);
			advance(200);
			zassert_equal(fx.gc.gear, q == 200 ? 5 : 4);
		}
	}
}

enum between { B_STOP, B_CANCEL, B_FAULT, B_LOCK, B_MODE, B_BATTERY, B_OVERRIDE,
	       B_OVERRIDE_ENDS, B_MAPPED_STOP, B_RELEASE_CONTROL, B_COUNT };

static void happens(enum between what, int other)
{
	static const uint8_t stop[] = { RADIANT_ACT_OP_STOP };
	static const uint8_t cancel[] = { RADIANT_ACT_OP_CANCEL };
	static const uint8_t end[] = { RADIANT_ACT_OP_RELEASE_CONTROL };
	static const uint8_t manual[] = { RADIANT_ACT_OP_SET_MODE,
					  RADIANT_ACT_MODE_MANUAL };
	static const struct radiant_act_fault f = { .severity = 1, .failure = 1 };
	uint8_t burst[24];
	uint32_t counter;

	switch (what) {
	case B_STOP:
		(void)cmd_on(other, stop, sizeof(stop), NULL);
		break;
	case B_CANCEL:
		(void)cmd_on(other, cancel, sizeof(cancel), NULL);
		break;
	case B_FAULT:
		radiant_act_raise_fault(&fx.core, &f, false);
		radiant_act_clear_faults(&fx.core);
		break;
	case B_LOCK:
		radiant_act_lock_now(&fx.core, RADIANT_ACT_LOCAL);
		fx.core.locked = false;
		break;
	case B_MODE:
		(void)radiant_act_set_mode(&fx.core, RADIANT_ACT_MODE_AUTOMATIC,
					   RADIANT_ACT_LOCAL, RADIANT_ACT_CR_NONE);
		(void)radiant_act_set_mode(&fx.core, RADIANT_ACT_MODE_MANUAL,
					   RADIANT_ACT_LOCAL, RADIANT_ACT_CR_NONE);
		break;
	case B_BATTERY:
		radiant_act_set_battery(&fx.core, 1);
		radiant_act_set_battery(&fx.core, 90);
		break;
	case B_OVERRIDE: {
		uint8_t b[7];
		size_t len = radiant_act_shifting_input_body(
			++fx.seq, 3, RADIANT_ACT_SHIFTING_FN_HARDER,
			RADIANT_ACT_ACTION_PRESSED, 1, 0, b);

		fx.core.has_target_rank = true;
		fx.core.target_rank = RADIANT_ACT_RANK_CONTROLLER;
		(void)cmd_on(other, b, len, NULL);
		zassert_true(fx.core.override);
		break;
	}
	case B_OVERRIDE_ENDS:
		/* the mode it is in already: it ends the override alone */
		(void)cmd_on(other, manual, sizeof(manual), NULL);
		zassert_false(fx.core.override);
		break;
	case B_MAPPED_STOP:
		(void)ri(1, RADIANT_ACT_ACTION_PRESSED, 1, 0);
		break;
	case B_RELEASE_CONTROL:
		zassert_ok(radiant_act_ctl_command(&ri_ctl, fx.now, end,
						   sizeof(end), 0, burst,
						   &counter));
		expect(radiant_act_radiant_receive(&fx.core, fx.now, burst,
						   sizeof(burst)),
		       RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
		break;
	default:
		break;
	}
}

/* Whatever ends or refuses motion between the press and its late *released*,
 * before or after the gesture ended: nothing runs. */
ZTEST(act_shifting, test_undecided_press_and_a_stop_or_a_gate)
{
	for (int what = 0; what < B_COUNT; what++) {
		for (int64_t wait = 0; wait <= 300; wait += 300) {
			int other, moved;

			ri_start();
			other = pair(RADIANT_ACT_WINDOW_REMOTE, ADDR2);
			wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
			memcpy(fx.core.input_map[3],
			       ((const uint8_t[5]){ (uint8_t)fx.slot, 1, 0xFF,
						    RADIANT_ACT_A_STOP, 0xFF }),
			       5);
			fx.core.map_used |= 1u << 3;
			if (what == B_OVERRIDE_ENDS) {
				fx.core.override = true;
				fx.core.override_slot = (uint8_t)other;
				fx.core.override_since = fx.now;
			}
			(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
			advance(100 + wait);
			happens((enum between)what, other);
			advance(600);
			moved = late_release(400);
			zassert_equal(moved, 0, "case %d wait %d moved %d", what,
				      (int)wait, moved);
		}
	}
}

/* The longest chord window (200 ms) ends before 3 keep-alive intervals do: the
 * press was no chord, so it runs. The other control's press is its own. */
ZTEST(act_shifting, test_undecided_press_with_a_chord_entry)
{
	for (uint8_t window = 6; window <= 20; window += 14) {
		int app;

		ri_start();
		app = pair(RADIANT_ACT_WINDOW_APP, ADDR2);
		set_param(app, RADIANT_ACT_SHIFTING_P_CHORD_WINDOW, window,
			  RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
		wait_map(fx.slot, RADIANT_ACT_PAT_LONG, true);
		memcpy(fx.core.input_map[3],
		       ((const uint8_t[5]){ (uint8_t)fx.slot, 1, 0xFF,
					    RADIANT_ACT_A_STEP, 0xFF }), 5);
		fx.core.map_used |= 1u << 3;
		(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
		advance(400);
		(void)ri(1, RADIANT_ACT_ACTION_PRESSED, 1, 0);
		(void)ri(1, RADIANT_ACT_ACTION_RELEASED, 1, 20);
		advance(300);
		zassert_equal(fx.gc.gear, 3);
		zassert_equal(late_release(400), 1, "window %u: gear %u", window,
			      fx.gc.gear);
	}
}

/* The press was answered *expired* while it waited: it never runs. */
ZTEST(act_shifting, test_undecided_press_expired)
{
	uint8_t b[7], burst[24];
	uint32_t counter;
	struct radiant_act_proc *p;
	size_t len;

	ri_start();
	wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
	len = radiant_act_shifting_input_body(0, 0, RADIANT_ACT_SHIFTING_FN_HARDER,
					      RADIANT_ACT_ACTION_PRESSED, 5, 0, b);
	zassert_ok(radiant_act_ctl_command(&ri_ctl, fx.now, b, len, 1, burst,
					   &counter));
	p = radiant_act_radiant_receive(&fx.core, fx.now, burst, sizeof(burst));
	advance(400);
	expect(p, RADIANT_ACT_EXPIRED, RADIANT_ACT_R_NONE);
	zassert_equal(late_release(400), 0);
}

/* The late *released* of a press on a control with a long press entry: from the
 * long press time on, long and short can no longer be told apart. Nothing
 * runs, the lever is told *expired*, and that press is used (3.4 rule 5). */
ZTEST(act_shifting, test_late_release_past_the_long_press)
{
	/* the press was heard and ended undecided; it was lost; it was lost
	 * while an older one was still open */
	enum { UNDECIDED, LOST, OPEN, PATHS };
	static const uint16_t ages[] = { 400, 500, 900, 1100 };

	for (int path = 0; path < PATHS; path++) {
		for (size_t i = 0; i < ARRAY_SIZE(ages); i++) {
			uint8_t want = i == 0 ? 5 : 4;
			struct radiant_act_proc *p;

			ri_start();
			wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
			if (path != LOST) {
				(void)ri(0, RADIANT_ACT_ACTION_PRESSED,
					 path == OPEN ? 4 : 5, 0);
				advance(path == OPEN ? 100 : 400);
			}
			p = ri(0, RADIANT_ACT_ACTION_RELEASED, 5, ages[i]);
			if (i != 0) {
				expect(p, RADIANT_ACT_EXPIRED, RADIANT_ACT_R_NONE);
			}
			advance(1000);
			zassert_equal(fx.gc.gear, want, "path %d age %u: gear %u",
				      path, ages[i], fx.gc.gear);
			/* nothing of that press runs later, however young its
			 * next message says it is */
			for (uint32_t age = 100; age <= 600; age += 250) {
				(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 5, age);
				advance(500);
			}
			(void)ri(0, RADIANT_ACT_ACTION_HELD, 5, 0);
			advance(1000);
			zassert_equal(fx.gc.gear, want, "path %d age %u again: gear %u",
				      path, ages[i], fx.gc.gear);
			/* the rider presses again */
			(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 6, 0);
			advance(80);
			(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 6, 80);
			advance(300);
			zassert_equal(fx.gc.gear, want + 1u);
		}
	}
}

/* The whole press id and the 10 ms age of BLE and page 32: the limit is the
 * long press time parameter, the BLE result *Operation Failed*, and the late
 * *pressed* of that press is used. */
ZTEST(act_shifting, test_late_release_and_the_long_press_time)
{
	static const struct {
		uint8_t long_10ms, age_10ms;
		bool runs;
	} k[] = { { 50, 49, true }, { 50, 50, false }, { 80, 79, true },
		  { 80, 80, false }, { 20, 20, false } };

	for (size_t i = 0; i < ARRAY_SIZE(k); i++) {
		uint8_t b[7];
		uint8_t want = k[i].runs ? 5 : 4;
		struct radiant_act_proc *p;

		defaults();
		start();
		wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
		set_param(pair(RADIANT_ACT_WINDOW_APP, ADDR2),
			  RADIANT_ACT_SHIFTING_P_LONG_PRESS, k[i].long_10ms,
			  RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
		(void)radiant_act_shifting_input_body(
			++fx.seq, 0, RADIANT_ACT_SHIFTING_FN_HARDER,
			RADIANT_ACT_ACTION_RELEASED, 200, k[i].age_10ms, b);
		p = cmd(b, sizeof(b));
		if (!k[i].runs) {
			expect(p, RADIANT_ACT_EXPIRED, RADIANT_ACT_R_NONE);
			zassert_equal(radiant_act_cp_result(p->state, p->reason, false),
				      RADIANT_ACT_CP_FAILED);
		}
		advance(300);
		zassert_equal(fx.gc.gear, want, "case %u: gear %u",
			      (unsigned int)i, fx.gc.gear);
		(void)input(0, RADIANT_ACT_SHIFTING_FN_HARDER,
			    RADIANT_ACT_ACTION_PRESSED, 200);
		advance(1500);
		zassert_equal(fx.gc.gear, want);
	}
}

/* A press that arrives late, because it waited for a standby beacon, makes a
 * hold look shorter. The *released* tells: its press age is the long press time
 * or more, and the control was heard down just before. Without the second the
 * *released* itself may be late, and a tap stays a tap (3.5). */
ZTEST(act_shifting, test_a_hold_that_began_in_standby)
{
	static const struct {
		uint16_t helds;         /* 100 ms apart, from the *pressed* on */
		uint16_t held_age;      /* of the last one */
		uint16_t then;          /* from it to the *released* */
		uint16_t age;           /* the press age there */
		uint8_t gear;
	} k[] = {
		{ 2, 0, 60, 510, 9 }, { 2, 0, 60, 500, 5 }, { 2, 0, 60, 460, 5 },
		{ 2, 0, 150, 600, 9 }, { 2, 0, 170, 600, 5 }, { 2, 40, 60, 510, 5 },
		{ 0, 0, 60, 510, 5 }, { 1, 0, 290, 900, 5 }, { 3, 0, 90, 1100, 9 },
	};

	for (int dbl = 0; dbl < 2; dbl++) {
		for (size_t i = 0; i < ARRAY_SIZE(k); i++) {
			ri_start();
			wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
			if (dbl != 0) {
				memcpy(fx.core.input_map[2],
				       ((const uint8_t[5]){
					       (uint8_t)(fx.slot | RADIANT_ACT_PAT_DOUBLE << 6),
					       0, 0xFF, RADIANT_ACT_A_GOTO, 1 }), 5);
				fx.core.map_used = 7u;
			}
			(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
			for (uint16_t h = 1; h <= k[i].helds; h++) {
				advance(100);
				(void)ri(0, RADIANT_ACT_ACTION_HELD, 5,
					 h == k[i].helds ? k[i].held_age : 0);
			}
			advance(k[i].then);
			zassert_equal(fx.gc.gear, 4, "not decided yet");
			(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 5, k[i].age);
			/* once more under a new counter: nothing more */
			(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 5, 1200);
			advance(2000);
			zassert_equal(fx.gc.gear, k[i].gear, "double %d case %u: gear %u", dbl,
				      (unsigned int)i, fx.gc.gear);
		}
	}
}

/* The same on BLE, where the press age is in 10 ms and not rounded up. */
ZTEST(act_shifting, test_a_hold_that_began_in_standby_on_ble)
{
	for (uint8_t age = 49; age <= 50; age++) {
		uint8_t b[7];

		defaults();
		start();
		wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
		(void)input(0, RADIANT_ACT_SHIFTING_FN_HARDER, RADIANT_ACT_ACTION_PRESSED, 5);
		advance(100);
		(void)input(0, RADIANT_ACT_SHIFTING_FN_HARDER, RADIANT_ACT_ACTION_HELD, 5);
		advance(90);
		(void)radiant_act_shifting_input_body(++fx.seq, 0, RADIANT_ACT_SHIFTING_FN_HARDER,
						      RADIANT_ACT_ACTION_RELEASED, 5, age, b);
		(void)cmd(b, sizeof(b));
		advance(2000);
		zassert_equal(fx.gc.gear, age == 50 ? 9 : 5, "age %u: gear %u", age, fx.gc.gear);
	}
}

/* A press entry that stops, and a long press entry: the late *released* still
 * stops, past the long press time too, up to its maximum age. */
ZTEST(act_shifting, test_a_late_stop_still_stops)
{
	static const uint16_t ages[] = { 400, 700, 1000, 1100 };
	static const uint8_t gear9[] = { RADIANT_ACT_SHIFTING_OP_SET_GEAR, 9 };

	for (int heard = 0; heard < 2; heard++) {
		for (size_t i = 0; i < ARRAY_SIZE(ages); i++) {
			struct radiant_act_proc *p;
			int other;

			ri_start();
			other = pair(RADIANT_ACT_WINDOW_REMOTE, ADDR2);
			wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
			fx.core.input_map[0][3] = RADIANT_ACT_A_STOP;
			fx.core.input_map[0][4] = 0xFF;
			if (heard != 0) {
				(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
				advance(400);
			}
			(void)cmd_on(other, gear9, sizeof(gear9), NULL);
			advance(30);
			p = ri(0, RADIANT_ACT_ACTION_RELEASED, 5, ages[i]);
			if (ages[i] > 1000) {
				expect(p, RADIANT_ACT_EXPIRED, RADIANT_ACT_R_NONE);
			} else {
				zassert_not_equal(p->state, RADIANT_ACT_EXPIRED);
			}
			advance(2000);
			zassert_equal(fx.gc.gear, ages[i] > 1000 ? 9 : 5, "heard %d age %u: gear %u",
				      heard, ages[i], fx.gc.gear);
		}
	}
}

/* No long press entry applies to the control: as before, however long the
 * press was inside its maximum age. And a press that was heard is timed here,
 * not by the age it states: a tap that page 35 rounds up to 500 ms is one. */
ZTEST(act_shifting, test_late_release_without_a_long_press)
{
	for (int k = 0; k < 4; k++) {
		ri_start();
		if (k == 1) {
			wait_map(fx.slot, RADIANT_ACT_PAT_DOUBLE, false);
		} else if (k >= 2) {
			wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
		}
		if (k == 2) {
			/* another control's long press */
			fx.core.input_map[1][1] = 1;
		}
		if (k == 3) {
			(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
			for (int i = 0; i < 4; i++) {
				advance(100);
				(void)ri(0, RADIANT_ACT_ACTION_HELD, 5, 0);
			}
			advance(20);
		}
		(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 5, k == 3 ? 420 : 900);
		advance(1000);
		zassert_equal(fx.gc.gear, 5, "case %d: gear %u", k, fx.gc.gear);
	}
}

/* A *released* whose *pressed* was lost is a newer press: it ends the gesture
 * still open on its control (3.4 rule 4), so nothing of the older press acts
 * after it and nothing of it is read against the newer id. */
ZTEST(act_shifting, test_newer_release_ends_a_waiting_press)
{
	static const uint8_t patterns[] = { RADIANT_ACT_PAT_LONG,
					    RADIANT_ACT_PAT_DOUBLE };

	for (size_t i = 0; i < ARRAY_SIZE(patterns); i++) {
		ri_start();
		wait_map(fx.slot, patterns[i], false);
		(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
		advance(100);
		(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 6, 20);
		advance(500);              /* past 5's keep-alives */
		zassert_equal(fx.gc.gear, 5);
		(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 6, 500);
		advance(500);
		zassert_equal(fx.gc.gear, 5, "pattern %u: gear %u", patterns[i],
			      fx.gc.gear);
	}
	/* the mark names no press id: only the newest press leaves one */
	ri_start();
	wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
	(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
	fx.core.slots[fx.slot].newest_p[0]++;
	advance(400);
	zassert_equal(fx.core.slots[fx.slot].undecided, 0);
	/* the long press does not act after the newer one, run or too old */
	for (uint32_t age = 20; age <= 1100; age += 1080) {
		ri_start();
		wait_map(fx.slot, RADIANT_ACT_PAT_LONG, false);
		(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
		for (int i = 0; i < 4; i++) {
			advance(100);
			(void)ri(0, RADIANT_ACT_ACTION_HELD, 5, 0);
		}
		(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 6, age);
		advance(1000);
		zassert_equal(fx.gc.gear, age == 20 ? 5 : 4, "age %u: gear %u",
			      age, fx.gc.gear);
	}
}

/* The first tap of a possible double is a whole tap: it acts before the newer
 * one, and no third press makes a double of it. */
ZTEST(act_shifting, test_newer_release_after_a_tap_that_waits)
{
	ri_start();
	wait_map(fx.slot, RADIANT_ACT_PAT_DOUBLE, false);
	(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
	advance(100);
	(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 5, 100);
	advance(60);
	zassert_equal(fx.gc.gear, 4);
	(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 6, 20);
	advance(60);
	(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 7, 0);
	advance(60);
	(void)ri(0, RADIANT_ACT_ACTION_RELEASED, 7, 60);
	advance(1500);
	zassert_equal(fx.gc.gear, 7, "gear %u", fx.gc.gear);
}

/* A control with a pattern but no press entry keeps its default action (3.5),
 * whether its *pressed* was heard or lost. An entry that says *nothing* moves
 * nothing. */
ZTEST(act_shifting, test_lost_press_takes_the_default_action)
{
	static const uint8_t P[] = { RADIANT_ACT_PAT_PRESS, RADIANT_ACT_PAT_LONG,
				     RADIANT_ACT_PAT_DOUBLE, RADIANT_ACT_PAT_CHORD };

	for (int k = 0; k < 6; k++) {
		for (int heard = 0; heard < 2; heard++) {
			uint8_t b[7];
			uint8_t s, want = k < 4 ? 5 : 4;

			defaults();
			start();
			s = (uint8_t)fx.slot;
			/* 0 no entry, 1-3 one pattern, 4 *nothing*, 5 long and
			 * *nothing* */
			if (k >= 1 && k <= 3) {
				memcpy(fx.core.input_map[0],
				       ((const uint8_t[5]){
					       (uint8_t)(s | P[k] << 6), 0,
					       k == 3 ? 0xF1 : 0xFF,
					       RADIANT_ACT_A_GOTO, 9 }), 5);
				fx.core.map_used = 1u;
			} else if (k >= 4) {
				wait_map(s, RADIANT_ACT_PAT_LONG, false);
				fx.core.input_map[0][3] = RADIANT_ACT_A_NOTHING;
				fx.core.map_used = k == 4 ? 1u : 3u;
			}
			if (heard != 0) {
				(void)input(0, RADIANT_ACT_SHIFTING_FN_HARDER,
					    RADIANT_ACT_ACTION_PRESSED, 1);
			}
			advance(80);
			(void)cmd(b, radiant_act_shifting_input_body(
					     ++fx.seq, 0,
					     RADIANT_ACT_SHIFTING_FN_HARDER,
					     RADIANT_ACT_ACTION_RELEASED, 1, 8, b));
			advance(1000);
			zassert_equal(fx.gc.gear, want, "case %d heard %d gear %u",
				      k, heard, fx.gc.gear);
		}
	}
}

/* A press starts the rider's override itself: that one does not clear it. An
 * override that ended before the press does not either, although the press is
 * what notices the end. */
ZTEST(act_shifting, test_undecided_press_in_automatic_mode)
{
	static const uint8_t timeout[] = { RADIANT_ACT_OP_SET_PARAMETER,
					   RADIANT_ACT_P_OVERRIDE_TIMEOUT, 5, 0 };
	int moved;

	for (uint8_t pattern = RADIANT_ACT_PAT_LONG;
	     pattern <= RADIANT_ACT_PAT_DOUBLE; pattern++) {
		for (int lapsed = 0; lapsed < 2; lapsed++) {
			ri_start();
			wait_map(fx.slot, pattern, false);
			if (lapsed != 0) {
				expect(cmd_on(pair(RADIANT_ACT_WINDOW_APP, ADDR2),
					      timeout, sizeof(timeout), NULL),
				       RADIANT_ACT_COMPLETED,
				       RADIANT_ACT_BASIS_MEASURED);
				fx.core.override = true;
				fx.core.override_slot = (uint8_t)fx.slot;
				fx.core.override_since = fx.now - 6000;
			} else {
				fx.core.mode = RADIANT_ACT_MODE_AUTOMATIC;
			}
			(void)ri(0, RADIANT_ACT_ACTION_PRESSED, 5, 0);
			zassert_equal(fx.core.override, lapsed == 0);
			advance(400);
			moved = late_release(400);
			zassert_equal(moved, 1, "pattern %u lapsed %d moved %d",
				      pattern, lapsed, moved);
		}
	}
}

/* ── 3.6, 3.7: the group ────────────────────────────────────────────────── */

static void primary_with_front(void)
{
	defaults();
	fx.sc.primary = true;
	start();
	fx.member.reachable = true;
	zassert_ok(radiant_act_shifting_attach_member(
		&fx.core, 1, RADIANT_ACT_SHIFTING_FRONT, true, &LINK,
		&fx.member));
}

ZTEST(act_shifting, test_primary_forwards_a_front_press)
{
	struct radiant_act_proc *p;

	primary_with_front();
	p = input(2, RADIANT_ACT_SHIFTING_FN_FRONT_HARDER,
		  RADIANT_ACT_ACTION_PRESSED, 1);
	advance(10);
	zassert_equal(fx.member.n, 1, "sent to the member");
	zassert_equal(fx.member.len, 4);
	zassert_equal(fx.member.body[0], RADIANT_ACT_SHIFTING_OP_SHIFT);
	zassert_equal((int8_t)fx.member.body[2], 1);
	zassert_equal(fx.member.body[3], RADIANT_ACT_CR_FORWARDED << 4,
		      "the reason: forwarded");
	zassert_true(fx.member.max_age >= 10);
	expect(p, RADIANT_ACT_PENDING, RADIANT_ACT_R_WAIT_MEMBER);
	fx.member.answer = true;
	fx.member.state = RADIANT_ACT_COMPLETED;
	fx.member.reason = RADIANT_ACT_BASIS_ASSUMED;
	advance(50);
	expect(p, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ASSUMED);
	zassert_equal(fx.gc.gear, 4, "the rear did not move");
}

ZTEST(act_shifting, test_forward_times_out)
{
	struct radiant_act_proc *p;

	primary_with_front();
	p = input(2, RADIANT_ACT_SHIFTING_FN_FRONT_EASIER,
		  RADIANT_ACT_ACTION_PRESSED, 1);
	advance(1500);
	expect(p, RADIANT_ACT_PENDING, RADIANT_ACT_R_WAIT_MEMBER);
	advance(600);
	expect(p, RADIANT_ACT_FAILED, RADIANT_ACT_R_TIMEOUT);
}

ZTEST(act_shifting, test_forward_member_unreachable)
{
	struct radiant_act_proc *p;

	primary_with_front();
	fx.member.reachable = false;
	p = input(2, RADIANT_ACT_SHIFTING_FN_FRONT_HARDER,
		  RADIANT_ACT_ACTION_PRESSED, 1);
	advance(10);
	expect(p, RADIANT_ACT_FAILED, RADIANT_ACT_R_MEMBER_MISSING);
}

ZTEST(act_shifting, test_front_trim_from_the_heard_rear)
{
	struct radiant_act_shifting_p1 r = {
		.gear = 4, .requested_gear = 0xFF, .gear_count = 12,
	};
	uint8_t raw[8];

	defaults();
	fx.sc.type = RADIANT_ACT_SHIFTING_FRONT;
	fx.sc.gear_count = 2;
	fx.sc.gear = 0;
	start();
	zassert_equal(radiant_act_shifting_front_trim(&fx.core, fx.now), -1,
		      "nothing heard");
	radiant_act_shifting_p1_encode(&r, raw);
	radiant_act_shifting_hear_member(&fx.core, fx.now, raw, 0);
	zassert_equal(radiant_act_shifting_front_trim(&fx.core, fx.now), 4);
	advance(1000);
	zassert_equal(radiant_act_shifting_front_trim(&fx.core, fx.now), 4);
	advance(1100);
	zassert_equal(radiant_act_shifting_front_trim(&fx.core, fx.now), -1,
		      "stale: neutral");
	r.gear = 9;
	radiant_act_shifting_p1_encode(&r, raw);
	radiant_act_shifting_hear_member(&fx.core, fx.now, raw, 3000);
	zassert_equal(radiant_act_shifting_front_trim(&fx.core, fx.now), -1,
		      "heard too long ago");
	radiant_act_shifting_hear_member(&fx.core, fx.now, raw, 0);
	zassert_equal(radiant_act_shifting_front_trim(&fx.core, fx.now), 9);
	zassert_equal(fx.gc.gear, 0, "listening moves nothing");
}

ZTEST(act_shifting, test_members_bounded)
{
	defaults();
	fx.sc.primary = true;
	start();
	zassert_ok(radiant_act_shifting_attach_member(
		&fx.core, 1, RADIANT_ACT_SHIFTING_FRONT, true, &LINK,
		&fx.member));
	zassert_ok(radiant_act_shifting_attach_member(
		&fx.core, 2, RADIANT_ACT_SHIFTING_HUB, true, &LINK, &fx.member));
	zassert_equal(radiant_act_shifting_attach_member(
			      &fx.core, 3, RADIANT_ACT_SHIFTING_HUB, true, &LINK,
			      &fx.member),
		      -ENOMEM);
	/* the same index replaces */
	zassert_ok(radiant_act_shifting_attach_member(
		&fx.core, 2, RADIANT_ACT_SHIFTING_HUB, false, &LINK,
		&fx.member));
	radiant_act_shifting_detach_member(&fx.core, 2);
	zassert_ok(radiant_act_shifting_attach_member(
		&fx.core, 3, RADIANT_ACT_SHIFTING_HUB, true, &LINK, &fx.member));
}

/* ── Declarations and set-up ────────────────────────────────────────────── */

ZTEST(act_shifting, test_declarations_16_and_17)
{
	uint8_t p[8];
	struct radiant_act_shifting_decl16 d16 = { 0 };
	struct radiant_act_shifting_decl17 d17 = { 0 };
	bool seen16 = false, seen17 = false;

	defaults();
	start();
	for (uint8_t i = 0; radiant_act_declaration(&fx.core, i, p); i++) {
		if (p[1] == 16u) {
			zassert_ok(radiant_act_shifting_decl16_decode(p, &d16));
			seen16 = true;
		} else if (p[1] == 17u) {
			zassert_ok(radiant_act_shifting_decl17_decode(p, &d17));
			seen17 = true;
		}
	}
	zassert_true(seen16 && seen17);
	zassert_equal(d16.type, RADIANT_ACT_SHIFTING_REAR);
	zassert_equal(d16.max_gears, fx.sc.max_gears);
	zassert_equal(d16.max_per_command, fx.sc.max_per_command);
	zassert_equal(d16.shift_time_ms, fx.sc.shift_time_ms);
	zassert_equal(d17.max_waiting, fx.sc.max_waiting);
}

ZTEST(act_shifting, test_init_refuses_bad_config)
{
	struct radiant_act_shifting s;

	defaults();
	fx.sc.max_waiting = RADIANT_ACT_SHIFTING_WAITING_MAX + 1u;
	zassert_equal(radiant_act_shifting_init(&s, &fx.sc), -EINVAL);
	defaults();
	fx.sc.gear_count = (uint8_t)(fx.sc.max_gears + 1u);
	zassert_equal(radiant_act_shifting_init(&s, &fx.sc), -EINVAL);
	defaults();
	fx.sc.shift_time_ms = 0;
	zassert_equal(radiant_act_shifting_init(&s, &fx.sc), -EINVAL);
	defaults();
	fx.sc.max_waiting = 0;          /* declaration 17 byte 5: 1-252 */
	zassert_equal(radiant_act_shifting_init(&s, &fx.sc), -EINVAL);
}

/* ── Review fixes (3.1, 3.6, 3.7, 3.9, 5.2, 5.4) ────────────────────────── */

ZTEST(act_shifting, test_set_gear_after_stop_runs_to_its_gear)
{
	static const uint8_t stop[] = { RADIANT_ACT_OP_STOP };
	struct radiant_act_proc *g;

	defaults();
	start();
	(void)set_gear(6);
	advance(30);
	(void)cmd(stop, sizeof(stop));
	g = set_gear(9);
	expect(g, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE);
	advance(1000);
	zassert_equal(g->state, RADIANT_ACT_COMPLETED);
	zassert_equal(fx.gc.gear, 9);
}

ZTEST(act_shifting, test_lost_position_reads_0xfe)
{
	uint8_t raw[8];

	defaults();
	start();
	radiant_act_shifting_impact(&fx.core, fx.now);
	radiant_act_shifting_page1_raw(&fx.core, raw);
	zassert_equal(raw[2], 0xFE, "5.2: not available, the position lost");
}

ZTEST(act_shifting, test_unconfigured_toggle_and_goto_are_blocked)
{
	uint8_t b[3];
	struct radiant_act_proc *p;
	uint8_t cp = 0;

	defaults();
	fx.sc.gear_count = 0xFF;
	start();
	p = cmd_on(fx.slot, b, radiant_act_shifting_toggle_body(1, 0xFF, b),
		   &cp);
	zassert_not_null(p, "cp %u", cp);
	expect(p, RADIANT_ACT_BLOCKED, RADIANT_ACT_R_NOT_CONFIGURED);
}

ZTEST(act_shifting, test_trim_without_trim_is_not_supported)
{
	uint8_t b[4];
	struct radiant_act_proc *p;
	uint8_t cp = 0;

	defaults();
	start();
	zassert_false(radiant_act_takes(&fx.core, RADIANT_ACT_SHIFTING_OP_TRIM));
	p = cmd_on(fx.slot, b, radiant_act_shifting_trim_body(1, 1, 0xFF, b),
		   &cp);
	zassert_true(p == NULL ? cp == RADIANT_ACT_CP_NOT_SUPPORTED
			       : p->reason == RADIANT_ACT_R_NOT_SUPPORTED,
		     "cp %u", cp);
}

ZTEST(act_shifting, test_a_rear_that_lost_its_gear_trims_neutral)
{
	struct radiant_act_shifting_p1 r = {
		.gear = 0xFE, .requested_gear = 0xFF, .gear_count = 12,
	};
	uint8_t raw[8];

	defaults();
	fx.sc.type = RADIANT_ACT_SHIFTING_FRONT;
	fx.sc.gear_count = 2;
	fx.sc.gear = 0;
	start();
	radiant_act_shifting_p1_encode(&r, raw);
	radiant_act_shifting_hear_member(&fx.core, fx.now, raw, 0);
	zassert_equal(radiant_act_shifting_front_trim(&fx.core, fx.now), -1);
}

static int asked;

static bool m_retransmit_count(void *user, uint32_t handle)
{
	(void)user;
	(void)handle;
	asked++;
	return true;
}

ZTEST(act_shifting, test_a_forward_is_asked_again_once)
{
	static const struct radiant_act_shifting_link link = {
		.send = m_send, .result = m_result,
		.retransmit = m_retransmit_count,
	};
	struct radiant_act_proc *p;

	defaults();
	fx.sc.primary = true;
	start();
	fx.member.reachable = true;
	zassert_ok(radiant_act_shifting_attach_member(
		&fx.core, 1, RADIANT_ACT_SHIFTING_FRONT, true, &link,
		&fx.member));
	asked = 0;
	p = input(2, RADIANT_ACT_SHIFTING_FN_FRONT_HARDER,
		  RADIANT_ACT_ACTION_PRESSED, 1);
	advance(1900);
	zassert_equal(asked, 1, "asked again %d times", asked);
	advance(200);
	expect(p, RADIANT_ACT_FAILED, RADIANT_ACT_R_TIMEOUT);
}

/* ── The stock 0x22 leader beside the kind (section 9) ─────────────────── */

/* The same cases as tools/test_ant_component.py LeaderTests. */
static const uint8_t L_REAR_P1[8] = { 1, 0x00, 4, 0xFF, 12, 1, 0x23, 0xFF };
static const uint8_t L_REAR_P2[8] = { 2, 0x00, 0x82, 17, 2, 33, 0xFF, 0x01 };
static const uint8_t L_FRONT_P1[8] = { 1, 0x00, 1, 0xFF, 2, 1, 0x00, 0xFF };
static const uint8_t L_FRONT_P2[8] = { 2, 0x00, 0xFF, 1, 0, 2, 0xFF, 0x03 };

ZTEST(act_shifting, test_leader_rear_and_its_front_member)
{
	struct radiant_act_shifting_leader l;

	radiant_act_shifting_leader_fill(RADIANT_ACT_SHIFTING_REAR, 0, L_REAR_P1,
					 L_REAR_P2, L_FRONT_P1, L_FRONT_P2, &l);
	zassert_equal(l.gear_rear, 4);
	zassert_equal(l.total_rear, 12);
	zassert_equal(l.gear_front, 1);
	zassert_equal(l.total_front, 2);
	/* the nibbles of the refused-easier (inboard), refused-harder and
	 * failed counters, which wrap */
	zassert_equal(l.invalid_in_rear, 1);
	zassert_equal(l.invalid_out_rear, 2);
	zassert_equal(l.fail_rear, 1);
	zassert_equal(l.invalid_in_front, 1);
	zassert_equal(l.invalid_out_front, 0);
	zassert_equal(l.fail_front, 2);
	zassert_false(l.trim, "a rear with no trim fills no page 4");
}

ZTEST(act_shifting, test_leader_without_a_member_reads_front_unknown)
{
	struct radiant_act_shifting_leader l;

	radiant_act_shifting_leader_fill(RADIANT_ACT_SHIFTING_HUB, 0, L_REAR_P1,
					 L_REAR_P2, NULL, NULL, &l);
	zassert_equal(l.gear_front, 7);
	zassert_equal(l.total_front, 0);
	zassert_equal(l.gear_rear, 4, "a hub reports as the rear");
}

ZTEST(act_shifting, test_leader_unknown_gears_and_counts)
{
	struct radiant_act_shifting_leader l;
	uint8_t p1[8];
	uint8_t m1[8];

	memcpy(p1, L_REAR_P1, 8);
	memcpy(m1, L_FRONT_P1, 8);
	p1[4] = 0xFF;                   /* not configured */
	m1[2] = 0xFE;                   /* between gears */
	radiant_act_shifting_leader_fill(RADIANT_ACT_SHIFTING_REAR, 0, p1,
					 L_REAR_P2, m1, NULL, &l);
	zassert_equal(l.gear_rear, 31);
	zassert_equal(l.total_rear, 0);
	zassert_equal(l.gear_front, 7);
	zassert_equal(l.total_front, 2);
	zassert_equal(l.fail_front, 0, "no page 2 heard: no counts");
	p1[4] = 32;                     /* past the 5-bit field */
	m1[4] = 8;                      /* past the 3-bit field */
	m1[2] = 1;
	radiant_act_shifting_leader_fill(RADIANT_ACT_SHIFTING_REAR, 0, p1,
					 L_REAR_P2, m1, NULL, &l);
	zassert_equal(l.gear_rear, 31);
	zassert_equal(l.total_rear, 0);
	zassert_equal(l.gear_front, 7);
	zassert_equal(l.total_front, 0);
}

ZTEST(act_shifting, test_leader_trim_is_the_leaders_own)
{
	struct radiant_act_shifting_leader l;

	/* a front leader, 3 trim steps, at -1: index 2 of 0..6 */
	radiant_act_shifting_leader_fill(RADIANT_ACT_SHIFTING_FRONT, 3,
					 L_FRONT_P1, L_FRONT_P2, L_REAR_P1,
					 L_REAR_P2, &l);
	zassert_true(l.trim);
	zassert_equal(l.max_front, 6);
	zassert_equal(l.trim_front, 2);
	zassert_equal(l.max_rear, 0);
	zassert_equal(l.trim_rear, 0);
	zassert_equal(l.gear_front, 1);
	zassert_equal(l.gear_rear, 4, "the member of a front leader is the rear");
}

/* ── 5.1: the awake time from power-on ──────────────────────────────────── */

#define POWER_ON_MS RADIANT_ACT_POWER_ON_AWAKE_MS
#define WAKE_MS     (30 * 60 * 1000)

/* Of the next 300 slots of the 273-count grid, how many are sent. */
static uint32_t sent_of_300(void)
{
	uint32_t n = 0;

	for (int i = 0; i < 300; i++) {
		struct radiant_act_tx tx;

		radiant_act_radiant_slot(&fx.core, fx.now, &tx);
		n += tx.npackets != 0u ? 1u : 0u;
		advance(8);
	}
	return n;
}

/* Owner decision 2026-12-26: one that never gets a command, in its box or
 * unpaired on a parked bike, goes to standby too. */
ZTEST(act_shifting, test_power_on_without_a_command_ends_in_standby)
{
	int64_t t0;

	defaults();
	begin();
	t0 = fx.now;
	zassert_equal(POWER_ON_MS, 300000);
	zassert_equal(sent_of_300(), 300u);
	step_to(t0 + POWER_ON_MS - 1);
	zassert_false(radiant_act_standby(&fx.core));
	step_to(t0 + POWER_ON_MS);
	zassert_true(radiant_act_standby(&fx.core));
	zassert_equal(sent_of_300(), 10u);

	/* another power-on: 5 minutes again */
	t0 = fx.now;
	radiant_act_power_loss(&fx.core, fx.now, 1);
	step_to(t0 + POWER_ON_MS - 1);
	zassert_false(radiant_act_standby(&fx.core));
	step_to(t0 + POWER_ON_MS);
	zassert_true(radiant_act_standby(&fx.core));
}

/* A maker's own time, apart from the one after a command. */
ZTEST(act_shifting, test_the_power_on_time_is_configurable)
{
	int64_t t0;

	defaults();
	begin();
	fx.cfg.power_on_awake_ms = 20000;
	fx.cfg.awake_ms = 40000;
	zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg,
					 &radiant_act_shifting_ops, &fx.gc, &IO,
					 fx.now));
	t0 = fx.now;
	step_to(t0 + 19999);
	zassert_false(radiant_act_standby(&fx.core));
	step_to(t0 + 20000);
	zassert_true(radiant_act_standby(&fx.core));
	radiant_act_wake(&fx.core, fx.now, true);
	step_to(t0 + 59999);
	zassert_false(radiant_act_standby(&fx.core));
	step_to(t0 + 60000);
	zassert_true(radiant_act_standby(&fx.core));
}

/* An accepted command has its 30 minutes, whenever it comes. A power-on after
 * it does not keep the rest of them. */
ZTEST(act_shifting, test_a_command_after_power_on_has_its_30_minutes)
{
	int64_t t0;

	defaults();
	begin();
	advance(60 * 1000);
	fx.slot = pair(RADIANT_ACT_WINDOW_REMOTE, ADDR);
	advance(60 * 1000);
	t0 = fx.now;
	tap(0, RADIANT_ACT_SHIFTING_FN_HARDER, 1);
	step_to(t0 + WAKE_MS - 1);
	zassert_false(radiant_act_standby(&fx.core));
	step_to(t0 + WAKE_MS);
	zassert_true(radiant_act_standby(&fx.core));

	tap(0, RADIANT_ACT_SHIFTING_FN_HARDER, 2);
	zassert_equal(sent_of_300(), 300u);
	t0 = fx.now;
	radiant_act_power_loss(&fx.core, fx.now, 0);
	step_to(t0 + POWER_ON_MS);
	zassert_true(radiant_act_standby(&fx.core));
}

/* A pairing window across the 5 minutes, opened just before their end, and
 * one opened in standby: every slot. */
ZTEST(act_shifting, test_a_window_at_the_end_of_the_power_on_time)
{
	static const uint8_t windows[] = {
		RADIANT_ACT_WINDOW_REMOTE, RADIANT_ACT_WINDOW_APP,
	};

	for (size_t i = 0; i < ARRAY_SIZE(windows); i++) {
		for (int late = 0; late < 2; late++) {
			defaults();
			begin();
			advance(POWER_ON_MS + (late != 0 ? 1000 : -1000));
			zassert_equal(radiant_act_standby(&fx.core), late != 0);
			zassert_ok(radiant_act_open_window(&fx.core, fx.now, windows[i],
							   RADIANT_ACT_LOCAL));
			for (int s = 0; s < 24; s++) {
				zassert_equal(sent_of_300(), 300u);
			}
			/* its 60 s over, a controller that joins has the rest */
			advance(5000);
			zassert_equal(fx.core.window, RADIANT_ACT_WINDOW_CLOSED);
			zassert_equal(sent_of_300(), 300u);
		}
	}
}

ZTEST(act_shifting, test_leader_from_the_gear_changer_now)
{
	struct radiant_act_shifting_leader l;

	defaults();
	fx.sc.gear_count = 12;
	fx.sc.gear = 4;
	start();
	radiant_act_shifting_leader(&fx.core, NULL, NULL, &l);
	zassert_equal(l.gear_rear, 4);
	zassert_equal(l.total_rear, 12);
}

ZTEST(act_shifting, test_leader_events_from_auxiliary_inputs)
{
	/* page 34: event 5, code 16, slot 0, control 2, function, pattern */
	uint8_t e[8] = { 34, 5, 0, 16, 0, 2, 3, RADIANT_ACT_PAT_PRESS };
	uint8_t type = 0xFF;
	uint8_t id = 0xFF;

	zassert_true(radiant_act_shifting_leader_event(e, &type, &id));
	zassert_equal(type, 0);
	zassert_equal(id, 3);
	e[7] = RADIANT_ACT_PAT_DOUBLE;
	zassert_true(radiant_act_shifting_leader_event(e, &type, &id));
	zassert_equal(type, 1);
	e[7] = RADIANT_ACT_PAT_LONG;
	zassert_true(radiant_act_shifting_leader_event(e, &type, &id));
	zassert_equal(type, 2);
	e[7] = RADIANT_ACT_PAT_CHORD;
	zassert_false(radiant_act_shifting_leader_event(e, &type, &id));
	e[7] = RADIANT_ACT_PAT_PRESS;
	e[6] = RADIANT_ACT_SHIFTING_FN_HARDER;  /* not auxiliary */
	zassert_false(radiant_act_shifting_leader_event(e, &type, &id));
	e[6] = 8;
	e[3] = RADIANT_ACT_SHIFTING_EV_BUSY;    /* another event */
	zassert_false(radiant_act_shifting_leader_event(e, &type, &id));
}

/* 8 rule 2: a head unit's STOP that changed nothing did not set the target, and the
 * rider's next shift starts no override; one that cut a shift short did. */
ZTEST(act_shifting, test_stop_that_ended_nothing_sets_no_target)
{
	static const uint8_t addr[6] = { 0xC0, 0xFF, 0xEE, 0, 0, 9 };
	static const uint8_t stops[] = { RADIANT_ACT_OP_STOP, RADIANT_ACT_OP_CANCEL };

	for (size_t i = 0; i < ARRAY_SIZE(stops); i++) {
		int head;

		defaults();
		start();
		head = pair(RADIANT_ACT_WINDOW_APP, addr);
		fx.core.slots[head].role = RADIANT_ACT_ROLE_HEAD_UNIT;
		expect(cmd_on(head, &stops[i], 1, NULL), RADIANT_ACT_COMPLETED,
		       RADIANT_ACT_BASIS_MEASURED);
		(void)shift(1);
		zassert_false(fx.core.override, "nothing in motion");
		(void)cmd_on(head, &stops[i], 1, NULL);
		advance(5000);
		(void)shift(3);
		zassert_false(fx.core.override, "a shift of one gear ends there anyway");
		(void)cmd_on(head, &stops[i], 1, NULL);
		advance(5000);
		(void)shift(1);
		zassert_true(fx.core.override, "a shift of three gears cut short");
	}
}

static void decode_all(const uint8_t page[8], const uint8_t *data, size_t len)
{
	uint8_t v[3];
	uint16_t value;

	ACT_RX_PAGE(page, radiant_act_shifting_p1, radiant_act_shifting_p1_decode,
		    radiant_act_shifting_p1_encode);
	ACT_RX_PAGE(page, radiant_act_shifting_p2, radiant_act_shifting_p2_decode,
		    radiant_act_shifting_p2_encode);
	ACT_RX_PAGE(page, radiant_act_shifting_record, radiant_act_shifting_p3_decode,
		    radiant_act_shifting_p3_encode);
	ACT_RX_PAGE(page, radiant_act_shifting_decl16, radiant_act_shifting_decl16_decode,
		    radiant_act_shifting_decl16_encode);
	ACT_RX_PAGE(page, radiant_act_shifting_decl17, radiant_act_shifting_decl17_decode,
		    radiant_act_shifting_decl17_encode);
	ACT_RX_ARGS(page, radiant_act_shifting_decl18_decode, radiant_act_shifting_decl18_encode,
		    (&v[0], &v[1], &v[2], &value), (v[0], v[1], v[2], value));
	ACT_RX_ARGS(page, radiant_act_shifting_decl19_decode, radiant_act_shifting_decl19_encode,
		    (&v[0], &value), (v[0], value));
	ACT_RX_DATA(data, len, 3, radiant_act_shifting_data, radiant_act_shifting_data_decode,
		    radiant_act_shifting_data_encode);
}

ZTEST(act_shifting, test_arbitrary_pages_to_the_decoders)
{
	act_rx_decode(decode_all);
}

/* Arbitrary frames and arbitrary commands (act_rx_sweep.h). */
ZTEST(act_shifting, test_arbitrary_input)
{
	start();
	act_rx_sweep(&fx.core, &fx.now, 6000u, NULL);
}

ZTEST_SUITE(act_shifting, NULL, NULL, NULL, NULL, NULL);
