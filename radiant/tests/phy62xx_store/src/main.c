/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy62xx_store.c against a model of the flash behind the controller's command
 * register. The model does what a flash does with ANY command it is sent (every
 * erase size, a page program at any address), counts what falls outside the
 * store's sector, and keeps the whole array, so a write that strays shows
 * twice.
 */

#include <string.h>

#include <zephyr/ztest.h>

#define PHY62XX_STORE_TEST 1
#include "phy62xx_store.c"

#define FLASH_SIZE (512u * 1024u)
#define S0         0x3F000u
#define S1         0x40000u

static uint8_t flash[FLASH_SIZE];
static uint8_t before[FLASH_SIZE];
static uint32_t size;      /* the part's, bytes: addresses wrap at it */
static uint8_t id_size;
static uint8_t sr;
static uint32_t busy_looks; /* status reads an erase or a program takes */
static uint32_t busy;
static uint32_t reg_addr, reg_wdata, reg_rdata[2];
static uint32_t n_erase, n_prog, n_strange, n_outside;
static bool hang, wel_dead, prog_dead, wip_stuck;
static uint32_t n_looks, n_feeds; /* register reads, watchdog feeds */
static int cut_after;      /* >= 0: bytes of the next program that arrive */

static void outside(uint32_t a, uint32_t n)
{
	if (a < S0 || a + n > S1) {
		n_outside++;
	}
}

static void erase(uint32_t a, uint32_t n)
{
	a &= size - 1u;
	a &= ~(n - 1u);
	outside(a, n);
	memset(&flash[a], 0xFF, n);
	n_erase++;
}

static void run(uint32_t fcmd)
{
	uint32_t op = fcmd >> 24;
	uint32_t a = reg_addr & 0xFFFFFFu;
	uint32_t wr = (fcmd & (1u << 15)) != 0u ? ((fcmd >> 12) & 7u) + 1u : 0u;
	uint32_t rd = (fcmd & (1u << 23)) != 0u ? ((fcmd >> 20) & 7u) + 1u : 0u;
	bool addr24 = (fcmd & (0xBu << 16)) == ((1u << 19) | (2u << 16));

	if (op != 0x05u && busy != 0u) {
		return; /* a busy flash takes nothing else */
	}
	switch (op) {
	case 0x05:
		if (busy != 0u && !wip_stuck && --busy == 0u) {
			sr = 0u;
		}
		reg_rdata[0] = sr;
		return;
	case 0x9F:
		reg_rdata[0] = 0x6085u | ((uint32_t)id_size << 16);
		return;
	case 0x06:
		sr |= wel_dead ? 0u : 2u;
		return;
	case 0x03:
		if (!addr24 || rd == 0u) {
			n_strange++;
			return;
		}
		memset(reg_rdata, 0, sizeof(reg_rdata));
		for (uint32_t i = 0u; i < rd; i++) {
			((uint8_t *)reg_rdata)[i] = flash[(a + i) & (size - 1u)];
		}
		return;
	default:
		break;
	}
	if ((sr & 2u) == 0u) {
		return;
	}
	if (op == 0x02u && addr24 && wr != 0u) {
		for (uint32_t i = 0u; i < wr; i++) {
			/* A page program wraps inside its 256 bytes. */
			uint32_t at = ((a & ~0xFFu) | ((a + i) & 0xFFu)) & (size - 1u);

			outside(at, 1u);
			if (!prog_dead && (cut_after < 0 || (int)i < cut_after)) {
				flash[at] &= (uint8_t)(reg_wdata >> (8u * i));
			}
		}
		n_prog++;
	} else if (op == 0x20u && addr24) {
		erase(a, 4096u);
	} else if (op == 0x52u) {
		erase(a, 32768u);
	} else if (op == 0xD8u) {
		erase(a, 65536u);
	} else if (op == 0x60u || op == 0xC7u) {
		erase(0u, size);
	} else {
		n_strange++; /* a status register write, say */
		return;
	}
	busy = busy_looks;
	sr = busy != 0u ? 3u : 0u;
}

