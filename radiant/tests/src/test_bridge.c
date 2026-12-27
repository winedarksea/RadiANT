/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original clean-room work, against radiant_bridge.h/.c and
 * radiant_hr_adapter.h/.c, themselves transcriptions of docs/radiant-bridge.md
 * sections 3-4. Nothing here derives from sdk-ant.
 *
 * Tests for the sample bus, the sink registry, and the ANT+ HR adapter.
 * Covers: the ring drops oldest and counts it; want()==false never reaches
 * publish(); the drop counter self-publishes once per change, never as a
 * heartbeat; the HR adapter's first message posts no accumulator delta; the
 * 1/1024 s conversion is exact across a u8/u16 wrap (difference in 1/1024 s
 * before converting, per section 3.2 - convert-then-difference truncates).
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_hr_adapter.h>
#include <radiant/radiant_matter.h>
#include <radiant/radiant_profile_hr.h>
#include <radiant/radiant_rules.h>

/* Registered for the life of the test binary (STRUCT_SECTION_ITERABLE is a
 * link-time array, so a sink cannot be created/destroyed per test);
 * test_reset() clears its capture state instead. */

#define CAP_MAX 40 /* > RADIANT_BRIDGE_RING_CAP (32) + one diagnostics sample */

static struct radiant_sample cap_buf[CAP_MAX];
static uint32_t          cap_n;
static bool               cap_want_reject; /* when true, want() declines everything */

static bool cap_want(const struct radiant_sample *s)
{
	ARG_UNUSED(s);
	return !cap_want_reject;
}

static void cap_publish(const struct radiant_sample *s)
{
	if (cap_n < CAP_MAX) {
		cap_buf[cap_n++] = *s;
	}
}

RADIANT_SINK_DEFINE(test_cap_sink, cap_want, cap_publish, NULL);

/* A second sink that always declines, proving want()==false never reaches
 * publish(): if it did, this sink's own publish() being NULL would crash. */
static bool never_want(const struct radiant_sample *s)
{
	ARG_UNUSED(s);
	return false;
}

RADIANT_SINK_DEFINE(test_deaf_sink, never_want, NULL, NULL);

static void test_reset(void *unused)
{
	ARG_UNUSED(unused);
	radiant_bridge_reset();

	/*
	 * THE OTHER SINKS' STATE TOO, and this is not belt-and-braces.
	 *
	 * RADIANT_SINK_DEFINE() is a link-time array, so every sink in the test
	 * binary - radiant_rules.c and radiant_matter.c included - is live for
	 * every drain this file performs, whether or not this file is about
	 * them. Resetting only the bus left their state carrying over from one
	 * ZTEST to the next, so a test's result depended on which tests had run
	 * before it and in what order.
	 *
	 * That was latent for as long as the rule evaluator only ever asserted
	 * on an accumulator advancing since the previous sample. It stopped
	 * being latent when the activity rule grew a clock: the drop-counter
	 * test above posts 33 EVENT_COUNT samples on source 1, which leaves an
	 * advancing run in flight, and the HR adapter tests below then post
	 * more accumulators on source 1 at a later timestamp and get a derived
	 * occupancy sample they never asked for - captured by cap_publish()
	 * like any other, and counted in cap_n.
	 *
	 * Resetting here makes each ZTEST hermetic, which is what the isolation
	 * was always supposed to be.
	 */
	radiant_rules_reset();
	radiant_matter_reset();
	/* And the binding table: the rules announce outputs for a BOUND source,
	 * so a binding another suite left on source 1 adds derived records. */
	radiant_binding_init();

	memset(cap_buf, 0, sizeof(cap_buf));
	cap_n = 0u;
	cap_want_reject = false;
}

/* ---------------------------------------------------------------------------
 * The bus
 * ---------------------------------------------------------------------------
 */

