/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against radiant_ble_source.h.
 *
 * Covers: for each kind (HR, power, speed/cadence), the samples a BLE
 * notification produces equal - field id, type, flags, exponent and value -
 * those the ANT+ adapter produces for the page an equivalent ANT+ sensor
 * sends, and the values themselves are checked; RR intervals become beats,
 * a strap without RR gets beats from its rate, an over-range rate and a
 * negative power are clamped to the ANT+ range; per-peer state is separate
 * and survives a detach/attach; the BLE row's uuid is derived and stable
 * across a "reboot" (binding table and source pool cleared), and a BLE row
 * never collides with an ANT row of equal ids; slots, forget, and the error
 * returns; a refused attach leaks no row, a reused detached slot releases
 * the old peer's row, and forgetting by identity spares a slot reuser.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_ble_decode.h>
#include <radiant/radiant_ble_source.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_bsc_adapter.h>
#include <radiant/radiant_hr_adapter.h>
#include <radiant/radiant_power_adapter.h>
#include <radiant/radiant_profile_bsc.h>

#define CAP_MAX 64
/* The ANT+ reference path posts on a source no binding uses. */
#define ANT_REF 100u

static struct radiant_sample cap[CAP_MAX];
static uint32_t cap_n;

static void cap_publish(const struct radiant_sample *s)
{
	if (cap_n < CAP_MAX) {
		cap[cap_n++] = *s;
	}
}

RADIANT_SINK_DEFINE(test_ble_source_cap, NULL, cap_publish, NULL);

/* Copies the captured samples of one source, in order, into out. */
static uint32_t take(uint32_t source, struct radiant_sample *out, uint32_t max)
{
	uint32_t n = 0u;

	for (uint32_t i = 0u; i < cap_n && n < max; i++) {
		if (cap[i].source == source) {
			out[n++] = cap[i];
		}
	}
	return n;
}

/* Everything but the source equal, sample by sample. */
static void assert_same_samples(uint32_t ble_source)
{
	struct radiant_sample a[CAP_MAX];
	struct radiant_sample b[CAP_MAX];
	uint32_t na = take(ble_source, a, CAP_MAX);
	uint32_t nb = take(ANT_REF, b, CAP_MAX);

	zassert_true(na > 0u, "the BLE path posted nothing");
	zassert_equal(na, nb, "BLE posted %u samples, ANT %u", na, nb);
	for (uint32_t i = 0u; i < na; i++) {
		zassert_equal(a[i].field_id, b[i].field_id, "sample %u id", i);
		zassert_equal(a[i].field_type, b[i].field_type, "sample %u type", i);
		zassert_equal(a[i].flags, b[i].flags, "sample %u flags", i);
		zassert_equal(a[i].exp, b[i].exp, "sample %u exp", i);
		zassert_equal(a[i].raw, b[i].raw, "sample %u raw %lld vs %lld", i,
			      (long long)a[i].raw, (long long)b[i].raw);
		zassert_equal(a[i].t_us, b[i].t_us, "sample %u t_us", i);
	}
}

/* The last captured value of one field on one source. */
static int64_t last(uint32_t source, uint8_t field_id)
{
	for (int32_t i = (int32_t)cap_n - 1; i >= 0; i--) {
		if (cap[i].source == source && cap[i].field_id == field_id) {
			return cap[i].raw;
		}
	}
	zassert_unreachable("field 0x%02x never posted on %u", field_id, source);
	return -1;
}

static uint32_t count(uint32_t source, uint8_t field_id)
{
	uint32_t n = 0u;

	for (uint32_t i = 0u; i < cap_n; i++) {
		if (cap[i].source == source && cap[i].field_id == field_id) {
			n++;
		}
	}
	return n;
}

static const bt_addr_le_t peer_a = {
	.type = BT_ADDR_LE_RANDOM,
	.a = { .val = { 0x11, 0x22, 0x33, 0x44, 0x55, 0xC6 } },
};
static const bt_addr_le_t peer_b = {
	.type = BT_ADDR_LE_PUBLIC,
	.a = { .val = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06 } },
};

static void reset(void *unused)
{
	ARG_UNUSED(unused);
	radiant_bridge_reset();
	radiant_binding_init();
	radiant_ble_source_reset();
	memset(cap, 0, sizeof(cap));
	cap_n = 0u;
}

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* ── HR ─────────────────────────────────────────────────────────────────── */

