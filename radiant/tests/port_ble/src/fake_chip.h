/* SPDX-License-Identifier: Apache-2.0 */
/* What a chip supplies for pairing (ble_smp.h, ble_rand.h), and its faults. */

#ifndef FAKE_CHIP_H_
#define FAKE_CHIP_H_

#include <stdbool.h>
#include <stdint.h>

#include "ble_smp.h"

extern struct fake_chip {
	bool busy;        /* no time for anything */
	bool busy_often;  /* at random */
	bool lent;
	unsigned int loans;
	bool no_pool, no_room, save_fails;
	unsigned int saves;
	struct ble_bond bond[BLE_BONDS];
	bool have[BLE_BONDS];
	/* The noise: a counter's scrambled value, or what is asked for here. */
	enum { NOISE_GOOD, NOISE_STUCK, NOISE_STOPPED, NOISE_BIASED } noise;
	uint32_t noise_at;
} fake_chip;

/* No bonds, no faults, a generator that has begun, the same each time. */
void fake_chip_reset(void);
unsigned int fake_chip_bonds(void);

#endif /* FAKE_CHIP_H_ */
