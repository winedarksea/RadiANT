/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_light_adapter.c - Bike Lights 0x23 onto the sample bus: on/off from
 * the mode (not the beam bit), the light's own page 1 picked out from the
 * secondaries a main light relays, the index move when a light joins a
 * network, and AVAILABLE on any page with the 2 s timeout - a presence
 * marker with a keepalive, so liveness does not take an unchanging light for
 * gone (bench B2, 2026-12-21).
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_light_adapter.h>
#include <radiant/radiant_liveness.h>
#include <radiant/radiant_profile_light.h>

#define SRC     0x2323u
#define CAP_MAX 48

static struct radiant_sample cap[CAP_MAX];
static uint32_t              cap_n;

/* A light bound in the binding table, for the liveness cases: liveness
 * watches bound sources only. */
static uint32_t live_src = RADIANT_BINDING_NONE;

static bool cap_want(const struct radiant_sample *s)
{
	return s->source == SRC || (live_src != RADIANT_BINDING_NONE && s->source == live_src);
}

static void cap_publish(const struct radiant_sample *s)
{
	if (cap_n < CAP_MAX) {
		cap[cap_n++] = *s;
	}
}

RADIANT_SINK_DEFINE(test_light_sink, cap_want, cap_publish, NULL);

static const struct radiant_sample *find(uint8_t field_id)
{
	const struct radiant_sample *hit = NULL;

	for (uint32_t i = 0u; i < cap_n; i++) {
		if (cap[i].field_id == field_id) {
			hit = &cap[i];
		}
	}
	return hit;
}

#define REQUIRE(_s, _f)                                                       \
	do {                                                                  \
		(_s) = find(_f);                                              \
		zassert_not_null((_s), "field %u not posted", (_f));          \
		if ((_s) == NULL) {                                           \
			return;                                               \
		}                                                             \
	} while (0)

static struct radiant_light_adapter ad;

static void reset(void *unused)
{
	ARG_UNUSED(unused);
	radiant_bridge_reset();
	radiant_binding_init();
	radiant_liveness_reset();
	live_src = RADIANT_BINDING_NONE;
	memset(cap, 0, sizeof(cap));
	cap_n = 0u;
	radiant_light_adapter_init(&ad);
}

static void drain(void)
{
	cap_n = 0u;
	(void)radiant_bridge_drain();
}

ZTEST_SUITE(radiant_light_adapter, NULL, NULL, reset, NULL, NULL);

/* RearVue 820 frames, 2026-11-25 c2: unconnected (index 0), then as main
 * light (1) relaying the RTL515 at index 2. */
static const uint8_t rv_unconnected_off_high[8] = {0x01, 0x00, 0x2A, 0x08, 0x7D, 0xFF, 0x02, 0x00};
static const uint8_t rv_main_mode4[8] = {0x01, 0x01, 0x2A, 0x08, 0x7A, 0xFF, 0x12, 0x00};
static const uint8_t rv_relay_515[8] = {0x01, 0x02, 0x2A, 0x08, 0x04, 0xFF, 0x10, 0x1A};
static const uint8_t rv_caps[8] = {0x02, 0x00, 0x10, 0x07, 0x57, 0xF0, 0x00, 0x04};

ZTEST(radiant_light_adapter, test_unavailable_until_first_page)
{
	const struct radiant_sample *s;

	radiant_light_adapter_tick(&ad, SRC, 1000u);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_AVAILABLE);
	zassert_equal(s->raw, 0);
}

ZTEST(radiant_light_adapter, test_beam_bit_is_not_on)
{
	const struct radiant_sample *s;

	/* Mode 0 with the high-beam bit set: the light is OFF (Table 7-7). */
	radiant_light_adapter_decode(&ad, SRC, rv_unconnected_off_high, 1000u);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_AVAILABLE);
	zassert_equal(s->raw, 1);
	REQUIRE(s, RADIANT_LIGHT_FIELD_ON);
	zassert_equal(s->raw, 0);
	zassert_equal(s->field_type, RADIANT_FIELD_BOOLEAN_STATE);
	REQUIRE(s, RADIANT_LIGHT_FIELD_CONNECTED);
	zassert_equal(s->raw, 0);
	REQUIRE(s, RADIANT_LIGHT_FIELD_LIGHT_TYPE);
	zassert_equal(s->raw, RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT);
	REQUIRE(s, RADIANT_LIGHT_FIELD_BATTERY);
	zassert_equal(s->raw, RADIANT_PROFILE_LIGHT_BATTERY_NEW);
	REQUIRE(s, RADIANT_LIGHT_FIELD_INTENSITY);
	zassert_equal(s->raw, 0);
	zassert_equal(s->field_type, RADIANT_FIELD_PERCENTAGE);
}

