/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_sensor_hr - the heart-rate snapshot that drives both radios, one rule
 * per case: N coalesced beats yield N intervals, a seq jump drops intervals
 * and never mis-states one, a 66 s beat pause kept alive by rate reports is a
 * gap and not a 2 s interval, a rate-only driver still notifies, a repeated
 * rate stays fresh while silence expires it on both radios, a gap never
 * revives the old rate (beats derive one), contact loss clears RR without
 * touching the support bit, RR carry over between notifications and survive a
 * failed one, and a dropped link clears them.
 *
 * Moved here from apps/hrm_ble/tests/publish with the module. The beats come
 * from a stand-in queue (seq + 1 per beat, delivered in order) rather than
 * apps/hrm_ble's beat ring; the ring's own interplay with this snapshot (ring
 * overflow, ring wrap) stays in that application's suite.
 *
 * Time is a variable: `now` in ms, and a beat's event time is now * 1024 / 1000.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_hrs.h>
#include <radiant/radiant_sensor_hr.h>

#define STALE_MS 3000u

static uint16_t t1024(uint32_t ms)
{
	return (uint16_t)(((uint64_t)ms * 1024u) / 1000u);
}

/* The stand-in beat queue: every beat takes the next seq, as a ring does. */
#define Q_LEN 64u

static struct {
	uint16_t seq;
	uint16_t t;
} q[Q_LEN];
static unsigned int q_n;
static uint16_t q_seq;

static struct radiant_sensor_hr pub;
static uint32_t now;
static uint32_t ant_beats;    /* what the application would add to page 0 */
static uint16_t ant_time;     /* and its event time */

static void publish_reset(void *f)
{
	ARG_UNUSED(f);
	q_n = 0u;
	q_seq = 0u;
	radiant_sensor_hr_init(&pub, true, STALE_MS);
	now = 100000u;
	ant_beats = 0u;
	ant_time = 0u;
}

ZTEST_SUITE(radiant_sensor_hr, NULL, NULL, publish_reset, NULL, NULL);

/* hrm_ble's hrm_node_deliver_beat(), less the profile. */
static void deliver(uint16_t seq, uint16_t event_time)
{
	uint16_t n = radiant_sensor_hr_beat(&pub, seq, event_time, now);

	if (n != 0u) {
		ant_beats += n;
		ant_time = event_time;
	}
}

static void drain(void)
{
	for (unsigned int i = 0u; i < q_n; i++) {
		deliver(q[i].seq, q[i].t);
	}
	q_n = 0u;
}

/* A beat at `ms` (the sensor's instant), not yet drained. */
static void beat_at(uint32_t ms)
{
	zassert_true(q_n < Q_LEN);
	q_seq++;
	q[q_n].seq = q_seq;
	q[q_n].t = t1024(ms);
	q_n++;
}

/* A beat the queue lost: its seq is used, nothing is delivered. */
static void beat_lost(void)
{
	q_seq++;
}

ZTEST(radiant_sensor_hr, test_burst_of_n_beats_yields_n_intervals)
{
	/* All within the stale window (2448 ms < 3000): a worker stall longer
	 * than HRM_BPM_STALE_MS is an expiry, and costs the first interval -
	 * see test_stall_past_the_deadline_costs_one_interval. */
	const uint32_t iv_ms[] = { 400, 412, 390, 405, 501, 340 };
	uint32_t t = now;

	/* A baseline beat, drained. */
	beat_at(t);
	drain();
	zassert_equal(pub.rr_count, 0);

	/* Six beats before the worker runs again. */
	for (unsigned int i = 0; i < ARRAY_SIZE(iv_ms); i++) {
		t += iv_ms[i];
		beat_at(t);
	}
	now = t;
	drain();

	zassert_equal(ant_beats, 1 + ARRAY_SIZE(iv_ms));
	zassert_equal(ant_time, t1024(t));
	zassert_equal(pub.rr_count, ARRAY_SIZE(iv_ms));
	t = 100000u;
	for (unsigned int i = 0; i < ARRAY_SIZE(iv_ms); i++) {
		uint16_t want = (uint16_t)(t1024(t + iv_ms[i]) - t1024(t));

		zassert_equal(pub.rr[i], want, "interval %u: %u != %u", i, pub.rr[i], want);
		t += iv_ms[i];
	}
}

