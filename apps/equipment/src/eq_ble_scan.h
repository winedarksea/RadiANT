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
/* 7.5 ms. The lever sends directed advertising at high duty for the first 1.28 s, at least
 * every 3.75 ms (apps/remote main_ble.c, advertise()), and a packet with its answer takes
 * about 0.65 ms: one, mostly two, in every window that the scanner gets whole. A lever that
 * only advertises undirected (its firmware is older) is found after several windows. */
#define SCAN_WINDOW    12u

#endif /* EQ_BLE_SCAN_H_ */
