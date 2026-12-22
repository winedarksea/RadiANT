/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The dongle's Equipment Component control, kernel-free half: the kinds'
 * adapters (pages to bus values and state JSON, command words to bodies),
 * the coordinator's outcome rule and member missing, the brake-light
 * relay's four rules, and the MQTT topics and payloads.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_aero.h>
#include <radiant/radiant_act_brake.h>
#include <radiant/radiant_act_dropper.h>
#include <radiant/radiant_act_fan.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_act_suspension.h>
#include <radiant/radiant_act_tire.h>
#include <radiant/radiant_bridge.h>

#include "act_coord.h"
#include "act_kind.h"
#include "act_relay.h"
#include "act_text.h"
#include "act_tx.h"

#define S(x) (x), (sizeof(x) - 1u)

static const struct act_value *find_value(const struct act_value *v, uint8_t n, uint8_t id)
{
	for (uint8_t i = 0u; i < n; i++) {
		if (v[i].field_id == id) {
			return &v[i];
		}
	}
	return NULL;
}

/* ── Kinds ──────────────────────────────────────────────────────────────── */

ZTEST_SUITE(act_kind, NULL, NULL, NULL, NULL, NULL);

ZTEST(act_kind, test_table_by_device_type)
{
	static const uint8_t types[] = { 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x73, 0x74 };

	zassert_equal(act_kind_count, ARRAY_SIZE(types));
	for (size_t i = 0u; i < ARRAY_SIZE(types); i++) {
		const struct act_kind *k = act_kind_for_device_type(types[i]);

		zassert_not_null(k, "0x%02x", types[i]);
		zassert_equal(radiant_act_device_type(k->kind), types[i], "%s", k->name);
		zassert_not_null(k->page1);
		zassert_true(k->npage1 >= 8u, "%s", k->name);
		zassert_not_null(k->values);
		zassert_true(k->period == 4096u || k->period == 8192u ||
			     k->period == RADIANT_ACT_PERIOD_STANDBY);
	}
	zassert_is_null(act_kind_for_device_type(0x78));
	zassert_equal_ptr(act_kind_by_name(S("tire")), &act_kind_tire);
	zassert_equal_ptr(act_kind_by_name(S("gear_changer")), &act_kind_shifting);
	zassert_is_null(act_kind_by_name(S("gear")));
	/* only the brake feeds the relay */
	for (size_t i = 0u; i < act_kind_count; i++) {
		zassert_equal(act_kind_table[i]->applied != NULL,
			      act_kind_table[i] == &act_kind_brake);
	}
}

ZTEST(act_kind, test_fan_page1)
{
	struct radiant_act_fan_page1 p = {
		.mode = 0, .requested = 60, .speed = 42, .basis = 1, .changing = true,
		.request_present = true, .oscillating = true, .last_state = 2,
	};
	uint8_t page[8];
	struct act_value v[ACT_VALUES_MAX];
	char json[256];
	uint8_t n;
	int len;

	radiant_act_fan_page1_encode(&p, page);
	n = act_kind_fan.values(page, v, ACT_VALUES_MAX);
	zassert_not_null(find_value(v, n, ACT_FIELD_MAIN));
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 42);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->field_type, RADIANT_FIELD_PERCENTAGE);
	zassert_equal(find_value(v, n, ACT_FIELD_REQUESTED)->raw, 60);
	zassert_equal(find_value(v, n, ACT_FIELD_MOVING)->raw, 1);
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0)->raw, 1, "oscillating");
	len = act_kind_page1_json(&act_kind_fan, page, json, sizeof(json));
	zassert_true(len > 0);
	zassert_not_null(strstr(json, "\"speed\":42"), "%s", json);
	zassert_not_null(strstr(json, "\"basis\":1"), "%s", json);
	zassert_is_null(strstr(json, "\"seq\""), "the sequence nibble left out: %s", json);
	zassert_not_equal(json[len - 1], ',', "no trailing comma: %s", json);
	/* another page shows no values */
	page[0] = 48;
	zassert_equal(act_kind_fan.values(page, v, ACT_VALUES_MAX), 0);
	/* a short buffer */
	page[0] = 1;
	zassert_equal(act_kind_page1_json(&act_kind_fan, page, json, 10), -1);
}

ZTEST(act_kind, test_brake_applied_and_values)
{
	struct radiant_act_brake_p1 p = {
		.demand = 1, .engagement = 3, .count = 7, .effort = 55, .abs = 1,
	};
	uint8_t page[8];
	struct act_value v[ACT_VALUES_MAX];
	uint8_t n;

	radiant_act_brake_p1_encode(&p, page);
	zassert_equal(act_kind_brake.applied(page), 1, "demand when engagement n/s");
	p.engagement = 0;
	radiant_act_brake_p1_encode(&p, page);
	zassert_equal(act_kind_brake.applied(page), 0, "engagement wins when reported");
	p.engagement = 2;
	p.demand = 2;
	radiant_act_brake_p1_encode(&p, page);
	zassert_equal(act_kind_brake.applied(page), -1, "neither available");
	n = act_kind_brake.values(page, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN), "no applied value posted");
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0 + 2u)->raw, 55, "effort");
	page[0] = 2;
	zassert_equal(act_kind_brake.applied(page), -1);
}

ZTEST(act_kind, test_tire_pressure_in_pa)
{
	struct radiant_act_tire_p1 p = {
		.pressure = 2150, .target = 2200, .validity = 0, .target_set = true,
	};
	uint8_t page[8];
	struct act_value v[ACT_VALUES_MAX];
	uint8_t n;

	radiant_act_tire_p1_encode(&p, page);
	n = act_kind_tire.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->field_type, RADIANT_FIELD_PRESSURE);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->exp, 2, "hPa");
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 2150);
	zassert_equal(find_value(v, n, ACT_FIELD_REQUESTED)->raw, 2200);
	/* FC 5.3's table: 1 provisional is a measurement; 2 unavailable and
	 * 3 faulted are not, and their raw validity still goes (review 12) */
	p.validity = RADIANT_ACT_TIRE_V_PROVISIONAL;
	radiant_act_tire_p1_encode(&p, page);
	n = act_kind_tire.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 2150, "provisional");
	for (uint8_t validity = RADIANT_ACT_TIRE_V_UNAVAILABLE;
	     validity <= RADIANT_ACT_TIRE_V_FAULTED; validity++) {
		p.validity = validity;
		radiant_act_tire_p1_encode(&p, page);
		n = act_kind_tire.values(page, v, ACT_VALUES_MAX);
		zassert_is_null(find_value(v, n, ACT_FIELD_MAIN), "validity %u", validity);
		zassert_equal(find_value(v, n, ACT_FIELD_KIND_0)->raw, validity, "raw kept");
	}
}

/* Review 12: page 1's pressure goes on the bus only while page 2's
 * measurement age (0.25 s) plus the time since that page is within 10 s;
 * a reading the tire stopped refreshing is not reposted as new. */
ZTEST(act_kind, test_tire_stale_pressure_not_posted)
{
	struct radiant_act_tire_p1 p = { .pressure = 3100, .validity = 0 };
	struct radiant_act_tire_p2 q = { .measurement_age = 4 }; /* 1 s */
	uint8_t page[8];
	uint8_t page2[8];
	struct act_value v[ACT_VALUES_MAX];
	uint8_t n;

	radiant_act_tire_p1_encode(&p, page);
	radiant_act_tire_p2_encode(&q, page2);
	n = act_kind_page_values(&act_kind_tire, page, page2, 500u, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 3100, "fresh");
	n = act_kind_page_values(&act_kind_tire, page, page2, 9000u, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 3100, "1 s + 9 s: the limit");
	n = act_kind_page_values(&act_kind_tire, page, page2, 9001u, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN), "past 10 s");
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0)->raw, 0, "validity still posted");
	zassert_not_null(find_value(v, n, ACT_FIELD_MODE));
	q.measurement_age = 44; /* 11 s, the reviewer's case */
	radiant_act_tire_p2_encode(&q, page2);
	n = act_kind_page_values(&act_kind_tire, page, page2, 0u, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN));
	q.measurement_age = 4;
	q.seq = 5u; /* page 2 of another snapshot: no age for this page 1 */
	radiant_act_tire_p2_encode(&q, page2);
	n = act_kind_page_values(&act_kind_tire, page, page2, 0u, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN), "SEQ differs");
	p.seq = 5u;
	radiant_act_tire_p1_encode(&p, page);
	n = act_kind_page_values(&act_kind_tire, page, page2, 0u, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 3100, "joined by SEQ");
	q.measurement_age = 0xFC; /* saturated */
	radiant_act_tire_p2_encode(&q, page2);
	n = act_kind_page_values(&act_kind_tire, page, page2, 0u, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN));
	n = act_kind_page_values(&act_kind_tire, page, NULL, 0u, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN), "no page 2 heard yet");
	/* page 2 itself, and a kind with no age page, pass unchanged */
	zassert_equal(act_kind_page_values(&act_kind_tire, page2, NULL, 0u, v, ACT_VALUES_MAX),
		      act_kind_tire.values(page2, v, ACT_VALUES_MAX));
	zassert_is_null(act_kind_fan.main_fresh);
}

static uint32_t tire_random(void *user, uint8_t bits)
{
	static uint32_t x = 1u;

	ARG_UNUSED(user);
	x = x * 1103515245u + 12345u;
	return bits >= 32u ? x : (x >> 3) & ((1u << bits) - 1u);
}

/* A tire (radiant_act_tire.c) on its own core, at time 0. */
static void tire_core(struct radiant_act_core *core, struct radiant_act_tire *t,
		      const struct radiant_act_tire_config *tc)
{
	static const struct radiant_act_io io = { .random = tire_random };
	struct radiant_act_config cfg;

	radiant_act_config_defaults(&cfg, RADIANT_ACT_KIND_TIRE);
	radiant_act_tire_configure(tc, &cfg);
	radiant_act_tire_init(t, tc, 0);
	zassert_ok(radiant_act_core_init(core, &cfg, &radiant_act_tire_ops, t, &io, 0));
}

/* Review 12, end to end: the tire producer with a real sensor and no
 * reading for 11 s still reports validity 0 (5.3: the age is page 2's),
 * and the adapter keeps that pressure off the bus. */
ZTEST(act_kind, test_tire_producer_stale_reading)
{
	static struct radiant_act_core core;
	static struct radiant_act_tire t;
	struct radiant_act_tire_config tc;
	uint8_t page[8];
	uint8_t page2[8];
	struct act_value v[ACT_VALUES_MAX];
	uint8_t n;

	radiant_act_tire_defaults(&tc);
	tc.simulated_sensor = false;
	tire_core(&core, &t, &tc);
	radiant_act_tire_measure(&core, 1000, 3100, true);
	core.now = 2000;
	zassert_true(radiant_act_tire_ops.kind_page(&core, 1, page));
	zassert_true(radiant_act_tire_ops.kind_page(&core, 2, page2));
	n = act_kind_page_values(&act_kind_tire, page, page2, 0u, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 3100);
	core.now = 12000;
	zassert_true(radiant_act_tire_ops.kind_page(&core, 1, page));
	zassert_true(radiant_act_tire_ops.kind_page(&core, 2, page2));
	zassert_equal(page[6] & 3u, RADIANT_ACT_TIRE_V_VALID);
	n = act_kind_page_values(&act_kind_tire, page, page2, 0u, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN));
}

/* Review d55671e7 finding 09: the adapter's page pair. A page 1 cached and
 * not heard for longer than the window (10 s, ruling 33) does not join a
 * new page 2 of the same SEQ; a fresh one does, in either order. */
