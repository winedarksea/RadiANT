/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The GATT values of the binding, byte for byte: every common-characteristic
 * vector of the tests/vectors/ecomp files (the generated ecomp_gatt_vectors.h)
 * through radiant_ble_ecomp_core.c, the UUIDs, Feature's layout and the
 * advertising service data.
 *
 * - "Control Point" (a write): through the binding's write path from a
 *   bonded link holding a slot, the indication names the opcode
 *   (0x80, opcode, result); a common opcode is also decoded field by field
 *   as the vector's fields say. A kind's own opcodes (0x10-0x1F) have no C
 *   layout before Phase 4: they are checked through the binding only.
 * - "Control Point response": the core's report of a procedure with that
 *   result and those response bytes gives the vector's indication.
 * - "Equipment Component Status": the core's report gives the vector's
 *   Status notification, to the controller's link.
 * - "Record Access Control Point": a request decodes to the vector's
 *   fields and reaches the kind's stream hook; the Number of Stored Records
 *   and Response Code vectors are what the binding indicates for a real
 *   event report.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_ecomp.h>

#include "ecomp_gatt_vectors.h"
#include "fixture.h"

#define CHR(x) RADIANT_BLE_ECOMP_CHR_##x

static const struct gv_field *gf(const struct gv *v, const char *k)
{
	for (uint8_t i = 0; i < v->nf; i++) {
		if (strcmp(v->f[i].k, k) == 0) {
			return &v->f[i];
		}
	}
	return NULL;
}

static int64_t gi(const struct gv *v, const char *k)
{
	const struct gv_field *f = gf(v, k);

	zassert_not_null(f, "%s: no field %s", v->name, k);
	return f->i;
}

static void expect_msg(const struct gv *v, const struct radiant_ble_ecomp_msg *m)
{
	zassert_equal(m->len, v->hexlen, "%s/%s: %u bytes, want %u", v->file,
		      v->name, m->len, v->hexlen);
	zassert_mem_equal(m->data, v->hex, v->hexlen, "%s/%s: bytes differ",
			  v->file, v->name);
}

static bool common_lookup(void *user, uint8_t pid, uint8_t *type,
			  uint8_t *vlen, bool *is_list)
{
	size_t n;
	const struct radiant_act_param_def *d = radiant_act_common_params(&n);

	ARG_UNUSED(user);
	for (size_t i = 0; i < n; i++) {
		if (d[i].pid == pid) {
			*type = d[i].type;
			*vlen = d[i].value_length;
			*is_list = (d[i].flags & RADIANT_ACT_PD_LIST) != 0u;
			return true;
		}
	}
	return false;
}

static bool common_op(uint8_t op)
{
	return op < 0x10u || (op >= 0x20u && op <= 0x2Fu);
}

/* A slot on link 0, BLE, at index `slot`, for the report vectors. */
static void slot_on_link0(uint8_t slot)
{
	struct radiant_act_slot *s = &fx.core.slots[slot];
	uint8_t a[6];

	fx_addr(1, a);
	memset(s, 0, sizeof(*s));
	s->used = true;
	s->index = slot;
	s->transport = RADIANT_ACT_TRANSPORT_BLE;
	memcpy(s->address, a, 6);
	fx_link(0, 1, true, 2);
}

static void cp_write(const struct gv *v)
{
	uint8_t op = v->hex[0];
	int i;

	fx_init(NULL);
	zassert_true(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP) >= 0);
	(void)fx_request_control(0);
	fx_clear();
	zassert_equal(fx_write(0, CHR(CP), v->hex, v->hexlen),
		      RADIANT_BLE_ECOMP_ATT_OK, "%s/%s", v->file, v->name);
	(void)fx_drain();
	i = fx_find(0, CHR(CP), 0);
	zassert_true(i >= 0, "%s/%s: no indication", v->file, v->name);
	zassert_equal(fx.out[i].data[0], RADIANT_ACT_CP_RESPONSE);
	zassert_equal(fx.out[i].data[1], op, "%s/%s", v->file, v->name);

	if (common_op(op) && op != RADIANT_ACT_OP_ADD_CONTROLLER &&
	    !((op == RADIANT_ACT_OP_SET_PARAMETER ||
	       op == RADIANT_ACT_OP_GET_PARAMETER) && v->hexlen > 1u &&
	      v->hex[1] >= 16u)) {
		struct radiant_act_fields f;

		zassert_ok(radiant_act_body_decode(v->hex, v->hexlen, false, NULL,
						   common_lookup, NULL, &f));
		zassert_equal(f.opcode, op);
		zassert_false(f.incomplete, "%s/%s", v->file, v->name);
		if (op == RADIANT_ACT_OP_SET_PARAMETER) {
			zassert_equal(f.param, (uint8_t)gi(v, "parameter"));
			zassert_equal(f.value, (uint64_t)gi(v, "value"));
			return;
		}
		/* every other field is a parameter, in order */
		for (uint8_t k = 1; k < v->nf; k++) {
			zassert_true(f.present & (1u << (k - 1u)), "%s/%s: %s absent",
				     v->file, v->name, v->f[k].k);
			zassert_equal(f.p[k - 1u], v->f[k].i, "%s/%s: %s", v->file,
				      v->name, v->f[k].k);
		}
	}
}

