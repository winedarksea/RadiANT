/* SPDX-License-Identifier: Apache-2.0 */
/* The bike light's board (port/light/light_board.h) on a CH572. */

#ifndef LIGHT_CHIP_H_
#define LIGHT_CHIP_H_

#include <stdbool.h>
#include <stdint.h>

#include "ch572_board.h"
#include "ch572_store.h"

#define LB_NAME "CH572"
#define LB_HW_PWM 1
/* light_config.h comes first. */
#if LIGHT_CERTIFIED_MODULE
#define LB_CONSOLE_HELP ""
#else
#define LB_CONSOLE_HELP " h"
#endif

_Static_assert(LIGHT_BUTTON_GPIO < 0, "no button on the CH572 yet (light_chip_config.h)");

#define lb_reset        ch572_reset
#define lb_start_cause  ch572_start_cause
#define lb_stack_unused ch572_stack_unused
#define lb_puts         ch572_puts
#define lb_printf       ch572_printf
#define lb_getc         ch572_getc
#define lb_store_begin  ch572_store_begin
#define lb_store_write  ch572_store_write
#define LB_STORE_IDLE   CH572_STORE_IDLE
#define LB_STORE_BUSY   CH572_STORE_BUSY
#define LB_STORE_DONE   CH572_STORE_DONE
#define LB_STORE_FAILED CH572_STORE_FAILED

/* light_chip.c */
void lb_init(void);
void lb_led_duty(uint8_t duty);
void lb_wdt_feed(void);
void lb_drain(void);
void lb_flush(void);
void lb_print_radio(void);
bool lb_console(const char *line, bool quiet);
enum ch572_store_state lb_store_poll(uint32_t ms);

#endif /* LIGHT_CHIP_H_ */