ZTEST(act_kind, test_tire_old_page1_does_not_join)
{
	struct radiant_act_tire_p1 p = { .pressure = 3100, .validity = 0 };
	struct radiant_act_tire_p2 q = { .measurement_age = 0 };
	struct act_pages c;
	uint8_t page[8];
	uint8_t page2[8];

	radiant_act_tire_p1_encode(&p, page);
	radiant_act_tire_p2_encode(&q, page2);
	act_pages_reset(&c);
	zassert_true(act_pages_heard(&c, page, 1000u, 10000u), "first page 1 posts");
	/* 12 s later only page 2 comes, SEQ 0 both: no join */
	zassert_true(act_pages_heard(&c, page2, 13000u, 10000u));
	zassert_false(act_pages_joined(&act_kind_tire, &c, 13000u), "page 1 12 s old");
	/* the window's edge: heard 10 s ago joins, 10 s + 1 ms does not */
	act_pages_reset(&c);
	(void)act_pages_heard(&c, page, 1000u, 10000u);
	(void)act_pages_heard(&c, page2, 11000u, 10000u);
	zassert_true(act_pages_joined(&act_kind_tire, &c, 11000u), "10 s: the limit");
	zassert_false(act_pages_joined(&act_kind_tire, &c, 11001u));
	/* unchanged repeats are heard, not posted, and keep page 1 recent */
	act_pages_reset(&c);
	(void)act_pages_heard(&c, page, 1000u, 10000u);
	zassert_false(act_pages_heard(&c, page, 9000u, 10000u), "repeat: not reposted");
	(void)act_pages_heard(&c, page2, 13000u, 10000u);
	zassert_true(act_pages_joined(&act_kind_tire, &c, 13000u), "repeat 4 s ago");
	zassert_equal(c.posted[0], 1000u);
	zassert_equal(c.heard[0], 9000u);
}

ZTEST(act_kind, test_tire_pair_either_order_and_silence)
{
	struct radiant_act_tire_p1 p = { .pressure = 2800, .validity = 0, .seq = 3u };
	struct radiant_act_tire_p2 q = { .measurement_age = 4, .seq = 3u };
	struct act_value v[ACT_VALUES_MAX];
	struct act_pages c;
	uint8_t page[8];
	uint8_t page2[8];
	uint8_t n;

	radiant_act_tire_p1_encode(&p, page);
	radiant_act_tire_p2_encode(&q, page2);
	/* page 1 first, then page 2: joined on page 2 */
	act_pages_reset(&c);
	(void)act_pages_heard(&c, page, 1000u, 10000u);
	(void)act_pages_heard(&c, page2, 1100u, 10000u);
	zassert_true(act_pages_joined(&act_kind_tire, &c, 1100u));
	/* page 2 first, then page 1: page 1's own values carry the pressure
	 * with page 2's age plus the time since it */
	act_pages_reset(&c);
	(void)act_pages_heard(&c, page2, 1000u, 10000u);
	zassert_false(act_pages_joined(&act_kind_tire, &c, 1000u), "no page 1 yet");
	(void)act_pages_heard(&c, page, 1100u, 10000u);
	n = act_kind_page_values(&act_kind_tire, page, c.page[1], 1100u - c.heard[1], v,
				 ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 2800);
	/* availability lost: the pair is forgotten, and the page 2 heard
	 * after the silence finds no page 1 to join */
	act_pages_reset(&c);
	zassert_true(act_pages_heard(&c, page2, 5000u, 10000u), "posted again");
	zassert_false(act_pages_joined(&act_kind_tire, &c, 5000u), "old page 1 gone");
	zassert_true(act_pages_heard(&c, page, 5100u, 10000u), "page 1 again: posted");
	/* a kind with no age page never joins; other pages are not cached */
	zassert_false(act_pages_joined(&act_kind_fan, &c, 5100u));
	page[0] = 3u;
	zassert_false(act_pages_heard(&c, page, 5200u, 10000u));
	zassert_equal(c.heard[0], 5100u);
}

/* Owner ruling 68: the "available" keepalive interval stays inside liveness's
 * stale window (8 periods) for every kind's period and the ANT range, with
 * one period of slack for waiting on the next page, and never above 1 s. */
ZTEST(act_kind, test_keepalive_inside_the_stale_window)
{
	static const uint16_t periods[] = { 164u, 1024u, 4096u, 8190u, 8192u,
					    16384u, 32768u, 65535u };

	for (size_t i = 0u; i < ARRAY_SIZE(periods) + act_kind_count; i++) {
		uint16_t p = i < ARRAY_SIZE(periods) ? periods[i]
						     : act_kind_table[i - ARRAY_SIZE(periods)]->period;
		uint32_t ms = act_keepalive_ms(p);
		uint64_t period_us = ((uint64_t)p * 15625u) / 512u;

		zassert_true(ms >= 1u && ms <= ACT_KEEPALIVE_MS, "period %u: %u ms", p, ms);
		zassert_true((uint64_t)ms * 1000u + period_us < ACT_STALE_PERIODS * period_us,
			     "period %u: %u ms + a period reaches the window", p, ms);
	}
	zassert_equal(act_keepalive_ms(8192u), 1000u, "4 Hz: once a second");
	zassert_equal(act_keepalive_ms(4096u), 500u, "8 Hz: half the 1 s window");
	zassert_equal(act_keepalive_ms(0u), ACT_KEEPALIVE_MS, "period unknown");
}

/* An idle fan at 4 Hz, one page in ten lost, for 20 s: "available" 1 on the
 * first page and then about once a second, never two closer than the
 * interval and never a gap the 2 s window would expire. */
ZTEST(act_kind, test_keepalive_cadence)
{
	struct act_presence p;
	uint32_t interval = act_keepalive_ms(act_kind_fan.period);
	uint32_t last = 0u;
	uint32_t beats = 0u;

	memset(&p, 0, sizeof(p));
	for (uint32_t t = 0u; t <= 20000u; t += 250u) {
		if ((t / 250u) % 10u == 9u) {
			continue; /* lost */
		}
		if (!act_presence_heard(&p, t, interval)) {
			continue;
		}
		if (beats == 0u) {
			zassert_equal(t, 0u, "the first page sends it");
		} else {
			zassert_true(t - last >= interval, "%u ms after the last", t - last);
			zassert_true(t - last < 2000u, "a %u ms gap expires", t - last);
		}
		last = t;
		beats++;
	}
	zassert_true(beats >= 16u && beats <= 21u, "%u keepalives in 20 s", beats);
}

/* The keepalive is sent only by a page: when the pages stop it stops, the
 * silence poll reports "available" 0 once after SILENT_MS (3 s), and the
 * first page after that sends 1 at once. */
ZTEST(act_kind, test_keepalive_stops_when_pages_stop)
{
	struct act_presence p;
	uint32_t t;
	uint32_t gone = 0u;

	memset(&p, 0, sizeof(p));
	for (t = 0u; t <= 5000u; t += 250u) {
		(void)act_presence_heard(&p, t, 1000u);
		zassert_false(act_presence_silent(&p, t, 3000u));
	}
	zassert_equal(p.beat, 5000u);
	/* no page from 5000 ms: polled every 125 ms for 10 s */
	for (t = 5125u; t <= 15000u; t += 125u) {
		if (act_presence_silent(&p, t, 3000u)) {
			zassert_equal(gone, 0u, "reported gone twice");
			zassert_true(t > 8000u, "gone at %u ms", t);
			gone = t;
		}
	}
	zassert_equal(gone, 8125u);
	zassert_equal(p.beat, 5000u, "no keepalive without a page");
	zassert_true(act_presence_heard(&p, 15100u, 1000u), "back: 1 at once");
	zassert_false(act_presence_heard(&p, 15350u, 1000u));
}

/* Finding 09 end to end with the producer: 3100 hPa heard, 12 s later a
 * new measurement (2800) with only page 2 heard, SEQ unchanged. The old
 * page 1 does not join it; the new page 1 does. */
ZTEST(act_kind, test_tire_producer_new_age_page_old_pressure)
{
	static struct radiant_act_core core;
	static struct radiant_act_tire t;
	struct radiant_act_tire_config tc;
	struct radiant_act_tire_p2 q;
	struct act_pages c;
	uint8_t page[8];
	uint8_t page2[8];
	struct act_value v[ACT_VALUES_MAX];
	uint8_t n;

	radiant_act_tire_defaults(&tc);
	tc.simulated_sensor = false;
	tire_core(&core, &t, &tc);
	act_pages_reset(&c);
	radiant_act_tire_measure(&core, 1000, 3100, true);
	core.now = 2000;
	zassert_true(radiant_act_tire_ops.kind_page(&core, 1, page));
	(void)act_pages_heard(&c, page, 2000u, 10000u);
	radiant_act_tire_measure(&core, 13000, 2800, true);
	core.now = 14000;
	zassert_true(radiant_act_tire_ops.kind_page(&core, 2, page2));
	(void)act_pages_heard(&c, page2, 14000u, 10000u);
	/* the reviewer's case: SEQ unchanged and page 2 itself fresh, so
	 * only page 1's own age keeps the pair apart */
	zassert_ok(radiant_act_tire_p2_decode(page2, &q));
	zassert_equal(q.seq, c.page[0][1] & 0x0Fu, "SEQ unchanged");
	zassert_true(act_kind_tire.main_fresh(c.page[0], page2, 0u));
	zassert_false(act_pages_joined(&act_kind_tire, &c, 14000u), "3100 is 12 s old");
	zassert_true(radiant_act_tire_ops.kind_page(&core, 1, page));
	(void)act_pages_heard(&c, page, 14100u, 10000u);
	n = act_kind_page_values(&act_kind_tire, c.page[0], c.page[1], 14100u - c.heard[1],
				 v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 2800);
	(void)act_pages_heard(&c, page2, 14200u, 10000u);
	zassert_true(act_pages_joined(&act_kind_tire, &c, 14200u), "a fresh pair joins");
}

ZTEST(act_kind, test_other_page1s)
{
	struct radiant_act_dropper_page1 d = { .position = 80, .requested = 0xFF, .locked = true };
	struct radiant_act_susp_page1 s = { .setting = 3, .changing = true };
	struct radiant_act_aero_page1 a = { .position = 25, .lock = RADIANT_ACT_AERO_LOCK_VERIFIED };
	uint8_t strength[8] = { 1, 0x32, 0x05, 0x02, 9, 0x61, 12, 0xFF };
	uint8_t page[8];
	struct act_value v[ACT_VALUES_MAX];
	char json[256];
	uint8_t n;

	radiant_act_dropper_page1_encode(&d, page);
	n = act_kind_dropper.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 80);
	zassert_equal(find_value(v, n, ACT_FIELD_LOCKED)->raw, 1);

	radiant_act_susp_page1_encode(&s, page);
	n = act_kind_suspension.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 3);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->field_type, RADIANT_FIELD_ENUM_GENERIC);

	radiant_act_aero_page1_encode(&a, page);
	n = act_kind_aero.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 25);
	zassert_equal(find_value(v, n, ACT_FIELD_LOCKED)->raw, 1);

	/* strength page 1: phase 3 concentric, set in progress, 9 reps, VL 12 */
	n = act_kind_strength.values(strength, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 9);
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0)->raw, 3);
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0 + 1u)->raw, 1);
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0 + 2u)->raw, 12);
	zassert_true(act_kind_page1_json(&act_kind_strength, strength, json, sizeof(json)) > 0);
	zassert_not_null(strstr(json, "\"phase\":3"), "%s", json);
	zassert_not_null(strstr(json, "\"set_lo\":2"), "%s", json);
}

static void cmd_ok(const struct act_kind *k, const char *text, const uint8_t *want, size_t n)
{
	uint8_t body[RADIANT_ACT_BODY_MAX];
	int len = act_kind_command(k, text, strlen(text), ACT_REASON_NONE, 7, body, NULL, NULL);

	zassert_equal(len, (int)n, "\"%s\": %d", text, len);
	zassert_mem_equal(body, want, n, "\"%s\"", text);
	for (size_t i = n; i < RADIANT_ACT_BODY_MAX; i++) {
		zassert_equal(body[i], 0xFF, "\"%s\": padding", text);
	}
}

/* The gear changer: page 1 values. */
ZTEST(act_kind, test_gear_changer)
{
	struct radiant_act_shifting_p1 p = {
		.gear = 7, .requested_gear = 9, .request_present = true, .gear_count = 12,
		.moving = true, .basis = 1, .last_procedure = RADIANT_ACT_EXECUTING,
	};
	uint8_t page[8];
	struct act_value v[ACT_VALUES_MAX];
	char json[320];
	uint8_t n;

	radiant_act_shifting_p1_encode(&p, page);
	n = act_kind_shifting.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 7);
	zassert_equal(find_value(v, n, ACT_FIELD_REQUESTED)->raw, 9);
	zassert_equal(find_value(v, n, ACT_FIELD_MOVING)->raw, 1);
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0)->raw, 12, "gear count");
	zassert_true(act_kind_page1_json(&act_kind_shifting, page, json, sizeof(json)) > 0);
	zassert_not_null(strstr(json, "\"gear\":7,\"requested_gear\":9,\"gear_count\":12"),
			 "%s", json);
	/* a lost position (0xFE) is no gear */
	p.gear = 0xFE;
	radiant_act_shifting_p1_encode(&p, page);
	n = act_kind_shifting.values(page, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN));
}

