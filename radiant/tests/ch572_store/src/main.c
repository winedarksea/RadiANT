/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The CH572's one kept byte (port/ch572/ch572_store.c) against a model of the
 * whole flash: erased words read as BLANK, a write can only be made to an
 * erased word, and nothing outside the store's sector may change.
 */

#include <string.h>

#include <zephyr/ztest.h>

#define CH572_STORE_TEST
#include "ch572_store.c"

#define WORDS (CH572_FLASH_SIZE / 4u)
#define FIRST (CH572_STORE_ADDR / 4u)
#define FREE  UINT32_MAX

static uint32_t flash[WORDS];
static uint32_t n_erase, n_write;
static bool erase_dead, write_dead;

uint32_t store_test_word(uint32_t addr)
{
	zassert_true(addr >= CH572_STORE_ADDR && addr < CH572_FLASH_SIZE && (addr & 3u) == 0u);
	return flash[addr / 4u];
}

bool ch572_flash_erase(uint32_t addr)
{
	n_erase++;
	zassert_equal(addr, CH572_STORE_ADDR);
	if (!erase_dead) {
		for (uint32_t i = 0u; i < RECORDS; i++) {
			flash[FIRST + i] = BLANK;
		}
	}
	return true;
}

bool ch572_flash_write(uint32_t addr, const uint32_t *data, uint32_t len)
{
	n_write++;
	zassert_equal(len, 4u);
	zassert_true(addr >= CH572_STORE_ADDR && addr < CH572_FLASH_SIZE && (addr & 3u) == 0u);
	if (!write_dead) {
		zassert_equal(flash[addr / 4u], BLANK, "written twice without an erase");
		flash[addr / 4u] = *data;
	}
	return true;
}

static void setup(void *f)
{
	ARG_UNUSED(f);
	for (uint32_t i = 0u; i < WORDS; i++) {
		flash[i] = i >= FIRST ? BLANK : i * 2654435761u;
	}
	n_erase = 0u;
	n_write = 0u;
	erase_dead = false;
	write_dead = false;
}

static void check_rest(void *f)
{
	ARG_UNUSED(f);
	for (uint32_t i = 0u; i < FIRST; i++) {
		zassert_equal(flash[i], i * 2654435761u, "the image was changed at word %u", i);
	}
}

/* One write to its end, with the radio free. */
static enum ch572_store_state put(uint8_t v)
{
	zassert_true(ch572_store_write(v));
	for (int i = 0; i < 4; i++) {
		enum ch572_store_state s = ch572_store_poll(0u, FREE);

		if (s != CH572_STORE_BUSY) {
			return s;
		}
	}
	return CH572_STORE_BUSY;
}

ZTEST(ch572_store, test_blank_then_kept)
{
	uint8_t v = 99u;

	zassert_false(ch572_store_begin(&v));
	zassert_equal(v, 99u);
	zassert_equal(ch572_store_poll(0u, FREE), CH572_STORE_IDLE);
	for (uint32_t i = 0u; i < 256u; i++) {
		zassert_equal(put((uint8_t)i), CH572_STORE_DONE);
		zassert_equal(ch572_store_poll(0u, FREE), CH572_STORE_IDLE);
		zassert_true(ch572_store_begin(&v));
		zassert_equal(v, i);
	}
	zassert_equal(n_erase, 0u);
	check_rest(NULL);
}

ZTEST(ch572_store, test_wraps_with_one_erase)
{
	uint8_t v = 0u;

	(void)ch572_store_begin(&v);
	for (uint32_t i = 0u; i < RECORDS + 5u; i++) {
		zassert_equal(put((uint8_t)i), CH572_STORE_DONE);
	}
	zassert_equal(n_erase, 1u);
	zassert_true(ch572_store_begin(&v));
	zassert_equal(v, (uint8_t)(RECORDS + 4u));
	check_rest(NULL);
}

ZTEST(ch572_store, test_torn_record_is_skipped)
{
	uint8_t v = 0u;

	(void)ch572_store_begin(&v);
	zassert_equal(put(7u), CH572_STORE_DONE);
	flash[FIRST + 1u] = record_make(9u) ^ 0x00010000u;
	zassert_true(ch572_store_begin(&v));
	zassert_equal(v, 7u);
	zassert_equal(put(6u), CH572_STORE_DONE);
	zassert_equal(flash[FIRST + 2u], record_make(6u));
	zassert_equal(n_erase, 0u);
}

