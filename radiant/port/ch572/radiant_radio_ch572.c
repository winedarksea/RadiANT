/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_radio_ch572.c - the CH572's radio under RadiANT's shared engine
 * (baremetal/radiant_radio_simple.c).
 *
 * WHAT IS OURS AND WHAT IS WCH'S
 *   This file is ours. It calls WCH's radio library (libCH57xRF.a, its header
 *   CH572rf.h), which the build takes from WCH's SDK (CH572_SDK_DIR). None of
 *   it is in this repository. What is known here about it comes from that
 *   header, WCH's published examples and 2.4G guide, and our bench; the
 *   library was not disassembled (ADR 0002).
 *
 * HOW AN ANT FRAME FITS
 *   The library's "2.4G" mode sends one preamble byte, a 3 to 5 byte address,
 *   first byte first and highest bit first, and a fixed number of data bytes,
 *   with no whitening, at 1 Mbit/s. That is ANT's frame, address and all. Its
 *   own CRC is left off: ours is in software, which CRC repair needs.
 *
 * TIME
 *   SysTick runs free at 100 MHz (ch572_board.c starts it) and is extended
 *   here to 64 bits of microseconds. Its compare interrupt is the alarm. The
 *   radio gives no time of its own for a received frame, so t_sync is the end
 *   interrupt less the frame's length.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_port.h>
#include <radiant/radiant_radio_simple.h>

#include "CH57x_common.h"
#include "CH572rf.h"

#include "ch572_board.h"
#include "radiant_ch572.h"
#include "radiant_radio_simple_chip.h"

#define FAST __attribute__((noinline, section(".highcode.ch572")))

#if defined(CH572_PROFILE)
#define RADIO_PRIO 0x80u
#else
#define RADIO_PRIO 0x00u
#endif

/* The two receiver registers WCH's examples write (RF_extend.h). */
#define PKT_DET_CFG3 (*(volatile uint32_t *)0x4000C11Cu)
#define PKT_DET_CFG4 (*(volatile uint32_t *)0x4000C120u)
/* The synchronisation delay WCH gives for 1 Mbit/s and 4 or 5 address bytes. */
#define DET3_1M_ADDR4_5 156u

/* 2483 MHz: the library's limit is 2483.5. */
#define RF_INDEX_TOP 83u

static const enum radiant_phy phy_list[] = {RADIANT_PHY_1M_GFSK};

const struct radiant_radio_caps rs_chip_caps = {
	.name = "ch572",
	.max_filters = 1,
	.max_addr_groups = 1,
	.addr_len_hw_max = 5,
	.max_body_len = RS_FRAME_MAX - 2u,
	.phys = phy_list,
	.n_phys = 1,
	.ramp_up_us = CH572_TX_WAIT_US,
	.rx_to_tx_us = 150,
	.tx_to_rx_us = 150,
	/* From the pass's clock to the arm is some 200 us of code in slow flash,
	 * and a search takes more: at 400 a light's search for its main light
	 * was refused every time (bench, 2026-12-25). A reply is planned from a
	 * fresher clock. */
	.min_arm_lead_us = 800,
	.min_arm_lead_in_grant_us = 400,
	.rx_close_hold_us = RS_WIN_MARGIN_US + 10u,
	.time_resolution_ns = 1000,
	/* No hardware capture: the end interrupt's time, less the frame. */
	.has_sync_timestamp = false,
	.has_rssi = true,
	.has_rx_crc = true,
	.crc_in_hw = false,
	.tx_power_min_dbm = -25,
	.tx_power_max_dbm = 6,
};

struct ch572_radio_knobs ch572_radio_knobs = {.mod_index = CH572_MOD_INDEX, .freq_khz = 1u, .preamble = 1u};
struct ch572_radio_seen ch572_radio_seen;

static rfipTx_t tx;
static rfipRx_t rx;
static uint8_t txbuf[RS_FRAME_MAX] __attribute__((aligned(4)));
/* WCH's guide asks for 264 bytes, which is its longest frame; the length is
 * fixed here. The four bytes past the frame are the radio's own. */
static uint8_t rxbuf[RS_FRAME_MAX + 8u] __attribute__((aligned(4)));
static volatile enum { OFF, SENDING, LISTENING } busy;
static radiant_time_t started;

/* ── Time ─────────────────────────────────────────────────────────────── */

static uint32_t cnt_last;
static uint64_t us;

