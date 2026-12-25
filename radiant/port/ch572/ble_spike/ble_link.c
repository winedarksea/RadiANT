/* SPDX-License-Identifier: Apache-2.0 */
/* ble_link.c - see ble_link.h. Section numbers: Bluetooth Core, Vol 6, Part B. */

#include <string.h>

#include "ble_link.h"
#include "ch572_board.h"

#define FAST __attribute__((noinline, section(".highcode.ble")))
#define CYC(us) ((us) * CH572_HCLK_MHZ)

#define ADV_AA 0x8E89BED6u
#define ADV_CRC_INIT 0x555555u
#define CRC_POLY 0x80032Du /* as WCH's examples write BLE's polynomial */
#define ADV_PERIOD_US 100000u
#define ADV_LISTEN_US 400u
#define ADV_NEED_US 1600u  /* one channel: ours, a request, the answer */
#define CONN_NEED_US 1500u /* one exchange, besides the window's width */

#define TX_WAIT_US 80u
#define RX_SETTLE_US 140u
#define RX_END_US 27u
/* How late the main loop may start a window. */
#ifndef LOOP_US
#define LOOP_US 300u
#endif
#define SCA_PPM 550u /* the worst the peer may have, and our crystal */

enum { PDU_ADV_IND = 0, PDU_SCAN_REQ = 3, PDU_SCAN_RSP = 4, PDU_CONNECT_IND = 5 };
#define TX_ADD 0x40u
enum { LLID_CONT = 1, LLID_START = 2, LLID_CTRL = 3 };

static const uint8_t adv_ch[3] = {37u, 38u, 39u};
static const uint32_t adv_khz[3] = {2402000u, 2426000u, 2480000u};

/* A random static address, lowest byte first. */
#define ADDR 0x72, 0x05, 0x52, 0x44, 0x41, 0xD2
static uint8_t adv_pdu[] __attribute__((aligned(4))) = {
	PDU_ADV_IND | TX_ADD, 6 + 7, ADDR, 2, 0x01, 0x06, 3, 0x03, 0x26, 0x18};
static uint8_t rsp_pdu[] __attribute__((aligned(4))) = {
	PDU_SCAN_RSP | TX_ADD, 6 + 9, ADDR, 8, 0x09, 'C', 'H', '5', '7', '2', 'S', 'P'};
static const uint8_t adv_addr[6] __attribute__((aligned(4), section(".data.ble"))) = {ADDR};
/* WCH's guide asks for its longest frame, and means it: rxMaxLen does not stop a
 * packet whose length byte arrived wrong. With 64 bytes the radio wrote 128,
 * over RadiANT's state (bench, 2026-12-25). */
static uint8_t rx_pdu[264] __attribute__((aligned(4)));

static rfipTx_t tx;
static rfipRx_t rx;
static volatile enum { IDLE, ADV, LISTEN, ANSWER, EV_LISTEN, EV_ANSWER } state;
static volatile bool ended; /* the operation is over: the main loop goes on */
static uint32_t started;    /* SysTick at the operation's start, */
static uint32_t lasts_us;   /* and the longest it can take */

/* Two of the radio's registers keep what a 2.4G frame (RadiANT's) set, and the
 * library does not set them back for a BLE frame: after one, BLE neither sends
 * nor hears, not even after RFRole_BasicInit(). Found by comparing the block's
 * registers before and after (bench, 2026-12-25); these are the values it has
 * before the first 2.4G frame. The first is the one that matters. */
#define RF_FRAME_CFG (*(volatile uint32_t *)0x4000C154u)
#define RF_FRAME_CFG_BLE 0x00010000u
#define PKT_DET_CFG5 (*(volatile uint32_t *)0x4000C124u)
#define PKT_DET_CFG5_BLE 0x22521412u

static FAST void ble_frames(void)
{
	RF_FRAME_CFG = RF_FRAME_CFG_BLE;
	PKT_DET_CFG5 = PKT_DET_CFG5_BLE;
}

