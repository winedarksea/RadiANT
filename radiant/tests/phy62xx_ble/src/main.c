/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The PB-03F's Bluetooth link (port/phy62xx/ble/ble_link.c). The test is the
 * radio (ble_radio.h), the clock and the central.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_port.h>

#include "app_board.h"
#include "ble_att.h"
#include "ble_conn.h"
#include "ble_link.h"
#include "ble_radio.h"
#include "phy62xx_app_board.h"

#define INTERVAL 24u /* 30 ms */
#define INTERVAL_US (INTERVAL * 1250u)

static const uint8_t own[6] = {0x56, 0x9D, 0x52, 0x44, 0x41, 0xD2};
static const uint8_t adv_data[] = {2, 0x01, 0x06};
static const uint8_t scan_data[] = {3, 0x09, 'P', 'B'};

/* ── The radio ────────────────────────────────────────────────────────── */

struct ble_radio_stats ble_radio_stats;
int32_t ble_radio_trim;

static uint32_t now; /* ticks */
static struct {
	enum { OFF, SENDING, LISTENING, WAITING } doing;
	uint8_t channel;
	uint32_t access, crc_init;
	uint8_t sent[40];  /* the last one */
	bool answered;     /* it was an answer */
	uint32_t open, close;
	bool too_late;     /* refuse the next answer */
	unsigned int tunes, stops;
} radio;

void ble_radio_start(void)
{
	memset(&radio, 0, sizeof(radio));
}

uint32_t ble_radio_ticks(void)
{
	return now;
}

uint32_t radiant_port_uptime_ms(void)
{
	return now / BLE_T(1000u);
}

static void idle_first(void)
{
	zassert_equal(radio.doing, OFF, "the radio is busy (%d)", radio.doing);
}

void ble_radio_tune(uint8_t channel, uint32_t access, uint32_t crc_init)
{
	idle_first();
	radio.channel = channel;
	radio.access = access;
	radio.crc_init = crc_init;
	radio.tunes++;
}

void ble_radio_send(const uint8_t *pdu)
{
	idle_first();
	zassert_true(pdu[1] <= BLE_PDU_MAX);
	memcpy(radio.sent, pdu, 2u + pdu[1]);
	radio.answered = false;
	radio.doing = SENDING;
}

bool ble_radio_answer(const uint8_t *pdu)
{
	idle_first();
	if (radio.too_late) {
		radio.too_late = false;
		return false;
	}
	ble_radio_send(pdu);
	radio.answered = true;
	return true;
}

void ble_radio_listen(uint32_t us)
{
	idle_first();
	radio.open = now;
	radio.close = now + BLE_T(us);
	radio.doing = LISTENING;
}

void ble_radio_listen_at(uint32_t open, uint32_t close)
{
	idle_first();
	radio.open = open;
	radio.close = close;
	radio.doing = WAITING;
}

void ble_radio_stop(void)
{
	radio.doing = OFF;
	radio.stops++;
}

static char console[1024]; /* what was printed, since the last clear */

void app_board_printf(const char *fmt, ...)
{
	size_t n = strlen(console);
	va_list ap;

	va_start(ap, fmt);
	(void)vsnprintf(&console[n], sizeof(console) - n, fmt, ap);
	va_end(ap);
}

void app_board_status(void)
{
}

int32_t app_console_number(const char *p)
{
	return (int32_t)strtol(p, NULL, 10);
}

/* Ours is out. */
static void sent(void)
{
	zassert_equal(radio.doing, SENDING);
	now += BLE_T(8u * (10u + radio.sent[1]) + BLE_DONE_US);
	radio.doing = OFF;
	ble_link_sent();
}

static void silence(void)
{
	zassert_true(radio.doing == LISTENING || radio.doing == WAITING);
	now = radio.close;
	radio.doing = OFF;
	ble_link_silent();
}

