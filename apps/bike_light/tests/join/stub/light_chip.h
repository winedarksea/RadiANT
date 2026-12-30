/* SPDX-License-Identifier: Apache-2.0 */
/* No board: radiant/port/light/light_board.h, for src/main.c. */
#ifndef LIGHT_CHIP_H_
#define LIGHT_CHIP_H_

#include <stdbool.h>
#include <stdint.h>

#define LB_NAME "test"
#define LB_HW_PWM 1
#define LB_CONSOLE_HELP ""
#define lb_puts(s) ((void)(s))
#define lb_printf(...) ((void)0)
#define lb_led_duty(d) ((void)(d))
#define lb_wdt_feed() ((void)0)
#define lb_flush() ((void)0)
#define lb_reset() ((void)0)
#define lb_battery() RADIANT_PROFILE_LIGHT_BATTERY_GOOD

static inline void lb_init(void)
{
}
/* Once each time round the light's loop: src/main.c moves the time on. */
void lb_drain(void);

#endif /* LIGHT_CHIP_H_ */
