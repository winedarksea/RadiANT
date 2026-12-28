/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The suspension kind (radiant_act_suspension.c) on radiant_act_core, case
 * by case against docs/radiant-actuator.md section 25: SET_POSITION, STEP
 * by firmness rank with the limit, TOGGLE and the toggle setting
 * (parameter 16), STOP and supersession, the change model and its basis,
 * the lock, the modes, the automation and the rider override over it
 * (section 8), communication loss with the fallback setting, a restart
 * mid-change, the travel page, page 1, Suspension Data, declarations 16-18
 * and the configuration. The suspension scenarios of
 * tests/vectors/ecomp/traces/actuator.json are here step for step, on BLE
 * commands.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_suspension.h>
#include "../../act_rx_sweep.h"

#define ST(x) RADIANT_ACT_##x
#define R(x)  RADIANT_ACT_R_##x
#define OPEN    RADIANT_ACT_SUSP_OPEN
#define SUPPORT RADIANT_ACT_SUSP_SUPPORT
#define FIRM    RADIANT_ACT_SUSP_FIRM
#define LOCK    RADIANT_ACT_SUSP_LOCK

struct fx {
	struct radiant_act_core core;
	struct radiant_act_susp susp;
	struct radiant_act_susp_config sc;
	struct radiant_act_config cfg;
	uint32_t rng;
	uint8_t seq[8];
};

static struct fx fx;
static struct fx fx2;          /* the shock of the group scenario */
static int64_t now;

/* The manufacturer's STOP policy (radiant_act_stop_policy, owner ruling
 * 2026-12-19): -1 takes the kind's default, as the core's weak one does. */
static int stop_override = -1;

uint8_t radiant_act_stop_policy(struct radiant_act_core *c,
				const struct radiant_act_proc *p,
				uint8_t kind_default)
{
	(void)c;
	(void)p;
	return stop_override >= 0 ? (uint8_t)stop_override : kind_default;
}

static void no_override(void *fixture)
{
	(void)fixture;
	stop_override = -1;
}

static uint32_t rnd(void *user, uint8_t bits)
{
	struct fx *f = user;

	f->rng ^= f->rng << 13;
	f->rng ^= f->rng >> 17;
	f->rng ^= f->rng << 5;
	return bits >= 32 ? f->rng : (f->rng & ((1u << bits) - 1u));
}

static void build(struct fx *f, void (*kind)(struct radiant_act_susp_config *),
		  void (*tweak)(struct fx *f))
{
	struct radiant_act_io io = { .user = f, .random = rnd };

	memset(f, 0, sizeof(*f));
	f->rng = 0x2468ACE1u;
	kind(&f->sc);
	radiant_act_config_defaults(&f->cfg, RADIANT_ACT_KIND_SUSPENSION);
	radiant_act_susp_configure(&f->sc, &f->cfg);
	if (tweak != NULL) {
		tweak(f);
	}
	zassert_ok(radiant_act_susp_init(&f->susp, &f->sc));
	zassert_ok(radiant_act_core_init(&f->core, &f->cfg, &radiant_act_susp_ops,
					 &f->susp, &io, now));
}

static void start(void (*kind)(struct radiant_act_susp_config *),
		  void (*tweak)(struct fx *f))
{
	now = 1000;
	stop_override = -1;
	build(&fx, kind, tweak);
}

static void advance(int64_t ms, int64_t step)
{
	int64_t end = now + ms;

	while (now < end) {
		now += (end - now) < step ? (end - now) : step;
		radiant_act_advance(&fx.core, now);
		if (fx2.core.kind != NULL) {
			radiant_act_advance(&fx2.core, now);
		}
	}
}

/* A BLE controller paired in a window (remote: the rider's role), its
 * session started. */
static uint8_t pair_on(struct fx *f, uint8_t window, uint8_t id)
{
	static const uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	uint8_t addr[6] = { 0xC0, 0xFF, 0xEE, 0, 0, id };
	uint8_t cp;
	int slot;
	struct radiant_act_proc *p;

	zassert_ok(radiant_act_open_window(&f->core, now, window,
					   RADIANT_ACT_LOCAL));
	slot = radiant_act_ble_pair(&f->core, now, addr);
	zassert_true(slot >= 0, "pair %d", slot);
	p = radiant_act_ble_command(&f->core, now, (uint8_t)slot, request,
				    sizeof(request), &cp);
	zassert_not_null(p);
	zassert_equal(p->state, ST(COMPLETED));
	return (uint8_t)slot;
}

static uint8_t pair(uint8_t window, uint8_t id)
{
	return pair_on(&fx, window, id);
}

static struct radiant_act_proc *cmd_on(struct fx *f, uint8_t slot,
				       const uint8_t *body, size_t len)
{
	uint8_t cp;
	struct radiant_act_proc *p = radiant_act_ble_command(
		&f->core, now, slot, body, len, &cp);

	zassert_not_null(p, "no procedure (CP %u)", cp);
	return p;
}

static struct radiant_act_proc *cmd(uint8_t slot, const uint8_t *body,
				    size_t len)
{
	return cmd_on(&fx, slot, body, len);
}

static struct radiant_act_proc *set_on(struct fx *f, uint8_t slot,
				       uint8_t semantic)
{
	uint8_t b[3];
	size_t n = radiant_act_susp_set_position_body(semantic, 0xFF, b);

	return cmd_on(f, slot, b, n);
}

static struct radiant_act_proc *set_pos(uint8_t slot, uint8_t semantic)
{
	return set_on(&fx, slot, semantic);
}

static struct radiant_act_proc *step_seq(uint8_t slot, uint8_t seq, int8_t n)
{
	uint8_t b[4];
	size_t len = radiant_act_susp_step_body(seq, n, 0xFF, b);

	return cmd(slot, b, len);
}

static struct radiant_act_proc *step_cmd(uint8_t slot, int8_t n)
{
	return step_seq(slot, ++fx.seq[slot], n);
}

static struct radiant_act_proc *toggle_cmd(uint8_t slot)
{
	uint8_t b[3];
	size_t n = radiant_act_susp_toggle_body(++fx.seq[slot], 0xFF, b);

	return cmd(slot, b, n);
}

static struct radiant_act_proc *simple(uint8_t slot, uint8_t op)
{
	return cmd(slot, &op, 1);
}

static struct radiant_act_proc *set_param16(uint8_t slot, uint8_t value)
{
	const uint8_t b[] = { RADIANT_ACT_OP_SET_PARAMETER,
			      RADIANT_ACT_SUSP_P_TOGGLE, value };

	return cmd(slot, b, sizeof(b));
}

static struct radiant_act_proc *set_mode(uint8_t slot, uint8_t mode)
{
	const uint8_t b[] = { RADIANT_ACT_OP_SET_MODE, mode };

	return cmd(slot, b, sizeof(b));
}

static void expect_at(int line, const struct radiant_act_proc *p,
		      uint8_t state, uint8_t reason)
{
	zassert_equal(p->state, state, "line %d: state %u, want %u", line,
		      p->state, state);
	zassert_equal(p->reason, reason, "line %d: reason %u, want %u", line,
		      p->reason, reason);
}

#define expect(p, state, reason) expect_at(__LINE__, (p), (state), (reason))

static void page1(struct radiant_act_susp_page1 *p, uint8_t raw[8])
{
	uint8_t out[8];

	radiant_act_page1(&fx.core, out);
	zassert_ok(radiant_act_susp_page1_decode(out, p));
	if (raw != NULL) {
		memcpy(raw, out, 8);
	}
}

static bool event_logged(uint8_t code)
{
	for (uint8_t i = 0; i < fx.core.ring_n; i++) {
		const uint8_t *e = fx.core.ring[(fx.core.ring_head + i) %
						RADIANT_ACT_EVENT_RING];

		if (e[3] == code) {
			return true;
		}
	}
	return false;
}

/* ── The traces (actuator.json) ─────────────────────────────────────────── */

