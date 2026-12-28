/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The active aero element (radiant_act_aero.c) on the component core:
 * docs/radiant-future-components.md section 4 case by case, its reference
 * devices 3 (the two-position helmet vent) and 4 (the continuous panel) of
 * section 6, the scenarios of tests/vectors/ecomp/traces/aero.json step for
 * step (their bytes where a trace gives them and they do not depend on the
 * pairing path), and the sample automation.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_aero.h>
#include "../../act_rx_sweep.h"

#define ST(x) RADIANT_ACT_##x
#define R(x)  RADIANT_ACT_R_##x
#define LK(x) RADIANT_ACT_AERO_LOCK_##x

struct fx {
	struct radiant_act_core core;
	struct radiant_act_aero aero;
	struct radiant_act_aero_config ac;
	struct radiant_act_config cfg;
	int64_t now;
	uint32_t rng;
};

static struct fx fx;

/* The manufacturer's STOP policy (radiant_act_stop_policy, owner ruling
 * 2026-12-19): -1 takes the kind's default, as the core's weak one does;
 * the parity and vector suites of this binary never set it. */
static int stop_override = -1;
/* start() counts an estimated element referenced, as these cases did before
 * the cold-boot follow-up (2026-12-19), unless this is set: the cases of
 * the first boot itself set it. */
static bool cold_boot;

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

/* Section 6 device 3 (tools/ec_reference.py aero-helmet-vent). */
static void vent(void)
{
	fx.ac.npositions = 2;
	fx.ac.positions[0].semantic = RADIANT_ACT_AERO_SEM_CLOSED;
	fx.ac.positions[0].position = 0;
	fx.ac.positions[1].semantic = RADIANT_ACT_AERO_SEM_OPEN;
	fx.ac.positions[1].position = 100;
	fx.ac.feedback = RADIANT_ACT_AERO_FEEDBACK_NONE;
	fx.ac.fallback_position = 100;
	fx.ac.lock_position = 100;
	fx.ac.element_type = RADIANT_ACT_AERO_TYPE_VENT;
	fx.ac.home_to_full_ms = 500;
	fx.ac.full_to_home_ms = 500;
}

/* Section 6 device 4 (aero-panel). */
static void panel(void)
{
	fx.ac.feedback = RADIANT_ACT_AERO_FEEDBACK_MEASURED;
	fx.ac.resolution = 1;
	fx.ac.home_to_full_ms = 1000;
	fx.ac.full_to_home_ms = 500;
	fx.ac.element_type = RADIANT_ACT_AERO_TYPE_FAIRING;
	fx.ac.input_records = true;
	fx.ac.fallback_position = 0;
	fx.ac.lock_position = 0;
}

/* The model's default element (continuous at 5 %, estimated). */
static void plain(void)
{
}

static void start(void (*kind)(void), void (*tweak)(void))
{
	memset(&fx, 0, sizeof(fx));
	stop_override = -1;
	fx.rng = 0x2468ACE1u;
	fx.now = 1000;
	radiant_act_aero_config_defaults(&fx.ac);
	radiant_act_config_defaults(&fx.cfg, RADIANT_ACT_KIND_AERO);
	kind();
	radiant_act_aero_configure(&fx.ac, &fx.cfg);
	if (tweak != NULL) {
		tweak();
	}
	radiant_act_aero_init(&fx.aero, &fx.ac);
	if (!cold_boot) {
		fx.aero.no_reference = false;
	}
	cold_boot = false;
	zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg, &radiant_act_aero_ops,
					 &fx.aero, &IO, fx.now));
}

static void advance(int64_t ms)
{
	int64_t end = fx.now + ms;

	while (fx.now < end) {
		fx.now += (end - fx.now) < 5 ? (end - fx.now) : 5;
		radiant_act_advance(&fx.core, fx.now);
	}
}

/* A BLE controller paired in a window (remote: the rider; app: the
 * configuration app), its session started. */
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

static struct radiant_act_proc *cmd(uint8_t slot, const uint8_t *body,
				    size_t len)
{
	uint8_t cp;
	struct radiant_act_proc *p = radiant_act_ble_command(
		&fx.core, fx.now, slot, body, len, &cp);

	zassert_not_null(p, "no procedure (CP %u)", cp);
	return p;
}

static struct radiant_act_proc *move_to(uint8_t slot, uint8_t pct)
{
	uint8_t b[3];
	size_t n = radiant_act_aero_move_to_body(pct, 0xFF, b);

	return cmd(slot, b, n);
}

static struct radiant_act_proc *set_position(uint8_t slot, uint8_t sem)
{
	uint8_t b[3];
	size_t n = radiant_act_aero_set_position_body(sem, 0xFF, b);

	return cmd(slot, b, n);
}

static struct radiant_act_proc *op(uint8_t slot, uint8_t opcode)
{
	return cmd(slot, &opcode, 1);
}

static void set_param(uint8_t slot, uint8_t pid, uint16_t v, uint8_t len)
{
	uint8_t b[4] = { RADIANT_ACT_OP_SET_PARAMETER, pid, (uint8_t)v,
			 (uint8_t)(v >> 8) };
	struct radiant_act_proc *p = cmd(slot, b, 2u + len);

	zassert_equal(p->state, ST(COMPLETED), "set %u: state %u reason %u", pid,
		      p->state, p->reason);
}

static void expect(const struct radiant_act_proc *p, uint8_t state,
		   uint8_t reason)
{
	zassert_equal(p->state, state, "state %u (reason %u), want %u", p->state,
		      p->reason, state);
	zassert_equal(p->reason, reason, "reason %u, want %u", p->reason, reason);
}

static struct radiant_act_aero_page1 page1(void)
{
	struct radiant_act_aero_page1 p;

	radiant_act_aero_page1_now(&fx.core, &p);
	return p;
}

static int events(uint8_t code)
{
	int n = 0;

	for (uint8_t i = 0; i < fx.core.ring_n; i++) {
		const uint8_t *e = fx.core.ring[(fx.core.ring_head + i) %
						RADIANT_ACT_EVENT_RING];

		n += e[3] == code;
	}
	return n;
}

static void record(uint8_t quantity, struct radiant_act_record *r)
{
	for (uint8_t i = 0; i < fx.aero.ninputs; i++) {
		if (fx.aero.inputs[i].quantity == quantity) {
			radiant_act_aero_record_now(&fx.core, i, r);
			return;
		}
	}
	zassert_unreachable("no input %u", quantity);
}

static void declaration(uint8_t id, uint8_t entry, uint8_t out[8])
{
	for (uint8_t i = 0; i < 64; i++) {
		if (!radiant_act_declaration(&fx.core, i, out)) {
			break;
		}
		if (out[1] == id && (id != RADIANT_ACT_AERO_DECL_POSITION ||
				     out[2] == entry)) {
			return;
		}
	}
	zassert_unreachable("no declaration %u", id);
}

static void hex_is(const uint8_t *got, const char *want, size_t n)
{
	static const char h[] = "0123456789ABCDEF";

	for (size_t i = 0; i < n; i++) {
		zassert_true(want[2 * i] == h[got[i] >> 4] &&
				     want[2 * i + 1] == h[got[i] & 15],
			     "byte %u differs from %s", (unsigned int)i, want);
	}
}

/* ── Device 3: the helmet vent ──────────────────────────────────────────── */

/* traces/aero.json "device 3: the vent is open loop with two discrete
 * positions" */
ZTEST(aero_kind, test_device3_discrete_open_loop)
{
	uint8_t slot;
	uint8_t d[8];
	uint8_t v[RADIANT_ACT_AERO_DATA_MAX];
	struct radiant_act_proc *close;
	struct radiant_act_aero_page1 p;

	start(vent, NULL);
	declaration(16, 0, d);
	hex_is(d, "39100190026464FF", 8);
	declaration(19, 0, d);
	hex_is(d, "391300020004FFFF", 8);
	declaration(19, 1, d);
	hex_is(d, "391301026403FFFF", 8);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	expect(move_to(slot, 50), ST(REJECTED), R(OUT_OF_RANGE));
	zassert_equal(page1().position, 100);
	close = set_position(slot, RADIANT_ACT_AERO_SEM_CLOSED);
	expect(close, ST(EXECUTING), R(NONE));
	p = page1();
	zassert_equal(p.requested, 0);
	zassert_true(p.moving);
	zassert_equal(p.basis, ST(BASIS_ASSUMED));
	advance(600);
	expect(close, ST(COMPLETED), ST(BASIS_ASSUMED));
	p = page1();
	zassert_equal(p.position, 0);
	zassert_false(p.moving);
	zassert_equal(p.last_state, ST(COMPLETED));
	zassert_equal(radiant_act_aero_data(&fx.core, v, sizeof(v)), 8);
	hex_is(v, "010000FF000218FF", 8);
	expect(set_position(slot, RADIANT_ACT_AERO_SEM_DEPLOYED), ST(REJECTED),
	       R(OUT_OF_RANGE));
}

/* "a page 70 request for one lost entry of the position list" */
ZTEST(aero_kind, test_page70_one_position_entry)
{
	const struct radiant_act_p70 req = {
		.command_type = RADIANT_ACT_REQ_DATA_PAGE, .serial = 0xFFFF,
		.descriptor_1 = 19, .descriptor_2 = 1, .times = 1,
		.page = RADIANT_ACT_PAGE_DECLARATION,
	};
	uint8_t page[8];
	int entry1 = 0;
	int entry0 = 0;

	start(vent, NULL);
	zassert_ok(radiant_act_p70_encode(&req, page));
	(void)radiant_act_radiant_receive(&fx.core, fx.now, page, 8);
	for (int i = 0; i < 12; i++) {
		struct radiant_act_tx tx;

		radiant_act_radiant_message(&fx.core, fx.now, &tx);
		if (tx.packets[0][0] == 57 && tx.packets[0][1] == 19) {
			if (tx.packets[0][2] == 1) {
				hex_is(tx.packets[0], "391301026403FFFF", 8);
				entry1++;
			} else {
				entry0++;
			}
		}
		fx.now += 125;
	}
	zassert_equal(entry1, 1);
	zassert_equal(entry0, 0);
}

/* "the lock: the vent locks open (assumed, not verified) and blocks
 * motion" */
ZTEST(aero_kind, test_device3_lock_not_verified)
{
	uint8_t slot;
	struct radiant_act_proc *lock;
	struct radiant_act_aero_page1 p;
	int before;

	start(vent, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)set_position(slot, RADIANT_ACT_AERO_SEM_CLOSED);
	advance(600);
	before = events(RADIANT_ACT_EV_LOCK_CHANGED);
	lock = op(slot, RADIANT_ACT_OP_LOCK);
	expect(lock, ST(EXECUTING), R(NONE));
	zassert_equal(events(RADIANT_ACT_EV_LOCK_CHANGED), before + 1);
	zassert_equal(page1().lock, LK(MOVING));
	zassert_true(fx.core.locked);
	advance(600);
	expect(lock, ST(COMPLETED), ST(BASIS_ASSUMED));
	p = page1();
	zassert_equal(p.lock, LK(NOT_VERIFIED));
	zassert_equal(p.position, 100);
	zassert_equal(radiant_act_aero_lock_state(&fx.aero), LK(NOT_VERIFIED));
	expect(set_position(slot, RADIANT_ACT_AERO_SEM_CLOSED), ST(BLOCKED),
	       R(LOCKED));
	/* LOCK again: already */
	expect(op(slot, RADIANT_ACT_OP_LOCK), ST(COMPLETED), ST(BASIS_ALREADY));
}

