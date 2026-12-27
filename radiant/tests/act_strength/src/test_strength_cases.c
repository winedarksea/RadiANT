/* SPDX-License-Identifier: Apache-2.0 */
/*
 * docs/radiant-strength.md rule by rule on radiant_act_strength.c, with the
 * component core and the BLE binding: counting and IDs (3.5), the velocity
 * rules (3.6), load (3.7), time (3.8), the schedule's guarantees and
 * history (4.6), the configuration commands (4.7), declarations (4.5) and
 * the BLE values (6.2).
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_strength.h>

#include "strength_fixture.h"
#include "../../act_rx_sweep.h"

#define VELOCITY (STRENGTH_BASE | RADIANT_STRENGTH_FB_VELOCITY)

static struct rig rig;

static void msg(uint8_t out[8])
{
	struct radiant_act_tx tx;

	radiant_act_radiant_message(&rig.core, rig.now, &tx);
	memcpy(out, tx.packets[0], 8);
	rig_advance(&rig, 125);
}

static int32_t attempt_hold(void)
{
	struct radiant_strength_attempt_in in;

	radiant_act_strength_attempt_init(&in);
	in.hold = true;
	return radiant_act_strength_attempt(&rig.core, rig.now, &in);
}

static int32_t end_set(uint8_t reason)
{
	return radiant_act_strength_end_set(&rig.core, rig.now, reason);
}

static const struct radiant_strength_set *last_set(void)
{
	zassert_true(rig.st.nsets > 0);
	return &rig.st.sets[rig.st.nsets - 1u];
}

/* ── 3.5 counting and identity ──────────────────────────────────────────── */

ZTEST(strength_cases, test_reps_are_the_counted_attempts)
{
	struct radiant_strength_attempt_in in;
	uint8_t p[8];

	rig_init(&rig, STRENGTH_BASE, NULL);
	radiant_act_strength_attempt_init(&in);
	in.failed = true;           /* failed: always not counted */
	in.counted = true;
	zassert_equal(radiant_act_strength_attempt(&rig.core, rig.now, &in), 0);
	zassert_equal(rig.st.att[0].flags & RADIANT_STRENGTH_AF_NOT_COUNTED,
		      RADIANT_STRENGTH_AF_NOT_COUNTED);
	zassert_equal(rig_attempt(&rig, 500, true), 1);
	in.failed = false;
	in.partial = true;          /* partial: the device's policy */
	zassert_equal(radiant_act_strength_attempt(&rig.core, rig.now, &in), 2);
	zassert_equal(end_set(RADIANT_STRENGTH_END_LOCAL), 0);
	radiant_act_strength_set_page(&rig.core, last_set(), 9, p);
	/* set 0, first attempt 0, 3 attempts, 2 reps, ended at the device */
	zassert_mem_equal(p, ((uint8_t[]){ 9, 0, 0, 0, 0, 3, 2, 9 }), 8);
}

ZTEST(strength_cases, test_attempt_cap_closes_the_set)
{
	rig_init(&rig, STRENGTH_BASE, NULL);
	for (int i = 0; i < RADIANT_STRENGTH_ATTEMPT_CAP; i++) {
		(void)rig_attempt(&rig, 500, true);
	}
	zassert_false(rig.st.has_current);
	zassert_equal(last_set()->end_reason, RADIANT_STRENGTH_END_CAP);
	zassert_equal(last_set()->attempts, 252);
	(void)rig_attempt(&rig, 500, true);
	zassert_true(rig.st.has_current);
	zassert_equal(rig.st.current.id, 1, "the next attempt opens a new set");
}

ZTEST(strength_cases, test_ids_never_repeat_in_a_session)
{
	uint32_t session;

	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_attempt(&rig, 500, true);
	session = rig.core.session_id;
	rig.st.next_attempt = 0xFFFF;
	zassert_equal(rig_attempt(&rig, 500, true), 0xFFFF);
	/* 0xFFFF used: the set closes (7) and a new session starts first */
	zassert_equal(rig_attempt(&rig, 500, true), 0);
	zassert_not_equal(rig.core.session_id, session);
	zassert_equal(last_set()->end_reason, RADIANT_STRENGTH_END_SESSION);
	zassert_equal(rig.st.current.id, 0);
}

ZTEST(strength_cases, test_page1_none_yet_is_a_bit)
{
	uint8_t p[8];

	rig_init(&rig, VELOCITY, NULL);
	rig.core.kind->page1(&rig.core, p);
	/* no attempt, no set: low bytes 0xFF, both bits clear, VL 0xFE */
	zassert_equal(p[2], 0xFF);
	zassert_equal(p[3], 0xFF);
	zassert_equal(p[5] & 0x60, 0);
	zassert_equal(p[6], 0xFE);
	(void)rig_attempt(&rig, 500, true);
	rig.core.kind->page1(&rig.core, p);
	zassert_equal(p[5] & 0x61, 0x61);
	zassert_equal(p[4], 1);
}

/* ── 3.6 velocity rules ─────────────────────────────────────────────────── */

static void example_set(bool vl_first)
{
	struct radiant_strength_config sc = {
		.max_rate = 120, .stored_sets = 8, .stored_attempts = 64,
		.vl_first = vl_first,
	};

	rig_init(&rig, VELOCITY, &sc);
	(void)rig_attempt(&rig, 500, true);
	(void)rig_attempt(&rig, 800, false);   /* uncounted: not eligible */
	(void)rig_attempt(&rig, 600, true);
	(void)rig_attempt(&rig, 450, true);
	(void)end_set(RADIANT_STRENGTH_END_LOCAL);
}

ZTEST(strength_cases, test_velocity_example_of_3_6)
{
	uint8_t p[8];

	example_set(false);
	radiant_act_strength_set_page(&rig.core, last_set(), 13, p);
	/* fastest 600 (attempt 2), mean 517 */
	zassert_mem_equal(p, ((uint8_t[]){ 13, 0, 0x58, 0x02, 0x05, 0x02, 2,
					   0xFF }), 8);
	zassert_equal(radiant_act_strength_velocity_loss(&rig.core, last_set()),
		      25);
	example_set(true);
	zassert_equal(radiant_act_strength_velocity_loss(&rig.core, last_set()),
		      10);
	radiant_act_strength_set_page(&rig.core, last_set(), 11, p);
	zassert_equal(p[4] & 0x20, 0x20, "set flag bit 5: V_ref the first");
}