static struct radiant_sample sample(uint32_t source, uint8_t field_id,
				 uint8_t field_type, int64_t raw)
{
	struct radiant_sample s = {
		.source = source,
		.field_id = field_id,
		.field_type = field_type,
		.flags = 0u,
		.exp = 0,
		.raw = raw,
		.t_us = 0u,
	};
	return s;
}

ZTEST(radiant_bridge, test_post_and_drain_delivers_in_order)
{
	struct radiant_sample a = sample(1u, 0u, RADIANT_FIELD_TEMPERATURE, 100);
	struct radiant_sample b = sample(1u, 1u, RADIANT_FIELD_HUMIDITY, 50);

	radiant_bridge_post(&a);
	radiant_bridge_post(&b);

	zassert_equal(radiant_bridge_drain(), 2u);
	zassert_equal(cap_n, 2u);
	zassert_equal(cap_buf[0].raw, 100);
	zassert_equal(cap_buf[1].raw, 50);
	zassert_equal(radiant_bridge_stats_get()->posted, 2u, NULL);
	zassert_equal(radiant_bridge_stats_get()->dropped, 0u, NULL);
}

ZTEST(radiant_bridge, test_want_false_never_reaches_publish)
{
	/* test_deaf_sink's publish is NULL, so if want()==false were ignored this
	 * would crash rather than merely fail an assertion. */
	struct radiant_sample a = sample(1u, 0u, RADIANT_FIELD_TEMPERATURE, 1);

	radiant_bridge_post(&a);
	radiant_bridge_drain();

	cap_want_reject = true;
	radiant_bridge_post(&a);
	zassert_equal(radiant_bridge_drain(), 1u);
	zassert_equal(cap_n, 1u);
}

ZTEST(radiant_bridge, test_ring_drops_oldest_and_counts)
{
	/* Fill the ring past capacity without draining, so the drop path runs
	 * before any sink sees anything - proving the ring itself enforces
	 * the bound rather than relying on a drain to keep up. */
	const uint32_t cap = 32u; /* RADIANT_BRIDGE_RING_CAP, mirrored: no
				   * public accessor, and the value is part of
				   * this test's contract with the module. */
	uint32_t   i;

	for (i = 0u; i < cap + 5u; i++) {
		struct radiant_sample s = sample(1u, 0u, RADIANT_FIELD_EVENT_COUNT,
						 (int64_t)i);
		radiant_bridge_post(&s);
	}

	zassert_equal(radiant_bridge_stats_get()->posted, cap + 5u, NULL);
	zassert_equal(radiant_bridge_stats_get()->dropped, 5u);

	radiant_bridge_drain();
	/* The five OLDEST (raw 0..4) were evicted; the ring now holds
	 * raw 5..(cap+4), oldest first. */
	zassert_equal(cap_buf[0].raw, 5);
	zassert_equal(cap_buf[cap - 1u].raw, (int64_t)(cap + 4u));
}

ZTEST(radiant_bridge, test_drop_counter_self_publishes_once_per_change)
{
	uint32_t i;
	bool     saw_diag = false;
	uint32_t diag_value = 0u;

	/* No drops yet: an idle-but-used bus must not manufacture a
	 * diagnostics sample. */
	struct radiant_sample s = sample(1u, 0u, RADIANT_FIELD_EVENT_COUNT, 1);

	radiant_bridge_post(&s);
	radiant_bridge_drain();
	for (i = 0u; i < cap_n; i++) {
		if (cap_buf[i].source == RADIANT_BRIDGE_DIAG_SOURCE) {
			saw_diag = true;
		}
	}
	zassert_false(saw_diag);

	/* Force one drop, then drain: exactly one diagnostics sample, value 1. */
	cap_n = 0u;
	for (i = 0u; i < 33u; i++) { /* RADIANT_BRIDGE_RING_CAP + 1 */
		struct radiant_sample f = sample(1u, 0u, RADIANT_FIELD_EVENT_COUNT,
						 (int64_t)i);
		radiant_bridge_post(&f);
	}
	radiant_bridge_drain();

	saw_diag = false;
	for (i = 0u; i < cap_n; i++) {
		if (cap_buf[i].source == RADIANT_BRIDGE_DIAG_SOURCE) {
			zassert_false(saw_diag);
			saw_diag = true;
			diag_value = (uint32_t)cap_buf[i].raw;
		}
	}
	zassert_true(saw_diag);
	zassert_equal(diag_value, 1u);

	/* Drain again with nothing new dropped: no second diagnostics sample. */
	cap_n = 0u;
	radiant_bridge_post(&s);
	radiant_bridge_drain();
	for (i = 0u; i < cap_n; i++) {
		zassert_not_equal(cap_buf[i].source, RADIANT_BRIDGE_DIAG_SOURCE);
	}
}

