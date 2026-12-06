/* SPDX-License-Identifier: Apache-2.0 */
/*
 * prov_set1_runner.c - provenance vector set 1 against the C device core.
 * See prov_set1_runner.h.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 (12.1.1-12.1.9, 12.3.2-
 * 12.3.10) through the frozen vectors in tools/vectors/provenance/set1/
 * (generated into prov_set1_vectors.h); RFC 2104 / FIPS 198-1 (HMAC, built
 * here on the seam's SHA-256 to check HKDF-Extract's PRK, RFC 5869).
 *
 * HOW IT DRIVES THE CORE. Through its public API with explicit instants:
 * every call below runs inside radiant_ant_provenance_locked(), so the node
 * port's worker, which takes the same lock, never runs a job or a
 * housekeeping pass of its own meanwhile. Jobs are begun, run and finished
 * here at the instants the vectors sign. The device is booted through the
 * node port from the vector's key, certificate and boot counter (fake_nvm.c
 * records), and the session layer is a stand-in registered with the node
 * port's hooks (session control, slot open, close expiry), recording each
 * call for comparison.
 *
 * What a scripted vector's model does in its session layer, this harness
 * does with the core's session API: an accepted close is
 * radiant_sec_prov_close_accept() with the opaque close's manifest and tail;
 * the opaque close itself is substituted into the core's close job (its TBS
 * fields and signature), and the statement counter value the core spent on
 * it is given back, since the vector's close consumes none.
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_node_nvm.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_provenance.h>
#include <radiant/radiant_sec_provenance_crypto.h>

#include "fake_nvm.h"
#include "prov_set1_runner.h"

#define PV1_WANT_OBJECTS
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)
#define PV1_WANT_SCRIPTED
#endif
#include "prov_set1_vectors.h"

#define PV1_CH 3u

/* TBS offsets (12.1.6): label, cert_hash, channel ID, subtype, op = 70. */
#define TBS_HEAD       70u
#define TBS_OPEN_EPH   203u
#define TBS_OPEN_SB    236u
#define TBS_CLOSE_MAN  102u
#define TBS_CLOSE_TAIL 156u

/* ── Reporting ───────────────────────────────────────────────────────── */

static char  *g_msg;
static size_t g_n;
static bool   g_fail;

static void failf(const char *fmt, ...)
{
	va_list ap;

	if (g_fail) {
		return;
	}
	g_fail = true;
	va_start(ap, fmt);
	(void)vsnprintk(g_msg, g_n, fmt, ap);
	va_end(ap);
}

static void begin_report(char *msg, size_t n)
{
	g_msg = msg;
	g_n = n;
	g_fail = false;
	if (n > 0u) {
		msg[0] = '\0';
	}
}

static bool eq(const char *what, const uint8_t *got, const uint8_t *want, size_t n)
{
	for (size_t i = 0u; i < n; i++) {
		if (got[i] != want[i]) {
			failf("%s: byte %u is %02x, vector %02x", what, (unsigned int)i,
			      got[i], want[i]);
			return false;
		}
	}
	return true;
}

static bool ok(const char *what, int rc)
{
	if (rc != RADIANT_SEC_OK) {
		failf("%s: rc %d", what, rc);
		return false;
	}
	return true;
}

static void hex8(char out[17], const uint8_t *p)
{
	static const char d[] = "0123456789abcdef";

	for (int i = 0; i < 8; i++) {
		out[2 * i] = d[p[i] >> 4];
		out[2 * i + 1] = d[p[i] & 15u];
	}
	out[16] = '\0';
}

/* ── HMAC-SHA256 on the seam's SHA-256 (RFC 2104), key and message <= 64 ── */

static int hmac(const uint8_t *key, size_t klen, const uint8_t *m, size_t mlen,
		uint8_t out[32])
{
	static uint8_t buf[64 + 64];
	uint8_t inner[32];
	int rc;

	if (klen > 64u || mlen > 64u) {
		return RADIANT_SEC_EINVAL;
	}
	memset(buf, 0, 64u);
	memcpy(buf, key, klen);
	for (int i = 0; i < 64; i++) {
		buf[i] ^= 0x36u;
	}
	memcpy(buf + 64, m, mlen);
	rc = radiant_sec_prov_crypto_sha256(buf, 64u + mlen, inner);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}
	memset(buf, 0, 64u);
	memcpy(buf, key, klen);
	for (int i = 0; i < 64; i++) {
		buf[i] ^= 0x5Cu;
	}
	memcpy(buf + 64, inner, 32u);
	return radiant_sec_prov_crypto_sha256(buf, 96u, out);
}

/* ── The device and its stand-in session layer ───────────────────────── */

static const uint8_t *cur_man;
static bool det;
static struct radiant_sec_prov_job job;
static uint8_t pages[32][8];

static int manifest_fn(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES], void *ctx)
{
	ARG_UNUSED(ctx);
	if (cur_man == NULL) {
		/* Only the harness begins jobs, and only with a manifest. */
		return RADIANT_SEC_EAGAIN;
	}
	memcpy(out, cur_man, RADIANT_SEC_PROV_MANIFEST_BYTES);
	return RADIANT_SEC_OK;
}

/* Boot the vector device (key, certificate, boot counter) through the node
 * port and serve the vector's channel. */
