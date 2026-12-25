/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rf_bench - ANT frames in and out of the CH572's radio, one operation per
 * console line, to measure what README.md's "The radio" says. One command a
 * line, numbers in decimal:
 *
 *   k <n> <value>   a setting (radiant_ch572.h): 0 modulation index, 1 kHz or
 *                   index, 2 DET_CFG4, 3 DET_CFG3, 4 preamble
 *   d <devnum> <type> <ttype>   the channel id used by t, r and e
 *   t <count> <period_us> <dBm + 100> <rf>   heart-rate frames at a fixed pace
 *   r <ms> <address bytes> <rf>  listen, and print every frame
 *   e <ms> <delay_us> <dBm + 100>  answer each frame heard, delay after it
 *   x               stop
 *   s               status
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_radio_simple.h>

#include "ch572_board.h"
#include "radiant_ch572.h"

#define ANT_CRC                                                                                    \
	{                                                                                          \
		.width_bits = 16, .poly = 0x1021, .init = 0xFFFF, .cover_addr = true,              \
	}
static const struct radiant_pkt_format track = {
	.addr_len = 5, .body_len = 10, .max_body_len = 10, .crc = ANT_CRC};
static const struct radiant_pkt_format search = {
	.addr_len = 3, .body_len = 12, .max_body_len = 12, .crc = ANT_CRC};

static uint16_t devnum = 40277u;
static uint8_t dtype = 0x78u, ttype = 1u;

/* Transmit. */
static uint8_t body[12];
static uint32_t tx_left, tx_period, tx_op;
static radiant_time_t tx_at;
static int8_t tx_dbm;
static uint8_t rf = 57u;
static uint32_t tx_ok, tx_bad;

/* Receive. */
static radiant_time_t rx_until;
static uint8_t rx_alen;
static bool rx_on;
static uint32_t reply_us;
static struct radiant_rx_filter filter;

/* Frames heard, from the interrupt to the console. */
struct heard {
	radiant_time_t t;
	uint8_t ok, len, body[12];
	int8_t rssi;
	uint32_t tail;
};
static struct heard ring[8];
static volatile uint8_t ring_in, ring_out;
static uint32_t ring_lost;

static void address(uint8_t *a)
{
	a[0] = 0xA6u;
	a[1] = 0xC5u;
	a[2] = (uint8_t)devnum;
	a[3] = (uint8_t)(devnum >> 8);
	a[4] = dtype;
}

static bool send_at(radiant_time_t at, uint8_t control)
{
	struct radiant_tx_req q;

	memset(&q, 0, sizeof(q));
	q.fmt = &track;
	q.rf_index = rf;
	q.power.dbm = tx_dbm;
	address(q.addr);
	q.addr_len = 5u;
	body[0] = ttype;
	body[1] = control;
	q.body = body;
	q.body_len = 10u;
	q.t_sync_at = at;
	return radiant_radio_tx(&q, &tx_op) == RADIANT_RADIO_OK_RC;
}

static int listen(void)
{
	struct radiant_rx_req q;
	uint32_t op;
	radiant_time_t now = radiant_radio_now();

	memset(&q, 0, sizeof(q));
	q.fmt = rx_alen == 3u ? &search : &track;
	q.rf_index = rf;
	address(filter.addr);
	filter.addr_len = rx_alen;
	q.filters = &filter;
	q.n_filters = 1u;
	q.t_open = now + 500u;
	q.t_close = rx_until;
	q.flags = RADIANT_RX_REPORT_CRC_FAIL;
	if (reply_us != 0u) {
		q.flags |= RADIANT_RX_STOP_ON_FIRST;
	}
	return q.t_close > q.t_open ? radiant_radio_rx(&q, &op) : RADIANT_RADIO_ETIME;
}

static void on_rx(const struct radiant_rx_event *e, void *user)
{
	(void)user;
	if (e->body != NULL) {
		struct heard *h = &ring[ring_in % 8u];

		if (reply_us != 0u && e->status == RADIANT_RADIO_STATUS_OK) {
			(void)send_at(e->t_sync + reply_us, 0xC2u);
		}
		if ((uint8_t)(ring_in - ring_out) >= 8u) {
			ring_lost++;
			return;
		}
		h->t = e->t_sync;
		h->ok = e->status == RADIANT_RADIO_STATUS_OK;
		h->rssi = e->rssi_dbm;
		h->len = e->body_len;
		h->tail = ch572_radio_seen.rx_tail;
		memcpy(h->body, e->body, e->body_len);
		ring_in++;
		return;
	}
	if (radiant_radio_now() + 1000u >= rx_until) {
		rx_on = false;
	}
}

static void on_tx(const struct radiant_tx_event *e, void *user)
{
	(void)user;
	if (e->status == RADIANT_RADIO_STATUS_OK) {
		tx_ok++;
	} else {
		tx_bad++;
	}
	if (rx_on) {
		(void)listen();
	}
}

static const struct radiant_radio_cbs cbs = {.rx = on_rx, .tx = on_tx};

