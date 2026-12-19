/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_auth.h - the keys and tags of the Equipment Component Service
 * on RadiANT (docs/radiant-actuator.md sections 10.1, 14.1-14.4 and 28).
 *
 * Provenance: this project's own specification. Every construction is the
 * existing radiant_sec primitives (AES-128 CMAC, AES-CTR and the SP 800-108
 * KDF radiant_sec_kdf()) and, for the pairing exchange, radiant_sec_x25519();
 * no new cryptography. The reference is tools/ant_component.py and
 * tools/ant_section28.py; the byte truth tests/vectors/ecomp/common.json.
 *
 * - K_open, the key id, K_sess = radiant_sec_kdf(K_slot, "act", session id,
 *   device number), the B0 block (domain RADIANT_SEC_DOM_ACT), and the three
 *   tags: the 64-bit command tag (page 32), the 64-bit response tag (any page
 *   in its tagged 2-packet form) and the 32-bit `ri` tag (page 35).
 * - K_slot from the window's X25519 exchange (28.1.6) and the 36-byte key set
 *   of pages 60 and 61 (28.1.4).
 * - The broadcast root set (28.2.4: wrap and unwrap), K_p1 and the page 1
 *   X_AUTH window tag (28.2.6).
 * - The verification rate cap (10.1: 200 a second, no lockout) and the
 *   retained-RAM block (section 6: the session id and the last counters,
 *   kept or lost as one, with a check value).
 *
 * Kernel-free: no clock (callers pass milliseconds), no allocation. Not
 * re-entrant: radiant_sec's software CMAC shares one key schedule, so callers
 * hold whatever lock their port uses for radiant_sec.
 */
#ifndef RADIANT_ACT_AUTH_H_
#define RADIANT_ACT_AUTH_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_sec.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_ACT_DIR_TO_COMPONENT  0u
#define RADIANT_ACT_DIR_TO_CONTROLLER 1u

#define RADIANT_ACT_KEY_BYTES   16u
#define RADIANT_ACT_TAG_BYTES   8u
#define RADIANT_ACT_RI_TAG_BYTES 4u

/* Everything B0 binds besides the direction, the counter and the age. */
struct radiant_act_peer {
	uint8_t device_type;   /* the component's */
	uint16_t devnum;       /* the component's (its base device number) */
	uint32_t session_id;
	uint8_t slot;
};

/* K_open = CMAC(0^128, "RADIANT-act-open") (14.2). */
int radiant_act_k_open(uint8_t out[16]);

/* The key id: bytes 0-3 of CMAC(K_slot, "id") as a uint32 LE (14.2). */
int radiant_act_key_id(const uint8_t k_slot[16], uint32_t *id);

/* K_sess = radiant_sec_kdf(K_slot, "act", session_id, devnum) (14.2). */
int radiant_act_k_sess(const uint8_t k_slot[16], uint32_t session_id,
		       uint16_t devnum, struct radiant_sec_key *out);

/* The 16-byte B0 block (10.1). */
void radiant_act_b0(uint8_t out[16], uint8_t direction,
		    const struct radiant_act_peer *peer, uint32_t counter,
		    uint16_t age);

/* bytes 0..out_len-1 of CMAC(K_sess, B0 || msg). */
int radiant_act_tag(const struct radiant_sec_key *k_sess, uint8_t direction,
		    const struct radiant_act_peer *peer, uint32_t counter,
		    uint16_t age, const uint8_t *msg, size_t len,
		    uint8_t *out, size_t out_len);

/* Page 32: write the tag of burst[0..15] into burst[16..23]; the slot, the
 * counter and the age come from the burst. `peer->slot` is ignored. */
int radiant_act_burst_seal(const struct radiant_sec_key *k_sess,
			   const struct radiant_act_peer *peer,
			   uint8_t burst[24]);
/* True when burst[16..23] is the tag of burst[0..15] (constant time). */
bool radiant_act_burst_verify(const struct radiant_sec_key *k_sess,
			      const struct radiant_act_peer *peer,
			      const uint8_t burst[24]);

/* A tagged page (14.3): out[0..7] the page, out[8..15] its tag, direction 1,
 * the procedure's full counter, age 0. */
int radiant_act_tagged_page(const struct radiant_sec_key *k_sess,
			    const struct radiant_act_peer *peer,
			    uint32_t counter, const uint8_t page[8],
			    uint8_t out[16]);
bool radiant_act_tagged_page_verify(const struct radiant_sec_key *k_sess,
				    const struct radiant_act_peer *peer,
				    uint32_t counter, const uint8_t data[16]);

/* Page 35 (14.4): out[4..7] the tag of head[0..3] under the full counter and
 * the age code as the age field. */
int radiant_act_ri_seal(const struct radiant_sec_key *k_sess,
			const struct radiant_act_peer *peer, uint32_t counter,
			uint8_t frame[8]);
bool radiant_act_ri_verify(const struct radiant_sec_key *k_sess,
			   const struct radiant_act_peer *peer,
			   uint32_t counter, const uint8_t frame[8]);

/* ── Pairing (28.1) ─────────────────────────────────────────────────────── */

/* The 36-byte key set: the X25519 public key, then bytes 0-3 of
 * CMAC(0^128, public key). */
