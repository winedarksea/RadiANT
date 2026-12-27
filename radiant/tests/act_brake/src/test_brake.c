/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The brake kind (radiant_act_brake.c) on radiant_act_core: the cases of
 * docs/radiant-future-components.md section 3 and the scenarios of
 * tests/vectors/ecomp/traces/brake.json, written out against the C API
 * (the bytes are the trace's where it gives them).
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_brake.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_profile_actuator.h>
#include "../../act_rx_sweep.h"

#define PERIOD_MS 125    /* the brake's 4096 counts, 8 Hz */

static const uint8_t ADDR[6] = { 1, 2, 3, 4, 5, 0xC0 };

struct fx {
	struct radiant_act_core core;
	struct radiant_act_brake brake;
	struct radiant_act_config cfg;
	int64_t now;
	uint32_t rng;
	int notifies;
	uint8_t note[RADIANT_ACT_BRAKE_DATA_MAX];
	size_t note_len;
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

static const struct radiant_act_io IO = { .user = &fx, .random = rnd };

/* Device 1 (a lever switch alone) or device 2 (hydraulic with ABS); 3 is
 * device 2 whose maker lets a command turn ABS off (3.1, bit 20), and 4
 * device 1 with the same choice (no ABS: nothing to turn off). */
static void start(int device)
{
	memset(&fx, 0, sizeof(fx));
	fx.rng = 0x2468ACE1u;
	fx.now = 1000;
	if (device == 1 || device == 4) {
		zassert_ok(radiant_act_brake_init(&fx.brake, false,
						  RADIANT_ACT_BRAKE_DEMAND_SWITCH,
						  RADIANT_ACT_BRAKE_SRC_NONE,
						  RADIANT_ACT_BRAKE_SRC_NONE, 0));
	} else {
		zassert_ok(radiant_act_brake_init(&fx.brake, true,
						  RADIANT_ACT_BRAKE_DEMAND_SWITCH,
						  RADIANT_ACT_BRAKE_ENGAGE_PRESSURE,
						  RADIANT_ACT_BRAKE_EFFORT_PRESSURE,
						  8000));
	}
	fx.brake.abs_off_by_command = device >= 3;
	fx.brake.notify = note;
	fx.brake.notify_user = &fx;
	radiant_act_config_defaults(&fx.cfg, RADIANT_ACT_KIND_BRAKE);
	radiant_act_brake_configure(&fx.brake, &fx.cfg);
	fx.cfg.position = device == 1 || device == 4 ? 0x0201u : 0x0101u;
	zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg, &radiant_act_brake_ops,
					 &fx.brake, &IO, fx.now));
}

static void step_to(int64_t t)
{
	while (fx.now < t) {
		fx.now += (t - fx.now) < 5 ? (t - fx.now) : 5;
		radiant_act_advance(&fx.core, fx.now);
	}
}

static void message(uint8_t page[8])
{
	struct radiant_act_tx tx;

	radiant_act_radiant_message(&fx.core, fx.now, &tx);
	if (page != NULL) {
		memcpy(page, tx.packets[0], 8);
	}
	step_to(fx.now + PERIOD_MS);
}

/* Messages until (and including) the first with `page`; -1 if none of n. */
static int heard(int n, uint8_t want, uint8_t out[8])
{
	uint8_t p[8];

	for (int i = 0; i < n; i++) {
		message(p);
		if (p[0] == want) {
			if (out != NULL) {
				memcpy(out, p, 8);
			}
			return i;
		}
	}
	return -1;
}

static void page1(uint8_t out[8])
{
	radiant_act_page1(&fx.core, out);
}

static uint8_t nib(char ch)
{
	return (uint8_t)(ch <= '9' ? ch - '0' : ch - 'A' + 10);
}

static void expect_hex(const uint8_t *got, const char *hex, size_t n)
{
	uint8_t want[RADIANT_ACT_BRAKE_DATA_MAX];

	for (size_t i = 0; i < n; i++) {
		want[i] = (uint8_t)(nib(hex[2 * i]) << 4 | nib(hex[2 * i + 1]));
	}
	zassert_mem_equal(got, want, n, "bytes differ from %s", hex);
}

static struct radiant_act_brake_p1 p1(void)
{
	uint8_t raw[8];
	struct radiant_act_brake_p1 p;

