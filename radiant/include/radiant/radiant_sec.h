/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec - the two per-channel payload transforms, X_AUTH and X_CONF,
 * and the crypto seam underneath them.
 *
 * docs/radiant-security.md is normative; this header is its C shape.
 * docs/decisions.md#adr-0006 records why
 * there are two switches and not three.
 *
 * ── The governing constraint ────────────────────────────────────────────────
 * Almost nobody will turn this on, so it must cost zero flash/RAM/latency/
 * power when off - enforced by a CI job (`zero-cost`), not a comment. Three
 * rules, each a deliberate departure from this module's usual conventions:
 *   1. No ops struct/callback table (unlike radiant_transfer/search/sched):
 *      a function pointer table is a .data relocation the linker can't
 *      garbage-collect, and one survivor defeats the size gate.
 *   2. No structs in hot-path signatures - scalars and uint8_t * only, so
 *      the disabled inline collapses without proving a struct copy dead.
 *   3. No init call and no allocation on the non-secured path - the context
 *      table is static BSS, and the first 0xF2 SET_KEY allocates an entry.
 *
 * ── Two levels, shaped for hardware that doesn't exist yet ──────────────────
 * Every accelerator on the roadmap operates on WHOLE MODES with DMA, not
 * single blocks: nRF52840's CryptoCell CC310 and nRF54L15's CRACEN both do
 * ECB/CBC/CTR/CCM/CMAC-class modes, and CRACEN has no standalone ECB
 * peripheral at all (PSA/nrf_security only). A block-only seam would be a
 * design error, so:
 *   Level 2 - modes. radiant_sec.c calls ONLY these.
 *   Level 1 - block. A backend implementing only this gets the modes for
 *             free from the portable layer built on top of it.
 * Software and the nRF52 ECB peripheral implement Level 1; CRACEN and CC310
 * implement Level 2. Kept honest by two checks: radiant_sec.c contains no
 * call to radiant_sec_aes_ecb(), and a test build with a mode-level backend
 * still passes every published vector.
 *
 * ── Serialisation ──────────────────────────────────────────────────────────
 * NO CRYPTO RUNS IN ISR CONTEXT, unconditionally, regardless of
 * caps.block_us. TX assembly is thread-only already; every RX packet
 * transits the event thread before a host sees it, so CTR XOR, CMAC
 * absorption and verdicts all happen there.
 *
 * The software backend keeps ONE shared key schedule to stay inside its RAM
 * budget, so Level 1/2 entry points are NOT re-entrant - callers serialise
 * (radiant uses api_lock).
 */

#ifndef RADIANT_RADIANT_SEC_H_
#define RADIANT_RADIANT_SEC_H_

/* Deliberately nothing but the freestanding headers. This header is reachable
 * from radiant_sec_aes.c, which is hammered by a ztest suite with no HAL, no
 * fake radio and no Zephyr, and that property is worth protecting. */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The crypto seam. */

#define RADIANT_SEC_BLOCK_BYTES   16

/*
 * Storage inside a key handle. Sixteen bytes because the PROTOCOL is AES-128
 * (256 buys nothing against casual snooping, costs distribution bytes). The
 * API stays 256-capable (radiant_sec_key_import() takes `bits`,
 * caps->key_bits_mask advertises support); only a future *software* 256-bit
 * backend would need more room and would raise this constant. Sizing at 32
 * today would double every secured channel's RAM for nothing implemented.
 */
#define RADIANT_SEC_KEY_MAX_BYTES 16

/* Return codes. Negative, in the style radiant_radio_hal.h uses. */
#define RADIANT_SEC_OK        0
#define RADIANT_SEC_EINVAL   -1
#define RADIANT_SEC_ENOTSUP  -2
#define RADIANT_SEC_ENOKEY   -3
#define RADIANT_SEC_EBADMAC  -4
/* A counter this receiver has already accepted. Distinct from EBADMAC: a
 * replay is a tag that verifies perfectly and is worthless, so conflating the
 * two would count an attacker's recording as a forgery or vice versa. Defined
 * here rather than beside its one user in radiant_sec_compat.h so a reader
 * checking a new code has one list to check against. */
#define RADIANT_SEC_EREPLAY  -5
/* Not now, later: a counter wrap would pass the epoch ceiling the epoch
 * authority set (radiant_sec_set_epoch_ceiling()). Nothing is spent; the same
 * call succeeds once the ceiling is raised. */
#define RADIANT_SEC_EAGAIN   -6
/* Refused in this state: radiant_sec_set_epoch() on a channel an epoch
 * authority follows (it carries a ceiling). */
#define RADIANT_SEC_ESTATE   -7
/* Keyed but not armed: the channel has a root and X_CONF or X_AUTH switched
 * on, but no epoch yet (a fresh key, or a different root installed on a live
 * channel). A secured-range page is withheld rather than sent in the clear;
 * the same call succeeds once radiant_sec_set_epoch() arms the channel. */
#define RADIANT_SEC_EUNARMED -8
/* A compat attestation page number from a sender that has not claimed compat
 * on this channel, whose tag did not verify: another vendor's page on the same
 * number (a Garmin HRM-Pro sends its own 0x71 and 0x72 on device type 0x78),
 * not a forgery. Counted apart and reported as nothing
 * (docs/radiant-security-compat.md section 11.8). */
#define RADIANT_SEC_EFOREIGN -9

/*
 * An opaque key handle. NEVER a `const uint8_t key[16]` at a call site.
 *
 * The software backend stores raw bytes here and expands them on demand; a
 * hardware backend stores a slot index for a key the CPU may never read
 * back, in the same space, setting caps->key_is_opaque - the same shape PSA
 * uses, so PSA/nrf_security can become a *backend* later without a rewrite
 * (PSA is the only route to CRACEN on nRF54L).
 *
 * Raw bytes rather than a stored key schedule is a RAM decision: eight
 * secured channels x three keys x 44-word schedules would be 2.8 KB against
 * a ~960 B budget for the whole feature.
 */
struct radiant_sec_key {
	uint8_t  b[RADIANT_SEC_KEY_MAX_BYTES];
	uint16_t bits;      /* 128 or 256; 0 when the handle is empty */
	uint32_t serial;    /* import serial - the shared-schedule cache tag.
			     * Pointer identity isn't enough: destroying one
			     * key and importing another at the same address
			     * would let a pointer-keyed cache reuse the old
			     * schedule. 32 bits so a long session re-deriving
			     * keys every epoch can't wrap into a live serial. */
};

/*
 * Capability query, mirroring struct radiant_radio_caps. It is what lets
 * radiant_sec.c fail loudly on a backend that cannot do what a channel was
 * configured for, instead of testing for a backend by name.
 */
struct radiant_sec_caps {
	const char *name;

	/* True when the backend implements the Level 2 entry point itself.
	 * False means the portable layer is providing it over Level 1. */
	bool has_ctr;
	bool has_cmac;

	/* Public-key. Software X25519 is its own Kconfig symbol; a PKA
	 * backend (CC310, CRACEN's PKE) sets this and displaces it. */
	bool has_x25519;

	/* True when key material never leaves the backend. Nothing in
	 * radiant reads a key back, so this is informational today and
	 * load-bearing the day a host asks to. */
	bool key_is_opaque;

	/* True when radiant_sec_rng() below is real. ADR 0009: a hostless node
	 * derives its pairing scalar from K_dev and a counter because there's
	 * usually no entropy source; use one when it exists. */
	bool has_rng;

	/* Bit 0 = 128-bit keys, bit 1 = 192, bit 2 = 256. */
	uint8_t key_bits_mask;

	/* Microseconds per 16-byte block, for budgeting only. It does NOT
	 * gate the no-crypto-in-ISR rule. */
	uint16_t block_us;
};

#define RADIANT_SEC_KEY_BITS_128 0x01
#define RADIANT_SEC_KEY_BITS_192 0x02
#define RADIANT_SEC_KEY_BITS_256 0x04

const struct radiant_sec_caps *radiant_sec_caps(void);

/* Tag comparison with no early exit: the time taken says nothing about where
 * the first differing byte is. Every MAC check uses this, never memcmp()
 * (review 2026-10-31, D1-4). Static inline and outside CONFIG_RADIANT_SEC, so
 * a disabled build gains no symbol. */
