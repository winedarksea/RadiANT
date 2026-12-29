/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_link.c - port/ble/ble_link.h on the PHY62xx, alone on the radio: it
 * advertises, answers scans and keeps ble_conn.h's connection. No register here
 * (ble_radio.h), so the tests run it as it is. NOT RUN ON A CHIP YET.
 * Section numbers: Bluetooth Core, Vol 6, Part B.
 *
 * Console: B status, Z its counters to zero, A <0|1> advertise, I <quarter us>
 * moves every answer.
 */

#include <stddef.h>
#include <string.h>

#include <radiant/radiant_port.h>

#include "app_board.h"
#include "ble_conn.h"
#include "ble_link.h"
#include "ble_radio.h"
#include "phy62xx_app_board.h"

#define ADV_AA 0x8E89BED6u
#define ADV_CRC_INIT 0x555555u
#define ADV_PERIOD_US 100000u
/* After ours: 150 us, its preamble and access address, and some more. */
#define ADV_LISTEN_US 400u
/* An interrupt that never came: nothing takes this long after its plan. The
 * longest packet is 2.1 ms, with a length that arrived wrong. */
#define LOST_US 5000u
/* Then the radio may still be busy with it. */
#define HOLD_US 5000u

enum { PDU_ADV_IND = 0, PDU_SCAN_REQ = 3, PDU_SCAN_RSP = 4, PDU_CONNECT_IND = 5 };
#define TX_ADD 0x40u

#define ADV_PDU_MAX (2u + 6u + BLE_LINK_AD_MAX)
static uint8_t adv_pdu[ADV_PDU_MAX] __attribute__((aligned(4)));
static uint8_t rsp_pdu[ADV_PDU_MAX] __attribute__((aligned(4)));

static volatile enum { IDLE, ADV, LISTEN, ANSWER, EV_LISTEN, EV_ANSWER } state;
static volatile bool ended; /* the operation is over: the main loop goes on */
static uint32_t over_by;    /* by then it must be */

static volatile struct {
	uint32_t adv, req, conn;                /* advertisements, scan and connect requests */
	uint32_t events, heard, crcerr, missed; /* connection events and how each ended */
	uint32_t skipped;                       /* the main loop came too late for it */
	uint32_t stale;                         /* a packet that cannot be the peer's */
	uint32_t lost;                          /* an interrupt that never came */
	uint32_t timeouts, ends;
} stats;

static bool advertise = true;
static bool connected; /* the last pass had a connection */
static uint8_t chan;
static uint32_t adv_due;
static volatile bool got_connect;
static uint8_t connect_data[22];
static volatile uint32_t connect_end;
static uint32_t wide_us; /* this event's */

/* ── In the radio's interrupt ─────────────────────────────────────────── */

static void over(void)
{
	state = IDLE;
	ended = true;
}

void ble_link_sent(void)
{
	if (state == ADV) {
		state = LISTEN;
		stats.adv++;
		ble_radio_listen(ADV_LISTEN_US);
	} else if (state != IDLE) {
		over();
	}
}

void ble_link_silent(void)
{
	if (state == EV_LISTEN) {
		stats.missed++;
	}
	if (state != IDLE) {
		over();
	}
}

void ble_link_heard(const uint8_t *pdu, bool good, uint32_t start)
{
	if (state == EV_LISTEN) {
		const uint8_t *p;

		if (good && !ble_conn_in_time(start, wide_us + 20u)) {
			/* Not where the peer's can be: the schedule would follow it. */
			stats.stale++;
			stats.missed++; /* as on the CH572: the peer's was not heard */
			over();
			return;
		}
		p = ble_conn_exchange(pdu, good);
		state = EV_ANSWER;
		if (!ble_radio_answer(p)) {
			over(); /* the peer will send it again */
		}
		if (good) {
			ble_conn.heard_at = start;
			ble_conn.heard_now = true;
			stats.heard++;
		} else {
			stats.crcerr++;
		}
		return;
	}
	if (state == LISTEN && good && memcmp(&pdu[8], &adv_pdu[2], 6u) == 0) {
		uint8_t type = pdu[0] & 0x0Fu;

		if (type == PDU_SCAN_REQ && pdu[1] == 12u) {
			stats.req++;
			state = ANSWER;
			if (!ble_radio_answer(rsp_pdu)) {
				over();
			}
			return;
		}
		if (type == PDU_CONNECT_IND && pdu[1] == 34u) {
			memcpy(connect_data, &pdu[14], sizeof(connect_data));
			connect_end = start + BLE_T(8u * (1u + 4u + 2u + 34u + 3u));
			got_connect = true;
			stats.conn++;
		}
	}
	if (state != IDLE) {
		over();
	}
}

/* ── Main loop ────────────────────────────────────────────────────────── */

static void to_advertising(void)
{
	chan = 0u;
	adv_due = ble_radio_ticks();
}

/* The radio listens by its own alarm, so that the main loop may be busy. */
static void event_poll(void)
{
	uint32_t open, close, now;

	wide_us = ble_conn_wide_us();
	open = ble_conn.anchor - BLE_T(wide_us + BLE_LISTEN_US);
	close = ble_conn.anchor + BLE_T(wide_us + ble_conn.window_us + BLE_ACCESS_US + 20u);
	stats.events++;
	now = ble_radio_ticks();
	if ((int32_t)(ble_conn.anchor + BLE_T(ble_conn.window_us) - now) <
	    (int32_t)BLE_T(BLE_LISTEN_US)) {
		stats.skipped++;
		ble_conn_event_over(radiant_port_uptime_ms());
		return;
	}
	ble_radio_tune(ble_conn.channel, ble_conn.access, ble_conn.crc_init);
	over_by = close + BLE_T(LOST_US);
	state = EV_LISTEN;
	ble_radio_listen_at(open, close);
}