	page1(raw);
	zassert_ok(radiant_act_brake_p1_decode(raw, &p));
	return p;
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

static int pair_app(void)
{
	int slot;

	zassert_ok(radiant_act_open_window(&fx.core, fx.now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	static const uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	struct radiant_act_proc *p;
	uint8_t cp = 0;

	slot = radiant_act_ble_pair(&fx.core, fx.now, ADDR);
	zassert_true(slot >= 0, "pair %d", slot);
	p = radiant_act_ble_command(&fx.core, fx.now, (uint8_t)slot, request,
				    sizeof(request), &cp);
	zassert_not_null(p, "Request Control: cp %u", cp);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED, "Request Control: %u/%u",
		      p->state, p->reason);
	return slot;
}

static struct radiant_act_proc *ble(int slot, const uint8_t *body, size_t len,
				    uint8_t *cp)
{
	return radiant_act_ble_command(&fx.core, fx.now, (uint8_t)slot, body,
				       len, cp);
}

/* ── Device 1: a lever switch alone (3.3, section 6 device 1) ───────────── */

ZTEST(act_brake, test_device1_lever_switch_alone)
{
	uint8_t p[8];
	uint8_t v[RADIANT_ACT_BRAKE_DATA_MAX];

	start(1);
	zassert_true(radiant_act_declaration(&fx.core, 0, p));
	/* the common declarations first; find 16 */
	for (uint8_t i = 0; radiant_act_declaration(&fx.core, i, p); i++) {
		if (p[1] == 16u) {
			break;
		}
	}
	expect_hex(p, "391001FDFD19FFFF", 8); /* 250 ms (review 10) */
	page1(p);
	expect_hex(p, "01C00000FCFD00FF", 8);
	zassert_false(radiant_act_declaration(&fx.core, 99, p));
	for (int i = 0; i < 3; i++) {
		message(NULL);
	}
	radiant_act_brake_lever(&fx.core, fx.now, true, -1);
	page1(p);
	expect_hex(p, "01D1010000FD00FF", 8);
	zassert_equal(fx.notifies, 1);
	expect_hex(fx.note, "00000D010000FD00", 8);
	zassert_equal(radiant_act_brake_data(&fx.core, v, sizeof(v)), 8);
	/* 3.7: the edge goes out at once and on the two messages after it */
	for (int i = 0; i < 3; i++) {
		struct radiant_act_brake_p1 q;

		message(p);
		zassert_equal(p[0], 1u, "message %d after the edge is page %u", i,
			      p[0]);
		zassert_ok(radiant_act_brake_p1_decode(p, &q));
		zassert_equal(q.demand, 1u);
		zassert_equal(q.count, 1u);
	}
	radiant_act_brake_lever(&fx.core, fx.now, false, -1);
	zassert_equal(events(RADIANT_ACT_BRAKE_EV_SUMMARY, p), 1);
	zassert_equal(p[4] | p[5] << 8, 0, "application number");
	zassert_true(heard(8, 3, p) >= 0, "page 3 within 8 messages");
	zassert_equal(p[1] | p[2] << 8, 0, "page 3 application 0");
	/* no ABS: page 2 is not a page of this brake */
	zassert_false(radiant_act_brake_ops.kind_page(&fx.core, 2, p));
	/* Set ABS Mode is not in its command set */
	zassert_false(radiant_act_takes(&fx.core, RADIANT_ACT_BRAKE_OP_SET_ABS_MODE));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_CALIBRATE));
	zassert_true(radiant_act_takes(&fx.core, RADIANT_ACT_OP_RESET_COUNTERS));
	zassert_false(radiant_act_takes(&fx.core, RADIANT_ACT_OP_MOVE_TO));
}

/* ── Packet loss: a short press between two pages is still counted ─────── */

ZTEST(act_brake, test_short_press_between_pages_counted)
{
	uint8_t p[8];
	struct radiant_act_brake_p1 q;
	int seen = 0;

	start(1);
	for (int i = 0; i < 6; i++) {
		message(NULL);
	}
	radiant_act_brake_lever(&fx.core, fx.now, true, -1);
	step_to(fx.now + 60);
	radiant_act_brake_lever(&fx.core, fx.now, false, -1);
	step_to(fx.now + 40);
	for (int i = 0; i < 2; i++) {
		message(p);
		zassert_equal(p[0], 1u);
		zassert_ok(radiant_act_brake_p1_decode(p, &q));
		zassert_equal(q.count, 1u);
		zassert_equal(q.demand, 0u);
		zassert_true(q.change_age >= 4u && q.change_age <= 30u, "age %u",
			     q.change_age);
		seen++;
	}
	zassert_equal(seen, 2);
	zassert_equal(fx.brake.count, 1u);
}

/* ── Device 2: three signals apart, an ABS episode, the summary ─────────── */

