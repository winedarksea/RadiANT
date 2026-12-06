/* SPDX-License-Identifier: Apache-2.0 */
/*
 * main.c - device provenance's shell self-test (nRF52840, the Pro Micro).
 *
 * Provenance: RFC 6979 appendix A.2.5; RFC 5869 appendix A.1 to A.3;
 * FIPS 180-4 (SHA-256 "abc"); NIST CAVP KAS ECC CDH primitive test, [P-256]
 * COUNT 0; docs/radiant-provenance-spec.md section 12 (TBS_plain, 12.3 frames). The
 * same published values radiant/tests/src/test_provenance_psa.c checks on
 * mbedTLS, run here on the backend that ships on nRF52840 (Oberon, CC310
 * random).
 *
 *   pvself run     every check; one "PVSELF <check> result=PASS|FAIL" line
 *                  each, then "PVSELF summary=PASS|FAIL fails=<n>"
 *   pvself stack   the provenance worker's never-used stack bytes
 *   bootloader, safe status, safe crash   (src/safe_nrf52.c)
 *
 * FROZEN VECTORS: vector set 1 (tools/vectors/provenance/set1/) through
 * ../prov_set1_runner.c, the same runner radiant/tests uses: the objects
 * ("PVSELF frozen_objects") and every scripted scenario ("PVSELF
 * frozen_<name>"), then "PVSELF frozen_vectors result=PASS|FAIL".
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include <psa/crypto.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_node_nvm.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_provenance.h>
#include <radiant/radiant_sec_provenance_crypto.h>

#include "fake_nvm.h"
#include "prov_set1_runner.h"
#include "prov_test_util.h"

/* ── The two port functions the node port needs from radiant_ant.c ────── */

static K_MUTEX_DEFINE(self_lock);

