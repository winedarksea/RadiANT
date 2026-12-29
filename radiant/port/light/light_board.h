/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_board.h - what the bike light (light_main.c) needs from a chip and
 * its board. A chip's light folder supplies two headers on the include path:
 *
 * light_chip_config.h, before the settings (light_config.h): defaults for
 *   LIGHT_LED_GPIO, LIGHT_BUTTON_GPIO (-1: no button) and
 *   LIGHT_BUTTON_ACTIVE_LOW, in the chip's own pin numbers. And
 *   LIGHT_DEVICE_NUMBER 0 if the chip has a radiant_port_device_id().
 *
 * light_chip.h, after them:
 *   LB_NAME          the chip's name, for the console's first line
 *   LB_HW_PWM        1: lb_led_duty() dims. 0: lb_led_set(), and the light's
 *                    loop makes the PWM
 *   LB_CONSOLE_HELP  the board's own console commands, "" for none
 *
 *   void lb_init(void)               clocks, watchdog, console, LED and button.
 *                                    First thing in main().
 *   void lb_led_duty(uint8_t duty)   0 (dark) to LIGHT_DUTY_MAX
 *   void lb_led_set(bool on)
 *   bool lb_button_down(void)        only called with a button
 *   void lb_power_off(void)          off until the button; may return only by
 *                                    a reset. Only called with a button
 *   uint8_t lb_battery(void)         RADIANT_PROFILE_LIGHT_BATTERY_*, or
 *                                    _INVALID if unknown: the default.
 *                                    Read at start and every minute, so it
 *                                    must not wait long (port/README.md)
 *   void lb_wdt_feed(void)           not calling it for a few seconds resets
 *                                    the chip
 *   void lb_reset(void), uint32_t lb_start_cause(void)
 *   uint32_t lb_stack_unused(void)
 *
 *   void lb_puts(const char *), void lb_printf(const char *, ...)
 *                                    never wait: buffered, or dropped
 *   void lb_drain(void)              once each time round the loop
 *   void lb_flush(void)              waits until it is out
 *   int lb_getc(void)                -1 for nothing
 *   void lb_print_radio(void)        the backend's counters, ending in ", "
 *   bool lb_console(const char *line, bool quiet)
 *                                    the board's own commands; false for any
 *                                    other line. `quiet`: no channel is open
 *
 *   One byte that outlives a reset (LIGHT_LAST_MODE):
 *   bool lb_store_begin(uint8_t *value)   at start; true and the byte
 *   bool lb_store_write(uint8_t value)    false: busy, or no usable flash
 *   lb_store_poll(uint32_t ms)       LB_STORE_IDLE, _BUSY, or once a write
 *                                    _DONE or _FAILED. A chip whose flash
 *                                    stops the CPU picks a moment here when
 *                                    the radio has nothing to do
 *
 * All of it is called from the main loop.
 */

#ifndef LIGHT_BOARD_H_
#define LIGHT_BOARD_H_

#include <stdbool.h>
#include <stdint.h>

#include "light_chip.h"

#endif /* LIGHT_BOARD_H_ */
