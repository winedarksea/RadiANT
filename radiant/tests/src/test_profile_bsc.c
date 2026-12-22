/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_profile_bsc.c - ANT+ Bike Speed and Cadence (0x79/0x7A/0x7B).
 *
 * Two suites. radiant_profile_bsc covers the page codec and the calculator in
 * radiant_profile_bsc.c. radiant_bsc_adapter covers the adapter onto the
 * sample bus; it captures what the adapter posts with a sink that filters on
 * one source, the same way test_radar_adapter.c and test_power_adapter.c do.
 *
 * The golden vectors in radiant_profile_bsc's first case are shared byte for
 * byte with tools/test_ant_pages.py (TestBscStandalonePages). Change both or
 * neither.
 *
 * Integer arithmetic only. Expected values that are not obvious are worked
 * out in the comments beside them.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_bsc_adapter.h>
#include <radiant/radiant_profile_bsc.h>
#include <radiant/radiant_profile_power.h>
#include <radiant/radiant_rules.h>

#define KIND_CAD RADIANT_PROFILE_BSC_KIND_CADENCE
#define KIND_SPD RADIANT_PROFILE_BSC_KIND_SPEED

/* Golden vectors, one per encoder. Shared with tools/test_ant_pages.py. */
static const uint8_t vec_combined[8] = {0x10u, 0x20u, 0x23u, 0x01u, 0xCDu, 0xABu, 0x67u, 0x45u};
static const uint8_t vec_page0[8] = {0x80u, 0xFFu, 0xFFu, 0xFFu, 0x34u, 0x12u, 0x56u, 0x00u};
static const uint8_t vec_page1[8] = {0x01u, 0x40u, 0x42u, 0x0Fu, 0x34u, 0x12u, 0x56u, 0x00u};
static const uint8_t vec_page2[8] = {0x82u, 0x01u, 0xEFu, 0xBEu, 0x34u, 0x12u, 0x56u, 0x00u};
static const uint8_t vec_page3[8] = {0x03u, 0x05u, 0x0Au, 0x11u, 0x34u, 0x12u, 0x56u, 0x00u};

/* Feed one event to the calculator. */
static int feed(struct radiant_profile_bsc_calc *c, uint16_t time_1024, uint16_t revs,
		uint32_t t_ms, enum radiant_profile_bsc_kind kind, uint16_t circ_mm,
		struct radiant_profile_bsc_result *r)
{
	const struct radiant_profile_bsc_event ev = {
		.time_1024 = time_1024,
		.revs = revs,
	};

	return radiant_profile_bsc_calc_update(c, &ev, t_ms, kind, circ_mm, r);
}

/* ---------------------------------------------------------------------------
 * radiant_profile_bsc: codec
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_profile_bsc, test_golden_vectors_encode_and_round_trip)
{
	const struct radiant_profile_bsc_event cad = {.time_1024 = 0x2010u, .revs = 0x0123u};
	const struct radiant_profile_bsc_event spd = {.time_1024 = 0xABCDu, .revs = 0x4567u};
	const struct radiant_profile_bsc_event ev = {.time_1024 = 0x1234u, .revs = 0x0056u};
	struct radiant_profile_bsc_event got_cad;
	struct radiant_profile_bsc_event got_spd;
	struct radiant_profile_bsc_event got;
	uint8_t body[8];
	uint8_t mfr;
	uint16_t serial_hi;
	uint8_t hw;
	uint8_t sw;
	uint8_t model;
	uint32_t oper_s;

	/* Combined 0x79: cadence in bytes 0..3, speed in bytes 4..7. */
	zassert_equal(radiant_profile_bsc_encode_combined(&cad, &spd, body), 0, NULL);
	zassert_mem_equal(body, vec_combined, 8, NULL);
	zassert_equal(radiant_profile_bsc_decode_combined(vec_combined, &got_cad, &got_spd),
		      0, NULL);
	zassert_equal(got_cad.time_1024, 0x2010u, NULL);
	zassert_equal(got_cad.revs, 0x0123u, NULL);
	zassert_equal(got_spd.time_1024, 0xABCDu, NULL);
	zassert_equal(got_spd.revs, 0x4567u, NULL);

	/* Page 0 with the toggle set: byte 0 is 0x80. */
	zassert_equal(radiant_profile_bsc_encode_page0(true, &ev, body), 0, NULL);
	zassert_mem_equal(body, vec_page0, 8, NULL);
	zassert_equal(radiant_profile_bsc_decode_event(vec_page0, &got), 0, NULL);
	zassert_equal(got.time_1024, 0x1234u, NULL);
	zassert_equal(got.revs, 0x0056u, NULL);

	/* Page 1: 2000000 s is 1000000 units of 2 s = 0x0F4240, bytes 40 42 0F. */
	zassert_equal(radiant_profile_bsc_encode_page1(false, 2000000u, &ev, body), 0, NULL);
	zassert_mem_equal(body, vec_page1, 8, NULL);
	zassert_equal(radiant_profile_bsc_decode_page1(vec_page1, &oper_s), 0, NULL);
	zassert_equal(oper_s, 2000000u, NULL);

	/* Page 2: manufacturer 0x01, serial upper half 0xBEEF (LE), toggle set. */
	zassert_equal(radiant_profile_bsc_encode_page2(true, 0x01u, 0xBEEFu, &ev, body), 0,
		      NULL);
	zassert_mem_equal(body, vec_page2, 8, NULL);
	zassert_equal(radiant_profile_bsc_decode_page2(vec_page2, &mfr, &serial_hi), 0, NULL);
	zassert_equal(mfr, 0x01u, NULL);
	zassert_equal(serial_hi, 0xBEEFu, NULL);

	/* Page 3: hardware 0x05, software 0x0A, model 0x11. */
	zassert_equal(radiant_profile_bsc_encode_page3(false, 0x05u, 0x0Au, 0x11u, &ev, body),
		      0, NULL);
	zassert_mem_equal(body, vec_page3, 8, NULL);
	zassert_equal(radiant_profile_bsc_decode_page3(vec_page3, &hw, &sw, &model), 0, NULL);
	zassert_equal(hw, 0x05u, NULL);
	zassert_equal(sw, 0x0Au, NULL);
	zassert_equal(model, 0x11u, NULL);
}

