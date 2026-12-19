/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Every vector of tests/vectors/ecomp/aero.json, encoded and decoded byte
 * for byte by radiant_act_aero.c's codecs (page 1, page 57 declarations,
 * the MOVE_TO Control Point body, Aero Element Data), and every aero byte
 * string of traces/aero.json (pages 1, 2 and 57, Aero Element Data)
 * decoded and checked against the fields the trace gives (aero_vectors.h,
 * tools/gen_ecomp_kind_vectors.py aero).
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_aero.h>
#include <radiant/radiant_profile_actuator.h>

#include "aero_vectors.h"

static bool field(const struct kv *v, const char *k, int64_t *out)
{
	for (uint8_t i = 0; i < v->nf; i++) {
		if (strcmp(v->f[i].k, k) == 0) {
			*out = v->f[i].i;
			return true;
		}
	}
	return false;
}

static int64_t need(const struct kv *v, const char *k)
{
	int64_t x = 0;

	zassert_true(field(v, k, &x), "%s: no field %s", v->name, k);
	return x;
}

typedef bool (*getter)(const void *d, const char *k, int64_t *out);

#define G(name, expr)                         \
	if (strcmp(k, name) == 0) {           \
		*out = (int64_t)(expr);       \
		return true;                  \
	}

static bool g_p1(const void *d, const char *k, int64_t *out)
{
	const struct radiant_act_aero_page1 *p = d;

	G("seq", p->seq) G("mode", p->mode) G("requested", p->requested)
	G("position", p->position) G("basis", p->basis) G("moving", p->moving)
	G("fault", p->fault) G("override", p->override)
	G("at_fallback", p->at_fallback)
	G("request_present", p->request_present) G("lock", p->lock)
	G("last_state", p->last_state) G("decision_reason", p->decision_reason)
	return false;
}

static bool g_rec(const void *d, const char *k, int64_t *out)
{
	const struct radiant_act_record *r = d;

	G("quantity", r->quantity) G("value", r->value)
	G("validity", r->validity) G("source", r->source)
	G("calibration", r->calibration) G("used", r->used)
	G("triggered", r->triggered) G("age_ms", r->age_ms) G("seq", r->seq)
	return false;
}

struct decl {
	uint8_t id;
	struct radiant_act_aero_decl16 d16;
	uint8_t rises, falls;
	uint16_t up_ms, home_ms;
	uint8_t index, count, position, semantic;
	uint8_t triggers;
};

static bool g_decl(const void *dv, const char *k, int64_t *out)
{
	const struct decl *d = dv;

	G("id", d->id)
	if (d->id == RADIANT_ACT_AERO_DECL_ELEMENT) {
		G("type", d->d16.type) G("feedback", d->d16.feedback)
		G("power_loss", d->d16.power_loss) G("discrete", d->d16.discrete)
		G("fallback_hold", d->d16.fallback_hold)
		G("lock_where_it_is", d->d16.lock_where_it_is)
		G("home_lowest", d->d16.home_lowest)
		G("resolution", d->d16.resolution)
		G("fallback_position", d->d16.fallback_position)
		G("lock_position", d->d16.lock_position)
	}
	G("rises", d->rises) G("falls", d->falls)
	G("home_to_full_ms", d->up_ms) G("full_to_home_ms", d->home_ms)
	G("index", d->index) G("count", d->count) G("position", d->position)
	G("semantic", d->semantic) G("triggers", d->triggers)
	return false;
}

static bool g_data(const void *dv, const char *k, int64_t *out)
{
	const struct radiant_act_aero_data *d = dv;

	G("flags", d->flags) G("mode", d->mode) G("requested", d->requested)
	G("position", d->position) G("status", d->status)
	G("lock_and_last", d->lock_and_last)
	G("decision_reason", d->decision_reason)
	G("unknown_flag", d->unknown_flag)
	return false;
}