ZTEST(radiant_light_adapter, test_relayed_secondary_is_not_the_light)
{
	const struct radiant_sample *s;

	radiant_light_adapter_decode(&ad, SRC, rv_main_mode4, 1000u);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_MODE);
	zassert_equal(s->raw, 4);
	REQUIRE(s, RADIANT_LIGHT_FIELD_LIGHT_INDEX);
	zassert_equal(s->raw, 1);
	REQUIRE(s, RADIANT_LIGHT_FIELD_CONNECTED);
	zassert_equal(s->raw, 1);

	/* The relayed RTL515 at index 2, with intensity 26 %: not posted
	 * (inside the keepalive interval, so nothing at all). */
	radiant_light_adapter_decode(&ad, SRC, rv_relay_515, 126000u);
	drain();
	zassert_equal(cap_n, 0u, "a relayed secondary posted %u samples", cap_n);

	/* Own page again, unchanged: nothing new either. */
	radiant_light_adapter_decode(&ad, SRC, rv_main_mode4, 251000u);
	drain();
	zassert_equal(cap_n, 0u);
}

ZTEST(radiant_light_adapter, test_relayed_index_heard_first_is_held)
{
	const struct radiant_sample *s;

	/* Joining mid-rotation: the main light's relay of index 2 comes first. */
	radiant_light_adapter_decode(&ad, SRC, rv_relay_515, 0u);
	drain();
	zassert_is_null(find(RADIANT_LIGHT_FIELD_LIGHT_INDEX));
	zassert_is_null(find(RADIANT_LIGHT_FIELD_MODE));
	radiant_light_adapter_decode(&ad, SRC, rv_main_mode4, 250000u);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_LIGHT_INDEX);
	zassert_equal(s->raw, 1);
	REQUIRE(s, RADIANT_LIGHT_FIELD_MODE);
	zassert_equal(s->raw, 4);
}

ZTEST(radiant_light_adapter, test_secondary_alone_publishes_after_hold)
{
	const struct radiant_sample *s;

	/* An RTL515 connected as secondary 2: only its own index 2 is heard. */
	radiant_light_adapter_decode(&ad, SRC, rv_relay_515, 0u);
	radiant_light_adapter_decode(&ad, SRC, rv_relay_515, 1000000u);
	drain();
	zassert_is_null(find(RADIANT_LIGHT_FIELD_LIGHT_INDEX));
	radiant_light_adapter_decode(&ad, SRC, rv_relay_515, RADIANT_LIGHT_INDEX_HOLD_US);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_LIGHT_INDEX);
	zassert_equal(s->raw, 2);
	REQUIRE(s, RADIANT_LIGHT_FIELD_INTENSITY);
	zassert_equal(s->raw, 26);
}

ZTEST(radiant_light_adapter, test_disconnect_adopts_index_0_at_once)
{
	const struct radiant_sample *s;

	radiant_light_adapter_decode(&ad, SRC, rv_main_mode4, 1000u);
	radiant_light_adapter_decode(&ad, SRC, rv_unconnected_off_high, 200000u);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_CONNECTED);
	zassert_equal(s->raw, 0);
	REQUIRE(s, RADIANT_LIGHT_FIELD_ON);
	zassert_equal(s->raw, 0);
}

ZTEST(radiant_light_adapter, test_joining_a_network_moves_index_after_hold)
{
	const struct radiant_sample *s;

	radiant_light_adapter_decode(&ad, SRC, rv_unconnected_off_high, 0u);
	drain();
	/* Index 1 heard while index 0 is still current: held. */
	radiant_light_adapter_decode(&ad, SRC, rv_main_mode4, 500000u);
	drain();
	zassert_is_null(find(RADIANT_LIGHT_FIELD_CONNECTED));
	/* Index 0 no longer heard for the hold time: index 1 is the light. */
	radiant_light_adapter_decode(&ad, SRC, rv_main_mode4,
				     RADIANT_LIGHT_INDEX_HOLD_US + 1u);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_CONNECTED);
	zassert_equal(s->raw, 1);
	REQUIRE(s, RADIANT_LIGHT_FIELD_ON);
	zassert_equal(s->raw, 1);
}