/* "suspension: STEP by firmness rank; a repeated STEP steps once; at the
 * end, blocked: at limit", on the reference fork. */
ZTEST(act_susp_kind, test_trace_step_by_rank)
{
	static const uint8_t p1_open[8] = { 0x01, 0x0A, 0x00, 0xFF, 0x02, 0x03,
					    0xFF, 0xFF };
	struct radiant_act_proc *firmer, *again, *two, *open;
	struct radiant_act_susp_page1 p;
	uint8_t raw[8];
	uint8_t rider;

	start(radiant_act_susp_config_fork, NULL);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	firmer = step_seq(rider, 1, 1);
	expect(firmer, ST(EXECUTING), R(NONE));
	zassert_true(fx.susp.has_target);
	zassert_equal(fx.susp.target, SUPPORT);
	/* the same request sequence again: answered, not run again */
	again = step_seq(rider, 1, 1);
	expect(again, ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, SUPPORT);
	advance(200, 5);
	expect(firmer, ST(COMPLETED), ST(BASIS_ASSUMED));
	zassert_equal(fx.susp.setting, SUPPORT);
	again = step_seq(rider, 1, 1);
	expect(again, ST(COMPLETED), ST(BASIS_ASSUMED));
	zassert_equal(fx.susp.setting, SUPPORT);
	two = step_seq(rider, 2, 2);
	expect(two, ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, LOCK);
	advance(200, 5);
	/* OWNER-PENDING: STEP at limit is blocked: at limit (the model) */
	expect(step_seq(rider, 3, 1), ST(BLOCKED), R(AT_LIMIT));
	zassert_equal(fx.susp.setting, LOCK);
	open = set_pos(rider, OPEN);
	expect(open, ST(EXECUTING), R(NONE));
	advance(200, 5);
	expect(open, ST(COMPLETED), ST(BASIS_ASSUMED));
	page1(&p, raw);
	/* the trace's SEQ is the model's count since boot: bytes 2-7 */
	zassert_mem_equal(&raw[2], &p1_open[2], 6);
	zassert_false(p.request_present);
}

/* "fork and shock as a group: firm on both; then with the shock switched
 * off": a group is one command per member (2.11); a member that is off
 * hears nothing and stays where it was. */
ZTEST(act_susp_kind, test_trace_fork_and_shock_group)
{
	struct radiant_act_proc *f, *s;
	uint8_t on_fork, on_shock;

	start(radiant_act_susp_config_fork, NULL);
	build(&fx2, radiant_act_susp_config_shock, NULL);
	on_fork = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	on_shock = pair_on(&fx2, RADIANT_ACT_WINDOW_REMOTE, 2);
	f = set_on(&fx, on_fork, FIRM);
	s = set_on(&fx2, on_shock, FIRM);
	expect(f, ST(EXECUTING), R(NONE));
	expect(s, ST(EXECUTING), R(NONE));
	advance(200, 5);
	expect(f, ST(COMPLETED), ST(BASIS_ASSUMED));
	expect(s, ST(COMPLETED), ST(BASIS_ASSUMED));
	zassert_equal(fx.susp.setting, FIRM);
	zassert_equal(fx2.susp.setting, FIRM);
	/* the shock switched off: only the fork hears "descend" */
	f = set_on(&fx, on_fork, OPEN);
	advance(200, 5);
	expect(f, ST(COMPLETED), ST(BASIS_ASSUMED));
	zassert_equal(fx.susp.setting, OPEN);
	zassert_equal(fx2.susp.setting, FIRM);
	memset(&fx2, 0, sizeof(fx2));
}

/* ── 25.3 SET_POSITION ──────────────────────────────────────────────────── */

ZTEST(act_susp_kind, test_set_position)
{
	struct radiant_act_proc *a, *b;
	struct radiant_act_susp_page1 p;
	uint8_t rider;

	start(radiant_act_susp_config_shock, NULL);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	expect(set_pos(rider, LOCK), ST(REJECTED), R(OUT_OF_RANGE));
	expect(set_pos(rider, RADIANT_ACT_SUSP_CUSTOM(1)), ST(REJECTED),
	       R(OUT_OF_RANGE));
	expect(set_pos(rider, OPEN), ST(COMPLETED), ST(BASIS_ALREADY));
	a = set_pos(rider, FIRM);
	expect(a, ST(EXECUTING), R(NONE));
	zassert_equal(a->remaining, 1, "150 ms: 1 s rounded up");
	page1(&p, NULL);
	zassert_equal(p.setting, OPEN);
	zassert_equal(p.requested, FIRM);
	zassert_true(p.changing && p.request_present);
	zassert_equal(p.basis, ST(BASIS_ASSUMED));
	advance(100, 5);
	/* a new change supersedes the one on its way */
	b = set_pos(rider, SUPPORT);
	expect(a, ST(SUPERSEDED), R(NONE));
	expect(b, ST(EXECUTING), R(NONE));
	advance(100, 5);
	expect(b, ST(EXECUTING), R(NONE));  /* the change restarted */
	advance(60, 5);
	expect(b, ST(COMPLETED), ST(BASIS_ASSUMED));
	page1(&p, NULL);
	zassert_equal(p.setting, SUPPORT);
	zassert_equal(p.requested, 0xFF);
	zassert_false(p.changing);
	zassert_equal(p.last_state, ST(COMPLETED));
	zassert_equal(p.last_slot, rider);
	/* back where it was while on the way: already there, target dropped */
	(void)set_pos(rider, FIRM);
	expect(set_pos(rider, SUPPORT), ST(COMPLETED), ST(BASIS_ALREADY));
	zassert_false(fx.susp.has_target);
}

/* ── 25.3 STEP ──────────────────────────────────────────────────────────── */

static void out_of_order(struct fx *f)
{
	/* listed out of rank order, custom 1 between support and firm */
	static const struct radiant_act_susp_setting s[] = {
		{ RADIANT_ACT_SUSP_FIRM, 3 }, { RADIANT_ACT_SUSP_OPEN, 0 },
		{ RADIANT_ACT_SUSP_CUSTOM(1), 2 }, { RADIANT_ACT_SUSP_SUPPORT, 1 },
	};

	f->sc.nsettings = 4;
	memcpy(f->sc.settings, s, sizeof(s));
}

ZTEST(act_susp_kind, test_step_by_rank_saturates)
{
	uint8_t rider;

	start(radiant_act_susp_config_fork, out_of_order);
	zassert_equal(fx.susp.setting, FIRM, "the list's first");
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	expect(step_cmd(rider, 1), ST(BLOCKED), R(AT_LIMIT));
	expect(step_cmd(rider, -1), ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, RADIANT_ACT_SUSP_CUSTOM(1));
	/* the base is the target on its way */
	expect(step_cmd(rider, -1), ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, SUPPORT);
	/* saturating, not refused */
	expect(step_cmd(rider, -5), ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, OPEN);
	advance(200, 5);
	zassert_equal(fx.susp.setting, OPEN);
	expect(step_cmd(rider, -1), ST(BLOCKED), R(AT_LIMIT));
	expect(step_cmd(rider, 0), ST(REJECTED), R(OUT_OF_RANGE));
	expect(step_cmd(rider, 127), ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, FIRM);
}

/* ── 25.3 TOGGLE, 25.4 parameter 16 ─────────────────────────────────────── */

