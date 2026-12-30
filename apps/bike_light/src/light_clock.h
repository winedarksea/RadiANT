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
 * A received frame soon after a tick is the message that tick already counted.
 * `now_us` is any free-running microsecond clock; it may wrap.
 *
 * The three message grids (the 0x23 frames, the main's 0x24 frames, the frames
 * a secondary receives) have nothing to do with each other. When a light goes
 * from one to another (light_clock_new_grid()), its pattern runs on by the time
 * that passed, not by whole messages. Until 2026-12-30 it jumped by the grids'
 * difference, up to a whole period.
 *
 * Events are handled late, by up to 5 ms on a CH572. A late one must not move
 * the pattern: a boundary is taken as later than expected only by what two
 * crystals can drift. On a new grid nothing is expected yet, so the first event
 * may be late unseen. The next LIGHT_CLOCK_SETTLE show it: one that comes
 * earlier than expected corrects the grid and leaves the pattern alone. What
 * stays is the lateness of the most punctual of those events, less that of the
 * grid before.
 */

#ifndef LIGHT_CLOCK_H_
#define LIGHT_CLOCK_H_

#include <stdbool.h>
#include <stdint.h>

/* 4084 / 32768 s, the 0x23 and 0x24 channel period. */
#define LIGHT_CLOCK_PERIOD_US 124634u

/* The most messages counted at once: a long silence is not replayed. The
 * pattern still runs on by all of it. */
#define LIGHT_CLOCK_MAX_CATCHUP 16u
/* Events after the first of a new grid that may still show it was late. */
#define LIGHT_CLOCK_SETTLE 8u
/* 200 ppm of a period: two crystals, each +-50 ppm, with room. */
#define LIGHT_CLOCK_DRIFT_US 25u
/* An event earlier than expected by less than this is jitter. */
#define LIGHT_CLOCK_JITTER_US 50u

/* All 0 at the start: the pattern runs from the clock's 0. */
struct light_clock {
	uint32_t last_us; /* the last message boundary: level() is measured from it */
	uint8_t  known;   /* events of this grid so far, LIGHT_CLOCK_SETTLE + 1 at most */
	uint8_t  timed;   /* periods counted by the timer since an event */
	bool     off;     /* the last event was far from its place */
};

/* The next event is on another grid than the last. */
static inline void light_clock_new_grid(struct light_clock *c)
{
	c->known = 0u;
}

/* A message boundary the radio reported: a transmission of the reference channel
 * (EVENT_TX, or the transfer event that replaces it for an acknowledged message)
 * or a received shared frame. The ticks the caller owes: one per period since
 * the last boundary, so a message without an event is counted all the same, and
 * 0 for a frame whose message the timer counted. The pattern also runs on by
 * *rest_us (radiant_light_master_run_on()): 0 while the grid is the same. */
static inline uint32_t light_clock_event(struct light_clock *c, uint32_t now_us, uint32_t *rest_us)
{
	uint32_t el = now_us - c->last_us;
	int32_t late, drift;
	bool off = c->off;
	/* More likely late than early: an eighth of a period early at most. */
	uint32_t n = (el + LIGHT_CLOCK_PERIOD_US / 8u) / LIGHT_CLOCK_PERIOD_US;

	n = n < LIGHT_CLOCK_MAX_CATCHUP ? n : LIGHT_CLOCK_MAX_CATCHUP;
	late = (int32_t)(el - n * LIGHT_CLOCK_PERIOD_US);
	drift = (int32_t)((n + c->timed) * LIGHT_CLOCK_DRIFT_US);
	c->timed = 0u;
	c->last_us = now_us;
	*rest_us = 0u;
	/* Once: the loop stood still (a flash write). Twice: a main that moved. */
	c->off = late > (int32_t)(LIGHT_CLOCK_PERIOD_US / 8u);
	if (c->known == 0u || (off && c->off)) {
		c->known = 1u; /* another grid */
	} else {
		if (late > drift) {
			c->last_us -= (uint32_t)(late - drift);
		}
		if (c->known > LIGHT_CLOCK_SETTLE) {
			return n;
		}
		c->known++;
		if (late >= -drift - (int32_t)LIGHT_CLOCK_JITTER_US) {
			return n;
		}
	}
	if (late < 0) {
		if (n == 0u) {
			return 0u; /* before the last boundary: the clock went back */
		}
		late += (int32_t)LIGHT_CLOCK_PERIOD_US;
		n--;
	}
	*rest_us = (uint32_t)late;
	return n;
}

/* A secondary's timer ran out. True when the caller must tick: not when a frame
 * has just counted this message. The boundary is a period after the last, however
 * late this is handled. */
static inline bool light_clock_timer(struct light_clock *c, uint32_t now_us)
{
	uint32_t el = now_us - c->last_us;

	if (el < LIGHT_CLOCK_PERIOD_US / 2u) {
		return false;
	}
	c->last_us += el < LIGHT_CLOCK_PERIOD_US ? el : LIGHT_CLOCK_PERIOD_US;
	c->timed += c->timed != UINT8_MAX ? 1u : 0u;
	return true;
}

/* Microseconds since the last boundary, for radiant_light_master_level(). */
static inline uint32_t light_clock_since(const struct light_clock *c, uint32_t now_us)
{
	return now_us - c->last_us;
}

#endif /* LIGHT_CLOCK_H_ */