ZTEST(radiant_sensor_hr, test_stall_past_the_deadline_costs_one_interval)
{
	uint32_t t = now;

	/* Beats every 800 ms, but the worker stalls 4 s: by the time they are
	 * delivered the deadline set by the baseline beat has passed. That is an
	 * expiry - the first interval is dropped (legal), the others survive,
	 * and the count is exact. */
	radiant_sensor_hr_rate(&pub, 75, t);
	beat_at(t);
	drain();
	for (unsigned int i = 0; i < 5; i++) {
		t += 800u;
		beat_at(t);
	}
	now = t;
	drain();
	zassert_equal(ant_beats, 6);
	zassert_equal(pub.rr_count, 4);
	/* The reported 75 is not revived across the expiry; the rate shown is
	 * derived from the surviving intervals. */
	zassert_false(pub.rate_fresh);
	zassert_true(radiant_sensor_hr_bpm(&pub, now) >= 74 && radiant_sensor_hr_bpm(&pub, now) <= 76);
}

ZTEST(radiant_sensor_hr, test_seq_already_seen_is_skipped)
{
	beat_at(now);
	drain();
	zassert_equal(ant_beats, 1);
	/* The same record again (as `latest` repeats one): nothing. */
	zassert_equal(radiant_sensor_hr_beat(&pub, 1, t1024(now), now), 0);
	/* An older seq: nothing. */
	zassert_equal(radiant_sensor_hr_beat(&pub, 0, t1024(now), now), 0);
	zassert_equal(pub.beats, 1);
}

ZTEST(radiant_sensor_hr, test_66s_beat_pause_with_rate_keepalive_is_a_gap)
{
	const uint32_t pause = 66000u;
	uint32_t skipped;

	radiant_sensor_hr_rate(&pub, 60, now);
	beat_at(now);
	drain();
	now += 1000u;
	beat_at(now);
	drain();
	zassert_equal(pub.rr_count, 1);

	/* No beats for 66 s, but the driver keeps reporting its rate, so the
	 * deadline never expires and the baseline survives. */
	for (uint32_t t = 0; t < pause; t += 100u) {
		now += 100u;
		if (t % 1000u == 0u) {
			radiant_sensor_hr_rate(&pub, 60, now);
		}
		zassert_false(radiant_sensor_hr_tick(&pub, now));
	}

	/* 66 s in 1/1024 s is 67584, which wraps to 2048 - a plausible 2 s
	 * RR-Interval. It must not go out. */
	zassert_equal((uint16_t)(t1024(now) - t1024(now - pause)), 2048);
	skipped = pub.rr_skipped;
	beat_at(now);
	drain();
	zassert_equal(pub.rr_count, 1, "no interval across the pause");
	zassert_equal(pub.rr_skipped, skipped + 1);

	/* The beat after it measures from it. */
	now += 1000u;
	beat_at(now);
	drain();
	zassert_equal(pub.rr_count, 2);
	zassert_equal(pub.rr[1], 1024);
}

ZTEST(radiant_sensor_hr, test_rate_only_driver_notifies)
{
	struct radiant_ble_hrs_meas m;
	uint8_t buf[RADIANT_BLE_HRS_DEFAULT_PAYLOAD];
	unsigned int notifications = 0;
	const uint32_t start = now;

	/* A driver with no edge detector: one rate report a second, no beats.
	 * The node tick's BLE step runs every 100 ms with a collector
	 * subscribed, exactly as the application's ble_publish() drives it. */
	for (; now - start < 10000u; now += 100u) {
		if ((now - start) % 1000u == 0u) {
			radiant_sensor_hr_rate(&pub, 72, now);
		}
		(void)radiant_sensor_hr_tick(&pub, now);
		if (radiant_sensor_hr_ble_step(&pub, now, true, false, &m)) {
			zassert_equal(m.bpm, 72);
			zassert_equal(m.rr_count, 0);
			zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), NULL), 2);
			zassert_equal(buf[1], 72);
			notifications++;
		}
	}
	/* One at subscription, then one a second: t = 0, 1, ... 9 s. */
	zassert_equal(notifications, 10, "%u", notifications);
	zassert_equal(ant_beats, 0, "no beats: the ANT+ count stays frozen");
}

