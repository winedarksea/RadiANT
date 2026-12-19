/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Every vector of tests/vectors/ecomp/strength.json (the generated
 * strength_vectors.h) through the C, byte for byte: the kind's pages and
 * Strength Data through radiant_act_strength_page_encode()/_decode() (the
 * code every page builder uses), the Attempt and Set Data notifications
 * through _note_encode()/_note_decode(), the declarations through the
 * kind's own declaration hook on a configured component, the Control
 * Point bodies through the core's decoder with the kind's layouts and
 * parameters, the responses, Status and RACP through the core's and the
 * BLE binding's codecs, and the common pages through their codecs.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_strength.h>
#include <radiant/radiant_ble_ecomp.h>
#include <radiant/radiant_profile_actuator.h>

#include "strength_fixture.h"
#include "strength_vectors.h"

static struct rig rig;

static const struct sv_field *field(const struct sv *v, const char *k)
{
	for (uint8_t i = 0; i < v->nf; i++) {
		if (strcmp(v->f[i].k, k) == 0) {
			return &v->f[i];
		}
	}
	return NULL;
}

static bool has(const struct sv *v, const char *k)
{
	return field(v, k) != NULL;
}

static int64_t fi(const struct sv *v, const char *k)
{
	const struct sv_field *f = field(v, k);

	zassert_not_null(f, "%s: no field %s", v->name, k);
	return f->i;
}

static void expect(const struct sv *v, const uint8_t *got, size_t n)
{
	zassert_equal(n, v->hexlen, "%s: %u bytes, want %u", v->name,
		      (unsigned)n, v->hexlen);
	zassert_mem_equal(got, v->hex, n, "%s: bytes differ", v->name);
}

/* ── The kind's pages and Strength Data ─────────────────────────────────── */

static void field_codec(const struct sv *v, uint8_t page, size_t len)
{
	uint32_t want[16];
	uint32_t got[16];
	uint8_t out[RADIANT_STRENGTH_DATA_LEN];

	for (uint8_t i = 0; i < v->nf; i++) {
		want[i] = (uint32_t)v->f[i].i;
	}
	zassert_equal(radiant_act_strength_page_encode(page, want, out), v->nf,
		      "%s", v->name);
	expect(v, out, len);
	zassert_equal(radiant_act_strength_page_decode(page, v->hex, got), v->nf,
		      "%s", v->name);
	for (uint8_t i = 0; i < v->nf; i++) {
		zassert_equal(got[i], want[i], "%s: %s decodes %u", v->name,
			      v->f[i].k, got[i]);
	}
}

static void page8(const struct sv *v)
{
	struct radiant_act_record r = {
		.quantity = (uint8_t)fi(v, "quantity"),
		.value = (uint16_t)fi(v, "value"),
		.validity = (uint8_t)fi(v, "validity"),
		.source = (uint8_t)fi(v, "source"),
		.calibration = (uint8_t)fi(v, "calibration"),
		.used = fi(v, "used_now") != 0,
		.triggered = fi(v, "triggered_last") != 0,
		.age_ms = (uint16_t)fi(v, "age"),
		.seq = (uint8_t)fi(v, "seq"),
	};
	struct radiant_act_record d;
	uint8_t out[8];

	radiant_act_record_encode(8, &r, out);
	expect(v, out, 8);
	zassert_ok(radiant_act_record_decode(v->hex, &d));
	radiant_act_record_encode(8, &d, out);
	zassert_mem_equal(out, v->hex, 8, "%s: decode", v->name);
}

/* ── Declarations: the kind's hook on a component configured to match ───── */

static void set_param(uint8_t pid, uint16_t value, uint8_t width)
{
	uint8_t body[4] = { RADIANT_ACT_OP_SET_PARAMETER, pid, (uint8_t)value,
			    (uint8_t)(value >> 8) };

	zassert_equal(rig_command(&rig, 0, body, 2u + width, NULL, NULL), 1u,
		      "Set Parameter %u", pid);
}

