/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The dropper seatpost (radiant_act_dropper.c) on radiant_act_core, case by
 * case against docs/radiant-actuator.md section 24: the post's features and
 * declarations (24.1), every release kind and how each ends with event 16
 * and its cause (24.3, 24.4), HOLD, KEEP_ALIVE, the momentary release of an
 * input on the primary function, SET_POSITION and MOVE_TO on a powered and
 * a passive post, STOP, the gates (lock, mode, battery), the safe position
 * after T, pages 1 and 2 (24.2), Seatpost Data (24.5) and parameters 16-19.
 * The dropper scenarios of tests/vectors/ecomp/traces/actuator.json are
 * here step for step (their page 1 bytes included), on BLE commands.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_dropper.h>
#include "../../act_rx_sweep.h"

#define ST(x)  RADIANT_ACT_##x
#define R(x)   RADIANT_ACT_R_##x
#define REL(x) RADIANT_ACT_DROPPER_REL_##x
#define END(x) RADIANT_ACT_DROPPER_END_##x

struct fx {
	struct radiant_act_core core;
	struct radiant_act_dropper post;
	struct radiant_act_dropper_config dc;
	struct radiant_act_config cfg;
	int64_t now;
	uint32_t rng;
	uint8_t seq[8];
};

static struct fx fx;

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

static const struct radiant_act_io IO = { .user = &fx, .random = rnd };

/* tools/ec_reference.py "dropper-powered": post type 3, sensing, 170 mm. */
static void powered(void)
{
	fx.dc.post_type = RADIANT_ACT_DROPPER_POWERED;
	fx.dc.position_sensing = true;
	fx.dc.travel = 1700;
}

/* "dropper-passive": hydraulic, sensing, 150 mm. */
static void passive(void)
{
	fx.dc.post_type = RADIANT_ACT_DROPPER_HYDRAULIC;
	fx.dc.position_sensing = true;
	fx.dc.travel = 1500;
}

/* A mechanical post with no position sensing. */
static void blind(void)
{
	fx.dc.post_type = RADIANT_ACT_DROPPER_MECHANICAL;
	fx.dc.position_sensing = false;
	fx.dc.travel = 1250;
}

static void advance(int64_t ms);

static void start(void (*kind)(void), void (*tweak)(void))
{
	memset(&fx, 0, sizeof(fx));
	stop_override = -1;
	fx.rng = 0x13579BDFu;
	fx.now = 1000;
	radiant_act_dropper_config_defaults(&fx.dc);
	fx.dc.simulated = true; /* the model's post */
	radiant_act_config_defaults(&fx.cfg, RADIANT_ACT_KIND_DROPPER);
	kind();
	if (tweak != NULL) {
		tweak();
	}
	radiant_act_dropper_configure(&fx.dc, &fx.cfg);
	radiant_act_dropper_init(&fx.post, &fx.dc);
	zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg,
					 &radiant_act_dropper_ops, &fx.post, &IO,
					 fx.now));
	/* the first tick only starts the post's clock (dt 0, the model's) */
	advance(5);
}

static void advance(int64_t ms)
{
	int64_t end = fx.now + ms;

	while (fx.now < end) {
		fx.now += (end - fx.now) < 5 ? (end - fx.now) : 5;
		radiant_act_advance(&fx.core, fx.now);
	}
}

/* A BLE controller paired in a window, its session started. */
static uint8_t pair(uint8_t window, uint8_t id)
{
	static const uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	uint8_t addr[6] = { 0xC0, 0xFF, 0xEE, 0, 0, id };
	uint8_t cp;
	int slot;
	struct radiant_act_proc *p;

	zassert_ok(radiant_act_open_window(&fx.core, fx.now, window,
					   RADIANT_ACT_LOCAL));
	slot = radiant_act_ble_pair(&fx.core, fx.now, addr);
	zassert_true(slot >= 0, "pair %d", slot);
	p = radiant_act_ble_command(&fx.core, fx.now, (uint8_t)slot, request,
				    sizeof(request), &cp);
	zassert_not_null(p);
	zassert_equal(p->state, ST(COMPLETED));
	return (uint8_t)slot;
}

static uint8_t rider(void)
{
	return pair(RADIANT_ACT_WINDOW_REMOTE, 1);
}

/* A configuration app, the post stationary (parameters are configuration,
 * and stationary ones). */
static uint8_t config_app(void)
{
	radiant_act_set_sensor(&fx.core, fx.now, 0);
	return pair(RADIANT_ACT_WINDOW_APP, 2);
}

static struct radiant_act_proc *cmd(uint8_t slot, const uint8_t *body,
				    size_t len)
{
	uint8_t cp;
	struct radiant_act_proc *p = radiant_act_ble_command(
		&fx.core, fx.now, slot, body, len, &cp);

	zassert_not_null(p, "no procedure (CP %u)", cp);
	return p;
}

static struct radiant_act_proc *rel(uint8_t slot, uint8_t kind, uint16_t arg)
{
	uint8_t b[5];
	size_t n = radiant_act_dropper_release_body(kind, arg, 0xFF, b);

	return cmd(slot, b, n);
}

static struct radiant_act_proc *hold(uint8_t slot)
{
	uint8_t b[2];
	size_t n = radiant_act_dropper_hold_body(0xFF, b);

	return cmd(slot, b, n);
}

static struct radiant_act_proc *set_position(uint8_t slot, uint8_t semantic)
{
	uint8_t b[3];
	size_t n = radiant_act_dropper_set_position_body(semantic, 0xFF, b);

	return cmd(slot, b, n);
}

static struct radiant_act_proc *move_to(uint8_t slot, uint8_t target)
{
	uint8_t b[2] = { RADIANT_ACT_OP_MOVE_TO, target };

	return cmd(slot, b, sizeof(b));
}

static struct radiant_act_proc *keep_alive(uint8_t slot, uint16_t number)
{
	uint8_t b[3] = { RADIANT_ACT_OP_KEEP_ALIVE, (uint8_t)number,
			 (uint8_t)(number >> 8) };

	return cmd(slot, b, sizeof(b));
}

static struct radiant_act_proc *simple(uint8_t slot, uint8_t op)
{
	return cmd(slot, &op, 1);
}

/* An INPUT on the primary function (16.1): 1 pressed, 2 held, 0
 * released. */
static struct radiant_act_proc *input(uint8_t slot, uint8_t action,
				      uint8_t press)
{
	uint8_t b[7] = { RADIANT_ACT_OP_INPUT, ++fx.seq[slot], 0,
			 RADIANT_ACT_FN_PRIMARY, action, press, 0 };

	return cmd(slot, b, sizeof(b));
}

