/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_radio.c - see ble_radio.h. NOT RUN ON A CHIP YET.
 *
 * Ours (Apache-2.0). It drives the radio as radiant_radio_phy62xx.c does, one
 * send or one receive at a time through the ROM's ll_hw_* helpers, with BLE's own
 * packet: the radio makes and checks the CRC, whitens, and takes the length from
 * the header. Registers and their use are from the maker's SDK, its headers and
 * the source files it comes with (ll_hw_drv.c, ll_hwItf.c, rf_phy_driver.c);
 * nothing is copied from it, and no closed library was read.
 *
 * The SDK's own link layer lets the radio answer by itself in a connection (its
 * RTLP mode: the radio keeps the sequence numbers), and answers a scan request as
 * here, from the interrupt. We do the second for both: ble_conn.c keeps the
 * sequence numbers, and one way is one time to measure.
 */

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_port.h>

#include "ble_radio.h"
#include "phy62xx_board.h"
#include "phy62xx_rf.h"
#include "radiant_phy62xx.h"

#include "bus_dev.h"
#include "clock.h"
#include "jump_function.h"
#include "ll_hw_drv.h"
#include "rf_phy_driver.h"

_Static_assert(BLE_TICKS_PER_US == PHY62XX_TICKS_PER_US, "one clock");

/* 0 dBm by the SDK's table, as in radiant_radio_phy62xx.c. */
#ifndef BLE_TX_POWER_CODE
#ifdef RADIANT_PHY62XX_POWER_TSOP16
#define BLE_TX_POWER_CODE 0x0Du
#else
#define BLE_TX_POWER_CODE 0x1Fu
#endif
#endif

#define REG(a) (*(volatile uint32_t *)(a))
/* The access address and the seeds, as the SDK's lib/ble_controller/
 * rf_phy_driver.c sets them for advertising (lines 450 and 452: 0x37555555 is
 * channel 37's whitening above the CRC's start). Line 468 to 470 the same. */
#define SYNC_WORD REG(0x4003004c)
#define SEEDS REG(0x40030048)
#define RFIFO REG(LL_HW_RFIFO) /* components/ble/controller/ll_hw_drv.h:18 */
/* Which packets the FIFO drops: lib/ble_controller/ll_hw_drv.c:757. */
#define RFIFO_IGNORE REG(LL_HW_BASE + 0x68u)

/* An answer that is this late is not sent. */
#define LATE_US 1u

struct ble_radio_stats ble_radio_stats;
int32_t ble_radio_trim;

static volatile enum { NOTHING, WAITS, SENDS, LISTENS } doing;
static uint32_t done_at; /* the last interrupt */
static uint32_t from;    /* the last listen's trigger */
static bool started, self_answers;
static uint32_t opens, closes;
/* With the CRC, which the radio leaves behind the data. */
static uint32_t rx_words[(2u + BLE_PDU_MAX + 3u + 3u) / 4u];

uint32_t ble_radio_ticks(void)
{
	return (uint32_t)phy62xx_ticks();
}

static void alarm(uint32_t ticks)
{
	AP_TIM2->ControlReg = 0u;
	AP_TIM2->LoadCount = ticks < 8u ? 8u : ticks > 0xFFFFF0u ? 0xFFFFF0u : ticks;
	AP_TIM2->ControlReg = 3u; /* enabled, counts from LoadCount, interrupt on */
}

static void load(const uint8_t *pdu)
{
	ll_hw_set_stx();
	ll_hw_clr_irq();
	ll_hw_rst_tfifo();
	(void)ll_hw_write_tfifo((uint8_t *)(uintptr_t)pdu, (uint16_t)(2u + pdu[1]));
}

void ble_radio_send(const uint8_t *pdu)
{
	unsigned int key = radiant_port_irq_lock();

	load(pdu);
	doing = SENDS;
	ll_hw_trigger();
	radiant_port_irq_unlock(key);
}

