/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec_provenance.h - the device-provenance core.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 (12.1 objects, labels,
 * statements, session keys and MAC inputs; 12.3 the ANT carriage: request
 * and response frames, reassembly, transfer states, rate limits) and
 * docs/decisions.md#adr-0026. Public sources
 * only: FIPS 186-5, SEC 1 v2, RFC 6979, RFC 5869, NIST SP 800-38B (CMAC).
 *
 * WHAT THIS IS. The kernel-free half of provenance: the certificate boot
 * check, the statement builder (TBS layouts), idempotent request reassembly,
 * frame segmentation, the transfer state machine (IDLE / SENDING / HOLDING,
 * RESEND, BUSY, close pre-emption), the session table, the rate limits and
 * the session MAC inputs. It holds no clock (every instant is an argument,
 * in milliseconds of a monotonic 32-bit clock), no thread and no lock, and
 * it names no profile field: the manifest is 54 opaque bytes the layer above
 * fills, except the two counters this module owns (boot and statement).
 *
 * WHAT IT IS NOT. Not the node port (src/node/radiant_node_provenance.c:
 * records, worker, intercept) and not the profile glue (manifest contents,
 * latch, slot claims: radiant/src/profiles/). Session control verification,
 * checkpoints, notices and the close's latch belong to the session layer
 * (provenance package 7a); this module gives it the session table, the MAC
 * input builders, the page queue and the close transport.
 *
 * THREADING. One instance (static state). Every function here runs under
 * the port's lock (api_lock, through radiant_ant_provenance_locked()),
 * EXCEPT radiant_sec_prov_job_run(), which touches only the job it is given
 * and is called with the lock released so a signature never holds it.
 */

#ifndef RADIANT_SEC_PROVENANCE_H_
#define RADIANT_SEC_PROVENANCE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_provenance_crypto.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Object sizes (12.1) ───────────────────────────────────────────────── */

/* Certificate layout for a suite with `pub`-byte public keys and `sig`-byte
 * signatures (12.1.3): 23 fixed bytes, the device key, the issuer
 * signature. Byte 0 is the suite. */
#define RADIANT_SEC_PROV_CERT_PUB_OFF     23u
#define RADIANT_SEC_PROV_CERT_SIGNED_LEN(pub) (RADIANT_SEC_PROV_CERT_PUB_OFF + (pub))
#define RADIANT_SEC_PROV_CERT_LEN(pub, sig)   (RADIANT_SEC_PROV_CERT_SIGNED_LEN(pub) + (sig))

/* Suite 1's certificate: 56 signed bytes, then a 64-byte signature. */
#define RADIANT_SEC_PROV_CERT_BYTES \
	RADIANT_SEC_PROV_CERT_LEN(RADIANT_SEC_PROV_S1_PUB_BYTES, RADIANT_SEC_PROV_S1_SIG_BYTES)
#define RADIANT_SEC_PROV_CERT_SIGNED \
	RADIANT_SEC_PROV_CERT_SIGNED_LEN(RADIANT_SEC_PROV_S1_PUB_BYTES)
#define RADIANT_SEC_PROV_LABEL_BYTES      32u
/* Byte 31 of a label carries the suite id, 0 for suite 1 (12.1.2). No label
 * text is longer than 30 bytes. */
#define RADIANT_SEC_PROV_LABEL_SUITE_OFF  31u
#define RADIANT_SEC_PROV_MANIFEST_BYTES   54u
#define RADIANT_SEC_PROV_CLOSE_TAIL_BYTES 9u
#define RADIANT_SEC_PROV_NONCE_BYTES      16u
#define RADIANT_SEC_PROV_CONTEXT_BYTES    15u
#define RADIANT_SEC_PROV_CHANNEL_ID_BYTES 4u

/* Manifest offsets this module writes or reads (12.1.5). The rest of the
 * manifest is the glue's. */
#define RADIANT_SEC_PROV_MAN_CLASS        0u
#define RADIANT_SEC_PROV_MAN_VOUCH        1u
#define RADIANT_SEC_PROV_MAN_BOOT_CTR     3u
#define RADIANT_SEC_PROV_MAN_STMT_CTR     7u
#define RADIANT_SEC_PROV_MAN_TICK         19u
#define RADIANT_SEC_PROV_MAN_ACC          23u
#define RADIANT_SEC_PROV_MAN_SIBLING      27u
/* The state epoch (u16 LE): byte 13 of the 19-byte record at offset 31.
 * The session layer reads it from the opening and the close manifest. */
#define RADIANT_SEC_PROV_MAN_EPOCH        44u
/* dev_norm (s8, -128 unavailable): byte 10 of that record. The session layer
 * folds it when the port has no R72 fold for the opening manifest. */
#define RADIANT_SEC_PROV_MAN_DEV_NORM     41u

/* Statement objects (12.1.6) and the close (12.1.11) for a suite with
 * `sig`-byte signatures. The opening statement's device ephemeral key is a
 * session key (P-256 ECDH in every suite), not the suite's. */
#define RADIANT_SEC_PROV_OBJ_PLAIN_LEN(sig) (RADIANT_SEC_PROV_MANIFEST_BYTES + (sig))
#define RADIANT_SEC_PROV_OBJ_OPEN_LEN(sig) \
	(RADIANT_SEC_PROV_MANIFEST_BYTES + RADIANT_SEC_PROV_PUB_C_BYTES + 1u + (sig))
