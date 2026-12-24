/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spectrum_tx on a PHY62xx module (the Ai-Thinker PB-03F): ANT frames one
 * after another, for a spectrum analyser.
 *
 * Provenance: clean-room. Written from radiant_radio_hal.h, radiant_frame.h
 * and radiant/samples/spectrum_tx, whose frames these are: the same channel
 * ID (#0x5EC7, type 0x60, tt 5, so a stick can open a slave on exactly this
 * source), control 0x0A on the ANT+ network address, the same payloads.
 *
 * No channel and no scheduler: each transmit's completion arms the next at
 * the backend's minimum arm lead, from the radio interrupt, as the nRF
 * sample does. One frame in flight at a time, two buffers, so the frame on
 * the air is never the one being built.
 *
 * Loaded into RAM by the light's console loader (loader/README.md); nothing
 * is written to flash, and a reset brings the light in flash back.
 *
 * Console (UART0, 115200), one command a line:
 *   T <rf> <pattern> <count>  rf 2..80 (2400+rf MHz); pattern 0 zero,
 *                             1 ones, 2 0x55, 3 PRBS9, 4 heart-rate page,
 *                             5 the BLE reference frame (ble_ref.h);
 *                             count frames, 0 = until H or the next T
 *   P <0|5>                   transmit power in dBm, 0 at start. No setting
 *                             between them in the backend's table, so any
 *                             other value is refused
 *   H                         halt (after the frame on the air)
 *   S                         counters and frames a second
 *   R                         reset (back to the image in flash)
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_frame.h>
#include <radiant/radiant_port.h>
#include <radiant/radiant_radio_hal.h>

/* The nRF sample's BLE reference frame, so both images send the same one. */
#include "../../../samples/spectrum_tx/src/ble_ref.h"
#include "phy62xx_board.h"
#include "radiant_phy62xx.h"

#define ST_DEVNUM   0x5EC7u
#define ST_DEVTYPE  0x60u
#define ST_TT       0x05u
/* On top of the backend's minimum arm lead, so an interrupt that runs a
 * little late does not see its arm refused. */
#define ST_SLACK_US 30u

enum pattern { PAT_ZERO, PAT_ONES, PAT_ALT, PAT_PRBS, PAT_HR, PAT_BLE, PAT_COUNT };

static const struct radiant_channel_id st_id = {
	.device_number = ST_DEVNUM, .device_type = ST_DEVTYPE, .trans_type = ST_TT};

static const struct radiant_radio_caps *caps;
static struct radiant_frame_wire wire[2];
static uint8_t ble_body[2][BLE_REF_BODY_LEN];
static volatile uint8_t buf;
static volatile uint8_t st_rf = 57u;
static volatile uint8_t st_pat = PAT_PRBS;
static volatile int8_t st_dbm;
static volatile bool forever;
static volatile uint32_t left;      /* frames still to arm */
static volatile bool in_flight;     /* armed, terminal event not yet in */
static volatile uint32_t n_sent, n_failed, n_refused;
static volatile int last_refusal;
static uint16_t prbs = 0x1FFu;      /* PRBS9 (x^9 + x^5 + 1) */
static uint8_t hr;
static uint32_t t_start_ms, sent_at_start;

/* Unused: no ANT channel is ever opened here. */
void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	(void)msg;
}

static uint8_t prbs_byte(void)
{
	uint8_t b = 0u;

	for (int i = 0; i < 8; i++) {
		uint16_t bit = ((prbs >> 8) ^ (prbs >> 4)) & 1u;

		prbs = (uint16_t)(((prbs << 1) | bit) & 0x1FFu);
		b = (uint8_t)((b << 1) | bit);
	}
	return b;
}

