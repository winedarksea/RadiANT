/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Corrupted heart-rate frames through CRC repair and the payload check: how
 * often does a wrong value get accepted? (Plan limit: no wrong heart rate.)
 *
 * Two halves. The stack half puts every frame on the fake radio in a tracked
 * window, as the PHY62xx backend would deliver it, and looks at what reaches
 * radiant_ant_on_message(). The model half makes the same decisions from the
 * same modules (radiant_crc_repair.c, radiant_frame.c,
 * radiant_profile_sanity.c) without a scheduler, fast enough for millions.
 * The stack half checks the model on every frame it sends.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "fake_radio.h"

#include "radiant_ant_internal.h"
#include <radiant/radiant_ant.h>
#include <radiant/radiant_channel.h>
#include <radiant/radiant_crc_repair.h>
#include <radiant/radiant_event.h>
#include <radiant/radiant_frame.h>
#include <radiant/radiant_profile_sanity.h>
#include <radiant/radiant_sched.h>
#include <radiant/radiant_wire.h>

#ifndef RXB_MODEL_FRAMES
#define RXB_MODEL_FRAMES 400000u
#endif
#define STACK_FRAMES 6000u

#define CH      0u
#define DEV     8265u /* the owner's strap, so its bytes */
#define TYPE_HR 0x78u
#define TT      0xF1u
#define PERIOD  8070u

/* After the four address bytes the engine matches: type, trans type, control,
 * d0..d7, CRC. */
#define RAW_LEN  13u
#define RAW_BITS (RAW_LEN * 8u)

/* ── The stack's end ────────────────────────────────────────────────────── */

static uint8_t  got[8];
static uint32_t n_got;
static uint32_t n_other_data;

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg == NULL || msg->data == NULL || msg->len < 9u) {
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID) {
		memcpy(got, &msg->data[1], 8u);
		n_got++;
	} else if (msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
		   msg->id == RADIANT_WIRE_MESG_BURST_DATA_ID) {
		n_other_data++;
	}
}

/* ── Frames and errors ──────────────────────────────────────────────────── */

static uint32_t rng;

static uint32_t rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

static const uint8_t addr[5] = {0xA6u, 0xC5u, DEV & 0xFFu, DEV >> 8, TYPE_HR};

static void raw_seal(uint8_t *raw, const uint8_t *a)
{
	uint16_t c = radiant_crc16(RADIANT_CRC_INIT, a, 5u);

	c = radiant_crc16(c, &raw[1], 10u);
	raw[11] = (uint8_t)(c >> 8);
	raw[12] = (uint8_t)c;
}

/* The n-th frame of a strap: pages 0, 2 and 3 with their toggle, a beat
 * clock, and a heart rate that wanders over 50..190. */
static void strap_frame(uint32_t n, uint8_t *raw)
{
	static const uint8_t page[4][4] = {
		{0u, 0xFFu, 0xFFu, 0xFFu}, {0u, 0xFFu, 0xFFu, 0xFFu},
		{2u, 0x01u, 0x34u, 0x12u}, {3u, 0x05u, 0x01u, 0x21u}};
	uint32_t hr = 50u + (n / 40u) % 141u;
	uint32_t beats = n * 246u * hr / 60000u;
	uint32_t t = beats * 60u * 1024u / hr;

	raw[0] = TYPE_HR;
	raw[1] = TT;
	raw[2] = RADIANT_CTRL_BROADCAST;
	memcpy(&raw[3], page[(n / 65u) % 4u], 4u);
	raw[3] |= ((n / 4u) & 1u) ? 0x80u : 0u;
	raw[7] = (uint8_t)t;
	raw[8] = (uint8_t)(t >> 8);
	raw[9] = (uint8_t)beats;
	raw[10] = (uint8_t)hr;
	raw_seal(raw, addr);
}

static void flip(uint8_t *raw, uint32_t bit)
{
	raw[bit / 8u] ^= (uint8_t)(0x80u >> (bit % 8u));
}

