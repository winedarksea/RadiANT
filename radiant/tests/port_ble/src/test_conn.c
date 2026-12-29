/* SPDX-License-Identifier: Apache-2.0 */
/* The connection: when and where the next event is, changes at their instant,
 * acknowledgement, and the link's own packets. */

#include <string.h>

#include <zephyr/ztest.h>

#include "ble_conn.h"
#include "ble_ftms.h"
#include "peer.h"

#define US(n) ((uint32_t)(n) * BLE_TICKS_PER_US)
#define INTERVAL 24u /* 30 ms */
#define INTERVAL_US (INTERVAL * 1250u)

static uint8_t lldata[22];
static uint32_t now_ms;

/* The peer's own sequence numbers (4.5.9). */
static struct {
	uint8_t sn, nesn;
	uint8_t got[64][31];
	unsigned int n_got;
} peer;

static void connect_at(uint32_t end)
{
	memset(&peer, 0, sizeof(peer));
	zassert_true(ble_conn_open(lldata, end, now_ms));
}

static void before(void *f)
{
	/* Access address, CRC start, window 2.5 ms, offset 5 ms, interval, no
	 * latency, timeout 2 s, all channels, hop 7. */
	static const uint8_t d[22] = {0x11, 0x22, 0x33, 0x44, 0xAA, 0xBB, 0xCC, 2, 4, 0, INTERVAL,
				      0, 0, 0, 200, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0x1F, 7};

	ARG_UNUSED(f);
	peer_reset();
	memcpy(lldata, d, sizeof(d));
	now_ms = 1000u;
	connect_at(US(500));
}

ZTEST_SUITE(ble_conn, NULL, NULL, before, NULL, NULL);

/* One event: the peer sends its packet `off_us` from the plan. reply_lost: it
 * does not hear our answer. Returns our answer, which it may store. */
static const uint8_t *event(uint8_t llid, const uint8_t *data, uint8_t len, int32_t off_us,
			    bool reply_lost)
{
	uint8_t p[2 + 255] = {0};
	const uint8_t *ours;
	uint32_t start = ble_conn.anchor + (uint32_t)(off_us * (int32_t)BLE_TICKS_PER_US);

	zassert_true(ble_conn.on);
	p[0] = llid | (uint8_t)(peer.nesn << 2) | (uint8_t)(peer.sn << 3);
	p[1] = len;
	if (len != 0u) {
		memcpy(&p[2], data, len);
	}
	zassert_true(ble_conn_in_time(start, ble_conn_wide_us()));
	ours = ble_conn_exchange(p, true);
	ble_conn.heard_at = start;
	ble_conn.heard_now = true;
	if (!reply_lost) {
		if (((ours[0] >> 2) & 1u) != peer.sn) {
			peer.sn ^= 1u; /* it has ours */
		}
		if (((ours[0] >> 3) & 1u) == peer.nesn) {
			peer.nesn ^= 1u;
			if (ours[1] != 0u && peer.n_got < ARRAY_SIZE(peer.got)) {
				memcpy(peer.got[peer.n_got++], ours, 2u + ours[1]);
			}
		}
	}
	now_ms += INTERVAL_US / 1000u;
	ble_conn_event_over(now_ms);
	if (ble_conn.on) {
		ble_conn_poll();
	}
	return ours;
}

static void idle(void)
{
	(void)event(1u, NULL, 0u, 0, false);
}

static void missed(void)
{
	now_ms += INTERVAL_US / 1000u;
	ble_conn_event_over(now_ms);
}

static void control(const uint8_t *data, uint8_t len)
{
	(void)event(3u, data, len, 0, false);
}

ZTEST(ble_conn, test_first_event)
{
	zassert_equal(ble_conn.access, 0x44332211u);
	zassert_equal(ble_conn.crc_init, 0xCCBBAAu);
	/* 1.25 ms after the request, and the offset. */
	zassert_equal(ble_conn.anchor, US(500 + 1250 + 5000));
	zassert_equal(ble_conn.window_us, 2500u);
	zassert_equal(ble_conn.channel, 7u);
}

