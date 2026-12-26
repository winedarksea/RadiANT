/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The CH572's bonds (port/ch572/ch572_bond.c) against a model of the whole flash:
 * erased words read as BLANK, a write needs erased words, and nothing but the two
 * sectors may change. The power can be cut in any write or erase, which then is
 * done in part, with rubbish where it stopped.
 */

#include <setjmp.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "ch572_bond.c"

#define WORDS (CH572_FLASH_SIZE / 4u)
#define FIRST (CH572_BOND_ADDR / 4u)
#define END   (CH572_STORE_ADDR / 4u)
#define SECTOR_WORDS (CH572_FLASH_SECTOR / 4u)

static uint32_t flash[WORDS];
static uint32_t ram[CH572_FLASH_ROOM / 4u];
static const uint32_t *lent;
static unsigned int n_erase, n_write;
static bool write_dead, erase_dead;

/* The power: how many more operations it lasts, and what is done of the last. */
static unsigned int power = UINT_MAX, part;
static jmp_buf off;

static uint32_t rnd(void)
{
	static uint32_t x = 0x2545F491u;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return x;
}

const uint32_t *bond_test_flash(uint32_t addr)
{
	zassert_true(addr >= CH572_BOND_ADDR && addr < CH572_STORE_ADDR && (addr & 3u) == 0u);
	return &flash[addr / 4u];
}

void ch572_flash_lend(uint32_t *room)
{
	zassert_not_null(room);
	memset(room, 0xA5, CH572_FLASH_ROOM);
	lent = room;
}

bool ch572_flash_erase(uint32_t addr)
{
	uint32_t *f = &flash[addr / 4u];

	zassert_not_null(lent, "no room for the code");
	zassert_true(addr == CH572_BOND_ADDR || addr == CH572_BOND_ADDR + CH572_FLASH_SECTOR);
	n_erase++;
	if (erase_dead) {
		return true;
	}
	for (uint32_t i = 0u; i < SECTOR_WORDS; i++) {
		if (power == 0u && i % 4u >= part % 4u) {
			/* Not yet, or neither one thing nor the other. */
			f[i] = (part & 4u) != 0u ? f[i] : rnd();
			continue;
		}
		f[i] = BLANK;
	}
	if (power-- == 0u) {
		longjmp(off, 1);
	}
	return true;
}

bool ch572_flash_write(uint32_t addr, const uint32_t *data, uint32_t len)
{
	zassert_not_null(lent, "no room for the code");
	zassert_true(addr >= CH572_BOND_ADDR && addr + len <= CH572_STORE_ADDR);
	zassert_true(len == 64u && addr % 64u == 0u);
	n_write++;
	for (uint32_t i = 0u; i < len / 4u && !write_dead; i++) {
		zassert_equal(flash[addr / 4u + i], BLANK, "written twice without an erase");
		if (power == 0u && i >= part) {
			flash[addr / 4u + i] = (rnd() & 1u) != 0u ? rnd() : BLANK;
			break;
		}
		flash[addr / 4u + i] = data[i];
	}
	if (power-- == 0u) {
		longjmp(off, 1);
	}
	return true;
}

static void start(void)
{
	memset(slot, 0xFF, sizeof(slot)); /* a reset: nothing is left */
	next = 0xFFu;
	sector = 0xFFu;
	lent = NULL;
	ch572_bond_begin(ram);
}

static void setup(void *f)
{
	ARG_UNUSED(f);
	power = UINT_MAX;
	write_dead = false;
	erase_dead = false;
	for (uint32_t i = 0u; i < WORDS; i++) {
		flash[i] = i >= FIRST && i < END ? BLANK : i * 2654435761u;
	}
	start();
	n_erase = 0u;
	n_write = 0u;
}

static void check_rest(void *f)
{
	ARG_UNUSED(f);
	for (uint32_t i = 0u; i < WORDS; i++) {
		if (i < FIRST || i >= END) {
			zassert_equal(flash[i], i * 2654435761u, "word %u is not ours", i);
		}
	}
}

ZTEST_SUITE(ch572_bond, NULL, NULL, setup, check_rest, NULL);

static struct ble_bond make(uint8_t v)
{
	struct ble_bond b;

	memset(b.ltk, v, sizeof(b.ltk));
	memset(b.irk, v ^ 0x3Cu, sizeof(b.irk));
	memset(&b.id, v ^ 0x55u, sizeof(b.id));
	return b;
}

static bool save(uint8_t place, uint8_t v)
{
	struct ble_bond b = make(v);

	return ble_chip_bond_save(place, &b, ram);
}

/* The value in a place; 0 for no bond. One that is there is whole. */
static uint8_t have(uint8_t place)
{
	const struct ble_bond *b = ble_chip_bond(place);
	struct ble_bond want;

	if (b == NULL) {
		return 0u;
	}
	want = make(b->ltk[0]);
	zassert_mem_equal(b, &want, sizeof(want), "place %u", place);
	return b->ltk[0];
}

