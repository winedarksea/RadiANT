/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Every vector of tests/vectors/ecomp/common.json (the generated
 * ecomp_common_vectors.h) through the C codecs and keys, byte for byte:
 * encode gives the vector's bytes and, where a decoder exists, decode gives
 * its fields back. Section 28's vectors (K_slot, the pairing frames, the root
 * set, page 49 subpage 3, K_p1, the X_AUTH window tags and their byte 7
 * chain) are among them.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_profile_actuator.h>

#include "ecomp_common_vectors.h"

static const struct ev_field *field(const struct ev *v, const char *k)
{
	for (uint8_t i = 0; i < v->nf; i++) {
		if (strcmp(v->f[i].k, k) == 0) {
			return &v->f[i];
		}
	}
	return NULL;
}

static bool has(const struct ev *v, const char *k)
{
	return field(v, k) != NULL;
}

static int64_t fi(const struct ev *v, const char *k)
{
	const struct ev_field *f = field(v, k);

	zassert_not_null(f, "%s: no field %s", v->name, k);
	return f->i;
}

static const uint8_t *fb(const struct ev *v, const char *k, uint16_t n)
{
	const struct ev_field *f = field(v, k);

	zassert_not_null(f, "%s: no field %s", v->name, k);
	zassert_not_null(f->b, "%s: %s is not bytes", v->name, k);
	zassert_equal(f->n, n, "%s: %s is %u bytes", v->name, k, f->n);
	return f->b;
}

static const char *fs(const struct ev *v, const char *k)
{
	const struct ev_field *f = field(v, k);

	zassert_not_null(f, "%s: no field %s", v->name, k);
	return f->s != NULL ? f->s : "";
}

static void expect(const struct ev *v, const uint8_t *got, size_t n)
{
	zassert_equal(n, v->hexlen, "%s: %u bytes, want %u", v->name,
		      (unsigned)n, v->hexlen);
	zassert_mem_equal(got, v->hex, n, "%s: bytes differ", v->name);
}

static void sess(const struct ev *v, struct radiant_sec_key *k,
		 struct radiant_act_peer *peer)
{
	zassert_ok(radiant_act_k_sess(fb(v, "k_slot", 16),
				      (uint32_t)fi(v, "session_id"),
				      (uint16_t)fi(v, "devnum"), k));
	peer->device_type = (uint8_t)fi(v, "device_type");
	peer->devnum = (uint16_t)fi(v, "devnum");
	peer->session_id = (uint32_t)fi(v, "session_id");
	peer->slot = has(v, "slot") ? (uint8_t)fi(v, "slot") : 0;
}

/* ── crypto ─────────────────────────────────────────────────────────────── */

static void root_set(const struct ev *v, uint8_t out[30])
{
	struct radiant_act_root_bind bind = {
		.session_id = (uint32_t)fi(v, "session_id"),
		.counter = (uint32_t)fi(v, "counter"),
		.slot = (uint8_t)fi(v, "slot"),
	};

	zassert_ok(radiant_act_root_wrap(fb(v, "k_slot", 16),
					 (uint32_t)fi(v, "generation"),
					 (uint16_t)fi(v, "base_devnum"),
					 fb(v, "k_bcast", 16), (uint8_t)fi(v, "w"),
					 &bind, out));
}

