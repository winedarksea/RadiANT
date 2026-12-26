/* SPDX-License-Identifier: Apache-2.0 */
/* ble_conn.c - see ble_conn.h. Section numbers: Bluetooth Core, Vol 6, Part B. */

#include <stddef.h>
#include <string.h>

#include "ble_att.h"
#include "ble_conn.h"
#ifdef BLE_SECURITY
#include "ble_crypto.h"
#include "ble_smp.h"
#define DATA_MAX 31u /* with the 4 bytes that prove it */
#else
#define DATA_MAX 27u
#endif

#define TICKS(us) ((us) * BLE_TICKS_PER_US)
#define SCA_PPM 550u /* the worst the peer may have, and our crystal */
#define Q BLE_CONN_QUEUE

enum { LLID_CONT = 1, LLID_START = 2, LLID_CTRL = 3 };
enum { CID_ATT = 4, CID_SIGNAL = 5, CID_PAIRING = 6 };

struct ble_conn ble_conn;
#define C ble_conn

static uint8_t map[5], n_used, hop, unmapped;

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

/* Acknowledgement (4.5.9), and one packet queue each way. The interrupt moves
 * out_out and in_in, the main loop the other two. */
static volatile uint8_t sn, nesn;
static uint8_t outq[Q][DATA_MAX == 27u ? 32 : 36] __attribute__((aligned(4))); /* the radio reads them */
static uint8_t empty_pdu[2] __attribute__((aligned(4)));
static uint8_t inq[Q][2 + DATA_MAX];
static volatile uint8_t out_in, out_out, in_in, in_out;
static uint8_t *flight; /* sent and not acknowledged */

#ifdef BLE_SECURITY
/* A packet is sealed when it enters the queue and opened when it is taken out,
 * so one sent again is the same bytes under the same count, and a missed event
 * changes nothing. Both take 2 to 3 ms: only when the chip has the time. */
#define QUIET_SEAL_US 3500u
#define QUIET_OPEN_US 4500u /* and what the packet asks for */
static struct {
	struct ble_ccm k;
	uint32_t in, out; /* packets with data so far */
	bool open, seal;  /* the central's are sealed, ours are */
	bool starting;    /* no data of ours meanwhile (5.1.3.1) */
	bool unsealed;    /* the packet at out_in waits to be sealed */
} enc;
#endif

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static bool in_map(const uint8_t *m, uint8_t c)
{
	return ((m[c >> 3] >> (c & 7u)) & 1u) != 0u;
}

static uint8_t map_count(const uint8_t *m)
{
	uint8_t n = 0u;

	for (uint8_t c = 0u; c < 37u; c++) {
		n += in_map(m, c);
	}
	return n;
}

/* 7.5 ms to 4 s, and a timeout of 100 ms to 32 s that outlasts it (4.5.1, 4.5.2). */
static bool timing_ok(uint32_t interval, uint32_t timeout)
{
	return interval >= 6u && interval <= 3200u && timeout >= 10u && timeout <= 3200u &&
	       timeout * 10000u > 2u * interval * 1250u;
}

/* The first packet's window, in 1.25 ms: at most an interval away and 10 ms long
 * (4.5.3). Far more would not fit the clock. */
static bool window_ok(uint32_t offset, uint32_t size, uint32_t interval)
{
	return offset <= interval && size <= 8u;
}

static void take_map(const uint8_t *m)
{
	memcpy(map, m, sizeof(map));
	n_used = map_count(map);
}

/* Channel selection algorithm 1 (4.5.8.2). */
static void hop_on(void)
{
	uint8_t c;

	unmapped = (uint8_t)((unmapped + hop) % 37u);
	c = unmapped;
	if (!in_map(map, c)) {
		uint8_t left = c % n_used;

		for (c = 0u; !in_map(map, c) || left-- != 0u; c++) {
		}
	}
	C.channel = c;
}

bool ble_conn_open(const uint8_t *d, uint32_t end, uint32_t now_ms)
{
	hop = d[21] & 31u;
	if (map_count(&d[16]) < 2u || hop < 5u || hop > 16u ||
	    !timing_ok(get16(&d[10]), get16(&d[14])) ||
	    !window_ok(get16(&d[8]), d[7], get16(&d[10]))) {
		return false;
	}
	take_map(&d[16]);
	memset(&C, 0, sizeof(C));
	C.access = get16(d) | ((uint32_t)get16(&d[2]) << 16);
	C.crc_init = get16(&d[4]) | ((uint32_t)d[6] << 16);
	C.window_us = d[7] * 1250u;
	C.anchor = end + TICKS(1250u + get16(&d[8]) * 1250u);
	C.interval_us = get16(&d[10]) * 1250u;
	C.timeout_us = get16(&d[14]) * 10000u;
	C.heard_at = C.anchor;
	C.off_min = INT32_MAX;
	C.off_max = INT32_MIN;
	C.open_ms = now_ms;
	C.heard_ms = now_ms;
	C.confirmed_ms = now_ms;
	unmapped = 0u;
	sn = 0u;
	nesn = 0u;
	out_in = out_out = in_in = in_out = 0u;
	flight = NULL;
#ifdef BLE_SECURITY
	memset(&enc, 0, sizeof(enc));
#endif
	update.on = false;
	new_map.on = false;
	hop_on();
	C.on = true;
	return true;
}