ZTEST(radiant_sensor_hr, test_notify_cadence_is_1hz_on_a_late_tick)
{
	struct radiant_ble_hrs_meas m;
	unsigned int notifications = 0;
	const uint32_t start = now;

	/* A 100 ms tick that is always 7 ms late still averages 1 Hz: the
	 * period accumulates rather than re-anchoring to the tick. */
	for (; now - start < 60000u; now += 107u) {
		if (radiant_sensor_hr_ble_step(&pub, now, true, false, &m)) {
			notifications++;
		}
	}
	zassert_true(notifications >= 60 && notifications <= 61, "%u", notifications);
}

ZTEST(radiant_sensor_hr, test_repeated_bpm_stays_fresh_silence_expires)
{
	struct radiant_ble_hrs_meas m;
	uint32_t last_report = now;

	/* The same 72 every second for 20 s: valid throughout. Before the
	 * fix a repeated rate was dropped as "no change" and refreshed
	 * nothing. */
	for (unsigned int i = 0; i < 200; i++, now += 100u) {
		if (i % 10u == 0u) {
			radiant_sensor_hr_rate(&pub, 72, now);
			last_report = now;
		}
		zassert_false(radiant_sensor_hr_tick(&pub, now));
		zassert_equal(radiant_sensor_hr_bpm(&pub, now), 72, "at %u ms", i * 100u);
	}

	/* Then silence. Valid until the deadline, invalid on both radios at
	 * it: ANT+ byte 7 is radiant_sensor_hr_bpm(), BLE the measurement. */
	now = last_report + STALE_MS - 1u;
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 72);
	zassert_false(radiant_sensor_hr_tick(&pub, now));
	now = last_report + STALE_MS;
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 0, "ANT+ byte 7");
	radiant_sensor_hr_meas(&pub, now, &m);
	zassert_equal(m.bpm, 0, "BLE rate");
	zassert_true(m.contact_supported);
	zassert_true(m.contact_detected, "contact status is the driver's, not expiry's");
	zassert_true(radiant_sensor_hr_tick(&pub, now));
	zassert_false(radiant_sensor_hr_tick(&pub, now + 100u), "reported once");

	/* A fresh report revives it. */
	radiant_sensor_hr_rate(&pub, 75, now);
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 75);
}

ZTEST(radiant_sensor_hr, test_beats_keep_rate_fresh_and_zero_is_invalid)
{
	/* The example driver's shape: one rate report, then beats only. */
	radiant_sensor_hr_rate(&pub, 72, now);
	for (unsigned int i = 0; i < 20; i++) {
		now += 833u;
		beat_at(now);
		drain();
		zassert_equal(radiant_sensor_hr_bpm(&pub, now), 72);
	}
	/* A reported 0 (RADIANT_PROFILE_HR_INVALID_BPM) is invalid at once. */
	radiant_sensor_hr_rate(&pub, 0, now);
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 0);
}

ZTEST(radiant_sensor_hr, test_expiry_never_revives_old_rate)
{
	/* A rate, then a long silence: the rate expires. */
	radiant_sensor_hr_rate(&pub, 150, now);
	beat_at(now);
	drain();
	now += STALE_MS + 60000u;
	zassert_true(radiant_sensor_hr_tick(&pub, now));

	/* Beats return at a very different pace, with no rate report. The
	 * minute-old 150 must not come back: the first beat has no interval
	 * yet (0), the second gives a derived rate from its interval. */
	beat_at(now);
	drain();
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 0, "no interval yet, and 150 is stale");
	now += 1000u;
	beat_at(now);
	drain();
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 60, "derived from a 1024/1024 s interval");

	/* A fresh report overrides the derived value. */
	radiant_sensor_hr_rate(&pub, 62, now);
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 62);
}

