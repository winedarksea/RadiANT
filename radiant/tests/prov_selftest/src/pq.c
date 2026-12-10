/* SPDX-License-Identifier: Apache-2.0 */
/*
 * pq.c - ADR 0030 phase 3: post-quantum candidates and the P-256 baseline,
 * measured on the board. TEST IMAGES ONLY (pq.conf / bench overlays): no
 * production image enables ML-DSA or ML-KEM, and nothing here is part of the
 * provenance wire format (owner ruling 2026-12-09, ADR 0030).
 *
 * Provenance: FIPS 204 (ML-DSA), FIPS 203 (ML-KEM); the PSA Crypto API 1.3
 * PQC extension as implemented by Oberon PSA Crypto in NCS v3.4.0
 * (include/psa/crypto_extra.h). The known answers are Oberon's own
 * (modules/crypto/oberon-psa-crypto/tests/src/oberon_test_ml_kem_dsa.c,
 * Apache-2.0, Copyright Oberon microsystems AG): SHAKE128-256 digests of the
 * ML-DSA-44 public key and deterministic signature for `seed`/`message`, and
 * of the ML-KEM-768 encapsulation key for `kem_rnd`. They are a regression
 * check of this build against the library's own tests, not an independent
 * conformance claim (tools/radiant_mldsa.py is the independent host check).
 *
 *   pvpq pq        ML-DSA-44 and ML-KEM-768: known answers, round trips,
 *                  tamper refusals, timings, the thread's stack high-water
 *   pvpq bench     the P-256 seam (key load, sign, verify, ephemeral ECDH),
 *                  SHA-256, HKDF and AES-CMAC timings on this backend
 *
 * Every line starts "PVSELF "; timings are "PVSELF time <op> n=<n>
 * us_each=<us>".
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include <psa/crypto.h>

#include <radiant/radiant_sec_provenance_crypto.h>

/* ML-DSA-44 signing peaks near 10.3 KB (nRF54L15 and nRF52840); P-256 under 4 KB. */
#if defined(PSA_WANT_ALG_DETERMINISTIC_ML_DSA)
#define PQ_STACK 24576
#else
#define PQ_STACK 8192
#endif

K_THREAD_STACK_DEFINE(pq_stack, PQ_STACK);
static struct k_thread pq_thread;
static int pq_fails;

static void pq_report(const struct shell *sh, const char *what, bool ok)
{
	if (!ok) {
		pq_fails++;
	}
	shell_print(sh, "PVSELF %s result=%s", what, ok ? "PASS" : "FAIL");
}

static uint32_t t0;

static void tic(void)
{
	t0 = k_cycle_get_32();
}

static void toc(const struct shell *sh, const char *op, unsigned int n)
{
	uint32_t dt = k_cycle_get_32() - t0;
	uint64_t us = k_cyc_to_us_floor64(dt);

	shell_print(sh, "PVSELF time %s n=%u us_each=%u", op, n, (unsigned int)(us / n));
}

#if defined(PSA_WANT_ALG_DETERMINISTIC_ML_DSA) && defined(PSA_WANT_ALG_ML_KEM)

#define MLDSA44_PK  1312u
#define MLDSA44_SIG 2420u
#define MLKEM768_PK 1184u
#define MLKEM768_CT 1088u

static const uint8_t seed[32] = {
	0x6D, 0xBB, 0xC4, 0x37, 0x51, 0x36, 0xDF, 0x3B, 0x07, 0xF7, 0xC7, 0x0E, 0x63, 0x9E, 0x22, 0x3E,
	0x17, 0x7E, 0x7F, 0xD5, 0x3B, 0x16, 0x1B, 0x3F, 0x4D, 0x57, 0x79, 0x17, 0x94, 0xF1, 0x26, 0x24};
static const uint8_t seed2[32] = {
	0xF6, 0x96, 0x48, 0x40, 0x48, 0xEC, 0x21, 0xF9, 0x6C, 0xF5, 0x0A, 0x56, 0xD0, 0x75, 0x9C, 0x44,
	0x8F, 0x37, 0x79, 0x75, 0x2F, 0x03, 0x83, 0xD3, 0x74, 0x49, 0x69, 0x06, 0x94, 0xCF, 0x7A, 0x68};