static bool boot_vector(uint8_t floor_t, uint8_t budget16)
{
	struct radiant_sec_prov_serve_cfg cfg = { .floor_t = floor_t, .budget16 = budget16 };
	uint32_t prev = PV1_BOOT_COUNTER - 1u;
	enum radiant_sec_prov_state st;
	int rc;

	radiant_node_provenance_quiesce();
	fake_nvm_wipe();
	if (radiant_node_nvm_init() != RADIANT_NODE_NVM_OK ||
	    radiant_node_nvm_store(RADIANT_NODE_NVM_KEY_PROV_KEY,
				   pv1_keys[PV1_KEY_DEVICE].priv, 32u) != RADIANT_NODE_NVM_OK ||
	    radiant_node_nvm_store(RADIANT_NODE_NVM_KEY_PROV_CERT, pv1_cert, 120u) !=
		    RADIANT_NODE_NVM_OK ||
	    radiant_node_nvm_store(RADIANT_NODE_NVM_KEY_PROV_BOOT, &prev, sizeof(prev)) !=
		    RADIANT_NODE_NVM_OK) {
		failf("boot: the vector records could not be stored");
		return false;
	}
	fake_nvm_reboot();
	st = radiant_node_provenance_init();
	if (st != RADIANT_SEC_PROV_ACTIVE) {
		failf("boot: state %d with the vector key and certificate", (int)st);
		return false;
	}
	if (radiant_sec_prov_boot_counter() != PV1_BOOT_COUNTER) {
		failf("boot: boot counter %u, vector %u",
		      (unsigned int)radiant_sec_prov_boot_counter(), PV1_BOOT_COUNTER);
		return false;
	}
	memcpy(cfg.channel_id, pv1_serving, 4u);
	cur_man = NULL;
	rc = radiant_node_provenance_serve(PV1_CH, &cfg, manifest_fn, NULL);
	return ok("serve", rc);
}

/* The handlers registered before a run, put back by shut_down(). */
static radiant_node_provenance_session_ctl_fn saved_ctl;
static radiant_node_provenance_slot_open_fn saved_open;
static radiant_node_provenance_close_expired_fn saved_expired;
static bool installed;

static void install(radiant_node_provenance_session_ctl_fn ctl,
		    radiant_node_provenance_slot_open_fn opn,
		    radiant_node_provenance_close_expired_fn exp)
{
	saved_ctl = radiant_node_provenance_set_session_ctl_fn(ctl);
	saved_open = radiant_node_provenance_set_slot_open_fn(opn);
	saved_expired = radiant_node_provenance_set_close_expired_fn(exp);
	installed = true;
}

static void shut_down(void)
{
	radiant_node_provenance_quiesce();
	if (installed) {
		(void)radiant_node_provenance_set_session_ctl_fn(saved_ctl);
		(void)radiant_node_provenance_set_slot_open_fn(saved_open);
		(void)radiant_node_provenance_set_close_expired_fn(saved_expired);
		installed = false;
	}
	radiant_sec_prov_crypto_test_next_eph(NULL);
	cur_man = NULL;
}

static bool expect_frames_more(const char *what, uint32_t now, const uint8_t *want,
			       uint32_t nwant, bool more);

/* Pages out at `now`, peek and commit, at most `max`. */
static uint32_t drain(uint32_t now, uint32_t max)
{
	uint32_t n = 0u;

	if (max > ARRAY_SIZE(pages)) {
		max = ARRAY_SIZE(pages);
	}
	while (n < max && radiant_sec_prov_tx_peek(now, pages[n])) {
		radiant_sec_prov_tx_commit(now);
		n++;
	}
	return n;
}

/* Exactly the vector's frames, and nothing after them (or, with `more`,
 * whatever else is due after them). */
static bool expect_frames_more(const char *what, uint32_t now, const uint8_t *want,
			       uint32_t nwant, bool more)
{
	uint32_t n = drain(now, more ? nwant : nwant + 1u);

	if (n != nwant) {
		failf("%s: %u pages out, vector %u", what, (unsigned int)n, (unsigned int)nwant);
		return false;
	}
	for (uint32_t i = 0u; i < n; i++) {
		if (memcmp(pages[i], want + 8u * i, 8u) != 0) {
			char g[17], w[17];

			hex8(g, pages[i]);
			hex8(w, want + 8u * i);
			failf("%s: frame %u is %s, vector %s", what, (unsigned int)i, g, w);
			return false;
		}
	}
	return true;
}

static bool expect_frames(const char *what, uint32_t now, const uint8_t *want, uint32_t nwant)
{
	return expect_frames_more(what, now, want, nwant, false);
}

static void rx_frames(uint32_t now, const uint8_t *frames, uint32_t n)
{
	for (uint32_t i = 0u; i < n; i++) {
		(void)radiant_sec_prov_rx(now, frames + 8u * i);
	}
}

/* Begin, run and finish the waiting job at `now` with manifest `man`
 * (statements; NULL for a close). The job's TBS is compared with
 * `tbs` after the run, and its signature with `sig` (byte for byte on a
 * deterministic backend, verify-only otherwise, in which case the vector's
 * signature replaces the job's so that the frames compare byte for byte). */
static bool run_job(uint32_t now, enum radiant_sec_prov_job_kind kind, const uint8_t *man,
		    const uint8_t *tbs, size_t tbs_len, const uint8_t *sig)
{
	cur_man = man;
	if (!ok("job_begin", radiant_sec_prov_job_begin(now, &job))) {
		return false;
	}
	cur_man = NULL;
	if (job.kind != kind || job.tbs_len != tbs_len) {
		failf("job: kind %d tbs %u, want kind %d tbs %u", (int)job.kind,
		      (unsigned int)job.tbs_len, (int)kind, (unsigned int)tbs_len);
		return false;
	}
	radiant_sec_prov_job_run(&job);
	if (!ok("job_run", job.rc) || !eq("TBS", job.tbs, tbs, tbs_len)) {
		return false;
	}
	if (!ok("signature verifies",
		radiant_sec_prov_crypto_verify(pv1_keys[PV1_KEY_DEVICE].xy, job.tbs,
					       job.tbs_len, job.sig))) {
		return false;
	}
	if (det) {
		if (!eq("signature", job.sig, sig, 64u)) {
			return false;
		}
	} else {
		memcpy(job.sig, sig, 64u);
	}
	return true;
}

static void finish_job(uint32_t now)
{
	radiant_sec_prov_job_finish(now, &job);
}

/* Sign the waiting job over `man` and publish it, checking only that it
 * signed (a counter or toggle other than a vector's). */
static bool sign_any(uint32_t now, const uint8_t *man)
{
	cur_man = man;
	if (!ok("job_begin", radiant_sec_prov_job_begin(now, &job))) {
		return false;
	}
	cur_man = NULL;
	radiant_sec_prov_job_run(&job);
	if (!ok("job_run", job.rc)) {
		return false;
	}
	radiant_sec_prov_job_finish(now, &job);
	return true;
}