/* A packet whose preamble starts at `start`. */
static void heard(const uint8_t *pdu, bool good, uint32_t start)
{
	zassert_true(radio.doing == LISTENING || radio.doing == WAITING);
	now = start + BLE_T(8u * (10u + pdu[1]) + BLE_DONE_US);
	radio.doing = OFF;
	ble_link_heard(pdu, good, ble_packet_start(now, pdu[1]));
}

/* ── The central ──────────────────────────────────────────────────────── */

static const uint8_t lldata[22] = {0x11, 0x22, 0x33, 0x44, 0xAA, 0xBB, 0xCC, 2, 4, 0, INTERVAL,
				   0, 0, 0, 200, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0x1F, 7};
static uint8_t peer_sn, peer_nesn;

/* Everything up to the listening behind an advertisement. */
static void advertised(void)
{
	for (unsigned int i = 0u; i < 1000u && radio.doing == OFF; i++) {
		ble_link_poll();
		if (radio.doing == OFF) {
			now += BLE_T(1000u);
		}
	}
	sent();
	zassert_equal(radio.doing, LISTENING);
}

static void request(uint8_t type, const uint8_t *to, const uint8_t *data, uint8_t len, bool good)
{
	uint8_t p[2 + 37] = {0};

	p[0] = type | 0xC0u;
	p[1] = 12u + len;
	memset(&p[2], 0x77, 6u);
	memcpy(&p[8], to, 6u);
	if (len != 0u) {
		memcpy(&p[14], data, len);
	}
	heard(p, good, now + BLE_T(150u - BLE_DONE_US));
}

/* Returns the planned start of the first event's window. */
static uint32_t connect(void)
{
	uint32_t end;

	peer_sn = peer_nesn = 0u;
	advertised();
	request(5u, own, lldata, sizeof(lldata), true);
	zassert_equal(radio.doing, OFF, "a connect request has no answer");
	end = now - BLE_T(BLE_DONE_US);
	ble_link_poll();
	zassert_true(ble_conn.on);
	zassert_equal(radio.doing, WAITING);
	return end + BLE_T(1250u + 4u * 1250u);
}

/* The peer's empty packet, off_us from the plan, and our answer to it. */
static void event(int32_t off_us)
{
	uint8_t p[2];
	uint32_t start = ble_conn.anchor + (uint32_t)(off_us * (int32_t)BLE_TICKS_PER_US);

	p[0] = 1u | (uint8_t)(peer_nesn << 2) | (uint8_t)(peer_sn << 3);
	p[1] = 0u;
	zassert_equal(radio.doing, WAITING);
	heard(p, true, start);
	if (radio.doing != SENDING) {
		return;
	}
	zassert_true(radio.answered);
	if (((radio.sent[0] >> 2) & 1u) != peer_sn) {
		peer_sn ^= 1u;
	}
	if (((radio.sent[0] >> 3) & 1u) == peer_nesn) {
		peer_nesn ^= 1u;
	}
	sent();
}

static const struct ble_att_attr table[] = {BLE_ATT_SERVICE(0x1800u)};
static uint8_t nothing(uint16_t *uuid, uint8_t *out)
{
	ARG_UNUSED(uuid);
	ARG_UNUSED(out);
	return 0u;
}
static unsigned int n_closed;
static void closed(void)
{
	n_closed++;
}
static const struct ble_att_server server = {
	.table = table, .count = 1u, .indication = nothing, .notification = nothing, .closed = closed};

static uint32_t begin_at;

static void before(void *f)
{
	ARG_UNUSED(f);
	/* A test may leave a connection, or an operation: both end here. */
	ble_conn_close(0u);
	for (unsigned int i = 0u; i < 4u; i++) {
		radio.doing = OFF;
		ble_link_silent();
		radio.doing = OFF;
		ble_link_poll();
	}
	radio.doing = OFF;
	ble_link_silent();
	(void)phy62xx_app_command("A 0");
	ble_link_poll();
	(void)phy62xx_app_command("A 1");
	/* Another time in each, one of them just before the clock starts again. */
	begin_at += 0x3FFFFF00u;
	now = begin_at;
	zassert_true(ble_att_init(&server));
	ble_link_init(own, adv_data, sizeof(adv_data), scan_data, sizeof(scan_data));
	n_closed = 0u;
}

