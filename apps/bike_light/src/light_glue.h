/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_glue.h - the parts of apps/bike_light that join radiant_light_master
 * to the pattern clock and the build settings, pure so that tests/clock
 * covers them on native_sim. Callers hold the app's lock.
 *
 * Order on a main's EVENT_TX (ANT's buffered model: the frame loaded on an
 * event goes out a period later): tick for the message that just went, THEN
 * build the next one; a marker carries the count of the message it goes out
 * in. A marker a message late makes every secondary hold its flash for 125 ms,
 * and the next one, a second later, puts it right. Two things would make it late: the event
 * handled after the next slot was booked (CONFIG_RADIANT_MASTER_LATE_WRITE
 * still changes that slot), and a slot that did not run
 * (light_main_shared_skipped(), which needs that option too). A slot refused by
 * another radio user (MPSL) is not reported, so it is not covered.
 *
 * Order on a secondary's received frame: count the message first, THEN
 * the frame, so a marker sets the count of the message it came in. Its
 * timer and the frame land at nearly the same moment, in either order; both
 * orders give the same lock (light_clock.h does not count a message
 * twice).
 */

#ifndef LIGHT_GLUE_H_
#define LIGHT_GLUE_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_light_beacon.h>
#include <radiant/radiant_light_master.h>
#include <radiant/radiant_profile_light.h>

#include "light_clock.h"

/* The modes the light advertises: steady, slow flash, fast flash (Table
 * 5-1's 1, 6, 7), and the RadiANT Beacon pair 63/62. A light that dims
 * (CONFIG_BIKE_LIGHT_PWM, light_duty.h) adds steady 80/60/40/20 % (2-5),
 * which radiant_light_master gives those intensities.
 *
 * CONFIG_BIKE_LIGHT_STEADY_ONLY leaves out everything that flashes: modes 6
 * and 7 and the Beacon pair. What the light does not advertise,
 * radiant_light_master refuses, from a controller, the button or flash. */
#if defined(CONFIG_BIKE_LIGHT_PWM)
#define BIKE_LIGHT_DIM_MODES                                                                   \
	(RADIANT_PROFILE_LIGHT_MODE_BIT(2) | RADIANT_PROFILE_LIGHT_MODE_BIT(3) |               \
	 RADIANT_PROFILE_LIGHT_MODE_BIT(4) | RADIANT_PROFILE_LIGHT_MODE_BIT(5))
#else
#define BIKE_LIGHT_DIM_MODES 0
#endif
#if defined(CONFIG_BIKE_LIGHT_STEADY_ONLY)
#define BIKE_LIGHT_FLASH_MODES  0
#define BIKE_LIGHT_BEACON_MODES false
#else
#define BIKE_LIGHT_FLASH_MODES                                                                 \
	(RADIANT_PROFILE_LIGHT_MODE_BIT(6) | RADIANT_PROFILE_LIGHT_MODE_BIT(7))
#define BIKE_LIGHT_BEACON_MODES true
#endif
#define BIKE_LIGHT_STD_MODES                                                                   \
	(RADIANT_PROFILE_LIGHT_MODE_BIT(1) | BIKE_LIGHT_FLASH_MODES | BIKE_LIGHT_DIM_MODES)
/* Mode 61, dark except when braking. */
#if defined(CONFIG_BIKE_LIGHT_BRAKE_ONLY_MODE)
#define BIKE_LIGHT_BRAKE_ONLY true
#else
#define BIKE_LIGHT_BRAKE_ONLY false
#endif

/* A constant expression: radiant_light_master_init() takes `m` as the
 * initial mode with the settings above. */
#define BIKE_LIGHT_MODE_ADVERTISED(m)                                                          \
	((m) == 0 ||                                                                           \
	 ((m) <= RADIANT_PROFILE_LIGHT_MODE_STANDARD_LAST &&                                   \
	  ((BIKE_LIGHT_STD_MODES >> ((m) & 15)) & 1) != 0) ||                                  \
	 (BIKE_LIGHT_BEACON_MODES &&                                                           \
	  ((m) == RADIANT_LIGHT_MODE_BEACON || (m) == RADIANT_LIGHT_MODE_BEACON_STEADY)) ||  \
	 (BIKE_LIGHT_BRAKE_ONLY && (m) == RADIANT_LIGHT_MODE_BRAKE_ONLY))

/* Whether the mode kept in flash is one to start in: not off, and one this
 * build still has. */