/* ── objects.json ────────────────────────────────────────────────────── */

static uint32_t ctl_seen;
static uint8_t  ctl_frame[8];
static uint32_t open_seen;
static uint8_t  open_slot_seen;

static bool obj_ctl(uint32_t now_ms, uint8_t slot, enum radiant_sec_prov_slot_state st,
		    const uint8_t frame[8])
{
	ARG_UNUSED(now_ms);
	ARG_UNUSED(slot);
	ARG_UNUSED(st);
	ctl_seen++;
	memcpy(ctl_frame, frame, 8u);
	return true;
}

static void obj_open(uint32_t now_ms, uint8_t slot)
{
	ARG_UNUSED(now_ms);
	open_seen++;
	open_slot_seen = slot;
}

static int mac_one(const struct pv1_mac *m, const struct radiant_sec_key *k, uint8_t tag[16])
{
	const uint32_t *a = m->a;

	switch (m->type) {
	case 0:
		return radiant_sec_prov_mac_checkpoint(k, (uint8_t)a[0], a[1], (uint8_t)a[2], a[3],
						       (uint16_t)a[4], tag);
	case 1:
		return radiant_sec_prov_mac_state(k, (uint8_t)a[0], a[1], (uint16_t)a[2], tag);
	case 2:
		return radiant_sec_prov_mac_t_change(k, (uint8_t)a[0], a[1], (uint8_t)a[2],
						     (uint8_t)a[3], (uint8_t)a[4], a[5], tag);
	case 3:
		return radiant_sec_prov_mac_echo(k, (uint8_t)a[0], a[1], a[2], tag);
	case 4:
		return radiant_sec_prov_mac_final(k, (uint8_t)a[0], a[1], a[2], a[3],
						  (uint16_t)a[4], tag);
	default:
		return radiant_sec_prov_mac_control(k, (uint8_t)a[0], (uint8_t)a[1],
						    (uint8_t)a[2], a[3], tag);
	}
}

/* The 12 MAC vectors under (kd, kv). */
static bool check_macs(const char *who, const struct radiant_sec_key *kd,
		       const struct radiant_sec_key *kv)
{
	uint8_t tag[16];

	for (unsigned int i = 0u; i < PV1_NMACS; i++) {
		const struct pv1_mac *m = &pv1_macs[i];

		if (!ok("mac", mac_one(m, m->v2d ? kv : kd, tag))) {
			return false;
		}
		if (memcmp(tag, m->tag, 16u) != 0) {
			failf("MAC %u (%s keys): tag differs from the vector", i, who);
			return false;
		}
	}
	return true;
}

static bool check_keys_and_certs(void)
{
	static uint8_t msg[32 + 56];
	uint8_t pub[33];
	uint8_t hash[32];
	uint8_t sig[64];

	for (unsigned int i = 0u; i < RADIANT_SEC_PROV_LABEL_COUNT; i++) {
		uint8_t l[32];

		radiant_sec_prov_label((enum radiant_sec_prov_label)i, l);
		if (!eq("label", l, pv1_labels + 32u * i, 32u)) {
			return false;
		}
	}
	for (unsigned int i = 0u; i < PV1_NKEYS; i++) {
		const struct pv1_key *k = &pv1_keys[i];

		if (!ok(k->name, radiant_sec_prov_crypto_key_load(k->priv, pub)) ||
		    !eq(k->name, pub, k->pub_c, 33u)) {
			return false;
		}
		radiant_sec_prov_compress(k->xy, pub);
		if (!eq("compressed X || Y", pub, k->pub_c, 33u) ||
		    !ok("on the curve", radiant_sec_prov_crypto_peer_check(k->xy)) ||
		    !ok("sha256", radiant_sec_prov_crypto_sha256(k->pub_c, 33u, hash)) ||
		    !eq("key_id", hash, k->key_id, 8u)) {
			return false;
		}
	}
	/* The batch certificate, signed by the root over label_batch || tbs.
	 * FROZEN-VS-FROZEN: "batch tbs" here, "certificate tbs" and
	 * "certificate device key" below compare one vector field with another
	 * (the set's internal consistency, no C code under test); every other
	 * comparison checks a value this build's code computed. */
	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_BATCH, msg);
	memcpy(msg + 32, pv1_batch_tbs, 56u);
	if (!eq("batch tbs", pv1_batch_cert, pv1_batch_tbs, 56u) ||
	    !ok("sha256", radiant_sec_prov_crypto_sha256(msg, sizeof(msg), hash)) ||
	    !eq("batch_hash", hash, pv1_batch_hash, 32u) ||
	    !ok("root key", radiant_sec_prov_crypto_key_load(pv1_keys[PV1_KEY_ROOT].priv, pub)) ||
	    !ok("sign", radiant_sec_prov_crypto_sign(msg, sizeof(msg), sig)) ||
	    (radiant_sec_prov_crypto_deterministic() &&
	     !eq("batch signature", sig, pv1_batch_cert + 56, 64u)) ||
	    !ok("batch signature verifies",
		radiant_sec_prov_crypto_verify(pv1_keys[PV1_KEY_ROOT].xy, msg, sizeof(msg),
					       pv1_batch_cert + 56))) {
		return false;
	}
	/* The device certificate, signed by the batch key over label_cert || tbs. */
	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_CERT, msg);
	memcpy(msg + 32, pv1_cert_tbs, 56u);
	if (!eq("certificate tbs", pv1_cert, pv1_cert_tbs, 56u) ||
	    !ok("sha256", radiant_sec_prov_crypto_sha256(msg, sizeof(msg), hash)) ||
	    !eq("cert_hash", hash, pv1_cert_hash, 32u) ||
	    !ok("batch key", radiant_sec_prov_crypto_key_load(pv1_keys[PV1_KEY_BATCH].priv, pub)) ||
	    !ok("sign", radiant_sec_prov_crypto_sign(msg, sizeof(msg), sig)) ||
	    (radiant_sec_prov_crypto_deterministic() &&
	     !eq("certificate signature", sig, pv1_cert + 56, 64u)) ||
	    !ok("certificate signature verifies",
		radiant_sec_prov_crypto_verify(pv1_keys[PV1_KEY_BATCH].xy, msg, sizeof(msg),
					       pv1_cert + 56))) {
		return false;
	}
	det = radiant_sec_prov_crypto_deterministic();
	radiant_sec_prov_crypto_key_unload();
	if (!ok("sha256", radiant_sec_prov_crypto_sha256(pv1_keys[PV1_KEY_DEVICE].pub_c, 33u,
							 hash)) ||
	    !eq("key_fingerprint", hash, pv1_key_fingerprint, 32u) ||
	    !eq("certificate device key", pv1_cert + 23, pv1_keys[PV1_KEY_DEVICE].pub_c, 33u) ||
	    !ok("certificate check",
		radiant_sec_prov_cert_check(pv1_cert, pv1_keys[PV1_KEY_DEVICE].pub_c))) {
		return false;
	}
	return true;
}

