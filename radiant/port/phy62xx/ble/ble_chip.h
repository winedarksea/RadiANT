/* SPDX-License-Identifier: Apache-2.0 */
/* ble_chip.h - the PHY62xx for port/ble (ble_conn.h). */

#ifndef BLE_CHIP_H_
#define BLE_CHIP_H_

/* TIM3, extended to 32 bits (phy62xx_clock.c). */
#define BLE_TICKS_PER_US 4u
/* The whole image runs from SRAM: nothing to do for what answers in 150 us. */
#define BLE_FAST

#endif /* BLE_CHIP_H_ */