/* The commands against tools/ant_component_control.py: each text through
 * example_aero_automation.parse_command, parse_step and
 * encode_control_point, request sequence 7 (generated; see the commit). */
struct cmd_vector {
	const struct act_kind *k;
	const char *text;
	uint8_t n;
	uint8_t body[RADIANT_ACT_BODY_MAX];
};

struct bad_vector {
	const struct act_kind *k;
	const char *text;
};

struct page_vector {
	const struct act_kind *k;
	uint8_t page[8];
	const char *json;
};

/* generated by tools: ant_component_control.parse_step + encode_control_point */
static const struct cmd_vector cmd_vectors[] = {
	{ &act_kind_dropper, "release 1 30", 4, { 0x10, 0x01, 0x1E, 0x00 } },
	{ &act_kind_dropper, "dropper_release 2 65344 reason=33", 5, { 0x10, 0x02, 0x40, 0xFF, 0x21 } },
	{ &act_kind_dropper, "move_to 50", 2, { 0x28, 0x32 } },
	{ &act_kind_dropper, "set_position 1 16", 3, { 0x29, 0x01, 0x10 } },
	{ &act_kind_suspension, "set_position 2", 2, { 0x29, 0x02 } },
	{ &act_kind_suspension, "step -1", 3, { 0x2A, 0x07, 0xFF } },
	{ &act_kind_suspension, "toggle reason=0", 3, { 0x2B, 0x07, 0x00 } },
	{ &act_kind_brake, "set_abs_mode 2 reason=0", 3, { 0x10, 0x02, 0x00 } },
	{ &act_kind_brake, "brake_set_abs_mode 1", 2, { 0x10, 0x01 } },
	{ &act_kind_brake, "calibrate 3", 2, { 0x0E, 0x03 } },
	{ &act_kind_aero, "move_to 100 reason=33 id=7", 3, { 0x28, 0x64, 0x21 } },
	{ &act_kind_aero, "set_position 1", 2, { 0x29, 0x01 } },
	{ &act_kind_aero, "lock", 1, { 0x0B } },
	{ &act_kind_aero, "lock reason=32", 2, { 0x0B, 0x20 } },
	{ &act_kind_aero, "unlock", 1, { 0x0C } },
	{ &act_kind_aero, "set_mode 1 0", 3, { 0x07, 0x01, 0x00 } },
	{ &act_kind_aero, "stop", 1, { 0x05 } },
	{ &act_kind_aero, "cancel 5", 2, { 0x06, 0x05 } },
	{ &act_kind_aero, "apply_preset 2", 2, { 0x09, 0x02 } },
	{ &act_kind_aero, "restore_previous", 1, { 0x0A } },
	{ &act_kind_aero, "hold", 1, { 0x2C } },
	{ &act_kind_aero, "clear_fault", 1, { 0x0D } },
	{ &act_kind_aero, "reset_counters 1", 2, { 0x0F, 0x01 } },
	{ &act_kind_aero, "get_descriptor 3", 2, { 0x20, 0x03 } },
	{ &act_kind_aero, "get_descriptor 3 1 2", 4, { 0x20, 0x03, 0x01, 0x02 } },
	{ &act_kind_aero, "remove_controller 2", 2, { 0x24, 0x02 } },
	{ &act_kind_aero, "set_role 1 2", 3, { 0x25, 0x01, 0x02 } },
	{ &act_kind_aero, "open_window 1", 2, { 0x26, 0x01 } },
	{ &act_kind_aero, "teach 1", 2, { 0x27, 0x01 } },
	{ &act_kind_aero, "teach 1 2 3", 4, { 0x27, 0x01, 0x02, 0x03 } },
	{ &act_kind_aero, "input 1 2 3 4 5", 7, { 0x08, 0x07, 0x01, 0x02, 0x03, 0x04, 0x05 } },
	{ &act_kind_aero, "keep_alive 513", 3, { 0x04, 0x01, 0x02 } },
	{ &act_kind_aero, "describe 1 2 3 4 5 6 7", 8, { 0x02, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07 } },
	{ &act_kind_aero, "release_control", 1, { 0x01 } },
	{ &act_kind_aero, "query 48", 8, { 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x30, 0x01 } },
	{ &act_kind_aero, "query 2 3 4", 8, { 0x03, 0xFF, 0xFF, 0x03, 0x04, 0x01, 0x02, 0x01 } },
	{ &act_kind_aero, "query 1 2", 8, { 0x03, 0xFF, 0xFF, 0x02, 0xFF, 0x01, 0x01, 0x01 } },
	{ &act_kind_aero, "get_parameter 3", 2, { 0x21, 0x03 } },
	{ &act_kind_aero, "get_parameter 9 1", 3, { 0x21, 0x09, 0x01 } },
	{ &act_kind_aero, "set_parameter 1 300", 4, { 0x22, 0x01, 0x2C, 0x01 } },
	{ &act_kind_aero, "set_parameter 16 513", 4, { 0x22, 0x10, 0x01, 0x02 } },
	{ &act_kind_aero, "set_parameter 17 4", 3, { 0x22, 0x11, 0x04 } },
	{ &act_kind_tire, "set_pressure 2200", 3, { 0x10, 0x98, 0x08 } },
	{ &act_kind_tire, "tire_set_pressure 2200 reason=1", 4, { 0x10, 0x98, 0x08, 0x01 } },
	{ &act_kind_tire, "set_parameter 29 5", 4, { 0x22, 0x1D, 0x05, 0x00 } },
	{ &act_kind_strength, "start_set 10", 2, { 0x10, 0x0A } },
	{ &act_kind_strength, "end_set", 1, { 0x11 } },
	{ &act_kind_strength, "set_exercise 1 258", 5, { 0x12, 0x01, 0x00, 0x02, 0x01 } },
	{ &act_kind_strength, "record_load 1000 500 7", 7, { 0x13, 0xE8, 0x03, 0xF4, 0x01, 0x07, 0x00 } },
	{ &act_kind_strength, "set_type 3", 2, { 0x14, 0x03 } },
	{ &act_kind_strength, "tare", 1, { 0x15 } },
	{ &act_kind_strength, "strength_tare", 1, { 0x15 } },
	{ &act_kind_shifting, "shift 2", 3, { 0x10, 0x07, 0x02 } },
	{ &act_kind_shifting, "shift -1 reason=0", 4, { 0x10, 0x07, 0xFF, 0x00 } },
	{ &act_kind_shifting, "gc_shift 1", 3, { 0x10, 0x07, 0x01 } },
	{ &act_kind_shifting, "set_gear 5", 2, { 0x11, 0x05 } },
	{ &act_kind_shifting, "gc_toggle", 2, { 0x12, 0x07 } },
	{ &act_kind_shifting, "toggle", 2, { 0x2B, 0x07 } },
	{ &act_kind_shifting, "recover", 1, { 0x13 } },
	{ &act_kind_shifting, "trim -3", 3, { 0x14, 0x07, 0xFD } },
	{ &act_kind_shifting, "set_parameter 17 1099511627775", 7, { 0x22, 0x11, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF } },
	{ &act_kind_fan, "set_oscillation 1", 2, { 0x10, 0x01 } },
	{ &act_kind_fan, "fan_set_oscillation 0 reason=0", 3, { 0x10, 0x00, 0x00 } },
	{ &act_kind_fan, "move_to 40", 2, { 0x28, 0x28 } },
	{ &act_kind_fan, "step 2", 3, { 0x2A, 0x07, 0x02 } },
};
static const struct bad_vector bad_vectors[] = {
	{ &act_kind_aero, "" },
	{ &act_kind_aero, "fly" },
	{ &act_kind_aero, "move_to" },
	{ &act_kind_aero, "move_to 256" },
	{ &act_kind_aero, "move_to 5 6 7" },
	{ &act_kind_aero, "set_position 1 300" },
	{ &act_kind_aero, "reason=3" },
	{ &act_kind_aero, "lock reason=256" },
	{ &act_kind_aero, "move_to x" },
	{ &act_kind_aero, "set_parameter 99 1" },
	{ &act_kind_aero, "set_parameter 1" },
	{ &act_kind_aero, "query 1 2 3 4" },
	{ &act_kind_aero, "release 1 2" },
	{ &act_kind_aero, "set_oscillation 1" },
	{ &act_kind_aero, "gc_toggle" },
	{ &act_kind_aero, "query 256" },
	{ &act_kind_aero, "move_to 5 id=70000" },
	{ &act_kind_shifting, "shift 200" },
	{ &act_kind_shifting, "shift" },
	{ &act_kind_shifting, "toggle_gc" },
	{ &act_kind_strength, "start_set" },
	{ &act_kind_strength, "set_exercise 1" },
	{ &act_kind_fan, "oscillation 1" },
};
static const struct page_vector page_vectors[] = {
	{ &act_kind_dropper, { 0x01, 0x82, 0xB7, 0x0E, 0xEE, 0x7F, 0x1A, 0x50 }, "{\"mode\":8,\"position\":183,\"requested\":14,\"release\":6,\"moving\":1,\"fault\":0,\"override\":1,\"request_present\":1,\"locked\":1,\"last_state\":15,\"last_slot\":7,\"basis\":2,\"at_fallback\":0}" },
	{ &act_kind_dropper, { 0x01, 0x39, 0xBE, 0xF0, 0x7E, 0xC2, 0x34, 0x7F }, "{\"mode\":3,\"position\":190,\"requested\":240,\"release\":6,\"moving\":1,\"fault\":1,\"override\":1,\"request_present\":1,\"locked\":0,\"last_state\":2,\"last_slot\":12,\"basis\":0,\"at_fallback\":1}" },
	{ &act_kind_dropper, { 0x01, 0x06, 0x6E, 0xD0, 0x8F, 0x5D, 0xC7, 0x51 }, "{\"mode\":0,\"position\":110,\"requested\":208,\"release\":7,\"moving\":1,\"fault\":0,\"override\":0,\"request_present\":0,\"locked\":1,\"last_state\":13,\"last_slot\":5,\"basis\":3,\"at_fallback\":1}" },
	{ &act_kind_suspension, { 0x01, 0x24, 0x47, 0xE3, 0x40, 0x43, 0x00, 0x02 }, "{\"mode\":2,\"setting\":71,\"requested\":227,\"basis\":0,\"changing\":0,\"fault\":0,\"override\":0,\"at_fallback\":0,\"request_present\":1,\"locked\":0,\"last_state\":3,\"last_slot\":4,\"decision_reason\":0}" },
	{ &act_kind_suspension, { 0x01, 0x6B, 0x6E, 0x54, 0x55, 0x94, 0xA0, 0x65 }, "{\"mode\":6,\"setting\":110,\"requested\":84,\"basis\":1,\"changing\":1,\"fault\":0,\"override\":1,\"at_fallback\":0,\"request_present\":1,\"locked\":0,\"last_state\":4,\"last_slot\":9,\"decision_reason\":160}" },
	{ &act_kind_suspension, { 0x01, 0x68, 0x5D, 0x64, 0xC4, 0x98, 0x0B, 0xB8 }, "{\"mode\":6,\"setting\":93,\"requested\":100,\"basis\":0,\"changing\":1,\"fault\":0,\"override\":0,\"at_fallback\":0,\"request_present\":1,\"locked\":1,\"last_state\":8,\"last_slot\":9,\"decision_reason\":11}" },
	{ &act_kind_brake, { 0x01, 0xD4, 0x54, 0x4A, 0x87, 0x21, 0xA9, 0x9A }, "{\"demand\":1,\"engagement\":3,\"count\":19028,\"change_age\":135,\"effort\":33,\"abs\":1,\"fault\":1,\"calibration_needed\":0}" },
	{ &act_kind_brake, { 0x01, 0x01, 0xAD, 0x21, 0x9E, 0xB5, 0x9C, 0xF6 }, "{\"demand\":0,\"engagement\":0,\"count\":8621,\"change_age\":158,\"effort\":181,\"abs\":4,\"fault\":1,\"calibration_needed\":1}" },
	{ &act_kind_brake, { 0x01, 0xA1, 0x5E, 0xF6, 0xF1, 0x5A, 0x1D, 0x83 }, "{\"demand\":2,\"engagement\":2,\"count\":63070,\"change_age\":241,\"effort\":90,\"abs\":5,\"fault\":1,\"calibration_needed\":1}" },
	{ &act_kind_aero, { 0x01, 0x0B, 0xB7, 0xCE, 0x09, 0xD6, 0xBB, 0xC0 }, "{\"mode\":0,\"requested\":183,\"position\":206,\"basis\":1,\"moving\":0,\"fault\":1,\"override\":0,\"at_fallback\":0,\"request_present\":0,\"lock\":6,\"last_state\":10,\"decision_reason\":187}" },
	{ &act_kind_aero, { 0x01, 0x04, 0xE7, 0x17, 0x5C, 0x64, 0x3C, 0x7D }, "{\"mode\":0,\"requested\":231,\"position\":23,\"basis\":0,\"moving\":1,\"fault\":1,\"override\":1,\"at_fallback\":0,\"request_present\":1,\"lock\":4,\"last_state\":12,\"decision_reason\":60}" },
	{ &act_kind_aero, { 0x01, 0xEC, 0xB0, 0xB5, 0x80, 0xEC, 0x37, 0xBC }, "{\"mode\":14,\"requested\":176,\"position\":181,\"basis\":0,\"moving\":0,\"fault\":0,\"override\":0,\"at_fallback\":0,\"request_present\":0,\"lock\":4,\"last_state\":13,\"decision_reason\":55}" },
	{ &act_kind_tire, { 0x01, 0x97, 0x12, 0xDD, 0x2E, 0x6A, 0xAE, 0xB9 }, "{\"activity\":9,\"pressure\":56594,\"target\":27182,\"validity\":2,\"target_set\":1,\"fault\":1,\"locked\":0,\"mode\":5}" },
	{ &act_kind_tire, { 0x01, 0x4B, 0xAE, 0x8D, 0x2F, 0x9F, 0xA2, 0x9C }, "{\"activity\":4,\"pressure\":36270,\"target\":40751,\"validity\":2,\"target_set\":0,\"fault\":0,\"locked\":0,\"mode\":5}" },
	{ &act_kind_tire, { 0x01, 0x5A, 0x28, 0x4C, 0x9E, 0xF7, 0x52, 0x18 }, "{\"activity\":5,\"pressure\":19496,\"target\":63390,\"validity\":2,\"target_set\":0,\"fault\":0,\"locked\":1,\"mode\":2}" },
	{ &act_kind_strength, { 0x01, 0x29, 0xCF, 0x10, 0x79, 0xB0, 0x80, 0xE9 }, "{\"phase\":2,\"last_attempt_lo\":207,\"set_lo\":16,\"reps\":121,\"set_in_progress\":0,\"load_engaged\":0,\"fault\":0,\"calibrating\":0,\"last_not_counted\":1,\"attempt_finalized\":1,\"set_started\":0,\"velocity_loss\":128}" },
	{ &act_kind_strength, { 0x01, 0xD7, 0x4A, 0x1C, 0x10, 0xFC, 0xAB, 0x6A }, "{\"phase\":13,\"last_attempt_lo\":74,\"set_lo\":28,\"reps\":16,\"set_in_progress\":0,\"load_engaged\":0,\"fault\":1,\"calibrating\":1,\"last_not_counted\":1,\"attempt_finalized\":1,\"set_started\":1,\"velocity_loss\":171}" },
	{ &act_kind_strength, { 0x01, 0x42, 0x43, 0xD3, 0x36, 0x56, 0xDE, 0xBE }, "{\"phase\":4,\"last_attempt_lo\":67,\"set_lo\":211,\"reps\":54,\"set_in_progress\":0,\"load_engaged\":1,\"fault\":1,\"calibrating\":0,\"last_not_counted\":1,\"attempt_finalized\":0,\"set_started\":1,\"velocity_loss\":222}" },
	{ &act_kind_shifting, { 0x01, 0x4C, 0x1E, 0xD7, 0x96, 0x48, 0xE8, 0x56 }, "{\"mode\":4,\"gear\":30,\"requested_gear\":215,\"gear_count\":150,\"basis\":0,\"moving\":0,\"fault\":1,\"rider_override\":0,\"request_present\":0,\"hold_active\":1,\"shift_count\":8,\"last_procedure\":14}" },
	{ &act_kind_shifting, { 0x01, 0xE8, 0xF9, 0xA2, 0xF5, 0x8C, 0x95, 0xF0 }, "{\"mode\":14,\"gear\":249,\"requested_gear\":162,\"gear_count\":245,\"basis\":0,\"moving\":1,\"fault\":1,\"rider_override\":0,\"request_present\":0,\"hold_active\":0,\"shift_count\":5,\"last_procedure\":9}" },
	{ &act_kind_shifting, { 0x01, 0xCE, 0x4B, 0x39, 0xC1, 0x5B, 0xFF, 0xAD }, "{\"mode\":12,\"gear\":75,\"requested_gear\":57,\"gear_count\":193,\"basis\":3,\"moving\":0,\"fault\":1,\"rider_override\":1,\"request_present\":0,\"hold_active\":1,\"shift_count\":15,\"last_procedure\":15}" },
	{ &act_kind_fan, { 0x01, 0x5C, 0x2D, 0xFB, 0x8B, 0xB8, 0x20, 0xB6 }, "{\"mode\":5,\"requested\":45,\"speed\":251,\"basis\":3,\"changing\":0,\"fault\":1,\"override\":0,\"at_fallback\":0,\"request_present\":0,\"oscillating\":1,\"last_state\":8,\"decision_reason\":32}" },
	{ &act_kind_fan, { 0x01, 0x11, 0x9C, 0xBA, 0x8F, 0xF8, 0x87, 0x96 }, "{\"mode\":1,\"requested\":156,\"speed\":186,\"basis\":3,\"changing\":1,\"fault\":1,\"override\":0,\"at_fallback\":0,\"request_present\":0,\"oscillating\":1,\"last_state\":8,\"decision_reason\":135}" },
	{ &act_kind_fan, { 0x01, 0xAE, 0x5B, 0x05, 0xF2, 0x80, 0xA6, 0x8C }, "{\"mode\":10,\"requested\":91,\"speed\":5,\"basis\":2,\"changing\":0,\"fault\":0,\"override\":1,\"at_fallback\":1,\"request_present\":1,\"oscillating\":1,\"last_state\":0,\"decision_reason\":166}" },
};

