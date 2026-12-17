/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_radio_nrf_die_temp_c() returns centi-degrees. On nRF52840 and
 * nRF52833 it also picks the RSSI correction band, so a wrong scale shifts
 * every reported RSSI without failing anything else.
 */

#include <zephyr/ztest.h>

#include <nrfx.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_radio_nrf_diag.h>

#include "backend_probe.h"

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	backend_reset();
}

ZTEST_SUITE(radiant_backend_die_temp, NULL, NULL, before, NULL, NULL);

/* TEMP counts 0.25 degC steps, two's complement. */
ZTEST(radiant_backend_die_temp, test_quarter_degrees_become_centi_degrees)
{
	static const struct {
		int32_t temp;
		int16_t centi_c;
	} rows[] = {
		{ 0, 0 },      { 1, 25 },       { -1, -25 },
		{ 93, 2325 },  { -160, -4000 }, { 420, 10500 },
	};
	int16_t centi_c;

	for (size_t i = 0; i < ARRAY_SIZE(rows); i++) {
		NRF_TEMP->TEMP = rows[i].temp;
		zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_nrf_die_temp_c(&centi_c));
		zassert_equal(rows[i].centi_c, centi_c, "TEMP %d read as %d, not %d",
			      (int)rows[i].temp, centi_c, rows[i].centi_c);
	}
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_radio_nrf_die_temp_c(NULL));
}