ZTEST_SUITE(phy62xx_ble, NULL, NULL, before, NULL, NULL);

/* ── The times ────────────────────────────────────────────────────────── */

ZTEST(phy62xx_ble, test_answer_is_150_us_after_the_end)
{
	static const uint8_t lens[] = {0u, 12u, 27u, 34u, 37u};
	static const uint32_t starts[] = {0u, 1000003u, 0xFFFFFF00u};

	ARRAY_FOR_EACH(lens, i) {
		ARRAY_FOR_EACH(starts, k) {
			uint32_t end = starts[k] + BLE_T(80u + 8u * lens[i]);
			uint32_t done = end + BLE_T(BLE_DONE_US);
			/* The real preamble follows the extra byte, and 5 us that were
			 * measured on the bench (2026-12-30). */
			uint32_t air = ble_answer_trigger(done) + BLE_T(BLE_SETTLE_US + 13u);

			zassert_equal(air - end, BLE_T(150u));
			zassert_equal(ble_packet_start(done, lens[i]), starts[k]);
			/* What is left for the answer to be made in. */
			zassert_true(ble_answer_trigger(done) - done >= BLE_T(50u));
		}
	}
}

/* Vol 6, Part B, 3.2: channel 23 (0b010111) starts the register at 1, 0, 1, 0,
 * 1, 1, 1 in positions 0 to 6. */
ZTEST(phy62xx_ble, test_whitening_and_frequency)
{
	zassert_equal(ble_whitening(23u), 0x75u);
	zassert_equal(ble_whitening(37u), 0x53u);
	zassert_equal(ble_whitening(0u), 0x01u);
	zassert_equal(ble_rf(37u), 2u);
	zassert_equal(ble_rf(0u), 4u);
	zassert_equal(ble_rf(10u), 24u);
	zassert_equal(ble_rf(38u), 26u);
	zassert_equal(ble_rf(11u), 28u);
	zassert_equal(ble_rf(36u), 78u);
	zassert_equal(ble_rf(39u), 80u);
}

/* ── Advertising ──────────────────────────────────────────────────────── */

ZTEST(phy62xx_ble, test_advertises_on_three_channels)
{
	uint32_t first = now;

	for (unsigned int round = 0u; round < 3u; round++) {
		for (uint8_t c = 37u; c <= 39u; c++) {
			advertised();
			zassert_equal(radio.channel, c);
			zassert_equal(radio.access, 0x8E89BED6u);
			zassert_equal(radio.crc_init, 0x555555u);
			zassert_equal(radio.sent[0], 0x40u);
			zassert_equal(radio.sent[1], 6u + sizeof(adv_data));
			zassert_mem_equal(&radio.sent[2], own, 6u);
			zassert_mem_equal(&radio.sent[8], adv_data, sizeof(adv_data));
			/* A request's access address ends 190 us after ours did. */
			zassert_true(radio.close - now > BLE_T(190u - BLE_DONE_US));
			silence();
		}
	}
	zassert_between_inclusive(now - first, BLE_T(200000u), BLE_T(240000u));
}

ZTEST(phy62xx_ble, test_scan_request)
{
	uint8_t other[6];

	memcpy(other, own, 6u);
	other[5] ^= 1u;
	advertised();
	request(3u, own, NULL, 0u, true);
	zassert_equal(radio.doing, SENDING);
	zassert_true(radio.answered);
	zassert_equal(radio.sent[0], 0x44u);
	zassert_mem_equal(&radio.sent[2], own, 6u);
	zassert_mem_equal(&radio.sent[8], scan_data, sizeof(scan_data));
	sent();
	advertised(); /* and on */
	zassert_equal(radio.channel, 38u);
	/* Not ours, broken, or of the wrong length: no answer. */
	request(3u, other, NULL, 0u, true);
	zassert_equal(radio.doing, OFF);
	advertised();
	request(3u, own, NULL, 0u, false);
	zassert_equal(radio.doing, OFF);
	advertised();
	request(3u, own, lldata, 1u, true);
	zassert_equal(radio.doing, OFF);
	advertised();
	request(5u, own, lldata, 21u, true);
	ble_link_poll();
	zassert_false(ble_conn.on);
}

