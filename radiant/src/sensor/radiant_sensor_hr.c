/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The snapshot both radios read. Pure: no kernel, no radio. See
 * <radiant/radiant_sensor_hr.h> for the rules; radiant/tests/sensor states each
 * one as a test.
 */

#include <string.h>

#include <radiant/radiant_sensor_hr.h>

/* Modular "now has reached t", valid for differences under 2^31 ms. */
static bool reached(uint32_t now_ms, uint32_t t_ms)
{
	return (int32_t)(now_ms - t_ms) >= 0;
}

/* The longest interval reported as an RR-Interval, in 1/1024 s: the stale
 * limit. Anything longer is a gap, whatever the clock says. */
static uint32_t rr_limit_1024(const struct radiant_sensor_hr *p)
{
	uint32_t lim = (uint32_t)(((uint64_t)p->stale_ms * 1024u) / 1000u);

	return (lim > 0xFFFFu) ? 0xFFFFu : lim;
}

/*
 * The 1/1024 s event times are 16 bits, so they wrap every 64 000 ms (65 536
 * ticks): a true interval of 64 s + x reads as x. A wrapped interval that lands
 * in the accepted range (x <= stale) means a true interval of at least 64 s.
 * The delivery times (ms, no wrap) track the true interval, except that a late
 * delivery of the BASELINE beat shrinks their difference by that latency. So
 * with the guard at 64 000 - stale ms, any wrapped-into-range interval is
 * caught as long as the baseline's delivery latency is at most `stale` - that
 * is the margin. At or beyond the guard the interval is ambiguous and treated
 * as a gap. NOT the stale limit itself: beats coalesced by a workqueue stall
 * are delivered late together, and their genuine intervals must survive.
 *
 * With stale above 32 s the guard falls below stale, so genuine intervals
 * between 64 000 - stale and stale ms are dropped too (legal; see the
 * stale_ms note in radiant_sensor_hr.h).
 */
static uint32_t wrap_guard_ms(const struct radiant_sensor_hr *p)
{
	return 64000u - p->stale_ms;
}

static void refresh(struct radiant_sensor_hr *p, uint32_t now_ms)
{
	p->deadline_ms = now_ms + p->stale_ms;
	p->armed = true;
}

/* A gap - contact loss or expiry. No interval spans it, the recent intervals
 * no longer describe the heart, and the old reported rate is not revived. */
static void gap(struct radiant_sensor_hr *p)
{
	p->have_baseline = false;
	p->recent_count = 0u;
	p->recent_next = 0u;
	p->rate_fresh = false;
}

static void rr_push(struct radiant_sensor_hr *p, uint16_t rr)
{
	if (p->rr_count == RADIANT_SENSOR_HR_RR_MAX) {
		/* Full: the oldest goes - the one legal loss. */
		memmove(&p->rr[0], &p->rr[1], (RADIANT_SENSOR_HR_RR_MAX - 1u) * sizeof(p->rr[0]));
		p->rr_count--;
		p->rr_skipped++;
	}
	p->rr[p->rr_count++] = rr;

	p->recent[p->recent_next] = rr;
	p->recent_next = (uint8_t)((p->recent_next + 1u) % RADIANT_SENSOR_HR_DERIVE_N);
	if (p->recent_count < RADIANT_SENSOR_HR_DERIVE_N) {
		p->recent_count++;
	}
}

/* 60 * 1024 / mean(recent), rounded; 0 with no interval yet. */
static uint8_t derived_bpm(const struct radiant_sensor_hr *p)
{
	uint32_t sum = 0u;
	uint32_t bpm;

	for (uint8_t i = 0u; i < p->recent_count; i++) {
		sum += p->recent[i];
	}
	if (sum == 0u) {
		return 0u;
	}
	bpm = (60u * 1024u * p->recent_count + sum / 2u) / sum;
	if (bpm > 0xFFu) {
		bpm = 0xFFu; /* 0xFF is a real 255 bpm on this profile */
	}
	return (bpm == 0u) ? 1u : (uint8_t)bpm;
}

/*
 * The deadline has passed: a gap. Checked by the node tick AND at the top of
 * every rate and beat, because a report can arrive after the deadline but
 * before the next 100 ms tick - refreshing then, with `armed` still true,
 * would carry the old rate (or intervals from before the silence) straight
 * across the gap and byte 7 would never drop to 0.
 */
static bool expire_if_due(struct radiant_sensor_hr *p, uint32_t now_ms)
{
	if (p->armed && reached(now_ms, p->deadline_ms)) {
		p->armed = false;
		gap(p);
		return true;
	}
	return false;
}

void radiant_sensor_hr_init(struct radiant_sensor_hr *p, bool contact_supported, uint32_t stale_ms)
{
	memset(p, 0, sizeof(*p));
	p->stale_ms = stale_ms;
	p->contact_supported = contact_supported;
	/* Start "detected". A sensor without contact support is always taken
	 * to have contact; one with it is believed until its first
	 * contact report of false, so a driver that supports contact
	 * but reports it only on change still publishes from its first beat. */
	p->contact = true;
}

