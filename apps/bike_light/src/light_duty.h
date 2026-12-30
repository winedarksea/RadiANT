/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_duty.h - how bright a dimmable bike light is: the PWM duty for the
 * light's mode, the level radiant_light_master_output() gives, the light's
 * intensity (the apply() callback's) and its active overrides. Pure so that
 * tests/clock covers it on native_sim. It needs only <stdint.h> and two
 * radiant headers, so a light on another part (the PHY6222, the CH572) includes it unchanged;
 * only the PWM write is the port's own.
 *
 * The rule:
 * - level OFF is dark (0);
 * - a brake (the page 34 brake or the light's own) is full bright (255),
 *   whatever the intensity: a brake light is never dimmed;
 * - in the steady modes 1-5 the intensity alone sets the duty: 255 x
 *   intensity %, so that steady 80/60/40/20 % is what its name says. Their
 *   LOW and MED levels, which a page 5 needs, would dim them twice;
 * - otherwise 255 x intensity % x the level's weight (LOW 15 %, MED 2/3,
 *   HIGH 1), rounded. LOW is the glow between the flashes of mode 62, and
 *   what a maker's own mode or override shows at LOW. Linear, no gamma: the plain reading of "intensity %".
 *   Intensity 0-100 is taken as is; AUTO, BRAKE, INVALID and anything above
 *   100 count as 100 (this light has no sensor to pick a level by);
 * - a lit level never rounds to dark: the least is 1, so a controller's
 *   intensity 0 on a light that is on gives the dimmest glow, not off.
 *
 * Every port's PWM write must never mask interrupts (no irq_lock(), no
 * bit-banged output with interrupts off). The radio's slot handler must run
 * on time, as apps/common/ant_rgb_led.c explains for its PWM backend. On the
 * PHY6222 it matters more: that part times its 2190 us reply in software.
 */

#ifndef LIGHT_DUTY_H_
#define LIGHT_DUTY_H_

#include <stdint.h>

#include <radiant/radiant_light_master.h>
#include <radiant/radiant_profile_light.h>

#define LIGHT_DUTY_MAX 255u

/* The levels' weights, out of 255. LOW is a judgement: low enough that mode
 * 62's flash stands out, high enough that the light never seems to go out. */
#define LIGHT_DUTY_WEIGHT_LOW 38u
#define LIGHT_DUTY_WEIGHT_MED 170u

static inline uint8_t light_duty(uint8_t mode, uint8_t level, uint8_t intensity,
				 uint8_t overrides)
{
	const uint8_t brake = (uint8_t)((1u << RADIANT_LIGHT_OVR_BRAKE) |
					(1u << RADIANT_LIGHT_OVR_BRAKE_LOCAL));
	uint32_t pct = intensity <= 100u ? intensity : 100u;
	uint32_t weight;
	uint32_t d;

	if (level == RADIANT_PROFILE_LIGHT_LEVEL_OFF) {
		return 0u;
	}
	if ((overrides & brake) != 0u) {
		return LIGHT_DUTY_MAX;
	}
	if (level > RADIANT_PROFILE_LIGHT_LEVEL_HIGH ||
	    (mode >= RADIANT_PROFILE_LIGHT_MODE_STEADY_100 &&
	     mode <= RADIANT_PROFILE_LIGHT_MODE_STEADY_20)) {
		level = RADIANT_PROFILE_LIGHT_LEVEL_HIGH;
	}
	weight = level == RADIANT_PROFILE_LIGHT_LEVEL_LOW   ? LIGHT_DUTY_WEIGHT_LOW
		 : level == RADIANT_PROFILE_LIGHT_LEVEL_MED ? LIGHT_DUTY_WEIGHT_MED
							    : LIGHT_DUTY_MAX;
	/* weight x pct/100, rounded to nearest. */
	d = (pct * weight + 50u) / 100u;
	return (uint8_t)(d == 0u ? 1u : d);
}

#endif /* LIGHT_DUTY_H_ */