ZTEST(ble_conn, test_requests_it_must_refuse)
{
	static const struct {
		uint8_t at, v[2];
	} bad[] = {
		{10, {5, 0}},    /* interval 6.25 ms */
		{10, {0x81, 0x0C}}, /* over 4 s */
		{14, {9, 0}},    /* timeout 90 ms */
		{14, {0x81, 0x0C}}, /* over 32 s */
		{14, {6, 0}},    /* not longer than two intervals */
		{8, {INTERVAL + 1, 0}}, /* the window further than an interval */
		{8, {0xFF, 0xFF}},
		{21, {4, 0}},    /* hop */
		{21, {17, 0}},
		{21, {0, 0}},
	};
	uint8_t good[22];

	memcpy(good, lldata, sizeof(good));
	ARRAY_FOR_EACH(bad, i) {
		memcpy(lldata, good, sizeof(good));
		lldata[bad[i].at] = bad[i].v[0];
		if (bad[i].at != 21u) {
			lldata[bad[i].at + 1u] = bad[i].v[1];
		}
		zassert_false(ble_conn_open(lldata, 0u, 0u), "case %u", (unsigned int)i);
	}
	memcpy(lldata, good, sizeof(good));
	lldata[7] = 9u; /* a window over 10 ms */
	zassert_false(ble_conn_open(lldata, 0u, 0u));
	/* No channel, one channel, and three that do not exist. */
	memcpy(lldata, good, sizeof(good));
	memset(&lldata[16], 0, 5);
	zassert_false(ble_conn_open(lldata, 0u, 0u));
	lldata[16] = 1u;
	zassert_false(ble_conn_open(lldata, 0u, 0u));
	lldata[20] = 0xE0u;
	zassert_false(ble_conn_open(lldata, 0u, 0u));
	lldata[17] = 1u;
	zassert_true(ble_conn_open(lldata, 0u, 0u));
}

/* 4.5.2: the timeout outlasts (1 + latency) x 2 intervals; 4.5.3: a window of
 * 1.25 to 10 ms. */
ZTEST(ble_conn, test_latency_and_window)
{
	const uint8_t no_window[12] = {0x00, 0, 0, 0, 40, 0, 0, 0, 144, 1, 3, 0};
	/* 50 ms and 4 s: a latency of 39 is exactly 4 s, 38 is inside it. */
	const uint8_t too_long[12] = {0x00, 1, 0, 0, 40, 0, 39, 0, 144, 1, 3, 0};
	const uint8_t fits[12] = {0x00, 1, 0, 0, 40, 0, 38, 0, 144, 1, 5, 0};

	lldata[7] = 0u;
	zassert_false(ble_conn_open(lldata, 0u, 0u), "no window");
	lldata[7] = 2u;
	/* 30 ms and 2 s: 33 events are 2.04 s, 32 are 1.98 s. */
	lldata[12] = 33u;
	zassert_false(ble_conn_open(lldata, 0u, 0u));
	lldata[12] = 32u;
	zassert_true(ble_conn_open(lldata, 0u, 0u));
	zassert_equal(ble_conn.latency, 32u);
	lldata[12] = 0xF4u; /* 500, with a timeout that would outlast it */
	lldata[13] = 1u;
	lldata[10] = 6u;
	lldata[14] = 0x80u;
	lldata[15] = 0x0Cu;
	zassert_false(ble_conn_open(lldata, 0u, 0u));
	lldata[12] = 0xF3u;
	zassert_true(ble_conn_open(lldata, 0u, 0u));
	before(NULL);
	control(no_window, sizeof(no_window));
	control(too_long, sizeof(too_long));
	control(fits, sizeof(fits));
	while (ble_conn.event < 5u) {
		zassert_equal(ble_conn.interval_us, INTERVAL_US);
		idle();
	}
	zassert_equal(ble_conn.latency, 38u);
	zassert_equal(ble_conn.updates, 1u);
}

ZTEST(ble_conn, test_channels_all_used)
{
	/* Selection algorithm 1: on by the hop, and round. */
	for (unsigned int i = 1u; i <= 100u; i++) {
		zassert_equal(ble_conn.channel, i * 7u % 37u);
		idle();
	}
}

