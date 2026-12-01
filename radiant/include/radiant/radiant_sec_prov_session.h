/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec_prov_session.h - device provenance's session layer: session
 * control, checkpoints, notices, the T schedule and the signed close.
 *
 * Provenance: docs/radiant-security.md section 12 (12.1.7 to 12.1.11: the
 * session messages and MAC inputs, session control and its counter rules,
 * the session lifetime, admission and set T, the signed close; 12.3.6 to
 * 12.3.8: the start notice, session pages and their repeats; rulings R58 to
 * R83 written into it) and docs/decisions/0026-device-provenance-decision-gate.md.
 * tools/ant_provenance_session.py (package 4b-device) is the reference
 * model this file must match, page for page (the differential vectors,
 * radiant/tests/prov_session_vectors.h). Public sources only: NIST SP
 * 800-38B (AES-CMAC, through radiant_sec_cmac()).
 *
 * WHAT THIS IS. The kernel-free session half the device core
 * (radiant_sec_provenance.h) leaves to "the session layer": it verifies
 * session-control frames under K_v2d (one candidate in a window of 8, one
 * CMAC, the keyless duplicate rule with stored replies, F_dev, a close
 * never refused, the held close's release), answers them (time echo,
 * T-change notice, echo and final page and the signed close), computes the
 * checkpoints and state notices at the latch, sends the start notice and
 * the terminal notices, and runs the idle timeout and the lifetime. It
 * names no profile field: every value it needs from the measurement side
 * reaches it as a plain integer or through the port below.
 *
 * TWO LOCKS, TWO HALVES. The latch side - radiant_sec_prov_session_latched()
 * and radiant_sec_prov_session_state_changed() - runs inside the
 * measurement side's lock (apps/common/prov_glue.c's spinlock: the hooks
 * of radiant_profile_prov_hooks), from whatever thread latched. It only
 * copies and decides with integers: it never blocks, takes no lock and runs
 * no AES. What it leaves to MAC (one checkpoint and one state notice per
 * slot, the newest; the core keeps only the newest anyway, 12.3.7, R76) is
 * finished by radiant_sec_prov_session_poll(), under api_lock, which the
 * core runs at every housekeeping pass (every received frame, every slot
 * claim, about once a second while a slot is in use). Every other entry
 * point runs under api_lock and takes the measurement side's lock through
 * the port, only for the fields both halves share. Lock order: api_lock ->
 * the port's lock, never the reverse.
 *
 * Compiled only with CONFIG_RADIANT_SEC_PROVENANCE.
 */

#ifndef RADIANT_SEC_PROV_SESSION_H_
#define RADIANT_SEC_PROV_SESSION_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_sec_provenance.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 12.1.9 terminal-notice end reasons. */
#define RADIANT_SEC_PROV_END_NONE     0u
#define RADIANT_SEC_PROV_END_F_DEV    1u
#define RADIANT_SEC_PROV_END_IDLE     2u
#define RADIANT_SEC_PROV_END_LIFETIME 3u

/* 12.3.7 repeats: a notice 3 or 4 times, an echo 2 or 3, a final page 1 to
 * 3 (the reference model's defaults); a re-sent reply once. */
#define RADIANT_SEC_PROV_NOTICE_COPIES 4u
#define RADIANT_SEC_PROV_ECHO_COPIES   3u
#define RADIANT_SEC_PROV_FINAL_COPIES  3u

/* 12.1.10: 300 s idle, 8 h lifetime (normative), in counts of the device's
 * 32,768 Hz clock. */
#define RADIANT_SEC_PROV_IDLE_COUNTS     (300u * 32768u)
#define RADIANT_SEC_PROV_LIFETIME_COUNTS (8u * 3600u * 32768u)

/* The R72 fold the close tail reports (12.1.11): the OR of every vouch
 * byte since the opening manifest's tick, and the lowest and highest
 * AVAILABLE dev_norm (-128 while none), and whether one was unavailable. */
struct radiant_sec_prov_hist {
	uint8_t vouch;
	int8_t  dn_low;
	int8_t  dn_high;
	bool    dn_unavailable;
};

/*
 * What the session layer needs from the measurement side. `lock` and
 * `unlock` are its serialisation (a spinlock: they nest inside api_lock).
 * `now` is the device's one clock, in counts of 1/32768 s (12.1.8: C64 is
 * count >> 9, the tick count >> 16); called WITHOUT the lock. The other
 * four are called WITH the lock held (they must not take it):
 *   sessions_open   latch point 2's input (12.1.8): true from the signing
 *                   of an opening statement until no session is open;
 *   statement_hist  the R72 fold of the last statement manifest produced
 *                   (radiant_profile_prov_statement_hist());
 *   last_latch      the next boundary to latch (the last latched tick plus
 *                   one) and the epoch and first affected tick of the last
 *                   latched boundary;
 *   close_latch     the close's latch at `now` (12.1.8 "Close": every
 *                   crossed boundary with no wait, then the manifest in
 *                   effect, device_time and E(now)); 0 or an error.
 */
