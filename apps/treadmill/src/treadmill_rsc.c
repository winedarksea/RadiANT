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
	/* STEPS PER MINUTE, NOT STRIDES: the doubling is the module helper's. */
	m->cadence_spm = radiant_ble_rscs_cadence_from_strides16(s->cadence_strides_min_16);
	/* RSC's stride length is centimetres - the same unit as FE-C page 17's
	 * cycle length, and the same value. */
	m->stride_present = true;
	m->stride_cm = treadmill_stride_length_cm(s->distance_mm, s->strides);
	/* 0.1 m units. Metres here once reported a tenth of the distance run. */
	m->total_present = true;
	m->total_dm = radiant_ble_rscs_total_distance_dm(s->distance_mm);
	m->running = (s->belt_speed_mm_s >= RADIANT_BLE_RSCS_RUNNING_MM_S);
}
