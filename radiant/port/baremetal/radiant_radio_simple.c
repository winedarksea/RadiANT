/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_radio_simple.c - the shared part of a radio backend for simple
 * chips (radiant_radio_simple.h). Taken from the PHY62xx backend, whose rules
 * for late arms, aborts and lost ends it keeps.
 *
 * TIME: an operation is loaded when it is armed. An alarm fires
 * RS_ISR_LEAD_US before its trigger, and the handler spins the rest, so the
 * trigger lands to the microsecond.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_port.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_radio_simple.h>

#include "radiant_radio_simple_chip.h"

#ifndef RS_FAST_DATA
#define RS_FAST_DATA
#endif

/* A transmit this soon after a frame is a reply to it. */
#define REPLY_WITHIN_US 2500u

enum op_kind { OP_NONE = 0, OP_TX, OP_RX };
enum op_state {
	ST_IDLE = 0, /* nothing armed */
	ST_ARMED,    /* the alarm is set for the trigger */
	ST_AIR,      /* the chip is at it */
};

static struct {
	const struct radiant_radio_cbs *cbs;
	void *user;
	bool inited;
	bool enabled;
	uint32_t next_op;

	enum op_kind kind;
	volatile enum op_state st;
	uint32_t op;
	radiant_time_t t_trig;
	radiant_time_t t_sync_at; /* TX */
	radiant_time_t t_open;    /* RX */
	radiant_time_t t_close;
	uint32_t flags;
	uint8_t addr[RADIANT_RADIO_ADDR_MAX];
	uint8_t addr_len;
	uint8_t body_len;

	radiant_time_t t_lost; /* on the air: the chip's end must come by then */

	radiant_time_t heard_at; /* the last good frame's t_sync */

	struct rs_stats stats;
} g;

/* ── CRC ──────────────────────────────────────────────────────────────── */

/* A nibble at a time. */
static RS_FAST_DATA uint16_t crc_nib[16] = {
	0x0000, 0x1021, 0x2042, 0x3063, 0x4084, 0x50A5, 0x60C6, 0x70E7,
	0x8108, 0x9129, 0xA14A, 0xB16B, 0xC18C, 0xD1AD, 0xE1CE, 0xF1EF,
};

RS_FAST uint16_t rs_crc16(uint16_t c, const uint8_t *p, uint32_t n)
{
	while (n-- > 0u) {
		uint8_t b = *p++;

		c = (uint16_t)((c << 4) ^ crc_nib[(c >> 12) ^ (b >> 4)]);
		c = (uint16_t)((c << 4) ^ crc_nib[(c >> 12) ^ (b & 0x0Fu)]);
	}
	return c;
}

/* ── Time ─────────────────────────────────────────────────────────────── */

static void keepalive(void)
{
	rs_chip_alarm_at(radiant_radio_now() + RS_KEEPALIVE_US);
}

/* ── Delivery ─────────────────────────────────────────────────────────── */

static uint32_t new_op(void)
{
	if (++g.next_op == 0u) {
		g.next_op = 1u;
	}
	return g.next_op;
}

/* Idle first, so that the callback may arm the next operation. */
static void set_idle(void)
{
	g.kind = OP_NONE;
	g.st = ST_IDLE;
	keepalive();
}

static RS_FAST void finish_tx(enum radiant_radio_status s)
{
	struct radiant_tx_event e;

	memset(&e, 0, sizeof(e));
	e.op = g.op;
	e.status = s;
	e.t_sync = g.t_sync_at;
	e.t_sync_exact = (s == RADIANT_RADIO_STATUS_OK);
	if (s == RADIANT_RADIO_STATUS_OK) {
		g.stats.tx_ok++;
	} else {
		g.stats.tx_failed++;
	}
	set_idle();
	g.cbs->tx(&e, g.user);
}

static void finish_rx(enum radiant_radio_status s)
{
	struct radiant_rx_event e;

	memset(&e, 0, sizeof(e));
	e.op = g.op;
	e.status = s;
	e.t_sync = g.t_close;
	set_idle();
	g.cbs->rx(&e, g.user);
}