volatile struct ble_link_stats ble_stats;
volatile uint32_t ble_delay_us = 17u;
bool ble_on;

/* Advertising. */
static uint8_t chan;
static uint32_t adv_due;

/* The connection. */
static volatile bool got_connect;
static volatile uint32_t connect_end; /* SysTick at the end of CONNECT_IND */
static bool connected;
static uint8_t map[5], used[37], n_used, hop, unmapped;
static uint32_t interval_us, timeout_us, window_us;
static uint16_t event;
static uint32_t anchor;            /* SysTick, planned start of the peer's packet */
static uint32_t slack;             /* cycles, how far from it a packet may be */
static volatile uint32_t heard_at; /* the last one heard */
static volatile bool heard_ever, heard_now;
static uint32_t conn_ms, heard_ms;

static struct {
	bool on;
	uint16_t instant;
	uint32_t interval_us, timeout_us, offset_us, window_us;
} update;
static struct {
	bool on;
	uint16_t instant;
	uint8_t map[5];
} new_map;

/* Acknowledgement (4.5.9), and one packet queue each way. */
static volatile uint8_t sn, nesn;
#define Q 4u
/* 32: the radio reads them, and must find them aligned. */
static uint8_t outq[Q][32] __attribute__((aligned(4)));
static uint8_t empty_pdu[2] __attribute__((aligned(4)));
static uint8_t inq[Q][2 + 27];
static volatile uint8_t out_in, out_out, in_in, in_out;
static uint8_t *flight; /* sent and not acknowledged */

#ifdef BLE_TRACE
#define TRACE_N 14u
static struct {
	uint32_t t;
	uint8_t who, sta, state, len;
} trace[TRACE_N];
static volatile uint8_t trace_at, trace_stop;
static volatile uint32_t ev_end;             /* our last event's end */
static volatile uint32_t dup_n, dup_max, dup_late; /* cycles after ev_end */

FAST void ble_trace(char who, uint32_t sta, uint32_t t)
{
	if (who == 'R' && (sta & RF_STATE_RX) != 0u) {
		uint32_t d = t - ev_end;

		dup_n++;
		if (d > dup_max) {
			dup_max = d;
		}
		if (d > CYC(1000u)) {
			dup_late++;
		}
	}
	if (trace_stop == 0u) {
		trace[trace_at].t = t;
		trace[trace_at].who = (uint8_t)who;
		trace[trace_at].sta = (uint8_t)sta;
		trace[trace_at].state = (uint8_t)state;
		trace[trace_at].len = rx_pdu[1];
		trace_at = (trace_at + 1u) % TRACE_N;
	}
}

static FAST void trace_freeze(uint8_t why)
{
	if (trace_stop == 0u) {
		trace_stop = why;
	}
}

void ble_trace_print(void)
{
	ch572_printf("trace why %u dup %u max %u us late %u\r\n", trace_stop, (unsigned int)dup_n,
		     (unsigned int)(dup_max / CH572_HCLK_MHZ), (unsigned int)dup_late);
	trace_freeze(9u); /* not while it is printed */
	{
		uint32_t last = trace[(trace_at + TRACE_N - 1u) % TRACE_N].t;

		for (uint8_t i = 0u; i < TRACE_N; i++) {
			uint8_t k = (trace_at + i) % TRACE_N;

			ch572_printf("%d%c%x/%u/%u ", (int)(trace[k].t - last) / (int)CH572_HCLK_MHZ,
				     trace[k].who, trace[k].sta, trace[k].state, trace[k].len);
		}
		ch572_printf("\r\n");
		trace_stop = 0u;
	}
	dup_max = 0u;
}
#else
#define trace_freeze(why) ((void)0)
#endif

