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

#endif /* LIGHT_CHIP_CONFIG_H_ */
