/* SPDX-License-Identifier: Apache-2.0 */
/*
 * prov_glue.c - device provenance's application glue for a power node. See
 * prov_glue.h.
 *
 * Provenance: docs/radiant-security.md section 12 (12.1.8, 12.3.9, 12.3.11,
 * 12.3.12) and docs/decisions/0026-device-provenance-decision-gate.md.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/util.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_profile_provenance.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_prov_session.h>

#include "node_clock.h"
#include "prov_glue.h"

/* How long prov_glue_cert_write() waits for the channels to close. */
#define CERT_QUIET_POLL_MS 20
#define CERT_QUIET_TRIES   100

static struct k_spinlock lock;
static struct radiant_profile_prov g;
/* What serving needs from the configuration (the rest went into `g`). */
static struct radiant_sec_prov_serve_cfg serve_cfg;
static uint8_t serve_ch;
static volatile bool ready;
static volatile bool served;

/* THE SLOT CLIENTS NEVER BLOCK (prov_glue.h): the page prov_glue_prefetch()
 * peeked, under the spinlock, for the claim to copy. */
static uint8_t pf_page[RADIANT_SEC_PROV_PAGE_BYTES];
static bool    pf_valid;

/* ── The latch hook (12.1.8 point 1) ───────────────────────────────────── */

static void energy_hook(const struct radiant_profile_energy *e,
			const struct radiant_profile_energy_update *u, void *user)
{
	k_spinlock_key_t key;
	int rc;

	ARG_UNUSED(user);
	key = k_spin_lock(&lock);
	rc = radiant_profile_prov_update(&g, e, u, node_clock_now());
	k_spin_unlock(&lock, key);
	/* E(B(n)) refused: the glue is faulted and signs nothing from here on
	 * (radiant_profile_prov_manifest() answers -EIO). Loud in a debug
	 * build: the accumulator was driven in a way the latch cannot follow. */
	__ASSERT(rc != -EIO, "provenance: E(B(n)) refused at the latch");
	ARG_UNUSED(rc);
}

/* ── The node port's manifest source (12.1.8 point 3) ──────────────────── */

static int manifest_fn(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES], void *ctx)
{
	k_spinlock_key_t key;
	int rc;

	ARG_UNUSED(ctx);
	key = k_spin_lock(&lock);
	rc = radiant_profile_prov_manifest(&g, node_clock_now(), out, NULL);
	k_spin_unlock(&lock, key);
	if (rc == 0) {
		return RADIANT_SEC_OK;
	}
	if (rc == -EAGAIN) {
		/* The covering update is due within min(U, 1 s); the worker
		 * asks again. */
		return RADIANT_SEC_EAGAIN;
	}
	/* Faulted: never sign (12.1.8: every signed accumulator is the one
	 * latched at the instant it names). */
	return RADIANT_SEC_ESTATE;
}

/* ── The slot clients ───────────────────────────────────────────────────── */

void prov_glue_prefetch(void)
{
	uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES];
	bool got = false;
	k_spinlock_key_t key;

	/* The hint first, with no lock: idle costs nothing. */
	if (served && radiant_node_provenance_tx_pending()) {
		got = radiant_node_provenance_tx_peek(page);
	}
	key = k_spin_lock(&lock);
	pf_valid = got;
	if (got) {
		memcpy(pf_page, page, sizeof(pf_page));
	}
	k_spin_unlock(&lock, key);
}

/* The claim: a copy of the prefetched page, never a lock that blocks. The
 * core keeps the page until it is committed (a peek consumes nothing). */
static bool claim_copy(uint8_t *body)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	bool got = pf_valid;

	if (got) {
		memcpy(body, pf_page, sizeof(pf_page));
	}
	k_spin_unlock(&lock, key);
	return got;
}

static void sent_commit(bool transmitted)
{
	k_spinlock_key_t key;

	/* A refused write leaves the page the core's to send again; the
	 * commit checks the page it peeked is still the one held, so a page
	 * replaced between the peek and the transmit is not accounted. Only
	 * true commits (from the application's result(), outside any scheduler
	 * lock): a false sent() comes from inside next() and takes no lock. */
	if (!transmitted) {
		return;
	}
	key = k_spin_lock(&lock);
	pf_valid = false;
	k_spin_unlock(&lock, key);
	radiant_node_provenance_tx_commit();
}

/* Bicycle Power (12.3.12): the seam asks only on a slot C1, C2 and C4
 * permit; the core picks the page (12.3.8). */
static bool pw_claim(uint32_t m, uint8_t *body, void *user)
{
	ARG_UNUSED(m);
	ARG_UNUSED(user);
	return claim_copy(body);
}

