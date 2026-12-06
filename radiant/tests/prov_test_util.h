/* SPDX-License-Identifier: Apache-2.0 */
/*
 * prov_test_util.h - helpers shared by the provenance suites: request frames
 * in, provenance pages out, objects reassembled, a verifier's view of the
 * carriage (docs/radiant-provenance-spec.md 12.3.2-12.3.5), written from the spec
 * text and not from src/radiant_sec_provenance.c.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12.3.
 */

#ifndef PROV_TEST_UTIL_H_
#define PROV_TEST_UTIL_H_

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>

#include <radiant/radiant_node_nvm.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_sec_provenance.h>

#include "fake_nvm.h"

#define PT_CH 3u

/* One request frame (12.3.2). */
static inline void pt_frame(uint8_t f[8], uint8_t idx, uint8_t count, uint8_t op,
			    uint8_t tid, const uint8_t payload[5])
{
	f[0] = 0xF6u;
	f[1] = (uint8_t)((idx << 4) | ((count - 1u) & 0x0Fu));
	f[2] = (uint8_t)((op << 4) | (tid & 0x0Fu));
	if (payload != NULL) {
		memcpy(f + 3, payload, 5u);
	} else {
		memset(f + 3, 0, 5u);
	}
}

static inline bool pt_send(const uint8_t f[8])
{
	return radiant_node_provenance_intercept(PT_CH, f, 8u);
}

/* Send frames `first`..`last` of a multi-frame request whose concatenated
 * payload is `payload` (count * 5 bytes). */
static inline void pt_send_range(uint8_t op, uint8_t tid, uint8_t count,
				 const uint8_t *payload, uint8_t first, uint8_t last)
{
	uint8_t f[8];

	for (uint8_t i = first; i <= last; i++) {
		pt_frame(f, i, count, op, tid, payload + 5u * i);
		(void)pt_send(f);
	}
}

static inline void pt_get_statement(uint8_t tid, const uint8_t nonce[16])
{
	uint8_t pl[20] = {0};

	memcpy(pl + 4, nonce, 16u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, tid, 4u, pl, 0u, 3u);
}

static inline void pt_open(uint8_t tid, const uint8_t xy[64], uint8_t t,
			   const uint8_t ctx[15])
{
	uint8_t pl[80];

	memcpy(pl, xy, 64u);
	pl[64] = t;
	memcpy(pl + 65, ctx, 15u);
	pt_send_range(RADIANT_SEC_PROV_OP_OPEN_SESSION, tid, 16u, pl, 0u, 15u);
}

/* Up to `max` pages out (peek then commit), into `out` (8 bytes each). */
static inline uint32_t pt_drain(uint8_t (*out)[8], uint32_t max)
{
	uint32_t n = 0u;
	uint8_t page[8];

	while (n < max && radiant_node_provenance_tx_peek(page)) {
		radiant_node_provenance_tx_commit();
		if (out != NULL) {
			memcpy(out[n], page, 8u);
		}
		n++;
	}
	return n;
}

/* A verifier's reassembly of one object from response frames (12.3.5). */
struct pt_obj {
	uint8_t  kind;
	uint8_t  toggle;
	uint8_t  len;
	uint8_t  subtype;
	uint32_t got;     /* frames received, by index */
	uint8_t  nframes;
	uint8_t  b[192];
};

static inline void pt_obj_init(struct pt_obj *o, uint8_t kind)
{
	memset(o, 0, sizeof(*o));
	o->kind = kind;
	o->nframes = 0u;
}

/* Feed one page; true when it belonged to the object. */
static inline bool pt_obj_feed(struct pt_obj *o, const uint8_t p[8])
{
	uint8_t idx;

	if (p[0] != 0xF6u || (p[1] >> 6) != o->kind) {
		return false;
	}
	idx = p[1] & 0x1Fu;
	o->toggle = (p[1] >> 5) & 1u;
	if (idx == 0u) {
		o->len = p[2];
		o->subtype = p[3];
		memcpy(o->b, p + 4, 4u);
		o->nframes = (uint8_t)(1u + ((uint32_t)o->len - 4u + 5u) / 6u);
	} else {
		memcpy(o->b + 4u + 6u * (idx - 1u), p + 2, 6u);
	}
	o->got |= 1u << idx;
	return true;
}

static inline bool pt_obj_done(const struct pt_obj *o)
{
	return o->nframes != 0u && o->got == ((1u << o->nframes) - 1u);
}

/* A status frame among `pages`: true and its fields when found. */
static inline bool pt_find_status(uint8_t (*pages)[8], uint32_t n, uint8_t *st,
				  uint8_t *req, uint8_t *detail)
{
	for (uint32_t i = 0u; i < n; i++) {
		if (pages[i][0] == 0xF6u && (pages[i][1] >> 6) == RADIANT_SEC_PROV_KIND_STATUS) {
			*st = pages[i][2];
			*req = pages[i][3];
			*detail = pages[i][4];
			return true;
		}
	}
	return false;
}

/* A well-formed certificate for `pub_c` (12.1.3), issuer signature zero
 * (the device never checks it). */
static inline void pt_cert(uint8_t cert[120], const uint8_t pub_c[33], uint8_t permitted,
			   uint8_t equipment)
{
	memset(cert, 0, 120u);
	cert[0] = 0x01u;
	cert[1] = 0x00u;
	memset(cert + 2, 0x11u, 8u);
	cert[10] = 255u;
	cert[12] = 1u;
	cert[14] = 1u;
	cert[15] = permitted;
	cert[16] = 0x78u;
	cert[17] = 0x56u;
	cert[20] = 0x10u;
	cert[22] = equipment;
	memcpy(cert + 23, pub_c, 33u);
	memset(cert + 56, 0x5Au, 64u);
}

#endif /* PROV_TEST_UTIL_H_ */