static FAST void send(const uint8_t *pdu)
{
	tx.txDMA = (uint32_t)pdu;
	tx.waitTime = TX_WAIT_US * 2u;
	if (RFIP_StartTx(&tx) != 0u) {
		ble_stats.refused++;
	}
}

static FAST void listen(uint32_t us)
{
	ble_frames();
	rx.timeOut = us * 2u;
	if (RFIP_SetRx(&rx) != 0u) {
		ble_stats.refused++;
	}
}

static FAST void wait_from(uint32_t t, uint32_t us)
{
	uint32_t took = SysTick->CNT - t;

	if (took > ble_stats.think_max) {
		ble_stats.think_max = took;
	}
	while (SysTick->CNT - t < CYC(us)) {
	}
}

/* The peer's packet: what it acknowledges, what it brings, and our answer. */
static FAST const uint8_t *exchange(bool good)
{
	uint8_t *p;

	if (good) {
		uint8_t h = rx_pdu[0];
		uint8_t len = rx_pdu[1];

		if (flight != NULL && ((h >> 2) & 1u) != sn) {
			sn ^= 1u;
			if (flight != empty_pdu) {
				out_out = (out_out + 1u) % Q;
			}
			flight = NULL;
		}
		if (((h >> 3) & 1u) == nesn) {
			uint8_t next = (in_in + 1u) % Q;

			if (len == 0u) {
				nesn ^= 1u;
			} else if (len <= 27u && next != in_out) {
				memcpy(inq[in_in], rx_pdu, 2u + len);
				in_in = next;
				nesn ^= 1u;
			}
		}
	}
	if (flight == NULL) {
		if (out_out != out_in) {
			flight = outq[out_out];
		} else {
			flight = empty_pdu;
			empty_pdu[0] = LLID_CONT;
			empty_pdu[1] = 0u;
		}
	}
	p = flight;
	p[0] = (p[0] & 3u) | (uint8_t)(nesn << 2) | (uint8_t)(sn << 3);
	return p;
}

FAST void ble_link_radio(rfRole_States_t sta, uint32_t t)
{
	bool good = (sta & RF_STATE_RX) != 0u;
	bool sending = state == ADV || state == ANSWER || state == EV_ANSWER;

	ble_trace('B', (uint32_t)sta, t);

	/* A radio that was not stopped reports noise as a receive: only an end
	 * that fits what is running counts. */
	if (state == IDLE || sending != ((sta & RF_STATE_TX_FINISH) != 0u)) {
		ble_stats.unasked++;
		return;
	}
	if ((sta & RF_STATE_TX_FINISH) != 0u) {
		if (state == ADV) {
			state = LISTEN;
			listen(ADV_LISTEN_US);
			ble_stats.adv++;
			return;
		}
	} else if (state == EV_LISTEN) {
		uint32_t start = t - CYC(RX_END_US + 80u + 8u * rx_pdu[1]);

		int32_t off = (int32_t)(start - anchor);
		bool ours = off >= -(int32_t)slack && off <= (int32_t)(slack + CYC(window_us));

		if (good && !ours) {
			/* Not where the peer's can be: noise. Taken for the
			 * peer's, one moved the schedule by 1 ms and the link
			 * was silent for 2 s. */
			ble_stats.stale++;
			trace_freeze(1u);
			good = false;
		} else if (good || (sta & RF_STATE_RX_CRCERR) != 0u) {
			const uint8_t *p = exchange(good);

			state = EV_ANSWER;
			wait_from(t, ble_delay_us);
			send(p);
			if (good) {
				heard_at = start;
				heard_ever = true;
				heard_now = true;
				ble_stats.heard++;
			} else {
				ble_stats.crcerr++;
			}
			return;
		}
		ble_stats.missed++;
	} else if (state == LISTEN && good) {
		uint8_t type = rx_pdu[0] & 0x0Fu;

		/* Not memcmp(): it is in flash, and there are 17 us. */
		if (*(uint32_t *)&rx_pdu[8] == *(uint32_t *)&adv_addr[0] &&
		    *(uint16_t *)&rx_pdu[12] == *(uint16_t *)&adv_addr[4]) {
			if (type == PDU_SCAN_REQ && rx_pdu[1] == 12u) {
				state = ANSWER;
				wait_from(t, ble_delay_us);
				send(rsp_pdu);
				ble_stats.req++;
				return;
			}
			if (type == PDU_CONNECT_IND && rx_pdu[1] == 34u) {
				connect_end = t - CYC(RX_END_US);
				got_connect = true;
				ble_stats.conn++;
			}
		}
	}
	state = IDLE;
	ended = true;
#ifdef BLE_TRACE
	ev_end = t;
#endif
}

