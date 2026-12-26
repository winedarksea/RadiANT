/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_pair.h - a pairing button and its light, with BLE_PAIR_BUTTON: ble_smp.c then
 * takes a pairing only for a while after the button was held. A client that is
 * stored needs no button to connect and encrypt. It does to pair again, since
 * anyone can claim its address.
 *
 * The times, their order and the light's patterns are those of
 * docs/radiant-dual-radio.md 5.5, as in apps/equipment:
 *
 *   3 s    the window opens for 60 s, or until one client has paired: a double
 *          blink each second. A hold while it is open does not make it longer
 *   7 s    a window that this hold opened closes, and the light warns: on, with a
 *          short gap twice a second. Letting go from here on changes nothing
 *   15 s   every pairing is to be erased. Two long flashes once that is done, a
 *          fast blink for 3 s if it failed
 *
 * A button that is down at the start, or stuck, does nothing until it was seen up.
 *
 * It does not keep a client that never pairs from connecting.
 */

#ifndef BLE_PAIR_H_
#define BLE_PAIR_H_

#include <stdbool.h>
#include <stdint.h>

#define BLE_PAIR_HOLD_MS 3000u
#define BLE_PAIR_WARN_MS 7000u
#define BLE_PAIR_ERASE_MS 15000u
#define BLE_PAIR_WINDOW_MS 60000u

/* Closed, the light off, and the button not seen up yet. */
void ble_pair_begin(void);
/* A look at the button, in every pass of the main loop. True once a hold, at 15 s:
 * erase every pairing, then call ble_pair_erased(). The window is closed. */
bool ble_pair_button(uint32_t now_ms, bool down);
/* How that went, for the light. */
void ble_pair_erased(uint32_t now_ms, bool ok);
/* The light is to be on now. */
bool ble_pair_light(uint32_t now_ms);
/* A new client may pair now. */
bool ble_pair_open(void);
/* One has. */
void ble_pair_done(void);

#endif /* BLE_PAIR_H_ */
