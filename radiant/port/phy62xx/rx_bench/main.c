/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rx_bench on a PHY62xx module (the Ai-Thinker PB-03F): how well it receives
 * and sends, frame by frame. Bench only, loaded into RAM (README.md here).
 *
 * Provenance: clean-room. The numbered frames and their schedule are
 * archive/spikes/ble1m_tx's; the register facts are rx_settings.py's, each
 * with its public source.
 *
 * Receive: RadiANT's own receive-only slave channel, with CRC repair and the
 * payload check on. Every tracked window ends as one line: clean, repaired,
 * failed or unheard, with the bytes as they came. Before each window the
 * receive registers are set to one of up to 11 settings, dealt in shuffled
 * blocks, so all settings share one lock, one clock and one minute of room
 * noise.
 *
 * Transmit: a heart-rate master with ble1m_tx's numbered pages, schedule and
 * console (`act run`), its power chosen frame by frame. This chip has one
 * modulation, so every page is labelled Ble_1Mbit; a null run (flag 1) deals
 * both labels, sent alike.
 *
 * Console (UART0, 115200), one command a line; anything else prints it:
 *   rx <dev> <type> <tt> <period> <numbered 0|1>   listen (tt 0 = any)
 *   rx stop | rx stat
 *   set <n> <addr> <mask> <value>   setting n (1-10): register bits, tried once
 *   block <n> <n> ...               the block, up to 32; none = all default
 *   seed <n> | clear | regs
 *   act run <dev> <seed> <mask> <flags>   transmit (flag 1: null)
 *   act stop | act status
 *   R                                     reset (back to the flash image)
 *
 * A window's line:
 *   W <n> <setting> <outcome> <t us, hex> <13 bytes, hex, or -> <rssi> <foff>
 *     <carrier> <payload delivered, hex, or -> [<seq> <cond>]
 * outcome: rxb_core.h. bytes: type, trans type, control, d0..d7, CRC.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_port.h>
#include <radiant/radiant_radio_hal.h>

#include "ant_api/radiant_ant_internal.h"
#include "phy62xx_board.h"
#include "radiant_phy62xx.h"
#include "rxb_core.h"

#define CH        0u
#define HR_TYPE   0x78u
#define HR_TT     5u
#define HR_PERIOD 8070u
#define RF_ANT    57u
#define RAW_LEN   13u /* type, body, CRC of a standard tracked frame */

#define REG(a) (*(volatile uint32_t *)(a))

static const uint8_t ant_plus_key[8] = {0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45};

enum mode { M_IDLE, M_RX, M_TX };
static volatile enum mode mode;

/* ── Receive ────────────────────────────────────────────────────────────── */

struct rec {
	uint32_t n;
	uint32_t t;       /* t_sync, or the window's middle if unheard; us */
	uint32_t foot0;
	uint32_t foot1;
	uint8_t  cfg;
	uint8_t  outcome;
	uint8_t  frames;
	uint8_t  raw[RAW_LEN];
};

#define N_REC 16u
static struct rec recs[N_REC];
static volatile uint32_t rec_head; /* written by the radio interrupt */
static uint32_t rec_tail;
static volatile uint32_t rec_lost;

static struct rxb_settings set;
static uint32_t reg_last[RXB_N_REGS];
static bool reg_written;
static volatile uint32_t reg_changed; /* a bit under test moved by itself */
static struct rxb_block rx_block;
static uint8_t rx_entries[32];       /* the block as the console gave it */
static uint8_t rx_n_entries;
static uint32_t rx_seed = 1u;

static struct rec cur;               /* the window armed or open */
static bool cur_tracked;
static bool cur_bad;                 /* a frame failed its CRC in it */
static uint8_t cur_dev_type;
static radiant_time_t cur_open, cur_close;
static struct rxb_repair cur_before;
static uint32_t n_win;
static uint32_t counts[RXB_N_CFG][RXB_N_OUTCOMES];

static bool numbered;
static uint8_t delivered[8];         /* the last payload the stack handed up */
static uint32_t n_delivered, n_payload_differs;