/* ── Main loop ────────────────────────────────────────────────────────── */

/* Between the check that the radio is free and its start, nothing may come. */
static uint32_t irq_off(void)
{
	uint32_t s;

	__asm volatile("csrrci %0, mstatus, 8" : "=r"(s) : : "memory");
	return s & 8u;
}

static void irq_back(uint32_t s)
{
	__asm volatile("csrs mstatus, %0" : : "r"(s) : "memory");
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
	return get16(p) | ((uint32_t)get16(p + 2) << 16);
}

/* At least two channels (4.5.8.1). */
static bool map_ok(const uint8_t *m)
{
	return __builtin_popcount(m[0] | (uint32_t)m[1] << 8 | (uint32_t)m[2] << 16 |
				  (uint32_t)m[3] << 24) +
		       __builtin_popcount(m[4] & 0x1Fu) >= 2;
}

/* 7.5 ms to 4 s, and a timeout of 100 ms to 32 s that outlasts it (4.5.1, 4.5.2). */
static bool timing_ok(uint32_t interval, uint32_t timeout)
{
	return interval >= 6u && interval <= 3200u && timeout >= 10u && timeout <= 3200u &&
	       timeout * 10000u > 2u * interval * 1250u;
}

static void take_map(const uint8_t *m)
{
	memcpy(map, m, 5u);
	n_used = 0u;
	for (uint8_t c = 0u; c < 37u; c++) {
		if ((map[c >> 3] >> (c & 7u)) & 1u) {
			used[n_used++] = c;
		}
	}
}

/* Channel selection algorithm 1 (4.5.8.2). */
static void hop_on(void)
{
	uint8_t c;

	unmapped = (uint8_t)((unmapped + hop) % 37u);
	c = unmapped;
	if (((map[c >> 3] >> (c & 7u)) & 1u) == 0u) {
		c = used[c % n_used];
	}
	tx.whiteChannel = c;
	rx.whiteChannel = c;
	tx.frequency = (c < 11u ? 2404u + 2u * c : 2428u + 2u * (c - 11u)) * 1000u;
	rx.frequency = tx.frequency;
}

static void to_advertising(void)
{
	connected = false;
	tx.accessAddress = ADV_AA;
	rx.accessAddress = ADV_AA;
	tx.crcInit = ADV_CRC_INIT;
	rx.crcInit = ADV_CRC_INIT;
	chan = 0u;
	adv_due = SysTick->CNT;
}

static void connect(void)
{
	const uint8_t *d = &rx_pdu[14];

	hop = d[21] & 31u;
	if (!map_ok(&d[16]) || hop < 5u || !timing_ok(get16(&d[10]), get16(&d[14]))) {
		return;
	}
	take_map(&d[16]);
	tx.accessAddress = get32(d);
	rx.accessAddress = tx.accessAddress;
	tx.crcInit = d[4] | ((uint32_t)d[5] << 8) | ((uint32_t)d[6] << 16);
	rx.crcInit = tx.crcInit;
	window_us = d[7] * 1250u;
	anchor = connect_end + CYC(1250u + get16(&d[8]) * 1250u);
	interval_us = get16(&d[10]) * 1250u;
	timeout_us = get16(&d[14]) * 10000u;
	unmapped = 0u;
	event = 0u;
	sn = 0u;
	nesn = 0u;
	out_in = out_out = in_in = in_out = 0u;
	flight = NULL;
	heard_ever = false;
	heard_now = false;
	heard_at = anchor;
	update.on = false;
	new_map.on = false;
	ble_stats.off_min = INT32_MAX;
	ble_stats.off_max = INT32_MIN;
	conn_ms = ch572_uptime_ms();
	heard_ms = conn_ms;
	att_reset();
	connected = true;
	hop_on();
}

