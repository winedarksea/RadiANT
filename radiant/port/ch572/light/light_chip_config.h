/* SPDX-License-Identifier: Apache-2.0 */
/* The pins of a CH572 light: numbers of port A. And its device number. */

#ifndef LIGHT_CHIP_CONFIG_H_
#define LIGHT_CHIP_CONFIG_H_

/* From the chip's id (ch572_id.c). */
#ifndef LIGHT_DEVICE_NUMBER
#define LIGHT_DEVICE_NUMBER 0
#endif

/* The LED, on a pin with a PWM: 2 (PWM2), 3 (PWM3), 4 (PWM4), 7 (PWM1) or 8
 * (PWM5). WCH's CH572 board has an LED that is wired to nothing; a jumper from
 * its header pin to PA4 makes it this one. It is lit when low. */
#ifndef LIGHT_LED_GPIO
#define LIGHT_LED_GPIO 4
#endif
#ifndef LIGHT_LED_ACTIVE_LOW
#define LIGHT_LED_ACTIVE_LOW 1
#endif

/* No button yet: light_chip.h has no code for one, nor for the off mode that
 * only a button could end. */
#ifndef LIGHT_BUTTON_GPIO
#define LIGHT_BUTTON_GPIO (-1)
#endif
#ifndef LIGHT_BUTTON_ACTIVE_LOW
#define LIGHT_BUTTON_ACTIVE_LOW 1
#endif

/* LIGHT_CERTIFIED_MODULE: the highest level that is +4 dBm or less here. */
#define LIGHT_CERTIFIED_LEVEL_MAX 4

#endif /* LIGHT_CHIP_CONFIG_H_ */
