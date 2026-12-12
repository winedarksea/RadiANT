/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The activity-rate RGB indicator: the render side. The counting hook it reads
 * is shared with the mono led0 heartbeat and lives in ant_activity.h - see that
 * file for why it is a hook of its own rather than CONFIG_ANT_DONGLE_RX_TAP,
 * and for why the counter has exactly one reader per image.
 *
 * THE CONSTRAINT THIS FILE IS SHAPED BY. On nRF52840 the radiant backend's
 * radio_isr is a plain maskable IRQ_CONNECT at priority 0 - radiant_radio_nrf.c
 * says so itself, and says any irq_lock() in the system can hold it off. So the
 * transport is chosen to contain no irq_lock at all: ws2812_spi hands a 24-byte
 * buffer to SPIM EasyDMA and sleeps on a semaphore while the hardware clocks it
 * out. The CPU is free for the whole transfer, the completion interrupt sits at
 * priority 1 where the radio preempts it, and nothing here shares the TIMER or
 * the (D)PPI channels the backend owns.
 *
 * That rules out ws2812_gpio, which bit-bangs with interrupts globally masked
 * for the entire frame - about 30 us per pixel, imposed on the radio ISR on
 * every single update. It is the obvious driver to reach for and it is the one
 * that would quietly cost packets.
 *
 * The render thread runs at CONFIG_ANT_DONGLE_RGB_LED_PRIO, numerically below
 * the serial bridge (5) and the radiant API event thread (6), so it cannot
 * preempt any ANT work even when it does run.
 *
 * TWO OUTPUT BACKENDS, chosen from devicetree at build time:
 *
 * - `rgb-led0`: one smart LED on a led_strip driver (the Feather's NeoPixel,
 *   ws2812_spi), as above.
 * - `rgb-pwm-red`, `rgb-pwm-green`, `rgb-pwm-blue`: three discrete LEDs, each a
 *   `pwm-leds` child (the Seeed XIAO nRF54LM20A). An update is pwm_set_pulse_dt()
 *   per channel: the nrfx PWM driver writes the compare values to RAM and
 *   starts a one-shot sequence load with NRFX_PWM_FLAG_NO_EVT_FINISHED, so
 *   there is no per-update interrupt and no irq_lock() anywhere in the path.
 *   That is what makes the backend safe under MPSL too, where the radio's
 *   timeslot handler is a zero-latency IRQ: nothing here masks interrupts, and
 *   a PWM register write is not something a ZLI can wait on. The one wait in
 *   the driver - for the peripheral to stop after every channel was at 0 %
 *   or 100 % - is a busy loop of at most one PWM period in this preemptible
 *   thread.
 *
 * The hue, pulse and blink arithmetic is shared and lives in
 * ant_rgb_led_curve.c, where the ztest suite can reach it.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include "ant_activity.h"
#include "ant_rgb_led.h"
#include "ant_rgb_led_curve.h"

/*
 * Loudly, rather than degrading to doing nothing. The recurring failure in this
 * repo is a check that stops applying and stays green (see the generator that
 * wrote to a stale path and then compared it against itself), and "the feature
 * is enabled but silently inert" is the same shape. If the symbol is on, the
 * board must have said where the LED is.
 */
#if DT_NODE_HAS_STATUS(DT_ALIAS(rgb_led0), okay)
#define RGB_BACKEND_STRIP 1
#include <zephyr/drivers/led_strip.h>
#elif DT_NODE_EXISTS(DT_ALIAS(rgb_pwm_red)) && \
	DT_NODE_EXISTS(DT_ALIAS(rgb_pwm_green)) && \
	DT_NODE_EXISTS(DT_ALIAS(rgb_pwm_blue))
#define RGB_BACKEND_PWM 1
#include <zephyr/drivers/pwm.h>
#else
#error "CONFIG_ANT_DONGLE_RGB_LED=y but devicetree names no LED: give either an enabled \
`rgb-led0` alias (a smart LED, see apps/dongle/rgb_feather.overlay) or all three of \
`rgb-pwm-red`, `rgb-pwm-green`, `rgb-pwm-blue` (see apps/dongle/rgb_xiao_nrf54lm20a.overlay)."
#endif

LOG_MODULE_REGISTER(ant_rgb_led, LOG_LEVEL_INF);

#if defined(RGB_BACKEND_STRIP)
static const struct device *const strip = DEVICE_DT_GET(DT_ALIAS(rgb_led0));

static bool out_ready(void)
{
	if (!device_is_ready(strip)) {
		LOG_ERR("rgb-led0 (%s) not ready; indicator disabled", strip->name);
		return false;
	}
	LOG_INF("rgb indicator up on %s", strip->name);
	return true;
}

static int out_write(const uint8_t rgb[3])
{
	struct led_rgb px = { .r = rgb[0], .g = rgb[1], .b = rgb[2] };

	return led_strip_update_rgb(strip, &px, 1);
}
#else /* RGB_BACKEND_PWM */
static const struct pwm_dt_spec pwm_ch[3] = {
	PWM_DT_SPEC_GET(DT_ALIAS(rgb_pwm_red)),
	PWM_DT_SPEC_GET(DT_ALIAS(rgb_pwm_green)),
	PWM_DT_SPEC_GET(DT_ALIAS(rgb_pwm_blue)),
};