static void declaration(const struct sv *v)
{
	struct radiant_strength_config sc = {
		.max_rate = 120, .stored_sets = 8, .stored_attempts = 64,
	};
	uint8_t id = (uint8_t)fi(v, "id");
	uint32_t features = STRENGTH_BASE;
	uint8_t out[8];
	bool found = false;

	if (id == 4u) {
		uint8_t value[2] = { (uint8_t)fi(v, "source"),
				     (uint8_t)fi(v, "page82") };

		radiant_act_p57_encode(4, value, sizeof(value), out);
		expect(v, out, 8);
		return;
	}
	sc.decls = (uint8_t)(1u << (id - 16u));
	switch (id) {
	case 16:
		sc.d16[0] = (uint8_t)fi(v, "method");
		sc.d16[1] = (uint8_t)fi(v, "mount");
		sc.d16[2] = (uint8_t)fi(v, "axis");
		sc.d16[3] = (uint8_t)fi(v, "power_basis");
		break;
	case 17:
		sc.d17[0] = (uint16_t)fi(v, "sample_rate_hz");
		sc.d17[1] = (uint16_t)fi(v, "velocity_accuracy");
		break;
	case 18:
		sc.d18[0] = (uint16_t)fi(v, "max_load");
		sc.d18[1] = (uint16_t)fi(v, "max_force");
		break;
	case 19:
		sc.d19 = (uint8_t)fi(v, "display_unit");
		break;
	case 20:
		sc.vl_first = fi(v, "reference") != 0;
		features |= RADIANT_STRENGTH_FB_VELOCITY;
		break;
	case 21:
		sc.never_partial = fi(v, "partial_rom_pct") == 0xFD;
		break;
	case 22:
		sc.d22[0] = (uint8_t)fi(v, "basis");
		sc.d22[1] = (uint8_t)fi(v, "where");
		sc.d22[2] = (uint8_t)fi(v, "source");
		break;
	case 23:
		sc.max_rate = (uint8_t)fi(v, "max_rate");
		sc.stored_sets = (uint16_t)fi(v, "stored_sets");
		sc.stored_attempts = (uint16_t)fi(v, "stored_attempts");
		break;
	default:
		zassert_unreachable("%s", v->name);
	}
	rig_init(&rig, features, &sc);
	if (id == 21u) {
		(void)rig_bond(&rig, 0);
		set_param(RADIANT_STRENGTH_P_START_THRESH,
			  (uint16_t)fi(v, "start_threshold"), 2);
		set_param(RADIANT_STRENGTH_P_PAUSE, (uint16_t)fi(v, "pause_ms"),
			  2);
		if (!sc.never_partial) {
			set_param(RADIANT_STRENGTH_P_PARTIAL_ROM,
				  (uint8_t)fi(v, "partial_rom_pct"), 1);
		}
	}
	for (uint8_t i = 0; radiant_act_strength_ops.declaration(&rig.core, i, out);
	     i++) {
		if (out[1] == id) {
			found = true;
			break;
		}
	}
	zassert_true(found, "%s: not declared", v->name);
	expect(v, out, 8);
}

/* ── Common pages ───────────────────────────────────────────────────────── */

static void page33(const struct sv *v)
{
	struct radiant_act_p33 p = {
		.state = (uint8_t)fi(v, "state"),
		.slot = (uint8_t)fi(v, "slot"),
		.procedure = (uint16_t)fi(v, "procedure"),
		.reason = (uint8_t)fi(v, "reason"),
		.progress = (uint8_t)fi(v, "progress"),
		.remaining = (uint8_t)fi(v, "remaining"),
		.seq = (uint8_t)fi(v, "seq"),
		.reason_class = (uint8_t)fi(v, "reason_class"),
	};
	struct radiant_act_p33 d;
	uint8_t page[8];

	radiant_act_p33_encode(&p, page);
	expect(v, page, 8);
	zassert_ok(radiant_act_p33_decode(v->hex, &d));
	radiant_act_p33_encode(&d, page);
	zassert_mem_equal(page, v->hex, 8, "%s: decode", v->name);
}

static void page34(const struct sv *v)
{
	const struct sv_field *data = field(v, "data");
	struct radiant_act_p34 p = {
		.event = (uint16_t)fi(v, "event"),
		.code = (uint8_t)fi(v, "code"),
	};
	struct radiant_act_p34 d;
	uint8_t page[8];

	zassert_not_null(data->b);
	zassert_equal(data->n, 4);
	memcpy(p.data, data->b, 4);
	radiant_act_p34_encode(&p, page);
	expect(v, page, 8);
	zassert_ok(radiant_act_p34_decode(v->hex, &d));
	zassert_equal(d.event, p.event);
	zassert_equal(d.code, p.code);
	zassert_mem_equal(d.data, p.data, 4);
}

