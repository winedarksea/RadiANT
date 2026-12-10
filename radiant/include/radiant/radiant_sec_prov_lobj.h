/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec_prov_lobj.h - provenance large-object carriage: one object of
 * more than 190 bytes, cut into segments of at most 256 bytes, a segment
 * bitmap that drives repair, the descriptor the page carriage announces it
 * with, and the bursts that carry each segment on a transfer channel.
 *
 * Provenance: docs/radiant-provenance-spec.md 12.3.16; docs/decisions.md#adr-0030.
 *
 * CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ (default n). No suite 1 object uses
 * this; only an experimental suite in a test image does. Carriage only: what
 * is signed does not depend on it.
 *
 * Like the core, no clock, thread or lock of its own: every instant is an
 * argument, and the core's caller serialises every call (api_lock).
 */

#ifndef RADIANT_SEC_PROV_LOBJ_H_
#define RADIANT_SEC_PROV_LOBJ_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_SEC_PROV_LOBJ_SEG_BYTES   256u
#define RADIANT_SEC_PROV_LOBJ_MAX_SEGS    64u   /* 16 384 bytes */
#define RADIANT_SEC_PROV_LOBJ_DESC_BYTES  12u
#define RADIANT_SEC_PROV_LOBJ_HDR_BYTES   8u    /* burst packet 0 */
/* One segment's burst: the header packet, then the segment padded to 8. */
#define RADIANT_SEC_PROV_LOBJ_BURST_MAX \
	(RADIANT_SEC_PROV_LOBJ_HDR_BYTES + RADIANT_SEC_PROV_LOBJ_SEG_BYTES)
/* The descriptor's subtype flag in the object header (12.3.16). */
#define RADIANT_SEC_PROV_LOBJ_DESC_FLAG   0x80u

/* GET_SEGMENTS answers (12.3.3 op 6). */
#define RADIANT_SEC_PROV_LOBJ_OK        0
#define RADIANT_SEC_PROV_LOBJ_MALFORMED 1   /* NOT_SUPPORTED detail 1 */
#define RADIANT_SEC_PROV_LOBJ_NOT_HELD  2   /* NOT_SUPPORTED detail 2 */
#define RADIANT_SEC_PROV_LOBJ_CAPPED    3   /* RATE_LIMITED 255 */
#define RADIANT_SEC_PROV_LOBJ_REPEAT    4   /* an exact repeat: nothing */

/* The transfer channel the descriptor announces (12.3.16). */
struct radiant_sec_prov_lobj_chan {
	uint8_t  rf;        /* 2400 + rf MHz */
	uint16_t period;    /* 1/32768 s */
	uint8_t  channel_id[4]; /* devnum u16 LE || devtype || txtype */
};

/*
 * Start carrying `data` (`len` bytes, 191..CONFIG_..._LARGE_OBJ_MAX_BYTES)
 * as object `kind`/`subtype` with transfer toggle `toggle`; drops any object
 * held before. Fills `desc` with the 12-byte descriptor. RADIANT_SEC_OK, or
 * RADIANT_SEC_EINVAL for a length out of range or a reserved subtype bit.
 */
int radiant_sec_prov_lobj_start(uint32_t now_ms, uint8_t kind, uint8_t subtype,
				uint8_t toggle, const uint8_t *data, uint16_t len,
				const struct radiant_sec_prov_lobj_chan *chan,
				uint8_t desc[RADIANT_SEC_PROV_LOBJ_DESC_BYTES]);

/* A GET_SEGMENTS payload (5 bytes, 12.3.3) under request transfer id
 * `transfer_id` (0..15); an exact repeat is the same transfer id and payload.
 * One of the answers above. */
int radiant_sec_prov_lobj_request(uint32_t now_ms, uint8_t transfer_id,
				  const uint8_t payload[5]);

/* Is an object held (the transfer channel should be open)? Ends the hold
 * first when it has expired (30 s after the last burst, 5 min cap). */
bool radiant_sec_prov_lobj_live(uint32_t now_ms);

/* The transfer channel of the held object; false when none is held. */
bool radiant_sec_prov_lobj_chan(struct radiant_sec_prov_lobj_chan *out);

/*
 * The next segment's burst, without consuming it: its bytes into `out`
 * (`cap` >= RADIANT_SEC_PROV_LOBJ_BURST_MAX) and its length (a multiple of
 * 8). Segments go in index order, the first pass before repairs. 0 when none
 * is waiting. Idempotent until radiant_sec_prov_lobj_commit().
 */
size_t radiant_sec_prov_lobj_peek(uint32_t now_ms, uint8_t *out, size_t cap);

/* The burst last peeked went out whole. */
void radiant_sec_prov_lobj_commit(uint32_t now_ms);

/* Drop the held object (a reset, a pre-emption). */
void radiant_sec_prov_lobj_drop(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_SEC_PROV_LOBJ_H_ */
