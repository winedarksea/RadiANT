/* SPDX-License-Identifier: Apache-2.0 */
/* ch572_bond.c - see ch572_bond.h. */

#include "ch572_bond.h"

#include <string.h>

#include "ble_smp.h"
#include "ch572_flash.h"
#include "ch572_store.h"

#ifdef CH572_BOND_TEST
/* tests/ch572_bond: a model of the flash. */
const uint32_t *bond_test_flash(uint32_t addr);
#define FLASH(addr) bond_test_flash(addr)
#else
#define FLASH(addr) ((const uint32_t *)(uintptr_t)(addr))
#endif

#define SLOTS (CH572_FLASH_SECTOR / sizeof(struct record))
#define KEEP_FREE 32u    /* at a start, or it is copied: so many pairings fit */
#define BLANK 0xF3F9BDA9u /* what erased flash reads as (ch572_flash.c) */

enum { HEADER = 0x31534442, BOND = 0x31424442, NONE = 0x314E4442 };

struct record {
	uint32_t what;
	union {
		struct {
			struct ble_bond bond;
			uint8_t place;
		} b;
		uint32_t age; /* a header's: the higher one counts */
		uint32_t w[14];
	} u;
	uint32_t check; /* last, and written last */
};
_Static_assert(sizeof(struct record) == 64u, "four to a page");
_Static_assert(BLE_SMP_ROOM == CH572_FLASH_ROOM, "ch572_flash.h");
_Static_assert(CH572_BOND_ADDR + 2u * CH572_FLASH_SECTOR == CH572_STORE_ADDR,
	       "the store's sector is not ours");

static uint8_t sector;          /* 0 or 1 */
static uint8_t next = SLOTS;    /* the slot to write; SLOTS: none */
static uint8_t slot[BLE_BONDS]; /* of the bond in each place; 0: none */

static uint32_t addr_of(uint8_t in, uint8_t n)
{
	return CH572_BOND_ADDR + (in & 1u) * CH572_FLASH_SECTOR +
	       (n & (SLOTS - 1u)) * sizeof(struct record);
}

static const struct record *at(uint8_t in, uint8_t n)
{
	return (const struct record *)(const void *)FLASH(addr_of(in, n));
}

/* CRC-32 of all but itself. */
static uint32_t check(const struct record *r)
{
	const uint8_t *p = (const uint8_t *)r;
	uint32_t c = UINT32_MAX;

	for (uint8_t i = 0u; i < sizeof(*r) - 4u; i++) {
		c ^= p[i];
		for (uint8_t k = 0u; k < 8u; k++) {
			c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
		}
	}
	return ~c;
}

static bool is(const struct record *r, uint32_t what)
{
	return r->what == what && r->check == check(r);
}

static bool blank(const struct record *r)
{
	const uint32_t *w = (const uint32_t *)(const void *)r;

	for (uint8_t i = 0u; i < sizeof(*r) / 4u; i++) {
		if (w[i] != BLANK) {
			return false;
		}
	}
	return true;
}

/* Writes a record and reads it back. */
static bool put(uint8_t in, uint8_t n, struct record *r)
{
	r->check = check(r);
	return ch572_flash_write(addr_of(in, n), (const uint32_t *)(const void *)r, sizeof(*r)) &&
	       memcmp(at(in, n), r, sizeof(*r)) == 0;
}

/* Into the log; past a slot that did not take it. */
static bool append(struct record *r, uint8_t end)
{
	while (next < end) {
		if (put(sector, next++, r)) {
			return true;
		}
	}
	return false;
}

static bool sector_blank(uint8_t in)
{
	for (uint8_t n = 0u; n < SLOTS; n++) {
		if (!blank(at(in, n))) {
			return false;
		}
	}
	return true;
}

static bool wipe(uint8_t in)
{
	return sector_blank(in) || (ch572_flash_erase(addr_of(in, 0u)) && sector_blank(in));
}

/* The bonds that count into the other sector. On failure all stays as it was. */
static bool move(uint32_t age)
{
	uint8_t to = sector ^ 1u;
	uint8_t n = 1u;
	uint8_t moved[BLE_BONDS] = {0};
	struct record r;

	if (!wipe(to)) {
		return false;
	}
	for (uint8_t i = 0u; i < BLE_BONDS; i++) {
		if (slot[i] == 0u) {
			continue;
		}
		r = *at(sector, slot[i]);
		if (!put(to, n, &r)) {
			return false;
		}
		moved[i] = n++;
	}
	memset(&r, 0, sizeof(r));
	r.what = HEADER;
	r.u.age = age;
	if (!put(to, 0u, &r)) {
		return false;
	}
	memcpy(slot, moved, sizeof(slot));
	sector = to;
	next = n;
	return true;
}

void ch572_bond_begin(uint32_t *room)
{
	bool have[2] = {is(at(0u, 0u), HEADER), is(at(1u, 0u), HEADER)};
	bool forgotten = false;
	uint32_t age = 0u;

	ch572_flash_lend(room);
	memset(slot, 0, sizeof(slot));
	next = SLOTS;
	sector = 0u;
	if (have[1] && (!have[0] || (int32_t)(at(1u, 0u)->u.age - at(0u, 0u)->u.age) > 0)) {
		sector = 1u;
	}
	if (have[sector]) {
		age = at(sector, 0u)->u.age;
		next = 1u;
		for (uint8_t n = 1u; n < SLOTS; n++) {
			const struct record *r = at(sector, n);

			if (blank(r)) {
				continue;
			}
			/* Never into a slot that a power cut left half written. */
			next = n + 1u;
			if (is(r, NONE)) {
				memset(slot, 0, sizeof(slot));
				forgotten = true;
			} else if (is(r, BOND) && r->u.b.place < BLE_BONDS) {
				slot[r->u.b.place] = n;
			}
		}
	}
	if ((!have[sector] || forgotten || next > SLOTS - KEEP_FREE) && !move(age + 1u)) {
		return;
	}
	/* What is left of the old one, and of a move that was cut short. */
	(void)wipe(sector ^ 1u);
}

const struct ble_bond *ble_chip_bond(uint8_t i)
{
	return i < BLE_BONDS && slot[i] != 0u ? &at(sector, slot[i])->u.b.bond : NULL;
}

/* The last slot is ch572_bond_forget()'s. */
bool ble_chip_bond_room(void)
{
	return next < SLOTS - 1u;
}

bool ble_chip_bond_save(uint8_t i, const struct ble_bond *b, uint32_t *room)
{
	struct record r;
	bool ok = false;

	if (i < BLE_BONDS) {
		memset(&r, 0, sizeof(r));
		r.what = BOND;
		r.u.b.bond = *b;
		r.u.b.place = i;
		ch572_flash_lend(room);
		ok = append(&r, SLOTS - 1u);
		if (ok) {
			slot[i] = next - 1u;
		}
		memset(&r, 0, sizeof(r));
		__asm volatile("" : : "r"(&r) : "memory");
	}
	return ok;
}

bool ch572_bond_forget(uint32_t *room)
{
	struct record r = {.what = NONE};
	bool any = false;

	for (uint8_t i = 0u; i < BLE_BONDS; i++) {
		any = any || slot[i] != 0u;
	}
	if (any) {
		ch572_flash_lend(room);
		if (!append(&r, SLOTS)) {
			return false;
		}
		memset(slot, 0, sizeof(slot));
	}
	return true;
}
