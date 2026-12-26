/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_link.h - what a chip supplies for BLE beside RadiANT, one radio: it
 * advertises, answers scans, and keeps ble_conn.h's connection, in the gaps
 * between RadiANT's operations. ble_att_init() comes first.
 */

#ifndef BLE_LINK_H_
#define BLE_LINK_H_

#include <stdbool.h>
#include <stdint.h>

#define BLE_LINK_AD_MAX 26u

/* A random static address, lowest byte first: the top two bits of addr[5] are
 * 1. The advertising data and the scan answer's, at most BLE_LINK_AD_MAX each. */
#ifdef BLE_SECURITY
/* The product writes them, each time the link needs them: none keeps a copy. They
 * return the length. */
uint8_t ble_link_adv(uint8_t *out);
uint8_t ble_link_scan(uint8_t *out);
void ble_link_init(const uint8_t addr[6]);
#else
void ble_link_init(const uint8_t addr[6], const uint8_t *adv, uint8_t adv_len,
		   const uint8_t *scan, uint8_t scan_len);
#endif
/* Every time round the main loop. */
void ble_link_poll(void);

#endif /* BLE_LINK_H_ */