/* ---------------------------------------------------------------------------
 * The ANT+ HR adapter
 * ---------------------------------------------------------------------------
 */

static void body(uint8_t out[8], uint8_t page, uint16_t event_time,
		 uint8_t beat_count, uint8_t computed_hr)
{
	out[0] = page;
	out[1] = 0u;
	out[2] = 0u;
	out[3] = 0u;
	out[4] = (uint8_t)(event_time & 0xFFu);
	out[5] = (uint8_t)(event_time >> 8);
	out[6] = beat_count;
	out[7] = computed_hr;
}

ZTEST(radiant_bridge, test_hr_adapter_first_message_posts_only_instantaneous)
{
	struct radiant_hr_adapter a;
	uint8_t              b[8];
	uint32_t             n;

	radiant_hr_adapter_init(&a);
	body(b, 0x00u, 1000u, 50u, 72u);

	n = radiant_hr_adapter_decode(&a, 7u, b, 12345u);
	zassert_equal(n, 1u);

	radiant_bridge_drain();
	zassert_equal(cap_n, 1u, NULL);
	zassert_equal(cap_buf[0].field_type, RADIANT_FIELD_HEART_RATE, NULL);
	zassert_equal(cap_buf[0].field_id, RADIANT_HR_FIELD_COMPUTED_BPM, NULL);
	zassert_equal(cap_buf[0].raw, 72, NULL);
	zassert_equal(cap_buf[0].source, 7u);
}

ZTEST(radiant_bridge, test_hr_adapter_second_message_posts_all_three)
{
	struct radiant_hr_adapter a;
	uint8_t              b[8];

	radiant_hr_adapter_init(&a);
	body(b, 0x00u, 1000u, 50u, 72u);
	radiant_hr_adapter_decode(&a, 1u, b, 0u);
	radiant_bridge_drain();
	cap_n = 0u;

	/* One beat, 1024/1024 s later - exactly one second. */
	body(b, 0x00u, 2024u, 51u, 73u);
	radiant_hr_adapter_decode(&a, 1u, b, 1000000u);
	radiant_bridge_drain();

	zassert_equal(cap_n, 3u);

	zassert_equal(cap_buf[0].field_id, RADIANT_HR_FIELD_COMPUTED_BPM, NULL);
	zassert_equal(cap_buf[0].raw, 73, NULL);

	zassert_equal(cap_buf[1].field_id, RADIANT_HR_FIELD_BEAT_COUNT, NULL);
	zassert_equal(cap_buf[1].field_type, RADIANT_FIELD_EVENT_COUNT, NULL);
	zassert_true((cap_buf[1].flags & RADIANT_SAMPLE_ACCUMULATING) != 0u, NULL);
	zassert_equal(cap_buf[1].raw, 1);

	zassert_equal(cap_buf[2].field_id, RADIANT_HR_FIELD_BEAT_TIME_MS, NULL);
	zassert_equal(cap_buf[2].field_type, RADIANT_FIELD_DURATION, NULL);
	zassert_equal(cap_buf[2].exp, -3);
	zassert_equal(cap_buf[2].raw, 1000);
}