static inline bool radiant_sec_ct_equal(const uint8_t *a, const uint8_t *b,
					size_t n)
{
	uint8_t acc = 0u;
	size_t  i;

	for (i = 0u; i < n; i++) {
		acc |= (uint8_t)(a[i] ^ b[i]);
	}
	return acc == 0u;
}

/* A wipe the optimiser may not delete: plain memset() on a local that is never
 * read again is a dead store GCC removes at -Os (review 2026-10-31, D1-5). */
static inline void radiant_sec_wipe(void *p, size_t n)
{
	volatile uint8_t *v = (volatile uint8_t *)p;

	while (n-- != 0u) {
		*v++ = 0u;
	}
}

/*
 * ── Entropy, optional and never assumed ────────────────────────────────────
 * `len` cryptographically strong random bytes, or RADIANT_SEC_ENOTSUP when
 * the build has no entropy source - the DEFAULT, not an error path (reaching
 * psa_rng/CRACEN drags nrf_security into the build, so it's opt-in per part).
 *
 * A CALLER MUST CHECK caps.has_rng RATHER THAN CALLING AND HOPING: the weak
 * definition returns ENOTSUP without touching `out`, so ignoring both the cap
 * and the return code leaves stale buffer contents - which is why ADR 0009
 * makes the deterministic KDF path primary rather than a fallback.
 *
 * Nothing in radiant calls this; it's for the node app's pairing-scalar
 * precedence (ADR 0009): host-supplied scalar, else RNG when has_rng, else
 * KDF(K_dev, "pair" || pair_counter).
 */
int radiant_sec_rng(uint8_t *out, size_t len);

/*
 * ── Public key: X25519 ─────────────────────────────────────────────────────
 * One entry point, so a PKA backend (CC310, CRACEN's PKE, the CC2652's PKA)
 * displaces the software implementation transparently - public-key work is
 * where hardware earns its keep (milliseconds vs. microseconds for AES), so
 * this seam is the most likely to be taken up.
 *
 * Declared and defined when CONFIG_RADIANT_SEC_X25519 is on: the primitive
 * alone, selected by CONFIG_RADIANT_SEC_PAIRING_X25519 (the 0xF5 pairing
 * below) and, without RADIANT_SEC, by CONFIG_RADIANT_ACT_PAIRING.
 * caps.has_x25519 says whether one exists. A caller must check the cap, since
 * "not built" and "not supported by this backend" look the same from above.
 * A test build that configures by hand and names only the pairing symbol
 * (which in Kconfig always brings the primitive) still declares it.
 */
#define RADIANT_SEC_X25519_BYTES 32

#if defined(CONFIG_RADIANT_SEC_X25519) || \
	defined(CONFIG_RADIANT_SEC_PAIRING_X25519)

/* The u-coordinate 9, RFC 7748's base point. Pass as `point` to turn a private
 * scalar into the public key that goes on the air. */
extern const uint8_t radiant_sec_x25519_basepoint[RADIANT_SEC_X25519_BYTES];

/*
 * out = X25519(scalar, point). All three are 32 bytes.
 *
 * `scalar` is clamped on a copy per RFC 7748 section 5, so the caller's key is
 * not rewritten. Constant time in the scalar, as checked on the compiled
 * conditional swap by scripts/check_x25519_ct.py (C alone did not hold it,
 * review 2026-11-20 item 1); no claim is made about power or electromagnetic
 * analysis.
 *
 * NOT RE-ENTRANT, and lock-checked like every thread-context entry point here
 * (RADIANT_SEC_ASSERT_LOCKED): the ladder's seven field elements live in one
 * static 896 B workspace, not on the caller's stack, so two calls must never
 * overlap. Software implementation only; a PKA backend behind this entry
 * point need not have one. The workspace and the clamped scalar copy are wiped
 * before return.
 *
 * Returns RADIANT_SEC_OK or RADIANT_SEC_EINVAL.
 */
int radiant_sec_x25519(uint8_t *out, const uint8_t *scalar,
		       const uint8_t *point);

/*
 * True when a shared secret is all zeros, which means the peer sent a
 * small-order point. Rejecting it is mandatory here rather than optional: the
 * result is fed to a KDF and installed as a root key, so accepting it would let
 * anyone who can inject one packet fix the group key to a value they know.
 */
bool radiant_sec_x25519_is_degenerate(const uint8_t *shared);

#endif /* CONFIG_RADIANT_SEC_X25519 || CONFIG_RADIANT_SEC_PAIRING_X25519 */

#if defined(CONFIG_RADIANT_SEC_PAIRING_X25519)

/*
 * ── Pairing ────────────────────────────────────────────────────────────────
 * One exchange, turned into the 16 bytes the rest of this feature already
 * knows how to use. Driven by message 0xF5; see docs/radiant-security.md
 * sections 7.4 and 8.
 *
 * PAIRING HAPPENS IN THE CLEAR - no prior secret, no out-of-band channel, so
 * an active attacker present during the exchange can MITM it. That's what an
 * anonymous key agreement is, mitigated by the fingerprint below: six digits
 * a human compares across two screens.
 *
 * Six digits over the public keys alone would NOT hold: a MITM sees both real
 * keys before choosing its own and can grind key pairs offline (~10^6 X25519,
 * seconds) until the two values agree (security review 2026-11-13, item 4).
 * So the fingerprint also covers two nonces, and the responder commits to its
 * nonce before it sees the initiator's (the shape of BLE numeric comparison):
 *
 *   keys cross        SCALAR / EXCHANGE: DH computed and held, nothing installed
 *   B -> A            Cb = f4(PKb, PKa, Nb) = CMAC_Nb(PKb || PKa || 0x00)
 *   A -> B            Na
 *   B -> A            Nb; A checks Cb, and a mismatch wipes the exchange
 *   both              fp = g2(PKa, PKb, Na, Nb)
 *                        = (CMAC_Na(PKa || PKb || Nb) mod 2^32) mod 10^6
 *   both              K_root = CMAC_PRK("RADIANT-pair-root\0" || PKa || PKb ||
 *                              Na || Nb), PRK = CMAC_0(DH); installed now
 *
 * A man in the middle has fixed one nonce before it learns the other side's,
 * so a completed MITM shows matching digits with probability 10^-6 per
 * user-initiated pairing attempt. Not per window: a MITM that would lose just
 * withholds its reveal and lets one end time out, so an abort or timeout on
 * one end while the other shows digits must be treated as a FAILED pairing.
 * Nothing new on the node: three CMACs and no extra X25519. The host's price
 * is one more round trip.
 *
 * THE KEY IS LIVE AS SOON AS PEER_NONCE ANSWERS, before the human compares.
 * On a mismatch or an abort the host must remove it explicitly:
 * radiant_sec_pair_leave() wipes the exchange but leaves the installed key;
 * radiant_sec_channel_release() removes it (over serial: close the channel,
 * and after EVENT_CHANNEL_CLOSED send MESG_UNASSIGN_CHANNEL, 0x41, and check
 * it answered NO_ERROR - sent before the close completes it is refused and
 * the key stays live).
 *
 * Out-of-band pairing (QR code, typed key) remains the recommended path for
 * anything that matters - no attack surface during pairing at all.
 */

/* Nonce length, and the two roles. A = initiator, B = responder; which end is
 * which is the hosts' agreement, not something either node can discover. */
#define RADIANT_SEC_PAIR_NONCE_BYTES 16
#define RADIANT_SEC_PAIR_INITIATOR   0u
#define RADIANT_SEC_PAIR_RESPONDER   1u

/* A node in pairing mode accepts a key from whoever asks, so the mode is always
 * bounded. Zero from a host means this, not "forever". */
#define RADIANT_SEC_PAIR_TIMEOUT_DEFAULT_S 60

