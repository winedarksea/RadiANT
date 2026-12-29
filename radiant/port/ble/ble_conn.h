/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_conn.h - one BLE connection, the peripheral's side, above the radio:
 * when the next event is and on which channel, what is acknowledged, the
 * link's control packets, and the way to the attribute server. Written from
 * the Bluetooth Core specification. No clock and no radio in it: the chip's
 * link (ble_link.h) tells it what was heard and when.
 *
 * BLE_SECURITY adds pairing and encryption, which a client may use (ble_smp.h).
 *
 * It is not a qualified Bluetooth stack: no encryption else, no PHY or length
 * change, no reassembly, one exchange an event, one client.
 *
 * The chip supplies ble_chip.h: BLE_TICKS_PER_US, for the 32-bit clock that the
 * times here are in, and BLE_FAST, the attribute of what answers a packet in
 * 150 us.
 */

#ifndef BLE_CONN_H_
#define BLE_CONN_H_

#include <stdbool.h>
#include <stdint.h>

#include "ble_chip.h"

#define BLE_CONN_QUEUE 4u /* one less than this can wait, each way */

struct ble_conn {
	bool on;
	/* The plan. */
	uint32_t access, crc_init;
	uint32_t interval_us, timeout_us;
	uint16_t latency;   /* events we may leave out; we listen to all */
	uint32_t anchor;    /* planned start of the peer's packet, */
	uint32_t window_us; /* and how much later it may be */
	uint16_t event;
	uint8_t channel;
	/* What was heard. */
	volatile uint32_t heard_at;
	volatile bool heard_now;
	bool heard_ever;
	uint32_t open_ms, heard_ms;
	uint32_t confirmed_ms; /* the last time no indication waited */
	uint8_t reason; /* why the last connection ended: the peer's, or ours */
	uint8_t last_ctrl;
	int32_t off_min, off_max; /* us, the peer's packet against the plan */
	uint32_t updates, maps, answers, sent;
};
extern struct ble_conn ble_conn;

#ifdef BLE_SECURITY
bool ble_conn_encrypted(void);
/* While there is no connection its queue is free for the chip's link, which
 * makes its advertisements there. */
extern uint8_t ble_conn_outq[BLE_CONN_QUEUE][36] __attribute__((aligned(4)));
#define BLE_REASON_NO_KEY 0x06u
#define BLE_REASON_MIC 0x3Du
#ifdef BLE_PAIR_BUTTON
#define BLE_REASON_ERASED 0x16u
/* Before every pairing is erased: ends the connection if it is encrypted, or if a
 * pairing runs, which would store a new key afterwards. Any other one goes on. */
void ble_conn_unpair(void);
#endif
#else
static inline bool ble_conn_encrypted(void)
{
	return false;
}
#endif

#define BLE_REASON_TIMEOUT 0x08u
#define BLE_REASON_INSTANT 0x28u

/* From the 22 bytes of a CONNECT_IND after the two addresses. end: the tick at
 * the packet's end. False: it asks for what the specification does not allow. */
bool ble_conn_open(const uint8_t *lldata, uint32_t end, uint32_t now_ms);
void ble_conn_close(uint8_t reason);

/* How far from the plan a packet may be, for two clocks that drift, in us. */
uint32_t ble_conn_wide_us(void);
/* Nothing heard for the supervision timeout, or in the first six events; or an
 * indication not confirmed for 30 s. Asked in every pass of the main loop. */
bool ble_conn_timed_out(uint32_t now_ms);

/* In the radio's interrupt. A packet that starts at `start` can be the peer's. */
bool ble_conn_in_time(uint32_t start, uint32_t wide_us);
/* The peer's packet, or one with a wrong CRC (good false). Returns ours. */
const uint8_t *ble_conn_exchange(const uint8_t *pdu, bool good);

/* In the main loop. The event is over, heard or not: takes the packets, then
 * plans the next one. May close the connection. */
void ble_conn_event_over(uint32_t now_ms);
/* Answers what waits for room, and gives the attribute server a turn. */
void ble_conn_poll(void);

#endif /* BLE_CONN_H_ */