ZTEST(act_brake, test_device2_abs_episode_and_summary)
{
	uint8_t p[8];
	uint8_t ev[8];
	struct radiant_act_brake_p1 q;
	struct radiant_act_brake_p2 a;
	uint8_t v[RADIANT_ACT_BRAKE_DATA_MAX];

	start(2);
	(void)pair_app();
	radiant_act_brake_lever(&fx.core, fx.now, true, -1);
	q = p1();
	zassert_equal(q.demand, 1u);
	zassert_equal(q.engagement, 0u);
	zassert_equal(q.count, 0u, "demand alone is not an application here");
	radiant_act_brake_engage(&fx.core, fx.now, true, 35);
	page1(p);
	expect_hex(p, "01520100002301FF", 8);
	radiant_act_brake_abs_cycle(&fx.core, fx.now);
	zassert_equal(p1().abs, RADIANT_ACT_BRAKE_ABS_INTERVENING);
	zassert_true(radiant_act_brake_ops.kind_page(&fx.core, 2, p));
	zassert_ok(radiant_act_brake_p2_decode(p, &a));
	zassert_equal(a.episodes, 1u);
	zassert_equal(a.cycles, 1u);
	radiant_act_brake_abs_cycle(&fx.core, fx.now);
	radiant_act_brake_engage(&fx.core, fx.now, true, 62);
	step_to(fx.now + 300);
	radiant_act_brake_abs_cycle(&fx.core, fx.now);
	q = p1();
	zassert_equal(q.demand, 1u);
	zassert_equal(q.engagement, 1u);
	zassert_equal(q.effort, 62u);
	zassert_equal(q.abs, RADIANT_ACT_BRAKE_ABS_INTERVENING);
	zassert_equal(q.count, 1u, "a modulation cycle is not an application");
	zassert_true(radiant_act_brake_ops.kind_page(&fx.core, 2, p));
	/* SEQ 6: every count change is a new snapshot (12.5) */
	expect_hex(p, "0216010100030000", 8);
	radiant_act_brake_abs_end(&fx.core, fx.now);
	zassert_equal(events(RADIANT_ACT_BRAKE_EV_ABS_EPISODE, ev), 1);
	zassert_equal(ev[4] | ev[5] << 8, 1, "episode count");
	zassert_equal(ev[6] | ev[7] << 8, 30, "episode duration, 10 ms");
	zassert_equal(p1().abs, RADIANT_ACT_BRAKE_ABS_READY);
	radiant_act_brake_apply(&fx.core, fx.now, false, 0);
	zassert_equal(events(RADIANT_ACT_BRAKE_EV_SUMMARY, ev), 1);
	zassert_equal(ev[6], 62u, "peak effort");
	zassert_equal(ev[7], 1u, "ABS episodes during it");
	q = p1();
	zassert_equal(q.demand, 0u);
	zassert_equal(q.engagement, 0u);
	zassert_equal(q.count, 1u);
	zassert_true(heard(8, 3, p) >= 0, "page 3 within 8 messages");
	zassert_equal(p[1] | p[2] << 8, 0);
	zassert_equal(p[6] | p[7] << 8, 30, "duration 300 ms");
	zassert_true(heard(8, 4, p) >= 0, "page 4");
	expect_hex(p, "04003E01FDFFFDFF", 8);
	zassert_true(heard(8, 5, p) >= 0, "page 5 (feature bit 18)");
	expect_hex(p, "0500FDFFFDFFFFFF", 8);
	/* after 8 messages since the start of the check (trace: change age
	 * 100) the Data read */
	zassert_equal(radiant_act_brake_data(&fx.core, v, sizeof(v)), 8);
	zassert_equal(v[3] | v[4] << 8, 1);
	zassert_equal(v[6], 0u);
	zassert_equal(v[7], 1u);
}

/* The summaries go out in two passes, then stop. */
ZTEST(act_brake, test_summary_two_passes)
{
	uint8_t p[8];
	int n3 = 0;

	start(2);
	radiant_act_brake_apply(&fx.core, fx.now, true, 40);
	step_to(fx.now + 200);
	radiant_act_brake_apply(&fx.core, fx.now, false, 0);
	for (int i = 0; i < 64; i++) {
		message(p);
		n3 += p[0] == 3u;
	}
	zassert_equal(n3, 2);
	zassert_equal(fx.brake.sum_n, 0u);
}

/* ── Set ABS Mode: a Mode command, refused while riding (3.9, 3.12) ─────── */

