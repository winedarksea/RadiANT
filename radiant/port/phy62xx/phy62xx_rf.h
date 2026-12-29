/* SPDX-License-Identifier: Apache-2.0 */
/* phy62xx_rf.h - what both radios of this port start from (phy62xx_rf.c). */

#ifndef PHY62XX_RF_H_
#define PHY62XX_RF_H_

#include <stdint.h>

/* Calibrates, and leaves the BLE 1 Mbit/s mode set. Before any operation. */
void phy62xx_rf_start(void);
/* To 2400 + rf MHz, with nothing on the air. */
void phy62xx_rf_tune(uint8_t rf);

#endif /* PHY62XX_RF_H_ */
