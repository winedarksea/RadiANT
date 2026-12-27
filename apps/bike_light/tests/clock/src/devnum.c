/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_devnum.h.
 *
 * Covers: fixed ids give fixed numbers, for ever (a light in use is paired by
 * its number); no id gives 0 or a number that is hard to receive; every
 * 16-bit value of an id has a number of its own but for the few that move on,
 * at most five to one; an odd last byte and a missing id are safe.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "light_devnum.h"

ZTEST(light_devnum, test_fixed_numbers)
{
	static const uint8_t nrf[8] = {0xA1, 0x07, 0x5C, 0x3E, 0x42, 0x99, 0x0D, 0xF0};
	static const uint8_t mac[6] = {0x34, 0x12, 0x00, 0x3B, 0x26, 0x38};
	static const uint8_t hard[2] = {0x54, 0xD3}; /* 54100 */
	static const uint8_t zero[8] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};

	zassert_equal(light_devnum(nrf, sizeof(nrf)), 20658u);
	zassert_equal(light_devnum(mac, sizeof(mac)), 4370u);
	zassert_equal(light_devnum(hard, sizeof(hard)), 29067u, "moved on");
	/* XORs to 0, "any light" to a receiver. */
	zassert_equal(light_devnum(zero, sizeof(zero)), 40503u);
}

ZTEST(light_devnum, test_no_id)
{
	static const uint8_t id[3] = {0x34, 0x12, 0xFF};

	zassert_equal(light_devnum(id, 0), 40503u);
	zassert_equal(light_devnum(id, -134), 40503u, "an error from hwinfo");
	zassert_equal(light_devnum(id, 3), light_devnum(id, 2), "whole words only");
}

/* Every value a 16-bit word can have. Steps of 1 in place of
 * LIGHT_DEVNUM_STEP would put 258 of them on one number. */
ZTEST(light_devnum, test_every_value)
{
	static uint8_t lights[65536];
	uint32_t numbers = 0u;

	memset(lights, 0, sizeof(lights));
	for (uint32_t v = 0u; v <= 0xFFFFu; v++) {
		uint8_t id[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
		uint16_t n = light_devnum(id, 2);

		zassert_not_equal(n, 0u);
		zassert_true(radiant_channel_id_alt_run(radiant_net_addr_ant_plus, n, 0x23u) < 8u,
			     "%u is hard to receive", n);
		zassert_true(radiant_channel_id_alt_run(radiant_net_addr_ant_plus, n, 0x24u) < 8u,
			     "%u is hard to receive on the shared channel", n);
		numbers += lights[n] == 0u ? 1u : 0u;
		lights[n]++;
		zassert_true(lights[n] <= 5u, "%u ids on %u", lights[n], n);
	}
	zassert_equal(numbers, 55442u, "%u", numbers);
}

ZTEST_SUITE(light_devnum, NULL, NULL, NULL, NULL, NULL);
