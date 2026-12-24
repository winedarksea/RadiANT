/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy62xx_store.c - see phy62xx_store.h.
 *
 * Ours (Apache-2.0). The flash controller is used through its command
 * register only: one flash command at a time, 8 data bytes at most, no cache
 * and no memory-mapped access. Register facts:
 * - offsets: the maker's SDK header mcu_phy_bumbee.h (AP_SPIF_TypeDef);
 * - the command register's fields: the same block is in public manuals of
 *   other chips as the Cadence quad SPI controller's Flash Command Control
 *   Register (for example Intel's Cyclone V HPS register map, qspiregs
 *   flashcmd), and pvvx/THB2's rdwr_phy62x2.py drives this chip's the same way;
 * - the flash commands: JEDEC's common SPI NOR set (0x9F, 0x05, 0x06, 0x03,
 *   0x02, 0x20).
 */

#include "phy62xx_store.h"

#include <stddef.h>

#include "phy62xx_board.h"

#ifdef PHY62XX_STORE_TEST
/* tests/phy62xx_store: a model of the controller and the flash. */
uint32_t store_test_rd(uint32_t reg);
void store_test_wr(uint32_t reg, uint32_t v);
#define SPIF_RD(reg)     store_test_rd(reg)
#define SPIF_WR(reg, v)  store_test_wr((reg), (v))
#define SPIF_SETUP()     do { } while (0)
#else
#include "bus_dev.h"
#include "clock.h"
#include "flash.h"
#define SPIF_RD(reg)    (*(volatile uint32_t *)(uintptr_t)(AP_SPIF_BASE + (reg)))
#define SPIF_WR(reg, v) (*(volatile uint32_t *)(uintptr_t)(AP_SPIF_BASE + (reg)) = (v))
/* The ROM's set-up call, from the 16 MHz crystal (always on: the radio needs
 * it), single-bit reads, and no quad-enable, so no status register write. */
#define SPIF_SETUP()                                                                           \
	do {                                                                                   \
		AP_PCR->SW_CLK |= BIT(MOD_SPIF);                                               \
		(void)spif_config(SYS_CLK_XTAL_16M, 1u, XFRD_FCMD_READ, 0u, 0u);              \
	} while (0)
#endif

#define REG_CONFIG 0x00u /* bit 31: idle */
#define REG_FCMD   0x90u
#define REG_ADDR   0x94u
#define REG_RDATA  0xA0u
#define REG_WDATA  0xA8u

#define FCMD_GO      (1u << 0)
#define FCMD_RUNS    (1u << 1)
#define FCMD_ADDR24  ((1u << 19) | (2u << 16))
#define FCMD_RD(n)   ((1u << 23) | (((n) - 1u) << 20))
#define FCMD_WR(n)   ((1u << 15) | (((n) - 1u) << 12))

#define OP_WREN  (0x06u << 24)
#define OP_RDSR  ((0x05u << 24) | FCMD_RD(1u))
#define OP_RDID  ((0x9Fu << 24) | FCMD_RD(3u))
#define OP_READ  ((0x03u << 24) | FCMD_ADDR24 | FCMD_RD(4u))
#define OP_PROG  ((0x02u << 24) | FCMD_ADDR24 | FCMD_WR(4u))
#define OP_ERASE ((0x20u << 24) | FCMD_ADDR24)

#define SR_WIP 1u
#define SR_WEL 2u

#define SECTOR  4096u
#define RECORDS (SECTOR / 4u)
#define BLANK   0xFFFFFFFFu
/* A sector erase is 0.4 s at most on common parts. */
#define FLASH_TIMEOUT_MS 2000u
/* Writes that fail in a row: then none until a reset, or a bad flash would be
 * erased again and again. */
#define FAILS_MAX 3u
/* Status looks before a reset goes ahead anyway: 2 us or more each (two bytes
 * at 8 MHz), so at least 1 s. */
#define RESET_LOOKS 500000u

/* A whole sector, above any image and the maker's data, inside the first
 * 512 KB (phy62xx_store.h). */
_Static_assert((PHY62XX_STORE_ADDR & (SECTOR - 1u)) == 0u, "not a sector's start");
_Static_assert(PHY62XX_STORE_ADDR >= 0x14000u, "inside what an image or the maker uses");
_Static_assert(PHY62XX_STORE_ADDR <= 0x80000u - SECTOR, "past a 512 KB flash");

enum step { ST_OFF = 0, ST_IDLE, ST_BEGIN, ST_ERASE, ST_PROG };

static enum step step;
static bool full;       /* no blank record known: erase first */
static uint8_t pending;
static uint16_t next;   /* the record to write */
static uint32_t since;
static uint8_t fails;    /* in a row */

