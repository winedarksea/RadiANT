/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_burst_opener.c - a slave's own transfer queued for a slot in which its
 * master opens an exchange (ADR 0021 decision 14). Measured 2026-12-22 on a link
 * at 120 Hz: the slave put its packet 0 where its acknowledgement was due, for 83
 * of 180 openers, and both transfers were lost. Joins the api suite.
 *
 * The stack is real down to the HAL. The master is modelled on the air: a frame
 * each slot, as the case's script says, and stop-and-wait both ways. It hears its
 * slave only where it listens: RADIANT_TRANSFER_SLOT_REPLY_US after its frame, and
 * inside an exchange where the next frame of it is due.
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

/* test_api.c: the host's transfer terminals per channel, and its message log. */
extern uint32_t api_ev_xfer_ok[RADIANT_CHANNEL_COUNT];
extern uint32_t api_ev_xfer_fail[RADIANT_CHANNEL_COUNT];
uint32_t api_msglog_count(void);
const uint8_t *api_msglog_get(uint32_t i, uint8_t *id, uint8_t *len);

#define OP_CH      0u
#define OP_COUNTS  273u
#define OP_PERIOD  ((radiant_time_t)radiant_channel_counts_to_us(OP_COUNTS))
#define OP_DEV     14206u
#define OP_DEVTYPE 0x65u
#define OP_TT      5u
#define OP_RF      57u
#define OP_LOOK    700u
#define OP_SLACK   50u

/* What the master sends in a slot. */
#define S_BEACON 'b'
#define S_BURST  'B' /* opens a two-packet burst, 0x8A */
#define S_ACKED  'A' /* acknowledged data, 0xAA */
#define S_SILENT '-'

static struct {
	const char    *script;   /* one letter a slot; the last one repeats */
	uint32_t       slot;     /* slots sent since the script began */
	radiant_time_t beacon;   /* its next frame */
	radiant_time_t last;     /* its last one */
	uint8_t        out_ctrl; /* its packet on the air, 0 none */
	radiant_time_t out_at;
	uint32_t       lose;     /* of the slave's packets, not heard */
	/* What came of it. */
	uint32_t opened, answered, bad_ack;
	uint32_t p0_heard;       /* the slave's packet 0, acknowledged */
	uint32_t p0_sent;        /* and every time it was on the air */
	uint32_t last_heard;     /* the slave's LAST packet, acknowledged */
	uint32_t p0_slot;        /* the script's slot packet 0 was heard in */
} m;

static uint32_t op_ev_seen;
/* Another channel's frames, a master of this device. */
static uint32_t op_own_tx;
static uint8_t  op_blk[2][8];
static uint8_t  op_next;
static uint8_t  op_blks;

static void op_send(uint8_t ctrl, radiant_time_t t)
{
	const uint8_t f[15] = {
		RADIANT_NET_ADDR_ANT_PLUS_0, RADIANT_NET_ADDR_ANT_PLUS_1,
		(uint8_t)OP_DEV, (uint8_t)(OP_DEV >> 8), OP_DEVTYPE, OP_TT, ctrl, 0x21u,
	};

	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_frame(t, f, sizeof(f)));
}

static void op_slot(void)
{
	const radiant_time_t t = m.beacon;
	const char what = m.script[MIN(m.slot, strlen(m.script) - 1u)];

	m.beacon += OP_PERIOD;
	m.last = t;
	m.slot++;
	m.out_ctrl = 0u;
	if (what == S_SILENT) {
		return;
	}
	if (what == S_BEACON) {
		op_send(0x0Au, t);
		return;
	}
	m.opened++;
	m.out_ctrl = (what == S_BURST) ? 0x8Au : 0xAAu;
	m.out_at = t;
	op_send(m.out_ctrl, t);
}

