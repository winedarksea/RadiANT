/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_slot.h - a secondary's own 0x23 slot, kept away from its main
 * light's shared 0x24 slot. Pure, so that tests/clock covers it on
 * native_sim; apps/bike_light and the PHY62xx light run it.
 *
 * A secondary's 0x23 master and its main's shared slot repeat at one period
 * on two crystals, so they slide through each other at the crystals'
 * difference. Met, the radio serves one of them: both lose frames for
 * minutes and the secondary loses its main (bench, 2026-12-17, a PB-03F
 * under a Varia: 880 CRC errors, then 16 misses and a search). Once a
 * second the light measures the gap between the two grids; within
 * LIGHT_SLOT_GUARD_US it closes the 0x23 channel and reopens it half a
 * period from the shared slot. That costs one silent period, at most about
 * every 17 min at 40 ppm.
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

/* Closer than this, the 0x23 slot moves: a sixth of a period, about 21 ms,
 * well past a frame and its reply window on each side. */
#define LIGHT_SLOT_GUARD_US (LIGHT_CLOCK_PERIOD_US / 6u)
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

/* True when the 0x23 slot must move: both channels sent or heard a frame
 * lately, and their grids are within the guard. */
static inline bool light_slot_crossing(uint32_t now, uint32_t light_tx_at, uint32_t shared_rx_at)
{
	if (shared_rx_at == 0u || (uint32_t)(now - shared_rx_at) > LIGHT_SLOT_FRESH_US ||
	    light_tx_at == 0u || (uint32_t)(now - light_tx_at) > LIGHT_SLOT_FRESH_US) {
		return false;
	}
	return light_slot_gap_us(light_tx_at, shared_rx_at) < LIGHT_SLOT_GUARD_US;
}

/* The 0x23 channel closed for the move and opens at `now`: its first frame
 * comes a period plus the offset later (radiant_channel.h), and must land
 * half a period from the shared grid. The offset in microseconds, at least
 * the slack and under a period plus the slack. With no fresh shared frame
 * (the main was lost while the channel closed) any phase will do. */
static inline uint32_t light_slot_reopen_us(uint32_t now, uint32_t shared_rx_at)
{
	uint32_t at = shared_rx_at + LIGHT_CLOCK_PERIOD_US / 2u;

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
