/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * RSC PARITY: the switch from NCS's bt_rscs to radiant_ble_rscs (BLE plan
 * Phase 4) must not change one byte of the RSC Measurement a client receives,
 * for the same treadmill state.
 *
 * The reference below restates what the old path sent: treadmill_ble.c's
 * notify_rsc() filled a struct bt_rscs_measurement with the treadmill's own
 * conversions (restated verbatim from the deleted treadmill_state.c
 * helpers), and bt_rscs_measurement_send() serialised it with the features
 * the treadmill initialised (stride length, total distance, walking/running):
 * flags, UINT16 speed, UINT8 cadence, UINT16 stride length, UINT32 total
 * distance, little-endian. The new path is treadmill_rsc_meas() and
 * radiant_ble_rscs_encode() with the Feature value CONFIG_RADIANT_BLE_RSCS's
 * defaults give.
 *
 * ONE DELIBERATE CHANGE (owner decision, review round 1): the Instantaneous
 * Stride Length. bt_rscs carried treadmill_stride_length_cm(), the session's
 * average stride; it is now one stride at the current speed and cadence
 * (speed * 96 / cadence_16, radiant_ble_rscs_stride_cm()), and the field is
 * omitted while the cadence is 0. The reference restates that change and
 * nothing else; every other byte is still the old path's.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_rscs.h>

#include "treadmill_rsc.h"
#include "treadmill_state.h"

/* The treadmill's Feature: Kconfig's defaults (stride length, total distance,
 * walking/running; no calibration, one location). */
#define TREADMILL_FEATURES (RADIANT_BLE_RSCS_FEAT_STRIDE | RADIANT_BLE_RSCS_FEAT_TOTAL | \
			    RADIANT_BLE_RSCS_FEAT_WALK_RUN)

/* The old path, restated. */
static size_t old_bt_rscs_bytes(const struct treadmill_state *s, uint8_t *out)
{
	uint32_t speed = (s->belt_speed_mm_s * 256u + 500u) / 1000u;
	uint32_t steps = (s->cadence_strides_min_16 * 2u + 8u) / 16u;
	/* The one change: instantaneous, rounded, omitted at cadence 0. */
	bool has_stride = (s->cadence_strides_min_16 != 0u);
	uint32_t stride = has_stride ? ((uint32_t)s->belt_speed_mm_s * 96u +
					s->cadence_strides_min_16 / 2u) /
					       s->cadence_strides_min_16
				     : 0u;
	uint32_t total = (uint32_t)((s->distance_mm / 100u) & 0xFFFFFFFFu);
	size_t n = 0u;

	speed = (speed > 0xFFFFu) ? 0xFFFFu : speed;
	steps = (steps > 255u) ? 255u : steps;
	stride = (stride > 0xFFFFu) ? 0xFFFFu : stride;

	out[n++] = (has_stride ? 0x01u : 0u) | 0x02u |
		   ((s->belt_speed_mm_s >= 2200u) ? 0x04u : 0u);
	out[n++] = (uint8_t)(speed & 0xFFu);
	out[n++] = (uint8_t)(speed >> 8);
	out[n++] = (uint8_t)steps;
	if (has_stride) {
		out[n++] = (uint8_t)(stride & 0xFFu);
		out[n++] = (uint8_t)(stride >> 8);
	}
	out[n++] = (uint8_t)(total & 0xFFu);
	out[n++] = (uint8_t)((total >> 8) & 0xFFu);
	out[n++] = (uint8_t)((total >> 16) & 0xFFu);
	out[n++] = (uint8_t)(total >> 24);
	return n;
}

static int new_bytes(const struct treadmill_state *s, uint8_t *out)
{
	struct radiant_ble_rscs_meas m;

	treadmill_rsc_meas(s, &m);
	return radiant_ble_rscs_encode(&m, TREADMILL_FEATURES, out, RADIANT_BLE_RSCS_MEAS_MAX);
}

ZTEST(treadmill_pages, test_rsc_golden_vectors)
{
	static const uint8_t run[] = { 0x07, 0x00, 0x03, 0xAA, 0xD4, 0x00,
				       0xB0, 0x04, 0x00, 0x00 };
	static const uint8_t walk[] = { 0x03, 0x80, 0x01, 0x78, 0x96, 0x00,
					0x00, 0x00, 0x00, 0x00 };
	/* Standing on a moving belt: no cadence, so no stride field. */
	static const uint8_t still[] = { 0x02, 0x80, 0x01, 0x00,
					 0x00, 0x00, 0x00, 0x00 };
	struct treadmill_state s;
	uint8_t buf[RADIANT_BLE_RSCS_MEAS_MAX];

	/* 3 m/s, 85 strides/min (170 steps), 120 m run. The session average
	 * would say 1.20 m (120 m / 100 strides); the instantaneous stride is
	 * 3000 * 60 / 85 mm = 2.12 m (0xD4), which is what RSC now sends. */
	memset(&s, 0, sizeof(s));
	s.belt_speed_mm_s = 3000u;
	s.cadence_strides_min_16 = 85u * 16u;
	s.distance_mm = 120000u;
	s.strides = 100u;
	zassert_equal(new_bytes(&s, buf), (int)sizeof(run));
	zassert_mem_equal(buf, run, sizeof(run));

	/* 1.5 m/s walking, 60 strides/min, nothing run yet: the stride is
	 * 1.50 m from speed and cadence alone; total 0 still present. */
	memset(&s, 0, sizeof(s));
	s.belt_speed_mm_s = 1500u;
	s.cadence_strides_min_16 = 60u * 16u;
	zassert_equal(new_bytes(&s, buf), (int)sizeof(walk));
	zassert_mem_equal(buf, walk, sizeof(walk));

	s.cadence_strides_min_16 = 0u;
	zassert_equal(new_bytes(&s, buf), (int)sizeof(still));
	zassert_mem_equal(buf, still, sizeof(still));
}

ZTEST(treadmill_pages, test_rsc_bytes_identical_to_bt_rscs)
{
	struct treadmill_state s;
	uint8_t want[RADIANT_BLE_RSCS_MEAS_MAX];
	uint8_t got[RADIANT_BLE_RSCS_MEAS_MAX];
	unsigned int cases = 0u;

	memset(&s, 0, sizeof(s));
	for (uint32_t speed = 0u; speed <= 7000u; speed += 37u) {
		for (uint32_t cad = 0u; cad <= 3600u; cad += 53u) {
			s.belt_speed_mm_s = speed;
			s.cadence_strides_min_16 = cad;
			/* Distance and strides moving with the loop, through
			 * the stride-length clamp and the 32-bit total wrap. */
			s.strides = (cad / 7u);
			s.distance_mm = (uint64_t)speed * 1000u + cad * 977u +
					((cases % 5u == 0u) ? (1ull << 32) * 100u : 0u);

			size_t n = old_bt_rscs_bytes(&s, want);

			zassert_equal(new_bytes(&s, got), (int)n, "speed %u cad %u",
				      speed, cad);
			zassert_mem_equal(got, want, n, "speed %u cad %u", speed, cad);
			cases++;
		}
	}
	zassert_true(cases > 10000u);
}