/* ── Triggers ─────────────────────────────────────────────────────────── */

/* Listen until the window's last acceptable frame, and a margin. */
static RS_FAST bool rx_trigger(void)
{
	radiant_time_t now = radiant_radio_now();
	radiant_time_t last = g.t_close + RS_WIN_MARGIN_US;
	uint32_t span_us;

	if (last <= now) {
		return false;
	}
	span_us = last - now > RS_HW_RX_MAX_US ? RS_HW_RX_MAX_US : (uint32_t)(last - now);
	g.st = ST_AIR;
	g.t_lost = now + span_us + RS_DONE_GUARD_US;
	rs_chip_alarm_at(g.t_lost);
	rs_chip_rx_go(span_us);
	return true;
}

/* ── From the chip ────────────────────────────────────────────────────── */

/* True: this end is for the operation on the air, of this kind. */
static RS_FAST bool expected(enum op_kind kind)
{
	if (g.st != ST_AIR || g.kind != kind) {
		g.stats.spurious++;
		return false;
	}
	return true;
}

static RS_FAST void rx_go_on(void)
{
	if (!rx_trigger()) {
		finish_rx(RADIANT_RADIO_STATUS_TIMEOUT);
	}
}

RS_FAST void rs_on_tx_done(void)
{
	if (expected(OP_TX)) {
		finish_tx(RADIANT_RADIO_STATUS_OK);
	}
}

RS_FAST void rs_on_rx_none(void)
{
	if (expected(OP_RX)) {
		rx_go_on();
	}
}

static RS_FAST void note_place(uint32_t at)
{
	g.stats.window_us = (uint32_t)(g.t_close - g.t_open);
	if (g.stats.rx_ok == 1u || at < g.stats.at_min_us) {
		g.stats.at_min_us = at;
	}
	if (at > g.stats.at_max_us) {
		g.stats.at_max_us = at;
	}
	g.stats.at_sum_us += at;
}

RS_FAST void rs_on_rx_frame(const uint8_t *data, radiant_time_t t_sync, bool has_rssi, int8_t rssi_dbm)
{
	struct radiant_rx_event e;
	uint16_t crc;
	uint16_t crc_rx;

	if (!expected(OP_RX)) {
		return;
	}
	if (t_sync < g.t_open || t_sync > g.t_close) {
		g.stats.window_drops++;
		rx_go_on();
		return;
	}
	crc = rs_crc16(rs_crc16(0xFFFFu, g.addr, g.addr_len), data, g.body_len);
	crc_rx = (uint16_t)(((uint16_t)data[g.body_len] << 8) | data[g.body_len + 1u]);

	memset(&e, 0, sizeof(e));
	e.op = g.op;
	e.t_sync = t_sync;
	e.t_sync_exact = true;
	e.body = data;
	e.body_len = g.body_len;
	e.has_rssi = has_rssi;
	e.rssi_dbm = rssi_dbm;
	if (crc == crc_rx) {
		e.status = RADIANT_RADIO_STATUS_OK;
		g.stats.rx_ok++;
		g.heard_at = t_sync;
		note_place((uint32_t)(t_sync - g.t_open));
		if ((g.flags & RADIANT_RX_STOP_ON_FIRST) != 0u) {
			set_idle();
			g.cbs->rx(&e, g.user);
			return;
		}
	} else {
		g.stats.rx_crc_fail++;
		if ((g.flags & RADIANT_RX_REPORT_CRC_FAIL) == 0u) {
			rx_go_on();
			return;
		}
		e.status = RADIANT_RADIO_STATUS_CRC_FAIL;
		e.has_crc_rx = true;
		e.crc_rx = crc_rx;
	}
	{
		uint32_t op = g.op;

		g.cbs->rx(&e, g.user);
		/* The callback may have aborted, and even armed another. */
		if (g.op == op && g.kind == OP_RX && g.st == ST_AIR) {
			rx_go_on();
		}
	}
}

