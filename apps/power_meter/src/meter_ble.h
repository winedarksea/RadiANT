/* SPDX-License-Identifier: Apache-2.0 */
#ifndef METER_BLE_H_
#define METER_BLE_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_ble_cps.h>

/*
 * The Cycling Power Service beside the ANT+ 0x0B master
 * (CONFIG_POWER_METER_BLE). meter_ble.c is the thin layer over the module:
 * controller up, DIS from radiant_product and the unit's serial, the CPS
 * configured (features, the supported sensor locations, the Control Point's
 * callbacks into main.c), the advertising payload (the CPS UUID, the name,
 * appearance 0x0484) and its lifecycle. main.c owns the snapshot
 * (radiant_sensor_power) and notifies from its BLE tick.
 */
int meter_ble_start(uint16_t devnum, uint32_t serial, uint8_t location);

/* From the BLE tick: the advertising watchdog. */
void meter_ble_tick(void);

bool meter_ble_subscribed(void);
int meter_ble_notify(const struct radiant_ble_cps_meas *m);

/* The Control Point's actions, in main.c (under its lock). */
int meter_offset_request(void);
int meter_crank_length_set(uint16_t half_mm);
uint16_t meter_crank_length(void);
int meter_location_set(uint8_t location);

#endif /* METER_BLE_H_ */