/* `k` different bits of the whole 13 bytes. */
static void err_weight(uint8_t *raw, uint32_t k)
{
	uint8_t done[RAW_LEN] = {0};

	while (k > 0u) {
		uint32_t bit = rnd() % RAW_BITS;

		if ((done[bit / 8u] & (0x80u >> (bit % 8u))) == 0u) {
			flip(done, bit);
			flip(raw, bit);
			k--;
		}
	}
}

/* Every bit alone, with probability p / 2^32. */
static void err_iid(uint8_t *raw, uint32_t p)
{
	for (uint32_t b = 0u; b < RAW_BITS; b++) {
		if (rnd() < p) {
			flip(raw, b);
		}
	}
}

/* What the strap showed on 2026-12-17: ones read as zeros inside runs of
 * ones. p for a one behind two ones, a tenth of it for any other bit. */
static void err_runs(uint8_t *raw, uint32_t p)
{
	uint8_t sent[RAW_LEN];
	uint32_t run = 0u;

	memcpy(sent, raw, RAW_LEN);
	for (uint32_t b = 0u; b < RAW_BITS; b++) {
		bool one = (sent[b / 8u] & (0x80u >> (b % 8u))) != 0u;

		if (rnd() < ((one && run >= 2u) ? p : p / 10u)) {
			flip(raw, b);
		}
		run = one ? run + 1u : 0u;
	}
}

/* Errors in clumps: 15 % of frames have one, of mean length 4, half of its
 * bits wrong. The case CRC repair is weakest in. */
static void err_burst(uint8_t *raw)
{
	uint32_t b = rnd() % RAW_BITS;

	if (rnd() % 100u >= 15u) {
		return;
	}
	flip(raw, b);
	while (rnd() % 4u != 0u && ++b < RAW_BITS) {
		if ((rnd() & 0x10000u) != 0u) {
			flip(raw, b);
		}
	}
}

/* A false sync: noise after the address, but for the type byte the backend
 * checks (without that, 255 of 256 never reach the stack). */
static void err_noise(uint8_t *raw)
{
	for (uint32_t i = 1u; i < RAW_LEN; i++) {
		raw[i] = (uint8_t)(rnd() >> 11);
	}
}

/* ── The model ──────────────────────────────────────────────────────────── */

enum verdict { DROPPED, CLEAN, REPAIRED };

/* What the clean frames held still (radiant_crc_repair_agrees()). NULL: the
 * repair alone, without that check. */
static struct radiant_crc_repair_history hist;

/* The backend's type check, then api_tracked_frame()'s rules for a broadcast
 * on a receive-only slave. Learns nothing: the caller does. */
static enum verdict model(const uint8_t *a, const uint8_t *raw, uint8_t tt,
			  const struct radiant_crc_repair_history *h, uint8_t *out)
{
	struct radiant_frame_wire w;
	struct radiant_frame f;
	uint16_t rx = (uint16_t)(((uint16_t)raw[11] << 8) | raw[12]);
	uint16_t c;
	bool bad;

	if (raw[0] != a[4]) {
		return DROPPED;
	}
	memset(&w, 0, sizeof(w));
	memcpy(w.addr, a, 5u);
	w.addr_len = 5u;
	memcpy(w.body, &raw[1], 10u);
	w.body_len = 10u;
	c = radiant_crc16(radiant_crc16(RADIANT_CRC_INIT, w.addr, 5u), w.body, 10u);
	bad = c != rx;
	if (bad) {
		int rc = radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, w.addr, 5u, w.body,
					    10u, rx);

		if (rc != RADIANT_CRC_REPAIR_BODY && rc != RADIANT_CRC_REPAIR_IN_CRC) {
			return DROPPED;
		}
	}
	if (radiant_frame_decode(RADIANT_FRAME_CFG_TRACKING, &w, RADIANT_FRAME_TRUSTED_CRC,
				 &f) != RADIANT_FRAME_OK ||
	    radiant_frame_msg_type(f.ctrl_byte) != RADIANT_MSG_BROADCAST || w.body[0] != tt) {
		return DROPPED;
	}
	if (bad && radiant_profile_sanity_implausible(TYPE_HR, f.payload, f.payload_len)) {
		return DROPPED;
	}
	if (bad && h != NULL && !radiant_crc_repair_agrees(h, CH, f.payload, f.payload_len)) {
		return DROPPED;
	}
	memcpy(out, f.payload, 8u);
	return bad ? REPAIRED : CLEAN;
}