/* "the lock across a power cycle: the element re-locks at restart, the
 * session is new" */
ZTEST(aero_kind, test_lock_across_power_cycle)
{
	static const uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	uint8_t slot;
	uint8_t app;
	uint32_t sid;
	struct radiant_act_proc *p;

	start(vent, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)op(slot, RADIANT_ACT_OP_LOCK);
	advance(100);
	zassert_true(fx.core.locked);
	sid = fx.core.session_id;
	radiant_act_power_loss(&fx.core, fx.now, 0);
	zassert_true(fx.core.locked);
	zassert_equal(fx.aero.lock, LK(NOT_VERIFIED), "open loop: not verified");
	zassert_not_equal(fx.core.session_id, sid);
	zassert_equal(events(RADIANT_ACT_EV_SESSION_STARTED), 1);
	expect(set_position(slot, RADIANT_ACT_AERO_SEM_CLOSED), ST(REJECTED),
	       R(STALE_SESSION));
	p = cmd(slot, request, sizeof(request));
	expect(p, ST(COMPLETED), ST(BASIS_MEASURED));
	expect(set_position(slot, RADIANT_ACT_AERO_SEM_CLOSED), ST(BLOCKED),
	       R(LOCKED));
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	expect(op(app, RADIANT_ACT_OP_UNLOCK), ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_false(fx.core.locked);
	zassert_equal(fx.aero.lock, LK(UNLOCKED));
	expect(set_position(slot, RADIANT_ACT_AERO_SEM_CLOSED), ST(EXECUTING),
	       R(NONE));
}

/* 4.5: power loss is mechanical; a locked element returns to its lock
 * position at restart, then reports verified or not. */
ZTEST(aero_kind, test_restart_relock_after_the_mechanism_moved)
{
	static void (*const moved)(void);

	ARG_UNUSED(moved);
	start(plain, NULL);
	fx.aero.cfg.lock_position = 50;
	fx.aero.cfg.power_loss_moves_to = 0;
	radiant_act_aero_lock_local(&fx.core, fx.now);
	advance(1000);
	zassert_equal(fx.aero.lock, LK(VERIFIED), "estimated, referenced");
	zassert_equal(page1().position, 50);
	radiant_act_power_loss(&fx.core, fx.now, 0);
	zassert_equal(page1().position, 0, "the mechanism went home");
	zassert_equal(fx.aero.lock, LK(MOVING));
	zassert_equal(page1().lock, LK(MOVING));
	advance(1000);
	zassert_equal(page1().position, 50);
	zassert_equal(fx.aero.lock, LK(NOT_VERIFIED),
		      "estimated, no reference since the restart");
	zassert_equal(page1().basis, ST(BASIS_ASSUMED));
}

/* ── Device 4: the panel ────────────────────────────────────────────────── */

/* "restart with a procedure outstanding: it is gone" */
ZTEST(aero_kind, test_restart_with_a_procedure_outstanding)
{
	uint8_t slot;
	struct radiant_act_proc *go;
	struct radiant_act_aero_page1 p;

	start(panel, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	go = move_to(slot, 100);
	expect(go, ST(EXECUTING), R(NONE));
	advance(300);
	radiant_act_power_loss(&fx.core, fx.now, 0);
	p = page1();
	zassert_false(p.moving);
	zassert_false(p.request_present);
	zassert_equal(p.last_state, 15);
	zassert_equal(radiant_act_motion(&fx.core), NULL);
	advance(1000);
	zassert_true(p.position >= 25 && p.position <= 35, "%u", p.position);
	zassert_equal(page1().position, p.position, "nothing moves it");
}

/* "device 4: measured position and asymmetric motion times" */
ZTEST(aero_kind, test_device4_asymmetric_motion_times)
{
	uint8_t slot;
	uint8_t d[8];
	struct radiant_act_proc *up;
	struct radiant_act_proc *down;
	struct radiant_act_aero_page1 p;

	start(panel, NULL);
	declaration(18, 0, d);
	hex_is(d, "3912E803F401FFFF", 8);
	zassert_true(fx.cfg.features & RADIANT_ACT_FB_POSITION_SENSING);
	zassert_true(fx.cfg.features & RADIANT_ACT_AERO_FB_INPUT_RECORDS);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	up = move_to(slot, 100);
	expect(up, ST(EXECUTING), R(NONE));
	zassert_equal(up->remaining, 1);
	advance(600);
	expect(up, ST(EXECUTING), R(NONE));
	p = page1();
	zassert_true(p.position >= 55 && p.position <= 65, "%u", p.position);
	zassert_equal(p.basis, ST(BASIS_MEASURED));
	zassert_true(p.moving);
	advance(500);
	expect(up, ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(page1().position, 100);
	down = move_to(slot, 0);
	advance(600);
	expect(down, ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(page1().position, 0);
	expect(move_to(slot, 37), ST(EXECUTING), R(NONE));
	zassert_equal(fx.aero.target, 37, "1 %% resolution");
}

/* "supersession during a running change" */
ZTEST(aero_kind, test_supersession)
{
	uint8_t slot;
	struct radiant_act_proc *a;
	struct radiant_act_proc *b;

	start(panel, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	a = move_to(slot, 100);
	advance(400);
	b = move_to(slot, 20);
	expect(b, ST(EXECUTING), R(NONE));
	expect(a, ST(SUPERSEDED), R(NONE));
	advance(400);
	expect(b, ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(page1().position, 20);
}

/* "packet loss: a lost cancel ... still cancels" (the retransmit is the
 * core's). Owner ruling 2026-12-19 (actuator 9): CANCEL never leaves the
 * element part way; the aero default goes back to where the move began. */
ZTEST(aero_kind, test_cancel_returns_to_the_start)
{
	uint8_t slot;
	struct radiant_act_proc *go;
	struct radiant_act_proc *m;
	uint8_t at;

	start(panel, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	go = move_to(slot, 100);
	advance(300);
	at = page1().position;
	zassert_true(at >= 25 && at <= 35, "%u", at);
	expect(op(slot, RADIANT_ACT_OP_CANCEL), ST(COMPLETED), ST(BASIS_MEASURED));
	expect(go, ST(CANCELLED), R(NONE));
	m = radiant_act_motion(&fx.core);
	zassert_not_null(m, "the element's own return");
	zassert_equal(m->slot, RADIANT_ACT_COMPONENT);
	zassert_true(fx.aero.has_target);
	zassert_equal(fx.aero.target, 0);
	advance(500);
	zassert_equal(page1().position, 0);
	zassert_false(fx.aero.has_target);
	zassert_is_null(radiant_act_motion(&fx.core));
	/* a STOP of the return itself: the return finishes */
	go = move_to(slot, 100);
	advance(300);
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	advance(20);
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_true(fx.aero.has_target, "the return goes on");
	advance(500);
	zassert_equal(page1().position, 0);
}

/* The manufacturer's KEEP (radiant_act_stop_policy): the element stops
 * where it is, as before the ruling. */
ZTEST(aero_kind, test_stop_policy_keep_stops_where_it_is)
{
	uint8_t slot;
	struct radiant_act_proc *go;
	uint8_t at;

	start(panel, NULL);
	stop_override = RADIANT_ACT_STOP_KEEP;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	go = move_to(slot, 100);
	advance(300);
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	expect(go, ST(CANCELLED), R(NONE));
	zassert_false(fx.aero.has_target);
	zassert_is_null(radiant_act_motion(&fx.core));
	at = page1().position;
	advance(500);
	zassert_equal(page1().position, at);
}

/* The manufacturer's FINISH_RETURN: on to the target, then back. */
ZTEST(aero_kind, test_stop_policy_finish_then_return)
{
	uint8_t slot;
	struct radiant_act_proc *go;

	start(panel, NULL);
	stop_override = RADIANT_ACT_STOP_FINISH_RETURN;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	go = move_to(slot, 100);
	advance(300);
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	expect(go, ST(CANCELLED), R(NONE));
	zassert_equal(fx.aero.target, 100);
	advance(650);
	zassert_true(page1().position >= 90, "%u", page1().position);
	advance(1000);
	zassert_equal(page1().position, 0);
	zassert_is_null(radiant_act_motion(&fx.core));
}

/* A STOP meets the lock motion: by default it finishes (no element left
 * *moving to lock position* with nothing moving, 4.5). */
ZTEST(aero_kind, test_stop_during_the_lock_motion_finishes)
{
	uint8_t slot;
	struct radiant_act_proc *lock;

	start(plain, NULL);
	fx.aero.cfg.lock_position = 100;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	lock = op(slot, RADIANT_ACT_OP_LOCK);
	advance(200);
	zassert_equal(fx.aero.lock, LK(MOVING));
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	expect(lock, ST(EXECUTING), R(NONE));
	advance(2000);
	zassert_equal(page1().position, 100);
	zassert_equal(fx.aero.lock, LK(VERIFIED));
	zassert_equal(lock->state, ST(COMPLETED));
	zassert_true(fx.core.locked);
}

/* A manufacturer's KEEP on the lock motion gives the lock up: unlocked,
 * never a lock state stuck at *moving* (owner ruling 2026-12-19). */
ZTEST(aero_kind, test_stop_policy_keep_unlocks_the_lock_motion)
{
	uint8_t slot;
	struct radiant_act_proc *lock;
	uint8_t at;

	start(plain, NULL);
	stop_override = RADIANT_ACT_STOP_KEEP;
	fx.aero.cfg.lock_position = 100;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	lock = op(slot, RADIANT_ACT_OP_LOCK);
	advance(200);
	expect(op(slot, RADIANT_ACT_OP_CANCEL), ST(COMPLETED), ST(BASIS_MEASURED));
	expect(lock, ST(CANCELLED), R(NONE));
	zassert_false(fx.core.locked);
	zassert_equal(fx.aero.lock, LK(UNLOCKED));
	zassert_equal(page1().lock, LK(UNLOCKED));
	at = page1().position;
	advance(2000);
	zassert_equal(page1().position, at);
	zassert_equal(fx.aero.lock, LK(UNLOCKED));
}

/* "device 4: automatic mode on input records, its own sensor and a bound
 * speed sensor" */
ZTEST(aero_kind, test_device4_automation_on_input_records)
{
	static const uint8_t automatic[] = { RADIANT_ACT_OP_SET_MODE, 1 };
	uint8_t slot;
	uint8_t v[RADIANT_ACT_AERO_DATA_MAX];
	struct radiant_act_record r;
	struct radiant_act_aero_page1 p;
	struct radiant_act_aero_data d;
	uint8_t page[8];
	int n;
	int seen1 = 0;
	int seen4 = 0;

	start(panel, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	set_param(pair(RADIANT_ACT_WINDOW_APP, 2), RADIANT_ACT_P_LISTEN_TIMEOUT,
		  500, 2);
	expect(cmd(slot, automatic, sizeof(automatic)), ST(COMPLETED),
	       ST(BASIS_MEASURED));
	zassert_equal(fx.core.mode, ST(MODE_AUTOMATIC));
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 80,
						 RADIANT_ACT_AERO_DR_SPEED, -1),
		      "4.6 rule 4: no move until the inputs are fresh");
	zassert_true(radiant_act_aero_hear_input(&fx.core, fx.now, 1, 1250,
						 RADIANT_ACT_AERO_SRC_HEARD, 40,
						 true));
	zassert_true(radiant_act_aero_hear_input(&fx.core, fx.now, 4, 120,
						 RADIANT_ACT_AERO_SRC_OWN, 0, true));
	n = events(RADIANT_ACT_EV_AUTOMATIC_CHANGE);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 80,
						RADIANT_ACT_AERO_DR_SPEED, 1));
	zassert_equal(events(RADIANT_ACT_EV_AUTOMATIC_CHANGE), n + 1);
	p = page1();
	zassert_equal(p.mode, ST(MODE_AUTOMATIC));
	zassert_equal(p.requested, 80);
	zassert_equal(p.decision_reason, RADIANT_ACT_AERO_DR_SPEED);
	record(1, &r);
	radiant_act_record_encode(2, &r, page);
	hex_is(page, "0201E204F42800", 7);
	record(4, &r);
	radiant_act_record_encode(2, &r, page);
	hex_is(page, "02047800700000", 7);
	/* page 2 rotates through both inputs */
	for (int i = 0; i < 64; i++) {   /* past the event and declaration pages */
		struct radiant_act_tx tx;

		radiant_act_radiant_message(&fx.core, fx.now, &tx);
		if (tx.packets[0][0] == 2) {
			seen1 += tx.packets[0][1] == 1;
			seen4 += tx.packets[0][1] == 4;
		}
		advance(50);
	}
	zassert_true(seen1 > 0 && seen4 > 0, "%d %d", seen1, seen4);
	n = radiant_act_aero_data(&fx.core, v, sizeof(v));
	zassert_ok(radiant_act_aero_data_decode(v, (size_t)n, &d));
	zassert_equal(d.flags, 3);
	zassert_equal(d.decision_reason, RADIANT_ACT_AERO_DR_SPEED);
	zassert_equal(d.nrecords, 2);
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 20,
						 RADIANT_ACT_AERO_DR_SPEED, -1),
		      "4.6 rule 3: the minimum dwell");
	n = events(RADIANT_ACT_EV_OVERRIDE_STARTED);
	expect(move_to(slot, 40), ST(EXECUTING), R(NONE));
	zassert_equal(events(RADIANT_ACT_EV_OVERRIDE_STARTED), n + 1,
		      "4.6 rule 2: the rider wins");
	zassert_equal(fx.core.mode, ST(MODE_MANUAL));
}

/* "a relayed measurement whose source goes quiet: the age grows, it goes
 * stale, the element falls back" */
ZTEST(aero_kind, test_stale_input_falls_back)
{
	static const uint8_t automatic[] = { RADIANT_ACT_OP_SET_MODE, 1 };
	uint8_t slot;
	struct radiant_act_record r;
	uint8_t page[8];
	int fallbacks;

	start(panel, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	set_param(pair(RADIANT_ACT_WINDOW_APP, 2), RADIANT_ACT_AERO_P_MIN_DWELL,
		  0, 2);
	(void)cmd(slot, automatic, sizeof(automatic));
	zassert_true(radiant_act_aero_hear_input(&fx.core, fx.now, 1, 1250, 1,
						 300, true));
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 60,
						RADIANT_ACT_AERO_DR_SPEED, 1));
	advance(1000);
	record(1, &r);
	zassert_equal(r.validity, 0);
	zassert_equal(r.age_ms, 1300);
	zassert_equal(page1().position, 60);
	fallbacks = events(RADIANT_ACT_EV_FALLBACK);
	advance(1000);
	zassert_equal(events(RADIANT_ACT_EV_FALLBACK), fallbacks + 1);
	zassert_equal(fx.core.decision_reason, RADIANT_ACT_AERO_DR_INPUT_LOST);
	zassert_equal(page1().decision_reason, RADIANT_ACT_AERO_DR_INPUT_LOST);
	record(1, &r);
	zassert_equal(r.validity, 2);
	zassert_equal(r.value, 1250);
	zassert_true(r.age_ms >= 2001 && r.age_ms <= 2400, "%u", r.age_ms);
	radiant_act_record_encode(2, &r, page);
	hex_is(page, "0201E204F6FC08", 7);
	advance(1000);
	zassert_equal(page1().position, 0, "at its fallback position");
	record(1, &r);
	zassert_true(r.age_ms >= 3001 && r.age_ms <= 3400, "%u", r.age_ms);
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 60,
						 RADIANT_ACT_AERO_DR_SPEED, -1));
	zassert_true(radiant_act_aero_hear_input(&fx.core, fx.now, 1, 1300, 1,
						 20, true));
	record(1, &r);
	zassert_equal(r.validity, 0);
	zassert_equal(r.age_ms, 20);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 60,
						RADIANT_ACT_AERO_DR_SPEED, -1));
}

