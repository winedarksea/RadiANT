/* SPDX-License-Identifier: Apache-2.0 */
/*
 * CONFIG_RADIANT_NRF_TX_BLE_1MBIT: a 1 Mbit/s transmit writes Ble_1Mbit and
 * every receive writes Nrf_1Mbit. The risk is a leak between directions: a
 * receiver left in Ble_1Mbit still hears frames, so nothing else would notice.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include <nrfx.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_frame.h>

#include "backend_probe.h"

#define RF_ANT 57u

static struct radiant_rx_filter filt;
static uint8_t tx_body[RADIANT_RADIO_BODY_MAX];

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	backend_reset();
	memset(&filt, 0, sizeof(filt));
	memset(tx_body, 0, sizeof(tx_body));
	filt.addr_len = 5u;
	filt.addr[0] = 0x30u;
	filt.addr[4] = 0x03u;
}

ZTEST_SUITE(radiant_backend_ble_1mbit, NULL, NULL, before, NULL, NULL);

static void rx_req(struct radiant_rx_req *req)
{
	memset(req, 0, sizeof(*req));
	req->fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	req->rf_index = RF_ANT;
	req->filters = &filt;
	req->n_filters = 1u;
	req->t_open = radiant_radio_now() + 10000u;
	req->t_close = req->t_open + 1000u;
}

static void tx_req(struct radiant_tx_req *req)
{
	memset(req, 0, sizeof(*req));
	req->fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	req->rf_index = RF_ANT;
	req->addr_len = req->fmt->addr_len;
	memcpy(req->addr, filt.addr, sizeof(req->addr));
	req->body = tx_body;
	req->body_len = req->fmt->body_len;
	req->t_sync_at = radiant_radio_now() + 10000u;
}

ZTEST(radiant_backend_ble_1mbit, test_a_transmit_uses_ble_and_a_receive_does_not)
{
	struct radiant_rx_req rx;
	struct radiant_tx_req tx;

	/* Twice: the second pass takes the format from the memo. */
	for (int pass = 0; pass < 2; pass++) {
		uint32_t pcnf1;

		tx_req(&tx);
		zassert_equal(RADIANT_RADIO_OK_RC, backend_tx(&tx));
		zassert_equal((uint32_t)NRF_RADIO_MODE_BLE_1MBIT, fake_radio_regs.MODE,
			      "pass %d: the transmit did not use BLE's mode", pass);
		pcnf1 = fake_radio_regs.PCNF1;

		rx_req(&rx);
		zassert_equal(RADIANT_RADIO_OK_RC, backend_rx(&rx));
		zassert_equal((uint32_t)NRF_RADIO_MODE_NRF_1MBIT, fake_radio_regs.MODE,
			      "pass %d: the receive kept the transmit's mode", pass);
		zassert_equal(pcnf1, fake_radio_regs.PCNF1,
			      "pass %d: the packet layout differs", pass);
	}
}

/* Under MPSL the transmit is programmed later, from the staged copy. */
ZTEST(radiant_backend_ble_1mbit, test_a_staged_transmit_uses_ble)
{
	uint32_t op;

	backend_arm_ready();
	fake_radio_regs.MODE = (uint32_t)NRF_RADIO_MODE_NRF_1MBIT;
	zassert_equal(RADIANT_RADIO_OK_RC,
		      backend_tx_staged(radiant_radio_now() + 10000u, &op));
	zassert_equal(RADIANT_RADIO_OK_RC, backend_grant_staged());
	zassert_equal((uint32_t)NRF_RADIO_MODE_BLE_1MBIT, fake_radio_regs.MODE);
}

ZTEST(radiant_backend_ble_1mbit, test_the_coded_phy_is_unaffected)
{
	struct radiant_tx_req tx;

	tx_req(&tx);
	tx.fmt = radiant_frame_format(RADIANT_FRAME_CFG_LR);
	tx.addr_len = tx.fmt->addr_len;
	tx.body_len = 12u;
	tx_body[tx.fmt->len_offset] = (uint8_t)(tx.body_len - (uint8_t)tx.fmt->len_bias);
	zassert_equal(RADIANT_RADIO_OK_RC, backend_tx(&tx));
	zassert_equal((uint32_t)NRF_RADIO_MODE_BLE_LR125KBIT, fake_radio_regs.MODE);
}