ZTEST(radiant_light_adapter, test_any_page_keeps_it_available)
{
	const struct radiant_sample *s;
	uint64_t t = 0u;

	uint64_t beat = 0u;
	uint32_t beats = 0u;

	radiant_light_adapter_decode(&ad, SRC, rv_main_mode4, t);
	drain();
	/* Only page 2 for 5 s: still available - liveness is any page - and
	 * every AVAILABLE is the keepalive's 1, never further apart than the
	 * interval and one page. */
	for (int i = 0; i < 40; i++) {
		t += 125000u;
		radiant_light_adapter_decode(&ad, SRC, rv_caps, t);
		radiant_light_adapter_tick(&ad, SRC, t);
		drain();
		s = find(RADIANT_LIGHT_FIELD_AVAILABLE);
		if (s != NULL) {
			zassert_equal(s->raw, 1);
			zassert_true(t - beat <= RADIANT_LIGHT_KEEPALIVE_US + 125000u);
			beat = t;
			beats++;
		}
	}
	zassert_true(t - beat < RADIANT_LIGHT_KEEPALIVE_US + 125000u);
	zassert_true(beats >= 5u, "keepalives in 5 s: %u", beats);

	radiant_light_adapter_tick(&ad, SRC, t + RADIANT_LIGHT_TIMEOUT_US - 1u);
	drain();
	zassert_is_null(find(RADIANT_LIGHT_FIELD_AVAILABLE));
	radiant_light_adapter_tick(&ad, SRC, t + RADIANT_LIGHT_TIMEOUT_US);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_AVAILABLE);
	zassert_equal(s->raw, 0);
	radiant_light_adapter_tick(&ad, SRC, t + 2u * RADIANT_LIGHT_TIMEOUT_US);
	drain();
	zassert_equal(cap_n, 0u, "unavailable posts once");

	/* Back: available, and every value posts again. */
	radiant_light_adapter_decode(&ad, SRC, rv_main_mode4, t + 3u * RADIANT_LIGHT_TIMEOUT_US);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_AVAILABLE);
	zassert_equal(s->raw, 1);
	REQUIRE(s, RADIANT_LIGHT_FIELD_MODE);
	zassert_equal(s->raw, 4);
}

ZTEST(radiant_light_adapter, test_intensity_sentinels_post_nothing)
{
	struct radiant_profile_light_state st = {
		.light_index = 0u, .light_type = 0u, .battery = 2u, .mode = 9u,
		.intensity = RADIANT_PROFILE_LIGHT_INTENSITY_AUTO,
	};
	uint8_t body[8];
	const struct radiant_sample *s;

	zassert_equal(radiant_profile_light_encode_state(&st, body), 0);
	radiant_light_adapter_decode(&ad, SRC, body, 1000u);
	drain();
	zassert_is_null(find(RADIANT_LIGHT_FIELD_INTENSITY));
	REQUIRE(s, RADIANT_LIGHT_FIELD_MODE);
	zassert_equal(s->raw, RADIANT_PROFILE_LIGHT_MODE_AUTO);

	st.intensity = 60u;
	zassert_equal(radiant_profile_light_encode_state(&st, body), 0);
	radiant_light_adapter_decode(&ad, SRC, body, 2000u);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_INTENSITY);
	zassert_equal(s->raw, 60);
}

ZTEST(radiant_light_adapter, test_repost_every_n_own_pages)
{
	uint32_t total = 0u;

	radiant_light_adapter_decode(&ad, SRC, rv_main_mode4, 0u);
	drain();
	/* 10 ms apart: inside one keepalive interval, so only the repost */
	for (uint32_t i = 1u; i < RADIANT_LIGHT_REPOST; i++) {
		total += radiant_light_adapter_decode(&ad, SRC, rv_main_mode4, i * 10000u);
	}
	/* AVAILABLE, ON, MODE, INTENSITY, TYPE, BATTERY, CONNECTED, INDEX. */
	zassert_equal(total, 8u, "the N-th own page re-posts everything, once (%u)", total);
}

/* Bike Lights at the profile's 4084 counts (8.02 Hz): liveness's window is 8
 * periods, 997 ms. */
#define LIGHT_PERIOD 4084u
#define PAGE_US      125000u