/* ── The lock (4.5) ─────────────────────────────────────────────────────── */

/* OWNER-PENDING (RADIANT_ACT_AERO_UNLOCK_DURING_LOCK_MOTION, CANCEL):
 * UNLOCK during the lock motion cancels it and the state is Unlocked. */
ZTEST(aero_kind, test_unlock_during_the_lock_motion)
{
	uint8_t slot;
	uint8_t app;
	struct radiant_act_proc *lock;
	uint8_t at;

	start(plain, NULL);
	fx.aero.cfg.lock_position = 100;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	lock = op(slot, RADIANT_ACT_OP_LOCK);
	expect(lock, ST(EXECUTING), R(NONE));
	advance(200);
	zassert_equal(fx.aero.lock, LK(MOVING));
	expect(op(app, RADIANT_ACT_OP_UNLOCK), ST(COMPLETED), ST(BASIS_MEASURED));
#if RADIANT_ACT_AERO_UNLOCK_DURING_LOCK_MOTION == RADIANT_ACT_AERO_UNLOCK_CANCEL
	expect(lock, ST(CANCELLED), R(NONE));
	zassert_false(fx.core.locked);
	zassert_equal(fx.aero.lock, LK(UNLOCKED));
	at = page1().position;
	advance(2000);
	zassert_equal(page1().position, at, "the lock motion stopped");
	zassert_equal(fx.aero.lock, LK(UNLOCKED), "never locked, verified");
#else
	ARG_UNUSED(at);
#endif
}

/* The element's own lock control runs the lock motion (the model's
 * Aero.lock_now). */
ZTEST(aero_kind, test_local_lock_runs_the_lock_motion)
{
	start(plain, NULL);
	fx.aero.cfg.lock_position = 100;
	radiant_act_aero_lock_local(&fx.core, fx.now);
	zassert_true(fx.core.locked);
	zassert_equal(fx.aero.lock, LK(MOVING));
	advance(2000);
	zassert_equal(page1().position, 100);
	zassert_equal(fx.aero.lock, LK(VERIFIED));
	zassert_equal(page1().last_state, ST(COMPLETED));
}

static void input(uint8_t slot, uint8_t action, uint8_t age_10ms)
{
	static uint8_t seq;
	const uint8_t b[7] = { RADIANT_ACT_OP_INPUT, ++seq, 0, 0, action, 5,
			       age_10ms };

	(void)cmd(slot, b, sizeof(b));
}

/* 16.2: a press that waited for a long press and lost its keep-alives, then a
 * lock: its late *released* changes no mode. */
ZTEST(aero_kind, test_undecided_press_and_the_lock)
{
	for (int lock = 0; lock < 3; lock++) {
		for (int64_t wait = 0; wait <= 300; wait += 300) {
			uint8_t s;

			start(plain, NULL);
			s = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
			memcpy(fx.core.input_map[0],
			       ((const uint8_t[5]){ s, 0, 0xFF, RADIANT_ACT_A_MODE,
						    ST(MODE_AUTOMATIC) }), 5);
			memcpy(fx.core.input_map[1],
			       ((const uint8_t[5]){
				       (uint8_t)(s | RADIANT_ACT_PAT_LONG << 6), 0,
				       0xFF, RADIANT_ACT_A_MODE,
				       ST(MODE_SERVICE) }), 5);
			fx.core.map_used = 3u;
			input(s, RADIANT_ACT_ACTION_PRESSED, 0);
			advance(100 + wait);
			if (lock == 1) {
				(void)op(s, RADIANT_ACT_OP_LOCK);
			} else if (lock == 2) {
				radiant_act_aero_lock_local(&fx.core, fx.now);
			}
			zassert_equal(fx.core.locked, lock != 0);
			advance(400);
			input(s, RADIANT_ACT_ACTION_RELEASED, 45);
			zassert_equal(fx.core.mode, lock == 0 ? ST(MODE_AUTOMATIC)
							      : ST(MODE_MANUAL),
				      "lock %d wait %d", lock, (int)wait);
		}
	}
}

/* 4.5: the lock beats the commanded fallback; UNLOCK only stationary. */
ZTEST(aero_kind, test_lock_beats_the_fallback)
{
	uint8_t app;

	start(panel, NULL);
	fx.aero.cfg.lock_position = 40;
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	radiant_act_aero_lock_local(&fx.core, fx.now);
	advance(1000);
	zassert_equal(fx.aero.lock, LK(VERIFIED), "measured");
	radiant_act_set_battery(&fx.core, 5);
	zassert_false(fx.core.at_fallback);
	(void)radiant_act_set_mode(&fx.core, ST(MODE_AUTOMATIC),
				   RADIANT_ACT_LOCAL, ST(CR_NONE));
	(void)radiant_act_aero_hear_input(&fx.core, fx.now, 1, 900, 1, 0, true);
	advance(3000);   /* the input goes stale */
	zassert_equal(page1().position, 40, "a locked element holds");
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 80,
						 RADIANT_ACT_AERO_DR_SPEED, -1));
	radiant_act_set_sensor(&fx.core, fx.now, 1);
	expect(op(app, RADIANT_ACT_OP_UNLOCK), ST(BLOCKED), R(NOT_STATIONARY));
	zassert_true(fx.core.locked);
}

/* A jam during the lock motion: lock failed, the motion failed, a fault. */
ZTEST(aero_kind, test_jam_fails_the_lock)
{
	uint8_t slot;
	struct radiant_act_proc *lock;

	start(plain, NULL);
	fx.aero.cfg.lock_position = 100;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	lock = op(slot, RADIANT_ACT_OP_LOCK);
	advance(200);
	radiant_act_aero_jam(&fx.core, fx.now);
	expect(lock, ST(FAILED), R(FAULT));
	zassert_equal(fx.aero.lock, LK(FAILED));
	zassert_true(page1().fault);
	zassert_equal(fx.core.mode, ST(MODE_DEGRADED));
	zassert_equal(events(RADIANT_ACT_EV_FAULT_RAISED), 1);
}

/* A manufacturer's FINISH_RETURN on the lock motion is a RETURN: the lock
 * given up is not driven on to the lock position first. */
ZTEST(aero_kind, test_stop_policy_finish_return_on_the_lock_returns)
{
	uint8_t slot;
	struct radiant_act_proc *lock;
	uint8_t from;

	start(plain, NULL);
	stop_override = RADIANT_ACT_STOP_FINISH_RETURN;
	fx.aero.cfg.lock_position = 100;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	from = page1().position;
	zassert_true(from < 90, "%u", from);
	lock = op(slot, RADIANT_ACT_OP_LOCK);
	advance(200);
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	expect(lock, ST(CANCELLED), R(NONE));
	zassert_false(fx.core.locked);
	zassert_equal(fx.aero.lock, LK(UNLOCKED));
	zassert_true(fx.aero.has_target);
	zassert_equal(fx.aero.target, from, "back, not on to the lock position");
	advance(3000);
	zassert_equal(page1().position, from);
}

