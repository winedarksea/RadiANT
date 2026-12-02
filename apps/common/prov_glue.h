/* SPDX-License-Identifier: Apache-2.0 */
/*
 * prov_glue.h - device provenance's application glue for a measuring node
 * (apps/trainer, apps/power_meter, and apps/treadmill with provision.conf,
 * whose accumulator counts centimetres: src/treadmill_prov.h): the one
 * measurement-side instance
 * (radiant_profile_provenance.h) under a lock, the energy accumulator's
 * latch hook, the node port's manifest source, and the two slot clients -
 * Bicycle Power's capped seam (radiant_profile_power_set_ext()) and FE-C's
 * slot-3 seam (radiant_profile_fec_tx_set_ext()).
 *
 * Provenance: docs/radiant-security.md section 12 (12.1.8 latch points 1 to
 * 4, 12.3.9 the request intercept, 12.3.11 and 12.3.12 the two carriages)
 * and docs/decisions/0026-device-provenance-decision-gate.md.
 *
 * THREADS AND LOCKS. The measurement-side state is reached from the energy
 * hook (the system workqueue, under the application's accumulator lock), the
 * transmit path (radiant's event thread, at EVENT_TX), the node port's
 * worker (under api_lock, through the manifest source) and the shell. One
 * k_spinlock serialises them all, and nothing is called with it held but the
 * kernel-free radiant_profile_prov_*() calls, the session layer's hooks
 * (which must not block) and the clock read (node_clock_now(), whose
 * k_uptime_ticks() takes the kernel's timer spinlock - a leaf lock that
 * takes nothing else). So it nests inside every other lock and never around
 * one: pw_lock -> spinlock, api_lock -> spinlock, and no path takes a mutex
 * while holding it.
 *
 * THE SLOT CLIENTS NEVER BLOCK. claim() and sent(false) run inside the
 * application's next() - on FE-C under k_sched_lock(), where
 * radiant_profile_fec_tx.h forbids blocking - so claim() only copies a page
 * prov_glue_prefetch() fetched beforehand, under the glue's spinlock. The
 * application calls prov_glue_prefetch() once per slot, BEFORE next() and
 * outside any scheduler lock: it reads the lock-free hint and, only when
 * something is pending, takes api_lock for one locked peek
 * (radiant_node_provenance_tx_peek()). sent(true) - from the application's
 * result() call, after the write and outside the scheduler lock - commits
 * that peek (radiant_node_provenance_tx_commit()); the core voids a commit
 * whose page was replaced meanwhile. A device with no verifier in range
 * takes no lock at all.
 *
 * NO COST WHILE IDLE. With provenance compiled in, ACTIVE and no verifier,
 * the clients' claim() answers false from the hint, so the channel carries
 * exactly what it carries with provenance compiled out (12.3.11 F2, 12.3.12
 * C3); the latch adds work only at the measurement update the device already
 * takes and at transmits while a session is open (none without a verifier).
 */

#ifndef PROV_GLUE_H_
#define PROV_GLUE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_profile_power.h>
#include <radiant/radiant_profile_provenance.h>
#include <radiant/radiant_sec_provenance.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Firmware id variants: RADIANT_PROFILE_PROV_VARIANT_* in
 * radiant_profile_provenance.h, the one registry (ruling R108). */

struct prov_glue_cfg {
	struct radiant_profile_prov_cfg prov;
	/* The serving channel: its radiant_ant number and channel ID
	 * (devnum LE, device type, transmission type, 12.1.1). */
	uint8_t serve_ch;
	uint8_t channel_id[RADIANT_SEC_PROV_CHANNEL_ID_BYTES];
	/* The carriage's provisional floor T and checkpoint budget (12.3.11,
	 * 12.3.12): CONFIG_RADIANT_SEC_PROVENANCE_FEC_* or _BP_*. */
	uint8_t floor_t;
	uint8_t budget16;
};

/*
 * Set the glue up: the measurement-side state from cfg->prov, and the latch
 * hook on `e` (the device's one accumulator). Call with `e` quiescent (before
 * its first update) and the node port initialised. Serves nothing yet.
 * 0, or -EINVAL for a configuration radiant_profile_prov_init() refuses.
 * A second call replaces the first (the unit tests reboot this way).
 */
int prov_glue_init(const struct prov_glue_cfg *cfg, struct radiant_profile_energy *e);