ZTEST(ble_conn, test_channels_remapped)
{
	static const uint8_t used[] = {9, 10, 21, 22, 23};
	unsigned int unmapped = 0u;

	memset(&lldata[16], 0, 5);
	ARRAY_FOR_EACH(used, i) {
		lldata[16 + used[i] / 8] |= (uint8_t)(1u << (used[i] % 8));
	}
	connect_at(0u);
	for (unsigned int i = 0u; i < 100u; i++) {
		bool in = false;

		unmapped = (unmapped + 7u) % 37u;
		ARRAY_FOR_EACH(used, k) {
			in = in || used[k] == unmapped;
		}
		zassert_equal(ble_conn.channel, in ? unmapped : used[unmapped % 5u]);
		idle();
	}
}

ZTEST(ble_conn, test_the_plan_follows_what_is_heard)
{
	uint32_t a = ble_conn.anchor;

	/* 2 ms into the first window. */
	(void)event(1u, NULL, 0u, 2000, false);
	zassert_equal(ble_conn.anchor, a + US(2000 + INTERVAL_US));
	zassert_equal(ble_conn.window_us, 0u, "the window is only for the first");
	(void)event(1u, NULL, 0u, 30, false);
	zassert_equal(ble_conn.anchor, a + US(2030 + 2 * INTERVAL_US));
	zassert_equal(ble_conn.off_max, 30);
	/* A missed one: on by the interval, on the next channel. */
	missed();
	zassert_equal(ble_conn.anchor, a + US(2030 + 3 * INTERVAL_US));
	zassert_equal(ble_conn.channel, 4u * 7u);
}

ZTEST(ble_conn, test_the_window_widens_with_silence)
{
	uint32_t wide;

	(void)event(1u, NULL, 0u, 0, false);
	wide = ble_conn_wide_us();
	zassert_equal(wide, 50u + INTERVAL_US * 550u / 1000000u);
	for (unsigned int i = 0u; i < 50u; i++) {
		missed();
	}
	/* 51 intervals at 550 ppm. */
	zassert_equal(ble_conn_wide_us(), 50u + 51u * INTERVAL_US * 550u / 1000000u);
}

ZTEST(ble_conn, test_a_packet_out_of_its_time)
{
	uint32_t wide;

	idle();
	wide = ble_conn_wide_us();
	zassert_true(ble_conn_in_time(ble_conn.anchor, wide));
	zassert_true(ble_conn_in_time(ble_conn.anchor - US(wide), wide));
	zassert_true(ble_conn_in_time(ble_conn.anchor + US(wide), wide));
	/* The one that once silenced the link for 2 s. */
	zassert_false(ble_conn_in_time(ble_conn.anchor - US(1000), wide));
	zassert_false(ble_conn_in_time(ble_conn.anchor + US(1000), wide));
	zassert_false(ble_conn_in_time(ble_conn.anchor + 0x80000000u, wide));
	/* In the first window, later is right and earlier is not. */
	connect_at(0u);
	zassert_true(ble_conn_in_time(ble_conn.anchor + US(2400), 50u));
	zassert_false(ble_conn_in_time(ble_conn.anchor - US(1000), 50u));
}

ZTEST(ble_conn, test_the_clock_wraps)
{
	uint32_t a;

	/* 32 bits at 100 MHz last 43 s: start just before the end. */
	connect_at(UINT32_MAX - US(3000));
	a = ble_conn.anchor;
	zassert_true(a < US(10000), "it did not wrap");
	for (unsigned int i = 1u; i <= 3000u; i++) { /* 90 s: twice more */
		(void)event(1u, NULL, 0u, i % 3u == 0u ? 20 : -10, false);
		zassert_true(ble_conn_wide_us() < 100u);
		zassert_false(ble_conn_timed_out(now_ms));
	}
	zassert_equal(ble_conn.anchor, a + US(3000u * INTERVAL_US));
	zassert_equal(ble_conn.event, 3000u);
}