#define RADIANT_SEC_PROV_OBJ_CLOSE_LEN(sig) \
	(RADIANT_SEC_PROV_MANIFEST_BYTES + RADIANT_SEC_PROV_CLOSE_TAIL_BYTES + (sig))

/* Suite 1's objects: 118, 152 and 127 bytes. */
#define RADIANT_SEC_PROV_OBJ_PLAIN_BYTES RADIANT_SEC_PROV_OBJ_PLAIN_LEN(RADIANT_SEC_PROV_S1_SIG_BYTES)
#define RADIANT_SEC_PROV_OBJ_OPEN_BYTES  RADIANT_SEC_PROV_OBJ_OPEN_LEN(RADIANT_SEC_PROV_S1_SIG_BYTES)
#define RADIANT_SEC_PROV_OBJ_CLOSE_BYTES RADIANT_SEC_PROV_OBJ_CLOSE_LEN(RADIANT_SEC_PROV_S1_SIG_BYTES)

/* The page carriage's limit (12.3.5: a u8 length, at most 32 frames). A
 * larger object travels only by large-object carriage (ADR 0030); no
 * suite 1 object ever does. */
#define RADIANT_SEC_PROV_OBJ_MAX_BYTES    190u

/* The largest object of each kind over the suites this build enables. */
#define RADIANT_SEC_PROV_CERT_MAX_BYTES \
	RADIANT_SEC_PROV_CERT_LEN(RADIANT_SEC_PROV_PUB_MAX, RADIANT_SEC_PROV_SIG_MAX)
#define RADIANT_SEC_PROV_OBJ_PLAIN_MAX RADIANT_SEC_PROV_OBJ_PLAIN_LEN(RADIANT_SEC_PROV_SIG_MAX)
#define RADIANT_SEC_PROV_OBJ_OPEN_MAX  RADIANT_SEC_PROV_OBJ_OPEN_LEN(RADIANT_SEC_PROV_SIG_MAX)
#define RADIANT_SEC_PROV_OBJ_CLOSE_MAX RADIANT_SEC_PROV_OBJ_CLOSE_LEN(RADIANT_SEC_PROV_SIG_MAX)

#define RADIANT_SEC_PROV_SUBTYPE_PLAIN    0x00u
#define RADIANT_SEC_PROV_SUBTYPE_OPEN     0x01u
#define RADIANT_SEC_PROV_SUBTYPE_CLOSE    0x02u

/* TBS lengths (12.1.6). */
#define RADIANT_SEC_PROV_TBS_PLAIN_BYTES  140u
#define RADIANT_SEC_PROV_TBS_OPEN_BYTES   237u
#define RADIANT_SEC_PROV_TBS_CLOSE_BYTES  165u
#define RADIANT_SEC_PROV_TBS_MAX_BYTES    237u

/* ── The ANT carriage (12.3) ───────────────────────────────────────────── */

#define RADIANT_SEC_PROV_PAGE_SESSION     0xF5u
#define RADIANT_SEC_PROV_PAGE_FRAME       0xF6u
#define RADIANT_SEC_PROV_PAGE_BYTES       8u

#define RADIANT_SEC_PROV_OP_GET_CERT      1u
#define RADIANT_SEC_PROV_OP_GET_STATEMENT 2u
#define RADIANT_SEC_PROV_OP_RESEND        3u
#define RADIANT_SEC_PROV_OP_OPEN_SESSION  4u
#define RADIANT_SEC_PROV_OP_SESSION_CTL   5u
/* Large-object carriage only (12.3.16, ADR 0030); otherwise an unknown op. */
#define RADIANT_SEC_PROV_OP_GET_SEGMENTS  6u

#define RADIANT_SEC_PROV_KIND_CERT        0u
#define RADIANT_SEC_PROV_KIND_STATEMENT   1u
#define RADIANT_SEC_PROV_KIND_STATUS      2u
#define RADIANT_SEC_PROV_KIND_CLOSE       3u

#define RADIANT_SEC_PROV_ST_BUSY          1u
#define RADIANT_SEC_PROV_ST_NOT_SUPPORTED 2u
#define RADIANT_SEC_PROV_ST_SLOTS_FULL    3u
#define RADIANT_SEC_PROV_ST_RATE_LIMITED  4u

#define RADIANT_SEC_PROV_NS_UNKNOWN_OP    0u
#define RADIANT_SEC_PROV_NS_MALFORMED     1u
#define RADIANT_SEC_PROV_NS_NOT_HELD      2u

/* Fixed carriage timings (12.3.4, 12.3.6); not provisional. */
#define RADIANT_SEC_PROV_PARTIAL_MS       10000u
#define RADIANT_SEC_PROV_DONE_IGNORE_MS   10000u
#define RADIANT_SEC_PROV_HOLD_CAP_MS      300000u
#define RADIANT_SEC_PROV_CLOSE_HOLD_MS    300000u

/* ── State ─────────────────────────────────────────────────────────────── */

enum radiant_sec_prov_state {
	RADIANT_SEC_PROV_OFF = 0,          /* not booted */
	RADIANT_SEC_PROV_UNPROVISIONED,    /* key held, no certificate yet */
	RADIANT_SEC_PROV_ACTIVE,           /* key and matching certificate */
	RADIANT_SEC_PROV_DISABLED_MISMATCH,/* certificate's key is not ours */
	RADIANT_SEC_PROV_DISABLED_NO_KEY,  /* certificate present, key absent */
	RADIANT_SEC_PROV_DISABLED_BAD_CERT,/* stored certificate malformed */
	RADIANT_SEC_PROV_DISABLED_STORAGE, /* a record failed to load/store */
	RADIANT_SEC_PROV_DISABLED_CRYPTO,  /* the backend refused the key */
};