ZTEST(radiant_sensor_hr, test_expiry_without_a_tick_still_a_gap)
{
	/* Intervals and a rate, then silence past the deadline - and the next
	 * beat arrives before any node tick has run radiant_sensor_hr_tick(). The
	 * beat must not refresh across the gap: neither the old 150 nor a rate
	 * derived from the pre-gap intervals may come back. */
	radiant_sensor_hr_rate(&pub, 150, now);
	for (unsigned int i = 0; i < 3; i++) {
		now += 400u;
		beat_at(now);
		drain();
	}
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 150);

	now += STALE_MS + 50u;
	beat_at(now);
	drain();
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 0, "no interval since the gap");

	/* The same for a rate report arriving first: it is fresh, so it
	 * counts - but only because it is new, not because the old one was. */
	now += STALE_MS + 50u;
	radiant_sensor_hr_rate(&pub, 90, now);
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 90);
	zassert_false(pub.have_baseline, "the expiry ended the baseline");
}

ZTEST(radiant_sensor_hr, test_beat_only_driver_gets_derived_rate)
{
	unsigned int bpm;

	/* Never a rate report: 0 until one interval, then 60*1024/mean. */
	beat_at(now);
	drain();
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 0);
	for (unsigned int i = 0; i < 6; i++) {
		now += 800u;
		beat_at(now);
		drain();
		bpm = radiant_sensor_hr_bpm(&pub, now);
		zassert_true(bpm >= 74 && bpm <= 76, "%u", bpm);
	}
}

ZTEST(radiant_sensor_hr, test_silence_is_an_rr_gap)
{
	beat_at(now);
	drain();
	radiant_sensor_hr_rate(&pub, 60, now);

	/* Beats stop long enough to expire the rate; the next beat starts a
	 * new baseline, so no interval spans the silence. */
	now += STALE_MS + 500u;
	(void)radiant_sensor_hr_tick(&pub, now);
	beat_at(now);
	drain();
	zassert_equal(pub.rr_count, 0);

	/* An interval longer than the stale limit is a gap even when no tick
	 * ran in between to expire anything. */
	now += STALE_MS + 1u;
	beat_at(now);
	drain();
	zassert_equal(pub.rr_count, 0);

	now += 1000u;
	beat_at(now);
	drain();
	zassert_equal(pub.rr_count, 1);
	zassert_equal(pub.rr[0], 1024);
}

ZTEST(radiant_sensor_hr, test_contact_loss_clears_rr_and_invalidates_bpm)
{
	struct radiant_ble_hrs_meas m;
	uint8_t buf[RADIANT_BLE_HRS_DEFAULT_PAYLOAD];
	unsigned int bpm;

	radiant_sensor_hr_rate(&pub, 72, now);
	for (unsigned int i = 0; i < 4; i++) {
		now += 833u;
		beat_at(now);
		drain();
	}
	zassert_equal(pub.rr_count, 3);
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 72);

	radiant_sensor_hr_contact(&pub, false, now);
	zassert_equal(pub.rr_count, 0, "pending RR cleared");
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 0, "invalid at once, before any expiry");

	radiant_sensor_hr_meas(&pub, now, &m);
	zassert_true(m.contact_supported, "support is a capability and does not change");
	zassert_false(m.contact_detected);
	zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), NULL), 2);
	zassert_equal(buf[0], RADIANT_BLE_HRS_FLAG_CONTACT_SUPP);
	zassert_equal(buf[1], 0);

	/* A rate or a beat reported without contact does nothing but count
	 * the beat on ANT+. */
	radiant_sensor_hr_rate(&pub, 72, now);
	now += 400u;
	beat_at(now);
	drain();
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 0);
	zassert_equal(pub.rr_count, 0);
	zassert_equal(ant_beats, 5);

	/* Contact back: still invalid, and the old 72 is not revived... */
	now += 500u;
	radiant_sensor_hr_contact(&pub, true, now);
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 0);

	/* ...the first beat after it starts a new baseline: no interval spans
	 * the loss, and with no interval yet there is no rate either. */
	now += 833u;
	beat_at(now);
	drain();
	zassert_equal(pub.rr_count, 0);
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 0, "the stale 72 is not revived");

	/* The second beat gives an interval and a rate derived from it. */
	now += 833u;
	beat_at(now);
	drain();
	zassert_equal(pub.rr_count, 1);
	bpm = radiant_sensor_hr_bpm(&pub, now);
	zassert_true(bpm >= 71 && bpm <= 73, "derived %u", bpm);

	/* A fresh report wins. */
	radiant_sensor_hr_rate(&pub, 80, now);
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 80);

	radiant_sensor_hr_meas(&pub, now, &m);
	zassert_true(m.contact_supported);
	zassert_true(m.contact_detected);
}