int radiant_act_key_set(const uint8_t pub[32], uint8_t set[36]);
bool radiant_act_key_set_ok(const uint8_t set[36]);

/* K_slot = CMAC_PRK("RADIANT-act-slot\0" || PK_lo || PK_hi), PRK =
 * CMAC(0^128, DH), the keys ordered by unsigned byte-wise comparison as
 * over-air enrolment orders them (10.1). */
int radiant_act_k_slot_from_dh(const uint8_t shared[32],
			       const uint8_t pub_a[32],
			       const uint8_t pub_b[32], uint8_t out[16]);

/* RADIANT_ACT_PAIRING selects the X25519 primitive, and the pairing code
 * (here, the core's window, the controller's pairer, apps/remote and
 * apps/dongle_thread) is guarded by it: a pairing build without it would
 * compile the pairing out and still link (owner ruling 2026-12-19, the
 * RADIANT_SEC split). */
#if defined(CONFIG_RADIANT_ACT_PAIRING) && !defined(CONFIG_RADIANT_SEC_X25519)
#error "CONFIG_RADIANT_ACT_PAIRING without CONFIG_RADIANT_SEC_X25519: the pairing would compile out"
#endif

#if defined(CONFIG_RADIANT_SEC_X25519)
/* One side of the exchange: X25519(scalar, peer), refusing an all-zero DH
 * output (-EINVAL, a small-order key, 28.1.6), then K_slot. `own_pub` may be
 * NULL (computed from the scalar). */
int radiant_act_k_slot_exchange(const uint8_t scalar[32],
				const uint8_t *own_pub,
				const uint8_t peer_pub[32], uint8_t out[16]);
int radiant_act_public_key(const uint8_t scalar[32], uint8_t pub[32]);
#endif

/* ── The broadcast root and page 1 X_AUTH (28.2) ────────────────────────── */

/* What the root set's MAC binds that is not on the air: the Request Control
 * it answers. */
struct radiant_act_root_bind {
	uint32_t session_id;
	uint32_t counter;
	uint8_t slot;
};

/* The 30-byte root set: ct (16) || mac (8) || G (4 LE) || W || 0xFF. */
int radiant_act_root_wrap(const uint8_t k_slot[16], uint32_t generation,
			  uint16_t base_devnum, const uint8_t k_bcast[16],
			  uint8_t w, const struct radiant_act_root_bind *bind,
			  uint8_t out[30]);
/* 0 and the root, G and W when the MAC verifies and W is 2, 4 or 8;
 * -EBADMSG otherwise. */
int radiant_act_root_unwrap(const uint8_t k_slot[16], uint16_t base_devnum,
			    const uint8_t set[30],
			    const struct radiant_act_root_bind *bind,
			    uint8_t k_bcast[16], uint32_t *generation,
			    uint8_t *w);

/* K_p1 = radiant_sec_kdf(K_bcast, "pg1", E, base_devnum). */
int radiant_act_k_p1(const uint8_t k_bcast[16], uint16_t epoch,
		     uint16_t base_devnum, struct radiant_sec_key *out);

/* The window tag, trunc_8W(CMAC(K_p1, nonce_block || p_0[0..6] || ...)),
 * W = `count` (2, 4 or 8) pages of 8 bytes; `out` gets `count` bytes. */
int radiant_act_xauth_tag(const struct radiant_sec_key *k_p1, uint16_t devnum,
			  uint32_t window_start, const uint8_t (*pages)[8],
			  uint8_t count, uint8_t *out);

/* ── The verification rate cap (10.1) ───────────────────────────────────── */

#define RADIANT_ACT_RATE_CAP 200u

/* A sliding one-second window of the last RATE_CAP verification times. */
struct radiant_act_rate {
	uint32_t t[RADIANT_ACT_RATE_CAP];
	uint16_t head;
	uint16_t n;
	uint8_t capped;      /* frames left unverified, saturating at 0xFC */
};
void radiant_act_rate_reset(struct radiant_act_rate *r);
/* True and the time counted when a verification may run at `now_ms`. */
bool radiant_act_rate_ok(struct radiant_act_rate *r, uint32_t now_ms);

/* ── The retained-RAM block (section 6) ─────────────────────────────────── */

#ifndef CONFIG_RADIANT_ACT_SLOTS
#define CONFIG_RADIANT_ACT_SLOTS 8
#endif

/* Kept through low-power sleep, in retained RAM: the session id together
 * with the last counter accepted from each slot. Kept or lost as one, with a
 * check value; a block that does not verify on wake means a new session id. */
struct radiant_act_retained {
	uint32_t magic;
	uint32_t session_id;
	uint16_t have;       /* bit n: slot n has a last counter */
	uint16_t active;     /* bit n: slot n's control session is active
			      * (a block sealed without it reads 0) */
	uint32_t last[CONFIG_RADIANT_ACT_SLOTS];
	uint32_t check;
};
void radiant_act_retained_seal(struct radiant_act_retained *r);
bool radiant_act_retained_ok(const struct radiant_act_retained *r);
void radiant_act_retained_clear(struct radiant_act_retained *r);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_AUTH_H_ */