static const uint8_t message[32] = {
	0x20, 0xA7, 0xB7, 0xE1, 0x0F, 0x70, 0x49, 0x6C, 0xC3, 0x82, 0x20, 0xB9, 0x44, 0xDE, 0xF6, 0x99,
	0xBF, 0x14, 0xD1, 0x4E, 0x55, 0xCF, 0x4C, 0x90, 0xA1, 0x2C, 0x1B, 0x33, 0xFC, 0x80, 0xFF, 0xFF};
/* SHAKE128-256 digests. */
static const uint8_t pk_44[32] = {
	0x0c, 0xbe, 0x62, 0x18, 0xa6, 0xf5, 0x2d, 0x7b, 0x5c, 0x1a, 0xfb, 0xb5, 0xfd, 0x37, 0xf7, 0xe9,
	0x7e, 0x0c, 0x86, 0x4f, 0xff, 0x42, 0x8b, 0x96, 0x42, 0x00, 0xf4, 0x02, 0x37, 0xf6, 0x82, 0x37};
static const uint8_t sigD_44[32] = {
	0xe6, 0xc8, 0x83, 0x24, 0x68, 0x80, 0xc8, 0xc1, 0x2f, 0xe2, 0x32, 0x6a, 0x1e, 0xe8, 0xbc, 0xb9,
	0xe4, 0xc8, 0xe1, 0xaa, 0x8b, 0x32, 0x41, 0x91, 0xb4, 0x71, 0x8e, 0xeb, 0x79, 0x36, 0xdf, 0x06};
static const uint8_t pk_768[32] = {
	0xfd, 0xec, 0x3f, 0x7c, 0x6b, 0x0b, 0x82, 0xdb, 0x46, 0x4c, 0x8b, 0x2b, 0x2b, 0xc6, 0x4c, 0xd5,
	0x84, 0xdf, 0xe3, 0x2f, 0x5a, 0x0f, 0xd3, 0x18, 0x04, 0xa9, 0x71, 0xfa, 0xc1, 0xac, 0xd1, 0xe6};

static uint8_t pq_pub[MLKEM768_PK > MLDSA44_PK ? MLKEM768_PK : MLDSA44_PK];
static uint8_t pq_sig[MLDSA44_SIG];
static uint8_t pq_ct[MLKEM768_CT];

static bool shake_eq(const uint8_t *in, size_t n, const uint8_t want[32])
{
	uint8_t h[32];
	size_t hl = 0u;

	return psa_hash_compute(PSA_ALG_SHAKE128_256, in, n, h, sizeof(h), &hl) == PSA_SUCCESS &&
	       hl == 32u && memcmp(h, want, 32u) == 0;
}