static int ble_hr(struct radiant_ble_source *s, uint8_t bpm, const uint16_t *rr,
		  size_t n_rr, uint64_t t_us)
{
	uint8_t buf[2 + 2 * 4];
	size_t len = 2u;

	buf[0] = (n_rr > 0u) ? RADIANT_BLE_DEC_HRS_RR : 0u;
	buf[1] = bpm;
	for (size_t i = 0u; i < n_rr; i++) {
		put16(&buf[len], rr[i]);
		len += 2u;
	}
	return radiant_ble_source_on_notify(s, RADIANT_BLE_UUID16_HEART_RATE_MEAS,
					    buf, len, t_us);
}

static void ant_hr(struct radiant_hr_adapter *a, uint16_t event_1024,
		   uint8_t beats, uint8_t bpm, uint64_t t_us)
{
	uint8_t body[8] = { 0x04, 0xFF, 0xFF, 0xFF };

	put16(&body[4], event_1024);
	body[6] = beats;
	body[7] = bpm;
	(void)radiant_hr_adapter_decode(a, ANT_REF, body, t_us);
}

ZTEST(radiant_ble_source, test_hr_rr_matches_ant_strap)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_HR);
	struct radiant_hr_adapter ant;
	uint32_t src;

	zassert_not_null(s);
	src = radiant_ble_source_binding(s);
	radiant_hr_adapter_init(&ant);

	/* One beat per notification: 60, 60, then 61 bpm. The ANT+ strap's
	 * event time is the running sum of the beat intervals. */
	zassert_equal(ble_hr(s, 60u, (const uint16_t[]){ 1024u }, 1u, 1000000u), 1);
	ant_hr(&ant, 1024u, 1u, 60u, 1000000u);
	zassert_equal(ble_hr(s, 60u, (const uint16_t[]){ 1024u }, 1u, 2000000u), 3);
	ant_hr(&ant, 2048u, 2u, 60u, 2000000u);
	zassert_equal(ble_hr(s, 61u, (const uint16_t[]){ 1000u }, 1u, 3000000u), 3);
	ant_hr(&ant, 3048u, 3u, 61u, 3000000u);
	radiant_bridge_drain();

	assert_same_samples(src);
	zassert_equal(last(src, RADIANT_HR_FIELD_COMPUTED_BPM), 61);
	zassert_equal(last(src, RADIANT_HR_FIELD_BEAT_COUNT), 2);
	/* (1024 + 1000) / 1024 s = 1976.5 ms, floored as the adapter does. */
	zassert_equal(last(src, RADIANT_HR_FIELD_BEAT_TIME_MS), 1976);
}

ZTEST(radiant_ble_source, test_hr_several_rr_and_none)
{
	static const uint16_t two[] = { 512u, 512u };
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_HR);
	uint32_t src = radiant_ble_source_binding(s);

	zassert_equal(ble_hr(s, 120u, (const uint16_t[]){ 512u }, 1u, 0u), 1);
	/* Two beats in one notification. */
	zassert_equal(ble_hr(s, 120u, two, 2u, 1000000u), 3);
	/* No RR from an RR strap: no beat since the last notification, so
	 * the counters stand still (an ANT+ strap between beats). */
	zassert_equal(ble_hr(s, 120u, NULL, 0u, 1500000u), 3);
	radiant_bridge_drain();

	zassert_equal(last(src, RADIANT_HR_FIELD_BEAT_COUNT), 2);
	zassert_equal(last(src, RADIANT_HR_FIELD_BEAT_TIME_MS), 1000);
}

ZTEST(radiant_ble_source, test_hr_without_rr_synthesises_beats)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_HR);
	uint32_t src = radiant_ble_source_binding(s);

	/* 120 bpm, notified once a second: two beats per notification, and
	 * the event time advances by one second each time. */
	(void)ble_hr(s, 120u, NULL, 0u, 10000000u);
	(void)ble_hr(s, 120u, NULL, 0u, 11000000u);
	(void)ble_hr(s, 120u, NULL, 0u, 12000000u);
	radiant_bridge_drain();
	zassert_equal(last(src, RADIANT_HR_FIELD_BEAT_COUNT), 4);
	zassert_equal(last(src, RADIANT_HR_FIELD_BEAT_TIME_MS), 2000);

	/* 0 bpm (no contact): no beats. */
	(void)ble_hr(s, 0u, NULL, 0u, 13000000u);
	radiant_bridge_drain();
	zassert_equal(last(src, RADIANT_HR_FIELD_BEAT_COUNT), 4);
	zassert_equal(last(src, RADIANT_HR_FIELD_COMPUTED_BPM), 0);
}

