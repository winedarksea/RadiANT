/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_glue.h - the parts of apps/bike_light that join radiant_light_master
 * to the pattern clock and the build settings, pure so that tests/clock
 * covers them on native_sim. Callers hold the app's lock.
 *
 * Order on an EVENT_TX (ANT's buffered model: the frame loaded on an event
 * goes out a period later): tick for the message that just went, THEN build
 * the next one. Built first, a phase marker would carry the count one
 * message short and every secondary would run a period (~125 ms) behind.
 */

#ifndef LIGHT_GLUE_H_
#define LIGHT_GLUE_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_light_master.h>
#include <radiant/radiant_profile_light.h>

#include "light_clock.h"

/* The modes the light advertises: steady, slow flash, fast flash (Table
 * 5-1's 1, 6, 7), and the RadiANT Beacon pair 63/62. */
#define BIKE_LIGHT_STD_MODES                                                                   \
	(RADIANT_PROFILE_LIGHT_MODE_BIT(1) | RADIANT_PROFILE_LIGHT_MODE_BIT(6) |               \
	 RADIANT_PROFILE_LIGHT_MODE_BIT(7))
#define BIKE_LIGHT_BEACON_MODES true

/* A constant expression: radiant_light_master_init() takes `m` as the
 * initial mode with the two settings above. */
#define BIKE_LIGHT_MODE_ADVERTISED(m)                                                          \
	((m) == 0 ||                                                                           \
	 ((m) <= RADIANT_PROFILE_LIGHT_MODE_STANDARD_LAST &&                                   \
	  ((BIKE_LIGHT_STD_MODES >> ((m) & 15)) & 1) != 0) ||                                  \
	 (BIKE_LIGHT_BEACON_MODES &&                                                           \
	  ((m) == RADIANT_LIGHT_MODE_BEACON || (m) == RADIANT_LIGHT_MODE_BEACON_STEADY)))

/* A transmission of the reference channel: the ticks it owes. */
static inline void light_tx_ticks(struct radiant_light_master *lm, struct light_clock *clk,
				  uint32_t now_us)
{
	for (uint32_t n = light_clock_tx(clk, now_us); n > 0u; n--) {
		radiant_light_master_tick(lm);
	}
}

/* A main light's shared-channel EVENT_TX: tick, then the frame for the next
 * message (radiant_light_master_next_shared()'s return). */
static inline int light_main_shared_tx(struct radiant_light_master *lm, struct light_clock *clk,
				       uint32_t now_us, uint8_t *body, bool *acked)
{
	int rc = radiant_light_master_next_shared(lm, body, acked);

	light_tx_ticks(lm, clk, now_us);
	return rc;
}

/* A secondary's received shared frame: the frame first, then its tick (the
 * main ticked for the message before it built the marker it carries). */
static inline int light_secondary_rx(struct radiant_light_master *lm, struct light_clock *clk,
				     uint32_t now_us, const uint8_t *frame)
{
	int rc = radiant_light_master_rx_shared(lm, frame);

	if (light_clock_event(clk, now_us, true)) {
		radiant_light_master_tick(lm);
	}
	return rc;
}

#endif /* LIGHT_GLUE_H_ */