static void mldsa44(const struct shell *sh)
{
	psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
	psa_key_id_t key = 0, pkey = 0, gkey = 0;
	size_t pl = 0u, sl = 0u;
	psa_status_t st;
	unsigned int i;
	const unsigned int n = 5u;

	psa_set_key_usage_flags(&a, PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_VERIFY_MESSAGE);
	psa_set_key_algorithm(&a, PSA_ALG_DETERMINISTIC_ML_DSA);
	psa_set_key_type(&a, PSA_KEY_TYPE_ML_DSA_KEY_PAIR);
	psa_set_key_bits(&a, 128);

	tic();
	st = psa_import_key(&a, seed, sizeof(seed), &key);
	if (st == PSA_SUCCESS) {
		st = psa_export_public_key(key, pq_pub, sizeof(pq_pub), &pl);
	}
	toc(sh, "mldsa44_keyexpand", 1u);
	pq_report(sh, "mldsa44_import_seed", st == PSA_SUCCESS && pl == MLDSA44_PK);
	pq_report(sh, "mldsa44_kat_pk", st == PSA_SUCCESS && shake_eq(pq_pub, pl, pk_44));

	tic();
	for (i = 0u; i < n && st == PSA_SUCCESS; i++) {
		st = psa_sign_message(key, PSA_ALG_DETERMINISTIC_ML_DSA, message, sizeof(message),
				      pq_sig, sizeof(pq_sig), &sl);
	}
	toc(sh, "mldsa44_sign_det", n);
	pq_report(sh, "mldsa44_sign_det", st == PSA_SUCCESS && sl == MLDSA44_SIG);
	pq_report(sh, "mldsa44_kat_sig_det", st == PSA_SUCCESS && shake_eq(pq_sig, sl, sigD_44));

	/* Verify under the public key alone, as a verifier holds it. */
	psa_reset_key_attributes(&a);
	psa_set_key_usage_flags(&a, PSA_KEY_USAGE_VERIFY_MESSAGE);
	psa_set_key_algorithm(&a, PSA_ALG_DETERMINISTIC_ML_DSA);
	psa_set_key_type(&a, PSA_KEY_TYPE_ML_DSA_PUBLIC_KEY);
	psa_set_key_bits(&a, 128);
	st = psa_import_key(&a, pq_pub, pl, &pkey);
	pq_report(sh, "mldsa44_import_pub", st == PSA_SUCCESS);
	tic();
	for (i = 0u; i < n && st == PSA_SUCCESS; i++) {
		st = psa_verify_message(pkey, PSA_ALG_DETERMINISTIC_ML_DSA, message,
					sizeof(message), pq_sig, sl);
	}
	toc(sh, "mldsa44_verify", n);
	pq_report(sh, "mldsa44_verify", st == PSA_SUCCESS);
	pq_sig[100] ^= 0x01u;
	pq_report(sh, "mldsa44_tamper_refused",
		  psa_verify_message(pkey, PSA_ALG_DETERMINISTIC_ML_DSA, message, sizeof(message),
				     pq_sig, sl) == PSA_ERROR_INVALID_SIGNATURE);
	pq_sig[100] ^= 0x01u;

	/* Hedged signing and a fresh key (the random source of this build). */
	psa_reset_key_attributes(&a);
	psa_set_key_usage_flags(&a, PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_VERIFY_MESSAGE);
	psa_set_key_algorithm(&a, PSA_ALG_ML_DSA);
	psa_set_key_type(&a, PSA_KEY_TYPE_ML_DSA_KEY_PAIR);
	psa_set_key_bits(&a, 128);
	tic();
	st = psa_generate_key(&a, &gkey);
	toc(sh, "mldsa44_keygen", 1u);
	pq_report(sh, "mldsa44_keygen", st == PSA_SUCCESS);
	tic();
	for (i = 0u; i < n && st == PSA_SUCCESS; i++) {
		st = psa_sign_message(gkey, PSA_ALG_ML_DSA, seed2, sizeof(seed2), pq_sig,
				      sizeof(pq_sig), &sl);
	}
	toc(sh, "mldsa44_sign_hedged", n);
	pq_report(sh, "mldsa44_hedged_verifies",
		  st == PSA_SUCCESS &&
			  psa_verify_message(gkey, PSA_ALG_ML_DSA, seed2, sizeof(seed2), pq_sig,
					     sl) == PSA_SUCCESS);
	(void)psa_destroy_key(key);
	(void)psa_destroy_key(pkey);
	(void)psa_destroy_key(gkey);
}