ZTEST(radiant_bridge, test_hr_adapter_beat_count_wraps_at_u8)
{
	struct radiant_hr_adapter a;
	uint8_t              b[8];

	radiant_hr_adapter_init(&a);
	body(b, 0x00u, 0u, 254u, 72u);
	radiant_hr_adapter_decode(&a, 1u, b, 0u);
	radiant_bridge_drain();
	cap_n = 0u;

	/* 254 -> 255 -> 0 -> 1 -> 2 is four beats, not a negative or
	 * wrapped-nonsense delta. */
	body(b, 0x00u, 100u, 2u, 72u);
	radiant_hr_adapter_decode(&a, 1u, b, 1000u);
	radiant_bridge_drain();

	zassert_equal(cap_buf[1].raw, 4);
}

/* The common pages, and RadiANT's 0x70-0x72, have other data where the
 * heart-rate pages have the rate. The toggle bit does not hide them. */
ZTEST(radiant_bridge, test_hr_adapter_skips_pages_without_a_heart_rate)
{
	static const uint8_t none[] = { 0x40u, 0x50u, 0x54u, 0x5Du, 0x70u, 0x71u, 0x72u, 0xD0u };
	static const uint8_t rate[] = { 0x00u, 0x3Fu, 0x5Eu, 0x6Fu, 0x73u, 0x7Fu, 0x84u };
	struct radiant_hr_adapter a;
	uint8_t b[8];

	radiant_hr_adapter_init(&a);
	for (unsigned int i = 0u; i < ARRAY_SIZE(none); i++) {
		body(b, none[i], 1000u, 9u, 72u);
		zassert_equal(0u, radiant_hr_adapter_decode(&a, 1u, b, 0u), "0x%02x", none[i]);
	}
	for (unsigned int i = 0u; i < ARRAY_SIZE(rate); i++) {
		body(b, rate[i], 1000u, 9u, 72u);
		zassert_equal(i == 0u ? 1u : 3u, radiant_hr_adapter_decode(&a, 1u, b, 0u),
			      "0x%02x", rate[i]);
	}
	radiant_bridge_drain();
	/* And they did not become the baseline of the beat count. */
	zassert_equal(cap_buf[2].field_id, RADIANT_HR_FIELD_BEAT_COUNT);
	zassert_equal(cap_buf[2].raw, 0);
}

ZTEST(radiant_bridge, test_hr_adapter_event_time_conversion_exact_across_wrap)
{
	struct radiant_hr_adapter a;
	uint8_t              b[8];
	int                   i;

	/*
	 * Seventy one-beat steps of 1000 (1/1024 s): the event time passes
	 * 65536 at step 66 (66000 -> 464), so the u16 subtraction really wraps.
	 * (It used to be sixty-five steps, which reach 65000 and never wrap -
	 * dropping the (uint16_t) cast in the adapter survived it; review
	 * 2026-10-31, E3-4.) Converting-then-differencing would drift;
	 * differencing in 1/1024 s and converting once per publish cannot drift
	 * beyond the final rounding.
	 * Exact total: 70000/1024 s = 68359.375 ms -> truncates to 68359.
	 */
	radiant_hr_adapter_init(&a);
	body(b, 0x00u, 0u, 0u, 72u);
	radiant_hr_adapter_decode(&a, 1u, b, 0u);
	radiant_bridge_drain();

	for (i = 1; i <= 70; i++) {
		uint16_t et = (uint16_t)((uint32_t)(i * 1000) % 65536u);

		cap_n = 0u;
		body(b, 0x00u, et, (uint8_t)i, 72u);
		radiant_hr_adapter_decode(&a, 1u, b, (uint64_t)i * 1000000u);
		radiant_bridge_drain();
	}

	/* The LAST publish carries the exact running total. */
	zassert_equal(cap_buf[2].field_id, RADIANT_HR_FIELD_BEAT_TIME_MS, NULL);
	zassert_equal(cap_buf[2].raw, 68359);
}

