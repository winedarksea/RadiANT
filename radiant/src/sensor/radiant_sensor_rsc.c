/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_sensor_rsc.c - the running publisher (<radiant/radiant_sensor_rsc.h>).
 * Kernel-free; compiled unmodified by radiant/tests/sensor on native_sim.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_ble_rscs.h>
#include <radiant/radiant_profile_sdm.h>
#include <radiant/radiant_sensor_rsc.h>

/* a at or after b, across the 32-bit millisecond wrap. */
static bool at_or_after(uint32_t a, uint32_t b)
{
	return (int32_t)(a - b) >= 0;
}

static bool valid(const struct radiant_sensor_rsc *p, uint32_t now_ms)
{
	return p->fresh && !at_or_after(now_ms, p->deadline_ms);
}

/* Charge moving time from the last call to now, under the state that held
 * over that interval: up to the deadline at most. */
static void charge(struct radiant_sensor_rsc *p, uint32_t now_ms)
{
	if (p->clock_valid && p->fresh && p->speed_mm_s > 0u) {
		uint32_t end = at_or_after(now_ms, p->deadline_ms) ? p->deadline_ms : now_ms;

		if (at_or_after(end, p->clock_ms)) {
			p->active_ms += end - p->clock_ms;
		}
	}
	p->clock_ms = now_ms;
	p->clock_valid = true;
}

/* An expired reading is a gap: the old speed and cadence are never revived
 * by a later report of the other kind. */
static bool expire(struct radiant_sensor_rsc *p, uint32_t now_ms)
{
	if (p->fresh && at_or_after(now_ms, p->deadline_ms)) {
		p->fresh = false;
		p->speed_mm_s = 0u;
		p->cadence_16 = 0u;
		return true;
	}
	return false;
}

static void refresh(struct radiant_sensor_rsc *p, uint32_t now_ms)
{
	p->fresh = true;
	p->deadline_ms = now_ms + p->stale_ms;
	p->last_report_ms = now_ms;
	p->reported = true;
}

int radiant_sensor_rsc_init(struct radiant_sensor_rsc *p, uint32_t stale_ms,
			    uint32_t running_mm_s)
{
	/* at_or_after() compares across the wrap with a signed difference, so
	 * a deadline 2^31 ms or more ahead would read as already past. */
	if (p == NULL || stale_ms == 0u || stale_ms >= 0x80000000u) {
		return -EINVAL;
	}
	memset(p, 0, sizeof(*p));
	p->stale_ms = stale_ms;
	p->running_mm_s = (running_mm_s == 0u) ? RADIANT_BLE_RSCS_RUNNING_MM_S : running_mm_s;
	return 0;
}

void radiant_sensor_rsc_motion(struct radiant_sensor_rsc *p, uint32_t speed_mm_s,
			       uint32_t cadence_strides_min_16, uint32_t now_ms)
{
	charge(p, now_ms);
	(void)expire(p, now_ms);
	p->speed_mm_s = speed_mm_s;
	p->cadence_16 = cadence_strides_min_16;
	refresh(p, now_ms);
}

void radiant_sensor_rsc_strides(struct radiant_sensor_rsc *p, uint32_t strides,
				uint32_t distance_mm, uint32_t now_ms)
{
	charge(p, now_ms);
	(void)expire(p, now_ms);
	p->strides += strides;
	p->distance_mm += distance_mm;
	refresh(p, now_ms);
}

bool radiant_sensor_rsc_tick(struct radiant_sensor_rsc *p, uint32_t now_ms)
{
	charge(p, now_ms);
	return expire(p, now_ms);
}

uint32_t radiant_sensor_rsc_speed_mm_s(const struct radiant_sensor_rsc *p, uint32_t now_ms)
{
	return valid(p, now_ms) ? p->speed_mm_s : 0u;
}

uint32_t radiant_sensor_rsc_cadence_16(const struct radiant_sensor_rsc *p, uint32_t now_ms)
{
	return valid(p, now_ms) ? p->cadence_16 : 0u;
}

