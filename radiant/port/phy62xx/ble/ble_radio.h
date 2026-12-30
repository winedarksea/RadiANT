/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_radio.h - BLE packets on the PHY62xx's radio, for ble_link.c and rf timing
 * tests: one operation at a time, and the times that a packet's end gives.
 *
 * The times below come from the vendor's SDK source, but for 5 us that the first
 * bench run added (BLE_EXTRA_US; ../ble_bench/README.md has the method).
 *
 * How an answer meets 150 us (Bluetooth Core, Vol 6, Part B, 4.1). The radio
 * raises its interrupt a fixed time after a packet's end, and begins to send a
 * fixed time after it is triggered. In between, the handler makes the answer,
 * waits for the tick and triggers. A slower handler does not move the answer;
 * one that cannot be ready in time misses it (ble_radio_stats.late).
 *
 * The time is counted from when the handler was entered, so an interrupt that is
 * entered late sends the answer as much later, and `late` cannot see that. Keep
 * interrupts masked only briefly while a packet is awaited: now only
 * phy62xx_ticks() and ble_radio_stop() are, a few instructions each, and the two
 * radio interrupts share one priority but never wait for one another then.
 * The ROM has the radio's own time of a packet (ll_hw_get_anchor(), HCLK cycles
 * from the trigger to the access address). What it means for a single receive is
 * not measured, so the answer is not timed by it. The handler's time after it is
 * recorded (irq_min, irq_max): a spread of more than a us is lateness.
 */

#ifndef BLE_RADIO_H_
#define BLE_RADIO_H_

#include <stdbool.h>
#include <stdint.h>

#include "ble_chip.h"

/* A packet's end to the interrupt: "Tx tail -> Rx done time: about 32us"
 * (ll_hwItf.c, where a scan request is answered). */
#define BLE_DONE_US 32u
/* The trigger to the first bit on the air: the radio's BB settle time, which we
 * set to what the vendor uses in connections (LL_HW_BB_DELAY, patch.c). */
#define BLE_SETTLE_US 54u
/* The vendor's set-up sends one more preamble byte than BLE has, and starts 8 us
 * earlier for it: the access address comes at its time. 5 more were measured: with
 * 8 an answer started 156 us after the packet before it, not 150 (bench record of
 * 2026-12-30). Which of the times above is short by that is not known. */
#define BLE_EXTRA_US 13u
#define BLE_IFS_US 150u
/* The trigger to a receiver that listens: PLL and front end, and a margin. */
#define BLE_LISTEN_US 70u
#define BLE_ACCESS_US 40u /* preamble and access address */

#define BLE_T(us) ((us) * BLE_TICKS_PER_US)
#define BLE_PDU_MAX 37u /* the data of the longest packet we take */

/* The start of the preamble of a packet with `len` bytes of data, whose interrupt
 * came at `done`: preamble, access address, header, data, CRC. */
static inline uint32_t ble_packet_start(uint32_t done, uint8_t len)
{
	return done - BLE_T(BLE_DONE_US + 8u * (1u + 4u + 2u + len + 3u));
}

/* When to trigger the answer to it. */
static inline uint32_t ble_answer_trigger(uint32_t done)
{
	return done + BLE_T(BLE_IFS_US - BLE_DONE_US - BLE_EXTRA_US - BLE_SETTLE_US);
}

/* The whitening register's value for a channel (Vol 6, Part B, 3.2): position 0
 * is 1, positions 1 to 6 the channel's number, highest bit first. */
static inline uint8_t ble_whitening(uint8_t channel)
{
	uint8_t v = 1u;

	for (uint8_t i = 0u; i < 6u; i++) {
		v |= (uint8_t)(((channel >> i) & 1u) << (6u - i));
	}
	return v;
}

/* The bench's correction of an answer's time (console I): 40 us either way, so
 * that no typing mistake makes the handler wait long. */
#define BLE_TRIM_MAX ((int32_t)BLE_T(40u))

/* When to trigger the answer, with that correction. */
static inline uint32_t ble_answer_at(uint32_t done, int32_t trim)
{
	trim = trim > BLE_TRIM_MAX ? BLE_TRIM_MAX : trim < -BLE_TRIM_MAX ? -BLE_TRIM_MAX : trim;
	return ble_answer_trigger(done) + (uint32_t)trim;
}

enum ble_took {
	BLE_TOOK_NOTHING, /* it is not all there */
	BLE_TOOK_HEADER,  /* longer than we take: the header is right, the data stays */
	BLE_TOOK_ALL,
};

/* Takes what the radio's FIFO holds into `words`, which has `room` words: the
 * header, the data and the CRC, `have` counting what is there to read. The
 * length is what a stranger sent: one word at most is read for one that does not
 * fit. */