static void advertise_poll(void)
{
	static const uint8_t channel[3] = {37u, 38u, 39u};
	uint32_t now = ble_radio_ticks();

	if (!advertise || (int32_t)(now - adv_due) < 0) {
		return;
	}
	if (chan == 2u) {
		/* Not in step with a scanner: 0 to 10 ms more. */
		adv_due = now + BLE_T(ADV_PERIOD_US + (now >> 2) % 10000u);
	}
	ble_radio_tune(channel[chan], ADV_AA, ADV_CRC_INIT);
	over_by = now + BLE_T(LOST_US);
	state = ADV;
	ble_radio_send(adv_pdu);
}

/* What ended was an advertisement, or a connection's event. */
static void ended_poll(void)
{
	ended = false;
	if (ble_conn.on) {
		ble_conn_event_over(radiant_port_uptime_ms());
	} else if (got_connect) {
		got_connect = false;
		(void)ble_conn_open(connect_data, connect_end, radiant_port_uptime_ms());
	} else {
		chan = (chan + 1u) % 3u;
	}
}

/* An interrupt that never came. */
static void lost_poll(void)
{
	static bool hold;
	static uint32_t until;

	if (hold) {
		if ((int32_t)(ble_radio_ticks() - until) >= 0) {
			hold = false;
			over();
		}
		return;
	}
	if ((int32_t)(ble_radio_ticks() - over_by) > 0) {
		ble_radio_stop();
		if (!ended) { /* or it came just now */
			stats.lost++;
			hold = true;
			until = ble_radio_ticks() + BLE_T(HOLD_US);
		}
	}
}

void ble_link_poll(void)
{
	if (state != IDLE) {
		/* The next event waits for its time, or runs: ble_conn.c's queues
		 * are made for both at once. */
		if (ble_conn.on) {
			ble_conn_poll();
		}
		lost_poll();
		return;
	}
	if (ended) {
		ended_poll();
	}
	if (ble_conn.on && ble_conn_timed_out(radiant_port_uptime_ms())) {
		stats.timeouts++;
		ble_conn_close(BLE_REASON_TIMEOUT);
	}
	if (ble_conn.on) {
		ble_conn_poll();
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

static void pdu_init(uint8_t *pdu, uint8_t type, const uint8_t addr[6], const uint8_t *data,
		     uint8_t len)
{
	len = len < BLE_LINK_AD_MAX ? len : BLE_LINK_AD_MAX;
	pdu[0] = type | TX_ADD;
	pdu[1] = 6u + len;
	memcpy(&pdu[2], addr, 6u);
	memcpy(&pdu[8], data, len);
}

void ble_link_init(const uint8_t addr[6], const uint8_t *adv, uint8_t adv_len,
		   const uint8_t *scan, uint8_t scan_len)
{
	pdu_init(adv_pdu, PDU_ADV_IND, addr, adv, adv_len);
	pdu_init(rsp_pdu, PDU_SCAN_RSP, addr, scan, scan_len);
	ble_radio_start();
	to_advertising();
}

/* ── The board's (phy62xx_app_board.h) ────────────────────────────────── */

void phy62xx_app_radio_off(void)
{
	advertise = false;
	ble_radio_stop();
}

static void ble_status(void)
{
	const struct ble_conn *c = &ble_conn;

	app_board_printf("ble: on %u interval %u us | adv %u req %u conn %u | events %u heard %u "
			 "crcerr %u missed %u skipped %u stale %u off %d..%d | dropped %u ended %u "
			 "why %u\r\n",
			 c->on, c->on ? (unsigned int)c->interval_us : 0u, (unsigned int)stats.adv,
			 (unsigned int)stats.req, (unsigned int)stats.conn,
			 (unsigned int)stats.events, (unsigned int)stats.heard,
			 (unsigned int)stats.crcerr, (unsigned int)stats.missed,
			 (unsigned int)stats.skipped, (unsigned int)stats.stale, (int)c->off_min,
			 (int)c->off_max, (unsigned int)stats.timeouts, (unsigned int)stats.ends,
			 c->reason);
	app_board_printf("ble radio: late %u think %u/4 us trim %d/4 us unasked %u empty %u lost %u "
			 "| ctrl %u upd %u map %u att %u ntf %u\r\n",
			 (unsigned int)ble_radio_stats.late, (unsigned int)ble_radio_stats.think_max,
			 (int)ble_radio_trim, (unsigned int)ble_radio_stats.unasked,
			 (unsigned int)ble_radio_stats.empty, (unsigned int)stats.lost, c->last_ctrl,
			 (unsigned int)c->updates, (unsigned int)c->maps, (unsigned int)c->answers,
			 (unsigned int)c->sent);
	app_board_printf("ble radio: handler %d..%d/4 us after the anchor, %u times\r\n",
			 (int)ble_radio_stats.irq_min, (int)ble_radio_stats.irq_max,
			 (unsigned int)ble_radio_stats.irq_n);
}

int phy62xx_app_command(const char *line)
{
	switch (line[0]) {
	case 'A':
		advertise = app_console_number(&line[1]) != 0;
		return 1;
	case 'I':
		ble_radio_trim = app_console_number(&line[1]);
		return 1;
	case 'Z':
		memset((void *)&stats, 0, sizeof(stats));
		memset(&ble_radio_stats, 0, sizeof(ble_radio_stats));
		ble_conn.off_min = INT32_MAX;
		ble_conn.off_max = INT32_MIN;
		return 1;
	case 'B':
		ble_status();
		return 1;
	default:
		return 0;
	}
}

void app_console_radio(void)
{
	ble_status();
	app_board_status();
}