void phy62xx_wdt_feed(void)
{
	n_feeds++;
}

uint32_t store_test_rd(uint32_t reg)
{
	n_looks++;
	switch (reg) {
	case 0x00:
		return hang ? 0u : 1u << 31;
	case 0x90:
		return hang ? 2u : 0u;
	case 0xA0:
		return reg_rdata[0];
	case 0xA4:
		return reg_rdata[1];
	default:
		n_strange++;
		return 0u;
	}
}

void store_test_wr(uint32_t reg, uint32_t v)
{
	switch (reg) {
	case 0x90:
		if ((v & 1u) != 0u && !hang) {
			run(v);
		}
		break;
	case 0x94:
		reg_addr = v;
		break;
	case 0xA8:
		reg_wdata = v;
		break;
	default:
		n_strange++;
		break;
	}
}

static uint32_t rnd_state;

static uint32_t rnd(void)
{
	rnd_state ^= rnd_state << 13;
	rnd_state ^= rnd_state >> 17;
	rnd_state ^= rnd_state << 5;
	return rnd_state;
}

static void setup(void *f)
{
	ARG_UNUSED(f);
	rnd_state = 0x1234567u;
	size = FLASH_SIZE;
	id_size = 19u;
	for (uint32_t i = 0u; i < FLASH_SIZE; i++) {
		flash[i] = (uint8_t)rnd();
	}
	memset(&flash[S0], 0xFF, S1 - S0);
	memcpy(before, flash, sizeof(flash));
	sr = 0u;
	busy = 0u;
	busy_looks = 3u;
	n_erase = n_prog = n_strange = n_outside = 0u;
	n_looks = n_feeds = 0u;
	hang = wel_dead = prog_dead = wip_stuck = false;
	cut_after = -1;
	step = ST_OFF;
}

/* Nothing but the store's sector changed, and nothing else was tried. */
static void rest_untouched(void)
{
	zassert_equal(0u, n_outside);
	zassert_equal(0u, n_strange);
	zassert_mem_equal(flash, before, S0);
	zassert_mem_equal(&flash[S1], &before[S1], FLASH_SIZE - S1);
}

static enum phy62xx_store_state settle(uint32_t *now)
{
	enum phy62xx_store_state s;
	int n = 0;

	do {
		s = phy62xx_store_poll(++*now);
		zassert_true(++n < 5000);
	} while (s == PHY62XX_STORE_BUSY);
	return s;
}

static void put(uint8_t v)
{
	static uint32_t now;

	zassert_true(phy62xx_store_write(v));
	zassert_equal(PHY62XX_STORE_DONE, settle(&now));
	zassert_equal(PHY62XX_STORE_IDLE, phy62xx_store_poll(now));
}

static int get(void)
{
	uint8_t v = 0xEEu;

	return phy62xx_store_begin(&v) ? (int)v : -1;
}

ZTEST_SUITE(phy62xx_store, NULL, NULL, setup, NULL, NULL);

ZTEST(phy62xx_store, test_blank_then_kept)
{
	zassert_equal(-1, get());
	put(6u);
	zassert_equal(6, get());
	put(3u);
	put(255u);
	put(0u);
	zassert_equal(0, get());
	zassert_equal(0u, n_erase);
	zassert_equal(4u, n_prog);
	rest_untouched();
}

/* The whole log round and round: one erase in 1024 writes, every value read
 * back over a restart, and the rest of the flash never touched. */
ZTEST(phy62xx_store, test_wraps_in_its_sector)
{
	zassert_equal(-1, get());
	for (uint32_t i = 0u; i < 5000u; i++) {
		uint8_t v = (uint8_t)rnd();

		put(v);
		if (i % 97u == 0u || i % 1024u < 2u || i % 1024u > 1021u) {
			zassert_equal(v, get());
		}
	}
	zassert_equal(4u, n_erase);
	rest_untouched();
}