ZTEST(phy62xx_ble, test_late_scan_answer_is_given_up)
{
	advertised();
	radio.too_late = true;
	request(3u, own, NULL, 0u, true);
	zassert_equal(radio.doing, OFF);
	advertised();
	zassert_equal(radio.channel, 38u);
}

/* ── A connection ─────────────────────────────────────────────────────── */

ZTEST(phy62xx_ble, test_connects_and_follows)
{
	uint32_t at = connect();
	uint8_t channel = 0u;

	zassert_equal(ble_conn.anchor, at);
	zassert_equal(radio.access, 0x44332211u);
	zassert_equal(radio.crc_init, 0xCCBBAAu);
	/* It listens before the window and until its last packet's address. */
	zassert_true((int32_t)(at - radio.open) >= (int32_t)BLE_T(BLE_LISTEN_US));
	zassert_true((int32_t)(radio.close - (at + BLE_T(2500u + 40u))) > 0);
	event(700);
	at += BLE_T(700u);
	for (unsigned int i = 1u; i < 40u; i++) {
		ble_link_poll();
		at += BLE_T(INTERVAL_US);
		channel = (uint8_t)((7u * (i + 1u)) % 37u);
		zassert_equal(ble_conn.anchor, at, "event %u", i);
		zassert_equal(radio.channel, channel);
		zassert_true(radio.close - radio.open < BLE_T(400u));
		event((i & 1u) != 0u ? 30 : -30);
		at += (i & 1u) != 0u ? BLE_T(30u) : 0u - BLE_T(30u);
	}
	zassert_true(ble_conn.on);
	zassert_equal(ble_conn.event, 39u);
}

ZTEST(phy62xx_ble, test_missed_events_widen_the_window)
{
	uint32_t width;

	(void)connect();
	event(0);
	ble_link_poll();
	width = radio.close - radio.open;
	for (unsigned int i = 0u; i < 20u; i++) {
		silence();
		ble_link_poll();
	}
	zassert_true(radio.close - radio.open > width + BLE_T(400u));
	event(200);
	ble_link_poll();
	zassert_equal(radio.close - radio.open, width);
}

ZTEST(phy62xx_ble, test_silence_ends_it)
{
	(void)connect();
	event(0);
	for (unsigned int i = 0u; i < 100u && ble_conn.on; i++) {
		ble_link_poll();
		if (radio.doing == WAITING) {
			silence();
		}
	}
	zassert_false(ble_conn.on);
	zassert_equal(ble_conn.reason, BLE_REASON_TIMEOUT);
	zassert_equal(n_closed, 1u);
	if (radio.doing == OFF) {
		advertised();
	} else {
		sent();
	}
	zassert_equal(radio.channel, 37u);
	zassert_equal(radio.access, 0x8E89BED6u);
}

/* The main loop was away for three events and some of a fourth. */
ZTEST(phy62xx_ble, test_busy_main_loop)
{
	uint32_t at;

	(void)connect();
	event(0);
	ble_link_poll();
	event(0);
	at = ble_conn.anchor;
	now = at + BLE_T(3u * INTERVAL_US + INTERVAL_US / 2u);
	for (unsigned int i = 0u; i < 8u && radio.doing == OFF; i++) {
		ble_link_poll();
	}
	zassert_equal(radio.doing, WAITING);
	zassert_equal(ble_conn.anchor, at + BLE_T(4u * INTERVAL_US));
	zassert_equal(ble_conn.event, 5u);
	zassert_equal(radio.channel, (7u * 6u) % 37u);
	event(0);
	zassert_true(ble_conn.on);
}