/* True for the states in which the device must behave on the air exactly
 * as one with provenance compiled out (12.1.8 "Boot check", 12.3.9). */
static inline bool radiant_sec_prov_state_is_disabled(enum radiant_sec_prov_state s)
{
	return s >= RADIANT_SEC_PROV_DISABLED_MISMATCH;
}

/* Wipe every RAM-only thing: sessions, keys, transfers, counters. A reboot.
 * The crypto seam's loaded key is the port's to unload. */
void radiant_sec_prov_reset(void);

/*
 * Structural certificate check against our own key (12.1.3, 12.1.4,
 * 12.1.8 "Boot check"): the device's suite in byte 0 (suite 1, 0x01, in
 * every production build; the byte was "version"), assurance level <= 3, a
 * non-empty
 * permitted-profile set with no reserved bit (bits 0..2 name 0x0B, 0x11,
 * and 0x77), a defined equipment type (1..4), a compressed key prefix,
 * and the certificate's device public key byte-equal to `dev_pub_c`. The
 * issuer signature is not checked: the device cannot, and a verifier does.
 * RADIANT_SEC_OK, RADIANT_SEC_EINVAL (malformed) or RADIANT_SEC_EBADMAC
 * (well-formed, another key).
 */
int radiant_sec_prov_cert_check(const uint8_t cert[RADIANT_SEC_PROV_CERT_BYTES],
				const uint8_t dev_pub_c[RADIANT_SEC_PROV_PUB_C_BYTES]);

/*
 * The boot check. `cert` NULL when no "atc" record exists, `dev_pub_c` NULL
 * when no "atk" record exists. Decides the state:
 *   no key, no certificate      -> (the port generates a key first; never
 *                                   reaches here that way)
 *   key, no certificate         -> UNPROVISIONED
 *   key, matching certificate   -> ACTIVE (cert_hash computed here)
 *   key, mismatched certificate -> DISABLED_MISMATCH
 *   key, malformed certificate  -> DISABLED_BAD_CERT
 *   certificate, no key         -> DISABLED_NO_KEY (never a silent re-roll)
 * Returns the state. Calls radiant_sec_prov_crypto_sha256() once.
 */
enum radiant_sec_prov_state radiant_sec_prov_boot(const uint8_t *cert,
						  const uint8_t *dev_pub_c,
						  uint32_t boot_counter);

/* Force a disabled state (a storage or crypto failure the port saw). */
void radiant_sec_prov_disable(enum radiant_sec_prov_state why);

enum radiant_sec_prov_state radiant_sec_prov_state(void);

/* The carriage this device serves on (12.3.11, 12.3.12). */
struct radiant_sec_prov_serve_cfg {
	/* devnum[u16 LE] || devtype (pairing bit clear) || txtype (12.1.1) */
	uint8_t channel_id[RADIANT_SEC_PROV_CHANNEL_ID_BYTES];
	uint8_t floor_t;  /* T code 0..3 */
	uint8_t budget16; /* checkpoint budget, 1/16 page per second */
	/* Weight scales support only stateless plain statements. */
	bool no_sessions;
	/* Optional manifest wait override for devices whose measurement needs
	 * a longer stabilization interval; zero keeps the core's default. */
	uint32_t manifest_wait_ms;
	/* Called at GET_STATEMENT acceptance (the nonce is valid and the
	 * signing job is queued), in the radio event thread. Must not block. */
	void (*statement_accepted)(uint32_t now_ms, void *user);
	void *statement_user;
};

/* Start serving. Refused (RADIANT_SEC_ESTATE) unless ACTIVE, and
 * (RADIANT_SEC_EINVAL) when the channel's device type is not in the
 * certificate's permitted-profile set (12.1.5): such a device would sign
 * statements every verifier rejects. */
int radiant_sec_prov_serve(const struct radiant_sec_prov_serve_cfg *cfg);
void radiant_sec_prov_unserve(void);
bool radiant_sec_prov_serving(void);

/* The serving carriage's floor T code and checkpoint budget (1/16 page per
 * second), for the session layer's set T admission (12.1.10); 0, 0 while
 * not serving. */
void radiant_sec_prov_serve_params(uint8_t *floor_t, uint8_t *budget16);

/* ── Requests in, pages out ────────────────────────────────────────────── */

enum radiant_sec_prov_rx {
	RADIANT_SEC_PROV_RX_NOT_MINE = 0, /* not page 0xF6, or not serving:
					   * the application handles it */
	RADIANT_SEC_PROV_RX_TAKEN,        /* consumed, whatever came of it */
};

/* One received acknowledged frame on the serving channel (8 bytes). */
enum radiant_sec_prov_rx radiant_sec_prov_rx(uint32_t now_ms,
					     const uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES]);

/* Optional Bluetooth carriage. Logical requests use the same op payloads as
 * §12, but bypass ANT frame reassembly. Object reads return canonical signed
 * object bytes, not ANT F6 fragments. This API is serialized by api_lock. */
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
/* Kind 5 carries one large-object segment (12.3.16): object kind, segment
 * index, u16 object length, then up to 256 bytes. */
