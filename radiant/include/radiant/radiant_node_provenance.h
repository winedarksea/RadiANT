/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_node_provenance.h - device provenance's node port: the records,
 * the boot sequence, the worker thread and the request intercept.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 (12.1.8 "Boot check",
 * 12.3.9 the request intercept) and docs/decisions.md#adr-0026; the design's
 * "Code structure" (Storage, Threading).
 *
 * The node port is the kernel half of src/radiant_sec_provenance.c:
 *
 *   - BOOT (radiant_node_provenance_init()), synchronous, before any channel
 *     opens (at SYS_INIT APPLICATION with CONFIG_RADIANT_SEC_PROVENANCE_BOOT_INIT):
 *     loads "atk", "atc", "atb"; on a first boot generates the device key and
 *     writes "atk"; checks that the certificate's key is the stored key; and
 *     increments "atb". "Certificate present, key absent" disables
 *     provenance, never a silent re-roll. A disabled device behaves on the air
 *     exactly as one with provenance compiled out, and says why on the console.
 *   - THE WORKER (preemptible, CONFIG_RADIANT_SEC_PROVENANCE_PRIORITY, below
 *     radiant's event thread) does the PSA work only: it snapshots the job
 *     under api_lock, releases the lock for the signature, and publishes the
 *     result under the lock in one step. It never writes flash.
 *   - THE INTERCEPT (radiant_node_provenance_intercept()) is what an
 *     application's radiant_ant_on_message() calls first for an acknowledged
 *     data frame on its serving channel, before its control-page handling
 *     (queue_control_page() in apps/trainer and apps/treadmill), so page 71
 *     never sees a provenance request (12.3.9). True: the frame was a
 *     provenance request and is consumed. False: handle it as before.
 *
 * FLASH. The only writes are at init (the key on a first boot, the boot
 * counter) and radiant_node_provenance_cert_replace(), which refuses unless
 * the application has declared every channel closed. No flash write happens
 * under an open channel (12.1.8): on nRF52840 an NVS erase halts the CPU for
 * about 85 ms.
 */

#ifndef RADIANT_NODE_PROVENANCE_H_
#define RADIANT_NODE_PROVENANCE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_sec_provenance.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The glue's manifest source (radiant/src/profiles/): fill all 54 bytes as of
 * the last latched tick, latching every crossed boundary first (12.1.8 point
 * 3). Called on the worker under api_lock. RADIANT_SEC_EAGAIN asks to be
 * called again shortly (the covering update is due).
 */
typedef int (*radiant_node_provenance_manifest_fn)(
	uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES], void *ctx);

/* The boot sequence. Idempotent within a boot only in the sense that a second
 * call re-runs it (the unit tests' reboot); an application calls it once,
 * before opening any channel, or leaves it to SYS_INIT. Returns the state. */
enum radiant_sec_prov_state radiant_node_provenance_init(void);

enum radiant_sec_prov_state radiant_node_provenance_state(void);

/*
 * Serve provenance on channel `ch` (the radiant_ant channel number) with the
 * carriage `cfg` and the glue's manifest source. From here on the radio is
 * live as far as this port knows, so certificate replacement is refused until
 * radiant_node_provenance_quiesce(). RADIANT_SEC_ESTATE unless ACTIVE;
 * RADIANT_SEC_EINVAL for a device type outside the certificate's set.
 */
int radiant_node_provenance_serve(uint8_t ch, const struct radiant_sec_prov_serve_cfg *cfg,
				  radiant_node_provenance_manifest_fn fn, void *ctx);

/* The application has closed every channel (before a certificate write and
 * the reboot that follows it). Stops serving. */
void radiant_node_provenance_quiesce(void);

/* See the header comment. `frame` is the 8-byte payload of an acknowledged
 * (or extended acknowledged) data message on channel `ch`. Event-thread
 * context, outside api_lock (it takes the lock itself only for a 0xF6 frame
 * on the serving channel). */
bool radiant_node_provenance_intercept(uint8_t ch, const uint8_t *frame, size_t len);

/* The slot claim's side (the glue): the lock-free hint, then a locked peek
 * and commit (radiant_sec_prov_tx_peek()/_commit()). */
bool radiant_node_provenance_tx_pending(void);
bool radiant_node_provenance_tx_peek(uint8_t out[RADIANT_SEC_PROV_PAGE_BYTES]);
void radiant_node_provenance_tx_commit(void);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
#include <radiant/radiant_sec_prov_lobj.h>
/* The large-object carriage's side (12.3.16): the transfer channel's
 * driver asks whether an object is held and on which channel, then takes
 * one segment burst at a time (peek, send, commit), each under api_lock. */
bool radiant_node_provenance_lobj_chan(struct radiant_sec_prov_lobj_chan *out);
size_t radiant_node_provenance_lobj_peek(uint8_t *out, size_t cap);
void radiant_node_provenance_lobj_commit(void);
#endif

/* Bluetooth carriage adapter. The request is a complete logical §12
 * payload; the core maps it to its request parser under api_lock. */
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
int radiant_node_provenance_ble_request(uint8_t op, uint8_t transfer_id,
				       const uint8_t *payload, size_t len);
/* Copy and commit atomically under api_lock. A failed BLE notification may
 * lose this best-effort proof packet; it cannot commit a newer ANT object. */
bool radiant_node_provenance_ble_object_take(struct radiant_sec_prov_ble_object *out);
#endif

/* The device public key (compressed), for provisioning. RADIANT_SEC_ENOKEY
 * when no key is held. */
int radiant_node_provenance_pubkey(uint8_t pub_c[RADIANT_SEC_PROV_PUB_C_BYTES]);