/* It goes on answering while an event is waited for: the queues are for both. */
ZTEST(phy62xx_ble, test_works_between_events)
{
	const uint8_t version[] = {3u | 0u, 6u, 0x0C, 0x0C, 0xFF, 0xFF, 0, 0};

	(void)connect();
	heard(version, true, ble_conn.anchor);
	sent();
	peer_sn = 1u;
	peer_nesn = 1u;
	ble_link_poll();
	ble_link_poll();
	zassert_equal(radio.doing, WAITING);
	event(0);
	zassert_equal(radio.sent[1], 6u, "our version");
	zassert_equal(radio.sent[2], 0x0Cu);
}

/* A packet out of its place is not answered and does not move the plan. */
ZTEST(phy62xx_ble, test_stale_packet)
{
	uint32_t at;

	(void)connect();
	event(0);
	ble_link_poll();
	at = ble_conn.anchor;
	(void)phy62xx_app_command("Z"); /* the counters are the tests' together */
	event(-1000);
	zassert_equal(radio.doing, OFF);
	ble_link_poll();
	zassert_equal(ble_conn.anchor, at + BLE_T(INTERVAL_US));
	/* It counts as missed too, as on the CH572. */
	console[0] = '\0';
	(void)phy62xx_app_command("B");
	zassert_not_null(strstr(console, " missed 1 "), "%s", console);
	zassert_not_null(strstr(console, " stale 1 "), "%s", console);
}

/* No answer went out: the same packet with the same number in the next event. */
ZTEST(phy62xx_ble, test_late_answer_is_sent_again)
{
	uint8_t first;

	(void)connect();
	radio.too_late = true;
	event(0);
	zassert_equal(radio.doing, OFF);
	ble_link_poll();
	event(0);
	first = radio.sent[0];
	zassert_equal((first >> 3) & 1u, 0u, "not a new packet");
	zassert_equal((first >> 2) & 1u, 1u, "the first one, once");
	ble_link_poll();
	event(0);
	zassert_equal((radio.sent[0] >> 3) & 1u, 1u);
	zassert_equal((radio.sent[0] >> 2) & 1u, 0u);
}

ZTEST(phy62xx_ble, test_broken_packet_is_answered)
{
	const uint8_t p[2] = {1u, 0u};

	(void)connect();
	event(0);
	ble_link_poll();
	heard(p, false, ble_conn.anchor);
	zassert_equal(radio.doing, SENDING);
	zassert_equal((radio.sent[0] >> 2) & 1u, 1u, "it still waits for the second");
}

/* ── The radio's faults ───────────────────────────────────────────────── */

ZTEST(phy62xx_ble, test_interrupt_that_never_came)
{
	uint32_t from;

	(void)connect();
	event(0);
	ble_link_poll();
	from = radio.close;
	now = from + BLE_T(1000u);
	ble_link_poll();
	zassert_equal(radio.stops, 0u, "too soon");
	now = from + BLE_T(6000u);
	ble_link_poll();
	zassert_equal(radio.stops, 1u);
	ble_link_poll();
	zassert_equal(radio.doing, OFF, "the radio may still be at it");
	now += BLE_T(6000u);
	ble_link_poll();
	ble_link_poll();
	zassert_equal(radio.doing, WAITING);
	zassert_equal(ble_conn.event, 2u);
	event(0);
	zassert_true(ble_conn.on);

	/* The same without a connection. */
	ble_conn_close(0u);
	ble_link_poll();
	zassert_equal(radio.doing, SENDING);
	now += BLE_T(8000u);
	ble_link_poll();
	now += BLE_T(8000u);
	ble_link_poll();
	advertised();
}

/* Before the RAM loader takes over. */
ZTEST(phy62xx_ble, test_off)
{
	(void)connect();
	phy62xx_app_radio_off();
	zassert_equal(radio.doing, OFF);
	zassert_equal(radio.stops, 1u);
}

/* ── What a stranger sends ────────────────────────────────────────────── */

static uint32_t fifo_word, fifo_reads;

/* The header's word first, then words that count. */
static uint32_t fifo_next(void)
{
	return fifo_reads++ == 0u ? fifo_word : fifo_reads;
}