/*
 * A receiver at a half or a quarter of a strap's rate hears every 2nd or 4th
 * message. The page toggle flips every 4, so at a quarter it differs on every
 * frame heard and at a half on every second one. The adapter does not read it:
 * the rate, the beat count and the beat times must come out as at full rate.
 * And no page may hide from such a receiver, whichever messages it lands on.
 */
static void at_a_fraction_of_the_rate(bool battery)
{
	static const uint8_t background[] = { 0x00u, 0x01u, 0x02u, 0x03u, 0x06u };

	for (uint32_t every = 1u; every <= 4u; every *= 2u) {
		for (uint32_t phase = 0u; phase < every; phase++) {
			struct radiant_hr_adapter a;
			struct radiant_profile_hr hr;
			struct radiant_profile_hr_cfg cfg = { 0 };
			uint8_t pages[128] = { 0 };
			uint32_t beats = 0u, first_beat = 0u, heard = 0u, flips = 0u;
			uint8_t toggle = 0u;

			radiant_hr_adapter_init(&a);
			zassert_equal(0, radiant_profile_hr_init(&hr, &cfg));
			radiant_profile_hr_set_computed(&hr, 150u);
			if (battery) {
				radiant_profile_hr_set_battery_level(&hr, 80u);
			}

			for (uint32_t n = 0u; n < 4096u; n++) {
				uint64_t t_us = (uint64_t)n * 246277u;
				uint8_t b[8];

				/* 150 bpm: a beat every 400 ms. */
				while ((uint64_t)(beats + 1u) * 400000u <= t_us) {
					beats++;
					radiant_profile_hr_beat(&hr,
						(uint16_t)(((uint64_t)beats * 4096u) / 10u));
				}
				(void)radiant_profile_hr_next(&hr, t_us, b);
				if ((n % every) != phase) {
					continue;
				}
				pages[b[0] & 0x7Fu] = 1u;
				flips += (n >= every && (b[0] & 0x80u) != toggle) ? 1u : 0u;
				toggle = b[0] & 0x80u;
				if ((b[0] & 0x7Fu) == 0x50u || (b[0] & 0x7Fu) == 0x51u) {
					/* No heart rate in it. */
					zassert_equal(0u, radiant_hr_adapter_decode(&a, 1u, b,
										   t_us));
					continue;
				}
				cap_n = 0u;
				(void)radiant_hr_adapter_decode(&a, 1u, b, t_us);
				radiant_bridge_drain();
				zassert_equal(cap_buf[0].raw, 150);
				if (heard == 0u) {
					first_beat = beats;
				} else {
					/* The adapter's three; the rules may add an
					 * occupancy record after them. */
					zassert_true(cap_n >= 3u);
					zassert_equal(cap_buf[1].field_id,
						      RADIANT_HR_FIELD_BEAT_COUNT);
					zassert_equal(cap_buf[2].field_id,
						      RADIANT_HR_FIELD_BEAT_TIME_MS);
					zassert_equal(cap_buf[1].raw,
						      (int64_t)(beats - first_beat));
					zassert_within(cap_buf[2].raw,
						       (int64_t)(beats - first_beat) * 400, 2);
				}
				heard++;
			}
			zassert_within(flips, 4096u / 4u, 1u, "%ux: %u flips", every, flips);
			zassert_true(pages[0x04] && pages[0x50] && pages[0x51]);
			for (unsigned int i = 0u; i < ARRAY_SIZE(background); i++) {
				zassert_true(pages[background[i]], "%ux phase %u misses 0x%02x",
					     every, phase, background[i]);
			}
			zassert_equal(pages[0x07], battery ? 1u : 0u, "%ux phase %u", every, phase);
		}
	}
}

ZTEST(radiant_bridge, test_hr_adapter_at_a_fraction_of_the_straps_rate)
{
	at_a_fraction_of_the_rate(false);
	at_a_fraction_of_the_rate(true);
}

static void *bridge_setup(void)
{
	return NULL;
}

ZTEST_SUITE(radiant_bridge, NULL, bridge_setup, test_reset, NULL, NULL);