ZTEST(radiant_sensor_hr, test_contact_ignored_without_support)
{
	struct radiant_ble_hrs_meas m;

	radiant_sensor_hr_init(&pub, false, STALE_MS);
	radiant_sensor_hr_rate(&pub, 72, now);
	radiant_sensor_hr_contact(&pub, false, now);
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 72);
	radiant_sensor_hr_meas(&pub, now, &m);
	zassert_false(m.contact_supported);
	zassert_false(m.contact_detected, "status is never sent without support");
}

/* Twelve pending intervals, the oldest first. */
static void make_twelve_rr(void)
{
	radiant_sensor_hr_rate(&pub, 72, now);
	beat_at(now);
	drain();
	for (unsigned int i = 0; i < 12; i++) {
		now += 500u + 10u * i;
		beat_at(now);
		drain();
	}
	zassert_equal(pub.rr_count, 12);
}

ZTEST(radiant_sensor_hr, test_rr_carry_over_to_next_notification)
{
	struct radiant_ble_hrs_meas m;
	uint8_t buf[RADIANT_BLE_HRS_DEFAULT_PAYLOAD];
	uint16_t want[12];
	size_t sent;

	make_twelve_rr();
	memcpy(want, pub.rr, sizeof(want));

	/* The first notification at the default MTU carries the 9 oldest. */
	zassert_true(radiant_sensor_hr_ble_step(&pub, now, true, false, &m));
	zassert_true(radiant_ble_hrs_encode(&m, buf, sizeof(buf), &sent) > 0);
	zassert_equal(sent, 9);
	radiant_sensor_hr_rr_consume(&pub, sent);

	/* The other 3 wait, still oldest first, and lead the next one. */
	zassert_equal(pub.rr_count, 3);
	zassert_equal(pub.rr[0], want[9]);
	zassert_equal(pub.rr[2], want[11]);
	now += 600u;
	beat_at(now);
	drain();
	now = pub.next_notify_ms;
	zassert_true(radiant_sensor_hr_ble_step(&pub, now, true, false, &m));
	zassert_equal(m.rr_count, 4);
	zassert_true(radiant_ble_hrs_encode(&m, buf, sizeof(buf), &sent) > 0);
	zassert_equal(sent, 4);
	zassert_equal((uint16_t)(buf[2] | (buf[3] << 8)), want[9]);
	radiant_sensor_hr_rr_consume(&pub, sent);
	zassert_equal(pub.rr_count, 0);
}

ZTEST(radiant_sensor_hr, test_failed_notification_keeps_rr)
{
	struct radiant_ble_hrs_meas m;

	make_twelve_rr();
	/* the application consumes only when hrm_ble_notify() reports an accepted
	 * notification; a failed one (rr_sent 0) leaves everything pending. */
	zassert_true(radiant_sensor_hr_ble_step(&pub, now, true, false, &m));
	radiant_sensor_hr_rr_consume(&pub, 0);
	zassert_equal(pub.rr_count, 12);
	now = pub.next_notify_ms;
	zassert_true(radiant_sensor_hr_ble_step(&pub, now, true, false, &m));
	zassert_equal(m.rr_count, 12, "offered again");
}

