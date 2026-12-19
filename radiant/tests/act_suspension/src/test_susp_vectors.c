/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Every vector of tests/vectors/ecomp/suspension.json, encoded and decoded
 * byte for byte by radiant_act_suspension.c's codecs (pages 1 and 2,
 * declarations 16 and 18, Suspension Data) and by the common Control Point
 * decoder (SET_POSITION, STEP), and the suspension byte strings of
 * traces/actuator.json decoded and checked against the fields the trace
 * gives (susp_vectors.h, tools/gen_ecomp_kind_vectors.py suspension).
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_suspension.h>
#include <radiant/radiant_profile_actuator.h>

#include "susp_vectors.h"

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
	const struct radiant_act_susp_page1 *p = d;

	G("seq", p->seq) G("mode", p->mode) G("setting", p->setting)
	G("requested", p->requested) G("basis", p->basis)
	G("changing", p->changing) G("fault", p->fault)
	G("override", p->override) G("at_fallback", p->at_fallback)
	G("request_present", p->request_present) G("locked", p->locked)
	G("last_state", p->last_state) G("last_slot", p->last_slot)
	G("decision_reason", p->decision_reason)
	return false;
}

static bool g_p2(const void *d, const char *k, int64_t *out)
{
	const struct radiant_act_susp_page2 *p = d;

	G("seq", p->seq) G("travel_pct", p->t.pct) G("travel", p->t.travel)
	G("total", p->t.total)
	return false;
}

struct decl {
	uint8_t id;
	uint8_t type, settings, power_loss, fallback_setting;
	bool fallback_hold;
	uint16_t total_travel;
	uint8_t index, count, semantic, rank;
};

static bool g_decl(const void *d, const char *k, int64_t *out)
{
	const struct decl *p = d;

	G("id", p->id)
	if (p->id == RADIANT_ACT_SUSP_DECL_ELEMENT) {
		G("type", p->type) G("settings", p->settings)
		G("power_loss", p->power_loss)
		G("fallback_hold", p->fallback_hold)
		G("fallback_setting", p->fallback_setting)
		G("total_travel", p->total_travel)
	} else {
		G("index", p->index) G("count", p->count)
		G("semantic", p->semantic) G("rank", p->rank)
	}
	return false;
}