ZTEST(ch572_bond, test_kept_over_a_start)
{
	for (uint8_t i = 0u; i < BLE_BONDS; i++) {
		zassert_equal(have(i), 0u);
		zassert_true(save(i, i + 1u));
	}
	zassert_true(save(3u, 77u)); /* instead of the one there */
	for (int again = 0; again < 3; again++) {
		for (uint8_t i = 0u; i < BLE_BONDS; i++) {
			zassert_equal(have(i), i == 3u ? 77u : i + 1u);
		}
		start();
	}
	zassert_is_null(ble_chip_bond(BLE_BONDS));
	zassert_false(save(BLE_BONDS, 9u));
	zassert_equal(n_erase, 0u);
}

ZTEST(ch572_bond, test_forget)
{
	static const uint8_t key[16] = {[0 ... 15] = 5};
	const uint8_t *f = (const uint8_t *)&flash[FIRST];

	zassert_true(save(0u, 5u));
	zassert_true(save(1u, 6u));
	zassert_true(ch572_bond_forget(ram));
	zassert_equal(have(0u), 0u);
	zassert_true(ch572_bond_forget(ram)); /* there is nothing to write */
	zassert_equal(n_write, 3u);
	zassert_true(save(1u, 8u));
	start();
	zassert_equal(have(0u), 0u);
	zassert_equal(have(1u), 8u);
	/* The keys are gone from the flash too. */
	for (uint32_t i = 0u; i < 2u * CH572_FLASH_SECTOR - 16u; i++) {
		zassert_true(memcmp(&f[i], key, 16u) != 0);
	}
}

ZTEST(ch572_bond, test_full_until_a_start)
{
	uint8_t n = 0u;

	zassert_true(save(7u, 200u));
	while (ble_chip_bond_room()) {
		zassert_true(save(0u, ++n));
	}
	zassert_true(n >= KEEP_FREE - 1u, "%u", n);
	zassert_false(save(0u, 99u));
	zassert_equal(have(0u), n);
	zassert_equal(n_erase, 0u, "never while the radio is on");
	start();
	zassert_true(ble_chip_bond_room());
	zassert_equal(have(0u), n);
	zassert_equal(have(7u), 200u);
	/* There is always room to forget. */
	while (ble_chip_bond_room()) {
		zassert_true(save(0u, ++n));
	}
	zassert_true(ch572_bond_forget(ram));
	zassert_equal(have(0u), 0u);
	zassert_false(ble_chip_bond_room() && !save(0u, 1u));
	start();
	zassert_equal(have(7u), 0u);
	zassert_true(save(0u, 1u));
}

ZTEST(ch572_bond, test_many_starts_and_saves)
{
	uint8_t want[BLE_BONDS] = {0};

	for (unsigned int i = 0u; i < 3000u; i++) {
		uint8_t p = rnd() % BLE_BONDS;
		uint8_t v = 1u + rnd() % 250u;

		if (rnd() % 100u == 0u) {
			zassert_true(ch572_bond_forget(ram));
			memset(want, 0, sizeof(want));
		} else if (save(p, v)) {
			want[p] = v;
		} else {
			start();
			zassert_true(ble_chip_bond_room());
		}
		if (rnd() % 20u == 0u) {
			start();
		}
		for (uint8_t k = 0u; k < BLE_BONDS; k++) {
			zassert_equal(have(k), want[k]);
		}
	}
	zassert_true(n_erase < 400u, "%u erases", n_erase);
}

/* Whatever operation the power is cut in, the bonds from before are all there,
 * and the new one is either there or not. */
ZTEST(ch572_bond, test_power_cuts)
{
	static uint8_t want[BLE_BONDS];
	static volatile uint8_t place, value;
	static volatile unsigned int i, again;
	static volatile bool forgetting;
	unsigned int cuts = 0u;

	memset(want, 0, sizeof(want));
	for (i = 0u; i < 20000u; i++) {
		place = rnd() % BLE_BONDS;
		value = 1u + rnd() % 250u;
		forgetting = rnd() % 200u == 0u;
		power = rnd() % 4u;
		part = rnd() % 16u;
		if (setjmp(off) == 0) {
			if (forgetting) {
				(void)ch572_bond_forget(ram);
				memset(want, 0, sizeof(want));
			} else if (save(place, value)) {
				want[place] = value;
			}
			start();
		} else {
			uint8_t got;

			cuts++;
			/* Cut again while it starts, up to four times. */
			again = 0u;
			(void)setjmp(off);
			power = again++ < 4u ? rnd() % 12u : UINT_MAX;
			part = rnd() % 16u;
			start();
			power = UINT_MAX;
			got = have(place);
			if (forgetting && have(0u) == 0u && got == 0u) {
				bool none = true;

				for (uint8_t k = 0u; k < BLE_BONDS; k++) {
					none = none && have(k) == 0u;
				}
				if (none) {
					memset(want, 0, sizeof(want));
				}
			}
			zassert_true(got == want[place] || (!forgetting && got == value));
			want[place] = got;
		}
		power = UINT_MAX;
		for (uint8_t k = 0u; k < BLE_BONDS; k++) {
			zassert_equal(have(k), want[k], "round %u place %u", i, k);
		}
	}
	zassert_true(cuts > 1000u, "%u", cuts);
}