ZTEST(strength_cases, test_holds_are_never_eligible)
{
	uint8_t p[8];

	rig_init(&rig, VELOCITY, NULL);
	(void)attempt_hold();
	(void)attempt_hold();
	(void)end_set(RADIANT_STRENGTH_END_LOCAL);
	zassert_equal(rig.st.att[0].mcv, 0xFFFE);
	zassert_equal(radiant_act_strength_velocity_loss(&rig.core, last_set()),
		      0xFE);
	radiant_act_strength_set_page(&rig.core, last_set(), 13, p);
	zassert_mem_equal(&p[2], ((uint8_t[]){ 0xFE, 0xFF, 0xFE, 0xFF, 0xFF }),
			  5);
}

ZTEST(strength_cases, test_without_bit_16_velocity_is_not_supported)
{
	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_attempt(&rig, 500, true);
	zassert_equal(rig.st.att[0].mcv, 0xFFFD);
	zassert_equal(radiant_act_strength_velocity_loss(&rig.core,
							 &rig.st.current), 0xFD);
}

ZTEST(strength_cases, test_velocity_loss_rounds_halves_up)
{
	rig_init(&rig, VELOCITY, NULL);
	(void)rig_attempt(&rig, 1000, true);
	(void)rig_attempt(&rig, 875, true);    /* 12.5 % */
	zassert_equal(radiant_act_strength_velocity_loss(&rig.core,
							 &rig.st.current), 13);
	(void)rig_attempt(&rig, 1100, true);   /* faster than V_ref: never < 0 */
	zassert_equal(radiant_act_strength_velocity_loss(&rig.core,
							 &rig.st.current), 0);
}

/* ── 3.7 load ───────────────────────────────────────────────────────────── */

ZTEST(strength_cases, test_set_load_is_the_highest_counted_total)
{
	struct radiant_strength_attempt_in in;
	uint8_t p[8];

	rig_init(&rig, STRENGTH_BASE | RADIANT_STRENGTH_FB_LOAD, NULL);
	radiant_act_strength_attempt_init(&in);
	in.d[RADIANT_STRENGTH_D_LOAD][0] = 1600;
	(void)radiant_act_strength_attempt(&rig.core, rig.now, &in);
	in.d[RADIANT_STRENGTH_D_LOAD][0] = 2400;
	in.counted = false;                     /* not counted: not the set's */
	(void)radiant_act_strength_attempt(&rig.core, rig.now, &in);
	in.d[RADIANT_STRENGTH_D_LOAD][0] = 1800;
	in.counted = true;
	(void)radiant_act_strength_attempt(&rig.core, rig.now, &in);
	(void)end_set(RADIANT_STRENGTH_END_LOCAL);
	radiant_act_strength_set_page(&rig.core, last_set(), 12, p);
	zassert_equal(p[6] | p[7] << 8, 1800);
	zassert_equal(last_set()->flags & 0x40, 0x40, "the load varied");
	/* one-sided: the left side is not supported; unknown is 0xFFFF */
	radiant_act_strength_attempt_init(&in);
	(void)radiant_act_strength_attempt(&rig.core, rig.now, &in);
	radiant_act_strength_detail_page(&rig.st.att[rig.st.natt - 1u], 6, p);
	zassert_mem_equal(&p[2], ((uint8_t[]){ 0xFF, 0xFF, 0xFD, 0xFF, 0xFF,
					       0xFF }), 6);
}

/* ── 3.8 time ───────────────────────────────────────────────────────────── */

ZTEST(strength_cases, test_rest_timeout_is_rest_not_set)
{
	uint8_t p[8];

	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_attempt(&rig, 500, true);
	rig_advance(&rig, 3000);
	(void)rig_attempt(&rig, 500, true);
	rig_advance(&rig, 31000);
	zassert_false(rig.st.has_current);
	zassert_equal(last_set()->end_reason, RADIANT_STRENGTH_END_REST_TIMEOUT);
	zassert_equal(last_set()->duration_ms, 3000);
	rig_advance(&rig, 5000);
	(void)rig_attempt(&rig, 500, true);
	radiant_act_strength_set_page(&rig.core, &rig.st.current, 11, p);
	zassert_equal(p[2] | p[3] << 8, 36, "rest since the last attempt");
}

ZTEST(strength_cases, test_rest_timeout_zero_never_closes)
{
	static const uint8_t never[] = { RADIANT_ACT_OP_SET_PARAMETER, 16, 0, 0 };

	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_bond(&rig, 0);
	zassert_equal(rig_command(&rig, 0, never, sizeof(never), NULL, NULL), 1);
	(void)rig_attempt(&rig, 500, true);
	rig_advance(&rig, 120000);
	zassert_true(rig.st.has_current);
}

ZTEST(strength_cases, test_end_set_finalizes_an_attempt_in_progress)
{
	static const uint8_t end[] = { RADIANT_STRENGTH_OP_END_SET };

	rig_init(&rig, VELOCITY, NULL);
	(void)rig_bond(&rig, 0);
	(void)rig_attempt(&rig, 500, true);
	radiant_act_strength_begin_attempt(&rig.core, rig.now);
	zassert_equal(rig_command(&rig, 0, end, sizeof(end), NULL, NULL), 1);
	zassert_equal(last_set()->attempts, 2);
	zassert_equal(last_set()->reps, 1);
	zassert_equal(rig.st.att[1].flags & 0x09, 0x09, "partial, not counted");
	zassert_equal(rig.st.att[1].mcv, 0xFFFE);
	zassert_equal(last_set()->end_reason, RADIANT_STRENGTH_END_COMMAND);
}

ZTEST(strength_cases, test_empty_set_has_no_duration)
{
	static const uint8_t start[] = { RADIANT_STRENGTH_OP_START_SET, 0 };
	static const uint8_t end[] = { RADIANT_STRENGTH_OP_END_SET };
	uint8_t p[8];

	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_bond(&rig, 0);
	zassert_equal(rig_command(&rig, 0, start, sizeof(start), NULL, NULL), 1);
	rig_advance(&rig, 4000);
	zassert_equal(rig_command(&rig, 0, end, sizeof(end), NULL, NULL), 1);
	radiant_act_strength_set_page(&rig.core, last_set(), 9, p);
	zassert_mem_equal(p, ((uint8_t[]){ 9, 0, 0, 0, 0, 0, 0, 1 }), 8);
	zassert_equal(last_set()->duration_ms, 0);
}

/* ── 4.7 commands ───────────────────────────────────────────────────────── */

static bool status_reason(uint8_t opcode, uint8_t reason)
{
	struct radiant_ble_ecomp_msg m;

	while (rig_pop(&rig, &m)) {
		if (m.chr == RADIANT_BLE_ECOMP_CHR_STATUS && m.data[0] == 1u &&
		    m.data[4] == opcode && m.data[6] == reason) {
			return true;
		}
	}
	return false;
}

ZTEST(strength_cases, test_start_set_and_its_refusals)
{
	static const uint8_t start8[] = { RADIANT_STRENGTH_OP_START_SET, 8 };
	static const uint8_t start253[] = { RADIANT_STRENGTH_OP_START_SET, 253 };
	static const uint8_t end[] = { RADIANT_STRENGTH_OP_END_SET };
	static const uint8_t tare[] = { RADIANT_STRENGTH_OP_TARE };
	uint8_t resp[8];
	size_t n;

	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_bond(&rig, 0);
	zassert_equal(rig_command(&rig, 0, start253, sizeof(start253), NULL,
				  NULL), RADIANT_ACT_CP_INVALID_PARAMETER);
	zassert_equal(rig_command(&rig, 0, start8, sizeof(start8), resp, &n), 1);
	zassert_equal(n, 2);
	zassert_mem_equal(resp, ((uint8_t[]){ 0, 0 }), 2, "set ID 0");
	zassert_equal(rig.st.current.target, 8);
	/* busy, refined to 64 set in progress */
	zassert_equal(rig_write(&rig, 0, RADIANT_BLE_ECOMP_CHR_CP, start8,
				sizeof(start8)), 0);
	zassert_true(status_reason(RADIANT_STRENGTH_OP_START_SET,
				   RADIANT_STRENGTH_R_SET_IN_PROGRESS));
	zassert_equal(rig_write(&rig, 0, RADIANT_BLE_ECOMP_CHR_CP, tare,
				sizeof(tare)), 0);
	zassert_true(status_reason(RADIANT_STRENGTH_OP_TARE,
				   RADIANT_STRENGTH_R_SET_IN_PROGRESS));
	zassert_equal(rig_command(&rig, 0, end, sizeof(end), NULL, NULL), 1);
	/* again with none: completed, already there */
	zassert_equal(rig_command(&rig, 0, end, sizeof(end), NULL, NULL), 1);
	zassert_equal(rig.st.nsets, 1);
	zassert_equal(rig_command(&rig, 0, tare, sizeof(tare), NULL, NULL), 1);
}

ZTEST(strength_cases, test_target_reps_and_velocity_loss_stop)
{
	static const uint8_t vl20[] = { RADIANT_ACT_OP_SET_PARAMETER, 18, 20 };

	rig_init(&rig, VELOCITY, NULL);
	(void)rig_bond(&rig, 0);
	(void)radiant_act_strength_start_set(&rig.core, rig.now, 2);
	(void)rig_attempt(&rig, 500, true);
	(void)rig_attempt(&rig, 500, false);
	zassert_true(rig.st.has_current, "an uncounted attempt is no rep");
	(void)rig_attempt(&rig, 500, true);
	zassert_equal(last_set()->end_reason, RADIANT_STRENGTH_END_TARGET);
	zassert_equal(rig_command(&rig, 0, vl20, sizeof(vl20), NULL, NULL), 1);
	(void)rig_attempt(&rig, 1000, true);
	(void)rig_attempt(&rig, 850, true);     /* 15 % */
	zassert_true(rig.st.has_current);
	(void)rig_attempt(&rig, 800, true);     /* 20 % */
	zassert_equal(last_set()->end_reason, RADIANT_STRENGTH_END_VL_STOP);
}

ZTEST(strength_cases, test_set_exercise)
{
	static const uint8_t squat[] = { RADIANT_STRENGTH_OP_SET_EXERCISE,
					 0x1C, 0, 0x0A, 0 };
	static const uint8_t bad[] = { RADIANT_STRENGTH_OP_SET_EXERCISE,
				       0xFD, 0xFF, 1, 0 };
	static const uint8_t clear[] = { RADIANT_STRENGTH_OP_SET_EXERCISE,
					 0xFF, 0xFF, 0xFF, 0xFF };
	uint8_t p[8];

	rig_init(&rig, STRENGTH_BASE | RADIANT_STRENGTH_FB_EXERCISE, NULL);
	(void)rig_bond(&rig, 0);
	zassert_equal(rig_command(&rig, 0, bad, sizeof(bad), NULL, NULL),
		      RADIANT_ACT_CP_INVALID_PARAMETER);
	(void)radiant_act_strength_start_set(&rig.core, rig.now, 0);
	/* the set has no attempt yet: it applies to it */
	zassert_equal(rig_command(&rig, 0, squat, sizeof(squat), NULL, NULL), 1);
	(void)rig_attempt(&rig, 500, true);
	/* now it has one: from the next set */
	zassert_equal(rig_command(&rig, 0, clear, sizeof(clear), NULL, NULL), 1);
	(void)end_set(RADIANT_STRENGTH_END_LOCAL);
	radiant_act_strength_set_page(&rig.core, last_set(), 12, p);
	zassert_mem_equal(&p[2], ((uint8_t[]){ 0x1C, 0, 0x0A, 0, 0xFD, 0xFF }),
			  6);
	(void)rig_attempt(&rig, 500, true);
	radiant_act_strength_set_page(&rig.core, &rig.st.current, 12, p);
	zassert_mem_equal(&p[2], ((uint8_t[]){ 0xFF, 0xFF, 0xFF, 0xFF }), 4);
}

ZTEST(strength_cases, test_record_external_load)
{
	static const uint8_t load_from_1[] = { RADIANT_STRENGTH_OP_RECORD_LOAD,
					       0x40, 0x06, 0xFD, 0xFF, 1, 0 };
	static const uint8_t stale[] = { RADIANT_STRENGTH_OP_RECORD_LOAD,
					 0x40, 0x06, 0xFD, 0xFF, 0, 0 };
	static const uint8_t left[] = { RADIANT_STRENGTH_OP_RECORD_LOAD,
					0x40, 0x06, 0x20, 0x03, 2, 0 };
	static const uint8_t sentinel[] = { RADIANT_STRENGTH_OP_RECORD_LOAD,
					    0xFE, 0xFF, 0xFD, 0xFF, 1, 0 };
	uint8_t resp[8];
	uint8_t p[8];
	size_t n;

	rig_init(&rig, STRENGTH_BASE | RADIANT_STRENGTH_FB_LOAD, NULL);
	(void)rig_bond(&rig, 0);
	(void)rig_attempt(&rig, 500, true);           /* attempt 0 */
	zassert_equal(rig_command(&rig, 0, stale, sizeof(stale), NULL, NULL),
		      RADIANT_ACT_CP_INVALID_PARAMETER, "finalized already");
	zassert_equal(rig_command(&rig, 0, left, sizeof(left), NULL, NULL),
		      RADIANT_ACT_CP_INVALID_PARAMETER, "one-sided: no left");
	zassert_equal(rig_command(&rig, 0, sentinel, sizeof(sentinel), NULL,
				  NULL),
		      RADIANT_ACT_CP_INVALID_PARAMETER, "total 0xFFFE");
	zassert_equal(rig_command(&rig, 0, load_from_1, sizeof(load_from_1),
				  resp, &n), 1);
	zassert_equal(n, 2);
	zassert_mem_equal(resp, ((uint8_t[]){ 1, 0 }), 2);
	(void)rig_attempt(&rig, 500, true);           /* attempt 1 */
	radiant_act_strength_detail_page(&rig.st.att[0], 6, p);
	zassert_equal(p[2] | p[3] << 8, 0xFFFF, "attempt 0 keeps its load");
	radiant_act_strength_detail_page(&rig.st.att[1], 6, p);
	zassert_mem_equal(&p[2], ((uint8_t[]){ 0x40, 0x06, 0xFD, 0xFF, 0x40,
					       0x06 }), 6);
}