RS_FAST void rs_alarm_isr(void)
{
	radiant_time_t now = radiant_radio_now();

	if (g.st == ST_IDLE) {
		if (g.inited) {
			keepalive();
		}
		return;
	}
	if (g.st == ST_AIR) {
		enum op_kind kind = g.kind;

		if (now < g.t_lost) {
			/* Early: beyond the timer's reach. */
			rs_chip_alarm_at(g.t_lost);
			return;
		}
		/* The chip never said it ended. */
		g.stats.engine_lost++;
		rs_chip_stop();
		if (kind == OP_TX) {
			finish_tx(RADIANT_RADIO_STATUS_FAILED);
		} else {
			finish_rx(RADIANT_RADIO_STATUS_FAILED);
		}
		return;
	}
	if (g.t_trig > now + 2u * RS_ISR_LEAD_US) {
		/* Early: beyond the timer's reach. Never spin that out here. */
		rs_chip_alarm_at(g.t_trig - RS_ISR_LEAD_US);
		return;
	}
	if (now > g.t_trig) {
		uint32_t late = (uint32_t)(now - g.t_trig);

		if (late > g.stats.late_max_us) {
			g.stats.late_max_us = late;
		}
		if (late > RS_LATE_LIMIT_US) {
			g.stats.late++;
			if (g.kind == OP_TX) {
				/* A late master frame lands in the wrong slot. */
				finish_tx(RADIANT_RADIO_STATUS_FAILED);
				return;
			}
		}
	}
	while (radiant_radio_now() < g.t_trig) {
	}
	if (g.kind == OP_RX) {
		g.stats.windows++;
		rx_go_on();
		return;
	}
	g.st = ST_AIR;
	rs_chip_tx_go();
	g.t_lost = g.t_trig + RS_DONE_GUARD_US;
	rs_chip_alarm_at(g.t_lost);
}

/* ── HAL ──────────────────────────────────────────────────────────────── */

const struct radiant_radio_caps *radiant_radio_caps_get(void)
{
	return &rs_chip_caps;
}

const struct rs_stats *rs_stats_get(void)
{
	return &g.stats;
}

uint32_t rs_quiet_us(void)
{
	unsigned int key = radiant_port_irq_lock();
	radiant_time_t now = radiant_radio_now();
	uint32_t left = UINT32_MAX;

	if (g.st == ST_AIR || (g.st == ST_ARMED && g.t_trig <= now + RS_ISR_LEAD_US)) {
		left = 0u;
	} else if (g.st == ST_ARMED && g.t_trig - now - RS_ISR_LEAD_US < UINT32_MAX) {
		left = (uint32_t)(g.t_trig - now - RS_ISR_LEAD_US);
	}
	radiant_port_irq_unlock(key);
	return left;
}

int radiant_radio_init(const struct radiant_radio_cbs *cbs, void *user)
{
	if (cbs == NULL || cbs->rx == NULL || cbs->tx == NULL) {
		return RADIANT_RADIO_EINVAL;
	}
	if (g.inited) {
		return RADIANT_RADIO_ESTATE;
	}
	g.cbs = cbs;
	g.user = user;
	rs_chip_init();
	g.inited = true;
	return RADIANT_RADIO_OK_RC;
}

int radiant_radio_enable(void)
{
	unsigned int key;
	int rc;

	if (!g.inited) {
		return RADIANT_RADIO_ESTATE;
	}
	if (g.enabled) {
		return RADIANT_RADIO_OK_RC;
	}
	rc = rs_chip_enable();
	if (rc != RADIANT_RADIO_OK_RC) {
		return rc;
	}
	key = radiant_port_irq_lock();
	g.enabled = true;
	keepalive();
	radiant_port_irq_unlock(key);
	return RADIANT_RADIO_OK_RC;
}

