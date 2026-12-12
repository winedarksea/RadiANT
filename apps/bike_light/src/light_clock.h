/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_clock.h - when the light's pattern clock ticks (one tick per message
 * of the reference channel, radiant_light_master_tick()), pure so that
 * tests/clock covers it on native_sim.
 *
 * A main light (or a light with no network) ticks on each EVENT_TX of its
 * reference channel: those come once per message, from the radio. A
 * secondary hears only the shared frames addressed to it or to every light,
 * so it ticks on a local timer at the channel period and re-locks the timer
 * to each frame it receives (docs/device-profiles.md 3.21, "Pattern clock").
 * A received frame that comes within half a period of the last tick is the
 * message that tick already counted (the timer ran a little early): it moves
 * the tick's time to the frame and does not tick again. `now_us` is any
 * free-running microsecond clock; it may wrap.
 */

#ifndef LIGHT_CLOCK_H_
#define LIGHT_CLOCK_H_

#include <stdbool.h>
#include <stdint.h>

/* 4084 / 32768 s, the 0x23 and 0x24 channel period. */
#define LIGHT_CLOCK_PERIOD_US 124634u

struct light_clock {
	uint32_t last_us; /* time of the last tick: level() is measured from it */
	bool     have;
};

/* A message boundary: an EVENT_TX, a timer expiry (`rx` false), or a
 * received shared frame (`rx` true). True when the caller must tick. */
static inline bool light_clock_event(struct light_clock *c, uint32_t now_us, bool rx)
{
	if (c->have && (uint32_t)(now_us - c->last_us) < LIGHT_CLOCK_PERIOD_US / 2u) {
		if (rx) {
			c->last_us = now_us; /* re-lock to the frame */
		}
		return false;
	}
	c->last_us = now_us;
	c->have = true;
	return true;
}

/* Microseconds since the last tick, for radiant_light_master_level(). */
static inline uint32_t light_clock_since(const struct light_clock *c, uint32_t now_us)
{
	return c->have ? (uint32_t)(now_us - c->last_us) : 0u;
}

#endif /* LIGHT_CLOCK_H_ */