/*
 * Stack a caller of any radiant_sec_pair_* function needs below its own frame,
 * the X25519 included: the deepest chain measured from the compiler's .su
 * files (nRF52840, -Os, ARM GCC; 2026-11-17: PEER_NONCE's key install, 544 B),
 * rounded up to a multiple of 256. A thread that runs pairing should check its
 * stack against this at build time, as apps/common/ant_serial_bridge.c does
 * (radiant_node_ident.h and radiant_profile_enrol.h point their callers here);
 * scripts/check_stack_budget.py re-measures the chains in CI, so a change that
 * deepens one fails there and this number moves with a measurement behind it.
 */
#define RADIANT_SEC_PAIR_STACK_BYTES 768

/* Entering always starts a fresh exchange: any earlier one on the channel,
 * whatever its step, is wiped first. */
int  radiant_sec_pair_enter(uint8_t ch, uint8_t timeout_s);
void radiant_sec_pair_leave(uint8_t ch);

/*
 * Loss of tracking, from RADIANT_CH_EVENT_RX_FAIL_GO_TO_SEARCH.
 *
 * A channel that starts pairing and then loses its peer - the sensor walked out
 * of range - has no completion event and no failure event, so this is the ONLY
 * transition that can release the state. docs/radiant-security.md section 8.1
 * records why that matters more than it looks: sdk-ant serialises key exchange
 * device-wide, and the same shape here without this hook would deadlock
 * negotiation for every channel, permanently, with nothing to say so.
 */
void radiant_sec_pair_on_search(uint8_t ch);

/*
 * Releases what radiant_sec_pair_on_search() recorded. radiant_sec_pair_on_search()
 * runs in the radio callback and must not free pairing state a locked
 * radiant_sec_pair_peer() may be reading, so it only marks the channel; the
 * port calls this under its lock (housekeeping) to do the free. It also frees
 * any exchange whose window has expired, so an abandoned scalar, PRK or nonce
 * does not wait in RAM for the next pairing call.
 */
void radiant_sec_pair_service(void);

/*
 * The k_uptime_get_32() instant the earliest open pairing window expires at,
 * for the port's event thread to call radiant_sec_pair_service() then rather
 * than poll for it. False when no window is open. Read-only; under the
 * port's lock.
 */
bool radiant_sec_pair_next_expiry(uint32_t *deadline_ms);

/*
 * The host's 32-byte private scalar, and the local public key it produces.
 *
 * THE SCALAR COMES FROM THE HOST because the only entropy source on nRF54L is
 * psa_rng/CRACEN and reaching it drags nrf_security into every build. Nothing
 * here can check that what arrived is random: a host that sends a constant has
 * a node whose private key is public, and neither end can tell.
 */
int  radiant_sec_pair_set_scalar(uint8_t ch, const uint8_t *scalar);
int  radiant_sec_pair_local_pubkey(uint8_t ch, uint8_t *out);

/*
 * The Diffie-Hellman half, against the peer's public key. Computes and keeps
 * the (condensed) shared secret and spends the scalar. Installs NO key and
 * yields no fingerprint: those wait for the nonces below.
 *
 * Refuses a small-order peer key. RFC 7748 leaves that optional for
 * Diffie-Hellman and it is mandatory here, because the result becomes a root
 * key - accepting it would let anyone able to inject one packet fix the group
 * key to a value they already know. A refusal leaves the scalar usable.
 */
int  radiant_sec_pair_peer(uint8_t ch, const uint8_t *peer_pub);

/*
 * The commit/reveal half. Each call accepts exactly one step and refuses
 * (RADIANT_SEC_EINVAL, state untouched) anything out of order:
 *
 *   initiator  set_nonce(INITIATOR, Na, NULL)  after radiant_sec_pair_peer()
 *              peer_commit(Cb)                 before Na goes on the air
 *              peer_nonce(Nb, &fp)             checks Cb, installs, fp
 *   responder  set_nonce(RESPONDER, Nb, Cb)    Cb out; send it to A
 *              peer_nonce(Na, &fp)             installs, fp; THEN reveal Nb
 *
 * "THEN reveal Nb" is the responder HOST's obligation: Nb never passes
 * through the node on its way out, so the node cannot enforce it.
 *
 * Nonces are 16 bytes from the host's CSPRNG, for the same reason as the
 * scalar; an all-zero nonce, ours or the peer's, is refused. set_nonce needs
 * the channel's device number (RADIANT_SEC_ENOKEY otherwise), so nothing
 * after the commitment can fail for want of it. Past that point any failure
 * wipes the exchange: a commitment that does not open returns
 * RADIANT_SEC_EBADMAC, nothing is installed and the attempt is spent.
 */
int  radiant_sec_pair_set_nonce(uint8_t ch, uint8_t role, const uint8_t *nonce,
				uint8_t *commit_out);
int  radiant_sec_pair_peer_commit(uint8_t ch, const uint8_t *commit);
int  radiant_sec_pair_peer_nonce(uint8_t ch, const uint8_t *peer_nonce,
				 uint32_t *fingerprint);

/*
 * ── Over-air enrolment: the group root, delivered ──────────────────────────
 * OVER-AIR ENROLMENT ONLY, and deliberately not reachable from 0xF5. The DH
 * has no commitment (both nonces zero, the keys ordered by value in place of
 * roles): it is UNAUTHENTICATED Diffie-Hellman, its fingerprint is one-sided
 * (a strap has no screen) and grindable - a MITM can search key pairs until
 * the digits it shows match - so it is a consistency check between two honest
 * ends, not a MITM defence. The bounded window, one pairing per window and the
 * physical trigger are what stand between this and an attacker
 * (docs/radiant-security.md section 7.4, docs/radiant-security-compat.md
 * section 11.7).
 *
 * The DH key is PAIRWISE and never becomes anybody's root. Enrolment is
 * additive: the sensor sends its EXISTING group root, wrapped under keys only
 * the two ends of this exchange hold, and the receiver installs that.
 *
 *   K_wrap  = CMAC_PRK("RADIANT-enrl-wrap\0" || PKlo || PKhi)
 *   K_wrap' = CMAC_PRK("RADIANT-enrl-wmac\0" || PKlo || PKhi)
 *   n       = nonce_block(0, 0, 0, RADIANT_SEC_DOM_ENROL_WRAP)
 *   ct      = CTR(K_wrap, n, root)                        16 bytes
 *   wrapped = ct || trunc64( CMAC(K_wrap', n || ct) )     24 bytes
 *
 * Both keys are fresh per exchange and each wraps one root, so the constant
 * nonce is never reused under a key.
 *
 * SENSOR: radiant_sec_pair_peer_uncommitted() runs the DH and wraps the root
 * the channel already holds - the compat context's if there is one, else the
 * secured context's - into `wrapped`, and installs NOTHING: the root, the
 * epoch and every receiver already keyed are untouched. Only a channel that
 * holds no root at all gets one from the exchange (the enrolment root,
 * CMAC_PRK("RADIANT-enrl-root\0" || PKlo || PKhi || 0^16 || 0^16), installed
 * as a secured context), because there is nothing to deliver and nobody to
 * lock out; that new root is then wrapped and delivered the same way.
 * The enrolment counter is bumped in the stats of the context whose root went
 * out: struct radiant_sec_stats, or struct radiant_sec_compat_stats on a
 * compat channel, which is never given a secured context for it.
 *
 * RECEIVER: radiant_sec_pair_join() runs the DH against the sensor's public
 * key and yields the same fingerprint, installing nothing. Then
 * radiant_sec_pair_accept_root() checks the tag (in constant time), unwraps,
 * and installs the root into the receiver channel's secured context
 * (RADIANT_SEC_PAIR_INTO_SEC) or compat context (_INTO_COMPAT), bound to the
 * channel's own device number - for a receiver, the sensor's - and bumps the
 * same counter there. A tag that fails returns RADIANT_SEC_EBADMAC, installs
 * nothing and leaves the join in place, so a forged or torn copy does not
 * spend the enrolment and the next genuine copy is still accepted. The
 * receiver enters pairing with a timeout covering the sensor's window AND its
 * delivery, or the join expires before the root arrives.
 *
 * A root installed here - on the receiver, or as a rootless sensor's first -
 * goes through set_key like any other, so a secured context fails closed
 * until its epoch is set (0xF3, or the compat epoch path): secured-range TX
 * withheld with RADIANT_SEC_EUNARMED and RX dropped once switches are on.
 * Installing the root a receiver channel already holds is set_key's no-op.
 */