/* Slots with no window: collisions (EVENT_CHANNEL_COLLISION: never opened, or
 * cut short), refused arms, and the time without a lock. */
static uint32_t n_collisions;
static uint32_t search_ms, search_t0;
static bool searching;
static struct radiant_phy62xx_stats rx_stats0; /* the backend's, at `rx` */

static void repair_counts(struct rxb_repair *r)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();

	r->repaired = s->crc_repaired;
	r->refuted = s->crc_repair_refuted;
	/* Both refuse a repair on its payload: outcome P. */
	r->implausible = s->crc_repair_implausible + s->crc_repair_unproven;
}

/* The engine is idle: put setting `cfg` in force. */
static void settings_apply(uint32_t cfg)
{
	for (size_t r = 0u; r < RXB_N_REGS; r++) {
		uint32_t used = set.used[r];
		uint32_t live;
		uint32_t want;

		if (used == 0u) {
			continue;
		}
		live = REG(rxb_regs[r].addr);
		if (reg_written && ((live ^ reg_last[r]) & used) != 0u) {
			reg_changed++;
		}
		want = rxb_setting_bits(&set, cfg, r);
		REG(rxb_regs[r].addr) = (live & ~used) | want;
		reg_last[r] = want;
	}
	reg_written = true;
}

void radiant_phy62xx_bench_rx_arm(uint8_t addr_len, uint8_t dev_type,
				  radiant_time_t t_open, radiant_time_t t_close)
{
	/* A search always runs on the default: a setting that hears nothing
	 * must not cost the others their channel. */
	cur_tracked = mode == M_RX && addr_len == 5u;
	memset(&cur, 0, sizeof(cur));
	if (cur_tracked) {
		/* Numbered as dealt, so a line's number gives its block. */
		cur.n = n_win++;
		cur.cfg = rxb_block_next(&rx_block);
	}
	cur.outcome = RXB_UNHEARD;
	cur.t = (uint32_t)(t_open + (t_close - t_open) / 2u);
	cur_open = t_open;
	cur_close = t_close;
	cur_dev_type = dev_type;
	cur_bad = false;
	repair_counts(&cur_before);
	settings_apply(cur.cfg);
}

/* CRC-16/CCITT-FALSE; the backend's own is not exported. */
static uint16_t crc16(uint16_t c, const uint8_t *p, uint32_t n)
{
	while (n-- > 0u) {
		c ^= (uint16_t)((uint16_t)*p++ << 8);
		for (int i = 0; i < 8; i++) {
			c = (uint16_t)((c & 0x8000u) != 0u ? (c << 1) ^ 0x1021u : c << 1);
		}
	}
	return c;
}

static uint8_t rx_addr[4]; /* [A6 C5 lo hi] of the channel */

void radiant_phy62xx_bench_rx_frame(const uint8_t *raw, uint8_t n, radiant_time_t t_sync,
				    uint32_t foot0, uint32_t foot1)
{
	enum rxb_outcome o;

	if (!cur_tracked || n != RAW_LEN) {
		return;
	}
	cur.frames++;
	if (raw[0] != cur_dev_type) {
		o = RXB_OTHER;
	} else if (t_sync < cur_open || t_sync > cur_close) {
		o = RXB_OUTSIDE;
	} else if (crc16(crc16(0xFFFFu, rx_addr, 4u), raw, 11u) ==
		   (uint16_t)(((uint16_t)raw[11] << 8) | raw[12])) {
		o = RXB_CLEAN;
	} else {
		o = RXB_FAILED;
		cur_bad = true;
	}
	if (o < cur.outcome) {
		return;
	}
	cur.outcome = (uint8_t)o;
	cur.t = (uint32_t)t_sync;
	cur.foot0 = foot0;
	cur.foot1 = foot1;
	memcpy(cur.raw, raw, RAW_LEN);
}