static enum ble_took take(uint8_t len, int have, uint32_t *words, uint32_t room)
{
	fifo_word = 0x40u | ((uint32_t)len << 8);
	fifo_reads = 0u;
	return ble_take(words, room, have, fifo_next);
}

ZTEST(phy62xx_ble, test_take_bounds)
{
	/* The room ble_radio.c has, with a word behind it that must stay. */
	uint32_t words[(2u + BLE_PDU_MAX + 3u + 3u) / 4u + 1u];
	const uint32_t room = ARRAY_SIZE(words) - 1u;

	words[room] = 0x5AA55AA5u;
	for (unsigned int len = 0u; len <= 255u; len++) {
		uint32_t need = (2u + len + 3u + 3u) / 4u;
		enum ble_took got = take((uint8_t)len, 64, words, room);
		bool ok = got == BLE_TOOK_ALL;

		zassert_equal(got, len <= BLE_PDU_MAX ? BLE_TOOK_ALL : BLE_TOOK_HEADER, "len %u",
			      len);
		zassert_equal((words[0] >> 8) & 0xFFu, len);
		zassert_equal(fifo_reads, ok ? need : 1u, "len %u", len);
		zassert_true(need <= room || !ok, "len %u", len);
	}
	zassert_equal(words[room], 0x5AA55AA5u);
	/* Not all there: the data's words and the two of the signal's. */
	zassert_equal(take(37u, 12, words, room), BLE_TOOK_NOTHING);
	zassert_equal(fifo_reads, 1u);
	zassert_equal(take(37u, 13, words, room), BLE_TOOK_ALL);
	zassert_equal(take(0u, 0, words, room), BLE_TOOK_NOTHING);
	zassert_equal(take(0u, -1, words, room), BLE_TOOK_NOTHING);
	zassert_equal(fifo_reads, 0u, "an empty FIFO was read");
}

/* What arrived is never silence: the peer is owed an answer. */
ZTEST(phy62xx_ble, test_how_a_receive_ended)
{
	zassert_equal(ble_end_of(false, false, BLE_TOOK_NOTHING), BLE_END_SILENT);
	zassert_equal(ble_end_of(false, true, BLE_TOOK_NOTHING), BLE_END_BROKEN);
	zassert_equal(ble_end_of(true, false, BLE_TOOK_ALL), BLE_END_GOOD);
	zassert_equal(ble_end_of(true, false, BLE_TOOK_HEADER), BLE_END_GOOD);
	zassert_equal(ble_end_of(true, false, BLE_TOOK_NOTHING), BLE_END_BROKEN);
}

/* A peer that never agreed on longer packets and sends one: answered each time,
 * not acknowledged, and what it acknowledges of ours counts. */
ZTEST(phy62xx_ble, test_too_long_a_packet)
{
	(void)connect();
	event(0);
	for (unsigned int i = 0u; i < 4u; i++) {
		const uint8_t p[2] = {1u | (uint8_t)(peer_nesn << 2) | (uint8_t)(peer_sn << 3),
				      i < 2u ? 251u : 28u};

		ble_link_poll();
		zassert_equal(radio.doing, WAITING);
		heard(p, true, ble_conn.anchor);
		zassert_equal(radio.doing, SENDING, "no answer");
		zassert_equal((radio.sent[0] >> 2) & 1u, peer_sn, "acknowledged");
		zassert_equal((radio.sent[0] >> 3) & 1u, peer_nesn, "its acknowledgement was lost");
		peer_nesn ^= 1u;
		sent();
		zassert_true(ble_conn.on);
	}
	/* One it may send is taken after that. */
	ble_link_poll();
	event(0);
	zassert_equal((radio.sent[0] >> 2) & 1u, peer_sn, "not acknowledged");
}

