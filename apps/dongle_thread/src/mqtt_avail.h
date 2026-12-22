/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mqtt_avail.h - what a sample does to its sensor's availability topic
 * (radiant/<bridge>/<uuid>/status), as pure logic.
 *
 * mqtt_sink.c keeps, per source, what that topic was last PUBLISHED as since
 * the last (re)connect or rebind: unknown, "online" or "offline". This header
 * says which payload, if any, a sample owes it, so
 * apps/dongle_thread/tests/mqtt_backoff runs it on native_sim.
 *
 *   - A STALE record (radiant_liveness.c) owes "offline", once. Liveness
 *     re-posts EVERY tracked field of a source that went quiet, one record
 *     each, and each used to publish its own "offline": seven identical
 *     retained messages in the same millisecond for a bike light (bench B2,
 *     2026-12-21). The first is the news; the rest are not.
 *   - A presence marker's 0 (RADIANT_SAMPLE_PRESENCE, raw 0: "it has gone
 *     silent") owes "offline" too, once. It used to count as a fresh sample
 *     and bring the topic back "online" at the moment its producer said the
 *     sensor was gone (the light adapter's 2 s timeout, bench B2).
 *   - Any other sample owes "online", once.
 *
 * Unknown (after a connect, when the broker may hold either) owes both. No
 * Zephyr include, no state of its own.
 */
#ifndef MQTT_AVAIL_H_
#define MQTT_AVAIL_H_

#include <stdbool.h>
#include <stdint.h>

enum mqtt_avail {
	MQTT_AVAIL_UNKNOWN = 0, /* nothing published since the (re)connect */
	MQTT_AVAIL_ONLINE,
	MQTT_AVAIL_OFFLINE,
};

/* The state a sample asks for: `stale` RADIANT_SAMPLE_STALE, `presence`
 * RADIANT_SAMPLE_PRESENCE with its `raw`. */
static inline enum mqtt_avail mqtt_avail_wanted(bool stale, bool presence, int64_t raw)
{
	return (stale || (presence && raw == 0)) ? MQTT_AVAIL_OFFLINE : MQTT_AVAIL_ONLINE;
}

/* The payload to publish now, or NULL when the topic already says it. The
 * caller records `wanted` as published only if the publish succeeds. */
static inline const char *mqtt_avail_payload(enum mqtt_avail published, enum mqtt_avail wanted)
{
	if (wanted == published || wanted == MQTT_AVAIL_UNKNOWN) {
		return NULL;
	}
	return wanted == MQTT_AVAIL_OFFLINE ? "offline" : "online";
}

#endif /* MQTT_AVAIL_H_ */