static void page48(const struct sv *v)
{
	struct radiant_act_p48 p = {
		.kind = (uint8_t)fi(v, "kind"),
		.session_id = (uint32_t)fi(v, "session_id"),
		.config_rev = (uint8_t)fi(v, "config_rev"),
		.state_rev = (uint8_t)fi(v, "state_rev"),
	};
	struct radiant_act_p48 d;
	uint8_t page[8];

	radiant_act_p48_encode(&p, page);
	expect(v, page, 8);
	zassert_ok(radiant_act_p48_decode(v->hex, &d));
	radiant_act_p48_encode(&d, page);
	zassert_mem_equal(page, v->hex, 8, "%s: decode", v->name);
}

static void page49(const struct sv *v)
{
	struct radiant_act_p49 p;
	struct radiant_act_p49 d;
	uint8_t page[8];

	memset(&p, 0, sizeof(p));
	zassert_equal(fi(v, "subpage"), 0);
	p.features.features = (uint32_t)fi(v, "features");
	p.features.profile_version = (uint8_t)fi(v, "profile_version");
	p.features.table_size = (uint8_t)fi(v, "table_size");
	zassert_ok(radiant_act_p49_encode(&p, page));
	expect(v, page, 8);
	memset(&d, 0, sizeof(d));
	zassert_ok(radiant_act_p49_decode(v->hex, &d));
	zassert_equal(d.features.features, p.features.features);
	zassert_equal(d.features.profile_version, p.features.profile_version);
	zassert_equal(d.features.table_size, p.features.table_size);
}

static void page52(const struct sv *v)
{
	struct radiant_act_p52_summary p = {
		.activity = (uint8_t)fi(v, "activity"),
		.used = (uint8_t)fi(v, "used"),
		.total = (uint8_t)fi(v, "total"),
		.authority = (uint8_t)fi(v, "authority"),
		.window = (uint8_t)fi(v, "window"),
	};
	uint8_t page[8];

	zassert_equal(fi(v, "row"), 0xFF);
	radiant_act_p52_summary_encode(&p, page);
	expect(v, page, 8);
}

static void page70(const struct sv *v)
{
	struct radiant_act_p70 p;
	struct radiant_act_p70 d;
	uint8_t page[8];

	memset(&p, 0, sizeof(p));
	p.command_type = (uint8_t)fi(v, "command_type");
	p.times = (uint8_t)fi(v, "times");
	p.acknowledged = fi(v, "acknowledged") != 0;
	p.operand = (uint16_t)fi(v, "operand");
	p.racp_opcode = (uint8_t)fi(v, "racp_opcode");
	p.op = (uint8_t)fi(v, "operator");
	p.filter_type = (uint8_t)fi(v, "filter_type");
	zassert_ok(radiant_act_p70_encode(&p, page));
	expect(v, page, 8);
	memset(&d, 0, sizeof(d));
	zassert_ok(radiant_act_p70_decode(v->hex, &d));
	zassert_equal(d.filter_type, p.filter_type);
	zassert_equal(d.op, p.op);
	zassert_equal(d.operand, p.operand);
	zassert_equal(d.racp_opcode, p.racp_opcode);
}

/* ── GATT ───────────────────────────────────────────────────────────────── */

static bool lookup(void *user, uint8_t pid, uint8_t *type, uint8_t *vlen,
		   bool *is_list)
{
	size_t n;
	const struct radiant_act_param_def *defs = radiant_act_common_params(&n);
	const struct radiant_act_kind_ops *k = &radiant_act_strength_ops;

	(void)user;
	for (size_t i = 0; i < n; i++) {
		if (defs[i].pid == pid) {
			*type = defs[i].type;
			*vlen = defs[i].value_length;
			*is_list = (defs[i].flags & RADIANT_ACT_PD_LIST) != 0;
			return true;
		}
	}
	for (uint8_t i = 0; i < k->nparams; i++) {
		if (k->params[i].pid == pid) {
			*type = k->params[i].type;
			*vlen = k->params[i].value_length;
			*is_list = false;
			return true;
		}
	}
	return false;
}