static struct radiant_act_proc *set_param(uint8_t slot, uint8_t pid,
					  uint16_t v, uint8_t len)
{
	uint8_t b[5] = { RADIANT_ACT_OP_SET_PARAMETER, pid, (uint8_t)v,
			 (uint8_t)(v >> 8), 0 };

	return cmd(slot, b, 2u + len);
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

static void page1(struct radiant_act_dropper_page1 *p, uint8_t raw[8])
{
	uint8_t out[8];

	radiant_act_page1(&fx.core, out);
	zassert_ok(radiant_act_dropper_page1_decode(out, p));
	if (raw != NULL) {
		memcpy(raw, out, 8);
	}
}

/* The newest event 16 in the ring: true and its data. */
static bool release_ended(uint8_t data[4])
{
	for (int i = (int)fx.core.ring_n - 1; i >= 0; i--) {
		const uint8_t *e = fx.core.ring[(fx.core.ring_head + i) %
						RADIANT_ACT_EVENT_RING];

		if (e[3] == RADIANT_ACT_DROPPER_EV_RELEASE_ENDED) {
			memcpy(data, &e[4], 4);
			return true;
		}
	}
	return false;
}

static void clear_events(void)
{
	fx.core.ring_n = 0;
}

static void expect_end(uint8_t slot, uint8_t cause, int duration)
{
	uint8_t d[4];

	zassert_true(release_ended(d), "no event 16");
	zassert_equal(d[0], slot, "slot %u", d[0]);
	zassert_equal(d[1], cause, "cause %u, want %u", d[1], cause);
	if (duration >= 0) {
		zassert_equal(d[2] | (d[3] << 8), duration, "duration %u",
			      d[2] | (d[3] << 8));
	}
}

static int position(void)
{
	struct radiant_act_dropper_page1 p;

	page1(&p, NULL);
	return p.position;
}

/* ── 24.1 features and declarations ─────────────────────────────────────── */

ZTEST(dropper_kind, test_features)
{
	start(powered, NULL);
	zassert_equal(fx.core.cfg.features,
		      RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY |
			      RADIANT_ACT_FB_POSITION_SENSING |
			      RADIANT_ACT_FB_POWERED | (0x1Fu << 16));
	zassert_equal(fx.core.device_type, RADIANT_ACT_DROPPER_DEVICE_TYPE);
	zassert_equal(fx.core.cfg.observer_period, RADIANT_ACT_PERIOD_STANDBY);
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_DROPPER_OP_RELEASE));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_HOLD));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_KEEP_ALIVE));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_LOCK));
	zassert_false(radiant_act_takes(&fx.core, RADIANT_ACT_OP_STEP));

	start(blind, NULL);
	/* no sensing: no targeted release (bit 19), no position bit, not
	 * powered */
	zassert_equal(fx.core.cfg.features,
		      RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY |
			      (0x17u << 16));
}

static bool find_decl(uint8_t id, uint8_t out[8])
{
	for (uint8_t i = 0; radiant_act_declaration(&fx.core, i, out); i++) {
		if (out[1] == id) {
			return true;
		}
	}
	return false;
}

static void momentary_default(void)
{
	fx.dc.default_release = REL(MOMENTARY);
	fx.dc.max_release = 50;
}

ZTEST(dropper_kind, test_declarations)
{
	uint8_t d[8];
	uint8_t type, dflt;
	uint16_t travel, max_release;
	int64_t v;
	uint8_t slot;

	start(passive, momentary_default);
	zassert_true(find_decl(RADIANT_ACT_DROPPER_DECL_POST, d));
	zassert_ok(radiant_act_dropper_decl16_decode(d, &type, &dflt, &travel,
						     &max_release));
	zassert_equal(type, RADIANT_ACT_DROPPER_HYDRAULIC);
	zassert_equal(dflt, REL(MOMENTARY));
	zassert_equal(travel, 1500);
	zassert_equal(max_release, 50);
	/* parameters 16 and 18 start at the declared values */
	zassert_true(radiant_act_param(&fx.core, 16, &v));
	zassert_equal(v, REL(MOMENTARY));
	zassert_true(radiant_act_param(&fx.core, 18, &v));
	zassert_equal(v, 50);
	zassert_true(radiant_act_param(&fx.core, 17, &v));
	zassert_equal(v, 20);
	zassert_true(radiant_act_param(&fx.core, 19, &v));
	zassert_equal(v, 30);
	/* declaration 17: the gear changer's wake and hold layout */
	zassert_true(find_decl(RADIANT_ACT_DROPPER_DECL_WAKE, d));
	zassert_equal(d[2], 0x13);
	zassert_equal(d[3], 180);
	zassert_equal(d[4], 10);
	zassert_equal(d[5], 0xFF);
	zassert_equal(d[6], 50);
	/* declaration 16 follows parameter 16 when it is set */
	slot = config_app();
	expect(set_param(slot, 16, REL(TIMED), 1), ST(COMPLETED), 0);
	zassert_true(find_decl(RADIANT_ACT_DROPPER_DECL_POST, d));
	zassert_equal(d[3], REL(TIMED));
}

ZTEST(dropper_kind, test_parameters)
{
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	expect(set_param(slot, 17, 30, 2), ST(REJECTED), R(NOT_PERMITTED));
	slot = config_app();
	expect(set_param(slot, 16, 5, 1), ST(REJECTED), R(OUT_OF_RANGE));
	expect(set_param(slot, 17, 0, 2), ST(REJECTED), R(OUT_OF_RANGE));
	expect(set_param(slot, 17, 601, 2), ST(REJECTED), R(OUT_OF_RANGE));
	expect(set_param(slot, 18, 0xFFFD, 2), ST(REJECTED), R(OUT_OF_RANGE));
	expect(set_param(slot, 19, 251, 1), ST(REJECTED), R(OUT_OF_RANGE));
	expect(set_param(slot, 17, 600, 2), ST(COMPLETED), 0);
	expect(set_param(slot, 19, 1, 1), ST(COMPLETED), 0);
}

/* ── 24.3 releases and 24.4 event 16 ────────────────────────────────────── */

ZTEST(dropper_kind, test_latched_and_hold)
{
	struct radiant_act_dropper_page1 p;
	struct radiant_act_proc *r, *h;
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	radiant_act_dropper_set_force(&fx.core, fx.now, -1);
	r = rel(slot, REL(LATCHED), 0xFFFF);
	expect(r, ST(EXECUTING), R(NONE));
	zassert_equal(r->progress, 0xFD);
	page1(&p, NULL);
	zassert_equal(p.release, 1);
	zassert_false(p.request_present);
	advance(100);
	page1(&p, NULL);
	zassert_true(p.moving);
	zassert_equal(p.position, 80);
	clear_events();
	h = hold(slot);
	expect(h, ST(COMPLETED), ST(BASIS_MEASURED));
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
	expect_end(slot, END(COMMAND), 1);
	page1(&p, NULL);
	zassert_equal(p.release, RADIANT_ACT_DROPPER_HOLDING);
	zassert_false(p.moving);
	advance(100);
	zassert_equal(position(), 80, "a held post stays");
	/* nothing to hold */
	expect(hold(slot), ST(COMPLETED), ST(BASIS_ALREADY));
}

ZTEST(dropper_kind, test_default_release_kind)
{
	uint8_t slot;
	struct radiant_act_proc *r;

	start(passive, momentary_default);
	slot = rider();
	r = rel(slot, REL(DEFAULT), 0xFFFF);
	expect(r, ST(EXECUTING), R(NONE));
	zassert_equal(fx.post.release, 1u + REL(MOMENTARY));
}

ZTEST(dropper_kind, test_reserved_release_kind)
{
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	/* a reserved enumeration value: invalid parameter (29), triage
	 * 2026-12-19 */
	expect(rel(slot, 7, 0xFFFF), ST(REJECTED), R(INVALID_PARAMETER));
	expect(rel(slot, 5, 0xFFFF), ST(REJECTED), R(INVALID_PARAMETER));
	expect(rel(slot, REL(CONDITIONAL), 0xFF03), ST(REJECTED),
	       R(NOT_SUPPORTED));
	expect(rel(slot, REL(TARGETED), 0xFF65), ST(REJECTED), R(OUT_OF_RANGE));
	zassert_equal(fx.post.release_count, 0);
}