void radiant_phy62xx_bench_rx_end(enum radiant_radio_status status)
{
	if (!cur_tracked) {
		return;
	}
	cur_tracked = false;
	if (cur_bad && cur.outcome == RXB_FAILED) {
		struct rxb_repair after;

		repair_counts(&after);
		cur.outcome = (uint8_t)rxb_verdict(&cur_before, &after);
	} else if (cur.outcome == RXB_UNHEARD && status != RADIANT_RADIO_STATUS_TIMEOUT) {
		cur.outcome = RXB_ABORTED;
	}
	counts[cur.cfg][cur.outcome]++;
	if (rec_head - rec_tail >= N_REC) {
		rec_lost++;
		return;
	}
	recs[rec_head % N_REC] = cur;
	rec_head++;
}

static void hex(const uint8_t *p, uint32_t n)
{
	while (n-- > 0u) {
		phy62xx_uart_printf("%02x", *p++);
	}
}

/* Print the windows that had ended before the stack's last pass: whatever
 * they delivered has been handed up by now. */
static void recs_print(uint32_t upto)
{
	while ((int32_t)(upto - rec_tail) > 0) {
		const struct rec *r = &recs[rec_tail % N_REC];
		bool frame = r->outcome > RXB_UNHEARD;

		phy62xx_uart_printf("W %u %u %c %08x ", (unsigned int)r->n, r->cfg,
				    rxb_letter((enum rxb_outcome)r->outcome),
				    (unsigned int)r->t);
		if (frame) {
			hex(r->raw, RAW_LEN);
		} else {
			phy62xx_uart_puts("-");
		}
		/* The engine's own estimates (rf_phy_get_pktFoot() in the
		 * vendor's rf_phy_driver.c): level in -dBm, frequency offset
		 * in kHz, carrier sense. Not calibrated here. */
		phy62xx_uart_printf(" %d %d %u ", -(int)(r->foot1 >> 24),
				    (int)(((r->foot0 & 0x3FFu) ^ 0x200u) - 0x200u),
				    (unsigned int)(r->foot0 >> 24));
		if (r->outcome == RXB_REPAIRED) {
			hex(delivered, 8u);
		} else {
			phy62xx_uart_puts("-");
			if (r->outcome == RXB_CLEAN && memcmp(delivered, &r->raw[3], 8u) != 0) {
				n_payload_differs++;
			}
		}
		if (numbered && (r->outcome == RXB_CLEAN || r->outcome == RXB_REPAIRED)) {
			phy62xx_uart_printf(" %u %02x",
					    delivered[1] | ((unsigned int)delivered[2] << 8),
					    delivered[3]);
		}
		phy62xx_uart_puts("\r\n");
		rec_tail++;
		phy62xx_uart_drain();
	}
}

/* ── Transmit ───────────────────────────────────────────────────────────── */

/* The documented settings of the PB-03F's package (rf_phy_driver.h,
 * RF_PHY_TX_POWER_*), highest first as ble1m_tx's table. */
static const struct {
	int8_t  dbm;
	uint8_t code;
} powers[] = {{5, 0x3F}, {0, 0x1F}, {-5, 0x0A}, {-10, 0x04}, {-15, 0x02}, {-20, 0x01}};
#define N_POWERS (sizeof(powers) / sizeof(powers[0]))

static struct {
	struct rxb_block block;
	bool null_run;
	uint16_t seq;
	uint32_t queued[2];
	uint32_t tx_events;
	uint32_t errors;
	uint32_t late0, failed0, refused0;
} tx;
static volatile uint32_t tx_armed[2];

uint8_t radiant_phy62xx_bench_tx(const uint8_t *body, uint8_t len, uint8_t code)
{
	uint8_t c = mode == M_TX ? rxb_cond_of(body, len) : 0u;

	if (c == 0u || (c & RXB_COND_POWER) >= N_POWERS) {
		return code;
	}
	tx_armed[(c & RXB_COND_BLE) != 0u ? 1 : 0]++;
	return powers[c & RXB_COND_POWER].code;
}