static void crypto(const struct ev *v)
{
	uint8_t out[32];
	struct radiant_sec_key k;
	struct radiant_act_peer peer;

	if (strcmp(v->crypto, "K_open") == 0) {
		zassert_ok(radiant_act_k_open(out));
		expect(v, out, 16);
	} else if (strcmp(v->crypto, "K_sess") == 0) {
		zassert_ok(radiant_act_k_sess(fb(v, "k_slot", 16),
					      (uint32_t)fi(v, "session_id"),
					      (uint16_t)fi(v, "devnum"), &k));
		expect(v, k.b, 16);
	} else if (strcmp(v->crypto, "key id") == 0) {
		uint32_t id;

		zassert_ok(radiant_act_key_id(fb(v, "k_slot", 16), &id));
		radiant_act_put_le(out, id, 4);
		expect(v, out, 4);
	} else if (strcmp(v->crypto, "B0") == 0) {
		peer.device_type = (uint8_t)fi(v, "device_type");
		peer.devnum = (uint16_t)fi(v, "devnum");
		peer.session_id = (uint32_t)fi(v, "session_id");
		peer.slot = (uint8_t)fi(v, "slot");
		radiant_act_b0(out, (uint8_t)fi(v, "direction"), &peer,
			       (uint32_t)fi(v, "counter"), (uint16_t)fi(v, "age"));
		expect(v, out, 16);
	} else if (strcmp(v->crypto, "K_slot") == 0) {
		zassert_ok(radiant_act_k_slot_from_dh(fb(v, "shared", 32),
						      fb(v, "pub_a", 32),
						      fb(v, "pub_b", 32), out));
		expect(v, out, 16);
		/* the order of the two keys does not matter */
		zassert_ok(radiant_act_k_slot_from_dh(fb(v, "shared", 32),
						      fb(v, "pub_b", 32),
						      fb(v, "pub_a", 32), out));
		expect(v, out, 16);
	} else if (strcmp(v->crypto, "broadcast root wrap") == 0) {
		struct radiant_act_root_bind bind = {
			.session_id = (uint32_t)fi(v, "session_id"),
			.counter = (uint32_t)fi(v, "counter"),
			.slot = (uint8_t)fi(v, "slot"),
		};
		uint8_t root[16];
		uint32_t g;
		uint8_t w;

		root_set(v, out);
		expect(v, out, 30);
		zassert_ok(radiant_act_root_unwrap(fb(v, "k_slot", 16),
						   (uint16_t)fi(v, "base_devnum"),
						   out, &bind, root, &g, &w));
		zassert_mem_equal(root, fb(v, "k_bcast", 16), 16);
		zassert_equal(g, (uint32_t)fi(v, "generation"));
		zassert_equal(w, (uint8_t)fi(v, "w"));
		/* bound to its Request Control: another counter refuses it */
		bind.counter++;
		zassert_not_ok(radiant_act_root_unwrap(
			fb(v, "k_slot", 16), (uint16_t)fi(v, "base_devnum"),
			out, &bind, root, &g, &w));
	} else if (strcmp(v->crypto, "K_p1") == 0) {
		zassert_ok(radiant_act_k_p1(fb(v, "k_bcast", 16),
					    (uint16_t)fi(v, "key_epoch"),
					    (uint16_t)fi(v, "base_devnum"), &k));
		expect(v, k.b, 16);
	} else if (strcmp(v->crypto, "X_AUTH window tag, component") == 0) {
		const struct ev_field *pages = field(v, "pages");
		uint8_t w = (uint8_t)pages->i;
		uint32_t start = (uint32_t)fi(v, "window_start");
		uint8_t want[8] = { 0 };

		zassert_ok(radiant_act_k_p1(fb(v, "k_bcast", 16),
					    (uint16_t)fi(v, "key_epoch"),
					    (uint16_t)fi(v, "base_devnum"), &k));
		zassert_ok(radiant_act_xauth_tag(&k, (uint16_t)fi(v, "devnum"),
						 start,
						 (const uint8_t (*)[8])pages->b,
						 w, out));
		expect(v, out, w);
		/* byte 7 of each page is the previous window's tag byte */
		if (start != 0) {
			const struct ev_field *prev = field(v, "previous_pages");

			zassert_not_null(prev);
			zassert_ok(radiant_act_xauth_tag(
				&k, (uint16_t)fi(v, "devnum"),
				start - (uint32_t)prev->i,
				(const uint8_t (*)[8])prev->b,
				(uint8_t)prev->i, want));
		}
		for (uint8_t i = 0; i < w; i++) {
			zassert_equal(pages->b[8u * i + 7u],
				      want[(start + i) % w],
				      "%s: page %u byte 7", v->name, i);
		}
	} else {
		zassert_unreachable("%s: crypto %s", v->name, v->crypto);
	}
}

/* ── pages ──────────────────────────────────────────────────────────────── */