struct tally {
	uint32_t n, right_clean, right_repaired, dropped;
	uint32_t wrong_clean, wrong_repaired; /* any payload byte wrong */
	uint32_t wrong_hr;                    /* the heart rate byte wrong */
	uint32_t wrong_hr_far;                /* by more than 10 bpm */
};

static void tally_add(struct tally *t, const uint8_t *sent, const uint8_t *raw)
{
	uint8_t out[8];
	enum verdict v = model(addr, raw, TT, &hist, out);

	t->n++;
	if (v == DROPPED) {
		t->dropped++;
	} else if (memcmp(out, &sent[3], 8u) == 0) {
		if (v == CLEAN) {
			t->right_clean++;
		} else {
			t->right_repaired++;
		}
	} else {
		if (v == CLEAN) {
			t->wrong_clean++;
		} else {
			t->wrong_repaired++;
		}
		if (out[7] != sent[10]) {
			int d = (int)out[7] - (int)sent[10];

			t->wrong_hr++;
			t->wrong_hr_far += (d > 10 || d < -10) ? 1u : 0u;
		}
	}
}

static void tally_print(const char *what, const struct tally *t)
{
	TC_PRINT("REPAIR %-9s n=%u clean=%u repaired=%u dropped=%u wrong_repaired=%u "
		 "wrong_clean=%u wrong_hr=%u wrong_hr_over_10=%u\n",
		 what, t->n, t->right_clean, t->right_repaired, t->dropped, t->wrong_repaired,
		 t->wrong_clean, t->wrong_hr, t->wrong_hr_far);
}

/* ── The suite ──────────────────────────────────────────────────────────── */

static void *setup(void)
{
	fake_radio_reset();
	zassert_equal(RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_init());
	zassert_true(radiant_crc_repair_ready());
	return NULL;
}

ZTEST_SUITE(rxb_repair, NULL, setup, NULL, NULL, NULL);

/* The failed frames a PB-03F heard from a Garmin stick on 2026-12-17 with the
 * receiver as the backend sets it (#21183, tt 1), and what was sent. */
static const struct {
	uint8_t heard[RAW_LEN];
	uint8_t sent[RAW_LEN];
} bench[] = {
	{{0x78, 0x01, 0x0A, 0x84, 0xFF, 0x00, 0x00, 0x12, 0x00, 0x12, 0x50, 0xF2, 0x89},
	 {0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x12, 0x00, 0x12, 0x50, 0xF2, 0x89}},
	{{0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x14, 0x01, 0x14, 0x50, 0x7F, 0xB6},
	 {0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x14, 0x00, 0x14, 0x50, 0x7F, 0xB6}},
	{{0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x03, 0x80, 0x03, 0x50, 0xAF, 0xD8},
	 {0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x03, 0x00, 0x03, 0x50, 0xAF, 0xD8}},
	{{0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x29, 0x00, 0x29, 0x52, 0x19, 0x10},
	 {0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x29, 0x00, 0x29, 0x50, 0x19, 0x10}},
	{{0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x04, 0x04, 0x04, 0x50, 0x67, 0x62},
	 {0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x04, 0x00, 0x04, 0x50, 0x67, 0x62}},
	{{0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x1D, 0x10, 0x1D, 0x50, 0x36, 0x59},
	 {0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x1D, 0x00, 0x1D, 0x50, 0x36, 0x59}},
	{{0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x04, 0x0E, 0x00, 0x0E, 0x50, 0xE0, 0x02},
	 {0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x0E, 0x00, 0x0E, 0x50, 0xE0, 0x02}},
	{{0x78, 0x01, 0x0A, 0x04, 0xFF, 0x01, 0x00, 0x0F, 0x00, 0x0F, 0x50, 0xA5, 0x87},
	 {0x78, 0x01, 0x0A, 0x04, 0xFF, 0x00, 0x00, 0x0F, 0x00, 0x0F, 0x50, 0xA5, 0x87}},
	/* False syncs: sent all zero marks "must be refused". */
	{{0xF1, 0x94, 0x66, 0x2A, 0xFA, 0xFA, 0x9E, 0x5F, 0x7F, 0x90, 0x3D, 0xA9, 0x06}, {0}},
	{{0x6C, 0xCB, 0xDC, 0x8D, 0x8D, 0x63, 0x0B, 0x5C, 0x9F, 0xF6, 0x8D, 0x29, 0x9D}, {0}},
	{{0x7C, 0x4B, 0x5C, 0x8D, 0x85, 0x73, 0x0F, 0x5C, 0x9E, 0xAA, 0x8A, 0x8B, 0x81}, {0}},
};