static void payload_fill(uint8_t *p)
{
	switch (st_pat) {
	case PAT_ZERO:
		memset(p, 0x00, 8);
		break;
	case PAT_ONES:
		memset(p, 0xFF, 8);
		break;
	case PAT_ALT:
		memset(p, 0x55, 8);
		break;
	case PAT_PRBS:
		for (int i = 0; i < 8; i++) {
			p[i] = prbs_byte();
		}
		break;
	default: {
		/* A heart-rate page 4: previous beat, beat, count, 72 bpm. */
		uint16_t t0 = (uint16_t)(hr * 853u), t1 = (uint16_t)((hr + 1u) * 853u);

		hr++;
		p[0] = 0x04u;
		p[1] = 0xFFu;
		p[2] = (uint8_t)t0;
		p[3] = (uint8_t)(t0 >> 8);
		p[4] = (uint8_t)t1;
		p[5] = (uint8_t)(t1 >> 8);
		p[6] = hr;
		p[7] = 72u;
		break;
	}
	}
}

/* Build and arm the next frame. From the radio interrupt, or from the loop
 * with interrupts held off. */
static void arm_next(void)
{
	struct radiant_ctrl_fields ctrl = {.slot_opener = true};  /* 0x0A, broadcast */
	struct radiant_frame_wire *w = &wire[buf ^ 1u];
	struct radiant_frame f;
	struct radiant_tx_req req;
	uint8_t payload[RADIANT_FRAME_PAYLOAD_STD];
	uint32_t op = 0u;
	int rc;

	if (in_flight || (!forever && left == 0u)) {
		return;
	}
	memset(&req, 0, sizeof(req));
	req.rf_index = st_rf;
	req.power.dbm = st_dbm;
	if (st_pat == PAT_BLE) {
		uint8_t rand[BLE_REF_RAND_LEN];

		for (uint32_t i = 0u; i < sizeof(rand); i++) {
			rand[i] = prbs_byte();
		}
		ble_ref_build(req.rf_index, rand, req.addr, ble_body[buf ^ 1u]);
		req.fmt = &ble_ref_fmt;
		req.addr_len = BLE_REF_ADDR_LEN;
		req.body = ble_body[buf ^ 1u];
		req.body_len = BLE_REF_BODY_LEN;
	} else {
		payload_fill(payload);
		if (radiant_frame_make(&f, &st_id, &ctrl, payload, sizeof(payload)) !=
			    RADIANT_FRAME_OK ||
		    radiant_frame_encode(RADIANT_FRAME_CFG_TRACKING, radiant_net_addr_ant_plus,
					 &f, w) != RADIANT_FRAME_OK) {
			n_refused++;
			last_refusal = RADIANT_RADIO_EINVAL;
			return;
		}
		req.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
		memcpy(req.addr, w->addr, RADIANT_RADIO_ADDR_MAX);
		req.addr_len = w->addr_len;
		req.body = w->body;
		req.body_len = w->body_len;
	}
	req.t_sync_at = radiant_radio_now() + (radiant_time_t)caps->min_arm_lead_us + ST_SLACK_US;
	rc = radiant_radio_tx(&req, &op);
	if (rc == RADIANT_RADIO_OK_RC) {
		buf ^= 1u;
		in_flight = true;
		if (!forever) {
			left--;
		}
	} else {
		n_refused++;
		last_refusal = rc;
	}
}

static void on_tx(const struct radiant_tx_event *evt, void *user)
{
	(void)user;
	in_flight = false;
	if (evt->status == RADIANT_RADIO_STATUS_OK) {
		n_sent++;
	} else {
		n_failed++;
	}
	arm_next();
}

static void on_rx(const struct radiant_rx_event *evt, void *user)
{
	(void)evt;
	(void)user;
}

static const struct radiant_radio_cbs cbs = {.rx = on_rx, .tx = on_tx, .ed = NULL};

static void stats_print(void)
{
	uint32_t ms = radiant_port_uptime_ms() - t_start_ms;
	uint32_t sent = n_sent - sent_at_start;

	phy62xx_uart_printf("rf %u pattern %u power %d dBm %s | sent %u failed %u refused %u (last %d) | "
			    "%u frames/s over %u ms\r\n",
			    st_rf, st_pat, st_dbm, (forever || left != 0u) ? "running" : "stopped",
			    (unsigned int)sent, (unsigned int)n_failed, (unsigned int)n_refused,
			    last_refusal, ms != 0u ? (unsigned int)((uint64_t)sent * 1000u / ms) : 0u,
			    (unsigned int)ms);
}