static bool check_session_keys(void)
{
	static uint8_t in[33];
	uint8_t label[32];
	uint8_t pub[33];
	uint8_t z[32];
	uint8_t prk[32];
	uint8_t okm[32];
	struct radiant_sec_key kd, kv;
	bool good;

	/* Z = ECDH(device-ephemeral-0, verifier-ephemeral-0) (12.1.7). */
	radiant_sec_prov_crypto_test_next_eph(pv1_keys[PV1_KEY_DEVICE_EPHEMERAL_0].priv);
	if (!ok("eph_ecdh", radiant_sec_prov_crypto_eph_ecdh(pv1_open_verifier_xy, pub, z)) ||
	    !eq("device_eph_pub", pub, pv1_keys[PV1_KEY_DEVICE_EPHEMERAL_0].pub_c, 33u) ||
	    !eq("Z", z, pv1_open_z, 32u)) {
		return false;
	}
	/* PRK = HKDF-Extract(label_kdf, Z); OKM = HKDF-Expand(PRK, open_hash, 32)
	 * = HMAC(PRK, open_hash || 0x01) (RFC 5869). */
	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_KDF, label);
	memcpy(in, pv1_open_open_hash, 32u);
	in[32] = 0x01u;
	if (!ok("hmac", hmac(label, 32u, z, 32u, prk)) || !eq("PRK", prk, pv1_open_prk, 32u) ||
	    !ok("hmac", hmac(prk, 32u, in, 33u, okm)) || !eq("OKM", okm, pv1_open_okm, 32u) ||
	    !ok("hkdf", radiant_sec_prov_crypto_hkdf(label, 32u, z, 32u, pv1_open_open_hash, 32u,
						     okm, 32u)) ||
	    !eq("OKM (seam)", okm, pv1_open_okm, 32u) ||
	    !eq("K_d2v", okm, pv1_open_k_d2v, 16u) || !eq("K_v2d", okm + 16, pv1_open_k_v2d, 16u)) {
		return false;
	}
	/* The 12 MAC vectors under the vector's session keys. */
	if (!ok("key import", radiant_sec_key_import(&kd, pv1_open_k_d2v, 128u))) {
		return false;
	}
	if (!ok("key import", radiant_sec_key_import(&kv, pv1_open_k_v2d, 128u))) {
		radiant_sec_key_destroy(&kd);
		return false;
	}
	good = check_macs("vector", &kd, &kv);
	radiant_sec_key_destroy(&kd);
	radiant_sec_key_destroy(&kv);
	return good;
}

/* Run A: certificate, plain statement, session open, the session's MACs
 * and a session-control frame, then the close: the core's counters 1, 2, 3
 * and toggles 0, 1, 0, 1, exactly the vector's frame sequences. */