static void control_point(const struct sv *v)
{
	struct radiant_act_fields f;
	uint8_t opcode = (uint8_t)fi(v, "opcode");
	const struct radiant_act_layout *lay =
		opcode >= 0x10u && opcode <= 0x1Fu
			? radiant_act_strength_ops.kind_layouts[opcode - 0x10u]
			: NULL;

	zassert_ok(radiant_act_body_decode(v->hex, v->hexlen, false, lay, lookup,
					   NULL, &f));
	zassert_equal(f.opcode, opcode);
	zassert_false(f.incomplete, "%s", v->name);
	zassert_false(f.no_layout, "%s", v->name);
	if (opcode == RADIANT_ACT_OP_SET_PARAMETER) {
		zassert_equal(f.param, (uint8_t)fi(v, "parameter"));
		zassert_equal(f.value, (uint64_t)fi(v, "value"), "%s", v->name);
		return;
	}
	if (opcode == RADIANT_ACT_OP_GET_PARAMETER) {
		zassert_equal(f.param, (uint8_t)fi(v, "parameter"), "%s",
			      v->name);
		zassert_false(f.has_index, "%s", v->name);
		return;
	}
	for (uint8_t i = 1; i < v->nf; i++) {
		zassert_true(f.present & (1u << (i - 1u)), "%s: %s absent",
			     v->name, v->f[i].k);
		zassert_equal(f.p[i - 1u], v->f[i].i, "%s: %s", v->name,
			      v->f[i].k);
	}
}

static void cp_response(const struct sv *v)
{
	uint8_t resp[2];
	uint8_t out[8];
	size_t n = 0;
	int len;

	if (has(v, "set_id") || has(v, "first_attempt_id")) {
		uint16_t id = (uint16_t)(has(v, "set_id") ? fi(v, "set_id")
							  : fi(v, "first_attempt_id"));

		resp[0] = (uint8_t)id;
		resp[1] = (uint8_t)(id >> 8);
		n = 2;
	}
	len = radiant_act_cp_response_encode((uint8_t)fi(v, "request_opcode"),
					     (uint8_t)fi(v, "result"), resp, n,
					     out, sizeof(out));
	zassert_true(len > 0);
	expect(v, out, (size_t)len);
}

static const char *const attempt_groups[8] = {
	"head", "motion", "timing", "power", "eccentric", "load", "extra",
	"session",
};
static const char *const set_groups[8] = {
	"close", "time", "result", "exercise", "velocity", "", "", "session",
};

static void note(const struct sv *v, bool attempt)
{
	const char *const *names = attempt ? attempt_groups : set_groups;
	struct radiant_strength_note nt;
	struct radiant_strength_note d;
	uint8_t items[8] = { 0 };
	uint8_t out[RADIANT_STRENGTH_NOTE_CAP];
	int n;

	memset(&nt, 0, sizeof(nt));
	nt.flags = (uint16_t)(fi(v, "more_data") | fi(v, "stored") << 1 |
			      fi(v, "index") << 2 | fi(v, "groups"));
	nt.record_id = (uint16_t)fi(v, "record_id");
	if (attempt) {
		nt.set_id = (uint16_t)fi(v, "set_id");
	}
	for (uint8_t i = 0; i < v->nf; i++) {
		const char *dot = strchr(v->f[i].k, '.');
		bool known = false;

		if (dot == NULL) {
			continue;
		}
		for (uint8_t g = 0; g < 8u; g++) {
			size_t len = strlen(names[g]);

			if (len != 0u && len == (size_t)(dot - v->f[i].k) &&
			    strncmp(names[g], v->f[i].k, len) == 0) {
				nt.g[g][items[g]++] = (uint32_t)v->f[i].i;
				known = true;
			}
		}
		zassert_true(known, "%s: field %s", v->name, v->f[i].k);
	}
	n = radiant_act_strength_note_encode(attempt, &nt, out, sizeof(out));
	zassert_true(n > 0, "%s: %d", v->name, n);
	expect(v, out, (size_t)n);
	zassert_equal(radiant_act_strength_note_decode(attempt, v->hex, v->hexlen,
						       &d), v->hexlen, "%s",
		      v->name);
	zassert_equal(d.flags, nt.flags);
	zassert_equal(d.record_id, nt.record_id);
	zassert_equal(d.set_id, nt.set_id);
	zassert_mem_equal(d.g, nt.g, sizeof(nt.g), "%s: groups", v->name);
	if (v->mtu != 0u) {
		zassert_true((size_t)n <= v->mtu - 3u, "%s: over the MTU",
			     v->name);
	}
}

