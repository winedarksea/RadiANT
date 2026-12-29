/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_beacon.h - when a light's group sync beacon (radiant_light_beacon.h)
 * is on the air and what it carries, pure so that tests/clock covers it on
 * native_sim. Every time is the radio's clock in microseconds, and may wrap.
 *
 * - Open only while the light has a phase to share. A light that starts to
 *   hold closes the channel, which also takes back the frame already booked:
 *   that one says where the light would have been.
 * - Its slot lies in the middle of the larger gap between the light's own
 *   0x23 slot and the shared 0x24 slot. The three periods are close to
 *   1 : 1 : 8, not exact, so the slots drift; the channel is opened again
 *   when the beacon has come too near one of them.
 * - radiant copies a master's payload when it books the next slot, right
 *   after the last one. So a page is written for the slot AFTER the booked
 *   one, and again at every 0x23 frame, so that it is never older than that.
 */

#ifndef LIGHT_BEACON_H_
#define LIGHT_BEACON_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_light_beacon.h>
#include <radiant/radiant_wire.h>

#include "light_glue.h"
#include "light_slot.h"

/* RADIANT_LIGHT_BEACON_PERIOD as the channel layer rounds it. */
#define LIGHT_BEACON_PERIOD_US 997070u
/* Nearer than this to another of the light's slots, the beacon moves. */
#define LIGHT_BEACON_GUARD_US (LIGHT_CLOCK_PERIOD_US / 8u)

struct light_beacon {
	bool     open;
	uint32_t slot_us;   /* a slot of the beacon: the first, then the last sent */
	uint32_t light_us;  /* the last 0x23 frame; 0: none */
	uint32_t shared_us; /* the last 0x24 frame, sent or heard; 0: none */
};

enum light_beacon_act { LIGHT_BEACON_KEEP = 0, LIGHT_BEACON_OPEN, LIGHT_BEACON_CLOSE };

static inline bool light_beacon_fresh(uint32_t now_us, uint32_t at)
{
	return at != 0u && (uint32_t)(now_us - at) <= LIGHT_SLOT_FRESH_US;
}

/* What to do with the channel now; asked after light_group_step(). */
static inline enum light_beacon_act light_beacon_step(const struct light_beacon *b,
						      const struct radiant_light_master *lm,
						      uint32_t now_us)
{
	bool want = lm->group_domain != 0u;

	if (!b->open) {
		return want && light_beacon_fresh(now_us, b->light_us) ? LIGHT_BEACON_OPEN
								       : LIGHT_BEACON_KEEP;
	}
	if (!want ||
	    (light_beacon_fresh(now_us, b->light_us) &&
	     light_slot_gap_us(b->slot_us, b->light_us) < LIGHT_BEACON_GUARD_US) ||
	    (light_beacon_fresh(now_us, b->shared_us) &&
	     light_slot_gap_us(b->slot_us, b->shared_us) < LIGHT_BEACON_GUARD_US)) {
		return LIGHT_BEACON_CLOSE;
	}
	return LIGHT_BEACON_KEEP;
}

/* The channel opens at `now_us`: the offset to open it with
 * (radiant_ant_channel_open_with_offset(); never 0, which would leave the
 * place to radiant). Its first frame comes a beacon period and this later. */
static inline uint16_t light_beacon_offset(struct light_beacon *b, uint32_t now_us)
{
	const uint32_t p = LIGHT_CLOCK_PERIOD_US;
	uint32_t place = p / 4u;
	uint16_t counts;

	if (light_beacon_fresh(now_us, b->shared_us)) {
		/* How long after the 0x23 slot the shared one comes. */
		uint32_t d = (uint32_t)(b->shared_us - b->light_us + 128u * p) % p;

		place = d < p / 2u ? (d + p) / 2u : d / 2u;
	}
	/* light_us is at most LIGHT_SLOT_FRESH_US old. */
	place += p - (uint32_t)(now_us + LIGHT_BEACON_PERIOD_US - b->light_us) % p;
	counts = light_slot_offset_counts(place % p + LIGHT_SLOT_SLACK_US / 2u);
	b->slot_us = now_us + LIGHT_BEACON_PERIOD_US + (uint32_t)counts * 15625u / 512u;
	return counts;
}

/* The page to write now, for the slot after the one that is booked: at the
 * opening and at the beacon's own EVENT_TX nothing is (`booked` false). False
 * when the light has nothing to share. */
static inline bool light_beacon_body(const struct light_beacon *b,
				     const struct radiant_light_master *lm,
				     const struct light_clock *clk, uint32_t now_us, bool booked,
				     uint8_t *body)
{
	struct radiant_light_group g;
	uint32_t slot = b->slot_us;

	if ((int32_t)(now_us - slot) >= 0) {
		slot += ((now_us - slot) / LIGHT_BEACON_PERIOD_US + 1u) * LIGHT_BEACON_PERIOD_US;
	}
	if (booked) {
		slot += LIGHT_BEACON_PERIOD_US;
	}
	g.pos = radiant_light_master_cycle_pos(lm, light_clock_since(clk, now_us) + slot - now_us);
	g.domain = lm->group_domain;
	g.age = (uint8_t)(lm->group_age & (uint8_t)~RADIANT_LIGHT_GROUP_RELAY);
	g.relay = (lm->group_age & RADIANT_LIGHT_GROUP_RELAY) != 0u;
	return radiant_light_beacon_encode(&g, lm->cfg.device_number, body) == 0;
}

/* A frame went out: its EVENT_TX at `now_us`. */
static inline void light_beacon_sent(struct light_beacon *b, uint32_t now_us)
{
	b->slot_us = now_us - LIGHT_GROUP_TX_LAG_US;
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