#define RADIANT_SEC_PAIR_WRAP_TAG_BYTES 8
#define RADIANT_SEC_PAIR_WRAPPED_BYTES \
	(RADIANT_SEC_BLOCK_BYTES + RADIANT_SEC_PAIR_WRAP_TAG_BYTES)
#define RADIANT_SEC_PAIR_INTO_SEC    0u
#define RADIANT_SEC_PAIR_INTO_COMPAT 1u

int  radiant_sec_pair_peer_uncommitted(uint8_t ch, const uint8_t *peer_pub,
				       uint8_t *wrapped, uint32_t *fingerprint);
int  radiant_sec_pair_join(uint8_t ch, const uint8_t *sensor_pub,
			   uint32_t *fingerprint);
int  radiant_sec_pair_accept_root(uint8_t ch, const uint8_t *wrapped,
				  uint8_t into);

/*
 * INTERNAL, for the modules that own a root (radiant_sec.c and
 * radiant_sec_compat.c): `buf` holds the 16-byte root on entry and the
 * 24-byte wrapped form above on return. Wiped on any failure, and
 * RADIANT_SEC_ENOTSUP on a backend whose keys are opaque.
 */
int  radiant_sec_pair_seal(const struct radiant_sec_key *k_wrap,
			   const struct radiant_sec_key *k_mac, uint8_t *buf);

/*
 * INTERNAL: radiant_sec.c's half of the sensor side - this channel's root,
 * sealed into `out` (RADIANT_SEC_PAIR_WRAPPED_BYTES). The root itself never
 * leaves the module. RADIANT_SEC_ENOKEY when the channel holds none.
 */
int  radiant_sec_wrap_root(uint8_t ch, const struct radiant_sec_key *k_wrap,
			   const struct radiant_sec_key *k_mac, uint8_t *out);

/* Six digits, 0..999999, readable once a pairing has installed its key (or,
 * on a receiver, once radiant_sec_pair_join() has run). */
int  radiant_sec_pair_fingerprint(uint8_t ch, uint32_t *out);

bool radiant_sec_pair_is_open(uint8_t ch);
void radiant_sec_pair_reset(void);

#endif /* CONFIG_RADIANT_SEC_PAIRING_X25519 */

/* Key handling. Every backend implements these. */
int  radiant_sec_key_import(struct radiant_sec_key *k, const uint8_t *raw,
			    size_t bits);
void radiant_sec_key_destroy(struct radiant_sec_key *k);

/*
 * INTERNAL, for the two set_key cold paths (radiant_sec.c and
 * radiant_sec_compat.c): is `root` the key `held` already holds? Compared by
 * key check value, CMAC(key, 0^16) under each, so an opaque handle works too;
 * the value is never stored or reported. `*same` is written only on
 * RADIANT_SEC_OK. Lives in radiant_sec.c.
 */
int  radiant_sec_key_same(const struct radiant_sec_key *held,
			  const uint8_t *root, size_t bits, bool *same);

/* INTERNAL, for the two live-twin checks below and in radiant_sec_compat.c:
 * do two held keys match, by the same key check value? Any error answers
 * true, so a refusal on a match fails closed. Lives in radiant_sec.c. */
bool radiant_sec_keys_match(const struct radiant_sec_key *a,
			    const struct radiant_sec_key *b);

/*
 * ── Level 2: modes. radiant_sec.c calls ONLY these. ────────────────────────
 */

/*
 * AES-CTR. `iv` is the initial counter block, incremented as a 128-bit
 * big-endian integer between blocks (SP 800-38A F.5). Pinned rather than left
 * ambiguous: two implementations that disagreed would diverge on the first
 * long message.
 *
 * XORs in place over `len` bytes. `iv` is not modified.
 */
int radiant_sec_ctr_xor(const struct radiant_sec_key *k,
			const uint8_t iv[RADIANT_SEC_BLOCK_BYTES],
			uint8_t *buf, size_t len);

/* AES-CMAC (RFC 4493), one shot. Writes the full 16-byte tag; the caller
 * truncates, because truncation length is a protocol decision. */
int radiant_sec_cmac(const struct radiant_sec_key *k, const uint8_t *msg,
		     size_t len, uint8_t tag[RADIANT_SEC_BLOCK_BYTES]);

/*
 * Incremental CMAC - what the spread-MAC window uses, and why that window
 * needs no payload buffer: CMAC absorbs 16 bytes at a time as packets arrive,
 * and the window is marked retroactively when its tag lands.
 *
 * Opaque to callers despite the public size, same reason as
 * struct radiant_sec_key: a hardware backend puts a session handle where
 * software puts a chaining value.
 */
struct radiant_sec_cmac_ctx {
	uint8_t  chain[RADIANT_SEC_BLOCK_BYTES];
	uint8_t  partial[RADIANT_SEC_BLOCK_BYTES];
	uint8_t  partial_len;
	uint8_t  started;
	const struct radiant_sec_key *key;
};

int radiant_sec_cmac_init(struct radiant_sec_cmac_ctx *c,
			  const struct radiant_sec_key *k);
int radiant_sec_cmac_update(struct radiant_sec_cmac_ctx *c, const uint8_t *msg,
			    size_t len);
int radiant_sec_cmac_final(struct radiant_sec_cmac_ctx *c,
			   uint8_t tag[RADIANT_SEC_BLOCK_BYTES]);

/*
 * ── Level 1: block. FOR BACKENDS, NOT FOR POLICY. ──────────────────────────
 *
 * radiant_sec.c must contain no call to this, and a grep in the zero-cost job
 * is what keeps that true. Policy calls modes; modes call blocks.
 */
int radiant_sec_aes_ecb(const struct radiant_sec_key *k,
			const uint8_t in[RADIANT_SEC_BLOCK_BYTES],
			uint8_t out[RADIANT_SEC_BLOCK_BYTES]);

/*
 * ── Portable helpers built on Level 2 ──────────────────────────────────────
 *
 * These are not part of the seam - they are byte layout plus one Level 2 call,
 * shared by every backend so that two backends cannot disagree about a block
 * this protocol pins to the byte. docs/radiant-security.md 3.3 is normative.
 */

/* Domain separation byte at nonce_block[8]. Without it a keystream block and a
 * MAC block can coincide, which is the omission that produces a scheme passing
 * every test and leaking the tag key. */
#define RADIANT_SEC_DOM_CTR        0x01
#define RADIANT_SEC_DOM_SPREAD_MAC 0x02
#define RADIANT_SEC_DOM_DESC_MAC   0x03

/*
 * The compat layer's (docs/decisions.md#adr-0008, docs/radiant-security-compat.md 11.4).
 * Lives here rather than in radiant_sec_compat.h because this is the list a
 * reader checks a new domain byte against - a fourth value defined elsewhere
 * is a collision waiting to happen. Nothing under CONFIG_RADIANT_SEC uses it;
 * it's reserved here.
 */
#define RADIANT_SEC_DOM_COMPAT_MAC 0x04

/*
 * The telemetry envelope's reliable-command pages (docs/radiant-telemetry.md
 * section 9), reserved for the same list-collision reason above.
 *
 * A FIFTH domain rather than reusing RADIANT_SEC_DOM_COMPAT_MAC, even though
 * both authenticate a command: different message shapes under keys derived
 * from the same root (compat's is 3 bytes under K_cmd with a subtype at
 * nonce_block[9]; this is 6 bytes of a page 0x10 body), and sharing a domain
 * would make security depend on the two formats never colliding.
 *
 * Command and acknowledge do NOT need separate domains - page 0x10 vs 0x11
 * differ in body[0], the first covered byte, so it's already in the MAC input.
 */
#define RADIANT_SEC_DOM_TLM_CMD    0x05

/* Over-air enrolment's root wrap (the pairing block above): the one nonce
 * block its CTR and its tag share, under two keys fresh per exchange. */
#define RADIANT_SEC_DOM_ENROL_WRAP 0x06

/* Device provenance (docs/radiant-provenance-spec.md section 12.1.9): byte 0 of
 * every provenance MAC input. Not a nonce_block domain - provenance MAC
 * inputs are their own fixed-length strings under per-session keys no
 * section 3 root derives - but listed here so the value is never reused. */
