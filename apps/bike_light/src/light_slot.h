/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_slot.h - a secondary's own 0x23 slot, kept away from its main
 * light's two: the shared 0x24 slot and the main's own 0x23. Pure, so that
 * tests/clock covers it on native_sim; apps/bike_light and the lights in
 * radiant/port/light run it.
 *
 * A secondary's 0x23 master and its main's shared slot repeat at one period
 * on two crystals, so they slide through each other at the crystals'
 * difference. Met, the radio serves one of them: both lose frames for
 * minutes and the secondary loses its main (bench, 2026-12-17, a PB-03F
 * under a Varia: 880 CRC errors, then 16 misses and a search).
 *
 * The main's own 0x23 is kept clear too: a controller hears both lights with
 * one radio. Should it lose the main that way, its keep-alives stop and the main
 * ends the network after two minutes. That is likely, not shown on the bench:
 * in two tries on 2026-12-29 with a slot moved to half a period, where the main's is,
 * a controller kept the main for the 25-40 s watched. A secondary does not hear that
 * slot. A RadiANT main opens its shared channel half a period from it
 * (to about 2 ms), so it is taken to be there. Another maker's main may have
 * it elsewhere: that place is then avoided for nothing, and the main's real
 * slot is not.
 *
 * Once a second the light measures the gap between its grid and the shared
 * one. Within LIGHT_SLOT_GUARD_US of the shared slot, or
 * LIGHT_SLOT_MAIN_GUARD_US of the main's 0x23, it closes the 0x23 channel and
 * reopens it at the place of its light index, between the two. That costs one
 * silent period: at 40 ppm at most about every 6.5 min for lights 2 and 3, 4.3 min
 * for 4 to 7 and 2.2 min for 8 and 9.
 *
 * Two secondaries that move never land on each other, as their indices
 * differ. One that moves can land on one that did not need to, and any two can
 * drift through each other: neither can tell. A controller
 * then hears those two lights' own channels badly for a while; the network does not
 * use them.
 *
 * Times are a free-running microsecond clock (it may wrap); 0 means "no
 * frame yet". Both stamps are taken in the same context (the radio event),
 * so their latencies cancel.
 */

#ifndef LIGHT_SLOT_H_
#define LIGHT_SLOT_H_

#include <stdbool.h>
#include <stdint.h>

#include "light_clock.h"

/* Closer than this to the shared slot, the 0x23 slot moves: a sixth of a
 * period, about 21 ms, well past a frame and its reply window on each side. */
#define LIGHT_SLOT_GUARD_US (LIGHT_CLOCK_PERIOD_US / 6u)
/* And closer than this, about 10 ms, to the main's 0x23. Less, to leave room for
 * eight places: only the controller's radio has to serve both. */
#define LIGHT_SLOT_MAIN_GUARD_US (LIGHT_CLOCK_PERIOD_US / 12u)
/* The places are this far apart, about 5 ms. Wider would put the last lights on
 * the guards, where they would move all the time. A Garmin stick that searched for a light was slow or failed when another
 * light's slot was within about 3 ms (an estimate from how often: 7 of 64 tries with two
 * other lights sending, 0 of 50 without; bench, 2026-12-29). */
#define LIGHT_SLOT_STEP_US (LIGHT_CLOCK_PERIOD_US / 24u)
/* How often the gap is measured. */
#define LIGHT_SLOT_CHECK_US 1000000u
/* A stamp older than this places no grid (a slot skipped keeps its grid,
 * so a second-old frame still does). */
#define LIGHT_SLOT_FRESH_US 10000000u
/* The 0x23 channel's first frame may come this much past half a period. */
#define LIGHT_SLOT_SLACK_US 2000u

/* Distance between two slot grids of one period: 0 to half a period. The
 * two times are seconds apart, so 32 bits hold the difference (and the M0
 * has no divider: 64-bit division costs 1 KB). */
static inline uint32_t light_slot_gap_us(uint32_t a, uint32_t b)
{
	int32_t  d = (int32_t)(a - b) % (int32_t)LIGHT_CLOCK_PERIOD_US;
	uint32_t g = (uint32_t)(d < 0 ? d + (int32_t)LIGHT_CLOCK_PERIOD_US : d);

	return g > LIGHT_CLOCK_PERIOD_US / 2u ? LIGHT_CLOCK_PERIOD_US - g : g;
}

/* How long after the shared slot the light with this index puts its 0x23
 * slot. In steps, the shared slot is at 0 and 24 with its guard to 4 and from 20,
 * and the main's 0x23 at 12 with its guard from 10 to 14. A RadiANT main has at
 * most eight secondaries, 2 to 9: each has a place of its own, the first ones in the
 * middle of the two gaps, where drift takes longest to bring them to a guard. */
static inline uint32_t light_slot_place_us(uint8_t index)
{
	static const uint8_t place[8] = {7u, 17u, 8u, 16u, 6u, 18u, 9u, 15u};

	return place[(index - 2u) & 7u] * LIGHT_SLOT_STEP_US;
}

/* True when the 0x23 slot must move: both channels sent or heard a frame
 * lately, and their grids are within the guard, or so near half a period
 * apart that the light is on its main's 0x23. */
static inline bool light_slot_crossing(uint32_t now, uint32_t light_tx_at, uint32_t shared_rx_at)
{
	uint32_t gap;

	if (shared_rx_at == 0u || (uint32_t)(now - shared_rx_at) > LIGHT_SLOT_FRESH_US ||
	    light_tx_at == 0u || (uint32_t)(now - light_tx_at) > LIGHT_SLOT_FRESH_US) {
		return false;
	}
	gap = light_slot_gap_us(light_tx_at, shared_rx_at);
	return gap < LIGHT_SLOT_GUARD_US ||
	       gap > LIGHT_CLOCK_PERIOD_US / 2u - LIGHT_SLOT_MAIN_GUARD_US;
}

/* The 0x23 channel closed for the move and opens at `now`: its first frame
 * comes a period plus the offset later (radiant_channel.h), and must land
 * on the place of this light's index. The offset in microseconds, at least
 * the slack and under a period plus the slack. With no fresh shared frame
 * (the main was lost while the channel closed) any phase will do. */
static inline uint32_t light_slot_reopen_us(uint32_t now, uint32_t shared_rx_at, uint8_t index)
{
	uint32_t at = shared_rx_at + light_slot_place_us(index);

	if (shared_rx_at == 0u || (uint32_t)(now - shared_rx_at) > LIGHT_SLOT_FRESH_US) {
		return LIGHT_SLOT_SLACK_US;
	}

	/* The first frame cannot come before a period (and the slack) from
	 * now: step whole periods to the first grid point past that. The
	 * stamp is at most LIGHT_SLOT_FRESH_US old, so about 80 steps. */
	while ((int32_t)(at - (now + LIGHT_CLOCK_PERIOD_US + LIGHT_SLOT_SLACK_US)) < 0) {
		at += LIGHT_CLOCK_PERIOD_US;
	}
	return at - now - LIGHT_CLOCK_PERIOD_US;
}

/* The open offset in 1/32768 s, as radiant_ant_channel_open_with_offset()
 * takes it. In 32 bits: off_us is under 130 ms here and at most two periods,
 * 249 ms, in light_beacon_send(); the product fits up to 1 s. */
static inline uint16_t light_slot_offset_counts(uint32_t off_us)
{
	return (uint16_t)(off_us * 4096u / 125000u);
}

#endif /* LIGHT_SLOT_H_ */
