/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_auth.c - the keys and tags of the Equipment Component Service.
 * See radiant_act_auth.h for the constructions.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md
 * sections 10 and 28); the reference is tools/ant_component.py and
 * tools/ant_section28.py, the byte truth tests/vectors/ecomp/common.json.
 *
 * Every primitive is radiant_sec's: radiant_sec_cmac(), radiant_sec_kdf(),
 * radiant_sec_ctr_xor(), radiant_sec_nonce_block() and radiant_sec_x25519().
 * No kernel call.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_profile_actuator.h>
#include <radiant/radiant_sec.h>

#include "radiant_act_sec_lock.h"

static const uint8_t zero16[16];

static int cmac_raw(const uint8_t key[16], const uint8_t *msg, size_t len,
		    uint8_t tag[16])
{
	struct radiant_sec_key k;
	int rc = radiant_sec_key_import(&k, key, 128);

	if (rc != RADIANT_SEC_OK) {
		return -EIO;
	}
	rc = radiant_sec_cmac(&k, msg, len, tag);
	radiant_sec_key_destroy(&k);
	return rc == RADIANT_SEC_OK ? 0 : -EIO;
}

static int kdf_raw(const uint8_t root[16], const char *label, uint32_t epoch,
		   uint16_t devnum, struct radiant_sec_key *out)
{
	struct radiant_sec_key k;
	int rc = radiant_sec_key_import(&k, root, 128);

	if (rc != RADIANT_SEC_OK) {
		return -EIO;
	}
	rc = radiant_sec_kdf(&k, label, epoch, devnum, out);
	radiant_sec_key_destroy(&k);
	return rc == RADIANT_SEC_OK ? 0 : -EIO;
}

int radiant_act_k_open(uint8_t out[16])
{
	static const char label[16] = {'R', 'A', 'D', 'I', 'A', 'N', 'T', '-',
				       'a', 'c', 't', '-', 'o', 'p', 'e', 'n'};

	return cmac_raw(zero16, (const uint8_t *)label, sizeof(label), out);
}

int radiant_act_key_id(const uint8_t k_slot[16], uint32_t *id)
{
	uint8_t tag[16];
	int rc = cmac_raw(k_slot, (const uint8_t *)"id", 2, tag);

	if (rc == 0) {
		*id = (uint32_t)radiant_act_get_le(tag, 4);
	}
	return rc;
}

int radiant_act_k_sess(const uint8_t k_slot[16], uint32_t session_id,
		       uint16_t devnum, struct radiant_sec_key *out)
{
	return kdf_raw(k_slot, RADIANT_SEC_LABEL_ACT, session_id, devnum, out);
}

void radiant_act_b0(uint8_t out[16], uint8_t direction,
		    const struct radiant_act_peer *peer, uint32_t counter,
		    uint16_t age)
{
	out[0] = RADIANT_SEC_DOM_ACT;
	out[1] = direction;
	out[2] = peer->device_type;
	radiant_act_put_le(&out[3], peer->devnum, 2);
	radiant_act_put_le(&out[5], peer->session_id, 4);
	out[9] = peer->slot;
	radiant_act_put_le(&out[10], counter, 4);
	radiant_act_put_le(&out[14], age, 2);
}

int radiant_act_tag(const struct radiant_sec_key *k_sess, uint8_t direction,
		    const struct radiant_act_peer *peer, uint32_t counter,
		    uint16_t age, const uint8_t *msg, size_t len,
		    uint8_t *out, size_t out_len)
{
	struct radiant_sec_cmac_ctx c;
	uint8_t b0[16];
	uint8_t tag[16];

	if (k_sess == NULL || peer == NULL || out == NULL || out_len > 16u) {
		return -EINVAL;
	}
	radiant_act_b0(b0, direction, peer, counter, age);
	if (radiant_sec_cmac_init(&c, k_sess) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_update(&c, b0, sizeof(b0)) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_update(&c, msg, len) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_final(&c, tag) != RADIANT_SEC_OK) {
		return -EIO;
	}
	memcpy(out, tag, out_len);
	radiant_sec_wipe(tag, sizeof(tag));
	return 0;
}

static void burst_peer(const struct radiant_act_peer *peer,
		       const uint8_t burst[24], struct radiant_act_peer *p,
		       uint32_t *counter)
{
	*p = *peer;
	p->slot = burst[1] & 0x0Fu;
	*counter = (uint32_t)radiant_act_get_le(&burst[3], 4);
}

int radiant_act_burst_seal(const struct radiant_sec_key *k_sess,
			   const struct radiant_act_peer *peer,
			   uint8_t burst[24])
{
	struct radiant_act_peer p;
	uint32_t counter;

	burst_peer(peer, burst, &p, &counter);
	return radiant_act_tag(k_sess, RADIANT_ACT_DIR_TO_COMPONENT, &p,
			       counter, burst[7], burst, 16, &burst[16], 8);
}