#define RADIANT_SEC_DOM_PROVENANCE_MAC 0x07

/* The Equipment Component Service's command tags (docs/radiant-actuator.md
 * sections 10.1 and 14.2): byte 0 of the 16-byte B0 block every actuator tag
 * starts with, in both directions. Not a nonce_block domain either (B0 puts
 * its domain at offset 0, nonce_block at offset 8, and the key is K_sess,
 * which no other protocol derives), but listed here so the value is never
 * reused. src/profiles/radiant_act_auth.c is its one user. */
#define RADIANT_SEC_DOM_ACT 0x08

/*
 * nonce_block = epoch[4 LE] || devnum[2 LE] || counter[2 LE] || dom || 0x00 x7
 */
void radiant_sec_nonce_block(uint8_t out[RADIANT_SEC_BLOCK_BYTES],
			     uint32_t epoch, uint16_t devnum, uint16_t counter,
			     uint8_t dom);

/*
 * SP 800-108 counter-mode KDF with CMAC as the PRF, one 128-bit output block:
 *
 *   kdf_block = 0x01 || label || 0x00 || epoch[4 LE] || base_devnum[2 LE]
 *               || 0x0080
 *
 * `label` is one of RADIANT_SEC_LABEL_*, NUL-terminated, and its terminator is
 * the block's own 0x00 separator. The epoch-less "id" label uses epoch = 0;
 * pass it explicitly rather than letting a caller guess.
 */
#define RADIANT_SEC_LABEL_ENC  "enc"
#define RADIANT_SEC_LABEL_AUTH "auth"
#define RADIANT_SEC_LABEL_ID   "id"
#define RADIANT_SEC_LABEL_CMD  "cmd"

/*
 * RESERVED - used by nothing in radiant; only the node app's
 * pairing-scalar derivation (ADR 0009) holds it. Declared here for the same
 * list-collision reason as RADIANT_SEC_DOM_COMPAT_MAC.
 *
 * REAL TRAP: passing this label to radiant_sec_kdf() does NOT produce a
 * pairing scalar or half of one - an X25519 scalar is 32 bytes, this KDF
 * emits 16, and [L]_2 being part of the PRF input means the 256-bit
 * derivation's first block differs from this label's 128-bit output in every
 * byte. The node's derivation is in src/node/radiant_node_ident.c.
 */
#define RADIANT_SEC_LABEL_PAIR "pair"

/*
 * The node's 32-bit serial number: used by radiant_node_ident_serial32() in
 * src/node/radiant_node_ident.c, not by radiant itself. Declared here so no
 * future label collides with it.
 */
#define RADIANT_SEC_LABEL_SERIAL "ser"

/*
 * The Equipment Component Service (docs/radiant-actuator.md 10.1, 14.2 and
 * 28.2.4), used by src/profiles/radiant_act_auth.c: the session key K_sess
 * under a slot key, the page 1 key K_p1 under the broadcast root, and the two
 * keys that wrap that root to a slot. Declared here so no future label
 * collides with them.
 */
#define RADIANT_SEC_LABEL_ACT      "act"
#define RADIANT_SEC_LABEL_ACT_PG1  "pg1"
#define RADIANT_SEC_LABEL_ACT_BKW  "bkw"
#define RADIANT_SEC_LABEL_ACT_BKM  "bkm"

int radiant_sec_kdf(const struct radiant_sec_key *root, const char *label,
		    uint32_t epoch, uint16_t base_devnum,
		    struct radiant_sec_key *out);

/* Policy: the per-channel transforms. */

/* Switch bits, as they appear in the 0xF1 host message. */
#define RADIANT_SEC_SW_CONF        0x01  /* X_CONF - confidentiality */
#define RADIANT_SEC_SW_AUTH        0x02  /* X_AUTH - authenticity */
#define RADIANT_SEC_SW_DROP_UNVER  0x04  /* deliver policy: 0 = deliver an
					  * unverified window (default),
					  * 1 = drop it. Dropping means
					  * holding every window until
					  * its OWN verdict exists, which
					  * costs W to 2W-1 packet
					  * periods of latency (0.5-0.75 s
					  * at W=2, 4 Hz) - the detection
					  * latency of
					  * docs/radiant-security.md 7.5 */
#define RADIANT_SEC_SW_DESC_CONF   0x08  /* descriptor encryption - REFUSED in
					  * v1; the descriptor has no counter
					  * and therefore no nonce */
#define RADIANT_SEC_SW_VERDICT_EVENT 0x10 /* the host asked for one window-
					  * verdict event (0xF8) per judged
					  * window. Valid only with X_AUTH,
					  * since nothing else has a verdict.
					  * Nothing in this module acts on it:
					  * it is stored, reported in 0xF4 and
					  * handed to radiant_sec_window_
					  * verdict(), whose port override
					  * posts the event */

/*
 * The verdict every secured RX delivery carries. D6's deliver-as-unverified
 * only means something if a host cannot silently treat unverified as verified,
 * so this is not optional and not inferable from the absence of a flag.
 */
enum radiant_sec_verdict {
	RADIANT_SEC_VERDICT_CLEAR = 0,   /* not a secured channel, or a page
					  * outside the secured range */
	RADIANT_SEC_VERDICT_VERIFIED,    /* the window's tag verified */
	RADIANT_SEC_VERDICT_UNVERIFIED,  /* the window could not be verified -
					  * a loss, or a forgery. Delivered
					  * unless the channel says otherwise */
};

/* The legal MAC windows. W divides both 256 and 65536, which is the whole
 * reason the counter-derived window boundary resynchronises after a lost
 * packet - see docs/radiant-telemetry.md section 6. */
#define RADIANT_SEC_W_MIN     2
#define RADIANT_SEC_W_MAX     8
#define RADIANT_SEC_W_DEFAULT 2

/* The secured page range is host-set and BOUNDED, so the descriptor (0x00) and
 * the ANT+ common pages (0x50/0x51/0x52) stay in the clear mechanically rather
 * than by memory - and so a host cannot set the low bound to 0x00 and make its
 * own node undiscoverable by accident. */
#define RADIANT_SEC_PAGE_LO_MIN      0x01
#define RADIANT_SEC_PAGE_HI_MAX      0x1F
#define RADIANT_SEC_PAGE_LO_DEFAULT  0x01
#define RADIANT_SEC_PAGE_HI_DEFAULT  0x0F

#if defined(CONFIG_RADIANT_SEC)

/*
 * TX transform. Thread context, under api_lock, immediately before the frame
 * is built - the TX body is DMA'd and armed arbitrarily early, so ciphertext
 * must be final before radiant_sched_request_tx().
 *
 * Rewrites `pay` in place and takes ownership of byte [1] on a secured master
 * channel: a host counter would repeat across the retransmissions a master
 * makes every slot whether or not the application wrote a new body, and a
 * repeated counter under one (epoch, devnum) is keystream reuse.
 *
 * `t_sync` is the slot's own instant (radiant_channel_next_slot()), and the
 * counter is the SLOT index derived from it - not a count of calls. A slot
 * that carried a clear page, a slot MPSL denied and a sparse node's silence
 * all advance it, exactly as the receiver's time-derived index advances, so
 * the two never drift apart (docs/radiant-security.md 3.1). A uint64_t rather
 * than radiant_time_t so this header stays freestanding.
 *
 * The same slot posted twice gets the bytes built the first time, whatever
 * `pay` holds now - one slot, one nonce, one absorb. A slot earlier than one
 * already built is refused (RADIANT_SEC_EINVAL), and the caller transmits
 * nothing.
 *
 * Returns RADIANT_SEC_OK when the payload was transformed or deliberately left
 * alone, and a negative code when the channel is configured for something the
 * backend cannot do, the slot has passed, or the epoch is spent. A keyed
 * channel with no epoch yet answers a secured-range page with
 * RADIANT_SEC_EUNARMED, before the lock check and touching no state: it fails
 * closed, never open, and is safe from any context. The caller transmits
 * nothing on any non-OK return.
 */
int radiant_sec_tx_transform(uint8_t ch, uint8_t *pay, uint8_t len,
			     uint64_t t_sync);