#define RADIANT_SEC_PROV_BLE_KIND_SEGMENT 5u
#define RADIANT_SEC_PROV_BLE_OBJ_BYTES    (4u + 256u)
#else
#define RADIANT_SEC_PROV_BLE_OBJ_BYTES    RADIANT_SEC_PROV_OBJ_MAX_BYTES
#endif
struct radiant_sec_prov_ble_object {
	uint8_t kind;
	uint8_t subtype;
	uint8_t transfer_id;
	uint16_t len;
	uint8_t bytes[RADIANT_SEC_PROV_BLE_OBJ_BYTES];
};
int radiant_sec_prov_ble_request(uint32_t now_ms, uint8_t op, uint8_t transfer_id,
				const uint8_t *payload, size_t len);
bool radiant_sec_prov_ble_object_peek(uint32_t now_ms,
				      struct radiant_sec_prov_ble_object *out);
void radiant_sec_prov_ble_object_commit(uint32_t now_ms);
#endif

/* The next provenance page, without consuming it: true and `out` filled
 * when one is due. Idempotent until radiant_sec_prov_tx_commit(), so a slot
 * claim that is refused or withdrawn leaks nothing (12.3.12 C5). */
bool radiant_sec_prov_tx_peek(uint32_t now_ms, uint8_t out[RADIANT_SEC_PROV_PAGE_BYTES]);

/* The page last peeked was transmitted. */
void radiant_sec_prov_tx_commit(uint32_t now_ms);

/*
 * The clocked part of the transport without a frame: partial requests and
 * the ignore list expire, holds end (12.3.6), a held close frees its slot
 * and destroys K_v2d after 5 min. radiant_sec_prov_rx() and
 * radiant_sec_prov_tx_peek() run it too, but neither need ever be called
 * (no verifier in range, no slot claimed), so the port calls this while it
 * returns true, about once a second. When it becomes true the core wakes
 * the port through radiant_sec_prov_port_job_signal().
 */
bool radiant_sec_prov_housekeeping(uint32_t now_ms);

/* Lock-free hint, as radiant_sec_prov_tx_hint: nonzero while
 * radiant_sec_prov_housekeeping() has something to time. */
extern volatile uint32_t radiant_sec_prov_timer_hint;

/* Lock-free hint, likewise: nonzero while radiant_sec_prov_job_ready()
 * may be true, so a worker woken only for the clock takes no lock to find
 * there is no job. */
extern volatile uint32_t radiant_sec_prov_job_hint;

/* Lock-free hint for a slot claim: nonzero while anything may be due. A
 * plain word written under the lock, read without it; a stale read costs
 * one locked peek or one slot. */
extern volatile uint32_t radiant_sec_prov_tx_hint;

/* Set (with radiant_sec_prov_tx_hint) by the session layer's latch side,
 * WITHOUT the lock, when a latch left work only the lock can finish (a
 * checkpoint or state notice to MAC); cleared by the session layer under
 * the lock when it takes that work. While it is set the core keeps
 * radiant_sec_prov_tx_hint set, so the next slot claim takes the lock,
 * whose housekeeping runs radiant_sec_prov_port_session_poll(). */
extern volatile uint32_t radiant_sec_prov_session_hint;

/* ── Jobs: the signing work the worker does ────────────────────────────── */

enum radiant_sec_prov_job_kind {
	RADIANT_SEC_PROV_JOB_NONE = 0,
	RADIANT_SEC_PROV_JOB_STATEMENT,
	RADIANT_SEC_PROV_JOB_OPEN,
	RADIANT_SEC_PROV_JOB_CLOSE,
};

struct radiant_sec_prov_job {
	enum radiant_sec_prov_job_kind kind;
	uint8_t  slot;
	uint8_t  req;       /* byte [2] of the request answered */
	int      rc;        /* job_run's result */
	size_t   tbs_len;
	/* An open's verifier key X || Y is tbs[70..133] (12.1.6), not a copy. */
	uint8_t  tbs[RADIANT_SEC_PROV_TBS_MAX_BYTES];
	uint8_t  sig[RADIANT_SEC_PROV_SIG_BYTES];
	uint8_t  eph_pub_c[RADIANT_SEC_PROV_PUB_C_BYTES];
	uint8_t  open_hash[RADIANT_SEC_PROV_HASH_BYTES];
	uint8_t  okm[32];
	uint32_t generation; /* refuses a stale finish after a reset */
};

/* Is a job waiting for the worker? */
bool radiant_sec_prov_job_ready(void);

/*
 * Under the lock: snapshot everything the job needs into `job` (the TBS
 * with the manifest, via radiant_sec_prov_port_manifest()). RADIANT_SEC_OK
 * with a job, RADIANT_SEC_ENOKEY with none waiting, RADIANT_SEC_EAGAIN when
 * the manifest is not ready yet (the latch is waiting for the measurement
 * update covering a boundary crossed less than U ago, 12.1.8 point 3):
 * call again later.
 */
int radiant_sec_prov_job_begin(uint32_t now_ms, struct radiant_sec_prov_job *job);

/* Under the lock: drop the waiting statement or open whose manifest never
 * came (the port gives up after the 12.1.8 signing wait, min(U, 1 s), and
 * a margin): the device leaves SENDING and the request goes unanswered. */
void radiant_sec_prov_job_abandon(void);

