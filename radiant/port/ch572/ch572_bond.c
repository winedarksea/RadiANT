/* SPDX-License-Identifier: Apache-2.0 */
/* ch572_bond.c - see ch572_bond.h. */

#include <stddef.h>
#include <string.h>

#include "CH57x_common.h"

#include "ble_smp.h"
#include "ch572_bond.h"
#include "ch572_flash.h"

#define SECTOR (CH572_FLASH_SIZE - CH572_FLASH_SECTOR)
#define RECORDS 128u
#define KEEP_FREE 32u
#define BLANK 0xF3F9BDA9u /* ch572_flash.c */
#define KEY 0x424F4E44u
#define NONE 0x4E4F4E45u

struct record {
	uint32_t what;
	uint32_t key[4];
	uint32_t sum; /* of the five before */
	uint32_t spare[2];
};

uint16_t ch572_bond_us;

static const struct record *at(uint32_t i)
{
	return (const struct record *)(SECTOR + i * sizeof(struct record));
}

static uint32_t sum(const struct record *r)
{
	return ~(r->what + r->key[0] + r->key[1] + r->key[2] + r->key[3]);
}

/* The place after the last record that is not blank. */
static uint32_t next(void)
{
	uint32_t n = RECORDS;

	while (n != 0u) {
		const volatile uint32_t *w = (const volatile uint32_t *)at(n - 1u);

		for (uint8_t i = 0u; i < 8u; i++) {
			if (w[i] != BLANK) {
				return n;
			}
		}
		n--;
	}
	return 0u;
}

const uint8_t *ble_chip_bond(void)
{
	uint32_t n = next();

	/* Behind one that a power cut spoiled is the one before. */
	while (n-- != 0u) {
		const struct record *r = at(n);

		if (r->sum == sum(r) && (r->what == KEY || r->what == NONE)) {
			return r->what == KEY ? (const uint8_t *)r->key : NULL;
		}
	}
	return NULL;
}

static bool put(uint32_t what, const uint8_t *key, uint32_t *room)
{
	struct record r = {.what = what, .spare = {BLANK, BLANK}};
	uint32_t n = next();
	uint32_t t = SysTick->CNT;
	bool ok;

	if (n >= RECORDS) {
		return false;
	}
	if (key != NULL) {
		memcpy(r.key, key, 16u);
	}
	r.sum = sum(&r);
	ch572_flash_lend(room);
	ok = ch572_flash_write((uint32_t)at(n), (const uint32_t *)&r, 24u);
	ch572_bond_us = (uint16_t)((SysTick->CNT - t) / 100u);
	return ok && at(n)->sum == r.sum;
}

bool ble_chip_bond_save(const uint8_t ltk[16], uint32_t *room)
{
	return put(KEY, ltk, room);
}

void ch572_bond_forget(void)
{
	uint32_t room[BLE_SMP_ROOM / 4u];

	if (ble_chip_bond() != NULL) {
		(void)put(NONE, NULL, room);
	}
}

void ch572_bond_begin(void)
{
	uint32_t room[BLE_SMP_ROOM / 4u];
	const uint8_t *k;
	uint8_t key[16];

	if (next() <= RECORDS - KEEP_FREE) {
		return;
	}
	k = ble_chip_bond();
	if (k != NULL) {
		memcpy(key, k, 16u);
	}
	ch572_flash_lend(room);
	(void)ch572_flash_erase(SECTOR);
	if (k != NULL) {
		(void)put(KEY, key, room);
	}
}