ZTEST(act_susp_kind, test_toggle_and_toggle_setting)
{
	struct radiant_act_param_def const *pd;
	int64_t v = -1;
	uint8_t rider, app;

	start(radiant_act_susp_config_fork, NULL);
	pd = radiant_act_param_def(&fx.core, RADIANT_ACT_SUSP_P_TOGGLE);
	zassert_not_null(pd);
	zassert_equal(pd->def, FIRM);
	zassert_true(radiant_act_param(&fx.core, RADIANT_ACT_SUSP_P_TOGGLE, &v));
	zassert_equal(v, FIRM);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	/* parameters are the configuration app's, not the rider's */
	expect(set_param16(rider, LOCK), ST(REJECTED), R(NOT_PERMITTED));
	expect(toggle_cmd(rider), ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, FIRM, "open -> the toggle setting");
	/* toggling again while on the way: the base is the target */
	expect(toggle_cmd(rider), ST(COMPLETED), ST(BASIS_ALREADY));
	zassert_false(fx.susp.has_target, "back to open, already there");
	expect(set_param16(app, LOCK), ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(radiant_act_susp_toggle_setting(&fx.core), LOCK);
	expect(toggle_cmd(rider), ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, LOCK);
	advance(200, 5);
	expect(toggle_cmd(rider), ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, OPEN, "anything else -> open");
	/* a value that is no setting, or open: the firmest below lock */
	expect(set_param16(app, RADIANT_ACT_SUSP_CUSTOM(4)), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	zassert_equal(radiant_act_susp_toggle_setting(&fx.core), FIRM);
	expect(set_param16(app, OPEN), ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(radiant_act_susp_toggle_setting(&fx.core), FIRM);
	expect(set_param16(app, 0xFD), ST(REJECTED), R(OUT_OF_RANGE));
}

static void open_and_lock(struct fx *f)
{
	f->sc.nsettings = 2;
	f->sc.settings[0] = (struct radiant_act_susp_setting){ OPEN, 0 };
	f->sc.settings[1] = (struct radiant_act_susp_setting){ LOCK, 1 };
}

static void no_open(struct fx *f)
{
	f->sc.nsettings = 2;
	f->sc.settings[0] = (struct radiant_act_susp_setting){ SUPPORT, 0 };
	f->sc.settings[1] = (struct radiant_act_susp_setting){ FIRM, 1 };
	f->sc.fallback_setting = SUPPORT;  /* the fallback is one listed */
}

ZTEST(act_susp_kind, test_toggle_without_firm)
{
	uint8_t rider;

	/* only open and lock: lock is the firmest, there is nothing below */
	start(radiant_act_susp_config_fork, open_and_lock);
	zassert_equal(radiant_act_susp_toggle_setting(&fx.core), LOCK);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	expect(toggle_cmd(rider), ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, LOCK);
	/* an element with no open has nothing to toggle between */
	start(radiant_act_susp_config_fork, no_open);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	expect(toggle_cmd(rider), ST(REJECTED), R(NOT_SUPPORTED));
}

/* ── STOP, CANCEL ───────────────────────────────────────────────────────── */

ZTEST(act_susp_kind, test_stop_and_cancel)
{
	struct radiant_act_proc *a;
	struct radiant_act_susp_page1 p;
	uint8_t rider;

	start(radiant_act_susp_config_fork, NULL);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	a = set_pos(rider, LOCK);
	expect(simple(rider, RADIANT_ACT_OP_STOP), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	expect(a, ST(CANCELLED), R(NONE));
	advance(300, 5);
	page1(&p, NULL);
	zassert_equal(p.setting, OPEN, "the change never happened");
	zassert_false(p.changing || p.request_present);
	a = set_pos(rider, FIRM);
	expect(simple(rider, RADIANT_ACT_OP_CANCEL), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	expect(a, ST(CANCELLED), R(NONE));
	zassert_false(fx.susp.has_target);
	/* nothing moving: completed all the same */
	expect(simple(rider, RADIANT_ACT_OP_STOP), ST(COMPLETED),
	       ST(BASIS_MEASURED));
}

/* The manufacturer's FINISH_RETURN (owner ruling 2026-12-19, actuator 9):
 * the change completes, then the damper goes back to the setting it began
 * from; a STOP of that return lets it finish. */
ZTEST(act_susp_kind, test_stop_policy_finish_then_return)
{
	struct radiant_act_proc *a;
	struct radiant_act_proc *own;
	uint8_t rider;

	start(radiant_act_susp_config_fork, NULL);
	stop_override = RADIANT_ACT_STOP_FINISH_RETURN;
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	a = set_pos(rider, LOCK);
	advance(50, 5);
	expect(simple(rider, RADIANT_ACT_OP_STOP), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	expect(a, ST(CANCELLED), R(NONE));
	own = radiant_act_motion(&fx.core);
	zassert_not_null(own, "the damper's own change");
	zassert_equal(own->slot, RADIANT_ACT_COMPONENT);
	zassert_equal(fx.susp.target, LOCK);
	advance(120, 5);
	zassert_equal(fx.susp.setting, LOCK, "the change completed");
	zassert_true(fx.susp.has_target);
	zassert_equal(fx.susp.target, OPEN, "and goes back");
	stop_override = -1;
	expect(simple(rider, RADIANT_ACT_OP_STOP), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	zassert_true(fx.susp.has_target, "a STOP's own change finishes");
	advance(200, 5);
	zassert_equal(fx.susp.setting, OPEN);
	zassert_false(fx.susp.has_target);
	zassert_is_null(radiant_act_motion(&fx.core));
}

/* ── The lock (12.12), modes, battery, faults ───────────────────────────── */

ZTEST(act_susp_kind, test_lock_mode_battery_guards)
{
	struct radiant_act_susp_page1 p;
	uint8_t rider, app;

	start(radiant_act_susp_config_fork, NULL);
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_LOCK));
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	expect(simple(rider, RADIANT_ACT_OP_LOCK), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	page1(&p, NULL);
	zassert_true(p.locked);
	expect(set_pos(rider, FIRM), ST(BLOCKED), R(LOCKED));
	expect(step_cmd(rider, 1), ST(BLOCKED), R(LOCKED));
	expect(toggle_cmd(rider), ST(BLOCKED), R(LOCKED));
	/* unlocking is configuration (not the rider's), stationary only */
	expect(simple(rider, RADIANT_ACT_OP_UNLOCK), ST(REJECTED),
	       R(NOT_PERMITTED));
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	radiant_act_set_sensor(&fx.core, now, 1);
	expect(simple(app, RADIANT_ACT_OP_UNLOCK), ST(BLOCKED),
	       R(NOT_STATIONARY));
	radiant_act_set_sensor(&fx.core, now, 0);
	expect(simple(app, RADIANT_ACT_OP_UNLOCK), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	expect(set_mode(rider, ST(MODE_TRANSPORT)), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	expect(set_pos(rider, FIRM), ST(BLOCKED), R(MODE));
	expect(set_mode(rider, ST(MODE_SETUP)), ST(REJECTED), R(NOT_SUPPORTED));
	expect(set_mode(rider, ST(MODE_MANUAL)), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	/* owner ruling 44: at critical (under low / 2 = 5 %), not at low */
	radiant_act_set_battery(&fx.core, 4);
	expect(set_pos(rider, FIRM), ST(BLOCKED), R(BATTERY));
	radiant_act_set_battery(&fx.core, 80);
	{
		const struct radiant_act_fault f = { .severity = 1, .part = 1,
						     .failure = 1,
						     .maker_code = 0xFF };

		radiant_act_raise_fault(&fx.core, &f, true);
	}
	expect(set_pos(rider, FIRM), ST(BLOCKED), R(FAULT));
	radiant_act_clear_faults(&fx.core);
	expect(set_pos(rider, FIRM), ST(EXECUTING), R(NONE));
}

/* Owner ruling 44: a low battery is a warning: the rider's change is taken
 * and one in flight goes on. A critical battery refuses a change and ends
 * one in flight, but a change to the fallback setting (OPEN, the safe
 * state) passes. */
ZTEST(act_susp_kind, test_r44_low_warns_critical_refuses)
{
	struct radiant_act_proc *m;
	uint8_t rider;

	start(radiant_act_susp_config_fork, NULL);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	radiant_act_set_battery(&fx.core, 9);
	m = set_pos(rider, FIRM);
	expect(m, ST(EXECUTING), R(NONE));
	advance(200, 5);
	zassert_equal(fx.susp.setting, FIRM);
	radiant_act_set_battery(&fx.core, 3);
	expect(set_pos(rider, SUPPORT), ST(BLOCKED), R(BATTERY));
	expect(set_pos(rider, OPEN), ST(EXECUTING), R(NONE));
	/* a change in flight goes on through the low edge, and ends at the
	 * critical one */
	start(radiant_act_susp_config_fork, NULL);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	m = set_pos(rider, FIRM);
	expect(m, ST(EXECUTING), R(NONE));
	radiant_act_set_battery(&fx.core, 7);
	expect(m, ST(EXECUTING), R(NONE));
	radiant_act_set_battery(&fx.core, 3);
	expect(m, ST(FAILED), R(BATTERY));
}

/* ── Automatic mode and the rider override (section 8) ──────────────────── */

/* Phase 4 review S2 (9): a setting change is powered, so the automation
 * makes none below the battery threshold. */
ZTEST(act_susp_kind, test_automation_waits_on_low_battery)
{
	uint8_t head;

	start(radiant_act_susp_config_fork, NULL);
	head = pair(RADIANT_ACT_WINDOW_APP, 1);
	radiant_act_slot_of(&fx.core, head)->role = RADIANT_ACT_ROLE_HEAD_UNIT;
	expect(set_mode(head, ST(MODE_AUTOMATIC)), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	radiant_act_set_battery(&fx.core, 5);   /* low: the automation waits */
	zassert_false(radiant_act_susp_automatic(&fx.core, now, FIRM, 19));
	radiant_act_set_battery(&fx.core, 90);
	zassert_true(radiant_act_susp_automatic(&fx.core, now, FIRM, 19));
}

ZTEST(act_susp_kind, test_automation_and_rider_override)
{
	struct radiant_act_susp_page1 p;
	uint8_t raw[8];
	uint8_t data[RADIANT_ACT_SUSP_DATA_MAX];
	struct radiant_act_susp_data d;
	uint8_t head, rider;

	start(radiant_act_susp_config_fork, NULL);
	zassert_false(radiant_act_susp_automatic(&fx.core, now, FIRM, 19),
		      "manual: no automatic change");
	head = pair(RADIANT_ACT_WINDOW_APP, 1);
	radiant_act_slot_of(&fx.core, head)->role = RADIANT_ACT_ROLE_HEAD_UNIT;
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 2);
	expect(set_mode(head, ST(MODE_AUTOMATIC)), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	fx.core.ring_n = 0;
	zassert_true(radiant_act_susp_automatic(&fx.core, now, FIRM, 19));
	zassert_true(event_logged(RADIANT_ACT_EV_AUTOMATIC_CHANGE));
	zassert_false(radiant_act_susp_automatic(&fx.core, now, FIRM, 19),
		      "already there");
	zassert_false(radiant_act_susp_automatic(&fx.core, now,
						 RADIANT_ACT_SUSP_CUSTOM(2), 19),
		      "not a setting of the element");
	page1(&p, raw);
	zassert_equal(p.setting, FIRM);
	zassert_equal(p.decision_reason, 19);
	zassert_equal(p.mode, ST(MODE_AUTOMATIC));
	zassert_false(p.changing, "the automation's change is immediate");
	zassert_equal(radiant_act_susp_data(&fx.core, data, sizeof(data)),
		      RADIANT_ACT_SUSP_DATA_LEN);
	zassert_ok(radiant_act_susp_data_decode(data, sizeof(data), &d));
	zassert_equal(d.flags, 0);
	zassert_equal(d.decision_reason, 19);
	zassert_equal(d.setting, FIRM);
	zassert_equal(d.status, raw[4]);
	zassert_equal(d.last_procedure, raw[5]);
	/* a head unit's command does not override the automation's target */
	expect(set_pos(head, SUPPORT), ST(EXECUTING), R(NONE));
	zassert_false(radiant_act_susp_automatic(&fx.core, now, OPEN, 4),
		      "a change in flight is not overtaken");
	advance(200, 5);
	zassert_equal(fx.susp.setting, SUPPORT);
	page1(&p, NULL);
	zassert_false(p.override);
	zassert_true(radiant_act_susp_automatic(&fx.core, now, OPEN, 4));
	/* the rider's remote overrides it (rank rider) */
	expect(set_pos(rider, LOCK), ST(EXECUTING), R(NONE));
	page1(&p, NULL);
	zassert_true(p.override);
	zassert_false(radiant_act_susp_automatic(&fx.core, now, FIRM, 4),
		      "refused during the override");
	expect(set_pos(head, SUPPORT), ST(BLOCKED), R(OVERRIDDEN));
	advance(200, 5);
	zassert_equal(fx.susp.setting, LOCK);
	/* locked: no automatic change */
	expect(set_mode(rider, ST(MODE_AUTOMATIC)), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	page1(&p, NULL);
	zassert_false(p.override, "Set Mode by the rider ends it");
	radiant_act_lock_now(&fx.core, RADIANT_ACT_LOCAL);
	zassert_false(radiant_act_susp_automatic(&fx.core, now, OPEN, 4));
}

/* ── Communication loss (section 9): the fallback setting ───────────────── */

static void safe_after_5(struct fx *f)
{
	f->cfg.comm_loss = ST(COMM_SAFE_AFTER_T);
	f->cfg.comm_loss_t_s = 5;
	f->sc.fallback_setting = SUPPORT;
}

static void hold_fallback(struct fx *f)
{
	safe_after_5(f);
	f->sc.fallback_hold = true;
}

ZTEST(act_susp_kind, test_fallback_setting)
{
	struct radiant_act_susp_page1 p;
	uint8_t out[8];
	uint8_t rider;

	start(radiant_act_susp_config_fork, safe_after_5);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	expect(set_pos(rider, LOCK), ST(EXECUTING), R(NONE));
	advance(4000, 50);
	zassert_equal(fx.susp.setting, LOCK);
	zassert_false(fx.core.at_fallback);
	fx.core.ring_n = 0;
	while (!fx.core.at_fallback && now < 7000) {
		advance(5, 5);
	}
	zassert_true(fx.core.at_fallback);
	zassert_true(event_logged(RADIANT_ACT_EV_FALLBACK));
	page1(&p, NULL);
	zassert_true(p.at_fallback);
	zassert_equal(p.requested, SUPPORT);
	advance(200, 5);
	zassert_equal(fx.susp.setting, SUPPORT);
	zassert_is_null(radiant_act_motion(&fx.core));
	zassert_true(radiant_act_declaration(&fx.core, 3, out));
	zassert_equal(out[1], RADIANT_ACT_SUSP_DECL_ELEMENT);
	zassert_equal(out[5], SUPPORT);
	zassert_equal(out[4] & 4u, 0u);

	/* a declared *hold* fallback keeps the setting */
	start(radiant_act_susp_config_fork, hold_fallback);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	expect(set_pos(rider, LOCK), ST(EXECUTING), R(NONE));
	advance(7000, 50);
	zassert_true(fx.core.at_fallback);
	zassert_equal(fx.susp.setting, LOCK);
	zassert_false(fx.susp.has_target);
	zassert_true(radiant_act_declaration(&fx.core, 3, out));
	zassert_equal(out[4] & 4u, 4u);
}

/* Owner ruling 83: the automation's change ends *at fallback*, and the timer
 * waits for a controller. A *hold* fallback is left by any change. */
ZTEST(act_susp_kind, test_r83_own_automation_ends_at_fallback)
{
	struct radiant_act_susp_page1 p;

	start(radiant_act_susp_config_fork, safe_after_5);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	fx.core.mode = ST(MODE_AUTOMATIC);
	zassert_true(radiant_act_susp_automatic(&fx.core, now, LOCK, 19));
	advance(6000, 5);
	page1(&p, NULL);
	zassert_true(p.at_fallback);
	zassert_equal(p.setting, SUPPORT);
	fx.core.ring_n = 0;
	zassert_true(radiant_act_susp_automatic(&fx.core, now, FIRM, 19));
	page1(&p, NULL);
	zassert_false(p.at_fallback, "changed, still at fallback");
	advance(20000, 5);
	page1(&p, NULL);
	zassert_equal(p.setting, FIRM, "fell back again");
	zassert_false(p.at_fallback);
	zassert_false(event_logged(RADIANT_ACT_EV_FALLBACK));
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	advance(6000, 5);
	page1(&p, NULL);
	zassert_true(p.at_fallback, "the timer never ran again");
	zassert_equal(p.setting, SUPPORT);

	start(radiant_act_susp_config_fork, hold_fallback);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	fx.core.mode = ST(MODE_AUTOMATIC);
	zassert_true(radiant_act_susp_automatic(&fx.core, now, LOCK, 19));
	advance(6000, 5);
	page1(&p, NULL);
	zassert_true(p.at_fallback);
	zassert_true(radiant_act_susp_automatic(&fx.core, now, SUPPORT, 19));
	page1(&p, NULL);
	zassert_false(p.at_fallback);
}

/* Owner ruling 115: every pairing removed at the shock, it keeps its setting, after
 * a power cycle too, until a rider's remote is paired and heard again. */
ZTEST(act_susp_kind, test_r115_stays_after_a_reset)
{
	uint8_t before;

	start(radiant_act_susp_config_shock, safe_after_5);
	expect(set_pos(pair(RADIANT_ACT_WINDOW_REMOTE, 1), FIRM), ST(EXECUTING), R(NONE));
	advance(1000, 5);
	zassert_equal(fx.susp.setting, FIRM);
	zassert_ok(radiant_act_forget_all(&fx.core, now, false));
	advance(60000, 50);
	zassert_equal(fx.susp.setting, FIRM, "it changed with nobody paired");
	zassert_false(fx.core.at_fallback);
	radiant_act_power_loss(&fx.core, now, 0);
	before = fx.susp.setting;
	advance(60000, 50);
	zassert_equal(fx.susp.setting, before, "it changed after a power cycle");
	zassert_false(fx.core.at_fallback);
	expect(set_pos(pair(RADIANT_ACT_WINDOW_REMOTE, 1), OPEN), ST(EXECUTING), R(NONE));
	advance(4500, 5);
	zassert_equal(fx.susp.setting, OPEN, "before T");
	advance(1500, 5);
	zassert_true(fx.core.at_fallback, "heard, then lost: the rule runs again");
	zassert_equal(fx.susp.setting, SUPPORT);
}

/* Owner ruling 121: with no remote yet, or the last one removed by an app, the shock
 * keeps its setting, after a power cycle too. */
static void r121_stays(bool removed)
{
	uint8_t rm[2] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, 0 };

	start(radiant_act_susp_config_shock, safe_after_5);
	fx.susp.setting = FIRM;
	if (removed) {
		rm[1] = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
		zassert_equal(cmd(pair(RADIANT_ACT_WINDOW_APP, 2), rm, sizeof(rm))->state,
			      ST(COMPLETED));
	}
	for (int i = 0; i < 2; i++) {
		advance(60000, 50);
		zassert_equal(fx.susp.setting, FIRM, "%d", i);
		zassert_false(fx.core.at_fallback);
		radiant_act_power_loss(&fx.core, now, 0);
		fx.susp.setting = FIRM;
	}
}

ZTEST(act_susp_kind, test_r121_never_paired_stays)
{
	r121_stays(false);
}

ZTEST(act_susp_kind, test_r121_last_remote_removed_stays)
{
	r121_stays(true);
}

/* One that is paired and silent since before a power loss still brings it to the
 * fallback setting. */
ZTEST(act_susp_kind, test_r121_silent_remote_after_a_power_loss)
{
	start(radiant_act_susp_config_shock, safe_after_5);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	radiant_act_power_loss(&fx.core, now, 1);
	fx.susp.setting = FIRM;
	advance(4500, 5);
	zassert_equal(fx.susp.setting, FIRM, "before T");
	advance(1500, 5);
	zassert_true(fx.core.at_fallback);
	zassert_equal(fx.susp.setting, SUPPORT);
}

/* ── A restart mid-change (section 9) ───────────────────────────────────── */

ZTEST(act_susp_kind, test_power_loss_drops_the_change)
{
	struct radiant_act_susp_page1 p;
	uint8_t rider;

	start(radiant_act_susp_config_fork, NULL);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	expect(set_pos(rider, LOCK), ST(EXECUTING), R(NONE));
	radiant_act_power_loss(&fx.core, now, 0);
	page1(&p, NULL);
	zassert_false(p.changing || p.request_present);
	zassert_equal(p.requested, 0xFF);
	advance(500, 5);
	zassert_equal(fx.susp.setting, OPEN);
}

/* ── Travel (O, bit 16): page 2 and the Data travel group ───────────────── */

static void with_travel(struct fx *f)
{
	f->sc.travel = true;
	f->sc.total_travel = 1500;
	f->cfg.features |= RADIANT_ACT_SUSP_FB_TRAVEL;
}

ZTEST(act_susp_kind, test_travel_page_and_data)
{
	static const uint8_t req2[8] = { 70, 0xFF, 0xFF, 0xFF, 0xFF, 1, 2, 1 };
	struct radiant_act_susp_page2 p2;
	struct radiant_act_susp_data d;
	uint8_t data[RADIANT_ACT_SUSP_DATA_MAX];
	uint8_t out[8];
	int twos = 0;
	uint8_t seq;

	start(radiant_act_susp_config_fork, with_travel);
	zassert_true(fx.core.cfg.features & RADIANT_ACT_SUSP_FB_TRAVEL);
	zassert_true(radiant_act_susp_ops.kind_page(&fx.core, 2, out));
	zassert_ok(radiant_act_susp_page2_decode(out, &p2));
	zassert_equal(p2.t.pct, 0xFF, "no reading yet");
	zassert_equal(p2.t.travel, RADIANT_ACT_SUSP_TRAVEL_UNKNOWN);
	zassert_equal(p2.t.total, 1500);
	seq = fx.core.seq;
	radiant_act_susp_travel(&fx.core, 420);
	zassert_equal(fx.core.seq, seq, "a measurement does not move SEQ");
	zassert_true(radiant_act_susp_ops.kind_page(&fx.core, 2, out));
	zassert_ok(radiant_act_susp_page2_decode(out, &p2));
	zassert_equal(p2.t.pct, 28);
	zassert_equal(p2.t.travel, 420);
	radiant_act_susp_travel(&fx.core, 1600);
	zassert_true(radiant_act_susp_ops.kind_page(&fx.core, 2, out));
	zassert_ok(radiant_act_susp_page2_decode(out, &p2));
	zassert_equal(p2.t.pct, 100, "at most 100 %%");
	zassert_equal(radiant_act_susp_data(&fx.core, data, sizeof(data)),
		      RADIANT_ACT_SUSP_DATA_MAX);
	zassert_ok(radiant_act_susp_data_decode(data, sizeof(data), &d));
	zassert_equal(d.flags, RADIANT_ACT_SUSP_DATA_F_TRAVEL);
	zassert_equal(d.t.travel, 1600);
	zassert_equal(d.t.total, 1500);
	zassert_equal(radiant_act_susp_data(&fx.core, data, 12), -EINVAL);
	/* page 2 one message in 8 */
	for (int i = 0; i < 64; i++) {
		struct radiant_act_tx tx;

		radiant_act_radiant_message(&fx.core, now, &tx);
		twos += tx.page == 2u;
		advance(8, 8);
	}
	zassert_true(twos >= 6 && twos <= 8, "page 2 %d times in 64", twos);
	/* and on request */
	radiant_act_radiant_receive(&fx.core, now, req2, 8);
	{
		struct radiant_act_tx tx;

		radiant_act_radiant_message(&fx.core, now, &tx);
		zassert_equal(tx.page, 2);
	}
}

ZTEST(act_susp_kind, test_no_travel_page_without_the_sensor)
{
	uint8_t out[8];

	start(radiant_act_susp_config_fork, NULL);
	zassert_false(fx.core.cfg.features & RADIANT_ACT_SUSP_FB_TRAVEL);
	zassert_false(radiant_act_susp_ops.kind_page(&fx.core, 2, out));
	for (int i = 0; i < 64; i++) {
		struct radiant_act_tx tx;

		radiant_act_radiant_message(&fx.core, now, &tx);
		zassert_not_equal(tx.page, 2);
		advance(8, 8);
	}
}

/* ── Page 1 "request present" ───────────────────────────────────────────── */

/* OWNER-PENDING: request present. The model and the traces set it while a
 * change is on its way and clear it at completion; the vector "page 1: fork
 * in support, completed" (010101014203FFFF) keeps it set. */
ZTEST(act_susp_kind, test_request_present_follows_the_traces)
{
	struct radiant_act_susp_page1 p;
	uint8_t rider;

	start(radiant_act_susp_config_fork, NULL);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)set_pos(rider, SUPPORT);
	page1(&p, NULL);
	zassert_true(p.request_present);
	zassert_equal(p.requested, SUPPORT);
	advance(200, 5);
	page1(&p, NULL);
	zassert_false(p.request_present);
	zassert_equal(p.requested, 0xFF);
}

/* ── Declarations, configuration, the command set ───────────────────────── */

ZTEST(act_susp_kind, test_declarations)
{
	static const uint8_t fork16[8] = { 0x39, 0x10, 0x01, 0x04, 0x00, 0x00,
					   0xFF, 0xFF };
	static const uint8_t wake17[8] = { 0x39, 0x11, 0x13, 0xB4, 0x0A, 0xFF,
					   0x32, 0xFF };
	static const uint8_t shock16[8] = { 0x39, 0x10, 0x02, 0x03, 0x00, 0x00,
					    0xFF, 0xFF };
	uint8_t out[8];
	uint8_t n = 0, n18 = 0;

	start(radiant_act_susp_config_fork, NULL);
	for (uint8_t i = 0; radiant_act_declaration(&fx.core, i, out); i++) {
		n++;
		if (out[1] == 16) {
			zassert_mem_equal(out, fork16, 8);
		} else if (out[1] == 17) {
			zassert_mem_equal(out, wake17, 8);
		} else if (out[1] == 18) {
			zassert_equal(out[2], n18, "entry index");
			zassert_equal(out[3], 4, "entry count");
			zassert_equal(out[4], n18, "semantic");
			zassert_equal(out[5], n18, "rank");
			zassert_equal(out[6], 0xFF);
			zassert_equal(out[7], 0xFF);
			n18++;
		}
	}
	zassert_equal(n18, 4);
	zassert_equal(n, 3 + 2 + 4, "decl 1, 4, 2, then 16, 17, 4 x 18");
	start(radiant_act_susp_config_shock, NULL);
	zassert_true(radiant_act_declaration(&fx.core, 3, out));
	zassert_mem_equal(out, shock16, 8);
}

ZTEST(act_susp_kind, test_configuration)
{
	struct radiant_act_susp_config sc;
	struct radiant_act_susp s;
	uint8_t act, val;

	start(radiant_act_susp_config_fork, NULL);
	zassert_equal(fx.core.device_type, RADIANT_ACT_SUSP_DEVICE_TYPE);
	zassert_equal(radiant_act_observer_period(&fx.core), 8190);
	zassert_equal(fx.core.cfg.latency_radiant, ST(LATENCY_B));
	zassert_equal(fx.core.cfg.latency_ble, ST(LATENCY_C));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_SET_POSITION));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_STEP));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_TOGGLE));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_STOP));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_UNLOCK));
	zassert_false(radiant_act_takes(&fx.core, RADIANT_ACT_OP_MOVE_TO));
	zassert_false(radiant_act_takes(&fx.core, RADIANT_ACT_OP_HOLD));
	zassert_false(radiant_act_takes(&fx.core, 0x10), "no kind opcodes");
	zassert_equal(fx.core.cfg.features & 0xFFFF0000u, 0u);
	zassert_true(fx.core.cfg.features & RADIANT_ACT_FB_AUTOMATIC);
	/* the default map: primary toggles, increase and decrease step */
	zassert_true(radiant_act_susp_ops.default_action(
		&fx.core, 0, 0, RADIANT_ACT_FN_PRIMARY, &act, &val));
	zassert_equal(act, RADIANT_ACT_A_TOGGLE);
	zassert_true(radiant_act_susp_ops.default_action(
		&fx.core, 0, 0, RADIANT_ACT_FN_DECREASE, &act, &val));
	zassert_equal(act, RADIANT_ACT_A_STEP);
	zassert_equal(val, 0xFF);
	zassert_equal(radiant_act_susp_ops.nteach, 3);
	/* the lists the spec refuses */
	radiant_act_susp_config_fork(&sc);
	sc.nsettings = 0;
	zassert_equal(radiant_act_susp_init(&s, &sc), -EINVAL);
	sc.nsettings = 17;
	zassert_equal(radiant_act_susp_init(&s, &sc), -EINVAL);
	sc.nsettings = 4;
	sc.settings[3].semantic = OPEN;
	zassert_equal(radiant_act_susp_init(&s, &sc), -EINVAL, "open twice");
	sc.settings[3].semantic = RADIANT_ACT_SUSP_CUSTOM(1);
	sc.settings[2].semantic = RADIANT_ACT_SUSP_CUSTOM(1);
	zassert_ok(radiant_act_susp_init(&s, &sc), "custom ids may repeat");
	/* 25.1 row 18: ids 4-15 and 32-0xEF are no semantic id (S3) */
	sc.settings[2].semantic = 4;
	zassert_equal(radiant_act_susp_init(&s, &sc), -EINVAL, "id 4");
	sc.settings[2].semantic = 0x20;
	zassert_equal(radiant_act_susp_init(&s, &sc), -EINVAL, "id 0x20");
	sc.settings[2].semantic = 0xF0;
	zassert_ok(radiant_act_susp_init(&s, &sc), "a manufacturer id");
	/* the fallback is one of the settings, unless it is hold */
	sc.fallback_setting = 0x1F;
	zassert_equal(radiant_act_susp_init(&s, &sc), -EINVAL, "fallback unlisted");
	sc.fallback_hold = true;
	zassert_ok(radiant_act_susp_init(&s, &sc), "hold needs no setting");
}