static void page32(const struct ev *v)
{
	struct radiant_sec_key k;
	struct radiant_act_peer peer;
	struct radiant_act_cmd_head h = {
		.slot = (uint8_t)fi(v, "slot"),
		.max_age_code = (uint8_t)fi(v, "max_age_code"),
		.session_check = (uint8_t)fi(v, "session_id"),
		.counter = (uint32_t)fi(v, "counter"),
		.age = (uint8_t)fi(v, "age"),
	};
	const struct ev_field *body = field(v, "body");
	struct radiant_act_cmd_head d;
	uint8_t out[24];

	sess(v, &k, &peer);
	zassert_ok(radiant_act_cmd_encode(&h, body->b, body->n, out));
	zassert_ok(radiant_act_burst_seal(&k, &peer, out));
	expect(v, out, 24);
	zassert_true(radiant_act_burst_verify(&k, &peer, v->hex));
	zassert_ok(radiant_act_cmd_decode(v->hex, 24, &d));
	zassert_equal(d.slot, h.slot);
	zassert_equal(d.max_age_code, h.max_age_code);
	zassert_equal(d.session_check, h.session_check);
	zassert_equal(d.counter, h.counter);
	zassert_equal(d.age, h.age);
	out[20] ^= 1;
	zassert_false(radiant_act_burst_verify(&k, &peer, out));
}

static void page33(const struct ev *v)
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
	if (has(v, "k_slot")) {
		struct radiant_sec_key k;
		struct radiant_act_peer peer;
		uint8_t out[16];
		uint32_t counter = (uint32_t)fi(v, "counter");

		sess(v, &k, &peer);
		zassert_ok(radiant_act_tagged_page(&k, &peer, counter, page,
						   out));
		expect(v, out, 16);
		zassert_true(radiant_act_tagged_page_verify(&k, &peer, counter,
							    v->hex));
		zassert_false(radiant_act_tagged_page_verify(&k, &peer,
							     counter + 1,
							     v->hex));
	} else {
		expect(v, page, 8);
	}
	zassert_ok(radiant_act_p33_decode(v->hex, &d));
	radiant_act_p33_encode(&d, page);
	zassert_mem_equal(page, v->hex, 8, "%s: decode", v->name);
}

static void page34(const struct ev *v)
{
	struct radiant_act_p34 p = {
		.event = (uint16_t)fi(v, "event"),
		.code = (uint8_t)fi(v, "code"),
	};
	struct radiant_act_p34 d;
	uint8_t page[8];

	memcpy(p.data, fb(v, "data", 4), 4);
	radiant_act_p34_encode(&p, page);
	expect(v, page, 8);
	zassert_ok(radiant_act_p34_decode(v->hex, &d));
	zassert_equal(d.event, p.event);
	zassert_equal(d.code, p.code);
	zassert_mem_equal(d.data, p.data, 4);
}

static void page35(const struct ev *v)
{
	struct radiant_sec_key k;
	struct radiant_act_peer peer;
	uint32_t counter = (uint32_t)fi(v, "counter");
	struct radiant_act_p35 p = {
		.control = (uint8_t)fi(v, "control_id"),
		.action = (uint8_t)fi(v, "action"),
		.press_lo = (uint8_t)fi(v, "press_id") & 3u,
		.counter_lo = (uint16_t)(counter & 0xFFFu),
		.age_code = (uint8_t)fi(v, "age_code"),
	};
	struct radiant_act_p35 d;
	uint8_t out[8];

	sess(v, &k, &peer);
	radiant_act_p35_head(&p, out);
	zassert_ok(radiant_act_ri_seal(&k, &peer, counter, out));
	expect(v, out, 8);
	zassert_true(radiant_act_ri_verify(&k, &peer, counter, v->hex));
	zassert_false(radiant_act_ri_verify(&k, &peer, counter + 0x1000u,
					    v->hex));
	zassert_ok(radiant_act_p35_decode(v->hex, &d));
	radiant_act_p35_head(&d, out);
	zassert_mem_equal(out, v->hex, 4, "%s: decode", v->name);
}

static void page48(const struct ev *v)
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