static void send_next(void)
{
	uint32_t beats = radiant_port_uptime_ms() / 500u;
	uint16_t t = (uint16_t)(beats * 512u);
	uint8_t c = rxb_block_next(&tx.block);
	uint8_t page[8] = {0x00u, (uint8_t)tx.seq, (uint8_t)(tx.seq >> 8), c,
			   (uint8_t)t, (uint8_t)(t >> 8), (uint8_t)beats, 120u};

	if (radiant_ant_broadcast_message_tx(CH, sizeof(page), page) !=
	    RADIANT_WIRE_RESPONSE_NO_ERROR) {
		tx.errors++;
	}
	tx.queued[(c & RXB_COND_BLE) != 0u ? 1 : 0]++;
	tx.seq++;
}

/* ble1m_tx's two lines (b1m_io.py reads them), with this chip's own failures
 * at the end. */
static void tx_status(void)
{
	const struct radiant_phy62xx_stats *s = radiant_phy62xx_stats_get();

	phy62xx_uart_puts("TX dbm=");
	for (size_t i = 0u; i < N_POWERS; i++) {
		phy62xx_uart_printf("%s%d", i != 0u ? "," : "", powers[i].dbm);
	}
	phy62xx_uart_puts(" txpower=");
	for (size_t i = 0u; i < N_POWERS; i++) {
		phy62xx_uart_printf("%s%x", i != 0u ? "," : "", powers[i].code);
	}
	phy62xx_uart_puts(" board=phy62xx\r\n");
	phy62xx_uart_printf("STATUS run=%u null=%u acked=0 seq=%u queued=%u/%u armed=%u/%u "
			    "txev=%u err=%u ok=0/0 fail=0/0 rx=0/0 ",
			    mode == M_TX, tx.null_run, tx.seq, (unsigned int)tx.queued[0],
			    (unsigned int)tx.queued[1], (unsigned int)tx_armed[0],
			    (unsigned int)tx_armed[1], (unsigned int)tx.tx_events,
			    (unsigned int)tx.errors);
	phy62xx_uart_printf("txlate=%u txfailed=%u txrefused=%u\r\n",
			    (unsigned int)(s->late - tx.late0),
			    (unsigned int)(s->tx_failed - tx.failed0),
			    (unsigned int)(s->arm_late + s->arm_busy - tx.refused0));
}

/* ── The channel ────────────────────────────────────────────────────────── */

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg->len == 0u || msg->data[0] != CH) {
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID && msg->len >= 9u) {
		if (searching) {
			search_ms += radiant_port_uptime_ms() - search_t0;
			searching = false;
		}
		memcpy(delivered, &msg->data[1], 8u);
		n_delivered++;
		return;
	}
	if (msg->id != RADIANT_WIRE_MESG_RESPONSE_EVENT_ID || msg->len < 3u ||
	    msg->data[1] != 1u) {
		return;
	}
	if (msg->data[2] == RADIANT_WIRE_EVENT_TX && mode == M_TX) {
		tx.tx_events++;
		send_next();
	} else if (msg->data[2] == RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH && mode == M_RX) {
		/* The window that lost it is counted in n_win, but its own
		 * line is printed after this one. */
		phy62xx_uart_printf("LOST %u\r\n", (unsigned int)n_win);
		searching = true;
		search_t0 = radiant_port_uptime_ms();
	} else if (msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_COLLISION && mode == M_RX) {
		n_collisions++;
	}
}

static bool ch_open(uint8_t type, uint16_t dev, uint8_t dev_type, uint8_t tt, uint16_t period)
{
	radiant_ant_err_t rc;

	rc = radiant_ant_network_address_set(0u, ant_plus_key);
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_assign(CH, type, 0u, 0u);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_id_set(CH, dev, dev_type, tt);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_period_set(CH, period);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_radio_freq_set(CH, RF_ANT);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR &&
	    type != RADIANT_WIRE_CHANNEL_TYPE_MASTER) {
		rc = radiant_ant_channel_search_timeout_set(CH, 0xFFu);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_open(CH);
	}
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		phy62xx_uart_printf("bad channel 0x%02x\r\n", (unsigned int)rc);
		(void)radiant_ant_channel_unassign(CH);
	}
	return rc == RADIANT_WIRE_RESPONSE_NO_ERROR;
}