static void run_a(void *arg)
{
	bool *good = arg;
	uint8_t hash[32];

	*good = false;
	rx_frames(0u, pv1_req_get_cert_tid1, PV1_REQ_GET_CERT_TID1_N);
	if (!expect_frames("certificate", 10u, pv1_resp_certificate, PV1_RESP_CERTIFICATE_N)) {
		return;
	}
	rx_frames(2000u, pv1_req_get_statement_tid2, PV1_REQ_GET_STATEMENT_TID2_N);
	if (!run_job(2000u, RADIANT_SEC_PROV_JOB_STATEMENT, pv1_plain_manifest, pv1_plain_tbs,
		     140u, pv1_plain_object + 54) ||
	    !ok("sha256", radiant_sec_prov_crypto_sha256(job.tbs, 140u, hash)) ||
	    !eq("statement_hash", hash, pv1_plain_statement_hash, 32u) ||
	    !eq("nonce", job.tbs + TBS_HEAD, pv1_nonce, 16u)) {
		return;
	}
	finish_job(2000u);
	if (!expect_frames("plain statement", 2010u, pv1_resp_plain, PV1_RESP_PLAIN_N)) {
		return;
	}
	/* The session open: verifier-ephemeral-0, T code 3, the context hash. */
	rx_frames(13000u, pv1_req_open_session_tid9, PV1_REQ_OPEN_SESSION_TID9_N);
	radiant_sec_prov_crypto_test_next_eph(pv1_keys[PV1_KEY_DEVICE_EPHEMERAL_0].priv);
	if (!run_job(13000u, RADIANT_SEC_PROV_JOB_OPEN, pv1_open_manifest, pv1_open_tbs, 237u,
		     pv1_open_object + 88) ||
	    !eq("open_hash", job.open_hash, pv1_open_open_hash, 32u) ||
	    !eq("OKM", job.okm, pv1_open_okm, 32u) ||
	    !eq("device_eph_pub", job.eph_pub_c, pv1_keys[PV1_KEY_DEVICE_EPHEMERAL_0].pub_c,
		33u) ||
	    !eq("session byte", job.tbs + TBS_OPEN_SB, pv1_open_object + 87, 1u) ||
	    !ok("malleated signature verifies",
		radiant_sec_prov_crypto_verify(pv1_keys[PV1_KEY_DEVICE].xy, job.tbs, 237u,
					       pv1_open_malleated_signature)) ||
	    !ok("sha256", radiant_sec_prov_crypto_sha256(job.tbs, 237u, hash)) ||
	    !eq("open_hash = SHA-256(TBS_open), whatever the signature", hash,
		pv1_open_open_hash, 32u)) {
		return;
	}
	if (job.slot != PV1_OPEN_SLOT || (job.tbs[TBS_OPEN_SB] >> 1) != PV1_OPEN_T) {
		failf("open: slot %u T %u, vector slot %u T %u", job.slot,
		      job.tbs[TBS_OPEN_SB] >> 1, PV1_OPEN_SLOT, PV1_OPEN_T);
		return;
	}
	finish_job(13000u);
	if (!expect_frames("opening statement", 13010u, pv1_resp_open, PV1_RESP_OPEN_N)) {
		return;
	}
	if (open_seen != 1u || open_slot_seen != PV1_OPEN_SLOT ||
	    radiant_sec_prov_slot_state(PV1_OPEN_SLOT) != RADIANT_SEC_PROV_SLOT_OPEN ||
	    radiant_sec_prov_slot_t(PV1_OPEN_SLOT) != PV1_OPEN_T) {
		failf("open: the slot did not go OPEN after the opening statement's first pass");
		return;
	}
	/* The core's own session keys give the vector's 12 MAC tags. */
	if (!check_macs("the core's slot", radiant_sec_prov_slot_k_d2v(PV1_OPEN_SLOT),
			radiant_sec_prov_slot_k_v2d(PV1_OPEN_SLOT))) {
		return;
	}
	/* The vector's close request reaches the session layer, unchanged. */
	rx_frames(14000u, pv1_req_session_ctl_close, PV1_REQ_SESSION_CTL_CLOSE_N);
	if (ctl_seen != 1u || !eq("session-control frame", ctl_frame, pv1_req_session_ctl_close,
				  8u)) {
		if (ctl_seen != 1u) {
			failf("session control: %u frames reached the session layer",
			      (unsigned int)ctl_seen);
		}
		return;
	}
	/* A RESEND naming slot 1's held opening statement: none is held. */
	rx_frames(15000u, pv1_req_resend_held_open_slot1, PV1_REQ_RESEND_HELD_OPEN_SLOT1_N);
	if (!expect_frames("status NOT_HELD", 15010u, pv1_resp_status + 3u * 8u, 1u)) {
		return;
	}
	/* The close, over the vector's manifest and tail. */
	if (!ok("close_accept", radiant_sec_prov_close_accept(17000u, PV1_OPEN_SLOT,
							      pv1_close_manifest, pv1_close_tail)) ||
	    !run_job(17000u, RADIANT_SEC_PROV_JOB_CLOSE, NULL, pv1_close_tbs, 165u,
		     pv1_close_object + 63)) {
		return;
	}
	finish_job(17000u);
	if (!expect_frames("close", 17010u, pv1_resp_close, PV1_RESP_CLOSE_N)) {
		return;
	}
	if (radiant_sec_prov_statement_counter() != 3u) {
		failf("statement counter %u after plain, open and close",
		      (unsigned int)radiant_sec_prov_statement_counter());
		return;
	}
	radiant_sec_prov_unserve();
	*good = true;
}

/* An object out of the frames just drained (12.3.5). */
static bool reassembled(const char *what, uint32_t n, const uint8_t *want, uint8_t len)
{
	static uint8_t b[192];

	if (n == 0u || pages[0][2] != len) {
		failf("%s: no %u-byte object", what, len);
		return false;
	}
	memcpy(b, pages[0] + 4, 4u);
	for (uint32_t i = 1u; i < n; i++) {
		size_t off = 4u + 6u * (i - 1u);

		memcpy(b + off, pages[i] + 2, (off + 6u <= len) ? 6u : (size_t)len - off);
	}
	return eq(what, b, want, len);
}

/* Run B: the negative plain statement (vouch non-zero) and the negative
 * close (close_tail flags non-zero), counter 1 and counter 4. */
static void run_b(void *arg)
{
	bool *good = arg;
	uint32_t n;

	*good = false;
	rx_frames(0u, pv1_req_get_statement_tid2, PV1_REQ_GET_STATEMENT_TID2_N);
	if (!run_job(0u, RADIANT_SEC_PROV_JOB_STATEMENT, pv1_plain_negative_manifest,
		     pv1_plain_negative_tbs, 140u, pv1_plain_negative_object + 54)) {
		return;
	}
	finish_job(0u);
	n = drain(10u, 21u);
	if (n != 20u || !reassembled("negative plain statement", n, pv1_plain_negative_object,
				     118u)) {
		if (n != 20u) {
			failf("negative plain statement: %u frames", (unsigned int)n);
		}
		return;
	}
	rx_frames(11000u, pv1_req_open_session_tid9, PV1_REQ_OPEN_SESSION_TID9_N);
	radiant_sec_prov_crypto_test_next_eph(pv1_keys[PV1_KEY_DEVICE_EPHEMERAL_0].priv);
	if (!run_job(11000u, RADIANT_SEC_PROV_JOB_OPEN, pv1_open_manifest, pv1_open_tbs, 237u,
		     pv1_open_object + 88)) {
		return;
	}
	finish_job(11000u);
	if (drain(11010u, 27u) != 26u) {
		failf("negative run: opening statement not sent");
		return;
	}
	rx_frames(22000u, pv1_req_get_statement_tid2, PV1_REQ_GET_STATEMENT_TID2_N);
	if (!sign_any(22000u, pv1_plain_manifest)) {
		return;
	}
	if (drain(22010u, 21u) != 20u) {
		failf("negative run: counter-3 statement not sent");
		return;
	}
	if (!ok("close_accept",
		radiant_sec_prov_close_accept(23000u, PV1_OPEN_SLOT, pv1_close_negative_manifest,
					      pv1_close_negative_tail)) ||
	    !run_job(23000u, RADIANT_SEC_PROV_JOB_CLOSE, NULL, pv1_close_negative_tbs, 165u,
		     pv1_close_negative_object + 63)) {
		return;
	}
	finish_job(23000u);
	n = drain(23010u, 23u);
	if (n != 22u || !reassembled("negative close", n, pv1_close_negative_object, 127u)) {
		if (n != 22u) {
			failf("negative close: %u frames", (unsigned int)n);
		}
		return;
	}
	radiant_sec_prov_unserve();
	*good = true;
}