ZTEST(ble_conn, test_supervision)
{
	/* Before the first packet: six events. */
	for (unsigned int i = 0u; i < 6u; i++) {
		zassert_false(ble_conn_timed_out(now_ms));
		missed();
	}
	zassert_true(ble_conn_timed_out(now_ms));
	/* After it: the timeout, also over the end of the ms clock. */
	now_ms = UINT32_MAX - 500u;
	connect_at(0u);
	idle();
	zassert_false(ble_conn_timed_out(now_ms + 2000u));
	zassert_true(ble_conn_timed_out(now_ms + 2001u));
}

ZTEST(ble_conn, test_an_indication_never_confirmed)
{
	uint8_t pkt[23];

	idle();
	zassert_equal(peer_write(H_CP_CFG, (const uint8_t[]){2, 0}, 2), 0u);
	zassert_equal(peer_write(H_CP, (const uint8_t[]){0x00}, 1), 0u);
	ble_ftms_poll(0u);
	zassert_false(ble_conn_timed_out(now_ms));
	zassert_equal(peer_next(pkt), 6u);
	/* The client goes on talking, but the Control Point is shut to it. */
	ble_conn.heard_ms = now_ms + 30000u;
	zassert_false(ble_conn_timed_out(now_ms + 30000u));
	ble_conn.heard_ms = now_ms + 30001u;
	zassert_true(ble_conn_timed_out(now_ms + 30001u));
	/* Confirmed in time, the count starts again. */
	zassert_equal(ble_att_request((const uint8_t[]){0x1E}, 1u, pkt), 0u);
	zassert_false(ble_conn_timed_out(now_ms + 30001u));
}

/* LL_CONNECTION_UPDATE_IND: window 2.5 ms, offset 3.75 ms, interval 50 ms,
 * timeout 4 s, at `instant`. */
static void update_at(uint16_t instant)
{
	const uint8_t p[12] = {0x00, 2, 3, 0, 40, 0, 0, 0, 144, 1, (uint8_t)instant,
			       (uint8_t)(instant >> 8)};

	control(p, sizeof(p));
}

ZTEST(ble_conn, test_new_parameters_at_their_instant)
{
	uint32_t a = ble_conn.anchor;

	update_at(7u);
	for (unsigned int e = 1u; e < 7u; e++) {
		zassert_equal(ble_conn.event, e);
		zassert_equal(ble_conn.interval_us, INTERVAL_US);
		zassert_equal(ble_conn.anchor, a + US(e * INTERVAL_US));
		e == 3u ? missed() : idle();
	}
	/* One old interval, then the offset, then a window. */
	zassert_equal(ble_conn.event, 7u);
	zassert_equal(ble_conn.anchor, a + US(7u * INTERVAL_US + 3750u));
	zassert_equal(ble_conn.window_us, 2500u);
	zassert_equal(ble_conn.interval_us, 50000u);
	zassert_equal(ble_conn.timeout_us, 4000000u);
	(void)event(1u, NULL, 0u, 1000, false);
	zassert_equal(ble_conn.anchor, a + US(7u * INTERVAL_US + 4750u + 50000u));
	zassert_equal(ble_conn.updates, 1u);
}

ZTEST(ble_conn, test_new_parameters_with_the_instant_missed)
{
	uint32_t a = ble_conn.anchor;

	update_at(6u);
	while (ble_conn.event < 9u) {
		missed();
	}
	/* The window stays open until something is heard in it. */
	zassert_equal(ble_conn.anchor, a + US(6u * INTERVAL_US + 3750u + 3u * 50000u));
	zassert_equal(ble_conn.window_us, 2500u);
}

ZTEST(ble_conn, test_new_map_at_its_instant)
{
	const uint8_t p[8] = {0x01, 0x03, 0, 0, 0, 0, 6, 0}; /* channels 0 and 1 */

	control(p, sizeof(p));
	while (ble_conn.event < 6u) {
		zassert_equal(ble_conn.channel, (ble_conn.event + 1u) * 7u % 37u);
		idle();
	}
	for (unsigned int i = 0u; i < 40u; i++) {
		unsigned int unmapped = (ble_conn.event + 1u) * 7u % 37u;

		zassert_equal(ble_conn.channel, unmapped % 2u);
		idle();
	}
	zassert_equal(ble_conn.maps, 1u);
}