ZTEST(strength_cases, test_set_type)
{
	static const uint8_t bit5[] = { RADIANT_STRENGTH_OP_SET_TYPE, 0x20 };
	static const uint8_t warmup[] = { RADIANT_STRENGTH_OP_SET_TYPE, 0x01 };

	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_bond(&rig, 0);
	zassert_equal(rig_command(&rig, 0, bit5, sizeof(bit5), NULL, NULL),
		      RADIANT_ACT_CP_INVALID_PARAMETER);
	zassert_equal(rig_command(&rig, 0, warmup, sizeof(warmup), NULL, NULL), 1);
	(void)rig_attempt(&rig, 500, true);           /* the next set */
	zassert_equal(rig.st.current.flags, 0x01);
}

ZTEST(strength_cases, test_set_closed_event)
{
	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_attempt(&rig, 500, true);
	(void)end_set(RADIANT_STRENGTH_END_LOCAL);
	zassert_true(rig.core.ring_n > 0);
	{
		const uint8_t *e = rig.core.ring[(rig.core.ring_head +
						  rig.core.ring_n - 1u) %
						 RADIANT_ACT_EVENT_RING];

		/* set 0, ended at the device, 1 rep */
		zassert_equal(e[3], RADIANT_STRENGTH_EV_SET_CLOSED);
		zassert_mem_equal(&e[4], ((uint8_t[]){ 0, 0, 9, 1 }), 4);
	}
}

/* ── 4.5 declarations ───────────────────────────────────────────────────── */

ZTEST(strength_cases, test_declaration_20_needs_bit_16_and_23_is_always)
{
	struct radiant_strength_config sc = {
		.max_rate = 120, .stored_sets = 8, .stored_attempts = 64,
		.decls = 1u << (20 - 16),
	};
	uint8_t out[8];

	rig_init(&rig, STRENGTH_BASE, &sc);
	zassert_true(radiant_act_strength_ops.declaration(&rig.core, 0, out));
	zassert_equal(out[1], 23);
	zassert_false(radiant_act_strength_ops.declaration(&rig.core, 1, out));
	rig_init(&rig, VELOCITY, &sc);
	zassert_true(radiant_act_strength_ops.declaration(&rig.core, 0, out));
	zassert_equal(out[1], 20);
}

/* ── 4.6 schedule ───────────────────────────────────────────────────────── */

ZTEST(strength_cases, test_schedule_guarantees)
{
	uint32_t features = STRENGTH_BASE | RADIANT_STRENGTH_FB_VELOCITY |
			    RADIANT_STRENGTH_FB_ROM | RADIANT_STRENGTH_FB_POWER |
			    RADIANT_STRENGTH_FB_LOAD | RADIANT_STRENGTH_FB_TIMING |
			    RADIANT_STRENGTH_FB_EXTRA_VEL |
			    RADIANT_STRENGTH_FB_ECC_POWER;
	uint32_t since1 = 0;
	uint32_t since_discovery = 0;
	int32_t head_wait = -1;
	int32_t set_wait = -1;
	uint16_t heads_seen[2] = { 0, 0 };
	uint16_t attempt = 0;
	uint8_t p[8];

	rig_init(&rig, features, NULL);
	for (int i = 0; i < 2000; i++) {
		/* one attempt a second (8 messages), a set of 10, then rest */
		if (i % 8 == 0 && (i / 8) % 14 < 10) {
			(void)rig_attempt(&rig, 500, true);
			attempt = rig.st.last_attempt_id;
			head_wait = 0;
			heads_seen[0] = heads_seen[1] = 0;
		}
		if (i % 8 == 0 && (i / 8) % 14 == 10 && rig.st.has_current) {
			(void)end_set(RADIANT_STRENGTH_END_LOCAL);
			set_wait = 0;
		}
		msg(p);
		since1 = p[0] == 1 ? 0 : since1 + 1;
		zassert_true(since1 <= 2, "message %d: page 1 gap", i);
		since_discovery = (p[0] == 48 || p[0] == 49 || p[0] == 57)
					  ? 0 : since_discovery + 1;
		/* 4.6: at least once per 64, up to one late (triage
		 * 2026-12-19) */
		zassert_true(since_discovery <= 65, "message %d: discovery", i);
		if (p[0] == 2 && (p[1] | p[2] << 8) == attempt) {
			head_wait = -1;
			heads_seen[0]++;
		}
		if (head_wait >= 0) {
			zassert_true(++head_wait <= 2, "message %d: head late", i);
		}
		if (p[0] == 9) {
			set_wait = -1;
		}
		if (set_wait >= 0) {
			zassert_true(++set_wait <= 16, "message %d: set late", i);
		}
		if ((p[0] >= 3 && p[0] <= 7) || p[0] == 15) {
			/* no detail before the last copy of its head */
			zassert_true(p[1] != (attempt & 0xFF) || heads_seen[0] >= 2,
				     "message %d: detail before its head", i);
		}
	}
	zassert_equal(rig.st.dropped, 0);
}

/* 4.6 (owner ruling 2026-12-19): outside a pairing window, root sets on
 * the air (section 28 frames on the even messages) leave page 1 its bound
 * of two; the frames wait a message. */
ZTEST(strength_cases, test_page1_bound_outside_a_window)
{
	uint32_t since1 = 0;
	uint32_t worst = 0;
	int roots = 0;
	uint8_t p[8];

	rig_init(&rig, STRENGTH_BASE, NULL);
	zassert_equal(rig.core.s28.win, RADIANT_ACT_WIN_NONE);
	for (int i = 0; i < 400; i++) {
		if (rig.core.s28.root_i >= rig.core.s28.root_n) {
			/* a root set to send, as after a pairing, all of it */
			memset(rig.core.s28.root_frames, 0xEE,
			       sizeof(rig.core.s28.root_frames));
			rig.core.s28.root_i = 0;
			rig.core.s28.root_n = 8;
		}
		msg(p);
		roots += p[0] == 0xEE;
		since1 = p[0] == 1 ? 0 : since1 + 1;
		worst = since1 > worst ? since1 : worst;
	}
	zassert_true(roots > 50, "root frames sent: %d", roots);
	zassert_true(worst <= 2, "page 1 gap %u", worst);
}