/* A sector someone else wrote is not read as a value, and is erased first. */
ZTEST(phy62xx_store, test_foreign_sector)
{
	for (uint32_t i = S0; i < S1; i++) {
		flash[i] = (uint8_t)rnd();
	}
	flash[S1 - 1u] = 0x12u;
	zassert_equal(-1, get());
	put(7u);
	zassert_equal(1u, n_erase);
	zassert_equal(7, get());
	rest_untouched();
}

ZTEST(phy62xx_store, test_torn_record_is_skipped)
{
	uint32_t now = 0u;

	(void)get();
	put(5u);
	/* Power goes after 1, 2 and 3 of the record's 4 bytes. */
	for (int cut = 1; cut < 4; cut++) {
		cut_after = cut;
		zassert_true(phy62xx_store_write(1u));
		(void)phy62xx_store_poll(now);
		cut_after = -1;
		busy = 0u;
		sr = 0u;
		zassert_equal(5, get(), "cut %d", cut);
	}
	put(2u);
	zassert_equal(2, get());
	zassert_equal(0u, n_erase);
	rest_untouched();
}

ZTEST(phy62xx_store, test_power_lost_in_the_erase)
{
	uint32_t now = 0u;

	(void)get();
	for (uint32_t i = 0u; i < 1024u; i++) {
		put(4u);
	}
	zassert_true(phy62xx_store_write(1u));
	(void)phy62xx_store_poll(now);
	zassert_equal(1u, n_erase);
	/* Half erased: noise. */
	for (uint32_t i = S0; i < S1; i++) {
		flash[i] = (uint8_t)(rnd() | rnd());
	}
	busy = 0u;
	sr = 0u;
	(void)get();
	put(6u);
	zassert_equal(6, get());
	rest_untouched();
}

/* Every array index and address source given garbage, state included. */
ZTEST(phy62xx_store, test_garbage_never_leaves_the_sector)
{
	uint8_t v;

	busy_looks = 0u;
	for (uint32_t i = 0u; i < 200000u; i++) {
		switch (rnd() % 8u) {
		case 0:
			(void)phy62xx_store_write((uint8_t)rnd());
			break;
		case 1:
			next = (uint16_t)rnd();
			break;
		case 2:
			step = (enum step)(rnd() % 5u);
			break;
		case 3:
			full = (rnd() & 1u) != 0u;
			break;
		case 4:
			reg_addr = rnd(); /* what the ROM or a debugger left */
			break;
		case 5:
			(void)change((rnd() & 1u) != 0u ? OP_PROG : OP_ERASE, rnd());
			break;
		case 6:
			if (rnd() % 256u == 0u) {
				(void)phy62xx_store_begin(&v);
			}
			break;
		default:
			fails = 0u;
			(void)phy62xx_store_poll(rnd());
			break;
		}
	}
	zassert_true(n_erase > 1000u);
	zassert_true(n_prog > 1000u);
	rest_untouched();
}

ZTEST(phy62xx_store, test_flash_size)
{
	/* 256 KB: the last sector, no wrap onto the image. */
	size = 256u * 1024u;
	id_size = 18u;
	zassert_equal(-1, get());
	put(3u);
	zassert_equal(3, get());
	rest_untouched();
	/* Smaller, and ids that make no sense: no write at all. */
	for (uint32_t s = 0u; s < 256u; s++) {
		if (s >= 18u && s <= 24u) {
			continue;
		}
		id_size = (uint8_t)s;
		zassert_equal(-1, get(), "%u", s);
		zassert_false(phy62xx_store_write(1u), "%u", s);
		zassert_equal(PHY62XX_STORE_IDLE, phy62xx_store_poll(0u));
	}
	zassert_equal(1u, n_prog);
	zassert_equal(0u, n_erase);
}

