/* SPDX-License-Identifier: Apache-2.0 */
/* The bike light's board (port/light/light_board.h) on a PHY62xx. */

#ifndef LIGHT_CHIP_H_
#define LIGHT_CHIP_H_

#include <stdbool.h>
#include <stdint.h>

#include "phy62xx_board.h"
#include "phy62xx_store.h"

#define LB_NAME "PHY62xx"
#define LB_HW_PWM 0
#define LB_CONSOLE_HELP " L J"

_Static_assert(LIGHT_DEVICE_NUMBER != 0,
	       "LIGHT_DEVICE_NUMBER: 1-65535. The PB-03F has no chip id to make one from");
/* Without a console it is a product's build, and every unit would be 23171. */
_Static_assert(LIGHT_CONSOLE || LIGHT_DEVICE_NUMBER != 23171,
	       "LIGHT_CONSOLE=0 needs a LIGHT_DEVICE_NUMBER of your own, not the default 23171");

_Static_assert(LIGHT_BUTTON_GPIO < 0 ||
		       (LIGHT_BUTTON_GPIO <= 22 && LIGHT_BUTTON_GPIO != 2 &&
			LIGHT_BUTTON_GPIO != 3 && LIGHT_BUTTON_GPIO != LIGHT_LED_GPIO &&
			(!LIGHT_CONSOLE || (LIGHT_BUTTON_GPIO != PHY62XX_UART_TX_GPIO &&
					    LIGHT_BUTTON_GPIO != PHY62XX_UART_RX_GPIO))),
	       "LIGHT_BUTTON_GPIO: 0-22, not the debug port (2, 3), the LED or the console");

static inline void lb_init(void)
{
	phy62xx_board_init();
	phy62xx_gpio_out_init(LIGHT_LED_GPIO);
#if LIGHT_BUTTON_GPIO >= 0
	phy62xx_button_init(LIGHT_BUTTON_GPIO, LIGHT_BUTTON_ACTIVE_LOW);
#endif
}

static inline void lb_led_set(bool on)
{
	phy62xx_gpio_set(LIGHT_LED_GPIO, on);
}

#if LIGHT_BUTTON_GPIO >= 0
static inline bool lb_button_down(void)
{
	return phy62xx_button_down(LIGHT_BUTTON_GPIO, LIGHT_BUTTON_ACTIVE_LOW);
}

static inline void lb_power_off(void)
{
	phy62xx_power_off(LIGHT_BUTTON_GPIO, LIGHT_BUTTON_ACTIVE_LOW);
}
#endif

static inline void lb_drain(void)
{
	phy62xx_stack_check();
	phy62xx_uart_drain();
}

#define lb_wdt_feed     phy62xx_wdt_feed
#define lb_reset        phy62xx_reset
#define lb_start_cause  phy62xx_start_cause
#define lb_stack_unused phy62xx_stack_unused
#define lb_puts         phy62xx_uart_puts
#define lb_printf       phy62xx_uart_printf
#define lb_flush        phy62xx_uart_flush
#define lb_getc         phy62xx_uart_getc
#define lb_store_begin  phy62xx_store_begin
#define lb_store_write  phy62xx_store_write
#define lb_store_poll   phy62xx_store_poll
#define LB_STORE_IDLE   PHY62XX_STORE_IDLE
#define LB_STORE_BUSY   PHY62XX_STORE_BUSY
#define LB_STORE_DONE   PHY62XX_STORE_DONE
#define LB_STORE_FAILED PHY62XX_STORE_FAILED

/* light_chip.c */
uint8_t lb_battery(void);
void lb_print_radio(void);
bool lb_console(const char *line, bool quiet);

#endif /* LIGHT_CHIP_H_ */
