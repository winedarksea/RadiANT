/* SPDX-License-Identifier: Apache-2.0 */
/* light_chip.c - the bike light's board on a CH572 (light_board.h). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_radio_simple.h>

#include "CH57x_common.h"

#include "light_config.h"
#include "light_board.h"
#include "light_duty.h"
#include "radiant_ch572.h"

#if LIGHT_CERTIFIED_MODULE
_Static_assert(CH572_MOD_INDEX == 0,
	       "LIGHT_CERTIFIED_MODULE: needs modulation index 0.5, -DCH572_MOD_INDEX=0");
#endif

/* Without lb_wdt_feed() for this long the light resets. The chip's own
 * watchdog, 0.33 s, is fed by every ch572_board_poll(). */
#define FEED_MS 2000u

/* The LED's PWM channel, by its pin (datasheet, table 7-5), as the bit it has
 * in R8_PWM_OUT_EN and R8_PWM_POLAR. */
#define LED_PWM                                                                                    \
	(LIGHT_LED_GPIO == 7   ? 1u                                                                \
	 : LIGHT_LED_GPIO == 2 ? 2u                                                                \
	 : LIGHT_LED_GPIO == 3 ? 4u                                                                \
	 : LIGHT_LED_GPIO == 4 ? 8u                                                                \
	 : LIGHT_LED_GPIO == 8 ? 16u                                                               \
			       : 0u)
_Static_assert(LED_PWM != 0u, "LIGHT_LED_GPIO: 2, 3, 4, 7 or 8, the pins with a PWM");

/* 8-bit data over a cycle of 255 clocks, so LIGHT_DUTY_MAX is always on, and
 * 1.96 kHz. */
#define PWM_DIV 200u
_Static_assert(LIGHT_DUTY_MAX == 255u, "the PWM's cycle");

static uint32_t fed_ms;

static void duty_write(uint8_t duty)
{
	switch (LED_PWM) {
	case 1u:
		R8_PWM1_DATA = duty;
		break;
	case 2u:
		R8_PWM2_DATA = duty;
		break;
	case 4u:
		R8_PWM3_DATA = duty;
		break;
	case 8u:
		R8_PWM4_DATA = duty;
		break;
	default:
		R8_PWM5_DATA = duty;
		break;
	}
}

void lb_init(void)
{
	ch572_board_init();
	/* Dark from the first instant. */
	ch572_gpio_out(LIGHT_LED_GPIO, LIGHT_LED_ACTIVE_LOW != 0);
	R16_PWM_CLOCK_DIV = PWM_DIV;
	R8_PWM_CONFIG = (R8_PWM_CONFIG & (uint8_t)~RB_PWM_CYC_MOD) | RB_PWM_CYCLE_SEL;
	duty_write(0u);
	if (LIGHT_LED_ACTIVE_LOW != 0) {
		R8_PWM_POLAR |= LED_PWM;
	} else {
		R8_PWM_POLAR &= (uint8_t)~LED_PWM;
	}
	R8_PWM_OUT_EN |= LED_PWM;
}

void lb_led_duty(uint8_t duty)
{
	static uint8_t was;

	if (duty != was) {
		was = duty;
		duty_write(duty);
	}
}

void lb_wdt_feed(void)
{
	fed_ms = ch572_uptime_ms();
}

void lb_drain(void)
{
	ch572_board_poll();
	if ((uint32_t)(ch572_uptime_ms() - fed_ms) > FEED_MS) {
		ch572_reset();
	}
}

/* USB sends when the PC asks: give it a moment. */
void lb_flush(void)
{
	for (uint32_t t = ch572_uptime_ms(); (uint32_t)(ch572_uptime_ms() - t) < 20u;) {
		ch572_board_poll();
	}
}

enum ch572_store_state lb_store_poll(uint32_t ms)
{
	static bool was_free;
	uint32_t quiet = rs_quiet_us();
	bool now_free = quiet == UINT32_MAX;

	/* Nothing armed may be the instant between two operations: it counts
	 * the second time it is seen, 5 ms later. */
	if (now_free && !was_free) {
		quiet = 0u;
	}
	was_free = now_free;
	return ch572_store_poll(ms, quiet);
}

void lb_print_radio(void)
{
	const struct rs_stats *r = rs_stats_get();
	const struct ch572_radio_seen *c = &ch572_radio_seen;
	const struct ch572_fault_record *f = ch572_last_fault();

	ch572_printf("radio tx %u/%u rx %u crc %u drop %u late %u (%u us) lost %u\r\n",
		     (unsigned int)r->tx_ok, (unsigned int)r->tx_failed, (unsigned int)r->rx_ok,
		     (unsigned int)r->rx_crc_fail, (unsigned int)r->window_drops,
		     (unsigned int)r->late, (unsigned int)r->late_max_us,
		     (unsigned int)r->engine_lost);
	ch572_printf("aborts %u spurious %u busy %u toolate %u unasked %u windows %u frames at "
		     "%u-%u us, replies %u time left %d us, stale %u refused %u\r\n",
		     (unsigned int)r->aborts, (unsigned int)r->spurious,
		     (unsigned int)r->arm_busy, (unsigned int)r->arm_late,
		     (unsigned int)c->unasked, (unsigned int)r->windows,
		     (unsigned int)r->at_min_us, (unsigned int)r->at_max_us,
		     (unsigned int)r->replies, (int)r->reply_left_min_us,
		     (unsigned int)c->stale, (unsigned int)c->refused);
	if (f != NULL) {
		ch572_printf("last fault: cause 0x%x pc 0x%x addr 0x%x sp 0x%x ra 0x%x\r\n",
			     (unsigned int)f->cause, (unsigned int)f->pc, (unsigned int)f->addr,
			     (unsigned int)f->sp, (unsigned int)f->ra);
	}
	ch572_printf("up %u ms, bad starts %u, ", (unsigned int)ch572_uptime_ms(),
		     ch572_bad_starts());
}

bool lb_console(const char *line, bool quiet)
{
	(void)quiet;
#if !LIGHT_CERTIFIED_MODULE
	/* `h 0` to `h 3`: the modulation index, from the next frame on, until a
	 * reset. `h`: show it. For comparing them on a bench. */
	if (line[0] == 'h') {
		if (line[1] == ' ' && line[2] >= '0' && line[2] <= '3' && line[3] == '\0') {
			ch572_radio_knobs.mod_index = (uint32_t)(line[2] - '0');
		}
		ch572_printf("h %u\r\n", (unsigned int)ch572_radio_knobs.mod_index);
		return true;
	}
#else
	(void)line;
#endif
	return false;
}