ZTEST(phy62xx_store, test_controller_hangs)
{
	uint32_t now = 0u;

	hang = true;
	zassert_equal(-1, get());
	zassert_false(phy62xx_store_write(1u));
	hang = false;
	zassert_equal(-1, get());
	zassert_true(phy62xx_store_write(1u));
	hang = true;
	zassert_equal(PHY62XX_STORE_FAILED, settle(&now));
	zassert_equal(0u, n_prog + n_erase);
	rest_untouched();
}

ZTEST(phy62xx_store, test_flash_stays_busy)
{
	uint32_t now = 0xFFFFFF00u; /* the clock wraps in the wait */

	zassert_equal(-1, get());
	zassert_true(phy62xx_store_write(1u));
	wip_stuck = true;
	zassert_equal(PHY62XX_STORE_FAILED, settle(&now));
	zassert_between_inclusive(now, 0xFFFFFF00u + 2000u, 0xFFFFFF00u + 2010u);
	rest_untouched();
}

/* A flash that does not take the write: three tries, at most one erase each,
 * then none until a reset. */
ZTEST(phy62xx_store, test_gives_up)
{
	uint32_t now = 0u;

	zassert_equal(-1, get());
	prog_dead = true;
	for (int i = 0; i < 3; i++) {
		zassert_true(phy62xx_store_write(1u));
		zassert_equal(PHY62XX_STORE_FAILED, settle(&now));
	}
	zassert_equal(2u, n_erase);
	zassert_false(phy62xx_store_write(1u));
	prog_dead = false;
	(void)get();
	put(9u);
	zassert_equal(9, get());

	/* Write enable refused: neither an erase nor a program is sent. */
	n_erase = n_prog = 0u;
	wel_dead = true;
	zassert_true(phy62xx_store_write(1u));
	zassert_equal(PHY62XX_STORE_FAILED, settle(&now));
	zassert_equal(0u, n_erase + n_prog);
	rest_untouched();
}

ZTEST(phy62xx_store, test_one_write_at_a_time)
{
	uint32_t now = 0u;

	zassert_equal(-1, get());
	zassert_true(phy62xx_store_write(1u));
	zassert_false(phy62xx_store_write(2u));
	zassert_equal(PHY62XX_STORE_BUSY, phy62xx_store_poll(now));
	zassert_false(phy62xx_store_write(2u));
	zassert_equal(PHY62XX_STORE_DONE, settle(&now));
	zassert_equal(1, get());
}

/* A reset in the middle of an erase waits for it, and feeds the watchdog. The
 * erase here takes 0.4 s of status reads at their fastest. */
ZTEST(phy62xx_store, test_reset_waits_for_the_erase)
{
	flash[S1 - 1u] = 0u; /* no blank record left */
	zassert_equal(-1, get());
	busy_looks = 200000u;
	zassert_true(phy62xx_store_write(1u));
	zassert_equal(PHY62XX_STORE_BUSY, phy62xx_store_poll(0u));
	zassert_equal(1u, n_erase);
	zassert_equal(1u, sr & 1u);
	phy62xx_reset_wait();
	zassert_equal(0u, sr & 1u);
	zassert_true(n_feeds > 0u);
	rest_untouched();
}

/* The wait ends: a flash that stays busy, a controller that hangs. Without a
 * write under way the controller is not even looked at. */
ZTEST(phy62xx_store, test_reset_wait_ends)
{
	phy62xx_reset_wait(); /* never set up */
	zassert_equal(0u, n_looks);
	zassert_equal(-1, get());
	n_looks = 0u;
	phy62xx_reset_wait();
	zassert_true(phy62xx_store_write(1u));
	phy62xx_reset_wait(); /* asked for, not sent */
	zassert_equal(0u, n_looks);

	zassert_equal(PHY62XX_STORE_BUSY, phy62xx_store_poll(0u));
	wip_stuck = true;
	phy62xx_reset_wait();
	zassert_equal(1u, sr & 1u);
	zassert_equal(500000u, n_feeds);
	hang = true;
	n_looks = 0u;
	phy62xx_reset_wait();
	zassert_true(n_looks <= 2u * 20000u);
	zassert_equal(500000u, n_feeds);
	rest_untouched();
}