void radiant_sensor_hr_rate(struct radiant_sensor_hr *p, uint8_t bpm, uint32_t now_ms)
{
	(void)expire_if_due(p, now_ms);
	if (!p->contact) {
		/* Off the chest there is no rate; a report now would otherwise
		 * be "fresh" the moment contact returned. */
		return;
	}
	p->bpm = bpm;
	if (bpm == 0u) {
		p->armed = false;
		p->rate_fresh = false;
		return;
	}
	p->rate_fresh = true;
	refresh(p, now_ms);
}

uint16_t radiant_sensor_hr_beat(struct radiant_sensor_hr *p, uint16_t seq, uint16_t event_time,
			  uint32_t now_ms)
{
	uint16_t n = (uint16_t)(seq - p->last_seq);
	uint16_t iv;

	(void)expire_if_due(p, now_ms);

	/* Already accounted for (0), or older than the newest (the upper
	 * half of the modular range). */
	if (n == 0u || n >= 0x8000u) {
		return 0u;
	}
	p->last_seq = seq;
	p->beats += n;

	if (!p->contact) {
		/* A beat without contact - noise off the skin, as far as anyone
		 * can tell - counts on ANT+ (the driver says it happened) and
		 * does nothing else: no interval, no baseline, no refresh. */
		p->have_baseline = false;
		return n;
	}

	refresh(p, now_ms);

	if (n == 1u && p->have_baseline) {
		iv = (uint16_t)(event_time - p->baseline_time);
		/* Both clocks: the 1/1024 s difference wraps every 64 s,
		 * so a 66 s pause (kept alive by rate reports) would read as
		 * a plausible 2 s interval. The delivery times do not wrap;
		 * see wrap_guard_ms(). */
		if (iv != 0u && iv <= rr_limit_1024(p) &&
		    (uint32_t)(now_ms - p->baseline_ms) < wrap_guard_ms(p)) {
			rr_push(p, iv);
		} else {
			p->rr_skipped++;
		}
	} else if (n > 1u) {
		/* Beats the ring could not hold: their intervals are unknown,
		 * so none is reported, including this one. */
		p->rr_skipped += n;
	}

	p->baseline_time = event_time;
	p->baseline_ms = now_ms;
	p->have_baseline = true;
	return n;
}

void radiant_sensor_hr_contact(struct radiant_sensor_hr *p, bool detected, uint32_t now_ms)
{
	(void)now_ms;

	if (!p->contact_supported) {
		return;
	}
	if (!detected) {
		p->armed = false;
		gap(p);
		radiant_sensor_hr_rr_clear(p);
	}
	p->contact = detected;
}

uint8_t radiant_sensor_hr_bpm(const struct radiant_sensor_hr *p, uint32_t now_ms)
{
	if (!p->contact || !p->armed || reached(now_ms, p->deadline_ms)) {
		return 0u;
	}
	return p->rate_fresh ? p->bpm : derived_bpm(p);
}

bool radiant_sensor_hr_tick(struct radiant_sensor_hr *p, uint32_t now_ms)
{
	return expire_if_due(p, now_ms);
}

bool radiant_sensor_hr_ble_step(struct radiant_sensor_hr *p, uint32_t now_ms, bool subscribed,
			  bool disconnected, struct radiant_ble_hrs_meas *m)
{
	if (disconnected) {
		radiant_sensor_hr_rr_clear(p);
	}
	if (!subscribed) {
		radiant_sensor_hr_rr_clear(p);
		p->notifying = false;
		return false;
	}
	if (!p->notifying) {
		p->notifying = true;
		p->next_notify_ms = now_ms + RADIANT_SENSOR_HR_NOTIFY_MS;
	} else if (!reached(now_ms, p->next_notify_ms)) {
		return false;
	} else {
		/* Accumulate the period rather than re-anchor to the tick, so
		 * the average stays 1 Hz on a 100 ms tick (the hrm_sim_sched
		 * lesson); re-anchor only after falling a whole period behind. */
		p->next_notify_ms += RADIANT_SENSOR_HR_NOTIFY_MS;
		if (reached(now_ms, p->next_notify_ms)) {
			p->next_notify_ms = now_ms + RADIANT_SENSOR_HR_NOTIFY_MS;
		}
	}
	radiant_sensor_hr_meas(p, now_ms, m);
	return true;
}

void radiant_sensor_hr_meas(const struct radiant_sensor_hr *p, uint32_t now_ms,
		      struct radiant_ble_hrs_meas *m)
{
	m->bpm = radiant_sensor_hr_bpm(p, now_ms);
	m->contact_supported = p->contact_supported;
	m->contact_detected = p->contact_supported && p->contact;
	m->rr = p->rr;
	m->rr_count = p->rr_count;
}

void radiant_sensor_hr_rr_consume(struct radiant_sensor_hr *p, size_t n)
{
	if (n >= p->rr_count) {
		p->rr_count = 0u;
		return;
	}
	memmove(&p->rr[0], &p->rr[n], (p->rr_count - n) * sizeof(p->rr[0]));
	p->rr_count = (uint8_t)(p->rr_count - n);
}

void radiant_sensor_hr_rr_clear(struct radiant_sensor_hr *p)
{
	p->rr_count = 0u;
}
