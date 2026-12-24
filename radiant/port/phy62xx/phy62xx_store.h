/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy62xx_store.h - one byte that outlives a reset, in one flash sector of its
 * own. The only flash writer in this port.
 *
 * It cannot reach any other sector: no call takes an address, the sector is a
 * constant checked by the build, and the one line that forms an address keeps
 * twelve bits of whatever index it is given (tests/phy62xx_store drives it
 * with garbage against a model of the whole flash).
 *
 * The sector, 0x3F000 to 0x3FFFF:
 * - it is the last one of a 256 KB part (the PB-03F-Kit's specification) and
 *   exists on a 512 KB one too; phy62xx_store_begin() asks the flash for its
 *   size and refuses a smaller one;
 * - the image is far below: header at 0x2000, segments from 0x5000 on, at
 *   most the 58 KB that fit in SRAM, so it ends before 0x14000;
 * - what the maker keeps for the chip is below it too, all in the first five
 *   sectors: the chip id at 0x800 and the MAC address at 0x900 (SDK flash.h),
 *   the retention flag at 0x181c (pwrmgr.h), the frequency offset and the
 *   crystal's capacitance at 0x1e08 and 0x1e0c, in older SDKs 0x4008 and
 *   0x400c (clock.h). The SDK gives the sector to its own settings store
 *   (osal_snv.c, 16 KB from 0x3C000), which this image does not have.
 *
 * Log: 1024 records of 4 bytes, the last good one counts. An erase comes once
 * in 1024 writes. Power lost in that erase loses the byte, never the image.
 *
 * Nothing blocks for the flash: the image runs from SRAM, so an erase goes on
 * beside the radio while the main loop polls.
 */

#ifndef PHY62XX_STORE_H_
#define PHY62XX_STORE_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PHY62XX_STORE_ADDR
#define PHY62XX_STORE_ADDR 0x3F000u
#endif

enum phy62xx_store_state {
	PHY62XX_STORE_IDLE = 0,
	PHY62XX_STORE_BUSY,
	PHY62XX_STORE_DONE,   /* the write was read back, once */
	PHY62XX_STORE_FAILED, /* once; the next write starts with an erase. After
			       * three in a row there is none until a reset */
};

/* At start, before the radio (about 10 ms): sets the flash controller up and
 * reads the log. True and the byte if there is one. */
bool phy62xx_store_begin(uint8_t *value);

/* Starts a write. False while one runs, or without a usable flash. */
bool phy62xx_store_write(uint8_t value);

/* From the main loop, with its millisecond clock. DONE and FAILED come once
 * per write. */
enum phy62xx_store_state phy62xx_store_poll(uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* PHY62XX_STORE_H_ */
