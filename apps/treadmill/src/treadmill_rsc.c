/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * treadmill_rsc.c - see treadmill_rsc.h. No Zephyr header: compiled by
 * apps/treadmill/tests/pages on native_sim.
 */

#include <string.h>

#include <radiant/radiant_ble_rscs.h>

#include "treadmill_rsc.h"
#include "treadmill_state.h"

void treadmill_rsc_meas(const struct treadmill_state *s, struct radiant_ble_rscs_meas *m)
{
	memset(m, 0, sizeof(*m));
	m->speed_256 = radiant_ble_rscs_speed_from_mm_s(s->belt_speed_mm_s);
	/* Steps per minute (RSCS practice; the GSS says only 1/min), not
	 * strides: the doubling is the module helper's. */
	m->cadence_spm = radiant_ble_rscs_cadence_from_strides16(s->cadence_strides_min_16);
	/* INSTANTANEOUS stride length, 1/100 m: one stride at the current speed
	 * and cadence, not the session average FE-C page 17's cycle length
	 * carries (treadmill_stride_length_cm()). With no cadence there is no
	 * stride to measure, so the field is omitted rather than sent as 0. */
	m->stride_present = (s->cadence_strides_min_16 != 0u);
	m->stride_cm = radiant_ble_rscs_stride_cm(s->belt_speed_mm_s, s->cadence_strides_min_16);
	/* 0.1 m units. Metres here once reported a tenth of the distance run. */
	m->total_present = true;
	m->total_dm = radiant_ble_rscs_total_distance_dm(s->distance_mm);
	m->running = (s->belt_speed_mm_s >= RADIANT_BLE_RSCS_RUNNING_MM_S);
}
