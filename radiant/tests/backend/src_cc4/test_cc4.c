/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The nRF backend on a four-channel TIMER (nRF52805/810), where CC_TXSTART is
 * CC_START. The compare no longer says which direction starts, so the enabled
 * PPI connection must: exactly one of the two, in every order of operations.
 * Also the filter sets nRF52832 erratum 143 cares about.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include <nrfx.h>
#include <radiant/radiant_radio_hal.h>

#include "backend_probe.h"

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	backend_reset();
	backend_cc4_ready(true);
}

ZTEST_SUITE(radiant_backend_cc4, NULL, NULL, before, NULL, NULL);

ZTEST(radiant_backend_cc4, test_the_two_starts_share_a_compare)
{
	zassert_true(backend_starts_share_a_compare(),
		     "this scenario must build the four-channel layout");
}

ZTEST(radiant_backend_cc4, test_tx_after_rx_starts_only_the_transmitter)
{
	uint32_t op;
	uint32_t rx_start;

	zassert_equal(RADIANT_RADIO_OK_RC, backend_rx_live(&op));
	zassert_true(backend_rx_conn_live(), NULL);
	zassert_false(backend_tx_conn_live(), "a receive would also start the transmitter");
	rx_start = backend_start_compare();

	backend_window_close();
	zassert_false(backend_rx_conn_live(), "the receive start outlived its window");
	backend_dispatch();

	zassert_equal(RADIANT_RADIO_OK_RC, backend_program_tx(500u, 10u));
	zassert_true(backend_tx_conn_live(), NULL);
	zassert_false(backend_rx_conn_live(), "a transmit would also start the receiver");
	zassert_not_equal(rx_start, backend_start_compare(),
			  "the transmit kept the receive's start");
}

ZTEST(radiant_backend_cc4, test_rx_after_tx_starts_only_the_receiver)
{
	uint32_t op;

	zassert_equal(RADIANT_RADIO_OK_RC, backend_tx_live(backend_now() + 2000u, &op));
	zassert_true(backend_tx_conn_live(), NULL);
	zassert_false(backend_rx_conn_live(), NULL);

	backend_tx_end();
	backend_window_close();
	backend_dispatch();
	zassert_false(backend_tx_conn_live(), "the transmit start outlived its frame");

	zassert_equal(RADIANT_RADIO_OK_RC, backend_program_rx_at(500u, 10u));
	zassert_true(backend_rx_conn_live(), NULL);
	zassert_false(backend_tx_conn_live(), "a receive would also start the transmitter");
}

/* A compare fired by the previous direction leaves its event set. It must not
 * make a late start in the other direction look like one that fired. */
ZTEST(radiant_backend_cc4, test_a_late_tx_after_a_fired_rx_start_is_etime)
{
	fake_hw.tev[1] = true;
	zassert_equal(RADIANT_RADIO_ETIME, backend_program_tx(20u, 10u));
	zassert_false(backend_tx_conn_live(), NULL);
	zassert_false(backend_rx_conn_live(), NULL);
}

ZTEST(radiant_backend_cc4, test_a_late_rx_after_a_fired_tx_start_is_etime)
{
	fake_hw.tev[1] = true;
	zassert_equal(RADIANT_RADIO_ETIME, backend_program_rx_at(20u, 10u));
	zassert_false(backend_rx_conn_live(), NULL);
	zassert_false(backend_tx_conn_live(), NULL);
}

/* A receive reads the counter once more than a transmit (its close), hence +35. */
ZTEST(radiant_backend_cc4, test_a_compare_passed_after_its_write_is_live_both_ways)
{
	zassert_equal(RADIANT_RADIO_OK_RC, backend_program_rx_at(35u, 10u));
	zassert_true(backend_rx_conn_live(), NULL);
	backend_reset();
	backend_cc4_ready(true);
	zassert_equal(RADIANT_RADIO_OK_RC, backend_program_tx(25u, 10u));
	zassert_true(backend_tx_conn_live(), NULL);
}

/* ---- Erratum 143: logical 0 sharing a prefix and upper base bytes ---- */

static struct radiant_rx_filter f[8];
static uint8_t slot[8];

static void addr(uint8_t i, uint8_t net, uint8_t dnl, uint8_t type)
{
	const uint8_t a[5] = { net, 0xC5u, dnl, 0x33u, type };

	memset(&f[i], 0, sizeof(f[i]));
	f[i].addr_len = 5u;
	memcpy(f[i].addr, a, sizeof(a));
}

/* Nordic's condition as documented, over the registers as written; enabled or not. */
static bool meets_143(uint32_t base_mask)
{
	const uint8_t ap0 = (uint8_t)fake_radio_regs.PREFIX0;

	if (((fake_radio_regs.BASE0 ^ fake_radio_regs.BASE1) & base_mask) != 0u) {
		return false;
	}
	for (uint8_t i = 1u; i < 8u; i++) {
		const uint32_t reg = (i < 4u) ? fake_radio_regs.PREFIX0
					      : fake_radio_regs.PREFIX1;

		if ((uint8_t)(reg >> (8u * (i & 3u))) == ap0) {
			return true;
		}
	}
	return false;
}

ZTEST(radiant_backend_cc4, test_143_two_sensors_of_one_type_are_clear)
{
	addr(0u, 0xA6u, 0x01u, 0x78u);
	addr(1u, 0xA6u, 0x02u, 0x78u);
	zassert_equal(RADIANT_RADIO_OK_RC, backend_filters(f, 2u, 5u, slot));
	zassert_false(meets_143(0xFFFF0000u), NULL);
	zassert_equal(1u, backend_errata_reg(), "sensitivity given up for nothing");
}

/* Type 0 packs to prefix 0, which disabled logical addresses used to hold. */
ZTEST(radiant_backend_cc4, test_143_disabled_addresses_do_not_collide)
{
	addr(0u, 0xA6u, 0x01u, 0x78u);
	addr(1u, 0x5Bu, 0x01u, 0x00u);
	zassert_equal(RADIANT_RADIO_OK_RC, backend_filters(f, 2u, 5u, slot));
	zassert_false(meets_143(0xFFFF0000u), NULL);
	zassert_equal(1u, backend_errata_reg(), NULL);
}

ZTEST(radiant_backend_cc4, test_143_eight_short_matches_leave_logical_0_alone)
{
	for (uint8_t i = 0u; i < 8u; i++) {
		addr(i, 0xA6u, i, 0x78u);
	}
	zassert_equal(RADIANT_RADIO_OK_RC, backend_filters(f, 8u, 2u, slot));
	zassert_equal(0u, fake_radio_regs.RXADDRESSES & 1u, "logical 0 is in use");
	zassert_false(meets_143(0xFF000000u), NULL);
	zassert_equal(1u, backend_errata_reg(), NULL);
}

ZTEST(radiant_backend_cc4, test_143_eight_distinct_prefixes_all_match)
{
	for (uint8_t i = 0u; i < 8u; i++) {
		addr(i, 0xA6u, 0x01u, (uint8_t)(0x70u + i));
	}
	zassert_equal(RADIANT_RADIO_OK_RC, backend_filters(f, 8u, 5u, slot));
	zassert_equal(0xFFu, fake_radio_regs.RXADDRESSES, NULL);
	zassert_false(meets_143(0xFFFF0000u), NULL);
	zassert_equal(7u, slot[0], NULL);
}

/* One device number and type on two networks: unavoidable, so the workaround. */
ZTEST(radiant_backend_cc4, test_143_unavoidable_collision_applies_the_workaround)
{
	addr(0u, 0xA6u, 0x01u, 0x78u);
	addr(1u, 0x5Bu, 0x01u, 0x78u);
	zassert_equal(RADIANT_RADIO_OK_RC, backend_filters(f, 2u, 5u, slot));
	zassert_true(meets_143(0xFFFF0000u), NULL);
	zassert_equal(0x01000000u, backend_errata_reg(), NULL);

	backend_reset();
	backend_cc4_ready(false);
	zassert_equal(RADIANT_RADIO_OK_RC, backend_filters(f, 2u, 5u, slot));
	zassert_equal(1u, backend_errata_reg(), "a chip without 143 gave up sensitivity");
}
