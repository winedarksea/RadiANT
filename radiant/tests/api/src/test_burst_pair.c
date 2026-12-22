/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_burst_pair.c - bursts to two masters of one period whose slots lie close
 * together (bench 2026-12-22: two tires 1.2 to 1.6 ms apart, packet 0 to the
 * first never acknowledged). Joins the api suite.
 *
 * The stack is real down to the HAL. Each master is modelled on the air as a
 * RadiANT component behaves: a beacon each slot, a reply window RADIANT_TRANSFER_
 * SLOT_REPLY_US after it, stop-and-wait acknowledgements with their repeats, and
 * a two-packet answering burst in the slot after a command. It hears only frames
 * on its own address, and loses one that another master's frame overlaps.
 *
 * Clean-room; see docs/decisions.md#adr-0002.
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <string.h>

#include "fake_radio.h"

#include "radiant_ant_internal.h"
#include "radiant_ant_priv.h"
#include <radiant/radiant_ant.h>
#include <radiant/radiant_channel.h>
#include <radiant/radiant_event.h>
#include <radiant/radiant_frame.h>
#include <radiant/radiant_sched.h>
#include <radiant/radiant_transfer.h>
#include <radiant/radiant_wire.h>

/* test_api.c: the host's transfer terminals per channel. */
extern uint32_t api_ev_xfer_ok[RADIANT_CHANNEL_COUNT];
extern uint32_t api_ev_xfer_fail[RADIANT_CHANNEL_COUNT];

#define PAIR_COUNTS   4096u
#define PAIR_PERIOD   125000u
#define PAIR_DEVTYPE  0x65u
#define PAIR_TT       5u
#define PAIR_RF       57u
#define PAIR_AIR_LEN  15u
/* Preamble and address before t_sync, body and CRC after it, at 1 Mbit/s. */
#define PAIR_AIR_HEAD 48u
#define PAIR_AIR_TAIL 96u
#define PAIR_GUARD    RADIANT_TRANSFER_ACK_GUARD_US
#define PAIR_LOOK     700u /* a master's frame is queued this long before it is due */
/* A window's reply reserve and three packets of burst air (ADR 0021). */
#define PAIR_HELD     14700u
#define PAIR_TRIES    8u

enum { M_IDLE = 0, M_NEXT, M_ANSWER };

struct master {
	uint16_t       dev;
	radiant_time_t beacon;    /* its next slot */
	radiant_time_t last;      /* its last slot */
	uint8_t        state;
	radiant_time_t win;       /* centre of the window it listens in */
	radiant_time_t win_lo, win_hi;
	/* A burst coming in. */
	bool           in_open, in_last;
	uint8_t        in_ctrl, ack_repeats;
	radiant_time_t ack_at;
	/* Its answer. */
	bool           answer;
	uint8_t        out_i, out_tries, out_ctrl;
	radiant_time_t out_at;
	/* What it did. */
	uint32_t       cmds, answers, answers_failed, lost_on_air;
	radiant_time_t air[8];
	uint32_t       n_air;
};

static struct master mm[2];
static uint32_t      ev_seen;
static uint8_t       blocks[2][3][8];
static uint8_t       next_blk[2];

static bool overlaps(radiant_time_t a, radiant_time_t b)
{
	const int64_t d = (int64_t)(a - b);

	return d < (int64_t)(PAIR_AIR_HEAD + PAIR_AIR_TAIL) &&
	       d > -(int64_t)(PAIR_AIR_HEAD + PAIR_AIR_TAIL);
}

static bool on_air_near(const struct master *m, radiant_time_t t)
{
	for (uint32_t i = 0u; i < ARRAY_SIZE(m->air); i++) {
		if (m->air[i] != 0u && overlaps(m->air[i], t)) {
			return true;
		}
	}
	return false;
}