ZTEST(act_brake, test_set_abs_mode_refused_while_riding)
{
	static const uint8_t set2[] = { 0x10, 2 };
	static const uint8_t move[] = { 0x28, 10 };
	static const uint8_t set9[] = { 0x10, 9 };
	struct radiant_act_proc *p;
	uint8_t cp = 0;
	uint8_t page[8];
	struct radiant_act_brake_p2 a;
	uint8_t seq;
	int slot;

	start(2);
	slot = pair_app();
	radiant_act_set_sensor(&fx.core, fx.now, 1);
	p = ble(slot, set2, sizeof(set2), &cp);
	zassert_not_null(p);
	zassert_equal(p->state, RADIANT_ACT_BLOCKED, "%u/%u", p->state, p->reason);
	zassert_equal(p->reason, RADIANT_ACT_R_NOT_STATIONARY);
	radiant_act_set_sensor(&fx.core, fx.now, 0);
	step_to(fx.now + 10);
	seq = fx.core.seq;
	p = ble(slot, set2, sizeof(set2), &cp);
	zassert_not_null(p);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED, "state %u reason %u",
		      p->state, p->reason);
	/* page 1 byte 6 changed: a new snapshot advances SEQ (12.5) */
	zassert_not_equal(fx.core.seq, seq);
	zassert_true(radiant_act_brake_ops.kind_page(&fx.core, 2, page));
	zassert_ok(radiant_act_brake_p2_decode(page, &a));
	zassert_equal(a.abs_mode, 2u);
	zassert_equal(a.category, 2u, "Trail: off-road or trail");
	/* the same mode again: completed, already */
	p = ble(slot, set2, sizeof(set2), &cp);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
	zassert_equal(p->reason, RADIANT_ACT_BASIS_ALREADY);
	/* out of the enumeration */
	p = ble(slot, set9, sizeof(set9), &cp);
	zassert_equal(p->state, RADIANT_ACT_REJECTED);
	zassert_equal(p->reason, RADIANT_ACT_R_OUT_OF_RANGE);
	/* no Motion class */
	p = ble(slot, move, sizeof(move), &cp);
	zassert_true(p == NULL || (p->state == RADIANT_ACT_REJECTED &&
				   p->reason == RADIANT_ACT_R_NOT_SUPPORTED));
	if (p == NULL) {
		zassert_equal(cp, RADIANT_ACT_CP_NOT_SUPPORTED, "cp %u", cp);
	}
	/* mode 0 is off, not offered without the maker's bit 20 (3.1) */
	{
		static const uint8_t set0[] = { 0x10, 0 };

		p = ble(slot, set0, sizeof(set0), &cp);
		zassert_equal(p->state, RADIANT_ACT_REJECTED);
		zassert_equal(p->reason, RADIANT_ACT_R_NOT_SUPPORTED);
		zassert_equal(p1().abs, RADIANT_ACT_BRAKE_ABS_READY);
	}
}

/* ── ABS off by command (3.1, owner ruling 2026-12-19) ──────────────────── */

ZTEST(act_brake, test_abs_off_not_offered_by_default)
{
	static const uint8_t set0[] = { 0x10, 0 };
	static const uint8_t set3[] = { 0x10, 3 };
	static const uint8_t set4[] = { 0x10, 4 };
	struct radiant_act_proc *p;
	uint8_t cp = 0;
	int64_t mode;
	int slot;

	start(2);
	zassert_false(fx.cfg.features & RADIANT_ACT_BRAKE_FB_ABS_OFF);
	slot = pair_app();
	/* stationary, a configuration app: everything else allows it */
	p = ble(slot, set0, sizeof(set0), &cp);
	zassert_not_null(p);
	zassert_equal(p->state, RADIANT_ACT_REJECTED, "%u/%u", p->state,
		      p->reason);
	zassert_equal(p->reason, RADIANT_ACT_R_NOT_SUPPORTED);
	zassert_equal(p1().abs, RADIANT_ACT_BRAKE_ABS_READY);
	/* parameter 21 unchanged (unset reads as the maker's default) */
	zassert_true(!radiant_act_param(&fx.core, RADIANT_ACT_BRAKE_P_ABS_MODE,
					&mode) || mode != 0);
	/* a mode past the last is still out of range, before not offered */
	p = ble(slot, set4, sizeof(set4), &cp);
	zassert_equal(p->reason, RADIANT_ACT_R_OUT_OF_RANGE);
	/* the other modes are unaffected */
	p = ble(slot, set3, sizeof(set3), &cp);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED, "%u/%u", p->state,
		      p->reason);
}

ZTEST(act_brake, test_abs_off_by_command_with_bit_20)
{
	static const uint8_t set0[] = { 0x10, 0 };
	static const uint8_t set1[] = { 0x10, 1 };
	struct radiant_act_proc *p;
	uint8_t cp = 0;
	uint8_t page[8];
	struct radiant_act_p49 d;
	int slot;

	start(3);
	radiant_act_page49(&fx.core, 0, page);
	zassert_ok(radiant_act_p49_decode(page, &d));
	zassert_true(d.features.features & RADIANT_ACT_BRAKE_FB_ABS_OFF,
		     "bit 20 declared");
	slot = pair_app();
	/* riding: blocked, as every Set ABS Mode */
	radiant_act_set_sensor(&fx.core, fx.now, 1);
	p = ble(slot, set0, sizeof(set0), &cp);
	zassert_equal(p->state, RADIANT_ACT_BLOCKED);
	zassert_equal(p->reason, RADIANT_ACT_R_NOT_STATIONARY);
	radiant_act_set_sensor(&fx.core, fx.now, 0);
	step_to(fx.now + 10);
	p = ble(slot, set0, sizeof(set0), &cp);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED, "%u/%u", p->state,
		      p->reason);
	zassert_equal(p1().abs, RADIANT_ACT_BRAKE_ABS_OFF, "off by rider");
	p = ble(slot, set1, sizeof(set1), &cp);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
	zassert_equal(p1().abs, RADIANT_ACT_BRAKE_ABS_READY);
}

