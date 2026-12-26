/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_flash.h - erase and write the CH572's own code flash, from a program
 * that runs in it. Interrupts are off meanwhile: up to about 1 ms for a page,
 * tens of ms for a sector. Both feed the watchdog. Reading is a plain load.
 */

#ifndef CH572_FLASH_H_
#define CH572_FLASH_H_

#include <stdbool.h>
#include <stdint.h>

#define CH572_FLASH_SIZE 0x3C000u
#define CH572_FLASH_SECTOR 4096u
#define CH572_FLASH_PAGE 256u

/* The sector that holds `addr`. */
bool ch572_flash_erase(uint32_t addr);
/* Up to one page of erased flash, not over a page's end, in whole words;
 * `data` in SRAM. */
bool ch572_flash_write(uint32_t addr, const uint32_t *data, uint32_t len);

#ifdef CH572_FLASH_LENT
/* First: the 400 bytes of SRAM that the two above run from. */
#define CH572_FLASH_ROOM 400u
void ch572_flash_lend(uint32_t *room);
#endif

#endif /* CH572_FLASH_H_ */
