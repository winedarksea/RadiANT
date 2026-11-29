/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_provenance_psa.c - device provenance through the real PSA backend
 * (src/radiant_sec_provenance_psa.c over mbedTLS / TF-PSA-Crypto on
 * native_sim): published primitive vectors, point validation, and the core
 * and node port end to end with real signatures, ECDH and HKDF.
 *
 * Provenance: RFC 6979 appendix A.2.5 (P-256, SHA-256, "sample" and "test");
 * RFC 5869 appendix A.1 to A.3 (HKDF-SHA256); FIPS 180-4 (SHA-256 "abc");
 * NIST CAVP KAS ECC CDH primitive test, [P-256] COUNT 0
 * (KAS_ECC_CDH_PrimitiveTest.txt, CAVS 14.1); docs/radiant-security.md
 * section 12 for the TBS layouts and the session key derivation. The values
 * are the published ones, as also pinned by tools/test_radiant_p256.py.
 *
 * FROZEN VECTORS: PENDING. Package 4a-model freezes vector set 1 into
 * tools/vectors/provenance/; test_frozen_vectors_pending below is the place
 * they land (statement and opening-statement TBS bytes and signatures for a
 * fixed device key and ephemeral key, session keys, MAC tags), and it skips
 * until then.
 *
 * Runs in radiant.unit.provenance_psa only.
 */

#include <zephyr/ztest.h>

#include <string.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)

#include <psa/crypto.h>

#include <radiant/radiant_node_nvm.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_provenance.h>
#include <radiant/radiant_sec_provenance_crypto.h>

#include "fake_nvm.h"
#include "prov_test_util.h"

/* ── Published vectors ───────────────────────────────────────────────── */

/* RFC 6979 A.2.5. */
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

/* CAVP KAS ECC CDH, P-256, COUNT 0. */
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
static const uint8_t cdh_qiut_c[33] = {
	0x03, /* QIUTy ends 0x41: odd */
	0xea, 0xd2, 0x18, 0x59, 0x01, 0x19, 0xe8, 0x87, 0x6b, 0x29, 0x14, 0x6f,
	0xf8, 0x9c, 0xa6, 0x17, 0x70, 0xc4, 0xed, 0xbb, 0xf9, 0x7d, 0x38, 0xce,
	0x38, 0x5e, 0xd2, 0x81, 0xd8, 0xa6, 0xb2, 0x30,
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

static void prov_psa_before(void *f)
{
	ARG_UNUSED(f);
	radiant_sec_prov_crypto_test_next_eph(NULL);
}

ZTEST_SUITE(provenance_psa, NULL, NULL, prov_psa_before, NULL, NULL);

ZTEST(provenance_psa, test_rfc6979_a25_public_key_and_signatures)
{
	uint8_t pub[33];
	uint8_t want[33];
	uint8_t sig[64];

	zassert_ok(radiant_sec_prov_crypto_key_load(rfc_x, pub));
	radiant_sec_prov_compress(rfc_u, want);
	zassert_mem_equal(pub, want, 33u, "public key from the RFC 6979 scalar");

	zassert_ok(radiant_sec_prov_crypto_sign((const uint8_t *)"sample", 6u, sig));
	if (radiant_sec_prov_crypto_deterministic()) {
		zassert_mem_equal(sig, rfc_sig_sample, 64u, "RFC 6979 'sample'");
	}
	zassert_ok(radiant_sec_prov_crypto_verify(rfc_u, (const uint8_t *)"sample", 6u, sig));
	zassert_ok(radiant_sec_prov_crypto_sign((const uint8_t *)"test", 4u, sig));
	if (radiant_sec_prov_crypto_deterministic()) {
		zassert_mem_equal(sig, rfc_sig_test, 64u, "RFC 6979 'test'");
	}
	/* mbedTLS has deterministic ECDSA; anything else here is a regression. */
	zassert_true(radiant_sec_prov_crypto_deterministic());
	/* The published signatures verify (the verify-only fallback). */
	zassert_ok(radiant_sec_prov_crypto_verify(rfc_u, (const uint8_t *)"sample", 6u,
						  rfc_sig_sample));
	zassert_ok(radiant_sec_prov_crypto_verify(rfc_u, (const uint8_t *)"test", 4u,
						  rfc_sig_test));
	/* A flipped bit does not. */
	memcpy(sig, rfc_sig_test, 64u);
	sig[63] ^= 1u;
	zassert_equal(radiant_sec_prov_crypto_verify(rfc_u, (const uint8_t *)"test", 4u, sig),
		      RADIANT_SEC_EBADMAC);
	radiant_sec_prov_crypto_key_unload();
	zassert_equal(radiant_sec_prov_crypto_sign((const uint8_t *)"x", 1u, sig),
		      RADIANT_SEC_ENOKEY);
}

ZTEST(provenance_psa, test_rfc5869_a1_to_a3)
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
	uint8_t ikm[80], salt[80], info[80], want[82], got[82];

	for (size_t i = 0u; i < ARRAY_SIZE(v); i++) {
		unhex(v[i].ikm, ikm, v[i].ikm_n);
		unhex(v[i].salt, salt, v[i].salt_n);
		unhex(v[i].info, info, v[i].info_n);
		unhex(v[i].okm, want, v[i].okm_n);
		zassert_ok(radiant_sec_prov_crypto_hkdf(v[i].salt_n ? salt : NULL, v[i].salt_n,
							ikm, v[i].ikm_n,
							v[i].info_n ? info : NULL, v[i].info_n,
							got, v[i].okm_n), "A.%u", (unsigned)i + 1u);
		zassert_mem_equal(got, want, v[i].okm_n, "RFC 5869 A.%u", (unsigned)i + 1u);
	}
}

ZTEST(provenance_psa, test_sha256_fips180_abc)
{
	uint8_t want[32];
	uint8_t got[32];

	unhex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", want, 32u);
	zassert_ok(radiant_sec_prov_crypto_sha256((const uint8_t *)"abc", 3u, got));
	zassert_mem_equal(got, want, 32u);
}

ZTEST(provenance_psa, test_ephemeral_ecdh_matches_cavp_cdh_and_destroys_the_key)
{
	uint8_t pub[33];
	uint8_t z[32];

	radiant_sec_prov_crypto_test_next_eph(cdh_d);
	zassert_ok(radiant_sec_prov_crypto_eph_ecdh(cdh_qcavs, pub, z));
	zassert_mem_equal(pub, cdh_qiut_c, 33u, "QIUT");
	zassert_mem_equal(z, cdh_z, 32u, "ZIUT");
	/* The next one is a fresh random key: a different public key. */
	zassert_ok(radiant_sec_prov_crypto_eph_ecdh(cdh_qcavs, pub, z));
	zassert_true(memcmp(pub, cdh_qiut_c, 33u) != 0);
}

ZTEST(provenance_psa, test_verifier_keys_off_the_curve_or_the_identity_are_refused)
{
	uint8_t xy[64];
	uint8_t pub[33];
	uint8_t z[32];

	zassert_ok(radiant_sec_prov_crypto_peer_check(rfc_u));
	memset(xy, 0, sizeof(xy));
	zassert_equal(radiant_sec_prov_crypto_peer_check(xy), RADIANT_SEC_EINVAL, "identity");
	memcpy(xy, rfc_u, 64u);
	xy[63] ^= 0x01u;
	zassert_equal(radiant_sec_prov_crypto_peer_check(xy), RADIANT_SEC_EINVAL, "off curve");
	zassert_equal(radiant_sec_prov_crypto_eph_ecdh(xy, pub, z), RADIANT_SEC_EINVAL);
	/* x = p (not reduced): p = 2^256 - 2^224 + 2^192 + 2^96 - 1. */
	unhex("ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", xy, 32u);
	memcpy(xy + 32, rfc_u + 32, 32u);
	zassert_equal(radiant_sec_prov_crypto_peer_check(xy), RADIANT_SEC_EINVAL, "x = p");
	/* A scalar of zero is not a key. */
	memset(z, 0, sizeof(z));
	zassert_equal(radiant_sec_prov_crypto_key_load(z, pub), RADIANT_SEC_EINVAL);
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
	out[1] = 1u; /* simulated source: negative, as every simulator here */
	return RADIANT_SEC_OK;
}

/* The device public key as X || Y, from the "atk" record, outside the
 * code under test. */
static void device_xy(uint8_t xy[64])
{
	uint8_t priv[32];
	uint8_t raw[65];
	size_t olen = 0u;
	psa_key_attributes_t a = psa_key_attributes_init();
	psa_key_id_t id = PSA_KEY_ID_NULL;

	zassert_true(fake_nvm_peek(RADIANT_NODE_NVM_KEY_PROV_KEY, priv, sizeof(priv)));
	psa_set_key_type(&a, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
	psa_set_key_bits(&a, 256u);
	psa_set_key_usage_flags(&a, PSA_KEY_USAGE_EXPORT);
	zassert_equal(psa_import_key(&a, priv, sizeof(priv), &id), PSA_SUCCESS);
	zassert_equal(psa_export_public_key(id, raw, sizeof(raw), &olen), PSA_SUCCESS);
	(void)psa_destroy_key(id);
	memcpy(xy, raw + 1, 64u);
}

static void boot_and_serve(void)
{
	uint8_t pub[33];
	struct radiant_sec_prov_serve_cfg cfg = { .floor_t = 0u, .budget16 = 9u };

	fake_nvm_wipe();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_ok(radiant_node_provenance_pubkey(pub));
	pt_cert(cert_held, pub, 0x03u, 1u);
	zassert_ok(radiant_node_provenance_cert_replace(cert_held));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_ACTIVE);
	memcpy(cfg.channel_id, chan, 4u);
	zassert_ok(radiant_node_provenance_serve(PT_CH, &cfg, manifest_fn, NULL));
	k_sleep(K_SECONDS(31));
}

static void tbs_head(uint8_t *t, enum radiant_sec_prov_label l, uint8_t sub, uint8_t op)
{
	uint8_t pre[32 + 56];

	radiant_sec_prov_label(l, t);
	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_CERT, pre);
	memcpy(pre + 32, cert_held, 56u);
	zassert_ok(radiant_sec_prov_crypto_sha256(pre, sizeof(pre), t + 32));
	memcpy(t + 64, chan, 4u);
	t[68] = sub;
	t[69] = op;
}

static void collect(struct pt_obj *o, uint8_t kind, uint32_t want_frames)
{
	uint32_t n;

	k_sleep(K_MSEC(100)); /* the worker signs */
	n = pt_drain(pages, ARRAY_SIZE(pages));
	zassert_equal(n, want_frames);
	pt_obj_init(o, kind);
	for (uint32_t i = 0u; i < n; i++) {
		zassert_true(pt_obj_feed(o, pages[i]));
	}
	zassert_true(pt_obj_done(o));
}

ZTEST(provenance_psa, test_a_plain_statement_verifies_under_the_device_key)
{
	static const uint8_t nonce[16] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
					   0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F };
	uint8_t tbs[140];
	uint8_t xy[64];
	struct pt_obj o;

	boot_and_serve();
	pt_get_statement(1u, nonce);
	collect(&o, RADIANT_SEC_PROV_KIND_STATEMENT, 20u);
	zassert_equal(o.len, 118u);
	tbs_head(tbs, RADIANT_SEC_PROV_LABEL_STMT_NEG, 0x00u, 0x02u);
	memcpy(tbs + 70, nonce, 16u);
	memcpy(tbs + 86, o.b, 54u);
	device_xy(xy);
	zassert_ok(radiant_sec_prov_crypto_verify(xy, tbs, sizeof(tbs), o.b + 54));
	/* Under the positive label it must not verify (12.1.2). */
	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_STMT, tbs);
	zassert_equal(radiant_sec_prov_crypto_verify(xy, tbs, sizeof(tbs), o.b + 54),
		      RADIANT_SEC_EBADMAC);
	radiant_node_provenance_quiesce();
}

ZTEST(provenance_psa, test_an_open_derives_the_section_12_1_7_keys_and_verifies)
{
	static const uint8_t ctx[15] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
	uint8_t tbs[237];
	uint8_t xy[64];
	uint8_t open_hash[32];
	uint8_t label[32];
	uint8_t okm[32];
	uint8_t t1[16];
	uint8_t t2[16];
	struct radiant_sec_key k;
	struct pt_obj o;

	boot_and_serve();
	radiant_sec_prov_crypto_test_next_eph(cdh_d);
	pt_open(1u, cdh_qcavs, 3u, ctx);
	collect(&o, RADIANT_SEC_PROV_KIND_STATEMENT, 26u);
	zassert_equal(o.len, 152u);
	zassert_mem_equal(o.b + 54, cdh_qiut_c, 33u, "device_eph_pub");
	zassert_equal(o.b[87], (uint8_t)(3u << 1));
	/* TBS_open (12.1.6). */
	tbs_head(tbs, RADIANT_SEC_PROV_LABEL_STMT_NEG, 0x01u, 0x04u);
	memcpy(tbs + 70, cdh_qcavs, 64u);
	memcpy(tbs + 134, ctx, 15u);
	memcpy(tbs + 149, o.b, 54u);
	memcpy(tbs + 203, o.b + 54, 33u);
	tbs[236] = o.b[87];
	device_xy(xy);
	zassert_ok(radiant_sec_prov_crypto_verify(xy, tbs, sizeof(tbs), o.b + 88));
	/* K_d2v = HKDF(label_kdf, Z, open_hash)[0..15] (12.1.7), with Z the
	 * CAVP ZIUT: the device's checkpoint MAC key must be exactly that. */
	zassert_ok(radiant_sec_prov_crypto_sha256(tbs, sizeof(tbs), open_hash));
	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_KDF, label);
	zassert_ok(radiant_sec_prov_crypto_hkdf(label, 32u, cdh_z, 32u, open_hash, 32u, okm,
						32u));
	zassert_ok(radiant_sec_key_import(&k, okm, 128u));
	zassert_not_null(radiant_sec_prov_slot_k_d2v(0u));
	zassert_ok(radiant_sec_prov_mac_checkpoint(radiant_sec_prov_slot_k_d2v(0u), 0u, 8u, 3u,
						   1000u, 1u, t1));
	zassert_ok(radiant_sec_prov_mac_checkpoint(&k, 0u, 8u, 3u, 1000u, 1u, t2));
	zassert_mem_equal(t1, t2, 16u, "K_d2v");
	radiant_sec_key_destroy(&k);
	zassert_ok(radiant_sec_key_import(&k, okm + 16, 128u));
	zassert_ok(radiant_sec_prov_mac_control(radiant_sec_prov_slot_k_v2d(0u), 0u, 0u, 0u, 1u,
						t1));
	zassert_ok(radiant_sec_prov_mac_control(&k, 0u, 0u, 0u, 1u, t2));
	zassert_mem_equal(t1, t2, 16u, "K_v2d");
	radiant_sec_key_destroy(&k);
	radiant_node_provenance_quiesce();
}

ZTEST(provenance_psa, test_an_off_curve_verifier_key_is_refused_through_the_core)
{
	static const uint8_t ctx[15] = { 0 };
	uint8_t bad[64];
	uint8_t st = 0u;
	uint8_t req = 0u;
	uint8_t d = 0u;
	uint32_t n;

	boot_and_serve();
	memcpy(bad, rfc_u, 64u);
	bad[40] ^= 0x80u;
	pt_open(1u, bad, 3u, ctx);
	k_sleep(K_MSEC(100));
	n = pt_drain(pages, ARRAY_SIZE(pages));
	zassert_true(pt_find_status(pages, n, &st, &req, &d));
	zassert_equal(st, RADIANT_SEC_PROV_ST_NOT_SUPPORTED);
	zassert_equal(d, RADIANT_SEC_PROV_NS_MALFORMED);
	zassert_equal(n, 1u);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
	radiant_node_provenance_quiesce();
}

ZTEST(provenance_psa, test_a_real_first_boot_key_matches_its_certificate_on_reboot)
{
	uint8_t pub[33];
	uint8_t xy[64];
	uint8_t want[33];

	boot_and_serve();
	zassert_ok(radiant_node_provenance_pubkey(pub));
	device_xy(xy);
	radiant_sec_prov_compress(xy, want);
	zassert_mem_equal(pub, want, 33u);
	radiant_node_provenance_quiesce();
}

/* The stack-margin assert (hardware ztest): after a plain statement and a
 * session open - keygen, ECDH, HKDF and two signatures on the worker - the
 * worker stack keeps at least this much never touched. Needs
 * CONFIG_INIT_STACKS (the nRF54L15 board conf turns it on); skipped on
 * native_sim, whose threads run on host stacks. */
#define PROV_STACK_MARGIN 512u

ZTEST(provenance_psa, test_the_worker_stack_keeps_its_margin)
{
#if defined(CONFIG_INIT_STACKS) && defined(CONFIG_THREAD_STACK_INFO) && !defined(CONFIG_ARCH_POSIX)
	static const uint8_t nonce[16] = { 0x55 };
	static const uint8_t ctx[15] = { 0x66 };
	struct pt_obj o;
	size_t unused = 0u;

	boot_and_serve();
	pt_get_statement(1u, nonce);
	collect(&o, RADIANT_SEC_PROV_KIND_STATEMENT, 20u);
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	pt_open(2u, cdh_qcavs, 3u, ctx);
	collect(&o, RADIANT_SEC_PROV_KIND_STATEMENT, 26u);
	zassert_ok(radiant_node_provenance_worker_stack_unused(&unused));
	TC_PRINT("provenance worker stack: %u of %u bytes never used\n",
		 (unsigned int)unused, (unsigned int)CONFIG_RADIANT_SEC_PROVENANCE_STACK_SIZE);
	zassert_true(unused >= PROV_STACK_MARGIN, "worker stack margin %u B < %u B",
		     (unsigned int)unused, PROV_STACK_MARGIN);
	radiant_node_provenance_quiesce();
#else
	ztest_test_skip();
#endif
}

ZTEST(provenance_psa, test_frozen_vectors_pending)
{
	/* PENDING: vector set 1 (package 4a-model) is not frozen yet. When it
	 * lands in tools/vectors/provenance/, this case checks the device's
	 * TBS bytes, signatures (byte for byte where the backend is
	 * deterministic, verify-only otherwise), session keys and MAC tags
	 * against it. */
	ztest_test_skip();
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE_PSA */