static void cp_response(const struct gv *v)
{
	struct radiant_act_proc p;
	uint8_t result = (uint8_t)gi(v, "result");
	int i;

	fx_init(NULL);
	slot_on_link0(2);
	memset(&p, 0, sizeof(p));
	p.used = true;
	p.slot = 2;
	p.transport = RADIANT_ACT_TRANSPORT_BLE;
	p.opcode = (uint8_t)gi(v, "request_opcode");
	switch (result) {
	case RADIANT_ACT_CP_SUCCESS:
		p.state = RADIANT_ACT_COMPLETED;
		break;
	case RADIANT_ACT_CP_NOT_SUPPORTED:
		p.state = RADIANT_ACT_REJECTED;
		p.reason = RADIANT_ACT_R_NOT_SUPPORTED;
		p.opcode_unknown = true;
		break;
	case RADIANT_ACT_CP_INVALID_PARAMETER:
		p.state = RADIANT_ACT_REJECTED;
		p.reason = RADIANT_ACT_R_OUT_OF_RANGE;
		break;
	case RADIANT_ACT_CP_FAILED:
		p.state = RADIANT_ACT_BLOCKED;
		p.reason = RADIANT_ACT_R_BUSY;
		break;
	default:
		p.state = RADIANT_ACT_REJECTED;
		p.reason = RADIANT_ACT_R_NOT_PERMITTED;
		break;
	}
	zassert_true(v->resplen <= sizeof(p.response));
	memcpy(p.response, v->resp, v->resplen);
	p.response_len = v->resplen;
	fx.core.io.report(fx.core.io.user, &p, true);
	(void)fx_drain();
	i = fx_find(0, CHR(CP), 0);
	zassert_true(i >= 0, "%s/%s", v->file, v->name);
	expect_msg(v, &fx.out[i]);
	/* and the Status record follows it (15.3) */
	zassert_true(fx_find(0, CHR(STATUS), i + 1) > i);
}

static void status(const struct gv *v)
{
	struct radiant_act_proc p;
	int i;

	zassert_equal(gi(v, "code"), RADIANT_ACT_ST_PROCEDURE);
	fx_init(NULL);
	slot_on_link0((uint8_t)gi(v, "slot"));
	memset(&p, 0, sizeof(p));
	p.used = true;
	p.transport = RADIANT_ACT_TRANSPORT_BLE;
	p.slot = (uint8_t)gi(v, "slot");
	p.number = (uint16_t)gi(v, "procedure");
	p.opcode = (uint8_t)gi(v, "request_opcode");
	p.state = (uint8_t)gi(v, "state");
	p.reason = (uint8_t)gi(v, "reason");
	p.progress = (uint8_t)gi(v, "progress");
	p.remaining = (uint8_t)gi(v, "remaining");
	fx.core.io.report(fx.core.io.user, &p, false);
	(void)fx_drain();
	zassert_equal(fx_find(0, CHR(CP), 0), -1, "not first: no response");
	i = fx_find(0, CHR(STATUS), 0);
	zassert_true(i >= 0, "%s/%s", v->file, v->name);
	expect_msg(v, &fx.out[i]);
}

static struct radiant_ble_ecomp_racp seen_req;
static int seen_n;

static uint8_t stream_hook(void *user, struct radiant_ble_ecomp *e,
			   uint8_t link, const struct radiant_ble_ecomp_racp *req)
{
	static const uint8_t rec[3] = { 0x01, 0x02, 0x03 };

	ARG_UNUSED(user);
	seen_req = *req;
	seen_n++;
	zassert_ok(radiant_ble_ecomp_stored(e, link, 1, rec, sizeof(rec)));
	return RADIANT_ACT_RACP_SUCCESS;
}

static const struct radiant_ble_ecomp_kind stream_kind = { .racp = stream_hook };