ZTEST(radiant_ble_source, test_hr_uint16_rate_clamped_to_ant_byte)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_HR);
	uint32_t src = radiant_ble_source_binding(s);
	const uint8_t buf[] = { RADIANT_BLE_DEC_HRS_UINT16, 0x2C, 0x01 }; /* 300 */

	zassert_equal(radiant_ble_source_on_notify(
			      s, RADIANT_BLE_UUID16_HEART_RATE_MEAS, buf,
			      sizeof(buf), 0u), 1);
	radiant_bridge_drain();
	zassert_equal(last(src, RADIANT_HR_FIELD_COMPUTED_BPM), 255);
}

/* ── Power ──────────────────────────────────────────────────────────────── */

static int ble_power(struct radiant_ble_source *s, int16_t watts, bool crank,
		     uint16_t revs, uint16_t t_1024, uint64_t t_us)
{
	uint8_t buf[8];
	size_t len = 4u;

	put16(&buf[0], crank ? RADIANT_BLE_DEC_CPS_CRANK : 0u);
	put16(&buf[2], (uint16_t)watts);
	if (crank) {
		put16(&buf[4], revs);
		put16(&buf[6], t_1024);
		len = 8u;
	}
	return radiant_ble_source_on_notify(s, RADIANT_BLE_UUID16_CYCLING_POWER_MEAS,
					    buf, len, t_us);
}

static void ant_power(struct radiant_power_adapter *a, uint8_t evt,
		      uint16_t acc, uint16_t watts, uint64_t t_us)
{
	uint8_t body[8] = { 0x10, evt, 0xFF, 0xFF };

	put16(&body[4], acc);
	put16(&body[6], watts);
	(void)radiant_power_adapter_decode(a, ANT_REF, body, t_us);
}

ZTEST(radiant_ble_source, test_power_matches_ant_meter)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_POWER);
	struct radiant_power_adapter ant;
	uint32_t src = radiant_ble_source_binding(s);

	radiant_power_adapter_init(&ant);
	zassert_equal(ble_power(s, 200, false, 0u, 0u, 1000000u), 1);
	ant_power(&ant, 1u, 200u, 200u, 1000000u);
	zassert_equal(ble_power(s, 210, false, 0u, 0u, 2000000u), 3);
	ant_power(&ant, 2u, 410u, 210u, 2000000u);
	zassert_equal(ble_power(s, 190, false, 0u, 0u, 3000000u), 3);
	ant_power(&ant, 3u, 600u, 190u, 3000000u);
	radiant_bridge_drain();

	assert_same_samples(src);
	zassert_equal(last(src, RADIANT_POWER_FIELD_INST_POWER), 190);
	zassert_equal(last(src, RADIANT_POWER_FIELD_EVENT_COUNT), 2);
	/* 210 W for 1 s + 190 W for 1 s, right-hand sum, in uJ. */
	zassert_equal(last(src, RADIANT_POWER_FIELD_ENERGY), 400000000);
	/* No crank data in the notification: no cadence, as on an ANT+ meter
	 * that sends 0xFF. */
	zassert_equal(count(src, RADIANT_POWER_FIELD_CADENCE), 0u);
}

ZTEST(radiant_ble_source, test_power_negative_and_crank_data)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_POWER);
	uint32_t src = radiant_ble_source_binding(s);

	/* Crank data goes into the page's cadence byte from the second
	 * notification on: 1 revolution in 1024/1024 s is 60 rpm. */
	zassert_equal(ble_power(s, 150, true, 10u, 1024u, 1000000u), 1);
	zassert_equal(ble_power(s, 150, true, 11u, 2048u, 2000000u), 4);
	/* CPS power is sint16; ANT+'s is unsigned. */
	zassert_equal(ble_power(s, -20, true, 12u, 3072u, 3000000u), 4);
	radiant_bridge_drain();
	zassert_equal(count(src, RADIANT_POWER_FIELD_CADENCE), 2u);
	zassert_equal(last(src, RADIANT_POWER_FIELD_CADENCE), 60);
	zassert_equal(last(src, RADIANT_POWER_FIELD_INST_POWER), 0);
	zassert_equal(last(src, RADIANT_POWER_FIELD_ENERGY), 150000000);
}