static void pw_sent(bool transmitted, void *user)
{
	ARG_UNUSED(user);
	sent_commit(transmitted);
}

const struct radiant_profile_power_ext prov_glue_power_ext = {
	.claim = pw_claim,
	.sent = pw_sent,
	.user = NULL,
};

/* FE-C (12.3.11): claim() is a peek asked on every available slot 3,
 * including those F3 then gives to page 71 or an on-request page (those
 * answer sent(false) at once). */
static bool fec_claim(uint8_t *body, void *user)
{
	ARG_UNUSED(user);
	return claim_copy(body);
}

static void fec_sent(const uint8_t *body, bool transmitted, void *user)
{
	ARG_UNUSED(body);
	ARG_UNUSED(user);
	sent_commit(transmitted);
}

const struct radiant_profile_fec_tx_ext prov_glue_fec_ext = {
	.claim = fec_claim,
	.sent = fec_sent,
	.user = NULL,
};

/* ── The session layer (package 7a) ─────────────────────────────────────── */

/* The measurement side's half of the session layer's port
 * (radiant_sec_prov_session.h): this glue's spinlock, the device clock, and
 * four calls the session layer makes with that lock held. */
static unsigned int sess_lock(void *user)
{
	ARG_UNUSED(user);
	return k_spin_lock(&lock).key;
}

static void sess_unlock(unsigned int k, void *user)
{
	k_spinlock_key_t key = { .key = k };

	ARG_UNUSED(user);
	k_spin_unlock(&lock, key);
}

static uint64_t sess_now(void *user)
{
	ARG_UNUSED(user);
	return node_clock_now();
}

static void sess_open(bool open, void *user)
{
	ARG_UNUSED(user);
	radiant_profile_prov_set_sessions_open(&g, open);
}

static bool sess_hist(struct radiant_sec_prov_hist *out, void *user)
{
	struct radiant_profile_prov_hist h;
	bool ok;

	ARG_UNUSED(user);
	ok = radiant_profile_prov_statement_hist(&g, &h);
	out->vouch = h.vouch;
	out->dn_low = h.dn_low;
	out->dn_high = h.dn_high;
	out->dn_unavailable = h.dn_unavailable;
	return ok;
}

static uint16_t set_epoch(const uint8_t *rec)
{
	return (uint16_t)(rec[RADIANT_PROFILE_PROV_SET_EPOCH] |
			  (rec[RADIANT_PROFILE_PROV_SET_EPOCH + 1u] << 8));
}

static uint32_t set_first(const uint8_t *rec)
{
	const uint8_t *p = rec + RADIANT_PROFILE_PROV_SET_FIRST_TICK;

	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static void sess_last(uint32_t *next_tick, uint16_t *epoch, uint32_t *first, void *user)
{
	const struct radiant_profile_prov_latched *lt = radiant_profile_prov_last(&g);

	ARG_UNUSED(user);
	*next_tick = (uint32_t)g.next_n;
	*epoch = set_epoch(lt->settings);
	*first = set_first(lt->settings);
}

static int sess_close(uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES], uint32_t *dt,
		      uint32_t *acc, void *user)
{
	ARG_UNUSED(user);
	return radiant_profile_prov_close(&g, node_clock_now(), man, dt, acc);
}

static struct radiant_sec_prov_session_port sess_port = {
	.lock = sess_lock,
	.unlock = sess_unlock,
	.now = sess_now,
	.sessions_open = sess_open,
	.statement_hist = sess_hist,
	.last_latch = sess_last,
	.close_latch = sess_close,
	.user = NULL,
};

/* The measurement side's hooks, called inside this glue's spinlock: they
 * hand plain integers to the session layer's latch side, which only copies
 * and decides (no lock, no AES). */
static void hook_latched(const struct radiant_profile_prov_latched *lt, void *user)
{
	ARG_UNUSED(user);
	radiant_sec_prov_session_latched(lt->tick, lt->energy, set_epoch(lt->settings),
					 set_first(lt->settings));
}

static void hook_state(uint64_t at, uint8_t vouch, int8_t dev_norm, void *user)
{
	ARG_UNUSED(at);
	ARG_UNUSED(user);
	radiant_sec_prov_session_state_changed(vouch, dev_norm);
}

static const struct radiant_profile_prov_hooks sess_hooks = {
	.latched = hook_latched,
	.state_changed = hook_state,
	.user = NULL,
};

static void session_attach_fn(void *arg)
{
	radiant_sec_prov_session_attach(arg);
}

/* Attach (or detach) the session layer: its port under api_lock, the
 * measurement side's hooks under the spinlock, the node port's handlers. */
static void session_layer(bool on)
{
	k_spinlock_key_t key;

	sess_port.one_second_ticks = (g.tick_shift == 15u);
	if (!on) {
		radiant_node_provenance_use_session_layer(false);
	}
	(void)radiant_ant_provenance_locked(session_attach_fn,
					    on ? (void *)&sess_port : NULL);
	key = k_spin_lock(&lock);
	radiant_profile_prov_set_hooks(&g, on ? &sess_hooks : NULL);
	radiant_profile_prov_set_sessions_open(&g, false);
	k_spin_unlock(&lock, key);
	if (on) {
		radiant_node_provenance_use_session_layer(true);
	}
}

/* ── Set-up and serving ─────────────────────────────────────────────────── */

int prov_glue_init(const struct prov_glue_cfg *c, struct radiant_profile_energy *e)
{
	k_spinlock_key_t key;
	int rc;

	if (c == NULL || e == NULL) {
		return -EINVAL;
	}
	/* A re-init while serving stops serving first: the sessions and the
	 * core's slots go together, never one without the other. */
	prov_glue_unserve();
	ready = false;
	radiant_profile_energy_set_hook(e, NULL, NULL);
	key = k_spin_lock(&lock);
	rc = radiant_profile_prov_init(&g, &c->prov, e);
	k_spin_unlock(&lock, key);
	if (rc != 0) {
		return rc;
	}
	memcpy(serve_cfg.channel_id, c->channel_id, sizeof(serve_cfg.channel_id));
	serve_cfg.floor_t = c->floor_t;
	serve_cfg.budget16 = c->budget16;
	serve_ch = c->serve_ch;
	radiant_profile_energy_set_hook(e, energy_hook, NULL);
	ready = true;
	return 0;
}

bool prov_glue_ready(void)
{
	return ready;
}

int prov_glue_serve(void)
{
	int rc;

	if (!ready) {
		return RADIANT_SEC_ESTATE;
	}
	if (served) {
		/* Serving already: a second call would drop the sessions and
		 * keep the core's slots. */
		return RADIANT_SEC_OK;
	}
	/* The session layer is attached before the first frame can be served. */
	session_layer(true);
	rc = radiant_node_provenance_serve(serve_ch, &serve_cfg, manifest_fn, NULL);
	served = (rc == RADIANT_SEC_OK);
	if (!served) {
		session_layer(false);
	}
	return rc;
}

void prov_glue_unserve(void)
{
	bool was = served;

	served = false;
	radiant_node_provenance_quiesce();
	if (was) {
		session_layer(false);
	}
}

bool prov_glue_serving(void)
{
	return ready && served;
}

bool prov_glue_intercept(uint8_t ch, const uint8_t *frame, size_t len)
{
	/* The node port reads everything a frame that is not ours needs
	 * without its lock: an ordinary control page costs no lock take. */
	return radiant_node_provenance_intercept(ch, frame, len);
}

/* ── The latch and the settings (12.1.8) ───────────────────────────────── */

void prov_glue_transmit(void)
{
	k_spinlock_key_t key;

	/* A plain read: a stale false only defers point 2 to the next
	 * transmit, 250 ms later, and the flag is false with no verifier. */
	if (!ready || !g.sessions_open) {
		return;
	}
	key = k_spin_lock(&lock);
	radiant_profile_prov_transmit(&g, node_clock_now());
	k_spin_unlock(&lock, key);
}

int prov_glue_change(const struct radiant_profile_prov_fields *val, uint32_t mask)
{
	k_spinlock_key_t key;
	int rc;

	if (!ready) {
		return -ENODEV;
	}
	key = k_spin_lock(&lock);
	rc = radiant_profile_prov_change(&g, node_clock_now(), val, mask);
	k_spin_unlock(&lock, key);
	return rc;
}

int prov_glue_calibrate(uint8_t method, bool over_air)
{
	k_spinlock_key_t key;
	int rc;

	if (!ready) {
		return -ENODEV;
	}
	key = k_spin_lock(&lock);
	rc = radiant_profile_prov_calibrate(&g, node_clock_now(), method, over_air);
	k_spin_unlock(&lock, key);
	return rc;
}

int prov_glue_dev_norm(int8_t value)
{
	k_spinlock_key_t key;
	int rc;

	if (!ready) {
		return -ENODEV;
	}
	key = k_spin_lock(&lock);
	rc = radiant_profile_prov_dev_norm(&g, node_clock_now(), value);
	k_spin_unlock(&lock, key);
	return rc;
}

