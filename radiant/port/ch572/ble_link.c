/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_link.c - port/ble/ble_link.h on the CH572, over WCH's radio library.
 * Section numbers: Bluetooth Core, Vol 6, Part B.
 *
 * Console: B status, Z its counters to zero, A <0|1> advertise. With BLE_TRACE,
 * T the last radio events. With BLE_SECURITY, K its state, K 0 forget the bonds;
 * with BLE_PAIR_BUTTON that is what a hold of 15 s does.
 */

#include <stddef.h>
#include <string.h>

#include <radiant/radiant_radio_simple.h>

#include "CH57x_common.h"
#include "CH572rf.h"
#include "ble_conn.h"
#include "ble_link.h"
#ifdef BLE_SECURITY
#include "ble_pair.h"
#include "ble_rand.h"
#include "ble_smp.h"
#include "ch572_bond.h"
#include "ch572_usb.h"
#endif
#include "radiant_ch572.h"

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
/* From a packet's interrupt to our start call. */
#define ANSWER_US 17u
/* How late the main loop may start a window. */
#ifndef LOOP_US
#define LOOP_US 800u
#endif

enum { PDU_ADV_IND = 0, PDU_SCAN_REQ = 3, PDU_SCAN_RSP = 4, PDU_CONNECT_IND = 5 };
#define TX_ADD 0x40u

static const uint8_t adv_ch[3] = {37u, 38u, 39u};
static const uint32_t adv_khz[3] = {2402000u, 2426000u, 2480000u};

#define ADV_PDU_MAX (2u + 6u + BLE_LINK_AD_MAX)
#ifdef BLE_SECURITY
/* In the connection's queue: there is one or the other. */
#define adv_pdu ble_conn_outq[0]
#define rsp_pdu ble_conn_outq[1]
_Static_assert(ADV_PDU_MAX <= sizeof(ble_conn_outq[0]), "too long");
#else
static uint8_t adv_pdu[ADV_PDU_MAX] __attribute__((aligned(4)));
static uint8_t rsp_pdu[ADV_PDU_MAX] __attribute__((aligned(4)));
#endif
static uint8_t adv_addr[6] __attribute__((aligned(4)));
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

static volatile struct {
	uint32_t adv, req, conn;        /* advertisements, scan and connect requests */
	uint32_t events, heard, crcerr, missed; /* connection events and how each ended */
	uint32_t skipped, stolen;       /* not begun for, and ended by, RadiANT */
	uint32_t unasked;               /* ends with nothing of ours on */
	uint32_t stale;                 /* a receive that cannot be the peer's */
	uint32_t late;                  /* listening began after its time */
	uint32_t refused;               /* by the library */
	uint32_t think_max;             /* cycles, a packet to a ready answer */
	uint32_t timeouts, ends;
} stats;

/* Two of the radio's registers keep what a 2.4G frame (RadiANT's) set, and the
 * library does not set them back for a BLE frame: after one, BLE neither sends
 * nor hears, not even after RFRole_BasicInit(). Found by comparing the block's
 * registers before and after (bench, 2026-12-25); these are the values it has
 * before the first 2.4G frame. The first is the one that matters. */
#define RF_FRAME_CFG (*(volatile uint32_t *)0x4000C154u)
#define RF_FRAME_CFG_BLE 0x00010000u
#define PKT_DET_CFG5 (*(volatile uint32_t *)0x4000C124u)
#define PKT_DET_CFG5_BLE 0x22521412u

static BLE_FAST void ble_frames(void)
{
	RF_FRAME_CFG = RF_FRAME_CFG_BLE;
	PKT_DET_CFG5 = PKT_DET_CFG5_BLE;
}

static bool advertise = true;
static bool connected; /* the last pass had a connection */
static uint8_t chan;
static uint32_t adv_due;
static volatile bool got_connect;
static uint8_t connect_data[22]; /* a copy: the radio still writes to rx_pdu */
static volatile uint32_t connect_end; /* SysTick at the end of CONNECT_IND */
static uint32_t wide_us;              /* this event's */