bool radiant_act_burst_verify(const struct radiant_sec_key *k_sess,
			      const struct radiant_act_peer *peer,
			      const uint8_t burst[24])
{
	struct radiant_act_peer p;
	uint32_t counter;
	uint8_t want[8];

	burst_peer(peer, burst, &p, &counter);
	if (radiant_act_tag(k_sess, RADIANT_ACT_DIR_TO_COMPONENT, &p, counter,
			    burst[7], burst, 16, want, 8) != 0) {
		return false;
	}
	return radiant_sec_ct_equal(want, &burst[16], 8);
}

int radiant_act_tagged_page(const struct radiant_sec_key *k_sess,
			    const struct radiant_act_peer *peer,
			    uint32_t counter, const uint8_t page[8],
			    uint8_t out[16])
{
	memmove(out, page, 8);
	return radiant_act_tag(k_sess, RADIANT_ACT_DIR_TO_CONTROLLER, peer,
			       counter, 0, out, 8, &out[8], 8);
}

bool radiant_act_tagged_page_verify(const struct radiant_sec_key *k_sess,
				    const struct radiant_act_peer *peer,
				    uint32_t counter, const uint8_t data[16])
{
	uint8_t want[8];

	if (radiant_act_tag(k_sess, RADIANT_ACT_DIR_TO_CONTROLLER, peer, counter,
			    0, data, 8, want, 8) != 0) {
		return false;
	}
	return radiant_sec_ct_equal(want, &data[8], 8);
}

int radiant_act_ri_seal(const struct radiant_sec_key *k_sess,
			const struct radiant_act_peer *peer, uint32_t counter,
			uint8_t frame[8])
{
	uint16_t age = (uint16_t)(frame[3] >> 4);

	return radiant_act_tag(k_sess, RADIANT_ACT_DIR_TO_COMPONENT, peer,
			       counter, age, frame, 4, &frame[4], 4);
}

bool radiant_act_ri_verify(const struct radiant_sec_key *k_sess,
			   const struct radiant_act_peer *peer,
			   uint32_t counter, const uint8_t frame[8])
{
	uint8_t want[4];
	uint16_t age = (uint16_t)(frame[3] >> 4);

	if ((counter & 0xFFFu) != (radiant_act_get_le(&frame[2], 2) & 0xFFFu)) {
		return false;
	}
	if (radiant_act_tag(k_sess, RADIANT_ACT_DIR_TO_COMPONENT, peer, counter,
			    age, frame, 4, want, 4) != 0) {
		return false;
	}
	return radiant_sec_ct_equal(want, &frame[4], 4);
}

/* ── Pairing ────────────────────────────────────────────────────────────── */

int radiant_act_key_set(const uint8_t pub[32], uint8_t set[36])
{
	uint8_t tag[16];
	int rc;

	memmove(set, pub, 32);
	rc = cmac_raw(zero16, set, 32, tag);
	if (rc == 0) {
		memcpy(&set[32], tag, 4);
	}
	return rc;
}

bool radiant_act_key_set_ok(const uint8_t set[36])
{
	uint8_t tag[16];

	if (cmac_raw(zero16, set, 32, tag) != 0) {
		return false;
	}
	return radiant_sec_ct_equal(tag, &set[32], 4);
}

int radiant_act_k_slot_from_dh(const uint8_t shared[32],
			       const uint8_t pub_a[32],
			       const uint8_t pub_b[32], uint8_t out[16])
{
	static const char label[17] = "RADIANT-act-slot"; /* with its NUL */
	struct radiant_sec_cmac_ctx c;
	struct radiant_sec_key prk;
	const uint8_t *lo = pub_a;
	const uint8_t *hi = pub_b;
	uint8_t prk_raw[16];
	int rc;

	if (memcmp(pub_a, pub_b, 32) > 0) {
		lo = pub_b;
		hi = pub_a;
	}
	rc = cmac_raw(zero16, shared, 32, prk_raw);
	if (rc != 0) {
		return rc;
	}
	if (radiant_sec_key_import(&prk, prk_raw, 128) != RADIANT_SEC_OK) {
		radiant_sec_wipe(prk_raw, sizeof(prk_raw));
		return -EIO;
	}
	radiant_sec_wipe(prk_raw, sizeof(prk_raw));
	if (radiant_sec_cmac_init(&c, &prk) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_update(&c, (const uint8_t *)label,
				    sizeof(label)) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_update(&c, lo, 32) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_update(&c, hi, 32) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_final(&c, out) != RADIANT_SEC_OK) {
		rc = -EIO;
	}
	radiant_sec_key_destroy(&prk);
	return rc;
}