void prov_glue_settings_event(void)
{
	k_spinlock_key_t key;

	if (!ready) {
		return;
	}
	key = k_spin_lock(&lock);
	radiant_profile_prov_settings_event(&g, node_clock_now());
	k_spin_unlock(&lock, key);
}

/* ── The session layer's seam (package 7a) ─────────────────────────────── */

void prov_glue_set_sessions_open(bool open)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	radiant_profile_prov_set_sessions_open(&g, open);
	k_spin_unlock(&lock, key);
}

void prov_glue_set_hooks(const struct radiant_profile_prov_hooks *hooks)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	radiant_profile_prov_set_hooks(&g, hooks);
	k_spin_unlock(&lock, key);
}

int prov_glue_close(uint8_t man[RADIANT_PROFILE_PROV_MANIFEST_BYTES], uint32_t *device_time,
		    uint32_t *acc)
{
	k_spinlock_key_t key;
	int rc;

	if (!ready) {
		return -ENODEV;
	}
	key = k_spin_lock(&lock);
	rc = radiant_profile_prov_close(&g, node_clock_now(), man, device_time, acc);
	k_spin_unlock(&lock, key);
	return rc;
}

bool prov_glue_statement_hist(struct radiant_profile_prov_hist *out)
{
	k_spinlock_key_t key;
	bool ok;

	if (!ready) {
		return false;
	}
	key = k_spin_lock(&lock);
	ok = radiant_profile_prov_statement_hist(&g, out);
	k_spin_unlock(&lock, key);
	return ok;
}

bool prov_glue_snapshot(struct radiant_profile_prov *out)
{
	k_spinlock_key_t key;

	if (!ready || out == NULL) {
		return false;
	}
	key = k_spin_lock(&lock);
	*out = g;
	k_spin_unlock(&lock, key);
	return true;
}

bool prov_glue_settings_now(uint8_t out[RADIANT_PROFILE_PROV_SETTINGS_BYTES])
{
	k_spinlock_key_t key;

	if (!ready || out == NULL) {
		return false;
	}
	key = k_spin_lock(&lock);
	radiant_profile_prov_settings_now(&g, node_clock_now(), out);
	k_spin_unlock(&lock, key);
	return true;
}

/* ── Identity and certificate ──────────────────────────────────────────── */

void prov_glue_firmware_id(const char *version, uint8_t variant, uint32_t build_id,
			   uint8_t out[RADIANT_PROFILE_PROV_FIRMWARE_BYTES])
{
	uint32_t part[3] = { 0u, 0u, 0u };
	uint8_t i = 0u;

	memset(out, 0, RADIANT_PROFILE_PROV_FIRMWARE_BYTES);
	for (const char *c = version; c != NULL && *c != '\0' && i < 3u; c++) {
		if (*c >= '0' && *c <= '9') {
			part[i] = part[i] * 10u + (uint32_t)(*c - '0');
			if (part[i] > 255u) {
				part[i] = 255u;
			}
		} else if (*c == '.') {
			i++;
		} else {
			break;
		}
	}
	out[0] = (uint8_t)part[0];
	out[1] = (uint8_t)part[1];
	out[2] = (uint8_t)part[2];
	out[3] = variant;
	out[4] = (uint8_t)build_id;
	out[5] = (uint8_t)(build_id >> 8);
	out[6] = (uint8_t)(build_id >> 16);
	out[7] = (uint8_t)(build_id >> 24);
}

__weak int prov_glue_app_close_channels(void)
{
	return -ENOTSUP;
}

int prov_glue_cert_write(const uint8_t cert[RADIANT_SEC_PROV_CERT_BYTES])
{
	int rc;

	uint8_t pub[RADIANT_SEC_PROV_PUB_C_BYTES];

	if (cert == NULL) {
		return -EINVAL;
	}
	/* Refuse a certificate the write would refuse anyway BEFORE anything
	 * stops: a malformed one, or one for another key, costs no channel. */
	rc = radiant_node_provenance_pubkey(pub);
	if (rc == RADIANT_SEC_OK) {
		rc = radiant_sec_prov_cert_check(cert, pub);
	}
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}
	prov_glue_unserve();
	rc = prov_glue_app_close_channels();
	if (rc != 0) {
		return rc;
	}
	for (int i = 0; i < CERT_QUIET_TRIES && !radiant_ant_provenance_radio_quiet(); i++) {
		k_sleep(K_MSEC(CERT_QUIET_POLL_MS));
	}
	return radiant_node_provenance_cert_replace(cert);
}