bool ble_radio_answer(const uint8_t *pdu)
{
	uint32_t at = ble_answer_at(done_at, ble_radio_trim);
	uint32_t now;

	load(pdu);
	now = ble_radio_ticks();
	if (now - done_at > ble_radio_stats.think_max) {
		ble_radio_stats.think_max = now - done_at;
	}
	if ((int32_t)(now - at) > (int32_t)BLE_T(LATE_US)) {
		ble_radio_stats.late++;
		return false;
	}
	while ((int32_t)(ble_radio_ticks() - at) < 0) {
	}
	doing = SENDS;
	ll_hw_trigger();
	return true;
}

/* The mode is set. */
static void listen_go(uint32_t us)
{
	/* The radio's timeout has 16 bits, and stops at the access address. */
	us = us < 0xFFFFu ? us : 0xFFFFu;
	ll_hw_set_rx_timeout(us);
	ll_hw_set_rx_timeout_1st(us);
	ll_hw_rst_rfifo();
	ll_hw_clr_irq();
	doing = LISTENS;
	from = ble_radio_ticks();
	ll_hw_trigger();
}

static void listen_now(uint32_t us)
{
	ll_hw_set_srx();
	self_answers = false;
	listen_go(us);
}

void ble_radio_listen(uint32_t us)
{
	unsigned int key = radiant_port_irq_lock();

	listen_now(us);
	radiant_port_irq_unlock(key);
}

void ble_radio_listen_at(uint32_t open, uint32_t close)
{
	unsigned int key = radiant_port_irq_lock();
	int32_t left = (int32_t)(open - ble_radio_ticks());

	opens = open;
	closes = close;
	doing = WAITS;
	alarm(left > 0 ? (uint32_t)left : 0u);
	radiant_port_irq_unlock(key);
}

#ifdef BLE_RADIO_BENCH
void ble_radio_listen_auto(uint32_t us, const uint8_t *answer, uint32_t interval_us)
{
	unsigned int key = radiant_port_irq_lock();

	load(answer);
	ll_hw_set_rtx(); /* one receive, one send; no sequence numbers */
	ll_hw_set_rx_tx_interval(interval_us);
	self_answers = true; /* its interrupt comes after the answer */
	listen_go(us);
	radiant_port_irq_unlock(key);
}

uint32_t ble_radio_anchor(void)
{
	return ll_hw_get_anchor();
}
#endif

void ble_radio_stop(void)
{
	unsigned int key;

	/* The console's q may come before the radio was ever started. */
	if (!started) {
		return;
	}
	key = radiant_port_irq_lock();
	AP_TIM2->ControlReg = 0u;
	(void)AP_TIM2->EOI;
	NVIC_ClearPendingIRQ((IRQn_Type)TIM2_IRQn);
	if (doing == LISTENS) {
		ll_hw_set_rx_timeout(88); /* a receive cannot be ended, only shortened */
	}
	doing = NOTHING;
	radiant_port_irq_unlock(key);
}

void ble_radio_tune(uint8_t channel, uint32_t access, uint32_t crc_init)
{
	phy62xx_rf_tune(ble_rf(channel));
	SYNC_WORD = access;
	SEEDS = ((uint32_t)ble_whitening(channel) << 24) | (crc_init & 0xFFFFFFu);
}

static void alarm_isr(void)
{
	int32_t left;

	(void)AP_TIM2->EOI;
	AP_TIM2->ControlReg = 0u;
	if (doing != WAITS) {
		return;
	}
	left = (int32_t)(opens - ble_radio_ticks());
	if (left > (int32_t)BLE_T(2u)) {
		alarm((uint32_t)left); /* beyond the timer's reach */
		return;
	}
	left = (int32_t)(closes - ble_radio_ticks()) / (int32_t)BLE_TICKS_PER_US;
	if (left <= 0) {
		doing = NOTHING;
		ble_link_silent();
		return;
	}
	listen_now((uint32_t)left);
}

static uint32_t rfifo(void)
{
	return RFIFO;
}

/* What the radio took, into rx_words. False if there is nothing whole in it. */
static bool take(void)
{
	int rd, wr, have;

	ll_hw_get_rfifo_info(&rd, &wr, &have);
	return ble_take(rx_words, sizeof(rx_words) / sizeof(rx_words[0]), have, rfifo);
}

