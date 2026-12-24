/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_ref.h - the BLE reference frame of spectrum_tx, for the nRF sample and
 * the PHY62xx image (port/phy62xx/spectrum_tx).
 *
 * Provenance: clean-room, from the Bluetooth Core Specification, Vol 6 Part B
 * (2.1.2 the advertising access address, 1.4.1 the channel index, 3.2 data
 * whitening, 2.3 the advertising PDU header).
 *
 * What a BLE advertiser puts on the air, as near as the radio HAL allows, from
 * the same radio and at the same place as the ANT frames it is compared with:
 *
 *   preamble (1) | access address 0x8E89BED6 (4) | 11 whitened bytes | CRC (2)
 *
 * 18 bytes, as an ANT broadcast (1 + 5 + 10 + 2), so both have the same
 * airtime. The 11 bytes are an ADV_NONCONN_IND header and nine pseudo-random
 * bytes, whitened for the channel. NOT a valid BLE packet: the CRC is the
 * HAL's 16-bit one where BLE has 24 bits, so every BLE receiver drops it.
 */

#ifndef SPECTRUM_TX_BLE_REF_H_
#define SPECTRUM_TX_BLE_REF_H_

#include <stdint.h>

#include <radiant/radiant_radio_hal.h>

#define BLE_REF_ADDR_LEN 4u
#define BLE_REF_BODY_LEN 11u
#define BLE_REF_RAND_LEN 9u

static const struct radiant_pkt_format ble_ref_fmt = {
	.phy = RADIANT_PHY_1M_GFSK,
	.addr_len = BLE_REF_ADDR_LEN,
	.len_mode = RADIANT_LEN_FIXED,
	.body_len = BLE_REF_BODY_LEN,
	.max_body_len = BLE_REF_BODY_LEN,
	.crc = {
		.width_bits = 16u,
		.poly = 0x1021u,
		.init = 0xFFFFu,
		.cover_addr = true,
	},
};

/* BLE sends each byte lowest bit first, the HAL highest bit first. */
static inline uint8_t ble_ref_rev8(uint8_t b)
{
	b = (uint8_t)(((b & 0xF0u) >> 4) | ((b & 0x0Fu) << 4));
	b = (uint8_t)(((b & 0xCCu) >> 2) | ((b & 0x33u) << 2));
	return (uint8_t)(((b & 0xAAu) >> 1) | ((b & 0x55u) << 1));
}

/* The channel index of 2400 + rf MHz, rf 2..80. An odd rf is between two BLE
 * channels and takes the lower one's. */
static inline uint8_t ble_ref_channel(uint8_t rf)
{
	uint8_t k = (uint8_t)((rf - 2u) / 2u); /* 0..39, from 2402 MHz up */

	if (k == 0u) {
		return 37u;
	}
	if (k == 12u) {
		return 38u;
	}
	if (k == 39u) {
		return 39u;
	}
	return (uint8_t)(k < 12u ? k - 1u : k - 2u);
}

/* Data whitening, x^7 + x^4 + 1, position 0 set to 1 and positions 1..6 to the
 * channel index, highest bit first. Bytes in BLE's order (lowest bit first). */
static inline void ble_ref_whiten(uint8_t *p, uint32_t n, uint8_t channel)
{
	uint8_t lfsr = (uint8_t)(ble_ref_rev8(channel) | 2u);

	for (; n > 0u; n--, p++) {
		for (uint8_t m = 1u; m != 0u; m = (uint8_t)(m << 1)) {
			if ((lfsr & 0x80u) != 0u) {
				lfsr ^= 0x11u;
				*p ^= m;
			}
			lfsr = (uint8_t)(lfsr << 1);
		}
	}
}

/* Address and body in the HAL's order, from nine fresh random bytes. */
static inline void ble_ref_build(uint8_t rf, const uint8_t rand[BLE_REF_RAND_LEN],
				 uint8_t addr[BLE_REF_ADDR_LEN], uint8_t body[BLE_REF_BODY_LEN])
{
	static const uint8_t aa[BLE_REF_ADDR_LEN] = {0xD6u, 0xBEu, 0x89u, 0x8Eu};

	for (uint32_t i = 0u; i < BLE_REF_ADDR_LEN; i++) {
		addr[i] = ble_ref_rev8(aa[i]);
	}
	body[0] = 0x42u; /* ADV_NONCONN_IND, random address */
	body[1] = BLE_REF_RAND_LEN;
	for (uint32_t i = 0u; i < BLE_REF_RAND_LEN; i++) {
		body[2u + i] = rand[i];
	}
	ble_ref_whiten(body, BLE_REF_BODY_LEN, ble_ref_channel(rf));
	for (uint32_t i = 0u; i < BLE_REF_BODY_LEN; i++) {
		body[i] = ble_ref_rev8(body[i]);
	}
}

#endif /* SPECTRUM_TX_BLE_REF_H_ */