ZTEST(act_brake, test_abs_off_bit_needs_abs)
{
	start(4);
	zassert_false(fx.cfg.features & RADIANT_ACT_BRAKE_FB_ABS_OFF);
	zassert_false(radiant_act_takes(&fx.core,
					RADIANT_ACT_BRAKE_OP_SET_ABS_MODE));
}

/* Calibrate routines 1-2 and Reset Counters group 1 (3.12). */
static int calibrated[3];

static int calibrate_ok(void *user, uint8_t routine)
{
	ARG_UNUSED(user);
	calibrated[routine % 3u]++;
	return 0;
}

static int calibrate_fails(void *user, uint8_t routine)
{
	ARG_UNUSED(user);
	ARG_UNUSED(routine);
	return -EIO;
}

ZTEST(act_brake, test_service_commands)
{
	static const uint8_t cal1[] = { 0x0E, 1 };
	static const uint8_t cal3[] = { 0x0E, 3 };
	static const uint8_t reset1[] = { 0x0F, 1 };
	static const uint8_t reset2[] = { 0x0F, 2 };
	struct radiant_act_proc *p;
	uint8_t cp = 0;
	int slot;
	uint8_t page[8];

	start(2);
	slot = pair_app();
	radiant_act_brake_abs_cycle(&fx.core, fx.now);
	radiant_act_brake_abs_cycle(&fx.core, fx.now);
	radiant_act_brake_wheel_lift(&fx.core);
	radiant_act_brake_abs_end(&fx.core, fx.now);
	/* service commands are the service tool's, not the app's (8) */
	p = ble(slot, cal1, sizeof(cal1), &cp);
	zassert_not_null(p, "cp %u", cp);
	zassert_equal(p->reason, RADIANT_ACT_R_NOT_PERMITTED);
	radiant_act_slot_of(&fx.core, (uint8_t)slot)->role = RADIANT_ACT_ROLE_SERVICE;
	step_to(fx.now + 10);
	fx.brake.calibrate = calibrate_ok;
	p = ble(slot, cal1, sizeof(cal1), &cp);
	zassert_not_null(p, "cp %u", cp);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED, "%u/%u", p->state, p->reason);
	zassert_equal(events(RADIANT_ACT_EV_CALIBRATION, NULL), 1);
	p = ble(slot, cal3, sizeof(cal3), &cp);
	zassert_equal(p->state, RADIANT_ACT_REJECTED);
	zassert_equal(p->reason, RADIANT_ACT_R_NOT_SUPPORTED);
	p = ble(slot, reset2, sizeof(reset2), &cp);
	zassert_equal(p->state, RADIANT_ACT_REJECTED);
	p = ble(slot, reset1, sizeof(reset1), &cp);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
	zassert_true(radiant_act_brake_ops.kind_page(&fx.core, 2, page));
	expect_hex(&page[3], "0000000000", 5);
}

/* ── The 3.3 fallback: the engagement sensor fails with the lever held ──── */

ZTEST(act_brake, test_engagement_sensor_fallback)
{
	uint8_t p[8];
	int n53 = 0;

	start(2);
	radiant_act_brake_apply(&fx.core, fx.now, true, 50);
	zassert_equal(fx.brake.count, 1u);
	zassert_equal(radiant_act_brake_application_signal(&fx.brake), 1);
	radiant_act_brake_engagement_sensor(&fx.core, fx.now, false, true);
	zassert_equal(events(RADIANT_ACT_EV_FAULT_RAISED, NULL), 1);
	page1(p);
	expect_hex(p, "0192010000FE09FF", 8);
	radiant_act_p53_fault_encode(0, fx.core.nfaults, &fx.core.faults[0], p);
	expect_hex(p, "350010010403FFFF", 8);
	/* demand carries the signal: still applied, no new application */
	zassert_equal(radiant_act_brake_application_signal(&fx.brake), 1);
	zassert_equal(fx.brake.count, 1u);
	zassert_equal(fx.core.mode, RADIANT_ACT_MODE_MANUAL,
		      "the fault is raised not degraded");
	for (int i = 0; i < 40; i++) {
		message(p);
		n53 += p[0] == 53u;
	}
	zassert_true(n53 >= 1);
	radiant_act_brake_lever(&fx.core, fx.now, false, -1);
	zassert_equal(events(RADIANT_ACT_BRAKE_EV_SUMMARY, NULL), 1);
	zassert_equal(fx.brake.app_signal, 0u);
	zassert_equal(p1().engagement, RADIANT_ACT_BRAKE_NOT_AVAILABLE);
	radiant_act_brake_engagement_sensor(&fx.core, fx.now, true, true);
	zassert_equal(events(RADIANT_ACT_EV_FAULT_CLEARED, NULL), 1);
	zassert_equal(fx.core.nfaults, 0u);
	zassert_equal(p1().engagement, 0u);
	zassert_false(p1().fault);
	n53 = 0;
	for (int i = 0; i < 64; i++) {
		message(p);
		n53 += p[0] == 53u;
	}
	zassert_equal(n53, 0, "a cleared fault leaves page 53's rotation");
}

