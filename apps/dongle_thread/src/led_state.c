/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The RGB indicator's states in apps/dongle_thread, over the activity-rate hue
 * rotation that apps/common/ant_rgb_led.c shows by default:
 *
 *   ANT+ pairing window open           white blink   (highest)
 *   Matter commissioning advertising   slow blue pulse
 *   otherwise                          activity rotation
 *
 * The pairing window is self_channels' own state (bridge_app.h). Commissioning
 * advertising is CHIP's kCHIPoBLEAdvertisingChange, reported by
 * src/matter/matter_app.cpp: CHIP_ENABLE_PAIRING_AUTOSTART advertises only
 * while the fabric table is empty, so "advertising" is "waiting to be
 * commissioned" on this product.
 *
 * A 100 ms poll on the system work queue, not a callback from either source:
 * the pairing window expires by time with nobody to call back, and one
 * place deciding the mode means two sources cannot leave it inconsistent.
 */

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <zephyr/init.h>
#include <zephyr/sys/atomic.h>

#include "ant_rgb_led.h"
#include "bridge_app.h"
#include "led_state.h"

/*
 * The smart-LED (ws2812_spi) backend's no-cost argument has not been redone
 * for MPSL's zero-latency timeslot handler; the PWM backend's has (see the
 * comment above Kconfig.rgb_led's rsource in this application's Kconfig).
 */
#if DT_NODE_HAS_STATUS(DT_ALIAS(rgb_led0), okay)
#error "apps/dongle_thread supports the RGB indicator on discrete PWM LEDs only \
(rgb-pwm-red/-green/-blue), not on a smart LED (rgb-led0)."
#endif

#define LED_STATE_POLL_MS 100

static atomic_t matter_adv;
static struct k_work_delayable poll_work;

void led_state_matter_advertising(bool on)
{
	atomic_set(&matter_adv, on ? 1 : 0);
}

/* self_channels.c is compiled only with self channels (bridge_app.h). */
static bool pairing_window_open(void)
{
#if defined(CONFIG_ANT_DONGLE_SELF_CHANNELS) && (CONFIG_ANT_DONGLE_SELF_CHANNELS > 0)
	return self_channels_pairing_window_open();
#else
	return false;
#endif
}

static void poll(struct k_work *work)
{
	enum ant_rgb_led_mode mode = ANT_RGB_LED_ACTIVITY;

	if (pairing_window_open()) {
		mode = ANT_RGB_LED_BLINK_WHITE;
	} else if (atomic_get(&matter_adv)) {
		mode = ANT_RGB_LED_PULSE_BLUE;
	}
	ant_rgb_led_set_mode(mode);
	k_work_reschedule(k_work_delayable_from_work(work), K_MSEC(LED_STATE_POLL_MS));
}

static int led_state_init(void)
{
	k_work_init_delayable(&poll_work, poll);
	k_work_schedule(&poll_work, K_MSEC(LED_STATE_POLL_MS));
	return 0;
}

SYS_INIT(led_state_init, APPLICATION, 99);