#if defined(CONFIG_RADIANT_SEC_X25519)
int radiant_act_public_key(const uint8_t scalar[32], uint8_t pub[32])
{
	return radiant_sec_x25519(pub, scalar, radiant_sec_x25519_basepoint) ==
			       RADIANT_SEC_OK
		       ? 0
		       : -EIO;
}

int radiant_act_k_slot_exchange(const uint8_t scalar[32],
				const uint8_t *own_pub,
				const uint8_t peer_pub[32], uint8_t out[16])
{
	uint8_t shared[32];
	uint8_t pub[32];
	int rc;

	if (radiant_sec_x25519(shared, scalar, peer_pub) != RADIANT_SEC_OK) {
		return -EIO;
	}
	if (radiant_sec_x25519_is_degenerate(shared)) {
		radiant_sec_wipe(shared, sizeof(shared));
		return -EINVAL;
	}
	if (own_pub == NULL) {
		rc = radiant_act_public_key(scalar, pub);
		if (rc != 0) {
			radiant_sec_wipe(shared, sizeof(shared));
			return rc;
		}
		own_pub = pub;
	}
	rc = radiant_act_k_slot_from_dh(shared, own_pub, peer_pub, out);
	radiant_sec_wipe(shared, sizeof(shared));
	return rc;
}
#endif

/* ── The broadcast root (28.2.4) ────────────────────────────────────────── */

static int wrap_mac(const struct radiant_sec_key *k_mac, const uint8_t n[16],
		    const uint8_t ct[16], const uint8_t tail[5],
		    const struct radiant_act_root_bind *bind, uint8_t mac[8])
{
	struct radiant_sec_cmac_ctx c;
	uint8_t bound[9];
	uint8_t tag[16];

	radiant_act_put_le(&bound[0], bind->session_id, 4);
	radiant_act_put_le(&bound[4], bind->counter, 4);
	bound[8] = bind->slot;
	if (radiant_sec_cmac_init(&c, k_mac) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_update(&c, n, 16) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_update(&c, ct, 16) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_update(&c, tail, 5) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_update(&c, bound, 9) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_final(&c, tag) != RADIANT_SEC_OK) {
		return -EIO;
	}
	memcpy(mac, tag, 8);
	return 0;
}

static int wrap_keys(const uint8_t k_slot[16], uint32_t generation,
		     uint16_t devnum, struct radiant_sec_key *k_wrap,
		     struct radiant_sec_key *k_mac)
{
	memset(k_wrap, 0, sizeof(*k_wrap));
	memset(k_mac, 0, sizeof(*k_mac));
	if (kdf_raw(k_slot, RADIANT_SEC_LABEL_ACT_BKW, generation, devnum,
		    k_wrap) != 0 ||
	    kdf_raw(k_slot, RADIANT_SEC_LABEL_ACT_BKM, generation, devnum,
		    k_mac) != 0) {
		/* the one made before the failure does not outlive it */
		radiant_sec_key_destroy(k_wrap);
		radiant_sec_key_destroy(k_mac);
		return -EIO;
	}
	return 0;
}

int radiant_act_root_wrap(const uint8_t k_slot[16], uint32_t generation,
			  uint16_t base_devnum, const uint8_t k_bcast[16],
			  uint8_t w, const struct radiant_act_root_bind *bind,
			  uint8_t out[30])
{
	struct radiant_sec_key k_wrap, k_mac;
	uint8_t n[16];
	int rc;

	rc = wrap_keys(k_slot, generation, base_devnum, &k_wrap, &k_mac);
	if (rc != 0) {
		return rc;
	}
	radiant_sec_nonce_block(n, 0, base_devnum, 0, RADIANT_SEC_DOM_ENROL_WRAP);
	memcpy(out, k_bcast, 16);
	if (radiant_sec_ctr_xor(&k_wrap, n, out, 16) != RADIANT_SEC_OK) {
		rc = -EIO;
	} else {
		radiant_act_put_le(&out[24], generation, 4);
		out[28] = w;
		out[29] = 0xFFu;
		rc = wrap_mac(&k_mac, n, out, &out[24], bind, &out[16]);
	}
	radiant_sec_key_destroy(&k_wrap);
	radiant_sec_key_destroy(&k_mac);
	return rc;
}