/* ── Input actions (16.3) ───────────────────────────────────────────────── */

ZTEST(act_susp_kind, test_input_actions)
{
	struct radiant_act_proc *p;

	start(radiant_act_susp_config_fork, NULL);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	p = radiant_act_proc_new(&fx.core);
	p->slot = 0;
	p->cls = RADIANT_ACT_CLS_INPUT;
	zassert_true(radiant_act_susp_ops.action(&fx.core, p, RADIANT_ACT_A_GOTO,
						 RADIANT_ACT_SUSP_CUSTOM(3)));
	expect(p, ST(REJECTED), R(OUT_OF_RANGE));
	p = radiant_act_proc_new(&fx.core);
	p->slot = 0;
	p->cls = RADIANT_ACT_CLS_INPUT;
	zassert_true(radiant_act_susp_ops.action(&fx.core, p, RADIANT_ACT_A_GOTO,
						 FIRM));
	expect(p, ST(EXECUTING), R(NONE));
	zassert_equal(fx.susp.target, FIRM);
	p = radiant_act_proc_new(&fx.core);
	p->slot = 0;
	p->cls = RADIANT_ACT_CLS_INPUT;
	zassert_true(radiant_act_susp_ops.action(&fx.core, p, RADIANT_ACT_A_STEP,
						 -1));
	zassert_equal(fx.susp.target, SUPPORT);
	zassert_false(radiant_act_susp_ops.action(&fx.core, p, RADIANT_ACT_A_TRIM,
						  1));
	zassert_false(radiant_act_susp_ops.action(&fx.core, p, RADIANT_ACT_A_STOP,
						  0), "stop is the core's");
}