ZTEST(phy62xx_ble, test_trim_is_clamped)
{
	const uint32_t done = 1000000u;
	const uint32_t at = ble_answer_trigger(done);

	zassert_equal(ble_answer_at(done, 0), at);
	zassert_equal(ble_answer_at(done, -7), at - 7u);
	zassert_equal(ble_answer_at(done, BLE_TRIM_MAX), at + BLE_TRIM_MAX);
	zassert_equal(ble_answer_at(done, INT32_MAX), at + BLE_TRIM_MAX);
	zassert_equal(ble_answer_at(done, INT32_MIN), at - BLE_TRIM_MAX);
}

/* A connect request that no central may send is not followed, and the
 * advertising goes on. */
ZTEST(phy62xx_ble, test_hostile_connect_requests)
{
	static const struct {
		uint8_t at, v;
	} bad[] = {
		{7, 0},        /* no window */
		{7, 9},        /* over 10 ms */
		{9, 1},        /* an offset beyond the interval */
		{10, 0},       /* no interval */
		{12, 200},     /* a latency the timeout does not outlast */
		{13, 2},       /* over 499 events of latency */
		{14, 0},       /* no timeout */
		{21, 0xE1},    /* hop 1 */
		{21, 17},
		{16, 0xFF},    /* with the next four: no channel */
	};

	ARRAY_FOR_EACH(bad, i) {
		uint8_t d[22];

		memcpy(d, lldata, sizeof(d));
		d[bad[i].at] = bad[i].v;
		if (bad[i].at == 16u) {
			memset(&d[16], 0, 5u);
		}
		advertised();
		request(5u, own, d, sizeof(d), true);
		ble_link_poll();
		zassert_false(ble_conn.on, "case %u", (unsigned int)i);
		zassert_equal(radio.access, 0x8E89BED6u);
		if (radio.doing == SENDING) {
			sent();
			silence();
		}
	}
}

/* The central's control packets, over the radio. */
static void control(const uint8_t *d, uint8_t len)
{
	uint8_t p[2 + 27];

	p[0] = 3u | (uint8_t)(peer_nesn << 2) | (uint8_t)(peer_sn << 3);
	p[1] = len;
	memcpy(&p[2], d, len);
	heard(p, true, ble_conn.anchor);
	zassert_equal(radio.doing, SENDING);
	if (((radio.sent[0] >> 2) & 1u) != peer_sn) {
		peer_sn ^= 1u;
	}
	if (((radio.sent[0] >> 3) & 1u) == peer_nesn) {
		peer_nesn ^= 1u;
	}
	sent();
	ble_link_poll();
}

ZTEST(phy62xx_ble, test_encryption_is_refused)
{
	const uint8_t req[23] = {0x03};

	(void)connect();
	event(0);
	ble_link_poll();
	control(req, sizeof(req));
	event(0);
	zassert_equal(radio.sent[1], 2u);
	zassert_equal(radio.sent[2], 0x0Du, "LL_REJECT_IND");
	zassert_equal(radio.sent[3], 0x1Au, "unsupported");
	zassert_true(ble_conn.on);
}

/* A new channel map and new parameters wait for their instant. */
ZTEST(phy62xx_ble, test_changes_at_their_instant)
{
	const uint8_t map[8] = {0x01, 0x03, 0, 0, 0, 0, 5, 0}; /* channels 0 and 1 */
	/* Window 1.25 ms, offset 2.5 ms, interval 50 ms, latency 1, 4 s. */
	const uint8_t upd[12] = {0x00, 1, 2, 0, 40, 0, 1, 0, 144, 1, 8, 0};

	(void)connect();
	event(0);
	ble_link_poll();
	control(map, sizeof(map));
	control(upd, sizeof(upd));
	while (ble_conn.event < 8u) {
		zassert_equal(ble_conn.interval_us, INTERVAL_US);
		if (ble_conn.event >= 5u) {
			zassert_true(radio.channel < 2u, "event %u", ble_conn.event);
		}
		event(0);
		ble_link_poll();
	}
	zassert_equal(ble_conn.interval_us, 50000u);
	zassert_equal(ble_conn.latency, 1u);
	zassert_equal(ble_conn.maps, 1u);
	zassert_equal(ble_conn.updates, 1u);
}