FAST radiant_time_t radiant_radio_now(void)
{
	unsigned int key = radiant_port_irq_lock();
	uint32_t n = (SysTick->CNT - cnt_last) / CH572_HCLK_MHZ;
	uint64_t v;

	cnt_last += n * CH572_HCLK_MHZ;
	us += n;
	v = us;
	radiant_port_irq_unlock(key);
	return v;
}

FAST void rs_chip_alarm_at(radiant_time_t t)
{
	radiant_time_t now = radiant_radio_now();
	uint32_t d = t <= now + 3u ? 3u : t - now > 20000000u ? 20000000u : (uint32_t)(t - now);

	SysTick->CTLR &= ~SysTick_CTLR_STIE;
	SysTick->CMP = SysTick->CNT + d * CH572_HCLK_MHZ;
	SysTick->SR = 0u;
	SysTick->CTLR |= SysTick_CTLR_STIE;
}

void rs_chip_alarm_stop(void)
{
	SysTick->CTLR &= ~SysTick_CTLR_STIE;
	SysTick->SR = 0u;
	PFIC_ClearPendingIRQ(SysTick_IRQn);
}

/* ── Interrupts: one priority, so they never nest ─────────────────────── */

extern volatile uint8_t ch572_in_isr;

void SysTick_Handler(void) __attribute__((interrupt, section(".highcode.ch572")));
void SysTick_Handler(void)
{
	ch572_in_isr = 1u;
	SysTick->CTLR &= ~SysTick_CTLR_STIE;
	SysTick->SR = 0u;
	rs_alarm_isr();
	ch572_in_isr = 0u;
}

static volatile bool rest_due;

/* After an operation the radio goes on receiving, unasked, until it is
 * stopped: it then reported noise as a frame about once a second (bench,
 * 2026-12-25). Outside the library's handler, with nothing started since. */
static FAST void rest(void)
{
	if (rest_due) {
		rest_due = false;
		if (busy == OFF) {
			(void)RFRole_Stop();
		}
	}
}

void BB_IRQHandler(void) __attribute__((interrupt, section(".highcode.ch572")));
void BB_IRQHandler(void)
{
	ch572_in_isr = 1u;
	BB_LibIRQHandler();
	rest();
	ch572_in_isr = 0u;
}

void LLE_IRQHandler(void) __attribute__((interrupt, section(".highcode.ch572")));
void LLE_IRQHandler(void)
{
	ch572_in_isr = 1u;
	LLE_LibIRQHandler();
	rest();
	ch572_in_isr = 0u;
}

/* Beside BLE it runs from flash, as the engine does (RS_FAST), for the SRAM. */
#if defined(CH572_RADIO_GUEST)
#define OWN __attribute__((noinline))
#else
#define OWN FAST
#endif

static OWN void own_event(rfRole_States_t sta, radiant_time_t now)
{
	/* A frame of ours may have a listen planned right behind it. */
	rest_due = (sta & RF_STATE_TX_FINISH) == 0u;
	/* Only what fits the operation that is on counts (see rest()). */
	if (busy == OFF || (busy == SENDING) != ((sta & RF_STATE_TX_FINISH) != 0u)) {
		ch572_radio_seen.unasked++;
		ch572_radio_seen.unasked_sta |= (uint32_t)sta;
		return;
	}
	if ((sta & RF_STATE_TX_FINISH) != 0u) {
		ch572_radio_seen.tx_done++;
		ch572_radio_seen.tx_us = (uint32_t)(now - started);
		busy = OFF;
		rs_on_tx_done();
	} else if ((sta & RF_STATE_RX) != 0u) {
		uint8_t n = rx.rxMaxLen;

		/* Sooner than any frame could have come: noise the radio took in
		 * before this listen (see rest()). */
		if (now - started < 8u * (uint32_t)(n + 4u)) {
			ch572_radio_seen.stale++;
			return;
		}
		ch572_radio_seen.rx++;
		memcpy(&ch572_radio_seen.rx_tail, &rxbuf[n], 4u);
		busy = OFF;
#if defined(CH572_PROFILE)
		/* The sampling timer interrupts this one: interrupts on, the
		 * others held off by priority, and what a nested one overwrites
		 * put back. */
		uint32_t epc, status;
		unsigned int key = radiant_port_irq_lock();

		__asm volatile("csrr %0, mepc" : "=r"(epc));
		__asm volatile("csrr %0, mstatus" : "=r"(status));
		ch572_profile_run(true);
		__asm volatile("csrsi mstatus, 8");
#endif
		rs_on_rx_frame(rxbuf, now - 8u * n - CH572_RX_END_US, true, (int8_t)rxbuf[n + 2u]);
#if defined(CH572_PROFILE)
		__asm volatile("csrci mstatus, 8");
		__asm volatile("csrw mepc, %0" : : "r"(epc));
		__asm volatile("csrw mstatus, %0" : : "r"(status));
		radiant_port_irq_unlock(key);
#endif
	} else if ((sta & (RF_STATE_RX_CRCERR | RF_STATE_TIMEOUT)) != 0u) {
		if ((sta & RF_STATE_TIMEOUT) != 0u) {
			ch572_radio_seen.timeout++;
		} else {
			ch572_radio_seen.rx_crcerr++;
		}
		if (busy == LISTENING) {
			busy = OFF;
			rs_on_rx_none();
		}
	} else {
		ch572_radio_seen.other++;
	}
}