ZTEST(rxb_repair, test_bench_frames_are_repaired_right_or_refused)
{
	static const uint8_t a[5] = {0xA6u, 0xC5u, 0xBFu, 0x52u, TYPE_HR};

	for (size_t i = 0u; i < ARRAY_SIZE(bench); i++) {
		uint8_t out[8];
		enum verdict v = model(a, bench[i].heard, 1u, NULL, out);

		if (bench[i].sent[0] == 0u) {
			zassert_equal(DROPPED, v, "frame %u", (unsigned int)i);
		} else {
			zassert_equal(REPAIRED, v, "frame %u", (unsigned int)i);
			zassert_mem_equal(&bench[i].sent[3], out, 8u, "frame %u",
					  (unsigned int)i);
		}
	}
}

/* The repair alone. Exact, not sampled: every one-bit error the stack is shown is put right,
 * and no two-bit error is ever accepted. */
ZTEST(rxb_repair, test_one_bit_is_repaired_and_two_never_accepted)
{
	uint8_t sent[RAW_LEN];
	uint8_t raw[RAW_LEN];
	uint8_t out[8];

	for (uint32_t n = 0u; n < 5000u; n += 7u) {
		strap_frame(n, sent);
		for (uint32_t i = 0u; i < RAW_BITS; i++) {
			memcpy(raw, sent, RAW_LEN);
			flip(raw, i);
			if (i < 8u) {
				zassert_equal(DROPPED, model(addr, raw, TT, NULL, out));
				continue;
			}
			zassert_equal(REPAIRED, model(addr, raw, TT, NULL, out));
			zassert_mem_equal(&sent[3], out, 8u);
			if (n > 500u) {
				continue;
			}
			for (uint32_t j = i + 1u; j < RAW_BITS; j++) {
				flip(raw, j);
				zassert_equal(DROPPED, model(addr, raw, TT, NULL, out));
				flip(raw, j);
			}
		}
	}
}