/*
 * RX ingest. ISR CONTEXT, ZERO CRYPTO - it classifies and, when the packet is
 * ours, copies eight bytes into a queue for the pump.
 *
 *   RADIANT_SEC_RX_PLAIN  not a secured packet; the caller delivers it as
 *                         usual, and nothing here has touched it
 *   RADIANT_SEC_RX_DEFER  taken. THE CALLER MUST NOT DELIVER IT - the pump
 *                         will, plaintext and in order, from thread context
 *   RADIANT_SEC_RX_DROP   refused and counted. A non-broadcast frame carrying
 *                         a secured-range page lands here, which is what stops
 *                         an injector skipping the MAC by sending acknowledged
 *                         data instead of a broadcast; so does a secured-range
 *                         broadcast heard on a MASTER channel, which no
 *                         legitimate slave sends and which would otherwise
 *                         reach the epoch the master transmits under; and so
 *                         does a secured-range page on a keyed channel with
 *                         no epoch yet (counted in dropped_policy), which
 *                         nothing could authenticate or decrypt
 */
#define RADIANT_SEC_RX_PLAIN 0
#define RADIANT_SEC_RX_DEFER 1
#define RADIANT_SEC_RX_DROP  2

int radiant_sec_rx_ingest(uint8_t ch, const uint8_t *pay, uint8_t len,
			  bool broadcast, uint64_t t_sync);

/*
 * All RX crypto. Event-thread context, called BEFORE the event drain so that
 * plaintext and verdict stay ordered behind the packets they describe.
 *
 * The whole of the no-crypto-in-ISR rule: every RX packet already transits
 * the event thread before a host sees it and MAC verdicts are computed there
 * anyway, so moving CTR XOR here costs no extra wakeup or latency, and
 * deletes the keystream-precompute state and miss-defer path a "no AES but
 * XOR in the ISR" carve-out would need.
 */
void radiant_sec_pump(void);

/*
 * Port hook: called at the top of every thread-context radiant_sec entry
 * point when CONFIG_RADIANT_SEC_LOCK_CHECK is on (the default in an ASSERT
 * build). radiant is freestanding and has no lock of its own, so the check is
 * the port's: radiant/src/ant_api/radiant_ant.c overrides this to assert that
 * api_lock is held by the calling thread. The weak default does nothing.
 * `who` is the entry point's name.
 */
#if defined(CONFIG_RADIANT_SEC_LOCK_CHECK)
void radiant_sec_port_lock_check(const char *who);
#define RADIANT_SEC_ASSERT_LOCKED() radiant_sec_port_lock_check(__func__)
#else
#define RADIANT_SEC_ASSERT_LOCKED() ((void)0)
#endif

/*
 * Where the pump's output goes. A DIRECT CALL, NOT A CALLBACK TABLE: an ops
 * struct is a .data relocation the linker cannot garbage-collect, and one
 * surviving relocation defeats the size gate.
 *
 * Both are weak and do nothing by default, so a build with no host adapter -
 * the unit-test application - links, and a suite can define its own to observe
 * what the pump produced.
 */
void radiant_sec_deliver(uint8_t ch, const uint8_t *pay, uint8_t len,
			 enum radiant_sec_verdict verdict, uint64_t t_sync);

/*
 * One window's verdict, emitted exactly once when the window that carries its
 * tag completes - so W to 2W-1 packet periods after the window's packets, the
 * last to the first, because the tag lags one window
 * (docs/radiant-security.md 3.2).
 *
 * `window_start` is the 16-bit counter of the window's first packet, so a host
 * can tell which delivered packets the verdict refers to. Called AFTER every
 * radiant_sec_deliver() of the packets it covers, the drop policy's release
 * included, so a port that queues both keeps the verdict behind its data.
 *
 * `w` and `switches` are the channel's, passed so a port can act on
 * RADIANT_SEC_SW_VERDICT_EVENT without reading the context back. Scalars, per
 * rule 2 above.
 *
 * `seq` counts this channel's verdicts, 16 bits, wrapping, from 0 when the
 * context is created and never reset. Made here, at the source, so a verdict
 * lost anywhere downstream - a full event ring, a USB backlog - shows the
 * host a gap; and every discard of the receive window state (configure, a
 * new epoch, an epoch advance, try_devnum, radiant_sec_rx_restart()) spends
 * one, because the verdict that window was waiting for will never come.
 */
void radiant_sec_window_verdict(uint8_t ch, uint16_t window_start,
				enum radiant_sec_verdict verdict, uint8_t w,
				uint8_t switches, uint16_t seq);

/*
 * The epoch on channel `ch` has just advanced to `epoch` at a counter wrap,
 * on the TX path or the RX path. Weak and empty by default.
 *
 * This is how an epoch authority learns which epochs have been USED, which a
 * wrap does without any 0xF3 (docs/radiant-security.md 3.5). RUNS IN THE
 * CALLER'S CONTEXT - the pump, under the port's lock, in the middle of a
 * transform - so an override must only DEFER work (record the epoch, submit a
 * work item) and must not block, write flash or call back into radiant_sec.
 * radiant_node_ident.c's override persists the next free epoch from a work item and
 * then raises the ceiling below.
 */
void radiant_sec_epoch_advanced(uint8_t ch, uint32_t epoch);

/*
 * A wrap on channel `ch` wants to advance to `epoch` but the ceiling is lower,
 * so the transform was withheld (or the RX packet dropped). Weak and empty by
 * default; same context rule as above - DEFER ONLY. Called on every refused
 * attempt, so once per slot while TX is withheld. Without it a catch-up of
 * more than one wrap (a sender silent for over one wrap) would wait forever
 * for an advance the authority never hears of. radiant_node_ident.c's override
 * reserves `epoch` (persists N = epoch + 1) and then raises the ceiling to it.
 *
 * Both hooks fire ONLY for a channel that carries a ceiling (an authority is
 * following it); a channel nobody follows calls neither.
 */
void radiant_sec_epoch_wanted(uint8_t ch, uint32_t epoch);

/*
 * Lifecycle. No init call: the first SET_KEY allocates, unassign and reset
 * free.
 *
 * radiant_sec_set_key() on a channel that already has a context compares the
 * new root with the installed one by key check value (CMAC(root, 0^16) under
 * each, computed here on this cold path only and never stored or reported):
 *
 *   SAME ROOT, same base_devnum: a no-op returning RADIANT_SEC_OK. The epoch,
 *     epoch_set (armed stays armed), the epoch ceiling (an authority keeps
 *     following the channel, so a host 0xF3 stays refused), the replay floor,
 *     the switches, the on-air device number (a Tier 2 trial included) and
 *     the TX/RX window state are all kept. An idempotent
 *     0xF2 re-send is therefore neither a gap in a live stream nor a reset of
 *     the epoch monotonicity gate: a same-root re-send followed by an older or
 *     equal epoch is still refused.
 *   DIFFERENT ROOT (or a different base_devnum, which changes every derived
 *     key): the new root replaces the old, epoch_set is cleared, so the
 *     channel is PENDING - keyed but not armed, failing closed (secured-range
 *     TX withheld with RADIANT_SEC_EUNARMED, RX dropped) - until the next
 *     radiant_sec_set_epoch(). The epoch high-water mark resets with it (any
 *     epoch is accepted next - which is NOT proof the keys are unused: root
 *     A, B, then A again is back on A's keys with the gate open, and only
 *     the epoch authority's persisted floor stops a reused epoch; see
 *     docs/radiant-security.md 3.5), the ceiling is cleared (a new root owes the old authority
 *     nothing), and packets still queued for the pump under the old root are
 *     dropped. Switches, W and page range stay; the on-air device number
 *     restarts at base_devnum (as on a fresh context), ending any Tier 2
 *     trial (radiant_sec_try_devnum()). The same-root no-op keeps it.
 *     radiant_sec_key_replacing() is called before the old root goes.
 *
 * A failed import leaves the existing context exactly as it was: the new
 * root is imported into a temporary before the old one is destroyed (review
 * 2026-11-22; before that, a failure after the destroy released the context).
 */
int  radiant_sec_set_key(uint8_t ch, const uint8_t *root, size_t bits,
			 uint16_t base_devnum);