radiant_ant_err_t radiant_ant_provenance_locked(void (*fn)(void *arg), void *arg)
{
	if (fn == NULL || k_is_in_isr()) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	k_mutex_lock(&self_lock, K_FOREVER);
	fn(arg);
	k_mutex_unlock(&self_lock);
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

bool radiant_ant_provenance_radio_quiet(void)
{
	return true; /* no radio in this image */
}

/* ── Vectors ─────────────────────────────────────────────────────────── */

static const uint8_t rfc_x[32] = {
	0xC9, 0xAF, 0xA9, 0xD8, 0x45, 0xBA, 0x75, 0x16, 0x6B, 0x5C, 0x21, 0x57,
	0x67, 0xB1, 0xD6, 0x93, 0x4E, 0x50, 0xC3, 0xDB, 0x36, 0xE8, 0x9B, 0x12,
	0x7B, 0x8A, 0x62, 0x2B, 0x12, 0x0F, 0x67, 0x21,
};
static const uint8_t rfc_u[64] = {
	0x60, 0xFE, 0xD4, 0xBA, 0x25, 0x5A, 0x9D, 0x31, 0xC9, 0x61, 0xEB, 0x74,
	0xC6, 0x35, 0x6D, 0x68, 0xC0, 0x49, 0xB8, 0x92, 0x3B, 0x61, 0xFA, 0x6C,
	0xE6, 0x69, 0x62, 0x2E, 0x60, 0xF2, 0x9F, 0xB6,
	0x79, 0x03, 0xFE, 0x10, 0x08, 0xB8, 0xBC, 0x99, 0xA4, 0x1A, 0xE9, 0xE9,
	0x56, 0x28, 0xBC, 0x64, 0xF2, 0xF1, 0xB2, 0x0C, 0x2D, 0x7E, 0x9F, 0x51,
	0x77, 0xA3, 0xC2, 0x94, 0xD4, 0x46, 0x22, 0x99,
};
static const uint8_t rfc_sig_sample[64] = {
	0xEF, 0xD4, 0x8B, 0x2A, 0xAC, 0xB6, 0xA8, 0xFD, 0x11, 0x40, 0xDD, 0x9C,
	0xD4, 0x5E, 0x81, 0xD6, 0x9D, 0x2C, 0x87, 0x7B, 0x56, 0xAA, 0xF9, 0x91,
	0xC3, 0x4D, 0x0E, 0xA8, 0x4E, 0xAF, 0x37, 0x16,
	0xF7, 0xCB, 0x1C, 0x94, 0x2D, 0x65, 0x7C, 0x41, 0xD4, 0x36, 0xC7, 0xA1,
	0xB6, 0xE2, 0x9F, 0x65, 0xF3, 0xE9, 0x00, 0xDB, 0xB9, 0xAF, 0xF4, 0x06,
	0x4D, 0xC4, 0xAB, 0x2F, 0x84, 0x3A, 0xCD, 0xA8,
};
static const uint8_t rfc_sig_test[64] = {
	0xF1, 0xAB, 0xB0, 0x23, 0x51, 0x83, 0x51, 0xCD, 0x71, 0xD8, 0x81, 0x56,
	0x7B, 0x1E, 0xA6, 0x63, 0xED, 0x3E, 0xFC, 0xF6, 0xC5, 0x13, 0x2B, 0x35,
	0x4F, 0x28, 0xD3, 0xB0, 0xB7, 0xD3, 0x83, 0x67,
	0x01, 0x9F, 0x41, 0x13, 0x74, 0x2A, 0x2B, 0x14, 0xBD, 0x25, 0x92, 0x6B,
	0x49, 0xC6, 0x49, 0x15, 0x5F, 0x26, 0x7E, 0x60, 0xD3, 0x81, 0x4B, 0x4C,
	0x0C, 0xC8, 0x42, 0x50, 0xE4, 0x6F, 0x00, 0x83,
};
static const uint8_t cdh_qcavs[64] = {
	0x70, 0x0c, 0x48, 0xf7, 0x7f, 0x56, 0x58, 0x4c, 0x5c, 0xc6, 0x32, 0xca,
	0x65, 0x64, 0x0d, 0xb9, 0x1b, 0x6b, 0xac, 0xce, 0x3a, 0x4d, 0xf6, 0xb4,
	0x2c, 0xe7, 0xcc, 0x83, 0x88, 0x33, 0xd2, 0x87,
	0xdb, 0x71, 0xe5, 0x09, 0xe3, 0xfd, 0x9b, 0x06, 0x0d, 0xdb, 0x20, 0xba,
	0x5c, 0x51, 0xdc, 0xc5, 0x94, 0x8d, 0x46, 0xfb, 0xf6, 0x40, 0xdf, 0xe0,
	0x44, 0x17, 0x82, 0xca, 0xb8, 0x5f, 0xa4, 0xac,
};
static const uint8_t cdh_d[32] = {
	0x7d, 0x7d, 0xc5, 0xf7, 0x1e, 0xb2, 0x9d, 0xda, 0xf8, 0x0d, 0x62, 0x14,
	0x63, 0x2e, 0xea, 0xe0, 0x3d, 0x90, 0x58, 0xaf, 0x1f, 0xb6, 0xd2, 0x2e,
	0xd8, 0x0b, 0xad, 0xb6, 0x2b, 0xc1, 0xa5, 0x34,
};
static const uint8_t cdh_z[32] = {
	0x46, 0xfc, 0x62, 0x10, 0x64, 0x20, 0xff, 0x01, 0x2e, 0x54, 0xa4, 0x34,
	0xfb, 0xdd, 0x2d, 0x25, 0xcc, 0xc5, 0x85, 0x20, 0x60, 0x56, 0x1e, 0x68,
	0x04, 0x0d, 0xd7, 0x77, 0x89, 0x97, 0xbd, 0x7b,
};

static void unhex(const char *h, uint8_t *out, size_t n)
{
	for (size_t i = 0u; i < n; i++) {
		unsigned v = 0u;

		for (int k = 0; k < 2; k++) {
			char c = h[2u * i + (size_t)k];

			v <<= 4;
			v |= (c >= 'a') ? (unsigned)(c - 'a' + 10) : (unsigned)(c - '0');
		}
		out[i] = (uint8_t)v;
	}
}

static int fails;

static void report(const struct shell *sh, const char *what, bool ok)
{
	shell_print(sh, "PVSELF %s result=%s", what, ok ? "PASS" : "FAIL");
	if (!ok) {
		fails++;
	}
}

static void check_rfc6979(const struct shell *sh)
{
	uint8_t pub[33];
	uint8_t want[33];
	uint8_t sig[64];
	bool det;

	report(sh, "rfc6979_load", radiant_sec_prov_crypto_key_load(rfc_x, pub) == 0);
	radiant_sec_prov_compress(rfc_u, want);
	report(sh, "rfc6979_pubkey", memcmp(pub, want, 33u) == 0);
	report(sh, "rfc6979_sign_sample",
	       radiant_sec_prov_crypto_sign((const uint8_t *)"sample", 6u, sig) == 0);
	det = radiant_sec_prov_crypto_deterministic();
	shell_print(sh, "PVSELF backend deterministic=%d (0: randomised ECDSA, signature "
		    "vectors verify-only)", det ? 1 : 0);
	if (det) {
		report(sh, "rfc6979_sample_bytes", memcmp(sig, rfc_sig_sample, 64u) == 0);
	}
	report(sh, "rfc6979_sample_verifies",
	       radiant_sec_prov_crypto_verify(rfc_u, (const uint8_t *)"sample", 6u, sig) == 0);
	report(sh, "rfc6979_sign_test",
	       radiant_sec_prov_crypto_sign((const uint8_t *)"test", 4u, sig) == 0);
	if (det) {
		report(sh, "rfc6979_test_bytes", memcmp(sig, rfc_sig_test, 64u) == 0);
	}
	report(sh, "rfc6979_published_verify",
	       radiant_sec_prov_crypto_verify(rfc_u, (const uint8_t *)"sample", 6u,
					      rfc_sig_sample) == 0 &&
	       radiant_sec_prov_crypto_verify(rfc_u, (const uint8_t *)"test", 4u,
					      rfc_sig_test) == 0);
	memcpy(sig, rfc_sig_test, 64u);
	sig[63] ^= 1u;
	report(sh, "rfc6979_tamper_refused",
	       radiant_sec_prov_crypto_verify(rfc_u, (const uint8_t *)"test", 4u, sig) ==
	       RADIANT_SEC_EBADMAC);
	radiant_sec_prov_crypto_key_unload();
}

static void check_hkdf_sha(const struct shell *sh)
{
	static const struct {
		const char *ikm, *salt, *info, *okm;
		size_t ikm_n, salt_n, info_n, okm_n;
	} v[] = {
		{ "0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b", "000102030405060708090a0b0c",
		  "f0f1f2f3f4f5f6f7f8f9",
		  "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
		  "34007208d5b887185865", 22, 13, 10, 42 },
		{ "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
		  "202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f"
		  "404142434445464748494a4b4c4d4e4f",
		  "606162636465666768696a6b6c6d6e6f707172737475767778797a7b7c7d7e7f"
		  "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f"
		  "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf",
		  "b0b1b2b3b4b5b6b7b8b9babbbcbdbebfc0c1c2c3c4c5c6c7c8c9cacbcccdcecf"
		  "d0d1d2d3d4d5d6d7d8d9dadbdcdddedfe0e1e2e3e4e5e6e7e8e9eaebecedeeef"
		  "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff",
		  "b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c"
		  "59045a99cac7827271cb41c65e590e09da3275600c2f09b8367793a9aca3db71"
		  "cc30c58179ec3e87c14c01d5c1f3434f1d87", 80, 80, 80, 82 },
		{ "0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b", "", "",
		  "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d"
		  "9d201395faa4b61a96c8", 22, 0, 0, 42 },
	};
	static const char *const names[] = { "rfc5869_a1", "rfc5869_a2", "rfc5869_a3" };
	static uint8_t ikm[80], salt[80], info[80], want[82], got[82];

	for (size_t i = 0u; i < ARRAY_SIZE(v); i++) {
		int rc;

		unhex(v[i].ikm, ikm, v[i].ikm_n);
		unhex(v[i].salt, salt, v[i].salt_n);
		unhex(v[i].info, info, v[i].info_n);
		unhex(v[i].okm, want, v[i].okm_n);
		rc = radiant_sec_prov_crypto_hkdf(v[i].salt_n ? salt : NULL, v[i].salt_n, ikm,
						  v[i].ikm_n, v[i].info_n ? info : NULL,
						  v[i].info_n, got, v[i].okm_n);
		report(sh, names[i], rc == 0 && memcmp(got, want, v[i].okm_n) == 0);
	}
	unhex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", want, 32u);
	report(sh, "sha256_abc",
	       radiant_sec_prov_crypto_sha256((const uint8_t *)"abc", 3u, got) == 0 &&
	       memcmp(got, want, 32u) == 0);
}

static void check_points(const struct shell *sh)
{
	psa_key_attributes_t a = psa_key_attributes_init();
	psa_key_id_t id = PSA_KEY_ID_NULL;
	uint8_t raw[65];
	uint8_t z[32];
	uint8_t xy[64];
	uint8_t pub[33];
	size_t olen = 0u;
	psa_status_t st;

	/* The backend's ECDH against CAVP CDH COUNT 0 (PSA directly: the seam
	 * keeps its ephemeral private key to itself). */
	psa_set_key_type(&a, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
	psa_set_key_bits(&a, 256u);
	psa_set_key_algorithm(&a, PSA_ALG_ECDH);
	psa_set_key_usage_flags(&a, PSA_KEY_USAGE_DERIVE);
	st = psa_import_key(&a, cdh_d, sizeof(cdh_d), &id);
	raw[0] = 0x04u;
	memcpy(raw + 1, cdh_qcavs, 64u);
	if (st == PSA_SUCCESS) {
		st = psa_raw_key_agreement(PSA_ALG_ECDH, id, raw, sizeof(raw), z, sizeof(z),
					   &olen);
	}
	(void)psa_destroy_key(id);
	report(sh, "cavp_cdh_count0", st == PSA_SUCCESS && memcmp(z, cdh_z, 32u) == 0);

	report(sh, "peer_valid", radiant_sec_prov_crypto_peer_check(rfc_u) == 0);
	memset(xy, 0, sizeof(xy));
	report(sh, "peer_identity_refused",
	       radiant_sec_prov_crypto_peer_check(xy) == RADIANT_SEC_EINVAL);
	memcpy(xy, rfc_u, 64u);
	xy[63] ^= 1u;
	report(sh, "peer_off_curve_refused",
	       radiant_sec_prov_crypto_peer_check(xy) == RADIANT_SEC_EINVAL &&
	       radiant_sec_prov_crypto_eph_ecdh(xy, pub, z) == RADIANT_SEC_EINVAL);
	unhex("ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", xy, 32u);
	memcpy(xy + 32, rfc_u + 32, 32u);
	report(sh, "peer_x_eq_p_refused",
	       radiant_sec_prov_crypto_peer_check(xy) == RADIANT_SEC_EINVAL);
	report(sh, "eph_ecdh_runs", radiant_sec_prov_crypto_eph_ecdh(cdh_qcavs, pub, z) == 0);
}

/* ── The core end to end ─────────────────────────────────────────────── */

static const uint8_t chan[4] = { 0x34, 0x12, 0x0B, 0x05 };
static uint8_t cert_held[120];
static uint8_t pages[64][8];

static int manifest_fn(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES], void *ctx)
{
	ARG_UNUSED(ctx);
	for (uint32_t i = 0u; i < RADIANT_SEC_PROV_MANIFEST_BYTES; i++) {
		out[i] = (uint8_t)(0x40u + i);
	}
	/* Sibling: the FE-C channel beside the Bicycle Power one served
	 * (both permitted, 12.1.5). */
	out[27] = 0x34u;
	out[28] = 0x12u;
	out[29] = 0x11u;
	out[30] = 0x05u;
	out[0] = 1u;
	out[1] = 1u;
	return RADIANT_SEC_OK;
}

static void check_statement(const struct shell *sh)
{
	static const uint8_t nonce[16] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
					   0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F };
	struct radiant_sec_prov_serve_cfg cfg = { .floor_t = 0u, .budget16 = 9u };
	psa_key_attributes_t a = psa_key_attributes_init();
	psa_key_id_t id = PSA_KEY_ID_NULL;
	uint8_t pub[33];
	uint8_t priv[32];
	uint8_t raw[65];
	uint8_t pre[88];
	uint8_t tbs[140];
	struct pt_obj o;
	size_t olen = 0u;
	uint32_t n;
	bool ok;

	fake_nvm_wipe();
	ok = radiant_node_provenance_init() == RADIANT_SEC_PROV_UNPROVISIONED &&
	     radiant_node_provenance_pubkey(pub) == 0;
	pt_cert(cert_held, pub, 0x03u, 1u);
	ok = ok && radiant_node_provenance_cert_replace(cert_held) == 0;
	fake_nvm_reboot();
	ok = ok && radiant_node_provenance_init() == RADIANT_SEC_PROV_ACTIVE;
	memcpy(cfg.channel_id, chan, 4u);
	ok = ok && radiant_node_provenance_serve(PT_CH, &cfg, manifest_fn, NULL) == 0;
	report(sh, "node_boot_and_serve", ok);
	if (!ok) {
		return;
	}
	pt_get_statement(1u, nonce);
	k_sleep(K_SECONDS(2)); /* the worker signs (Oberon: well under 1 s) */
	n = pt_drain(pages, ARRAY_SIZE(pages));
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	report(sh, "statement_20_frames", n == 20u && pt_obj_done(&o) && o.len == 118u);

	/* TBS_plain under the negative label (vouch bit 0 set). */
	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_STMT_NEG, tbs);
	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_CERT, pre);
	memcpy(pre + 32, cert_held, 56u);
	(void)radiant_sec_prov_crypto_sha256(pre, sizeof(pre), tbs + 32);
	memcpy(tbs + 64, chan, 4u);
	tbs[68] = 0x00u;
	tbs[69] = 0x02u;
	memcpy(tbs + 70, nonce, 16u);
	memcpy(tbs + 86, o.b, 54u);

	ok = fake_nvm_peek(RADIANT_NODE_NVM_KEY_PROV_KEY, priv, sizeof(priv));
	psa_set_key_type(&a, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
	psa_set_key_bits(&a, 256u);
	psa_set_key_usage_flags(&a, PSA_KEY_USAGE_EXPORT);
	ok = ok && psa_import_key(&a, priv, sizeof(priv), &id) == PSA_SUCCESS &&
	     psa_export_public_key(id, raw, sizeof(raw), &olen) == PSA_SUCCESS;
	(void)psa_destroy_key(id);
	ok = ok && radiant_sec_prov_crypto_verify(raw + 1, tbs, sizeof(tbs), o.b + 54) == 0;
	report(sh, "statement_verifies", ok);
	radiant_node_provenance_quiesce();
}

