/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_light_beacon.c - the group sync beacon (radiant_light_beacon): its
 * page, and the channel ID every light shares. What the lights do with it is
 * apps/bike_light/tests/clock.
 */

#include <zephyr/ztest.h>

#include <errno.h>
#include <string.h>

#include <radiant/radiant_frame.h>
#include <radiant/radiant_light_beacon.h>
#include <radiant/radiant_profile_light.h>

ZTEST(radiant_light_beacon, test_codec)
{
	struct radiant_light_group g = {.pos = 0xBEEFu, .domain = 23001u, .age = 5u, .relay = true};
	struct radiant_light_group o;
	uint16_t from = 0u;
	uint8_t b[8];

	zassert_equal(radiant_light_beacon_encode(&g, 0x1234u, b), 0);
	zassert_mem_equal(b, ((uint8_t[]){0x01, 0xEF, 0xBE, 0xD9, 0x59, 0x34, 0x12, 0x85}), 8);
	zassert_equal(radiant_light_beacon_decode(b, &o, &from), 0);
	zassert_equal(o.pos, 0xBEEFu);
	zassert_equal(o.domain, 23001u);
	zassert_equal(o.age, 5u);
	zassert_true(o.relay);
	zassert_equal(from, 0x1234u);

	/* The highest age there is, with the relay bit beside it. */
	g.age = RADIANT_LIGHT_SYNC_AGE_MAX;
	zassert_equal(radiant_light_beacon_encode(&g, 0x1234u, b), 0);
	zassert_equal(b[7], 0x80u | 72u);
	zassert_equal(radiant_light_beacon_decode(b, &o, &from), 0);
	zassert_true(o.relay && o.age == RADIANT_LIGHT_SYNC_AGE_MAX);
}

ZTEST(radiant_light_beacon, test_codec_refuses)
{
	struct radiant_light_group g = {.domain = 1u, .age = RADIANT_LIGHT_SYNC_AGE_MAX};
	uint16_t from;
	uint8_t b[8];

	zassert_equal(radiant_light_beacon_encode(&g, 0u, b), -EINVAL, "sender 0");
	g.age++;
	zassert_equal(radiant_light_beacon_encode(&g, 7u, b), -EINVAL, "age");
	g.age = 0u;
	g.domain = 0u;
	zassert_equal(radiant_light_beacon_encode(&g, 7u, b), -EINVAL, "domain 0");
	g.domain = 1u;
	zassert_equal(radiant_light_beacon_encode(&g, 7u, b), 0);
	/* The page number is the layout's version too: only this one is read. */
	for (uint32_t page = 0u; page < 256u; page++) {
		b[0] = (uint8_t)page;
		zassert_equal(radiant_light_beacon_decode(b, &g, &from),
			      page == RADIANT_LIGHT_BEACON_PAGE ? 0 : -EINVAL, "page 0x%02x", page);
	}
	b[0] = RADIANT_LIGHT_BEACON_PAGE;
	b[5] = 0u;
	zassert_equal(radiant_light_beacon_decode(b, &g, &from), -EINVAL, "sender 0");
	b[5] = 7u;
	b[3] = 0u;
	zassert_equal(radiant_light_beacon_decode(b, &g, &from), -EINVAL, "domain 0");
	b[3] = 1u;
	b[7] = RADIANT_LIGHT_GROUP_RELAY | (RADIANT_LIGHT_SYNC_AGE_MAX + 1u);
	zassert_equal(radiant_light_beacon_decode(b, &g, &from), -EINVAL, "age with relay");
}

/* Every receiver of the beacon matches this one address: it must not be one
 * that is hard to receive (radiant_frame.h). */
ZTEST(radiant_light_beacon, test_channel)
{
	zassert_true(radiant_channel_id_alt_run(radiant_net_addr_ant_plus,
						RADIANT_LIGHT_BEACON_DEVICE_NUMBER,
						RADIANT_LIGHT_BEACON_DEVICE_TYPE) <
		     RADIANT_ADDR_ALT_RUN_AVOID);
	zassert_equal(RADIANT_LIGHT_BEACON_PERIOD,
		      3u * RADIANT_PROFILE_LIGHT_PERIOD);
	zassert_equal(RADIANT_LIGHT_BEACON_RF_FREQ, RADIANT_PROFILE_LIGHT_RF_FREQ);
}

ZTEST_SUITE(radiant_light_beacon, NULL, NULL, NULL, NULL, NULL);
