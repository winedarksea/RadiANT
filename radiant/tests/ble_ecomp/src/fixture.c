/* SPDX-License-Identifier: Apache-2.0 */
/* The ble_ecomp fixture: see fixture.h. */
#include <string.h>

#include <zephyr/ztest.h>

#include "fixture.h"

struct fx fx;

static uint32_t fx_random(void *user, uint8_t bits)
{
	ARG_UNUSED(user);
	fx.rng = fx.rng * 1103515245u + 12345u;
	return bits >= 32u ? fx.rng : (fx.rng >> 3) & ((1u << bits) - 1u);
}

static int fx_nvm(void *user, uint8_t record, uint8_t index)
{
	ARG_UNUSED(user);
	ARG_UNUSED(index);
	if (record == RADIANT_ACT_NVM_SLOT) {
		fx.nvm_slot_writes++;
	}
	return 0;
}

static void fx_wake(void *user)
{
	ARG_UNUSED(user);
	fx.wakes++;
}

void fx_init(void (*tweak)(struct radiant_act_config *cfg))
{
	static const struct radiant_act_io app = {
		.random = fx_random,
		.nvm_write = fx_nvm,
	};
	struct radiant_act_io io;

	memset(&fx, 0, sizeof(fx));
	fx.now = 1000;
	fx.rng = 1;
	test_kind_config(&fx.cfg);
	if (tweak != NULL) {
		tweak(&fx.cfg);
	}
	radiant_ble_ecomp_init(&fx.e, &app, NULL, &io);
	fx.e.wake = fx_wake;
	zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg, &test_kind_ops,
					 &fx.kind, &io, fx.now));
	radiant_ble_ecomp_attach(&fx.e, &fx.core);
	(void)fx_drain();
	fx_clear();
}

void fx_advance(int64_t ms)
{
	int64_t end = fx.now + ms;

	while (fx.now < end) {
		fx.now += (end - fx.now) < 5 ? (end - fx.now) : 5;
		radiant_act_advance(&fx.core, fx.now);
	}
}

void fx_clear(void)
{
	/* what is queued now belongs to what came before: drop it */
	fx.n = 0;
	fx.nunpaired = 0;
	(void)fx_drain();
	fx.n = 0;
	fx.nunpaired = 0;
}

int fx_drain(void)
{
	struct radiant_ble_ecomp_msg m;
	uint8_t a[6];
	int got = 0;

	while (radiant_ble_ecomp_pop(&fx.e, &m)) {
		zassert_true(fx.n < FX_MSGS, "drain overflow");
		fx.out[fx.n++] = m;
		got++;
	}
	while (radiant_ble_ecomp_pop_unpair(&fx.e, a)) {
		zassert_true(fx.nunpaired < 8);
		memcpy(fx.unpaired[fx.nunpaired++], a, 6);
	}
	return got;
}

void fx_addr(uint8_t id, uint8_t out[6])
{
	static const uint8_t base[6] = { 0xC0, 0xFF, 0xEE, 0x00, 0x00, 0x00 };

	memcpy(out, base, 6);
	out[5] = id;
}

void fx_link(uint8_t link, uint8_t id, bool bonded, uint8_t level)
{
	uint8_t a[6];

	fx_addr(id, a);
	radiant_ble_ecomp_connected(&fx.e, link, a, bonded);
	radiant_ble_ecomp_security(&fx.e, link, level, level >= 2u, bonded);
	for (uint8_t c = 0; c < RADIANT_BLE_ECOMP_CHR_COUNT; c++) {
		radiant_ble_ecomp_subscribe(&fx.e, link, c, true);
	}
}

int fx_pair(uint8_t link, uint8_t id, uint8_t window)
{
	uint8_t a[6];

	fx_addr(id, a);
	if (window != RADIANT_ACT_WINDOW_CLOSED) {
		zassert_ok(radiant_act_open_window(&fx.core, fx.now, window,
						   RADIANT_ACT_LOCAL));
	}
	fx_link(link, id, false, 1);
	if (radiant_ble_ecomp_may_pair(&fx.e, fx.now, a) != 0) {
		return radiant_ble_ecomp_may_pair(&fx.e, fx.now, a);
	}
	radiant_ble_ecomp_security(&fx.e, link, 2, true, false);
	return radiant_ble_ecomp_bonded(&fx.e, fx.now, link, a, true, 2);
}

uint8_t fx_write(uint8_t link, uint8_t chr, const uint8_t *v, size_t n)
{
	return radiant_ble_ecomp_write(&fx.e, fx.now, link, chr, v, n);
}

int fx_find(uint8_t link, uint8_t chr, int from)
{
	for (int i = from; i < fx.n; i++) {
		if (fx.out[i].link == link && fx.out[i].chr == chr) {
			return i;
		}
	}
	return -1;
}

uint8_t fx_request_control(uint8_t link)
{
	static const uint8_t rc[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 80, 0 };
	int i;

	fx_clear();
	zassert_equal(fx_write(link, RADIANT_BLE_ECOMP_CHR_CP, rc, sizeof(rc)),
		      RADIANT_BLE_ECOMP_ATT_OK);
	(void)fx_drain();
	i = fx_find(link, RADIANT_BLE_ECOMP_CHR_CP, 0);
	zassert_true(i >= 0, "no Control Point response");
	return fx.out[i].data[2];
}