static const uint8_t STOPS[] = { RADIANT_ACT_OP_STOP, RADIANT_ACT_OP_CANCEL };

/* A rider's LOCK setting, then the fallback to SUPPORT in progress: a configuration
 * app that stands beside a component that is not *stationary*. */
static uint8_t falling(uint8_t *rider)
{
	struct radiant_act_susp_page1 p;
	uint8_t app;

	start(radiant_act_susp_config_fork, safe_after_5);
	*rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	radiant_act_set_sensor(&fx.core, now, 1);
	expect(set_pos(*rider, LOCK), ST(EXECUTING), R(NONE));
	while (!fx.core.at_fallback && now < 9000) {
		advance(5, 5);
	}
	page1(&p, NULL);
	zassert_true(p.at_fallback && p.changing);
	return app;
}

/* 9: a STOP that ends the fallback part way ends *at fallback* with it; T runs again
 * when a controller is heard. */
ZTEST(act_susp_kind, test_stop_ends_the_fallback_and_its_report)
{
	for (size_t i = 0; i < ARRAY_SIZE(STOPS); i++) {
		struct radiant_act_susp_page1 p;
		uint8_t rider;
		uint8_t app = falling(&rider);
		uint8_t seq = fx.core.seq;

		expect(simple(app, STOPS[i]), ST(COMPLETED), ST(BASIS_MEASURED));
		zassert_is_null(radiant_act_motion(&fx.core));
		page1(&p, NULL);
		zassert_false(p.at_fallback || p.changing);
		zassert_equal(p.setting, LOCK);
		zassert_not_equal(fx.core.seq, seq);
		advance(20000, 5);
		zassert_equal(fx.susp.setting, LOCK, "nobody heard");
		zassert_false(fx.core.at_fallback);
		(void)set_pos(rider, LOCK);
		advance(6000, 5);
		zassert_true(fx.core.at_fallback);
		zassert_equal(fx.susp.setting, SUPPORT);
	}
}