/* ── Speed and cadence ──────────────────────────────────────────────────── */

static int ble_csc(struct radiant_ble_source *s, bool wheel, uint32_t wrevs,
		   uint16_t wt, bool crank, uint16_t crevs, uint16_t ct,
		   uint64_t t_us)
{
	uint8_t buf[11];
	size_t len = 1u;

	buf[0] = (wheel ? RADIANT_BLE_DEC_CSC_WHEEL : 0u) |
		 (crank ? RADIANT_BLE_DEC_CSC_CRANK : 0u);
	if (wheel) {
		put16(&buf[1], (uint16_t)wrevs);
		put16(&buf[3], (uint16_t)(wrevs >> 16));
		put16(&buf[5], wt);
		len = 7u;
	}
	if (crank) {
		put16(&buf[len], crevs);
		put16(&buf[len + 2u], ct);
		len += 4u;
	}
	return radiant_ble_source_on_notify(s, RADIANT_BLE_UUID16_CSC_MEAS, buf,
					    len, t_us);
}

ZTEST(radiant_ble_source, test_csc_combined_matches_ant_bsc)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_CSC);
	struct radiant_bsc_adapter ant;
	struct radiant_profile_bsc_event cad, spd;
	uint8_t body[8];
	uint32_t src = radiant_ble_source_binding(s);
	/* A u32 wheel count above 16 bits: the ANT+ sensor sends its low 16. */
	const uint32_t w0 = 0x00012340u;

	radiant_bsc_adapter_init(&ant, 0u, 0u);

	for (uint32_t i = 0u; i < 3u; i++) {
		uint64_t t = 1000000u * (i + 1u);

		cad.revs = (uint16_t)(100u + i);
		cad.time_1024 = (uint16_t)(1024u * i);
		spd.revs = (uint16_t)(w0 + 2u * i);
		spd.time_1024 = (uint16_t)(1024u * i);
		(void)ble_csc(s, true, w0 + 2u * i, spd.time_1024, true, cad.revs,
			      cad.time_1024, t);
		(void)radiant_profile_bsc_encode_combined(&cad, &spd, body);
		(void)radiant_bsc_adapter_decode_combined(&ant, ANT_REF, body, t);
	}
	radiant_bridge_drain();

	assert_same_samples(src);
	/* 1 crank revolution per second = 60 rpm = 1000 mHz. */
	zassert_equal(last(src, RADIANT_BSC_FIELD_CADENCE), 1000);
	zassert_equal(last(src, RADIANT_BSC_FIELD_CRANK_REVS), 2);
	/* 2 wheel revolutions of 2105 mm per second. */
	zassert_equal(last(src, RADIANT_BSC_FIELD_SPEED), 4210);
	zassert_equal(last(src, RADIANT_BSC_FIELD_WHEEL_REVS), 4);
	zassert_equal(last(src, RADIANT_BSC_FIELD_DISTANCE), 4 * 2105);
}

ZTEST(radiant_ble_source, test_csc_one_half_matches_ant_page)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_CSC);
	struct radiant_bsc_adapter ant;
	struct radiant_profile_bsc_event ev;
	uint8_t body[8];
	uint32_t src = radiant_ble_source_binding(s);

	radiant_bsc_adapter_init(&ant, 0u, 0u);

	/* A speed-only sensor: page 0 of a 0x7B, through decode_speed. */
	for (uint32_t i = 0u; i < 3u; i++) {
		uint64_t t = 1000000u * (i + 1u);

		ev.revs = (uint16_t)(3u * i);
		ev.time_1024 = (uint16_t)(1024u * i);
		(void)ble_csc(s, true, ev.revs, ev.time_1024, false, 0u, 0u, t);
		(void)radiant_profile_bsc_encode_page0(false, &ev, body);
		(void)radiant_bsc_adapter_decode_speed(&ant, ANT_REF, body, t);
	}
	radiant_bridge_drain();

	assert_same_samples(src);
	zassert_equal(count(src, RADIANT_BSC_FIELD_CADENCE), 0u);
	zassert_equal(last(src, RADIANT_BSC_FIELD_WHEEL_REVS), 6);
}