static void page49(const struct ev *v)
{
	struct radiant_act_p49 p;
	struct radiant_act_p49 d;
	uint8_t page[8];

	memset(&p, 0, sizeof(p));
	p.subpage = (uint8_t)fi(v, "subpage");
	switch (p.subpage) {
	case 0:
		p.features.features = (uint32_t)fi(v, "features");
		p.features.profile_version = (uint8_t)fi(v, "profile_version");
		p.features.table_size = (uint8_t)fi(v, "table_size");
		break;
	case 1:
		p.policy.pairing_policy = (uint8_t)fi(v, "pairing_policy");
		p.policy.button_window = fi(v, "button_window") != 0;
		p.policy.app_route = fi(v, "app_route") != 0;
		p.policy.ble_level4 = fi(v, "ble_level4") != 0;
		p.policy.has_ble = fi(v, "has_ble") != 0;
		p.policy.has_radiant = fi(v, "has_radiant") != 0;
		p.policy.x_auth = fi(v, "x_auth") != 0;
		p.policy.open_role = (uint8_t)fi(v, "open_role");
		p.policy.latency_radiant = (uint8_t)fi(v, "latency_radiant");
		p.policy.latency_ble = (uint8_t)fi(v, "latency_ble");
		p.policy.comm_loss = (uint8_t)fi(v, "comm_loss");
		p.policy.t_s = (uint16_t)fi(v, "t_s");
		break;
	case 2:
		p.commands.set_00 = (uint16_t)fi(v, "set_00");
		p.commands.set_10 = (uint16_t)fi(v, "set_10");
		p.commands.set_20 = (uint16_t)fi(v, "set_20");
		break;
	case 3:
		p.anchor.generation = (uint8_t)fi(v, "generation");
		p.anchor.key_epoch = (uint16_t)fi(v, "key_epoch");
		p.anchor.message_index = (uint32_t)fi(v, "message_index");
		break;
	default:
		zassert_unreachable("%s", v->name);
	}
	zassert_ok(radiant_act_p49_encode(&p, page));
	expect(v, page, 8);
	memset(&d, 0, sizeof(d));
	zassert_ok(radiant_act_p49_decode(v->hex, &d));
	zassert_equal(d.subpage, p.subpage);
	switch (p.subpage) {
	case 0:
		zassert_equal(d.features.features, p.features.features);
		zassert_equal(d.features.table_size, p.features.table_size);
		zassert_equal(d.features.profile_version,
			      p.features.profile_version);
		break;
	case 1:
		zassert_equal(radiant_act_policy_byte(&d.policy),
			      radiant_act_policy_byte(&p.policy));
		zassert_equal(d.policy.x_auth, p.policy.x_auth);
		zassert_equal(d.policy.open_role, p.policy.open_role);
		zassert_equal(d.policy.latency_radiant,
			      p.policy.latency_radiant);
		zassert_equal(d.policy.latency_ble, p.policy.latency_ble);
		zassert_equal(d.policy.comm_loss, p.policy.comm_loss);
		zassert_equal(d.policy.t_s, p.policy.t_s);
		break;
	case 2:
		zassert_equal(d.commands.set_00, p.commands.set_00);
		zassert_equal(d.commands.set_10, p.commands.set_10);
		zassert_equal(d.commands.set_20, p.commands.set_20);
		break;
	default:
		zassert_equal(d.anchor.generation, p.anchor.generation);
		zassert_equal(d.anchor.key_epoch, p.anchor.key_epoch);
		zassert_equal(d.anchor.message_index, p.anchor.message_index);
		break;
	}
}

static void page50(const struct ev *v)
{
	struct radiant_act_p50_form p = {
		.parameter = (uint8_t)fi(v, "parameter"),
		.type = (uint8_t)fi(v, "type"),
		.writable = fi(v, "writable") != 0,
		.list = fi(v, "list") != 0,
		.stationary = fi(v, "stationary") != 0,
		.persists = fi(v, "persists") != 0,
		.set_class = (uint8_t)fi(v, "set_class"),
		.unit = (uint8_t)fi(v, "unit"),
		.list_length = (uint8_t)fi(v, "list_length"),
		.value_length = (uint8_t)fi(v, "value_length"),
	};
	struct radiant_act_p50_form d;
	uint8_t page[8];

	zassert_equal(fi(v, "subpage"), 0);
	radiant_act_p50_form_encode(&p, page);
	expect(v, page, 8);
	zassert_ok(radiant_act_p50_form_decode(v->hex, &d));
	radiant_act_p50_form_encode(&d, page);
	zassert_mem_equal(page, v->hex, 8, "%s: decode", v->name);
}