/* The event is over, or was never tried: plan the next. */
static void next_event(void)
{
	event++;
	if (heard_now) {
		int32_t off = (int32_t)(heard_at - anchor) / (int32_t)CH572_HCLK_MHZ;

		if (window_us == 0u && (off < -200 || off > 200)) {
			trace_freeze(2u);
		}
		if (window_us == 0u) {
			if (off < ble_stats.off_min) {
				ble_stats.off_min = off;
			}
			if (off > ble_stats.off_max) {
				ble_stats.off_max = off;
			}
		}
		anchor = heard_at;
		heard_now = false;
		heard_ms = ch572_uptime_ms();
		window_us = 0u;
	}
	anchor += CYC(interval_us);
	if (update.on && event == update.instant) {
		update.on = false;
		anchor += CYC(update.offset_us);
		window_us = update.window_us;
		interval_us = update.interval_us;
		timeout_us = update.timeout_us;
		ble_stats.updates++;
	}
	if (new_map.on && event == new_map.instant) {
		new_map.on = false;
		take_map(new_map.map);
		ble_stats.maps++;
	}
	hop_on();
}

static uint8_t *out_slot(void)
{
	return (uint8_t)((out_in + 1u) % Q) == out_out ? NULL : outq[out_in];
}

static void control(const uint8_t *p, uint8_t len)
{
	uint8_t *o = out_slot();
	uint8_t n = 0u;

	if (len == 0u) {
		return;
	}
	ble_stats.last_ctrl = p[0];
	if (o == NULL) {
		return;
	}
	memset(o, 0, 2u + 27u);
	switch (p[0]) {
	case 0x00: /* LL_CONNECTION_UPDATE_IND */
		if (len != 12u || !timing_ok(get16(&p[4]), get16(&p[8]))) {
			return;
		}
		update.window_us = p[1] * 1250u;
		update.offset_us = get16(&p[2]) * 1250u;
		update.interval_us = get16(&p[4]) * 1250u;
		update.timeout_us = get16(&p[8]) * 10000u;
		update.instant = get16(&p[10]);
		update.on = true;
		return;
	case 0x01: /* LL_CHANNEL_MAP_IND */
		if (len != 8u || !map_ok(&p[1])) {
			return;
		}
		memcpy(new_map.map, &p[1], 5u);
		new_map.instant = get16(&p[6]);
		new_map.on = true;
		return;
	case 0x02: /* LL_TERMINATE_IND: our acknowledgement has gone or will not */
		ble_stats.last_reason = len > 1u ? p[1] : 0u;
		ble_stats.terminated++;
		to_advertising();
		return;
	case 0x07: /* LL_UNKNOWN_RSP */
	case 0x0D: /* LL_REJECT_IND */
	case 0x11: /* LL_REJECT_EXT_IND */
		return;
	case 0x08: /* LL_FEATURE_REQ: none */
		o[2] = 0x09;
		n = 9u;
		break;
	case 0x0C: /* LL_VERSION_IND: 5.0, no company */
		o[2] = 0x0C;
		o[3] = 0x09;
		o[4] = 0xFF;
		o[5] = 0xFF;
		n = 6u;
		break;
	case 0x03: /* LL_ENC_REQ: unsupported feature */
		o[2] = 0x0D;
		o[3] = 0x1A;
		n = 2u;
		break;
	default:
		o[2] = 0x07;
		o[3] = p[0];
		n = 2u;
		break;
	}
	o[0] = LLID_CTRL;
	o[1] = n;
	out_in = (out_in + 1u) % Q;
}