/* BLE_TRACE: the last radio events, kept as they are once one looks wrong.
 * who: 'B' ours, 'R' RadiANT's or nobody's, 'L' a listen started. */
#ifdef BLE_TRACE
#define TRACE_N 14u
static struct {
	uint32_t t;
	uint8_t who, sta, state, len;
} trace[TRACE_N];
static volatile uint8_t trace_at, trace_stop;

static BLE_FAST void trace_add(char who, uint32_t sta, uint32_t t)
{
	if (trace_stop == 0u) {
		trace[trace_at].t = t;
		trace[trace_at].who = (uint8_t)who;
		trace[trace_at].sta = (uint8_t)sta;
		trace[trace_at].state = (uint8_t)state;
		trace[trace_at].len = rx_pdu[1];
		trace_at = (trace_at + 1u) % TRACE_N;
	}
}

static BLE_FAST void trace_freeze(uint8_t why)
{
	if (trace_stop == 0u) {
		trace_stop = why;
	}
}

static void ble_trace_print(void)
{
	uint32_t last;

	ch572_printf("trace why %u: ", trace_stop);
	trace_freeze(9u); /* not while it is printed */
	last = trace[(trace_at + TRACE_N - 1u) % TRACE_N].t;
	for (uint8_t i = 0u; i < TRACE_N; i++) {
		uint8_t k = (trace_at + i) % TRACE_N;

		ch572_printf("%d%c%x/%u/%u ", (int)(trace[k].t - last) / (int)CH572_HCLK_MHZ,
			     trace[k].who, trace[k].sta, trace[k].state, trace[k].len);
	}
	ch572_printf("\r\n");
	trace_stop = 0u;
}
#else
#define trace_add(who, sta, t) ((void)0)
#define trace_freeze(why) ((void)0)
#endif

static BLE_FAST void send(const uint8_t *pdu)
{
	tx.txDMA = (uint32_t)pdu;
	tx.waitTime = TX_WAIT_US * 2u;
	if (RFIP_StartTx(&tx) != 0u) {
		stats.refused++;
	}
}

static BLE_FAST void listen(uint32_t us)
{
	ble_frames();
	rx.timeOut = us * 2u;
	if (RFIP_SetRx(&rx) != 0u) {
		stats.refused++;
	}
}

static BLE_FAST void wait_from(uint32_t t, uint32_t us)
{
	uint32_t took = SysTick->CNT - t;

	if (took > stats.think_max) {
		stats.think_max = took;
	}
	while (SysTick->CNT - t < CYC(us)) {
	}
}