static void mlkem768(const struct shell *sh)
{
	static const uint8_t kem_rnd[64] = {
		0x6D, 0xBB, 0xC4, 0x37, 0x51, 0x36, 0xDF, 0x3B, 0x07, 0xF7, 0xC7, 0x0E, 0x63,
		0x9E, 0x22, 0x3E, 0x17, 0x7E, 0x7F, 0xD5, 0x3B, 0x16, 0x1B, 0x3F, 0x4D, 0x57,
		0x79, 0x17, 0x94, 0xF1, 0x26, 0x24, 0xF6, 0x96, 0x48, 0x40, 0x48, 0xEC, 0x21,
		0xF9, 0x6C, 0xF5, 0x0A, 0x56, 0xD0, 0x75, 0x9C, 0x44, 0x8F, 0x37, 0x79, 0x75,
		0x2F, 0x03, 0x83, 0xD3, 0x74, 0x49, 0x69, 0x06, 0x94, 0xCF, 0x7A, 0x68};
	psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
	psa_key_attributes_t sa = PSA_KEY_ATTRIBUTES_INIT;
	psa_key_id_t key = 0, pkey = 0, s1 = 0, s2 = 0;
	uint8_t ss1[32], ss2[32];
	size_t pl = 0u, cl = 0u, l1 = 0u, l2 = 0u;
	psa_status_t st;
	unsigned int i;
	const unsigned int n = 5u;

	psa_set_key_usage_flags(&a, PSA_KEY_USAGE_DECRYPT);
	psa_set_key_algorithm(&a, PSA_ALG_ML_KEM);
	psa_set_key_type(&a, PSA_KEY_TYPE_ML_KEM_KEY_PAIR);
	psa_set_key_bits(&a, 768);
	tic();
	st = psa_import_key(&a, kem_rnd, sizeof(kem_rnd), &key);
	if (st == PSA_SUCCESS) {
		st = psa_export_public_key(key, pq_pub, sizeof(pq_pub), &pl);
	}
	toc(sh, "mlkem768_keyexpand", 1u);
	pq_report(sh, "mlkem768_import_seed", st == PSA_SUCCESS && pl == MLKEM768_PK);
	pq_report(sh, "mlkem768_kat_ek", st == PSA_SUCCESS && shake_eq(pq_pub, pl, pk_768));

	psa_reset_key_attributes(&a);
	psa_set_key_usage_flags(&a, PSA_KEY_USAGE_ENCRYPT);
	psa_set_key_algorithm(&a, PSA_ALG_ML_KEM);
	psa_set_key_type(&a, PSA_KEY_TYPE_ML_KEM_PUBLIC_KEY);
	psa_set_key_bits(&a, 768);
	st = psa_import_key(&a, pq_pub, pl, &pkey);

	/* The shared secret as an exportable derive key, as the KDF would take it. */
	psa_set_key_usage_flags(&sa, PSA_KEY_USAGE_EXPORT);
	psa_set_key_algorithm(&sa, PSA_ALG_HKDF(PSA_ALG_SHA_256));
	psa_set_key_type(&sa, PSA_KEY_TYPE_DERIVE);
	psa_set_key_bits(&sa, 256);

	tic();
	for (i = 0u; i < n && st == PSA_SUCCESS; i++) {
		if (s1 != 0) {
			(void)psa_destroy_key(s1);
		}
		st = psa_encapsulate(pkey, PSA_ALG_ML_KEM, &sa, &s1, pq_ct, sizeof(pq_ct), &cl);
	}
	toc(sh, "mlkem768_encaps", n);
	pq_report(sh, "mlkem768_encaps", st == PSA_SUCCESS && cl == MLKEM768_CT);
	tic();
	for (i = 0u; i < n && st == PSA_SUCCESS; i++) {
		if (s2 != 0) {
			(void)psa_destroy_key(s2);
		}
		st = psa_decapsulate(key, PSA_ALG_ML_KEM, pq_ct, cl, &sa, &s2);
	}
	toc(sh, "mlkem768_decaps", n);
	pq_report(sh, "mlkem768_roundtrip",
		  st == PSA_SUCCESS && psa_export_key(s1, ss1, sizeof(ss1), &l1) == PSA_SUCCESS &&
			  psa_export_key(s2, ss2, sizeof(ss2), &l2) == PSA_SUCCESS && l1 == 32u &&
			  l2 == 32u && memcmp(ss1, ss2, 32u) == 0);
	/* Implicit rejection: a tampered ciphertext decapsulates to a different secret. */
	(void)psa_destroy_key(s2);
	s2 = 0;
	pq_ct[0] ^= 0x01u;
	st = psa_decapsulate(key, PSA_ALG_ML_KEM, pq_ct, cl, &sa, &s2);
	pq_report(sh, "mlkem768_tamper_implicit_reject",
		  st == PSA_SUCCESS && psa_export_key(s2, ss2, sizeof(ss2), &l2) == PSA_SUCCESS &&
			  memcmp(ss1, ss2, 32u) != 0);
	(void)psa_destroy_key(key);
	(void)psa_destroy_key(pkey);
	(void)psa_destroy_key(s1);
	(void)psa_destroy_key(s2);
}

static void pq_body(void *p1, void *p2, void *p3)
{
	const struct shell *sh = p1;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	mldsa44(sh);
	mlkem768(sh);
}

