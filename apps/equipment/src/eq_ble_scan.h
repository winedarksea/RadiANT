/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The scan for bonded BLE remotes (eq_ble_remote.c), in 0.625 ms. A header of its own, as
 * apps/remote/tests/ble_thread holds the lever's advertising interval against it.
 *
 * Provenance: this project's own specification (docs/radiant-dual-radio.md 5.4).
 */
#ifndef EQ_BLE_SCAN_H_
#define EQ_BLE_SCAN_H_

#define SCAN_INTERVAL  800u   /* 500 ms */
/* 31.25 ms. The lever advertises every 20 ms, to which the link layer adds up to 10
 * (apps/remote main_ble.c, RM_ADV_INTERVAL), and a packet with its answer takes about
 * 0.65 ms: one fits in every window the scanner gets whole. About 0.6 ms to spare. */
#define SCAN_WINDOW    50u

#endif /* EQ_BLE_SCAN_H_ */