/* WITHOUT the lock: the crypto. Touches only `job`. */
void radiant_sec_prov_job_run(struct radiant_sec_prov_job *job);

/* Under the lock: publish the result in one step. Wipes `job`. */
void radiant_sec_prov_job_finish(uint32_t now_ms, struct radiant_sec_prov_job *job);

/* ── Port hooks (direct calls, implemented by the node port) ───────────── */

/*
 * For a statement (plain or session-opening; never a close, whose manifest
 * is taken at acceptance): fill `out` with the manifest as of the last
 * latched tick (12.1.8 point 3: latch every boundary already crossed first).
 * Offsets 3..10 (boot and statement counters) are overwritten by this
 * module. RADIANT_SEC_OK, or RADIANT_SEC_EAGAIN to be asked again while the
 * glue waits for the update covering the last boundary (at most min(U, 1 s)
 * after it).
 */
int radiant_sec_prov_port_manifest(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES]);

/* A job became ready, or something began waiting on a clock (see
 * radiant_sec_prov_housekeeping()): wake the worker. Called under the
 * lock. */
void radiant_sec_prov_port_job_signal(void);

/* ── Sessions (the table; the session layer drives it) ─────────────────── */

enum radiant_sec_prov_slot_state {
	RADIANT_SEC_PROV_SLOT_FREE = 0,
	RADIANT_SEC_PROV_SLOT_OPENING,   /* open accepted, statement signing
					  * or in its first pass */
	RADIANT_SEC_PROV_SLOT_OPEN,
	RADIANT_SEC_PROV_SLOT_CLOSING,   /* close accepted, being signed */
	RADIANT_SEC_PROV_SLOT_HELD,      /* close held (5 min) or released */
	RADIANT_SEC_PROV_SLOT_TERMINAL,  /* ended by a terminal notice not
					  * yet sent in full */
};

enum radiant_sec_prov_slot_state radiant_sec_prov_slot_state(uint8_t slot);

/* ── Port hooks for the session layer (implemented by the node port) ─── */

/*
 * A session-control frame (12.3.3 op 5) for the session layer to verify and
 * act on (12.1.10; provenance package 7a). Called under the lock, only after
 * what needs no key: the frame was exempt from the request-frame bucket, a
 * keepalive for an OPEN slot passed the per-slot limit, the spare sub-op was
 * dropped, a frame naming a slot that is not OPEN was dropped (rule 6)
 * unless the slot is HELD and the frame is a close (rule 6's two
 * exceptions, the duplicate close and the release, apply only then), and a
 * keepalive that radiant_sec_prov_port_ctl_is_duplicate() did not call a
 * duplicate was charged to the per-slot keepalive limit before any CMAC
 * (ruling R59). `st` is OPEN or HELD.
 * True when the session layer took the frame; false counts it as dropped.
 */
bool radiant_sec_prov_port_session_ctl(uint32_t now_ms, uint8_t slot,
				       enum radiant_sec_prov_slot_state st,
				       const uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES]);

/*
 * The no-key duplicate check (12.1.10 rule 3, ruling R59): is `frame` (the
 * whole 8-byte request) an exact duplicate of the last control frame the
 * session layer accepted for `slot`? The session layer holds that frame;
 * the core asks before charging a keepalive to the per-slot limit, so a
 * duplicate costs no allowance. It must not compute a CMAC. Called under
 * the lock, for an OPEN slot's keepalive only. False when nothing was
 * accepted yet. (The C counterpart of the model's SessionHooks.is_duplicate().)
 */
bool radiant_sec_prov_port_ctl_is_duplicate(uint8_t slot,
					     const uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES]);

/* A held close's 5 min hold ended and its slot was freed by housekeeping
 * (12.3.6; no release came). `expiry_ms` is the instant the hold ended (its
 * signing completion + 5 min), which can be earlier than this call, since
 * housekeeping runs about once a second. The session layer drops what it
 * kept for the slot (n_last, 12.1.10 rule 7); the core has already destroyed
 * K_v2d. Called under the lock. */
void radiant_sec_prov_port_close_expired(uint8_t slot, uint32_t expiry_ms);

/* A slot went OPENING -> OPEN: its opening statement's first pass is out,
 * so the session layer sends the start notice, then checkpoints (12.3.6).
 * Called under the lock. */
void radiant_sec_prov_port_slot_open(uint32_t now_ms, uint8_t slot);

/*
 * The opening statement of an OPENING slot was signed and its keys are in
 * place: the session exists from here (12.1.10 "When a session is open";
 * the idle timeout, the lifetime and the state notices run from now).
 * `manifest` is the signed manifest (counters filled in), `t_code` the
 * granted T. Called under the lock from radiant_sec_prov_job_finish(), in
 * the same hold as the signature's publication and so before anything can
 * ask for another manifest (the R72 snapshot's contract,
 * radiant_profile_prov_statement_hist()). Not called for a failed
 * signature, so after an R83 retry it belongs to the retry's manifest.
 */
void radiant_sec_prov_port_session_signed(uint32_t now_ms, uint8_t slot,
					  const uint8_t manifest[RADIANT_SEC_PROV_MANIFEST_BYTES],
					  uint8_t t_code);

/* The clocked part of the session layer (its latch work, the idle timeout,
 * the lifetime, terminal notices): run by every housekeeping pass, under
 * the lock. While any slot is not FREE the core asks the port for a
 * housekeeping pass about once a second (radiant_sec_prov_housekeeping()). */