static inline enum ble_took ble_take(uint32_t *words, uint32_t room, int have,
				     uint32_t (*next)(void))
{
	uint32_t n;

	if (have <= 0 || room == 0u) {
		return BLE_TOOK_NOTHING;
	}
	words[0] = next();
	if (((words[0] >> 8) & 0xFFu) > BLE_PDU_MAX) {
		return BLE_TOOK_HEADER;
	}
	/* Two more words follow with the signal's numbers. */
	n = (2u + ((words[0] >> 8) & 0xFFu) + 3u + 3u) / 4u;
	if (n > room || (int)n + 2 > have) {
		return BLE_TOOK_NOTHING;
	}
	for (uint32_t i = 1u; i < n; i++) {
		words[i] = next();
	}
	return BLE_TOOK_ALL;
}

/*
 * What a receive's end is for ble_link.c: nothing heard, a broken packet, or a
 * good one. `took` counts only with a right CRC.
 *
 * In a connection each packet is answered (Vol 6, Part B, 4.5.1: "shall always
 * send a packet if it receives a packet", whatever its CRC), so a packet is never
 * passed on as silence. One too long for us has a right CRC and a right header:
 * it is good, and its acknowledgement of ours counts. ble_conn.c does not
 * acknowledge it, which 4.5.9.1 allows. We never agree to more than 27 bytes, so
 * only a peer that breaks the rules sends one, and it may repeat it until it
 * gives up. One that is not all there is answered as a broken one.
 */
enum ble_end { BLE_END_SILENT, BLE_END_BROKEN, BLE_END_GOOD };

static inline enum ble_end ble_end_of(bool crc_right, bool crc_wrong, enum ble_took took)
{
	if (!crc_right) {
		return crc_wrong ? BLE_END_BROKEN : BLE_END_SILENT;
	}
	return took == BLE_TOOK_NOTHING ? BLE_END_BROKEN : BLE_END_GOOD;
}

/* A channel's frequency, 2400 + this MHz (Vol 6, Part B, 1.4.1). */
static inline uint8_t ble_rf(uint8_t channel)
{
	switch (channel) {
	case 37u:
		return 2u;
	case 38u:
		return 26u;
	case 39u:
		return 80u;
	default:
		return (uint8_t)(2u * channel + (channel < 11u ? 4u : 6u));
	}
}

struct ble_radio_stats {
	uint32_t late;      /* answers not sent: made too late */
	uint32_t think_max; /* ticks, from a packet's interrupt to a ready answer */
	uint32_t unasked;   /* interrupts with nothing of ours on */
	uint32_t empty;     /* a right CRC, but not all in the FIFO, or too long */
	/* Ticks from a packet's end, by the radio's anchor, to its handler, less
	 * a constant we do not know: the least, the most and how many. */
	int32_t irq_min, irq_max;
	uint32_t irq_n;
};
extern struct ble_radio_stats ble_radio_stats;
/* Added to each answer's trigger, in ticks: for the bench (console I). */
extern int32_t ble_radio_trim;

/* ── The radio, ble_radio.c. Nothing may be running, but for ble_radio_stop(). ── */

/* Calibration and interrupts, some ms. */
void ble_radio_start(void);
/* phy62xx_ticks(), the lower 32 bits. */
uint32_t ble_radio_ticks(void);
void ble_radio_tune(uint8_t channel, uint32_t access, uint32_t crc_init);
/* Sends a packet now: header and data, 4-byte aligned. */
void ble_radio_send(const uint8_t *pdu);
/* From ble_link_heard() only, at 150 us. False: too late, nothing is sent. */
bool ble_radio_answer(const uint8_t *pdu);
/* Listens now, or from `open`, for a packet whose access address ends by `us`
 * from now, or by `close`. */
void ble_radio_listen(uint32_t us);
void ble_radio_listen_at(uint32_t open, uint32_t close);
#ifdef BLE_RADIO_BENCH
/* ble_bench only. CPU cycles, from the trigger to the last packet heard, by the radio's count. */
uint32_t ble_radio_anchor(void);
#endif
/* What runs or waits is forgotten: no call comes for it. */
void ble_radio_stop(void);

/* ── ble_link.c's, in the radio's interrupt. One for each operation. ───────── */

void ble_link_sent(void);
/* A packet, good or broken (then nothing in it is true); start is where its
 * preamble began. pdu holds until the next operation. A good one longer than
 * BLE_PDU_MAX is its header only. */
void ble_link_heard(const uint8_t *pdu, bool good, uint32_t start);
void ble_link_silent(void);

#endif /* BLE_RADIO_H_ */