/*
 * Write a new "atc" (certificate replacement, key kept). Refused with
 * RADIANT_SEC_ESTATE unless every channel is closed (no serve() since init,
 * or quiesce() since), RADIANT_SEC_ENOKEY without a key, RADIANT_SEC_EINVAL
 * for a malformed certificate and RADIANT_SEC_EBADMAC for one carrying another
 * key - which the next boot would refuse anyway. Takes effect at the next
 * boot; the caller reboots.
 */
int radiant_node_provenance_cert_replace(const uint8_t cert[RADIANT_SEC_PROV_CERT_BYTES]);

struct radiant_node_provenance_stats {
	uint32_t lock_takes;   /* radiant_ant_provenance_locked() calls */
	uint32_t nvm_writes;   /* stores this port made */
	uint32_t jobs;         /* jobs the worker ran */
	uint32_t intercepted;  /* frames the intercept consumed */
	uint32_t housekeeping; /* clocked passes the worker ran without a frame */
	uint32_t ctl_offered;  /* session-control frames offered to the session
				* layer (taken only by a registered handler,
				* radiant_node_provenance_set_session_ctl_fn()) */
	uint32_t slots_opened; /* OPENING -> OPEN notifications */
};
void radiant_node_provenance_get_stats(struct radiant_node_provenance_stats *out);

/*
 * Every radiant_node_provenance_set_*_fn() below swaps its handler under
 * api_lock (never while a core call is using it) and returns the handler it
 * replaced, so a test can put it back.
 */

/*
 * The session layer's no-key duplicate check (12.1.10 rule 3, ruling R59),
 * behind radiant_sec_prov_port_ctl_is_duplicate(): true when `frame` is an
 * exact duplicate of the last control frame accepted for `slot`. Called
 * under api_lock; must not compute a CMAC. NULL (the default) means nothing
 * is ever a duplicate. Package 7a registers it; the tests use it too.
 */
typedef bool (*radiant_node_provenance_ctl_dup_fn)(uint8_t slot, const uint8_t frame[8]);
radiant_node_provenance_ctl_dup_fn
radiant_node_provenance_set_ctl_duplicate_fn(radiant_node_provenance_ctl_dup_fn fn);

/*
 * The session layer's handler behind radiant_sec_prov_port_close_expired():
 * a held close's slot was freed by its 5 min hold, which ended at
 * `expiry_ms` (k_uptime_get_32() time base). Called under api_lock. NULL
 * (the default) ignores it. Package 7a registers it; the tests too.
 */
typedef void (*radiant_node_provenance_close_expired_fn)(uint8_t slot, uint32_t expiry_ms);
radiant_node_provenance_close_expired_fn
radiant_node_provenance_set_close_expired_fn(radiant_node_provenance_close_expired_fn fn);

/*
 * The session layer's handler behind radiant_sec_prov_port_session_ctl(): a
 * session-control frame that passed the core's keyless rules (see that
 * hook), for the session layer to verify under the slot's K_v2d and act on.
 * Called under api_lock; true when it took the frame. NULL (the default)
 * takes nothing. Package 7a registers it; the tests too.
 */
typedef bool (*radiant_node_provenance_session_ctl_fn)(uint32_t now_ms, uint8_t slot,
							enum radiant_sec_prov_slot_state st,
							const uint8_t frame[8]);
radiant_node_provenance_session_ctl_fn
radiant_node_provenance_set_session_ctl_fn(radiant_node_provenance_session_ctl_fn fn);

/*
 * The session layer's handler behind radiant_sec_prov_port_slot_open(): the
 * slot went OPENING -> OPEN at `now_ms` (its opening statement's first pass
 * is out), so the session layer sends the start notice (12.3.6). Called
 * under api_lock. NULL (the default) ignores it. Package 7a registers it;
 * the tests too.
 */
typedef void (*radiant_node_provenance_slot_open_fn)(uint32_t now_ms, uint8_t slot);
radiant_node_provenance_slot_open_fn
radiant_node_provenance_set_slot_open_fn(radiant_node_provenance_slot_open_fn fn);

/*
 * The session layer's handlers behind radiant_sec_prov_port_session_signed()
 * (the opening statement of a slot was signed: the session exists) and
 * radiant_sec_prov_port_session_poll() (every housekeeping pass). Called
 * under api_lock. NULL (the default) ignores them.
 */
typedef void (*radiant_node_provenance_session_signed_fn)(uint32_t now_ms, uint8_t slot,
							   const uint8_t manifest[54],
							   uint8_t t_code);
radiant_node_provenance_session_signed_fn
radiant_node_provenance_set_session_signed_fn(radiant_node_provenance_session_signed_fn fn);

typedef void (*radiant_node_provenance_session_poll_fn)(uint32_t now_ms);
radiant_node_provenance_session_poll_fn
radiant_node_provenance_set_session_poll_fn(radiant_node_provenance_session_poll_fn fn);

/*
 * Install (true) or remove (false) the session layer
 * (radiant_sec_prov_session.h, package 7a) behind all six handlers above:
 * session control, the duplicate check, slot open, close expiry, signed and
 * poll. The measurement side attaches its port to the session layer
 * itself (radiant_sec_prov_session_attach(); apps/common/prov_glue.c does
 * both when it starts serving).
 */
void radiant_node_provenance_use_session_layer(bool on);

#if defined(CONFIG_INIT_STACKS) && defined(CONFIG_THREAD_STACK_INFO)
/* The worker stack's never-used bytes (the hardware ztest's stack-margin
 * assert; phase C sizes CONFIG_RADIANT_SEC_PROVENANCE_STACK_SIZE from it). */
int radiant_node_provenance_worker_stack_unused(size_t *unused);
#endif

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_NODE_PROVENANCE_H_ */