ZTEST(act_kind, test_commands_match_the_tool)
{
	for (size_t i = 0u; i < ARRAY_SIZE(cmd_vectors); i++) {
		cmd_ok(cmd_vectors[i].k, cmd_vectors[i].text, cmd_vectors[i].body,
		       cmd_vectors[i].n);
	}
}

/* Refused. The tool takes four of these (a reason past 255 masked, an
 * unknown parameter as one byte, a fourth query argument ignored, shift
 * 200 as an unsigned byte); the dongle is stricter. */
ZTEST(act_kind, test_commands_refused)
{
	uint8_t body[RADIANT_ACT_BODY_MAX];

	for (size_t i = 0u; i < ARRAY_SIZE(bad_vectors); i++) {
		const char *t = bad_vectors[i].text;

		zassert_true(act_kind_command(bad_vectors[i].k, t, strlen(t), ACT_REASON_NONE, 7,
					      body, NULL, NULL) < 0, "\"%s\"", t);
	}
}

ZTEST(act_kind, test_command_name_id_and_default_reason)
{
	uint8_t body[RADIANT_ACT_BODY_MAX];
	char name[ACT_NAME_MAX];
	int32_t id;

	zassert_equal(act_kind_command(&act_kind_aero, S("move_to 30 id=12\r\n"), 0x10, 7, body,
				       name, &id), 3);
	zassert_equal(strcmp(name, "move_to"), 0);
	zassert_equal(id, 12);
	zassert_equal(body[2], 0x10, "the default reason fills a reason left out");
	zassert_equal(act_kind_command(&act_kind_aero, S("move_to 30 reason=33"), 0x10, 7, body,
				       name, &id), 3);
	zassert_equal(body[2], 0x21, "reason= wins");
	zassert_equal(id, -1);
	/* a refusal still names the command and its id */
	zassert_true(act_kind_command(&act_kind_aero, S("fly 3 id=9"), ACT_REASON_NONE, 7, body,
				      name, &id) < 0);
	zassert_equal(strcmp(name, "fly"), 0);
	zassert_equal(id, 9);
	/* no kind: the common commands only */
	zassert_equal(act_kind_command(NULL, S("stop"), ACT_REASON_NONE, 7, body, NULL, NULL), 1);
	zassert_true(act_kind_command(NULL, S("set_oscillation 1"), ACT_REASON_NONE, 7, body,
				      NULL, NULL) < 0);
	zassert_true(act_kind_command(NULL, S("set_parameter 16 1"), ACT_REASON_NONE, 7, body,
				      NULL, NULL) < 0, "a kind parameter needs the kind");
}

/* Page 1 against tools/ant_component.py decode_page (page_number and seq
 * left out), on random pages. */
ZTEST(act_kind, test_page1_matches_the_tool)
{
	char json[400];

	for (size_t i = 0u; i < ARRAY_SIZE(page_vectors); i++) {
		int n;

		json[0] = '{';
		n = act_kind_page1_json(page_vectors[i].k, page_vectors[i].page, json + 1,
					sizeof(json) - 2u);
		zassert_true(n > 0);
		json[1 + n] = '}';
		json[2 + n] = '\0';
		zassert_equal(strcmp(json, page_vectors[i].json), 0, "%s\n%s", json,
			      page_vectors[i].json);
	}
}

ZTEST(act_kind, test_records)
{
	struct radiant_act_record r = { .quantity = 1, .value = 1234, .validity = 0 };
	struct act_value v;

	zassert_true(act_record_value(&r, &v));
	zassert_equal(v.field_id, ACT_FIELD_RECORD_0 + 1u);
	zassert_equal(v.field_type, RADIANT_FIELD_SPEED);
	zassert_equal(v.exp, -2);
	zassert_equal(v.raw, 1234);
	r.quantity = 7;
	r.value = (uint16_t)(int16_t)-500; /* -5.00 degC */
	zassert_true(act_record_value(&r, &v));
	zassert_equal(v.raw, 27315 - 500, "in K, 0.01");
	r.quantity = 13;
	r.value = 3000; /* 300.0 degC */
	zassert_true(act_record_value(&r, &v));
	zassert_equal(v.raw, 30000 + 27315);
	r.validity = 2; /* stale */
	zassert_false(act_record_value(&r, &v));
	r.validity = 1;
	r.quantity = 3; /* lean angle: no decimal unit */
	zassert_false(act_record_value(&r, &v));
	r.quantity = 16; /* past 15: MQTT only */
	zassert_false(act_record_value(&r, &v));
}

/* ── Coordinator ────────────────────────────────────────────────────────── */

static struct act_coord coord;

static struct {
	int sends;
	uint64_t uuid[8];
	uint32_t tag[8];
	uint8_t body0[8];
	uint64_t missing;     /* this member is not there */
	uint64_t busy;        /* this member's queue is full ... */
	int busy_left;        /* ... for this many sends */
	uint64_t sync;        /* this member answers inside the send */
	int outcomes_in_send; /* outcomes reported while a send ran */
	bool in_send;
	int outcomes;
	bool final;
	uint8_t state;
	uint8_t reason;
} co;

static int co_send(void *user, uint64_t uuid, const uint8_t *body, size_t len, uint32_t tag)
{
	(void)user;
	(void)len;
	if (uuid == co.missing) {
		return -ENOTCONN;
	}
	if (uuid == co.busy && co.busy_left > 0) {
		co.busy_left--;
		return -EBUSY;
	}
	co.uuid[co.sends] = uuid;
	co.tag[co.sends] = tag;
	co.body0[co.sends] = body[0];
	co.sends++;
	if (uuid == co.sync) {
		co.in_send = true;
		(void)act_coord_member_result(&coord, tag, RADIANT_ACT_COMPLETED, 0);
		co.in_send = false;
	}
	return 0;
}

static void co_outcome(void *user, uint8_t group, const struct act_coord_group *g, bool final)
{
	(void)user;
	(void)group;
	co.outcomes++;
	co.outcomes_in_send += co.in_send ? 1 : 0;
	co.final = final;
	co.state = g->state;
	co.reason = g->reason;
}

static const uint64_t U[3] = { 0x1111u, 0x2222u, 0x3333u };

static void co_before(void *f)
{
	static const struct act_coord_io io = { .send = co_send, .outcome = co_outcome };

	(void)f;
	memset(&co, 0, sizeof(co));
	act_coord_init(&coord, &io);
	zassert_ok(act_coord_set_members(&coord, 0, U, 3));
}

