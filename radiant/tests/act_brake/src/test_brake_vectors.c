/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Every vector of tests/vectors/ecomp/brake.json, encoded and decoded byte
 * for byte by radiant_act_brake.c's codecs, and every brake byte string of
 * traces/brake.json decoded and checked against the fields the trace gives
 * (brake_vectors.h, tools/gen_ecomp_kind_vectors.py brake).
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_brake.h>
#include <radiant/radiant_profile_actuator.h>

#include "brake_vectors.h"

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

/* One decoded field by name; false for a name this page does not have. */
typedef bool (*getter)(const void *d, const char *k, int64_t *out);

#define G(name, expr)                         \
	if (strcmp(k, name) == 0) {           \
		*out = (int64_t)(expr);       \
		return true;                  \
	}

static bool g_p1(const void *d, const char *k, int64_t *out)
{
	const struct radiant_act_brake_p1 *p = d;

	G("seq", p->seq) G("demand", p->demand) G("engagement", p->engagement)
	G("count", p->count) G("change_age", p->change_age) G("effort", p->effort)
	G("abs", p->abs) G("fault", p->fault)
	G("calibration_needed", p->calibration_needed)
	return false;
}

static bool g_p2(const void *d, const char *k, int64_t *out)
{
	const struct radiant_act_brake_p2 *p = d;

	G("seq", p->seq) G("category", p->category) G("abs_mode", p->abs_mode)
	G("episodes", p->episodes) G("cycles", p->cycles)
	G("wheel_lift", p->wheel_lift)
	return false;
}

static bool g_sum(const void *d, const char *k, int64_t *out)
{
	const struct radiant_act_brake_summary *s = d;

	G("application", s->number) G("application_lo", s->number)
	G("start", s->start) G("duration", s->duration)
	G("peak_effort", s->peak_effort) G("abs_episodes", s->episodes)
	G("entry_speed", s->entry_speed) G("exit_speed", s->exit_speed)
	G("distance", s->distance) G("work", s->work)
	return false;
}

struct decl {
	uint8_t id;
	struct radiant_act_brake_sources s;
	uint8_t quantity;
	uint16_t full_scale;
};

static bool g_decl(const void *d, const char *k, int64_t *out)
{
	const struct decl *p = d;

	G("id", p->id) G("demand_source", p->s.demand)
	G("engagement_source", p->s.engagement) G("effort_source", p->s.effort)
	G("refresh_10ms", p->s.refresh_10ms) G("quantity", p->quantity)
	G("full_scale", p->full_scale)
	return false;
}

static bool g_data(const void *dv, const char *k, int64_t *out)
{
	const struct radiant_act_brake_data *d = dv;

	G("flags", d->flags) G("signals", d->signals) G("count", d->count)
	G("change_age", d->change_age) G("effort", d->effort)
	G("status", d->status) G("category", d->abs.category)
	G("abs_mode", d->abs.abs_mode) G("episodes", d->abs.episodes)
	G("cycles", d->abs.cycles) G("wheel_lift", d->abs.wheel_lift)
	G("application", d->app.number) G("start", d->app.start)
	G("duration", d->app.duration) G("peak_effort", d->app.peak_effort)
	G("abs_episodes", d->app.episodes) G("entry_speed", d->app.entry_speed)
	G("exit_speed", d->app.exit_speed) G("distance", d->app.distance)
	G("work", d->app.work) G("unknown_flag", d->unknown_flag)
	return false;
}

/* Every field the vector names equals the decoded one. */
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
		struct radiant_act_brake_p1 p;

		zassert_ok(radiant_act_brake_p1_decode(v->hex, &p));
		check_fields(v, &p, g_p1);
		if (v->complete) {
			memset(&p, 0, sizeof(p));
			p.seq = (uint8_t)need(v, "seq");
			p.demand = (uint8_t)need(v, "demand");
			p.engagement = (uint8_t)need(v, "engagement");
			p.count = (uint16_t)need(v, "count");
			p.change_age = (uint8_t)need(v, "change_age");
			p.effort = (uint8_t)need(v, "effort");
			p.abs = (uint8_t)need(v, "abs");
			p.fault = need(v, "fault") != 0;
			p.calibration_needed = need(v, "calibration_needed") != 0;
			radiant_act_brake_p1_encode(&p, out);
			expect(v, out, 8);
		}
		break;
	}
	case 2: {
		struct radiant_act_brake_p2 p;

		zassert_ok(radiant_act_brake_p2_decode(v->hex, &p));
		check_fields(v, &p, g_p2);
		if (v->complete) {
			p.seq = (uint8_t)need(v, "seq");
			p.category = (uint8_t)need(v, "category");
			p.abs_mode = (uint8_t)need(v, "abs_mode");
			p.episodes = (uint16_t)need(v, "episodes");
			p.cycles = (uint16_t)need(v, "cycles");
			p.wheel_lift = (uint8_t)need(v, "wheel_lift");
			radiant_act_brake_p2_encode(&p, out);
			expect(v, out, 8);
		}
		break;
	}
	case 3:
	case 4:
	case 5: {
		struct radiant_act_brake_summary s;
		int64_t x;

		memset(&s, 0, sizeof(s));
		zassert_ok(radiant_act_brake_summary_decode(v->hex, &s));
		check_fields(v, &s, g_sum);
		if (v->complete) {
			memset(&s, 0, sizeof(s));
			s.number = (uint16_t)(field(v, "application", &x) ? x
					      : need(v, "application_lo"));
			s.start = field(v, "start", &x) ? (uint32_t)x : 0u;
			s.duration = field(v, "duration", &x) ? (uint16_t)x : 0u;
			s.peak_effort = field(v, "peak_effort", &x) ? (uint8_t)x : 0u;
			s.episodes = field(v, "abs_episodes", &x) ? (uint8_t)x : 0u;
			s.entry_speed = field(v, "entry_speed", &x) ? (uint16_t)x : 0u;
			s.exit_speed = field(v, "exit_speed", &x) ? (uint16_t)x : 0u;
			s.distance = field(v, "distance", &x) ? (uint16_t)x : 0u;
			s.work = field(v, "work", &x) ? (uint16_t)x : 0u;
			radiant_act_brake_summary_encode(&s, (uint8_t)v->page, out);
			expect(v, out, 8);
		}
		break;
	}
	case 57: {
		struct decl d;

		memset(&d, 0, sizeof(d));
		d.id = v->hex[1];
		if (d.id == 16u) {
			zassert_ok(radiant_act_brake_decl16_decode(v->hex, &d.s));
		} else {
			zassert_ok(radiant_act_brake_decl17_decode(v->hex, &d.quantity,
								   &d.full_scale));
		}
		check_fields(v, &d, g_decl);
		if (v->complete && d.id == 16u) {
			struct radiant_act_brake_sources s = {
				(uint8_t)need(v, "demand_source"),
				(uint8_t)need(v, "engagement_source"),
				(uint8_t)need(v, "effort_source"),
				(uint8_t)need(v, "refresh_10ms"),
			};

			radiant_act_brake_decl16_encode(&s, out);
			expect(v, out, 8);
		} else if (v->complete) {
			radiant_act_brake_decl17_encode((uint8_t)need(v, "quantity"),
							(uint16_t)need(v, "full_scale"),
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
	struct radiant_act_brake_data d;
	uint8_t out[RADIANT_ACT_BRAKE_DATA_MAX];
	int64_t x;
	int n;

	zassert_ok(radiant_act_brake_data_decode(v->hex, v->hexlen, &d));
	check_fields(v, &d, g_data);
	if (!field(v, "unknown_flag", &x)) {
		zassert_equal(d.unknown_flag, -1, "%s", v->name);
	}
	if (!v->complete) {
		return;
	}
	/* encode from the vector's fields (decode is checked above) */
	memset(&d, 0, sizeof(d));
	d.flags = (uint16_t)need(v, "flags");
	d.signals = (uint8_t)need(v, "signals");
	d.count = (uint16_t)need(v, "count");
	d.change_age = (uint8_t)need(v, "change_age");
	d.effort = (uint8_t)need(v, "effort");
	d.status = (uint8_t)need(v, "status");
	if (d.flags & RADIANT_ACT_BRAKE_DATA_ABS) {
		d.abs.category = (uint8_t)need(v, "category");
		d.abs.abs_mode = (uint8_t)need(v, "abs_mode");
		d.abs.episodes = (uint16_t)need(v, "episodes");
		d.abs.cycles = (uint16_t)need(v, "cycles");
		d.abs.wheel_lift = (uint8_t)need(v, "wheel_lift");
	}
	if (d.flags & RADIANT_ACT_BRAKE_DATA_SUMMARY) {
		d.app.number = (uint16_t)need(v, "application");
		d.app.start = (uint32_t)need(v, "start");
		d.app.duration = (uint16_t)need(v, "duration");
		d.app.peak_effort = (uint8_t)need(v, "peak_effort");
		d.app.episodes = (uint8_t)need(v, "abs_episodes");
		d.app.entry_speed = (uint16_t)need(v, "entry_speed");
		d.app.exit_speed = (uint16_t)need(v, "exit_speed");
	}
	if (d.flags & RADIANT_ACT_BRAKE_DATA_DISTANCE) {
		d.app.distance = (uint16_t)need(v, "distance");
		d.app.work = (uint16_t)need(v, "work");
	}
	n = radiant_act_brake_data_encode(&d, out, sizeof(out));
	zassert_true(n > 0, "%s: encode %d", v->name, n);
	expect(v, out, (size_t)n);
}

static void cp_vector(const struct kv *v)
{
	struct radiant_act_fields f;

	zassert_ok(radiant_act_body_decode(v->hex, v->hexlen, false,
					   radiant_act_brake_ops.kind_layouts[0],
					   NULL, NULL, &f));
	zassert_equal(f.opcode, need(v, "opcode"), "%s", v->name);
	zassert_equal(f.opcode, RADIANT_ACT_BRAKE_OP_SET_ABS_MODE);
	zassert_false(f.incomplete);
	zassert_equal(f.p[0], need(v, "abs_mode"), "%s", v->name);
	zassert_equal(radiant_act_brake_ops.kind_op_class[0], RADIANT_ACT_CLS_MODE);
}

ZTEST(act_brake_vectors, test_every_brake_vector)
{
	int complete = 0;

	zassert_equal(BRAKE_VECTOR_COUNT, 22, "brake vectors changed size");
	for (size_t i = 0; i < BRAKE_VECTOR_COUNT; i++) {
		const struct kv *v = &brake_vectors[i];

		TC_PRINT("%s\n", v->name);
		if (v->page != 0) {
			page_vector(v);
		} else if (strcmp(v->gatt, "Brake Data") == 0) {
			data_vector(v);
		} else if (strcmp(v->gatt, "Control Point") == 0) {
			cp_vector(v);
		} else {
			zassert_unreachable("%s: %s", v->name, v->gatt);
		}
		complete += v->complete;
	}
	zassert_equal(complete, 12, "every vector of brake.json");
}

/* A value short of a group it flags is refused; a short buffer too. */
ZTEST(act_brake_vectors, test_data_bounds)
{
	static const uint8_t abs_short[] = { 0x01, 0x00, 0, 0, 0, 0, 0, 0, 1, 2 };
	struct radiant_act_brake_data d = { .flags = RADIANT_ACT_BRAKE_DATA_RECORDS };
	uint8_t out[8];

	zassert_equal(radiant_act_brake_data_decode(abs_short, 7, &d), -EINVAL);
	zassert_equal(radiant_act_brake_data_decode(abs_short, sizeof(abs_short),
						    &d), -EINVAL);
	d.flags = RADIANT_ACT_BRAKE_DATA_RECORDS;
	zassert_equal(radiant_act_brake_data_encode(&d, out, sizeof(out)), -EINVAL);
	d.flags = RADIANT_ACT_BRAKE_DATA_ABS;
	zassert_equal(radiant_act_brake_data_encode(&d, out, sizeof(out)), -EINVAL);
}

ZTEST_SUITE(act_brake_vectors, NULL, NULL, NULL, NULL, NULL);