/* n events numbered so that operator >= `first` selects exactly n */
static uint16_t log_events(int n)
{
	uint16_t first = fx.core.event_number;

	for (int k = 0; k < n; k++) {
		(void)radiant_act_log_event(&fx.core, RADIANT_ACT_EV_CALIBRATION,
					    NULL, 0);
	}
	return first;
}

static void racp_vec(const struct gv *v)
{
	uint8_t op = (uint8_t)gi(v, "opcode");
	int i;

	fx_init(NULL);
	zassert_true(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP) >= 0);
	fx.e.kind = &stream_kind;
	fx_clear();
	if (op == RADIANT_ACT_RACP_REPORT || op == RADIANT_ACT_RACP_REPORT_NUMBER) {
		struct radiant_ble_ecomp_racp r;

		zassert_ok(radiant_ble_ecomp_racp_decode(v->hex, v->hexlen, &r));
		zassert_equal(r.opcode, op);
		zassert_equal(r.op, (uint8_t)gi(v, "operator"));
		zassert_equal(r.filter_type, (uint8_t)gi(v, "filter_type"));
		zassert_equal(r.operand, (uint16_t)gi(v, "operand"));
		seen_n = 0;
		zassert_equal(fx_write(0, CHR(RACP), v->hex, v->hexlen),
			      RADIANT_BLE_ECOMP_ATT_OK);
		(void)fx_drain();
		zassert_equal(seen_n, 1, "the kind's stream hook");
		zassert_equal(seen_req.filter_type, r.filter_type);
		zassert_equal(seen_req.operand, r.operand);
		/* the stored record to the requester, then the response */
		i = fx_find(0, CHR(DATA_X1), 0);
		zassert_true(i >= 0);
		zassert_true(fx_find(0, CHR(RACP), i) > i);
		return;
	}
	if (op == RADIANT_BLE_ECOMP_RACP_NUMBER_RESPONSE) {
		int n = (int)gi(v, "count");
		uint16_t first;
		uint8_t req[5] = { RADIANT_ACT_RACP_REPORT_NUMBER,
				   RADIANT_ACT_RACP_OP_GE,
				   RADIANT_ACT_FILTER_EVENT };

		first = log_events(n);
		req[3] = (uint8_t)(first & 0xFFu);
		req[4] = (uint8_t)(first >> 8);
		zassert_equal(fx_write(0, CHR(RACP), req, sizeof(req)),
			      RADIANT_BLE_ECOMP_ATT_OK);
	} else {
		uint8_t req[3] = { (uint8_t)gi(v, "request_opcode"),
				   RADIANT_ACT_RACP_OP_ALL,
				   RADIANT_ACT_FILTER_EVENT };

		zassert_equal(gi(v, "response_code"), RADIANT_ACT_RACP_SUCCESS);
		(void)log_events(3);
		zassert_equal(fx_write(0, CHR(RACP), req, sizeof(req)),
			      RADIANT_BLE_ECOMP_ATT_OK);
	}
	(void)fx_drain();
	i = -1;
	for (int k = 0; k < fx.n; k++) {
		if (fx.out[k].link == 0 && fx.out[k].chr == CHR(RACP)) {
			i = k;
		}
	}
	zassert_true(i >= 0, "%s/%s", v->file, v->name);
	expect_msg(v, &fx.out[i]);
}

ZTEST(ecomp_gatt, test_every_common_gatt_vector)
{
	int per[4] = { 0 };

	zassert_equal(ECOMP_GATT_COUNT, 75, "the vector files changed");
	for (size_t i = 0; i < ECOMP_GATT_COUNT; i++) {
		const struct gv *v = &ecomp_gatt[i];

		switch (v->gatt) {
		case GV_CP:
			cp_write(v);
			break;
		case GV_CP_RESPONSE:
			cp_response(v);
			break;
		case GV_STATUS:
			status(v);
			break;
		case GV_RACP:
			racp_vec(v);
			break;
		default:
			zassert_unreachable("%s", v->name);
		}
		per[v->gatt]++;
	}
	TC_PRINT("Control Point %d, responses %d, Status %d, RACP %d\n",
		 per[GV_CP], per[GV_CP_RESPONSE], per[GV_STATUS], per[GV_RACP]);
}