bool radiant_sensor_rsc_active(const struct radiant_sensor_rsc *p, uint32_t now_ms)
{
	return radiant_sensor_rsc_speed_mm_s(p, now_ms) > 0u;
}

uint32_t radiant_sensor_rsc_total_dm(const struct radiant_sensor_rsc *p)
{
	return radiant_ble_rscs_total_distance_dm(p->distance_mm) + p->total_offset_dm;
}

void radiant_sensor_rsc_set_total(struct radiant_sensor_rsc *p, uint32_t total_dm)
{
	/* Modular: the field wraps at 32 bits, and so does the offset. */
	p->total_offset_dm = total_dm - radiant_ble_rscs_total_distance_dm(p->distance_mm);
}

uint32_t radiant_sensor_rsc_active_ms(const struct radiant_sensor_rsc *p)
{
	return p->active_ms;
}

uint8_t radiant_sensor_rsc_latency_32(const struct radiant_sensor_rsc *p, uint32_t now_ms)
{
	uint64_t l;

	if (!p->reported || !at_or_after(now_ms, p->last_report_ms)) {
		return 0u;
	}
	l = ((uint64_t)(now_ms - p->last_report_ms) * 32u) / 1000u;
	return (l > RADIANT_SENSOR_RSC_LATENCY_MAX) ? RADIANT_SENSOR_RSC_LATENCY_MAX : (uint8_t)l;
}

void radiant_sensor_rsc_to_sdm(struct radiant_sensor_rsc *p, uint32_t now_ms,
			       struct radiant_profile_sdm *sdm)
{
	uint32_t cad;
	uint8_t whole;
	uint8_t frac;

	charge(p, now_ms);
	(void)expire(p, now_ms);

	cad = radiant_sensor_rsc_cadence_16(p, now_ms);
	if (cad > (255u * 16u + 15u)) {
		whole = 255u;
		frac = 15u;
	} else {
		whole = (uint8_t)(cad / 16u);
		frac = (uint8_t)(cad % 16u);
	}
	radiant_profile_sdm_set_motion(sdm, radiant_sensor_rsc_speed_mm_s(p, now_ms), whole, frac,
				       radiant_sensor_rsc_active(p, now_ms));
	radiant_profile_sdm_set_accumulators(sdm, p->active_ms, p->distance_mm, p->strides,
					     radiant_sensor_rsc_latency_32(p, now_ms));
}

void radiant_sensor_rsc_meas(const struct radiant_sensor_rsc *p, uint32_t now_ms,
			     struct radiant_ble_rscs_meas *m)
{
	uint32_t speed = radiant_sensor_rsc_speed_mm_s(p, now_ms);
	uint32_t cad = radiant_sensor_rsc_cadence_16(p, now_ms);

	memset(m, 0, sizeof(*m));
	m->speed_256 = radiant_ble_rscs_speed_from_mm_s(speed);
	m->cadence_spm = radiant_ble_rscs_cadence_from_strides16(cad);
	m->stride_present = true;
	m->stride_cm = radiant_ble_rscs_stride_cm(speed, cad);
	m->total_present = true;
	m->total_dm = radiant_sensor_rsc_total_dm(p);
	m->running = (speed >= p->running_mm_s);
}

bool radiant_sensor_rsc_ble_step(struct radiant_sensor_rsc *p, uint32_t now_ms, bool subscribed,
				 struct radiant_ble_rscs_meas *m)
{
	(void)radiant_sensor_rsc_tick(p, now_ms);
	if (!subscribed) {
		p->notifying = false;
		return false;
	}
	if (p->notifying && !at_or_after(now_ms, p->next_notify_ms)) {
		return false;
	}
	p->notifying = true;
	p->next_notify_ms = now_ms + RADIANT_SENSOR_RSC_NOTIFY_MS;
	radiant_sensor_rsc_meas(p, now_ms, m);
	return true;
}