static FAST void radio_event(rfRole_States_t sta, uint8_t id)
{
	(void)id;
#if defined(CH572_RADIO_GUEST)
	if (ch572_guest_event((uint32_t)sta, SysTick->CNT)) {
		return;
	}
#endif
	own_event(sta, radiant_radio_now());
}

/* ── Settings ─────────────────────────────────────────────────────────── */

static const struct {
	int8_t dbm;
	uint8_t code;
} pwr[] = {
	{-25, LL_TX_PWR_MINUS_25_DBM}, {-20, LL_TX_PWR_MINUS_20_DBM},
	{-15, LL_TX_PWR_MINUS_15_DBM}, {-10, LL_TX_PWR_MINUS_10_DBM},
	{-8, LL_TX_PWR_MINUS_8_DBM},   {-5, LL_TX_PWR_MINUS_5_DBM},
	{-3, LL_TX_PWR_MINUS_3_DBM},   {-1, LL_TX_PWR_MINUS_1_DBM},
	{0, LL_TX_PWR_0_DBM},          {1, LL_TX_PWR_1_DBM},
	{2, LL_TX_PWR_2_DBM},          {3, LL_TX_PWR_3_DBM},
	{4, LL_TX_PWR_4_DBM},          {5, LL_TX_PWR_5_DBM},
	{6, LL_TX_PWR_6_DBM},
};

static uint8_t power_code(const struct radiant_tx_power *p)
{
	uint32_t i = 0u;

	if (p->use_raw) {
		return (uint8_t)(p->raw & 0x3Fu);
	}
	/* The nearest, a tie to the higher (radiant_radio_hal.h). */
	while (i + 1u < sizeof(pwr) / sizeof(pwr[0]) &&
	       p->dbm - pwr[i].dbm >= pwr[i + 1u].dbm - p->dbm) {
		i++;
	}
	return pwr[i].code;
}

/* What sending and receiving share. */
static uint32_t properties(uint8_t addr_len)
{
	return BB_WHITENING_OFF | PHY_MODE_2G4 | ((uint32_t)(addr_len - 3u) << 20) |
	       (ch572_radio_knobs.preamble << 22) | (PHY_2G4_1M << 25);
}

static uint32_t frequency(uint8_t rf_index)
{
	return ch572_radio_knobs.freq_khz != 0u ? 2400000u + 1000u * rf_index : rf_index;
}

/* The address as the library takes it: the last four bytes, first one
 * highest, and a fifth in front of them. */
static uint32_t address(const uint8_t *a, uint8_t len, uint8_t *ex)
{
	uint32_t v = 0u;
	uint8_t i = 0u;

	*ex = 0u;
	if (len == 5u) {
		*ex = a[i++];
	}
	while (i < len) {
		v = (v << 8) | a[i++];
	}
	return v;
}

static void detector(void)
{
	uint32_t d = ch572_radio_knobs.det3 != 0u ? ch572_radio_knobs.det3 : DET3_1M_ADDR4_5;

	PKT_DET_CFG3 = (PKT_DET_CFG3 & ~0x3FFu) | d;
	if (ch572_radio_knobs.det4 != 0u) {
		PKT_DET_CFG4 = ch572_radio_knobs.det4;
	}
}

/* ── The engine's chip functions ──────────────────────────────────────── */

void rs_chip_init(void)
{
	(void)radiant_radio_now();
	/* All the same, so they never nest, and above USB. In a profile build
	 * the sampling timer is above them (ch572_profile.c). */
	PFIC_SetPriority(SysTick_IRQn, RADIO_PRIO);
	PFIC_SetPriority(BLEB_IRQn, RADIO_PRIO);
	PFIC_SetPriority(BLEL_IRQn, RADIO_PRIO);
	PFIC_EnableIRQ(SysTick_IRQn);
}

