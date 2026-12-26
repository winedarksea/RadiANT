/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_rand.h - random numbers for pairing and for a link's key, from a chip's
 * raw noise: health tests, conditioning by CMAC, and a generator that forgets.
 * After NIST SP 800-90B and 90A in spirit; it is not a certified generator.
 *
 * The state is 16 bytes. It is made at the start from BLE_RAND_START samples and
 * renewed with BLE_RAND_MORE at each pairing. A health test that fails turns it
 * off until the next start: no pairing then, and no encryption.
 */

#ifndef BLE_RAND_H_
#define BLE_RAND_H_

#include <stdbool.h>
#include <stdint.h>

#include "ble_crypto.h"

/* The health tests assume half a bit in a sample of 8 bits. So 512 bits go into
 * the state at the start, and 256 more at each pairing. What the chip's source was
 * measured to have must be well above that. */
#define BLE_RAND_START 1024u
#define BLE_RAND_MORE 512u /* one window of the adaptive proportion test */
#define BLE_RAND_CHUNK 8u  /* samples at a time */

/* ── The chip supplies ─────────────────────────────────────────────────── */

/* n raw samples, untouched. False: the source has stopped. */
bool ble_chip_noise(uint8_t *out, uint8_t n);

/* ── ──────────────────────────────────────────────────────────────────── */

/* The collecting of samples, while it lasts. */
struct ble_rand_in {
	struct ble_cmac mac;
	uint16_t n;    /* so far */
	uint16_t same; /* of this window, as many as its first */
	uint8_t first;
	uint8_t last, run; /* the same one again and again */
};

/* At the start, before the radio: 40 to 70 ms. False: it does not work. */
bool ble_rand_begin(void);
bool ble_rand_ok(void);

/* More noise into the state. ble_rand_more() takes BLE_RAND_CHUNK samples; true
 * when it is over: enough of them are in, or a test failed. */
void ble_rand_open(struct ble_rand_in *in);
bool ble_rand_more(struct ble_rand_in *in);

/* 16 bytes for each of `blocks`; at least 1. The state moves on, and nothing it
 * gave before follows from it. False: there are none, and out is zeros. */
bool ble_rand(uint8_t *out, uint8_t blocks);

#endif /* BLE_RAND_H_ */
