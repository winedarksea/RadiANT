/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_store.h - one byte that outlives a reset, in the last sector of the
 * flash, 0x3B000 to 0x3BFFF. No image reaches it (ch572.cmake, flash.py).
 *
 * It cannot reach any other sector: no call takes an address, and the one
 * line that forms one stays inside the sector whatever index it is given.
 *
 * Log: 1024 records of 4 bytes, the last good one counts. An erase comes once
 * in 1024 writes. Power lost in that erase loses the byte, never the image.
 *
 * The flash is the one the program runs from, so a write or an erase stops
 * everything, interrupts too (ch572_flash.h). It waits for a moment when the
 * radio has nothing to do, which the caller tells it.
 */

#ifndef CH572_STORE_H_
#define CH572_STORE_H_

#include <stdbool.h>
#include <stdint.h>

#define CH572_STORE_ADDR 0x3B000u

/* What a step needs, and how long it waits for that before it goes on
 * regardless: a late frame is better than a mode never kept. Longer than a
 * light's 30 s search, all of which is on the air. */
#define CH572_STORE_WRITE_US 2000u
#define CH572_STORE_ERASE_US 50000u
#define CH572_STORE_PATIENCE_MS 40000u

enum ch572_store_state {
	CH572_STORE_IDLE = 0,
	CH572_STORE_BUSY,
	CH572_STORE_DONE,   /* the write was read back, once */
	CH572_STORE_FAILED, /* once; the next write starts with an erase. After
			     * three in a row there is none until a reset */
};

/* At start: reads the log. True and the byte if there is one. */
bool ch572_store_begin(uint8_t *value);

/* Starts a write. False while one runs, or after too many failures. */
bool ch572_store_write(uint8_t value);

/* From the main loop, with its millisecond clock and the time until the radio
 * needs the CPU (rs_quiet_us()). DONE and FAILED come once per write. */
enum ch572_store_state ch572_store_poll(uint32_t now_ms, uint32_t quiet_us);

#endif /* CH572_STORE_H_ */
