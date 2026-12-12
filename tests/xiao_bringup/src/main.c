/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * XIAO nRF54LM20A bring-up: console, LEDs, button, LFXO.
 */
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/drivers/clock_control/nrf_clock_control.h>
#include <hal/nrf_clock.h>

static const struct gpio_dt_spec leds[] = {
	GPIO_DT_SPEC_GET(DT_NODELABEL(red_led), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(green_led), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(blue_led), gpios),
};
static const char *const names[] = {"red", "green", "blue"};
static const struct gpio_dt_spec btn = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);

int main(void)
{
	printk("xiao_bringup: board %s\n", CONFIG_BOARD_TARGET);
	printk("K32SRC_XTAL=%d\n", IS_ENABLED(CONFIG_CLOCK_CONTROL_NRF_K32SRC_XTAL));

	/* Request the LF clock and wait for it, then read what is running. */
	struct onoff_manager *mgr =
		z_nrf_clock_control_get_onoff(CLOCK_CONTROL_NRF_SUBSYS_LF);
	struct onoff_client cli;
	int res = -1;

	sys_notify_init_spinwait(&cli.notify);
	int err = onoff_request(mgr, &cli);

	while (err >= 0 && sys_notify_fetch_result(&cli.notify, &res) == -EAGAIN) {
		k_busy_wait(100);
	}
	nrf_clock_lfclk_t src;
	bool running = nrf_clock_is_running(NRF_CLOCK, NRF_CLOCK_DOMAIN_LFCLK, &src);

	printk("LFCLK request err=%d res=%d running=%d src=%d (%s)\n", err, res,
	       running, (int)src, src == NRF_CLOCK_LFCLK_XTAL ? "LFXO" : "not LFXO");

	for (int i = 0; i < ARRAY_SIZE(leds); i++) {
		gpio_pin_configure_dt(&leds[i], GPIO_OUTPUT_INACTIVE);
	}
	gpio_pin_configure_dt(&btn, GPIO_INPUT);

	int last = -1;

	for (uint32_t n = 0;; n++) {
		int idx = (n / 4) % ARRAY_SIZE(leds);

		for (int i = 0; i < ARRAY_SIZE(leds); i++) {
			gpio_pin_set_dt(&leds[i], i == idx);
		}
		if (n % 4 == 0) {
			printk("led %s\n", names[idx]);
		}
		int b = gpio_pin_get_dt(&btn);

		if (b != last) {
			printk("button %s\n", b ? "pressed" : "released");
			last = b;
		}
		k_msleep(250);
	}
	return 0;
}