void ble_conn_close(uint8_t reason)
{
	if (C.on) {
		C.on = false;
		C.reason = reason;
		ble_att_closed();
#ifdef BLE_SECURITY
		ble_smp_closed();
#endif
	}
}

uint32_t ble_conn_wide_us(void)
{
	/* From the last packet heard to the one planned; both 0 at first. */
	uint32_t since = (C.anchor - C.heard_at) / BLE_TICKS_PER_US;

	return 50u + (uint32_t)((uint64_t)since * SCA_PPM / 1000000u);
}

bool ble_conn_timed_out(uint32_t now_ms)
{
	if (!ble_att_indicating()) {
		C.confirmed_ms = now_ms;
	} else if (now_ms - C.confirmed_ms > 30000u) {
		return true; /* Vol 3, Part F, 3.3.3 */
	}
	/* Until the first packet, six intervals are all it gets (4.5.2). */
	return C.heard_ever ? now_ms - C.heard_ms > C.timeout_us / 1000u : C.event >= 6u;
}

BLE_FAST bool ble_conn_in_time(uint32_t start, uint32_t wide_us)
{
	int32_t off = (int32_t)(start - C.anchor);

	return off >= -(int32_t)TICKS(wide_us) && off <= (int32_t)TICKS(wide_us + C.window_us);
}