static void racp(const struct sv *v)
{
	struct radiant_ble_ecomp_msg m;
	uint8_t opcode = (uint8_t)fi(v, "opcode");

	if (opcode == RADIANT_ACT_RACP_REPORT) {
		struct radiant_ble_ecomp_racp r;

		zassert_ok(radiant_ble_ecomp_racp_decode(v->hex, v->hexlen, &r));
		zassert_equal(r.opcode, opcode);
		zassert_equal(r.op, (uint8_t)fi(v, "operator"));
		zassert_true(r.has_filter);
		zassert_equal(r.filter_type, (uint8_t)fi(v, "filter_type"));
		zassert_true(r.has_operand);
		zassert_equal(r.operand, (uint16_t)fi(v, "operand"));
		return;
	}
	rig_init(&rig, STRENGTH_BASE, NULL);
	(void)rig_bond(&rig, 0);
	if (opcode == RADIANT_BLE_ECOMP_RACP_NUMBER_RESPONSE) {
		radiant_ble_ecomp_racp_number(&rig.e, 0, (uint16_t)fi(v, "count"));
	} else {
		/* a stored set, reported to a bonded link: the response */
		static const uint8_t req[] = { 1, 1, RADIANT_STRENGTH_FILTER_SET };

		(void)rig_attempt(&rig, 500, true);
		(void)radiant_act_strength_end_set(&rig.core, rig.now,
						   RADIANT_STRENGTH_END_LOCAL);
		rig_drain(&rig);
		zassert_equal(rig_write(&rig, 0, RADIANT_BLE_ECOMP_CHR_RACP, req,
					sizeof(req)), 0);
		zassert_equal(fi(v, "request_opcode"), 1);
		zassert_equal(fi(v, "response_code"), 1);
	}
	zassert_true(rig_pop_chr(&rig, RADIANT_BLE_ECOMP_CHR_RACP, &m));
	expect(v, m.data, m.len);
}

static void gatt(const struct sv *v)
{
	if (strcmp(v->gatt, "Control Point") == 0) {
		control_point(v);
	} else if (strcmp(v->gatt, "Control Point response") == 0) {
		cp_response(v);
	} else if (strcmp(v->gatt, "Strength Data") == 0) {
		field_codec(v, 0, RADIANT_STRENGTH_DATA_LEN);
	} else if (strcmp(v->gatt, "Strength Attempt Data") == 0) {
		note(v, true);
	} else if (strcmp(v->gatt, "Strength Set Data") == 0) {
		note(v, false);
	} else if (strcmp(v->gatt, "Record Access Control Point") == 0) {
		racp(v);
	} else if (strcmp(v->gatt, "Equipment Component Status") == 0) {
		struct radiant_act_status_proc s = {
			.slot = (uint8_t)fi(v, "slot"),
			.procedure = (uint16_t)fi(v, "procedure"),
			.request_opcode = (uint8_t)fi(v, "request_opcode"),
			.state = (uint8_t)fi(v, "state"),
			.reason = (uint8_t)fi(v, "reason"),
			.progress = (uint8_t)fi(v, "progress"),
			.remaining = (uint8_t)fi(v, "remaining"),
		};
		uint8_t out[9];

		zassert_equal(fi(v, "code"), RADIANT_ACT_ST_PROCEDURE);
		radiant_act_status_proc_encode(&s, out);
		expect(v, out, 9);
	} else {
		zassert_unreachable("%s: gatt %s", v->name, v->gatt);
	}
}