int radiant_radio_disable(void)
{
	unsigned int key;
	bool was;

	if (!g.inited) {
		return RADIANT_RADIO_ESTATE;
	}
	key = radiant_port_irq_lock();
	/* First, so that the aborted operation's callback cannot arm another. */
	was = g.enabled;
	g.enabled = false;
	(void)radiant_radio_abort();
	if (was) {
		rs_chip_disable();
	}
	/* The clock goes on. */
	keepalive();
	radiant_port_irq_unlock(key);
	return RADIANT_RADIO_OK_RC;
}

radiant_time_t radiant_radio_held_until(void)
{
	return 0u;
}

static bool fmt_ok(const struct radiant_pkt_format *f, uint8_t addr_len)
{
	const struct radiant_crc_cfg *c = &f->crc;

	return f->phy == RADIANT_PHY_1M_GFSK && f->len_mode == RADIANT_LEN_FIXED &&
	       f->addr_len == addr_len && addr_len >= 3u && addr_len <= 5u &&
	       (uint32_t)f->body_len + 2u <= RS_FRAME_MAX && c->width_bits == 16u &&
	       c->poly == 0x1021u && c->init == 0xFFFFu && c->xor_out == 0u && !c->reflect_in &&
	       !c->reflect_out && c->cover_addr;
}

/*
 * Can a trigger still be made in time? The core plans with
 * caps.min_arm_lead_us from a `now` it read earlier in its pass, so only the
 * impossible is refused: the alarm's own lead and a little to set it.
 */
static bool reachable(radiant_time_t t_us, uint32_t before_us)
{
	return t_us >= radiant_radio_now() + before_us + RS_ISR_LEAD_US + 20u;
}

/* How much time was left when a reply to the last frame was armed. */
static void note_reply(radiant_time_t t_us, uint32_t before_us)
{
	int32_t left;

	if (g.heard_at == 0u || t_us - g.heard_at > REPLY_WITHIN_US) {
		return;
	}
	g.heard_at = 0u;
	left = (int32_t)(t_us - before_us - RS_ISR_LEAD_US - radiant_radio_now());
	g.stats.reply_left_sum_us += left;
	if (g.stats.replies++ == 0u || left < g.stats.reply_left_min_us) {
		g.stats.reply_left_min_us = left;
	}
}

/* The caller holds the interrupt lock. */
static int arm_check(void)
{
	if (!g.inited || !g.enabled) {
		return RADIANT_RADIO_ESTATE;
	}
	if (g.st != ST_IDLE) {
		g.stats.arm_busy++;
		return RADIANT_RADIO_EBUSY;
	}
	return RADIANT_RADIO_OK_RC;
}

/* The caller holds the lock; `lead_us` is the trigger's, before `t_us`. */
static void arm(enum op_kind kind, radiant_time_t t_us, uint32_t lead_us, uint32_t *op)
{
	g.kind = kind;
	g.op = new_op();
	g.t_trig = t_us - lead_us;
	g.st = ST_ARMED;
	rs_chip_alarm_at(g.t_trig - RS_ISR_LEAD_US);
	*op = g.op;
}