/* True after a successful prov_glue_init(). Every call below is a no-op
 * returning -ENODEV (or false) before it. */
bool prov_glue_ready(void);

/* Serve on the configured channel (radiant_node_provenance_serve()):
 * RADIANT_SEC_ESTATE unless the node port is ACTIVE. Install the slot client
 * after this succeeds. On success the session layer
 * (radiant_sec_prov_session.h, package 7a) is attached too: its port is this
 * glue's spinlock, clock, sessions-open flag, R72 fold, last latch and
 * close latch; the measurement side's hooks hand it every latched boundary
 * and state change; the node port's six session handlers are installed. */
int prov_glue_serve(void);

/* Stop serving (radiant_node_provenance_quiesce()): everything queued or
 * held is dropped, and the intercept no longer takes frames. */
void prov_glue_unserve(void);

bool prov_glue_serving(void);

/* The request intercept (12.3.9): call it first for an acknowledged data
 * frame on the serving channel, before any control-page handling. True:
 * a provenance request, consumed. */
bool prov_glue_intercept(uint8_t ch, const uint8_t *frame, size_t len);

/* Latch point 2: call at each EVENT_TX on the serving channel. Lock-free and
 * immediate while no session is open. */
void prov_glue_transmit(void);

/* Latch point 4 and its relatives (radiant_profile_provenance.h). */
int prov_glue_change(const struct radiant_profile_prov_fields *val, uint32_t mask);
int prov_glue_calibrate(uint8_t method, bool over_air);
int prov_glue_dev_norm(int8_t value);
void prov_glue_settings_event(void);

/* The session layer's seam. Package 7a's session layer reaches the same
 * state through the port prov_glue_serve() attaches (so it can act inside
 * this glue's spinlock); these stay for a session layer of another kind and
 * for tests. Calling set_sessions_open() or set_hooks() while serving would
 * override the attached session layer. */
void prov_glue_set_sessions_open(bool open);
void prov_glue_set_hooks(const struct radiant_profile_prov_hooks *hooks);
int prov_glue_close(uint8_t man[RADIANT_PROFILE_PROV_MANIFEST_BYTES], uint32_t *device_time,
		    uint32_t *acc);
bool prov_glue_statement_hist(struct radiant_profile_prov_hist *out);

/* A consistent copy of the measurement-side state (shell, tests). False
 * before prov_glue_init(). */
bool prov_glue_snapshot(struct radiant_profile_prov *out);

/* The settings record in effect now (shell). */
bool prov_glue_settings_now(uint8_t out[RADIANT_PROFILE_PROV_SETTINGS_BYTES]);

/* The slot clients. Install at most one, on the serving channel, after
 * prov_glue_serve() succeeds, and call prov_glue_prefetch() once per slot
 * before that channel's next() (see THE SLOT CLIENTS NEVER BLOCK above). */
void prov_glue_prefetch(void);

extern const struct radiant_profile_power_ext prov_glue_power_ext;
extern const struct radiant_profile_fec_tx_ext prov_glue_fec_ext;

/* 12.1.5's firmware id from a dotted "major.minor.patch" version (the
 * product record's DIS revision string; missing parts read 0), a variant
 * from the registry and a build id (ruling R108: CONFIG_PROV_GLUE_BUILD_ID,
 * default 0). */
void prov_glue_firmware_id(const char *version, uint8_t variant, uint32_t build_id,
			   uint8_t out[RADIANT_PROFILE_PROV_FIRMWARE_BYTES]);

/*
 * Certificate replacement for the shell's `prov cert <hex>`: check the
 * certificate against the device key first (a malformed one or another
 * device's is refused with every channel still running), then stop
 * serving, ask the application to close every channel
 * (prov_glue_app_close_channels()), wait for the radio to go quiet, and
 * write the record (radiant_node_provenance_cert_replace(), which refuses
 * otherwise: no flash write under an open channel, 12.1.8). The caller
 * reboots on success.
 */
int prov_glue_cert_write(const uint8_t cert[RADIANT_SEC_PROV_CERT_BYTES]);

/* Provided by the application: close every channel it opened (asynchronous
 * closes are fine; prov_glue_cert_write() waits). The weak default refuses
 * with -ENOTSUP. */
int prov_glue_app_close_channels(void);

#ifdef __cplusplus
}
#endif

#endif /* PROV_GLUE_H_ */