/*
 * Install the switches, W and secured page range (0xF1). A tuple different
 * from the installed one marks the slot last built as the old policy's: if
 * that same slot is transformed again, radiant_sec_tx_transform() returns
 * RADIANT_SEC_EINVAL and the caller withholds it, rather than resending the
 * old bytes or building a second ciphertext under its nonce. The slot clock
 * and the last-slot guard stay, so no index is ever built twice. Before a
 * change is written, radiant_sec_policy_changing() may refuse it; its code is
 * returned with nothing changed. An identical tuple never asks and changes
 * nothing at all: windows in flight, the replay floor and the TX tag in
 * progress are kept, so a host may retry a 0xF1 safely. A change discards the
 * windows in flight and restarts the TX tag (their boundaries move) but keeps
 * the replay floor, a counter value that means the same under any W (review
 * 2026-11-17 item 4). The adapter reaches this through radiant_ant_sec_policy_set(),
 * which also takes back the slot and ack payload it already staged (review
 * 2026-11-17 item 2).
 */
int  radiant_sec_configure(uint8_t ch, uint8_t switches, uint8_t w,
			   uint8_t page_lo, uint8_t page_hi);

/*
 * Port hook: radiant_sec_configure() is about to change channel `ch`'s
 * switches, W or page range. Anything but RADIANT_SEC_OK refuses the change
 * and is returned from configure with nothing written. Called only for a
 * valid tuple that differs from the installed one, under the port's lock,
 * from whatever context configure runs in. Weak, returning OK, by default.
 * The radiant_ant port acts only inside its 0xF1 path (radiant_ant_sec_policy_set()): it
 * refuses a master with a transfer in flight (RADIANT_SEC_ESTATE) and
 * otherwise takes back that master's staged slot and ack payload.
 */
int  radiant_sec_policy_changing(uint8_t ch);

/*
 * Port hook: radiant_sec_set_key() is about to replace channel `ch`'s root
 * with a different root or base device number - a real rekey, never a first
 * key or the same-root no-op. Called after the import check and before the
 * old root is destroyed, under the port's lock; it cannot refuse (a port that
 * must refuse a rekey does so before calling set_key). Weak, a no-op, by
 * default. The radiant_ant port acts only inside its 0xF2 path (radiant_ant_sec_key_set()):
 * on a secured master it takes back the staged slot and ack payload, both
 * ciphertext under the old keys (review 2026-11-20 item C).
 */
void radiant_sec_key_replacing(uint8_t ch);

/*
 * Set the epoch and anchor its phase.
 *
 * `us_into_epoch` is how far into the epoch the caller believes it is now,
 * letting the receiver derive the slot counter from TIME rather than arrival
 * history - the only thing that works for a mid-epoch join, a gap longer than
 * 255 slots, or slot-aligned sparse mode. The sender latches its own slot
 * phase from it at the first secured transform. It may exceed the clock's
 * uptime - the normal case for a receiver joining a running sender - and the
 * anchor then lies before radiant_radio_now()'s zero; it is not clamped
 * there. Replay slack is the fixed 128 periods around this phase.
 *
 * `period_counts` (channel period in 1/32768 s counts) is passed in rather
 * than read from radiant_channel so this module depends on nothing but the
 * seam and the clock.
 *
 * Refuses (RADIANT_SEC_EINVAL) an epoch <= the current one, epochs within
 * RADIANT_SEC_EPOCH_HEADROOM of 0xFFFFFFFF so a wrap always has room to
 * advance into, and a phase of more than INT32_MAX periods or whose whole
 * wraps (phase / 65536 periods) would take the epoch into that headroom.
 * A refusal changes nothing. Whole wraps in an accepted phase are advanced
 * by the first packet or slot, not here. No transform enables until this is
 * called after a reset.
 */
#define RADIANT_SEC_EPOCH_HEADROOM 0x1000u

int  radiant_sec_set_epoch(uint8_t ch, uint32_t epoch, uint64_t us_into_epoch,
			   uint16_t period_counts);

/*
 * The highest epoch a counter wrap may advance this channel to. The default -
 * a fresh context, and after release or reset - is no ceiling beyond the
 * headroom limit above, so nothing changes unless an application sets one.
 *
 * A wrap that would pass the ceiling does not happen: secured TX is WITHHELD
 * (radiant_sec_tx_transform() returns RADIANT_SEC_EAGAIN, the caller sends
 * nothing secured) and radiant_sec_epoch_wanted() names the epoch it needs.
 * TX resumes, by the full number of wraps owed, at the first slot after the
 * authority has raised the ceiling to at least that epoch - a raise to less
 * keeps it withheld. Unlike exhausting the headroom (permanent until a new
 * epoch), nothing is spent. RX past the ceiling is dropped the same way.
 *
 * This is the epoch authority's reservation: it persists "next unused epoch"
 * before raising the ceiling, so an epoch is never used that a reboot could
 * issue again. While a ceiling is set, radiant_sec_set_epoch() is REFUSED
 * (RADIANT_SEC_ESTATE): a host 0xF3 under the authority's root would run
 * wraps nobody reserved. radiant_sec_set_key() with a DIFFERENT root clears
 * it - a new root owes the old authority nothing; the same root again is a
 * no-op and keeps it - and so does a call here with max_epoch
 * 0xFFFFFFFF, which is how the authority itself re-epochs its channel
 * (clear, set_epoch, set the new ceiling).
 *
 * Thread context, under the port's lock, like set_epoch. Returns
 * RADIANT_SEC_ENOKEY with no context.
 */
int  radiant_sec_set_epoch_ceiling(uint8_t ch, uint32_t max_epoch);

/*
 * Raise an existing ceiling; never lowers one, and does nothing on a channel
 * with no ceiling (nobody follows it, or a new root ended the following). For
 * the authority's deferred work: callable WITHOUT the port's lock. The store
 * is a compare-and-swap against the value tested, so a concurrent set_key
 * clearing the ceiling is never overwritten (no re-following). The remaining
 * race - the channel released and its context re-allocated between the lookup
 * and the CAS - lands on a context with no ceiling (a no-op) unless the
 * authority itself re-armed it, and the authority only raises to epochs it
 * has already reserved, so it cannot let an unreserved epoch be used.
 */
int  radiant_sec_raise_epoch_ceiling(uint8_t ch, uint32_t max_epoch);

/*
 * For the epoch authority's arm: is ANOTHER channel running - an epoch set or
 * a ceiling carried, followed by the authority or epoched by a host - under
 * the same root, by key check value, and the same base device number as
 * `ch`? Two such channels at once share (root, epoch, devnum) outright (a
 * host epoch equal to the arm's) or through their wraps, a two-time pad
 * (docs/radiant-security.md 3.5), so the authority refuses the arm. Keyed
 * with no epoch yet does not count; a release (radiant_sec_channel_release(),
 * which unassign calls - a close does not) or a different root ends it.
 * False when `ch` has no context. Under the port's lock; cold path, two
 * CMACs per candidate with a matching device number.
 */
bool radiant_sec_live_twin(uint8_t ch);

/* The on-air device number, which is in the nonce. Separate from the
 * provisioning-time base device number in the KDF: on a Tier 2 node the first
 * re-rolls at power-up and the second does not. */
int  radiant_sec_set_devnum(uint8_t ch, uint16_t devnum);

/*
 * IDENTITY TIER 2, THE RECEIVER HALF: try a candidate on-air device number.
 *
 * A Tier 2 node re-rolls its device number every power-up (answering the
 * stalking case - a strap power-cycled between rides looks like a different
 * node each time), at the cost that a standard receiver must re-pair every
 * session - why Tier 2 is opt-in.
 *
 * A keyed receiver avoids that: it wildcard-searches, hears a candidate node,
 * and asks the question that survives a re-roll - does X_AUTH verify under my
 * key? "Which sensor is this" is then decided by the MAC, not a number an
 * attacker can also read. Strictly the MAC answers with the KEY GROUP, not
 * the node - two same-type sensors sharing a root are indistinguishable this
 * way, hence one root per sensor.
 *
 * Mechanically this is set_devnum plus a clean slate (the old candidate's RX
 * window state would otherwise poison the verdict). The base device number
 * (fixed at provisioning, what the KDF binds) is untouched, so no key is
 * re-derived; the trial costs one nonce block per packet.
 *
 * The caller drives the ordinary search path, calls this per candidate, and
 * watches radiant_sec_last_verdict(): VERIFIED is the match. No timeout - a
 * candidate that never verifies is just abandoned.
 */