static int cmd_pq(const struct shell *sh, size_t argc, char **argv)
{
	size_t unused = 0u;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	pq_fails = 0;
	(void)psa_crypto_init();
	k_thread_create(&pq_thread, pq_stack, K_THREAD_STACK_SIZEOF(pq_stack), pq_body,
			(void *)sh, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	k_thread_join(&pq_thread, K_FOREVER);
	(void)k_thread_stack_space_get(&pq_thread, &unused);
	shell_print(sh, "PVSELF stack pq size=%u used=%u", (unsigned int)PQ_STACK,
		    (unsigned int)(PQ_STACK - unused));
	shell_print(sh, "PVSELF pq summary=%s fails=%d", pq_fails == 0 ? "PASS" : "FAIL", pq_fails);
	return 0;
}

#else

static int cmd_pq(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "PVSELF pq summary=SKIP (build with -DEXTRA_CONF_FILE=pq.conf)");
	return 0;
}

#endif

/* ── The P-256 baseline: the seam the production image ships ─────────── */

static void bench_body(void *p1, void *p2, void *p3)
{
	const struct shell *sh = p1;
	static uint8_t buf[1024];
	uint8_t priv[32], pub_c[33], sig[64], h[32], z[32], eph[33], okm[64];
	uint8_t xy[64];
	size_t xl = 0u;
	unsigned int i;
	const unsigned int n = 10u;
	int rc = 0;
	psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
	psa_key_id_t kid = 0;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	memset(buf, 0x5a, sizeof(buf));

	tic();
	rc = radiant_sec_prov_crypto_keygen(priv);
	toc(sh, "p256_keygen", 1u);
	tic();
	for (i = 0u; i < n && rc == 0; i++) {
		rc = radiant_sec_prov_crypto_key_load(priv, pub_c);
	}
	toc(sh, "p256_key_load", n);
	tic();
	for (i = 0u; i < n && rc == 0; i++) {
		rc = radiant_sec_prov_crypto_sign(buf, 118u, sig);
	}
	toc(sh, "p256_sign_118", n);
	pq_report(sh, "p256_sign", rc == 0);

	/* Verify wants X || Y: export it through PSA from the private scalar. */
	psa_set_key_usage_flags(&a, PSA_KEY_USAGE_EXPORT);
	psa_set_key_algorithm(&a, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
	psa_set_key_type(&a, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
	psa_set_key_bits(&a, 256);
	if (psa_import_key(&a, priv, sizeof(priv), &kid) == PSA_SUCCESS) {
		uint8_t raw[65];

		if (psa_export_public_key(kid, raw, sizeof(raw), &xl) == PSA_SUCCESS && xl == 65u) {
			memcpy(xy, &raw[1], 64u);
		}
		(void)psa_destroy_key(kid);
	}
	tic();
	for (i = 0u; i < n && rc == 0; i++) {
		rc = radiant_sec_prov_crypto_verify(xy, buf, 118u, sig);
	}
	toc(sh, "p256_verify_118", n);
	pq_report(sh, "p256_verify", rc == 0 && xl == 65u);

	tic();
	for (i = 0u; i < n && rc == 0; i++) {
		rc = radiant_sec_prov_crypto_eph_ecdh(xy, eph, z);
	}
	toc(sh, "p256_eph_ecdh", n);
	pq_report(sh, "p256_eph_ecdh", rc == 0);

	tic();
	for (i = 0u; i < n && rc == 0; i++) {
		rc = radiant_sec_prov_crypto_sha256(buf, sizeof(buf), h);
	}
	toc(sh, "sha256_1k", n);
	tic();
	for (i = 0u; i < n && rc == 0; i++) {
		rc = radiant_sec_prov_crypto_hkdf(h, 32u, z, 32u, buf, 16u, okm, sizeof(okm));
	}
	toc(sh, "hkdf_64", n);
	pq_report(sh, "sha_hkdf", rc == 0);

	/* Raw PSA, randomised ECDSA and ECDH under a fixed scalar: the numbers of
	 * whichever driver PSA dispatches to, independent of the seam's
	 * deterministic-ECDSA key policy (CryptoCell-310 has no deterministic
	 * ECDSA, so the seam cannot generate keys when CC3XX is enabled). */
	{
		static const uint8_t d[32] = {
			1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
			17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32};
		uint8_t raw[65], sec[32];
		size_t rl = 0u, sl = 0u, gl = 0u;
		psa_key_id_t sk = 0, xk = 0;
		psa_status_t st;

		psa_reset_key_attributes(&a);
		psa_set_key_usage_flags(&a, PSA_KEY_USAGE_SIGN_MESSAGE |
						    PSA_KEY_USAGE_VERIFY_MESSAGE);
		psa_set_key_algorithm(&a, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
		psa_set_key_type(&a, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
		psa_set_key_bits(&a, 256);
		st = psa_import_key(&a, d, sizeof(d), &sk);
		if (st == PSA_SUCCESS) {
			st = psa_export_public_key(sk, raw, sizeof(raw), &rl);
		}
		tic();
		for (i = 0u; i < n && st == PSA_SUCCESS; i++) {
			st = psa_sign_message(sk, PSA_ALG_ECDSA(PSA_ALG_SHA_256), buf, 118u, sig,
					      sizeof(sig), &gl);
		}
		toc(sh, "raw_ecdsa_rand_sign_118", n);
		tic();
		for (i = 0u; i < n && st == PSA_SUCCESS; i++) {
			st = psa_verify_message(sk, PSA_ALG_ECDSA(PSA_ALG_SHA_256), buf, 118u, sig,
						gl);
		}
		toc(sh, "raw_ecdsa_verify_118", n);
		pq_report(sh, "raw_ecdsa", st == PSA_SUCCESS);
		psa_reset_key_attributes(&a);
		psa_set_key_usage_flags(&a, PSA_KEY_USAGE_DERIVE);
		psa_set_key_algorithm(&a, PSA_ALG_ECDH);
		psa_set_key_type(&a, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
		psa_set_key_bits(&a, 256);
		st = psa_import_key(&a, d, sizeof(d), &xk);
		tic();
		for (i = 0u; i < n && st == PSA_SUCCESS; i++) {
			st = psa_raw_key_agreement(PSA_ALG_ECDH, xk, raw, rl, sec, sizeof(sec), &sl);
		}
		toc(sh, "raw_ecdh", n);
		pq_report(sh, "raw_ecdh", st == PSA_SUCCESS && sl == 32u);
		(void)psa_destroy_key(sk);
		(void)psa_destroy_key(xk);
	}

#if defined(PSA_WANT_ALG_CMAC) && defined(PSA_WANT_KEY_TYPE_AES)
	{
		uint8_t mac[16];
		size_t ml = 0u;
		psa_status_t st;

		psa_reset_key_attributes(&a);
		psa_set_key_usage_flags(&a, PSA_KEY_USAGE_SIGN_MESSAGE);
		psa_set_key_algorithm(&a, PSA_ALG_CMAC);
		psa_set_key_type(&a, PSA_KEY_TYPE_AES);
		psa_set_key_bits(&a, 128);
		st = psa_import_key(&a, h, 16u, &kid);
		tic();
		for (i = 0u; i < n && st == PSA_SUCCESS; i++) {
			st = psa_mac_compute(kid, PSA_ALG_CMAC, buf, 64u, mac, sizeof(mac), &ml);
		}
		toc(sh, "aes_cmac_64", n);
		pq_report(sh, "aes_cmac", st == PSA_SUCCESS && ml == 16u);
		(void)psa_destroy_key(kid);
	}
#else
	shell_print(sh, "PVSELF time aes_cmac_64 n=0 us_each=SKIP (no PSA CMAC in this build)");
#endif
}

static int cmd_bench(const struct shell *sh, size_t argc, char **argv)
{
	size_t unused = 0u;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	pq_fails = 0;
	(void)radiant_sec_prov_crypto_init();
	k_thread_create(&pq_thread, pq_stack, K_THREAD_STACK_SIZEOF(pq_stack), bench_body,
			(void *)sh, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	k_thread_join(&pq_thread, K_FOREVER);
	(void)k_thread_stack_space_get(&pq_thread, &unused);
	shell_print(sh, "PVSELF stack bench size=%u used=%u", (unsigned int)PQ_STACK,
		    (unsigned int)(PQ_STACK - unused));
	shell_print(sh, "PVSELF bench summary=%s fails=%d", pq_fails == 0 ? "PASS" : "FAIL",
		    pq_fails);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(pvpq_cmds,
	SHELL_CMD(pq, NULL, "ML-DSA-44 / ML-KEM-768 known answers and timings (test only)", cmd_pq),
	SHELL_CMD(bench, NULL, "P-256 / SHA / HKDF / CMAC timings on this backend", cmd_bench),
	SHELL_SUBCMD_SET_END
);
SHELL_CMD_REGISTER(pvpq, &pvpq_cmds, "provenance PQ test and crypto baseline", NULL);