ZTEST(radiant_sensor_hr, test_disconnect_clears_rr)
{
	struct radiant_ble_hrs_meas m;

	radiant_sensor_hr_rate(&pub, 72, now);
	for (unsigned int i = 0; i < 3; i++) {
		now += 833u;
		beat_at(now);
		drain();
	}
	zassert_true(radiant_sensor_hr_ble_step(&pub, now, true, false, &m));
	now += 100u;
	zassert_equal(pub.rr_count, 2);

	/* The tick after a link dropped (hrm_ble_take_disconnect() true): the
	 * pending intervals are gone even though the collector - reconnected
	 * already, or another one - is subscribed. */
	(void)radiant_sensor_hr_ble_step(&pub, now, true, true, &m);
	zassert_equal(pub.rr_count, 0);

	/* And with nobody subscribed at a tick, intervals do not pile up for
	 * the next collector. */
	now += 833u;
	beat_at(now);
	drain();
	zassert_equal(pub.rr_count, 1);
	zassert_false(radiant_sensor_hr_ble_step(&pub, now, false, false, &m));
	zassert_equal(pub.rr_count, 0);

	/* The next subscriber is notified at once, with no stale RR. */
	zassert_true(radiant_sensor_hr_ble_step(&pub, now, true, false, &m));
	zassert_equal(m.rr_count, 0);
}

ZTEST(radiant_sensor_hr, test_pending_rr_cap_drops_oldest)
{
	radiant_sensor_hr_rate(&pub, 200, now);
	beat_at(now);
	drain();
	for (unsigned int i = 0; i < RADIANT_SENSOR_HR_RR_MAX + 4; i++) {
		now += 300u + i;
		beat_at(now);
		drain();
	}
	zassert_equal(pub.rr_count, RADIANT_SENSOR_HR_RR_MAX);
	/* The newest is last; the four oldest went. */
	zassert_equal(pub.rr[RADIANT_SENSOR_HR_RR_MAX - 1],
		      (uint16_t)(t1024(now) - t1024(now - (300u + RADIANT_SENSOR_HR_RR_MAX + 3u))));
	zassert_equal(pub.rr_skipped, 4);
}


ZTEST(radiant_sensor_hr, test_seq_jump_drops_rr_never_misstates)
{
	uint32_t t = now;
	uint32_t t_before;

	beat_at(t);
	drain();
	t += 400u;
	now = t;
	beat_at(t);
	drain();
	zassert_equal(pub.rr_count, 1);

	/* Three beats the queue lost, then one delivered: the count is exact
	 * (4 added), and no interval spans the lost ones - in particular not
	 * the 1600 ms from the last delivered beat. */
	beat_lost();
	beat_lost();
	beat_lost();
	t_before = t;
	t += 1600u;
	now = t;
	beat_at(t);
	drain();
	zassert_equal(ant_beats, 6);
	zassert_equal(ant_time, t1024(t));
	zassert_equal(pub.rr_count, 1, "no interval across the jump");
	zassert_true(pub.rr_skipped >= 4);
	zassert_not_equal(pub.rr[0], (uint16_t)(t1024(t) - t1024(t_before)));

	/* The next beat measures from the one after the jump. */
	t += 750u;
	now = t;
	beat_at(t);
	drain();
	zassert_equal(pub.rr_count, 2);
	zassert_equal(pub.rr[1], (uint16_t)(t1024(t) - t1024(t - 750u)));
}

ZTEST(radiant_sensor_hr, test_seq_wraps_cleanly)
{
	/* Bursts of 1..8 beats per drain with the 16-bit seq wrapping: every
	 * beat counted, every interval reported. */
	uint32_t total;
	unsigned int burst = 1u;

	radiant_sensor_hr_rate(&pub, 72, now);
	beat_at(now);
	drain();
	total = 1u;
	while (total < 70000u) {
		for (unsigned int i = 0u; i < burst; i++) {
			now += 400u;
			beat_at(now);
		}
		drain();
		total += burst;
		radiant_sensor_hr_rr_clear(&pub);
		burst = (burst % 8u) + 1u;
	}
	zassert_equal(ant_beats, total);
	zassert_equal(pub.rr_skipped, 0);
	zassert_equal(ant_time, t1024(now));
}