/* One flash command, a few us at 8 MHz. False if the controller hangs. */
static bool cmd(uint32_t op, uint32_t record)
{
	/* The only address there is: this sector, whatever `record` is. */
	SPIF_WR(REG_ADDR, PHY62XX_STORE_ADDR | ((record * 4u) & (SECTOR - 4u)));
	SPIF_WR(REG_FCMD, op | FCMD_GO);
	for (uint32_t n = 0u; n < 20000u; n++) {
		if ((SPIF_RD(REG_FCMD) & FCMD_RUNS) == 0u &&
		    (SPIF_RD(REG_CONFIG) & (1u << 31)) != 0u) {
			return true;
		}
	}
	return false;
}

/* 0xFF if the controller hangs: busy, so every caller ends in its timeout. */
static uint8_t status(void)
{
	return cmd(OP_RDSR, 0u) ? (uint8_t)SPIF_RD(REG_RDATA) : 0xFFu;
}

/* Never blank or good if it could not be read. */
static uint32_t record_read(uint32_t i)
{
	return cmd(OP_READ, i) ? SPIF_RD(REG_RDATA) : 0u;
}

static uint32_t record_make(uint8_t v)
{
	return 0x4C000000u | ((uint32_t)(uint8_t)~v << 8) | v | ((uint32_t)(v ^ 0x5Au) << 16);
}

/* Write enable must have taken: a flash that is not there, or protected by
 * its pin, is not sent the rest. */
static bool change(uint32_t op, uint32_t record)
{
	return cmd(OP_WREN, 0u) && (status() & (SR_WEL | SR_WIP)) == SR_WEL && cmd(op, record);
}

bool phy62xx_store_begin(uint8_t *value)
{
	uint32_t size;
	bool have = false;

	SPIF_SETUP();
	step = ST_OFF;
	next = 0u;
	fails = 0u;
	if ((status() & SR_WIP) != 0u || !cmd(OP_RDID, 0u)) {
		return false;
	}
	/* The id's third byte is the size as a power of two: 18 is 256 KB. */
	size = (SPIF_RD(REG_RDATA) >> 16) & 0xFFu;
	if (size > 24u || (1u << size) < PHY62XX_STORE_ADDR + SECTOR) {
		return false;
	}
	/* The next record is the one after the last that is not blank, so one a
	 * power cut left half written is never written again. */
	for (uint32_t i = 0u; i < RECORDS; i++) {
		uint32_t r = record_read(i);

		if (r != BLANK) {
			next = (uint16_t)(i + 1u);
			if (r == record_make((uint8_t)r)) {
				*value = (uint8_t)r;
				have = true;
			}
		}
	}
	full = next >= RECORDS;
	step = ST_IDLE;
	return have;
}

bool phy62xx_store_write(uint8_t value)
{
	if (step != ST_IDLE) {
		return false;
	}
	pending = value;
	step = ST_BEGIN;
	return true;
}

static enum phy62xx_store_state fail(void)
{
	full = true;
	step = ++fails < FAILS_MAX ? ST_IDLE : ST_OFF;
	return PHY62XX_STORE_FAILED;
}

enum phy62xx_store_state phy62xx_store_poll(uint32_t now_ms)
{
	if (step <= ST_IDLE) {
		return PHY62XX_STORE_IDLE;
	}
	if (step != ST_BEGIN) {
		if ((status() & SR_WIP) != 0u) {
			return (uint32_t)(now_ms - since) >= FLASH_TIMEOUT_MS ? fail()
									     : PHY62XX_STORE_BUSY;
		}
		if (step == ST_PROG) {
			if (record_read(next) != record_make(pending)) {
				return fail();
			}
			next++;
			full = next >= RECORDS;
			fails = 0u;
			step = ST_IDLE;
			return PHY62XX_STORE_DONE;
		}
		next = 0u;
		full = false;
	}
	since = now_ms;
	if (full) {
		if (!change(OP_ERASE, 0u)) {
			return fail();
		}
		step = ST_ERASE;
	} else {
		SPIF_WR(REG_WDATA, record_make(pending));
		if (!change(OP_PROG, next)) {
			return fail();
		}
		step = ST_PROG;
	}
	return PHY62XX_STORE_BUSY;
}

/* A flash still busy does not answer the boot ROM, which may then not start the
 * image. Only after a command of ours, so the controller is set up. */
void phy62xx_reset_wait(void)
{
	if (step < ST_ERASE) {
		return;
	}
	for (uint32_t n = 0u; n < RESET_LOOKS; n++) {
		uint8_t s = status();

		if ((s & SR_WIP) == 0u || s == 0xFFu) {
			return;
		}
		phy62xx_wdt_feed();
	}
}
