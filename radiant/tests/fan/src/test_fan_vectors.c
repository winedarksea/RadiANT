/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Every vector of tests/vectors/ecomp/fan.json (generated header,
 * tools/gen_ecomp_fan_vectors.py) against the fan's C codecs, both ways:
 * page 1 and the rounding it states, declaration 16, the Control Point
 * bodies (SET_SPEED, SET_OSCILLATION, Set Parameter) and Fan Data.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_fan.h>

#include "fan_vectors.h"

static void check_page1(const struct fan_vec *v)
{
	const int32_t *f = v->f;
	struct radiant_act_fan_page1 p = {
		.seq = (uint8_t)f[FV_PAGE1_SEQ],
		.mode = (uint8_t)f[FV_PAGE1_MODE],
		.requested = (uint8_t)f[FV_PAGE1_REQUESTED],
		.speed = (uint8_t)f[FV_PAGE1_SPEED],
		.basis = (uint8_t)f[FV_PAGE1_BASIS],
		.changing = f[FV_PAGE1_CHANGING] != 0,
		.fault = f[FV_PAGE1_FAULT] != 0,
		.override = f[FV_PAGE1_OVERRIDE] != 0,
		.at_fallback = f[FV_PAGE1_AT_FALLBACK] != 0,
		.request_present = f[FV_PAGE1_REQUEST_PRESENT] != 0,
		.oscillating = f[FV_PAGE1_OSCILLATING] != 0,
		.last_state = (uint8_t)f[FV_PAGE1_LAST_STATE],
		.decision_reason = (uint8_t)f[FV_PAGE1_DECISION_REASON],
	};
	struct radiant_act_fan_page1 d;
	uint8_t out[8];

	radiant_act_fan_page1_encode(&p, out);
	zassert_mem_equal(out, v->bytes, 8, "%s: encode", v->name);
	zassert_ok(radiant_act_fan_page1_decode(v->bytes, &d), "%s", v->name);
	zassert_mem_equal(&d, &p, sizeof(d), "%s: decode", v->name);
	if (v->r_target >= 0) {
		uint8_t lowest = v->r_lowest < 0 ? RADIANT_ACT_FAN_LOWEST_STEPPED
						 : (uint8_t)v->r_lowest;

		zassert_equal(radiant_act_fan_round_up((uint8_t)v->r_target,
						       (uint8_t)v->r_steps,
						       lowest),
			      p.requested, "%s: rounding", v->name);
	}
}

static void check_decl16(const struct fan_vec *v)
{
	const int32_t *f = v->f;
	uint8_t out[8];
	uint8_t feedback, steps, lowest;
	bool stepped;

	radiant_act_fan_decl16_encode((uint8_t)f[FV_DECL16_FEEDBACK],
				      f[FV_DECL16_STEPPED] != 0,
				      (uint8_t)f[FV_DECL16_STEPS],
				      (uint8_t)f[FV_DECL16_LOWEST], out);
	zassert_mem_equal(out, v->bytes, 8, "%s: encode", v->name);
	zassert_ok(radiant_act_fan_decl16_decode(v->bytes, &feedback, &stepped,
						 &steps, &lowest));
	zassert_equal(feedback, f[FV_DECL16_FEEDBACK]);
	zassert_equal(stepped, f[FV_DECL16_STEPPED] != 0);
	zassert_equal(steps, f[FV_DECL16_STEPS]);
	zassert_equal(lowest, f[FV_DECL16_LOWEST]);
}

static bool lookup(void *user, uint8_t pid, uint8_t *type, uint8_t *value_len,
		   bool *is_list)
{
	(void)user;
	if (pid == RADIANT_ACT_P_OVERRIDE_TIMEOUT) {
		*type = RADIANT_ACT_T_U16;
		*value_len = 2;
	} else if (pid == RADIANT_ACT_FAN_P_STEP_SIZE) {
		*type = RADIANT_ACT_T_U8;
		*value_len = 1;
	} else {
		return false;
	}
	*is_list = false;
	return true;
}

static void check_cp(const struct fan_vec *v)
{
	const int32_t *f = v->f;
	uint8_t op = (uint8_t)f[FV_CP_OPCODE];
	int32_t reason = f[FV_CP_REASON];
	struct radiant_act_fields d;
	uint8_t out[3];
	size_t n;

	zassert_ok(radiant_act_body_decode(
			   v->bytes, v->len, false,
			   op == RADIANT_ACT_FAN_OP_SET_OSCILLATION
				   ? &radiant_act_fan_osc_layout
				   : NULL,
			   lookup, NULL, &d),
		   "%s: decode", v->name);
	zassert_equal(d.opcode, op, "%s", v->name);
	zassert_equal(d.reason, reason < 0 ? 0xFFu : (uint8_t)reason, "%s",
		      v->name);
	switch (op) {
	case RADIANT_ACT_OP_MOVE_TO:
		zassert_equal(d.p[0], f[FV_CP_TARGET], "%s", v->name);
		n = radiant_act_fan_set_speed_body(
			(uint8_t)f[FV_CP_TARGET],
			reason < 0 ? 0xFFu : (uint8_t)reason, out);
		zassert_equal(n, v->len, "%s", v->name);
		zassert_mem_equal(out, v->bytes, n, "%s: encode", v->name);
		break;
	case RADIANT_ACT_FAN_OP_SET_OSCILLATION:
		zassert_equal(d.p[0], f[FV_CP_ON], "%s", v->name);
		n = radiant_act_fan_set_oscillation_body(
			f[FV_CP_ON] != 0, reason < 0 ? 0xFFu : (uint8_t)reason,
			out);
		zassert_equal(n, v->len, "%s", v->name);
		zassert_mem_equal(out, v->bytes, n, "%s: encode", v->name);
		break;
	case RADIANT_ACT_OP_SET_PARAMETER:
		zassert_equal(d.param, f[FV_CP_PARAMETER], "%s", v->name);
		zassert_equal(d.value, (uint64_t)f[FV_CP_VALUE], "%s", v->name);
		zassert_equal(d.value_len, f[FV_CP_VALUE_LENGTH], "%s", v->name);
		break;
	default:
		zassert_unreachable("%s: opcode 0x%02x", v->name, op);
	}
}

static void check_data(const struct fan_vec *v)
{
	const int32_t *f = v->f;
	struct radiant_act_fan_data in = {
		.flags = (uint16_t)f[FV_DATA_FLAGS],
		.mode = (uint8_t)f[FV_DATA_MODE],
		.requested = (uint8_t)f[FV_DATA_REQUESTED],
		.speed = (uint8_t)f[FV_DATA_SPEED],
		.status = (uint8_t)f[FV_DATA_STATUS],
		.last_state = (uint8_t)f[FV_DATA_LAST_STATE],
		.decision_reason = (uint8_t)f[FV_DATA_DECISION_REASON],
	};
	struct radiant_act_fan_data d;
	uint8_t out[16];
	int n = radiant_act_fan_data_encode(&in, out, sizeof(out));

	zassert_equal(n, v->len, "%s: length %d", v->name, n);
	zassert_mem_equal(out, v->bytes, v->len, "%s: encode", v->name);
	zassert_ok(radiant_act_fan_data_decode(v->bytes, v->len, &d));
	zassert_mem_equal(&d, &in, sizeof(d), "%s: decode", v->name);
}

ZTEST(fan_vectors, test_every_vector)
{
	int seen[4] = { 0 };

	for (size_t i = 0; i < FAN_VECTORS; i++) {
		const struct fan_vec *v = &fan_vectors[i];

		switch (v->sel) {
		case FV_PAGE1:
			check_page1(v);
			break;
		case FV_DECL16:
			check_decl16(v);
			break;
		case FV_CP:
			check_cp(v);
			break;
		case FV_DATA:
			check_data(v);
			break;
		default:
			zassert_unreachable("%s", v->name);
		}
		seen[v->sel]++;
	}
	TC_PRINT("%d page 1, %d declaration, %d Control Point, %d Fan Data\n",
		 seen[0], seen[1], seen[2], seen[3]);
	zassert_equal(seen[0] + seen[1] + seen[2] + seen[3], FAN_VECTORS);
}

ZTEST_SUITE(fan_vectors, NULL, NULL, NULL, NULL, NULL);