static bool out_ready(void)
{
	for (int i = 0; i < 3; i++) {
		if (!pwm_is_ready_dt(&pwm_ch[i])) {
			LOG_ERR("rgb pwm channel %d (%s) not ready; indicator disabled",
				i, pwm_ch[i].dev->name);
			return false;
		}
	}
	LOG_INF("rgb indicator up on %s (pwm)", pwm_ch[0].dev->name);
	return true;
}

static int out_write(const uint8_t rgb[3])
{
	int ret = 0;

	for (int i = 0; i < 3; i++) {
		uint32_t pulse = (uint32_t)(((uint64_t)pwm_ch[i].period * rgb[i]) / 255u);
		int r = pwm_set_pulse_dt(&pwm_ch[i], pulse);

		if (r != 0 && ret == 0) {
			ret = r;
		}
	}
	return ret;
}
#endif /* RGB_BACKEND_PWM */

/* Pulse and blink periods for the override modes. */
#define PULSE_PERIOD_MS 3000u
#define BLINK_PERIOD_MS  500u

static atomic_t rgb_mode = ATOMIC_INIT(ANT_RGB_LED_ACTIVITY);

void ant_rgb_led_set_mode(enum ant_rgb_led_mode mode)
{
	atomic_set(&rgb_mode, (atomic_val_t)mode);
}

#define TICK_MS        CONFIG_ANT_DONGLE_RGB_LED_TICK_MS

/*
 * Exponential moving average shift. 1/32 at a 25 ms tick is a time constant of
 * about 0.8 s, which is the point of the whole filter: a single packet arriving
 * inside one 25 ms tick is an instantaneous rate of 40 packets/second, so the
 * unsmoothed signal is pure spikes and would strobe rather than rotate.
 */
#define EWMA_SHIFT     5u

static void ant_rgb_led_thread(void *a, void *b, void *c)
{
	uint8_t rgb[3] = { 0 };
	uint32_t hue_q = 0u;
	uint32_t t_ms = 0u;
	uint32_t rate_mpps = 0u;
	bool complained = false;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	/*
	 * Give up rather than retry. A strip that is not ready at this point
	 * will not become ready later, and a thread spinning on it would be a
	 * wakeup per tick forever for no output.
	 */
	if (!out_ready()) {
		return;
	}

	while (1) {
		uint32_t n = (uint32_t)atomic_clear(&ant_activity_pkts);
		uint32_t inst_mpps = n * (1000u * 1000u / TICK_MS);

		/*
		 * Asymmetric on purpose. The rise rounds up so the first packet
		 * after a quiet spell moves the wheel visibly within a tick or
		 * two; the decay does not, so a single dropped packet does not
		 * pull the speed back down.
		 */
		if (inst_mpps > rate_mpps) {
			rate_mpps += ((inst_mpps - rate_mpps) +
				      ((1u << EWMA_SHIFT) - 1u)) >> EWMA_SHIFT;
		} else {
			rate_mpps -= (rate_mpps - inst_mpps) >> EWMA_SHIFT;
		}

		hue_q += ant_rgb_led_hue_step(rate_mpps, TICK_MS);
		if (hue_q >= ANT_RGB_LED_HUE_Q_MAX) {
			hue_q -= ANT_RGB_LED_HUE_Q_MAX;
		}

		/*
		 * The activity measurement above runs in every mode, so handing
		 * the LED back to ANT_RGB_LED_ACTIVITY resumes at the current
		 * rate rather than ramping up from zero.
		 */
		const uint8_t val = CONFIG_ANT_DONGLE_RGB_LED_BRIGHTNESS;

		t_ms += TICK_MS;
		switch ((enum ant_rgb_led_mode)atomic_get(&rgb_mode)) {
		case ANT_RGB_LED_PULSE_BLUE:
			rgb[0] = 0u;
			rgb[1] = 0u;
			rgb[2] = ant_rgb_led_pulse_level(t_ms, PULSE_PERIOD_MS, val);
			break;
		case ANT_RGB_LED_BLINK_WHITE: {
			uint8_t w = ant_rgb_led_blink_on(t_ms, BLINK_PERIOD_MS) ? val : 0u;

			rgb[0] = w;
			rgb[1] = w;
			rgb[2] = w;
			break;
		}
		default:
			ant_rgb_led_hue_to_rgb(hue_q >> ANT_RGB_LED_HUE_FRAC_BITS,
					       val, rgb);
			break;
		}

		int ret = out_write(rgb);

		/*
		 * Logged once. A per-tick error message at 40 Hz would flood the
		 * deferred log and drop the messages that matter.
		 */
		if (ret != 0 && !complained) {
			complained = true;
			LOG_ERR("rgb LED update failed: %d", ret);
		}

		k_sleep(K_MSEC(TICK_MS));
	}
}

K_THREAD_DEFINE(ant_rgb_led_tid, CONFIG_ANT_DONGLE_RGB_LED_STACK_SIZE,
		ant_rgb_led_thread, NULL, NULL, NULL,
		CONFIG_ANT_DONGLE_RGB_LED_PRIO, 0, 0);