ZTEST(strength_cases, test_live_record_is_never_queued)
{
	uint8_t p[8];
	int seen = 0;

	rig_init(&rig, STRENGTH_BASE | RADIANT_STRENGTH_FB_LIVE, NULL);
	radiant_act_strength_live(&rig.core, rig.now, 19, 640);
	radiant_act_strength_live(&rig.core, rig.now, 19, 650);  /* replaces */
	for (int i = 0; i < 8; i++) {
		msg(p);
		if (p[0] == 8) {
			seen++;
			zassert_equal(p[1], 19);
			zassert_equal(p[2] | p[3] << 8, 650);
		}
	}
	zassert_equal(seen, 1);
}

/* ── 4.6 history on BLE (6.2) ───────────────────────────────────────────── */

static int count_chr(uint8_t chr, uint8_t link, bool stored_only)
{
	struct radiant_ble_ecomp_msg m;
	int n = 0;

	while (rig_pop(&rig, &m)) {
		if (m.chr == chr && m.link == link &&
		    (!stored_only || (m.data[0] & 2u) != 0u)) {
			n++;
		}
	}
	return n;
}

ZTEST(strength_cases, test_racp_every_session_and_overwritten)
{
	static const uint8_t all_sets[] = { 1, 1, RADIANT_STRENGTH_FILTER_SET };
	static const uint8_t count_sets[] = { 4, 1, RADIANT_STRENGTH_FILTER_SET };
	static const uint8_t ge_9[] = { 1, 3, RADIANT_STRENGTH_FILTER_ATTEMPT, 9, 0 };
	static const uint8_t other[] = { 1, 1, 0x12 };
	static const uint8_t null_op[] = { 1, 0, RADIANT_STRENGTH_FILTER_SET };
	struct radiant_strength_config sc = {
		.max_rate = 120, .stored_sets = 2, .stored_attempts = 64,
	};
	struct radiant_ble_ecomp_msg m;

	rig_init(&rig, STRENGTH_BASE, &sc);
	(void)rig_bond(&rig, 0);
	for (int s = 0; s < 3; s++) {
		(void)rig_attempt(&rig, 500, true);
		(void)rig_attempt(&rig, 500, true);
		(void)end_set(RADIANT_STRENGTH_END_LOCAL);
	}
	zassert_equal(rig.st.nsets, 2, "the oldest set went");
	zassert_equal(rig.st.natt, 4, "with its attempts");
	radiant_act_new_session(&rig.core, 2);
	rig_drain(&rig);
	/* both stored sets, from an earlier session: Session group, stored */
	zassert_equal(rig_write(&rig, 0, RADIANT_BLE_ECOMP_CHR_RACP, all_sets,
				sizeof(all_sets)), 0);
	zassert_true(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_DATA_X1, &m));
	zassert_equal(m.link, 0);
	zassert_equal(m.data[0] & 2u, 2u, "stored");
	zassert_equal(m.data[1] & 0x20u, 0x20u, "Session group (bit 13)");
	rig_drain(&rig);
	zassert_equal(rig_write(&rig, 0, RADIANT_BLE_ECOMP_CHR_RACP, count_sets,
				sizeof(count_sets)), 0);
	zassert_true(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_RACP, &m));
	/* two sets and their four attempts */
	zassert_mem_equal(m.data, ((uint8_t[]){ 5, 0, 6, 0 }), 4);
	/* >= is of the current session: nothing in it yet */
	zassert_equal(rig_write(&rig, 0, RADIANT_BLE_ECOMP_CHR_RACP, ge_9,
				sizeof(ge_9)), 0);
	zassert_true(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_RACP, &m));
	zassert_mem_equal(m.data, ((uint8_t[]){ 6, 0, 1, 6 }), 4, "no records");
	zassert_equal(rig_write(&rig, 0, RADIANT_BLE_ECOMP_CHR_RACP, other,
				sizeof(other)), 0);
	zassert_true(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_RACP, &m));
	zassert_equal(m.data[3], 9, "operand not supported");
	zassert_equal(rig_write(&rig, 0, RADIANT_BLE_ECOMP_CHR_RACP, null_op,
				sizeof(null_op)), 0);
	zassert_true(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_RACP, &m));
	/* Null on a report: the SIG's Invalid Operator (23.6), before the kind */
	zassert_equal(m.data[3], RADIANT_BLE_ECOMP_RACP_INVALID_OPERATOR,
		      "invalid operator");
}

ZTEST(strength_cases, test_racp_needs_a_bond)
{
	static const uint8_t all_sets[] = { 1, 1, RADIANT_STRENGTH_FILTER_SET };
	struct radiant_ble_ecomp_msg m;

	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_attempt(&rig, 500, true);
	(void)end_set(RADIANT_STRENGTH_END_LOCAL);
	rig_plain(&rig, 1);
	rig_drain(&rig);
	(void)rig_write(&rig, 1, RADIANT_BLE_ECOMP_CHR_RACP, all_sets,
			sizeof(all_sets));
	zassert_equal(count_chr(RADIANT_BLE_ECOMP_CHR_DATA_X2, 1, false), 0);
	(void)m;
}

/* ── 6.2 the BLE values ─────────────────────────────────────────────────── */

ZTEST(strength_cases, test_data_notifies_on_set_and_phase_changes)
{
	struct radiant_ble_ecomp_msg m;

	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)radiant_act_strength_start_set(&rig.core, rig.now, 0);
	zassert_true(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_DATA, &m));
	zassert_equal(m.len, RADIANT_STRENGTH_DATA_LEN);
	zassert_equal(m.data[2], 1, "phase eccentric");
	zassert_equal(m.data[8] & 1u, 1u, "set in progress");
	rig_drain(&rig);
	radiant_act_strength_set_phase(&rig.core, RADIANT_STRENGTH_PH_CONCENTRIC);
	zassert_true(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_DATA, &m));
	zassert_equal(m.data[2], 3);
	rig_drain(&rig);
	radiant_act_strength_set_phase(&rig.core, RADIANT_STRENGTH_PH_CONCENTRIC);
	zassert_false(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_DATA, &m),
		      "unchanged: no notification");
}

ZTEST(strength_cases, test_live_attempt_records_at_mtu_23)
{
	struct radiant_ble_ecomp_msg m;
	int notes = 0;

	rig_init(&rig, STRENGTH_BASE | RADIANT_STRENGTH_FB_VELOCITY |
		 RADIANT_STRENGTH_FB_ROM | RADIANT_STRENGTH_FB_POWER |
		 RADIANT_STRENGTH_FB_LOAD | RADIANT_STRENGTH_FB_TIMING, NULL);
	(void)rig_attempt(&rig, 500, true);
	while (rig_pop(&rig, &m)) {
		if (m.chr == RADIANT_BLE_ECOMP_CHR_DATA_X1) {
			zassert_true(m.len <= 20);
			zassert_equal(m.link, RADIANT_BLE_ECOMP_ALL);
			zassert_equal((m.data[0] >> 2) & 0xF, notes, "index");
			notes++;
		}
	}
	/* head + motion, timing + power, load */
	zassert_equal(notes, 3);
}

ZTEST(strength_cases, test_live_data_encoding)
{
	static const int16_t samples[] = { 100, -5, 200, 7 };
	uint8_t out[32];

	/* both sides, position only: two samples of two values */
	zassert_equal(radiant_act_strength_live_encode(0x03, 9, 7, 42, 100,
						       samples, 4, 2, out,
						       sizeof(out)), 16);
	zassert_mem_equal(out, ((uint8_t[]){ 3, 9, 0, 7, 42, 2, 100, 0, 100, 0,
					     0xFB, 0xFF, 200, 0, 7, 0 }), 16);
	zassert_equal(radiant_act_strength_live_encode(0x03, 9, 7, 42, 100,
						       samples, 4, 2, out, 10), -1);
}

/* ── Phase 4 review ─────────────────────────────────────────────────────── */

/* T1 (3.8): a set's recorded start is its first attempt's first movement,
 * a controller's Start Set too; the rest runs up to it. */
ZTEST(strength_cases, test_t1_set_start_is_the_first_movement)
{
	int64_t end, t0;

	rig_init(&rig, VELOCITY, NULL);
	(void)rig_attempt(&rig, 500, true);
	(void)end_set(RADIANT_STRENGTH_END_COMMAND);
	end = rig.now;
	rig_advance(&rig, 5000);
	(void)radiant_act_strength_start_set(&rig.core, rig.now, 0);
	rig_advance(&rig, 3000);
	radiant_act_strength_begin_attempt(&rig.core, rig.now);
	t0 = rig.now;
	rig_advance(&rig, 2000);
	(void)rig_attempt(&rig, 500, true);
	zassert_equal(rig.st.current.start, t0);
	zassert_equal(rig.st.current.rest_s, (uint16_t)((t0 - end) / 1000));
	(void)end_set(RADIANT_STRENGTH_END_COMMAND);
	zassert_equal(last_set()->duration_ms, 2000);
}

/* T4: an attempt begun and never ended belongs to no later set; T5: the
 * ID roll comes first (no empty set); T3 (OWNER-PENDING): with no ID left
 * at End Set the partial is dropped and the session rolls. */
ZTEST(strength_cases, test_t3_t4_t5_attempt_ids)
{
	uint16_t nsets;
	uint16_t natt;
	uint32_t sid;

	rig_init(&rig, VELOCITY, NULL);
	(void)rig_attempt(&rig, 500, true);
	radiant_act_strength_begin_attempt(&rig.core, rig.now);
	rig_advance(&rig, 120000);
	zassert_false(rig.st.has_current, "the rest timeout closed it");
	zassert_false(rig.st.in_attempt);
	rig.st.next_attempt = 0x10000u;
	nsets = rig.st.nsets;
	zassert_equal(rig_attempt(&rig, 500, true), 0);
	zassert_equal(rig.st.nsets, nsets, "no empty set");
	rig.st.next_attempt = 0x10000u;
	radiant_act_strength_begin_attempt(&rig.core, rig.now);
	sid = rig.core.session_id;
	natt = rig.st.natt;
	(void)end_set(RADIANT_STRENGTH_END_COMMAND);
	zassert_equal(last_set()->end_reason, RADIANT_STRENGTH_END_SESSION);
	zassert_not_equal(rig.core.session_id, sid);
	zassert_equal(rig.st.natt, natt, "no partial");
}

/* T6 (4.2): a hold's ROM is 0; T7 (3.7): an eccentric load not known is
 * unknown, never the concentric. */
ZTEST(strength_cases, test_t6_t7_hold_rom_and_eccentric_load)
{
	struct radiant_strength_attempt_in in;

	rig_init(&rig, STRENGTH_BASE | RADIANT_STRENGTH_FB_VELOCITY |
		 RADIANT_STRENGTH_FB_ROM | RADIANT_STRENGTH_FB_LOAD, NULL);
	(void)attempt_hold();
	zassert_equal(rig.st.att[rig.st.natt - 1u].d[RADIANT_STRENGTH_D_MOTION][1],
		      0);
	radiant_act_strength_attempt_init(&in);
	in.d[RADIANT_STRENGTH_D_LOAD][0] = 1600;
	(void)radiant_act_strength_attempt(&rig.core, rig.now, &in);
	zassert_equal(rig.st.att[rig.st.natt - 1u].d[RADIANT_STRENGTH_D_LOAD][2],
		      0xFFFF);
}

/* T8 (6.2): a stored attempt's head group is page 2 byte 5, the stored
 * bit with it; a live one has it clear. */
ZTEST(strength_cases, test_t8_stored_head_keeps_the_stored_bit)
{
	static const uint8_t all[] = { 1, 1, RADIANT_STRENGTH_FILTER_ATTEMPT };
	struct radiant_ble_ecomp_msg m;

	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_bond(&rig, 0);
	rig_drain(&rig);
	(void)rig_attempt(&rig, 500, true);
	zassert_true(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_DATA_X1, &m));
	zassert_equal(m.data[6] & 0x40u, 0u, "live");
	rig_drain(&rig);
	zassert_equal(rig_write(&rig, 0, RADIANT_BLE_ECOMP_CHR_RACP, all,
				sizeof(all)), 0);
	zassert_true(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_DATA_X1, &m));
	zassert_equal(m.data[0] & 2u, 2u);
	zassert_equal(m.data[6] & 0x40u, 0x40u, "stored");
}

/* T10: a reply longer than the queue's room takes none of it: what is
 * queued goes first, then every record and the response (owner ruling 85;
 * it was refused). */
ZTEST(strength_cases, test_t10_racp_reply_longer_than_the_room)
{
	static const uint8_t all[] = { 1, 1, RADIANT_STRENGTH_FILTER_ATTEMPT };
	static const uint8_t filler[] = { 0xEE, 0xEE, 0xEE };
	struct radiant_ble_ecomp_msg m;
	uint32_t fill;

	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_bond(&rig, 0);
	for (int i = 0; i < 40; i++) {
		(void)rig_attempt(&rig, 500, true);
	}
	(void)end_set(RADIANT_STRENGTH_END_LOCAL);
	rig_drain(&rig);
	zassert_equal(rig.st.natt, 40u);
	/* fill the queue until it has room for 10 messages */
	while (rig.e.q_n < RADIANT_BLE_ECOMP_QUEUE - 10u) {
		zassert_equal(radiant_ble_ecomp_stored(&rig.e, 0, 3, filler,
						       sizeof(filler)), 0);
	}
	fill = rig.e.q_n;
	zassert_equal(rig_write(&rig, 0, RADIANT_BLE_ECOMP_CHR_RACP, all,
				sizeof(all)), 0);
	zassert_equal(rig.e.q_n, fill, "no record queued yet");
	for (uint32_t i = 0; i < fill; i++) {
		zassert_true(rig_pop(&rig, &m));
		zassert_equal(m.data[0], filler[0], "filler %u", i);
	}
	for (uint32_t i = 0; i < 40u; i++) {
		zassert_true(rig_pop(&rig, &m));
		zassert_equal(m.chr, RADIANT_BLE_ECOMP_CHR_DATA_X1);
	}
	zassert_true(rig_pop(&rig, &m));
	zassert_equal(m.chr, RADIANT_BLE_ECOMP_CHR_RACP);
	zassert_equal(m.data[3], RADIANT_ACT_RACP_SUCCESS);
	zassert_false(rig_pop(&rig, &m));
	zassert_equal(rig.e.dropped, 0u);
}

/* T12: the live encoder reads no further than the samples given. */
ZTEST(strength_cases, test_t12_live_encode_checks_the_samples)
{
	static const int16_t samples[] = { 100, -5, 200 };
	uint8_t out[32];

	zassert_equal(radiant_act_strength_live_encode(0x03, 9, 7, 42, 100,
						       samples, 3, 2, out,
						       sizeof(out)), -1);
	zassert_equal(radiant_act_strength_live_encode(0x03, 9, 7, 42, 100,
						       samples, 3, 1, out,
						       sizeof(out)), 12);
}

/* T2 (4.6): behind a long history reply, a command result (page 33) goes
 * within 4 messages and the set pages within 16. */
ZTEST(strength_cases, test_t2_page33_and_set_pages_before_a_reply)
{
	struct radiant_act_pick out;
	struct radiant_act_queue *q = &rig.core.tagged_q;
	bool p33 = false, p9 = false, p10 = false, p11 = false;
	uint32_t n;

	rig_init(&rig, STRENGTH_BASE, NULL);
	for (int i = 0; i < 20; i++) {
		struct radiant_act_queued *e =
			&rig.core.tagged[(q->head + q->n) % RADIANT_ACT_TAGGED_Q];

		memset(e, 0, sizeof(*e));
		e->page[0] = 2;
		e->slot = 1;
		q->n++;
	}
	(void)rig_attempt(&rig, 500, true);
	(void)end_set(RADIANT_STRENGTH_END_LOCAL);
	{
		struct radiant_act_queued *e =
			&rig.core.tagged[(q->head + q->n) % RADIANT_ACT_TAGGED_Q];

		memset(e, 0, sizeof(*e));
		e->page[0] = 33;
		e->slot = 1;
		q->n++;
	}
	n = rig.st.n;
	for (int i = 0; i < 16; i++) {
		zassert_true(radiant_act_strength_ops.pick(&rig.core, ++n, &out));
		p33 |= i < 4 && out.page[0] == 33u;
		p9 |= out.page[0] == 9u;
		p10 |= out.page[0] == 10u;
		p11 |= out.page[0] == 11u;
	}
	zassert_true(p33, "page 33 within 4");
	zassert_true(p9 && p10 && p11, "set pages within 16");
}

/* ── T11, 3.5: never two records with one low byte within 64 messages ──── */

#define LB_FEATURES (STRENGTH_BASE | RADIANT_STRENGTH_FB_VELOCITY | \
		     RADIANT_STRENGTH_FB_TIMING)
#define LB_TRACE 200

static uint32_t lb_n[LB_TRACE];
static uint32_t lb_v[LB_TRACE];
static bool lb_tagged[LB_TRACE];
static uint8_t lb_page[LB_TRACE];
static int lb_len;

static const struct radiant_strength_attempt *stored(uint16_t id)
{
	for (uint16_t i = 0; i < rig.st.natt; i++) {
		if (rig.st.att[i].id == id) {
			return &rig.st.att[i];
		}
	}
	zassert_unreachable("attempt %u not stored", id);
	return NULL;
}

static void tag(const uint8_t pg[8])
{
	struct radiant_act_queue *q = &rig.core.tagged_q;
	struct radiant_act_queued *e =
		&rig.core.tagged[(q->head + q->n) % RADIANT_ACT_TAGGED_Q];

	memset(e, 0, sizeof(*e));
	memcpy(e->page, pg, 8);
	e->slot = 1;
	q->n++;
}

/* A history reply of one attempt: its stored head, then its details. */
static void reply_of(uint16_t id)
{
	const struct radiant_strength_attempt *a = stored(id);
	uint8_t pg[8];

	radiant_act_strength_head_page(a, true, pg);
	tag(pg);
	for (uint8_t i = 0; i < rig.st.ndetail; i++) {
		radiant_act_strength_detail_page(a, rig.st.detail_pages[i], pg);
		tag(pg);
	}
}

/* `count` messages, what each named recorded (the kind's own history). */
static void lb_pick(int count)
{
	struct radiant_act_pick out;

	for (int i = 0; i < count && lb_len < LB_TRACE; i++) {
		uint32_t n = rig.st.n + 1u;

		zassert_true(radiant_act_strength_ops.pick(&rig.core, n, &out));
		lb_n[lb_len] = n;
		lb_v[lb_len] = rig.st.lb[n % RADIANT_STRENGTH_LB_MSGS].v;
		lb_tagged[lb_len] = out.slot != 0xFFu;
		lb_page[lb_len] = out.page[0];
		lb_len++;
	}
}

static int lb_clashes(void)
{
	int bad = 0;

	for (int i = 0; i < lb_len; i++) {
		for (int j = i + 1; j < lb_len && lb_n[j] - lb_n[i] < 64u; j++) {
			uint32_t a = lb_v[i];
			uint32_t b = lb_v[j];

			bad += a != 0u && b != 0u &&
			       (a & 0xFFFF0000u) == (b & 0xFFFF0000u) &&
			       (a & 0xFFFFu) != (b & 0xFFFFu) &&
			       (a & 0xFFu) == (b & 0xFFu);
		}
	}
	return bad;
}

/* `count` attempts, the schedule drained between them, then quiet. */
static void lb_setup(int count)
{
	struct radiant_act_pick out;

	rig_init(&rig, LB_FEATURES, NULL);
	lb_len = 0;
	for (int i = 0; i < count; i++) {
		(void)rig_attempt(&rig, 500, true);
		for (int k = 0; k < 4; k++) {
			(void)radiant_act_strength_ops.pick(&rig.core,
							    rig.st.n + 1u, &out);
		}
	}
	for (int k = 0; k < 100; k++) {
		(void)radiant_act_strength_ops.pick(&rig.core, rig.st.n + 1u, &out);
	}
}

static bool reply_head_sent(uint16_t id)
{
	for (int i = 0; i < lb_len; i++) {
		if (lb_tagged[i] && lb_page[i] == 2u &&
		    lb_v[i] == ((1u << 31) | id)) {
			return true;
		}
	}
	return false;
}

/* The live attempt 260 and a reply of the stored attempt 4 (one low byte):
 * the reply waits until 260's pages are 64 messages behind it. */
ZTEST(strength_cases, test_t11_history_reply_waits_for_a_live_low_byte)
{
	lb_setup(10);
	rig.st.next_attempt = 260;
	(void)rig_attempt(&rig, 500, true);
	reply_of(4);
	lb_pick(140);
	zassert_equal(lb_clashes(), 0, "two attempts share a low byte");
	zassert_true(reply_head_sent(4), "the reply never went");
	zassert_equal(rig.core.tagged_q.n, 0);
	zassert_true(rig.st.lb_held > 0);
}

/* An attempt in progress is foreseen: a stored attempt with its low byte
 * waits for it. */
ZTEST(strength_cases, test_t11_history_reply_waits_for_the_attempt_in_progress)
{
	lb_setup(10);
	rig.st.next_attempt = 259;
	radiant_act_strength_begin_attempt(&rig.core, rig.now);
	reply_of(3);
	lb_pick(10);
	zassert_true(rig.core.tagged_q.n > 0, "the head went with 259 coming");
	(void)rig_attempt(&rig, 500, true);
	lb_pick(150);
	zassert_equal(lb_clashes(), 0);
	zassert_equal(rig.core.tagged_q.n, 0);
}

/* A live attempt nobody foresaw takes the low byte of the reply in
 * progress: the reply's remaining detail pages are dropped, never joined
 * to the wrong head. */
ZTEST(strength_cases, test_t11_detail_of_a_displaced_head_is_dropped)
{
	lb_setup(10);
	reply_of(3);
	while (rig.core.tagged_q.n != 0u &&
	       rig.core.tagged[rig.core.tagged_q.head % RADIANT_ACT_TAGGED_Q]
			       .page[0] == 2u) {
		lb_pick(1);
	}
	zassert_equal(rig.st.reply_att, 3);
	lb_len = 0;
	rig.st.next_attempt = 3 + 256;
	(void)rig_attempt(&rig, 500, true);
	lb_pick(40);
	zassert_equal(rig.core.tagged_q.n, 0, "the stale detail was not dropped");
	for (int i = 0; i < lb_len; i++) {
		zassert_false(lb_tagged[i], "a detail joined the wrong head");
	}
	zassert_true(rig.st.lb_dropped > 0);
}

/* No shared low byte: the reply goes at once. */
ZTEST(strength_cases, test_t11_quiet_without_collisions)
{
	lb_setup(20);
	reply_of(5);
	lb_pick(6);
	zassert_equal(rig.core.tagged_q.n, 0);
	zassert_equal(lb_clashes(), 0);
	zassert_equal(rig.st.lb_held, 0);
}

static void decode_all(const uint8_t page[8], const uint8_t *data, size_t len)
{
	/* the pages with a layout: page 0 is Strength Data, longer than a page */
	static const uint8_t pages[] = { 0, 1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13, 15 };
	uint32_t v[16];
	uint8_t x[RADIANT_STRENGTH_DATA_LEN];
	uint8_t y[RADIANT_STRENGTH_DATA_LEN];
	struct radiant_strength_note note;

	for (uint8_t p = 0u; p < 32u; p++) {
		const uint8_t *in = p == 0u ? data : page;
		size_t n = p == 0u ? sizeof(x) : 8u;
		bool known = memchr(pages, p, sizeof(pages)) != NULL;
		bool took = (p != 0u || len >= n) &&
			    radiant_act_strength_page_decode(p, in, v) >= 0;

		zassert_true(known || !took, "page %u has a layout", p);
		if (!known || !sweep_took("page", p, took)) {
			continue;
		}
		zassert_true(radiant_act_strength_page_encode(p, v, x) >= 0);
		zassert_true(radiant_act_strength_page_decode(p, x, v) >= 0);
		zassert_true(radiant_act_strength_page_encode(p, v, y) >= 0);
		act_rx_same("page", in, n, x, y, n);
	}
	for (unsigned int attempt = 0u; attempt < 2u; attempt++) {
		int n = radiant_act_strength_note_decode(attempt != 0u, data, len, &note);

		zassert_true(n <= (int)len, "%d of %zu bytes", n, len);
		(void)sweep_took("note", attempt, n > 0);
	}
}

ZTEST(strength_cases, test_arbitrary_pages_to_the_decoders)
{
	act_rx_decode(decode_all);
}

/* A record request of any bytes on a bonded link, most of them for the kind's
 * own streams, and the queue read as the glue does. */
static void sweep_racp(void)
{
	static uint32_t seed = 0x5E7u;
	static uint8_t v[8];
	uint8_t len = (uint8_t)(sweep_rnd(&seed) % (sizeof(v) + 1u));
	uint8_t *b = &v[sizeof(v) - len];
	struct radiant_ble_ecomp_msg m;

	sweep_bytes(&seed, v, sizeof(v));
	if (len >= 3u && (sweep_rnd(&seed) & 3u) != 0u) {
		b[0] = (uint8_t)(sweep_rnd(&seed) % 6u);
		b[1] = (uint8_t)(sweep_rnd(&seed) % 7u);
		b[2] = (uint8_t)(0x10u + sweep_rnd(&seed) % 4u);
	}
	(void)sweep_took("record request", 0u,
			 rig_write(&rig, 0u, RADIANT_BLE_ECOMP_CHR_RACP, b, len) ==
				 RADIANT_BLE_ECOMP_ATT_OK);
	for (unsigned int n = sweep_rnd(&seed) % 12u; n != 0u && rig_pop(&rig, &m); n--) {
		zassert_true(m.len <= RADIANT_BLE_ECOMP_VALUE_MAX);
	}
	if ((sweep_rnd(&seed) & 7u) == 0u) {
		(void)rig_attempt(&rig, (uint16_t)sweep_rnd(&seed), (seed & 1u) != 0u);
	}
}

/* Arbitrary frames, commands (act_rx_sweep.h) and record requests, while the
 * rider lifts. */
ZTEST(strength_cases, test_arbitrary_input)
{
	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_bond(&rig, 0u);
	act_rx_sweep(&rig.core, &rig.now, 6000u, sweep_racp);
}

ZTEST_SUITE(strength_cases, NULL, NULL, NULL, NULL, NULL);
