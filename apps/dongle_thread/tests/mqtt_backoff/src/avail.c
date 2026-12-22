/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/dongle_thread/src/mqtt_avail.h.
 *
 * Covers the status topic's three states: a STALE burst (one record per
 * tracked field) publishes "offline" once; a presence marker's 0 publishes
 * "offline", not "online"; a fresh sample after either brings "online" back
 * once; after a (re)connect both are owed again.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "mqtt_avail.h"

/* One sample through the sink's logic: the payload published, if any, with
 * the state recorded as the sink does on a successful publish. */
static const char *feed(enum mqtt_avail *st, bool stale, bool presence, int64_t raw)
{
	enum mqtt_avail want = mqtt_avail_wanted(stale, presence, raw);
	const char *p = mqtt_avail_payload(*st, want);

	if (p != NULL) {
		*st = want;
	}
	return p;
}

static bool says(const char *p, const char *want)
{
	return p != NULL && strcmp(p, want) == 0;
}

/* Bench B2, 2026-12-21: a bike light's seven fields went STALE together and
 * the broker got seven identical retained "offline"s. */
ZTEST(mqtt_avail, test_stale_burst_publishes_offline_once)
{
	enum mqtt_avail st = MQTT_AVAIL_UNKNOWN;
	uint32_t offline = 0u;

	zassert_true(says(feed(&st, false, false, 1), "online"));
	for (int i = 0; i < 7; i++) {
		const char *p = feed(&st, true, false, 1);

		offline += says(p, "offline") ? 1u : 0u;
	}
	zassert_equal(offline, 1u, "%u offline for one burst", offline);
	zassert_true(says(feed(&st, false, false, 1), "online"));
	zassert_is_null(feed(&st, false, false, 2), "online again needs no repeat");
}

/* Bench B2: the light adapter's AVAILABLE 0 brought the topic "online". */
ZTEST(mqtt_avail, test_presence_zero_is_offline)
{
	enum mqtt_avail st = MQTT_AVAIL_UNKNOWN;

	zassert_true(says(feed(&st, false, true, 1), "online"));
	zassert_is_null(feed(&st, false, true, 1), "a keepalive repeat");
	zassert_true(says(feed(&st, false, true, 0), "offline"));
	zassert_is_null(feed(&st, true, false, 1), "the STALE after it: already offline");
	zassert_is_null(feed(&st, false, true, 0));
	zassert_true(says(feed(&st, false, true, 1), "online"));
}

/* After a (re)connect the broker may hold either: both are owed. */
ZTEST(mqtt_avail, test_unknown_owes_both)
{
	zassert_true(says(mqtt_avail_payload(MQTT_AVAIL_UNKNOWN, MQTT_AVAIL_OFFLINE), "offline"));
	zassert_true(says(mqtt_avail_payload(MQTT_AVAIL_UNKNOWN, MQTT_AVAIL_ONLINE), "online"));
	zassert_equal(mqtt_avail_wanted(false, false, 0), MQTT_AVAIL_ONLINE,
		      "a reading of 0 is a reading, not a presence marker");
}

ZTEST_SUITE(mqtt_avail, NULL, NULL, NULL, NULL, NULL);
