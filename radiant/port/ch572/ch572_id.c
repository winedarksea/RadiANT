/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_id.c - the chip's id (radiant_port_device_id()). WCH writes it into a
 * read-only part of the flash (datasheet, 4.5). It is read with one flash
 * command; nothing in the flash is written, the configuration bits included.
 *
 * Provenance: the command, the id's address and its six bytes from WCH's
 * published CH57x_flash.c and .h (GET_UNIQUE_ID()); the flash port as in
 * ch572_flash.c. The id's other two bytes are the sum of these six, and are
 * left out: XORed with them they would undo most of what differs.
 *
 * Not in ch572_flash.c, whose code is in SRAM for good: this runs once, from
 * the stack, as clock_start() in ch572_board.c.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_port.h>

#include "CH57x_common.h"

#define ID_ADDR 0x3F018u
#define ID_LEN 6u

#define CMD_FAST_READ 0x0Bu
#define CMD_LEAVE_FAST_READ 0xFFu

static inline __attribute__((always_inline)) void port_wait(void)
{
	while ((R8_FLASH_CTRL & 0x80u) != 0u) {
	}
}

static inline __attribute__((always_inline)) void port_begin(uint8_t cmd)
{
	R8_FLASH_CTRL = 0u;
	R8_FLASH_CTRL = 0x05u; /* port on, and shift at each access of the data */
	__nop();
	__nop();
	R8_FLASH_DATA = cmd;
}

static inline __attribute__((always_inline)) void port_end(void)
{
	port_wait();
	R8_FLASH_CTRL = 0u;
}

/* The flash cannot be read as memory meanwhile, so this is copied out of it
 * first: it calls nothing and reads no table. */
static void __attribute__((noinline, used, section(".flashcode"))) id_read(uint32_t *out)
{
	uint32_t key = __risc_v_disable_irq();
	uint32_t addr = ID_ADDR;

	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG1;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG2;
	SAFEOPERATE;
	R8_GLOB_ROM_CFG |= RB_ROM_CODE_WE | RB_ROM_CTRL_EN;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG0;
	R8_FLASH_CTRL = 0x04u;
	port_begin(CMD_LEAVE_FAST_READ);
	port_wait();
	R8_FLASH_DATA = CMD_LEAVE_FAST_READ;
	port_end();

	/* Three bytes of address and two more before the data. */
	port_begin(CMD_FAST_READ);
	for (uint8_t i = 0u; i < 5u; i++) {
		port_wait();
		R8_FLASH_DATA = (uint8_t)(addr >> 16);
		addr <<= 8;
	}
	/* Each access takes in a byte. The 32-bit register has the last four,
	 * unscrambled (ch572_flash.c). */
	for (uint8_t i = 0u; i < 8u; i++) {
		port_wait();
		(void)R8_FLASH_DATA;
		if (i == 3u) {
			out[0] = R32_FLASH_DATA;
		}
	}
	out[1] = R32_FLASH_DATA;
	port_end();

	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG1;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG2;
	SAFEOPERATE;
	R8_GLOB_ROM_CFG &= RB_ROM_CODE_OFS;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG0;
	SAFEOPERATE; /* fence.i: and nothing old in the instruction cache */
	__risc_v_enable_irq(key);
}

extern const uint32_t _flashcode_start[], _flashcode_end[];

int radiant_port_device_id(uint8_t *buf, size_t len)
{
	uint32_t code[100]; /* ch572.ld checks the size */
	uint32_t at = (uint32_t)code + ((uint32_t)id_read - (uint32_t)_flashcode_start);
	uint32_t id[2];

	for (uint32_t i = 0u; &_flashcode_start[i] < _flashcode_end; i++) {
		((volatile uint32_t *)code)[i] = _flashcode_start[i];
	}
	__asm volatile("fence.i" : : : "memory");
	((void (*)(uint32_t *))at)(id);
	if (len > ID_LEN) {
		len = ID_LEN;
	}
	memcpy(buf, id, len);
	return (int)len;
}
