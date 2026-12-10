/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_sensor_rsc, the running publisher: one snapshot for the ANT+ SDM
 * master and the RSC Measurement. Staleness, moving time, strides in / steps
 * out, Total Distance and Set Cumulative Value (BLE only), the SDM latency and
 * the 1 Hz BLE cadence.
 *
 * The two SDM setters are faked here: they record what the publisher handed
 * the master. The page bytes they produce are test_profile_sdm.c's business.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_rscs.h>
#include <radiant/radiant_profile_sdm.h>
#include <radiant/radiant_sensor_rsc.h>

static struct {
	int motion_calls;
	uint32_t speed_mm_s;
	uint8_t cad;
	uint8_t frac;
	bool active;
	int acc_calls;
	uint32_t elapsed_ms;
	uint64_t distance_mm;
	uint32_t strides;
	uint8_t latency;
} fake;

void radiant_profile_sdm_set_motion(struct radiant_profile_sdm *sdm, uint32_t speed_mm_s,
				    uint8_t cadence_strides_min, uint8_t cadence_frac_16,
				    bool active)
{
	ARG_UNUSED(sdm);
	fake.motion_calls++;
	fake.speed_mm_s = speed_mm_s;
	fake.cad = cadence_strides_min;
	fake.frac = cadence_frac_16;
	fake.active = active;
}

void radiant_profile_sdm_set_accumulators(struct radiant_profile_sdm *sdm, uint32_t elapsed_ms,
					  uint64_t distance_mm, uint32_t strides,
					  uint8_t latency_32)
{
	ARG_UNUSED(sdm);
	fake.acc_calls++;
	fake.elapsed_ms = elapsed_ms;
	fake.distance_mm = distance_mm;
	fake.strides = strides;
	fake.latency = latency_32;
}

#define STALE_MS 3000u

static struct radiant_sensor_rsc p;

static void rsc_reset(void *f)
{
	ARG_UNUSED(f);
	memset(&fake, 0, sizeof(fake));
	zassert_ok(radiant_sensor_rsc_init(&p, STALE_MS, 0u));
}

ZTEST_SUITE(radiant_sensor_rsc, NULL, NULL, rsc_reset, NULL, NULL);

ZTEST(radiant_sensor_rsc, test_one_snapshot_both_radios)
{
	struct radiant_ble_rscs_meas m;

	/* 3 m/s at 85.5 strides/min. */
	radiant_sensor_rsc_motion(&p, 3000u, 85u * 16u + 8u, 100u);
	radiant_sensor_rsc_strides(&p, 10u, 21000u, 100u);

	radiant_sensor_rsc_to_sdm(&p, 100u, NULL);
	zassert_equal(fake.speed_mm_s, 3000u);
	zassert_equal(fake.cad, 85u, "SDM: integer STRIDES/min, truncated");
	zassert_equal(fake.frac, 8u, "SDM: the 1/16 nibble");
	zassert_true(fake.active);
	zassert_equal(fake.distance_mm, 21000u);
	zassert_equal(fake.strides, 10u);

	radiant_sensor_rsc_meas(&p, 100u, &m);
	zassert_equal(m.speed_256, 768u);
	zassert_equal(m.cadence_spm, 171u, "RSC: STEPS/min, doubled before rounding");
	zassert_true(m.stride_present);
	zassert_equal(m.stride_cm, radiant_ble_rscs_stride_cm(3000u, 85u * 16u + 8u));
	zassert_true(m.total_present);
	zassert_equal(m.total_dm, 210u);
	zassert_true(m.running);
}

ZTEST(radiant_sensor_rsc, test_walking_below_the_split)
{
	struct radiant_ble_rscs_meas m;

	radiant_sensor_rsc_motion(&p, RADIANT_BLE_RSCS_RUNNING_MM_S - 1u, 60u * 16u, 0u);
	radiant_sensor_rsc_meas(&p, 0u, &m);
	zassert_false(m.running);
	radiant_sensor_rsc_motion(&p, RADIANT_BLE_RSCS_RUNNING_MM_S, 60u * 16u, 10u);
	radiant_sensor_rsc_meas(&p, 10u, &m);
	zassert_true(m.running);

	/* A sensor-specific split. */
	zassert_ok(radiant_sensor_rsc_init(&p, STALE_MS, 1500u));
	radiant_sensor_rsc_motion(&p, 1600u, 60u * 16u, 0u);
	radiant_sensor_rsc_meas(&p, 0u, &m);
	zassert_true(m.running);
}

