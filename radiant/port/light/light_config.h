/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_config.h - what a maker sets for their light. Each line can also be
 * given on the build's command line (-DLIGHT_DEVICE_NUMBER=...).
 *
 * light_radiant_config.h, which is forced into every source, includes it: one
 * default for all of them. So it goes before an assembler file too, which can
 * take the macros and nothing else.
 *
 * The names and defaults follow apps/bike_light's Kconfig.
 */

#ifndef LIGHT_CONFIG_H_
#define LIGHT_CONFIG_H_

/* The chip's own defaults come first: LIGHT_LED_GPIO, LIGHT_BUTTON_GPIO and
 * LIGHT_BUTTON_ACTIVE_LOW, and whatever else its board needs. */
#include "light_chip_config.h"

/* The light's ANT device number, 1..65535: every light its own, as two lights
 * with one number are one light to a head unit. Or 0: made from the chip's id,
 * so one build serves a batch (light_devnum.h). That is the default of a chip
 * whose id can be read (light_chip_config.h). */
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

/* 1: a steady light only, with no flash mode (6, 7) and no Beacon mode (62,
 * 63), for a market that forbids a flashing bicycle light
 * (CONFIG_BIKE_LIGHT_STEADY_ONLY). */
#ifndef LIGHT_STEADY_ONLY
#define LIGHT_STEADY_ONLY 0
#endif

/* The mode at power-up, with LIGHT_LAST_MODE only until one was stored: 0 off
 * until a head unit asks, or 1 steady, 6 slow flash, 7 fast flash, 2-5 steady
 * dimmed, 62/63 RadiANT Beacon. A light without a console starts lit. */
#ifndef LIGHT_INITIAL_MODE
#define LIGHT_INITIAL_MODE (LIGHT_CONSOLE ? 0 : 1)
#endif

/* The button, on LIGHT_BUTTON_GPIO (-1 for none, which also removes off). A
 * press is the next mode of this list, a 2 s hold is off, the next press wakes
 * the light. The build refuses a mode the light does not advertise, or 0, and
 * more than 12. */
#ifndef LIGHT_BUTTON_MODES
#if LIGHT_STEADY_ONLY
#define LIGHT_BUTTON_MODES 1, 3, 5
#else
#define LIGHT_BUTTON_MODES 1, 3, 5, 62, 63, 7
#endif
#endif

/* Start in the last lit mode, kept in one flash sector (lb_store_*):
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

/* Transmit power, as ANT's levels: 0 -20 dBm, 1 -12, 2 -4, 3 0 dBm, 4 +4, each
 * the chip's nearest setting (+5 for +4 on the PB-03F). Keep it at or below what the module's
 * grant was tested at (docs/radiant-link-review.md, "Use the module inside
 * what was tested"). */
#ifndef LIGHT_TX_POWER_LEVEL
#define LIGHT_TX_POWER_LEVEL 3
#endif

/* 1 for a light on a certified BLE module, as apps/bike_light's module.conf:
 * the build fails unless it stays at 2457 MHz and at most +4 dBm, after the
 * chip has rounded the level, with BLE's modulation. The PB-03F always sends
 * that; a CH572 must be built with -DCH572_MOD_INDEX=0. It checks this image's
 * settings, not the module's grant. */
#ifndef LIGHT_CERTIFIED_MODULE
#define LIGHT_CERTIFIED_MODULE 0
#endif
#if LIGHT_CERTIFIED_MODULE && !defined(__ASSEMBLER__)
#include <radiant/radiant_profile_light.h>
_Static_assert(RADIANT_PROFILE_LIGHT_RF_FREQ == 57,
	       "LIGHT_CERTIFIED_MODULE: the light only uses 2457 MHz");
/* LIGHT_CERTIFIED_LEVEL_MAX: light_chip_config.h. */
_Static_assert(LIGHT_TX_POWER_LEVEL >= 0 && LIGHT_TX_POWER_LEVEL <= LIGHT_CERTIFIED_LEVEL_MAX,
	       "LIGHT_CERTIFIED_MODULE: LIGHT_TX_POWER_LEVEL is above +4 dBm on this chip");
#endif

/* A serial console (status, mode, brake, counts, press): 1 on, 0 off. */
#ifndef LIGHT_CONSOLE
#define LIGHT_CONSOLE 1
#endif

/* 1: the light flashes in step with the RadiANT lights of other riders
 * (docs/device-profiles.md 3.21, "Group sync across riders"). It costs two more
 * radio channels, and a receiver that is on 1.1 s in every 20 s. 0: with the
 * lights of its own network only. On by default wherever it fits: a chip without
 * the RAM for it beside the console says so (light_chip_config.h), and 1 is
 * refused there. */
#ifndef LIGHT_GROUP_SYNC
#if LIGHT_CONSOLE && defined(LIGHT_CHIP_SYNC_OR_CONSOLE)
#define LIGHT_GROUP_SYNC 0
#else
#define LIGHT_GROUP_SYNC 1
#endif
#endif
#if LIGHT_GROUP_SYNC && LIGHT_CONSOLE && defined(LIGHT_CHIP_SYNC_OR_CONSOLE)
#error "LIGHT_GROUP_SYNC does not fit beside the console on this chip: LIGHT_CONSOLE=0, or its README"
#endif

#endif /* LIGHT_CONFIG_H_ */
