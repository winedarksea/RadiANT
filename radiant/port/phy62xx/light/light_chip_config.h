/* SPDX-License-Identifier: Apache-2.0 */
/* The PB-03F kit's pins, in the SDK's GPIO numbers (phy62xx_board.h). */

#ifndef LIGHT_CHIP_CONFIG_H_
#define LIGHT_CHIP_CONFIG_H_

/* The LED, driven high when on. 4 is the kit's red one, on P7. */
#ifndef LIGHT_LED_GPIO
#define LIGHT_LED_GPIO 4
#endif

/* The button. 9 is P15, the kit's "Restore" button, to 3.3 V when pressed. */
#ifndef LIGHT_BUTTON_GPIO
#define LIGHT_BUTTON_GPIO 9
#endif
#ifndef LIGHT_BUTTON_ACTIVE_LOW
#define LIGHT_BUTTON_ACTIVE_LOW 0
#endif

/* Group sync does not fit beside the console (3 KB short), unless zeroed data may
 * go in the ROM's RAM (phy62xx.cmake sets this for PHY62XX_ROM_RAM=ON; README.md,
 * "RAM"). light_config.h refuses it then. */
#if !PHY62XX_ROM_RAM_USED
#define LIGHT_CHIP_SYNC_OR_CONSOLE 1
#endif

/* LIGHT_CERTIFIED_MODULE: the highest level that is +4 dBm or less here. The
 * QFN32 part (PB-03F) has no +4 setting and sends level 4 at +5. */
#if defined(RADIANT_PHY62XX_POWER_TSOP16)
#define LIGHT_CERTIFIED_LEVEL_MAX 4
#else
#define LIGHT_CERTIFIED_LEVEL_MAX 3
#endif

#endif /* LIGHT_CHIP_CONFIG_H_ */