static void check_fields(const struct kv *v, const void *d, getter g)
{
	for (uint8_t i = 0; i < v->nf; i++) {
		int64_t got = 0;

		zassert_true(g(d, v->f[i].k, &got), "%s: field %s unknown", v->name,
			     v->f[i].k);
		zassert_equal(got, v->f[i].i, "%s: %s = %lld, want %lld", v->name,
			      v->f[i].k, (long long)got, (long long)v->f[i].i);
	}
}

static void expect(const struct kv *v, const uint8_t *got, size_t n)
{
	zassert_equal(n, v->hexlen, "%s: length %u, want %u", v->name,
		      (unsigned int)n, v->hexlen);
	zassert_mem_equal(got, v->hex, n, "%s: bytes differ", v->name);
}

static void decl_decode(const uint8_t in[8], struct decl *d)
{
	memset(d, 0, sizeof(*d));
	d->id = in[1];
	switch (d->id) {
	case RADIANT_ACT_AERO_DECL_ELEMENT:
		zassert_ok(radiant_act_aero_decl16_decode(in, &d->d16));
		break;
	case RADIANT_ACT_AERO_DECL_EFFECTS:
		d->rises = in[2];
		d->falls = in[3];
		break;
	case RADIANT_ACT_AERO_DECL_TIMES:
		d->up_ms = (uint16_t)radiant_act_get_le(&in[2], 2);
		d->home_ms = (uint16_t)radiant_act_get_le(&in[4], 2);
		break;
	case RADIANT_ACT_AERO_DECL_POSITION:
		d->index = in[2];
		d->count = in[3];
		d->position = in[4];
		d->semantic = in[5];
		break;
	case RADIANT_ACT_AERO_DECL_TRIGGERS:
		d->triggers = in[2];
		break;
	default:
		zassert_unreachable("declaration %u", d->id);
	}
}

static void decl_encode(const struct kv *v, const struct decl *d,
			uint8_t out[8])
{
	switch (d->id) {
	case RADIANT_ACT_AERO_DECL_ELEMENT:
		radiant_act_aero_decl16_encode(&d->d16, out);
		break;
	case RADIANT_ACT_AERO_DECL_EFFECTS:
		radiant_act_aero_decl17_encode(d->rises, d->falls, out);
		break;
	case RADIANT_ACT_AERO_DECL_TIMES:
		radiant_act_aero_decl18_encode(d->up_ms, d->home_ms, out);
		break;
	case RADIANT_ACT_AERO_DECL_POSITION:
		radiant_act_aero_decl19_encode(
			(uint8_t)need(v, "index"), (uint8_t)need(v, "count"),
			(uint8_t)need(v, "position"), (uint8_t)need(v, "semantic"),
			out);
		break;
	default:
		radiant_act_aero_decl20_encode(d->triggers, out);
		break;
	}
}

static void page_vector(const struct kv *v)
{
	uint8_t out[8];

	zassert_equal(v->hexlen, 8u, "%s", v->name);
	zassert_equal(v->hex[0], v->page, "%s: page byte", v->name);
	switch (v->page) {
	case 1: {
		struct radiant_act_aero_page1 p;

		zassert_ok(radiant_act_aero_page1_decode(v->hex, &p));
		check_fields(v, &p, g_p1);
		if (v->complete) {
			radiant_act_aero_page1_encode(&p, out);
			expect(v, out, 8);
		}
		break;
	}
	case 2: {
		struct radiant_act_record r;

		zassert_ok(radiant_act_record_decode(v->hex, &r));
		check_fields(v, &r, g_rec);
		/* the record re-encodes to the same bytes */
		radiant_act_record_encode(2, &r, out);
		expect(v, out, 8);
		break;
	}
	case 57: {
		struct decl d;

		decl_decode(v->hex, &d);
		check_fields(v, &d, g_decl);
		decl_encode(v, &d, out);
		expect(v, out, 8);
		break;
	}
	default:
		zassert_unreachable("%s: page %d", v->name, v->page);
	}
}