/* No STOP ends *at fallback* under a critical battery, so none ends the fallback. */
ZTEST(act_susp_kind, test_stop_at_critical_lets_the_fallback_finish)
{
	for (size_t i = 0; i < ARRAY_SIZE(STOPS); i++) {
		uint8_t rider;
		uint8_t app = falling(&rider);

		radiant_act_set_battery(&fx.core, 3);
		expect(simple(app, STOPS[i]), ST(COMPLETED), ST(BASIS_MEASURED));
		advance(500, 5);
		zassert_equal(fx.susp.setting, SUPPORT);
		zassert_true(fx.core.at_fallback);
	}
}

/* Nor does the lock (owner ruling 2026-12-27): the element ends locked at its fallback,
 * also when a command has asked for that setting again. */
ZTEST(act_susp_kind, test_lock_at_critical_lets_the_fallback_finish)
{
	for (int again = 0; again < 2; again++) {
		uint8_t rider;
		uint8_t app = falling(&rider);

		radiant_act_set_battery(&fx.core, 3);
		if (again != 0) {
			expect(set_pos(rider, SUPPORT), ST(EXECUTING), R(NONE));
		}
		expect(simple(app, RADIANT_ACT_OP_LOCK), ST(COMPLETED),
		       ST(BASIS_MEASURED));
		zassert_true(fx.core.locked);
		zassert_equal(fx.susp.setting, LOCK, "still on its way");
		advance(500, 5);
		zassert_equal(fx.susp.setting, SUPPORT);
		zassert_is_null(radiant_act_motion(&fx.core));
		zassert_true(fx.core.locked && fx.core.at_fallback);
		expect(set_pos(rider, SUPPORT), ST(BLOCKED), R(LOCKED));
	}
}