ZTEST(radiant_sensor_rsc, test_stale_zeroes_motion_keeps_accumulators)
{
	struct radiant_ble_rscs_meas m;

	radiant_sensor_rsc_motion(&p, 3000u, 85u * 16u, 0u);
	radiant_sensor_rsc_strides(&p, 4u, 8000u, 0u);
	zassert_equal(radiant_sensor_rsc_speed_mm_s(&p, STALE_MS - 1u), 3000u);
	zassert_equal(radiant_sensor_rsc_speed_mm_s(&p, STALE_MS), 0u);
	zassert_false(radiant_sensor_rsc_active(&p, STALE_MS));

	zassert_true(radiant_sensor_rsc_tick(&p, STALE_MS));
	zassert_false(radiant_sensor_rsc_tick(&p, STALE_MS + 1u), "reported once");

	radiant_sensor_rsc_meas(&p, STALE_MS + 1u, &m);
	zassert_equal(m.speed_256, 0u);
	zassert_equal(m.cadence_spm, 0u);
	zassert_equal(m.stride_cm, 0u);
	zassert_false(m.running);
	zassert_equal(m.total_dm, 80u, "the distance run stays run");

	radiant_sensor_rsc_to_sdm(&p, STALE_MS + 1u, NULL);
	zassert_false(fake.active, "SDM use state INACTIVE");
	zassert_equal(fake.speed_mm_s, 0u);
	zassert_equal(fake.strides, 4u);
}

ZTEST(radiant_sensor_rsc, test_init_rejects_bad_stale)
{
	struct radiant_sensor_rsc q;

	memset(&q, 0xA5, sizeof(q));
	zassert_equal(radiant_sensor_rsc_init(NULL, STALE_MS, 0u), -EINVAL);
	zassert_equal(radiant_sensor_rsc_init(&q, 0u, 0u), -EINVAL,
		      "0: every reading stale on arrival");
	zassert_equal(radiant_sensor_rsc_init(&q, 0x80000000u, 0u), -EINVAL,
		      "2^31: the wrap compare would read the deadline as past");
	zassert_equal(radiant_sensor_rsc_init(&q, UINT32_MAX, 0u), -EINVAL);
	zassert_equal(q.stale_ms, 0xA5A5A5A5u, "a refused init leaves *p alone");
	zassert_ok(radiant_sensor_rsc_init(&q, 0x7FFFFFFFu, 0u));
	zassert_equal(q.stale_ms, 0x7FFFFFFFu, "kept as given, not clamped");
	zassert_ok(radiant_sensor_rsc_init(&q, 1u, 0u));
}

ZTEST(radiant_sensor_rsc, test_stride_report_keeps_speed_alive)
{
	/* Stated in the header: a stride-only report refreshes the deadline
	 * of the speed and cadence the last motion report set. */
	radiant_sensor_rsc_motion(&p, 3000u, 85u * 16u, 0u);
	radiant_sensor_rsc_strides(&p, 1u, 2000u, STALE_MS - 1u);
	zassert_equal(radiant_sensor_rsc_speed_mm_s(&p, 2u * STALE_MS - 2u), 3000u);
	zassert_equal(radiant_sensor_rsc_speed_mm_s(&p, 2u * STALE_MS - 1u), 0u);
}

ZTEST(radiant_sensor_rsc, test_stride_report_never_revives_old_speed)
{
	radiant_sensor_rsc_motion(&p, 3000u, 85u * 16u, 0u);
	/* A stride report after the gap refreshes the reading but the old
	 * speed is gone until a fresh motion report. */
	radiant_sensor_rsc_strides(&p, 1u, 2000u, STALE_MS + 500u);
	zassert_equal(radiant_sensor_rsc_speed_mm_s(&p, STALE_MS + 500u), 0u);
	zassert_equal(radiant_sensor_rsc_cadence_16(&p, STALE_MS + 500u), 0u);
	radiant_sensor_rsc_motion(&p, 2500u, 80u * 16u, STALE_MS + 600u);
	zassert_equal(radiant_sensor_rsc_speed_mm_s(&p, STALE_MS + 600u), 2500u);
}

