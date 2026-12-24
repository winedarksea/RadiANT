/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_config.h - what a maker sets for their light. Each line can also be
 * given on the build's command line (-DLIGHT_DEVICE_NUMBER=...).
 *
 * The names and defaults follow apps/bike_light's Kconfig.
 */

#ifndef LIGHT_CONFIG_H_
#define LIGHT_CONFIG_H_

/* The light's ANT device number, 1..65535. Give every unit its own: two
 * lights with one number are one light to a head unit. */
#ifndef LIGHT_DEVICE_NUMBER
#define LIGHT_DEVICE_NUMBER 23171
#endif

/* Transmission type of the 0x23 channel. */
#ifndef LIGHT_TRANS_TYPE
#define LIGHT_TRANS_TYPE 0x05
#endif

/* Bike Lights light type: 0 headlight, 2 taillight (Table 7-6). */
#ifndef LIGHT_TYPE
#define LIGHT_TYPE 2
#endif

/* Your ANT manufacturer ID, or 255 (development). */
#ifndef LIGHT_MANUFACTURER_ID
#define LIGHT_MANUFACTURER_ID 255
#endif

/* The mode at power-up, with LIGHT_LAST_MODE only until one was stored: 0 off
 * until a head unit asks, or 1 steady, 6 slow flash, 7 fast flash, 2-5 steady
 * dimmed, 62/63 RadiANT Beacon. A light without a console starts lit. */
#ifndef LIGHT_INITIAL_MODE
#define LIGHT_INITIAL_MODE (LIGHT_CONSOLE ? 0 : 1)
#endif

/* The button: a GPIO number as LIGHT_LED_GPIO, or -1 for none. A press is the
 * next mode of LIGHT_BUTTON_MODES, a 2 s hold is off, the next press wakes the
 * light. 9 is P15, the kit's "Restore" button, to 3.3 V when pressed. */
#ifndef LIGHT_BUTTON_GPIO
#define LIGHT_BUTTON_GPIO 9
#endif
#ifndef LIGHT_BUTTON_ACTIVE_LOW
#define LIGHT_BUTTON_ACTIVE_LOW 0
#endif
#ifndef LIGHT_BUTTON_MODES
#define LIGHT_BUTTON_MODES 1, 3, 5, 6, 7
#endif

/* Start in the last lit mode, kept in one flash sector (phy62xx_store.h):
 * written 5 s after the last change and at off. */
#ifndef LIGHT_LAST_MODE
#define LIGHT_LAST_MODE 1
#endif

/* A taillight shows the network's brake light (page 34). */
#ifndef LIGHT_SYNC_BRAKE
#define LIGHT_SYNC_BRAKE (LIGHT_TYPE == 2)
#endif

/* The longest a brake shows without a new command, in ms. */
#ifndef LIGHT_BRAKE_TIMEOUT_MS
#define LIGHT_BRAKE_TIMEOUT_MS 5000
#endif

/* The LED: a GPIO number in the SDK's numbering (phy62xx_board.h), driven
 * high when on. 4 is the PB-03F kit's red LED, on P7. */
#ifndef LIGHT_LED_GPIO
#define LIGHT_LED_GPIO 4
#endif

/* Transmit power, as ANT's levels: 0 -20 dBm, 1 -12, 2 -4, 3 0 dBm, 4 +4
 * (the PB-03F's nearest setting, +5). Keep it at or below what the module's
 * grant was tested at (docs/radiant-link-review.md, "Use the module inside
 * what was tested"). */
#ifndef LIGHT_TX_POWER_LEVEL
#define LIGHT_TX_POWER_LEVEL 3
#endif

/* A serial console on UART0 (status, mode, brake, counts, press): 1 on, 0 off. */
#ifndef LIGHT_CONSOLE
#define LIGHT_CONSOLE 1
#endif

#endif /* LIGHT_CONFIG_H_ */