static void cp_vector(const struct kv *v)
{
	struct radiant_act_fields f;
	uint8_t out[3];
	size_t n;

	zassert_ok(radiant_act_body_decode(v->hex, v->hexlen, false, NULL, NULL,
					   NULL, &f));
	zassert_equal(f.opcode, need(v, "opcode"), "%s", v->name);
	zassert_equal(f.opcode, RADIANT_ACT_OP_MOVE_TO, "%s", v->name);
	zassert_equal(f.p[0], need(v, "target"), "%s", v->name);
	n = radiant_act_aero_move_to_body((uint8_t)f.p[0], 0xFF, out);
	expect(v, out, n);
}

static void data_vector(const struct kv *v)
{
	struct radiant_act_aero_data d;
	uint8_t out[RADIANT_ACT_AERO_DATA_MAX];
	int n;

	zassert_ok(radiant_act_aero_data_decode(v->hex, v->hexlen, &d));
	check_fields(v, &d, g_data);
	if (d.unknown_flag == 0xFFu) {
		n = radiant_act_aero_data_encode(&d, out, sizeof(out));
		zassert_true(n > 0, "%s: encode %d", v->name, n);
		expect(v, out, (size_t)n);
	}
}

ZTEST(aero_vectors, test_every_vector)
{
	int seen[4] = { 0 };

	for (size_t i = 0; i < AERO_VECTOR_COUNT; i++) {
		const struct kv *v = &aero_vectors[i];

		if (v->page != 0) {
			page_vector(v);
			seen[0]++;
		} else if (strcmp(v->gatt, "Control Point") == 0) {
			cp_vector(v);
			seen[1]++;
		} else {
			zassert_equal(strcmp(v->gatt, "Aero Element Data"), 0, "%s",
				      v->name);
			data_vector(v);
			seen[2]++;
		}
	}
	TC_PRINT("%d pages, %d Control Point, %d Aero Element Data\n", seen[0],
		 seen[1], seen[2]);
	zassert_equal(seen[0] + seen[1] + seen[2], AERO_VECTOR_COUNT);
}

/* A Data value with input records and a flag this decoder does not know
 * (2.1 rule 8: the read stops there, what came before stands). */
ZTEST(aero_vectors, test_data_records_and_unknown_flag)
{
	struct radiant_act_aero_data d = {
		.flags = RADIANT_ACT_AERO_DATA_F_REASON |
			 RADIANT_ACT_AERO_DATA_F_RECORDS,
		.mode = 1, .requested = 80, .position = 42, .status = 0x44,
		.lock_and_last = 0x10, .decision_reason = 5, .nrecords = 2,
		.records = {
			{ .quantity = 1, .value = 1250, .source = 1,
			  .calibration = 3, .used = true, .triggered = true,
			  .age_ms = 40 },
			{ .quantity = 4, .value = 120, .calibration = 3,
			  .used = true, .age_ms = 0 },
		},
	};
	struct radiant_act_aero_data back;
	uint8_t out[RADIANT_ACT_AERO_DATA_MAX + 4];
	int n = radiant_act_aero_data_encode(&d, out, sizeof(out));

	zassert_equal(n, 8 + 1 + 12);
	zassert_ok(radiant_act_aero_data_decode(out, (size_t)n, &back));
	zassert_equal(back.nrecords, 2);
	zassert_equal(back.records[0].value, 1250);
	zassert_true(back.records[0].triggered);
	zassert_equal(back.records[1].quantity, 4);
	zassert_equal(back.unknown_flag, 0xFF);
	/* bit 2, unknown: its field is not read */
	out[0] |= 0x04;
	out[n] = 0xAA;
	zassert_ok(radiant_act_aero_data_decode(out, (size_t)n + 1u, &back));
	zassert_equal(back.unknown_flag, 2);
	zassert_equal(back.nrecords, 2);
	zassert_equal(back.decision_reason, 5);
	/* a flag this encoder does not carry is refused */
	d.flags |= 0x0004;
	zassert_equal(radiant_act_aero_data_encode(&d, out, sizeof(out)), -EINVAL);
}

ZTEST_SUITE(aero_vectors, NULL, NULL, NULL, NULL, NULL);