static void l2cap_out(uint8_t *o, uint8_t cid, uint8_t len)
{
	o[0] = LLID_START;
	o[1] = 4u + len;
	o[2] = len;
	o[3] = 0u;
	o[4] = cid;
	o[5] = 0u;
	out_in = (out_in + 1u) % Q;
}

static void packets(void)
{
	while (connected && in_out != in_in) {
		const uint8_t *p = inq[in_out];
		uint8_t *o = out_slot();
		uint8_t n;

		if (o == NULL) {
			return;
		}
		if ((p[0] & 3u) == LLID_CTRL) {
			control(&p[2], p[1]);
		} else if ((p[0] & 3u) == LLID_START && p[1] > 4u && p[2] + 4u == p[1]) {
			if (p[4] == 4u) { /* attributes */
				n = att_request(&p[6], p[2], &o[6]);
				if (n != 0u) {
					l2cap_out(o, 4u, n);
					ble_stats.att++;
				}
			} else if (p[4] == 6u && p[6] == 1u) { /* pairing: not supported */
				o[6] = 5u;
				o[7] = 5u;
				l2cap_out(o, 6u, 2u);
			}
		}
		if (connected) {
			in_out = (in_out + 1u) % Q;
		}
	}
}

static void event_poll(uint32_t (*free_us)(void))
{
	/* From the last packet heard to the one planned; both 0 at first. */
	uint32_t since = (anchor - heard_at) / CH572_HCLK_MHZ;
	uint32_t wide = 50u + (uint32_t)((uint64_t)since * SCA_PPM / 1000000u);
	uint32_t irq;
	int32_t to;

	/* Until the first packet, six intervals are all it gets (4.5.2). */
	if (heard_ever ? ch572_uptime_ms() - heard_ms > timeout_us / 1000u : event >= 6u) {
		ble_stats.dropped++;
		to_advertising();
		return;
	}
	to = (int32_t)(anchor - CYC(wide + RX_SETTLE_US + LOOP_US) - SysTick->CNT);
	if (to > 0) {
		return;
	}
	irq = irq_off();
	to = (int32_t)(anchor - CYC(RX_SETTLE_US) - SysTick->CNT) / (int32_t)CH572_HCLK_MHZ;
	ble_stats.events++;
	if (to < 0) {
		ble_stats.late++;
	}
	if (to < -(int32_t)(wide + window_us) ||
	    free_us() < (uint32_t)(to + (int32_t)(wide + window_us + CONN_NEED_US))) {
		irq_back(irq);
		ble_stats.skipped++;
		next_event();
		return;
	}
	state = EV_LISTEN;
	slack = CYC(wide + 20u);
	started = SysTick->CNT;
	ble_trace('L', 0u, started);
	lasts_us = (uint32_t)(to + (int32_t)(RX_SETTLE_US + 40u + wide + window_us));
	listen(lasts_us);
	irq_back(irq);
}

