/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec_prov_lobj.c - provenance large-object carriage (12.3.16): the
 * segment store, the repair bitmap, the descriptor and the segment bursts.
 *
 * Provenance: docs/radiant-provenance-spec.md 12.3.16, 12.3.3 (op 6
 * GET_SEGMENTS), 12.3.6 (the hold) and 12.3.10 (the RESEND cap);
 * docs/decisions.md#adr-0030. Clean-room: written from the spec text.
 *
 * One object at a time, in a static buffer of
 * CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_MAX_BYTES. The first pass sends every
 * segment once in index order; GET_SEGMENTS adds named segments to the
 * repair set, which goes after the first pass, in index order.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_prov_lobj.h>
#include <radiant/radiant_sec_provenance.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)

#define LOBJ_MAX CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_MAX_BYTES

_Static_assert(LOBJ_MAX > RADIANT_SEC_PROV_OBJ_MAX_BYTES &&
	       LOBJ_MAX <= RADIANT_SEC_PROV_LOBJ_SEG_BYTES * RADIANT_SEC_PROV_LOBJ_MAX_SEGS,
	       "a large object is 191..16384 bytes");

/* GET_SEGMENTS has its own cap (12.3.16); an exact repeat (same transfer id
 * and payload) counts once. */
#define RESEND_CAP ((uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_REQ_MAX)
#define HOLD_MS ((uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_HOLD_S * 1000u)

static struct {
	bool     live;
	uint8_t  kind;
	uint8_t  subtype;
	uint8_t  toggle;
	uint8_t  nseg;
	uint16_t len;
	uint64_t first_pass;   /* segments not yet sent once */
	uint64_t repair;       /* segments a GET_SEGMENTS asked for again */
	bool     emitted;
	uint32_t created_ms;
	uint32_t last_ms;
	uint32_t requests;     /* GET_SEGMENTS counted toward the cap */
	bool     have_last;
	uint8_t  last_req[6];  /* transfer id || payload */
	bool     peeked;
	uint8_t  peek_seg;
	struct radiant_sec_prov_lobj_chan chan;
	uint8_t  buf[LOBJ_MAX];
} lo;

static uint64_t seg_mask(uint8_t n)
{
	return (n >= 64u) ? UINT64_MAX : ((UINT64_C(1) << n) - 1u);
}

static uint16_t seg_len(uint8_t i)
{
	uint32_t off = (uint32_t)i * RADIANT_SEC_PROV_LOBJ_SEG_BYTES;
	uint32_t n = (uint32_t)lo.len - off;

	return (uint16_t)((n > RADIANT_SEC_PROV_LOBJ_SEG_BYTES) ?
			  RADIANT_SEC_PROV_LOBJ_SEG_BYTES : n);
}

static int8_t lowest(uint64_t m)
{
	return (m == 0u) ? -1 : (int8_t)__builtin_ctzll(m);
}

void radiant_sec_prov_lobj_drop(void)
{
	/* An idle store is already wiped (zeroed BSS, or the last drop): skip
	 * the 16 KB wipe on every accepted request. */
	if (!lo.live) {
		return;
	}
	radiant_sec_wipe(&lo, sizeof(lo));
}

static bool after_or_at(uint32_t now, uint32_t then, uint32_t span)
{
	return (uint32_t)(now - then) >= span;
}

static void expire(uint32_t now)
{
	if (!lo.live || lo.first_pass != 0u || lo.repair != 0u) {
		if (lo.live && after_or_at(now, lo.created_ms, RADIANT_SEC_PROV_HOLD_CAP_MS)) {
			radiant_sec_prov_lobj_drop();
		}
		return;
	}
	if (after_or_at(now, lo.last_ms, HOLD_MS) ||
	    after_or_at(now, lo.created_ms, RADIANT_SEC_PROV_HOLD_CAP_MS)) {
		radiant_sec_prov_lobj_drop();
	}
}

