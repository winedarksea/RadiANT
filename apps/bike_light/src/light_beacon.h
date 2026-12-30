/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_beacon.h - when a light sends its group sync beacon
 * (radiant_light_beacon.h) and what it carries, pure so that tests/clock
 * covers it on native_sim. Every time is the radio's clock in microseconds,
 * and may wrap.
 *
 * - The channel is opened for each beacon and closed after it. So every
 *   beacon has a place of its own, picked at random: with a fixed period, two
 *   lights whose frames, or whose own slots, met would stay deaf to each other
 *   until their crystals had drifted apart, which takes minutes.
 * - The place keeps clear of the light's own 0x23 slot and of the shared 0x24
 *   slot. It cannot know a place the 0x23 slot is about to move to
 *   (light_slot.h): a beacon booked before the move may meet the first frame
 *   there, and is then lost (tests/join).
 * - Nothing here waits for the beacon's EVENT_TX, which a full event queue can
 *   drop: the time alone says when the frame has gone out.
 * - It stops with the light's own 0x23 frames, and while the light has no
 *   phase to share. A light that starts to hold takes back the frame that is
 *   booked: that one says where the light would have been.
 */

#ifndef LIGHT_BEACON_H_
#define LIGHT_BEACON_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_light_beacon.h>
#include <radiant/radiant_wire.h>

#include "light_glue.h"
#include "light_slot.h"

/* RADIANT_LIGHT_BEACON_PERIOD as the channel layer rounds it. A frame goes out
 * this long after its channel opened, plus the offset it was opened with; if
 * the channel were still open this long after that, it would go out again. */
#define LIGHT_BEACON_PERIOD_US 373901u
/* The beacon's distance from another of the light's slots, at least. */
#define LIGHT_BEACON_GUARD_US (LIGHT_CLOCK_PERIOD_US / 8u)
/* Time to open the channel in (light_beacon_send()). */
#define LIGHT_BEACON_LEAD_US 5000u
/* The frame is over this long after its slot. */
#define LIGHT_BEACON_DONE_US 1000u
/* No 0x23 frame for this long: the light is not on the air. */
#define LIGHT_BEACON_STALE_US 1000000u

struct light_beacon {
	bool     open;
	uint32_t slot_us;   /* when the beacon goes out */
	uint32_t light_us;  /* the last 0x23 frame; 0: none */
	uint32_t shared_us; /* the last 0x24 frame, sent or heard; 0: none */
	uint32_t rnd;
};

enum light_beacon_act { LIGHT_BEACON_KEEP = 0, LIGHT_BEACON_OPEN, LIGHT_BEACON_CLOSE };

static inline bool light_beacon_shared(const struct light_beacon *b, uint32_t now_us)
{
	return b->shared_us != 0u && (uint32_t)(now_us - b->shared_us) <= LIGHT_SLOT_FRESH_US;
}

/* What to do with the channel now; asked after light_group_step(), every
 * 100 ms. */
static inline enum light_beacon_act light_beacon_step(const struct light_beacon *b,
						      const struct radiant_light_master *lm,
						      uint32_t now_us)
{
	bool want = lm->group_domain != 0u && b->light_us != 0u &&
		    (uint32_t)(now_us - b->light_us) <= LIGHT_BEACON_STALE_US;

	if (!b->open) {
		return want ? LIGHT_BEACON_OPEN : LIGHT_BEACON_KEEP;
	}
	/* Half the guard: the slots are known to a few ms, and only one that
	 * has moved since comes that near. */
	if (!want || (int32_t)(now_us - b->slot_us) >= (int32_t)LIGHT_BEACON_DONE_US ||
	    light_slot_gap_us(b->slot_us, b->light_us) < LIGHT_BEACON_GUARD_US / 2u ||
	    (light_beacon_shared(b, now_us) &&
	     light_slot_gap_us(b->slot_us, b->shared_us) < LIGHT_BEACON_GUARD_US / 2u)) {
		return LIGHT_BEACON_CLOSE;
	}
	return LIGHT_BEACON_KEEP;
}

/* Picks the next beacon's slot (light_beacon_step() said to open, so light_us
 * is fresh): the first after the channel's period that falls on the place in
 * the message period picked at random. */
static inline void light_beacon_plan(struct light_beacon *b, uint32_t now_us)
{
	const uint32_t p = LIGHT_CLOCK_PERIOD_US;
	const uint32_t g = LIGHT_BEACON_GUARD_US;
	uint32_t from = now_us + LIGHT_BEACON_PERIOD_US + LIGHT_BEACON_LEAD_US;
	uint32_t d = 0u; /* the shared slot comes this long after the 0x23 one */
	uint32_t before = 0u;
	uint32_t after = p - 2u * g;
	uint32_t place;

	if (light_beacon_shared(b, now_us)) {
		/* shared_us is at most LIGHT_SLOT_FRESH_US from light_us. */
		d = (uint32_t)(b->shared_us - b->light_us + 128u * p) % p;
		before = d > 2u * g ? d - 2u * g : 0u;
		after = p - d > 2u * g ? p - d - 2u * g : 0u;
	}
	/* The clock goes in too: lights with one number, or that start alike,
	 * part after the first. */
	b->rnd = (b->rnd ^ now_us) * 1664525u + 1013904223u;
	place = (((b->rnd >> 17) * (before + after)) >> 15);
	place += place < before ? g : d - before + g;
	b->slot_us = from + (place + p - (uint32_t)(from - b->light_us) % p) % p;
}

/* The page for the planned slot. False when the light has nothing to share. */
static inline bool light_beacon_body(const struct light_beacon *b,
				     const struct radiant_light_master *lm,
				     const struct light_clock *clk, uint32_t now_us, uint8_t *body)
{
	struct radiant_light_group g;

	g.pos = radiant_light_master_cycle_pos(lm, light_clock_since(clk, now_us) + b->slot_us -
							   now_us);
	g.domain = lm->group_domain;
	g.age = (uint8_t)(lm->group_age & (uint8_t)~RADIANT_LIGHT_GROUP_RELAY);
	g.relay = (lm->group_age & RADIANT_LIGHT_GROUP_RELAY) != 0u;
	return radiant_light_beacon_encode(&g, lm->cfg.device_number, body) == 0;
}

/* The RX timestamp in a data message (`d`: channel, 8 bytes, extended part).
 * False without one. */
static inline bool light_beacon_rx_ticks(const uint8_t *d, uint8_t len, uint16_t *ticks)
{
	uint8_t i = 10u;

	if (len < i || (d[9] & RADIANT_WIRE_EXT_FLAG_RX_TIMESTAMP) == 0u) {
		return false;
	}
	i += (d[9] & RADIANT_WIRE_EXT_FLAG_CHANNEL_ID) != 0u ? 4u : 0u;
	i += (d[9] & RADIANT_WIRE_EXT_FLAG_RSSI) != 0u ? 3u : 0u;
	if (len < i + 2u) {
		return false;
	}
	*ticks = (uint16_t)(d[i] | ((uint16_t)d[i + 1u] << 8));
	return true;
}

#endif /* LIGHT_BEACON_H_ */