/* Vector set 1: objects (signatures byte for byte on Oberon, which signs
 * deterministically), then every scripted scenario through the core. */
static void check_frozen(const struct shell *sh)
{
	static char why[200];
	bool det = false;
	int before = fails;
	int rc;

	rc = pv1_objects(why, sizeof(why), &det);
	if (rc != 0) {
		shell_print(sh, "PVSELF frozen_objects detail=%s", why);
	}
	report(sh, "frozen_objects", rc == 0 && det);
	for (unsigned int i = 0u; i < pv1_scenario_count(); i++) {
		char name[48];

		rc = pv1_scenario(i, why, sizeof(why));
		if (rc != 0) {
			shell_print(sh, "PVSELF frozen_%s detail=%s", pv1_scenario_name(i), why);
		}
		snprintk(name, sizeof(name), "frozen_%s", pv1_scenario_name(i));
		report(sh, name, rc == 0);
	}
	shell_print(sh, "PVSELF frozen_vectors result=%s", fails == before ? "PASS" : "FAIL");
}

static int cmd_run(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	fails = 0;
	(void)radiant_sec_prov_crypto_init();
	check_rfc6979(sh);
	check_hkdf_sha(sh);
	check_points(sh);
	check_statement(sh);
	check_frozen(sh);
	shell_print(sh, "PVSELF summary=%s fails=%d", fails == 0 ? "PASS" : "FAIL", fails);
	return 0;
}

static int cmd_stack(const struct shell *sh, size_t argc, char **argv)
{
	size_t unused = 0u;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (radiant_node_provenance_worker_stack_unused(&unused) != 0) {
		shell_print(sh, "PVSELF stack worker=not started (run 'pvself run' first)");
		return 0;
	}
	shell_print(sh, "PVSELF stack worker size=%u unused=%u",
		    (unsigned int)CONFIG_RADIANT_SEC_PROVENANCE_STACK_SIZE, (unsigned int)unused);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(pvself_cmds,
	SHELL_CMD(run, NULL, "run every provenance self-test", cmd_run),
	SHELL_CMD(stack, NULL, "the provenance worker's unused stack", cmd_stack),
	SHELL_SUBCMD_SET_END
);
SHELL_CMD_REGISTER(pvself, &pvself_cmds, "provenance self-test", NULL);

int main(void)
{
	return 0;
}