static void page51(const struct ev *v)
{
	const struct ev_field *data = field(v, "data");
	uint8_t page[8];

	radiant_act_p51_encode((uint8_t)fi(v, "parameter"),
			       (uint8_t)fi(v, "index"), data->b, data->n, page);
	expect(v, page, 8);
}

static void page52(const struct ev *v)
{
	uint8_t page[8];

	if (fi(v, "row") == 0xFF) {
		struct radiant_act_p52_summary p = {
			.activity = (uint8_t)fi(v, "activity"),
			.used = (uint8_t)fi(v, "used"),
			.total = (uint8_t)fi(v, "total"),
			.authority = (uint8_t)fi(v, "authority"),
			.window = (uint8_t)fi(v, "window"),
		};

		radiant_act_p52_summary_encode(&p, page);
	} else {
		struct radiant_act_p52_row p = {
			.row = (uint8_t)fi(v, "row"),
			.role = (uint8_t)fi(v, "role"),
			.transport = (uint8_t)fi(v, "transport"),
			.session_active = fi(v, "session_active") != 0,
			.description_held = fi(v, "description_held") != 0,
			.key_id_lo = (uint16_t)fi(v, "key_id_lo"),
			.battery = (uint8_t)fi(v, "battery"),
			.battery_status = (uint8_t)fi(v, "battery_status"),
			.description_rev = (uint8_t)fi(v, "description_rev"),
		};

		radiant_act_p52_row_encode(&p, page);
	}
	expect(v, page, 8);
}

static void page53(const struct ev *v)
{
	uint8_t page[8];

	if (fi(v, "record_type") == 0) {
		struct radiant_act_fault f = {
			.severity = (uint8_t)fi(v, "severity"),
			.part = (uint8_t)fi(v, "part"),
			.failure = (uint8_t)fi(v, "failure"),
			.maker_code = (uint8_t)fi(v, "maker_code"),
		};

		radiant_act_p53_fault_encode((uint8_t)fi(v, "index"),
					     (uint8_t)fi(v, "count"), &f, page);
	} else {
		radiant_act_p53_failed_encode((uint8_t)fi(v, "slot"),
					      (uint32_t)fi(v, "failed"),
					      (uint8_t)fi(v, "rate_capped"),
					      page);
	}
	expect(v, page, 8);
}

static void page57(const struct ev *v)
{
	uint8_t value[2] = { (uint8_t)fi(v, "source"),
			     (uint8_t)fi(v, "page82") };
	uint8_t page[8];

	zassert_equal(fi(v, "id"), 4);
	radiant_act_p57_encode(4, value, sizeof(value), page);
	expect(v, page, 8);
}