/* The slave's frame was on the air at t. */
static void op_hears(uint8_t ctrl, radiant_time_t t)
{
	if (!radiant_ctrl_is_ack(ctrl) && ctrl != 0x02u && t > m.last + 2000u &&
	    t < m.last + 2400u) {
		m.p0_sent++;
	}
	if (m.out_ctrl != 0u) {
		const radiant_time_t due = m.out_at +
			(radiant_ctrl_is_slot_opener(m.out_ctrl) ?
				 RADIANT_TRANSFER_OPENER_REPLY_US :
				 RADIANT_TRANSFER_REPLY_US);

		if (t + OP_SLACK < due || t > due + OP_SLACK) {
			return;
		}
		if (!radiant_transfer_ack_matches(m.out_ctrl, ctrl)) {
			m.bad_ack++;
			m.out_ctrl = 0u;
			return;
		}
		if (radiant_ctrl_is_last(m.out_ctrl)) {
			m.answered++;
			m.out_ctrl = 0u;
			return;
		}
		(void)radiant_transfer_ctrl(1u, true, true, &m.out_ctrl);
		m.out_at = t + RADIANT_TRANSFER_NEXT_PACKET_US;
		op_send(m.out_ctrl, m.out_at);
		return;
	}
	if (radiant_ctrl_is_ack(ctrl) || !radiant_ctrl_is_exchange(ctrl)) {
		return;
	}
	if (m.lose != 0u) {
		m.lose--;
		return;
	}
	if (radiant_ctrl_seq(ctrl) == 0u) {
		m.p0_heard++;
		m.p0_slot = m.slot - 1u;
	}
	if (radiant_ctrl_is_last(ctrl)) {
		m.last_heard++;
	}
	op_send(radiant_ctrl_reply_for(ctrl), t + RADIANT_TRANSFER_REPLY_US);
}

static void op_feed(void)
{
	while (op_next < op_blks) {
		uint8_t seg = (op_next == 0u) ? RADIANT_ANT_BURST_SEGMENT_START
					      : RADIANT_ANT_BURST_SEGMENT_CONTINUE;

		if (op_next + 1u == op_blks) {
			seg |= RADIANT_ANT_BURST_SEGMENT_END;
		}
		if (radiant_ant_burst_tx(OP_CH, 8u, op_blk[op_next], seg) != 0) {
			return;
		}
		op_next++;
	}
}

#if defined(CONFIG_RADIANT_SCHED_RX_SHORT_LEAD)
/* The MPSL gate's leads (ADR 0021 decision 16): PLACE_LEAD 24000 or SHORT_LEAD
 * 3000, + HEAD_MARGIN 250 + ARM_LEAD 328. */
#define FS_LEAD  24578u
#define FS_SHORT 3578u
static bool fs_on;

/* What the gate's grant holds: the armed operation's air and the follow-on it
 * asked for, every extension granted. */
static void fs_hold(void)
{
	const struct fake_radio_arm *a = NULL;
	radiant_time_t               held;

	if (!fs_on) {
		return;
	}
	for (uint32_t i = fake_radio_arm_count(); i > 0u && a == NULL; i--) {
		a = (fake_radio_arm(i - 1u)->rc == RADIANT_RADIO_OK_RC) ?
			    fake_radio_arm(i - 1u) : NULL;
	}
	if (a == NULL) {
		return;
	}
	held = ((a->kind == FAKE_RADIO_ARM_TX) ? a->t_sync_at : a->t_close) +
	       a->follow_on_us;
	fake_radio_set_held_until((a->follow_on_us != 0u && radiant_radio_now() < held) ?
					  held : 0u);
}
#endif

static void op_step(void)
{
	const radiant_time_t d = m.beacon - OP_LOOK;

#if defined(CONFIG_RADIANT_SCHED_RX_SHORT_LEAD)
	fs_hold();
#endif
	if (fake_radio_next_due() <= d) {
		(void)fake_radio_step();
	} else {
		fake_radio_advance_to(d);
		op_slot();
	}
	for (; op_ev_seen < fake_radio_event_count(); op_ev_seen++) {
		const struct fake_radio_event *e = fake_radio_event(op_ev_seen);

		if (e->kind == FAKE_RADIO_ARM_TX && e->status == RADIANT_RADIO_STATUS_OK) {
			const struct fake_radio_arm *a = fake_radio_arm_for_op(e->op);

			if (a->addr[2] != (uint8_t)OP_DEV) {
				op_own_tx++;
				continue;
			}
			op_hears(a->body[1], e->t_sync);
		}
	}
	(void)radiant_event_drain(0u);
	k_sleep(K_USEC(200));
	op_feed();
}

/* Runs until the script's slot n has been sent and 700 us short of the next. */
static void op_run(uint32_t n)
{
	while (m.slot <= n) {
		op_step();
	}
	while (fake_radio_next_due() <= m.beacon - OP_LOOK) {
		op_step();
	}
}

/* A tracked channel at 120 Hz, just short of the first slot of `script`. */
static void op_open(const char *script)
{
	static const uint8_t key[8] = {0xB9u, 0xA5u, 0x21u, 0xFBu, 0xBDu, 0x72u, 0xC3u, 0x45u};
	radiant_time_t limit;

	memset(&m, 0, sizeof(m));
	memset(api_ev_xfer_ok, 0, sizeof(uint32_t) * RADIANT_CHANNEL_COUNT);
	memset(api_ev_xfer_fail, 0, sizeof(uint32_t) * RADIANT_CHANNEL_COUNT);
	op_ev_seen = fake_radio_event_count();
	op_next = 0u;
	op_blks = 0u;
	fake_radio_set_isr_call_budget(64u);
	zassert_ok(radiant_ant_network_address_set(0u, key));
	zassert_ok(radiant_ant_channel_assign(
		OP_CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(OP_CH, OP_DEV, OP_DEVTYPE, OP_TT));
	zassert_ok(radiant_ant_channel_period_set(OP_CH, OP_COUNTS));
	zassert_ok(radiant_ant_channel_radio_freq_set(OP_CH, OP_RF));
	zassert_ok(radiant_ant_channel_open(OP_CH));

	m.script = "b";
	m.beacon = radiant_radio_now() + 30000u;
	limit = m.beacon + 400u * OP_PERIOD;
	while (radiant_channel_state_get(OP_CH) != RADIANT_CH_STATE_TRACKING) {
		zassert_true(radiant_radio_now() < limit, "not found");
		op_step();
		radiant_ant_test_kick();
		k_sleep(K_MSEC(1));
	}
	op_run(m.slot + 12u);
	m.script = script;
	m.slot = 0u;
}

static void op_burst(uint8_t blks)
{
	op_next = 0u;
	op_blks = blks;
	op_feed();
	zassert_not_equal(0u, op_next, "the burst was refused");
}

static uint32_t op_events(uint8_t code)
{
	uint32_t n = 0u;

	for (uint32_t i = 0u; i < api_msglog_count(); i++) {
		uint8_t id, len;
		const uint8_t *d = api_msglog_get(i, &id, &len);

		n += (id == (uint8_t)RADIANT_WIRE_MESG_RESPONSE_EVENT_ID && len >= 3u &&
		      d[1] == (uint8_t)RADIANT_WIRE_MESG_EVENT_ID && d[2] == code) ? 1u : 0u;
	}
	return n;
}

static void op_close(void)
{
	(void)radiant_ant_channel_close(OP_CH);
	fake_radio_advance(1000u);
	(void)radiant_event_drain(0u);
	zassert_equal(0u, fake_radio_viol_count(), "%s (%s)",
		      fake_radio_viol_name(fake_radio_viol(0)->code),
		      fake_radio_viol(0)->detail);
}

static void op_both_done(void)
{
	zassert_equal(0u, m.bad_ack, "%u openers answered with the slave's packet 0",
		      m.bad_ack);
	zassert_equal(m.opened, m.answered, "%u of %u openers answered", m.answered,
		      m.opened);
	zassert_equal(1u, api_ev_xfer_ok[OP_CH], "the slave's transfer did not complete");
	zassert_equal(0u, api_ev_xfer_fail[OP_CH]);
	zassert_equal(1u, m.p0_heard, "packet 0 heard %u times", m.p0_heard);
	zassert_equal(1u, m.last_heard, "LAST heard %u times", m.last_heard);
}

/* The measured fault: a burst queued, and the master's answer opens in its slot. */
ZTEST(api, test_opener_a_queued_burst_lets_the_masters_burst_through)
{
	op_open("Bb");
	op_burst(2u);
	op_run(4u);
	op_both_done();
	zassert_equal(1u, m.p0_slot, "packet 0 went in slot %u", m.p0_slot);
	zassert_equal(1u, op_events(RADIANT_WIRE_EVENT_TRANSFER_TX_START));
	zassert_equal(0u, op_events(RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED));
	op_close();
}

/* Where most of them were: the slot of a resend. */
ZTEST(api, test_opener_a_resend_lets_the_masters_burst_through)
{
	op_open("bBBb");
	m.lose = 1u;
	op_burst(2u);
	op_run(6u);
	op_both_done();
	zassert_equal(3u, m.p0_slot, "packet 0 went in slot %u", m.p0_slot);
	zassert_equal(1u, op_events(RADIANT_WIRE_EVENT_TRANSFER_TX_START));
	op_close();
}

/* Acknowledged data from the master, before a burst and before a one-packet one. */
ZTEST(api, test_opener_a_queued_burst_lets_acked_data_through)
{
	for (uint8_t blks = 1u; blks <= 2u; blks++) {
		op_open("Ab");
		op_burst(blks);
		op_run(4u);
		op_both_done();
		zassert_equal(1u, m.p0_slot);
		op_close();
		zassert_ok(radiant_ant_channel_unassign(OP_CH));
	}
}

/* The slave's own acknowledged data, which waits for the master's frame. */
ZTEST(api, test_opener_queued_acked_data_lets_the_masters_burst_through)
{
	static const uint8_t cmd[8] = {0x46u, 1u, 2u, 3u, 4u, 5u, 6u, 7u};

	op_open("BAb");
	zassert_ok(radiant_ant_acknowledge_message_tx(OP_CH, 8u, cmd));
	op_run(4u);
	op_both_done();
	zassert_equal(2u, m.p0_slot);
	op_close();
}

/* A frame that is not heard: packet 0 goes out in that slot all the same. */
ZTEST(api, test_opener_packet_0_is_sent_in_a_slot_that_was_not_heard)
{
	op_open("-b");
	op_burst(2u);
	op_run(3u);
	op_both_done();
	zassert_equal(0u, m.p0_slot, "packet 0 went in slot %u", m.p0_slot);
	zassert_equal(1u, op_events(RADIANT_WIRE_EVENT_RX_FAIL));
	op_close();
}

/* Unheard throughout: the first attempt and five retries, then it fails (Rev 5.1
 * sec 5.4.3). A one-packet burst has no retry. */
ZTEST(api, test_opener_a_silent_master_gets_six_attempts)
{
	op_open("-");
	m.lose = 100u;
	op_burst(2u);
	op_run(7u);
	zassert_equal(6u, m.p0_sent, "%u attempts", m.p0_sent);
	op_close();
	zassert_equal(1u, api_ev_xfer_fail[OP_CH]);
	zassert_ok(radiant_ant_channel_unassign(OP_CH));

	op_open("-");
	op_burst(1u);
	m.lose = 100u;
	op_run(3u);
	zassert_equal(1u, m.p0_sent, "%u attempts", m.p0_sent);
	zassert_equal(1u, api_ev_xfer_fail[OP_CH]);
	op_close();
}

/* Exchanges use none of the packet's retries: five of them, then four lost
 * attempts, and it still gets through. */
ZTEST(api, test_opener_an_exchange_is_not_a_retry)
{
	op_open("BBABBbbbbb");
	op_burst(2u);
	m.lose = 4u;
	op_run(12u);
	op_both_done();
	zassert_equal(9u, m.p0_slot, "packet 0 went in slot %u", m.p0_slot);
	op_close();
}

/* A master that opens in every slot is answered every time, and the slave's
 * transfer ends: it does not wait for ever. */
ZTEST(api, test_opener_a_master_that_never_stops_ends_the_wait)
{
	op_open("B");
	op_burst(2u);
	op_run(RADIANT_TRANSFER_SLOT_WAITS_MAX + 4u);
	zassert_equal(0u, m.bad_ack);
	zassert_equal(m.opened, m.answered, "%u of %u", m.answered, m.opened);
	zassert_equal(1u, api_ev_xfer_fail[OP_CH]);
	zassert_equal(0u, api_ev_xfer_ok[OP_CH]);
	zassert_equal(0u, m.p0_sent);

	/* And the next one is taken. */
	m.script = "b";
	op_burst(2u);
	op_run(m.slot + 2u);
	zassert_equal(1u, api_ev_xfer_ok[OP_CH]);
	op_close();
}

/* Closed while it waits, or while the master's burst is coming in: one failure
 * for each transfer, and the channel is free. */
ZTEST(api, test_opener_a_close_ends_a_waiting_burst)
{
	op_open("Bb");
	op_burst(2u);
	op_close();
	zassert_equal(1u, api_ev_xfer_fail[OP_CH], "closed while waiting");
	zassert_ok(radiant_ant_channel_unassign(OP_CH));
}

ZTEST(api, test_opener_a_close_ends_both_bursts)
{
	op_open("Bb");
	op_burst(2u);
	/* Its packet 0 acknowledged, its LAST still to come. */
	while (m.opened == 0u || radiant_radio_now() < m.last + 2250u) {
		op_step();
	}
	zassert_equal(0u, api_ev_xfer_fail[OP_CH]);
	op_close();
	zassert_equal(1u, api_ev_xfer_fail[OP_CH], "closed in the master's burst");
	zassert_equal(1u, op_events(RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED));
	zassert_ok(radiant_ant_channel_unassign(OP_CH));
}

#if defined(CONFIG_RADIANT_SCHED_RX_SHORT_LEAD)
#define FS_SLOTS   48u
#define FS_OWN_CH  1u
#define FS_OWN_DEV 14351u

/* From here the backend is the MPSL gate's, with or without the short receive
 * lead, and the slave has run on it for a while. */
static void fs_gate(uint16_t rx_lead)
{
	struct radiant_radio_caps *c = fake_radio_caps_mut();

	fake_radio_allow_inside_lead(true);
	c->min_arm_lead_us = FS_LEAD;
	c->min_arm_lead_in_grant_us = 328u;
	c->min_arm_lead_elastic_us = FS_SHORT;
	c->min_arm_lead_tx_us = FS_SHORT;
	c->min_arm_lead_rx_us = rx_lead;
	c->max_window_us = 93000u;
	c->booking = true;
	c->follow_on_held_only = true;
	fake_radio_book_arbiter(250u, 1000u);
	fs_on = true;
}

/* A fresh stack on a fresh radio, so that two runs compare. */
static void fs_open(void)
{
	k_sched_lock();
	fake_radio_caps_preset_nrf();
	k_sched_unlock();
	(void)radiant_ant_stack_reset();
	k_sched_lock();
	fake_radio_reset();
	(void)radiant_radio_init(radiant_sched_radio_cbs(), NULL);
	(void)radiant_radio_enable();
	k_sched_unlock();
	op_open("b");
}

static void fs_done(void)
{
	fs_on = false;
	fake_radio_set_held_until(0u);
	op_close();
	zassert_ok(radiant_ant_channel_unassign(OP_CH));
}

/* Of FS_SLOTS beacons, those the slave heard. */
static uint32_t fs_heard(uint32_t slots)
{
	const uint32_t before = fake_radio_stats()->air_delivered;

	op_run(m.slot + slots - 1u);
	return fake_radio_stats()->air_delivered - before;
}

/* The measured fault: a slave of a 120 Hz master heard a slot in three or four. */
ZTEST(api, test_fast_slave_hears_every_slot_on_the_short_lead)
{
	uint32_t n[2];

	for (uint32_t k = 0u; k < 2u; k++) {
		fs_open();
		fs_gate((k == 0u) ? 0u : FS_SHORT);
		op_run(m.slot + 8u);
		n[k] = fs_heard(FS_SLOTS);
		fs_done();
	}
	TC_PRINT("of %u slots: %u on the full lead, %u on the short one\n", FS_SLOTS,
		 n[0], n[1]);
	zassert_true(n[0] <= FS_SLOTS / 3u, "%u on the full lead", n[0]);
	zassert_true(n[1] >= FS_SLOTS - 1u, "%u on the short lead", n[1]);
}

/* The slave's burst ends in one slot, and the master's answer opens two later. */
ZTEST(api, test_fast_slave_answers_the_opener_after_its_own_burst)
{
	uint32_t answered[2];

	for (uint32_t k = 0u; k < 2u; k++) {
		fs_open();
		fs_gate((k == 0u) ? 0u : FS_SHORT);
		op_run(m.slot + 8u);
		op_burst(2u);
		while (m.p0_heard == 0u) {
			op_step();
		}
		m.script = "bBb";
		m.slot = 0u;
		op_run(3u);
		zassert_equal(1u, api_ev_xfer_ok[OP_CH], "the slave's burst");
		zassert_equal(1u, m.opened);
		answered[k] = m.answered;
		fs_done();
	}
	zassert_equal(0u, answered[0], "answered on the full lead");
	zassert_equal(1u, answered[1], "not answered on the short lead");
}

/* A 120 Hz master of this device beside it, its beacon `off` after the tracked
 * one: on the short lead the slave hears its master from about +4.5 to +7.3 ms.
 * Nearer behind the window, the beacon's own lead takes the slot, on either lead.
 * The master loses nothing. */
ZTEST(api, test_fast_slave_leaves_its_own_masters_slots_alone)
{
	static const uint16_t offs[] = {2100u, 4900u, 6900u};

	for (uint32_t i = 0u; i < ARRAY_SIZE(offs); i++) {
		uint32_t heard, sent;

		fs_open();
		while (radiant_radio_now() < m.last + offs[i]) {
			fake_radio_advance_to(MIN(m.last + offs[i], fake_radio_next_due()));
			if (fake_radio_next_due() <= radiant_radio_now()) {
				(void)fake_radio_step();
			}
		}
		zassert_ok(radiant_ant_channel_assign(
			FS_OWN_CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER, 0u, 0u));
		zassert_ok(radiant_ant_channel_id_set(FS_OWN_CH, FS_OWN_DEV, OP_DEVTYPE,
						     OP_TT));
		zassert_ok(radiant_ant_channel_period_set(FS_OWN_CH, OP_COUNTS));
		zassert_ok(radiant_ant_channel_radio_freq_set(FS_OWN_CH, OP_RF));
		zassert_ok(radiant_ant_channel_open(FS_OWN_CH));
		fs_gate(FS_SHORT);
		op_run(m.slot + 12u);
		sent = op_own_tx;
		heard = fs_heard(24u);
		sent = op_own_tx - sent;
		TC_PRINT("+%u us: heard %u, sent %u of 24\n", offs[i], heard, sent);
		zassert_true(sent >= 23u, "+%u us: own slots %u", offs[i], sent);
		if (offs[i] > 4500u) {
			zassert_true(heard >= 23u, "+%u us: heard %u", offs[i], heard);
		}
		(void)radiant_ant_channel_close(FS_OWN_CH);
		fs_done();
		(void)radiant_ant_channel_unassign(FS_OWN_CH);
	}
}
#endif /* CONFIG_RADIANT_SCHED_RX_SHORT_LEAD */
