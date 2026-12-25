/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The coded PHY beside CONFIG_RADIANT_NRF_TX_BLE_1MBIT: the option changes
 * 1 Mbit/s transmits only, so a coded transmit keeps Ble_LR125Kbit.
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

ZTEST(radiant_backend_lr_coded, test_the_coded_phy_is_unaffected)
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
	zassert_equal((uint32_t)NRF_RADIO_MODE_BLE_LR125KBIT, fake_radio_regs.MODE);
}