void ble_link_poll(uint32_t (*free_us)(void))
{
	uint32_t irq;

	if (state != IDLE) {
		/* An end that never came. */
		if (SysTick->CNT - started > CYC(20000u + lasts_us)) {
			(void)RFRole_Stop();
			ble_stats.refused += 1000u;
			state = IDLE;
			ended = true;
		}
		return;
	}
	if (ended) {
		ended = false;
		/* The radio would go on receiving, and tell noise as a packet:
		 * one just after a listen began moved the schedule by 1 ms. */
		irq = irq_off();
		if (free_us() != 0u) {
			(void)RFRole_Stop();
		}
		irq_back(irq);
		if (connected) {
			next_event();
		} else if (got_connect) {
			got_connect = false;
			connect();
		} else {
			chan = (chan + 1u) % 3u;
		}
	}
	if (connected) {
		uint8_t *o;

		packets();
		if (connected && (o = out_slot()) != NULL) {
			uint8_t n = att_notification(&o[6]);

			if (n != 0u) {
				l2cap_out(o, 4u, n);
				ble_stats.notified++;
			}
		}
		if (connected) {
			event_poll(free_us);
		}
		return;
	}
	if (!ble_on || (int32_t)(SysTick->CNT - adv_due) < 0) {
		return;
	}
	irq = irq_off();
	if (free_us() < ADV_NEED_US) {
		irq_back(irq);
		return;
	}
	if (chan == 2u) {
		/* Not in step with a scanner: 0 to 10 ms more. */
		adv_due = SysTick->CNT + CYC(ADV_PERIOD_US + (SysTick->CNT >> 4) % 10000u);
	}
	tx.whiteChannel = rx.whiteChannel = adv_ch[chan];
	tx.frequency = rx.frequency = adv_khz[chan];
	state = ADV;
	started = SysTick->CNT;
	lasts_us = ADV_NEED_US;
	ble_frames(); /* an answer follows a listen, which did it */
	send(adv_pdu);
	irq_back(irq);
}

FAST void ble_link_stop(void)
{
	if (state != IDLE) {
		(void)RFRole_Stop();
		PFIC_ClearPendingIRQ(BLEB_IRQn);
		PFIC_ClearPendingIRQ(BLEL_IRQn);
		state = IDLE;
		ended = true;
		ble_stats.stolen++;
	}
}

FAST bool ble_link_busy(void)
{
	return state != IDLE;
}

uint32_t ble_link_interval_us(void)
{
	return connected ? interval_us : 0u;
}

uint32_t ble_link_age_s(void)
{
	return connected ? (ch572_uptime_ms() - conn_ms) / 1000u : 0u;
}

void ble_link_init(void)
{
	tx.crcPoly = CRC_POLY;
	tx.properties = PHY_MODE_PHY_1M | BB_WHITENING_CH;
	tx.txPowerVal = LL_TX_PWR_0_DBM;
	rx.crcPoly = CRC_POLY;
	rx.properties = PHY_MODE_PHY_1M | BB_WHITENING_CH;
	rx.rxDMA = (uint32_t)rx_pdu;
	rx.rxMaxLen = 40u;
	to_advertising();
}

void ble_link_print(void)
{
	volatile struct ble_link_stats *n = &ble_stats;

	ch572_printf("ch572 ble: on %u age %u s interval %u us | adv %u req %u conn %u | "
		     "events %u heard %u crcerr %u missed %u skipped %u late %u off %d..%d | ",
		     ble_on, (unsigned int)ble_link_age_s(),
		     (unsigned int)ble_link_interval_us(), (unsigned int)n->adv,
		     (unsigned int)n->req, (unsigned int)n->conn, (unsigned int)n->events,
		     (unsigned int)n->heard, (unsigned int)n->crcerr, (unsigned int)n->missed,
		     (unsigned int)n->skipped, (unsigned int)n->late, (int)n->off_min,
		     (int)n->off_max);
	ch572_printf("dropped %u bye %u why %u ctrl %u upd %u map %u att %u ntf %u "
		     "refused %u stolen %u unasked %u think %u cyc stale %u\r\n",
		     (unsigned int)n->dropped, (unsigned int)n->terminated, n->last_reason,
		     n->last_ctrl, (unsigned int)n->updates, (unsigned int)n->maps,
		     (unsigned int)n->att, (unsigned int)n->notified, (unsigned int)n->refused,
		     (unsigned int)n->stolen, (unsigned int)n->unasked,
		     (unsigned int)n->think_max, (unsigned int)n->stale);
}