/* The rates (the log's REPAIR lines are the record), and the bounds on them. */
ZTEST(rxb_repair, test_the_rate_of_wrong_values)
{
	static const char *const name[] = {"iid", "runs", "burst", "noise", "3 bits", "4 bits",
					   "5 bits", "6 bits", "7 bits"};
	struct tally t[ARRAY_SIZE(name)];
	uint8_t sent[RAW_LEN];
	uint8_t raw[RAW_LEN];

	memset(t, 0, sizeof(t));
	memset(&hist, 0, sizeof(hist));
	rng = 20261224u;
	for (uint32_t n = 0u; n < RXB_MODEL_FRAMES; n++) {
		strap_frame(n, sent);
		for (uint32_t m = 0u; m < ARRAY_SIZE(name); m++) {
			memcpy(raw, sent, RAW_LEN);
			switch (m) {
			case 0: /* 85 % of frames clean */
				err_iid(raw, 6710000u);
				break;
			case 1: /* likewise */
				err_runs(raw, 23500000u);
				break;
			case 2:
				err_burst(raw);
				break;
			case 3:
				err_noise(raw);
				break;
			default:
				err_weight(raw, m - 1u);
				break;
			}
			tally_add(&t[m], sent, raw);
		}
		radiant_crc_repair_note(&hist, CH, &sent[3], 8u);
	}
	for (uint32_t m = 0u; m < ARRAY_SIZE(name); m++) {
		tally_print(name[m], &t[m]);
	}
	/* The two strap-like mixes are at the strap's 82-88 % clean, or the
	 * record says something about another link. */
	for (uint32_t m = 0u; m < 3u; m++) {
		zassert_within((int)(t[m].right_clean / (t[m].n / 1000u)), 850, 30,
			       "%s: %u of %u clean", name[m], t[m].right_clean, t[m].n);
	}
	/* What the check against the clean frames (radiant_crc_repair_agrees())
	 * leaves. In 20 million frames a row, with it and without: wrong heart
	 * rates 0, 1 and 7 (10, 12 and 107), wrong payloads from clumps 32 (273),
	 * from three wrong bits 12,256 (81,462). This seed's 400,000 give 0, 0
	 * and 0 (0, 0 and 2), 1 (12) and 228 (1,660). Every limit but the first
	 * two fails this seed without the check; at 20 million all of them do. */
	for (uint32_t m = 0u; m < 3u; m++) {
		uint32_t max = m == 2u ? t[m].n / 1000000u + 1u : t[m].n / 4000000u;

		zassert_true(t[m].wrong_hr <= max, "%s: %u wrong heart rates, at most %u",
			     name[m], t[m].wrong_hr, max);
	}
	zassert_true(t[2].wrong_repaired <= t[2].n / 200000u + 1u, "%u wrong payloads",
		     t[2].wrong_repaired);
	/* 1 in 1,632 with the check. Without it 1 in 246 over these 13 bytes: a
	 * mean of 1 in 138 over the bits the stack is shown
	 * (radiant_crc_repair.h), less what the checks before this one refuse. */
	zassert_true(t[4].wrong_repaired <= t[4].n / 1333u, "%u wrong payloads",
		     t[4].wrong_repaired);
	zassert_true(t[4].wrong_repaired > 0u, "the check cannot fail");
}

/* ── The same through the stack ─────────────────────────────────────────── */

static void drain(void)
{
	(void)radiant_event_drain(0u);
}

static const struct fake_radio_arm *open_window(void)
{
	const struct fake_radio_arm *w;

	for (int i = 0; i < 20 && fake_radio_is_idle(); i++) {
		k_msleep(60);
	}
	w = fake_radio_last_arm();
	zassert_not_null(w);
	zassert_equal(FAKE_RADIO_ARM_RX, w->kind);
	zassert_false(w->terminated);
	return w;
}

/* Put 13 bytes on the air in the middle of the window, as the engine and the
 * backend present them: a wrong type byte never reaches the stack. */
static void air(const struct fake_radio_arm *w, const uint8_t *raw)
{
	struct fake_radio_air a;
	uint16_t rx = (uint16_t)(((uint16_t)raw[11] << 8) | raw[12]);
	uint16_t c;

	if (raw[0] == TYPE_HR) {
		fake_radio_air_init(&a);
		a.t_sync = w->t_open + (w->t_close - w->t_open) / 2u;
		memcpy(a.bytes, addr, 4u);
		memcpy(&a.bytes[4], raw, 11u);
		a.len = 15u;
		c = radiant_crc16(RADIANT_CRC_INIT, a.bytes, 15u);
		if (c != rx) {
			a.crc_bad = true;
			a.crc_rx_set = true;
			a.crc_rx = rx;
		}
		zassert_ok(fake_radio_air_add(&a));
	}
	fake_radio_advance_past_close(w->t_close);
	drain();
}