void radiant_sec_prov_port_session_poll(uint32_t now_ms);

/* The granted T code of an open slot (0..3), 0xFF otherwise. */
uint8_t radiant_sec_prov_slot_t(uint8_t slot);

/* The session keys of an OPENING (signed) or OPEN slot, NULL otherwise.
 * K_v2d stays readable while the slot's close is HELD (12.1.10 rule 7);
 * K_d2v does not. */
const struct radiant_sec_key *radiant_sec_prov_slot_k_d2v(uint8_t slot);
const struct radiant_sec_key *radiant_sec_prov_slot_k_v2d(uint8_t slot);

/*
 * Accept a close for an OPEN slot (12.1.10 rule 5; the session layer has
 * verified the control frame and latched at acceptance, 12.1.8): queue the
 * signed close over `manifest` (the state in effect at acceptance; offsets
 * 3..10 are overwritten here) and `close_tail` (12.1.11). A close never
 * waits for a measurement update, never gets BUSY and is outside the
 * signature rate limit. The slot's K_d2v is destroyed now; K_v2d is kept
 * while the close is held; the slot's held opening statement is released.
 * RADIANT_SEC_EINVAL, with nothing changed, for a manifest failing the
 * class or sibling check (12.1.4, 12.1.5).
 */
int radiant_sec_prov_close_accept(uint32_t now_ms, uint8_t slot,
				  const uint8_t manifest[RADIANT_SEC_PROV_MANIFEST_BYTES],
				  const uint8_t close_tail[RADIANT_SEC_PROV_CLOSE_TAIL_BYTES]);

/* An accepted set T took effect: the slot's T for admission (12.1.10). */
int radiant_sec_prov_slot_set_t(uint8_t slot, uint8_t t_code);

/* F_dev reached on release attempts while the close is held (12.1.10 rule
 * 7): K_v2d destroyed, the held close kept. */
int radiant_sec_prov_slot_drop_v2d(uint8_t slot);

/* Drop every queued session page (and the checkpoint) of `slot`; done by
 * every slot release and end, so a successor's verifier never receives a
 * predecessor's page. radiant_sec_prov_page_queued() counts the copies still
 * to go (a terminal notice is sent in full when it reaches 0). */
void radiant_sec_prov_page_purge(uint8_t slot);
uint32_t radiant_sec_prov_page_queued(uint8_t slot);

/* Release a HELD slot (12.1.10 rule 7, after the session layer verified the
 * release under K_v2d): drop the held close, destroy K_v2d, free the slot. */
int radiant_sec_prov_slot_release(uint8_t slot);

/* End an OPEN or OPENING slot other than by a close (idle, lifetime, F_dev):
 * every key destroyed, its held opening statement released; the slot stays
 * TERMINAL until radiant_sec_prov_slot_terminal_sent(). */
int radiant_sec_prov_slot_end(uint8_t slot);
void radiant_sec_prov_slot_terminal_sent(uint8_t slot);

/*
 * Session pages (12.3.7, 12.3.8). `page` is a finished 8-byte page 0xF5.
 * Classes in their order inside the non-checkpoint share: first-time echoes
 * and final pages, other first-time notices, (object and status frames,
 * which this module queues itself), re-sent replies to duplicate control
 * frames. `copies` is how many times it goes out.
 */
enum radiant_sec_prov_page_class {
	RADIANT_SEC_PROV_CLASS_ECHO_FINAL = 0,
	RADIANT_SEC_PROV_CLASS_NOTICE,
	RADIANT_SEC_PROV_CLASS_DUP_REPLY,
};
int radiant_sec_prov_page_post(enum radiant_sec_prov_page_class cls,
			       const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
			       uint8_t copies);

/*
 * A STATE NOTICE (12.1.9, 12.3.8; ruling R76): a notice page of type 0
 * naming `slot`, posted as CLASS_NOTICE with `copies` copies. A session
 * holds at most one queued state notice: the slot's older one, if any of
 * its copies is still queued, is dropped first, and the new one gets its
 * full set of first-time copies. RADIANT_SEC_EINVAL for a page that is not
 * such a notice, RADIANT_SEC_EAGAIN when the queue is full.
 */
int radiant_sec_prov_state_notice_post(uint8_t slot,
				       const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
				       uint8_t copies);

/*
 * A KEEPALIVE ECHO (12.1.10, 12.3.7; ruling R131): a notice page of type 2
 * naming `slot`, posted as CLASS_ECHO_FINAL with `copies` copies. A slot
 * holds at most one queued keepalive echo: the slot's older one, if any of
 * its copies is still queued, is dropped first, and the new one gets its
 * full set of first-time copies. After a keepalive echo goes out while a
 * keepalive echo is still queued, the next page of the share goes to a
 * waiting notice, close, status or opening statement frame if one is queued
 * (alternation), so valid keepalives on one slot cannot starve the other
 * slot. A close's echo and final page go
 * through radiant_sec_prov_page_post(CLASS_ECHO_FINAL) and keep their rank.
 * RADIANT_SEC_EINVAL for a page that is not such a notice,
 * RADIANT_SEC_EAGAIN when the queue is full.
 */
int radiant_sec_prov_echo_post(uint8_t slot, const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
			       uint8_t copies);