int radiant_sec_prov_lobj_start(uint32_t now_ms, uint8_t kind, uint8_t subtype,
				uint8_t toggle, const uint8_t *data, uint16_t len,
				const struct radiant_sec_prov_lobj_chan *chan,
				uint8_t desc[RADIANT_SEC_PROV_LOBJ_DESC_BYTES])
{
	if (data == NULL || chan == NULL || desc == NULL ||
	    len <= RADIANT_SEC_PROV_OBJ_MAX_BYTES || len > LOBJ_MAX ||
	    (subtype & RADIANT_SEC_PROV_LOBJ_DESC_FLAG) != 0u || kind > 3u ||
	    kind == RADIANT_SEC_PROV_KIND_STATUS || toggle > 1u) {
		return RADIANT_SEC_EINVAL;
	}
	radiant_sec_prov_lobj_drop();
	lo.live = true;
	lo.kind = kind;
	lo.subtype = subtype;
	lo.toggle = toggle;
	lo.len = len;
	lo.nseg = (uint8_t)((len + RADIANT_SEC_PROV_LOBJ_SEG_BYTES - 1u) /
			    RADIANT_SEC_PROV_LOBJ_SEG_BYTES);
	lo.first_pass = seg_mask(lo.nseg);
	lo.created_ms = now_ms;
	lo.last_ms = now_ms;
	lo.chan = *chan;
	memcpy(lo.buf, data, len);

	/* length u16 || segments u8 || RF u8 || period u16 || channel ID ||
	 * reserved u16 (12.3.16). */
	desc[0] = (uint8_t)len;
	desc[1] = (uint8_t)(len >> 8);
	desc[2] = lo.nseg;
	desc[3] = chan->rf;
	desc[4] = (uint8_t)chan->period;
	desc[5] = (uint8_t)(chan->period >> 8);
	memcpy(desc + 6, chan->channel_id, 4u);
	desc[10] = 0u;
	desc[11] = 0u;
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_lobj_request(uint32_t now_ms, uint8_t transfer_id,
				  const uint8_t payload[5])
{
	uint8_t kind = payload[0] >> 6;
	uint8_t toggle = (payload[0] >> 5) & 1u;
	uint8_t first = payload[1];
	uint32_t m24 = (uint32_t)payload[2] | ((uint32_t)payload[3] << 8) |
		       ((uint32_t)payload[4] << 16);
	uint64_t want;
	uint8_t key[6];

	expire(now_ms);
	if ((payload[0] & 0x1Fu) != 0u || kind == RADIANT_SEC_PROV_KIND_STATUS ||
	    first >= RADIANT_SEC_PROV_LOBJ_MAX_SEGS || m24 == 0u) {
		return RADIANT_SEC_PROV_LOBJ_MALFORMED;
	}
	if (!lo.live || kind != lo.kind || toggle != lo.toggle) {
		return RADIANT_SEC_PROV_LOBJ_NOT_HELD;
	}
	want = ((uint64_t)m24 << first) & seg_mask(lo.nseg);
	if (want == 0u) {
		/* Names no segment of the object: empty, as RESEND (12.3.3). */
		return RADIANT_SEC_PROV_LOBJ_MALFORMED;
	}
	/* An exact repeat is the same transfer id and payload (a lost ACK), as
	 * RESEND's (12.3.3): the same payload under a new transfer id is a new
	 * request. */
	key[0] = transfer_id;
	memcpy(key + 1, payload, 5u);
	if (lo.have_last && memcmp(lo.last_req, key, sizeof(key)) == 0) {
		return RADIANT_SEC_PROV_LOBJ_REPEAT;
	}
	if (lo.requests >= RESEND_CAP) {
		return RADIANT_SEC_PROV_LOBJ_CAPPED;
	}
	lo.requests++;
	lo.have_last = true;
	memcpy(lo.last_req, key, sizeof(key));
	/* Segments still in the first pass go out anyway (12.3.5's rule). */
	lo.repair |= want & ~lo.first_pass;
	lo.peeked = false;
	return RADIANT_SEC_PROV_LOBJ_OK;
}

bool radiant_sec_prov_lobj_live(uint32_t now_ms)
{
	expire(now_ms);
	return lo.live;
}

bool radiant_sec_prov_lobj_chan(struct radiant_sec_prov_lobj_chan *out)
{
	if (!lo.live || out == NULL) {
		return false;
	}
	*out = lo.chan;
	return true;
}

size_t radiant_sec_prov_lobj_peek(uint32_t now_ms, uint8_t *out, size_t cap)
{
	int8_t seg;
	uint16_t n;
	size_t total;

	expire(now_ms);
	lo.peeked = false;
	if (!lo.live || out == NULL || cap < RADIANT_SEC_PROV_LOBJ_BURST_MAX) {
		return 0u;
	}
	seg = lowest((lo.first_pass != 0u) ? lo.first_pass : lo.repair);
	if (seg < 0) {
		return 0u;
	}
	n = seg_len((uint8_t)seg);
	/* Packet 0: kind | toggle | reserved, segment, object length,
	 * segment length, reserved (12.3.16). */
	memset(out, 0, RADIANT_SEC_PROV_LOBJ_HDR_BYTES);
	out[0] = (uint8_t)((lo.kind << 6) | (lo.toggle << 5));
	out[1] = (uint8_t)seg;
	out[2] = (uint8_t)lo.len;
	out[3] = (uint8_t)(lo.len >> 8);
	out[4] = (uint8_t)n;
	out[5] = (uint8_t)(n >> 8);
	memcpy(out + RADIANT_SEC_PROV_LOBJ_HDR_BYTES,
	       lo.buf + (size_t)seg * RADIANT_SEC_PROV_LOBJ_SEG_BYTES, n);
	total = RADIANT_SEC_PROV_LOBJ_HDR_BYTES + (((size_t)n + 7u) & ~(size_t)7u);
	memset(out + RADIANT_SEC_PROV_LOBJ_HDR_BYTES + n, 0,
	       total - RADIANT_SEC_PROV_LOBJ_HDR_BYTES - n);
	lo.peeked = true;
	lo.peek_seg = (uint8_t)seg;
	return total;
}

void radiant_sec_prov_lobj_commit(uint32_t now_ms)
{
	uint64_t bit;

	if (!lo.live || !lo.peeked) {
		return;
	}
	bit = UINT64_C(1) << lo.peek_seg;
	if ((lo.first_pass & bit) != 0u) {
		lo.first_pass &= ~bit;
	} else {
		lo.repair &= ~bit;
	}
	lo.peeked = false;
	lo.emitted = true;
	lo.last_ms = now_ms;
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ */
