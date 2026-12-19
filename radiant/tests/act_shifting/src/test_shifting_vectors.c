/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Every vector of tests/vectors/ecomp/shifting.json encoded and decoded
 * byte for byte, RadiANT pages and GATT values: the gear changer's pages
 * and declarations, Gear Changer Data and its Control Point bodies by
 * radiant_act_shifting.c's codecs, the common pages it gives gear changer
 * values on by radiant_profile_actuator.c's; and every gear changer byte
 * string of traces/shifting.json decoded and checked against the fields
 * the trace gives (shifting_vectors.h, tools/gen_ecomp_kind_vectors.py
 * shifting).
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_profile_actuator.h>

#include "shifting_vectors.h"

static const struct kv_field *find(const struct kv *v, const char *k)
{
	for (uint8_t i = 0; i < v->nf; i++) {
		if (strcmp(v->f[i].k, k) == 0) {
			return &v->f[i];
		}
	}
	return NULL;
}

static bool field(const struct kv *v, const char *k, int64_t *out)
{
	const struct kv_field *f = find(v, k);

	if (f == NULL || f->s != NULL) {
		return false;
	}
	*out = f->i;
	return true;
}

static int64_t need(const struct kv *v, const char *k)
{
	int64_t x = 0;

	zassert_true(field(v, k, &x), "%s: no field %s", v->name, k);
	return x;
}

static int64_t opt(const struct kv *v, const char *k, int64_t dflt)
{
	int64_t x;

	return field(v, k, &x) ? x : dflt;
}

/* A hex string field as bytes. */
static void need_hex(const struct kv *v, const char *k, uint8_t *out,
		     size_t n)
{
	const struct kv_field *f = find(v, k);

	zassert_true(f != NULL && f->s != NULL, "%s: no field %s", v->name, k);
	zassert_equal(strlen(f->s), 2u * n, "%s: %s length", v->name, k);
	for (size_t i = 0; i < n; i++) {
		char b[3] = { f->s[2 * i], f->s[2 * i + 1], 0 };

		out[i] = (uint8_t)strtoul(b, NULL, 16);
	}
}

typedef bool (*getter)(const void *d, const char *k, int64_t *out);

#define G(name, expr)                         \
	if (strcmp(k, name) == 0) {           \
		*out = (int64_t)(expr);       \
		return true;                  \
	}

static bool g_p1(const void *d, const char *k, int64_t *out)
{
	const struct radiant_act_shifting_p1 *p = d;

	G("seq", p->seq) G("mode", p->mode) G("gear", p->gear)
	G("requested_gear", p->requested_gear) G("gear_count", p->gear_count)
	G("basis", p->basis) G("moving", p->moving) G("fault", p->fault)
	G("rider_override", p->rider_override)
	G("request_present", p->request_present)
	G("hold_active", p->hold_active) G("shift_count", p->shift_count)
	G("last_procedure", p->last_procedure)
	return false;
}

static bool g_p2(const void *d, const char *k, int64_t *out)
{
	const struct radiant_act_shifting_p2 *p = d;

	G("seq", p->seq) G("automatic_seen", p->automatic_seen) G("trim", p->trim)
	G("refused_easier", p->refused_easier)
	G("refused_harder", p->refused_harder) G("failed", p->failed)
	G("decision_reason", p->decision_reason) G("source", p->source)
	return false;
}

static bool g_rec(const void *d, const char *k, int64_t *out)
{
	const struct radiant_act_shifting_record *r = d;

	G("quantity", r->quantity) G("value", r->value) G("validity", r->validity)
	G("source", r->source) G("calibration", r->calibration)
	G("used_now", r->used_now) G("triggered_last", r->triggered_last)
	G("age", r->age) G("seq", r->seq)
	return false;
}

struct decl {
	uint8_t id;
	struct radiant_act_shifting_decl16 d16;
	struct radiant_act_shifting_decl17 d17;
	uint8_t gear, entries, value_kind, steps;
	uint16_t value, step_size;
};

static bool g_decl(const void *dv, const char *k, int64_t *out)
{
	const struct decl *d = dv;

	G("id", d->id)
	if (d->id == 16u) {
		G("type", d->d16.type) G("capabilities", d->d16.capabilities)
		G("max_gears", d->d16.max_gears)
		G("max_per_command", d->d16.max_per_command)
		G("shift_time_ms", d->d16.shift_time_ms)
	} else if (d->id == 17u) {
		G("wake_sources", d->d17.wake_sources)
		G("awake_10s", d->d17.awake_10s)
		G("keepalive_10ms", d->d17.keepalive_10ms)
		G("max_waiting", d->d17.max_waiting)
		G("standby_5ms", d->d17.standby_5ms)
	} else if (d->id == 18u) {
		G("gear", d->gear) G("entries", d->entries)
		G("value_kind", d->value_kind) G("value", d->value)
	} else if (d->id == 19u) {
		G("steps", d->steps) G("step_size", d->step_size)
	}
	return false;
}

static bool g_data(const void *dv, const char *k, int64_t *out)
{
	const struct radiant_act_shifting_data *d = dv;
	unsigned int i;
	char rest[24];

	G("more_data", d->flags & 1u)
	G("counters_present", (d->flags >> 1) & 1u)
	G("records_present", (d->flags >> 2) & 1u)
	G("mode", d->mode) G("gear", d->gear) G("requested_gear", d->requested_gear)
	G("gear_count", d->gear_count) G("state", d->state)
	G("shift_count", d->shift_count) G("last_procedure", d->last_procedure)
	G("counters.automatic_seen", d->counters.automatic_seen)
	G("counters.trim", d->counters.trim)
	G("counters.refused_easier", d->counters.refused_easier)
	G("counters.refused_harder", d->counters.refused_harder)
	G("counters.failed", d->counters.failed)
	G("counters.decision_reason", d->counters.decision_reason)
	G("counters.source", d->counters.source)
	G("records.n", d->nrecords)
	if (sscanf(k, "records.%u.%23s", &i, rest) == 2 && i < d->nrecords) {
		return g_rec(&d->records[i], rest, out);
	}
	return false;
}

static void check_fields(const struct kv *v, const void *d, getter g)
{
	for (uint8_t i = 0; i < v->nf; i++) {
		int64_t got = 0;

		if (v->f[i].s != NULL) {
			continue;
		}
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

static void fill_rec(const struct kv *v, const char *pre,
		     struct radiant_act_shifting_record *r)
{
	char k[40];

#define RF(f) (snprintf(k, sizeof(k), "%s%s", pre, #f), need(v, k))
	r->quantity = (uint8_t)RF(quantity);
	r->value = (uint16_t)RF(value);
	r->validity = (uint8_t)RF(validity);
	r->source = (uint8_t)RF(source);
	r->calibration = (uint8_t)RF(calibration);
	r->used_now = RF(used_now) != 0;
	r->triggered_last = RF(triggered_last) != 0;
	r->age = (uint16_t)RF(age);
#undef RF
}

/* ── The gear changer's pages ───────────────────────────────────────────── */

static void kind_page(const struct kv *v)
{
	uint8_t out[8];

	switch (v->page) {
	case 1: {
		struct radiant_act_shifting_p1 p;

		zassert_ok(radiant_act_shifting_p1_decode(v->hex, &p));
		check_fields(v, &p, g_p1);
		if (v->complete) {
			memset(&p, 0, sizeof(p));
			p.seq = (uint8_t)need(v, "seq");
			p.mode = (uint8_t)need(v, "mode");
			p.gear = (uint8_t)need(v, "gear");
			p.requested_gear = (uint8_t)need(v, "requested_gear");
			p.gear_count = (uint8_t)need(v, "gear_count");
			p.basis = (uint8_t)need(v, "basis");
			p.moving = need(v, "moving") != 0;
			p.fault = need(v, "fault") != 0;
			p.rider_override = need(v, "rider_override") != 0;
			p.request_present = need(v, "request_present") != 0;
			p.hold_active = need(v, "hold_active") != 0;
			p.shift_count = (uint8_t)need(v, "shift_count");
			p.last_procedure = (uint8_t)need(v, "last_procedure");
			radiant_act_shifting_p1_encode(&p, out);
			expect(v, out, 8);
		}
		break;
	}
	case 2: {
		struct radiant_act_shifting_p2 p;

		zassert_ok(radiant_act_shifting_p2_decode(v->hex, &p));
		check_fields(v, &p, g_p2);
		if (v->complete) {
			p.seq = (uint8_t)need(v, "seq");
			p.automatic_seen = need(v, "automatic_seen") != 0;
			p.trim = (int8_t)need(v, "trim");
			p.refused_easier = (uint8_t)need(v, "refused_easier");
			p.refused_harder = (uint8_t)need(v, "refused_harder");
			p.failed = (uint8_t)need(v, "failed");
			p.decision_reason = (uint8_t)need(v, "decision_reason");
			p.source = (uint8_t)need(v, "source");
			radiant_act_shifting_p2_encode(&p, out);
			expect(v, out, 8);
		}
		break;
	}
	case 3: {
		struct radiant_act_shifting_record r;

		zassert_ok(radiant_act_shifting_p3_decode(v->hex, &r));
		check_fields(v, &r, g_rec);
		if (v->complete) {
			fill_rec(v, "", &r);
			r.seq = (uint8_t)need(v, "seq");
			radiant_act_shifting_p3_encode(&r, out);
			expect(v, out, 8);
		}
		break;
	}
	default:
		zassert_unreachable("%s: page %d", v->name, v->page);
	}
}

static void declaration(const struct kv *v)
{
	struct decl d;
	uint8_t out[8];

	memset(&d, 0, sizeof(d));
	d.id = v->hex[1];
	switch (d.id) {
	case 4: {
		/* the common power-source declaration */
		const uint8_t val[2] = { (uint8_t)need(v, "source"),
					 (uint8_t)need(v, "page82") };

		zassert_equal(need(v, "id"), 4);
		radiant_act_p57_encode(4, val, sizeof(val), out);
		expect(v, out, 8);
		return;
	}
	case 16:
		zassert_ok(radiant_act_shifting_decl16_decode(v->hex, &d.d16));
		break;
	case 17:
		zassert_ok(radiant_act_shifting_decl17_decode(v->hex, &d.d17));
		break;
	case 18:
		zassert_ok(radiant_act_shifting_decl18_decode(v->hex, &d.gear,
							      &d.entries,
							      &d.value_kind,
							      &d.value));
		break;
	case 19:
		zassert_ok(radiant_act_shifting_decl19_decode(v->hex, &d.steps,
							      &d.step_size));
		break;
	default:
		zassert_unreachable("%s: declaration %u", v->name, d.id);
	}
	check_fields(v, &d, g_decl);
	if (!v->complete) {
		return;
	}
	if (d.id == 16u) {
		struct radiant_act_shifting_decl16 e = {
			(uint8_t)need(v, "type"), (uint8_t)need(v, "capabilities"),
			(uint8_t)need(v, "max_gears"),
			(uint8_t)need(v, "max_per_command"),
			(uint16_t)need(v, "shift_time_ms"),
		};

		radiant_act_shifting_decl16_encode(&e, out);
	} else if (d.id == 17u) {
		struct radiant_act_shifting_decl17 e = {
			(uint8_t)need(v, "wake_sources"), (uint8_t)need(v, "awake_10s"),
			(uint8_t)need(v, "keepalive_10ms"),
			(uint8_t)need(v, "max_waiting"),
			(uint8_t)need(v, "standby_5ms"),
		};

		radiant_act_shifting_decl17_encode(&e, out);
	} else if (d.id == 18u) {
		radiant_act_shifting_decl18_encode((uint8_t)need(v, "gear"),
						   (uint8_t)need(v, "entries"),
						   (uint8_t)need(v, "value_kind"),
						   (uint16_t)need(v, "value"), out);
	} else {
		radiant_act_shifting_decl19_encode((uint8_t)need(v, "steps"),
						   (uint16_t)need(v, "step_size"),
						   out);
	}
	expect(v, out, 8);
}

/* ── The common pages, with the gear changer's values ───────────────────── */

static void common_page(const struct kv *v)
{
	uint8_t out[8];

	switch (v->page) {
	case 33: {
		struct radiant_act_p33 p = {
			.state = (uint8_t)need(v, "state"),
			.slot = (uint8_t)need(v, "slot"),
			.procedure = (uint16_t)need(v, "procedure"),
			.reason = (uint8_t)need(v, "reason"),
			.progress = (uint8_t)need(v, "progress"),
			.remaining = (uint8_t)need(v, "remaining"),
			.seq = (uint8_t)need(v, "seq"),
			.reason_class = (uint8_t)need(v, "reason_class"),
		};
		struct radiant_act_p33 d;

		radiant_act_p33_encode(&p, out);
		expect(v, out, 8);
		zassert_ok(radiant_act_p33_decode(v->hex, &d));
		radiant_act_p33_encode(&d, out);
		expect(v, out, 8);
		break;
	}
	case 34: {
		struct radiant_act_p34 p = {
			.event = (uint16_t)need(v, "event"),
			.code = (uint8_t)need(v, "code"),
		};
		struct radiant_act_p34 d;

		need_hex(v, "data", p.data, 4);
		radiant_act_p34_encode(&p, out);
		expect(v, out, 8);
		zassert_ok(radiant_act_p34_decode(v->hex, &d));
		zassert_equal(d.event, p.event);
		zassert_equal(d.code, p.code);
		zassert_mem_equal(d.data, p.data, 4);
		break;
	}
	case 35: {
		uint8_t k_slot[16];
		struct radiant_sec_key k;
		uint32_t counter = (uint32_t)need(v, "counter");
		const struct kv_field *dt = find(v, "device_type");
		struct radiant_act_peer peer = {
			.device_type = (uint8_t)strtoul(dt->s, NULL, 16),
			.devnum = (uint16_t)need(v, "devnum"),
			.session_id = (uint32_t)need(v, "session_id"),
			.slot = (uint8_t)need(v, "slot"),
		};
		struct radiant_act_p35 p = {
			.control = (uint8_t)need(v, "control_id"),
			.action = (uint8_t)need(v, "action"),
			.press_lo = (uint8_t)need(v, "press_id") & 3u,
			.counter_lo = (uint16_t)(counter & 0xFFFu),
			.age_code = (uint8_t)need(v, "age_code"),
		};
		struct radiant_act_p35 d;

		zassert_equal(peer.device_type, RADIANT_ACT_SHIFTING_DEVICE_TYPE);
		need_hex(v, "k_slot", k_slot, 16);
		zassert_ok(radiant_act_k_sess(k_slot, peer.session_id, peer.devnum,
					      &k));
		radiant_act_p35_head(&p, out);
		zassert_ok(radiant_act_ri_seal(&k, &peer, counter, out));
		expect(v, out, 8);
		zassert_true(radiant_act_ri_verify(&k, &peer, counter, v->hex));
		zassert_ok(radiant_act_p35_decode(v->hex, &d));
		radiant_act_p35_head(&d, out);
		zassert_mem_equal(out, v->hex, 4, "%s: decode", v->name);
		break;
	}
	case 48: {
		struct radiant_act_p48 p = {
			.kind = (uint8_t)need(v, "kind"),
			.session_id = (uint32_t)need(v, "session_id"),
			.config_rev = (uint8_t)need(v, "config_rev"),
			.state_rev = (uint8_t)need(v, "state_rev"),
		};
		struct radiant_act_p48 d;

		zassert_equal(p.kind, RADIANT_ACT_KIND_GEAR_CHANGER);
		radiant_act_p48_encode(&p, out);
		expect(v, out, 8);
		zassert_ok(radiant_act_p48_decode(v->hex, &d));
		radiant_act_p48_encode(&d, out);
		expect(v, out, 8);
		break;
	}
	case 49: {
		struct radiant_act_p49 p = { .subpage = (uint8_t)need(v, "subpage") };
		struct radiant_act_p49 d;

		zassert_equal(p.subpage, 0);
		p.features.features = (uint32_t)need(v, "features");
		p.features.profile_version = (uint8_t)need(v, "profile_version");
		p.features.table_size = (uint8_t)need(v, "table_size");
		zassert_ok(radiant_act_p49_encode(&p, out));
		expect(v, out, 8);
		zassert_ok(radiant_act_p49_decode(v->hex, &d));
		zassert_equal(d.features.features, p.features.features);
		break;
	}
	case 52: {
		struct radiant_act_p52_row p = {
			.row = (uint8_t)need(v, "row"),
			.role = (uint8_t)need(v, "role"),
			.transport = (uint8_t)need(v, "transport"),
			.session_active = need(v, "session_active") != 0,
			.description_held = need(v, "description_held") != 0,
			.key_id_lo = (uint16_t)need(v, "key_id_lo"),
			.battery = (uint8_t)need(v, "battery"),
			.battery_status = (uint8_t)need(v, "battery_status"),
			.description_rev = (uint8_t)need(v, "description_rev"),
		};

		radiant_act_p52_row_encode(&p, out);
		expect(v, out, 8);
		break;
	}
	case 70: {
		struct radiant_act_p70 p = {
			.command_type = (uint8_t)need(v, "command_type"),
			.serial = (uint16_t)need(v, "serial"),
			.descriptor_1 = (uint8_t)need(v, "descriptor_1"),
			.descriptor_2 = (uint8_t)need(v, "descriptor_2"),
			.times = (uint8_t)need(v, "times"),
			.acknowledged = need(v, "acknowledged") != 0,
			.page = (uint8_t)need(v, "page"),
		};
		struct radiant_act_p70 d;

		zassert_ok(radiant_act_p70_encode(&p, out));
		expect(v, out, 8);
		zassert_ok(radiant_act_p70_decode(v->hex, &d));
		zassert_ok(radiant_act_p70_encode(&d, out));
		expect(v, out, 8);
		break;
	}
	default:
		zassert_unreachable("%s: page %d", v->name, v->page);
	}
}

static void page_vector(const struct kv *v)
{
	zassert_equal(v->hexlen, 8u, "%s", v->name);
	if (v->page == 57) {
		declaration(v);
	} else if (v->page <= 3) {
		kind_page(v);
	} else {
		common_page(v);
	}
}

/* ── Gear Changer Data ──────────────────────────────────────────────────── */

static void data_vector(const struct kv *v)
{
	struct radiant_act_shifting_data d;
	uint8_t out[RADIANT_ACT_SHIFTING_DATA_MAX];
	int n;

	zassert_ok(radiant_act_shifting_data_decode(v->hex, v->hexlen, &d));
	check_fields(v, &d, g_data);
	zassert_equal(d.unknown_flag, -1, "%s", v->name);
	if (!v->complete) {
		return;
	}
	memset(&d, 0, sizeof(d));
	d.flags = (uint16_t)(need(v, "more_data") |
			     need(v, "counters_present") << 1 |
			     need(v, "records_present") << 2);
	d.mode = (uint8_t)need(v, "mode");
	d.gear = (uint8_t)need(v, "gear");
	d.requested_gear = (uint8_t)need(v, "requested_gear");
	d.gear_count = (uint8_t)need(v, "gear_count");
	d.state = (uint8_t)need(v, "state");
	d.shift_count = (uint8_t)need(v, "shift_count");
	d.last_procedure = (uint8_t)need(v, "last_procedure");
	if (d.flags & RADIANT_ACT_SHIFTING_DATA_F_COUNTERS) {
		d.counters.automatic_seen = need(v, "counters.automatic_seen") != 0;
		d.counters.trim = (int8_t)need(v, "counters.trim");
		d.counters.refused_easier = (uint8_t)need(v, "counters.refused_easier");
		d.counters.refused_harder = (uint8_t)need(v, "counters.refused_harder");
		d.counters.failed = (uint8_t)need(v, "counters.failed");
		d.counters.decision_reason =
			(uint8_t)need(v, "counters.decision_reason");
		d.counters.source = (uint8_t)need(v, "counters.source");
	}
	if (d.flags & RADIANT_ACT_SHIFTING_DATA_F_RECORDS) {
		d.nrecords = (uint8_t)need(v, "records.n");
		for (uint8_t i = 0; i < d.nrecords; i++) {
			char pre[16];

			snprintf(pre, sizeof(pre), "records.%u.", i);
			fill_rec(v, pre, &d.records[i]);
		}
	}
	n = radiant_act_shifting_data_encode(&d, out, sizeof(out));
	zassert_true(n > 0, "%s: encode %d", v->name, n);
	expect(v, out, (size_t)n);
}

/* ── Control Point bodies and responses ─────────────────────────────────── */

static bool lookup(void *user, uint8_t pid, uint8_t *type, uint8_t *len,
		   bool *is_list)
{
	(void)user;
	*type = pid == RADIANT_ACT_SHIFTING_P_TRIM ? RADIANT_ACT_T_S8
						    : RADIANT_ACT_T_U8;
	*len = 1;
	*is_list = false;
	return pid >= 16u && pid <= 26u;
}

static void cp_vector(const struct kv *v)
{
	struct radiant_act_fields f;
	uint8_t op = (uint8_t)need(v, "opcode");
	const struct radiant_act_layout *layout =
		op >= 0x10u && op <= 0x14u ? radiant_act_shifting_layouts[op - 0x10u]
					   : NULL;
	uint8_t out[8];
	size_t n = 0;

	zassert_ok(radiant_act_body_decode(v->hex, v->hexlen, false, layout,
					   lookup, NULL, &f));
	zassert_equal(f.opcode, op, "%s", v->name);
	zassert_false(f.incomplete, "%s", v->name);
	switch (op) {
	case RADIANT_ACT_OP_INPUT:
		zassert_equal(f.p[0], need(v, "request_sequence"), "%s", v->name);
		zassert_equal(f.p[1], need(v, "control_id"), "%s", v->name);
		zassert_equal(f.p[2], need(v, "function"), "%s", v->name);
		zassert_equal(f.p[3], need(v, "action"), "%s", v->name);
		zassert_equal(f.p[4], need(v, "press_id"), "%s", v->name);
		zassert_equal(f.p[5], need(v, "press_age_10ms"), "%s", v->name);
		n = radiant_act_shifting_input_body(
			(uint8_t)f.p[0], (uint8_t)f.p[1], (uint8_t)f.p[2],
			(uint8_t)f.p[3], (uint8_t)f.p[4], (uint8_t)f.p[5], out);
		break;
	case RADIANT_ACT_SHIFTING_OP_SHIFT:
	case RADIANT_ACT_SHIFTING_OP_TRIM:
		zassert_equal(f.p[0], need(v, "request_sequence"), "%s", v->name);
		zassert_equal(f.p[1], need(v, "n"), "%s", v->name);
		n = op == RADIANT_ACT_SHIFTING_OP_SHIFT
			    ? radiant_act_shifting_shift_body(
				      (uint8_t)need(v, "request_sequence"),
				      (int8_t)need(v, "n"), 0xFF, out)
			    : radiant_act_shifting_trim_body(
				      (uint8_t)need(v, "request_sequence"),
				      (int8_t)need(v, "n"), 0xFF, out);
		break;
	case RADIANT_ACT_SHIFTING_OP_SET_GEAR:
		zassert_equal(f.p[0], need(v, "gear"), "%s", v->name);
		n = radiant_act_shifting_set_gear_body((uint8_t)need(v, "gear"),
						       0xFF, out);
		break;
	case RADIANT_ACT_SHIFTING_OP_TOGGLE:
		zassert_equal(f.p[0], need(v, "request_sequence"), "%s", v->name);
		n = radiant_act_shifting_toggle_body(
			(uint8_t)need(v, "request_sequence"), 0xFF, out);
		break;
	case RADIANT_ACT_SHIFTING_OP_RECOVER:
		out[0] = op;
		n = 1;
		break;
	case RADIANT_ACT_OP_SET_PARAMETER:
		zassert_equal(f.param, need(v, "parameter"), "%s", v->name);
		zassert_equal((int64_t)(int8_t)f.value == need(v, "value") ||
				      (int64_t)f.value == need(v, "value"),
			      true, "%s", v->name);
		out[0] = op;
		out[1] = f.param;
		out[2] = (uint8_t)need(v, "value");
		n = 3;
		break;
	default:
		zassert_unreachable("%s: opcode 0x%02X", v->name, op);
	}
	expect(v, out, n);
}

static void cp_response_vector(const struct kv *v)
{
	uint8_t out[8];
	int n = radiant_act_cp_response_encode((uint8_t)need(v, "request_opcode"),
					       (uint8_t)need(v, "result"), NULL,
					       0, out, sizeof(out));

	zassert_true(n > 0);
	expect(v, out, (size_t)n);
}

ZTEST(act_shifting_vectors, test_every_shifting_vector)
{
	int complete = 0;

	zassert_equal(SHIFTING_VECTOR_COUNT, 54, "shifting vectors changed size");
	for (size_t i = 0; i < SHIFTING_VECTOR_COUNT; i++) {
		const struct kv *v = &shifting_vectors[i];

		TC_PRINT("%s\n", v->name);
		if (v->page != 0) {
			page_vector(v);
		} else if (strcmp(v->gatt, "Gear Changer Data") == 0) {
			data_vector(v);
		} else if (strcmp(v->gatt, "Control Point") == 0) {
			cp_vector(v);
		} else if (strcmp(v->gatt, "Control Point response") == 0) {
			cp_response_vector(v);
		} else {
			zassert_unreachable("%s: %s", v->name, v->gatt);
		}
		complete += v->complete;
	}
	zassert_equal(complete, SHIFTING_VECTOR_COMPLETE);
	zassert_equal(complete, 50, "every vector of shifting.json");
}

/* The command reason travels last in each kind body (5.4). */
ZTEST(act_shifting_vectors, test_reason_in_kind_bodies)
{
	uint8_t out[4];
	struct radiant_act_fields f;

	zassert_equal(radiant_act_shifting_shift_body(1, 1, 0x40, out), 4u);
	zassert_mem_equal(out, ((uint8_t[]){ 0x10, 1, 1, 0x40 }), 4);
	zassert_ok(radiant_act_body_decode(out, 4, false,
					   radiant_act_shifting_layouts[0], NULL,
					   NULL, &f));
	zassert_equal(f.reason, 0x40);
	zassert_equal(radiant_act_shifting_set_gear_body(3, 0x40, out), 3u);
	zassert_ok(radiant_act_body_decode(out, 3, false,
					   radiant_act_shifting_layouts[1], NULL,
					   NULL, &f));
	zassert_equal(f.p[0], 3);
	zassert_equal(f.reason, 0x40);
}

/* A value short of a group it flags is refused; a flag past the known ones
 * stops nothing (12.2). */
ZTEST(act_shifting_vectors, test_data_bounds)
{
	static const uint8_t counters_short[] = { 0x02, 0x00, 0, 5, 6, 12, 0, 0,
						  1, 2 };
	static const uint8_t unknown[] = { 0x08, 0x00, 0, 5, 6, 12, 0, 0 };
	struct radiant_act_shifting_data d;
	uint8_t out[8];

	zassert_equal(radiant_act_shifting_data_decode(counters_short, 7, &d),
		      -EINVAL);
	zassert_equal(radiant_act_shifting_data_decode(counters_short,
						       sizeof(counters_short), &d),
		      -EINVAL);
	zassert_ok(radiant_act_shifting_data_decode(unknown, sizeof(unknown), &d));
	zassert_equal(d.unknown_flag, 3);
	memset(&d, 0, sizeof(d));
	d.flags = RADIANT_ACT_SHIFTING_DATA_F_COUNTERS;
	zassert_equal(radiant_act_shifting_data_encode(&d, out, sizeof(out)),
		      -EINVAL);
	d.flags = 0x0008;
	zassert_equal(radiant_act_shifting_data_encode(&d, out, 8), -EINVAL);
}

ZTEST_SUITE(act_shifting_vectors, NULL, NULL, NULL, NULL, NULL);