/* Run C: the six status frames, each provoked through the core (budget
 * 1/16 page per second, so a second open finds SLOTS_FULL). */
static void run_c(void *arg)
{
	static const uint8_t unknown_op[8] = { 0xF6, 0x00, 0x01, 0, 0, 0, 0, 0 };
	static const uint8_t resend_empty[8] = { 0xF6, 0x00, 0x33, 0, 0, 0, 0, 0 };
	static uint8_t stmt[4][8];
	bool *good = arg;

	*good = false;
	/* GET_STATEMENT, transfer id 1, with the vector's nonce. */
	for (uint8_t i = 0u; i < 4u; i++) {
		memcpy(stmt[i], pv1_req_get_statement_tid2 + 8u * i, 8u);
		stmt[i][2] = 0x21u;
	}
	rx_frames(0u, pv1_req_get_cert_tid1, 1u);
	rx_frames(100u, &stmt[0][0], 4u);                        /* BUSY */
	if (!expect_frames_more("status BUSY", 110u, pv1_resp_status, 1u, true)) {
		return;
	}
	rx_frames(2100u, unknown_op, 1u);                         /* op 0 */
	if (!expect_frames_more("status unknown op", 2110u, pv1_resp_status + 8u, 1u, true)) {
		return;
	}
	rx_frames(4200u, resend_empty, 1u);                       /* malformed */
	if (!expect_frames_more("status malformed", 4210u, pv1_resp_status + 16u, 1u, true)) {
		return;
	}
	rx_frames(6300u, pv1_req_resend_held_open_slot1, 1u);     /* not held */
	if (!expect_frames_more("status not held", 6310u, pv1_resp_status + 24u, 1u, true)) {
		return;
	}
	(void)drain(6400u, ARRAY_SIZE(pages));                    /* the certificate */
	rx_frames(8000u, pv1_req_open_session_tid9, PV1_REQ_OPEN_SESSION_TID9_N);
	if (!sign_any(8000u, pv1_open_manifest)) {
		return;
	}
	(void)drain(8010u, ARRAY_SIZE(pages));
	rx_frames(40000u, pv1_req_open_session_tid9, PV1_REQ_OPEN_SESSION_TID9_N);
	if (!expect_frames("status SLOTS_FULL", 40010u, pv1_resp_status + 32u, 1u)) {
		return;
	}
	for (uint8_t i = 0u; i < 4u; i++) {
		stmt[i][2] = 0x25u;
	}
	rx_frames(42100u, &stmt[0][0], 4u);
	if (!sign_any(42100u, pv1_plain_manifest)) {
		return;
	}
	(void)drain(42110u, ARRAY_SIZE(pages));
	rx_frames(45100u, pv1_req_get_statement_tid2, PV1_REQ_GET_STATEMENT_TID2_N);
	if (!expect_frames("status RATE_LIMITED", 45110u, pv1_resp_status + 40u, 1u)) {
		return;
	}
	radiant_sec_prov_unserve();
	*good = true;
}

int pv1_objects(char *msg, size_t n, bool *deterministic)
{
	bool good = false;

	begin_report(msg, n);
	ctl_seen = 0u;
	open_seen = 0u;
	if (check_keys_and_certs() && check_session_keys()) {
		if (deterministic != NULL) {
			*deterministic = det;
		}
		install(obj_ctl, obj_open, NULL);
		if (boot_vector(0u, 9u)) {
			(void)radiant_ant_provenance_locked(run_a, &good);
		}
		if (good && boot_vector(0u, 9u)) {
			(void)radiant_ant_provenance_locked(run_b, &good);
		} else {
			good = false;
		}
		if (good && boot_vector(0u, 1u)) {
			(void)radiant_ant_provenance_locked(run_c, &good);
		} else {
			good = false;
		}
	}
	shut_down();
	if (!good) {
		failf("objects: failed without a message");
	}
	return g_fail ? 1 : 0;
}

/* ── transport.json and latch.json ───────────────────────────────────── */

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)

unsigned pv1_scenario_count(void)
{
	return PV1_NSCENARIOS;
}

unsigned pv1_transport_count(void)
{
	return PV1_NTRANSPORT;
}

const char *pv1_scenario_name(unsigned i)
{
	return (i < PV1_NSCENARIOS) ? pv1_scenarios[i].name : "";
}

void pv1_scenario_left_for_6b(unsigned i, uint32_t *latch_calls, uint32_t *latched,
			      uint32_t *updates)
{
	const struct pv1_scenario *sc = &pv1_scenarios[(i < PV1_NSCENARIOS) ? i : 0u];

	*latch_calls = sc->latch_calls;
	*latched = sc->latched;
	*updates = sc->updates;
}

static const struct pv1_scenario *sc;
static uint32_t call_i;
static uint32_t ev_i;
static uint8_t  eph_i;

/* One session-layer call, as it happens: compared with the next expected. */
static void call(uint32_t ms, uint8_t kind, uint8_t slot, const uint8_t *data, size_t len)
{
	const struct pv1_call *c;

	if (g_fail) {
		return;
	}
	if (call_i >= sc->ncalls) {
		failf("%s: event %u: unexpected call %u (slot %u) at %u ms", sc->name,
		      (unsigned int)ev_i, kind, slot, (unsigned int)ms);
		return;
	}
	c = &sc->calls[call_i++];
	if (c->kind != kind || c->slot != slot || c->ms != ms) {
		failf("%s: event %u: call %u: kind %u slot %u at %u ms, vector kind %u slot %u "
		      "at %u ms", sc->name, (unsigned int)ev_i, (unsigned int)(call_i - 1u), kind,
		      slot, (unsigned int)ms, c->kind, c->slot, (unsigned int)c->ms);
		return;
	}
	if (len != 0u && memcmp(data, sc->data + c->ref, len) != 0) {
		failf("%s: event %u: call %u (kind %u): data differs from the vector", sc->name,
		      (unsigned int)ev_i, (unsigned int)(call_i - 1u), kind);
	}
}