/* How long after a packet's end, by the radio's anchor, we were entered. */
static void irq_time(uint32_t now, uint8_t len)
{
	int32_t t = (int32_t)(now - from -
			      ll_hw_get_anchor() / (PHY62XX_HCLK_MHZ / BLE_TICKS_PER_US) -
			      BLE_T(8u * (2u + len + 3u)));

	if (ble_radio_stats.irq_n == 0u || t < ble_radio_stats.irq_min) {
		ble_radio_stats.irq_min = t;
	}
	if (ble_radio_stats.irq_n == 0u || t > ble_radio_stats.irq_max) {
		ble_radio_stats.irq_max = t;
	}
	ble_radio_stats.irq_n++;
}

static void radio_isr(void)
{
	uint32_t now = ble_radio_ticks();
	uint32_t st = ll_hw_get_irq_status();
	const uint8_t *pdu = (const uint8_t *)rx_words;
	bool good = false;

	ll_hw_clr_irq();
	if ((st & LIRQ_MD) == 0u) {
		return;
	}
	if (doing != SENDS && doing != LISTENS) {
		ble_radio_stats.unasked++;
		return;
	}
	done_at = now;
	if (doing == SENDS) {
		doing = NOTHING;
		ble_link_sent();
		return;
	}
	doing = NOTHING;
	if ((st & (LIRQ_COK | LIRQ_CERR)) == 0u) {
		ble_link_silent();
		return;
	}
	if ((st & LIRQ_COK) != 0u) {
		good = take();
		if (!good) {
			/* The CRC was right: not a CRC error, and nothing to
			 * answer. */
			ble_radio_stats.empty++;
			ble_link_silent();
			return;
		}
		if (!self_answers) {
			irq_time(now, pdu[1]);
		}
	}
	ble_link_heard(pdu, good, good ? ble_packet_start(now, pdu[1]) : now);
}

void ble_radio_start(void)
{
	AP_PCR->SW_CLK1 |= BIT(MOD_BB - MOD_CP_CPU) | BIT(MOD_BBREG - MOD_CP_CPU);
	phy62xx_rf_start();
	/* PLL 40, front end 8: the vendor's in connections, with that BB time. */
	ll_hw_set_trx_settle(BLE_SETTLE_US, 8, 40);
	rf_phy_set_txPower(BLE_TX_POWER_CODE);
	/* BLE's demodulator: an image loaded over a RadiANT one finds its setting.
	 * Bit 8 is not in this SDK's sources. Ai-Thinker's PB-03 SDK clears it
	 * for 2.4 GHz frames (components/profiles/phy_plus_phy/phy_plus_phy.c,
	 * "change to diff demod for nrf2.4G"), and set is what a chip has after
	 * reset (read on the bench, 2026-12-17). */
	REG(0x40030008) |= 0x100u;
	RFIFO_IGNORE = LL_HW_IGN_NONE;
	ll_hw_set_irq(LIRQ_MD);
	ll_hw_set_stx();
	ll_hw_clr_irq();
	/* Both interrupts through the ROM's jump table, at one priority: neither
	 * comes inside the other. */
	JUMP_FUNCTION((V0_IRQ_HANDLER + BB_IRQn)) = (uint32_t)&radio_isr;
	JUMP_FUNCTION((V0_IRQ_HANDLER + TIM2_IRQn)) = (uint32_t)&alarm_isr;
	NVIC_SetPriority((IRQn_Type)BB_IRQn, 0);
	NVIC_SetPriority((IRQn_Type)TIM2_IRQn, 0);
	NVIC_ClearPendingIRQ((IRQn_Type)BB_IRQn);
	NVIC_ClearPendingIRQ((IRQn_Type)TIM2_IRQn);
	NVIC_EnableIRQ((IRQn_Type)BB_IRQn);
	NVIC_EnableIRQ((IRQn_Type)TIM2_IRQn);
	started = true;
}