static void page60_61(const struct ev *v)
{
	const char *frame = fs(v, "frame");
	struct radiant_act_pair_decoded d;
	uint8_t page[8];

	if (strcmp(frame, "beacon") == 0) {
		struct radiant_act_p60_beacon p = {
			.kind = (uint8_t)fi(v, "kind"),
			.window = (uint8_t)fi(v, "window"),
			.has_ble = fi(v, "has_ble") != 0,
			.x_auth = fi(v, "x_auth") != 0,
			.position = (uint16_t)fi(v, "position"),
			.room = (uint8_t)fi(v, "room"),
			.remaining_s = (uint8_t)fi(v, "remaining_s"),
		};

		radiant_act_p60_beacon_encode(&p, page);
		expect(v, page, 8);
		radiant_act_pair_decode(v->hex, &d);
		zassert_equal(d.frame, RADIANT_ACT_PF_BEACON);
		radiant_act_p60_beacon_encode(&d.beacon, page);
		zassert_mem_equal(page, v->hex, 8, "%s: decode", v->name);
	} else if (strcmp(frame, "result") == 0) {
		uint32_t id = (uint32_t)fi(v, "key_id");

		if (has(v, "k_slot")) {
			uint32_t want;

			zassert_ok(radiant_act_key_id(fb(v, "k_slot", 16),
						      &want));
			zassert_equal(want, id);
		}
		radiant_act_p60_result_encode((uint8_t)fi(v, "status"),
					      (uint8_t)fi(v, "slot"), id, page);
		expect(v, page, 8);
		radiant_act_pair_decode(v->hex, &d);
		zassert_equal(d.frame, RADIANT_ACT_PF_RESULT);
		zassert_equal(d.status, (uint8_t)fi(v, "status"));
		zassert_equal(d.slot, (uint8_t)fi(v, "slot"));
		zassert_equal(d.key_id, id);
	} else if (strcmp(frame, "key") == 0) {
		uint8_t set[36];
		uint8_t index = (uint8_t)fi(v, "index");

		zassert_ok(radiant_act_key_set(fb(v, "pubkey", 32), set));
		zassert_true(radiant_act_key_set_ok(set));
		zassert_ok(radiant_act_key_frame_encode((uint8_t)v->page, index,
							set, page));
		expect(v, page, 8);
		radiant_act_pair_decode(v->hex, &d);
		zassert_equal(d.frame, RADIANT_ACT_PF_KEY);
		zassert_equal(d.page, (uint8_t)v->page);
		zassert_equal(d.index, index);
	} else if (strcmp(frame, "root") == 0) {
		uint8_t set[30];
		uint8_t index = (uint8_t)fi(v, "index");

		root_set(v, set);
		zassert_ok(radiant_act_root_frame_encode(index, set, page));
		expect(v, page, 8);
		radiant_act_pair_decode(v->hex, &d);
		zassert_equal(d.frame, RADIANT_ACT_PF_ROOT);
		zassert_equal(d.index, index);
		zassert_mem_equal(d.chunk, &set[6u * index], 6);
	} else {
		zassert_unreachable("%s: frame %s", v->name, frame);
	}
}

static void page70(const struct ev *v)
{
	struct radiant_act_p70 p;
	struct radiant_act_p70 d;
	uint8_t page[8];

	memset(&p, 0, sizeof(p));
	p.command_type = (uint8_t)fi(v, "command_type");
	p.times = (uint8_t)fi(v, "times");
	p.acknowledged = fi(v, "acknowledged") != 0;
	if (p.command_type == RADIANT_ACT_REQ_DATA_PAGE) {
		p.serial = (uint16_t)fi(v, "serial");
		p.descriptor_1 = (uint8_t)fi(v, "descriptor_1");
		p.descriptor_2 = (uint8_t)fi(v, "descriptor_2");
		p.page = (uint8_t)fi(v, "page");
	} else {
		p.operand = (uint16_t)fi(v, "operand");
		p.racp_opcode = (uint8_t)fi(v, "racp_opcode");
		p.op = (uint8_t)fi(v, "operator");
		p.filter_type = (uint8_t)fi(v, "filter_type");
	}
	zassert_ok(radiant_act_p70_encode(&p, page));
	expect(v, page, 8);
	memset(&d, 0, sizeof(d));
	zassert_ok(radiant_act_p70_decode(v->hex, &d));
	zassert_ok(radiant_act_p70_encode(&d, page));
	zassert_mem_equal(page, v->hex, 8, "%s: decode", v->name);
}

/* ── GATT ───────────────────────────────────────────────────────────────── */

static bool lookup(void *user, uint8_t pid, uint8_t *type, uint8_t *vlen,
		   bool *is_list)
{
	size_t n;
	const struct radiant_act_param_def *defs = radiant_act_common_params(&n);

	(void)user;
	for (size_t i = 0; i < n; i++) {
		if (defs[i].pid == pid) {
			*type = defs[i].type;
			*vlen = defs[i].value_length;
			*is_list = (defs[i].flags & RADIANT_ACT_PD_LIST) != 0;
			return true;
		}
	}
	return false;
}