ZTEST(ecomp_gatt, test_uuids)
{
	static const uint8_t service[16] = {
		0x1B, 0x80, 0x55, 0x5C, 0x9D, 0x24, 0x18, 0x9D,
		0x55, 0x49, 0x2F, 0xD0, 0x01, 0x00, 0xA4, 0xCC,
	};
	uint8_t u[16];

	radiant_ble_ecomp_uuid128(RADIANT_BLE_ECOMP_ALIAS_SERVICE, u);
	zassert_mem_equal(u, service, 16);
	radiant_ble_ecomp_uuid128(0x0161, u);
	zassert_equal(u[12], 0x61);
	zassert_equal(u[13], 0x01);
	zassert_equal(radiant_ble_ecomp_chr_alias(CHR(CP), 1), 0x0003);
	zassert_equal(radiant_ble_ecomp_chr_alias(CHR(STATUS), 1), 0x0004);
	zassert_equal(radiant_ble_ecomp_chr_alias(CHR(EVENT), 1), 0x0005);
	zassert_equal(radiant_ble_ecomp_chr_alias(CHR(RACP), 1), 0x2A52);
	zassert_equal(radiant_ble_ecomp_chr_alias(CHR(DATA), 1), 0x0110);
	zassert_equal(radiant_ble_ecomp_chr_alias(CHR(DATA), 2), 0x0120);
	zassert_equal(radiant_ble_ecomp_chr_alias(CHR(DATA), 8), 0x0180);
	zassert_equal(radiant_ble_ecomp_chr_alias(CHR(DATA_X1), 6), 0x0161);
	zassert_equal(radiant_ble_ecomp_chr_alias(CHR(DATA_X3), 6), 0x0163);
}

static void position_tweak(struct radiant_act_config *cfg)
{
	cfg->kind = RADIANT_ACT_KIND_DROPPER;
	cfg->position = 0x0201;
}

ZTEST(ecomp_gatt, test_feature_layout)
{
	uint8_t v[256];
	uint8_t rec[8];
	uint16_t sets[3];
	int n;
	int decls = 0;

	fx_init(position_tweak);
	n = radiant_ble_ecomp_feature(&fx.e, v, sizeof(v));
	while (radiant_act_declaration(&fx.core, (uint8_t)decls, rec)) {
		decls++;
	}
	zassert_equal(n, RADIANT_BLE_ECOMP_FEATURE_FIXED + 7 * decls);
	zassert_equal(v[0], RADIANT_ACT_KIND_DROPPER);
	zassert_equal(v[1], 1);
	zassert_equal(radiant_act_get_le(&v[2], 4), fx.cfg.features);
	zassert_equal(radiant_act_get_le(&v[6], 4), fx.core.session_id);
	zassert_equal(v[10], fx.core.config_rev);
	zassert_equal(v[11], fx.core.state_rev);
	radiant_act_command_bitmaps(&fx.core, sets);
	zassert_equal(radiant_act_get_le(&v[18], 2), sets[0]);
	zassert_equal(radiant_act_get_le(&v[20], 2), sets[1]);
	zassert_equal(radiant_act_get_le(&v[22], 2), sets[2]);
	zassert_equal(v[24], fx.cfg.table_size);
	/* the records are page 57 bytes 1-7, in order */
	zassert_true(radiant_act_declaration(&fx.core, 0, rec));
	zassert_mem_equal(&v[25], &rec[1], 7);
	/* too small a buffer is refused, never cut */
	zassert_equal(radiant_ble_ecomp_feature(&fx.e, v, 30), -ENOSPC);
}