static void send(struct master *m, uint8_t ctrl, radiant_time_t t)
{
	uint8_t f[PAIR_AIR_LEN] = {
		RADIANT_NET_ADDR_ANT_PLUS_0, RADIANT_NET_ADDR_ANT_PLUS_1,
		(uint8_t)m->dev, (uint8_t)(m->dev >> 8), PAIR_DEVTYPE, PAIR_TT, ctrl, 0x21u,
	};

	m->air[m->n_air++ % ARRAY_SIZE(m->air)] = t;
	if (on_air_near(&mm[m == &mm[0] ? 1 : 0], t)) {
		m->lost_on_air++;
		return;
	}
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_frame(t, f, PAIR_AIR_LEN));
}

static void listen(struct master *m, uint8_t state, radiant_time_t lo, radiant_time_t hi)
{
	m->state = state;
	m->win_lo = lo - PAIR_GUARD;
	m->win_hi = hi + PAIR_GUARD;
}

static void ack(struct master *m, radiant_time_t t)
{
	m->ack_at = t;
	send(m, radiant_ctrl_reply_for(m->in_ctrl), t);
	listen(m, M_NEXT, t + RADIANT_TRANSFER_NEXT_PACKET_US,
	       t + RADIANT_TRANSFER_NEXT_PACKET_US);
}

static void answer_send(struct master *m, radiant_time_t t)
{
	const bool opener = m->out_i == 0u && m->out_tries == 0u;

	(void)radiant_transfer_ctrl(m->out_i, m->out_i == 1u, true, &m->out_ctrl);
	m->out_at = t;
	send(m, m->out_ctrl, t);
	listen(m, M_ANSWER, t + RADIANT_TRANSFER_REPLY_US,
	       t + (opener ? RADIANT_TRANSFER_OPENER_REPLY_US : RADIANT_TRANSFER_REPLY_US));
}

/* When this master next has something to do. */
static radiant_time_t master_due(const struct master *m)
{
	return (m->state == M_IDLE) ? m->beacon - PAIR_LOOK : m->win_hi + 100u;
}

static void master_act(struct master *m)
{
	if (m->state == M_IDLE) {
		const radiant_time_t t = m->beacon;

		m->last = t;
		m->beacon += PAIR_PERIOD;
		if (m->answer) {
			m->answer = false;
			m->out_i = 0u;
			m->out_tries = 0u;
			answer_send(m, t);
		} else {
			send(m, 0x0Au, t);
		}
		return;
	}
	if (m->state == M_ANSWER) {
		/* No acknowledgement: the packet again, five times at the most. */
		const uint32_t reply = (m->out_i == 0u && m->out_tries == 0u) ?
					       RADIANT_TRANSFER_OPENER_REPLY_US :
					       RADIANT_TRANSFER_REPLY_US;

		if (++m->out_tries > RADIANT_TRANSFER_TX_RETRIES_MAX) {
			m->answers_failed++;
			m->answer = true;
			m->state = M_IDLE;
			return;
		}
		answer_send(m, m->out_at + reply + RADIANT_TRANSFER_NEXT_PACKET_US);
		return;
	}
	/* Nothing came where the next packet was due. */
	if (m->in_last || m->ack_repeats >= RADIANT_TRANSFER_IN_ACK_REPEATS_DEFAULT) {
		m->answer = m->in_last;
		m->in_open = false;
		m->state = M_IDLE;
		return;
	}
	m->ack_repeats++;
	ack(m, m->ack_at + RADIANT_TRANSFER_REPLY_RETRY_US);
}

