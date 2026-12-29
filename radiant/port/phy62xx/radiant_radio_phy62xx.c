/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_radio_phy62xx.c - RadiANT's radio backend for the Phyplus PHY6222
 * and PHY6252 (the Ai-Thinker PB-03F module), in their BLE 1 Mbit/s mode.
 *
 * WHAT IS OURS AND WHAT IS THE VENDOR'S
 *   This file is ours (Apache-2.0). It calls the chip's mask-ROM link-layer
 *   helpers (ll_hw_*) and a few functions of the vendor's radio driver
 *   (rf_phy_*), and includes the vendor's headers for their declarations and
 *   register addresses. None of that code is in this repository: the build
 *   takes it from the maker's own PHY62xx SDK (PHY62XX_SDK_DIR, see
 *   port/phy62xx/README.md). Register facts used below were found on the
 *   bench (docs/evidence/bench/2026-12-16-ble-modulation.md and the
 *   2026-12-17 receive record); none is copied from vendor source.
 *
 * HOW AN ANT FRAME FITS A BLE RADIO (docs/radiant-link-review.md, "The same
 * change opens very cheap BLE chips"):
 *   - the engine runs fixed-length, no header, no hardware CRC, whitening
 *     seed 0, so it sends exactly the bytes it is given;
 *   - it sends each byte lowest bit first, so every byte is bit-reversed,
 *     the sync word included;
 *   - the CRC is ANT's CRC-16 over address and body, in software;
 *   - it matches a 4-byte sync word. A 5-byte tracking address is matched
 *     on its first four bytes and the fifth (the device type) is checked in
 *     software. A 3-byte search address [A6 C5 devnum_lo] is matched with
 *     the preamble byte in front of it: [AA A6 C5 lo] (bench, 2026-12-17:
 *     25 of 25 frames from a stock master; with 55 in front, none). That is
 *     what makes RadiANT's ordinary search work on this chip;
 *   - receiving a stock ANT transmitter needs bit 8 of 0x40030008 clear
 *     (the vendor's nRF24 mode calls it "diff demod"); BLE-modulated frames
 *     are still received with it clear.
 *
 * ONE FILTER PER WINDOW, NO WILDCARD: one sync word. RadiANT's search then
 * sweeps devnum_lo one value per window, and steers straight to a device
 * number it was given, which is the case a light or a sensor's controller
 * needs (link review: "Follow a known device", step 2).
 *
 * TIME
 *   TIM3 runs free at 4 MHz (24 bits, wraps every 4.19 s), extended to 64
 *   bits here; every read extends it, and an idle keep-alive alarm makes
 *   sure a read happens at least once a second. TIM2 is the alarm: it fires
 *   ISR_LEAD_US before an operation's trigger, and the handler spins the
 *   rest so the trigger lands to a tick. The engine's "done" interrupt
 *   (BB_IRQn) ends each operation. Both interrupts run at the same, highest
 *   priority, so radio callbacks never nest (radiant_radio_hal.h).
 *
 * TIMING CONSTANTS are bench values (2026-12-17, PB-03F, 16 MHz HCLK):
 * trigger to the end of a 4-byte sync word on TX, receiver settle on RX.
 * A stock Garmin stick accepted replies and acknowledgements timed with
 * them, over about 300 us of reply time. They are NOT calibrated against a
 * wired two-board trigger, as the HAL contract asks; treat t_sync as
 * approximate to some tens of microseconds.
 *
 * NOT DONE: energy detect, RSSI (the packet foot holds one; its scale is not
 * measured), the long-range PHY, any arbitration with a BLE stack.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_port.h>
#include <radiant/radiant_radio_hal.h>

#include "radiant_phy62xx.h"

/* The vendor SDK, from PHY62XX_SDK_DIR: declarations and register maps. */
#include "bus_dev.h"
#include "clock.h"
#include "jump_function.h"
#include "ll_hw_drv.h"
#include "rf_phy_driver.h"

/* rf_phy_driver.c's TP calibration, which its header does not declare. */
void rf_tpCal_cfg_avg(uint8_t rfChn, uint8_t cnt);
extern volatile uint32_t g_rfPhyRxDcIQ;
/* The ROM's CPU clock in MHz, which the anchor counts in. */
extern uint32_t hclk_per_us;

/* ── Constants ──────────────────────────────────────────────────────────── */

#define TICKS_PER_US 4u
/* Trigger to the end of a 4-byte sync word on the air (TX). */
#define TXLAT_US 100u
/* Trigger to a receiver ready to correlate (RX). */
#define RXSET_US 120u
/* Preamble and 4-byte sync word on the air. */
#define SYNC_AIR_US 40u
/* The alarm fires this long before a trigger; the handler spins the rest.
 * Covers interrupt entry and a critical section in thread context. */
#define ISR_LEAD_US 60u
/* A trigger this late is not attempted: a transmit fails, a receive starts
 * late (it only loses the start of its window). */
#define LATE_LIMIT_US 20u
/* Extra receive time past the last acceptable sync. */
#define WIN_MARGIN_US 30u
/* One hardware receive at most this long; longer windows are re-triggered.
 * The engine's first-sync timeout is 16 bits of microseconds. */
#define HW_RX_MAX_US 30000u
/* The engine's own end, if its interrupt never came: give up after this. */
#define DONE_GUARD_US 2000u
/* Idle keep-alive for the 64-bit extension of TIM3. */
#define KEEPALIVE_US 1000000u
/* Body plus the address byte carried in the payload plus CRC. */
#define FRAME_MAX 40u

/* ANT's preamble byte on the air before an address whose first bit is 1,
 * and before one whose first bit is 0 (alternating into the address). */
#define PREAMBLE_FOR(a0) (((a0) & 0x80u) ? 0xAAu : 0x55u)

/* ── Capabilities ───────────────────────────────────────────────────────── */

static const enum radiant_phy phy_list[] = {RADIANT_PHY_1M_GFSK};

static const struct radiant_radio_caps caps = {
	.name = "phy62xx",
	.max_filters = 1,
	.max_addr_groups = 1,
	.min_filter_hamming_bits = 0,
	.filter_wildcard_dev = false,
	.addr_len_hw_max = 4,
	.max_body_len = FRAME_MAX - 3u,
	.phys = phy_list,
	.n_phys = 1,
	.phy_switch_us = 0,
	.ramp_up_us = TXLAT_US,
	.rx_to_tx_us = 150,
	.tx_to_rx_us = 150,
	/* Compose, CRC and FIFO load at 16 MHz, the alarm lead and the engine's
	 * own start. */
	.min_arm_lead_us = 450,
	.min_arm_lead_in_grant_us = 0,
	.rx_close_hold_us = WIN_MARGIN_US + 10u,
	.time_resolution_ns = 250,
	.max_window_us = 0, /* unbounded: long windows are re-triggered */
	.has_sync_timestamp = true,
	.has_rssi = false,
	.has_ed_scan = false,
	.has_rx_crc = true,
	.crc_in_hw = false,
	.tx_power_min_dbm = -20,
	.tx_power_max_dbm = 5,
};

/* ── State ──────────────────────────────────────────────────────────────── */

enum op_kind { OP_NONE = 0, OP_TX, OP_RX };
enum op_state {
	ST_IDLE = 0, /* nothing armed */
	ST_ARMED,    /* alarm set for the trigger */
	ST_AIR,      /* engine running */
};

static struct {
	const struct radiant_radio_cbs *cbs;
	void *user;
	bool inited;
	bool enabled;
	uint32_t next_op;

	/* The operation. */
	enum op_kind kind;
	volatile enum op_state st;
	uint32_t op;
	uint64_t trig_tick;     /* when the engine is (to be) triggered */
	uint8_t addr_len;
	uint8_t addr[RADIANT_RADIO_ADDR_MAX];
	uint8_t body_len;       /* body bytes, from the format */
	uint8_t frame_len;      /* bytes after the sync word: lead + body + CRC */
	uint32_t sync;          /* register value */
	uint8_t rf_index;

	/* TX */
	radiant_time_t t_sync_at;

	/* RX */
	radiant_time_t t_open;
	radiant_time_t t_close;
	uint32_t flags;
	uint64_t air_tick;      /* engine trigger of the current hardware receive */
	bool engine_busy;       /* triggered, its done interrupt not yet taken */
	bool ended_engine;      /* an abandoned operation still running in hardware */
	uint64_t ended_tick;    /* when it was abandoned */

	/* Transmit calibration codes: RF 57 averaged, and the two points the
	 * vendor interpolates between for any other frequency. */
	uint8_t tp57;
	uint8_t tp2;
	uint8_t tp66;

	/* Engine settings in force, so an op only writes what changed. */
	uint8_t cur_rf;
	int16_t cur_power;      /* raw code, -1 = unknown */
	uint8_t cur_frame_len;

	/* Counters, for a port's diagnostics. */
	struct radiant_phy62xx_stats stats;
} g = {.cur_power = -1, .cur_rf = 0xFFu};

static uint8_t txbuf[FRAME_MAX] __attribute__((aligned(4)));
static uint32_t rxwords[(FRAME_MAX + 3u) / 4u + 1u];
static uint8_t rxbody[FRAME_MAX];

/* ── Bits and CRC ───────────────────────────────────────────────────────── */

static uint8_t rev8(uint8_t b)
{
	b = (uint8_t)(((b & 0xF0u) >> 4) | ((b & 0x0Fu) << 4));
	b = (uint8_t)(((b & 0xCCu) >> 2) | ((b & 0x33u) << 2));
	return (uint8_t)(((b & 0xAAu) >> 1) | ((b & 0x55u) << 1));
}

/* CRC-16/CCITT-FALSE, a nibble at a time. */
static const uint16_t crc_nib[16] = {
	0x0000, 0x1021, 0x2042, 0x3063, 0x4084, 0x50A5, 0x60C6, 0x70E7,
	0x8108, 0x9129, 0xA14A, 0xB16B, 0xC18C, 0xD1AD, 0xE1CE, 0xF1EF,
};

static uint16_t crc16(uint16_t c, const uint8_t *p, uint32_t n)
{
	while (n-- > 0u) {
		uint8_t b = *p++;

		c = (uint16_t)((c << 4) ^ crc_nib[(c >> 12) ^ (b >> 4)]);
		c = (uint16_t)((c << 4) ^ crc_nib[(c >> 12) ^ (b & 0x0Fu)]);
	}
	return c;
}

/* ── Time ───────────────────────────────────────────────────────────────── */

static uint32_t t3_last;
static uint64_t t3_high;

static uint64_t ticks_now(void)
{
	unsigned int key = radiant_port_irq_lock();
	uint32_t t = (0u - AP_TIM3->CurrentCount) & 0xFFFFFFu;
	uint64_t v;

	if (t < t3_last) {
		t3_high += 0x1000000u;
	}
	t3_last = t;
	v = t3_high | t;
	radiant_port_irq_unlock(key);
	return v;
}

radiant_time_t radiant_radio_now(void)
{
	return (radiant_time_t)(ticks_now() / TICKS_PER_US);
}

void radiant_phy62xx_timebase_start(void)
{
	/* TIM3 free-running from 0xFFFFFF at 4 MHz, its interrupt masked. Left
	 * alone if already running, so time never goes backwards. */
	AP_PCR->SW_CLK1 |= BIT(MOD_TIMER3 - MOD_CP_CPU);
	if (AP_TIM3->ControlReg != 7u) {
		AP_TIM3->ControlReg = 0u;
		AP_TIM3->ControlReg = 2u;
		AP_TIM3->LoadCount = 0xFFFFFFu;
		AP_TIM3->ControlReg = 7u;
	}
}

/* TIM2 one-shot at an absolute tick (clamped to what 24 bits hold). */
static void alarm_at(uint64_t tick)
{
	int64_t d = (int64_t)(tick - ticks_now());

	if (d < 8) {
		d = 8;
	} else if (d > 0xFFFFF0) {
		d = 0xFFFFF0;
	}
	AP_TIM2->ControlReg = 0u;
	AP_TIM2->LoadCount = (uint32_t)d;
	AP_TIM2->ControlReg = 3u; /* enabled, counts from LoadCount, interrupt on */
}

static void alarm_stop(void)
{
	AP_TIM2->ControlReg = 0u;
	(void)AP_TIM2->EOI;
}

static void spin_until(uint64_t tick)
{
	while ((int64_t)(tick - ticks_now()) > 0) {
	}
}

/* ── Engine settings ────────────────────────────────────────────────────── */

/* dBm to the PA code, for the QFN32 package (the PB-03F's PHY6252), as the
 * SDK's table gives it. A TSOP16 part overrides RADIANT_PHY62XX_POWER_TSOP16. */
struct pwr { int8_t dbm; uint8_t code; };
#if defined(RADIANT_PHY62XX_POWER_TSOP16)
static const struct pwr pwr_table[] = {
	{-20, 0x01}, {-15, 0x02}, {-10, 0x03}, {-6, 0x05}, {-5, 0x06}, {-2, 0x0A},
	{0, 0x0D}, {3, 0x15}, {4, 0x17}, {5, 0x1D},
};
#else
static const struct pwr pwr_table[] = {
	{-20, 0x01}, {-15, 0x02}, {-10, 0x04}, {-5, 0x0A}, {-2, 0x0F}, {0, 0x1F}, {5, 0x3F},
};
#endif

static uint8_t power_code(const struct radiant_tx_power *p)
{
	uint32_t i;

	if (p->use_raw) {
		return (uint8_t)(p->raw & 0x3Fu);
	}
	/* The nearest setting, a tie to the higher one (radiant_radio_hal.h). */
	for (i = 0u; i + 1u < sizeof(pwr_table) / sizeof(pwr_table[0]); i++) {
		int lo = pwr_table[i].dbm;
		int hi = pwr_table[i + 1u].dbm;

		if (p->dbm < hi) {
			return (p->dbm - lo < hi - p->dbm) ? pwr_table[i].code : pwr_table[i + 1u].code;
		}
	}
	return pwr_table[i].code;
}

static void set_rf(uint8_t rf)
{
	if (rf == g.cur_rf) {
		return;
	}
	/* The transmit calibration code for this frequency, then the frequency:
	 * RF 57's own (averaged) code, else interpolated between the two points
	 * measured at enable, as the vendor's BLE channel change does. Only
	 * RF 57 has been checked on the air. RF 2..80 stay inside the module's
	 * grant; RadiANT does not enforce that (link review). */
	{
		uint8_t tp = (rf == RADIANT_RF_INDEX_ANT_PLUS)
				     ? g.tp57
				     : (uint8_t)RF_PHY_TPCAL_CALC(g.tp2, g.tp66,
								  (uint32_t)(rf < 2u ? 0u : rf - 2u) >> 1);

		subWriteReg(0x40030094, 7, 0, tp);
	}
	*(volatile uint32_t *)0x400300b4 = rf;
	g.cur_rf = rf;
}

static void set_power(uint8_t code)
{
	if ((int16_t)code == g.cur_power) {
		return;
	}
	rf_phy_set_txPower(code);
	g.cur_power = (int16_t)code;
}

/* Fixed length, no header, no hardware CRC, one preamble byte. */
static void set_len(uint8_t n)
{
	if (n == g.cur_frame_len) {
		return;
	}
	*(volatile uint32_t *)0x40030040 = 0x00030000u | ((uint32_t)(n - 2u) << 8) | (1u << 5) | 0x1Fu;
	*(volatile uint32_t *)0x40030124 = 0u;
	g.cur_frame_len = n;
}

/* The engine's sync word for an on-air address (bit-reversed, first byte
 * lowest), and how far past its end the ANT address ends. */
static uint32_t sync_word(const uint8_t *addr, uint8_t addr_len, uint32_t *after_us)
{
	uint8_t s[4];
	uint32_t w = 0u;
	uint32_t i;

	if (addr_len == 3u) {
		s[0] = PREAMBLE_FOR(addr[0]);
		memcpy(&s[1], addr, 3u);
		*after_us = 0u;
	} else {
		memcpy(s, addr, 4u);
		*after_us = (addr_len == 5u) ? 8u : 0u;
	}
	for (i = 0u; i < 4u; i++) {
		w |= (uint32_t)rev8(s[i]) << (8u * i);
	}
	return w;
}

/* ── Formats ────────────────────────────────────────────────────────────── */

static bool fmt_ok(const struct radiant_pkt_format *f, uint8_t addr_len)
{
	const struct radiant_crc_cfg *c = &f->crc;

	return f->phy == RADIANT_PHY_1M_GFSK && f->len_mode == RADIANT_LEN_FIXED &&
	       f->addr_len == addr_len && addr_len >= 3u && addr_len <= 5u &&
	       (uint32_t)f->body_len + (addr_len == 5u ? 1u : 0u) + 2u <= FRAME_MAX &&
	       c->width_bits == 16u && c->poly == 0x1021u && c->init == 0xFFFFu &&
	       c->xor_out == 0u && !c->reflect_in && !c->reflect_out && c->cover_addr;
}

/* ── Delivery ───────────────────────────────────────────────────────────── */

static uint32_t new_op(void)
{
	if (++g.next_op == 0u) {
		g.next_op = 1u;
	}
	return g.next_op;
}

static void keepalive(void)
{
	alarm_at(ticks_now() + (uint64_t)KEEPALIVE_US * TICKS_PER_US);
}

/* Ends the operation and delivers its terminal event. Idle first, so the
 * callback may arm the next one. */
static void finish_tx(enum radiant_radio_status s)
{
	struct radiant_tx_event e;

	memset(&e, 0, sizeof(e));
	e.op = g.op;
	e.status = s;
	e.t_sync = g.t_sync_at;
	e.t_sync_exact = (s == RADIANT_RADIO_STATUS_OK);
	g.kind = OP_NONE;
	g.st = ST_IDLE;
	keepalive();
	if (s == RADIANT_RADIO_STATUS_OK) {
		g.stats.tx_ok++;
	} else {
		g.stats.tx_failed++;
	}
	g.cbs->tx(&e, g.user);
}

static void finish_rx(enum radiant_radio_status s)
{
	struct radiant_rx_event e;

	memset(&e, 0, sizeof(e));
	e.op = g.op;
	e.status = s;
	e.t_sync = g.t_close;
	g.kind = OP_NONE;
	g.st = ST_IDLE;
	keepalive();
#if defined(RADIANT_PHY62XX_BENCH)
	radiant_phy62xx_bench_rx_end(s);
#endif
	g.cbs->rx(&e, g.user);
}

/* ── Receive ────────────────────────────────────────────────────────────── */

/* Start one hardware receive now, listening until the window's last
 * acceptable sync (plus margin), at most HW_RX_MAX_US. */
static bool rx_trigger(void)
{
	uint64_t now = ticks_now();
	uint64_t last = (g.t_close * TICKS_PER_US) +
			(uint64_t)WIN_MARGIN_US * TICKS_PER_US; /* in ticks */
	uint32_t after;
	uint32_t span_us;

	(void)sync_word(g.addr, g.addr_len, &after);
	if ((int64_t)(last - now) <= 0) {
		return false;
	}
	span_us = (uint32_t)((last - now) / TICKS_PER_US) + RXSET_US + SYNC_AIR_US;
	if (span_us > HW_RX_MAX_US) {
		span_us = HW_RX_MAX_US;
	}
	ll_hw_set_srx();
	ll_hw_set_rx_timeout(span_us);
	ll_hw_set_rx_timeout_1st(span_us);
	ll_hw_rst_rfifo();
	ll_hw_clr_irq();
	g.air_tick = ticks_now();
	ll_hw_trigger();
	g.engine_busy = true;
	g.st = ST_AIR;
	/* A watchdog on this receive's own end. */
	alarm_at(g.air_tick + (uint64_t)(span_us + DONE_GUARD_US) * TICKS_PER_US);
	return true;
}

/* A frame is in the FIFO: deliver it if it is ours and inside the window.
 * Returns true if it was delivered as the terminal event. */
static bool rx_frame(uint32_t anchor)
{
	struct radiant_rx_event e;
	uint8_t raw[FRAME_MAX];
	uint8_t lead = (g.addr_len == 5u) ? 1u : 0u;
	uint16_t len = 0u;
	uint32_t f0 = 0u;
	uint32_t f1 = 0u;
	uint32_t after;
	uint32_t i;
	uint16_t crc_rx;
	uint16_t crc;
	radiant_time_t ts;
	uint8_t words = ll_hw_read_rfifo_pplus((uint8_t *)rxwords, &len, &f0, &f1);

	if (words == 0u) {
		g.stats.rx_empty++;
		return false;
	}
	memcpy(raw, rxwords, g.frame_len);
	for (i = 0u; i < g.frame_len; i++) {
		raw[i] = rev8(raw[i]);
	}
#if defined(RADIANT_PHY62XX_BENCH)
	/* Every frame the engine took, before any of them is refused. */
	radiant_phy62xx_bench_rx_frame(raw, g.frame_len,
		(radiant_time_t)((g.air_tick + (uint64_t)anchor * TICKS_PER_US / hclk_per_us) /
				 TICKS_PER_US) + ((g.addr_len == 5u) ? 8u : 0u), f0, f1);
#endif
	/* The fifth address byte of a tracking address is ours to match. */
	if (lead != 0u && raw[0] != g.addr[4]) {
		g.stats.rx_other++;
		return false;
	}
	(void)sync_word(g.addr, g.addr_len, &after);
	/* The anchor counts CPU (HCLK) cycles from the trigger to the end of the
	 * sync word (the SDK converts it with hclk_per_us too). */
	ts = (radiant_time_t)((g.air_tick + (uint64_t)anchor * TICKS_PER_US / hclk_per_us) /
			      TICKS_PER_US) +
	     after;
	if (ts < g.t_open || ts > g.t_close) {
		g.stats.window_drops++;
		return false;
	}
	crc = crc16(crc16(0xFFFFu, g.addr, g.addr_len), &raw[lead], g.body_len);
	crc_rx = (uint16_t)(((uint16_t)raw[lead + g.body_len] << 8) | raw[lead + g.body_len + 1u]);

	memset(&e, 0, sizeof(e));
	e.op = g.op;
	e.t_sync = ts;
	e.t_sync_exact = true;
	e.filter_index = 0u;
	memcpy(rxbody, &raw[lead], g.body_len);
	e.body = rxbody;
	e.body_len = g.body_len;
	if (crc == crc_rx) {
		e.status = RADIANT_RADIO_STATUS_OK;
		g.stats.rx_ok++;
	} else {
		g.stats.rx_crc_fail++;
		if ((g.flags & RADIANT_RX_REPORT_CRC_FAIL) == 0u) {
			return false;
		}
		e.status = RADIANT_RADIO_STATUS_CRC_FAIL;
		e.has_crc_rx = true;
		e.crc_rx = crc_rx;
	}
	if (e.status == RADIANT_RADIO_STATUS_OK && (g.flags & RADIANT_RX_STOP_ON_FIRST) != 0u) {
		g.kind = OP_NONE;
		g.st = ST_IDLE;
		keepalive();
#if defined(RADIANT_PHY62XX_BENCH)
		radiant_phy62xx_bench_rx_end(RADIANT_RADIO_STATUS_OK);
#endif
		g.cbs->rx(&e, g.user);
		return true;
	}
	g.cbs->rx(&e, g.user);
	return false;
}

/* ── Interrupts ─────────────────────────────────────────────────────────── */

static void radio_isr(void)
{
	uint32_t st = ll_hw_get_irq_status();

	g.stats.radio_irqs++;
	if ((st & LIRQ_MD) == 0u) {
		ll_hw_clr_irq();
		return;
	}
	g.engine_busy = false;
	if (g.ended_engine) {
		/* An aborted receive's own end: nothing is owed for it. */
		g.ended_engine = false;
		ll_hw_clr_irq();
		return;
	}
	if (g.st != ST_AIR) {
		ll_hw_clr_irq();
		g.stats.spurious++;
		return;
	}
	if (g.kind == OP_TX) {
		ll_hw_clr_irq();
		finish_tx(RADIANT_RADIO_STATUS_OK);
		return;
	}
	/* Receive: a frame (good or bad CRC), or the timeout. */
	if ((st & (LIRQ_COK | LIRQ_CERR)) != 0u) {
		uint32_t anchor = ll_hw_get_anchor();
		bool ended = rx_frame(anchor);

		ll_hw_clr_irq();
		if (ended || g.kind != OP_RX || g.st != ST_AIR) {
			return; /* terminal delivered, or the callback aborted */
		}
	} else {
		ll_hw_clr_irq();
	}
	/* Listen on to the window's end, or close it. */
	if (!rx_trigger()) {
		finish_rx(RADIANT_RADIO_STATUS_TIMEOUT);
	}
}

/* The engine's current operation is no longer wanted: shorten a receive,
 * and ignore the engine's own end when it comes (radio_isr). New arms wait
 * for that end, at most DONE_GUARD_US (arm_check()). */
static void abandon_engine(void)
{
	if (!g.engine_busy) {
		return;
	}
	if (g.kind == OP_RX) {
		ll_hw_set_rx_timeout(88);
	}
	g.ended_engine = true;
	g.ended_tick = ticks_now();
}

static void alarm_isr(void)
{
	(void)AP_TIM2->EOI;
	AP_TIM2->ControlReg = 0u;
	(void)ticks_now(); /* keeps the 64-bit extension fresh */
	g.stats.alarm_irqs++;

	if (g.st != ST_ARMED) {
		if (g.st == ST_IDLE) {
			keepalive();
		} else {
			/* The watchdog: the engine never reported its end. Shorten
			 * whatever it is still doing and ignore its end, as an
			 * abort does, so it cannot end the next operation. */
			g.stats.engine_lost++;
			abandon_engine();
			if (g.kind == OP_TX) {
				finish_tx(RADIANT_RADIO_STATUS_FAILED);
			} else {
				finish_rx(RADIANT_RADIO_STATUS_FAILED);
			}
		}
		return;
	}
	if ((int64_t)(g.trig_tick - ticks_now()) >
	    (int64_t)(2u * ISR_LEAD_US) * TICKS_PER_US) {
		/* Early: an operation armed beyond the timer's 4.19 s reach.
		 * Never spin that out in here. */
		alarm_at(g.trig_tick - (uint64_t)ISR_LEAD_US * TICKS_PER_US);
		return;
	}
	if ((int64_t)(ticks_now() - g.trig_tick) > (int64_t)LATE_LIMIT_US * TICKS_PER_US) {
		g.stats.late++;
		if (g.kind == OP_TX) {
			/* A late master frame lands in the wrong slot: never send it. */
			finish_tx(RADIANT_RADIO_STATUS_FAILED);
			return;
		}
	} else {
		spin_until(g.trig_tick);
	}
	if (g.kind == OP_TX) {
		ll_hw_trigger();
		g.engine_busy = true;
		g.st = ST_AIR;
		/* A watchdog on the engine's own end. */
		alarm_at(g.trig_tick + (uint64_t)DONE_GUARD_US * TICKS_PER_US);
		return;
	}
	if (!rx_trigger()) {
		finish_rx(RADIANT_RADIO_STATUS_TIMEOUT);
	}
}

/* ── HAL ────────────────────────────────────────────────────────────────── */

const struct radiant_radio_caps *radiant_radio_caps_get(void)
{
	return &caps;
}

const struct radiant_phy62xx_stats *radiant_phy62xx_stats_get(void)
{
	return &g.stats;
}

uint32_t radiant_phy62xx_quiet_us(void)
{
	unsigned int key = radiant_port_irq_lock();
	int64_t left = (int64_t)(g.trig_tick - ticks_now()) / (int64_t)TICKS_PER_US - ISR_LEAD_US;
	enum op_state st = g.st;

	radiant_port_irq_unlock(key);
	if (st == ST_IDLE) {
		return UINT32_MAX;
	}
	if (st == ST_AIR || left <= 0) {
		return 0u;
	}
	return left < (int64_t)UINT32_MAX ? (uint32_t)left : UINT32_MAX - 1u;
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
	radiant_phy62xx_timebase_start();
	AP_PCR->SW_CLK1 |= BIT(MOD_BB - MOD_CP_CPU) | BIT(MOD_BBREG - MOD_CP_CPU);

	/* Both interrupts through the ROM's jump table, at the top priority. */
	JUMP_FUNCTION((V0_IRQ_HANDLER + BB_IRQn)) = (uint32_t)&radio_isr;
	JUMP_FUNCTION((V0_IRQ_HANDLER + TIM2_IRQn)) = (uint32_t)&alarm_isr;
	NVIC_SetPriority((IRQn_Type)BB_IRQn, 0);
	NVIC_SetPriority((IRQn_Type)TIM2_IRQn, 0);
	g.inited = true;
	return RADIANT_RADIO_OK_RC;
}

int radiant_radio_enable(void)
{
	if (!g.inited) {
		return RADIANT_RADIO_ESTATE;
	}
	if (g.enabled) {
		return RADIANT_RADIO_OK_RC;
	}
	/* The BLE 1 Mbit/s mode, as the vendor's test mode sets it up, then
	 * ANT's packet: no whitening, the "diff demod" receiver. */
	rf_phy_set_txPower(0x0Du);
	g_rfPhyTxPower = 0x0Du;
	g_rfPhyPktFmt = PKT_FMT_BLE1M;
	g_rfPhyFreqOffSet = 0;
	g_rfPhyClkSel = RF_PHY_CLK_SEL_16M_XTAL;
	g_rxAdcClkSel = RX_ADC_CLK_SEL_32M_DBL;
	XTAL16M_CAP_SETTING(0x09);
	XTAL16M_CURRENT_SETTING(0x01);
	*(volatile uint32_t *)0x40030040 = 0x00030000u;
	*(volatile uint32_t *)0x400300a0 = 0xEu;
	*(volatile uint32_t *)0x400300a4 = 0x100u;
	*(volatile uint32_t *)0x400300a0 = 0u;
	*(volatile uint32_t *)0x4003008c = 0x00104040u;
	rf_phy_ana_cfg();
	/* Two points for interpolation, then RF 57 averaged, which leaves
	 * g_rfPhyTpCal0 at RF 57's code for rf_phy_ini() (the bench set-up). */
	rf_tpCal_gen_cap_arrary();
	g.tp2 = g_rfPhyTpCal0;
	g.tp66 = g_rfPhyTpCal1;
	rf_tpCal_cfg_avg(RADIANT_RF_INDEX_ANT_PLUS, 4u);
	g.tp57 = g_rfPhyTpCal0;
	rf_rxDcoc_cfg(2, 1, &g_rfPhyRxDcIQ);
	rf_phy_ini();
	ll_hw_set_timing(PKT_FMT_BLE1M);
	ll_hw_set_trx_settle(100, 8, 90);
	*(volatile uint32_t *)0x400300b4 = RADIANT_RF_INDEX_ANT_PLUS;
	*(volatile uint32_t *)0x40030048 = 0u;         /* whitening seed 0: off */
	*(volatile uint32_t *)0x40030040 = 0x00030010u;
	*(volatile uint32_t *)0x400300a4 = 0x140u;
	*(volatile uint32_t *)0x4003000c = 40u;
	*(volatile uint32_t *)0x40030008 &= ~0x100u;   /* "diff demod": hears ANT */
	g.cur_rf = RADIANT_RF_INDEX_ANT_PLUS;
	g.cur_power = -1;
	g.cur_frame_len = 0u;
	ll_hw_set_irq(LIRQ_MD);
	ll_hw_set_stx();
	ll_hw_clr_irq();
	NVIC_ClearPendingIRQ((IRQn_Type)BB_IRQn);
	NVIC_ClearPendingIRQ((IRQn_Type)TIM2_IRQn);
	NVIC_EnableIRQ((IRQn_Type)BB_IRQn);
	NVIC_EnableIRQ((IRQn_Type)TIM2_IRQn);
	g.enabled = true;
	keepalive();
	return RADIANT_RADIO_OK_RC;
}

int radiant_radio_disable(void)
{
	if (!g.inited) {
		return RADIANT_RADIO_ESTATE;
	}
	(void)radiant_radio_abort();
	NVIC_DisableIRQ((IRQn_Type)BB_IRQn);
	/* The alarm keeps its idle keep-alive, so the clock's extension past
	 * 24 bits holds while disabled (radiant_radio_now() never goes back). */
	keepalive();
	g.enabled = false;
	return RADIANT_RADIO_OK_RC;
}

radiant_time_t radiant_radio_held_until(void)
{
	return 0u;
}

/*
 * Can an engine trigger at `trig_us` still be made? caps.min_arm_lead_us is
 * what the core plans with; it posts at its pass's `now` plus that, so by
 * the arm call some of it is gone. Refuse only the impossible, as the nRF
 * backend does: the alarm's own lead and a little to set it.
 */
#define ARM_FLOOR_US (ISR_LEAD_US + 30u)
static bool reachable(radiant_time_t t_sync_us, uint32_t before_us)
{
	return t_sync_us >= radiant_radio_now() + before_us + ARM_FLOOR_US;
}

/* Common checks; the caller holds the interrupt lock. */
static int arm_check(void)
{
	if (!g.inited || !g.enabled) {
		return RADIANT_RADIO_ESTATE;
	}
	if (g.ended_engine &&
	    (int64_t)(ticks_now() - g.ended_tick) > (int64_t)DONE_GUARD_US * TICKS_PER_US) {
		/* Its end never came either: give up waiting for it. */
		g.ended_engine = false;
		ll_hw_clr_irq();
		NVIC_ClearPendingIRQ((IRQn_Type)BB_IRQn);
	}
	if (g.st != ST_IDLE || g.ended_engine) {
		g.stats.arm_busy++;
		return RADIANT_RADIO_EBUSY;
	}
	return RADIANT_RADIO_OK_RC;
}

int radiant_radio_tx(const struct radiant_tx_req *req, uint32_t *op)
{
	uint32_t after;
	uint8_t lead;
	uint8_t n;
	uint16_t crc;
	uint32_t i;
	unsigned int key;
	int rc;

	if (req == NULL || req->fmt == NULL || req->body == NULL || op == NULL) {
		return RADIANT_RADIO_EINVAL;
	}
	if (req->fmt->len_mode == RADIANT_LEN_FIXED && req->fmt->body_len == 0u) {
		return RADIANT_RADIO_EINVAL;
	}
	if (req->rf_index > RADIANT_RF_INDEX_MAX) {
		return RADIANT_RADIO_EINVAL;
	}
	if (!fmt_ok(req->fmt, req->addr_len) || req->body_len != req->fmt->body_len) {
		return RADIANT_RADIO_ENOTSUP;
	}
	key = radiant_port_irq_lock();
	rc = arm_check();
	if (rc != RADIANT_RADIO_OK_RC) {
		radiant_port_irq_unlock(key);
		return rc;
	}
	g.sync = sync_word(req->addr, req->addr_len, &after);
	if (!reachable(req->t_sync_at, after + TXLAT_US)) {
		g.stats.arm_late++;
		radiant_port_irq_unlock(key);
		return RADIANT_RADIO_ETIME;
	}
	lead = (req->addr_len == 5u) ? 1u : 0u;
	n = (uint8_t)(lead + req->body_len);
	if (lead != 0u) {
		txbuf[0] = req->addr[4];
	}
	memcpy(&txbuf[lead], req->body, req->body_len);
	crc = crc16(crc16(0xFFFFu, req->addr, req->addr_len), req->body, req->body_len);
	txbuf[n] = (uint8_t)(crc >> 8);
	txbuf[n + 1u] = (uint8_t)crc;
	n = (uint8_t)(n + 2u);
	for (i = 0u; i < n; i++) {
		txbuf[i] = rev8(txbuf[i]);
	}

	/* The engine is idle (one operation at a time): set it up now, so the
	 * alarm only has to trigger. */
	set_rf(req->rf_index);
#if defined(RADIANT_PHY62XX_BENCH)
	set_power(radiant_phy62xx_bench_tx(req->body, req->body_len, power_code(&req->power)));
#else
	set_power(power_code(&req->power));
#endif
	set_len(n);
	*(volatile uint32_t *)0x4003004c = g.sync;
	ll_hw_set_stx();
	ll_hw_clr_irq();
	ll_hw_rst_tfifo();
	if (ll_hw_write_tfifo(txbuf, n) == 0u) {
		radiant_port_irq_unlock(key);
		return RADIANT_RADIO_ENOTSUP;
	}

	g.kind = OP_TX;
	g.op = new_op();
	g.t_sync_at = req->t_sync_at;
	g.trig_tick = (req->t_sync_at - after - TXLAT_US) * TICKS_PER_US;
	g.st = ST_ARMED;
	alarm_at(g.trig_tick - (uint64_t)ISR_LEAD_US * TICKS_PER_US);
	*op = g.op;
	radiant_port_irq_unlock(key);
	return RADIANT_RADIO_OK_RC;
}

int radiant_radio_rx(const struct radiant_rx_req *req, uint32_t *op)
{
	const struct radiant_rx_filter *f;
	uint32_t after;
	unsigned int key;
	int rc;

	if (req == NULL || req->fmt == NULL || req->filters == NULL || op == NULL ||
	    req->n_filters == 0u) {
		return RADIANT_RADIO_EINVAL;
	}
	if (req->fmt->len_mode == RADIANT_LEN_FIXED && req->fmt->body_len == 0u) {
		return RADIANT_RADIO_EINVAL;
	}
	if (req->t_close < req->t_open || req->rf_index > RADIANT_RF_INDEX_MAX) {
		return RADIANT_RADIO_EINVAL;
	}
	if (req->n_filters > caps.max_filters) {
		return RADIANT_RADIO_ENOTSUP;
	}
	f = &req->filters[0];
	if (!fmt_ok(req->fmt, f->addr_len) || f->wild_last) {
		return RADIANT_RADIO_ENOTSUP;
	}
	key = radiant_port_irq_lock();
	rc = arm_check();
	if (rc != RADIANT_RADIO_OK_RC) {
		radiant_port_irq_unlock(key);
		return rc;
	}
	g.sync = sync_word(f->addr, f->addr_len, &after);
	if (!reachable(req->t_open, after + SYNC_AIR_US + RXSET_US)) {
		g.stats.arm_late++;
		radiant_port_irq_unlock(key);
		return RADIANT_RADIO_ETIME;
	}
	g.addr_len = f->addr_len;
	memcpy(g.addr, f->addr, f->addr_len);
	g.body_len = req->fmt->body_len;
	g.frame_len = (uint8_t)((f->addr_len == 5u ? 1u : 0u) + g.body_len + 2u);
	g.t_open = req->t_open;
	g.t_close = req->t_close;
	g.flags = req->flags;

	set_rf(req->rf_index);
	set_len(g.frame_len);
	*(volatile uint32_t *)0x4003004c = g.sync;
#if defined(RADIANT_PHY62XX_BENCH)
	radiant_phy62xx_bench_rx_arm(g.addr_len, g.addr[4], g.t_open, g.t_close);
#endif

	g.kind = OP_RX;
	g.op = new_op();
	/* Listening, settled, before the earliest frame's preamble starts. */
	g.trig_tick = (req->t_open - after - SYNC_AIR_US - RXSET_US) * TICKS_PER_US;
	g.st = ST_ARMED;
	alarm_at(g.trig_tick - (uint64_t)ISR_LEAD_US * TICKS_PER_US);
	*op = g.op;
	radiant_port_irq_unlock(key);
	return RADIANT_RADIO_OK_RC;
}

int radiant_radio_ed(const struct radiant_ed_req *req, uint32_t *op)
{
	(void)req;
	(void)op;
	return RADIANT_RADIO_ENOTSUP;
}

int radiant_radio_abort(void)
{
	unsigned int key;
	enum op_kind kind;

	if (!g.inited) {
		return RADIANT_RADIO_ESTATE;
	}
	key = radiant_port_irq_lock();
	if (g.st == ST_IDLE) {
		radiant_port_irq_unlock(key);
		return RADIANT_RADIO_OK_RC;
	}
	kind = g.kind;
	if (g.st == ST_AIR && g.engine_busy) {
		if (kind == OP_TX) {
			/* A frame on the air ends within its own airtime: let it. */
			uint64_t end = ticks_now() + (uint64_t)DONE_GUARD_US * TICKS_PER_US;

			while ((ll_hw_get_irq_status() & LIRQ_MD) == 0u &&
			       (int64_t)(end - ticks_now()) > 0) {
			}
			if ((ll_hw_get_irq_status() & LIRQ_MD) != 0u) {
				ll_hw_clr_irq();
				NVIC_ClearPendingIRQ((IRQn_Type)BB_IRQn);
				g.engine_busy = false;
			} else {
				/* Its end never came: still running for all we
				 * know. Ignore its end when it comes, as for a
				 * receive, so it cannot end the next operation. */
				abandon_engine();
			}
		} else {
			/* A receive cannot be stopped; shorten what is left and
			 * ignore its end. New arms wait for it (EBUSY). */
			abandon_engine();
		}
	}
	/* Idle before the lock drops: an alarm or radio interrupt latched
	 * meanwhile must find nothing to trigger or end. */
	alarm_stop();
	NVIC_ClearPendingIRQ((IRQn_Type)TIM2_IRQn);
	g.st = ST_IDLE;
	g.kind = OP_NONE;
	radiant_port_irq_unlock(key);
	g.stats.aborts++;
	/* Delivered before returning, nested if called from a callback. */
	if (kind == OP_TX) {
		finish_tx(RADIANT_RADIO_STATUS_ABORTED);
	} else {
		finish_rx(RADIANT_RADIO_STATUS_ABORTED);
	}
	return RADIANT_RADIO_OK_RC;
}