/* A jam ends with CLEAR_FAULT (triage 2026-12-19): the element moves
 * again. */
ZTEST(aero_kind, test_jam_cleared_by_clear_fault)
{
	static const uint8_t clear[] = { RADIANT_ACT_OP_CLEAR_FAULT };
	uint8_t slot;
	uint8_t svc;
	struct radiant_act_proc *p;

	start(panel, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	svc = pair(RADIANT_ACT_WINDOW_APP, 2);
	radiant_act_slot_of(&fx.core, svc)->role = RADIANT_ACT_ROLE_SERVICE;
	(void)move_to(slot, 100);
	advance(200);
	radiant_act_aero_jam(&fx.core, fx.now);
	zassert_true(fx.aero.jam);
	p = cmd(svc, clear, sizeof(clear));
	zassert_equal(p->state, ST(COMPLETED), "state %u reason %u", p->state,
		      p->reason);
	zassert_false(fx.aero.jam);
	zassert_false(page1().fault);
	(void)move_to(slot, 60);
	advance(1000);
	zassert_equal(page1().position, 60, "it moves again");
}

/* A jam ends with the restart (2.14). */
ZTEST(aero_kind, test_jam_cleared_by_restart)
{
	uint8_t slot;

	start(panel, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 100);
	advance(200);
	radiant_act_aero_jam(&fx.core, fx.now);
	zassert_true(fx.aero.jam);
	radiant_act_power_loss(&fx.core, fx.now, 0);
	zassert_false(fx.aero.jam);
}

/* 4.4 (triage 2026-12-19): an estimated element reports its position basis
 * unknown (3) from a restart until its reference run, then estimated; a
 * completion meanwhile is *assumed* (3 there is *already*). */
ZTEST(aero_kind, test_basis_unknown_before_the_reference_run)
{
	uint8_t slot;
	struct radiant_act_proc *go;

	start(plain, NULL);
	radiant_act_power_loss(&fx.core, fx.now, 0);
	zassert_true(fx.aero.no_reference);
	zassert_equal(page1().basis, 3u);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	go = move_to(slot, 40);
	advance(2000);
	expect(go, ST(COMPLETED), ST(BASIS_ASSUMED));
	radiant_act_aero_reference_done(&fx.core, fx.now);
	zassert_false(fx.aero.no_reference);
	zassert_equal(page1().basis, ST(BASIS_ESTIMATED));
	go = move_to(slot, 80);
	advance(2000);
	expect(go, ST(COMPLETED), ST(BASIS_ESTIMATED));
}

/* The cold-boot follow-up (2026-12-19): an estimated element reports its
 * basis unknown from the first boot too, its lock not verified, until its
 * reference run; measured and open-loop elements are unchanged. */
ZTEST(aero_kind, test_basis_unknown_from_the_first_boot)
{
	cold_boot = true;
	start(plain, NULL);
	zassert_true(fx.aero.no_reference);
	zassert_equal(page1().basis, 3u);
	fx.aero.cfg.lock_position = 50;
	radiant_act_aero_lock_local(&fx.core, fx.now);
	advance(1000);
	zassert_equal(fx.aero.lock, LK(NOT_VERIFIED));
	radiant_act_aero_reference_done(&fx.core, fx.now);
	zassert_false(fx.aero.no_reference);
	/* referenced, but the lock is still not verified: assumed */
	zassert_equal(page1().basis, ST(BASIS_ASSUMED));

	cold_boot = true;
	start(panel, NULL);
	zassert_false(fx.aero.no_reference);
	zassert_equal(page1().basis, ST(BASIS_MEASURED));
	cold_boot = true;
	start(vent, NULL);
	zassert_equal(page1().basis, ST(BASIS_ASSUMED));
}

/* Ruling 22 (2026-12-19): the jam's record is *not working, mechanism,
 * jammed* (future components 2.14), never part 1, the battery. */
ZTEST(aero_kind, test_jam_record_is_mechanism_jammed)
{
	start(plain, NULL);
	radiant_act_aero_jam(&fx.core, fx.now);
	zassert_equal(fx.core.nfaults, 1);
	zassert_equal(fx.core.faults[0].severity, 2u);
	zassert_equal(fx.core.faults[0].part, 5u, "mechanism");
	zassert_equal(fx.core.faults[0].failure, 5u, "jammed or stalled");
}

/* An element whose lock holds where it is (declaration 16 bit 6). */
ZTEST(aero_kind, test_lock_where_it_is)
{
	uint8_t slot;
	uint8_t d[8];

	start(panel, NULL);
	fx.aero.cfg.lock_where_it_is = true;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 30);
	advance(400);
	expect(op(slot, RADIANT_ACT_OP_LOCK), ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(fx.aero.lock, LK(VERIFIED));
	zassert_equal(page1().position, 30);
	declaration(16, 0, d);
	zassert_true(d[3] & 0x40);
}

/* ── Guards, fallback, range (4.6, 4.9) ─────────────────────────────────── */

ZTEST(aero_kind, test_continuous_takes_the_nearest_step)
{
	uint8_t slot;

	start(plain, NULL);       /* 5 % resolution */
	zassert_equal(radiant_act_aero_accepted(&fx.aero, 37), 35);
	zassert_equal(radiant_act_aero_accepted(&fx.aero, 38), 40);
	zassert_equal(radiant_act_aero_accepted(&fx.aero, 98), 100);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	expect(move_to(slot, 101), ST(REJECTED), R(OUT_OF_RANGE));
	expect(move_to(slot, 37), ST(EXECUTING), R(NONE));
	zassert_equal(page1().requested, 35, "the accepted target is reported");
	expect(move_to(slot, 0), ST(COMPLETED), ST(BASIS_ALREADY));
	expect(set_position(slot, 1), ST(REJECTED), R(OUT_OF_RANGE));
	/* STEP is no aero opcode (4.11 lists it O; this element omits it) */
	zassert_false(radiant_act_takes(&fx.core, RADIANT_ACT_OP_STEP));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_SET_POSITION));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_LOCK));
}

ZTEST(aero_kind, test_moves_per_minute)
{
	uint8_t app;

	start(panel, NULL);
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	set_param(app, RADIANT_ACT_AERO_P_MIN_DWELL, 0, 2);
	set_param(app, RADIANT_ACT_AERO_P_MAX_MOVES, 3, 1);
	(void)radiant_act_set_mode(&fx.core, ST(MODE_AUTOMATIC),
				   RADIANT_ACT_LOCAL, ST(CR_NONE));
	(void)radiant_act_aero_hear_input(&fx.core, fx.now, 1, 900, 1, 0, true);
	set_param(app, RADIANT_ACT_P_LISTEN_TIMEOUT, 0xFFFC, 2);
	for (int i = 0; i < 3; i++) {
		zassert_true(radiant_act_aero_automatic(&fx.core, fx.now,
							(uint8_t)(20 * i + 20), 5,
							1), "move %d", i);
		advance(1000);
	}
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 90, 5, 1),
		      "the fourth in a minute");
	advance(58000);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 90, 5, 1));
}

/* A critical battery (owner ruling 43: under 5 %): the fallback, and the
 * rider's moves refused. */
ZTEST(aero_kind, test_low_battery_falls_back)
{
	uint8_t slot;

	start(vent, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)set_position(slot, RADIANT_ACT_AERO_SEM_CLOSED);
	advance(600);
	radiant_act_set_battery(&fx.core, 3);
	zassert_true(fx.core.at_fallback);
	zassert_equal(fx.core.decision_reason, RADIANT_ACT_AERO_DR_BATTERY);
	advance(600);
	zassert_equal(page1().position, 100, "the vent falls back open");
	zassert_true(page1().at_fallback);
	expect(set_position(slot, RADIANT_ACT_AERO_SEM_CLOSED), ST(BLOCKED),
	       R(BATTERY));
}

/* Owner ruling 43 (2026-12-19): a low battery is a warning the rider may
 * override; a critical one keeps the element at its fallback. The model's
 * element: low 10 %, critical 5 % (the defaults), fallback position 0
 * (tools/test_ec_rulings.py BatteryCriticalTests). */
static void r43_at_fallback_after(uint8_t level, uint8_t *slot)
{
	start(plain, NULL);
	*slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(*slot, 100);
	advance(1500);
	zassert_equal(page1().position, 100);
	radiant_act_set_battery(&fx.core, level);
	zassert_true(fx.core.at_fallback);
	advance(1500);
	zassert_equal(page1().position, 0);
}

ZTEST(aero_kind, test_r43_levels)
{
	static const uint8_t level[] = { 80, 10, 9, 5, 4, 0 };
	static const bool low[] = { false, false, true, true, true, true };
	static const bool critical[] = { false, false, false, false, true,
					 true };

	start(plain, NULL);
	/* owner ruling 45: unset by the maker, half of low (10 / 2) */
	zassert_equal(fx.cfg.critical_battery, RADIANT_ACT_CRITICAL_DERIVED);
	zassert_equal(radiant_act_critical_threshold(&fx.core), 5);
	for (size_t i = 0; i < ARRAY_SIZE(level); i++) {
		radiant_act_set_battery(&fx.core, level[i]);
		zassert_equal(radiant_act_battery_low(&fx.core), low[i], "%u",
			      level[i]);
		zassert_equal(radiant_act_battery_critical(&fx.core),
			      critical[i], "%u", level[i]);
	}
	/* a maker's low threshold of 3: the derived critical one follows it
	 * (owner ruling 45: 3 / 2 = 1), and critical is always low too */
	fx.core.cfg.low_battery = 3;
	radiant_act_set_battery(&fx.core, 4);
	zassert_false(radiant_act_battery_critical(&fx.core));
	radiant_act_set_battery(&fx.core, 2);
	zassert_true(radiant_act_battery_low(&fx.core));
	zassert_false(radiant_act_battery_critical(&fx.core));
	radiant_act_set_battery(&fx.core, 0);
	zassert_true(radiant_act_battery_critical(&fx.core));
	/* an explicit critical threshold over low is clamped below it */
	fx.core.cfg.critical_battery = 5;
	zassert_equal(radiant_act_critical_threshold(&fx.core), 2);
	radiant_act_set_battery(&fx.core, 1);
	zassert_true(radiant_act_battery_critical(&fx.core));
}

ZTEST(aero_kind, test_r43_low_the_rider_overrides)
{
	uint8_t slot;

	r43_at_fallback_after(8, &slot);
	expect(move_to(slot, 100), ST(EXECUTING), R(NONE));
	zassert_false(fx.core.at_fallback);
	advance(1500);
	zassert_equal(page1().position, 100);
	/* the next reading of the same level does not overrule the rider */
	radiant_act_set_battery(&fx.core, 8);
	advance(1500);
	zassert_equal(page1().position, 100);
	zassert_false(fx.core.at_fallback);
	/* the element's own control is the rider's too */
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 50));
}

