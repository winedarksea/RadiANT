/* SPDX-License-Identifier: Apache-2.0 */
/* See strength_fixture.h. */
#include <string.h>

#include <zephyr/ztest.h>

#include "strength_fixture.h"

static uint16_t u16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

void strength_fixture_config(const uint8_t *b, struct radiant_act_config *cfg,
			     struct radiant_strength *s)
{
	struct radiant_strength_config sc;
	uint32_t features = (uint32_t)b[0] | (uint32_t)b[1] << 8 |
			    (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;

	memset(&sc, 0, sizeof(sc));
	sc.two_sided = (b[4] & 1u) != 0u;
	sc.vl_first = (b[4] & 2u) != 0u;
	sc.never_partial = (b[4] & 4u) != 0u;
	sc.max_rate = b[5];
	sc.stored_sets = u16(&b[6]);
	sc.stored_attempts = u16(&b[8]);
	sc.decls = b[10];
	memcpy(sc.d16, &b[11], 4);
	sc.d17[0] = u16(&b[15]);
	sc.d17[1] = u16(&b[17]);
	sc.d18[0] = u16(&b[19]);
	sc.d18[1] = u16(&b[21]);
	sc.d19 = b[23];
	memcpy(sc.d22, &b[24], 3);
	radiant_act_config_defaults(cfg, RADIANT_ACT_KIND_STRENGTH);
	radiant_act_strength_configure(cfg, s, &sc, features);
}

static uint32_t rig_random(void *user, uint8_t bits)
{
	struct rig *r = user;

	r->rnd ^= r->rnd << 13;
	r->rnd ^= r->rnd >> 17;
	r->rnd ^= r->rnd << 5;
	return bits >= 32u ? r->rnd : (r->rnd & ((1u << bits) - 1u));
}

void rig_init(struct rig *r, uint32_t features,
	      const struct radiant_strength_config *sc)
{
	struct radiant_strength_config dflt = {
		.max_rate = 120, .stored_sets = 8, .stored_attempts = 64,
	};
	struct radiant_act_config cfg;
	struct radiant_act_io app;
	struct radiant_act_io io;

	memset(r, 0, sizeof(*r));
	r->rnd = 0x1234567u;
	r->now = 1000;
	memset(&app, 0, sizeof(app));
	app.user = r;
	app.random = rig_random;
	radiant_act_config_defaults(&cfg, RADIANT_ACT_KIND_STRENGTH);
	radiant_act_strength_configure(&cfg, &r->st, sc != NULL ? sc : &dflt,
				       features);
	r->st.notify = radiant_act_strength_ble_notify;
	r->st.user = &r->e;
	r->kind.data = radiant_act_strength_ble_data;
	r->kind.racp = radiant_act_strength_ble_racp;
	r->kind.racp_next = radiant_act_strength_ble_racp_next;
	r->kind.user = &r->core;
	radiant_ble_ecomp_init(&r->e, &app, &r->kind, &io);
	zassert_ok(radiant_act_core_init(&r->core, &cfg,
					 &radiant_act_strength_ops, &r->st, &io,
					 r->now));
	radiant_ble_ecomp_attach(&r->e, &r->core);
	rig_drain(r);
}

static void connect(struct rig *r, uint8_t link, bool bonded)
{
	uint8_t addr[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, (uint8_t)(0xC0 | link) };

	radiant_ble_ecomp_connected(&r->e, link, addr, bonded);
	radiant_ble_ecomp_security(&r->e, link, 2, true, bonded);
	for (uint8_t c = 0; c < RADIANT_BLE_ECOMP_CHR_COUNT; c++) {
		radiant_ble_ecomp_subscribe(&r->e, link, c, true);
	}
}

int rig_bond(struct rig *r, uint8_t link)
{
	static const uint8_t request[] = { 0x00, 0xFF, 0xFF, 0x00 };
	int slot;

	connect(r, link, false);
	zassert_ok(radiant_act_open_window(&r->core, r->now, RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	slot = radiant_ble_ecomp_bonded(&r->e, r->now, link,
					r->e.links[link].address, true, 2);
	zassert_true(slot >= 0, "bond: %d", slot);
	rig_drain(r);
	zassert_equal(rig_command(r, link, request, sizeof(request), NULL, NULL),
		      1u, "Request Control");
	rig_drain(r);
	return slot;
}

void rig_plain(struct rig *r, uint8_t link)
{
	connect(r, link, false);
}

void rig_advance(struct rig *r, int64_t ms)
{
	int64_t end = r->now + ms;

	while (r->now < end) {
		r->now += (end - r->now) < 5 ? (end - r->now) : 5;
		radiant_act_advance(&r->core, r->now);
	}
}

uint8_t rig_write(struct rig *r, uint8_t link, uint8_t chr,
		  const uint8_t *v, size_t n)
{
	return radiant_ble_ecomp_write(&r->e, r->now, link, chr, v, n);
}

bool rig_pop(struct rig *r, struct radiant_ble_ecomp_msg *m)
{
	return radiant_ble_ecomp_pop(&r->e, m);
}

void rig_drain(struct rig *r)
{
	struct radiant_ble_ecomp_msg m;
	uint8_t a[6];

	while (rig_pop(r, &m)) {
	}
	while (radiant_ble_ecomp_pop_unpair(&r->e, a)) {
	}
}

bool rig_pop_chr(struct rig *r, uint8_t chr, struct radiant_ble_ecomp_msg *m)
{
	while (rig_pop(r, m)) {
		if (m->chr == chr) {
			return true;
		}
	}
	return false;
}

uint8_t rig_command(struct rig *r, uint8_t link, const uint8_t *body,
		    size_t n, uint8_t *resp, size_t *resp_len)
{
	struct radiant_ble_ecomp_msg m;

	rig_drain(r);
	zassert_equal(rig_write(r, link, RADIANT_BLE_ECOMP_CHR_CP, body, n), 0);
	while (rig_pop(r, &m)) {
		if (m.chr == RADIANT_BLE_ECOMP_CHR_CP && m.data[0] == 0x80u &&
		    m.data[1] == body[0]) {
			if (resp != NULL) {
				memcpy(resp, &m.data[3], m.len - 3u);
				*resp_len = m.len - 3u;
			}
			return m.data[2];
		}
	}
	zassert_unreachable("no response to 0x%02X", body[0]);
	return 0xFF;
}

int32_t rig_attempt(struct rig *r, uint16_t mcv, bool counted)
{
	struct radiant_strength_attempt_in in;

	radiant_act_strength_attempt_init(&in);
	in.mcv = mcv;
	in.counted = counted;
	return radiant_act_strength_attempt(&r->core, r->now, &in);
}