ZTEST_SUITE(act_coord, NULL, NULL, co_before, NULL, NULL);

ZTEST(act_coord, test_aggregate_rule)
{
	uint8_t st;
	uint8_t rs;

	/* a pending member keeps the group pending (2.11: "rear waiting for speed") */
	act_coord_aggregate((const uint8_t[]){ 3, 1 }, (const uint8_t[]){ 0, 19 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_PENDING);
	zassert_equal(rs, RADIANT_ACT_R_WAIT_WHEEL_SPEED);
	act_coord_aggregate((const uint8_t[]){ 2, 0 }, (const uint8_t[]){ 0, 0 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_ACCEPTED, "the least advanced");
	act_coord_aggregate((const uint8_t[]){ 3, 3 }, (const uint8_t[]){ 0, 2 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_COMPLETED);
	act_coord_aggregate((const uint8_t[]){ 3, 9 }, (const uint8_t[]){ 0, 9 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_PARTIAL);
	act_coord_aggregate((const uint8_t[]){ 7, 7 }, (const uint8_t[]){ 26, 26 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_BLOCKED, "the shared state");
	zassert_equal(rs, RADIANT_ACT_R_LOCKED, "and the shared reason");
	act_coord_aggregate((const uint8_t[]){ 7, 7 }, (const uint8_t[]){ 26, 5 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_BLOCKED);
	zassert_equal(rs, RADIANT_ACT_R_NONE);
	act_coord_aggregate((const uint8_t[]){ 7, 8 }, (const uint8_t[]){ 0, 0 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_FAILED, "terminal states that differ");
}

ZTEST(act_coord, test_members_validated)
{
	const uint64_t dup[2] = { 5, 5 };
	const uint64_t zero[1] = { 0 };

	zassert_equal(act_coord_set_members(&coord, 0, dup, 2), -EINVAL);
	zassert_equal(act_coord_set_members(&coord, 0, zero, 1), -EINVAL);
	zassert_equal(act_coord_set_members(&coord, ACT_COORD_GROUPS, U, 1), -EINVAL);
	zassert_equal(act_coord_member_index(&coord, 0, 0x2222u), 1);
	zassert_equal(act_coord_member_index(&coord, 0, 0x9999u), -1);
	zassert_equal(act_coord_apply(&coord, 0, 0), -ENOENT, "undefined preset");
}

ZTEST(act_coord, test_preset_partial_and_member_missing)
{
	const uint8_t firm[3] = { 0x29, 2, 0x10 };
	const uint8_t up[3] = { 0x29, 1, 0x10 };
	char json[512];

	zassert_ok(act_coord_set_preset(&coord, 0, 1, 0, firm, 3));
	zassert_ok(act_coord_set_preset(&coord, 0, 1, 2, up, 3));
	co.missing = 0x3333u;
	zassert_ok(act_coord_apply(&coord, 0, 1));
	zassert_equal(co.sends, 1, "member 1 has no part, member 2 is not there");
	zassert_equal(coord.g[0].m[2].reason, RADIANT_ACT_R_MEMBER_MISSING);
	zassert_false(co.final);
	zassert_equal(act_coord_apply(&coord, 0, 1), -EBUSY);
	zassert_true(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_EXECUTING, 0));
	zassert_equal(co.state, RADIANT_ACT_EXECUTING);
	zassert_true(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_COMPLETED, 0));
	zassert_true(co.final);
	zassert_equal(co.state, RADIANT_ACT_PARTIAL, "completed over a missing member is partial");
	zassert_true(act_coord_outcome_json(0, &coord.g[0], true, json, sizeof(json)) > 0);
	zassert_not_null(strstr(json, "\"state\":\"partial\""), "%s", json);
	zassert_not_null(strstr(json, "\"reason\":\"member_missing\""), "%s", json);
	zassert_not_null(strstr(json, "\"op\":\"preset 1\""), "%s", json);
	zassert_is_null(strstr(json, "0000000000002222"), "member 1 took no part: %s", json);
	/* a late answer of the finished operation is ignored */
	zassert_false(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_FAILED, 7));
}

ZTEST(act_coord, test_no_answer_is_member_missing)
{
	const uint8_t stop[2] = { 0x05, 0x00 };

	zassert_ok(act_coord_do(&coord, 0, stop, 2));
	zassert_equal(co.sends, 3);
	for (int i = 0; i < 3; i++) {
		zassert_equal(co.body0[i], 0x05);
	}
	zassert_true(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_COMPLETED, 3));
	zassert_true(act_coord_member_result(&coord, co.tag[1], RADIANT_ACT_COMPLETED, 0));
	zassert_false(co.final);
	zassert_true(act_coord_member_result(&coord, co.tag[2], RADIANT_ACT_STATE_NONE,
					     RADIANT_ACT_R_TIMEOUT));
	zassert_true(co.final);
	zassert_equal(co.state, RADIANT_ACT_PARTIAL, "never completed over a silent member");
	zassert_equal(coord.g[0].m[2].state, RADIANT_ACT_FAILED);
	zassert_equal(coord.g[0].m[2].reason, RADIANT_ACT_R_MEMBER_MISSING);
}

/* 2.11: a member sent its command and never answered is *unknown* itself
 * (it may have run), *failed: member missing* for the group; one never sent
 * is *member missing*. */
ZTEST(act_coord, test_silent_member_unknown_unsent_missing)
{
	const uint8_t stop[2] = { 0x05, 0x00 };
	char json[512];

	zassert_ok(act_coord_do(&coord, 0, stop, 2));
	zassert_true(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_COMPLETED, 0));
	zassert_true(act_coord_member_result(&coord, co.tag[1], RADIANT_ACT_STATE_NONE,
					     RADIANT_ACT_R_TIMEOUT));
	zassert_true(act_coord_member_result(&coord, co.tag[2], RADIANT_ACT_STATE_NONE,
					     RADIANT_ACT_R_NONE));
	zassert_true(co.final);
	zassert_equal(co.state, RADIANT_ACT_PARTIAL);
	zassert_true(coord.g[0].m[1].unknown);
	zassert_false(coord.g[0].m[2].unknown);
	zassert_true(act_coord_outcome_json(0, &coord.g[0], true, json, sizeof(json)) > 0);
	zassert_not_null(strstr(json, "{\"uuid\":\"0000000000002222\",\"state\":\"unknown\","
				      "\"reason\":\"timeout\"}"), "%s", json);
	zassert_not_null(strstr(json, "{\"uuid\":\"0000000000003333\",\"state\":\"failed\","
				      "\"reason\":\"member_missing\"}"), "%s", json);
}

/* Owner ruling 19: a full command queue is tried again at the next tick;
 * still full, the member ends *failed: busy*, not *member missing*. */
ZTEST(act_coord, test_busy_member_retried_then_busy)
{
	const uint8_t stop[2] = { 0x05, 0x00 };

	co.busy = 0x2222u;
	co.busy_left = 2;
	zassert_ok(act_coord_do(&coord, 0, stop, 2));
	zassert_equal(co.sends, 2, "members 0 and 2 sent, 1 waits");
	zassert_false(coord.g[0].m[1].done);
	act_coord_tick(&coord);
	zassert_true(coord.g[0].m[1].done);
	zassert_equal(coord.g[0].m[1].state, RADIANT_ACT_FAILED);
	zassert_equal(coord.g[0].m[1].reason, RADIANT_ACT_R_BUSY);
	zassert_true(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_COMPLETED, 0));
	zassert_true(act_coord_member_result(&coord, co.tag[1], RADIANT_ACT_COMPLETED, 0));
	zassert_true(co.final);
	zassert_equal(co.state, RADIANT_ACT_PARTIAL);
}

ZTEST(act_coord, test_busy_member_retried_sent)
{
	const uint8_t stop[2] = { 0x05, 0x00 };

	co.busy = 0x2222u;
	co.busy_left = 1;
	zassert_ok(act_coord_do(&coord, 0, stop, 2));
	zassert_equal(co.sends, 2);
	act_coord_tick(&coord);
	zassert_equal(co.sends, 3, "sent at the next tick");
	zassert_equal(co.uuid[2], 0x2222u);
	act_coord_tick(&coord);
	zassert_equal(co.sends, 3, "once");
	for (int i = 0; i < 3; i++) {
		zassert_true(act_coord_member_result(&coord, co.tag[i], RADIANT_ACT_COMPLETED, 0));
	}
	zassert_true(co.final);
	zassert_equal(co.state, RADIANT_ACT_COMPLETED);
}

/* A member whose kind has no such word takes part and fails at once: the
 * group never reads completed over it (review 5). */
ZTEST(act_coord, test_unfit_member_fails_not_left_out)
{
	struct act_coord_body b[ACT_COORD_MEMBERS];

	memset(b, 0, sizeof(b));
	b[0].len = 2;
	b[0].body[0] = 0x05;
	b[1].fail = RADIANT_ACT_R_NOT_SUPPORTED;
	b[2].len = 2;
	b[2].body[0] = 0x05;
	zassert_ok(act_coord_do_each(&coord, 0, b));
	zassert_equal(co.sends, 2);
	zassert_true(coord.g[0].m[1].involved);
	zassert_equal(coord.g[0].m[1].reason, RADIANT_ACT_R_NOT_SUPPORTED);
	zassert_true(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_COMPLETED, 0));
	zassert_true(act_coord_member_result(&coord, co.tag[1], RADIANT_ACT_COMPLETED, 0));
	zassert_true(co.final);
	zassert_equal(co.state, RADIANT_ACT_PARTIAL);
}

/* A result inside io.send: kept, the outcome reported once all are sent,
 * and the members after it are still sent. */
ZTEST(act_coord, test_result_inside_send)
{
	const uint8_t stop[2] = { 0x05, 0x00 };

	co.sync = 0x1111u;
	zassert_ok(act_coord_do(&coord, 0, stop, 2));
	zassert_equal(co.sends, 3, "every member sent");
	zassert_equal(co.outcomes_in_send, 0, "no outcome while sending");
	zassert_equal(co.outcomes, 1);
	zassert_equal(coord.g[0].m[0].state, RADIANT_ACT_COMPLETED);
	zassert_false(co.final);
}

ZTEST(act_coord, test_all_missing_fails)
{
	const uint8_t stop[2] = { 0x05, 0x00 };
	const uint64_t one[1] = { 0x4444u };

	zassert_ok(act_coord_set_members(&coord, 1, one, 1));
	co.missing = 0x4444u;
	zassert_ok(act_coord_do(&coord, 1, stop, 2));
	zassert_true(co.final);
	zassert_equal(co.state, RADIANT_ACT_FAILED);
	zassert_equal(co.reason, RADIANT_ACT_R_MEMBER_MISSING);
	zassert_false(coord.g[1].running);
}

/* ── Relay ──────────────────────────────────────────────────────────────── */

ZTEST_SUITE(act_relay, NULL, NULL, NULL, NULL, NULL);

ZTEST(act_relay, test_any_brake_lights_and_refresh)
{
	struct act_relay r;
	int64_t t = 1000;

	act_relay_init(&r);
	act_relay_brake(&r, 1, t, 0, 0);
	act_relay_brake(&r, 2, t, 0, 0);
	zassert_equal(act_relay_tick(&r, t), ACT_RELAY_NONE, "nothing applied");
	act_relay_brake(&r, 1, t, 1, 0);
	zassert_equal(act_relay_tick(&r, t), ACT_RELAY_FORCE, "rule 2: any brake");
	zassert_equal(act_relay_tick(&r, t + 100), ACT_RELAY_NONE);
	/* the rear applied too, the front released: still lit */
	act_relay_brake(&r, 2, t + 100, 1, 0);
	act_relay_brake(&r, 1, t + 150, 0, 0);
	zassert_equal(act_relay_tick(&r, t + 200), ACT_RELAY_NONE, "one released, one applied");
	/* rule 3: again before 1 s while applied (the brake keeps reporting) */
	for (int64_t s = t + 200; s <= t + 2000; s += 100) {
		act_relay_brake(&r, 2, s, 1, 0);
		if (act_relay_tick(&r, s) == ACT_RELAY_FORCE) {
			zassert_true(s - r.last_force < 1000);
		}
	}
	zassert_true(r.forces >= 3, "refreshed (%u)", r.forces);
	zassert_true(t + 2000 - r.last_force < 1000);
}