/* Every operation of an erase and of the start after it, cut at every word, and that
 * start cut once more: all the bonds are left or none. Once there are none, none
 * comes back at any later start, and clients can pair. */
ZTEST(ch572_bond, test_forget_with_the_power_cut)
{
	static volatile unsigned int log, op, how, op2;
	static volatile bool gone;
	static volatile unsigned int all, none;

	/* The log short, about to be moved, and at its last slot. */
	for (log = 0u; log < 3u; log++) {
		for (op = 0u; op < 16u; op++) {
			for (how = 0u; how < 16u; how++) {
				for (op2 = 0u; op2 < 14u; op2++) {
					static volatile unsigned int step;

					setup(NULL);
					for (uint8_t i = 0u; i < BLE_BONDS; i++) {
						zassert_true(save(i, i + 1u));
					}
					while (log != 0u && next < (log == 1u ? SLOTS - KEEP_FREE
									     : SLOTS - 1u)) {
						zassert_true(save(0u, 1u));
					}
					gone = false;
					step = 0u;
					(void)setjmp(off);
					switch (step++) {
					case 0u:
						power = op;
						part = how;
						gone = ch572_bond_forget(ram);
						start();
						break;
					case 1u:
						power = op2;
						part = 15u - how;
						start();
						break;
					default:
						break;
					}
					power = UINT_MAX;
					start();
					zassert_true(!gone || have(0u) == 0u);
					gone = have(0u) == 0u;
					none += gone;
					all += !gone;
					for (int again = 0; again < 3; again++) {
						for (uint8_t i = 0u; i < BLE_BONDS; i++) {
							zassert_equal(have(i), gone ? 0u : i + 1u,
								      "log %u op %u.%u then %u", log,
								      op, how, op2);
						}
						start();
					}
					zassert_true(ble_chip_bond_room());
					zassert_true(save(5u, 99u));
					start();
					zassert_equal(have(5u), 99u);
					zassert_equal(have(4u), gone ? 0u : 5u);
				}
			}
		}
	}
	zassert_true(all > 100u && none > 1000u, "%u %u", all, none);
}

ZTEST(ch572_bond, test_flash_that_does_not_work)
{
	zassert_true(save(0u, 11u));
	write_dead = true;
	zassert_false(save(0u, 12u));
	zassert_false(ch572_bond_forget(ram));
	zassert_equal(have(0u), 11u);
	write_dead = false;
	start();
	zassert_equal(have(0u), 11u);
	/* No erase when one is due: it goes on with what it has. */
	while (ble_chip_bond_room()) {
		zassert_true(save(1u, 13u));
	}
	erase_dead = true;
	flash[FIRST + (sector == 0u ? SECTOR_WORDS : 0u) + 40u] = 1u;
	start();
	zassert_equal(have(0u), 11u);
	zassert_equal(have(1u), 13u);
	zassert_false(ble_chip_bond_room());
	erase_dead = false;
	start();
	zassert_equal(have(0u), 11u);
	zassert_equal(have(1u), 13u);
	zassert_true(ble_chip_bond_room());
}

ZTEST(ch572_bond, test_rubbish)
{
	/* Another image's data, or a page that never was erased. */
	for (unsigned int round = 0u; round < 300u; round++) {
		power = UINT_MAX;
		for (uint32_t i = FIRST; i < END; i++) {
			flash[i] = (round & 1u) != 0u && rnd() % 3u != 0u ? BLANK : rnd();
		}
		start();
		for (uint8_t k = 0u; k < BLE_BONDS; k++) {
			zassert_equal(have(k), 0u);
		}
		zassert_true(save(round % BLE_BONDS, 1u + round % 250u));
		start();
		zassert_equal(have(round % BLE_BONDS), 1u + round % 250u);
	}
}

ZTEST(ch572_bond, test_any_one_bit_wrong)
{
	uint32_t at_word;

	zassert_true(save(0u, 21u));
	zassert_true(save(0u, 22u));
	at_word = (uint32_t)((const uint32_t *)(const void *)at(sector, slot[0]) - flash);
	for (uint32_t bit = 0u; bit < 512u; bit++) {
		flash[at_word + bit / 32u] ^= 1u << (bit % 32u);
		start();
		zassert_equal(have(0u), 21u, "bit %u", bit);
		flash[at_word + bit / 32u] ^= 1u << (bit % 32u);
	}
	start();
	zassert_equal(have(0u), 22u);
}