static uint32_t bound_light(void)
{
	uint32_t src = RADIANT_BINDING_NONE;

	zassert_equal(radiant_binding_bind(23001u, RADIANT_PROFILE_LIGHT_DEVICE_TYPE, 5u, NULL,
					   &src), 0);
	zassert_equal(radiant_binding_set_period(src, LIGHT_PERIOD), 0);
	live_src = src;
	return src;
}

/* STALE records liveness posted for the bound light since the last drain. */
static uint32_t stale_count(void)
{
	uint32_t n = 0u;

	for (uint32_t i = 0u; i < cap_n; i++) {
		if (cap[i].source == live_src && (cap[i].flags & RADIANT_SAMPLE_STALE) != 0u) {
			n++;
		}
	}
	return n;
}

ZTEST(radiant_light_adapter, test_available_is_a_presence_marker)
{
	const struct radiant_sample *s;

	radiant_light_adapter_tick(&ad, SRC, 1000u);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_AVAILABLE);
	zassert_equal(s->raw, 0);
	zassert_true((s->flags & RADIANT_SAMPLE_PRESENCE) != 0u, "the 0 is a presence marker");
	radiant_light_adapter_decode(&ad, SRC, rv_main_mode4, 2000u);
	drain();
	REQUIRE(s, RADIANT_LIGHT_FIELD_AVAILABLE);
	zassert_equal(s->raw, 1);
	zassert_true((s->flags & RADIANT_SAMPLE_PRESENCE) != 0u, "the 1 is a presence marker");
	/* the values are readings, not markers */
	REQUIRE(s, RADIANT_LIGHT_FIELD_MODE);
	zassert_equal(s->flags, 0u);
}

/* Bench B2, 2026-12-21: a light at 8 Hz whose state does not change went
 * STALE (status offline) 1 s after every post, about every 6 s. */
ZTEST(radiant_light_adapter, test_unchanging_light_is_not_stale)
{
	uint32_t src = bound_light();
	uint32_t stale = 0u;
	uint64_t t;

	for (t = 0u; t <= 10u * 1000000u; t += PAGE_US) {
		radiant_light_adapter_decode(&ad, src, rv_main_mode4, t);
		radiant_light_adapter_tick(&ad, src, t);
		(void)radiant_liveness_tick(t);
		drain();
		stale += stale_count();
	}
	zassert_equal(stale, 0u, "an unchanging light on air went stale (%u records)", stale);
}

/* Lost pages within the window still do not expire it: three in a row lost
 * after each keepalive. */
ZTEST(radiant_light_adapter, test_keepalive_survives_lost_pages)
{
	uint32_t src = bound_light();
	uint32_t stale = 0u;
	uint32_t k = 0u;
	uint64_t t;

	for (t = 0u; t <= 10u * 1000000u; t += PAGE_US, k++) {
		if (k % 8u >= 5u) {
			(void)radiant_liveness_tick(t); /* 3 of every 8 lost */
		} else {
			radiant_light_adapter_decode(&ad, src, rv_main_mode4, t);
			(void)radiant_liveness_tick(t);
		}
		drain();
		stale += stale_count();
	}
	zassert_equal(stale, 0u, "%u stale records with pages arriving", stale);
}

/* When the light goes: one STALE burst, and the adapter's AVAILABLE 0 at
 * 2 s (a presence marker) does not re-arm liveness for a second one. */
ZTEST(radiant_light_adapter, test_gone_light_is_stale_once)
{
	uint32_t src = bound_light();
	uint32_t bursts = 0u;
	uint32_t zeros = 0u;
	uint64_t t;

	radiant_light_adapter_decode(&ad, src, rv_main_mode4, 0u);
	drain();
	for (t = 100000u; t <= 6u * 1000000u; t += 100000u) {
		const struct radiant_sample *s;

		radiant_light_adapter_tick(&ad, src, t);
		(void)radiant_liveness_tick(t);
		drain();
		bursts += stale_count() != 0u ? 1u : 0u;
		for (uint32_t i = 0u; i < cap_n; i++) {
			s = &cap[i];
			zeros += (s->field_id == RADIANT_LIGHT_FIELD_AVAILABLE && s->raw == 0 &&
				  (s->flags & RADIANT_SAMPLE_STALE) == 0u) ? 1u : 0u;
		}
	}
	zassert_equal(zeros, 1u, "the adapter reports the light gone once");
	zassert_equal(bursts, 1u, "liveness reported the light gone %u times", bursts);
}