/* Close and wait (the loop's work goes on here), then the default registers. */
static void ch_stop(void)
{
	uint32_t t0 = radiant_port_uptime_ms();
	unsigned int key;

	if (mode == M_IDLE) {
		return;
	}
	if (searching) {
		search_ms += t0 - search_t0;
		searching = false;
	}
	(void)radiant_ant_channel_close(CH);
	while (radiant_port_uptime_ms() - t0 < 3000u) {
		uint32_t upto = rec_head;

		phy62xx_wdt_feed();
		(void)radiant_ant_poll();
		recs_print(upto);
		phy62xx_uart_drain();
		if (radiant_ant_channel_unassign(CH) == RADIANT_WIRE_RESPONSE_NO_ERROR) {
			break;
		}
	}
	mode = M_IDLE;
	key = radiant_port_irq_lock();
	settings_apply(0u);
	radiant_port_irq_unlock(key);
}

static void rx_status(void)
{
	const struct radiant_phy62xx_stats *s = radiant_phy62xx_stats_get();

	phy62xx_uart_printf("RXSTATUS run=%u windows=%u delivered=%u differs=%u lost_lines=%u "
			    "regs_changed=%u engine_lost=%u late=%u unused_stack=%u ",
			    mode == M_RX, (unsigned int)n_win, (unsigned int)n_delivered,
			    (unsigned int)n_payload_differs, (unsigned int)rec_lost,
			    (unsigned int)reg_changed,
			    (unsigned int)(s->engine_lost - rx_stats0.engine_lost),
			    (unsigned int)(s->late - rx_stats0.late),
			    (unsigned int)phy62xx_stack_unused());
	phy62xx_uart_printf("collisions=%u arm_late=%u arm_busy=%u search_ms=%u\r\n",
			    (unsigned int)n_collisions,
			    (unsigned int)(s->arm_late - rx_stats0.arm_late),
			    (unsigned int)(s->arm_busy - rx_stats0.arm_busy),
			    (unsigned int)(search_ms +
					   (searching ? radiant_port_uptime_ms() - search_t0 : 0u)));
	for (uint32_t c = 0u; c < RXB_N_CFG; c++) {
		uint32_t sum = 0u;

		for (uint32_t o = 0u; o < RXB_N_OUTCOMES; o++) {
			sum += counts[c][o];
		}
		if (sum == 0u) {
			continue;
		}
		phy62xx_uart_printf("COUNT %u", (unsigned int)c);
		for (uint32_t o = 0u; o < RXB_N_OUTCOMES; o++) {
			phy62xx_uart_printf(" %c=%u", rxb_letter((enum rxb_outcome)o),
					    (unsigned int)counts[c][o]);
		}
		phy62xx_uart_puts("\r\n");
		phy62xx_uart_flush();
	}
}

/* ── Console ────────────────────────────────────────────────────────────── */

/* The next number, decimal or 0x hex; false at the end or on a bad one. */
static bool num(const char **p, uint32_t *out)
{
	const char *s = *p;
	uint32_t v = 0u;
	uint32_t base = 10u;
	bool any = false;

	while (*s == ' ') {
		s++;
	}
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		base = 16u;
		s += 2;
	}
	for (;; s++) {
		uint32_t d;

		if (*s >= '0' && *s <= '9') {
			d = (uint32_t)(*s - '0');
		} else if (base == 16u && (*s | 0x20) >= 'a' && (*s | 0x20) <= 'f') {
			d = (uint32_t)((*s | 0x20) - 'a') + 10u;
		} else {
			break;
		}
		if (v > (UINT32_MAX - d) / base) {
			return false;
		}
		v = v * base + d;
		any = true;
	}
	if (!any || (*s != ' ' && *s != '\0')) {
		return false;
	}
	*p = s;
	*out = v;
	return true;
}

static int nums(const char *p, uint32_t *out, int max)
{
	int n = 0;

	while (n < max && num(&p, &out[n])) {
		n++;
	}
	while (*p == ' ') {
		p++;
	}
	return *p == '\0' ? n : -1; /* trailing junk or too many: refuse */
}