static BLE_FAST void on_radio(uint32_t sta, uint32_t t)
{
	bool good = (sta & RF_STATE_RX) != 0u;
	bool sending = state == ADV || state == ANSWER || state == EV_ANSWER;

	trace_add('B', sta, t);

	/* A radio that was not stopped reports noise as a receive: only an end
	 * that fits what is running counts. */
	if (sending != ((sta & RF_STATE_TX_FINISH) != 0u)) {
		stats.unasked++;
		return;
	}
	if (sending) {
		if (state == ADV) {
			state = LISTEN;
			listen(ADV_LISTEN_US);
			stats.adv++;
			return;
		}
	} else if (state == EV_LISTEN) {
		uint32_t start = t - CYC(RX_END_US + 80u + 8u * rx_pdu[1]);

		if (good && !ble_conn_in_time(start, wide_us + 20u)) {
			/* Not where the peer's can be. The schedule would
			 * follow it: a packet placed 1 ms early once left the
			 * link silent for 2 s. */
			stats.stale++;
			trace_freeze(1u);
			good = false;
		} else if (good || (sta & RF_STATE_RX_CRCERR) != 0u) {
			const uint8_t *p = ble_conn_exchange(rx_pdu, good);

			state = EV_ANSWER;
			wait_from(t, ANSWER_US);
			send(p);
			if (good) {
				ble_conn.heard_at = start;
				ble_conn.heard_now = true;
				stats.heard++;
			} else {
				stats.crcerr++;
			}
			return;
		}
		stats.missed++;
	} else if (state == LISTEN && good) {
		uint8_t type = rx_pdu[0] & 0x0Fu;

		/* Not memcmp(): it is in flash, and there are 17 us. */
		if (*(uint32_t *)&rx_pdu[8] == *(uint32_t *)&adv_addr[0] &&
		    *(uint16_t *)&rx_pdu[12] == *(uint16_t *)&adv_addr[4]) {
			if (type == PDU_SCAN_REQ && rx_pdu[1] == 12u) {
				state = ANSWER;
				wait_from(t, ANSWER_US);
				send(rsp_pdu);
				stats.req++;
				return;
			}
			if (type == PDU_CONNECT_IND && rx_pdu[1] == 34u) {
				connect_end = t - CYC(RX_END_US);
				memcpy(connect_data, &rx_pdu[14], sizeof(connect_data));
#ifdef BLE_SECURITY
				memcpy(ble_smp_central.v, &rx_pdu[2], 6u);
				ble_smp_central.v[6] = (rx_pdu[0] >> 6) & 1u;
#endif
				got_connect = true;
				stats.conn++;
			}
		}
	}
	state = IDLE;
	ended = true;
}

BLE_FAST bool ch572_guest_event(uint32_t sta, uint32_t systick)
{
	if (state == IDLE) {
		trace_add('R', sta, systick);
		return false;
	}
	on_radio(sta, systick);
	return true;
}

