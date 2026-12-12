/* SPDX-License-Identifier: Apache-2.0 */
/* The two radio halves of the sample, each built only when its preset is on. */
#ifndef CSC_SENSOR_CSC_H_
#define CSC_SENSOR_CSC_H_

#include <stdint.h>

#include <radiant/radiant_sensor_csc.h>

/* ANT+ (csc_ant.c). Opens the master channel. 0 or a negative errno. */
int csc_ant_start(uint16_t devnum, uint32_t serial);
/* Hand the snapshot's newest events to the ANT+ master. System workqueue. */
void csc_ant_update(const struct radiant_sensor_csc *csc, uint32_t uptime_s);

/* BLE (csc_ble.c). Enables Bluetooth, registers CSCS, starts advertising. */
int csc_ble_start(struct radiant_sensor_csc *csc, uint16_t devnum, uint32_t serial);
/* The 1 s tick: a CSC Measurement when one is due. System workqueue. */
void csc_ble_tick(struct radiant_sensor_csc *csc);

#endif /* CSC_SENSOR_CSC_H_ */
