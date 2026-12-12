/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The activity-rate curve. See ant_rgb_led_curve.h for why this is a separate
 * translation unit; keep it free of Zephyr headers and Kconfig symbols, or the
 * test application stops being able to link it.
 */

#include "ant_rgb_led_curve.h"

#include <stddef.h>

/*
 * The curve, in milli-packets/second against milliseconds per full rotation.
 * An ANT+ sensor on a standard channel period broadcasts at about 4 Hz, so the
 * rate axis reads roughly as: nothing, one sensor, four sensors, ten or more.
 *
 * Milli-units rather than whole packets/second because the render loop's moving
 * average lives on this scale, and at one sensor the entire signal is four
 * counts - rounding that to an integer packet rate would quantise the low end
 * of the curve into three or four visible steps instead of a smooth ramp.
 */
struct rate_point {
	uint32_t rate_mpps;
	uint32_t period_ms;
};

static const struct rate_point curve[] = {
	{     0u, 20000u },
	{  4000u,  8000u },
	{ 16000u,  2000u },
	{ 40000u,   750u },
};

#define CURVE_LAST (sizeof(curve) / sizeof(curve[0]) - 1u)

uint32_t ant_rgb_led_period_ms(uint32_t rate_mpps)
{
	if (rate_mpps >= curve[CURVE_LAST].rate_mpps) {
		return curve[CURVE_LAST].period_ms;
	}

	for (size_t i = 1u; i <= CURVE_LAST; i++) {
		if (rate_mpps < curve[i].rate_mpps) {
			const struct rate_point *lo = &curve[i - 1u];
			const struct rate_point *hi = &curve[i];
			uint32_t span = hi->rate_mpps - lo->rate_mpps;
			uint32_t drop = lo->period_ms - hi->period_ms;

			return lo->period_ms -
			       (uint32_t)(((uint64_t)drop *
					   (rate_mpps - lo->rate_mpps)) / span);
		}
	}

	/* Unreachable: the loop covers every rate below the last breakpoint. */
	return curve[CURVE_LAST].period_ms;
}

uint32_t ant_rgb_led_hue_step(uint32_t rate_mpps, uint32_t tick_ms)
{
	uint32_t period_ms = ant_rgb_led_period_ms(rate_mpps);

	return (uint32_t)(((uint64_t)ANT_RGB_LED_HUE_Q_MAX * tick_ms) / period_ms);
}

uint32_t ant_activity_gap_ms(uint32_t rate_mpps, uint32_t gap_idle_ms)
{
	uint32_t idle_period_ms = ant_rgb_led_period_ms(0u);
	uint32_t period_ms = ant_rgb_led_period_ms(rate_mpps);
	uint32_t gap_ms;

	/* Read from the curve rather than written as 20000, so that retuning
	 * the breakpoints for the NeoPixel cannot silently rescale the mono
	 * LED. The identity gap_ms(0, x) == x is what makes the Kconfig knob
	 * mean one thing in both modes, and it has to hold by construction, not
	 * because two numbers currently agree.
	 */
	gap_ms = (uint32_t)(((uint64_t)period_ms * gap_idle_ms) /
			    idle_period_ms);

	/* The caller sleeps for this. Zero is a spin, not a fast blink - and it
	 * is reachable honestly, at the busy end of the curve with a small
	 * gap_idle_ms.
	 */
	return (gap_ms == 0u) ? 1u : gap_ms;
}

void ant_rgb_led_hue_to_rgb(uint32_t hue, uint8_t val, uint8_t out[3])
{
	uint32_t sector = (hue >> 8) % ANT_RGB_LED_HUE_SECTORS;
	uint32_t frac = hue & 0xffu;
	uint8_t up = (uint8_t)((frac * val) / 255u);
	uint8_t down = (uint8_t)(val - up);

	switch (sector) {
	case 0u:  out[0] = val;  out[1] = up;   out[2] = 0u;   break;
	case 1u:  out[0] = down; out[1] = val;  out[2] = 0u;   break;
	case 2u:  out[0] = 0u;   out[1] = val;  out[2] = up;   break;
	case 3u:  out[0] = 0u;   out[1] = down; out[2] = val;  break;
	case 4u:  out[0] = up;   out[1] = 0u;   out[2] = val;  break;
	default:  out[0] = val;  out[1] = 0u;   out[2] = down; break;
	}
}

uint8_t ant_rgb_led_pulse_level(uint32_t t_ms, uint32_t period_ms, uint8_t val)
{
	uint32_t half = period_ms / 2u;
	uint32_t ph = t_ms % period_ms;

	if (half == 0u) {
		return val;
	}
	if (ph > half) {
		ph = period_ms - ph;
	}
	if (ph > half) {
		ph = half;
	}
	return (uint8_t)((ph * val) / half);
}

int ant_rgb_led_blink_on(uint32_t t_ms, uint32_t period_ms)
{
	return (t_ms % period_ms) < (period_ms / 2u);
}