ZTEST(dropper_kind, test_momentary_keep_alive)
{
	struct radiant_act_proc *r;
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	radiant_act_dropper_set_force(&fx.core, fx.now, 0);
	r = rel(slot, REL(MOMENTARY), 0xFFFF);
	expect(r, ST(EXECUTING), R(NONE));
	for (int i = 0; i < 5; i++) {
		advance(200);
		expect(keep_alive(slot, r->number), ST(COMPLETED),
		       ST(BASIS_MEASURED));
	}
	expect(r, ST(EXECUTING), R(NONE));
	/* a keep-alive for another procedure is answered, already */
	expect(keep_alive(slot, (uint16_t)(r->number + 1u)), ST(COMPLETED),
	       ST(BASIS_ALREADY));
	clear_events();
	advance(300);
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
	expect_end(slot, END(KEEPALIVE), 13);
}

ZTEST(dropper_kind, test_momentary_input)
{
	struct radiant_act_proc *press;
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	radiant_act_dropper_set_force(&fx.core, fx.now, -1);
	press = input(slot, 1, 1);
	expect(press, ST(EXECUTING), R(NONE));
	zassert_equal(fx.post.release, 1u + REL(MOMENTARY));
	for (int i = 0; i < 4; i++) {
		advance(100);
		(void)input(slot, 2, 1);
	}
	expect(press, ST(EXECUTING), R(NONE));
	clear_events();
	(void)input(slot, 0, 1);
	expect(press, ST(COMPLETED), ST(BASIS_MEASURED));
	expect_end(slot, END(RELEASED), 4);
	zassert_equal(position(), 20);
}

ZTEST(dropper_kind, test_momentary_link_lost)
{
	struct radiant_act_proc *r;
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	r = rel(slot, REL(MOMENTARY), 0xFFFF);
	advance(50);
	clear_events();
	radiant_act_ble_link_lost(&fx.core, fx.now, slot);
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
	expect_end(slot, END(LINK_LOST), 0);
}

ZTEST(dropper_kind, test_timed)
{
	struct radiant_act_proc *r;
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	radiant_act_dropper_set_force(&fx.core, fx.now, -1);
	r = rel(slot, REL(TIMED), 15);
	expect(r, ST(EXECUTING), R(NONE));
	zassert_equal(r->remaining, 2, "1.5 s rounds up to 2 s");
	clear_events();
	advance(1495);
	expect(r, ST(EXECUTING), R(NONE));
	advance(5);
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
	expect_end(slot, END(TIMER), 15);
	zassert_equal(position(), 0, "the weight took it to the bottom");
	/* no duration: parameter 17 (2.0 s by default) */
	r = rel(slot, REL(TIMED), 0xFFFF);
	advance(1995);
	expect(r, ST(EXECUTING), R(NONE));
	advance(5);
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
}

ZTEST(dropper_kind, test_targeted)
{
	struct radiant_act_proc *r;
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	radiant_act_dropper_set_force(&fx.core, fx.now, -1);
	r = rel(slot, REL(TARGETED), 0xFF28);
	expect(r, ST(EXECUTING), R(NONE));
	zassert_equal(position(), 100);
	{
		struct radiant_act_dropper_page1 p;

		page1(&p, NULL);
		zassert_true(p.request_present);
		zassert_equal(p.requested, 40);
	}
	clear_events();
	advance(400);
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
	expect_end(slot, END(TARGET), 3);
	zassert_equal(position(), 40);
	{
		struct radiant_act_dropper_page1 p;

		/* OWNER-PENDING (request present): cleared at completion */
		page1(&p, NULL);
		zassert_false(p.request_present);
		zassert_equal(p.requested, 0xFF);
	}
	/* MOVE_TO on a passive post with sensing is a targeted release */
	radiant_act_dropper_set_force(&fx.core, fx.now, 1);
	r = move_to(slot, 70);
	expect(r, ST(EXECUTING), R(NONE));
	zassert_equal(fx.post.release, 1u + REL(TARGETED));
	advance(150);
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(position(), 70);
}

ZTEST(dropper_kind, test_blind_post)
{
	struct radiant_act_dropper_page1 p;
	struct radiant_act_dropper_page2 p2;
	uint8_t slot;
	struct radiant_act_proc *r;

	start(blind, NULL);
	slot = rider();
	expect(rel(slot, REL(TARGETED), 0xFF28), ST(REJECTED), R(NOT_SUPPORTED));
	expect(move_to(slot, 40), ST(REJECTED), R(NOT_SUPPORTED));
	page1(&p, NULL);
	zassert_equal(p.basis, ST(BASIS_ASSUMED));
	zassert_equal(p.position, 100);
	radiant_act_dropper_page2_now(&fx.core, &p2);
	zassert_equal(p2.height, 0xFFFD);
	r = rel(slot, REL(LATCHED), 0xFFFF);
	page1(&p, NULL);
	zassert_equal(p.position, 0xFF, "unknown while released");
	zassert_equal(p.basis, 3, "unknown");
	expect(hold(slot), ST(COMPLETED), ST(BASIS_MEASURED));
	expect(r, ST(COMPLETED), ST(BASIS_ASSUMED));
}

ZTEST(dropper_kind, test_conditional)
{
	struct radiant_act_proc *r;
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	/* lowered: SET_POSITION 0 on a passive post */
	radiant_act_dropper_set_force(&fx.core, fx.now, -1);
	r = set_position(slot, 0);
	expect(r, ST(EXECUTING), R(NONE));
	zassert_equal(fx.post.release, 1u + REL(CONDITIONAL));
	clear_events();
	advance(500);
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
	expect_end(slot, END(CONDITION), 5);
	zassert_equal(position(), 0);
	/* extended */
	radiant_act_dropper_set_force(&fx.core, fx.now, 1);
	r = rel(slot, REL(CONDITIONAL), 0xFF00 | RADIANT_ACT_DROPPER_COND_EXTENDED);
	advance(500);
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(position(), 100);
	/* settled: 300 ms (parameter 19, 30 x 10 ms) with no movement */
	radiant_act_dropper_set_force(&fx.core, fx.now, 0);
	r = rel(slot, REL(CONDITIONAL), 0xFF00 | RADIANT_ACT_DROPPER_COND_SETTLED);
	advance(295);
	expect(r, ST(EXECUTING), R(NONE));
	advance(5);
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
	/* unsupported preset heights */
	expect(set_position(slot, 16), ST(REJECTED), R(NOT_SUPPORTED));
}

static void max_15(void)
{
	fx.dc.max_release = 15;
}

ZTEST(dropper_kind, test_max_release_time)
{
	struct radiant_act_proc *r;
	uint8_t slot;

	start(passive, max_15);
	slot = rider();
	radiant_act_dropper_set_force(&fx.core, fx.now, 0);
	r = rel(slot, REL(LATCHED), 0xFFFF);
	clear_events();
	advance(1495);
	expect(r, ST(EXECUTING), R(NONE));
	advance(5);
	expect(r, ST(COMPLETED), ST(BASIS_MEASURED));
	expect_end(slot, END(MAX_TIME), 15);
}

ZTEST(dropper_kind, test_supersede_and_count)
{
	struct radiant_act_proc *a, *b;
	struct radiant_act_dropper_page2 p2;
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	a = rel(slot, REL(LATCHED), 0xFFFF);
	b = rel(slot, REL(TIMED), 10);
	expect(a, ST(SUPERSEDED), R(NONE));
	expect(b, ST(EXECUTING), R(NONE));
	radiant_act_dropper_page2_now(&fx.core, &p2);
	zassert_equal(p2.release_count, 1, "one release, re-armed");
	advance(1000);
	(void)rel(slot, REL(LATCHED), 0xFFFF);
	radiant_act_dropper_page2_now(&fx.core, &p2);
	zassert_equal(p2.release_count, 2);
	zassert_equal(p2.travel, 1500);
	zassert_equal(p2.height, 1500);
}