ZTEST(radiant_profile_bsc, test_page_decoders_accept_only_their_page)
{
	const struct radiant_profile_bsc_event ev = {.time_1024 = 0x1234u, .revs = 0x0056u};
	const uint8_t page4[8] = {0x84u, 0x01u, 0x02u, 0x03u, 0x34u, 0x12u, 0x56u, 0x00u};
	uint8_t body1[8];
	uint8_t body2[8];
	uint8_t body3[8];
	uint8_t mfr;
	uint16_t serial_hi;
	uint8_t hw;
	uint8_t sw;
	uint8_t model;
	uint32_t oper_s;
	struct radiant_profile_bsc_event got;

	/* Toggle set on page 1: byte 0 is 0x81, still accepted. */
	zassert_equal(radiant_profile_bsc_encode_page1(true, 2000000u, &ev, body1), 0, NULL);
	zassert_equal(body1[0], 0x81u, NULL);
	zassert_equal(radiant_profile_bsc_decode_page1(body1, &oper_s), 0, NULL);
	zassert_equal(oper_s, 2000000u, NULL);

	/* Toggle set on page 2: byte 0 is 0x82, accepted by decode_page2 only. */
	zassert_equal(radiant_profile_bsc_encode_page2(true, 0x01u, 0xBEEFu, &ev, body2), 0,
		      NULL);
	zassert_equal(radiant_profile_bsc_decode_page2(body2, &mfr, &serial_hi), 0, NULL);
	zassert_equal(serial_hi, 0xBEEFu, NULL);
	zassert_equal(radiant_profile_bsc_decode_page1(body2, &oper_s), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_decode_page3(body2, &hw, &sw, &model), -EINVAL, NULL);

	/* Page 3 body is refused by pages 1 and 2. */
	zassert_equal(radiant_profile_bsc_encode_page3(false, 0x05u, 0x0Au, 0x11u, &ev, body3),
		      0, NULL);
	zassert_equal(radiant_profile_bsc_decode_page1(body3, &oper_s), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_decode_page2(body3, &mfr, &serial_hi), -EINVAL, NULL);

	/* Page 0 body is refused by page 1. */
	zassert_equal(radiant_profile_bsc_decode_page1(vec_page0, &oper_s), -EINVAL, NULL);

	/* Page 4 (later profile revision, not decoded here): byte 0 & 0x7F is 4,
	 * which no page decoder accepts. The event in bytes 4..7 still decodes. */
	zassert_equal(radiant_profile_bsc_decode_page1(page4, &oper_s), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_decode_page2(page4, &mfr, &serial_hi), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_decode_page3(page4, &hw, &sw, &model), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_decode_event(page4, &got), 0, NULL);
	zassert_equal(got.time_1024, 0x1234u, NULL);
	zassert_equal(got.revs, 0x0056u, NULL);
}

ZTEST(radiant_profile_bsc, test_null_and_operating_time_range)
{
	const struct radiant_profile_bsc_event ev = {.time_1024 = 0x1234u, .revs = 0x0056u};
	struct radiant_profile_bsc_event a;
	struct radiant_profile_bsc_event b;
	uint8_t body[8];
	uint32_t oper_s;

	zassert_equal(radiant_profile_bsc_decode_combined(NULL, &a, &b), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_decode_combined(vec_combined, NULL, &b), -EINVAL,
		      NULL);
	zassert_equal(radiant_profile_bsc_decode_event(NULL, &a), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_decode_event(vec_page0, NULL), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_decode_page1(NULL, &oper_s), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_decode_page1(vec_page1, NULL), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_encode_combined(NULL, &ev, body), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_encode_page0(false, NULL, body), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_encode_page1(false, 0u, NULL, body), -EINVAL, NULL);

	/* 24-bit units of 2 s: 0xFFFFFF units is 2 * 0xFFFFFF s, and one unit more is refused. */
	zassert_equal(radiant_profile_bsc_encode_page1(false, 33554432u, &ev, body), -EINVAL,
		      NULL); /* 2 * (0xFFFFFF + 1) s = 0x1000000 units */
	zassert_equal(radiant_profile_bsc_encode_page1(false, 33554430u, &ev, body), 0, NULL);
	zassert_equal(body[1], 0xFFu, NULL);
	zassert_equal(body[2], 0xFFu, NULL);
	zassert_equal(body[3], 0xFFu, NULL);
	zassert_equal(radiant_profile_bsc_decode_page1(body, &oper_s), 0, NULL);
	zassert_equal(oper_s, 33554430u, NULL);

	/* Odd seconds round down: 5 s is 2 units, 4 s. */
	zassert_equal(radiant_profile_bsc_encode_page1(false, 5u, &ev, body), 0, NULL);
	zassert_equal(radiant_profile_bsc_decode_page1(body, &oper_s), 0, NULL);
	zassert_equal(oper_s, 4u, NULL);
}

