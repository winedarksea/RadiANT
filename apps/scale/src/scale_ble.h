/* SPDX-License-Identifier: Apache-2.0 */
#ifndef SCALE_BLE_H
#define SCALE_BLE_H

#include <stdbool.h>
#include <stdint.h>

/* Bring BLE up and start advertising WSS. `devnum` names the unit under
 * CONFIG_RADIANT_BLE_NAME_DEVNUM_SUFFIX; `serial` is the DIS serial (the same
 * as ANT+ page 81's). 0, or bt_enable()'s / the payload builder's error. */
int scale_ble_start(uint16_t devnum, uint32_t serial);
/* From the 1 s housekeeping tick (system work queue): starts and stops
 * advertising by scale_adv.h's rule, and runs the advertising watchdog. */
void scale_ble_tick(bool awake);
/* A stable reading in 0.01 kg: held and indicated. */
void scale_ble_indicate(uint16_t weight_kg_100);
/* The held reading ends (unstable, zero, calibration, step-off). */
void scale_ble_clear_reading(void);
/* Open the pairing window for `seconds`; -ENOTSUP without
 * CONFIG_RADIANT_BLE_PAIRING_WINDOW. */
int scale_ble_pairing_window(uint32_t seconds);

#endif
