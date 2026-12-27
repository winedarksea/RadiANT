/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The coded PHY beside CONFIG_RADIANT_NRF_TX_BLE_1MBIT: the option changes
 * 1 Mbit/s transmits only, so a coded transmit keeps Ble_LR125Kbit. And the
 * nRF52840 erratum 191 workaround, which follows the mode.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include <nrfx.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_frame.h>

#include "backend_probe.h"

static uint8_t tx_body[RADIANT_RADIO_BODY_MAX];

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	backend_reset();
	memset(tx_body, 0, sizeof(tx_body));
}

ZTEST_SUITE(radiant_backend_lr_coded, NULL, NULL, before, NULL, NULL);

static void coded_tx(void)
{
	struct radiant_tx_req tx;

	memset(&tx, 0, sizeof(tx));
	tx.fmt = radiant_frame_format(RADIANT_FRAME_CFG_LR);
	tx.rf_index = 57u;
	tx.addr_len = tx.fmt->addr_len;
	tx.addr[0] = 0x30u;
	tx.addr[4] = 0x03u;
	tx.body = tx_body;
	tx.body_len = 12u;
	tx.t_sync_at = radiant_radio_now() + 10000u;
	tx_body[tx.fmt->len_offset] = (uint8_t)(tx.body_len - (uint8_t)tx.fmt->len_bias);
	zassert_equal(RADIANT_RADIO_OK_RC, backend_tx(&tx));
}

ZTEST(radiant_backend_lr_coded, test_the_coded_phy_is_unaffected)
{
	coded_tx();
	zassert_equal((uint32_t)NRF_RADIO_MODE_BLE_LR125KBIT, fake_radio_regs.MODE);
}

/* Erratum 191: bit 31 and 196 in bits 15:8, the other bits kept. */
#define E191_RESET 0x12345678u
#define E191_CODED 0x9234C478u
#define E191_AFTER 0x1234C478u   /* bit 31 clear again, as Nordic's text has it */

static void one_m_tx(void)
{
	struct radiant_tx_req tx;

	memset(&tx, 0, sizeof(tx));
	tx.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	tx.rf_index = 57u;
	tx.addr_len = tx.fmt->addr_len;
	tx.body = tx_body;
	tx.body_len = tx.fmt->body_len;
	tx.t_sync_at = radiant_radio_now() + 10000u;
	zassert_equal(RADIANT_RADIO_OK_RC, backend_tx(&tx));
}

ZTEST(radiant_backend_lr_coded, test_errata_191_follows_the_mode)
{
	backend_errata_191_set(true, E191_RESET);
	one_m_tx();
	zassert_equal(E191_RESET, backend_errata_191_reg());
	coded_tx();
	zassert_equal(E191_CODED, backend_errata_191_reg());
	one_m_tx();
	zassert_equal(E191_AFTER, backend_errata_191_reg());

	/* An energy-detect sweep sets the 1 M mode itself. */
	coded_tx();
	backend_program_ed();
	zassert_equal(E191_AFTER, backend_errata_191_reg());
}

ZTEST(radiant_backend_lr_coded, test_errata_191_is_undone_before_the_radio_goes_back)
{
	backend_errata_191_set(true, E191_RESET);
	coded_tx();
	backend_grant_end();
	zassert_equal(E191_AFTER, backend_errata_191_reg());
}

ZTEST(radiant_backend_lr_coded, test_errata_191_leaves_another_chip_alone)
{
	backend_errata_191_set(false, E191_RESET);
	coded_tx();
	one_m_tx();
	backend_grant_end();
	zassert_equal(E191_RESET, backend_errata_191_reg());
}
