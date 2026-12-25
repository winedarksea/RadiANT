/* SPDX-License-Identifier: Apache-2.0 */
/* ch572_store.c - see ch572_store.h. */

#include "ch572_store.h"

#include <stddef.h>

#include "ch572_flash.h"

#ifdef CH572_STORE_TEST
/* tests/ch572_store: a model of the flash. */
uint32_t store_test_word(uint32_t addr);
#define WORD(addr) store_test_word(addr)
#else
#define WORD(addr) (*(const volatile uint32_t *)(uintptr_t)(addr))
#endif

#define RECORDS (CH572_FLASH_SECTOR / 4u)
/* What an erased word reads as (ch572_flash.c). */
#define BLANK 0xF3F9BDA9u
#define FAILS_MAX 3u

_Static_assert(CH572_STORE_ADDR == CH572_FLASH_SIZE - CH572_FLASH_SECTOR, "not the last sector");

static bool ready;
static bool wanted;
static bool full;      /* erase first */
static uint8_t pending;
static uint8_t fails;  /* in a row */
static uint16_t next;  /* the record to write */
static bool waiting;
static uint32_t since;

static uint32_t at(uint32_t record)
{
	return CH572_STORE_ADDR | ((record * 4u) & (CH572_FLASH_SECTOR - 4u));
}

static uint32_t record_make(uint8_t v)
{
	return 0x4C000000u | ((uint32_t)(v ^ 0x5Au) << 16) | ((uint32_t)(uint8_t)~v << 8) | v;
}

bool ch572_store_begin(uint8_t *value)
{
	bool have = false;

	next = 0u;
	fails = 0u;
	wanted = false;
	waiting = false;
	/* The next record is the one after the last that is not blank, so one a
	 * power cut left half written is never written again. */
	for (uint32_t i = 0u; i < RECORDS; i++) {
		uint32_t r = WORD(at(i));

		if (r != BLANK) {
			next = (uint16_t)(i + 1u);
			if (r == record_make((uint8_t)r)) {
				*value = (uint8_t)r;
				have = true;
			}
		}
	}
	full = next >= RECORDS;
	ready = true;
	return have;
}

bool ch572_store_write(uint8_t value)
{
	if (!ready || wanted) {
		return false;
	}
	pending = value;
	wanted = true;
	return true;
}

static enum ch572_store_state fail(void)
{
	full = true;
	wanted = false;
	ready = ++fails < FAILS_MAX;
	return CH572_STORE_FAILED;
}

enum ch572_store_state ch572_store_poll(uint32_t now_ms, uint32_t quiet_us)
{
	uint32_t r;

	if (!wanted) {
		return CH572_STORE_IDLE;
	}
	if (!waiting) {
		waiting = true;
		since = now_ms;
	}
	if (quiet_us < (full ? CH572_STORE_ERASE_US : CH572_STORE_WRITE_US) &&
	    (uint32_t)(now_ms - since) < CH572_STORE_PATIENCE_MS) {
		return CH572_STORE_BUSY;
	}
	waiting = false;
	if (full) {
		if (!ch572_flash_erase(CH572_STORE_ADDR) || WORD(at(0u)) != BLANK ||
		    WORD(at(RECORDS - 1u)) != BLANK) {
			return fail();
		}
		full = false;
		next = 0u;
		return CH572_STORE_BUSY; /* the record another time round */
	}
	r = record_make(pending);
	if (!ch572_flash_write(at(next), &r, sizeof(r)) || WORD(at(next)) != r) {
		return fail();
	}
	full = ++next >= RECORDS;
	fails = 0u;
	wanted = false;
	return CH572_STORE_DONE;
}