/* With neither demand nor engagement available the signal is silent. */
ZTEST(act_brake, test_neither_available)
{
	start(2);
	fx.brake.demand = RADIANT_ACT_BRAKE_NOT_AVAILABLE;
	radiant_act_brake_engagement_sensor(&fx.core, fx.now, false, false);
	zassert_equal(radiant_act_brake_application_signal(&fx.brake), -1);
	zassert_equal(fx.brake.app_signal, 0u);
}

/* ── Faults: a notice keeps the bit clear; a severe one goes first (2.14) ── */

ZTEST(act_brake, test_notice_and_severe_fault_order)
{
	const struct radiant_act_fault notice = { 0, 8, 9, 0xFF };
	const struct radiant_act_fault severe = { 2, 9, 10, 0xFF };
	uint8_t p[8];

	start(2);
	radiant_act_raise_fault(&fx.core, &notice, true);
	zassert_false(p1().fault);
	radiant_act_p53_fault_encode(0, fx.core.nfaults, &fx.core.faults[0], p);
	expect_hex(p, "350010000809FFFF", 8);
	radiant_act_raise_fault(&fx.core, &severe, false);
	zassert_true(p1().fault);
	radiant_act_p53_fault_encode(0, fx.core.nfaults, &fx.core.faults[0], p);
	expect_hex(p, "35002002090AFFFF", 8);
	radiant_act_p53_fault_encode(1, fx.core.nfaults, &fx.core.faults[1], p);
	expect_hex(p, "350021000809FFFF", 8);
	zassert_true(radiant_act_clear_fault(&fx.core, &severe));
	zassert_false(p1().fault);
}

/* ── Change age, effort, declarations, parameters ───────────────────────── */

ZTEST(act_brake, test_change_age_saturates)
{
	start(1);
	zassert_equal(p1().change_age, 0xFCu, "no edge yet");
	radiant_act_brake_lever(&fx.core, fx.now, true, -1);
	zassert_equal(p1().change_age, 0u);
	step_to(fx.now + 1234);
	zassert_equal(p1().change_age, 123u);
	step_to(fx.now + 2000);
	zassert_equal(p1().change_age, 0xFCu);
}

ZTEST(act_brake, test_page1_byte7_is_free)
{
	uint8_t p[8];

	start(2);
	radiant_act_brake_apply(&fx.core, fx.now, true, 90);
	memset(p, 0xAA, sizeof(p));
	radiant_act_brake_ops.page1(&fx.core, p);
	zassert_equal(p[7], 0xAAu, "the kind leaves byte 7 to the core");
	page1(p);
	zassert_equal(p[7], 0xFFu, "no X_AUTH: 0xFF");
}

ZTEST(act_brake, test_declarations_and_policy)
{
	uint8_t p[8];
	struct radiant_act_p49 d;
	bool have16 = false;
	bool have17 = false;

	start(2);
	for (uint8_t i = 0; radiant_act_declaration(&fx.core, i, p); i++) {
		if (p[1] == 16u) {
			zassert_equal(p[2], 1u);
			zassert_equal(p[3], 1u);
			zassert_equal(p[4], 2u);
			zassert_equal(p[5], RADIANT_ACT_BRAKE_REFRESH_MIN_10MS,
				      "250 ms: one the brake meets (review 10)");
			have16 = true;
		}
		if (p[1] == 17u) {
			expect_hex(p, "391109401FFFFFFF", 8);
			have17 = true;
		}
	}
	zassert_true(have16 && have17);
	radiant_act_page49(&fx.core, 1, p);
	zassert_ok(radiant_act_p49_decode(p, &d));
	zassert_equal(d.policy.latency_radiant, RADIANT_ACT_LATENCY_NO_COMMAND);
	zassert_equal(d.policy.comm_loss, RADIANT_ACT_COMM_NOT_APPLICABLE);
	radiant_act_page49(&fx.core, 0, p);
	zassert_ok(radiant_act_p49_decode(p, &d));
	zassert_equal(d.features.features & 0x70000u, 0x70000u, "bits 16-18");
	zassert_equal(d.features.features & RADIANT_ACT_BRAKE_FB_RECORDS, 0u);
}