/* The dongle's frame `ctrl` was on the air at t. */
static void master_hears(struct master *m, uint8_t ctrl, radiant_time_t t)
{
	const struct master *o = &mm[m == &mm[0] ? 1 : 0];

	if (on_air_near(o, t)) {
		m->lost_on_air++;
		return;
	}
	if (m->state == M_ANSWER) {
		if (t < m->win_lo || t > m->win_hi ||
		    !radiant_transfer_ack_matches(m->out_ctrl, ctrl)) {
			return;
		}
		if (m->out_i == 1u) {
			m->answers++;
			m->state = M_IDLE;
			return;
		}
		m->out_i = 1u;
		m->out_tries = 0u;
		answer_send(m, t + RADIANT_TRANSFER_NEXT_PACKET_US);
		return;
	}
	if (radiant_ctrl_is_ack(ctrl) || !radiant_ctrl_is_exchange(ctrl)) {
		return;
	}
	if (m->state == M_IDLE) {
		const radiant_time_t at = m->last + RADIANT_TRANSFER_SLOT_REPLY_US;

		if (m->last == 0u || t + PAIR_GUARD < at || t > at + PAIR_GUARD) {
			return;
		}
	} else if (t < m->win_lo || t > m->win_hi) {
		return;
	}
	if (!m->in_open || radiant_ctrl_seq(ctrl) != radiant_ctrl_seq(m->in_ctrl)) {
		m->in_open = true;
		m->ack_repeats = 0u;
		m->in_last = radiant_ctrl_is_last(ctrl);
		if (m->in_last) {
			m->cmds++;
		}
	}
	m->in_ctrl = ctrl;
	ack(m, t + RADIANT_TRANSFER_REPLY_US);
}

static void feed(uint8_t ch)
{
	while (next_blk[ch] < 3u) {
		const uint8_t k = next_blk[ch];
		const uint8_t seg = (k == 0u) ? RADIANT_ANT_BURST_SEGMENT_START
				    : (k == 2u) ? RADIANT_ANT_BURST_SEGMENT_END
						: RADIANT_ANT_BURST_SEGMENT_CONTINUE;

		if (radiant_ant_burst_tx(ch, 8u, blocks[ch][k], seg) != 0) {
			return;
		}
		next_blk[ch]++;
	}
}

/* One event, or one master's action: whichever is first. */
static void pair_step(void)
{
	const radiant_time_t d0 = master_due(&mm[0]);
	const radiant_time_t d1 = master_due(&mm[1]);
	struct master       *m = (d1 < d0) ? &mm[1] : &mm[0];
	const radiant_time_t d = MIN(d0, d1);

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	if (radiant_radio_caps_get()->booking) {
		/* The booking of the first window holds a burst's air, and takes
		 * the second window and its burst's in (ADR 0021 decision 12). */
		const radiant_time_t held = MAX(mm[0].last, mm[1].last) + PAIR_HELD;

		fake_radio_set_held_until((radiant_radio_now() < held) ? held : 0u);
	}
#endif
	if (fake_radio_next_due() <= d) {
		(void)fake_radio_step();
	} else {
		fake_radio_advance_to(d);
		master_act(m);
	}
	for (; ev_seen < fake_radio_event_count(); ev_seen++) {
		const struct fake_radio_event *e = fake_radio_event(ev_seen);
		const struct fake_radio_arm   *a;

		if (e->kind != FAKE_RADIO_ARM_TX || e->status != RADIANT_RADIO_STATUS_OK) {
			continue;
		}
		a = fake_radio_arm_for_op(e->op);
		for (uint8_t i = 0u; i < 2u; i++) {
			if (a->addr[2] == (uint8_t)mm[i].dev &&
			    a->addr[3] == (uint8_t)(mm[i].dev >> 8)) {
				master_hears(&mm[i], a->body[1], e->t_sync);
			}
		}
	}
	(void)radiant_event_drain(0u);
	k_sleep(K_USEC(200));
	feed(0u);
	feed(1u);
}

struct pair_result {
	uint32_t tries[2];   /* bursts the host started */
	uint32_t failed[2];  /* TX_FAILED events */
	uint32_t cmds[2];    /* commands a master got whole */
	uint32_t answers;    /* answers acknowledged to the end */
	uint32_t lost_on_air;
	uint32_t slots;      /* until both were done */
	bool     done;
};