int radiant_act_root_unwrap(const uint8_t k_slot[16], uint16_t base_devnum,
			    const uint8_t set[30],
			    const struct radiant_act_root_bind *bind,
			    uint8_t k_bcast[16], uint32_t *generation,
			    uint8_t *w)
{
	struct radiant_sec_key k_wrap, k_mac;
	uint8_t n[16];
	uint8_t mac[8];
	uint32_t g;
	int rc;

	if (set[29] != 0xFFu) {
		return -EBADMSG;
	}
	g = (uint32_t)radiant_act_get_le(&set[24], 4);
	rc = wrap_keys(k_slot, g, base_devnum, &k_wrap, &k_mac);
	if (rc != 0) {
		return rc;
	}
	radiant_sec_nonce_block(n, 0, base_devnum, 0, RADIANT_SEC_DOM_ENROL_WRAP);
	rc = wrap_mac(&k_mac, n, set, &set[24], bind, mac);
	if (rc == 0 && (!radiant_sec_ct_equal(mac, &set[16], 8) ||
			(set[28] != 2u && set[28] != 4u && set[28] != 8u))) {
		rc = -EBADMSG;
	}
	if (rc == 0) {
		memcpy(k_bcast, set, 16);
		if (radiant_sec_ctr_xor(&k_wrap, n, k_bcast, 16) != RADIANT_SEC_OK) {
			rc = -EIO;
		} else {
			*generation = g;
			*w = set[28];
		}
	}
	radiant_sec_key_destroy(&k_wrap);
	radiant_sec_key_destroy(&k_mac);
	return rc;
}

int radiant_act_k_p1(const uint8_t k_bcast[16], uint16_t epoch,
		     uint16_t base_devnum, struct radiant_sec_key *out)
{
	return kdf_raw(k_bcast, RADIANT_SEC_LABEL_ACT_PG1, epoch, base_devnum, out);
}

int radiant_act_xauth_tag(const struct radiant_sec_key *k_p1, uint16_t devnum,
			  uint32_t window_start, const uint8_t (*pages)[8],
			  uint8_t count, uint8_t *out)
{
	struct radiant_sec_cmac_ctx c;
	uint8_t n[16];
	uint8_t tag[16];

	if (count == 0u || count > 8u || window_start >= (1u << 24)) {
		return -EINVAL;
	}
	radiant_sec_nonce_block(n, window_start >> 16, devnum,
				(uint16_t)(window_start & 0xFFFFu),
				RADIANT_SEC_DOM_SPREAD_MAC);
	if (radiant_sec_cmac_init(&c, k_p1) != RADIANT_SEC_OK ||
	    radiant_sec_cmac_update(&c, n, 16) != RADIANT_SEC_OK) {
		return -EIO;
	}
	for (uint8_t i = 0; i < count; i++) {
		if (radiant_sec_cmac_update(&c, pages[i], 7) != RADIANT_SEC_OK) {
			return -EIO;
		}
	}
	if (radiant_sec_cmac_final(&c, tag) != RADIANT_SEC_OK) {
		return -EIO;
	}
	memcpy(out, tag, count);
	return 0;
}

/* ── The rate cap ───────────────────────────────────────────────────────── */

void radiant_act_rate_reset(struct radiant_act_rate *r)
{
	r->head = 0u;
	r->n = 0u;
	r->capped = 0u;
}

bool radiant_act_rate_ok(struct radiant_act_rate *r, uint32_t now_ms)
{
	/* Drop the times a second or more old, oldest first. */
	while (r->n != 0u &&
	       (uint32_t)(now_ms - r->t[r->head]) >= 1000u) {
		r->head = (uint16_t)((r->head + 1u) % RADIANT_ACT_RATE_CAP);
		r->n--;
	}
	if (r->n >= RADIANT_ACT_RATE_CAP) {
		/* 20.2: saturating at 0xFC (the reference model's 0xFF would
		 * read as the slot row's "not applicable"). */
		if (r->capped < 0xFCu) {
			r->capped++;
		}
		return false;
	}
	r->t[(r->head + r->n) % RADIANT_ACT_RATE_CAP] = now_ms;
	r->n++;
	return true;
}

/* ── The retained block ─────────────────────────────────────────────────── */

#define RETAINED_MAGIC 0x41435452u /* "RTCA" */

/* CRC-32 (IEEE, reflected), bitwise: the block is a few dozen bytes. An
 * integrity check against a torn or decayed block, not a MAC: retained RAM is
 * inside the device. */
static uint32_t crc32_ieee(const uint8_t *p, size_t n)
{
	uint32_t crc = 0xFFFFFFFFu;

	while (n-- != 0u) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
		}
	}
	return ~crc;
}

void radiant_act_retained_seal(struct radiant_act_retained *r)
{
	r->magic = RETAINED_MAGIC;
	r->check = crc32_ieee((const uint8_t *)r,
			      offsetof(struct radiant_act_retained, check));
}

bool radiant_act_retained_ok(const struct radiant_act_retained *r)
{
	return r->magic == RETAINED_MAGIC &&
	       r->check == crc32_ieee((const uint8_t *)r,
				      offsetof(struct radiant_act_retained, check));
}

void radiant_act_retained_clear(struct radiant_act_retained *r)
{
	memset(r, 0, sizeof(*r));
}