/* ── Per-peer state, identity, binding ──────────────────────────────────── */

ZTEST(radiant_ble_source, test_two_peers_keep_separate_state)
{
	struct radiant_ble_source *a = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_HR);
	struct radiant_ble_source *b = radiant_ble_source_attach(&peer_b,
								 RADIANT_BLE_SOURCE_HR);
	uint32_t sa = radiant_ble_source_binding(a);
	uint32_t sb = radiant_ble_source_binding(b);

	zassert_not_null(a);
	zassert_not_null(b);
	zassert_not_equal(a, b);
	zassert_not_equal(sa, sb);

	(void)ble_hr(a, 60u, (const uint16_t[]){ 1024u }, 1u, 0u);
	(void)ble_hr(b, 90u, (const uint16_t[]){ 683u }, 1u, 0u);
	(void)ble_hr(a, 60u, (const uint16_t[]){ 1024u }, 1u, 1000000u);
	(void)ble_hr(a, 60u, (const uint16_t[]){ 1024u }, 1u, 2000000u);
	(void)ble_hr(b, 90u, (const uint16_t[]){ 683u }, 1u, 1000000u);
	radiant_bridge_drain();

	zassert_equal(last(sa, RADIANT_HR_FIELD_BEAT_COUNT), 2);
	zassert_equal(last(sb, RADIANT_HR_FIELD_BEAT_COUNT), 1);
	zassert_equal(last(sa, RADIANT_HR_FIELD_COMPUTED_BPM), 60);
	zassert_equal(last(sb, RADIANT_HR_FIELD_COMPUTED_BPM), 90);
}

ZTEST(radiant_ble_source, test_reconnect_keeps_accumulators)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_HR);
	struct radiant_ble_source *again;
	uint32_t src = radiant_ble_source_binding(s);

	(void)ble_hr(s, 60u, (const uint16_t[]){ 1024u }, 1u, 0u);
	(void)ble_hr(s, 60u, (const uint16_t[]){ 1024u }, 1u, 1000000u);
	radiant_ble_source_detach(s);
	zassert_equal(ble_hr(s, 60u, (const uint16_t[]){ 1024u }, 1u, 1500000u),
		      -EINVAL, "a detached source takes no notification");

	again = radiant_ble_source_attach(&peer_a, RADIANT_BLE_SOURCE_HR);
	zassert_equal(again, s);
	zassert_equal(radiant_ble_source_binding(again), src);
	/* No new baseline: the accumulators carry on from 1 beat. */
	zassert_equal(ble_hr(again, 60u, (const uint16_t[]){ 1024u }, 1u,
			     5000000u), 3);
	radiant_bridge_drain();
	zassert_equal(last(src, RADIANT_HR_FIELD_BEAT_COUNT), 2);
}

ZTEST(radiant_ble_source, test_uuid_is_derived_and_survives_reboot)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_HR);
	struct radiant_ble_source *p;
	const struct radiant_binding *b = radiant_binding_get(
		radiant_ble_source_binding(s));
	uint64_t uuid, uuid_pw;
	uint16_t devnum, d2;
	uint8_t tt, tt2;

	zassert_not_null(b);
	zassert_equal(b->transport, RADIANT_BINDING_TRANSPORT_BLE);
	zassert_equal(b->devtype, 0x78u);
	zassert_equal(b->period, RADIANT_BLE_SOURCE_PERIOD);
	zassert_not_equal(b->devnum, 0u);
	zassert_not_equal(b->uuid, 0u);
	uuid = b->uuid;
	devnum = b->devnum;
	tt = b->trans_type;

	radiant_ble_source_identity(&peer_a, 0x78u, &d2, &tt2, &uuid_pw);
	zassert_equal(d2, devnum);
	zassert_equal(tt2, tt);
	zassert_equal(uuid_pw, uuid);

	/* The same peer's power profile: same devnum, its own uuid. */
	p = radiant_ble_source_attach(&peer_a, RADIANT_BLE_SOURCE_POWER);
	zassert_not_null(p);
	b = radiant_binding_get(radiant_ble_source_binding(p));
	zassert_equal(b->devtype, 0x0Bu);
	zassert_equal(b->devnum, devnum);
	zassert_not_equal(b->uuid, uuid);
	uuid_pw = b->uuid;

	/* "Reboot": RAM tables cleared, no store anywhere. */
	radiant_binding_init();
	radiant_ble_source_reset();
	p = radiant_ble_source_attach(&peer_a, RADIANT_BLE_SOURCE_POWER);
	s = radiant_ble_source_attach(&peer_a, RADIANT_BLE_SOURCE_HR);
	zassert_equal(radiant_binding_get(radiant_ble_source_binding(s))->uuid, uuid);
	zassert_equal(radiant_binding_get(radiant_ble_source_binding(s))->devnum,
		      devnum);
	zassert_equal(radiant_binding_get(radiant_ble_source_binding(p))->uuid,
		      uuid_pw);

	/* Another peer: another identity. */
	radiant_ble_source_identity(&peer_b, 0x78u, &d2, NULL, &uuid_pw);
	zassert_not_equal(uuid_pw, uuid);
}