ZTEST(ble_conn, test_an_instant_over_the_counters_end)
{
	while (ble_conn.event < 65533u) {
		missed();
		ble_conn.heard_at = ble_conn.anchor;
	}
	update_at(3u);
	zassert_true(ble_conn.on);
	while (ble_conn.event != 3u) {
		zassert_equal(ble_conn.interval_us, INTERVAL_US);
		idle();
	}
	zassert_equal(ble_conn.interval_us, 50000u);
}

ZTEST(ble_conn, test_an_instant_that_has_passed)
{
	const uint8_t map[8] = {0x01, 0xFF, 0, 0, 0, 0, 0xFF, 0xFF};

	/* The peer has moved on: the connection is lost, not left to time out. */
	update_at(0u);
	zassert_false(ble_conn.on);
	zassert_equal(ble_conn.reason, BLE_REASON_INSTANT);
	connect_at(0u);
	control(map, sizeof(map));
	zassert_false(ble_conn.on);
	/* The next event is the first that can still change. */
	connect_at(0u);
	update_at(1u);
	zassert_true(ble_conn.on);
	zassert_equal(ble_conn.interval_us, 50000u);
}

static void expect_got(unsigned int i, const uint8_t *want, uint8_t len)
{
	zassert_true(peer.n_got > i, "only %u packets", peer.n_got);
	zassert_mem_equal(peer.got[i] + 1, want, len);
}

ZTEST(ble_conn, test_control_packets_answered)
{
	control((const uint8_t[]){0x08, 1, 2, 3, 4, 5, 6, 7, 8}, 9u);
	control((const uint8_t[]){0x0C, 9, 1, 0, 1, 0}, 6u);
	control((const uint8_t[23]){0x03}, 23u);
	control((const uint8_t[]){0x16, 1, 1}, 3u);
	control((const uint8_t[]){0x07, 0x16}, 2u); /* the peer's "unknown": no answer */
	idle();
	idle();
	zassert_equal(peer.n_got, 4u);
#ifdef BLE_SECURITY
	expect_got(0u, (const uint8_t[]){9, 0x09, 1, 0, 0, 0, 0, 0, 0, 0}, 10u);
#else
	expect_got(0u, (const uint8_t[]){9, 0x09, 0, 0, 0, 0, 0, 0, 0, 0}, 10u);
#endif
	expect_got(1u, (const uint8_t[]){6, 0x0C, 0x09, 0xFF, 0xFF}, 5u);
#ifdef BLE_SECURITY
	expect_got(2u, (const uint8_t[]){2, 0x0D, 0x06}, 3u); /* it has no key of ours */
#else
	expect_got(2u, (const uint8_t[]){2, 0x0D, 0x1A}, 3u);
#endif
	expect_got(3u, (const uint8_t[]){2, 0x07, 0x16}, 3u);
}

ZTEST(ble_conn, test_bad_control_packets_change_nothing)
{
	control((const uint8_t[]){0x00, 1, 2}, 3u);
	control((const uint8_t[]){0x00, 1, 0, 0, 1, 0, 0, 0, 144, 1, 9, 0}, 12u); /* 1.25 ms */
	control((const uint8_t[]){0x01, 1, 0, 0, 0, 0, 9, 0}, 8u);                /* one channel */
	control((const uint8_t[]){0x00, 1, 41, 0, 40, 0, 0, 0, 144, 1, 9, 0}, 12u); /* far window */
	for (unsigned int i = 0u; i < 10u; i++) {
		idle();
	}
	zassert_equal(ble_conn.interval_us, INTERVAL_US);
	zassert_equal(ble_conn.updates + ble_conn.maps, 0u);
	zassert_equal(peer.n_got, 4u);
	expect_got(1u, (const uint8_t[]){2, 0x07, 0x00}, 3u);
}

ZTEST(ble_conn, test_goodbye)
{
	control((const uint8_t[]){0x02, 0x13}, 2u);
	zassert_false(ble_conn.on);
	zassert_equal(ble_conn.reason, 0x13u);
	/* The next connection starts clean. */
	connect_at(0u);
	idle();
	zassert_equal(ble_conn.reason, 0u);
	zassert_equal(peer.n_got, 0u);
}