ZTEST(act_brake, test_parameters)
{
	int64_t v;
	const struct radiant_act_param_def *pd;

	start(2);
	zassert_true(radiant_act_param(&fx.core, RADIANT_ACT_BRAKE_P_REFRESH, &v));
	zassert_equal(v, 25);
	pd = radiant_act_param_def(&fx.core, RADIANT_ACT_BRAKE_P_REFRESH);
	zassert_equal(pd->minimum, 25, "nothing shorter than 2 messages");
	zassert_true(pd->minimum * 10 >= RADIANT_ACT_BRAKE_P1_EVERY * PERIOD_MS);
	zassert_true(radiant_act_param(&fx.core, RADIANT_ACT_BRAKE_P_ABS_MODE, &v));
	zassert_equal(v, 1);
	pd = radiant_act_param_def(&fx.core, RADIANT_ACT_BRAKE_P_ABS_MODE);
	zassert_not_null(pd);
	zassert_equal(pd->flags & RADIANT_ACT_PD_WRITABLE, 0u, "set with 0x10");
	zassert_equal(strcmp(pd->enum_names[2], "Trail"), 0);
	pd = radiant_act_param_def(&fx.core, RADIANT_ACT_BRAKE_P_OVER_TEMP);
	zassert_equal(pd->type, RADIANT_ACT_T_S16);
	zassert_is_null(radiant_act_param_def(&fx.core, 22));
}

ZTEST(act_brake, test_init_needs_demand_or_engagement)
{
	struct radiant_act_brake b;

	zassert_equal(radiant_act_brake_init(&b, false, RADIANT_ACT_BRAKE_SRC_NONE,
					     RADIANT_ACT_BRAKE_SRC_NONE,
					     RADIANT_ACT_BRAKE_SRC_NONE, 0),
		      -EINVAL);
}

/* No BLE: the kind notifies nothing. */
ZTEST(act_brake, test_no_ble_no_notify)
{
	start(1);
	fx.core.cfg.has_ble = false;
	radiant_act_brake_lever(&fx.core, fx.now, true, -1);
	zassert_equal(fx.notifies, 0);
}

/* Review 4 (3.12): Calibrate runs the device's routine through its hook;
 * without one it is refused, a failing one ends *failed: sensor*, and a
 * success clears calibration-needed and advances the configuration. */
ZTEST(act_brake, test_calibrate_hook)
{
	static const uint8_t cal1[] = { 0x0E, 1 };
	static const uint8_t cal2[] = { 0x0E, 2 };
	struct radiant_act_proc *p;
	uint8_t cp = 0;
	uint8_t rev;
	int slot;

	start(2);
	slot = pair_app();
	radiant_act_slot_of(&fx.core, (uint8_t)slot)->role = RADIANT_ACT_ROLE_SERVICE;
	step_to(fx.now + 10);
	p = ble(slot, cal1, sizeof(cal1), &cp);
	zassert_equal(p->state, RADIANT_ACT_REJECTED);
	zassert_equal(p->reason, RADIANT_ACT_R_NOT_SUPPORTED);
	zassert_equal(events(RADIANT_ACT_EV_CALIBRATION, NULL), 0);
	fx.brake.calibrate = calibrate_fails;
	p = ble(slot, cal1, sizeof(cal1), &cp);
	zassert_equal(p->state, RADIANT_ACT_FAILED);
	zassert_equal(p->reason, RADIANT_ACT_R_SENSOR);
	radiant_act_brake_calibration_needed(&fx.core, true);
	zassert_true(p1().calibration_needed);
	memset(calibrated, 0, sizeof(calibrated));
	fx.brake.calibrate = calibrate_ok;
	rev = fx.core.config_rev;
	p = ble(slot, cal2, sizeof(cal2), &cp);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED, "%u/%u", p->state, p->reason);
	zassert_equal(calibrated[2], 1);
	zassert_equal(fx.core.config_rev, (uint8_t)(rev + 1u));
	zassert_false(p1().calibration_needed);
	zassert_equal(events(RADIANT_ACT_EV_CALIBRATION, NULL), 1);
}

/* Review 10 (3.6): effort is unknown until the sensor reads; a value out
 * of 0-100 and not a sentinel is not stored. Review 9 (12.5): page 2's
 * counts advance SEQ. */
ZTEST(act_brake, test_effort_unknown_and_count_seq)
{
	uint8_t seq;

	start(2);
	zassert_equal(fx.brake.effort, 0xFF);
	radiant_act_brake_apply(&fx.core, fx.now, true, 40);
	zassert_equal(fx.brake.effort, 40);
	radiant_act_brake_apply(&fx.core, fx.now, true, 150);
	zassert_equal(fx.brake.effort, 40);
	seq = p1().seq;
	radiant_act_brake_abs_cycle(&fx.core, fx.now);
	zassert_not_equal(p1().seq, seq);
	seq = p1().seq;
	radiant_act_brake_abs_cycle(&fx.core, fx.now);
	zassert_not_equal(p1().seq, seq);
	seq = p1().seq;
	radiant_act_brake_wheel_lift(&fx.core);
	zassert_not_equal(p1().seq, seq);
}