/* What follows `word` in the line, or NULL. */
static const char *after(const char *l, const char *word)
{
	while (*word != '\0') {
		if (*l++ != *word++) {
			return NULL;
		}
	}
	return (*l == ' ' || *l == '\0') ? l : NULL;
}

static void settings_clear(void)
{
	memset(&set, 0, sizeof(set));
	rx_n_entries = 0u;
	for (size_t r = 0u; r < RXB_N_REGS; r++) {
		set.base[r] = REG(rxb_regs[r].addr);
	}
	reg_written = false;
}

/* Setting `cfg` in the registers once, and back out: does the chip hold it?
 * If not, the setting is forgotten. The radio is idle. */
static bool setting_holds(uint32_t cfg)
{
	unsigned int key = radiant_port_irq_lock();
	bool ok = true;

	settings_apply(cfg);
	for (size_t r = 0u; r < RXB_N_REGS; r++) {
		uint32_t got = REG(rxb_regs[r].addr) & set.used[r];

		if (got != reg_last[r] && set.used[r] != 0u) {
			phy62xx_uart_printf("bad: %08x reads back %08x, not %08x\r\n",
					    (unsigned int)rxb_regs[r].addr, (unsigned int)got,
					    (unsigned int)reg_last[r]);
			ok = false;
		}
	}
	settings_apply(0u);
	if (!ok) {
		rxb_setting_drop(&set, cfg);
	}
	radiant_port_irq_unlock(key);
	return ok;
}

static void rx_start(const uint32_t *a)
{
	/* The same block order for the same seed, whatever ran before. */
	rxb_block_start(&rx_block, rx_entries, rx_n_entries, rx_seed);
	rec_head = 0u;
	rec_tail = 0u;
	rec_lost = 0u;
	reg_changed = 0u;
	n_win = 0u;
	n_delivered = 0u;
	n_payload_differs = 0u;
	n_collisions = 0u;
	rx_stats0 = *radiant_phy62xx_stats_get();
	search_ms = 0u;
	search_t0 = radiant_port_uptime_ms();
	searching = true;
	memset(counts, 0, sizeof(counts));
	numbered = a[4] != 0u;
	rx_addr[0] = 0xA6u;
	rx_addr[1] = 0xC5u;
	rx_addr[2] = (uint8_t)a[0];
	rx_addr[3] = (uint8_t)(a[0] >> 8);
	mode = M_RX;
	if (!ch_open(RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY, (uint16_t)a[0], (uint8_t)a[1],
		     (uint8_t)a[2], (uint16_t)a[3])) {
		mode = M_IDLE;
		searching = false;
		return;
	}
	phy62xx_uart_printf("ok rx dev %u type 0x%02x block %u\r\n", (unsigned int)a[0],
			    (unsigned int)a[1], (unsigned int)rx_n_entries);
}

static void tx_start(const uint32_t *a)
{
	const struct radiant_phy62xx_stats *s = radiant_phy62xx_stats_get();

	memset(&tx, 0, sizeof(tx));
	tx_armed[0] = 0u;
	tx_armed[1] = 0u;
	tx.late0 = s->late;
	tx.failed0 = s->tx_failed;
	tx.refused0 = s->arm_late + s->arm_busy;
	tx.null_run = a[3] != 0u;
	rxb_block_powers(&tx.block, a[1], (uint8_t)a[2], N_POWERS, tx.null_run);
	mode = M_TX;
	if (!ch_open(RADIANT_WIRE_CHANNEL_TYPE_MASTER, (uint16_t)a[0], HR_TYPE, HR_TT,
		     HR_PERIOD)) {
		mode = M_IDLE;
		return;
	}
	tx_status();
}