static void control_point(const struct ev *v)
{
	struct radiant_act_fields f;
	uint8_t opcode = (uint8_t)fi(v, "opcode");

	zassert_ok(radiant_act_body_decode(v->hex, v->hexlen, false, NULL,
					   lookup, NULL, &f));
	zassert_equal(f.opcode, opcode);
	zassert_false(f.incomplete, "%s", v->name);
	zassert_false(f.no_layout, "%s", v->name);
	if (opcode == RADIANT_ACT_OP_SET_PARAMETER) {
		zassert_equal(f.param, (uint8_t)fi(v, "parameter"));
		zassert_equal(f.has_index, has(v, "index"));
		if (has(v, "index")) {
			zassert_equal(f.index, (uint8_t)fi(v, "index"));
		}
		zassert_equal(f.value, (uint64_t)fi(v, "value"));
		zassert_equal(f.value_len, (uint8_t)fi(v, "value_length"));
		return;
	}
	/* every other field is a parameter, in order */
	for (uint8_t i = 1; i < v->nf; i++) {
		zassert_true(f.present & (1u << (i - 1u)), "%s: %s absent",
			     v->name, v->f[i].k);
		zassert_equal(f.p[i - 1u], v->f[i].i, "%s: %s", v->name,
			      v->f[i].k);
	}
}

static void gatt(const struct ev *v)
{
	uint8_t out[16];

	if (strcmp(v->gatt, "Control Point") == 0) {
		control_point(v);
	} else if (strcmp(v->gatt, "Control Point response") == 0) {
		int n = radiant_act_cp_response_encode(
			(uint8_t)fi(v, "request_opcode"),
			(uint8_t)fi(v, "result"), NULL, 0, out, sizeof(out));

		zassert_true(n > 0);
		expect(v, out, (size_t)n);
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

		zassert_equal(fi(v, "code"), RADIANT_ACT_ST_PROCEDURE);
		radiant_act_status_proc_encode(&s, out);
		expect(v, out, 9);
	} else {
		zassert_unreachable("%s: gatt %s", v->name, v->gatt);
	}
}

static void run(const struct ev *v)
{
	if (v->crypto != NULL) {
		crypto(v);
		return;
	}
	if (v->gatt != NULL) {
		gatt(v);
		return;
	}
	switch (v->page) {
	case 32: page32(v); break;
	case 33: page33(v); break;
	case 34: page34(v); break;
	case 35: page35(v); break;
	case 48: page48(v); break;
	case 49: page49(v); break;
	case 50: page50(v); break;
	case 51: page51(v); break;
	case 52: page52(v); break;
	case 53: page53(v); break;
	case 57: page57(v); break;
	case 60:
	case 61: page60_61(v); break;
	case 70: page70(v); break;
	default:
		zassert_unreachable("%s: page %d", v->name, v->page);
	}
}

ZTEST(act_vectors, test_every_common_vector)
{
	zassert_equal(ECOMP_COMMON_COUNT, 61, "common.json changed size");
	for (size_t i = 0; i < ECOMP_COMMON_COUNT; i++) {
		TC_PRINT("%2u %s\n", (unsigned)i, ecomp_common[i].name);
		run(&ecomp_common[i]);
	}
}

/* Section 28's vectors on their own, so a regression there names itself. */
ZTEST(act_vectors, test_section28_vectors)
{
	size_t n = 0;

	for (size_t i = 0; i < ECOMP_COMMON_COUNT; i++) {
		const struct ev *v = &ecomp_common[i];
		bool s28 = v->page == 60 || v->page == 61 ||
			   (v->page == 49 && field(v, "subpage")->i == 3) ||
			   (v->page == 49 && has(v, "x_auth") &&
			    field(v, "x_auth")->i == 1) ||
			   (v->crypto != NULL &&
			    (strcmp(v->crypto, "K_slot") == 0 ||
			     strcmp(v->crypto, "broadcast root wrap") == 0 ||
			     strcmp(v->crypto, "K_p1") == 0 ||
			     strncmp(v->crypto, "X_AUTH", 6) == 0));

		if (s28) {
			run(v);
			n++;
		}
	}
	zassert_equal(n, 22, "section 28 vectors: %u", (unsigned)n);
}

ZTEST_SUITE(act_vectors, NULL, NULL, NULL, NULL, NULL);