/* An attribute request for the name, in its L2CAP frame. */
static const uint8_t read_name[] = {3, 0, 4, 0, 0x0A, H_NAME, 0};

ZTEST(ble_conn, test_a_request_and_its_answer)
{
	(void)event(2u, read_name, sizeof(read_name), 0, false);
	zassert_equal(peer.n_got, 0u);
	idle();
	expect_got(0u, "\x0B\x07\x00\x04\x00\x0BTester", 12u);
	idle();
	zassert_equal(peer.n_got, 1u);
}

ZTEST(ble_conn, test_repeats_are_known_by_their_number)
{
	/* Our acknowledgement is lost: the peer sends again, and gets one answer. */
	(void)event(2u, read_name, sizeof(read_name), 0, true);
	(void)event(2u, read_name, sizeof(read_name), 0, true);
	(void)event(2u, read_name, sizeof(read_name), 0, false);
	for (unsigned int i = 0u; i < 5u; i++) {
		idle();
	}
	zassert_equal(peer.n_got, 1u);
	zassert_equal(ble_conn.answers, 1u);
	/* Our answer is lost, twice: we send it again, the same. */
	(void)event(2u, read_name, sizeof(read_name), 0, false);
	(void)event(1u, NULL, 0u, 0, true);
	(void)event(1u, NULL, 0u, 0, true);
	idle();
	idle();
	zassert_equal(peer.n_got, 2u);
	zassert_mem_equal(&peer.got[0][1], &peer.got[1][1], 12);
}

ZTEST(ble_conn, test_a_damaged_packet_acknowledges_nothing)
{
	const uint8_t junk[40] = {0xFF, 27};
	const uint8_t *ours;
	uint8_t first;

	(void)event(2u, read_name, sizeof(read_name), 0, false);
	ours = event(1u, NULL, 0u, 0, true);
	first = ours[0];
	zassert_true(ours[1] != 0u);
	/* Its bits may say anything: we repeat what is in flight. */
	ours = ble_conn_exchange(junk, false);
	zassert_equal(ours[0], first);
	missed();
	idle();
	idle();
	zassert_equal(peer.n_got, 1u);
}

ZTEST(ble_conn, test_a_full_queue_refuses_and_loses_nothing)
{
	unsigned int sent = 0u;

	/* The peer cannot hear us, and we answer: what it sends again and what it
	 * sends new both wait their turn.
	 * It hears the last one, or it would not know what it had sent. */
	for (unsigned int i = 0u; i <= 60u; i++) {
		uint8_t sn = peer.sn;

		(void)event(2u, read_name, sizeof(read_name), 0, i % 3u != 0u);
		sent += sn != peer.sn;
	}
	while (peer.n_got < sent && ble_conn.event < 200u) {
		idle();
	}
	zassert_true(sent > 10u, "%u", sent);
	zassert_equal(peer.n_got, sent);
	zassert_equal(ble_conn.answers, sent);
}

ZTEST(ble_conn, test_an_oversized_packet_is_not_taken)
{
	uint8_t p[2 + 255];

	memset(p, 0x55, sizeof(p));
	p[0] = 2u;
	p[1] = 255u;
	(void)ble_conn_exchange(p, true);
#ifdef BLE_SECURITY
	p[1] = 32u; /* a sealed one has 4 bytes more */
#else
	p[1] = 28u;
#endif
	(void)ble_conn_exchange(p, true);
	missed();
	(void)event(2u, read_name, sizeof(read_name), 0, false);
	idle();
	expect_got(0u, "\x0B\x07\x00\x04\x00\x0BTester", 12u);
}