ZTEST(radiant_sensor_rsc, test_moving_time)
{
	radiant_sensor_rsc_motion(&p, 3000u, 85u * 16u, 1000u);
	(void)radiant_sensor_rsc_tick(&p, 2000u);
	(void)radiant_sensor_rsc_tick(&p, 3000u);
	zassert_equal(radiant_sensor_rsc_active_ms(&p), 2000u);

	/* Standing (speed 0) does not count. */
	radiant_sensor_rsc_motion(&p, 0u, 0u, 3000u);
	(void)radiant_sensor_rsc_tick(&p, 4000u);
	zassert_equal(radiant_sensor_rsc_active_ms(&p), 2000u);

	/* Moving again, then silent: counted up to the deadline only. */
	radiant_sensor_rsc_motion(&p, 3000u, 85u * 16u, 4000u);
	(void)radiant_sensor_rsc_tick(&p, 20000u);
	zassert_equal(radiant_sensor_rsc_active_ms(&p), 2000u + STALE_MS);

	radiant_sensor_rsc_to_sdm(&p, 20000u, NULL);
	zassert_equal(fake.elapsed_ms, 2000u + STALE_MS, "SDM page 1 time is moving time");
}

ZTEST(radiant_sensor_rsc, test_set_cumulative_moves_ble_total_only)
{
	radiant_sensor_rsc_strides(&p, 100u, 120000u, 0u);
	zassert_equal(radiant_sensor_rsc_total_dm(&p), 1200u);

	radiant_sensor_rsc_set_total(&p, 5000u);
	zassert_equal(radiant_sensor_rsc_total_dm(&p), 5000u);
	radiant_sensor_rsc_strides(&p, 1u, 1000u, 10u);
	zassert_equal(radiant_sensor_rsc_total_dm(&p), 5010u);

	/* The SDM accumulators are not moved: receivers difference them. */
	radiant_sensor_rsc_to_sdm(&p, 10u, NULL);
	zassert_equal(fake.distance_mm, 121000u);
	zassert_equal(fake.strides, 101u);

	/* Reset to zero, and the 32-bit wrap. */
	radiant_sensor_rsc_set_total(&p, 0u);
	zassert_equal(radiant_sensor_rsc_total_dm(&p), 0u);
	radiant_sensor_rsc_set_total(&p, UINT32_MAX);
	radiant_sensor_rsc_strides(&p, 1u, 200u, 20u);
	zassert_equal(radiant_sensor_rsc_total_dm(&p), 1u);
}

ZTEST(radiant_sensor_rsc, test_sdm_latency_and_cadence_clamp)
{
	radiant_sensor_rsc_to_sdm(&p, 0u, NULL);
	zassert_equal(fake.latency, 0u, "never reported");

	radiant_sensor_rsc_motion(&p, 3000u, 300u * 16u, 1000u);
	radiant_sensor_rsc_to_sdm(&p, 1500u, NULL);
	zassert_equal(fake.latency, 16u, "500 ms is 16/32 s");
	zassert_equal(fake.cad, 255u);
	zassert_equal(fake.frac, 15u);

	radiant_sensor_rsc_strides(&p, 0u, 0u, 1500u);
	radiant_sensor_rsc_to_sdm(&p, 1500u + 2000u, NULL);
	zassert_equal(fake.latency, 64u);
	radiant_sensor_rsc_to_sdm(&p, 1500u + 60000u, NULL);
	zassert_equal(fake.latency, 255u, "clamped to the byte");
}

ZTEST(radiant_sensor_rsc, test_ble_cadence)
{
	struct radiant_ble_rscs_meas m;

	radiant_sensor_rsc_motion(&p, 3000u, 85u * 16u, 0u);
	zassert_false(radiant_sensor_rsc_ble_step(&p, 0u, false, &m), "nobody subscribed");
	zassert_true(radiant_sensor_rsc_ble_step(&p, 10u, true, &m), "a new subscriber at once");
	zassert_equal(m.speed_256, 768u);
	zassert_false(radiant_sensor_rsc_ble_step(&p, 500u, true, &m));
	zassert_true(radiant_sensor_rsc_ble_step(&p, 1010u, true, &m), "1 Hz");
	zassert_false(radiant_sensor_rsc_ble_step(&p, 1100u, false, &m));
	zassert_true(radiant_sensor_rsc_ble_step(&p, 1200u, true, &m),
		     "the cadence restarts for the next subscriber");
}

ZTEST(radiant_sensor_rsc, test_ms_wrap)
{
	uint32_t t0 = UINT32_MAX - 1000u;

	radiant_sensor_rsc_motion(&p, 3000u, 85u * 16u, t0);
	zassert_equal(radiant_sensor_rsc_speed_mm_s(&p, t0 + 2000u), 3000u,
		      "across the wrap, still fresh");
	(void)radiant_sensor_rsc_tick(&p, t0 + 2000u);
	zassert_equal(radiant_sensor_rsc_active_ms(&p), 2000u);
	zassert_equal(radiant_sensor_rsc_speed_mm_s(&p, t0 + STALE_MS), 0u);
}