/* ---------------------------------------------------------------------------
 * radiant_profile_bsc: calculator
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_profile_bsc, test_steady_90_rpm_is_9000_centi_rpm)
{
	struct radiant_profile_bsc_calc c;
	struct radiant_profile_bsc_result r;

	radiant_profile_bsc_calc_init(&c, 0u);

	/* 90 rpm is one rev per 1024*60/90 = 682.67 ticks, so three revs span
	 * 2048 ticks (2 s). A NEW value: 3 * 6144000 = 18432000, rounding term
	 * 1024, (18432000 + 1024) / 2048 = 9000.5, so 9000 (90.00 rpm). */
	zassert_equal(feed(&c, 0u, 0u, 0u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);
	/* The sensor repeats its event between revolutions. No value yet, so
	 * BASELINE, not HELD. */
	zassert_equal(feed(&c, 0u, 0u, 250u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);

	zassert_equal(feed(&c, 2048u, 3u, 2000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);
	zassert_equal(r.d_revs, 3u, NULL);
	zassert_equal(r.d_time_1024, 2048u, NULL);

	zassert_equal(feed(&c, 2048u, 3u, 2250u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_HELD,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);
	zassert_equal(feed(&c, 2048u, 3u, 2500u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_HELD,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);

	zassert_equal(feed(&c, 4096u, 6u, 3000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);
	zassert_equal(r.d_revs, 3u, NULL);
	zassert_equal(r.d_time_1024, 2048u, NULL);
}

ZTEST(radiant_profile_bsc, test_speed_is_circumference_times_revs_over_time)
{
	struct radiant_profile_bsc_calc c;
	struct radiant_profile_bsc_result r;

	radiant_profile_bsc_calc_init(&c, 0u);
	zassert_equal(feed(&c, 0u, 0u, 0u, KIND_SPD, 2105u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);

	/* 2 revs of 2105 mm in 1024 ticks (1 s): 4210 * 1024 / 1024 = 4210 mm/s. */
	zassert_equal(feed(&c, 1024u, 2u, 1000u, KIND_SPD, 2105u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 4210u, NULL);
	zassert_equal(r.d_revs, 2u, NULL);
	zassert_equal(r.d_time_1024, 1024u, NULL);
}

ZTEST(radiant_profile_bsc, test_u16_wrap_of_time_and_revs_is_transparent)
{
	struct radiant_profile_bsc_calc c;
	struct radiant_profile_bsc_result r;

	/* Cadence: time 0xF800 -> 0x0000 is 0x0800 = 2048; revs 0xFFFE -> 0x0001
	 * is 3. Same as the unwrapped 63488 -> 65536 and 65534 -> 65537 step. */
	radiant_profile_bsc_calc_init(&c, 0u);
	zassert_equal(feed(&c, 0xF800u, 0xFFFEu, 0u, KIND_CAD, 0u, &r),
		      RADIANT_PROFILE_BSC_BASELINE, NULL);
	zassert_equal(feed(&c, 0x0000u, 0x0001u, 2000u, KIND_CAD, 0u, &r),
		      RADIANT_PROFILE_BSC_NEW, NULL);
	zassert_equal(r.d_time_1024, 2048u, NULL);
	zassert_equal(r.d_revs, 3u, NULL);
	zassert_equal(r.value, 9000u, NULL);

	/* Speed: time 0xFC00 -> 0x0000 is 0x0400 = 1024; revs 0xFFFF -> 0x0001 is 2. */
	radiant_profile_bsc_calc_init(&c, 0u);
	zassert_equal(feed(&c, 0xFC00u, 0xFFFFu, 0u, KIND_SPD, 2105u, &r),
		      RADIANT_PROFILE_BSC_BASELINE, NULL);
	zassert_equal(feed(&c, 0x0000u, 0x0001u, 1000u, KIND_SPD, 2105u, &r),
		      RADIANT_PROFILE_BSC_NEW, NULL);
	zassert_equal(r.d_time_1024, 1024u, NULL);
	zassert_equal(r.d_revs, 2u, NULL);
	zassert_equal(r.value, 4210u, NULL);
}

ZTEST(radiant_profile_bsc, test_stale_holds_then_reports_zero)
{
	struct radiant_profile_bsc_calc c;
	struct radiant_profile_bsc_result r;

	radiant_profile_bsc_calc_init(&c, 3000u);

	/* Baseline; a repeat before any value exists is BASELINE, not HELD. */
	zassert_equal(feed(&c, 0u, 0u, 0u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);
	zassert_equal(feed(&c, 0u, 0u, 250u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);

	zassert_equal(feed(&c, 2048u, 3u, 1000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);

	/* Repeats up to 2999 ms after the last event hold the value. */
	zassert_equal(feed(&c, 2048u, 3u, 2000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_HELD,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);
	zassert_equal(feed(&c, 2048u, 3u, 3999u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_HELD,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);

	/* 3000 ms since the last event: stopped, value 0. */
	zassert_equal(feed(&c, 2048u, 3u, 4000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_STALE,
		      NULL);
	zassert_equal(r.value, 0u, NULL);
	zassert_equal(feed(&c, 2048u, 3u, 4250u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_STALE,
		      NULL);
	zassert_equal(r.value, 0u, NULL);

	/* Pedalling resumes 4000 ms after the last event, inside the wrap
	 * guard: the baseline survived the stop, so the first event is NEW
	 * (2048 ticks, 3 revs, 9000). */
	zassert_equal(feed(&c, 4096u, 6u, 5000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);
}

ZTEST(radiant_profile_bsc, test_stale_limit_is_configurable)
{
	struct radiant_profile_bsc_calc c;
	struct radiant_profile_bsc_result r;

	radiant_profile_bsc_calc_init(&c, 1000u);
	zassert_equal(feed(&c, 0u, 0u, 0u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);
	zassert_equal(feed(&c, 2048u, 3u, 500u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);

	/* 999 ms since the last event: still held. */
	zassert_equal(feed(&c, 2048u, 3u, 1499u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_HELD,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);

	/* 1000 ms since the last event: stale. */
	zassert_equal(feed(&c, 2048u, 3u, 1500u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_STALE,
		      NULL);
	zassert_equal(r.value, 0u, NULL);
}

ZTEST(radiant_profile_bsc, test_gap_over_60s_rebaselines_and_boundary_is_inclusive)
{
	struct radiant_profile_bsc_calc c;
	struct radiant_profile_bsc_result r;

	radiant_profile_bsc_calc_init(&c, 0u);
	zassert_equal(feed(&c, 0u, 0u, 0u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);
	zassert_equal(feed(&c, 2048u, 3u, 1000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);

	/* Exactly 60000 ms since the last event is inside the guard: a NEW value. */
	zassert_equal(feed(&c, 4096u, 6u, 61000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);

	/* 60001 ms since the last event: re-baseline, no value. */
	zassert_equal(feed(&c, 6144u, 9u, 121001u, KIND_CAD, 0u, &r),
		      RADIANT_PROFILE_BSC_BASELINE, NULL);
	zassert_equal(r.value, 0u, NULL);

	/* The next sane event is NEW again. */
	zassert_equal(feed(&c, 8192u, 12u, 121251u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);

	/* An aliased event time: one rev 64.5 s later reads as d_time 512
	 * (65.5 s of ticks wrapped to 0.5 s), which unguarded would be
	 * (6144000 + 256) / 512 = 12000, 120 rpm. The guard re-baselines. */
	zassert_equal(feed(&c, 8704u, 13u, 185751u, KIND_CAD, 0u, &r),
		      RADIANT_PROFILE_BSC_BASELINE, NULL);
	zassert_equal(r.value, 0u, NULL);
}

ZTEST(radiant_profile_bsc, test_cadence_out_of_bounds_rebaselines)
{
	struct radiant_profile_bsc_calc c;
	struct radiant_profile_bsc_result r;

	/* d_revs 700 is over RADIANT_PROFILE_BSC_CAD_DREVS_MAX (699). */
	radiant_profile_bsc_calc_init(&c, 0u);
	zassert_equal(feed(&c, 0u, 0u, 0u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);
	zassert_equal(feed(&c, 1024u, 700u, 1000u, KIND_CAD, 0u, &r),
		      RADIANT_PROFILE_BSC_BASELINE, NULL);
	/* 3 revs in 1024 ticks: 3 * 6144000 + 512 = 18432512, / 1024 = 18000.5, so 18000. */
	zassert_equal(feed(&c, 2048u, 703u, 2000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 18000u, NULL);

	/* d_revs 699 with the longest d_time is still accepted. 699 * 6144000 =
	 * 4294656000; plus 32767 rounding = 4294688767; / 65535 = 65532.75, so
	 * 65532 (under the u16 limit, a NEW value). */
	radiant_profile_bsc_calc_init(&c, 0u);
	zassert_equal(feed(&c, 0u, 0u, 0u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);
	zassert_equal(feed(&c, 65535u, 699u, 1000u, KIND_CAD, 0u, &r),
		      RADIANT_PROFILE_BSC_NEW, NULL);
	zassert_equal(r.value, 65532u, NULL);
	zassert_equal(r.d_revs, 699u, NULL);

	/* A result above 65535: d_time 1 with 20 revs is 122880000. Re-baseline. */
	radiant_profile_bsc_calc_init(&c, 0u);
	zassert_equal(feed(&c, 0u, 0u, 0u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);
	zassert_equal(feed(&c, 1u, 20u, 1000u, KIND_CAD, 0u, &r),
		      RADIANT_PROFILE_BSC_BASELINE, NULL);
	zassert_equal(r.value, 0u, NULL);
	zassert_equal(feed(&c, 2049u, 23u, 2000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);

	/* Revolutions moved but the event time did not: no new event. Held,
	 * and the reference stays at (2048, 3), so the next real event
	 * differences against the last good one: (4096 - 2048, 6 - 3) = 9000. */
	radiant_profile_bsc_calc_init(&c, 0u);
	zassert_equal(feed(&c, 0u, 0u, 0u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);
	zassert_equal(feed(&c, 2048u, 3u, 1000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(feed(&c, 2048u, 4u, 2000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_HELD,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);
	zassert_equal(feed(&c, 4096u, 6u, 3000u, KIND_CAD, 0u, &r), RADIANT_PROFILE_BSC_NEW,
		      NULL);
	zassert_equal(r.value, 9000u, NULL);
	zassert_equal(r.d_revs, 3u, NULL);
}

ZTEST(radiant_profile_bsc, test_speed_out_of_bounds_rebaselines)
{
	struct radiant_profile_bsc_calc c;
	struct radiant_profile_bsc_result r;

	/* 2000 revs of 2105 mm is 4210000 mm, over RADIANT_PROFILE_BSC_SPD_DIST_MAX_MM
	 * (4190000). Re-baseline. */
	radiant_profile_bsc_calc_init(&c, 0u);
	zassert_equal(feed(&c, 0u, 0u, 0u, KIND_SPD, 2105u, &r), RADIANT_PROFILE_BSC_BASELINE,
		      NULL);
	zassert_equal(feed(&c, 1024u, 2000u, 1000u, KIND_SPD, 2105u, &r),
		      RADIANT_PROFILE_BSC_BASELINE, NULL);
	zassert_equal(r.value, 0u, NULL);

	/* The next sane event: 2 revs in 1024 ticks, 4210 mm/s. */
	zassert_equal(feed(&c, 2048u, 2002u, 2000u, KIND_SPD, 2105u, &r),
		      RADIANT_PROFILE_BSC_NEW, NULL);
	zassert_equal(r.value, 4210u, NULL);
}

ZTEST(radiant_profile_bsc, test_einval_arguments)
{
	struct radiant_profile_bsc_calc c;
	struct radiant_profile_bsc_result r;
	struct radiant_profile_bsc_event ev = {.time_1024 = 0u, .revs = 0u};

	radiant_profile_bsc_calc_init(&c, 0u);

	zassert_equal(radiant_profile_bsc_calc_update(NULL, &ev, 0u, KIND_CAD, 0u, &r), -EINVAL,
		      NULL);
	zassert_equal(radiant_profile_bsc_calc_update(&c, NULL, 0u, KIND_CAD, 0u, &r), -EINVAL,
		      NULL);
	zassert_equal(radiant_profile_bsc_calc_update(&c, &ev, 0u, KIND_CAD, 0u, NULL), -EINVAL,
		      NULL);
	/* A kind outside the two defined. */
	zassert_equal(radiant_profile_bsc_calc_update(&c, &ev, 0u, (enum radiant_profile_bsc_kind)7,
						      0u, &r),
		      -EINVAL, NULL);
	/* Speed needs a non-zero circumference. */
	zassert_equal(radiant_profile_bsc_calc_update(&c, &ev, 0u, KIND_SPD, 0u, &r), -EINVAL,
		      NULL);
}

/* ---------------------------------------------------------------------------
 * radiant_profile_bsc: page validity (0x7A/0x7B byte 0)
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_profile_bsc, test_page_tracker_constant_byte0_is_never_valid)
{
	struct radiant_profile_bsc_pages tr;

	memset(&tr, 0, sizeof(tr));
	for (int i = 0; i < 20; i++) {
		zassert_equal(radiant_profile_bsc_page(&tr, 0x00u), -1, NULL);
	}

	memset(&tr, 0, sizeof(tr));
	for (int i = 0; i < 20; i++) {
		zassert_equal(radiant_profile_bsc_page(&tr, 0x37u), -1, NULL);
	}

	zassert_equal(radiant_profile_bsc_page(NULL, 0x01u), -1, NULL);
}

ZTEST(radiant_profile_bsc, test_page_tracker_reports_the_page_of_the_changing_frame)
{
	struct radiant_profile_bsc_pages tr;
	const uint8_t page4[8] = {0x84u, 0x01u, 0x02u, 0x03u, 0x34u, 0x12u, 0x56u, 0x00u};
	const uint8_t page5[8] = {0x05u, 0x01u, 0x02u, 0x03u, 0x34u, 0x12u, 0x56u, 0x00u};
	uint32_t oper_s;
	uint8_t mfr;
	uint16_t serial_hi;

	memset(&tr, 0, sizeof(tr));
	zassert_equal(radiant_profile_bsc_page(&tr, 0x00u), -1, NULL);
	zassert_equal(radiant_profile_bsc_page(&tr, 0x00u), -1, NULL);
	/* The frame that changes byte 0 is already a real page: 0x80 is page 0 with toggle. */
	zassert_equal(radiant_profile_bsc_page(&tr, 0x80u), 0, NULL);
	zassert_equal(radiant_profile_bsc_page(&tr, 0x01u), 1, NULL);
	zassert_equal(radiant_profile_bsc_page(&tr, 0x84u), 4, NULL);
	zassert_equal(radiant_profile_bsc_page(&tr, 0x05u), 5, NULL);
	/* Once valid it stays valid, repeats included. */
	zassert_equal(radiant_profile_bsc_page(&tr, 0x05u), 5, NULL);
	zassert_equal(radiant_profile_bsc_page(&tr, 0x00u), 0, NULL);

	/* Unknown pages decode as nothing. */
	zassert_equal(radiant_profile_bsc_decode_page1(page4, &oper_s), -EINVAL, NULL);
	zassert_equal(radiant_profile_bsc_decode_page2(page5, &mfr, &serial_hi), -EINVAL, NULL);
}

/* ---------------------------------------------------------------------------
 * radiant_profile_bsc: oracle against the power meter's page 0x10 cadence
 * ---------------------------------------------------------------------------
 */

/* Revolution n completes at n * 1024 * 60 / 87 ticks, rounded to nearest.
 * 1024 * 60 = 61440, and round(x / y) = (2x + y) / (2y), with y = 87 and
 * 2y = 174. Revolutions are 706 or 707 ticks apart. */
static uint32_t oracle_rev_time(uint32_t n)
{
	return (2u * n * 61440u + 87u) / 174u;
}

ZTEST(radiant_profile_bsc, test_oracle_120s_ride_at_87_rpm_agrees_with_power_page)
{
	struct radiant_profile_bsc_calc c;
	struct radiant_profile_bsc_result r;
	struct radiant_profile_power_std p;
	uint8_t pb[8];
	uint32_t rev = 0u;
	uint32_t n_new = 0u;
	uint32_t ticks = 0u;
	int32_t diff;
	int rc;

	radiant_profile_bsc_calc_init(&c, 0u);

	/* 487 samples at 246 ms is 119.8 s, about 4.07 Hz. The event time is
	 * u16, so it wraps at about 64 s; this ride crosses that wrap. */
	for (uint32_t k = 1u; k <= 487u; k++) {
		const uint32_t t_ms = 246u * k;

		ticks = (t_ms * 1024u) / 1000u;
		while (oracle_rev_time(rev + 1u) <= ticks) {
			rev++;
		}

		rc = feed(&c, (uint16_t)oracle_rev_time(rev), (uint16_t)rev, t_ms, KIND_CAD, 0u,
			  &r);

		if (k <= 2u) {
			/* Revolution 0 is the baseline; revolution 1 is at 706 ticks, after
			 * sample 2 (503 ticks). */
			zassert_equal(rc, RADIANT_PROFILE_BSC_BASELINE, NULL);
			continue;
		}

		zassert_true(rc == RADIANT_PROFILE_BSC_NEW || rc == RADIANT_PROFILE_BSC_HELD, NULL);
		diff = (int32_t)r.value - 8700;
		zassert_true(diff >= -100 && diff <= 100, NULL);

		if (rc == RADIANT_PROFILE_BSC_NEW) {
			/* Power meter: the same 87 rpm in its cadence byte. */
			zassert_equal(radiant_profile_power_encode_std((uint8_t)(k & 0xFFu), 0xFFu,
								       87u, 0u, 200u, pb),
				      0, NULL);
			zassert_equal(radiant_profile_power_decode_std(pb, &p), 0, NULL);
			zassert_true(p.cadence_valid, NULL);
			zassert_equal(p.cadence_rpm, 87u, NULL);

			/* |bsc_rpm - power_rpm| <= 1 rpm, in centi-rpm. */
			diff = (int32_t)r.value - 100 * (int32_t)p.cadence_rpm;
			zassert_true(diff >= -100 && diff <= 100, NULL);

			/* One rev per sample at most, and 706 or 707 ticks apart. */
			zassert_equal(r.d_revs, 1u, NULL);
			zassert_true(r.d_time_1024 == 706u || r.d_time_1024 == 707u, NULL);
			n_new++;
		}
	}

	/* Revolutions 1..173 are reported in 119.8 s. */
	zassert_true(n_new >= 170u, NULL);
	/* The ride reached the 16-bit event-time wrap. */
	zassert_true(ticks > 65536u, NULL);
}

/* ---------------------------------------------------------------------------
 * radiant_bsc_adapter: the sample bus
 * ---------------------------------------------------------------------------
 *
 * Captured by a sink filtered on one source, as test_radar_adapter.c does. The
 * bus ring holds 32 records, so every frame is drained before the next.
 */

#define BSC_SRC     0xB5C0u
#define BSC_CAP_MAX 32

/* Field bitmasks (bit n is field n): the speed half, the cadence half, and both. */
#define MASK_SPEED_HALF                                                                   \
	((1u << RADIANT_BSC_FIELD_SPEED) | (1u << RADIANT_BSC_FIELD_WHEEL_REVS) |          \
	 (1u << RADIANT_BSC_FIELD_DISTANCE) | (1u << RADIANT_BSC_FIELD_SPEED_TIME_MS))
#define MASK_CAD_HALF                                                                     \
	((1u << RADIANT_BSC_FIELD_CADENCE) | (1u << RADIANT_BSC_FIELD_CRANK_REVS) |       \
	 (1u << RADIANT_BSC_FIELD_CAD_TIME_MS))
#define MASK_COMBINED (MASK_SPEED_HALF | MASK_CAD_HALF)

static struct radiant_sample cap[BSC_CAP_MAX];
static uint32_t              cap_n;

static bool cap_want(const struct radiant_sample *s)
{
	return s->source == BSC_SRC && (s->flags & RADIANT_SAMPLE_DERIVED) == 0u;
}

static void cap_publish(const struct radiant_sample *s)
{
	if (cap_n < BSC_CAP_MAX) {
		cap[cap_n++] = *s;
	}
}

RADIANT_SINK_DEFINE(test_bsc_cap_sink, cap_want, cap_publish, NULL);

static void reset(void *unused)
{
	ARG_UNUSED(unused);
	radiant_bridge_reset();
	radiant_binding_init();
	radiant_rules_reset();
	memset(cap, 0, sizeof(cap));
	cap_n = 0u;
}

/* Drain one frame's samples into cap[]. */
static void drain(void)
{
	cap_n = 0u;
	(void)radiant_bridge_drain();
}

/* The last captured sample for field_id, or NULL. */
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

/* True when every captured sample's field is in `mask`. */
static bool fields_within(uint32_t mask)
{
	for (uint32_t i = 0u; i < cap_n; i++) {
		uint8_t id = cap[i].field_id;

		if (id >= 32u || ((1u << id) & mask) == 0u) {
			return false;
		}
	}
	return true;
}

/* An accumulating total: the posted running total must equal `want`, be
 * flagged ACCUMULATING, and strictly exceed the previous total. */
static void check_total(uint8_t field_id, uint8_t field_type, int8_t exp, int64_t want,
			  int64_t *prev)
{
	const struct radiant_sample *s = find(field_id);

	zassert_not_null(s, NULL);
	zassert_equal(s->field_type, field_type, NULL);
	zassert_equal(s->exp, exp, NULL);
	zassert_true((s->flags & RADIANT_SAMPLE_ACCUMULATING) != 0u, NULL);
	zassert_equal(s->raw, want, NULL);
	zassert_true(s->raw > *prev, NULL);
	*prev = s->raw;
}

ZTEST(radiant_bsc_adapter, test_first_frame_posts_no_accumulators)
{
	struct radiant_bsc_adapter a;
	const struct radiant_profile_bsc_event zero = {.time_1024 = 0u, .revs = 0u};
	uint8_t body[8];

	radiant_bsc_adapter_init(&a, 2105u, 0u);
	zassert_equal(radiant_profile_bsc_encode_combined(&zero, &zero, body), 0, NULL);
	zassert_equal(radiant_bsc_adapter_decode_combined(&a, BSC_SRC, body, 0u), 0u, NULL);
	drain();
	zassert_equal(cap_n, 0u, NULL);
}

ZTEST(radiant_bsc_adapter, test_combined_steady_90_rpm_and_wheel_totals_grow)
{
	struct radiant_bsc_adapter a;
	/* Crank revs, wheel revs, distance, cadence time, speed time. */
	int64_t prev[5] = {0, 0, 0, 0, 0};
	uint8_t body[8];
	uint32_t n;

	radiant_bsc_adapter_init(&a, 2105u, 0u);

	/* Frame k is at 2 s of sensor time (2048 ticks per frame). Crank: 3 revs a
	 * frame, 90 rpm. Wheel: 4 revs a frame, 2 rev/s, 4210 mm/s. Distance:
	 * 4 * 2105 = 8420 mm a frame. Forty frames carry the 16-bit event time
	 * past its wrap at frame 32 (2048 * 32 = 65536). Host time is 2 s a frame. */
	for (uint32_t k = 0u; k <= 40u; k++) {
		const struct radiant_profile_bsc_event cad = {
			.time_1024 = (uint16_t)(2048u * k),
			.revs = (uint16_t)(3u * k),
		};
		const struct radiant_profile_bsc_event spd = {
			.time_1024 = (uint16_t)(2048u * k),
			.revs = (uint16_t)(4u * k),
		};
		const uint64_t t_us = 2000000u * (uint64_t)k;
		const struct radiant_sample *s;

		zassert_equal(radiant_profile_bsc_encode_combined(&cad, &spd, body), 0, NULL);
		n = radiant_bsc_adapter_decode_combined(&a, BSC_SRC, body, t_us);
		drain();

		if (k == 0u) {
			/* Both halves are baselines: nothing is posted. */
			zassert_equal(n, 0u, NULL);
			zassert_equal(cap_n, 0u, NULL);
			continue;
		}

		/* Cadence 3 (one instantaneous, two totals) + speed 4 (one, three). */
		zassert_equal(n, 7u, NULL);
		zassert_equal(cap_n, 7u, NULL);
		zassert_true(fields_within(MASK_COMBINED), NULL);

		/* 9000 centi-rpm -> (9000 + 3) / 6 = 1500 mHz. */
		s = find(RADIANT_BSC_FIELD_CADENCE);
		zassert_not_null(s, NULL);
		zassert_equal(s->field_type, RADIANT_FIELD_FREQUENCY, NULL);
		zassert_equal(s->exp, -3, NULL);
		zassert_equal(s->raw, 1500, NULL);
		zassert_equal(s->flags, 0u, NULL);

		/* 4 revs * 2105 mm = 8420 mm in 2048 ticks: 8420 * 1024 / 2048 = 4210 mm/s. */
		s = find(RADIANT_BSC_FIELD_SPEED);
		zassert_not_null(s, NULL);
		zassert_equal(s->field_type, RADIANT_FIELD_SPEED, NULL);
		zassert_equal(s->exp, -3, NULL);
		zassert_equal(s->raw, 4210, NULL);
		zassert_equal(s->flags, 0u, NULL);

		check_total(RADIANT_BSC_FIELD_CRANK_REVS, RADIANT_FIELD_REVOLUTIONS, 0,
			      3 * (int64_t)k, &prev[0]);
		check_total(RADIANT_BSC_FIELD_WHEEL_REVS, RADIANT_FIELD_REVOLUTIONS, 0,
			      4 * (int64_t)k, &prev[1]);
		check_total(RADIANT_BSC_FIELD_DISTANCE, RADIANT_FIELD_DISTANCE, -3,
			      8420 * (int64_t)k, &prev[2]);
		/* 2048 ticks a frame is 2000 ms: 2048 * 1000 / 1024 = 2000. */
		check_total(RADIANT_BSC_FIELD_CAD_TIME_MS, RADIANT_FIELD_DURATION, -3,
			      2000 * (int64_t)k, &prev[3]);
		check_total(RADIANT_BSC_FIELD_SPEED_TIME_MS, RADIANT_FIELD_DURATION, -3,
			      2000 * (int64_t)k, &prev[4]);
	}
}

ZTEST(radiant_bsc_adapter, test_speed_decode_posts_only_the_speed_half)
{
	struct radiant_bsc_adapter a;
	uint8_t body[8];
	uint32_t n;

	radiant_bsc_adapter_init(&a, 2105u, 0u);

	for (uint32_t k = 0u; k <= 5u; k++) {
		const struct radiant_profile_bsc_event ev = {
			.time_1024 = (uint16_t)(2048u * k),
			.revs = (uint16_t)(4u * k),
		};
		const struct radiant_sample *s;

		/* 0x7B frame: bytes 4..7 are the speed event. */
		zassert_equal(radiant_profile_bsc_encode_page0(false, &ev, body), 0, NULL);
		n = radiant_bsc_adapter_decode_speed(&a, BSC_SRC, body, (uint64_t)k * 2000000u);
		drain();

		if (k == 0u) {
			zassert_equal(n, 0u, NULL);
			zassert_equal(cap_n, 0u, NULL);
			continue;
		}

		/* Speed 1 + wheel revs, distance, speed time: 4 samples. */
		zassert_equal(n, 4u, NULL);
		zassert_equal(cap_n, 4u, NULL);
		zassert_true(fields_within(MASK_SPEED_HALF), NULL);

		s = find(RADIANT_BSC_FIELD_SPEED);
		zassert_not_null(s, NULL);
		zassert_equal(s->raw, 4210, NULL);
		zassert_equal(s->exp, -3, NULL);
		zassert_equal(s->field_type, RADIANT_FIELD_SPEED, NULL);

		s = find(RADIANT_BSC_FIELD_WHEEL_REVS);
		zassert_not_null(s, NULL);
		zassert_equal(s->raw, 4 * (int64_t)k, NULL);
	}
}

/* The wheel stops and the sensor goes on repeating its last event, page byte
 * and toggle changing: the last speed for under 3 s, then 0 on every frame
 * (posted, not merely withheld), with the totals frozen. A new revolution
 * more than 60 s later is a baseline, not a speed made up from the pause. */
ZTEST(radiant_bsc_adapter, test_stopped_wheel_posts_zero_speed)
{
	struct radiant_bsc_adapter a;
	struct radiant_profile_bsc_event ev = {.time_1024 = 0u, .revs = 0u};
	const struct radiant_sample *s;
	uint8_t body[8];
	uint64_t t_us = 0u;
	uint64_t stop_us = 0u;
	uint32_t zeros = 0u;

	radiant_bsc_adapter_init(&a, 2105u, 0u);
	for (uint32_t k = 0u; k < 8u; k++) {
		zassert_equal(radiant_profile_bsc_encode_page0(false, &ev, body), 0, NULL);
		(void)radiant_bsc_adapter_decode_speed(&a, BSC_SRC, body, t_us);
		drain();
		stop_us = t_us;
		t_us += 250000u;
		ev.time_1024 += 256u;
		ev.revs += 1u;
	}
	ev.time_1024 -= 256u;
	ev.revs -= 1u;
	s = find(RADIANT_BSC_FIELD_SPEED);
	zassert_not_null(s, NULL);
	zassert_equal(s->raw, 8420, NULL);

	for (; t_us < stop_us + 70000000u; t_us += 250000u) {
		zassert_equal(radiant_profile_bsc_encode_page0((t_us / 1000000u) & 1u, &ev,
							       body), 0, NULL);
		(void)radiant_bsc_adapter_decode_speed(&a, BSC_SRC, body, t_us);
		drain();
		s = find(RADIANT_BSC_FIELD_SPEED);
		zassert_not_null(s, "a speed on every frame");
		if (t_us - stop_us < 2900000u) {
			zassert_equal(s->raw, 8420, NULL);
		} else if (t_us - stop_us > 3200000u) {
			zassert_equal(s->raw, 0, NULL);
			zeros++;
		}
		s = find(RADIANT_BSC_FIELD_WHEEL_REVS);
		zassert_not_null(s, NULL);
		zassert_equal(s->raw, 7, NULL);
	}
	zassert_true(zeros > 200u, NULL);

	ev.time_1024 += 512u;
	ev.revs += 1u;
	zassert_equal(radiant_profile_bsc_encode_page0(false, &ev, body), 0, NULL);
	(void)radiant_bsc_adapter_decode_speed(&a, BSC_SRC, body, t_us);
	drain();
	zassert_is_null(find(RADIANT_BSC_FIELD_SPEED), NULL);
}

ZTEST(radiant_bsc_adapter, test_cadence_decode_posts_only_the_cadence_half)
{
	struct radiant_bsc_adapter a;
	uint8_t body[8];
	uint32_t n;

	radiant_bsc_adapter_init(&a, 2105u, 0u);

	for (uint32_t k = 0u; k <= 5u; k++) {
		const struct radiant_profile_bsc_event ev = {
			.time_1024 = (uint16_t)(2048u * k),
			.revs = (uint16_t)(3u * k),
		};
		const struct radiant_sample *s;

		/* 0x7A frame: bytes 4..7 are the cadence event. */
		zassert_equal(radiant_profile_bsc_encode_page0(false, &ev, body), 0, NULL);
		n = radiant_bsc_adapter_decode_cadence(&a, BSC_SRC, body, (uint64_t)k * 2000000u);
		drain();

		if (k == 0u) {
			zassert_equal(n, 0u, NULL);
			zassert_equal(cap_n, 0u, NULL);
			continue;
		}

		/* Cadence 1 + crank revs, cadence time: 3 samples. */
		zassert_equal(n, 3u, NULL);
		zassert_equal(cap_n, 3u, NULL);
		zassert_true(fields_within(MASK_CAD_HALF), NULL);

		s = find(RADIANT_BSC_FIELD_CADENCE);
		zassert_not_null(s, NULL);
		zassert_equal(s->raw, 1500, NULL);
		zassert_equal(s->exp, -3, NULL);
		zassert_equal(s->field_type, RADIANT_FIELD_FREQUENCY, NULL);

		s = find(RADIANT_BSC_FIELD_CRANK_REVS);
		zassert_not_null(s, NULL);
		zassert_equal(s->raw, 3 * (int64_t)k, NULL);
		zassert_true((s->flags & RADIANT_SAMPLE_ACCUMULATING) != 0u, NULL);
	}
}

ZTEST_SUITE(radiant_profile_bsc, NULL, NULL, NULL, NULL, NULL);
ZTEST_SUITE(radiant_bsc_adapter, NULL, NULL, reset, NULL, NULL);