ZTEST(ble_conn, test_other_channels)
{
	/* A connection parameter request on the signalling channel is refused,
	 * its answers and our pairing's are not; an unknown channel is silent. */
	(void)event(2u, (const uint8_t[]){6, 0, 5, 0, 0x14, 7, 2, 0, 1, 2}, 10u, 0, false);
	(void)event(2u, (const uint8_t[]){6, 0, 5, 0, 0x13, 8, 2, 0, 0, 0}, 10u, 0, false);
	(void)event(2u, (const uint8_t[]){7, 0, 6, 0, 1, 3, 0, 1, 16, 1, 1}, 11u, 0, false);
	(void)event(2u, (const uint8_t[]){1, 0, 9, 0, 1}, 5u, 0, false);
	/* A length that is not the packet's: two fragments, which we do not join. */
	(void)event(2u, (const uint8_t[]){9, 0, 4, 0, 0x0A, 3, 0}, 7u, 0, false);
	idle();
	idle();
	zassert_equal(peer.n_got, 2u);
	expect_got(0u, (const uint8_t[]){10, 6, 0, 5, 0, 1, 7, 2, 0, 0, 0}, 11u);
#if defined(BLE_SECURITY) && !defined(BLE_PAIR_BUTTON)
	/* This one asks for legacy pairing: authentication requirements. Nobody
	 * holds the button here, so with one it is refused as without security. */
	expect_got(1u, (const uint8_t[]){6, 2, 0, 6, 0, 5, 3}, 7u);
#else
	expect_got(1u, (const uint8_t[]){6, 2, 0, 6, 0, 5, 5}, 7u);
#endif
}

ZTEST(ble_conn, test_values_one_an_event_and_behind_answers)
{
	unsigned int values = 0u;

	zassert_equal(peer_write(H_BIKE_CFG, (const uint8_t[]){1, 0}, 2), 0u);
	for (unsigned int i = 0u; i < 20u; i++) {
		radiant_ble_ftms_notify_data();
		idle();
	}
	zassert_true(peer.n_got >= 18u, "%u values in 20 events", peer.n_got);
	values = peer.n_got;
	/* An answer has at most two values in front of it. */
	radiant_ble_ftms_notify_data();
	(void)event(2u, read_name, sizeof(read_name), 0, false);
	for (unsigned int i = 0u; i < 3u; i++) {
		radiant_ble_ftms_notify_data();
		idle();
	}
	for (; values < peer.n_got && peer.got[values][6] != 0x0Bu; values++) {
	}
	zassert_true(values < peer.n_got, "no answer in three events");
}

/* A stranger at the other end: any packet, any sequence bits, any damage. */
ZTEST(ble_conn, test_random_packets)
{
	unsigned int closed = 0u;

	for (unsigned int i = 0u; i < 300000u; i++) {
		uint8_t p[2 + 255];
		const uint8_t *ours;
		uint32_t r = peer_random();

		if (!ble_conn.on) {
			closed++;
			for (uint8_t k = 0u; k < sizeof(lldata); k++) {
				lldata[k] = (uint8_t)peer_random();
			}
			lldata[7] %= 9u;
			lldata[8] %= 7u;
			lldata[9] = 0u;
			lldata[10] = 6u + lldata[10] % 40u;
			lldata[11] = 0u;
			lldata[12] %= 3u; /* latency */
			lldata[13] = 0u;
			lldata[15] = 1u + lldata[15] % 12u;
			lldata[21] = 5u + lldata[21] % 12u;
			(void)ble_conn_open(lldata, peer_random(), now_ms);
			continue;
		}
		for (unsigned int k = 0u; k < 40u; k++) {
			p[k] = (uint8_t)peer_random();
		}
		if ((r & 7u) != 0u) {
			p[1] %= 28u;
		}
		if ((r & 8u) != 0u && p[1] > 4u) { /* a good frame round it */
			p[2] = p[1] - 4u;
			p[3] = 0u;
			p[4] = 4u + (uint8_t)(peer_random() % 3u);
			p[5] = 0u;
		}
		if ((r & 0x30u) != 0u) {
			ours = ble_conn_exchange(p, (r & 0xC0u) != 0u);
			zassert_true(ours[1] <= 27u);
			ble_conn.heard_at = ble_conn.anchor;
			ble_conn.heard_now = (r & 0xC0u) != 0u;
		}
		now_ms += 10u;
		ble_conn_event_over(now_ms);
		if (ble_conn.on) {
			zassert_true(ble_conn.channel < 37u);
			zassert_true(ble_conn.interval_us >= 7500u &&
				     ble_conn.interval_us <= 4000000u);
			ble_conn_poll();
		}
	}
	zassert_true(closed > 10u);
}