/* Review 10 (3.7): while applied, page 1 goes at least every P1_EVERY
 * messages, whatever else is due (an event burst, a summary, page 2), so
 * the declared refresh interval is met with no packet lost: a press, a
 * release and a held second press, as the reviewer's relay probe. */
ZTEST(act_brake, test_page1_meets_the_refresh_interval_while_applied)
{
	uint8_t p[8];
	uint8_t decl[8];
	int64_t last = -1;
	int64_t worst = 0;
	int64_t refresh_ms = 0;
	int page1s = 0;

	start(1);
	for (uint8_t i = 0; radiant_act_declaration(&fx.core, i, decl); i++) {
		if (decl[1] == 16u) {
			refresh_ms = (int64_t)decl[5] * 10;
		}
	}
	zassert_equal(refresh_ms, 250);
	for (int i = 0; i < 200; i++) {
		if (i == 0 || i == 6) {
			radiant_act_brake_lever(&fx.core, fx.now, true, -1);
		}
		if (i == 3) {
			radiant_act_brake_lever(&fx.core, fx.now, false, -1);
		}
		int64_t now = fx.now;

		message(p);
		if (i < 6) {
			continue;
		}
		if (p[0] == RADIANT_ACT_PAGE_STATE) {
			if (last >= 0 && now - last > worst) {
				worst = now - last;
			}
			last = now;
			page1s++;
		}
	}
	zassert_true(page1s >= 97, "page 1 in at least every other message (%d)", page1s);
	zassert_true(worst <= RADIANT_ACT_BRAKE_P1_EVERY * PERIOD_MS,
		     "page 1 gap %d ms while applied", (int)worst);
	zassert_true(worst <= refresh_ms);

	/* a stale-session clear window (14.1: page 48 and the answer, 4
	 * messages, ahead of every kind's schedule) is counted: page 1 goes
	 * in the first message after it */
	message(p);
	fx.core.stale = true;
	fx.core.stale_on = false;
	fx.core.stale_left = 4u;
	fx.core.stale_i = 0u;
	memset(fx.core.stale_page, 0xFF, 8);
	fx.core.stale_page[0] = RADIANT_ACT_PAGE_STATUS; /* the answer */
	for (int i = 0; i < 4; i++) {
		message(p);
		zassert_not_equal(p[0], RADIANT_ACT_PAGE_STATE, "window message %d", i);
	}
	message(p);
	zassert_equal(p[0], RADIANT_ACT_PAGE_STATE, "page 1 right after the window");
}

static void decode_all(const uint8_t page[8], const uint8_t *data, size_t len)
{
	struct radiant_act_brake_summary sum = { 0 };
	uint8_t quantity;
	uint16_t scale;

	ACT_RX_PAGE(page, radiant_act_brake_p1, radiant_act_brake_p1_decode,
		    radiant_act_brake_p1_encode);
	ACT_RX_PAGE(page, radiant_act_brake_p2, radiant_act_brake_p2_decode,
		    radiant_act_brake_p2_encode);
	ACT_RX_PAGE(page, radiant_act_brake_sources, radiant_act_brake_decl16_decode,
		    radiant_act_brake_decl16_encode);
	ACT_RX_ARGS(page, radiant_act_brake_decl17_decode, radiant_act_brake_decl17_encode,
		    (&quantity, &scale), (quantity, scale));
	ACT_RX_ARGS(page, radiant_act_brake_summary_decode, radiant_act_brake_summary_encode,
		    (&sum), (&sum, page[0]));
	for (uint8_t p = 3u; p <= 5u; p++) {
		(void)sweep_took("summary page", p,
				 page[0] == p && radiant_act_brake_summary_decode(page, &sum) == 0);
	}
	ACT_RX_DATA(data, len, 3, radiant_act_brake_data, radiant_act_brake_data_decode,
		    radiant_act_brake_data_encode);
}

ZTEST(act_brake, test_arbitrary_pages_to_the_decoders)
{
	act_rx_decode(decode_all);
}

/* Arbitrary frames and arbitrary commands (act_rx_sweep.h). */
ZTEST(act_brake, test_arbitrary_input)
{
	start(1);
	act_rx_sweep(&fx.core, &fx.now, 6000u, NULL);
	start(3);
	act_rx_sweep(&fx.core, &fx.now, 6000u, NULL);
}

ZTEST_SUITE(act_brake, NULL, NULL, NULL, NULL, NULL);