ZTEST(radiant_ble_source, test_ble_row_beside_ant_row_with_equal_ids)
{
	uint16_t devnum;
	uint8_t tt;
	uint32_t ant;
	struct radiant_ble_source *s;

	radiant_ble_source_identity(&peer_a, 0x78u, &devnum, &tt, NULL);
	/* An ANT+ strap that happens to have the same channel ID. */
	zassert_equal(radiant_binding_bind(devnum, 0x78u, tt, NULL, &ant), 0);

	s = radiant_ble_source_attach(&peer_a, RADIANT_BLE_SOURCE_HR);
	zassert_not_null(s);
	zassert_not_equal(radiant_ble_source_binding(s), ant);
	zassert_equal(radiant_binding_get(ant)->transport,
		      RADIANT_BINDING_TRANSPORT_ANT);
	zassert_equal(radiant_binding_find(devnum, 0x78u, tt), ant);
}

ZTEST(radiant_ble_source, test_slots_reuse_oldest_detached)
{
	struct radiant_ble_source *s[4];
	bt_addr_le_t addr = peer_b;

	/* The default pool is 4. */
	for (uint32_t i = 0u; i < 4u; i++) {
		addr.a.val[0] = (uint8_t)(0x40u + i);
		s[i] = radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_HR);
		zassert_not_null(s[i]);
	}
	addr.a.val[0] = 0x50u;
	zassert_is_null(radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_HR),
			"every slot attached");

	radiant_ble_source_detach(s[2]);
	radiant_ble_source_detach(s[1]);
	/* s[1] was attached earlier than s[2]: it is the oldest detached. */
	zassert_equal(radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_HR), s[1]);
}

static uint32_t rows_bound(void)
{
	uint32_t n = 0u;

	for (uint32_t i = 0u; i < RADIANT_BINDING_MAX; i++) {
		if (radiant_binding_get(i) != NULL) {
			n++;
		}
	}
	return n;
}

/* A refused attach (every slot attached) gives back the row it made. */
ZTEST(radiant_ble_source, test_refused_attach_leaves_no_row)
{
	bt_addr_le_t addr = peer_b;
	uint32_t before;

	for (uint32_t i = 0u; i < 4u; i++) {
		addr.a.val[0] = (uint8_t)(0x40u + i);
		zassert_not_null(radiant_ble_source_attach(&addr,
							   RADIANT_BLE_SOURCE_HR));
	}
	before = rows_bound();
	zassert_equal(before, 4u);

	for (uint32_t i = 0u; i < 3u; i++) {
		addr.a.val[0] = (uint8_t)(0x50u + i);
		zassert_is_null(radiant_ble_source_attach(&addr,
							  RADIANT_BLE_SOURCE_HR));
		zassert_equal(rows_bound(), before, "attempt %u leaked a row", i);
	}
	/* A refused attach whose row already existed (another owner made it)
	 * leaves that row alone. */
	{
		uint16_t devnum;
		uint8_t tt;
		uint64_t uuid;
		uint32_t row;

		addr.a.val[0] = 0x5Fu;
		radiant_ble_source_identity(&addr, 0x78u, &devnum, &tt, &uuid);
		zassert_equal(radiant_binding_restore_on(
				      RADIANT_BINDING_TRANSPORT_BLE, devnum, 0x78u,
				      tt, uuid, NULL, RADIANT_BLE_SOURCE_PERIOD,
				      &row), 0);
		zassert_is_null(radiant_ble_source_attach(&addr,
							  RADIANT_BLE_SOURCE_HR));
		zassert_not_null(radiant_binding_get(row));
		zassert_equal(rows_bound(), before + 1u);
	}
}