BLE_FAST const uint8_t *ble_conn_exchange(const uint8_t *pdu, bool good)
{
	uint8_t *p;

	if (good) {
		uint8_t h = pdu[0];
		uint8_t len = pdu[1];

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
			} else if (len <= DATA_MAX && next != in_out) {
				memcpy(inq[in_in], pdu, 2u + len);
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

/* ── Main loop ────────────────────────────────────────────────────────── */

static void plan_next(uint32_t now_ms)
{
	C.event++;
	if (C.heard_now) {
		int32_t off = (int32_t)(C.heard_at - C.anchor) / (int32_t)BLE_TICKS_PER_US;

		if (C.window_us == 0u) {
			C.off_min = off < C.off_min ? off : C.off_min;
			C.off_max = off > C.off_max ? off : C.off_max;
		}
		C.anchor = C.heard_at;
		C.heard_now = false;
		C.heard_ever = true;
		C.heard_ms = now_ms;
		C.window_us = 0u;
	}
	C.anchor += TICKS(C.interval_us);
	if (update.on && C.event == update.instant) {
		update.on = false;
		C.anchor += TICKS(update.offset_us);
		C.window_us = update.window_us;
		C.interval_us = update.interval_us;
		C.timeout_us = update.timeout_us;
		C.updates++;
	}
	if (new_map.on && C.event == new_map.instant) {
		new_map.on = false;
		take_map(new_map.map);
		C.maps++;
	}
	hop_on();
}

static uint8_t waiting(void)
{
	return (uint8_t)(out_in - out_out) % Q;
}

static void queue(uint8_t llid, uint8_t len)
{
	uint8_t *o = outq[out_in];

	o[0] = llid;
	o[1] = len;
#ifdef BLE_SECURITY
	if (enc.seal) {
		enc.unsealed = true;
		return;
	}
#endif
	out_in = (out_in + 1u) % Q;
}

static void queue_l2cap(uint8_t cid, uint8_t len)
{
	uint8_t *o = outq[out_in];

	o[2] = len;
	o[3] = 0u;
	o[4] = cid;
	o[5] = 0u;
	queue(LLID_START, 4u + len);
}

/* The change is for an event that has begun: the peer is elsewhere by now
 * (5.1.1, 5.1.2). */
static bool instant_passed(uint16_t instant)
{
	uint16_t ahead = (uint16_t)(instant - C.event);

	return ahead == 0u || ahead >= 0x8000u;
}

#ifdef BLE_SECURITY
bool ble_conn_encrypted(void)
{
	return enc.open && enc.seal && !enc.starting;
}

/* False while a packet of ours waits to be sealed, and in the pass that seals
 * it: nothing may follow it, and the main loop gets its turn. */
static bool sealed(void)
{
	if (!enc.unsealed) {
		return true;
	}
	if (ble_chip_quiet_us() < QUIET_SEAL_US) {
		return false;
	}
	ble_ccm_seal(&enc.k, enc.out++, false, outq[out_in]);
	enc.unsealed = false;
	out_in = (out_in + 1u) % Q;
	return false;
}

/* False: not now. A wrong one ends the connection. */
static bool open_next(uint8_t *in)
{
	if (!enc.open) {
		return true;
	}
	if (ble_chip_quiet_us() < QUIET_OPEN_US) {
		return false;
	}
	if (!ble_ccm_open(&enc.k, enc.in++, true, in)) {
		ble_conn_close(BLE_REASON_MIC);
		return false;
	}
	return true;
}

/* The link's own packets for encryption (5.1.3). */
static bool control_enc(const uint8_t *p, uint8_t len, uint8_t *o)
{
	const uint8_t *ltk = ble_smp_ltk();

	switch (p[0]) {
	case 0x03u: { /* LL_ENC_REQ: Rand, EDIV (both 0 here), SKDm, IVm */
		uint32_t mine[4];
		uint8_t skd[16];

		if (len != 23u || ltk == NULL) {
			o[0] = 0x0D; /* LL_REJECT_IND: key missing */
			o[1] = 0x06;
			queue(LLID_CTRL, 2u);
			return true;
		}
		/* They need not be secret, only new each time. */
		mine[0] = ble_chip_noise();
		mine[1] = ble_chip_noise();
		mine[2] = C.anchor;
		mine[3] = C.open_ms;
		ble_aes(ltk, (uint8_t *)mine);
		o[0] = 0x04; /* LL_ENC_RSP: SKDs, IVs */
		memcpy(&o[1], mine, 12u);
		for (uint8_t i = 0u; i < 8u; i++) {
			skd[i] = o[8u - i];
			skd[8u + i] = p[18u - i];
		}
		memcpy(enc.k.key, skd, 16u);
		memcpy(&enc.k.iv[0], &p[19], 4u);
		memcpy(&enc.k.iv[4], &o[9], 4u);
		queue(LLID_CTRL, 13u);
		ble_aes(ltk, enc.k.key);
		enc.in = enc.out = 0u;
		enc.starting = true;
		o = &outq[out_in][2];
		o[0] = 0x05; /* LL_START_ENC_REQ, and from here theirs are sealed */
		queue(LLID_CTRL, 1u);
		enc.open = true;
		return true;
	}
	case 0x06u: /* LL_START_ENC_RSP, sealed: and so is ours */
		if (enc.open && enc.starting) {
			enc.seal = true;
			enc.starting = false;
			o[0] = 0x06;
			queue(LLID_CTRL, 1u);
		}
		return true;
	case 0x0Au: /* LL_PAUSE_ENC_REQ */
		o[0] = 0x0B;
		queue(LLID_CTRL, 1u);
		enc.open = false;
		enc.starting = true;
		return true;
	case 0x0Bu: /* LL_PAUSE_ENC_RSP */
		enc.seal = false;
		return true;
	default:
		return false;
	}
}
#endif

/* One control packet; the answer goes to the free place in the queue. */
static void control(const uint8_t *p, uint8_t len)
{
	uint8_t *o = &outq[out_in][2];

	if (len == 0u) {
		return;
	}
	C.last_ctrl = p[0];
	memset(o, 0, 27u);
#ifdef BLE_SECURITY
	if (control_enc(p, len, o)) {
		return;
	}
#endif
	if (p[0] == 0x00u && len == 12u && timing_ok(get16(&p[4]), get16(&p[8])) &&
	    window_ok(get16(&p[2]), p[1], get16(&p[4]))) {
		/* LL_CONNECTION_UPDATE_IND */
		update.window_us = p[1] * 1250u;
		update.offset_us = get16(&p[2]) * 1250u;
		update.interval_us = get16(&p[4]) * 1250u;
		update.timeout_us = get16(&p[8]) * 10000u;
		update.instant = get16(&p[10]);
		update.on = true;
		if (instant_passed(update.instant)) {
			ble_conn_close(BLE_REASON_INSTANT);
		}
	} else if (p[0] == 0x01u && len == 8u && map_count(&p[1]) >= 2u) {
		/* LL_CHANNEL_MAP_IND */
		memcpy(new_map.map, &p[1], sizeof(new_map.map));
		new_map.instant = get16(&p[6]);
		new_map.on = true;
		if (instant_passed(new_map.instant)) {
			ble_conn_close(BLE_REASON_INSTANT);
		}
	} else if (p[0] == 0x02u) {
		/* LL_TERMINATE_IND: our acknowledgement has gone or will not */
		ble_conn_close(len > 1u ? p[1] : 0u);
	} else if (p[0] == 0x07u || p[0] == 0x0Du || p[0] == 0x11u) {
		/* LL_UNKNOWN_RSP, LL_REJECT_IND, LL_REJECT_EXT_IND */
	} else if (p[0] == 0x08u) {
		o[0] = 0x09; /* LL_FEATURE_REQ: none, or encryption */
#ifdef BLE_SECURITY
		o[1] = 0x01;
#endif
		queue(LLID_CTRL, 9u);
	} else if (p[0] == 0x0Cu) {
		o[0] = 0x0C; /* LL_VERSION_IND: 5.0, no company */
		o[1] = 0x09;
		o[2] = 0xFF;
		o[3] = 0xFF;
		queue(LLID_CTRL, 6u);
	} else if (p[0] == 0x03u) {
		o[0] = 0x0D; /* LL_ENC_REQ: unsupported feature */
		o[1] = 0x1A;
		queue(LLID_CTRL, 2u);
	} else {
		o[0] = 0x07;
		o[1] = p[0];
		queue(LLID_CTRL, 2u);
	}
}

static void l2cap(const uint8_t *p, uint8_t len)
{
	uint8_t *o = &outq[out_in][6];
	uint8_t n;

#ifdef BLE_SECURITY
	/* A public key is the one thing longer than a packet. */
	if (len >= 5u && get16(&p[2]) == CID_PAIRING &&
	    (get16(p) + 4u == len || (get16(p) == 65u && len < 69u))) {
		ble_smp_rx(&p[4], len - 4u, true);
		return;
	}
#endif
	if (len < 5u || get16(p) + 4u != len) {
		return;
	}
	switch (get16(&p[2])) {
	case CID_ATT:
		n = ble_att_request(&p[4], len - 4u, o);
		if (n != 0u) {
			queue_l2cap(CID_ATT, n);
			C.answers++;
		}
		break;
	case CID_SIGNAL:
		/* Any request is refused: not understood. Answers are odd. */
		if (len >= 8u && (p[4] & 1u) == 0u) {
			o[0] = 0x01;
			o[1] = p[5];
			o[2] = 2u;
			o[3] = 0u;
			o[4] = 0u;
			o[5] = 0u;
			queue_l2cap(CID_SIGNAL, 6u);
		}
		break;
	case CID_PAIRING:
		if (p[4] == 1u) { /* Pairing Request: not supported */
			o[0] = 5u;
			o[1] = 5u;
			queue_l2cap(CID_PAIRING, 2u);
		}
		break;
	default:
		break;
	}
}

static void packets(void)
{
#ifdef BLE_SECURITY
	/* Starting encryption takes two places. */
	while (C.on && sealed() && in_out != in_in && waiting() < Q - 2u) {
		uint8_t *p = inq[in_out];

		if (!open_next(p)) {
			break;
		}
		if ((p[0] & 3u) == LLID_CONT) {
			ble_smp_rx(&p[2], p[1], false);
		}
#else
	while (C.on && in_out != in_in && waiting() < Q - 1u) {
		const uint8_t *p = inq[in_out];
#endif

		if ((p[0] & 3u) == LLID_CTRL) {
			control(&p[2], p[1]);
		} else if ((p[0] & 3u) == LLID_START) {
			l2cap(&p[2], p[1]);
		}
		in_out = (in_out + 1u) % Q;
#ifdef BLE_SECURITY
		if (enc.open) {
			break; /* one each pass: it took 2 to 3 ms */
		}
#endif
	}
}

void ble_conn_event_over(uint32_t now_ms)
{
	/* The packets first: an instant counts from the event that brought it. */
	packets();
	if (C.on) {
		plan_next(now_ms);
	}
}

void ble_conn_poll(void)
{
	uint8_t n;

	packets();
#ifdef BLE_SECURITY
	if (C.on) {
		ble_smp_work();
	}
	if (!C.on || enc.unsealed || enc.starting || waiting() > 1u) {
		return;
	}
	{
		bool start;

		n = ble_smp_outgoing(&outq[out_in][2], &start);
		if (n != 0u) {
			queue(start ? LLID_START : LLID_CONT, n);
			return;
		}
	}
#endif
	/* One in flight and one behind it keep every event busy. More would
	 * stand in front of an answer. */
	if (!C.on || waiting() > 1u) {
		return;
	}
	n = ble_att_outgoing(&outq[out_in][6]);
	if (n != 0u) {
		queue_l2cap(CID_ATT, n);
		C.sent++;
	}
}
