/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_central.h - a minimal BLE central for fitness sensors
 * (CONFIG_RADIANT_BLE_CENTRAL).
 *
 * A REPLACEABLE REFERENCE. The reusable piece is radiant_ble_source.h, which
 * any central can feed; this file is a thin example of one, built on stock
 * Zephyr host APIs only (no NCS bt_scan, gatt_dm or hrs_client):
 *
 *   - NO CONTINUOUS SCAN. A new sensor is found only inside a pairing window
 *     (radiant_ble_central_pair_window_open()): a bounded bt_le_scan_start()
 *     whose results are matched with bt_data_parse() on the Heart Rate
 *     (0x180D), Cycling Power (0x1818) or CSC (0x1816) service UUID, then
 *     bt_conn_le_create(). The scan stops when the window closes or every
 *     peer slot is taken.
 *   - BONDED SENSORS RECONNECT IN THE CONTROLLER. Every bond is on the filter
 *     accept list and bt_conn_le_create_auto() runs while at least one
 *     bonded sensor is disconnected and a slot is free; it stops otherwise,
 *     so a full house costs no scanning at all.
 *   - SUBSCRIBING. bt_gatt_discover() finds the measurement characteristics
 *     (0x2A37, 0x2A63, 0x2A5B), BT_GATT_AUTO_DISCOVER_CCC finds each CCC, and
 *     bt_gatt_subscribe() subscribes. For a bonded peer the host keeps the
 *     subscriptions across a disconnect and BT_GATT_AUTO_RESUBSCRIBE rewrites
 *     the CCCs when the link is encrypted again, so a reconnect does no
 *     discovery. (BT_GATT_AUTO_SEC_REQ is the PERIPHERAL role's option; as a
 *     central this file asks for encryption itself, bt_conn_set_security()
 *     on every connection, which re-encrypts a bond and bonds a new peer
 *     Just Works.)
 *   - Each subscribed characteristic is a radiant_ble_source (attached on
 *     subscribe, detached on disconnect, forgotten when its bond is deleted)
 *     and every notification goes to radiant_ble_source_on_notify().
 *   - Once subscribed the connection interval moves to
 *     CONFIG_RADIANT_BLE_CENTRAL_CONN_INTERVAL_UNITS (1 s, latency 0).
 *
 * LIMITS, deliberately: one ATT procedure per peer at a time; bonds are
 * capped by the peer slots (CONFIG_BT_MAX_PAIRED <= MAX_PEERS, asserted at
 * build time), and a pairing window with every slot bonded finds nothing
 * until radiant_ble_central_forget_all(); a sensor that refuses to bond
 * stays connected and streams, but reconnects only through a new pairing
 * window. RSC is not subscribed (radiant_ble_source has no RSC mapping).
 *
 * Every function runs in thread context. The application calls bt_enable()
 * and settings_load() (bonds) before radiant_ble_central_init().
 */

#ifndef RADIANT_BLE_CENTRAL_H_
#define RADIANT_BLE_CENTRAL_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the connection callbacks, puts every bond on the accept list and
 * starts the bonded reconnect if there is any bond. 0 or a negative errno. */
int radiant_ble_central_init(void);

/* Open (or extend) the pairing window for `seconds` (1..600): scan for a new
 * sensor while it is open and a slot is free. -EINVAL out of range,
 * -ENOSPC when every slot already holds a bonded sensor. */
int radiant_ble_central_pair_window_open(uint32_t seconds);

/* Close the pairing window now (stop scanning). */
void radiant_ble_central_pair_window_close(void);

/* Sensors connected now. */
uint32_t radiant_ble_central_connected(void);

/* Delete every bond, drop the accept list and forget every source
 * (disconnecting connected sensors). 0 or a negative errno. */
int radiant_ble_central_forget_all(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_CENTRAL_H_ */