static void status(void)
{
	const struct ch572_radio_seen *r = &ch572_radio_seen;
	const struct rs_stats *s = rs_stats_get();
	const struct ch572_fault_record *f = ch572_last_fault();
	const uint32_t *k = (const uint32_t *)&ch572_radio_knobs;

	ch572_printf("ch572 rf bench: up %u ms, start %u, stack never used %u B, knobs %u %u %u %u "
		     "%u\r\n",
		     (unsigned int)ch572_uptime_ms(), ch572_start_cause(),
		     (unsigned int)ch572_stack_unused(), (unsigned int)k[0], (unsigned int)k[1],
		     (unsigned int)k[2], (unsigned int)k[3], (unsigned int)k[4]);
	ch572_printf("lib: tx %u rx %u crcerr %u timeout %u other %u unasked %u, tx took %u us, "
		     "call %u us\r\n",
		     (unsigned int)r->tx_done, (unsigned int)r->rx, (unsigned int)r->rx_crcerr,
		     (unsigned int)r->timeout, (unsigned int)r->other, (unsigned int)r->unasked,
		     (unsigned int)r->tx_us, (unsigned int)r->start_us);
	ch572_printf("engine: tx %u/%u rx %u crc %u outside %u late %u/%u us arm late %u busy %u "
		     "lost %u spurious %u ring lost %u\r\n",
		     (unsigned int)tx_ok, (unsigned int)tx_bad, (unsigned int)s->rx_ok,
		     (unsigned int)s->rx_crc_fail, (unsigned int)s->window_drops,
		     (unsigned int)s->late, (unsigned int)s->late_max_us, (unsigned int)s->arm_late,
		     (unsigned int)s->arm_busy, (unsigned int)s->engine_lost,
		     (unsigned int)s->spurious, (unsigned int)ring_lost);
	if (f != NULL) {
		ch572_printf("last fault: cause 0x%x pc 0x%x addr 0x%x sp 0x%x ra 0x%x\r\n",
			     (unsigned int)f->cause, (unsigned int)f->pc, (unsigned int)f->addr,
			     (unsigned int)f->sp, (unsigned int)f->ra);
	}
}

static uint32_t next(const char **p)
{
	uint32_t v = 0u;

	while (**p == ' ') {
		(*p)++;
	}
	while (**p >= '0' && **p <= '9') {
		v = v * 10u + (uint32_t)(*(*p)++ - '0');
	}
	return v;
}

static void line(const char *l)
{
	const char *p = l + 1;
	uint32_t a = next(&p), b = next(&p), c = next(&p), d = next(&p);

	switch (l[0]) {
	case 'k':
		if (a < sizeof(ch572_radio_knobs) / 4u) {
			((uint32_t *)&ch572_radio_knobs)[a] = b;
		}
		break;
	case 'd':
		devnum = (uint16_t)a;
		dtype = (uint8_t)b;
		ttype = (uint8_t)c;
		break;
	case 't':
		tx_dbm = (int8_t)((int32_t)c - 100);
		tx_period = b;
		rf = (uint8_t)d;
		tx_at = radiant_radio_now() + 2000u;
		tx_left = a;
		break;
	case 'r':
	case 'e':
		tx_left = 0u;
		(void)radiant_radio_abort();
		rx_until = radiant_radio_now() + a * 1000u;
		if (l[0] == 'r') {
			reply_us = 0u;
			rx_alen = (uint8_t)b;
			rf = (uint8_t)c;
		} else {
			reply_us = b;
			rx_alen = 5u;
			rf = 57u;
			tx_dbm = (int8_t)((int32_t)c - 100);
		}
		rx_on = true;
		if (listen() != RADIANT_RADIO_OK_RC) {
			rx_on = false;
			ch572_puts("refused\r\n");
			return;
		}
		break;
	case 'x':
		tx_left = 0u;
		rx_on = false;
		reply_us = 0u;
		(void)radiant_radio_abort();
		break;
	case 's':
		status();
		return;
	default:
		ch572_puts("? see rf_bench/main.c\r\n");
		return;
	}
	ch572_puts("ok\r\n");
}

static void console(void)
{
	static char buf[48];
	static uint8_t n;
	int c = ch572_getc();

	if (c < 0) {
		return;
	}
	if (c != '\r' && c != '\n') {
		if (n < sizeof(buf) - 1u) {
			buf[n++] = (char)c;
		}
		return;
	}
	buf[n] = '\0';
	if (n != 0u) {
		line(buf);
	}
	n = 0u;
}

int main(void)
{
	bool was_on = false;

	ch572_board_init();
	if (radiant_radio_init(&cbs, NULL) != RADIANT_RADIO_OK_RC ||
	    radiant_radio_enable() != RADIANT_RADIO_OK_RC) {
		ch572_puts("no radio\r\n");
	}
	status();
	for (;;) {
		ch572_board_poll();
		console();
		if (tx_left != 0u && tx_at < radiant_radio_now() + 1500u) {
			static uint8_t count;
			uint32_t i;

			/* Heart-rate page 0, the frame's number as the beats. */
			for (i = 2u; i < 10u; i++) {
				body[i] = 0xFFu;
			}
			body[2] = 0u;
			body[8] = ++count;
			body[9] = 72u;
			if (!send_at(tx_at, 0x0Au)) {
				tx_bad++;
			}
			tx_at += tx_period;
			tx_left--;
		}
		if (ring_out != ring_in) {
			struct heard *h = &ring[ring_out % 8u];
			uint32_t i;

			ch572_printf("f %u %s %d tail %08x", (unsigned int)h->t, h->ok ? "ok" : "crc",
				     h->rssi, (unsigned int)h->tail);
			for (i = 0u; i < h->len; i++) {
				ch572_printf(" %02x", h->body[i]);
			}
			ch572_puts("\r\n");
			ring_out++;
		}
		if (was_on && !rx_on) {
			ch572_puts("end\r\n");
		}
		was_on = rx_on;
	}
}
