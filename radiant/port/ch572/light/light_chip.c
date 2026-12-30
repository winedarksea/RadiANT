/* SPDX-License-Identifier: Apache-2.0 */
/* light_chip.c - the bike light's board on a CH572 (light_board.h). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_profile_light.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_radio_simple.h>

#include "CH57x_common.h"

#include "light_config.h"
#include "light_board.h"
#include "light_duty.h"
#include "ch572_usb.h"
#include "radiant_ch572.h"

#if LIGHT_CERTIFIED_MODULE
_Static_assert(CH572_MOD_INDEX == 0,
	       "LIGHT_CERTIFIED_MODULE: needs modulation index 0.5, -DCH572_MOD_INDEX=0");
#endif

/* Without lb_wdt_feed() for this long the light resets. The chip's own
 * watchdog, 0.33 s, is fed by every ch572_board_poll(). */
#define FEED_MS 2000u

/* The LED's PWM channel, by its pin (datasheet, table 7-5), as the bit it has
 * in R8_PWM_OUT_EN and R8_PWM_POLAR. PA7 and PA8 have one too, but either can
 * be the reset input (datasheet, table 2-3, CFG_RST_PIN_EN). */
#define LED_PWM                                                                                    \
	(LIGHT_LED_GPIO == 2 ? 2u : LIGHT_LED_GPIO == 3 ? 4u : LIGHT_LED_GPIO == 4 ? 8u : 0u)
_Static_assert(LED_PWM != 0u, "LIGHT_LED_GPIO: 2, 3 or 4");

/* 8-bit data over a cycle of 255 clocks, so LIGHT_DUTY_MAX is always on, and
 * 1.96 kHz. */
#define PWM_DIV 200u
_Static_assert(LIGHT_DUTY_MAX == 255u, "the PWM's cycle");

static uint32_t fed_ms;

static void duty_write(uint8_t duty)
{
	switch (LED_PWM) {
	case 2u:
		R8_PWM2_DATA = duty;
		break;
	case 4u:
		R8_PWM3_DATA = duty;
		break;
	default:
		R8_PWM4_DATA = duty;
		break;
	}
}

/* ── Button and off mode ──────────────────────────────────────────────── */

#if LIGHT_BUTTON_GPIO >= 0
#define BUTTON_BIT (1u << LIGHT_BUTTON_GPIO)

static void button_init(void)
{
	R32_PA_DIR &= ~BUTTON_BIT;
	if (LIGHT_BUTTON_ACTIVE_LOW != 0) {
		R32_PA_PD_DRV &= ~BUTTON_BIT;
		R32_PA_PU |= BUTTON_BIT;
	} else {
		R32_PA_PU &= ~BUTTON_BIT;
		R32_PA_PD_DRV |= BUTTON_BIT;
	}
}

bool lb_button_down(void)
{
	return ((R32_PA_PIN & BUTTON_BIT) == 0u) == (LIGHT_BUTTON_ACTIVE_LOW != 0);
}

/*
 * LowPower_Shutdown() first resets the flash, by FLASH_ROM_SW_RESET(), and
 * slows the clock to 4 MHz, by SetSysClock(). Both are supplied here, for that
 * one caller. From SRAM: the flash cannot be read while its port is in use.
 *
 * With LIGHT_GROUP_SYNC, the default, there is no SRAM left for them and LowPower_Shutdown():
 * they lie over .bss (ch572.ld, .offcode), and lb_power_off() puts them there.
 */
#if LIGHT_GROUP_SYNC
#define FLASH_FN __attribute__((section(".offcode.off"), noinline))
extern uint32_t _bss_start[], _offcode_end[];
extern const uint32_t _offcode_load[];
#else
#define FLASH_FN __attribute__((section(".highcode.off"), noinline))
#endif

/* One command byte, on the port as ch572_flash.c drives it. */
static FLASH_FN void flash_command(uint8_t cmd, bool twice)
{
	R8_FLASH_CTRL = 0u;
	R8_FLASH_CTRL = 0x05u; /* port on */
	__nop();
	__nop();
	for (uint8_t i = 0u; i < (twice ? 2u : 1u); i++) {
		R8_FLASH_DATA = cmd;
		while ((R8_FLASH_CTRL & 0x80u) != 0u) { /* busy */
		}
	}
	R8_FLASH_CTRL = 0u;
}

/* Only CMD_FLASH_ROM_SW_RESET: a serial NOR flash's 66h, 99h, after FFh twice
 * to leave a fast read. */
FLASH_FN uint32_t FLASH_EEPROM_CMD(uint8_t cmd, uint32_t addr, void *buf, uint32_t len)
{
	uint32_t key;

	(void)addr;
	(void)buf;
	(void)len;
	if (cmd != CMD_FLASH_ROM_SW_RESET) {
		return (uint32_t)-4;
	}
	key = __risc_v_disable_irq();
	sys_safe_access_enable();
	R8_GLOB_ROM_CFG |= RB_ROM_CODE_WE | RB_ROM_CTRL_EN;
	sys_safe_access_disable();
	R8_FLASH_CTRL = 0x04u;
	flash_command(0xFFu, true);
	flash_command(0x66u, false);
	flash_command(0x99u, false);
	sys_safe_access_enable();
	R8_GLOB_ROM_CFG &= RB_ROM_CODE_OFS;
	sys_safe_access_disable();
	__risc_v_enable_irq(key);
	return 0u;
}

/*
 * The crystal's dividers only, with the flash setting that WCH's published
 * function uses for them. WCH's also sets bit 6 of R8_SLP_POWER_CTRL and three
 * fields of R32_MISC_CTRL. Those are not written here: clock_100mhz()
 * (ch572_board.c) set the same values at start, and nothing clears them.
 *
 * It is the last of our code before the sleep's WFI, so it looks at the button
 * once more: a press since lb_power_off() cleared the pin's flag, or one still
 * down, starts the light again instead. A press in the few microseconds after
 * this look is left to the pending interrupt and the wake logic; not measured.
 */