/* 16.6: a STOP in teach starts no change, whatever the maker chose, and ends the one
 * that an earlier STOP started. */
ZTEST(act_susp_kind, test_stop_in_teach_starts_no_change)
{
	for (int own = 0; own < 2; own++) {
		uint8_t rider;

		start(radiant_act_susp_config_fork, NULL);
		stop_override = RADIANT_ACT_STOP_FINISH_RETURN;
		rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
		(void)set_pos(rider, LOCK);
		advance(50, 5);
		if (own != 0) {
			(void)simple(rider, RADIANT_ACT_OP_STOP);
			zassert_not_null(radiant_act_motion(&fx.core));
			stop_override = -1;
		}
		radiant_act_local_teach(&fx.core, now, 0);
		expect(simple(rider, RADIANT_ACT_OP_STOP), ST(COMPLETED),
		       ST(BASIS_MEASURED));
		zassert_is_null(radiant_act_motion(&fx.core));
		advance(1000, 5);
		zassert_equal(fx.susp.setting, OPEN);
	}
}

static struct radiant_act_proc *teach_step(uint8_t slot, uint8_t step)
{
	uint8_t b[2] = { RADIANT_ACT_OP_TEACH, step };

	return cmd(slot, b, sizeof(b));
}

/* A rider's LOCK setting, teach open since 1 s after it. */
static uint8_t teaching(void)
{
	uint8_t rider;

	start(radiant_act_susp_config_fork, safe_after_5);
	rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)set_pos(rider, LOCK);
	advance(1000, 5);
	radiant_act_local_teach(&fx.core, now, 0);
	return rider;
}

/* 16.6: a link lost while teach is open starts nothing; the fallback runs when teach
 * ends, however it ends, if nobody was heard until then. */
ZTEST(act_susp_kind, test_the_fallback_waits_for_teach)
{
	static const uint8_t press[] = { RADIANT_ACT_OP_INPUT, 1, 3,
					 RADIANT_ACT_FN_PRIMARY, 1, 1, 0 };
	uint8_t rider;

	for (int how = 0; how < 3; how++) {
		rider = teaching();
		advance(1000, 5);
		expect(cmd(rider, press, sizeof(press)), ST(COMPLETED),
		       ST(BASIS_ALREADY));
		radiant_act_local_teach(&fx.core, now, 1);
		advance(29000, 5);
		zassert_true(fx.core.teach);
		zassert_false(fx.core.at_fallback);
		zassert_is_null(radiant_act_motion(&fx.core));
		zassert_false(event_logged(RADIANT_ACT_EV_FALLBACK));
		if (how < 2) {          /* confirmed, abandoned, forgotten */
			radiant_act_local_teach(&fx.core, now, how == 0 ? 2 : 3);
			zassert_false(fx.core.teach);
			zassert_equal(fx.core.map_used, how == 0 ? 1u : 0u);
		}
		advance(1200, 5);
		zassert_false(fx.core.teach);
		zassert_true(fx.core.at_fallback);
		zassert_true(event_logged(RADIANT_ACT_EV_FALLBACK));
		zassert_equal(fx.susp.setting, SUPPORT);
	}

	rider = teaching();
	advance(10000, 5);
	expect(set_pos(rider, OPEN), ST(BLOCKED), R(MODE));  /* heard again */
	radiant_act_local_teach(&fx.core, now, 3);
	advance(4000, 5);
	zassert_false(fx.core.at_fallback);
	zassert_equal(fx.susp.setting, LOCK);
	advance(2000, 5);
	zassert_true(fx.core.at_fallback, "T from the last command");
}

/* 16.6: with the rider's link lost, no other controller's steps hold the fallback off;
 * those of the person at the component go on restarting the 30 s. */