static void pair_caps(bool booking)
{
	fake_radio_caps_preset_nrf();
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	if (booking) {
		/* The MPSL gate's: PLACE_LEAD 24000 + HEAD_MARGIN 250 + ARM 168. */
		fake_radio_caps_mut()->min_arm_lead_us = 24418u;
		fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
		fake_radio_caps_mut()->min_arm_lead_elastic_us = 3000u;
		fake_radio_caps_mut()->max_window_us = 93000u;
		fake_radio_caps_mut()->booking = true;
		fake_radio_caps_mut()->follow_on_held_only = true;
	}
#else
	ARG_UNUSED(booking);
#endif
}

/* A command to each of two masters `off_us` apart, both given to the stack in
 * one period; a failed one is given again at once, as the bridge does. */
static void pair_run(uint32_t off_us, bool booking, struct pair_result *r)
{
	radiant_time_t t0;
	radiant_time_t start;

	memset(r, 0, sizeof(*r));
	k_sched_lock();
	pair_caps(false);
	k_sched_unlock();
	(void)radiant_ant_stack_reset();
	k_sched_lock();
	fake_radio_reset();
	fake_radio_set_isr_call_budget(64u);
	fake_radio_allow_inside_lead(booking);
	(void)radiant_radio_init(radiant_sched_radio_cbs(), NULL);
	(void)radiant_radio_enable();
	k_sched_unlock();
	memset(mm, 0, sizeof(mm));
	memset(api_ev_xfer_ok, 0, sizeof(uint32_t) * RADIANT_CHANNEL_COUNT);
	memset(api_ev_xfer_fail, 0, sizeof(uint32_t) * RADIANT_CHANNEL_COUNT);
	ev_seen = 0u;
	next_blk[0] = 3u;
	next_blk[1] = 3u;

	t0 = radiant_radio_now() + 30000u;
	mm[0].dev = 14206u;
	mm[1].dev = 14351u;
	mm[0].beacon = t0;
	mm[1].beacon = t0 + off_us;
	{
		static const uint8_t key[8] = {0xB9u, 0xA5u, 0x21u, 0xFBu,
					       0xBDu, 0x72u, 0xC3u, 0x45u};

		zassert_ok(radiant_ant_network_address_set(0u, key));
	}
	for (uint8_t ch = 0u; ch < 2u; ch++) {
		zassert_ok(radiant_ant_channel_assign(
			ch, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
		zassert_ok(radiant_ant_channel_id_set(ch, mm[ch].dev, PAIR_DEVTYPE, PAIR_TT));
		zassert_ok(radiant_ant_channel_period_set(ch, PAIR_COUNTS));
		zassert_ok(radiant_ant_channel_radio_freq_set(ch, PAIR_RF));
		zassert_ok(radiant_ant_channel_burst_air_set(ch, 3u));
		zassert_ok(radiant_ant_channel_open(ch));
	}
	/* Both found, and their guards narrow. */
	while (radiant_radio_now() < t0 + 40u * PAIR_PERIOD &&
	       (radiant_channel_state_get(0u) != RADIANT_CH_STATE_TRACKING ||
		radiant_channel_state_get(1u) != RADIANT_CH_STATE_TRACKING)) {
		pair_step();
		/* The sweep's next chunk comes from the housekeeping pump. */
		radiant_ant_test_kick();
		k_sleep(K_MSEC(1));
	}
	/* The sweep is over: from here the backend is the one under test. */
	if (booking) {
		pair_caps(true);
	}
	start = mm[0].beacon + 14u * PAIR_PERIOD + 20000u;
	while (radiant_radio_now() < start) {
		pair_step();
	}
	for (uint8_t ch = 0u; ch < 2u; ch++) {
		zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(ch),
			      "+%u us: channel %u is not tracking", off_us, ch);
	}

	start = radiant_radio_now();
	for (uint8_t ch = 0u; ch < 2u; ch++) {
		next_blk[ch] = 0u;
		r->tries[ch] = 1u;
		feed(ch);
	}
	while (radiant_radio_now() < start + 12u * PAIR_PERIOD) {
		pair_step();
		for (uint8_t ch = 0u; ch < 2u; ch++) {
			if (api_ev_xfer_fail[ch] == r->failed[ch]) {
				continue;
			}
			r->failed[ch] = api_ev_xfer_fail[ch];
			next_blk[ch] = 3u;
			if (r->tries[ch] < PAIR_TRIES) {
				r->tries[ch]++;
				next_blk[ch] = 0u;
				feed(ch);
			}
		}
		if (!r->done && mm[0].answers != 0u && mm[1].answers != 0u) {
			r->done = true;
			r->slots = (uint32_t)((radiant_radio_now() - start) / PAIR_PERIOD);
			break;
		}
	}
	r->cmds[0] = mm[0].cmds;
	r->cmds[1] = mm[1].cmds;
	r->answers = mm[0].answers + mm[1].answers;
	r->lost_on_air = mm[0].lost_on_air + mm[1].lost_on_air;
	zassert_equal(0u, fake_radio_viol_count(), "+%u us: %s (%s)", off_us,
		      fake_radio_viol_name(fake_radio_viol(0)->code),
		      fake_radio_viol(0)->detail);
	for (uint8_t ch = 0u; ch < 2u; ch++) {
		(void)radiant_ant_channel_close(ch);
	}
	fake_radio_advance(1000u);
	(void)radiant_event_drain(0u);
}

/* Offsets where the frames of two interleaved bursts meet: packet 0 to the second
 * in the first's acknowledgement (1.4 to 1.7 ms) or on its packet 1 (3 ms), and
 * one burst packet interval later (4.7 ms). */
static const uint32_t pair_off[] = {
	300u, 1000u, 1200u, 1500u, 1600u, 1700u, 2700u, 3000u, 3300u, 4700u,
};

/* With RADIANT_BURST_GIVE_WAY neither burst fails at any of these offsets, and
 * both commands arrive. `answered`: up to this offset the answers do too. */
static void __maybe_unused pair_sweep(bool booking, uint32_t answered)
{
	for (uint32_t i = 0u; i < ARRAY_SIZE(pair_off); i++) {
		struct pair_result r;

		pair_run(pair_off[i], booking, &r);
		TC_PRINT("+%4u us: failed %u/%u commands %u/%u answers %u slots %u\n",
			 pair_off[i], r.failed[0], r.failed[1], r.cmds[0], r.cmds[1],
			 r.answers, r.slots);
		if (pair_off[i] > answered) {
			zassert_equal(0u, r.failed[0], "+%u us", pair_off[i]);
			continue;
		}
		zassert_equal(0u, r.failed[0], "+%u us: the first failed", pair_off[i]);
		zassert_equal(0u, r.failed[1], "+%u us: the second failed", pair_off[i]);
		zassert_true(r.cmds[0] != 0u && r.cmds[1] != 0u, "+%u us", pair_off[i]);
		zassert_true(r.done, "+%u us: not answered", pair_off[i]);
	}
}

#if !defined(CONFIG_RADIANT_BURST_GIVE_WAY)
/* What the option is for, and the check that this model shows it: 1.6 ms apart
 * the first burst fails at every attempt, in step with the second. */
ZTEST(api, test_pair_bursts_collide_every_period)
{
	struct pair_result r;

	pair_run(1600u, false, &r);
	zassert_equal(PAIR_TRIES, r.failed[0], "failed %u", r.failed[0]);
	zassert_equal(0u, r.cmds[0]);
}
#else
ZTEST(api, test_pair_bursts_give_way)
{
	pair_sweep(false, 9000u);
}
#endif

#if defined(CONFIG_RADIANT_SCHED_BOOKING) && defined(CONFIG_RADIANT_BURST_GIVE_WAY)
/* The MPSL gate's shape. From about 4 ms this model's second channel loses its
 * tracked window, with or without the option, so only the first is judged. */
ZTEST(api, test_pair_bursts_give_way_booked)
{
	pair_sweep(true, 4000u);
}
#endif