FLASH_FN void SetSysClock(SYS_CLKTypeDef sc)
{
	sys_safe_access_enable();
	R8_FLASH_CFG = 0x02u;
	R8_CLK_SYS_CFG = (uint8_t)sc;
	sys_safe_access_disable();
	if ((R16_PA_INT_IF & BUTTON_BIT) != 0u ||
	    ((R32_PA_PIN & BUTTON_BIT) == 0u) == (LIGHT_BUTTON_ACTIVE_LOW != 0)) {
		sys_safe_access_enable();
		R8_RST_WDOG_CTRL |= RB_SOFTWARE_RESET;
		sys_safe_access_disable();
		for (;;) {
		}
	}
}

/*
 * How the pin wakes the chip (datasheet, R8_SLP_WAKE_CTRL; it has no falling
 * edge alone). Only a board can settle which works, so the console's `O <n>`
 * picks one for that run; without a console it is always 1.
 *   1  any edge: the press, or the release. No polarity to get wrong.
 *   2  level, the pin's interrupt set to the press's edge, as WCH's PM example.
 *      The datasheet gives no polarity; CH572SFR.h's note reads as "high".
 *   3  rising edge: with the button to ground, the release.
 */
static uint8_t wake_setting = 1u;

void lb_wake_select(uint8_t n)
{
	wake_setting = n;
	ch572_printf("wake setting %u\r\n", n);
}

/*
 * Off is the chip's Shutdown mode (datasheet, "Low-power modes"), by WCH's
 * LowPower_Shutdown(), and the button's GPIO wake. Waking is a reset: the next
 * start reads cause 5, a power-on 1. A press that SetSysClock() sees before the
 * sleep resets too (cause 0).
 */
void lb_power_off(void)
{
	const uint8_t wake = wake_setting;
	uint8_t mode = wake == 1u   ? RB_GPIO_WAKE_MODE | RB_SLP_GPIO_EDGE_MODE
		       : wake == 3u ? RB_GPIO_WAKE_MODE
				    : 0u;

	/* The LED dark, off the PWM. */
	R8_PWM_OUT_EN &= (uint8_t)~LED_PWM;
	ch572_gpio_out(LIGHT_LED_GPIO, LIGHT_LED_ACTIVE_LOW != 0);
	ch572_usb_stop();
	/* No handler runs from here on, so a press stays in the pin's flag and
	 * its interrupt stays pending. */
	(void)__risc_v_disable_irq();
	/* No other interrupt may end the sleep's WFI. */
	PFIC->IRER[0] = 0xFFFFFFFFu;
	PFIC->IRER[1] = 0xFFFFFFFFu;
#if LIGHT_GROUP_SYNC
	/* Off mode's code, over .bss: no variable is used from here on. The link
	 * checks that code (ch572.ld); the calls below that stay in flash,
	 * GPIOA_ITModeCfg() and PWR_PeriphWakeUpCfg(), use registers only. */
	for (uint32_t i = 0u; &_bss_start[i] < _offcode_end; i++) {
		((volatile uint32_t *)_bss_start)[i] = _offcode_load[i];
	}
	__asm volatile("fence.i" : : : "memory");
#endif
	/* Nor the watchdog reset an off light. */
	sys_safe_access_enable();
	R8_RST_WDOG_CTRL &= (uint8_t)~RB_WDOG_RST_EN;
	sys_safe_access_disable();
	/* Should the sleep not happen, the reset is not a failed start. */
	R8_GLOB_RESET_KEEP = CH572_KEEP_APP;
	/* Also clears the pin's flag. */
	GPIOA_ITModeCfg(BUTTON_BIT, wake != 3u && LIGHT_BUTTON_ACTIVE_LOW != 0
					    ? GPIO_ITMode_FallEdge
					    : GPIO_ITMode_RiseEdge);
	PFIC_EnableIRQ(GPIO_A_IRQn);
	PWR_PeriphWakeUpCfg(DISABLE,
			    RB_SLP_USB_WAKE | RB_SLP_RTC_WAKE | RB_SLP_BAT_WAKE | RB_GPIO_WAKE_MODE |
				    RB_SLP_GPIO_EDGE_MODE,
			    Fsys_Delay_4096);
	PWR_PeriphWakeUpCfg(ENABLE, RB_SLP_GPIO_WAKE | mode, Fsys_Delay_4096);
	LowPower_Shutdown(0);
	/* It ends in a reset, slept or not. Should that not come, not back into a
	 * light whose variables are gone: ask again, with the watchdog on. */
	sys_safe_access_enable();
	R8_RST_WDOG_CTRL |= RB_WDOG_RST_EN | RB_SOFTWARE_RESET;
	sys_safe_access_disable();
	for (;;) {
	}
}
#endif

/* No battery sense: unknown (port/README.md, "A light's battery level"). */
uint8_t lb_battery(void)
{
	return RADIANT_PROFILE_LIGHT_BATTERY_INVALID;
}

void lb_init(void)
{
	ch572_board_init();
#if LIGHT_BUTTON_GPIO >= 0
	button_init();
	/* Held while the power came on: the resident loader, so an image whose
	 * USB never comes up can be replaced without DOWNLOAD (README.md, "A
	 * product"). The loader starts the app again after 30 s. */
	if (ch572_start_cause() == 1u) {
		ch572_wait_us(1000u); /* the pull-up */
		if (lb_button_down()) {
			ch572_loader(CH572_WHY_ASKED);
		}
	}
#endif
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