int  radiant_sec_try_devnum(uint8_t ch, uint16_t devnum);

/*
 * For the port's 0x51 and 0x43 refusals (review 2026-11-22): does `ch`'s
 * context bind a value other than `v`? With `period` false, the provisioning
 * device number its keys were derived for (any context); with `period` true,
 * the period its epoch's slot counter runs at (only while it has an epoch).
 * False when `ch` has no context. Under the port's lock; cold.
 */
bool radiant_sec_binds_other(uint8_t ch, uint16_t v, bool period);

/*
 * The port's channel close and open: drop the receive window state, the
 * drop-policy holds and the channel's packets still queued for the pump
 * (keeping the replay floor), so a window left pending across a close can't
 * be judged by tag bytes that arrive after it. Any keyed channel, opted in
 * to 0xF8 or not. A no-op for a channel with no security context.
 */
void radiant_sec_rx_restart(uint8_t ch);

void radiant_sec_channel_release(uint8_t ch);
void radiant_sec_reset(void);

/*
 * Is this channel KEYED - a root installed and X_CONF or X_AUTH switched on -
 * whether or not an epoch has armed it yet? Every caller uses the answer to
 * keep host plaintext off the air, so a pending channel must answer true: it
 * fails closed like an armed one. The acknowledgement path asks, because
 * api_xfer_broadcast() memcpys the plaintext host buffer onto the air and
 * under X_CONF that hands a passive listener the plaintext of the same page.
 * A secured channel answers with the ciphertext already built for the current
 * counter instead - same nonce, same plaintext, identical ciphertext, no reuse
 * and no ISR crypto - and a master with nothing built (withheld, or pending)
 * does not acknowledge. Reads a few fields only, so safe from any context.
 */
bool radiant_sec_channel_is_secured(uint8_t ch);

/* The verdict for the packet the pump most recently produced, and the counters
 * 0xF4 reports. */
enum radiant_sec_verdict radiant_sec_last_verdict(uint8_t ch);

struct radiant_sec_stats {
	uint32_t windows_verified;
	uint32_t windows_unverified;
	uint32_t dropped_non_broadcast;
	uint32_t dropped_replay;
	uint32_t dropped_policy;
	uint32_t epoch_advances;
	/*
	 * Secured-range broadcasts refused because this channel TRANSMITS: heard
	 * on a master channel (the pump also refuses, uncounted, anything queued
	 * for a context whose TX has latched). A legitimate slave never sends one on a secured channel, so
	 * each is a forgery or the master's own window reflected back - and
	 * accepted, one could move the epoch the master transmits under
	 * (docs/radiant-security.md 7.6).
	 */
	uint32_t dropped_direction;
	/*
	 * COMPLETED PAIRINGS ON THIS CHANNEL (docs/radiant-security-compat.md 11.7) -
	 * a security signal, not a diagnostic. Adding a receiver to a group
	 * is additive and silent to existing keyholders, which is exactly why
	 * this counter must not also be silent: an enrolment the owner didn't
	 * perform is the whole attack, and a climbing counter surfaces it.
	 *
	 * Counts pairings that took, not attempts (a refused small-order
	 * peer key, an unopened commitment or a wrapped root whose tag fails
	 * leaves it alone), for both the 0xF5 host exchange and
	 * radiant_profile_enrol.c's over-air window - one event either way. Bumped by
	 * radiant_sec_pair_peer_nonce() when its key installs; on enrolment,
	 * by the sensor when it wraps this context's root for delivery
	 * (radiant_sec_pair_peer_uncommitted()) and by the receiver when
	 * radiant_sec_pair_accept_root() installs one here. A compat
	 * context's root counts in struct radiant_sec_compat_stats instead.
	 */
	uint32_t enrolments;
	/* 0xF8 window-verdict events the port could not queue: event-ring
	 * refusals ONLY. The host sees these as gaps in the event's sequence
	 * number, and also sees there what no counter here can - an event the
	 * USB bridge dropped on backlog, and the seq spent on each discard of
	 * the window state. */
	uint32_t verdict_events_dropped;
};

void radiant_sec_get_stats(uint8_t ch, struct radiant_sec_stats *out);

/*
 * INTERNAL. radiant_sec_pair.c's hook into the counter above. Declared here
 * rather than a private header for the reason radiant_transfer.h gives for
 * radiant_transfer_arm_tx(): two translation units, one function, not worth
 * a third file. A no-op for a channel with no security context.
 */
void radiant_sec_stat_enrolment(uint8_t ch);

/* INTERNAL, the same shape: the port's hook into verdict_events_dropped. */
void radiant_sec_stat_verdict_dropped(uint8_t ch);

/*
 * The non-counter half of what 0xF4 reports: configuration and clock, now.
 * Kept apart from radiant_sec_stats deliberately - those are monotone
 * counters a host subtracts for a rate; these are levels. Merging them would
 * conflate "did this change" with "how many since last time".
 *
 * `expected_index` is the slot index time says we should be at - the
 * sender's counter counts slots too: it advances regardless of arrivals, so
 * a climbing expected_index against a flat verified count means the link has
 * gone quiet, not the receiver gone wrong. Zero when no epoch is set.
 */
struct radiant_sec_state {
	uint8_t                  switches;
	uint8_t                  w;
	uint8_t                  page_lo;
	uint8_t                  page_hi;
	uint32_t                 epoch;
	uint16_t                 expected_index;
	enum radiant_sec_verdict last_verdict;
	/* armed: keyed and an epoch set, so the transforms run. */
	bool                     secured;
	/* A root and X_CONF or X_AUTH: keyed && !secured is PENDING, where
	 * secured-range pages are withheld and dropped (fail closed). */
	bool                     keyed;
};

void radiant_sec_get_state(uint8_t ch, struct radiant_sec_state *out);

#else  /* !CONFIG_RADIANT_SEC */

/*
 * The disabled shape. Scalars only, so each of these collapses to nothing
 * without the compiler having to prove a struct copy dead - and there is no
 * ops table anywhere for the linker to fail to garbage-collect.
 */
static inline int radiant_sec_tx_transform(uint8_t ch, uint8_t *p, uint8_t l,
					   uint64_t t_sync)
{
	(void)ch; (void)p; (void)l; (void)t_sync;
	return RADIANT_SEC_OK;
}

static inline int radiant_sec_rx_ingest(uint8_t ch, const uint8_t *p, uint8_t l,
					bool broadcast, uint64_t t_sync)
{
	(void)ch; (void)p; (void)l; (void)broadcast; (void)t_sync;
	return 0;   /* RADIANT_SEC_RX_PLAIN */
}

static inline void radiant_sec_pump(void)
{
}

static inline void radiant_sec_rx_restart(uint8_t ch)
{
	(void)ch;
}

static inline void radiant_sec_channel_release(uint8_t ch)
{
	(void)ch;
}

static inline void radiant_sec_reset(void)
{
}

static inline enum radiant_sec_verdict radiant_sec_last_verdict(uint8_t ch)
{
	(void)ch;
	return RADIANT_SEC_VERDICT_CLEAR;
}

static inline bool radiant_sec_channel_is_secured(uint8_t ch)
{
	(void)ch;
	return false;
}

#endif /* CONFIG_RADIANT_SEC */

/*
 * Outside RADIANT_SEC there is no lock check: an image with the primitives
 * alone (RADIANT_SEC_CRYPTO, RADIANT_SEC_X25519; an Equipment Component build)
 * has no api_lock, and its callers serialise on their own lock. The X25519
 * entry point (src/ext/radiant_x25519.c) still names the check.
 */
#ifndef RADIANT_SEC_ASSERT_LOCKED
#define RADIANT_SEC_ASSERT_LOCKED() ((void)0)
#endif

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_RADIANT_SEC_H_ */