ZTEST(aero_kind, test_r43_low_the_automation_does_not_override)
{
	start(plain, NULL);
	fx.core.mode = ST(MODE_AUTOMATIC);
	radiant_act_aero_inputs(&fx.core, fx.now, true);
	radiant_act_set_battery(&fx.core, 8);
	advance(60000);         /* past the fallback's minimum dwell */
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						 RADIANT_ACT_AERO_DR_SPEED, -1),
		      "4.9: it stays at its fallback");
	radiant_act_set_battery(&fx.core, 80);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						RADIANT_ACT_AERO_DR_SPEED, -1));
}

ZTEST(aero_kind, test_r43_critical_refuses_and_keeps_the_fallback)
{
	uint8_t slot;

	r43_at_fallback_after(3, &slot);
	expect(move_to(slot, 100), ST(BLOCKED), R(BATTERY));
	zassert_true(fx.core.at_fallback);
	zassert_is_null(radiant_act_aero_local_move(&fx.core, fx.now, 100));
	advance(1500);
	zassert_equal(page1().position, 0);
}

/* Owner ruling 44: a move to the safe state (the fallback position) is
 * always taken, a critical battery too; it leaves *at fallback* set. */
ZTEST(aero_kind, test_r44_critical_takes_a_move_to_the_safe_state)
{
	uint8_t slot;

	r43_at_fallback_after(3, &slot);
	zassert_not_equal(move_to(slot, 0)->state, ST(BLOCKED));
	zassert_true(fx.core.at_fallback);
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 0));
	expect(move_to(slot, 40), ST(BLOCKED), R(BATTERY));
}

ZTEST(aero_kind, test_r43_stop_under_critical_keeps_at_fallback)
{
	uint8_t slot;

	r43_at_fallback_after(3, &slot);
	zassert_equal(op(slot, RADIANT_ACT_OP_STOP)->state, ST(COMPLETED));
	zassert_true(fx.core.at_fallback);
	zassert_true(page1().at_fallback);
	/* under LOW the same STOP is the rider's: at fallback ends */
	r43_at_fallback_after(8, &slot);
	(void)op(slot, RADIANT_ACT_OP_STOP);
	zassert_false(fx.core.at_fallback);
}

ZTEST(aero_kind, test_r43_recovery_from_critical)
{
	uint8_t slot;

	r43_at_fallback_after(3, &slot);
	radiant_act_set_battery(&fx.core, 8);   /* LOW again: nothing moves */
	zassert_true(fx.core.at_fallback);
	expect(move_to(slot, 100), ST(EXECUTING), R(NONE));
	zassert_false(fx.core.at_fallback);
	advance(1500);
	zassert_equal(page1().position, 100);
	radiant_act_set_battery(&fx.core, 3);   /* critical: the fallback */
	zassert_true(fx.core.at_fallback);
	advance(1500);
	zassert_equal(page1().position, 0);
}

ZTEST(aero_kind, test_r43_low_to_critical_ends_the_override)
{
	uint8_t slot;
	struct radiant_act_proc *p;
	struct radiant_act_proc *fb;

	r43_at_fallback_after(8, &slot);
	p = move_to(slot, 100);
	advance(300);
	radiant_act_set_battery(&fx.core, 3);
	expect(p, ST(FAILED), R(BATTERY));
	zassert_true(fx.core.at_fallback);
	fb = radiant_act_motion(&fx.core);
	zassert_not_null(fb);
	zassert_equal(fb->slot, RADIANT_ACT_COMPONENT);
	advance(1500);
	zassert_equal(page1().position, 0);
}

/* Owner ruling 47 (2026-12-20): as every other kind, a rider's move in
 * flight when the battery becomes low goes on, and the fallback does not
 * run for that crossing, then or when the move ends; critical still ends
 * it and runs the fallback (tools/test_ec_rulings.py
 * BatteryWarnsAllKindsTests). */
ZTEST(aero_kind, test_r47_rider_move_in_flight_at_low_finishes)
{
	uint8_t slot;
	struct radiant_act_proc *p;

	start(plain, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	p = move_to(slot, 100);
	advance(300);
	zassert_equal(p->state, ST(EXECUTING));
	radiant_act_set_battery(&fx.core, 8);
	zassert_equal(p->state, ST(EXECUTING), "the rider's move goes on");
	zassert_false(fx.core.at_fallback);
	advance(1500);
	zassert_equal(p->state, ST(COMPLETED));
	zassert_equal(page1().position, 100);
	zassert_false(fx.core.at_fallback, "no fallback after it");
	radiant_act_set_battery(&fx.core, 8);   /* the same level: nothing */
	advance(1500);
	zassert_equal(page1().position, 100);

	/* the element's own control is the rider's too */
	start(plain, NULL);
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 100));
	advance(300);
	radiant_act_set_battery(&fx.core, 8);
	zassert_false(fx.core.at_fallback);
	advance(1500);
	zassert_equal(page1().position, 100);

	/* critical still ends the rider's move and runs the fallback */
	start(plain, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	p = move_to(slot, 100);
	advance(300);
	radiant_act_set_battery(&fx.core, 8);
	advance(300);
	radiant_act_set_battery(&fx.core, 3);
	expect(p, ST(FAILED), R(BATTERY));
	zassert_true(fx.core.at_fallback);
	advance(1500);
	zassert_equal(page1().position, 0);
}

/* Owner ruling 47: with no rider's move in flight the fallback runs at LOW
 * (ruling 43); the maker's automation in flight is no rider's move. */
ZTEST(aero_kind, test_r47_no_rider_move_the_fallback_runs)
{
	uint8_t slot;
	struct radiant_act_proc *autom;
	struct radiant_act_proc *fb;

	r43_at_fallback_after(8, &slot);
	zassert_true(fx.core.at_fallback);

	start(plain, NULL);
	fx.core.mode = ST(MODE_AUTOMATIC);
	radiant_act_aero_inputs(&fx.core, fx.now, true);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						RADIANT_ACT_AERO_DR_SPEED, -1));
	autom = radiant_act_motion(&fx.core);
	zassert_not_null(autom);
	zassert_equal(fx.aero.target, 100);
	advance(300);
	radiant_act_set_battery(&fx.core, 8);
	zassert_true(fx.core.at_fallback);
	fb = radiant_act_motion(&fx.core);
	zassert_not_null(fb);
	zassert_equal(fb->slot, RADIANT_ACT_COMPONENT);
	zassert_equal(fb->state, ST(EXECUTING));
	zassert_equal(fx.aero.target, 0);
	advance(1500);
	zassert_equal(page1().position, 0);
}

/* Owner ruling 83 (2026-12-22, bench: "position 100 %, mode 1, at fallback"
 * while the automation held the panel deployed). */
static void safe_after_5(void)
{
	fx.cfg.comm_loss = ST(COMM_SAFE_AFTER_T);
	fx.cfg.comm_loss_t_s = 5;
}

/* Deployed by its automation, then nothing heard for T: at its fallback. */
static void r83_at_fallback(void)
{
	start(plain, safe_after_5);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 7);
	fx.core.mode = ST(MODE_AUTOMATIC);
	radiant_act_aero_inputs(&fx.core, fx.now, true);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						RADIANT_ACT_AERO_DR_SPEED, -1));
	advance(12000);          /* T, the stow, and the minimum dwell */
	zassert_equal(events(RADIANT_ACT_EV_FALLBACK), 1);
	zassert_true(page1().at_fallback);
	zassert_equal(page1().position, 0);
}

/* Owner ruling 115: every pairing removed at the element, it stays where it is, after
 * a power cycle too, until a rider's remote is paired and heard again. */
ZTEST(aero_kind, test_r115_stays_after_a_reset)
{
	start(panel, safe_after_5);
	(void)move_to(pair(RADIANT_ACT_WINDOW_REMOTE, 1), 100);
	advance(2000);
	zassert_equal(page1().position, 100);
	zassert_ok(radiant_act_forget_all(&fx.core, fx.now, false));
	advance(60000);
	zassert_equal(page1().position, 100, "it moved with nobody paired");
	radiant_act_power_loss(&fx.core, fx.now, 0);
	advance(60000);
	zassert_equal(page1().position, 100, "it moved after a power cycle");
	zassert_false(page1().at_fallback);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	advance(4500);
	zassert_equal(page1().position, 100, "before T");
	advance(2000);
	zassert_true(page1().at_fallback, "heard, then lost: the rule runs again");
	zassert_equal(page1().position, 0);
}

/* Owner ruling 121: with no remote yet, or the last one removed by an app, the
 * element stays where it is, after a power cycle too. */
static void r121_stays(bool removed)
{
	uint8_t rm[2] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, 0 };

	start(panel, safe_after_5);
	if (removed) {
		rm[1] = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
		zassert_equal(cmd(pair(RADIANT_ACT_WINDOW_APP, 2), rm, sizeof(rm))->state,
			      ST(COMPLETED));
	}
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 100));
	for (int i = 0; i < 2; i++) {
		advance(60000);
		zassert_equal(page1().position, 100, "%d", i);
		zassert_false(page1().at_fallback);
		radiant_act_power_loss(&fx.core, fx.now, 0);
	}
}

ZTEST(aero_kind, test_r121_never_paired_stays)
{
	r121_stays(false);
}

ZTEST(aero_kind, test_r121_last_remote_removed_stays)
{
	r121_stays(true);
}

/* One that is paired and silent since before a power loss still stows it. */
ZTEST(aero_kind, test_r121_silent_remote_after_a_power_loss)
{
	start(panel, safe_after_5);
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 100));
	advance(2000);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	radiant_act_power_loss(&fx.core, fx.now, 1);
	advance(4500);
	zassert_equal(page1().position, 100, "before T");
	advance(2000);
	zassert_true(page1().at_fallback);
	zassert_equal(page1().position, 0);
}

ZTEST(aero_kind, test_r83_own_automation_ends_at_fallback)
{
	uint8_t seq;

	r83_at_fallback();
	/* to the fallback position itself: still at the fallback */
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 0,
						RADIANT_ACT_AERO_DR_SPEED, -1));
	zassert_true(page1().at_fallback);
	advance(6000);
	seq = page1().seq;
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						RADIANT_ACT_AERO_DR_SPEED, -1));
	zassert_false(page1().at_fallback, "moved away, still at fallback");
	zassert_not_equal(page1().seq, seq, "page 1 is a new snapshot");
	/* and the timer does not run again: still nobody heard */
	advance(20000);
	zassert_equal(page1().position, 100, "stowed again");
	zassert_false(page1().at_fallback);
	zassert_equal(events(RADIANT_ACT_EV_FALLBACK), 1);
	/* a rider's remote is heard (Request Control): T runs from there */
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	advance(4000);
	zassert_equal(page1().position, 100);
	advance(3000);
	zassert_equal(page1().position, 0, "the timer never ran again");
	zassert_true(page1().at_fallback);
	zassert_equal(events(RADIANT_ACT_EV_FALLBACK), 2);
}

/* A critical battery keeps the fallback through a command (ruling 43). After
 * a fallback for the battery alone the automation's move ends the bit too,
 * once the battery has recovered (owner ruling 89, 2026-12-22). */
ZTEST(aero_kind, test_r83_and_the_battery)
{
	uint8_t slot;

	r83_at_fallback();
	radiant_act_set_battery(&fx.core, 3);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	zassert_true(page1().at_fallback);
	advance(12000);
	radiant_act_set_battery(&fx.core, 80);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						RADIANT_ACT_AERO_DR_SPEED, -1));
	zassert_false(page1().at_fallback);
	advance(20000);
	zassert_equal(page1().position, 100, "stowed again");

	r43_at_fallback_after(3, &slot);
	fx.core.mode = ST(MODE_AUTOMATIC);
	radiant_act_aero_inputs(&fx.core, fx.now, true);
	advance(6000);
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						 RADIANT_ACT_AERO_DR_SPEED, -1));
	radiant_act_set_battery(&fx.core, 8);   /* low: the automation waits */
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						 RADIANT_ACT_AERO_DR_SPEED, -1));
	zassert_true(page1().at_fallback);
	radiant_act_set_battery(&fx.core, 80);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 0,
						RADIANT_ACT_AERO_DR_SPEED, -1));
	zassert_true(page1().at_fallback, "0 % is the fallback");
	advance(6000);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						RADIANT_ACT_AERO_DR_SPEED, -1));
	zassert_false(page1().at_fallback, "moved away, still at fallback");
}

/* Owner ruling 88 (2026-12-22): the element's own button ends *at fallback*
 * as its automation does; the timer still waits for a controller. */
ZTEST(aero_kind, test_r88_own_control_ends_at_fallback)
{
	uint8_t seq;

	r83_at_fallback();
	/* to the fallback position itself: still at the fallback */
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 0));
	zassert_true(page1().at_fallback);
	seq = page1().seq;
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 100));
	zassert_false(page1().at_fallback, "moved away, still at fallback");
	zassert_not_equal(page1().seq, seq, "page 1 is a new snapshot");
	advance(20000);
	zassert_equal(page1().position, 100, "stowed again");
	zassert_false(page1().at_fallback);
	zassert_equal(events(RADIANT_ACT_EV_FALLBACK), 1);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	advance(7000);
	zassert_equal(page1().position, 0, "the timer never ran again");
	zassert_true(page1().at_fallback);

	/* stopped on the way there: the rider's choice of position */
	start(plain, safe_after_5);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 100));
	advance(5400);
	zassert_true(page1().at_fallback);
	fx.aero.position = 60.0;
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 60));
	zassert_false(page1().at_fallback);
	advance(2000);
	zassert_equal(page1().position, 60);
}

static void hold_after_5(void)
{
	safe_after_5();
	fx.ac.fallback_hold = true;
}

/* A refused press and one with no effect clear nothing; with the fallback
 * *hold* any change does. */
ZTEST(aero_kind, test_r88_no_effect_keeps_at_fallback)
{
	static const struct radiant_act_fault fault = {
		.severity = 1, .part = 4, .failure = 3, .maker_code = 0xFF,
	};

	r83_at_fallback();
	radiant_act_raise_fault(&fx.core, &fault, true);
	zassert_is_null(radiant_act_aero_local_move(&fx.core, fx.now, 100));
	zassert_true(page1().at_fallback);

	start(plain, hold_after_5);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 40));
	advance(6000);
	zassert_true(page1().at_fallback);
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 40));
	zassert_true(page1().at_fallback, "no effect");
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 0));
	zassert_false(page1().at_fallback);
}

/* The element's own lock control moves it to its lock position. A critical
 * battery keeps *at fallback*, though the lock motion runs. */
ZTEST(aero_kind, test_r88_own_lock_ends_at_fallback)
{
	uint8_t slot;

	r83_at_fallback();       /* the lock position is the fallback: 0 % */
	radiant_act_aero_lock_local(&fx.core, fx.now);
	zassert_true(page1().at_fallback);

	r83_at_fallback();
	fx.aero.cfg.lock_position = 100;
	radiant_act_aero_lock_local(&fx.core, fx.now);
	zassert_false(page1().at_fallback);

	r43_at_fallback_after(3, &slot);
	fx.aero.cfg.lock_position = 100;
	radiant_act_aero_lock_local(&fx.core, fx.now);
	advance(1500);
	zassert_equal(page1().position, 100);
	zassert_true(page1().at_fallback);
}

/* The link is lost while the battery holds the element at its fallback: the
 * timer does not stow it again once it has left. Heard less than T ago, the
 * timer runs from there. */
ZTEST(aero_kind, test_r89_battery_fallback_and_the_link)
{
	start(plain, safe_after_5);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	fx.core.mode = ST(MODE_AUTOMATIC);
	radiant_act_aero_inputs(&fx.core, fx.now, true);
	radiant_act_set_battery(&fx.core, 3);
	advance(12000);
	radiant_act_set_battery(&fx.core, 80);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						RADIANT_ACT_AERO_DR_SPEED, -1));
	zassert_false(page1().at_fallback);
	advance(20000);
	zassert_equal(page1().position, 100, "stowed under the automation");
	zassert_equal(events(RADIANT_ACT_EV_FALLBACK), 1);

	start(plain, safe_after_5);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	radiant_act_set_battery(&fx.core, 3);
	advance(2000);
	radiant_act_set_battery(&fx.core, 80);
	zassert_not_null(radiant_act_aero_local_move(&fx.core, fx.now, 100));
	zassert_false(page1().at_fallback);
	advance(2000);
	zassert_equal(page1().position, 100);
	advance(3000);
	zassert_equal(page1().position, 0, "the timer never ran");
	zassert_true(page1().at_fallback);
}

ZTEST(aero_kind, test_r43_lost_reading_is_not_critical)
{
	uint8_t slot;

	r43_at_fallback_after(3, &slot);
	radiant_act_battery_unavailable(&fx.core);
	zassert_false(radiant_act_battery_critical(&fx.core));
	zassert_false(radiant_act_battery_low(&fx.core));
	zassert_true(fx.core.battery_unknown, "reported low on page 82");
	expect(move_to(slot, 100), ST(EXECUTING), R(NONE));
	zassert_false(fx.core.at_fallback);
	/* a level heard again acts on it as reached */
	advance(1500);
	radiant_act_set_battery(&fx.core, 3);
	zassert_true(fx.core.at_fallback);
}

ZTEST(aero_kind, test_r43_fallback_in_flight_under_critical)
{
	static const int policies[] = { -1, RADIANT_ACT_STOP_RETURN };
	uint8_t slot;
	uint8_t at;

	/* the default and a manufacturer's RETURN: it finishes */
	for (size_t i = 0; i < ARRAY_SIZE(policies); i++) {
		start(plain, NULL);
		stop_override = policies[i];
		slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
		(void)move_to(slot, 100);
		advance(1500);
		radiant_act_set_battery(&fx.core, 3);
		advance(400);
		(void)op(slot, RADIANT_ACT_OP_STOP);
		advance(2000);
		zassert_equal(page1().position, 0, "policy %d", policies[i]);
		zassert_true(fx.core.at_fallback);
	}
	/* KEEP (ruling 42): it stops where it is, and stays at fallback */
	start(plain, NULL);
	stop_override = RADIANT_ACT_STOP_KEEP;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 100);
	advance(1500);
	radiant_act_set_battery(&fx.core, 3);
	advance(400);
	at = page1().position;
	(void)op(slot, RADIANT_ACT_OP_STOP);
	advance(2000);
	zassert_equal(page1().position, at);
	zassert_true(fx.core.at_fallback);
	expect(move_to(slot, 100), ST(BLOCKED), R(BATTERY));
}

static void safe_after_2s(void)
{
	fx.cfg.comm_loss = ST(COMM_SAFE_AFTER_T);
	fx.cfg.comm_loss_t_s = 2;
}

ZTEST(aero_kind, test_comm_loss_safe_after_t)
{
	uint8_t slot;
	int before;

	start(panel, safe_after_2s);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 50);
	advance(1000);
	zassert_equal(page1().position, 50);
	before = events(RADIANT_ACT_EV_FALLBACK);
	advance(2000);
	zassert_equal(events(RADIANT_ACT_EV_FALLBACK), before + 1);
	advance(1000);
	zassert_equal(page1().position, 0, "the fallback position");
	zassert_equal(fx.core.decision_reason, RADIANT_ACT_AERO_DR_INPUT_LOST);
}

/* 4.6 rule 4 after a restart: no automatic move until the inputs are
 * fresh again. */
ZTEST(aero_kind, test_power_up_waits_for_fresh_inputs)
{
	start(panel, NULL);
	(void)radiant_act_aero_hear_input(&fx.core, fx.now, 1, 900, 1, 0, true);
	radiant_act_power_loss(&fx.core, fx.now, 0);
	(void)radiant_act_set_mode(&fx.core, ST(MODE_AUTOMATIC),
				   RADIANT_ACT_LOCAL, ST(CR_NONE));
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 80, 5, 1));
	(void)radiant_act_aero_hear_input(&fx.core, fx.now, 1, 950, 1, 0, true);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 80, 5, 1));
}

/* The element's own control is the rider's rank: it overrides automation. */
ZTEST(aero_kind, test_local_control_overrides_automation)
{
	struct radiant_act_proc *p;

	start(vent, NULL);
	(void)radiant_act_set_mode(&fx.core, ST(MODE_AUTOMATIC),
				   RADIANT_ACT_LOCAL, ST(CR_NONE));
	p = radiant_act_aero_local_move(&fx.core, fx.now, 0);
	zassert_not_null(p);
	zassert_true(page1().override);
	zassert_equal(fx.core.mode, ST(MODE_MANUAL));
	advance(600);
	expect(p, ST(COMPLETED), ST(BASIS_ASSUMED));
	radiant_act_aero_lock_local(&fx.core, fx.now);
	zassert_is_null(radiant_act_aero_local_move(&fx.core, fx.now, 0),
			"locked: refused");
}

/* ── The sample automation ──────────────────────────────────────────────── */

ZTEST(aero_kind, test_sample_automation_hysteresis)
{
	struct radiant_act_aero_sample s;
	uint8_t app;

	start(panel, NULL);
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	set_param(app, RADIANT_ACT_AERO_P_MIN_DWELL, 0, 2);
	(void)radiant_act_set_mode(&fx.core, ST(MODE_AUTOMATIC),
				   RADIANT_ACT_LOCAL, ST(CR_NONE));
	radiant_act_aero_sample_init(&s, 833, 556, 100, 0);   /* 30 / 20 km/h */
	zassert_false(radiant_act_aero_sample_run(&s, &fx.core, fx.now),
		      "no speed heard");
	(void)radiant_act_aero_hear_input(&fx.core, fx.now, 1, 700, 1, 0, true);
	zassert_false(radiant_act_aero_sample_run(&s, &fx.core, fx.now),
		      "inside the band, side unknown");
	(void)radiant_act_aero_hear_input(&fx.core, fx.now, 1, 900, 1, 0, true);
	zassert_true(radiant_act_aero_sample_run(&s, &fx.core, fx.now));
	zassert_equal(fx.aero.target, 100);
	zassert_equal(page1().decision_reason, RADIANT_ACT_AERO_DR_SPEED);
	zassert_false(radiant_act_aero_sample_run(&s, &fx.core, fx.now),
		      "already going there");
	advance(1100);
	(void)radiant_act_aero_hear_input(&fx.core, fx.now, 1, 700, 1, 0, true);
	zassert_false(radiant_act_aero_sample_run(&s, &fx.core, fx.now),
		      "hysteresis: stays deployed");
	(void)radiant_act_aero_hear_input(&fx.core, fx.now, 1, 500, 1, 0, true);
	zassert_true(radiant_act_aero_sample_run(&s, &fx.core, fx.now));
	zassert_equal(fx.aero.target, 0);
	advance(3000);   /* the speed goes stale: the guard falls back */
	zassert_false(radiant_act_aero_sample_run(&s, &fx.core, fx.now));
}