static int parse_nums(const char *p, uint32_t *out, int max)
{
	int n = 0;

	while (*p != '\0' && n < max) {
		uint32_t v = 0u;
		bool any = false;

		while (*p == ' ') {
			p++;
		}
		for (; *p >= '0' && *p <= '9'; p++) {
			uint32_t d = (uint32_t)(*p - '0');

			/* Saturate, so an overlong number fails the range checks
			 * instead of wrapping into them. */
			v = (v > (UINT32_MAX - d) / 10u) ? UINT32_MAX : v * 10u + d;
			any = true;
		}
		if (!any) {
			break;
		}
		out[n++] = v;
	}
	return n;
}

static void console_line(const char *l)
{
	uint32_t a[3];
	int n;

	switch (l[0]) {
	case 'T':
		n = parse_nums(l + 1, a, 3);
		if (n != 3 || a[0] < 2u || a[0] > 80u || a[1] >= PAT_COUNT) {
			phy62xx_uart_puts("T <rf 2..80> <pattern 0-5> <count, 0 = until H>\r\n");
			break;
		}
		{
			unsigned int key = radiant_port_irq_lock();

			st_rf = (uint8_t)a[0];
			st_pat = (uint8_t)a[1];
			forever = a[2] == 0u;
			left = a[2];
			prbs = 0x1FFu;
			n_failed = 0u;
			n_refused = 0u;
			last_refusal = 0;
			sent_at_start = n_sent;
			t_start_ms = radiant_port_uptime_ms();
			arm_next();
			radiant_port_irq_unlock(key);
		}
		phy62xx_uart_printf("T rf %u (%u MHz) pattern %u count %u\r\n", (unsigned int)a[0],
				    (unsigned int)(2400u + a[0]), (unsigned int)a[1], (unsigned int)a[2]);
		break;
	case 'H': {
		unsigned int key = radiant_port_irq_lock();

		forever = false;
		left = 0u;
		radiant_port_irq_unlock(key);
		stats_print();
		break;
	}
	case 'P':
		if (parse_nums(l + 1, a, 1) != 1 || (a[0] != 0u && a[0] != 5u)) {
			phy62xx_uart_puts("P <0|5> dBm\r\n");
			break;
		}
		st_dbm = (int8_t)a[0];
		phy62xx_uart_printf("P %d dBm\r\n", st_dbm);
		break;
	case 'S':
		stats_print();
		break;
	case 'R':
		phy62xx_reset();
		break;
	default:
		phy62xx_uart_puts("T <rf> <pattern> <count>, P <0|5> power, H halt, S stats, R reset\r\n");
		break;
	}
}

int main(void)
{
	static char line[24];
	uint8_t n = 0u;
	int rc;

	phy62xx_board_init();
	rc = radiant_radio_init(&cbs, NULL);
	if (rc == RADIANT_RADIO_OK_RC) {
		rc = radiant_radio_enable();
	}
	caps = radiant_radio_caps_get();
	phy62xx_uart_printf("\r\nspectrum_tx on PHY62xx: #%u type 0x%02x tt 0x%02x, radio %d, "
			    "lead %u us\r\n", ST_DEVNUM, ST_DEVTYPE, ST_TT, rc,
			    (unsigned int)(caps->min_arm_lead_us + ST_SLACK_US));
	for (;;) {
		int c;

		phy62xx_wdt_feed();
		/* An arm the interrupt could not make (refused): try again. */
		if (!in_flight && (forever || left != 0u)) {
			unsigned int key = radiant_port_irq_lock();

			arm_next();
			radiant_port_irq_unlock(key);
		}
		c = phy62xx_uart_getc();
		if (c == '\r' || c == '\n') {
			if (n != 0u) {
				line[n] = '\0';
				n = 0u;
				console_line(line);
			}
		} else if (c >= 0 && n < sizeof(line) - 1u) {
			line[n++] = (char)c;
		}
		phy62xx_uart_drain();
	}
}