struct radiant_sec_prov_session_port {
	unsigned int (*lock)(void *user);
	void (*unlock)(unsigned int key, void *user);
	uint64_t (*now)(void *user);
	void (*sessions_open)(bool open, void *user);
	bool (*statement_hist)(struct radiant_sec_prov_hist *out, void *user);
	void (*last_latch)(uint32_t *next_tick, uint16_t *epoch, uint32_t *first_affected,
			   void *user);
	int (*close_latch)(uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES], uint32_t *device_time,
			   uint32_t *acc, void *user);
	bool one_second_ticks; /* Bluetooth carriage grid; false keeps ANT's 2 s tick */
	void *user;
};

/* Attach the measurement side (NULL detaches). Either way every session's
 * state is dropped: call it when serving starts or stops, with the core
 * reset beside it. Under api_lock. */
void radiant_sec_prov_session_attach(const struct radiant_sec_prov_session_port *port);

/* ── The latch side: called WITH the port's lock held ─────────────────── */

/* A boundary was latched (12.1.8): tick n, E(B(n)), the epoch latched with
 * it and that epoch's first affected tick. State notices for every open
 * session that sees a new epoch; the checkpoint at a grid tick of an OPEN
 * session's T (12.1.9), with the T schedule applied (R64). */
void radiant_sec_prov_session_latched(uint32_t tick, uint32_t energy, uint16_t epoch,
				      uint32_t first_affected);

/* Vouch or dev_norm (or any settings field) changed: every open session
 * folds the state now into its "since open" (R72, 12.1.11). */
void radiant_sec_prov_session_state_changed(uint8_t vouch, int8_t dev_norm);

/* ── The node port's handlers: called under api_lock ──────────────────── */

bool radiant_sec_prov_session_ctl(uint32_t now_ms, uint8_t slot,
				  enum radiant_sec_prov_slot_state st,
				  const uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES]);
bool radiant_sec_prov_session_is_duplicate(uint8_t slot,
					   const uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES]);
void radiant_sec_prov_session_slot_open(uint32_t now_ms, uint8_t slot);
void radiant_sec_prov_session_close_expired(uint8_t slot, uint32_t expiry_ms);
void radiant_sec_prov_session_signed(uint32_t now_ms, uint8_t slot,
				     const uint8_t manifest[RADIANT_SEC_PROV_MANIFEST_BYTES],
				     uint8_t t_code);
void radiant_sec_prov_session_poll(uint32_t now_ms);

/* ── Introspection (shell, tests); under api_lock ──────────────────────── */

enum radiant_sec_prov_sess_state {
	RADIANT_SEC_PROV_SESS_FREE = 0,
	RADIANT_SEC_PROV_SESS_OPENING,  /* signed, first pass going out */
	RADIANT_SEC_PROV_SESS_OPEN,
	RADIANT_SEC_PROV_SESS_HELD,     /* close accepted: n_last, the stored
					 * echo and final page, the failures */
	RADIANT_SEC_PROV_SESS_TERMINAL, /* terminal notice going out */
};

struct radiant_sec_prov_session_info {
	enum radiant_sec_prov_sess_state state;
	uint32_t n_last;
	uint8_t  fails;
	uint8_t  t_code;       /* the T applied at the latches */
	uint8_t  latest_t;     /* the latest grant's, in effect or pending */
	uint8_t  grants;       /* grants not yet applied (R64) */
	uint32_t first_tick;   /* the first checkpoint's tick (OPEN) */
	struct radiant_sec_prov_hist hist;
};
bool radiant_sec_prov_session_info(uint8_t slot, struct radiant_sec_prov_session_info *out);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
/* Bluetooth-only full-semantic checkpoint. The byte string is
 * [subtype=1,slot,T,tick:u32le,epoch:u16le,accumulator:u32le,tag[0:8]].
 * One newest checkpoint per slot is retained, matching the ANT queue's
 * replacement rule while leaving its compact page intact. */
#define RADIANT_SEC_PROV_BLE_CHECKPOINT_BYTES 21u
bool radiant_sec_prov_session_ble_checkpoint_pop(
	uint8_t out[RADIANT_SEC_PROV_BLE_CHECKPOINT_BYTES]);
#endif

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_SEC_PROV_SESSION_H_ */