static void acquire(uint32_t n)
{
	static const uint8_t key[8] = {0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45};
	const struct fake_radio_arm *w;
	uint8_t raw[RAW_LEN];

	k_sched_lock();
	fake_radio_caps_preset_nrf();
	k_sched_unlock();
	(void)radiant_ant_stack_reset();
	k_sched_lock();
	fake_radio_reset();
	(void)radiant_radio_init(radiant_sched_radio_cbs(), NULL);
	(void)radiant_radio_enable();
	k_sched_unlock();

	zassert_ok(radiant_ant_network_address_set(0u, key));
	zassert_ok(radiant_ant_channel_assign(CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY, 0u,
					      0u));
	zassert_ok(radiant_ant_channel_id_set(CH, DEV, TYPE_HR, 0u));
	zassert_ok(radiant_ant_channel_period_set(CH, PERIOD));
	zassert_ok(radiant_ant_channel_radio_freq_set(CH, 57u));
	zassert_ok(radiant_ant_channel_open(CH));
	w = open_window();
	strap_frame(0u, raw);
	air(w, raw);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	/* The stack forgets at an acquisition, and does not learn from its frame.
	 * Then some clean frames, so that repairs have something to agree with. */
	radiant_crc_repair_forget(&hist, CH);
	for (uint32_t i = 0u; i < 10u; i++) {
		strap_frame(n + i, raw);
		air(open_window(), raw);
		radiant_crc_repair_note(&hist, CH, &raw[3], 8u);
	}
}

ZTEST(rxb_repair, test_the_stack_decides_as_the_model)
{
	uint32_t accepted = 0u;
	uint32_t repaired = 0u;
	uint32_t wrong = 0u;
	uint32_t repaired_by_stack = 0u;

	memset(&hist, 0, sizeof(hist));
	rng = 77u;
	for (uint32_t n = 0u; n < STACK_FRAMES; n++) {
		uint8_t sent[RAW_LEN];
		uint8_t raw[RAW_LEN];
		uint8_t want[8];
		enum verdict v;
		uint32_t before;
		uint32_t rep;

		if (n % 40u == 0u) { /* the fake radio's logs are bounded */
			acquire(n);
		}
		strap_frame(n, sent);
		memcpy(raw, sent, RAW_LEN);
		switch (n % 6u) {
		case 0:
			break; /* a clean one, so the channel stays */
		case 1:
			err_burst(raw);
			break;
		case 2:
			err_weight(raw, 1u);
			break;
		case 3:
			err_weight(raw, 3u);
			break;
		case 4:
			err_noise(raw);
			raw[1] = TT;
			raw[2] = RADIANT_CTRL_BROADCAST;
			break;
		default:
			err_runs(raw, 90000000u);
			break;
		}
		v = model(addr, raw, TT, &hist, want);
		before = n_got;
		rep = radiant_api_stats_get()->crc_repaired;
		air(open_window(), raw);
		rep = radiant_api_stats_get()->crc_repaired - rep;

		zassert_equal(v == DROPPED ? 0u : 1u, n_got - before, "frame %u: model %d", n,
			      (int)v);
		zassert_equal(v == REPAIRED ? 1u : 0u, rep, "frame %u: model %d", n, (int)v);
		if (v != DROPPED) {
			zassert_mem_equal(want, got, 8u, "frame %u", n);
			accepted++;
			repaired += v == REPAIRED ? 1u : 0u;
			wrong += memcmp(got, &sent[3], 8u) != 0 ? 1u : 0u;
		}
		if (v == CLEAN) {
			radiant_crc_repair_note(&hist, CH, want, 8u);
		}
		repaired_by_stack += rep;
	}
	TC_PRINT("REPAIR stack n=%u accepted=%u repaired=%u wrong=%u\n", STACK_FRAMES, accepted,
		 repaired, wrong);
	zassert_true(repaired_by_stack > STACK_FRAMES / 10u, "the repair path hardly ran");
	zassert_equal(0u, n_other_data);
	zassert_equal(0u, fake_radio_viol_count(), "%s",
		      fake_radio_viol_name(fake_radio_viol(0)->code));
}
