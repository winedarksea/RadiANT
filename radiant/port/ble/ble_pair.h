/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_pair.h - a pairing button, with BLE_PAIR_BUTTON: ble_smp.c then takes a
 * pairing only for a while after the button was held. A client that is stored
 * needs no button to connect and encrypt. It does to pair again, since anyone can
 * claim its address.
 *
 * The times are those of docs/radiant-dual-radio.md 5.5, as in apps/equipment:
 * a hold of 3 s opens the window for 60 s, or until one client has paired. A hold
 * while it is open does not make it longer. A button that is down at the start,
 * or stuck, does nothing until it was seen up.
 *
 * It does not keep a client that never pairs from connecting.
 */

#ifndef BLE_PAIR_H_
#define BLE_PAIR_H_

#include <stdbool.h>
#include <stdint.h>

#define BLE_PAIR_HOLD_MS 3000u
#define BLE_PAIR_WINDOW_MS 60000u

/* Closed, and the button not seen up yet. */
void ble_pair_begin(void);
/* A look at the button, in every pass of the main loop. */
void ble_pair_button(uint32_t now_ms, bool down);
/* A pairing may begin. One that has begun may end after the window. */
bool ble_pair_open(void);
/* One client has paired. */
void ble_pair_done(void);

#endif /* BLE_PAIR_H_ */
