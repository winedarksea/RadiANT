/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_bsc_adapter.c - see radiant_bsc_adapter.h.
 */

#include <string.h>

#include <radiant/radiant_bsc_adapter.h>

void radiant_bsc_adapter_init(struct radiant_bsc_adapter *a, uint16_t wheel_mm,
			      uint32_t stale_ms)
{
	if (a == NULL) {
		return;
	}
	memset(a, 0, sizeof(*a));
	radiant_profile_bsc_calc_init(&a->cad.calc, stale_ms);
	radiant_profile_bsc_calc_init(&a->spd.calc, stale_ms);
	a->wheel_mm = (wheel_mm != 0u) ? wheel_mm : RADIANT_BSC_WHEEL_MM_DEFAULT;
}

static void post(uint32_t source, uint8_t field_id, uint8_t field_type,
		 uint8_t flags, int8_t exp, int64_t raw, uint64_t t_us)
{
	struct radiant_sample s = {
		.source = source,
		.field_id = field_id,
		.field_type = field_type,
		.flags = flags,
		.exp = exp,
		.raw = raw,
		.t_us = t_us,
	};

	radiant_bridge_post(&s);
}

/* t_us >> 10 is a 1.024 ms clock. The calculator only needs "about ms": its
 * 60 s wrap guard becomes 61.4 s, still inside the 64 s event-time wrap, and
 * the stale limit stretches by 2.4 %. A u64 divide by 1000 here would pull
 * __aeabi_uldivmod into the radio ISR for no gain. */
static inline uint32_t host_ms(uint64_t t_us)
{
	return (uint32_t)(t_us >> 10);
}

static uint32_t decode_half(struct radiant_bsc_half *h, uint32_t source,
			    const struct radiant_profile_bsc_event *ev,
			    enum radiant_profile_bsc_kind kind, uint16_t wheel_mm,
			    uint64_t t_us)
{
	struct radiant_profile_bsc_result r;
	bool first = !h->seen;
	uint32_t n = 0u;
	int rc;

	rc = radiant_profile_bsc_calc_update(&h->calc, ev, host_ms(t_us), kind,
					     wheel_mm, &r);
	if (rc < 0) {
		return 0u;
	}
	h->seen = true;

	if (rc == RADIANT_PROFILE_BSC_NEW) {
		h->acc_revs += r.d_revs;
		h->acc_1024 += r.d_time_1024;
	}

	if (rc != RADIANT_PROFILE_BSC_BASELINE) {
		if (kind == RADIANT_PROFILE_BSC_KIND_CADENCE) {
			post(source, RADIANT_BSC_FIELD_CADENCE, RADIANT_FIELD_FREQUENCY,
			     0u, -3, (int64_t)radiant_profile_bsc_centi_rpm_to_mhz(r.value),
			     t_us);
		} else {
			post(source, RADIANT_BSC_FIELD_SPEED, RADIANT_FIELD_SPEED,
			     0u, -3, (int64_t)r.value, t_us);
		}
		n++;
	}

	if (first) {
		return n;
	}

	/* Running totals, converted only at publication (the 1/1024 s trap:
	 * see radiant_hr_adapter.c). */
	if (kind == RADIANT_PROFILE_BSC_KIND_CADENCE) {
		post(source, RADIANT_BSC_FIELD_CRANK_REVS, RADIANT_FIELD_REVOLUTIONS,
		     RADIANT_SAMPLE_ACCUMULATING, 0, (int64_t)h->acc_revs, t_us);
		post(source, RADIANT_BSC_FIELD_CAD_TIME_MS, RADIANT_FIELD_DURATION,
		     RADIANT_SAMPLE_ACCUMULATING, -3,
		     (int64_t)((h->acc_1024 * 1000u) / 1024u), t_us);
		n += 2u;
	} else {
		post(source, RADIANT_BSC_FIELD_WHEEL_REVS, RADIANT_FIELD_REVOLUTIONS,
		     RADIANT_SAMPLE_ACCUMULATING, 0, (int64_t)h->acc_revs, t_us);
		post(source, RADIANT_BSC_FIELD_DISTANCE, RADIANT_FIELD_DISTANCE,
		     RADIANT_SAMPLE_ACCUMULATING, -3,
		     (int64_t)(h->acc_revs * wheel_mm), t_us);
		post(source, RADIANT_BSC_FIELD_SPEED_TIME_MS, RADIANT_FIELD_DURATION,
		     RADIANT_SAMPLE_ACCUMULATING, -3,
		     (int64_t)((h->acc_1024 * 1000u) / 1024u), t_us);
		n += 3u;
	}
	return n;
}

uint32_t radiant_bsc_adapter_decode_combined(struct radiant_bsc_adapter *a,
					     uint32_t source, const uint8_t body8[8],
					     uint64_t t_us)
{
	struct radiant_profile_bsc_event cad;
	struct radiant_profile_bsc_event spd;
	uint32_t n;

	if (a == NULL || radiant_profile_bsc_decode_combined(body8, &cad, &spd) != 0) {
		return 0u;
	}
	n = decode_half(&a->cad, source, &cad, RADIANT_PROFILE_BSC_KIND_CADENCE,
			a->wheel_mm, t_us);
	n += decode_half(&a->spd, source, &spd, RADIANT_PROFILE_BSC_KIND_SPEED,
			 a->wheel_mm, t_us);
	return n;
}

uint32_t radiant_bsc_adapter_decode_speed(struct radiant_bsc_adapter *a,
					  uint32_t source, const uint8_t body8[8],
					  uint64_t t_us)
{
	struct radiant_profile_bsc_event ev;

	if (a == NULL || radiant_profile_bsc_decode_event(body8, &ev) != 0) {
		return 0u;
	}
	return decode_half(&a->spd, source, &ev, RADIANT_PROFILE_BSC_KIND_SPEED,
			   a->wheel_mm, t_us);
}

uint32_t radiant_bsc_adapter_decode_cadence(struct radiant_bsc_adapter *a,
					    uint32_t source, const uint8_t body8[8],
					    uint64_t t_us)
{
	struct radiant_profile_bsc_event ev;

	if (a == NULL || radiant_profile_bsc_decode_event(body8, &ev) != 0) {
		return 0u;
	}
	return decode_half(&a->cad, source, &ev, RADIANT_PROFILE_BSC_KIND_CADENCE,
			   a->wheel_mm, t_us);
}