/* Reusing a detached slot releases the old peer's row: one row per slot. */
ZTEST(radiant_ble_source, test_reused_slot_releases_old_row)
{
	struct radiant_ble_source *s[4];
	struct radiant_ble_source *b;
	bt_addr_le_t addr = peer_b;
	uint32_t old_row;

	for (uint32_t i = 0u; i < 4u; i++) {
		addr.a.val[0] = (uint8_t)(0x40u + i);
		s[i] = radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_HR);
		zassert_not_null(s[i]);
	}
	old_row = radiant_ble_source_binding(s[0]);
	radiant_ble_source_detach(s[0]);

	addr.a.val[0] = 0x60u;
	b = radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_POWER);
	zassert_equal(b, s[0], "the detached slot is reused");
	zassert_equal(rows_bound(), 4u, "exactly one row per live slot");
	zassert_not_equal(radiant_ble_source_binding(b), RADIANT_BINDING_NONE);
	/* The old peer's row is gone (unless the new one took its index). */
	if (radiant_ble_source_binding(b) != old_row) {
		zassert_is_null(radiant_binding_get(old_row));
	}
	zassert_equal(radiant_binding_get(radiant_ble_source_binding(b))->devtype,
		      0x0Bu);

	/* The evicted peer coming back gets its derived uuid again. */
	radiant_ble_source_detach(s[1]);
	addr.a.val[0] = 0x40u;
	zassert_not_null(radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_HR));
	zassert_equal(rows_bound(), 4u);
}

/* With the shared table full, the row a reused detached slot frees is the
 * room the new peer needs: the attach must succeed, not fail on -ENOSPC. */
ZTEST(radiant_ble_source, test_full_table_attach_evicts_before_restore)
{
	struct radiant_ble_source *s[4];
	struct radiant_ble_source *b;
	bt_addr_le_t addr = peer_b;
	uint32_t ant;

	for (uint32_t i = 0u; i < 4u; i++) {
		addr.a.val[0] = (uint8_t)(0x40u + i);
		s[i] = radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_HR);
		zassert_not_null(s[i]);
	}
	for (uint32_t i = 0u; i < RADIANT_BINDING_MAX - 4u; i++) {
		zassert_equal(radiant_binding_bind((uint16_t)(1000u + i), 0x78u, 1u,
						   NULL, &ant), 0);
	}
	zassert_equal(rows_bound(), RADIANT_BINDING_MAX);

	radiant_ble_source_detach(s[2]);
	addr.a.val[0] = 0x77u;
	b = radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_CSC);
	zassert_equal(b, s[2], "the detached slot is reused");
	zassert_not_null(radiant_binding_get(radiant_ble_source_binding(b)));
	zassert_equal(rows_bound(), RADIANT_BINDING_MAX);

	/* Full table and every slot attached: refused, nothing changes. */
	addr.a.val[0] = 0x78u;
	zassert_is_null(radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_HR));
	zassert_equal(rows_bound(), RADIANT_BINDING_MAX);
}

/* A free source slot but no free row (the table full of ANT+ rows): the
 * attach is refused and gives the slot back. */
ZTEST(radiant_ble_source, test_no_row_gives_slot_back)
{
	bt_addr_le_t addr = peer_b;
	uint32_t ant;

	for (uint32_t i = 0u; i < RADIANT_BINDING_MAX; i++) {
		zassert_equal(radiant_binding_bind((uint16_t)(2000u + i), 0x78u, 1u,
						   NULL, &ant), 0);
	}
	/* More refusals than the pool has slots (4): a kept slot would run
	 * the pool dry. */
	for (uint32_t i = 0u; i < 6u; i++) {
		addr.a.val[0] = (uint8_t)(0x30u + i);
		zassert_is_null(radiant_ble_source_attach(&addr,
							  RADIANT_BLE_SOURCE_HR));
	}
	zassert_equal(radiant_binding_unbind(ant), 0);
	zassert_not_null(radiant_ble_source_attach(&peer_a, RADIANT_BLE_SOURCE_HR));
	zassert_equal(rows_bound(), RADIANT_BINDING_MAX);
}