static void run(const struct sv *v)
{
	if (v->gatt != NULL) {
		gatt(v);
		return;
	}
	switch (v->page) {
	case 8: page8(v); break;
	case 33: page33(v); break;
	case 34: page34(v); break;
	case 48: page48(v); break;
	case 49: page49(v); break;
	case 52: page52(v); break;
	case 57: declaration(v); break;
	case 70: page70(v); break;
	default:
		field_codec(v, (uint8_t)v->page, 8);
		break;
	}
}

ZTEST(strength_vectors, test_every_strength_vector)
{
	zassert_equal(STRENGTH_VECTOR_COUNT, 86, "strength.json changed size");
	for (size_t i = 0; i < STRENGTH_VECTOR_COUNT; i++) {
		TC_PRINT("%2u %s\n", (unsigned)i, strength_vectors[i].name);
		run(&strength_vectors[i]);
	}
}

/* The records of 6.2's examples packed whole: attempt 42 at MTU 23 is the
 * four notifications of the vectors, at 247 the one; set 7 likewise. */
static uint8_t packed[8][RADIANT_STRENGTH_NOTE_CAP];
static size_t packed_len[8];
static int npacked;

static void collect(void *ctx, uint8_t which, const uint8_t *v, size_t len)
{
	(void)ctx;
	(void)which;
	zassert_true(npacked < 8);
	memcpy(packed[npacked], v, len);
	packed_len[npacked++] = len;
}

static const struct sv *by_name(const char *prefix)
{
	for (size_t i = 0; i < STRENGTH_VECTOR_COUNT; i++) {
		if (strncmp(strength_vectors[i].name, prefix, strlen(prefix)) == 0) {
			return &strength_vectors[i];
		}
	}
	zassert_unreachable("no vector %s", prefix);
	return NULL;
}

ZTEST(strength_vectors, test_records_pack_as_the_vectors)
{
	struct radiant_strength_attempt a = {
		.id = 42, .set_id = 7, .flags = 0,
	};
	static const char *const att23[] = {
		"attempt 42 at MTU 23, notification 0",
		"attempt 42 at MTU 23, notification 1",
		"attempt 42 at MTU 23, notification 2",
		"attempt 42 at MTU 23, notification 3",
	};
	const struct sv *whole = by_name("attempt 42 whole");
	struct radiant_strength_note nt;

	/* every detail group: bits 16-21, 24, 29, 30 */
	rig_init(&rig, STRENGTH_BASE | RADIANT_STRENGTH_FB_VELOCITY |
		 RADIANT_STRENGTH_FB_ROM | RADIANT_STRENGTH_FB_FORCE |
		 RADIANT_STRENGTH_FB_POWER | RADIANT_STRENGTH_FB_TWO_SIDES |
		 RADIANT_STRENGTH_FB_EXTRA_VEL | RADIANT_STRENGTH_FB_LOAD |
		 RADIANT_STRENGTH_FB_TIMING | RADIANT_STRENGTH_FB_ECC_POWER, NULL);
	a.session_id = rig.core.session_id;
	/* the values from the vectors themselves */
	zassert_true(radiant_act_strength_note_decode(true, whole->hex,
						      whole->hexlen, &nt) > 0);
	a.mcv = (uint16_t)nt.g[0][1];
	for (uint8_t d = 0; d < RADIANT_STRENGTH_D_COUNT; d++) {
		static const uint8_t bit[] = { 7, 8, 9, 11, 12, 10 };

		for (uint8_t f = 0; f < 3; f++) {
			a.d[d][f] = (uint16_t)nt.g[bit[d] - 6u][f];
		}
	}
	npacked = 0;
	zassert_equal(radiant_act_strength_attempt_record(&rig.core, &a, false,
							  23, collect, NULL), 4);
	for (int i = 0; i < 4; i++) {
		const struct sv *v = by_name(att23[i]);

		zassert_equal(packed_len[i], v->hexlen, "%s", v->name);
		zassert_mem_equal(packed[i], v->hex, v->hexlen, "%s", v->name);
	}
	npacked = 0;
	zassert_equal(radiant_act_strength_attempt_record(&rig.core, &a, false,
							  247, collect, NULL), 1);
	zassert_equal(packed_len[0], whole->hexlen);
	zassert_mem_equal(packed[0], whole->hex, whole->hexlen);
}

ZTEST_SUITE(strength_vectors, NULL, NULL, NULL, NULL, NULL);