static bool sc_ctl(uint32_t now_ms, uint8_t slot, enum radiant_sec_prov_slot_state st,
		   const uint8_t frame[8])
{
	ARG_UNUSED(slot);
	ARG_UNUSED(st);
	call(now_ms, PV1_CALL_SESSION_CTL, 0u, frame, 8u);
	return true;
}

static void sc_open(uint32_t now_ms, uint8_t slot)
{
	call(now_ms, PV1_CALL_FIRST_PASS_DONE, slot, NULL, 0u);
}

static void sc_expired(uint8_t slot, uint32_t expiry_ms)
{
	call(expiry_ms, PV1_CALL_CLOSE_EXPIRED, slot, NULL, 0u);
}

/* The vector's params are this build's Kconfig values, or test overrides. */
static bool apply_params(const struct pv1_params *p)
{
	const struct {
		const char *name;
		uint32_t vec, cfg;
	} t[] = {
		{ "hold", p->hold_ms, CONFIG_RADIANT_SEC_PROVENANCE_HOLD_S * 1000u },
		{ "hold_cap", p->hold_cap_ms, RADIANT_SEC_PROV_HOLD_CAP_MS },
		{ "close_hold", p->close_hold_ms, RADIANT_SEC_PROV_CLOSE_HOLD_MS },
		{ "partial_timeout", p->partial_ms, RADIANT_SEC_PROV_PARTIAL_MS },
		{ "ignore_window", p->ignore_ms, RADIANT_SEC_PROV_DONE_IGNORE_MS },
		{ "bucket_burst", p->bucket_burst, CONFIG_RADIANT_SEC_PROVENANCE_REQ_BURST },
		{ "bucket_refill_per_s", p->bucket_refill, CONFIG_RADIANT_SEC_PROVENANCE_REQ_REFILL },
		{ "sign_window", p->sign_window_ms,
		  CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S * 1000u },
		{ "open_window", p->open_window_ms,
		  CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S * 1000u },
		{ "status_interval", p->status_ms,
		  CONFIG_RADIANT_SEC_PROVENANCE_STATUS_INTERVAL_S * 1000u },
		{ "dup_reply_interval", p->dup_reply_ms,
		  CONFIG_RADIANT_SEC_PROVENANCE_DUP_REPLY_S * 1000u },
		{ "keepalives_per_s", p->keepalives_per_s,
		  CONFIG_RADIANT_SEC_PROVENANCE_KEEPALIVE_PER_S },
	};

	for (size_t i = 0u; i < ARRAY_SIZE(t); i++) {
		if (t[i].vec != t[i].cfg) {
			failf("%s: params %s = %u, this build %u: needs a test-only config",
			      sc->name, t[i].name, (unsigned int)t[i].vec, (unsigned int)t[i].cfg);
			return false;
		}
	}
	/* 12.3.10's RESEND cap is the one a vector raises (to 100). */
	radiant_sec_prov_test_resend_max(p->resend_cap);
	return true;
}

/* A signature at the vector's instant. The vector's failed signatures
 * (`a1`, the generator's `fails`) are injected as real backend failures, so
 * the counter values they consume and the answer that follows come from the
 * core's own retry (ruling R83): the worker begins the same request again
 * at once, as the node port's worker loop does while a job is ready. */
static void sc_sign(const struct pv1_ev *e)
{
	const uint8_t *d = sc->data;
	const uint8_t *eph = NULL;

	radiant_sec_prov_crypto_test_fail_signs(e->a1);
	for (uint32_t attempt = 0u; attempt <= e->a1 && !g_fail; attempt++) {
		cur_man = d + e->ref;
		if (radiant_sec_prov_job_begin(e->ms, &job) != RADIANT_SEC_OK) {
			if (attempt == 0u) {
				failf("%s: event %u: no job to sign at %u ms", sc->name,
				      (unsigned int)ev_i, (unsigned int)e->ms);
			}
			break; /* no retry left: the request went unanswered */
		}
		cur_man = NULL;
		if (job.kind == RADIANT_SEC_PROV_JOB_OPEN) {
			if (eph == NULL) {
				if (eph_i >= sc->neph) {
					failf("%s: event %u: an open the vector did not accept",
					      sc->name, (unsigned int)ev_i);
					break;
				}
				eph = sc->eph + 32u * eph_i++;
			}
			/* A retry is the same open: the same ephemeral key. */
			radiant_sec_prov_crypto_test_next_eph(eph);
		} else if (job.kind != RADIANT_SEC_PROV_JOB_STATEMENT) {
			failf("%s: event %u: job kind %d where the vector signs a statement",
			      sc->name, (unsigned int)ev_i, (int)job.kind);
			break;
		}
		radiant_sec_prov_job_run(&job);
		if (job.rc == RADIANT_SEC_OK && job.kind == RADIANT_SEC_PROV_JOB_OPEN) {
			static uint8_t opened[1 + 32 + 32];

			opened[0] = job.tbs[TBS_OPEN_SB] >> 1;
			memcpy(opened + 1, job.open_hash, 32u);
			memcpy(opened + 33, job.okm, 32u);
			call(e->ms, PV1_CALL_SESSION_OPENED, job.slot, opened, sizeof(opened));
		}
		radiant_sec_prov_job_finish(e->ms, &job);
		if (!radiant_sec_prov_job_ready()) {
			break;
		}
	}
	radiant_sec_prov_crypto_test_fail_signs(0u);
	radiant_sec_prov_crypto_test_next_eph(NULL);
	cur_man = NULL;
}