/* A handle kept across a disconnect may name a slot another peer now owns:
 * forgetting the first peer by identity must leave the second alone. */
ZTEST(radiant_ble_source, test_forget_identity_spares_slot_reuser)
{
	static const uint8_t hr80[] = { 0x00, 80 };
	struct radiant_ble_source *s[4];
	struct radiant_ble_source *b;
	bt_addr_le_t addr = peer_b;
	bt_addr_le_t gone;
	uint32_t b_row;

	for (uint32_t i = 0u; i < 4u; i++) {
		addr.a.val[0] = (uint8_t)(0x40u + i);
		s[i] = radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_HR);
	}
	gone = peer_b;
	gone.a.val[0] = 0x40u;
	radiant_ble_source_detach(s[0]);
	addr.a.val[0] = 0x70u;
	b = radiant_ble_source_attach(&addr, RADIANT_BLE_SOURCE_HR);
	zassert_equal(b, s[0]);
	b_row = radiant_ble_source_binding(b);

	/* The first peer's bond is deleted. */
	radiant_ble_source_forget_identity(&gone);
	zassert_equal(radiant_ble_source_binding(b), b_row);
	zassert_not_null(radiant_binding_get(b_row));
	zassert_equal(radiant_ble_source_on_notify(
			      b, RADIANT_BLE_UUID16_HEART_RATE_MEAS, hr80,
			      sizeof(hr80), 0u), 1);

	/* Forgetting the reuser by identity does release it. */
	radiant_ble_source_forget_identity(&addr);
	zassert_is_null(radiant_binding_get(b_row));
	zassert_equal(rows_bound(), 3u);
}

ZTEST(radiant_ble_source, test_forget_unbinds)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_CSC);
	uint32_t src = radiant_ble_source_binding(s);

	zassert_not_null(radiant_binding_get(src));
	radiant_ble_source_forget(s);
	zassert_is_null(radiant_binding_get(src));
	zassert_equal(radiant_ble_source_binding(s), RADIANT_BINDING_NONE);
}

ZTEST(radiant_ble_source, test_refusals)
{
	struct radiant_ble_source *s = radiant_ble_source_attach(&peer_a,
								 RADIANT_BLE_SOURCE_HR);
	const uint8_t hr[] = { 0x00, 70 };
	const uint8_t rsc[] = { 0x00, 0x00, 0x01, 80 };
	const uint8_t short_rr[] = { RADIANT_BLE_DEC_HRS_RR, 70, 0x00 };

	zassert_is_null(radiant_ble_source_attach(NULL, RADIANT_BLE_SOURCE_HR));
	zassert_is_null(radiant_ble_source_attach(&peer_a,
						  RADIANT_BLE_SOURCE_KIND_COUNT));
	zassert_equal(radiant_ble_source_on_notify(NULL, 0x2A37u, hr, 2u, 0u),
		      -EINVAL);
	zassert_equal(radiant_ble_source_on_notify(s, 0x2A37u, NULL, 2u, 0u),
		      -EINVAL);
	/* Another kind's characteristic. */
	zassert_equal(radiant_ble_source_on_notify(s, 0x2A63u, hr, 2u, 0u),
		      -EINVAL);
	/* RSC has no ANT+ mapping yet. */
	zassert_equal(radiant_ble_source_on_notify(s, RADIANT_BLE_UUID16_RSC_MEAS,
						   rsc, sizeof(rsc), 0u), -ENOTSUP);
	/* A malformed record is the decoder's error, and posts nothing. */
	zassert_equal(radiant_ble_source_on_notify(s, 0x2A37u, short_rr,
						   sizeof(short_rr), 0u), -EMSGSIZE);
	radiant_bridge_drain();
	zassert_equal(cap_n, 0u);

	zassert_equal(radiant_ble_source_devtype(RADIANT_BLE_SOURCE_CSC), 0x79u);
	zassert_equal(radiant_ble_source_devtype(RADIANT_BLE_SOURCE_KIND_COUNT), 0u);
	zassert_equal(radiant_ble_source_char_uuid16(RADIANT_BLE_SOURCE_POWER),
		      0x2A63u);
}

ZTEST_SUITE(radiant_ble_source, NULL, NULL, reset, NULL, NULL);