/* What was in the sector before the first use: any words at all. */
ZTEST(ch572_store, test_foreign_sector)
{
	uint8_t v = 1u;

	memset(&flash[FIRST], 0xFF, CH572_FLASH_SECTOR);
	zassert_false(ch572_store_begin(&v));
	zassert_equal(put(3u), CH572_STORE_DONE);
	zassert_equal(n_erase, 1u);
	zassert_true(ch572_store_begin(&v));
	zassert_equal(v, 3u);
}

ZTEST(ch572_store, test_waits_for_the_radio)
{
	uint8_t v;

	(void)ch572_store_begin(&v);
	zassert_true(ch572_store_write(5u));
	zassert_false(ch572_store_write(6u), "two at once");
	zassert_equal(ch572_store_poll(100u, 0u), CH572_STORE_BUSY);
	zassert_equal(ch572_store_poll(200u, CH572_STORE_WRITE_US - 1u), CH572_STORE_BUSY);
	zassert_equal(n_write, 0u);
	zassert_equal(ch572_store_poll(300u, CH572_STORE_WRITE_US), CH572_STORE_DONE);

	/* A radio that is never free is not waited for for ever, across a wrap
	 * of the clock too. */
	zassert_true(ch572_store_write(6u));
	zassert_equal(ch572_store_poll(0xFFFFFFF0u, 0u), CH572_STORE_BUSY);
	zassert_equal(ch572_store_poll(0xFFFFFFF0u + CH572_STORE_PATIENCE_MS - 1u, 0u),
		      CH572_STORE_BUSY);
	zassert_equal(ch572_store_poll(0xFFFFFFF0u + CH572_STORE_PATIENCE_MS, 0u),
		      CH572_STORE_DONE);
}

/* An erase needs a longer gap than a write, and the write after it waits
 * afresh. */
ZTEST(ch572_store, test_an_erase_waits_longer)
{
	uint8_t v;

	memset(&flash[FIRST], 0, CH572_FLASH_SECTOR);
	(void)ch572_store_begin(&v);
	zassert_true(ch572_store_write(5u));
	zassert_equal(ch572_store_poll(0u, CH572_STORE_ERASE_US - 1u), CH572_STORE_BUSY);
	zassert_equal(n_erase, 0u);
	zassert_equal(ch572_store_poll(5u, CH572_STORE_ERASE_US), CH572_STORE_BUSY);
	zassert_equal(n_erase, 1u);
	zassert_equal(ch572_store_poll(10u, 0u), CH572_STORE_BUSY);
	zassert_equal(n_write, 0u);
	zassert_equal(ch572_store_poll(15u, CH572_STORE_WRITE_US), CH572_STORE_DONE);
}

/* A flash that does not take it is not worn out by trying. */
ZTEST(ch572_store, test_gives_up)
{
	uint8_t v;

	(void)ch572_store_begin(&v);
	write_dead = true;
	for (uint32_t i = 0u; i < FAILS_MAX; i++) {
		zassert_equal(put(1u), CH572_STORE_FAILED);
	}
	zassert_false(ch572_store_write(1u));
	zassert_equal(n_erase, FAILS_MAX - 1u);

	setup(NULL);
	memset(&flash[FIRST], 0, CH572_FLASH_SECTOR);
	(void)ch572_store_begin(&v);
	erase_dead = true;
	zassert_equal(put(1u), CH572_STORE_FAILED);
	zassert_equal(n_write, 0u);
}

/* Power lost in the erase: some words blank, some not. */
ZTEST(ch572_store, test_power_lost_in_the_erase)
{
	uint8_t v = 0u;

	for (uint32_t i = 0u; i < RECORDS; i++) {
		flash[FIRST + i] = i % 3u == 0u ? BLANK : record_make(4u) & 0xFFFF0000u;
	}
	zassert_false(ch572_store_begin(&v));
	zassert_equal(put(2u), CH572_STORE_DONE);
	zassert_true(ch572_store_begin(&v));
	zassert_equal(v, 2u);
}

/* Whatever the state holds, the address stays inside (asserted by the model). */
ZTEST(ch572_store, test_garbage_never_leaves_the_sector)
{
	uint8_t v;

	for (uint32_t i = 0u; i < 65536u; i += 257u) {
		setup(NULL);
		(void)ch572_store_begin(&v);
		next = (uint16_t)i;
		(void)put(1u);
	}
	check_rest(NULL);
}

ZTEST_SUITE(ch572_store, NULL, NULL, setup, NULL, NULL);