/*
 * A T-CHANGE NOTICE (12.1.10, 12.3.7; ruling R144): a notice page of type 1
 * naming `slot` that answers a set T, posted as CLASS_NOTICE with `copies`
 * copies. A slot holds at most one queued T-change notice: the slot's older
 * one, if any of its copies is still queued, is dropped first, and the new
 * one gets its full set of first-time copies. The start notice and the
 * terminal notice (also type 1) have their own entry points and are never
 * replaced by it. RADIANT_SEC_EINVAL for a page that is not such a notice,
 * RADIANT_SEC_EAGAIN when the queue is full.
 */
int radiant_sec_prov_tchange_post(uint8_t slot, const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
				  uint8_t copies);

/* A refused re-sent reply: the slot's per-interval limit (12.3.10). */
#define RADIANT_SEC_PROV_ELIMIT (-32)

/*
 * A re-sent reply to a duplicate control frame (12.1.10 rule 3;
 * CLASS_DUP_REPLY, which radiant_sec_prov_page_post() refuses): `npages`
 * finished pages, 1 or 2 - the stored echo for a duplicate keepalive, the
 * stored T-change notice for a duplicate set T, the stored echo AND final
 * page, in that order, for a duplicate close - each queued `copies` times.
 * One reply is one charge: at most one per
 * CONFIG_RADIANT_SEC_PROVENANCE_DUP_REPLY_S per slot (12.3.10; exactly the
 * interval after the last is allowed, R60). Over it the post is refused with
 * RADIANT_SEC_PROV_ELIMIT and counted (dup_reply_refused), and the duplicate
 * is ignored. A slot has at most one queued reply; a newer one replaces all
 * of the older one's pages together. When the page queue is full, a post of
 * a higher class evicts a queued re-sent page instead of failing.
 * RADIANT_SEC_EINVAL for a page that does not name `slot` or a bad count,
 * RADIANT_SEC_EAGAIN (nothing changed, nothing charged) when the whole
 * reply does not fit. (The model's queue_duplicate_reply(slot, pages, at).)
 */
int radiant_sec_prov_dup_reply_post(uint32_t now_ms, uint8_t slot,
				    const uint8_t pages[][RADIANT_SEC_PROV_PAGE_BYTES],
				    uint8_t npages, uint8_t copies);

/*
 * A slot's START NOTICE (12.3.6, 12.3.7; ruling R58): a finished notice page
 * of type 1 naming `slot`, posted like radiant_sec_prov_page_post(CLASS_NOTICE)
 * with `copies` copies. When a slot goes OPEN (its opening statement's first
 * pass is out, radiant_sec_prov_port_slot_open()) its checkpoints are held
 * back - radiant_sec_prov_checkpoint_post() still stores them - until the
 * first copy of this page has been transmitted; the session layer (package
 * 7a) must post the start notice through this call, never through
 * radiant_sec_prov_page_post(), or the slot sends no checkpoint at all.
 * RADIANT_SEC_EINVAL for a page that is not such a notice,
 * RADIANT_SEC_ESTATE unless the slot is OPEN and still waiting for it,
 * RADIANT_SEC_EAGAIN when the page queue is full of pages that may not be
 * evicted: the session layer MUST retry the start notice then (the slot's
 * checkpoints wait for it).
 */
int radiant_sec_prov_start_notice_post(uint8_t slot,
				       const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
				       uint8_t copies);

/* A slot's checkpoint page. Replaces that slot's older checkpoint if it has
 * not gone out yet (12.3.7: "the older checkpoint is dropped").
 * RADIANT_SEC_ESTATE unless the slot is OPEN (no checkpoint before the
 * opening statement's first pass ends, 12.3.6, nor after the session). */
int radiant_sec_prov_checkpoint_post(uint8_t slot,
				     const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES]);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
/* Couple the full BLE tuple with the same slot and queue sequence as its
 * compact representation. Bytes are subtype, slot, T, tick, epoch,
 * accumulator and the first eight bytes of CMAC. */
#define RADIANT_SEC_PROV_BLE_CHECKPOINT_BYTES 21u
int radiant_sec_prov_ble_checkpoint_post(
	uint8_t slot, const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
	const uint8_t full[RADIANT_SEC_PROV_BLE_CHECKPOINT_BYTES]);
#endif

/* ── Session MAC inputs (12.1.9); the full 128-bit tag ─────────────────── */

int radiant_sec_prov_mac_checkpoint(const struct radiant_sec_key *k, uint8_t slot,
				    uint32_t tick, uint8_t t_code, uint32_t acc,
				    uint16_t epoch, uint8_t tag[RADIANT_SEC_BLOCK_BYTES]);
int radiant_sec_prov_mac_state(const struct radiant_sec_key *k, uint8_t slot,
			       uint32_t eff_tick, uint16_t epoch,
			       uint8_t tag[RADIANT_SEC_BLOCK_BYTES]);
int radiant_sec_prov_mac_t_change(const struct radiant_sec_key *k, uint8_t slot,
				  uint32_t eff_tick, uint8_t granted_t,
				  uint8_t refused, uint8_t end_reason,
				  uint32_t counter, uint8_t tag[RADIANT_SEC_BLOCK_BYTES]);
int radiant_sec_prov_mac_echo(const struct radiant_sec_key *k, uint8_t slot,
			      uint32_t counter, uint32_t device_time,
			      uint8_t tag[RADIANT_SEC_BLOCK_BYTES]);
int radiant_sec_prov_mac_final(const struct radiant_sec_key *k, uint8_t slot,
			       uint32_t counter, uint32_t device_time,
			       uint32_t acc, uint16_t epoch,
			       uint8_t tag[RADIANT_SEC_BLOCK_BYTES]);