ZTEST(ecomp_gatt, test_advertising_service_data)
{
	uint8_t ad[RADIANT_BLE_ECOMP_ADV_LEN];
	uint8_t u[16];

	fx_init(position_tweak);
	radiant_ble_ecomp_adv_data(&fx.e, ad);
	radiant_ble_ecomp_uuid128(RADIANT_BLE_ECOMP_ALIAS_SERVICE, u);
	zassert_mem_equal(ad, u, 16, "service data under the service UUID");
	zassert_equal(ad[16], RADIANT_ACT_KIND_DROPPER);
	zassert_equal(ad[17], RADIANT_BLE_ECOMP_ADV_HAS_RADIANT);
	zassert_equal(ad[18], 0x01);
	zassert_equal(ad[19], 0x02);
	zassert_ok(radiant_act_open_window(&fx.core, fx.now,
					   RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	radiant_ble_ecomp_adv_data(&fx.e, ad);
	zassert_equal(ad[17], RADIANT_BLE_ECOMP_ADV_HAS_RADIANT |
				      RADIANT_BLE_ECOMP_ADV_REMOTE_WINDOW);
	zassert_ok(radiant_act_open_window(&fx.core, fx.now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_equal(radiant_ble_ecomp_adv_flags(&fx.e),
		      RADIANT_BLE_ECOMP_ADV_HAS_RADIANT |
			      RADIANT_BLE_ECOMP_ADV_APP_WINDOW);
	/* the window closes after 60 s */
	fx_advance(RADIANT_ACT_WINDOW_MS + 10);
	zassert_equal(radiant_ble_ecomp_adv_flags(&fx.e),
		      RADIANT_BLE_ECOMP_ADV_HAS_RADIANT);
}

ZTEST(ecomp_gatt, test_status_records)
{
	uint8_t v[8];
	struct radiant_act_fault f = { 2, 1, 3, 0x44 };

	fx_init(NULL);
	zassert_equal(radiant_ble_ecomp_status_encode(&fx.e, RADIANT_ACT_ST_FAULTS,
						      v, sizeof(v)), 6);
	zassert_equal(v[0], 2);
	zassert_equal(v[1], 0);
	zassert_equal(v[2], 0xFF);
	zassert_equal(v[5], 0xFF);
	fx_clear();
	radiant_act_raise_fault(&fx.core, &f, false);
	(void)fx_drain();
	/* the fault's Status went to every subscriber */
	{
		int i = fx_find(RADIANT_BLE_ECOMP_ALL, CHR(STATUS), 0);

		zassert_true(i >= 0);
		zassert_equal(fx.out[i].len, 6);
		zassert_equal(fx.out[i].data[0], RADIANT_ACT_ST_FAULTS);
		zassert_equal(fx.out[i].data[1], 1u << 4);
		zassert_equal(fx.out[i].data[2], 2);
		zassert_equal(fx.out[i].data[5], 0x44);
	}
	zassert_equal(radiant_ble_ecomp_status_encode(&fx.e,
						      RADIANT_ACT_ST_REVISIONS,
						      v, sizeof(v)), 7);
	zassert_equal(radiant_act_get_le(&v[1], 4), fx.core.session_id);
	zassert_equal(radiant_ble_ecomp_status_encode(&fx.e, RADIANT_ACT_ST_MODE,
						      v, sizeof(v)), 4);
	zassert_equal(radiant_ble_ecomp_status_encode(&fx.e,
						      RADIANT_ACT_ST_SESSIONS,
						      v, sizeof(v)), 6);
	zassert_equal(v[3], fx.cfg.table_size);
	zassert_equal(radiant_ble_ecomp_status_encode(&fx.e,
						      RADIANT_ACT_ST_PROCEDURE,
						      v, sizeof(v)), -EINVAL);
}

/* 10.2, owner ruling 2026-12-19: the security level of every operation, as
 * the reference model gives it (tools/gen_ecomp_gatt_vectors.py). */
static void access_config(struct radiant_act_config *cfg)
{
	cfg->ble_level4 = true;
}

ZTEST(ecomp_gatt, test_access_levels)
{
	for (int i = 0; i < ECOMP_ACCESS_COUNT; i++) {
		const struct gv_access *v = &ecomp_access[i];
		uint8_t got;

		fx_init(v->level4 ? access_config : NULL);
		fx.e.l4_all = v->l4_all != 0;
		got = radiant_ble_ecomp_level_needed(&fx.e, v->chr, v->op,
						     v->opcode);
		zassert_equal(got, v->need, "row %d (chr 0x%02X op %u): need %u, "
			      "model %u", i, v->chr, v->op, got, v->need);
		if (v->op == RADIANT_BLE_ECOMP_OP_WRITE) {
			continue;
		}
		fx_link(0, 1, v->level >= 2u, v->level);
		got = radiant_ble_ecomp_access(&fx.e, 0, v->chr, v->op);
		zassert_equal(got, v->att, "row %d (chr 0x%02X op %u level %u): "
			      "ATT 0x%02X, model 0x%02X", i, v->chr, v->op,
			      v->level, got, v->att);
	}
}

ZTEST(ecomp_gatt, test_access_no_link)
{
	fx_init(NULL);
	/* Feature is open even before a link is known (a read callback that
	 * races the connected callback); display is not */
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 7, RADIANT_BLE_ECOMP_CHR_FEATURE,
					       RADIANT_BLE_ECOMP_OP_READ),
		      RADIANT_BLE_ECOMP_ATT_OK);
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 7, RADIANT_BLE_ECOMP_CHR_DATA,
					       RADIANT_BLE_ECOMP_OP_READ),
		      RADIANT_BLE_ECOMP_ATT_ENCRYPTION);
	fx.e.l4_all = true;
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 7, RADIANT_BLE_ECOMP_CHR_FEATURE,
					       RADIANT_BLE_ECOMP_OP_READ),
		      RADIANT_BLE_ECOMP_ATT_ENCRYPTION);
}

ZTEST_SUITE(ecomp_gatt, NULL, NULL, NULL, NULL, NULL);
