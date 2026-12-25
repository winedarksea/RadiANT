/* SPDX-License-Identifier: Apache-2.0 */
/* ble_chip.h - the CH572 for port/ble (ble_conn.h). */

#ifndef BLE_CHIP_H_
#define BLE_CHIP_H_

#include "ch572_board.h"

/* SysTick counts CPU cycles. */
#define BLE_TICKS_PER_US CH572_HCLK_MHZ
#define BLE_FAST __attribute__((noinline, section(".highcode.ble")))

#endif /* BLE_CHIP_H_ */