int radiant_sec_prov_mac_control(const struct radiant_sec_key *k, uint8_t sub_op,
				 uint8_t slot, uint8_t t_code, uint32_t counter,
				 uint8_t tag[RADIANT_SEC_BLOCK_BYTES]);

/* ── Introspection (shell, tests) ──────────────────────────────────────── */

struct radiant_sec_prov_stats {
	uint32_t frames_in;       /* 0xF6 frames taken */
	uint32_t frames_dropped;  /* token bucket */
	uint32_t keepalive_limited; /* valid-looking keepalives over the
				     * per-slot limit (ruling R22), dropped
				     * before any CMAC */
	uint32_t status_sent;
	uint32_t status_suppressed;
	uint32_t objects_started;
	uint32_t signatures;
	uint32_t job_failures;
	uint32_t ctl_dropped;     /* session control with no session layer or
				   * no open slot */
	uint32_t partial_timeouts;
	uint32_t pages_out;
	uint32_t holds_expired;   /* held objects dropped by the hold timer */
	uint32_t dup_reply_refused; /* re-sent replies over the per-slot limit */
	uint32_t dup_reply_evicted; /* queued re-sent replies a higher class
				     * displaced from a full queue */
	uint32_t manifest_refused;/* manifests failing the class or sibling
				   * check: nothing signed (12.1.4, 12.1.5) */
};
void radiant_sec_prov_get_stats(struct radiant_sec_prov_stats *out);

/* The certificate held (ACTIVE or UNPROVISIONED with none: false). */
bool radiant_sec_prov_cert(uint8_t out[RADIANT_SEC_PROV_CERT_BYTES]);
uint32_t radiant_sec_prov_boot_counter(void);
uint32_t radiant_sec_prov_statement_counter(void);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)
/*
 * Test images only (CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS): what the
 * frozen-vector harness (radiant/tests/prov_set1_runner.c) needs to apply a
 * vector's inputs that are not Kconfig values of this build.
 *
 * radiant_sec_prov_test_resend_max(): the RESEND cap in place of
 * CONFIG_RADIANT_SEC_PROVENANCE_RESEND_MAX until the next call (vector
 * holds-and-refused-writes raises it to 100). Survives a reset.
 *
 * radiant_sec_prov_test_statement_counter(): set the statement counter
 * (the last value assigned). A scripted vector's close is opaque bytes the
 * session layer hands over and consumes no device counter value; this
 * core signs closes itself, so the harness gives that one value back.
 * (A vector's failed signatures are injected as real backend failures,
 * radiant_sec_prov_crypto_test_fail_signs(), never emulated here.)
 */
void radiant_sec_prov_test_resend_max(uint32_t max);
void radiant_sec_prov_test_statement_counter(uint32_t ctr);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
/* Start carrying `data` (191..LARGE_OBJ_MAX_BYTES) as if a request had
 * produced it: the descriptor on the page carriage, the segments in the
 * large-object store (12.3.16). No production object is that large, so
 * only a test can make one. RADIANT_SEC_EAGAIN while sending. */
int radiant_sec_prov_test_large_object(uint32_t now_ms, uint8_t kind, uint8_t subtype,
				       const uint8_t *data, uint16_t len);
#endif
#endif

/* The 32-byte domain labels (12.1.2), for the session layer and tests. */
enum radiant_sec_prov_label {
	RADIANT_SEC_PROV_LABEL_CERT = 0,
	RADIANT_SEC_PROV_LABEL_BATCH,
	RADIANT_SEC_PROV_LABEL_STMT,
	RADIANT_SEC_PROV_LABEL_STMT_NEG,
	RADIANT_SEC_PROV_LABEL_CLOSE,
	RADIANT_SEC_PROV_LABEL_CLOSE_NEG,
	RADIANT_SEC_PROV_LABEL_REVOKE,
	RADIANT_SEC_PROV_LABEL_KDF,
	RADIANT_SEC_PROV_LABEL_REKEY,
	RADIANT_SEC_PROV_LABEL_ROLLOVER,
	RADIANT_SEC_PROV_LABEL_COUNT,
};
void radiant_sec_prov_label(enum radiant_sec_prov_label which,
			    uint8_t out[RADIANT_SEC_PROV_LABEL_BYTES]);

/* The suite this device's key and certificate belong to (12.1.3, ADR 0030):
 * suite 1 in every production build. The node port loads the key through
 * it and sizes the "atk" and "atc" records from it. */
const struct radiant_sec_prov_suite *radiant_sec_prov_device_suite(void);

/* The label as a signer of suite `suite` uses it (12.1.2): byte 31 is the
 * suite id, except for suite 1 (and the selector value 0), whose labels are
 * the table's bytes unchanged. The session KDF label never carries a suite:
 * it is not a signing label. */
void radiant_sec_prov_label_suite(enum radiant_sec_prov_label which, uint8_t suite,
				  uint8_t out[RADIANT_SEC_PROV_LABEL_BYTES]);

/* SEC 1 2.3.3 point compression of an uncompressed X || Y. */
void radiant_sec_prov_compress(const uint8_t xy[RADIANT_SEC_PROV_PUB_XY_BYTES],
			       uint8_t out[RADIANT_SEC_PROV_PUB_C_BYTES]);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_SEC_PROVENANCE_H_ */
