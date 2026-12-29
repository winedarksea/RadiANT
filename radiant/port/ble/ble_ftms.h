/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_ftms.h - the Fitness Machine Service over the small attribute server
 * (ble_att.h): what radiant_ble_ftms.c is over Zephyr's. It supplies these of
 * <radiant/radiant_ble_ftms.h>, for a machine that is an indoor bike and has one
 * client: radiant_ble_ftms_register(), _notify_data(), _session_changed() and
 * _notify_status().
 *
 * The FTMS profile (FTMP 6.1) wants an encrypted link for the Control Point. We do
 * not ask for one, on purpose: an app that never pairs keeps full control, also
 * where the link can be encrypted (ble_smp.h). See docs/ch572-ble-encryption.md,
 * "What it protects against".
 */

#ifndef BLE_FTMS_H_
#define BLE_FTMS_H_

#include <stdint.h>

#include "ble_att.h"

/* The service's attributes, for the product's table. */
#define BLE_FTMS_ATTRIBUTES                                       \
	BLE_ATT_SERVICE(0x1826u),                                 \
	BLE_ATT_CHAR(0x2ACCu, BLE_ATT_READ), /* Feature */        \
	BLE_ATT_CHAR(0x2AD2u, BLE_ATT_NOTIFY), /* Bike Data */    \
	BLE_ATT_CLIENT_CONFIG(BLE_ATT_NOTIFY),                    \
	BLE_ATT_CHAR(0x2AD3u, BLE_ATT_READ | BLE_ATT_NOTIFY), /* Training Status */ \
	BLE_ATT_CLIENT_CONFIG(BLE_ATT_READ | BLE_ATT_NOTIFY),     \
	BLE_ATT_CHAR(0x2AD6u, BLE_ATT_READ), /* Resistance Range */ \
	BLE_ATT_CHAR(0x2AD8u, BLE_ATT_READ), /* Power Range */    \
	BLE_ATT_CHAR(0x2AD9u, BLE_ATT_WRITE | BLE_ATT_INDICATE), /* Control Point */ \
	BLE_ATT_CLIENT_CONFIG(BLE_ATT_WRITE | BLE_ATT_INDICATE),  \
	BLE_ATT_CHAR(0x2ADAu, BLE_ATT_NOTIFY), /* Machine Status */ \
	BLE_ATT_CLIENT_CONFIG(BLE_ATT_NOTIFY)

/* The product's hooks (struct ble_att_server) pass these on. */
uint8_t ble_ftms_read(uint16_t uuid, uint8_t *out);
uint8_t ble_ftms_write(uint16_t uuid, const uint8_t *v, uint8_t len);
uint8_t ble_ftms_indication(uint16_t *uuid, uint8_t *out);
uint8_t ble_ftms_notification(uint16_t *uuid, uint8_t *out);
void ble_ftms_closed(void);

/* From the main loop: runs the request that waits, if there is one, against the
 * machine. */
void ble_ftms_poll(uint32_t now_ms);

#endif /* BLE_FTMS_H_ */
