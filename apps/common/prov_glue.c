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

/* ── Set-up and serving ─────────────────────────────────────────────────── */

int prov_glue_init(const struct prov_glue_cfg *c, struct radiant_profile_energy *e)
{
	k_spinlock_key_t key;
	int rc;

	if (c == NULL || e == NULL) {
		return -EINVAL;
	}
	ready = false;
	served = false;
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
	rc = radiant_node_provenance_serve(serve_ch, &serve_cfg, manifest_fn, NULL);
	served = (rc == RADIANT_SEC_OK);
	return rc;
}

void prov_glue_unserve(void)
{
	served = false;
	radiant_node_provenance_quiesce();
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