ZTEST(act_relay, test_release_cancels_three_times)
{
	struct act_relay r;
	int64_t t = 0;
	int cancels = 0;

	act_relay_init(&r);
	act_relay_brake(&r, 1, t, 1, 0);
	zassert_equal(act_relay_tick(&r, t), ACT_RELAY_FORCE);
	act_relay_brake(&r, 1, t + 100, 0, 0);
	for (int64_t s = t + 100; s < t + 3000; s += 50) {
		if (act_relay_tick(&r, s) == ACT_RELAY_CANCEL) {
			cancels++;
		}
	}
	zassert_equal(cancels, 3, "rule 4: cancel three times");
	zassert_false(act_relay_busy(&r));
}

ZTEST(act_relay, test_silence_clears)
{
	struct act_relay r;
	int64_t t = 0;
	int cancels = 0;
	int64_t first_cancel = -1;
	bool forced_late = false;

	act_relay_init(&r);
	/* declared refresh 100 ms, under the 250 ms floor (review 10): silent
	 * for 3 x 250 ms clears it */
	act_relay_brake(&r, 1, t, 1, 100);
	zassert_equal(r.b[0].refresh_ms, ACT_RELAY_MIN_REFRESH_MS);
	zassert_equal(act_relay_tick(&r, t), ACT_RELAY_FORCE);
	for (int64_t s = 50; s < 2000; s += 50) {
		enum act_relay_action a = act_relay_tick(&r, s);

		if (a == ACT_RELAY_CANCEL) {
			cancels++;
			if (first_cancel < 0) {
				first_cancel = s;
			}
		}
		if (a == ACT_RELAY_FORCE) {
			forced_late = true;
		}
	}
	zassert_equal(cancels, 3);
	zassert_equal(first_cancel, 750, "3 intervals of the floor (%d)", (int)first_cancel);
	zassert_false(forced_late, "a silent brake is not refreshed");
	zassert_false(act_relay_applied(&r, 2000));
}

ZTEST(act_relay, test_reapplied_during_cancels)
{
	struct act_relay r;

	act_relay_init(&r);
	act_relay_brake(&r, 1, 0, 1, 0);
	zassert_equal(act_relay_tick(&r, 0), ACT_RELAY_FORCE);
	act_relay_brake(&r, 1, 100, 0, 0);
	zassert_equal(act_relay_tick(&r, 100), ACT_RELAY_CANCEL);
	act_relay_brake(&r, 1, 150, 1, 0);
	zassert_equal(act_relay_tick(&r, 150), ACT_RELAY_FORCE, "applied again: force at once");
	zassert_equal(r.cancels_left, 0, "the cancels stop");
	act_relay_forget(&r, 1);
	zassert_false(act_relay_applied(&r, 160), "an unpaired brake no longer counts");
}

/* Owner ruling 9: a page 1 with neither demand nor engagement available
 * holds the brake's last state (no cancel, the force refreshed), until it
 * has been silent for 3 of its declared refresh intervals; then cancel. */
ZTEST(act_relay, test_not_available_holds_then_silence_cancels)
{
	struct act_relay r;
	int64_t first_cancel = -1;
	int forces = 0;

	act_relay_init(&r);
	zassert_true(act_relay_brake(&r, 1, 0, 1, 250));
	zassert_equal(act_relay_tick(&r, 0), ACT_RELAY_FORCE);
	for (int64_t s = 50; s < 3000; s += 50) {
		enum act_relay_action a;

		zassert_true(act_relay_brake(&r, 1, s, -1, 250), "n/a, every 50 ms");
		a = act_relay_tick(&r, s);
		if (a == ACT_RELAY_CANCEL && first_cancel < 0) {
			first_cancel = s;
		}
		forces += a == ACT_RELAY_FORCE ? 1 : 0;
	}
	zassert_equal(first_cancel, 750, "held for 3 x 250 ms, then cancelled (%d)",
		      (int)first_cancel);
	zassert_equal(forces, 0, "no new force inside the hold");
	zassert_false(act_relay_busy(&r));

	/* released before the n/a pages: stays unlit, nothing sent */
	act_relay_init(&r);
	zassert_true(act_relay_brake(&r, 1, 0, 0, 0));
	for (int64_t s = 0; s < 2000; s += 50) {
		zassert_true(act_relay_brake(&r, 1, s, -1, 0));
		zassert_equal(act_relay_tick(&r, s), ACT_RELAY_NONE);
	}
}

/* Review 10, end to end: a lever-switch brake (radiant_act_brake.c) on its
 * 8 Hz channel, every message heard, through act_kind_brake and the relay
 * with the interval it declares. A press, a release and a held second
 * press (the reviewer's probe: the event and summary pages after the
 * release used to starve page 1 past 3 x 100 ms) never cancel while the
 * lever is down; silence then cancels within 3 intervals. */
ZTEST(act_relay, test_brake_held_is_not_cancelled)
{
	static struct radiant_act_core core;
	static struct radiant_act_brake b;
	static const struct radiant_act_io io = { .random = tire_random };
	struct radiant_act_config cfg;
	struct radiant_act_tx tx;
	struct act_relay r;
	uint8_t page[8];
	uint16_t refresh = 0u;
	int64_t now = 1000;
	int64_t heard = -1;
	int64_t cancel_at = -1;
	int cancels_held = 0;

	zassert_ok(radiant_act_brake_init(&b, false, RADIANT_ACT_BRAKE_DEMAND_SWITCH,
					  RADIANT_ACT_BRAKE_SRC_NONE, RADIANT_ACT_BRAKE_SRC_NONE, 0));
	radiant_act_config_defaults(&cfg, RADIANT_ACT_KIND_BRAKE);
	radiant_act_brake_configure(&b, &cfg);
	zassert_ok(radiant_act_core_init(&core, &cfg, &radiant_act_brake_ops, &b, &io, now));
	for (uint8_t i = 0u; radiant_act_declaration(&core, i, page) && refresh == 0u; i++) {
		refresh = act_relay_refresh_of(page);
	}
	zassert_equal(refresh, 250u, "an interval 2 messages of 8 Hz meet");
	act_relay_init(&r);
	for (int i = 0; i < 260; i++, now += 125) {
		radiant_act_advance(&core, now);
		if (i == 0 || i == 6) {
			radiant_act_brake_lever(&core, now, true, -1);
		}
		if (i == 3 || i == 200) {
			radiant_act_brake_lever(&core, now, false, -1);
		}
		radiant_act_radiant_message(&core, now, &tx);
		/* from message 180 the brake is lost (out of range): nothing heard */
		if (i < 180 && tx.packets[0][0] == RADIANT_ACT_PAGE_STATE) {
			act_relay_brake(&r, 0u, now, act_kind_brake.applied(tx.packets[0]), refresh);
			heard = now;
		}
		if (act_relay_tick(&r, now) == ACT_RELAY_CANCEL) {
			if (i > 6 && i < 180) {
				cancels_held++;
			}
			if (i >= 180 && cancel_at < 0) {
				cancel_at = now;
			}
		}
	}
	zassert_equal(cancels_held, 0, "no cancel while the lever is down");
	zassert_true(cancel_at > heard, "silence cancels");
	zassert_true(cancel_at - heard <= 3 * 250 + 125, "within 3 intervals (%d ms)",
		     (int)(cancel_at - heard));
}

ZTEST(act_relay, test_declared_refresh_and_fifth_brake)
{
	struct act_relay r;
	struct radiant_act_brake_sources src = {
		.demand = 1, .engagement = 0xFD, .effort = 0xFD, .refresh_10ms = 10,
	};
	uint8_t page[8];

	radiant_act_brake_decl16_encode(&src, page);
	zassert_equal(act_relay_refresh_of(page), 100u, "10 x 10 ms");
	src.refresh_10ms = 0xFF;
	radiant_act_brake_decl16_encode(&src, page);
	zassert_equal(act_relay_refresh_of(page), 0u, "none declared");
	page[1] = 17u;
	zassert_equal(act_relay_refresh_of(page), 0u, "another declaration");

	act_relay_init(&r);
	for (uint32_t id = 1; id <= ACT_RELAY_BRAKES; id++) {
		zassert_true(act_relay_brake(&r, id, 0, 0, 0));
	}
	zassert_false(act_relay_brake(&r, 99, 0, 1, 0), "a fifth brake has no slot");
	zassert_false(act_relay_applied(&r, 0));
	zassert_equal(r.b[0].refresh_ms, ACT_RELAY_DEFAULT_REFRESH_MS);
}

/* light_ctrl_brake() reached no light (all busy): force again soon, and a
 * cancel up to ACT_RELAY_CANCELS more times. */
ZTEST(act_relay, test_missed_commands_go_again)
{
	struct act_relay r;
	int cancels = 0;
	bool again = false;

	act_relay_init(&r);
	act_relay_brake(&r, 1, 0, 1, 0);
	zassert_equal(act_relay_tick(&r, 0), ACT_RELAY_FORCE);
	act_relay_missed(&r, 0, ACT_RELAY_FORCE);
	for (int64_t s = 50; s <= ACT_RELAY_CANCEL_GAP_MS; s += 50) {
		act_relay_brake(&r, 1, s, 1, 0);
		if (act_relay_tick(&r, s) == ACT_RELAY_FORCE) {
			again = true;
		}
	}
	zassert_true(again, "forced again after the gap, not a whole refresh later");
	act_relay_brake(&r, 1, 300, 0, 0);
	for (int64_t s = 300; s < 5000; s += 50) {
		if (act_relay_tick(&r, s) == ACT_RELAY_CANCEL) {
			cancels++;
			act_relay_missed(&r, s, ACT_RELAY_CANCEL);
		}
	}
	zassert_equal(cancels, 2 * ACT_RELAY_CANCELS, "three, and three again (%d)", cancels);
	zassert_false(act_relay_busy(&r));
}

/* ── MQTT text ──────────────────────────────────────────────────────────── */

ZTEST_SUITE(act_text, NULL, NULL, NULL, NULL, NULL);

ZTEST(act_text, test_topics)
{
	uint64_t uuid;
	uint8_t g;

	zassert_ok(act_text_topic_component(S("radiant/br0/0123456789abcdef/act/set"), "br0",
					    &uuid));
	zassert_equal(uuid, 0x0123456789abcdefull);
	zassert_equal(act_text_topic_component(S("radiant/br0/0123456789abcdef/light/set"),
					       "br0", &uuid), -EINVAL);
	zassert_equal(act_text_topic_component(S("radiant/br0/0123456789abcdef/act/state"),
					       "br0", &uuid), -EINVAL);
	zassert_equal(act_text_topic_component(S("radiant/br1/0123456789abcdef/act/set"),
					       "br0", &uuid), -EINVAL);
	zassert_equal(act_text_topic_component(S("radiant/br0/0123456789ABCDEF/act/set"),
					       "br0", &uuid), -EINVAL);
	zassert_ok(act_text_topic_group(S("radiant/br0/act/group/1/set"), "br0", &g));
	zassert_equal(g, 1);
	zassert_equal(act_text_topic_group(S("radiant/br0/act/group/9/set"), "br0", &g),
		      -EINVAL, "past ACT_COORD_GROUPS");
	zassert_equal(act_text_topic_group(S("radiant/br0/act/group/12/set"), "br0", &g),
		      -EINVAL);
}