static void sc_submit_close(const struct pv1_ev *e)
{
	const uint8_t *obj = sc->data + e->ref;
	uint32_t ctr = radiant_sec_prov_statement_counter();

	if (radiant_sec_prov_job_begin(e->ms, &job) != RADIANT_SEC_OK ||
	    job.kind != RADIANT_SEC_PROV_JOB_CLOSE || job.slot != e->slot) {
		failf("%s: event %u: no close job for slot %u", sc->name, (unsigned int)ev_i,
		      e->slot);
		return;
	}
	/* The rewind below gives back exactly the one value the close job
	 * took; anything else would hide a counter fault. */
	if (radiant_sec_prov_statement_counter() != ctr + 1u) {
		failf("%s: event %u: the close job took %u counter values, not 1", sc->name,
		      (unsigned int)ev_i, (unsigned int)(radiant_sec_prov_statement_counter() - ctr));
		return;
	}
	/* The opaque close the session layer hands over (manifest || tail ||
	 * signature, 12.1.11), in place of what the core would sign. */
	memcpy(job.tbs + TBS_CLOSE_MAN, obj, 54u);
	memcpy(job.tbs + TBS_CLOSE_TAIL, obj + 54, 9u);
	memcpy(job.sig, obj + 63, 64u);
	job.rc = RADIANT_SEC_OK;
	radiant_sec_prov_job_finish(e->ms, &job);
	radiant_sec_prov_test_statement_counter(ctr);
}

static void sc_body(void *arg)
{
	ARG_UNUSED(arg);
	for (ev_i = 0u; ev_i < sc->nev && !g_fail; ev_i++) {
		const struct pv1_ev *e = &sc->ev[ev_i];
		const uint8_t *d = sc->data + ((e->ref == PV1_NONE) ? 0u : e->ref);
		uint8_t page[8];
		int rc;

		switch (e->op) {
		case PV1_RX:
			(void)radiant_sec_prov_rx(e->ms, d);
			break;
		case PV1_OFFER: {
			bool got = radiant_sec_prov_tx_peek(e->ms, page);
			bool want = (e->ref != PV1_NONE);

			if (got != want || (got && memcmp(page, d, 8u) != 0)) {
				char g[17] = "none", w[17] = "none";

				if (got) {
					hex8(g, page);
				}
				if (want) {
					hex8(w, d);
				}
				failf("%s: event %u (offer at %u ms): %s, vector %s", sc->name,
				      (unsigned int)ev_i, (unsigned int)e->ms, g, w);
				break;
			}
			if (got && e->a1 != 0u) {
				radiant_sec_prov_tx_commit(e->ms);
			}
			break;
		}
		case PV1_SIGN:
			sc_sign(e);
			break;
		case PV1_CLOSE_ACCEPT:
			rc = radiant_sec_prov_close_accept(e->ms, e->slot, d, d + 54);
			if (rc != RADIANT_SEC_OK) {
				failf("%s: event %u: close_accept rc %d", sc->name,
				      (unsigned int)ev_i, rc);
			}
			break;
		case PV1_SUBMIT_CLOSE:
			sc_submit_close(e);
			break;
		case PV1_NOTICE:
			rc = (e->a1 == 2u)
				     ? radiant_sec_prov_start_notice_post(e->slot, d, e->a2)
				     : radiant_sec_prov_page_post(
					       (enum radiant_sec_prov_page_class)e->a1, d, e->a2);
			if (rc != RADIANT_SEC_OK) {
				failf("%s: event %u: notice post rc %d", sc->name,
				      (unsigned int)ev_i, rc);
			}
			break;
		case PV1_CKPT:
			rc = radiant_sec_prov_checkpoint_post(e->slot, d);
			if (rc == RADIANT_SEC_ESTATE) {
				call(e->ms, PV1_CALL_CKPT_REFUSED, e->slot, NULL, 0u);
			} else if (rc != RADIANT_SEC_OK) {
				failf("%s: event %u: checkpoint post rc %d", sc->name,
				      (unsigned int)ev_i, rc);
			}
			break;
		case PV1_DUP:
			rc = radiant_sec_prov_dup_reply_post(e->ms, e->slot,
							     (const uint8_t (*)[8])d, e->a1, e->a2);
			if (rc == RADIANT_SEC_PROV_ELIMIT) {
				call(e->ms, PV1_CALL_DUP_REFUSED, e->slot, NULL, 0u);
			} else if (rc != RADIANT_SEC_OK) {
				failf("%s: event %u: duplicate reply post rc %d", sc->name,
				      (unsigned int)ev_i, rc);
			}
			break;
		case PV1_RELEASE:
			rc = radiant_sec_prov_slot_release(e->slot);
			if (rc != RADIANT_SEC_OK) {
				failf("%s: event %u: release rc %d", sc->name, (unsigned int)ev_i,
				      rc);
			}
			break;
		case PV1_END_OPEN:
			rc = radiant_sec_prov_slot_end(e->slot);
			if (rc != RADIANT_SEC_OK) {
				failf("%s: event %u: end rc %d", sc->name, (unsigned int)ev_i, rc);
			}
			radiant_sec_prov_slot_terminal_sent(e->slot);
			break;
		case PV1_ADVANCE:
			(void)radiant_sec_prov_housekeeping(e->ms);
			break;
		default:
			failf("%s: event %u: unknown op %u", sc->name, (unsigned int)ev_i, e->op);
			break;
		}
	}
	if (!g_fail && call_i != sc->ncalls) {
		failf("%s: %u of the vector's %u session-layer calls made", sc->name,
		      (unsigned int)call_i, sc->ncalls);
	}
	radiant_sec_prov_unserve();
}

int pv1_scenario(unsigned i, char *msg, size_t n)
{
	begin_report(msg, n);
	if (i >= PV1_NSCENARIOS) {
		failf("no scenario %u", i);
		return 1;
	}
	sc = &pv1_scenarios[i];
	call_i = 0u;
	eph_i = 0u;
	if (apply_params(&sc->p) && boot_vector(sc->floor_t, sc->budget16)) {
		install(sc_ctl, sc_open, sc_expired);
		(void)radiant_ant_provenance_locked(sc_body, NULL);
	}
	radiant_sec_prov_test_resend_max(CONFIG_RADIANT_SEC_PROVENANCE_RESEND_MAX);
	shut_down();
	return g_fail ? 1 : 0;
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS */
