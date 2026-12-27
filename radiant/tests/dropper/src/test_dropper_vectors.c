/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Every vector of tests/vectors/ecomp/dropper.json (generated header,
 * tools/gen_ecomp_kind_vectors.py dropper) against the C codecs, both ways:
 * pages 1 and 2 (the dropper's), page 3 (a measurement record), pages 33
 * and 34 (the common status and event pages, event 16 of 24.4),
 * declarations 16 and 17, the Control Point bodies (RELEASE, SET_POSITION,
 * HOLD) and Seatpost Data.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_dropper.h>

#include "dropper_vectors.h"

static void check_page1(const struct dropper_vec *v)
{
	const int32_t *f = v->f;
	struct radiant_act_dropper_page1 p = {
		.seq = (uint8_t)f[DV_PAGE1_SEQ],
		.mode = (uint8_t)f[DV_PAGE1_MODE],
		.position = (uint8_t)f[DV_PAGE1_POSITION],
		.requested = (uint8_t)f[DV_PAGE1_REQUESTED],
		.release = (uint8_t)f[DV_PAGE1_RELEASE],
		.moving = f[DV_PAGE1_MOVING] != 0,
		.fault = f[DV_PAGE1_FAULT] != 0,
		.override = f[DV_PAGE1_OVERRIDE] != 0,
		.request_present = f[DV_PAGE1_REQUEST_PRESENT] != 0,
		.locked = f[DV_PAGE1_LOCKED] != 0,
		.last_state = (uint8_t)f[DV_PAGE1_LAST_STATE],
		.last_slot = (uint8_t)f[DV_PAGE1_LAST_SLOT],
		.basis = (uint8_t)f[DV_PAGE1_BASIS],
		.at_fallback = f[DV_PAGE1_AT_FALLBACK] != 0,
	};
	struct radiant_act_dropper_page1 d;
	uint8_t out[8];

	radiant_act_dropper_page1_encode(&p, out);
	zassert_mem_equal(out, v->bytes, 8, "%s: encode", v->name);
	zassert_ok(radiant_act_dropper_page1_decode(v->bytes, &d), "%s", v->name);
	zassert_mem_equal(&d, &p, sizeof(d), "%s: decode", v->name);
}

static void check_page2(const struct dropper_vec *v)
{
	const int32_t *f = v->f;
	struct radiant_act_dropper_page2 p = {
		.seq = (uint8_t)f[DV_PAGE2_SEQ],
		.height = (uint16_t)f[DV_PAGE2_HEIGHT],
		.travel = (uint16_t)f[DV_PAGE2_TRAVEL],
		.release_count = (uint8_t)f[DV_PAGE2_RELEASE_COUNT],
		.decision_reason = (uint8_t)f[DV_PAGE2_DECISION_REASON],
	};
	struct radiant_act_dropper_page2 d;
	uint8_t out[8];

	radiant_act_dropper_page2_encode(&p, out);
	zassert_mem_equal(out, v->bytes, 8, "%s: encode", v->name);
	zassert_ok(radiant_act_dropper_page2_decode(v->bytes, &d), "%s", v->name);
	zassert_equal(d.seq, p.seq, "%s", v->name);
	zassert_equal(d.height, p.height, "%s", v->name);
	zassert_equal(d.travel, p.travel, "%s", v->name);
	zassert_equal(d.release_count, p.release_count, "%s", v->name);
	zassert_equal(d.decision_reason, p.decision_reason, "%s", v->name);
}

static void check_record(const struct dropper_vec *v)
{
	const int32_t *f = v->f;
	struct radiant_act_record r = {
		.quantity = (uint8_t)f[DV_RECORD_QUANTITY],
		.value = (uint16_t)f[DV_RECORD_VALUE],
		.validity = (uint8_t)f[DV_RECORD_VALIDITY],
		.source = (uint8_t)f[DV_RECORD_SOURCE],
		.calibration = (uint8_t)f[DV_RECORD_CALIBRATION],
		.used = f[DV_RECORD_USED] != 0,
		.triggered = f[DV_RECORD_TRIGGERED] != 0,
		.age_ms = (uint16_t)f[DV_RECORD_AGE_MS],
		.seq = (uint8_t)f[DV_RECORD_SEQ],
	};
	struct radiant_act_record d;
	uint8_t out[8];

	radiant_act_record_encode(3, &r, out);
	zassert_mem_equal(out, v->bytes, 8, "%s: encode", v->name);
	zassert_ok(radiant_act_record_decode(v->bytes, &d), "%s", v->name);
	zassert_equal(d.quantity, r.quantity, "%s", v->name);
	zassert_equal(d.value, r.value, "%s", v->name);
	zassert_equal(d.validity, r.validity, "%s", v->name);
	zassert_equal(d.source, r.source, "%s", v->name);
	zassert_equal(d.calibration, r.calibration, "%s", v->name);
	zassert_equal(d.used, r.used, "%s", v->name);
	zassert_equal(d.triggered, r.triggered, "%s", v->name);
	zassert_equal(d.age_ms, r.age_ms, "%s", v->name);
	zassert_equal(d.seq, r.seq, "%s", v->name);
}

static void check_p33(const struct dropper_vec *v)
{
	const int32_t *f = v->f;
	struct radiant_act_p33 p = {
		.state = (uint8_t)f[DV_P33_STATE],
		.slot = (uint8_t)f[DV_P33_SLOT],
		.procedure = (uint16_t)f[DV_P33_PROCEDURE],
		.reason = (uint8_t)f[DV_P33_REASON],
		.progress = (uint8_t)f[DV_P33_PROGRESS],
		.remaining = (uint8_t)f[DV_P33_REMAINING],
		.seq = (uint8_t)f[DV_P33_SEQ],
		.reason_class = (uint8_t)f[DV_P33_REASON_CLASS],
	};
	struct radiant_act_p33 d;
	uint8_t out[8];

	radiant_act_p33_encode(&p, out);
	zassert_mem_equal(out, v->bytes, 8, "%s: encode", v->name);
	zassert_ok(radiant_act_p33_decode(v->bytes, &d), "%s", v->name);
	zassert_equal(d.state, p.state, "%s", v->name);
	zassert_equal(d.slot, p.slot, "%s", v->name);
	zassert_equal(d.procedure, p.procedure, "%s", v->name);
	zassert_equal(d.reason, p.reason, "%s", v->name);
	zassert_equal(d.progress, p.progress, "%s", v->name);
	zassert_equal(d.remaining, p.remaining, "%s", v->name);
	zassert_equal(d.seq, p.seq, "%s", v->name);
	zassert_equal(d.reason_class, p.reason_class, "%s", v->name);
}

static void check_p34(const struct dropper_vec *v)
{
	const int32_t *f = v->f;
	struct radiant_act_p34 p = {
		.event = (uint16_t)f[DV_P34_EVENT],
		.code = (uint8_t)f[DV_P34_CODE],
		.data = { (uint8_t)f[DV_P34_D0], (uint8_t)f[DV_P34_D1],
			  (uint8_t)f[DV_P34_D2], (uint8_t)f[DV_P34_D3] },
	};
	struct radiant_act_p34 d;
	uint8_t out[8];

	radiant_act_p34_encode(&p, out);
	zassert_mem_equal(out, v->bytes, 8, "%s: encode", v->name);
	zassert_ok(radiant_act_p34_decode(v->bytes, &d), "%s", v->name);
	zassert_equal(d.event, p.event, "%s", v->name);
	zassert_equal(d.code, p.code, "%s", v->name);
	zassert_mem_equal(d.data, p.data, 4, "%s", v->name);
	if (p.code == RADIANT_ACT_DROPPER_EV_RELEASE_ENDED) {
		/* slot, cause, duration (uint16, 0.1 s) */
		zassert_true(d.data[1] <= RADIANT_ACT_DROPPER_END_LINK_LOST,
			     "%s: cause", v->name);
	}
}

static void check_decl16(const struct dropper_vec *v)
{
	const int32_t *f = v->f;
	uint8_t out[8];
	uint8_t type, dflt;
	uint16_t travel, max_release;

	radiant_act_dropper_decl16_encode((uint8_t)f[DV_DECL16_TYPE],
					  (uint8_t)f[DV_DECL16_DEFAULT_RELEASE],
					  (uint16_t)f[DV_DECL16_TRAVEL],
					  (uint16_t)f[DV_DECL16_MAX_RELEASE], out);
	zassert_mem_equal(out, v->bytes, 8, "%s: encode", v->name);
	zassert_ok(radiant_act_dropper_decl16_decode(v->bytes, &type, &dflt,
						     &travel, &max_release));
	zassert_equal(type, f[DV_DECL16_TYPE]);
	zassert_equal(dflt, f[DV_DECL16_DEFAULT_RELEASE]);
	zassert_equal(travel, f[DV_DECL16_TRAVEL]);
	zassert_equal(max_release, f[DV_DECL16_MAX_RELEASE]);
}

static void check_decl17(const struct dropper_vec *v)
{
	const int32_t *f = v->f;
	uint8_t out[8];

	radiant_act_dropper_decl17_encode((uint8_t)f[DV_DECL17_WAKE_SOURCES],
					  (uint8_t)f[DV_DECL17_AWAKE_10S],
					  (uint8_t)f[DV_DECL17_KEEPALIVE_10MS],
					  (uint8_t)f[DV_DECL17_MAX_WAITING],
					  (uint8_t)f[DV_DECL17_STANDBY_5MS], out);
	zassert_mem_equal(out, v->bytes, 8, "%s: encode", v->name);
	zassert_equal(v->bytes[1], RADIANT_ACT_DROPPER_DECL_WAKE);
}

static void check_cp(const struct dropper_vec *v)
{
	const int32_t *f = v->f;
	uint8_t op = (uint8_t)f[DV_CP_OPCODE];
	int32_t reason = f[DV_CP_REASON];
	uint8_t r = reason < 0 ? 0xFFu : (uint8_t)reason;
	struct radiant_act_fields d;
	uint8_t out[5];
	size_t n;

	zassert_ok(radiant_act_body_decode(
			   v->bytes, v->len, false,
			   op == RADIANT_ACT_DROPPER_OP_RELEASE
				   ? &radiant_act_dropper_release_layout
				   : NULL,
			   NULL, NULL, &d),
		   "%s: decode", v->name);
	zassert_equal(d.opcode, op, "%s", v->name);
	zassert_false(d.incomplete, "%s", v->name);
	zassert_equal(d.reason, r, "%s", v->name);
	switch (op) {
	case RADIANT_ACT_DROPPER_OP_RELEASE:
		zassert_equal(d.p[0], f[DV_CP_RELEASE_KIND], "%s", v->name);
		zassert_equal(d.p[1], f[DV_CP_ARGUMENT], "%s", v->name);
		n = radiant_act_dropper_release_body(
			(uint8_t)f[DV_CP_RELEASE_KIND],
			(uint16_t)f[DV_CP_ARGUMENT], r, out);
		break;
	case RADIANT_ACT_OP_SET_POSITION:
		zassert_equal(d.p[0], f[DV_CP_SEMANTIC], "%s", v->name);
		n = radiant_act_dropper_set_position_body(
			(uint8_t)f[DV_CP_SEMANTIC], r, out);
		break;
	case RADIANT_ACT_OP_HOLD:
		n = radiant_act_dropper_hold_body(r, out);
		break;
	default:
		zassert_unreachable("%s: opcode 0x%02x", v->name, op);
		return;
	}
	zassert_equal(n, v->len, "%s", v->name);
	zassert_mem_equal(out, v->bytes, n, "%s: encode", v->name);
}

static void check_data(const struct dropper_vec *v)
{
	const int32_t *f = v->f;
	struct radiant_act_dropper_data in = {
		.flags = (uint16_t)f[DV_DATA_FLAGS],
		.mode = (uint8_t)f[DV_DATA_MODE],
		.position = (uint8_t)f[DV_DATA_POSITION],
		.requested = (uint8_t)f[DV_DATA_REQUESTED],
		.status = (uint8_t)f[DV_DATA_STATUS],
		.last_procedure = (uint8_t)f[DV_DATA_LAST_PROCEDURE],
		.basis = (uint8_t)f[DV_DATA_BASIS],
		.height = (uint16_t)f[DV_DATA_HEIGHT],
		.travel = (uint16_t)f[DV_DATA_TRAVEL],
		.release_count = (uint8_t)f[DV_DATA_RELEASE_COUNT],
		.decision_reason = (uint8_t)f[DV_DATA_DECISION_REASON],
	};
	struct radiant_act_dropper_data d;
	uint8_t out[32];
	int n = radiant_act_dropper_data_encode(&in, out, sizeof(out));

	zassert_equal(n, v->len, "%s: length %d", v->name, n);
	zassert_mem_equal(out, v->bytes, v->len, "%s: encode", v->name);
	zassert_ok(radiant_act_dropper_data_decode(v->bytes, v->len, &d));
	zassert_mem_equal(&d, &in, sizeof(d), "%s: decode", v->name);
}

ZTEST(dropper_vectors, test_every_vector)
{
	int seen[DV_SELECTORS] = { 0 };
	int total = 0;

	for (size_t i = 0; i < DROPPER_VECTORS; i++) {
		const struct dropper_vec *v = &dropper_vectors[i];

		switch (v->sel) {
		case DV_PAGE1:
			check_page1(v);
			break;
		case DV_PAGE2:
			check_page2(v);
			break;
		case DV_RECORD:
			check_record(v);
			break;
		case DV_P33:
			check_p33(v);
			break;
		case DV_P34:
			check_p34(v);
			break;
		case DV_DECL16:
			check_decl16(v);
			break;
		case DV_DECL17:
			check_decl17(v);
			break;
		case DV_CP:
			check_cp(v);
			break;
		case DV_DATA:
			check_data(v);
			break;
		default:
			zassert_unreachable("%s", v->name);
		}
		seen[v->sel]++;
	}
	for (int s = 0; s < DV_SELECTORS; s++) {
		zassert_true(seen[s] > 0, "no vector of selector %d", s);
		total += seen[s];
	}
	TC_PRINT("%d vectors: %d page 1, %d page 2, %d records, %d page 33, "
		 "%d page 34, %d+%d declarations, %d Control Point, %d Seatpost "
		 "Data\n", total, seen[DV_PAGE1], seen[DV_PAGE2], seen[DV_RECORD],
		 seen[DV_P33], seen[DV_P34], seen[DV_DECL16], seen[DV_DECL17],
		 seen[DV_CP], seen[DV_DATA]);
	zassert_equal(total, DROPPER_VECTORS);
}

ZTEST_SUITE(dropper_vectors, NULL, NULL, NULL, NULL, NULL);
