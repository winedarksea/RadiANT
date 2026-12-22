/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_light_adapter.h - ANT+ Bike Lights (device type 0x23, the light's
 * broadcast channel) onto the sample bus.
 *
 * Which light a frame describes. A main light in a network broadcasts page 1
 * for itself (light index 1) AND relays the page 1 of each secondary (index
 * 2-63) on the same channel; a secondary keeps broadcasting its own page 1
 * under its index; an unconnected light uses index 0 (heard from a RearVue
 * 820 and an RTL515, 2026-11-25). So the light's OWN state is the page 1 with
 * the lowest index heard: a frame with a lower or equal index than the
 * current one is adopted at once, a higher one only when the current index
 * has not been heard for RADIANT_LIGHT_INDEX_HOLD_US (a light joining a
 * network moves 0 -> 1 or 2). With no index yet (after bind or a timeout),
 * 0 and 1 are adopted at once - they are only ever the light itself - while
 * 2-63 is held for RADIANT_LIGHT_INDEX_HOLD_US in case it is a main light's
 * relayed secondary heard before the main's own index 1. A secondary light
 * therefore first publishes 2 s after it is heard. Relayed secondaries are
 * not published.
 *
 * What is published, per light source:
 *   ON           boolean: mode != 0 (Table 7-7: mode 0 is "beam off"; bit 1
 *                is high/low beam, not on/off)
 *   AVAILABLE    boolean: 1 while light pages arrive. 0 after
 *                RADIANT_LIGHT_TIMEOUT_US with none - Bike Lights has no
 *                display timeout of its own, and the radar's 2 s (its 6.4.1)
 *                is used. Keyed on any page this adapter is given (in the
 *                dongle, every page outside the common range 0x40-0x5D,
 *                which goes to the common adapter), not on the own page 1:
 *                a connected light's own page 1 was 1.37 s apart with no
 *                loss on air, while the light pages together never left a
 *                gap over 1 s (about 37 000 pages, three units, p99.9
 *                0.62 s), so a page-1 timer would flap at a few percent loss. Starts 0; radiant_light_adapter_tick() must run from
 *                a timer. Posted RADIANT_SAMPLE_PRESENCE (radiant_bridge.h),
 *                and its 1 goes out again every RADIANT_LIGHT_KEEPALIVE_US
 *                while pages come: the other values post only on change (and
 *                every RADIANT_LIGHT_REPOST own page-1s, ~6 s at 8 Hz), and
 *                radiant_liveness.c, which hears samples, not frames, took
 *                an unchanging light for gone 8 periods (1 s at the
 *                profile's 4084 counts) after each post: bench B2,
 *                2026-12-21, status offline/online about every 6 s. The
 *                keepalive is the Equipment Component one (owner ruling
 *                68). A 0 is not an arrival, so the timeout's 0 does not
 *                re-arm liveness for a second STALE burst.
 *   MODE         enum 0-14, 48-63 (Table 7-7)
 *   INTENSITY    percentage 0-100. 0xFD brake / 0xFE auto / 0xFF invalid
 *                post nothing (and the next real value posts).
 *   LIGHT_TYPE   enum, Table 7-5
 *   BATTERY      enum 1-7, Table 7-6
 *   CONNECTED    boolean: own light index != 0
 *   LIGHT_INDEX  enum 0-63, the own index
 *
 * Values post on change and all of them every RADIANT_LIGHT_REPOST own
 * page-1s, so a late subscriber catches up.
 */

#ifndef RADIANT_LIGHT_ADAPTER_H_
#define RADIANT_LIGHT_ADAPTER_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_bridge.h>
#include <radiant/radiant_profile_light.h>

#ifdef __cplusplus
extern "C" {
#endif

/* field_ids, in the profile block (0x00-0x1F: the common-page adapter posts
 * 0x20-0x3F on the same source). radiant_naming.c's suffix table is keyed on
 * (field type, field id) across every adapter: ON is id 0, the headline
 * (composes to the bare "Bike Light 25738"); AVAILABLE shares the radar's
 * (boolean, 0x10) "Available", same meaning; the rest take 0x17-0x1C, which
 * no profile uses. */
#define RADIANT_LIGHT_FIELD_ON          0x00u /* 0x01 boolean */
#define RADIANT_LIGHT_FIELD_AVAILABLE   0x10u /* 0x01 boolean */
#define RADIANT_LIGHT_FIELD_MODE        0x17u /* 0x40 enum */
#define RADIANT_LIGHT_FIELD_INTENSITY   0x18u /* 0x24 percentage */
#define RADIANT_LIGHT_FIELD_LIGHT_TYPE  0x19u /* 0x40 enum */
#define RADIANT_LIGHT_FIELD_BATTERY     0x1Au /* 0x40 enum */
#define RADIANT_LIGHT_FIELD_CONNECTED   0x1Bu /* 0x01 boolean */
#define RADIANT_LIGHT_FIELD_LIGHT_INDEX 0x1Cu /* 0x40 enum */

#define RADIANT_LIGHT_TIMEOUT_US     2000000u
/* AVAILABLE 1 again at the first page this long after the last: under half
 * of liveness's 8-period window at the profile's 4084 counts (997 ms), as
 * the Equipment Component keepalive (act_keepalive_ms()), because a
 * keepalive waits for the next page and pages are lost. */
#define RADIANT_LIGHT_KEEPALIVE_US   400000u
#define RADIANT_LIGHT_INDEX_HOLD_US  2000000u
/* Re-post everything every N own page-1s (~16 s at the Varias' 2 Hz). */
#define RADIANT_LIGHT_REPOST         32u

struct radiant_light_adapter {
	uint64_t last_any_us;     /* any page from the light */
	uint64_t own_seen_us;     /* last page 1 with the own index */
	uint64_t cand_since_us;   /* first heard, the held candidate index */
	uint8_t  own_index;
	uint8_t  cand_index;      /* 2-63 heard with no own index yet */
	bool     have_own;        /* own_index is valid */
	bool     have_cand;
	bool     heard;           /* at least one page since unavailable */
	bool     available;
	bool     posted_available;
	uint16_t since_repost;
	uint64_t beat_us;         /* when AVAILABLE 1 last went out */
	/* Last posted values; -1 = never posted / forgotten. */
	int32_t  last_on;
	int32_t  last_mode;
	int32_t  last_intensity;
	int32_t  last_type;
	int32_t  last_battery;
	int32_t  last_connected;
	int32_t  last_index;
};

void radiant_light_adapter_init(struct radiant_light_adapter *a);

/* One received 8-byte payload from the light's broadcast channel (broadcast
 * layout). Page 1 is decoded; any page counts for AVAILABLE. Returns samples
 * posted. */
uint32_t radiant_light_adapter_decode(struct radiant_light_adapter *a, uint32_t source,
				      const uint8_t body8[8], uint64_t t_us);

/* Call from a timer (any period <= 500 ms). Returns samples posted. */
uint32_t radiant_light_adapter_tick(struct radiant_light_adapter *a, uint32_t source,
				    uint64_t now_us);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_LIGHT_ADAPTER_H_ */