ZTEST(act_susp_kind, test_steps_over_the_air_do_not_hold_the_fallback_off)
{
	uint8_t app;

	(void)teaching();
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	for (int i = 0; i < 9; i++) {           /* the link is not lost yet */
		radiant_act_set_sensor(&fx.core, now, 0);
		expect(teach_step(app, i == 0 ? 0 : 1), ST(COMPLETED),
		       ST(BASIS_MEASURED));
		advance(500, 5);
	}
	for (int i = 0; i < 12 && fx.core.teach; i++) {
		(void)teach_step(app, 1);
		if (i == 4) {                   /* nor does opening it again */
			(void)teach_step(app, 3);
			(void)teach_step(app, 0);
		}
		zassert_true(fx.core.teach);
		zassert_false(fx.core.at_fallback);
		advance(3000, 5);
	}
	zassert_false(fx.core.teach);
	zassert_true(fx.core.at_fallback);

	(void)teaching();
	for (int i = 0; i < 6; i++) {
		advance(20000, 5);
		zassert_true(fx.core.teach);
		zassert_false(fx.core.at_fallback);
		radiant_act_local_teach(&fx.core, now, 1);
	}
}

/* 16.6: a SET_MODE in teach does not let the automation move it. */
ZTEST(act_susp_kind, test_automation_waits_for_teach)
{
	uint8_t rider = teaching();

	expect(set_mode(rider, ST(MODE_AUTOMATIC)), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	zassert_false(radiant_act_susp_automatic(&fx.core, now, OPEN, 4));
	radiant_act_local_teach(&fx.core, now, 3);
	zassert_equal(fx.core.mode, ST(MODE_AUTOMATIC));
	zassert_true(radiant_act_susp_automatic(&fx.core, now, OPEN, 4));
}

/* 9: an app's command that sends it elsewhere, and the lock that stops it part way,
 * end *at fallback*; one to the fallback, one refused and one that changes nothing do
 * not. */
ZTEST(act_susp_kind, test_commands_and_the_at_fallback_report)
{
	uint8_t rider;
	uint8_t app = falling(&rider);

	(void)simple(app, RADIANT_ACT_OP_LOCK);         /* part way */
	zassert_is_null(radiant_act_motion(&fx.core));
	zassert_equal(fx.susp.setting, LOCK);
	zassert_false(fx.core.at_fallback);

	app = falling(&rider);                          /* back, part way */
	expect(set_pos(app, LOCK), ST(BLOCKED), R(NOT_STATIONARY));
	zassert_true(fx.core.at_fallback);
	radiant_act_set_sensor(&fx.core, now, 0);
	expect(set_pos(app, LOCK), ST(COMPLETED), ST(BASIS_ALREADY));
	zassert_false(fx.core.at_fallback);

	app = falling(&rider);                          /* there itself */
	radiant_act_set_sensor(&fx.core, now, 0);
	expect(set_pos(app, SUPPORT), ST(EXECUTING), R(NONE));
	zassert_true(fx.core.at_fallback);
	expect(simple(app, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_false(fx.core.at_fallback, "and stopped on its way");

	app = falling(&rider);                          /* critical: it finishes */
	radiant_act_set_battery(&fx.core, 3);
	radiant_act_set_sensor(&fx.core, now, 0);
	expect(set_pos(app, SUPPORT), ST(EXECUTING), R(NONE));
	(void)simple(app, RADIANT_ACT_OP_STOP);
	zassert_not_null(radiant_act_motion(&fx.core));
	advance(500, 5);
	zassert_equal(fx.susp.setting, SUPPORT);
	zassert_true(fx.core.at_fallback);

	app = falling(&rider);                          /* arrived */
	advance(500, 5);
	radiant_act_set_sensor(&fx.core, now, 0);
	expect(set_pos(app, SUPPORT), ST(COMPLETED), ST(BASIS_ALREADY));
	(void)simple(app, RADIANT_ACT_OP_LOCK);
	expect(set_pos(app, OPEN), ST(BLOCKED), R(LOCKED));
	(void)simple(app, RADIANT_ACT_OP_UNLOCK);
	zassert_true(fx.core.at_fallback);
	expect(set_pos(app, OPEN), ST(EXECUTING), R(NONE));
	zassert_false(fx.core.at_fallback);
	advance(20000, 5);
	zassert_equal(fx.susp.setting, OPEN, "nobody heard: no second fallback");
	zassert_false(fx.core.at_fallback);
}

/* 8 rule 1, ruling 49: a rider's STOP or CANCEL overrides the automation if it ended a
 * change, and only then. */
ZTEST(act_susp_kind, test_a_riders_stop_and_the_automation)
{
	for (size_t i = 0; i < ARRAY_SIZE(STOPS); i++) {
		uint8_t rider, head;

		start(radiant_act_susp_config_fork, NULL);
		rider = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
		head = pair(RADIANT_ACT_WINDOW_APP, 2);
		fx.core.slots[head].role = RADIANT_ACT_ROLE_HEAD_UNIT;
		(void)set_mode(head, ST(MODE_AUTOMATIC));
		zassert_true(radiant_act_susp_automatic(&fx.core, now, FIRM, 19));
		(void)simple(rider, STOPS[i]);          /* at rest */
		zassert_false(fx.core.override);
		zassert_equal(fx.core.target_rank, RADIANT_ACT_RANK_AUTOMATION);
		zassert_true(radiant_act_susp_automatic(&fx.core, now, OPEN, 19));
		expect(set_pos(head, LOCK), ST(EXECUTING), R(NONE));
		(void)simple(rider, STOPS[i]);
		zassert_is_null(radiant_act_motion(&fx.core));
		zassert_true(fx.core.override);
		zassert_equal(fx.core.mode, ST(MODE_MANUAL));
		zassert_false(radiant_act_susp_automatic(&fx.core, now, FIRM, 19));
		expect(set_pos(head, LOCK), ST(BLOCKED), R(OVERRIDDEN));
		(void)simple(rider, STOPS[i]);          /* at rest: it stays */
		zassert_true(fx.core.override);
		/* and sets no target: the head unit's STOP was the last to */
		(void)set_pos(rider, LOCK);
		(void)simple(head, STOPS[i]);
		(void)simple(rider, STOPS[i]);
		zassert_true(fx.core.override);
		zassert_equal(fx.core.target_rank, RADIANT_ACT_RANK_CONTROLLER);
	}
}

static void decode_all(const uint8_t page[8], const uint8_t *data, size_t len)
{
	uint8_t v[4];
	bool hold;
	uint16_t travel;

	ACT_RX_PAGE(page, radiant_act_susp_page1, radiant_act_susp_page1_decode,
		    radiant_act_susp_page1_encode);
	ACT_RX_PAGE(page, radiant_act_susp_page2, radiant_act_susp_page2_decode,
		    radiant_act_susp_page2_encode);
	ACT_RX_ARGS(page, radiant_act_susp_decl16_decode, radiant_act_susp_decl16_encode,
		    (&v[0], &v[1], &v[2], &hold, &v[3], &travel),
		    (v[0], v[1], v[2], hold, v[3], travel));
	ACT_RX_ARGS(page, radiant_act_susp_decl18_decode, radiant_act_susp_decl18_encode,
		    (&v[0], &v[1], &v[2], &v[3]), (v[0], v[1], v[2], v[3]));
	ACT_RX_DATA(data, len, 1, radiant_act_susp_data, radiant_act_susp_data_decode,
		    radiant_act_susp_data_encode);
}

ZTEST(act_susp_kind, test_arbitrary_pages_to_the_decoders)
{
	act_rx_decode(decode_all);
}

/* Arbitrary frames and arbitrary commands (act_rx_sweep.h). */
ZTEST(act_susp_kind, test_arbitrary_input)
{
	start(radiant_act_susp_config_fork, NULL);
	act_rx_sweep(&fx.core, &now, 6000u, NULL);
	start(radiant_act_susp_config_shock, NULL);
	act_rx_sweep(&fx.core, &now, 6000u, NULL);
}

ZTEST_SUITE(act_susp_kind, NULL, NULL, NULL, no_override, NULL);
