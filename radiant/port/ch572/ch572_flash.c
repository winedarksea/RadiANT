/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_flash.c - the code flash is a serial NOR flash behind a byte-wide
 * port. Everything here runs from SRAM with interrupts off, because the flash
 * cannot be read while the port is in use.
 *
 * The chip scrambles what it keeps in this flash, a word at a time, and undoes
 * it when the flash is read as memory. Only the port's 32-bit data register
 * scrambles; bytes sent through the 8-bit one read back as something else.
 * Erased flash reads as 0xF3F9BDA9 for the same reason, not as 0xFFFFFFFF.
 *
 * Provenance: the port's registers from WCH's CH572SFR.h, and how to use them
 * from WCH's published CH57x_flash.c; the commands are the usual ones of a
 * serial NOR flash.
 */

#include "CH57x_common.h"

#include "ch572_flash.h"

#define RAMCODE __attribute__((noinline, section(".highcode")))

#define CTRL_BUSY 0x80u
#define CTRL_ON 0x05u /* port on, and shift at each access of the data */
#define CTRL_SHIFT 0x10u /* the next byte of the 32-bit register */

#define CMD_PAGE_PROGRAM 0x02u
#define CMD_READ_STATUS 0x05u
#define CMD_WRITE_ENABLE 0x06u
#define CMD_SECTOR_ERASE 0x20u
#define CMD_LEAVE_FAST_READ 0xFFu
#define STATUS_BUSY 0x01u

static inline __attribute__((always_inline)) void port_wait(void)
{
	while ((R8_FLASH_CTRL & CTRL_BUSY) != 0u) {
	}
}

static inline __attribute__((always_inline)) void port_out(uint8_t v)
{
	port_wait();
	R8_FLASH_DATA = v;
}

static inline __attribute__((always_inline)) uint8_t port_in(void)
{
	port_wait();
	return R8_FLASH_DATA;
}

static inline __attribute__((always_inline)) void port_end(void)
{
	port_wait();
	R8_FLASH_CTRL = 0u;
}

static inline __attribute__((always_inline)) void port_begin(uint8_t cmd)
{
	R8_FLASH_CTRL = 0u;
	R8_FLASH_CTRL = CTRL_ON;
	__nop();
	__nop();
	R8_FLASH_DATA = cmd;
}

/* One command at `addr` with `words` of data, then wait for the flash. */
static RAMCODE bool run(uint8_t cmd, uint32_t addr, const uint32_t *data, uint32_t words)
{
	uint32_t key = __risc_v_disable_irq();
	uint32_t polls = 0x100000u; /* over 0.5 s; an erase takes up to 0.3 s */
	uint8_t status;

	R8_WDOG_COUNT = 0u;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG1;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG2;
	SAFEOPERATE;
	R8_GLOB_ROM_CFG |= RB_ROM_CODE_WE | RB_ROM_CTRL_EN;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG0;
	R8_FLASH_CTRL = 0x04u;
	port_begin(CMD_LEAVE_FAST_READ);
	port_out(CMD_LEAVE_FAST_READ);
	port_end();

	port_begin(CMD_WRITE_ENABLE);
	port_end();
	port_begin(cmd);
	port_out((uint8_t)(addr >> 16));
	port_out((uint8_t)(addr >> 8));
	port_out((uint8_t)addr);
	while (words-- != 0u) {
		port_wait();
		R32_FLASH_DATA = *data++;
		for (uint8_t i = 0u; i < 4u; i++) {
			port_wait();
			R8_FLASH_CTRL = CTRL_ON | CTRL_SHIFT;
		}
	}
	port_end();
	do {
		port_begin(CMD_READ_STATUS);
		(void)port_in();
		status = port_in();
		port_end();
		R8_WDOG_COUNT = 0u;
	} while ((status & STATUS_BUSY) != 0u && --polls != 0u);

	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG1;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG2;
	SAFEOPERATE;
	R8_GLOB_ROM_CFG &= RB_ROM_CODE_OFS;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG0;
	SAFEOPERATE; /* fence.i: and nothing old in the instruction cache */
	__risc_v_enable_irq(key);
	return polls != 0u;
}

bool ch572_flash_erase(uint32_t addr)
{
	if (addr >= CH572_FLASH_SIZE) {
		return false;
	}
	return run(CMD_SECTOR_ERASE, addr & ~(CH572_FLASH_SECTOR - 1u), (const uint32_t *)0, 0u);
}

bool ch572_flash_write(uint32_t addr, const uint32_t *data, uint32_t len)
{
	if (addr >= CH572_FLASH_SIZE || len == 0u || ((addr | len) & 3u) != 0u ||
	    (addr % CH572_FLASH_PAGE) + len > CH572_FLASH_PAGE) {
		return false;
	}
	return run(CMD_PAGE_PROGRAM, addr, data, len / 4u);
}