ZTEST(act_text, test_component_payloads)
{
	struct act_text_req r;

	zassert_ok(act_text_component(S("pair"), &act_kind_fan, 0, &r));
	zassert_equal(r.op, ACT_TEXT_PAIR);
	zassert_equal(r.role, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_ok(act_text_component(S("pair coordinator\n"), NULL, 0, &r));
	zassert_equal(r.role, RADIANT_ACT_ROLE_COORDINATOR);
	zassert_equal(act_text_component(S("pair observer"), NULL, 0, &r), -EINVAL);
	zassert_ok(act_text_component(S("forget"), NULL, 0, &r));
	zassert_equal(r.op, ACT_TEXT_FORGET);
	zassert_equal(r.id, -1, "no id=");
	/* the dongle's own verbs take id= as a command does (bench: "pair
	 * id=962" was refused, and the pairing's results never carry it) */
	zassert_ok(act_text_component(S("pair id=962"), &act_kind_fan, 0, &r));
	zassert_equal(r.op, ACT_TEXT_PAIR);
	zassert_equal(r.role, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_equal(r.id, 962);
	zassert_ok(act_text_component(S("pair id=7 coordinator"), NULL, 0, &r));
	zassert_equal(r.role, RADIANT_ACT_ROLE_COORDINATOR);
	zassert_equal(r.id, 7);
	zassert_ok(act_text_component(S("pair head_unit id=65535"), NULL, 0, &r));
	zassert_equal(r.role, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_equal(r.id, 65535);
	zassert_equal(act_text_component(S("pair observer id=9"), NULL, 0, &r), -EINVAL);
	zassert_equal(r.id, 9, "a refused pair still carries its id");
	zassert_equal(act_text_component(S("pair id=65536"), NULL, 0, &r), -EINVAL);
	zassert_equal(act_text_component(S("pair id="), NULL, 0, &r), -EINVAL);
	zassert_equal(act_text_component(S("pair id=1 id=2"), NULL, 0, &r), -EINVAL);
	zassert_equal(act_text_component(S("pair coordinator head_unit"), NULL, 0, &r),
		      -EINVAL);
	zassert_ok(act_text_component(S("forget id=12\n"), NULL, 0, &r));
	zassert_equal(r.op, ACT_TEXT_FORGET);
	zassert_equal(r.id, 12);
	zassert_equal(act_text_component(S("forget now"), NULL, 0, &r), -EINVAL);
	zassert_ok(act_text_component(S("move_to 30 id=4"), &act_kind_fan, 5, &r));
	zassert_equal(r.op, ACT_TEXT_COMMAND);
	zassert_equal(r.len, 2, "no reason: left out");
	zassert_equal(r.body[0], RADIANT_ACT_OP_MOVE_TO);
	zassert_equal(r.body[2], 0xFF);
	zassert_equal(strcmp(r.name, "move_to"), 0);
	zassert_equal(r.id, 4);
	zassert_equal(act_text_component(S("set_oscillation 1 id=5"), &act_kind_tire, 0, &r),
		      -EINVAL);
	zassert_equal(strcmp(r.name, "set_oscillation"), 0, "named for the refusal");
	zassert_equal(r.id, 5);
}

static const struct act_kind *kind_of(void *user, uint64_t uuid)
{
	(void)user;
	return uuid == 0x0000000000000001ull ? &act_kind_suspension
	       : uuid == 0x0000000000000002ull ? &act_kind_dropper
					      : NULL;
}

ZTEST(act_text, test_group_payloads)
{
	struct act_text_req r;
	struct act_coord_group g;
	static const char preset[] = "preset 2 0000000000000001=set_position 3; "
				     "0000000000000002=release 1 30";

	zassert_ok(act_text_group(S("members 0000000000000001 0000000000000002"), NULL, kind_of,
				  NULL, 0, &r));
	zassert_equal(r.op, ACT_TEXT_MEMBERS);
	zassert_equal(r.n, 2);
	zassert_equal(r.uuids[1], 2u);
	zassert_equal(act_text_group(S("members 01"), NULL, kind_of, NULL, 0, &r), -EINVAL);

	memset(&g, 0, sizeof(g));
	g.used = true;
	g.n = 2;
	g.m[0].uuid = 1;
	g.m[1].uuid = 2;
	zassert_ok(act_text_group(preset, sizeof(preset) - 1u, &g, kind_of, NULL, 0, &r));
	zassert_equal(r.op, ACT_TEXT_PRESET);
	zassert_equal(r.preset, 2);
	zassert_equal(r.bodies[0].len, 3);
	zassert_equal(r.bodies[0].body[0], RADIANT_ACT_OP_SET_POSITION);
	zassert_equal(r.bodies[0].body[1], 3);
	zassert_equal(r.bodies[0].body[2], ACT_REASON_PRESET, "a preset's command reason");
	zassert_equal(r.bodies[1].body[0], RADIANT_ACT_DROPPER_OP_RELEASE);
	zassert_equal(r.bodies[1].body[4], ACT_REASON_PRESET);
	zassert_equal(act_text_group(S("preset 2 0000000000000009=stop"), &g, kind_of, NULL, 0,
				     &r), -EINVAL, "not a member");
	zassert_equal(act_text_group(S("preset 2 0000000000000001=release 1 30"), &g, kind_of,
				     NULL, 0, &r), -EINVAL, "the dropper's command on a suspension");

	zassert_ok(act_text_group(S("apply 3"), &g, kind_of, NULL, 0, &r));
	zassert_equal(r.preset, 3);
	zassert_ok(act_text_group(S("do release 1 30"), &g, kind_of, NULL, 0, &r));
	zassert_equal(r.op, ACT_TEXT_DO);
	zassert_equal(r.bodies[0].len, 0, "the suspension cannot take it");
	zassert_equal(r.bodies[0].fail, RADIANT_ACT_R_NOT_SUPPORTED, "and fails, not left out");
	zassert_equal(r.bodies[1].len, 4, "the dropper takes it");
	zassert_equal(r.bodies[1].fail, 0);
	zassert_ok(act_text_group(S("do lock reason=0"), &g, kind_of, NULL, 0, &r));
	zassert_equal(r.n, 2);
	zassert_equal(r.bodies[0].body[1], 0x00);
	zassert_equal(act_text_group(S("do fly"), &g, kind_of, NULL, 0, &r), -EINVAL);
}

/* tools/example_aero_automation.py parse_result: words 0-2, then id=. */
ZTEST(act_text, test_results)
{
	char out[80];

	zassert_true(act_text_result("move_to", RADIANT_ACT_COMPLETED, 0, NULL, 4, out,
				     sizeof(out)) > 0);
	zassert_equal(strcmp(out, "move_to completed 0 id=4"), 0, "%s", out);
	zassert_true(act_text_result("move_to", RADIANT_ACT_FAILED, RADIANT_ACT_R_RESTART, NULL,
				     -1, out, sizeof(out)) > 0);
	zassert_equal(strcmp(out, "move_to failed 10"), 0, "%s", out);
	zassert_true(act_text_result("trim", RADIANT_ACT_PARTIAL, 3, NULL, 2, out,
				     sizeof(out)) > 0);
	zassert_equal(strcmp(out, "trim partial 3 id=2"), 0, "%s", out);
	zassert_true(act_text_result("stop", RADIANT_ACT_STATE_NONE, RADIANT_ACT_R_TIMEOUT, NULL,
				     6, out, sizeof(out)) > 0);
	zassert_equal(strcmp(out, "stop unknown 0 id=6"), 0, "sent, never answered: %s", out);
	zassert_true(act_text_result("stop", RADIANT_ACT_STATE_NONE, RADIANT_ACT_R_NONE, NULL, 6,
				     out, sizeof(out)) > 0);
	zassert_equal(strcmp(out, "stop lost 0 id=6"), 0, "never sent: %s", out);
	zassert_true(act_text_result("fly", 0, 9, "refused", 7, out, sizeof(out)) > 0);
	zassert_equal(strcmp(out, "fly refused 0 id=7"), 0, "%s", out);
	zassert_true(act_text_result("", 0, 0, "refused", -1, out, sizeof(out)) > 0);
	zassert_equal(strcmp(out, "? refused 0"), 0, "an empty payload: %s", out);
	zassert_equal(act_text_result("move_to", 3, 0, NULL, 4, out, 10), -1);
}

/* A refused group command gets a result line on the group's topic. */
/* act_ctrl.c's page path for one channel: a burst packet heard, or a
 * broadcast that reaches the state document unless it is the repeat. */
static void rx_burst(struct act_repeat *r, uint8_t seq, const uint8_t pkt[8])
{
	act_repeat_burst(r, seq, pkt);
}

static void rx_page(struct act_repeat *r, struct act_view *v, int64_t now,
		    const uint8_t page[8])
{
	if (!act_repeat_drop(r, page)) {
		act_view_hear(v, now, page);
	}
}

/* Bench 2026-12-21 (B5 s1e, +840.7 s): one act/state with "mode":8,
 * "requested":116, "speed":10, "oscillating":1 between two of 100/100. The
 * fan's slot after a tagged answer repeats the answer's tag packet as a
 * broadcast (the master's last-packet repeat), and this tag began 0x01. */
ZTEST(act_text, test_view_tag_repeat_is_no_page1)
{
	struct act_view v;
	struct act_repeat r = { 0 };
	struct radiant_act_fan_page1 p = { .requested = 100, .speed = 100, .basis = 2,
					   .last_state = 3 };
	/* a tagged answer: page 49 subpage 1, and its tag */
	static const uint8_t answer[8] = { 0x31, 0x01, 0xFF, 0xFF, 0x1E, 0x00, 0x02, 0xFF };
	static const uint8_t tag[8] = { 0x01, 0x80, 0x74, 0x0A, 0xC0, 0x03, 0x02, 0x5A };
	uint8_t page[8];
	char out[700];

	act_view_init(&v, &act_kind_fan);
	radiant_act_fan_page1_encode(&p, page);
	rx_page(&r, &v, 1000, page);
	zassert_true(v.have1);
	rx_burst(&r, 0u, answer);
	rx_burst(&r, 1u, tag);
	/* the next slot: the repeat, not a page 1 */
	rx_page(&r, &v, 1250, tag);
	zassert_mem_equal(v.page1, page, 8, "the tag was taken as page 1");
	zassert_equal(v.heard1, 1000, "the tag was heard as page 1");
	zassert_true(act_view_json(&v, 1300, 14206, "ready", RADIANT_ACT_ROLE_HEAD_UNIT, out,
				   sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"requested\":100,\"speed\":100,"), "%s", out);
	/* the fan's own page 1 next: heard as ever */
	rx_page(&r, &v, 1500, page);
	zassert_equal(v.heard1, 1500);
}

/* What is and is not the repeat: only a packet past a burst's first, only
 * until another broadcast; the same repeat on several slots (a host slow to
 * write) is dropped each time. */
ZTEST(act_text, test_repeat_rule)
{
	struct act_repeat r = { 0 };
	static const uint8_t p0[8] = { 0x21, 0x28, 0x08, 0x00, 0x01, 0xFF, 0xFF, 0xF3 };
	static const uint8_t tag[8] = { 0x30, 0x08, 0x11, 0x22, 0x33, 0x44, 0x01, 0x00 };
	static const uint8_t other[8] = { 0x01, 0x00, 0x64, 0x64, 0x02, 0x03, 0xFF, 0x00 };

	/* nothing heard: nothing dropped */
	zassert_false(act_repeat_drop(&r, tag));
	/* a burst's first packet is a page: its repeat passes */
	act_repeat_burst(&r, 0u, p0);
	zassert_false(act_repeat_drop(&r, p0));
	/* the tag, repeated on two slots: both dropped (a page 48 read from it
	 * would name a session from nowhere) */
	act_repeat_burst(&r, 1u, tag);
	zassert_true(act_repeat_drop(&r, tag));
	zassert_true(act_repeat_drop(&r, tag));
	/* the host wrote: the repeat is over, and the same bytes later pass */
	zassert_false(act_repeat_drop(&r, other));
	zassert_false(act_repeat_drop(&r, tag));
	/* a 3-packet burst: the last packet past the first is the one kept */
	act_repeat_burst(&r, 1u, other);
	act_repeat_burst(&r, 2u, tag);
	zassert_false(act_repeat_drop(&r, other));
	act_repeat_burst(&r, 3u, tag);
	zassert_true(act_repeat_drop(&r, tag));
}

ZTEST(act_text, test_group_refused)
{
	char out[160];

	zassert_true(act_text_group_refused(1, "apply 9", -ENOENT, out, sizeof(out)) > 0);
	zassert_equal(strcmp(out, "{\"group\":1,\"op\":\"apply\",\"state\":\"refused\","
			     "\"reason\":\"undefined\",\"final\":true,\"members\":[]}"),
		      0, "%s", out);
	zassert_true(act_text_group_refused(0, "do\"x", -EBUSY, out, sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"op\":\"do\""), "the word, nothing after: %s", out);
	zassert_not_null(strstr(out, "\"reason\":\"busy\""), "%s", out);
	zassert_true(act_text_group_refused(0, "", -EINVAL, out, sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"op\":\"?\""), "%s", out);
	zassert_not_null(strstr(out, "\"reason\":\"invalid\""), "%s", out);
	zassert_equal(act_text_group_refused(0, "do", -EINVAL, out, 20), -1);
}

/* The CONTRACT's state document: kind, devnum, page1 (decode_page names),
 * age_ms; then the dongle's own members. */
ZTEST(act_text, test_view_json)
{
	struct act_view v;
	struct radiant_act_aero_page1 p = { .position = 30, .requested = 40, .mode = 1,
					    .request_present = true, .last_state = 3 };
	struct radiant_act_p48 d = { .kind = 4, .session_id = 0xABCD, .config_rev = 2 };
	struct radiant_act_record rec = { .quantity = 7, .value = 2150, .validity = 0,
					  .age_ms = 400 };
	uint8_t page[8];
	char out[700];

	act_view_init(&v, &act_kind_aero);
	zassert_true(act_view_json(&v, 0, 0x1234, "pairing", RADIANT_ACT_ROLE_NONE, out,
				   sizeof(out)) > 0);
	zassert_equal(strncmp(out, "{\"kind\":4,\"devnum\":4660,\"link\":\"pairing\"", 40), 0,
		      "no page1 before one is heard: %s", out);
	radiant_act_aero_page1_encode(&p, page);
	act_view_hear(&v, 1000, page);
	zassert_true(v.changed);
	zassert_true(act_view_json(&v, 1200, 0x1234, "ready", RADIANT_ACT_ROLE_HEAD_UNIT, out,
				   sizeof(out)) > 0);
	zassert_false(v.changed);
	zassert_equal(strncmp(out, "{\"kind\":4,\"devnum\":4660,\"page1\":{\"mode\":1,"
			      "\"requested\":40,\"position\":30,", 66), 0, "%s", out);
	zassert_not_null(strstr(out, "\"request_present\":1,\"lock\":0,\"last_state\":3,"
				     "\"decision_reason\":0},\"age_ms\":200,\"link\":\"ready\","
				     "\"role\":2,"), "%s", out);
	/* the same page 1 again is no change; a different one is */
	act_view_hear(&v, 1500, page);
	zassert_false(v.changed);
	p.position = 31;
	radiant_act_aero_page1_encode(&p, page);
	act_view_hear(&v, 1600, page);
	zassert_true(v.changed);
	radiant_act_p48_encode(&d, page);
	act_view_hear(&v, 1600, page);
	radiant_act_record_encode(2, &rec, page);
	act_view_hear(&v, 1600, page);
	zassert_true(act_view_json(&v, 2100, 0x1234, "ready", RADIANT_ACT_ROLE_HEAD_UNIT, out,
				   sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"session\":43981"), "%s", out);
	/* an id past 2^31 is not negative (bench 2026-12-21: -994821725) */
	d.session_id = 0xC4B436E3u;
	radiant_act_p48_encode(&d, page);
	act_view_hear(&v, 2100, page);
	zassert_true(act_view_json(&v, 2100, 0x1234, "ready", RADIANT_ACT_ROLE_HEAD_UNIT, out,
				   sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"session\":3300144867,"), "%s", out);
	zassert_not_null(strstr(out, "\"q\":7,\"value\":2150,\"validity\":\"valid\""), "%s", out);
	zassert_not_null(strstr(out, "\"source\":0,\"age_ms\":900}"),
			 "carried age plus time since: %s", out);
	/* the same record value again is no change */
	act_view_hear(&v, 2200, page);
	zassert_false(v.changed);
	/* not heard again for 10 s: stale */
	zassert_true(act_view_json(&v, 13000, 0x1234, "ready", RADIANT_ACT_ROLE_NONE, out,
				   sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"validity\":\"stale\""), "%s", out);
	zassert_is_null(strstr(out, "\"role\""), "%s", out);
}

/* A terminal result after the newest page 1: the state document waits for
 * a page 1 heard after it (bench 2026-12-21: "move_to 0 completed" on
 * act/result, then a document still "speed":3,"changing":1 from the page 1
 * of the move, age_ms 481). */
ZTEST(act_text, test_view_held_after_terminal_result)
{
	struct act_view v;
	struct radiant_act_fan_page1 p = { .requested = 0, .speed = 3, .changing = true,
					   .request_present = true };
	struct radiant_act_p48 d = { .kind = 8, .session_id = 7 };
	uint8_t page[8];
	char out[700];

	act_view_init(&v, &act_kind_fan);
	radiant_act_fan_page1_encode(&p, page);
	act_view_hear(&v, 1000, page);
	zassert_false(act_view_held(&v, 1000), "no result yet");
	act_view_result(&v, 1480);
	/* the old dongle published this document here, after the result */
	zassert_true(act_view_held(&v, 1481), "page 1 from before the result");
	zassert_true(act_view_json(&v, 1481, 1, "ready", RADIANT_ACT_ROLE_NONE, out,
				   sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"changing\":1"), "%s", out);
	/* page 48 or a record is not the page 1 it waits for */
	radiant_act_p48_encode(&d, page);
	act_view_hear(&v, 1600, page);
	zassert_true(act_view_held(&v, 1600));
	/* the next page 1: the document goes, showing the move's end */
	p.speed = 0;
	p.changing = false;
	p.last_state = RADIANT_ACT_COMPLETED;
	radiant_act_fan_page1_encode(&p, page);
	act_view_hear(&v, 1700, page);
	zassert_false(act_view_held(&v, 1700));
	zassert_true(act_view_json(&v, 1700, 1, "ready", RADIANT_ACT_ROLE_NONE, out,
				   sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"speed\":0"), "%s", out);
	zassert_not_null(strstr(out, "\"changing\":0"), "%s", out);
	/* a page 1 in the same millisecond as the result, heard after it, counts */
	act_view_result(&v, 2000);
	zassert_true(act_view_held(&v, 2000));
	act_view_hear(&v, 2000, page);
	zassert_false(act_view_held(&v, 2000));
}

/* The wait ends after ACT_VIEW_HOLD_MS with no page 1 (age_ms tells); with
 * no page 1 ever heard there is nothing older to hold back. */
ZTEST(act_text, test_view_hold_bounded)
{
	struct act_view v;
	struct radiant_act_fan_page1 p = { .speed = 3, .changing = true };
	uint8_t page[8];

	act_view_init(&v, &act_kind_fan);
	act_view_result(&v, 100);
	zassert_false(act_view_held(&v, 101), "no page 1 heard");
	radiant_act_fan_page1_encode(&p, page);
	act_view_hear(&v, 200, page);
	zassert_false(act_view_held(&v, 201), "page 1 after the result");
	act_view_result(&v, 300);
	zassert_true(act_view_held(&v, 300 + ACT_VIEW_HOLD_MS - 1));
	zassert_false(act_view_held(&v, 300 + ACT_VIEW_HOLD_MS));
	/* a clock read before the result was taken (another thread): held */
	act_view_result(&v, 5000);
	zassert_true(act_view_held(&v, 4990));
}

/* ── A slot's transmit buffers (act_tx.h) ──────────────────────────────────── */

/* A radio that takes `accept` blocks and then refuses, keeping a pointer to
 * every block it holds and a copy of what it was handed, as the burst
 * contract lets it (radiant_ant.h B1). */
struct fake_radio {
	uint8_t accept;
	uint8_t taken;
	uint8_t *held[3];
	uint8_t copy[3][8];
	uint8_t frames;
};

static int fake_burst(void *user, uint8_t *block, uint8_t index)
{
	struct fake_radio *r = user;

	if (r->taken >= r->accept || index > 2u) {
		return -1;
	}
	r->held[index] = block;
	memcpy(r->copy[index], block, 8);
	r->taken++;
	return 0;
}

static int fake_frame(void *user, const uint8_t frame[8])
{
	struct fake_radio *r = user;

	(void)frame;
	r->frames++;
	return 0;
}

static struct fake_radio radio;
static const struct act_tx_io radio_io = { .user = &radio, .burst = fake_burst,
					   .frame = fake_frame };

static void tx_before(void *f)
{
	(void)f;
	memset(&radio, 0, sizeof(radio));
	radio.accept = 3u;
}

ZTEST_SUITE(act_tx, NULL, NULL, tx_before, NULL, NULL);

static void burst_of(uint8_t fill, uint8_t out[24])
{
	for (uint8_t i = 0u; i < 24u; i++) {
		out[i] = (uint8_t)(fill + i);
	}
}

/* The case the review found: the slot is dropped (its binding goes) while
 * the radio still holds burst blocks. The slot must not be reused, nor its
 * blocks rewritten, until the radio hands every block back; the late
 * terminal is not the link's. */
ZTEST(act_tx, test_drop_while_the_radio_holds_blocks)
{
	struct act_tx tx;
	uint8_t a[24];
	uint8_t b[24];

	act_tx_init(&tx);
	burst_of(0x10, a);
	burst_of(0x80, b);
	radio.accept = 2u; /* the third block waits for NEXT_DATA_BLOCK */
	zassert_ok(act_tx_burst(&tx, &radio_io, a));
	zassert_equal(tx.held, 2u);
	zassert_true(act_tx_feeding(&tx));

	zassert_false(act_tx_drop(&tx, 1000), "busy: it drains, not freed at once");
	zassert_false(act_tx_drained(&tx, 1000));
	zassert_equal(act_tx_burst(&tx, &radio_io, b), -EBUSY, "no new burst into held blocks");
	zassert_equal(act_tx_frame(&tx, &radio_io, b), -EBUSY);
	zassert_mem_equal(radio.held[0], radio.copy[0], 8, "block 0 untouched");
	zassert_mem_equal(radio.held[1], radio.copy[1], 8, "block 1 untouched");

	/* block 0 back: the rest of the transfer is still fed, so it ends the
	 * ordinary way */
	act_tx_next_block(&tx);
	radio.accept = 3u;
	act_tx_feed(&tx, &radio_io);
	zassert_equal(radio.taken, 3u);
	zassert_equal(tx.held, 2u);
	act_tx_next_block(&tx);
	zassert_false(act_tx_drained(&tx, 1100), "the last block is the terminal's");
	zassert_false(act_tx_drained(&tx, 1000 + ACT_TX_DRAIN_MS),
		      "never on time alone while a block is held");
	zassert_mem_equal(radio.held[2], radio.copy[2], 8, "block 2 untouched");

	zassert_false(act_tx_terminal(&tx, 1u), "a dropped slot's result is no one's");
	zassert_true(act_tx_drained(&tx, 1200));
	act_tx_init(&tx);
	radio.accept = 6u;
	zassert_ok(act_tx_burst(&tx, &radio_io, b), "reused only now");
}

ZTEST(act_tx, test_drop_idle_is_free_at_once)
{
	struct act_tx tx;
	uint8_t a[24];

	act_tx_init(&tx);
	zassert_true(act_tx_drop(&tx, 0));
	zassert_true(act_tx_drained(&tx, 0));
	burst_of(1, a);
	zassert_ok(act_tx_burst(&tx, &radio_io, a));
	zassert_true(act_tx_terminal(&tx, 0u), "the link's result");
	zassert_true(act_tx_free(&tx), "0 released: every block back (a non-counting backend)");
	zassert_true(act_tx_drop(&tx, 0));
}

/* A terminal lost to a full event queue: the core returns the blocks as
 * NEXT_DATA_BLOCK instead (B4). With every block back the dropped slot is
 * freed after ACT_TX_DRAIN_MS; an acknowledged frame owes its terminal too. */
ZTEST(act_tx, test_lost_terminal_and_frames)
{
	struct act_tx tx;
	uint8_t a[24];
	const uint8_t f[8] = { 32, 1, 2, 3, 4, 5, 6, 7 };

	act_tx_init(&tx);
	burst_of(5, a);
	zassert_ok(act_tx_burst(&tx, &radio_io, a));
	zassert_false(act_tx_drop(&tx, 500));
	act_tx_next_block(&tx);
	act_tx_next_block(&tx);
	act_tx_next_block(&tx);
	zassert_equal(tx.held, 0u);
	zassert_false(act_tx_drained(&tx, 500 + ACT_TX_DRAIN_MS - 1));
	zassert_true(act_tx_drained(&tx, 500 + ACT_TX_DRAIN_MS));

	act_tx_init(&tx);
	zassert_ok(act_tx_frame(&tx, &radio_io, f));
	zassert_equal(radio.frames, 1u);
	zassert_equal(act_tx_frame(&tx, &radio_io, f), -EBUSY, "one at a time");
	zassert_false(act_tx_drop(&tx, 0), "its terminal is still owed on the channel");
	zassert_false(act_tx_terminal(&tx, 0u));
	zassert_true(act_tx_drained(&tx, 1));
	/* a refused first block: the radio holds nothing (B2) */
	act_tx_init(&tx);
	radio.accept = radio.taken;
	zassert_equal(act_tx_burst(&tx, &radio_io, a), -EBUSY);
	zassert_true(act_tx_free(&tx));
}