ZTEST(dropper_kind, test_stop_ends_release)
{
	struct radiant_act_proc *r;
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	r = rel(slot, REL(LATCHED), 0xFFFF);
	advance(200);
	clear_events();
	expect(simple(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	expect(r, ST(CANCELLED), R(NONE));
	expect_end(slot, END(COMMAND), 2);  /* its duration, 0.2 s (24.4) */
	zassert_equal(fx.post.release, RADIANT_ACT_DROPPER_HOLDING);
}

/* ── Powered posts ──────────────────────────────────────────────────────── */

ZTEST(dropper_kind, test_powered_moves)
{
	struct radiant_act_dropper_page1 p;
	struct radiant_act_proc *m;
	uint8_t slot;

	start(powered, NULL);
	slot = rider();
	m = move_to(slot, 30);
	expect(m, ST(EXECUTING), R(NONE));
	zassert_equal(m->remaining, 1, "70 % at 0.2 %/ms: 350 ms");
	page1(&p, NULL);
	zassert_true(p.moving);
	zassert_true(p.request_present);
	zassert_equal(p.requested, 30);
	advance(345);
	expect(m, ST(EXECUTING), R(NONE));
	advance(5);
	expect(m, ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(position(), 30);
	/* where it is already */
	expect(move_to(slot, 30), ST(COMPLETED), ST(BASIS_ALREADY));
	expect(move_to(slot, 101), ST(REJECTED), R(OUT_OF_RANGE));
	/* HOLD stops a move */
	m = set_position(slot, 1);
	advance(100);
	expect(hold(slot), ST(COMPLETED), ST(BASIS_MEASURED));
	expect(m, ST(CANCELLED), R(NONE));
	zassert_equal(position(), 50);
	/* a powered move ends a release first */
	(void)rel(slot, REL(LATCHED), 0xFFFF);
	clear_events();
	m = move_to(slot, 60);
	expect(m, ST(EXECUTING), R(NONE));
	expect_end(slot, END(COMMAND), 0);
}

/* Owner ruling 2026-12-19 (actuator 9): STOP keeps a powered move where it
 * got to (every height rideable; OWNER-PENDING the default), a STOP's own
 * move finishes, and the manufacturer's RETURN goes back to the start. */
ZTEST(dropper_kind, test_stop_keeps_a_powered_move)
{
	struct radiant_act_proc *m;
	uint8_t slot;
	int at;

	start(powered, NULL);
	slot = rider();
	m = move_to(slot, 30);
	advance(100);
	expect(simple(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	expect(m, ST(CANCELLED), R(NONE));
	zassert_is_null(radiant_act_motion(&fx.core));
	at = position();
	zassert_true(at > 30 && at < 100, "%d", at);
	advance(500);
	zassert_equal(position(), at);
}

ZTEST(dropper_kind, test_stop_policy_return)
{
	struct radiant_act_proc *m;
	struct radiant_act_proc *own;
	uint8_t slot;

	start(powered, NULL);
	stop_override = RADIANT_ACT_STOP_RETURN;
	slot = rider();
	m = move_to(slot, 30);
	advance(100);
	expect(simple(slot, RADIANT_ACT_OP_CANCEL), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	expect(m, ST(CANCELLED), R(NONE));
	own = radiant_act_motion(&fx.core);
	zassert_not_null(own, "the post's own return");
	expect(own, ST(EXECUTING), R(NONE));
	zassert_equal(fx.post.target, 100);
	advance(500);
	zassert_equal(position(), 100);
	zassert_is_null(radiant_act_motion(&fx.core));
}

/* A release ends where the post is whatever the policy (letting go). */
ZTEST(dropper_kind, test_stop_policy_leaves_a_release)
{
	struct radiant_act_proc *r;
	uint8_t slot;

	start(passive, NULL);
	stop_override = RADIANT_ACT_STOP_FINISH_RETURN;
	slot = rider();
	r = rel(slot, REL(LATCHED), 0xFFFF);
	expect(r, ST(EXECUTING), R(NONE));
	advance(50);
	expect(simple(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	expect(r, ST(CANCELLED), R(NONE));
	zassert_is_null(radiant_act_motion(&fx.core));
}

ZTEST(dropper_kind, test_gates)
{
	uint8_t slot;
	uint8_t b[2] = { RADIANT_ACT_OP_SET_MODE, ST(MODE_TRANSPORT) };

	start(powered, NULL);
	slot = rider();
	/* owner ruling 44: a critical battery (under low / 2 = 5 %) refuses a
	 * powered move; a low one (5 %) is only a warning */
	radiant_act_set_battery(&fx.core, 4);
	expect(move_to(slot, 20), ST(BLOCKED), R(BATTERY));
	/* a release is a passive act: the battery does not block it */
	expect(rel(slot, REL(LATCHED), 0xFFFF), ST(EXECUTING), R(NONE));
	expect(hold(slot), ST(COMPLETED), ST(BASIS_MEASURED));
	radiant_act_set_battery(&fx.core, 80);
	expect(simple(slot, RADIANT_ACT_OP_LOCK), ST(COMPLETED), 0);
	expect(rel(slot, REL(LATCHED), 0xFFFF), ST(BLOCKED), R(LOCKED));
	expect(move_to(slot, 20), ST(BLOCKED), R(LOCKED));
	/* the rider locks; unlocking is configuration's */
	expect(simple(slot, RADIANT_ACT_OP_UNLOCK), ST(REJECTED),
	       R(NOT_PERMITTED));
	start(powered, NULL);
	slot = rider();
	expect(cmd(slot, b, sizeof(b)), ST(COMPLETED), 0);
	expect(rel(slot, REL(LATCHED), 0xFFFF), ST(BLOCKED), R(MODE));
	b[1] = ST(MODE_AUTOMATIC);
	expect(cmd(slot, b, sizeof(b)), ST(REJECTED), R(NOT_SUPPORTED));
}

/* ── Safe position after T (section 9) ──────────────────────────────────── */

static void after_t(void)
{
	fx.cfg.comm_loss = ST(COMM_SAFE_AFTER_T);
	fx.cfg.comm_loss_t_s = 2;
}

ZTEST(dropper_kind, test_powered_extends_after_t)
{
	struct radiant_act_dropper_page1 p;
	uint8_t slot;

	start(powered, after_t);
	slot = rider();
	expect(move_to(slot, 0), ST(EXECUTING), R(NONE));
	advance(600);
	zassert_equal(position(), 0);
	advance(1500);
	page1(&p, NULL);
	zassert_true(p.at_fallback);
	advance(600);
	zassert_equal(position(), 100);
}

ZTEST(dropper_kind, test_passive_extends_after_t)
{
	struct radiant_act_dropper_page1 p;
	uint8_t slot;

	start(passive, after_t);
	slot = rider();
	radiant_act_dropper_set_force(&fx.core, fx.now, -1);
	expect(rel(slot, REL(TIMED), 3), ST(EXECUTING), R(NONE));
	advance(400);
	zassert_equal(position(), 40);
	radiant_act_dropper_set_force(&fx.core, fx.now, 1);
	clear_events();
	advance(1700);
	page1(&p, NULL);
	zassert_true(p.at_fallback);
	zassert_equal(p.release, 1u + REL(CONDITIONAL), "released to extend");
	advance(400);
	zassert_equal(position(), 100);
	zassert_equal(fx.post.release, RADIANT_ACT_DROPPER_HOLDING);
	expect_end(RADIANT_ACT_COMPONENT, END(CONDITION), -1);
}

/* Owner ruling 115: every pairing removed at the post, it stays where it is, after
 * a power cycle too, until a rider's remote is paired and heard again. */
ZTEST(dropper_kind, test_r115_powered_stays_after_a_reset)
{
	start(powered, after_t);
	expect(move_to(rider(), 0), ST(EXECUTING), R(NONE));
	advance(600);
	zassert_equal(position(), 0);
	zassert_ok(radiant_act_forget_all(&fx.core, fx.now, false));
	advance(20000);
	zassert_equal(position(), 0, "it moved with nobody paired");
	zassert_false(fx.core.at_fallback);
	radiant_act_power_loss(&fx.core, fx.now, 0);
	advance(20000);
	zassert_equal(position(), 0, "it moved after a power cycle");
	(void)rider();
	advance(1500);
	zassert_equal(position(), 0, "before T");
	advance(1500);
	zassert_true(fx.core.at_fallback, "heard, then lost: the rule runs again");
	zassert_equal(position(), 100);
}

/* It had extended by the rule already, and was reset there: not a second time. */
ZTEST(dropper_kind, test_r115_reset_at_the_fallback)
{
	start(powered, after_t);
	(void)rider();
	advance(5000);
	zassert_true(fx.core.at_fallback);
	zassert_ok(radiant_act_forget_all(&fx.core, fx.now, false));
	clear_events();
	advance(20000);
	zassert_true(fx.core.at_fallback, "it is where the rule put it");
	zassert_equal(position(), 100);
	zassert_is_null(radiant_act_motion(&fx.core));
}

/* A passive post that holds is not released. */
ZTEST(dropper_kind, test_r115_passive_holds_after_a_reset)
{
	start(passive, after_t);
	radiant_act_dropper_set_force(&fx.core, fx.now, -1);
	expect(rel(rider(), REL(TIMED), 3), ST(EXECUTING), R(NONE));
	advance(400);
	zassert_equal(position(), 40);
	radiant_act_dropper_set_force(&fx.core, fx.now, 1);
	zassert_ok(radiant_act_forget_all(&fx.core, fx.now, false));
	advance(20000);
	zassert_equal(fx.post.release, RADIANT_ACT_DROPPER_HOLDING);
	zassert_equal(position(), 40, "released with nobody paired");
	(void)rider();
	advance(3000);
	zassert_equal(position(), 100, "heard, then lost");
}

/* An app removes a controller. */
static void app_removes(uint8_t slot)
{
	uint8_t b[2] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, slot };

	zassert_equal(cmd(config_app(), b, sizeof(b))->state, ST(COMPLETED));
	radiant_act_set_sensor(&fx.core, fx.now, -1);
}

/* Nothing moves the post, before and after a power cycle. */
static void stays_at(uint8_t pct)
{
	for (int i = 0; i < 2; i++) {
		advance(60000);
		zassert_equal(position(), pct, "it moved, %d", i);
		zassert_false(fx.core.at_fallback);
		zassert_equal(fx.post.release, RADIANT_ACT_DROPPER_HOLDING);
		radiant_act_power_loss(&fx.core, fx.now, 0);
	}
}

/* Owner ruling 121: a post that was never paired stays where the rider put it,
 * powered or passive, until a remote is paired and heard. */
ZTEST(dropper_kind, test_r121_powered_never_paired_stays)
{
	start(powered, after_t);
	fx.post.position = 0.0;
	stays_at(0);
	(void)rider();
	advance(3000);
	zassert_equal(position(), 100, "heard, then lost");
}

ZTEST(dropper_kind, test_r121_passive_never_paired_stays)
{
	start(passive, after_t);
	fx.post.position = 40.0;
	radiant_act_dropper_set_force(&fx.core, fx.now, 1);
	stays_at(40);
	(void)rider();
	advance(3000);
	zassert_equal(position(), 100, "heard, then lost");
}

/* Owner ruling 121: the last remote is removed by an app. */
ZTEST(dropper_kind, test_r121_powered_last_removed_stays)
{
	uint8_t slot;

	start(powered, after_t);
	slot = rider();
	expect(move_to(slot, 0), ST(EXECUTING), R(NONE));
	advance(600);
	app_removes(slot);
	stays_at(0);
}

ZTEST(dropper_kind, test_r121_passive_last_removed_stays)
{
	uint8_t slot;

	start(passive, after_t);
	slot = rider();
	fx.post.position = 40.0;
	radiant_act_dropper_set_force(&fx.core, fx.now, 1);
	app_removes(slot);
	stays_at(40);
}

/* The safety function: a remote that is paired and silent, also since before a power
 * loss, still lets the post extend T later. */
ZTEST(dropper_kind, test_r121_silent_remote_after_a_power_loss)
{
	uint8_t slot;

	start(powered, after_t);
	slot = rider();
	expect(move_to(slot, 0), ST(EXECUTING), R(NONE));
	advance(600);
	radiant_act_power_loss(&fx.core, fx.now, 1);
	advance(1200);
	zassert_equal(position(), 0, "before T");
	advance(1500);
	zassert_true(fx.core.at_fallback);
	zassert_equal(position(), 100);
}

/* ── Pages, rotation, Seatpost Data ─────────────────────────────────────── */

ZTEST(dropper_kind, test_rotation)
{
	zassert_equal(radiant_act_dropper_ops.rotation(&fx.core, 4), 2);
	zassert_equal(radiant_act_dropper_ops.rotation(&fx.core, 12), 2);
	zassert_equal(radiant_act_dropper_ops.rotation(&fx.core, 5), 1);
	zassert_equal(radiant_act_dropper_ops.rotation(&fx.core, 0), 1);
}

ZTEST(dropper_kind, test_seatpost_data)
{
	uint8_t v[32];
	uint8_t p1[8];
	struct radiant_act_dropper_data d;
	uint8_t slot;
	int n;

	start(powered, NULL);
	slot = rider();
	(void)move_to(slot, 50);
	advance(100);
	n = radiant_act_dropper_data(&fx.core, v, sizeof(v));
	zassert_equal(n, RADIANT_ACT_DROPPER_DATA_LEN);
	zassert_ok(radiant_act_dropper_data_decode(v, (size_t)n, &d));
	radiant_act_page1(&fx.core, p1);
	zassert_equal(d.flags, 0);
	zassert_equal(d.position, p1[2]);
	zassert_equal(d.requested, 50);
	zassert_equal(d.status, p1[4]);
	zassert_equal(d.last_procedure, p1[5]);
	zassert_equal(d.basis, p1[6]);
	zassert_equal(d.height, 80 * 1700 / 100);
	zassert_equal(d.travel, 1700);
	zassert_equal(d.decision_reason, 0xFF);
	zassert_equal(radiant_act_dropper_data(&fx.core, v, 13), -EINVAL);
	d.flags = RADIANT_ACT_DROPPER_DATA_F_RECORDS;
	zassert_equal(radiant_act_dropper_data_encode(&d, v, sizeof(v)),
		      -EINVAL);
}

/* ── tests/vectors/ecomp/traces/actuator.json ───────────────────────────── */

ZTEST(dropper_kind, test_trace_powered)
{
	uint8_t raw[8];
	struct radiant_act_dropper_page1 p;
	struct radiant_act_proc *down, *up;
	static const uint8_t want[8] = { 0x01, 0x02, 0x1E, 0xFF, 0x00, 0x03,
					 0x00, 0xFF };
	uint8_t slot;

	start(powered, NULL);
	slot = rider();
	down = move_to(slot, 30);
	expect(down, ST(EXECUTING), R(NONE));
	advance(400);
	expect(down, ST(COMPLETED), ST(BASIS_MEASURED));
	page1(&p, raw);
	zassert_mem_equal(raw, want, 8);
	up = set_position(slot, 1);
	expect(up, ST(EXECUTING), R(NONE));
	advance(400);
	expect(up, ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(position(), 100);
	expect(move_to(slot, 120), ST(REJECTED), R(OUT_OF_RANGE));
	expect(rel(slot, 7, 0xFFFF), ST(REJECTED), R(INVALID_PARAMETER));
}

ZTEST(dropper_kind, test_trace_passive)
{
	uint8_t raw[8];
	struct radiant_act_dropper_page1 p;
	struct radiant_act_proc *timed, *targeted, *latched;
	static const uint8_t want[8] = { 0x01, 0x07, 0x50, 0xFF, 0x01, 0x02,
					 0x00, 0xFF };
	uint8_t slot;
	uint8_t d[4];

	start(passive, NULL);
	slot = rider();
	radiant_act_dropper_set_force(&fx.core, fx.now, -1);
	timed = rel(slot, REL(TIMED), 2);
	expect(timed, ST(EXECUTING), R(NONE));
	clear_events();
	advance(250);
	expect(timed, ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_true(position() >= 59 && position() <= 61);
	zassert_true(release_ended(d));
	radiant_act_dropper_set_force(&fx.core, fx.now, 1);
	targeted = rel(slot, REL(TARGETED), 0xFF50);
	expect(targeted, ST(EXECUTING), R(NONE));
	advance(200);
	expect(targeted, ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_true(position() >= 79 && position() <= 81);
	radiant_act_dropper_set_force(&fx.core, fx.now, 0);
	latched = rel(slot, REL(LATCHED), 0xFFFF);
	expect(latched, ST(EXECUTING), R(NONE));
	page1(&p, raw);
	zassert_mem_equal(raw, want, 8);
	advance(1000);
	expect(latched, ST(EXECUTING), R(NONE));
	clear_events();
	expect(hold(slot), ST(COMPLETED), 0);
	expect(latched, ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_true(release_ended(d));
	zassert_equal(fx.post.release, 0);
}

/* Review H3 (24.3): a release supersedes a powered move's target. */
ZTEST(dropper_kind, test_h3_release_clears_the_target)
{
	uint8_t slot;

	start(powered, NULL);
	slot = rider();
	expect(move_to(slot, 40), ST(EXECUTING), R(NONE));
	zassert_true(fx.post.has_target);
	expect(rel(slot, REL(LATCHED), 0xFFFF), ST(EXECUTING), R(NONE));
	zassert_false(fx.post.has_target);
}

static void not_simulated(void)
{
	fx.dc.simulated = false;
}

/* Review H3/M6 (24.2): a sensing post with no reading yet reads unknown
 * (0xFF, basis 3), refuses a target it cannot judge, and knows its
 * position from the first reading. */
ZTEST(dropper_kind, test_m6_unknown_until_measured)
{
	struct radiant_act_dropper_page1 p;
	uint8_t slot;

	start(passive, not_simulated);
	slot = rider();
	page1(&p, NULL);
	zassert_equal(p.position, 0xFF);
	zassert_equal(p.basis, 3);
	expect(rel(slot, REL(TARGETED), 0xFF32), ST(BLOCKED),
	       R(MEASUREMENT_STALE));
	radiant_act_dropper_measure(&fx.core, fx.now, 70);
	zassert_equal(position(), 70);
	expect(rel(slot, REL(TARGETED), 0xFF32), ST(EXECUTING), R(NONE));
}

/* Review M2 (9, 12.12): a critical battery ends a powered lowering; a
 * low one is a warning and the rider's lowering goes on (owner ruling 44,
 * which moved this from low to critical). */
ZTEST(dropper_kind, test_m2_low_battery_ends_a_lowering)
{
	struct radiant_act_proc *m;
	uint8_t slot;

	start(powered, NULL);
	slot = rider();
	radiant_act_set_battery(&fx.core, 90);
	m = move_to(slot, 20);
	expect(m, ST(EXECUTING), R(NONE));
	advance(50);
	radiant_act_set_battery(&fx.core, 5);
	expect(m, ST(EXECUTING), R(NONE));
	advance(50);
	radiant_act_set_battery(&fx.core, 4);
	expect(m, ST(FAILED), R(BATTERY));
}

/* Owner ruling 44: a low battery is a warning: the rider's powered move is
 * taken. A critical one refuses it, but a move to extended (the safe
 * state) passes. */
ZTEST(dropper_kind, test_r44_low_accepts_critical_refuses)
{
	uint8_t slot;

	start(powered, NULL);
	slot = rider();
	radiant_act_set_battery(&fx.core, 9);
	expect(move_to(slot, 20), ST(EXECUTING), R(NONE));
	advance(50);    /* away from extended */
	radiant_act_set_battery(&fx.core, 3);
	expect(move_to(slot, 50), ST(BLOCKED), R(BATTERY));
	expect(move_to(slot, 100), ST(EXECUTING), R(NONE));
}

/* Review L1 (9): a move to extended, the safe state, passes a fault; a
 * move elsewhere is blocked. */
ZTEST(dropper_kind, test_l1_move_to_extended_passes_a_fault)
{
	struct radiant_act_fault f = { .severity = 2, .part = 1, .failure = 1,
				       .maker_code = 0xFF };
	uint8_t slot;

	start(powered, NULL);
	slot = rider();
	expect(move_to(slot, 30), ST(EXECUTING), R(NONE));
	advance(2000);
	radiant_act_raise_fault(&fx.core, &f, true);
	expect(move_to(slot, 100), ST(EXECUTING), R(NONE));
	expect(move_to(slot, 50), ST(BLOCKED), R(FAULT));
}

/* Review L8: a targeted release the force holds at the far end settles
 * there and ends (OWNER-PENDING cause: condition met). */
ZTEST(dropper_kind, test_l8_targeted_release_held_at_the_end)
{
	uint8_t slot;
	uint8_t d[4];

	start(passive, NULL);
	slot = rider();
	radiant_act_dropper_set_force(&fx.core, fx.now, 1);
	clear_events();
	expect(rel(slot, REL(TARGETED), 0xFF32), ST(EXECUTING), R(NONE));
	advance(3000);
	zassert_is_null(radiant_act_dropper_release_proc(&fx.core));
	zassert_true(release_ended(d));
	zassert_equal(d[1], END(CONDITION));
}

/* Review L9 (24.3): a targeted or conditional argument's byte 2 is 0xFF. */
ZTEST(dropper_kind, test_l9_argument_byte_2)
{
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	expect(rel(slot, REL(TARGETED), 0x0032), ST(REJECTED),
	       R(INVALID_PARAMETER));
	expect(rel(slot, REL(CONDITIONAL), 0x0001), ST(REJECTED),
	       R(INVALID_PARAMETER));
}

/* Review M1 (12.12): the lock ends a release in flight. */
ZTEST(dropper_kind, test_m1_lock_ends_a_release)
{
	struct radiant_act_proc *r;
	uint8_t slot;

	start(passive, NULL);
	slot = rider();
	r = rel(slot, REL(LATCHED), 0xFFFF);
	expect(r, ST(EXECUTING), R(NONE));
	radiant_act_lock_now(&fx.core, RADIANT_ACT_LOCAL);
	expect(r, ST(FAILED), R(LOCKED));
}

/* The release in progress is referenced through the kind's hook
 * (radiant_act_kind_ops.proc_referenced, the model's
 * kind_proc_referenced): with nothing else in the core pointing at it and
 * every other pool entry busy and newer, a new procedure takes one of
 * those, never the release. */
ZTEST(dropper_kind, test_release_is_referenced_by_the_kind)
{
	static const uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	struct radiant_act_proc *r;
	struct radiant_act_proc *q;
	uint8_t slot;
	uint8_t ri;

	start(passive, NULL);
	slot = rider();
	r = rel(slot, REL(LATCHED), 0xFFFF);
	expect(r, ST(EXECUTING), R(NONE));
	ri = radiant_act_proc_index(&fx.core, r);
	zassert_true(radiant_act_proc_referenced(&fx.core, ri));
	/* the core's own references gone: the kind's is left */
	fx.core.motion = RADIANT_ACT_NO_PROC;
	fx.core.last_proc = RADIANT_ACT_NO_PROC;
	for (uint8_t s = 0; s < RADIANT_ACT_SLOTS; s++) {
		fx.core.slots[s].nresults = 0;
	}
	zassert_true(radiant_act_proc_referenced(&fx.core, ri),
		     "the release is the kind's");
	zassert_false(radiant_act_proc_referenced(&fx.core, RADIANT_ACT_PROCS));
	for (uint8_t i = 0; i < RADIANT_ACT_PROCS; i++) {
		if (i != ri) {
			fx.core.procs[i].used = true;
			fx.core.procs[i].state = ST(EXECUTING);
			fx.core.procs[i].serial = r->serial + 1u + i;
			zassert_false(radiant_act_proc_referenced(&fx.core, i));
		}
	}
	q = cmd(slot, request, sizeof(request));
	zassert_not_equal(q, r, "the pool took the release");
	zassert_equal(radiant_act_dropper_release_proc(&fx.core), r);
	expect(r, ST(EXECUTING), R(NONE));
	/* the stand-ins go again */
	for (uint8_t i = 0; i < RADIANT_ACT_PROCS; i++) {
		if (i != ri && &fx.core.procs[i] != q) {
			memset(&fx.core.procs[i], 0, sizeof(fx.core.procs[i]));
		}
	}
	/* ended, it is no longer the kind's */
	(void)hold(slot);
	zassert_is_null(radiant_act_dropper_release_proc(&fx.core));
	fx.core.motion = RADIANT_ACT_NO_PROC;
	fx.core.last_proc = RADIANT_ACT_NO_PROC;
	for (uint8_t s = 0; s < RADIANT_ACT_SLOTS; s++) {
		fx.core.slots[s].nresults = 0;
	}
	zassert_false(radiant_act_proc_referenced(&fx.core, ri));
}

/* Review d55671e7 08 (actuator 9): under the manufacturer's RETURN, a move
 * that supersedes the post's own return, and a STOP of that, go back to
 * the last settled height, never to the turnaround point. */
ZTEST(dropper_kind, test_d55671e7_08_return_carries_the_settled_height)
{
	uint8_t slot;

	start(powered, NULL);
	stop_override = RADIANT_ACT_STOP_RETURN;
	slot = rider();
	zassert_equal(position(), 100);
	(void)move_to(slot, 0);
	advance(300);
	expect(simple(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	zassert_equal(fx.post.target, 100);
	advance(50);
	(void)move_to(slot, 20);
	advance(50);
	expect(simple(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	zassert_true(fx.post.has_target);
	zassert_equal(fx.post.target, 100, "the last settled height");
	advance(5000);
	zassert_equal(position(), 100);
}

static const uint8_t STOPS[] = { RADIANT_ACT_OP_STOP, RADIANT_ACT_OP_CANCEL };

/* 9: a STOP that ends the fallback part way, on a powered post and on a passive one,
 * ends *at fallback* with it; T runs again when a controller is heard. */
ZTEST(dropper_kind, test_stop_ends_the_fallback_and_its_report)
{
	for (size_t i = 0; i < 2u * ARRAY_SIZE(STOPS); i++) {
		bool motor = i < ARRAY_SIZE(STOPS);
		struct radiant_act_dropper_page1 p;
		uint8_t slot, app;
		int at;

		start(motor ? powered : passive, after_t);
		slot = rider();
		app = pair(RADIANT_ACT_WINDOW_APP, 2);
		radiant_act_set_sensor(&fx.core, fx.now, 1);
		if (motor) {
			(void)move_to(slot, 0);
		} else {
			fx.post.position = 40.0;
			(void)keep_alive(slot, 0);
		}
		for (int k = 0; k < 1000 && !fx.core.at_fallback; k++) {
			advance(5);
		}
		advance(100);
		zassert_true(fx.core.at_fallback);
		expect(simple(app, STOPS[i % ARRAY_SIZE(STOPS)]), ST(COMPLETED),
		       ST(BASIS_MEASURED));
		zassert_is_null(radiant_act_motion(&fx.core));
		page1(&p, NULL);
		zassert_false(p.at_fallback);
		zassert_equal(p.release, RADIANT_ACT_DROPPER_HOLDING);
		at = p.position;
		zassert_true(at < 100);
		advance(20000);
		zassert_equal(position(), at, "nobody heard");
		zassert_false(fx.core.at_fallback);
		(void)keep_alive(slot, 0);
		advance(2100);
		zassert_true(fx.core.at_fallback);
	}
}

/* A post on its way to its fallback, extended; the app that pairs is stationary. */
static uint8_t falling(void (*kind)(void))
{
	uint8_t slot, app;

	start(kind, after_t);
	slot = rider();
	app = config_app();
	if (kind == powered) {
		(void)move_to(slot, 0);
	} else {
		fx.post.position = 40.0;
		(void)keep_alive(slot, 0);
	}
	for (int k = 0; k < 1000 && !fx.core.at_fallback; k++) {
		advance(5);
	}
	advance(100);
	zassert_true(fx.core.at_fallback);
	zassert_true(position() < 100);
	return app;
}

/* 9: an app's HOLD, the lock or an app's move elsewhere ends the fallback, and with it
 * *at fallback*. */
ZTEST(dropper_kind, test_commands_that_end_the_fallback_end_its_report)
{
	for (int i = 0; i < 2; i++) {
		void (*kind)(void) = i == 0 ? powered : passive;
		uint8_t app = falling(kind);
		uint8_t seq = fx.core.seq;

		expect(hold(app), ST(COMPLETED), ST(BASIS_MEASURED));
		zassert_false(fx.core.at_fallback, "HOLD");
		zassert_not_equal(fx.core.seq, seq);
		app = falling(kind);
		(void)simple(app, RADIANT_ACT_OP_LOCK);
		zassert_is_null(radiant_act_motion(&fx.core));
		zassert_false(fx.core.at_fallback, "LOCK");
		app = falling(kind);
		expect(set_position(app, 0), ST(EXECUTING), R(NONE));
		zassert_false(fx.core.at_fallback, "a move");
		app = falling(kind);
		expect(move_to(app, 60), ST(EXECUTING), R(NONE));
		zassert_false(fx.core.at_fallback, "a height");
		app = falling(kind);
		expect(rel(app, RADIANT_ACT_DROPPER_REL_LATCHED, 0xFFFF),
		       ST(EXECUTING), R(NONE));
		zassert_false(fx.core.at_fallback, "a release");
	}
}

/* A move to the fallback, a refused one and one that changes nothing keep it. */
ZTEST(dropper_kind, test_commands_that_keep_at_fallback)
{
	for (int i = 0; i < 2; i++) {
		uint8_t app = falling(i == 0 ? powered : passive);

		expect(set_position(app, 1), ST(EXECUTING), R(NONE));
		zassert_true(fx.core.at_fallback);
		expect(move_to(app, 100), ST(EXECUTING), R(NONE));
		zassert_true(fx.core.at_fallback);
		advance(3000);
		zassert_equal(position(), 100);
		expect(hold(app), ST(COMPLETED), ST(BASIS_ALREADY));
		(void)simple(app, RADIANT_ACT_OP_LOCK);
		expect(set_position(app, 0), ST(BLOCKED), R(LOCKED));
		(void)simple(app, RADIANT_ACT_OP_UNLOCK);
		zassert_true(fx.core.at_fallback);
		expect(set_position(app, 0), ST(EXECUTING), R(NONE));
		zassert_false(fx.core.at_fallback, "now it leaves");

		app = falling(i == 0 ? powered : passive);
		(void)set_position(app, 1);
		(void)simple(app, RADIANT_ACT_OP_STOP);
		zassert_false(fx.core.at_fallback, "stopped on its way there");
	}
}

/* 16.6: a link lost while teach is open starts no move and no release until it ends. */
ZTEST(dropper_kind, test_the_fallback_waits_for_teach)
{
	for (int i = 0; i < 2; i++) {
		uint8_t slot;
		int at;

		start(i == 0 ? powered : passive, after_t);
		slot = rider();
		if (i == 0) {
			(void)move_to(slot, 40);
			advance(1000);
		} else {
			fx.post.position = 40.0;
			(void)keep_alive(slot, 0);
		}
		at = position();
		zassert_equal(at, 40);
		radiant_act_local_teach(&fx.core, fx.now, 0);
		advance(29000);
		zassert_true(fx.core.teach);
		zassert_equal(position(), at);
		zassert_is_null(radiant_act_motion(&fx.core));
		zassert_false(fx.core.at_fallback);
		advance(4000);
		zassert_false(fx.core.teach);
		zassert_true(fx.core.at_fallback);
		zassert_equal(position(), 100);
	}
}

/* No STOP ends *at fallback* under a critical battery, so none ends the fallback. */
ZTEST(dropper_kind, test_stop_at_critical_lets_the_fallback_finish)
{
	uint8_t app;

	start(powered, after_t);
	(void)move_to(rider(), 0);
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	advance(2100);
	zassert_true(fx.core.at_fallback);
	zassert_true(position() < 100);
	radiant_act_set_battery(&fx.core, 3);
	expect(simple(app, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	advance(1000);
	zassert_equal(position(), 100);
	zassert_true(fx.core.at_fallback);
}

/* Nor does a HOLD, the lock or a release (owner ruling 2026-12-27): the post ends at its
 * fallback, locked if it was a LOCK. A maker's KEEP stops it, for a HOLD as for a STOP. */
ZTEST(dropper_kind, test_no_command_ends_the_fallback_at_critical)
{
	for (int i = 0; i < 7; i++) {
		uint8_t app = falling(powered);
		uint8_t slot = i % 2 == 0 ? app : 0;    /* the app, or the rider */

		radiant_act_set_battery(&fx.core, 3);
		if (i == 6) {
			int at = position();

			stop_override = RADIANT_ACT_STOP_KEEP;
			expect(hold(app), ST(COMPLETED), ST(BASIS_MEASURED));
			stop_override = -1;
			advance(1000);
			zassert_equal(position(), at, "the maker's choice");
			break;
		}
		if (i < 2) {
			expect(hold(slot), ST(COMPLETED), ST(BASIS_MEASURED));
		} else if (i < 4) {
			expect(simple(slot, RADIANT_ACT_OP_LOCK), ST(COMPLETED),
			       ST(BASIS_MEASURED));
			zassert_true(fx.core.locked);
		} else if (i == 4) {
			expect(rel(slot, RADIANT_ACT_DROPPER_REL_LATCHED, 0xFFFF),
			       ST(BLOCKED), R(BATTERY));
		} else {
			expect(input(slot, 1, 1), ST(BLOCKED), R(BATTERY));
		}
		zassert_not_null(radiant_act_motion(&fx.core), "case %d", i);
		zassert_true(position() < 100);
		advance(1000);
		zassert_equal(position(), 100, "case %d", i);
		zassert_true(fx.core.at_fallback);
		zassert_equal(fx.core.locked, i == 2 || i == 3);
		zassert_equal(fx.post.release, RADIANT_ACT_DROPPER_HOLDING);
	}
}

/* A passive post's release has no motor to finish with: a HOLD and the lock end it at a
 * critical battery too, as a STOP does. */
ZTEST(dropper_kind, test_a_passive_release_ends_at_critical)
{
	static const uint8_t ops[] = { RADIANT_ACT_OP_STOP, RADIANT_ACT_OP_HOLD,
				       RADIANT_ACT_OP_LOCK };

	for (size_t i = 0; i < ARRAY_SIZE(ops); i++) {
		uint8_t app = falling(passive);

		radiant_act_set_battery(&fx.core, 3);
		expect(simple(app, ops[i]), ST(COMPLETED), ST(BASIS_MEASURED));
		zassert_is_null(radiant_act_motion(&fx.core));
		zassert_equal(fx.post.release, RADIANT_ACT_DROPPER_HOLDING);
	}
}

/* 16.6: a STOP in teach starts no move, whatever the maker chose, and ends the one
 * that an earlier STOP started. */
ZTEST(dropper_kind, test_stop_in_teach_starts_no_move)
{
	static const int8_t policies[] = { RADIANT_ACT_STOP_RETURN,
					   RADIANT_ACT_STOP_FINISH_RETURN, -1 };

	for (size_t i = 0; i < ARRAY_SIZE(policies); i++) {
		uint8_t slot;
		int at;

		start(powered, NULL);
		slot = rider();
		(void)move_to(slot, 0);
		advance(100);
		if (policies[i] < 0) {
			stop_override = RADIANT_ACT_STOP_RETURN;
			(void)simple(slot, RADIANT_ACT_OP_STOP);
			zassert_not_null(radiant_act_motion(&fx.core));
		}
		stop_override = policies[i];
		radiant_act_local_teach(&fx.core, fx.now, 0);
		expect(simple(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED),
		       ST(BASIS_MEASURED));
		zassert_is_null(radiant_act_motion(&fx.core));
		at = position();
		zassert_true(at > 0 && at < 100);
		advance(3000);
		zassert_equal(position(), at);
	}
}

static void decode_all(const uint8_t page[8], const uint8_t *data, size_t len)
{
	uint8_t type;
	uint8_t release;
	uint16_t travel;
	uint16_t most;

	ACT_RX_PAGE(page, radiant_act_dropper_page1, radiant_act_dropper_page1_decode,
		    radiant_act_dropper_page1_encode);
	ACT_RX_PAGE(page, radiant_act_dropper_page2, radiant_act_dropper_page2_decode,
		    radiant_act_dropper_page2_encode);
	ACT_RX_ARGS(page, radiant_act_dropper_decl16_decode, radiant_act_dropper_decl16_encode,
		    (&type, &release, &travel, &most), (type, release, travel, most));
	ACT_RX_DATA(data, len, 0, radiant_act_dropper_data, radiant_act_dropper_data_decode,
		    radiant_act_dropper_data_encode);
}

ZTEST(dropper_kind, test_arbitrary_pages_to_the_decoders)
{
	act_rx_decode(decode_all);
}

/* Arbitrary frames and arbitrary commands (act_rx_sweep.h). */
ZTEST(dropper_kind, test_arbitrary_input)
{
	start(powered, NULL);
	act_rx_sweep(&fx.core, &fx.now, 6000u, NULL);
	start(passive, NULL);
	act_rx_sweep(&fx.core, &fx.now, 6000u, NULL);
}

ZTEST_SUITE(dropper_kind, NULL, NULL, NULL, no_override, NULL);
