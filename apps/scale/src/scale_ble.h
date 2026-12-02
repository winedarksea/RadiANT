/* SPDX-License-Identifier: Apache-2.0 */
#ifndef SCALE_BLE_H
#define SCALE_BLE_H

#include <stdint.h>

int scale_ble_start(void);
void scale_ble_indicate(uint16_t weight_kg_100);
void scale_ble_clear_reading(void);

#endif