int rs_chip_enable(void)
{
	rfRoleConfig_t conf = {
		.rfProcessCB = radio_event,
		.processMask = RF_STATE_RX | RF_STATE_RX_CRCERR | RF_STATE_TX_FINISH |
			       RF_STATE_TIMEOUT,
	};

	/* Radio supply, as every WCH example sets it. */
	sys_safe_access_enable();
	R32_MISC_CTRL = (R32_MISC_CTRL & ~(0x3Fu << 24)) | (0xEu << 24);
	sys_safe_access_disable();
	detector();
	if (RFRole_BasicInit(&conf) != 0u) {
		return RADIANT_RADIO_EIO;
	}
	PFIC_ClearPendingIRQ(BLEB_IRQn);
	PFIC_ClearPendingIRQ(BLEL_IRQn);
	PFIC_EnableIRQ(BLEB_IRQn);
	PFIC_EnableIRQ(BLEL_IRQn);
	return RADIANT_RADIO_OK_RC;
}

void rs_chip_disable(void)
{
	PFIC_DisableIRQ(BLEB_IRQn);
	PFIC_DisableIRQ(BLEL_IRQn);
	(void)RFRole_Shut();
}

bool rs_chip_tx_load(uint8_t rf_index, const struct radiant_tx_power *power, const uint8_t *addr,
		     uint8_t addr_len, const uint8_t *data, uint8_t len)
{
#if defined(CH572_PROFILE)
	ch572_profile_run(false);
#endif
	if (addr_len < 4u || rf_index > RF_INDEX_TOP) {
		return false;
	}
	memcpy(txbuf, data, len);
	tx.accessAddress = address(addr, addr_len, &tx.accessAddressEx);
	tx.frequency = frequency(rf_index);
	tx.properties = properties(addr_len) | (ch572_radio_knobs.mod_index << 8);
	tx.txDMA = (uint32_t)txbuf;
	tx.txLen = len;
	tx.waitTime = CH572_TX_WAIT_US * 2u;
	tx.txPowerVal = (int8_t)power_code(power);
	return true;
}

FAST void rs_chip_tx_go(void)
{
#if defined(CH572_RADIO_GUEST)
	ch572_guest_stop();
#endif
	busy = SENDING;
	started = radiant_radio_now();
	if (RFIP_StartTx(&tx) != 0u) {
		ch572_radio_seen.refused++;
	}
	ch572_radio_seen.start_us = (uint32_t)(radiant_radio_now() - started);
}

bool rs_chip_rx_load(uint8_t rf_index, const uint8_t *addr, uint8_t addr_len, uint8_t len)
{
	uint8_t four[4];

	if (rf_index > RF_INDEX_TOP) {
		return false;
	}
	/* A search. The library's own 3-byte address hears nothing (bench,
	 * 2026-12-25); with the preamble's byte in front, as a 4-byte one, it
	 * does: 0xAA before an address that starts with a 1. */
	if (addr_len == 3u) {
		four[0] = (addr[0] & 0x80u) != 0u ? 0xAAu : 0x55u;
		memcpy(&four[1], addr, 3u);
		addr = four;
		addr_len = 4u;
	}
	rx.accessAddress = address(addr, addr_len, &rx.accessAddressEx);
	rx.frequency = frequency(rf_index);
	rx.properties = properties(addr_len);
	rx.rxDMA = (uint32_t)rxbuf;
	rx.rxMaxLen = len;
	detector();
	return true;
}

FAST void rs_chip_rx_go(uint32_t span_us)
{
#if defined(CH572_RADIO_GUEST)
	ch572_guest_stop();
#endif
	busy = LISTENING;
	started = radiant_radio_now();
	rx.timeOut = span_us * 2u;
	if (RFIP_SetRx(&rx) != 0u) {
		ch572_radio_seen.refused++;
	}
	ch572_radio_seen.start_us = (uint32_t)(radiant_radio_now() - started);
}

void rs_chip_stop(void)
{
#if defined(CH572_RADIO_GUEST)
	ch572_guest_stop();
#endif
	if (busy == SENDING) {
		/* A frame on the air ends by itself, and soon. */
		radiant_time_t end = started + RS_TX_LEAD_US(5u) + 8u * tx.txLen + 20u;

		while (radiant_radio_now() < end) {
		}
	}
	busy = OFF;
	(void)RFRole_Stop();
	PFIC_ClearPendingIRQ(BLEB_IRQn);
	PFIC_ClearPendingIRQ(BLEL_IRQn);
}