ZTEST(aero_kind, test_declaration_20_when_triggers_declared)
{
	uint8_t d[8];

	start(panel, NULL);
	fx.aero.cfg.triggers = RADIANT_ACT_AERO_TRIG_SPEED |
			       RADIANT_ACT_AERO_TRIG_BRAKING;
	declaration(20, 0, d);
	hex_is(d, "391403FFFFFFFFFF", 8);
	declaration(17, 0, d);
	hex_is(d, "391103", 3);
}

/* 4.9: a discrete element moves only to a listed position, whoever asks. */
ZTEST(aero_kind, test_discrete_refuses_unlisted_positions)
{
	start(vent, NULL);
	zassert_is_null(radiant_act_aero_local_move(&fx.core, fx.now, 50));
	(void)radiant_act_set_mode(&fx.core, ST(MODE_AUTOMATIC),
				   RADIANT_ACT_LOCAL, ST(CR_NONE));
	(void)radiant_act_aero_hear_input(&fx.core, fx.now, 1, 900, 1, 0, true);
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 50, 5, 1));
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 0, 5, 1));
	zassert_equal(fx.aero.target, 0);
}

/* Declaration 18 gives the declared times back exactly (an odd ms too). */
static void odd_times(void)
{
	fx.ac.home_to_full_ms = 83;
	fx.ac.full_to_home_ms = 11;
}

ZTEST(aero_kind, test_declaration_18_exact_times)
{
	uint8_t d[8];

	start(odd_times, NULL);
	declaration(18, 0, d);
	hex_is(d, "391253000B00FFFF", 8);
}

/* Review d55671e7 01: a STOP never reverses the low-battery fallback while
 * the battery is still low: the kind's default, a manufacturer's RETURN and
 * FINISH_RETURN alike finish it at the safe position. */
ZTEST(aero_kind, test_d55671e7_01_stop_lets_the_fallback_finish)
{
	static const int policies[] = { -1, RADIANT_ACT_STOP_RETURN,
					RADIANT_ACT_STOP_FINISH_RETURN };

	for (size_t i = 0; i < ARRAY_SIZE(policies); i++) {
		uint8_t slot;
		struct radiant_act_proc *fb;

		start(plain, NULL);
		stop_override = policies[i];
		slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
		(void)move_to(slot, 100);
		advance(1500);
		zassert_equal(page1().position, 100);
		radiant_act_set_battery(&fx.core, 5);
		fb = radiant_act_motion(&fx.core);
		zassert_not_null(fb);
		zassert_equal(fb->slot, RADIANT_ACT_COMPONENT);
		zassert_equal(fx.aero.target, 0);
		advance(400);
		expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED),
		       ST(BASIS_MEASURED));
		zassert_true(fx.aero.has_target, "policy %d: it goes on",
			     policies[i]);
		zassert_equal(fx.aero.target, 0);
		advance(2000);
		zassert_equal(page1().position, 0, "policy %d", policies[i]);
		zassert_true(radiant_act_battery_low(&fx.core));
	}
}

/* Review d55671e7 01: a manufacturer's KEEP stops the fallback where it is
 * (it reverses nothing). */
ZTEST(aero_kind, test_d55671e7_01_keep_stops_the_fallback)
{
	uint8_t slot;
	uint8_t at;

	start(plain, NULL);
	stop_override = RADIANT_ACT_STOP_KEEP;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 100);
	advance(1500);
	radiant_act_set_battery(&fx.core, 5);
	advance(400);
	at = page1().position;
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	advance(2000);
	zassert_equal(page1().position, at);
}

/* Review d55671e7 01 (actuator 9): a STOP's return is an ordinary move of
 * the component's own: a degrading fault ends it unless it goes to the safe
 * position; it is not driven on away from the fallback. */
ZTEST(aero_kind, test_d55671e7_01_fault_ends_a_return_elsewhere)
{
	const struct radiant_act_fault f = { .severity = 2, .part = 4,
					     .failure = 1, .maker_code = 0xFF };
	uint8_t slot;
	struct radiant_act_proc *ret;
	uint8_t at;

	start(plain, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 80);
	advance(1500);
	(void)move_to(slot, 0);
	advance(200);
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	ret = radiant_act_motion(&fx.core);
	zassert_not_null(ret);
	zassert_equal(ret->slot, RADIANT_ACT_COMPONENT);
	zassert_equal(fx.aero.target, 80);
	advance(50);
	radiant_act_raise_fault(&fx.core, &f, true);
	zassert_false(fx.aero.has_target);
	zassert_equal(ret->state, ST(FAILED));
	at = page1().position;
	advance(2000);
	zassert_equal(page1().position, at, "no drive on through the fault");
	zassert_true(page1().fault);
}

/* Review d55671e7 01: a STOP's return to the safe position goes on through
 * a fault, as the fallback does. */
ZTEST(aero_kind, test_d55671e7_01_fault_keeps_a_return_to_safe)
{
	const struct radiant_act_fault f = { .severity = 2, .part = 4,
					     .failure = 1, .maker_code = 0xFF };
	uint8_t slot;

	start(plain, NULL);      /* fallback position 0 */
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 100);
	advance(300);
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(fx.aero.target, 0);
	advance(50);
	radiant_act_raise_fault(&fx.core, &f, true);
	zassert_true(fx.aero.has_target, "the safe position: it goes on");
	advance(2000);
	zassert_equal(page1().position, 0);
}

/* Review d55671e7 01: whether a move is the fallback is kept explicitly,
 * not read from its slot: an automatic move elsewhere stops on a fault. */
ZTEST(aero_kind, test_d55671e7_01_fault_ends_an_automatic_move)
{
	const struct radiant_act_fault f = { .severity = 2, .part = 4,
					     .failure = 1, .maker_code = 0xFF };
	struct radiant_act_proc *m;

	start(plain, NULL);
	fx.core.mode = ST(MODE_AUTOMATIC);
	zassert_true(radiant_act_aero_hear_input(&fx.core, fx.now, 1, 100,
						 RADIANT_ACT_AERO_SRC_OWN, 0,
						 true));
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 60,
						RADIANT_ACT_AERO_DR_SPEED, -1));
	advance(200);
	m = radiant_act_motion(&fx.core);
	zassert_not_null(m);
	zassert_equal(m->slot, RADIANT_ACT_COMPONENT);
	radiant_act_raise_fault(&fx.core, &f, true);
	zassert_equal(m->state, ST(FAILED));
	zassert_false(fx.aero.has_target);
}

/* Review d55671e7 08 (actuator 9): a return is no settling. A move that
 * supersedes it, and a STOP of that, go back to the last settled position,
 * never to the turnaround point. */
ZTEST(aero_kind, test_d55671e7_08_stop_after_an_interrupted_return)
{
	uint8_t slot;

	start(plain, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 100);
	advance(400);
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	advance(100);
	(void)move_to(slot, 90);
	advance(100);
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(fx.aero.target, 0, "the last settled position");
	advance(2000);
	zassert_equal(page1().position, 0);

	/* finish then return: the leg back carries it too */
	start(plain, NULL);
	stop_override = RADIANT_ACT_STOP_FINISH_RETURN;
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 50);
	advance(300);
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	advance(500);
	zassert_equal(fx.aero.target, 0);
	advance(100);
	(void)move_to(slot, 90);
	advance(50);
	stop_override = RADIANT_ACT_STOP_RETURN;
	expect(op(slot, RADIANT_ACT_OP_STOP), ST(COMPLETED), ST(BASIS_MEASURED));
	zassert_equal(fx.aero.target, 0);
}

/* 16.6: nothing starts to move until teach ends. A STOP there ends the move where it
 * is, or the return that an earlier STOP started; the lock motion still finishes. */
ZTEST(aero_kind, test_stop_in_teach_starts_no_return)
{
	static const uint8_t stops[] = { RADIANT_ACT_OP_STOP, RADIANT_ACT_OP_CANCEL };
	static const int8_t policies[] = { -1, RADIANT_ACT_STOP_RETURN,
					   RADIANT_ACT_STOP_FINISH_RETURN };
	uint8_t slot;
	uint8_t at;

	for (size_t i = 0; i < 4u * ARRAY_SIZE(stops); i++) {
		size_t how = i / ARRAY_SIZE(stops);

		start(panel, NULL);
		slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
		(void)move_to(slot, 100);
		advance(300);
		if (how == 3u) {
			(void)op(slot, RADIANT_ACT_OP_STOP);
			advance(50);
			zassert_not_null(radiant_act_motion(&fx.core));
		}
		stop_override = how < 3u ? policies[how] : -1;
		radiant_act_local_teach(&fx.core, fx.now, 0);
		expect(op(slot, stops[i % ARRAY_SIZE(stops)]), ST(COMPLETED),
		       ST(BASIS_MEASURED));
		zassert_is_null(radiant_act_motion(&fx.core));
		at = page1().position;
		zassert_true(at > 0 && at < 100, "%u", at);
		advance(3000);
		zassert_equal(page1().position, at);
		radiant_act_local_teach(&fx.core, fx.now, 3);
		zassert_false(fx.core.teach);
		advance(3000);
		zassert_equal(page1().position, at, "teach is over");
	}

	start(panel, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 100);
	advance(2000);
	(void)op(slot, RADIANT_ACT_OP_LOCK);
	advance(100);
	radiant_act_local_teach(&fx.core, fx.now, 0);
	(void)op(slot, RADIANT_ACT_OP_STOP);
	advance(3000);
	zassert_equal(page1().position, 0);
	zassert_equal(fx.aero.lock, LK(VERIFIED));
}

/* 16.6: a lost link, a low or critical battery and a lost input move the element only
 * when teach ends, and only if they still hold then. */
ZTEST(aero_kind, test_the_fallbacks_wait_for_teach)
{
	enum { LINK, LOW, CRITICAL, INPUTS };

	for (int i = 0; i < 8; i++) {
		int cause = i % 4;
		bool gone = i >= 4;             /* it is over before teach is */
		uint8_t slot;

		start(plain, safe_after_5);
		slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
		(void)move_to(slot, 100);
		advance(2000);
		fx.core.mode = ST(MODE_AUTOMATIC);
		radiant_act_aero_inputs(&fx.core, fx.now, true);
		radiant_act_local_teach(&fx.core, fx.now, 0);
		if (cause == LOW || cause == CRITICAL) {
			radiant_act_set_battery(&fx.core, cause == LOW ? 8 : 3);
		} else if (cause == INPUTS) {
			radiant_act_aero_inputs(&fx.core, fx.now, false);
		}
		for (int k = 0; k < 8; k++) {   /* the link lost for LINK only */
			advance(cause == LINK ? 1000 : 500);
			if (cause != LINK) {
				(void)move_to(slot, 50);
			}
			zassert_is_null(radiant_act_motion(&fx.core), "%d", i);
			zassert_equal(page1().position, 100);
			zassert_equal(events(RADIANT_ACT_EV_FALLBACK), 0);
		}
		if (gone && cause == LINK) {
			(void)move_to(slot, 50);
		} else if (gone && cause == INPUTS) {
			radiant_act_aero_inputs(&fx.core, fx.now, true);
		} else if (gone) {
			radiant_act_set_battery(&fx.core, 80);
		}
		radiant_act_local_teach(&fx.core, fx.now, 3);
		advance(2000);
		zassert_equal(page1().position, gone ? 100 : 0, "%d", i);
		zassert_equal(events(RADIANT_ACT_EV_FALLBACK), gone ? 0 : 1);
		zassert_equal(fx.core.at_fallback, !gone && cause != INPUTS);
	}
}

