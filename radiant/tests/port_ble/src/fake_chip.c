/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <zephyr/ztest.h>

#include "ble_rand.h"
#include "fake_chip.h"
#include "peer.h"

struct fake_chip fake_chip;
static uint32_t pool[BLE_SMP_POOL / 4u + 1u];
#define GUARD 0xC0FFEE00u

uint32_t ble_chip_quiet_us(void)
{
	if (fake_chip.busy || (fake_chip.busy_often && peer_random() % 3u != 0u)) {
		return 0u;
	}
	return 6000u;
}

void *ble_chip_pool(bool take)
{
	zassert_not_equal(take, fake_chip.lent, "lent twice, or given back twice");
	if (take && fake_chip.no_pool) {
		return NULL;
	}
	zassert_true(take || pool[BLE_SMP_POOL / 4u] == GUARD, "written past the end");
	for (uint32_t i = 0u; i < BLE_SMP_POOL / 4u; i++) {
		zassert_true(take || pool[i] == 0u, "word %u comes back with something in it", i);
		if (take) {
			pool[i] = 0xDEADBEEFu;
		}
	}
	if (take) {
		pool[BLE_SMP_POOL / 4u] = GUARD;
		fake_chip.loans++;
	}
	fake_chip.lent = take;
	/* What it did not use must be clean for the check above. */
	if (take) {
		memset(pool, 0, BLE_SMP_POOL);
	}
	return pool;
}

const struct ble_bond *ble_chip_bond(uint8_t i)
{
	return i < BLE_BONDS && fake_chip.have[i] ? &fake_chip.bond[i] : NULL;
}

bool ble_chip_bond_room(void)
{
	return !fake_chip.no_room;
}

bool ble_chip_bond_save(uint8_t i, const struct ble_bond *b, uint32_t *room)
{
	zassert_true(i < BLE_BONDS);
	zassert_equal_ptr(room, pool);
	zassert_true((const uint8_t *)b >= (const uint8_t *)room + BLE_SMP_ROOM);
	memset(room, 0xA5, BLE_SMP_ROOM); /* the CH572 puts code there */
	if (fake_chip.save_fails) {
		return false;
	}
	fake_chip.saves++;
	fake_chip.bond[i] = *b;
	fake_chip.have[i] = true;
	return true;
}

bool ble_chip_noise(uint8_t *out, uint8_t n)
{
	for (uint8_t i = 0u; i < n; i++) {
		uint32_t v = ++fake_chip.noise_at * 2654435761u;

		v ^= v >> 15;
		v *= 0x85EBCA77u;
		out[i] = (uint8_t)(v >> 13);
		if (fake_chip.noise == NOISE_STUCK) {
			out[i] = 7u;
		} else if (fake_chip.noise == NOISE_BIASED && (v & 0xF00u) > 0x100u) {
			out[i] = 9u; /* seven times of eight */
		}
	}
	return fake_chip.noise != NOISE_STOPPED;
}

void fake_chip_reset(void)
{
	memset(&fake_chip, 0, sizeof(fake_chip));
	ble_smp_closed();
	zassert_true(ble_rand_begin());
}

unsigned int fake_chip_bonds(void)
{
	unsigned int n = 0u;

	for (unsigned int i = 0u; i < BLE_BONDS; i++) {
		n += fake_chip.have[i];
	}
	return n;
}
