/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_noise.c - port/ble/ble_rand.h's noise on the CH572: the chip's low-speed
 * RC oscillator (about 32.7 kHz) timed by the crystal. A sample is the low byte
 * of the CPU cycles from one rising edge to the next, some 3060 of them.
 *
 * The datasheet names no random number generator. How much this gives, and how
 * that was measured: docs/ch572-ble-encryption.md.
 */

#include "CH57x_common.h"

#include "ble_rand.h"

#define PATIENCE 5000u /* looks, at 7 cycles or more: over a period */

/* False: no edge came. The loops are short because their length is the step in
 * which time is measured, and most of the jitter lies within a few steps. */
static bool edge(uint32_t *at)
{
	uint32_t left = PATIENCE;

	while ((R8_LSI_CONFIG & RB_LSI_CLK_PIN) != 0u && --left != 0u) {
	}
	while ((R8_LSI_CONFIG & RB_LSI_CLK_PIN) == 0u && --left != 0u) {
	}
	*at = SysTick->CNT;
	return left != 0u;
}

bool ble_chip_noise(uint8_t *out, uint8_t n)
{
	uint32_t last, t;

	if (!edge(&last)) {
		return false;
	}
	while (n-- != 0u) {
		if (!edge(&t)) {
			return false;
		}
		*out++ = (uint8_t)(t - last);
		last = t;
	}
	return true;
}