static void console_line(const char *l)
{
	uint32_t a[32];
	const char *p;
	int n;

	if ((p = after(l, "act stop")) != NULL) {
		if (mode == M_TX) {
			ch_stop();
		}
		tx_status();
	} else if (after(l, "act status") != NULL) {
		tx_status();
	} else if (after(l, "rx stop") != NULL) {
		if (mode == M_RX) {
			ch_stop();
		}
		rx_status();
	} else if (after(l, "rx stat") != NULL) {
		rx_status();
	} else if (after(l, "regs") != NULL) {
		for (size_t r = 0u; r < RXB_N_REGS; r++) {
			phy62xx_uart_printf("REG %08x %08x bits %08x\r\n",
					    (unsigned int)rxb_regs[r].addr,
					    (unsigned int)REG(rxb_regs[r].addr),
					    (unsigned int)rxb_regs[r].bits);
		}
	} else if (l[0] == 'R' && l[1] == '\0') {
		phy62xx_reset();
	} else if (mode != M_IDLE) {
		phy62xx_uart_puts("bad: running (rx stop, act stop)\r\n");
	} else if ((p = after(l, "rx")) != NULL && nums(p, a, 5) == 5 && a[0] != 0u &&
		   a[0] <= 0xFFFFu && a[1] != 0u && a[1] <= 0x7Fu && a[2] <= 0xFFu &&
		   a[3] >= 1024u && a[3] <= 0xFFFFu && a[4] <= 1u) {
		rx_start(a);
	} else if ((p = after(l, "act run")) != NULL && nums(p, a, 4) == 4 && a[0] != 0u &&
		   a[0] <= 0xFFFFu && a[1] != 0u && (a[2] & ~((1u << N_POWERS) - 1u)) == 0u &&
		   a[2] != 0u && a[3] <= 1u) {
		tx_start(a);
	} else if ((p = after(l, "set")) != NULL && nums(p, a, 4) == 4 &&
		   rxb_setting_add(&set, a[0], a[1], a[2], a[3]) == 0) {
		if (setting_holds(a[0])) {
			phy62xx_uart_puts("ok\r\n");
		}
	} else if ((p = after(l, "block")) != NULL && (n = nums(p, a, 32)) >= 0) {
		bool ok = true;

		for (int i = 0; i < n; i++) {
			ok = ok && a[i] < RXB_N_CFG;
		}
		if (ok) {
			rx_n_entries = (uint8_t)n;
			for (int i = 0; i < n; i++) {
				rx_entries[i] = (uint8_t)a[i];
			}
		}
		phy62xx_uart_puts(ok ? "ok\r\n" : "bad setting\r\n");
	} else if ((p = after(l, "seed")) != NULL && nums(p, a, 1) == 1 && a[0] != 0u) {
		rx_seed = a[0];
		phy62xx_uart_puts("ok\r\n");
	} else if (after(l, "clear") != NULL) {
		settings_clear();
		phy62xx_uart_puts("ok\r\n");
	} else {
		phy62xx_uart_puts("bad: rx <dev> <type> <tt> <period> <numbered>, rx stop|stat, "
				  "set <n> <addr> <mask> <value>, block <n>.., seed <n>, clear, "
				  "regs, act run <dev> <seed> <mask> <0|1>, act stop|status, R\r\n");
	}
}

int main(void)
{
	static char line[112];
	uint8_t n = 0u;
	bool too_long = false;
	radiant_ant_err_t rc;

	phy62xx_board_init();
	rc = radiant_ant_init();
	settings_clear();
	phy62xx_uart_printf("\r\nrx_bench on PHY62xx: init 0x%02x\r\n", (unsigned int)rc);
	for (;;) {
		uint32_t upto = rec_head;
		int c;

		phy62xx_wdt_feed();
		(void)radiant_ant_poll();
		recs_print(upto);
		c = phy62xx_uart_getc();
		if (c == '\r' || c == '\n') {
			if (n != 0u && !too_long) {
				line[n] = '\0';
				console_line(line);
			} else if (too_long) {
				phy62xx_uart_puts("bad: line too long\r\n");
			}
			n = 0u;
			too_long = false;
		} else if (c >= 0) {
			if (n < sizeof(line) - 1u) {
				line[n++] = (char)c;
			} else {
				too_long = true;
			}
		}
		phy62xx_uart_drain();
	}
}