static bool g_data(const void *dv, const char *k, int64_t *out)
{
	const struct radiant_act_susp_data *d = dv;

	G("flags", d->flags) G("mode", d->mode) G("setting", d->setting)
	G("requested", d->requested) G("status", d->status)
	G("last_procedure", d->last_procedure)
	G("decision_reason", d->decision_reason) G("travel_pct", d->t.pct)
	G("travel", d->t.travel) G("total", d->t.total)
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

static void page_vector(const struct kv *v)
{
	uint8_t out[8];

	zassert_equal(v->hexlen, 8u, "%s", v->name);
	switch (v->page) {
	case 1: {
		struct radiant_act_susp_page1 p;

		zassert_ok(radiant_act_susp_page1_decode(v->hex, &p));
		check_fields(v, &p, g_p1);
		if (v->complete) {
			memset(&p, 0, sizeof(p));
			p.seq = (uint8_t)need(v, "seq");
			p.mode = (uint8_t)need(v, "mode");
			p.setting = (uint8_t)need(v, "setting");
			p.requested = (uint8_t)need(v, "requested");
			p.basis = (uint8_t)need(v, "basis");
			p.changing = need(v, "changing") != 0;
			p.fault = need(v, "fault") != 0;
			p.override = need(v, "override") != 0;
			p.at_fallback = need(v, "at_fallback") != 0;
			p.request_present = need(v, "request_present") != 0;
			p.locked = need(v, "locked") != 0;
			p.last_state = (uint8_t)need(v, "last_state");
			p.last_slot = (uint8_t)need(v, "last_slot");
			p.decision_reason = (uint8_t)need(v, "decision_reason");
			radiant_act_susp_page1_encode(&p, out);
			expect(v, out, 8);
		}
		break;
	}
	case 2: {
		struct radiant_act_susp_page2 p;

		zassert_ok(radiant_act_susp_page2_decode(v->hex, &p));
		check_fields(v, &p, g_p2);
		if (v->complete) {
			memset(&p, 0, sizeof(p));
			p.seq = (uint8_t)need(v, "seq");
			p.t.pct = (uint8_t)need(v, "travel_pct");
			p.t.travel = (uint16_t)need(v, "travel");
			p.t.total = (uint16_t)need(v, "total");
			radiant_act_susp_page2_encode(&p, out);
			expect(v, out, 8);
		}
		break;
	}
	case 57: {
		struct decl d;

		memset(&d, 0, sizeof(d));
		d.id = v->hex[1];
		if (d.id == RADIANT_ACT_SUSP_DECL_ELEMENT) {
			zassert_ok(radiant_act_susp_decl16_decode(
				v->hex, &d.type, &d.settings, &d.power_loss,
				&d.fallback_hold, &d.fallback_setting,
				&d.total_travel));
		} else {
			zassert_equal(d.id, RADIANT_ACT_SUSP_DECL_SETTING, "%s",
				      v->name);
			zassert_ok(radiant_act_susp_decl18_decode(
				v->hex, &d.index, &d.count, &d.semantic, &d.rank));
		}
		check_fields(v, &d, g_decl);
		if (v->complete && d.id == RADIANT_ACT_SUSP_DECL_ELEMENT) {
			radiant_act_susp_decl16_encode(
				(uint8_t)need(v, "type"), (uint8_t)need(v, "settings"),
				(uint8_t)need(v, "power_loss"),
				need(v, "fallback_hold") != 0,
				(uint8_t)need(v, "fallback_setting"),
				(uint16_t)need(v, "total_travel"), out);
			expect(v, out, 8);
		} else if (v->complete) {
			radiant_act_susp_decl18_encode(
				(uint8_t)need(v, "index"), (uint8_t)need(v, "count"),
				(uint8_t)need(v, "semantic"), (uint8_t)need(v, "rank"),
				out);
			expect(v, out, 8);
		}
		break;
	}
	default:
		zassert_unreachable("%s: page %d", v->name, v->page);
	}
}

static void data_vector(const struct kv *v)
{
	struct radiant_act_susp_data d;
	uint8_t out[RADIANT_ACT_SUSP_DATA_MAX];
	int n;

	zassert_ok(radiant_act_susp_data_decode(v->hex, v->hexlen, &d));
	check_fields(v, &d, g_data);
	if (!v->complete) {
		return;
	}
	memset(&d, 0, sizeof(d));
	d.flags = (uint16_t)need(v, "flags");
	d.mode = (uint8_t)need(v, "mode");
	d.setting = (uint8_t)need(v, "setting");
	d.requested = (uint8_t)need(v, "requested");
	d.status = (uint8_t)need(v, "status");
	d.last_procedure = (uint8_t)need(v, "last_procedure");
	d.decision_reason = (uint8_t)need(v, "decision_reason");
	if (d.flags & RADIANT_ACT_SUSP_DATA_F_TRAVEL) {
		d.t.pct = (uint8_t)need(v, "travel_pct");
		d.t.travel = (uint16_t)need(v, "travel");
		d.t.total = (uint16_t)need(v, "total");
	}
	n = radiant_act_susp_data_encode(&d, out, sizeof(out));
	zassert_true(n > 0, "%s: encode %d", v->name, n);
	expect(v, out, (size_t)n);
}

/* SET_POSITION and STEP: the common decoder (the kind has no opcode of its
 * own), and the kind's body builders give the same bytes. */
static void cp_vector(const struct kv *v)
{
	struct radiant_act_fields f;
	uint8_t out[4];
	size_t n;

	zassert_ok(radiant_act_body_decode(v->hex, v->hexlen, false, NULL, NULL,
					   NULL, &f));
	zassert_equal(f.opcode, need(v, "opcode"), "%s", v->name);
	zassert_false(f.incomplete, "%s", v->name);
	if (f.opcode == RADIANT_ACT_OP_SET_POSITION) {
		zassert_equal(f.p[0], need(v, "semantic"), "%s", v->name);
		n = radiant_act_susp_set_position_body((uint8_t)f.p[0], 0xFF, out);
	} else {
		zassert_equal(f.opcode, RADIANT_ACT_OP_STEP, "%s", v->name);
		zassert_equal(f.p[0], need(v, "request_sequence"), "%s", v->name);
		zassert_equal(f.p[1], need(v, "steps"), "%s", v->name);
		n = radiant_act_susp_step_body((uint8_t)f.p[0], (int8_t)f.p[1],
					       0xFF, out);
	}
	expect(v, out, n);
}

ZTEST(act_susp_vectors, test_every_suspension_vector)
{
	int complete = 0;

	zassert_equal(SUSPENSION_VECTOR_COUNT, 9, "suspension vectors changed");
	for (size_t i = 0; i < SUSPENSION_VECTOR_COUNT; i++) {
		const struct kv *v = &suspension_vectors[i];

		TC_PRINT("%s\n", v->name);
		if (v->page != 0) {
			page_vector(v);
		} else if (strcmp(v->gatt, "Suspension Data") == 0) {
			data_vector(v);
		} else if (strcmp(v->gatt, "Control Point") == 0) {
			cp_vector(v);
		} else {
			zassert_unreachable("%s: %s", v->name, v->gatt);
		}
		complete += v->complete;
	}
	zassert_equal(complete, 8, "every vector of suspension.json");
}

/* A value short of the group it flags is refused; an encoder asked for a
 * group it does not build, or a short buffer, too. TOGGLE's body. */
ZTEST(act_susp_vectors, test_data_bounds_and_bodies)
{
	static const uint8_t travel_short[] = { 0x01, 0x00, 0, 1, 1, 0x42, 3,
						0xFF, 28, 0xA4, 0x01 };
	struct radiant_act_susp_data d;
	uint8_t out[RADIANT_ACT_SUSP_DATA_MAX];
	struct radiant_act_fields f;

	zassert_equal(radiant_act_susp_data_decode(travel_short, 7, &d), -EINVAL);
	zassert_equal(radiant_act_susp_data_decode(travel_short,
						   sizeof(travel_short), &d),
		      -EINVAL);
	/* bit 0 clear: the 8 fixed bytes, the rest ignored */
	{
		uint8_t plain[sizeof(travel_short)];

		memcpy(plain, travel_short, sizeof(plain));
		plain[0] = 0;
		zassert_ok(radiant_act_susp_data_decode(plain, sizeof(plain), &d));
		zassert_equal(d.t.pct, 0xFF);
	}
	memset(&d, 0, sizeof(d));
	d.flags = RADIANT_ACT_SUSP_DATA_F_RECORDS;
	zassert_equal(radiant_act_susp_data_encode(&d, out, sizeof(out)), -EINVAL);
	d.flags = RADIANT_ACT_SUSP_DATA_F_TRAVEL;
	zassert_equal(radiant_act_susp_data_encode(&d, out, 12), -EINVAL);
	d.flags = 0;
	zassert_equal(radiant_act_susp_data_encode(&d, out, 8), 8);

	zassert_equal(radiant_act_susp_toggle_body(7, 0xFF, out), 2);
	zassert_ok(radiant_act_body_decode(out, 2, false, NULL, NULL, NULL, &f));
	zassert_equal(f.opcode, RADIANT_ACT_OP_TOGGLE);
	zassert_equal(f.p[0], 7);
	zassert_equal(radiant_act_susp_set_position_body(3, 0x11, out), 3);
	zassert_equal(out[2], 0x11);
	zassert_equal(radiant_act_susp_step_body(1, -2, 0x11, out), 4);
	zassert_equal(out[2], 0xFE);
}

ZTEST_SUITE(act_susp_vectors, NULL, NULL, NULL, NULL, NULL);