/* 16.6: a controller's LOCK starts no move to the lock position in teach. One that moves
 * nothing is taken, one that repeats a lock motion under way too, and so is the lock
 * control at the element. */
ZTEST(aero_kind, test_a_lock_in_teach_starts_no_move)
{
	enum { AWAY, THERE, WHERE_IT_IS, UNDER_WAY, LOCAL_CONTROL, HOWS };

	for (int how = 0; how < HOWS; how++) {
		uint8_t slot;

		start(panel, NULL);
		slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
		if (how != THERE) {
			(void)move_to(slot, 100);
			advance(2000);
		}
		fx.aero.cfg.lock_where_it_is = how == WHERE_IT_IS;
		if (how == UNDER_WAY) {
			(void)op(slot, RADIANT_ACT_OP_LOCK);
			advance(100);
		}
		radiant_act_local_teach(&fx.core, fx.now, 0);
		if (how == LOCAL_CONTROL) {
			radiant_act_aero_lock_local(&fx.core, fx.now);
		} else if (how == AWAY) {
			expect(op(slot, RADIANT_ACT_OP_LOCK), ST(BLOCKED), R(MODE));
			zassert_false(fx.core.locked);
			zassert_is_null(radiant_act_motion(&fx.core));
		} else {
			(void)op(slot, RADIANT_ACT_OP_LOCK);
		}
		advance(3000);
		zassert_equal(page1().position,
			      how == AWAY || how == WHERE_IT_IS ? 100 : 0, "%d", how);
		zassert_equal(fx.aero.lock, how == AWAY ? LK(UNLOCKED) : LK(VERIFIED),
			      "%d: %u", how, fx.aero.lock);
		radiant_act_local_teach(&fx.core, fx.now, 3);
		(void)op(slot, RADIANT_ACT_OP_LOCK);    /* after teach it is taken */
		advance(3000);
		zassert_true(fx.core.locked);
	}
}

/* A restart ends teach, and with it what waited for it. */
ZTEST(aero_kind, test_a_power_loss_in_teach_drops_a_waiting_fallback)
{
	start(plain, NULL);
	fx.core.mode = ST(MODE_AUTOMATIC);
	radiant_act_aero_inputs(&fx.core, fx.now, true);
	(void)radiant_act_aero_automatic(&fx.core, fx.now, 100,
					 RADIANT_ACT_AERO_DR_SPEED, -1);
	advance(2000);
	radiant_act_local_teach(&fx.core, fx.now, 0);
	radiant_act_aero_inputs(&fx.core, fx.now, false);
	radiant_act_power_loss(&fx.core, fx.now, 0);
	fx.core.mode = ST(MODE_AUTOMATIC);
	advance(2000);
	zassert_equal(page1().position, 100);
}

/* Owner ruling 47 in teach: a rider's move in flight when the battery becomes low has
 * overridden the fallback; it does not come after teach either. */
ZTEST(aero_kind, test_a_move_that_overrode_the_battery_fallback_in_teach)
{
	uint8_t slot;

	start(panel, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	(void)move_to(slot, 100);
	advance(300);
	radiant_act_local_teach(&fx.core, fx.now, 0);
	radiant_act_set_battery(&fx.core, 8);
	advance(2000);
	radiant_act_local_teach(&fx.core, fx.now, 3);
	advance(2000);
	zassert_equal(page1().position, 100);
	zassert_false(fx.core.at_fallback);
}

/* While the battery's fallback waits, an app's steps do not keep teach open. */
ZTEST(aero_kind, test_steps_over_the_air_do_not_hold_the_battery_fallback_off)
{
	static const uint8_t again[] = { RADIANT_ACT_OP_TEACH, 0 };
	uint8_t slot, app;

	start(plain, NULL);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	(void)move_to(slot, 100);
	advance(2000);
	radiant_act_set_sensor(&fx.core, fx.now, 0);
	radiant_act_local_teach(&fx.core, fx.now, 0);
	radiant_act_set_battery(&fx.core, 3);
	for (int i = 0; i < 9; i++) {
		advance(3000);
		expect(cmd(app, again, sizeof(again)), ST(COMPLETED),
		       ST(BASIS_MEASURED));
		zassert_equal(page1().position, 100);
	}
	advance(5000);
	zassert_false(fx.core.teach);
	zassert_equal(page1().position, 0);
}

/* 16.6: the automation and the element's own button move nothing in teach, not when an
 * override that ran out, or a SET_MODE, has set the mode to automatic again either. */
ZTEST(aero_kind, test_nothing_of_its_own_moves_in_teach)
{
	start(plain, NULL);
	(void)pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	radiant_act_local_teach(&fx.core, fx.now, 0);
	radiant_act_aero_inputs(&fx.core, fx.now, true);
	fx.core.mode = ST(MODE_AUTOMATIC);
	zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						 RADIANT_ACT_AERO_DR_SPEED, -1));
	zassert_is_null(radiant_act_aero_local_move(&fx.core, fx.now, 100));
	radiant_act_local_teach(&fx.core, fx.now, 3);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						RADIANT_ACT_AERO_DR_SPEED, -1));
}

/* An app at the element's fallback, in flight or arrived. */
static uint8_t app_at_fallback(int64_t since)
{
	uint8_t slot, app;

	start(plain, safe_after_5);
	slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	app = pair(RADIANT_ACT_WINDOW_APP, 2);
	radiant_act_set_sensor(&fx.core, fx.now, 0);
	(void)move_to(slot, 100);
	for (int k = 0; k < 2000 && !fx.core.at_fallback; k++) {
		advance(5);
	}
	advance(since);
	zassert_true(fx.core.at_fallback);
	return app;
}

/* 9: an app's move away, or its LOCK that takes the element elsewhere, ends *at
 * fallback*; a move there, a refused one and one that changes nothing do not. */
ZTEST(aero_kind, test_an_apps_command_and_at_fallback)
{
	uint8_t app;

	for (int i = 0; i < 2; i++) {
		int64_t since = i == 0 ? 100 : 3000;

		app = app_at_fallback(since);
		(void)move_to(app, 0);
		zassert_true(fx.core.at_fallback);
		expect(move_to(app, 101), ST(REJECTED), R(OUT_OF_RANGE));
		zassert_true(fx.core.at_fallback);
		expect(move_to(app, 60), ST(EXECUTING), R(NONE));
		zassert_false(fx.core.at_fallback);

		app = app_at_fallback(since);
		(void)op(app, RADIANT_ACT_OP_LOCK);     /* at 0, the fallback */
		zassert_true(fx.core.at_fallback);
		app = app_at_fallback(since);
		fx.aero.cfg.lock_position = 80;
		(void)op(app, RADIANT_ACT_OP_LOCK);
		zassert_false(fx.core.at_fallback);
	}
	/* where it is, part way; and a move there that is then stopped */
	for (int64_t since = 100; since < 130; since += 5) {
		app = app_at_fallback(since);
		fx.aero.cfg.lock_where_it_is = true;
		(void)op(app, RADIANT_ACT_OP_LOCK);
		zassert_false(fx.core.at_fallback, "%d", (int)since);
	}
	app = app_at_fallback(100);
	(void)move_to(app, 0);
	(void)op(app, RADIANT_ACT_OP_STOP);
	zassert_false(fx.core.at_fallback);
	/* its LOCK there, given up part way by UNLOCK */
	app = app_at_fallback(100);
	(void)op(app, RADIANT_ACT_OP_LOCK);
	zassert_true(fx.core.at_fallback);
	(void)op(app, RADIANT_ACT_OP_UNLOCK);
	zassert_is_null(radiant_act_motion(&fx.core));
	zassert_false(fx.core.at_fallback);
}

static void automatic_to_100(uint8_t *slot)
{
	start(plain, NULL);
	*slot = pair(RADIANT_ACT_WINDOW_REMOTE, 1);
	fx.core.mode = ST(MODE_AUTOMATIC);
	radiant_act_aero_inputs(&fx.core, fx.now, true);
	zassert_true(radiant_act_aero_automatic(&fx.core, fx.now, 100,
						RADIANT_ACT_AERO_DR_SPEED, -1));
	advance(300);
	zassert_not_null(radiant_act_motion(&fx.core));
}

/* 8 rule 1, ruling 49: a rider's STOP or CANCEL that ended the automation's move
 * overrides the automation, in teach too; one that ended nothing does not, and the
 * element's own fallback is not ended by one (9). */
ZTEST(aero_kind, test_a_riders_stop_and_the_automation)
{
	static const uint8_t stops[] = { RADIANT_ACT_OP_STOP, RADIANT_ACT_OP_CANCEL };

	for (size_t i = 0; i < 2 * ARRAY_SIZE(stops); i++) {
		uint8_t how = stops[i / 2];
		bool teach = i % 2 != 0;
		uint8_t slot;

		automatic_to_100(&slot);
		if (teach) {
			radiant_act_local_teach(&fx.core, fx.now, 0);
		}
		(void)op(slot, how);
		zassert_true(fx.core.override);
		if (teach) {
			radiant_act_local_teach(&fx.core, fx.now, 3);
		}
		zassert_equal(fx.core.mode, ST(MODE_MANUAL));
		advance(20000);
		zassert_equal(page1().position, teach ? page1().position : 0);
		zassert_false(radiant_act_aero_automatic(&fx.core, fx.now, 100,
							 RADIANT_ACT_AERO_DR_SPEED,
							 -1));

		automatic_to_100(&slot);
		advance(20000);                         /* there, at rest */
		(void)op(slot, how);
		zassert_false(fx.core.override);
		zassert_equal(fx.core.mode, ST(MODE_AUTOMATIC));
		radiant_act_set_battery(&fx.core, teach ? 3 : 8);
		zassert_true(fx.core.at_fallback);
		(void)op(slot, how);
		zassert_false(fx.core.override, "the fallback goes on");
		advance(2000);
		zassert_equal(page1().position, 0);
	}
}

static void decode_all(const uint8_t page[8], const uint8_t *data, size_t len)
{
	ACT_RX_PAGE(page, radiant_act_aero_page1, radiant_act_aero_page1_decode,
		    radiant_act_aero_page1_encode);
	ACT_RX_PAGE(page, radiant_act_aero_decl16, radiant_act_aero_decl16_decode,
		    radiant_act_aero_decl16_encode);
	ACT_RX_DATA(data, len, 2, radiant_act_aero_data, radiant_act_aero_data_decode,
		    radiant_act_aero_data_encode);
}

ZTEST(aero_kind, test_arbitrary_pages_to_the_decoders)
{
	act_rx_decode(decode_all);
}

/* Arbitrary frames and arbitrary commands (act_rx_sweep.h). */
ZTEST(aero_kind, test_arbitrary_input)
{
	start(vent, NULL);
	act_rx_sweep(&fx.core, &fx.now, 6000u, NULL);
	start(panel, NULL);
	act_rx_sweep(&fx.core, &fx.now, 6000u, NULL);
}

ZTEST_SUITE(aero_kind, NULL, NULL, NULL, no_override, NULL);