BLE_FAST void ch572_guest_stop(void)
{
	if (state != IDLE) {
		(void)RFRole_Stop();
		PFIC_ClearPendingIRQ(BLEB_IRQn);
		PFIC_ClearPendingIRQ(BLEL_IRQn);
		state = IDLE;
		ended = true;
		stats.stolen++;
	}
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

#ifdef BLE_SECURITY
static uint8_t *pdu_head(uint8_t *pdu, uint8_t type)
{
	pdu[0] = type | TX_ADD;
	memcpy(&pdu[2], adv_addr, sizeof(adv_addr));
	return &pdu[8];
}
#endif

static void to_advertising(void)
{
#ifdef BLE_SECURITY
	adv_pdu[1] = 6u + ble_link_adv(pdu_head(adv_pdu, PDU_ADV_IND));
	rsp_pdu[1] = 6u + ble_link_scan(pdu_head(rsp_pdu, PDU_SCAN_RSP));
#endif
	tx.accessAddress = rx.accessAddress = ADV_AA;
	tx.crcInit = rx.crcInit = ADV_CRC_INIT;
	chan = 0u;
	adv_due = SysTick->CNT;
}

#ifdef BLE_SECURITY
static struct {
	uint32_t slowest; /* us, of what ble_chip_quiet_us() allowed */
	uint32_t unknown;
	bool forget;      /* the bonds, when there is time */
} sec;

/* Until RadiANT's next operation or our next event, whichever comes first. With
 * nothing of RadiANT's planned its main loop may owe an answer: not now. */
uint32_t ble_chip_quiet_us(void)
{
	uint32_t left = rs_quiet_us();
	int32_t ours;

	if (state != IDLE || ended) {
		return 0u;
	}
	if (left == UINT32_MAX) {
		sec.unknown++;
		return 0u;
	}
	if (!ble_conn.on) {
		return left;
	}
	ours = (int32_t)(ble_conn.anchor -
			 CYC(ble_conn_wide_us() + RX_SETTLE_US + LOOP_US) - SysTick->CNT) /
	       (int32_t)CH572_HCLK_MHZ;
	if (ours <= 0) {
		return 0u;
	}
	return (uint32_t)ours < left ? (uint32_t)ours : left;
}

void *ble_chip_pool(bool take)
{
	return ch572_usb_lend(take);
}

/* Not in the middle of a pairing, which has the room for it: the button's build ends
 * that first, and every encrypted link with it. Again in each pass until it is done, as
 * a client may come back meanwhile. */
static void forget_poll(void)
{
	uint32_t *room;

#ifdef BLE_PAIR_BUTTON
	if (sec.forget) {
		ble_conn_unpair();
	}
#endif
	if (!sec.forget || ble_chip_quiet_us() < 3000u) {
		return;
	}
	room = ch572_usb_lend(true);
	if (room != NULL) {
		bool gone = ch572_bond_forget(room);

		sec.forget = false;
		(void)ch572_usb_lend(false);
		if (!gone) {
			ch572_printf("ch572 ble: bonds not forgotten, restart and try again\r\n");
		}
		ble_smp_forgotten();
#ifdef BLE_PAIR_BUTTON
		ble_pair_erased(ch572_uptime_ms(), gone);
		if (gone) {
			ch572_printf("ch572 ble: every pairing erased\r\n");
		}
#endif
	}
}
#endif

#ifdef BLE_PAIR_BUTTON
/* PA`BLE_PAIR_BUTTON`, to ground when pressed. WCH's documents give PA1 to the ROM
 * bootloader (evaluation board reference, 4) and PA8 or PA7 to the reset
 * (datasheet, table 2-3); PA0 and PA1 are USB's. */
#define PIN_OK(pin) (((pin) >= 2 && (pin) <= 6) || ((pin) >= 9 && (pin) <= 11))
_Static_assert(PIN_OK(BLE_PAIR_BUTTON), "BLE_PAIR_BUTTON: PA2 to PA6 or PA9 to PA11");
_Static_assert(PIN_OK(BLE_PAIR_LIGHT), "BLE_PAIR_LIGHT: PA2 to PA6 or PA9 to PA11");
_Static_assert(BLE_PAIR_LIGHT != BLE_PAIR_BUTTON, "the button and its light on one pin");
#define BUTTON_BIT (1u << BLE_PAIR_BUTTON)

static void pair_light(bool on)
{
	ch572_gpio_out(BLE_PAIR_LIGHT, on != (BLE_PAIR_LIGHT_ACTIVE_LOW != 0));
}

static void button_begin(void)
{
	pair_light(false);
	R32_PA_DIR &= ~BUTTON_BIT;
	R32_PA_PD_DRV &= ~BUTTON_BIT;
	R32_PA_PU |= BUTTON_BIT;
	ble_pair_begin();
}

static void button_poll(void)
{
	uint32_t now = ch572_uptime_ms();
	bool was = ble_pair_open();

	if (ble_pair_button(now, (R32_PA_PIN & BUTTON_BIT) == 0u)) {
		sec.forget = true;
	}
	pair_light(ble_pair_light(now));
	if (ble_pair_open() != was) {
		ch572_printf("ch572 ble: pairing %s\r\n", was ? "closed" : "open");
	}
}
#endif

static void event_poll(void)
{
	uint8_t c = ble_conn.channel;
	uint32_t irq;
	int32_t to;

	wide_us = ble_conn_wide_us();
	to = (int32_t)(ble_conn.anchor - CYC(wide_us + RX_SETTLE_US + LOOP_US) - SysTick->CNT);
	if (to > 0) {
		return;
	}
	tx.whiteChannel = rx.whiteChannel = c;
	tx.frequency = rx.frequency = (c < 11u ? 2404u + 2u * c : 2428u + 2u * (c - 11u)) * 1000u;
	irq = irq_off();
	to = (int32_t)(ble_conn.anchor - CYC(RX_SETTLE_US) - SysTick->CNT) /
	     (int32_t)CH572_HCLK_MHZ;
	stats.events++;
	if (to < 0) {
		stats.late++;
	}
	if (to < -(int32_t)(wide_us + ble_conn.window_us) ||
	    rs_quiet_us() < (uint32_t)(to + (int32_t)(wide_us + ble_conn.window_us + CONN_NEED_US))) {
		irq_back(irq);
		stats.skipped++;
		ble_conn_event_over(ch572_uptime_ms());
		return;
	}
	state = EV_LISTEN;
	started = SysTick->CNT;
	trace_add('L', 0u, started);
	lasts_us = (uint32_t)(to + (int32_t)(RX_SETTLE_US + 40u + wide_us + ble_conn.window_us));
	listen(lasts_us);
	irq_back(irq);
}

static void advertise_poll(void)
{
	uint32_t irq;

	if (!advertise || (int32_t)(SysTick->CNT - adv_due) < 0) {
		return;
	}
	irq = irq_off();
	if (rs_quiet_us() < ADV_NEED_US) {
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

/* What ended was an advertisement, or a connection's event. */
static void ended_poll(void)
{
	uint32_t irq = irq_off();

	ended = false;
	/* The radio would go on receiving, and tell noise as a packet. */
	if (rs_quiet_us() != 0u) {
		(void)RFRole_Stop();
	}
	irq_back(irq);
	if (ble_conn.on) {
		ble_conn_event_over(ch572_uptime_ms());
	} else if (got_connect) {
		got_connect = false;
		if (ble_conn_open(connect_data, connect_end, ch572_uptime_ms())) {
			tx.accessAddress = rx.accessAddress = ble_conn.access;
			tx.crcInit = rx.crcInit = ble_conn.crc_init;
		}
	} else {
		chan = (chan + 1u) % 3u;
	}
}

void ble_link_poll(void)
{
#ifdef BLE_PAIR_BUTTON
	button_poll();
#endif
	if (state != IDLE) {
		/* An end that never came. */
		if (SysTick->CNT - started > CYC(20000u + lasts_us)) {
			uint32_t irq = irq_off();

			if (state != IDLE) { /* or RadiANT has the radio now */
				(void)RFRole_Stop();
				stats.refused += 1000u;
				state = IDLE;
				ended = true;
			}
			irq_back(irq);
		}
		return;
	}
	if (ended) {
		ended_poll();
	}
#ifdef BLE_SECURITY
	forget_poll();
#endif
	if (ble_conn.on && ble_conn_timed_out(ch572_uptime_ms())) {
		stats.timeouts++;
		ble_conn_close(BLE_REASON_TIMEOUT);
	}
	if (ble_conn.on) {
#ifdef BLE_SECURITY
		uint32_t t = SysTick->CNT;

		ble_conn_poll();
		t = (SysTick->CNT - t) / CH572_HCLK_MHZ;
		if (t > sec.slowest) {
			sec.slowest = t;
		}
#else
		ble_conn_poll();
#endif
	}
	if (ble_conn.on) {
		connected = true;
		event_poll();
		return;
	}
	if (connected) {
		connected = false;
		stats.ends++;
		to_advertising();
	}
	advertise_poll();
}

#ifndef BLE_SECURITY
static void pdu_init(uint8_t *pdu, uint8_t type, const uint8_t *data, uint8_t len)
{
	len = len < BLE_LINK_AD_MAX ? len : BLE_LINK_AD_MAX;
	pdu[0] = type | TX_ADD;
	pdu[1] = 6u + len;
	memcpy(&pdu[2], adv_addr, sizeof(adv_addr));
	memcpy(&pdu[8], data, len);
}
#endif

#ifdef BLE_SECURITY
void ble_link_init(const uint8_t addr[6])
#else
void ble_link_init(const uint8_t addr[6], const uint8_t *adv, uint8_t adv_len,
		   const uint8_t *scan, uint8_t scan_len)
#endif
{
	memcpy(adv_addr, addr, sizeof(adv_addr));
#ifdef BLE_SECURITY
	memcpy(ble_smp_own.v, addr, 6u);
	ble_smp_own.v[6] = 1u;
#else
	pdu_init(adv_pdu, PDU_ADV_IND, adv, adv_len);
	pdu_init(rsp_pdu, PDU_SCAN_RSP, scan, scan_len);
#endif
	tx.crcPoly = rx.crcPoly = CRC_POLY;
	tx.properties = rx.properties = PHY_MODE_PHY_1M | BB_WHITENING_CH;
	tx.txPowerVal = LL_TX_PWR_0_DBM;
	rx.rxDMA = (uint32_t)rx_pdu;
	rx.rxMaxLen = 40u;
#ifdef BLE_SECURITY
	/* Before the radio is on: both take their time. */
	ch572_bond_begin(ch572_usb_lend(true));
	(void)ch572_usb_lend(false);
	(void)ble_rand_begin();
#endif
#ifdef BLE_PAIR_BUTTON
	button_begin();
#endif
	to_advertising();
}

int ch572_ble_command(const char *line)
{
	const struct ble_conn *c = &ble_conn;

	switch (line[0]) {
	case 'A':
		advertise = line[1] != '\0' && line[2] == '1';
		return 1;
	case 'Z':
		memset((void *)&stats, 0, sizeof(stats));
		ble_conn.off_min = INT32_MAX;
		ble_conn.off_max = INT32_MIN;
		return 1;
#ifdef BLE_TRACE
	case 'T':
		ble_trace_print();
		return 1;
#endif
#ifdef BLE_SECURITY
	case 'K': { /* K: encryption; K 0: forget the bonds */
		uint8_t n = 0u;

		if (line[1] != '\0' && line[2] == '0') {
			sec.forget = true;
			return 1;
		}
		for (uint8_t i = 0u; i < BLE_BONDS; i++) {
			n += ble_chip_bond(i) != NULL;
		}
		ch572_printf("ch572 ble: encrypted %u, bonds %u of %u, room %u, random %u, slowest "
			     "poll %u us, no plan %u, why %u\r\n",
			     ble_conn_encrypted(), n, BLE_BONDS, ble_chip_bond_room(), ble_rand_ok(),
			     (unsigned int)sec.slowest, (unsigned int)sec.unknown, c->reason);
		sec.slowest = 0u;
		return 1;
	}
#endif
	case 'B':
		break;
	default:
		return 0;
	}
	ch572_printf("ch572 ble: on %u age %u s interval %u us | adv %u req %u conn %u | "
		     "events %u heard %u crcerr %u missed %u skipped %u late %u off %d..%d | ",
		     c->on, c->on ? (unsigned int)((ch572_uptime_ms() - c->open_ms) / 1000u) : 0u,
		     c->on ? (unsigned int)c->interval_us : 0u, (unsigned int)stats.adv,
		     (unsigned int)stats.req, (unsigned int)stats.conn, (unsigned int)stats.events,
		     (unsigned int)stats.heard, (unsigned int)stats.crcerr,
		     (unsigned int)stats.missed, (unsigned int)stats.skipped,
		     (unsigned int)stats.late, (int)c->off_min, (int)c->off_max);
	ch572_printf("dropped %u ended %u why %u ctrl %u upd %u map %u att %u ntf %u "
		     "refused %u stolen %u unasked %u think %u cyc stale %u\r\n",
		     (unsigned int)stats.timeouts, (unsigned int)stats.ends, c->reason,
		     c->last_ctrl, (unsigned int)c->updates, (unsigned int)c->maps,
		     (unsigned int)c->answers, (unsigned int)c->sent, (unsigned int)stats.refused,
		     (unsigned int)stats.stolen, (unsigned int)stats.unasked,
		     (unsigned int)stats.think_max, (unsigned int)stats.stale);
	return 1;
}