static inline bool light_mode_kept(uint8_t mode)
{
	return mode != 0u && BIKE_LIGHT_MODE_ADVERTISED(mode);
}

/* A message of the reference channel, sent or received: the ticks it owes, and on
 * a new grid the part of a period on top. A group correction waits for the last
 * tick, which is now: from an earlier one it would change what was already shown. */
static inline void light_event_ticks(struct radiant_light_master *lm, struct light_clock *clk,
				     uint32_t now_us)
{
	uint32_t rest;
	uint32_t n = light_clock_event(clk, now_us, &rest);
	bool corr = lm->corr_set;

	if (rest != 0u) {
		radiant_light_master_run_on(lm, rest);
	}
	for (; n > 0u; n--) {
		lm->corr_set = corr && n == 1u;
		radiant_light_master_tick(lm);
	}
}

/* A main light's shared-channel EVENT_TX: tick, then the frame for the next
 * message (radiant_light_master_next_shared()'s return). */
static inline int light_main_shared_tx(struct radiant_light_master *lm, struct light_clock *clk,
				       uint32_t now_us, uint8_t *body, bool *acked)
{
	light_event_ticks(lm, clk, now_us);
	return radiant_light_master_next_shared(lm, body, acked);
}

/* A main light's shared slot did not run (EVENT_CHANNEL_COLLISION), and `body`,
 * the frame for it, goes out a period later. True when it is a marker: then it
 * carries the later message's count now, and the caller writes it again. The
 * ticks need nothing: the next EVENT_TX owes two. */
static inline bool light_main_shared_skipped(uint8_t *body)
{
	if (body[1] != RADIANT_LIGHT_PAGE_PHASE) {
		return false;
	}
	if (++body[5] == 0u) { /* the count, 16 bits, low byte first */
		body[6]++;
	}
	return true;
}

/* A secondary's received shared frame: its message counted first (unless
 * the timer already did), then the frame. */
static inline int light_secondary_rx(struct radiant_light_master *lm, struct light_clock *clk,
				     uint32_t now_us, const uint8_t *frame)
{
	light_event_ticks(lm, clk, now_us);
	return radiant_light_master_rx_shared(lm, frame);
}

/*
 * Group sync (radiant_light_sync.h). Every time here is on ONE clock: the
 * radio's (radiant_radio_now()), since a heard beacon (light_beacon.h) is
 * placed by its radio RX timestamp, which is that clock modulo 2 s in
 * 1/32768 s.
 */

/* A frame the group scan heard: `body` (8 bytes), received at `rx_ticks`
 * (1/32768 s, mod 2 s); `now_us` and `now_ticks` are the same radio clock
 * now. Not a beacon: ignored. */
static inline void light_group_rx(struct radiant_light_master *lm, struct radiant_light_sync *s,
				  const struct light_clock *clk, uint32_t now_us,
				  uint16_t now_ticks, const uint8_t *body, uint16_t rx_ticks)
{
	struct radiant_light_group g;
	uint16_t since_rx = (uint16_t)(now_ticks - rx_ticks);
	uint16_t own_now;
	uint16_t dev;

	if (radiant_light_beacon_decode(body, &g, &dev) != 0) {
		return;
	}
	own_now = radiant_light_master_cycle_pos(lm, light_clock_since(clk, now_us));
	radiant_light_sync_heard(s, dev, &g, (int16_t)(uint16_t)(own_now - since_rx - g.pos));
}

/* Housekeeping, every ~100 ms: the sync module's schedule, its correction
 * applied to the light, and what the light's beacon carries. True while the
 * scan window should be open. */
static inline bool light_group_step(struct radiant_light_master *lm, struct radiant_light_sync *s,
				    uint32_t now_ms)
{
	int32_t c;
	uint16_t domain;
	uint8_t age;
	bool open = radiant_light_sync_step(s, now_ms, radiant_light_master_group_role(lm),
					    lm->main_device, radiant_light_master_group_busy(lm));

	if (radiant_light_sync_take(s, &c)) {
		radiant_light_master_group_correct(lm, c);
	}
	if (radiant_light_sync_take_drift(s, &c)) {
		radiant_light_master_group_drift(lm, c);
	}
	/* A correction just taken may have started a hold: no beacon until done. */
	if (!radiant_light_master_group_busy(lm) && radiant_light_sync_advert(s, &domain, &age)) {
		radiant_light_master_group_set(lm, domain, age);
	} else {
		radiant_light_master_group_set(lm, 0u, 0u);
	}
	return open;
}

#endif /* LIGHT_GLUE_H_ */
