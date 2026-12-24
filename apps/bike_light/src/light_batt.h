/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_batt.h - page 1's battery level (Table 7-6: 1 new ... 5 critical)
 * from one lithium cell's voltage. Kernel-free. The steps are this project's
 * estimate for a 3.7 V cell under a small load, not a capacity measurement.
 * A better level than the one shown needs 50 mV more than its step, so a cell
 * on the edge does not change the page back and forth.
 */
#ifndef LIGHT_BATT_H_
#define LIGHT_BATT_H_

#include <stdint.h>

#define LIGHT_BATT_HYST_MV 50

/* `shown`: the level now, 0 none yet. */
static inline uint8_t light_batt_level(int32_t mv, uint8_t shown)
{
	static const uint16_t least_mv[4] = {4000u, 3800u, 3650u, 3500u};
	uint8_t level = 1u;

	while (level < 5u) {
		int32_t least = least_mv[level - 1u];

		if (level < shown) {
			least += LIGHT_BATT_HYST_MV;
		}
		if (mv >= least) {
			break;
		}
		level++;
	}
	return level;
}

#endif /* LIGHT_BATT_H_ */