int radiant_radio_tx(const struct radiant_tx_req *req, uint32_t *op)
{
	uint8_t frame[RS_FRAME_MAX];
	uint32_t lead;
	uint16_t crc;
	unsigned int key;
	int rc;

	if (req == NULL || req->fmt == NULL || req->body == NULL || op == NULL ||
	    (req->fmt->len_mode == RADIANT_LEN_FIXED && req->fmt->body_len == 0u) ||
	    req->rf_index > RADIANT_RF_INDEX_MAX) {
		return RADIANT_RADIO_EINVAL;
	}
	if (!fmt_ok(req->fmt, req->addr_len) || req->body_len != req->fmt->body_len) {
		return RADIANT_RADIO_ENOTSUP;
	}
	memcpy(frame, req->body, req->body_len);
	crc = rs_crc16(rs_crc16(0xFFFFu, req->addr, req->addr_len), frame, req->body_len);
	frame[req->body_len] = (uint8_t)(crc >> 8);
	frame[req->body_len + 1u] = (uint8_t)crc;
	lead = RS_TX_LEAD_US(req->addr_len);

	key = radiant_port_irq_lock();
	note_reply(req->t_sync_at, lead);
	rc = arm_check();
	if (rc != RADIANT_RADIO_OK_RC) {
		/* as it is */
	} else if (!reachable(req->t_sync_at, lead)) {
		g.stats.arm_late++;
		rc = RADIANT_RADIO_ETIME;
	} else if (!rs_chip_tx_load(req->rf_index, &req->power, req->addr, req->addr_len, frame,
				    (uint8_t)(req->body_len + 2u))) {
		rc = RADIANT_RADIO_ENOTSUP;
	} else {
		g.t_sync_at = req->t_sync_at;
		arm(OP_TX, req->t_sync_at, lead, op);
	}
	radiant_port_irq_unlock(key);
	return rc;
}

int radiant_radio_rx(const struct radiant_rx_req *req, uint32_t *op)
{
	const struct radiant_rx_filter *f;
	uint32_t lead;
	unsigned int key;
	int rc;

	if (req == NULL || req->fmt == NULL || req->filters == NULL || op == NULL ||
	    req->n_filters == 0u ||
	    (req->fmt->len_mode == RADIANT_LEN_FIXED && req->fmt->body_len == 0u) ||
	    req->t_close < req->t_open || req->rf_index > RADIANT_RF_INDEX_MAX) {
		return RADIANT_RADIO_EINVAL;
	}
	f = &req->filters[0];
	if (req->n_filters > 1u || !fmt_ok(req->fmt, f->addr_len) || f->wild_last) {
		return RADIANT_RADIO_ENOTSUP;
	}
	lead = RS_RX_LEAD_US(f->addr_len);

	key = radiant_port_irq_lock();
	rc = arm_check();
	if (rc != RADIANT_RADIO_OK_RC) {
		/* as it is */
	} else if (!reachable(req->t_open, lead)) {
		g.stats.arm_late++;
		rc = RADIANT_RADIO_ETIME;
	} else if (!rs_chip_rx_load(req->rf_index, f->addr, f->addr_len,
				    (uint8_t)(req->fmt->body_len + 2u))) {
		rc = RADIANT_RADIO_ENOTSUP;
	} else {
		memcpy(g.addr, f->addr, f->addr_len);
		g.addr_len = f->addr_len;
		g.body_len = req->fmt->body_len;
		g.t_open = req->t_open;
		g.t_close = req->t_close;
		g.flags = req->flags;
		arm(OP_RX, req->t_open, lead, op);
	}
	radiant_port_irq_unlock(key);
	return rc;
}

int radiant_radio_ed(const struct radiant_ed_req *req, uint32_t *op)
{
	(void)req;
	(void)op;
	return RADIANT_RADIO_ENOTSUP;
}

int radiant_radio_abort(void)
{
	enum op_kind kind;
	unsigned int key;

	if (!g.inited) {
		return RADIANT_RADIO_ESTATE;
	}
	key = radiant_port_irq_lock();
	kind = g.kind;
	if (g.st == ST_IDLE) {
		radiant_port_irq_unlock(key);
		return RADIANT_RADIO_OK_RC;
	}
	if (g.st == ST_AIR) {
		rs_chip_stop();
	}
	rs_chip_alarm_stop();
	g.st = ST_IDLE;
	g.kind = OP_NONE;
	g.stats.aborts++;
	/* Before returning, and nested if a callback called us. Still locked:
	 * nothing may arm between the end and its event. */
	if (kind == OP_TX) {
		finish_tx(RADIANT_RADIO_STATUS_ABORTED);
	} else {
		finish_rx(RADIANT_RADIO_STATUS_ABORTED);
	}
	radiant_port_irq_unlock(key);
	return RADIANT_RADIO_OK_RC;
}
