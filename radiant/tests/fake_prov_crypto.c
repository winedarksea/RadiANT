/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fake_prov_crypto.c - include/radiant/radiant_sec_provenance_crypto.h with
 * no cryptography at all. See fake_prov_crypto.h.
 *
 * Provenance: include/radiant/radiant_sec_provenance_crypto.h (the seam's
 * contract); the "hash" is FNV-1a (public domain), widened to 32 bytes by
 * seeding four lanes. Nothing here is secure and nothing outside the test
 * image links it.
 */

#include <string.h>

#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_provenance.h>
#include <radiant/radiant_sec_provenance_crypto.h>

#include "fake_prov_crypto.h"

static uint32_t calls;
static uint32_t signs;
static uint32_t keygens;
static uint32_t fail_signs;
static uint32_t fail_keygens;
static uint32_t keygen_ctr;
static uint32_t eph_ctr;
static bool     loaded;
static uint8_t  priv_loaded[32];

void fake_prov_crypto_reset(void)
{
	calls = 0u;
	signs = 0u;
	keygens = 0u;
	fail_signs = 0u;
	fail_keygens = 0u;
}

uint32_t fake_prov_crypto_calls(void)   { return calls; }
uint32_t fake_prov_crypto_signs(void)   { return signs; }
uint32_t fake_prov_crypto_keygens(void) { return keygens; }
void fake_prov_crypto_fail_signs(uint32_t n)   { fail_signs = n; }
void fake_prov_crypto_fail_keygens(uint32_t n) { fail_keygens = n; }

static void hash2(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen,
		  uint8_t out[32])
{
	for (uint32_t lane = 0u; lane < 4u; lane++) {
		uint64_t h = 0xcbf29ce484222325ull ^ ((uint64_t)lane * 0x9E3779B97F4A7C15ull);

		for (size_t i = 0u; i < alen; i++) {
			h = (h ^ a[i]) * 0x100000001b3ull;
		}
		for (size_t i = 0u; i < blen; i++) {
			h = (h ^ b[i]) * 0x100000001b3ull;
		}
		for (uint32_t k = 0u; k < 8u; k++) {
			out[lane * 8u + k] = (uint8_t)(h >> (8u * k));
		}
	}
}

void fake_prov_crypto_hash(const uint8_t *msg, size_t len, uint8_t out[32])
{
	hash2(msg, len, NULL, 0u, out);
}

void fake_prov_crypto_sig_for(const uint8_t priv[32], const uint8_t *msg, size_t len,
			      uint8_t sig[64])
{
	hash2(priv, 32u, msg, len, sig);
	hash2(msg, len, priv, 32u, sig + 32);
}

void fake_prov_crypto_loaded_priv(uint8_t priv[32])
{
	memcpy(priv, priv_loaded, 32u);
}

int radiant_sec_prov_crypto_init(void)
{
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_crypto_keygen(uint8_t priv[32])
{
	calls++;
	keygens++;
	if (fail_keygens > 0u) {
		fail_keygens--;
		memset(priv, 0, 32u);
		return RADIANT_SEC_ESTATE;
	}
	keygen_ctr++;
	for (uint32_t i = 0u; i < 32u; i++) {
		priv[i] = (uint8_t)(0xA0u + i + keygen_ctr * 7u);
	}
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_crypto_key_load(const uint8_t priv[32], uint8_t pub_c[33])
{
	uint8_t h[32];
	uint8_t acc = 0u;

	calls++;
	for (uint32_t i = 0u; i < 32u; i++) {
		acc |= priv[i];
	}
	if (acc == 0u) {
		memset(pub_c, 0, 33u);
		return RADIANT_SEC_EINVAL;
	}
	hash2((const uint8_t *)"pub", 3u, priv, 32u, h);
	pub_c[0] = (uint8_t)(0x02u | (h[0] & 1u));
	memcpy(pub_c + 1, h, 32u);
	memcpy(priv_loaded, priv, 32u);
	loaded = true;
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_crypto_pub_export(uint8_t pub_c[33])
{
	uint8_t h[32];

	calls++;
	if (!loaded) {
		memset(pub_c, 0, 33u);
		return RADIANT_SEC_ENOKEY;
	}
	hash2((const uint8_t *)"pub", 3u, priv_loaded, 32u, h);
	pub_c[0] = (uint8_t)(0x02u | (h[0] & 1u));
	memcpy(pub_c + 1, h, 32u);
	return RADIANT_SEC_OK;
}

void radiant_sec_prov_crypto_key_unload(void)
{
	loaded = false;
	memset(priv_loaded, 0, sizeof(priv_loaded));
}

int radiant_sec_prov_crypto_sign(const uint8_t *msg, size_t len, uint8_t sig[64])
{
	calls++;
	signs++;
	if (!loaded) {
		memset(sig, 0, 64u);
		return RADIANT_SEC_ENOKEY;
	}
	if (fail_signs > 0u) {
		fail_signs--;
		memset(sig, 0, 64u);
		return RADIANT_SEC_ESTATE;
	}
	fake_prov_crypto_sig_for(priv_loaded, msg, len, sig);
	return RADIANT_SEC_OK;
}

bool radiant_sec_prov_crypto_deterministic(void)
{
	return true;
}

int radiant_sec_prov_crypto_verify(const uint8_t pub_xy[64], const uint8_t *msg,
				   size_t len, const uint8_t sig[64])
{
	uint8_t want[64];

	calls++;
	(void)pub_xy;
	fake_prov_crypto_sig_for(priv_loaded, msg, len, want);
	return memcmp(want, sig, 64u) == 0 ? RADIANT_SEC_OK : RADIANT_SEC_EBADMAC;
}

int radiant_sec_prov_crypto_peer_check(const uint8_t xy[64])
{
	uint8_t acc = 0u;

	calls++;
	for (uint32_t i = 0u; i < 64u; i++) {
		acc |= xy[i];
	}
	return (acc == 0u || xy[63] == FAKE_PROV_OFF_CURVE) ? RADIANT_SEC_EINVAL
							    : RADIANT_SEC_OK;
}

int radiant_sec_prov_crypto_eph_ecdh(const uint8_t peer_xy[64], uint8_t eph_pub_c[33],
				     uint8_t z[32])
{
	uint8_t e[4];

	if (radiant_sec_prov_crypto_peer_check(peer_xy) != RADIANT_SEC_OK) {
		memset(eph_pub_c, 0, 33u);
		memset(z, 0, 32u);
		return RADIANT_SEC_EINVAL;
	}
	eph_ctr++;
	e[0] = (uint8_t)eph_ctr;
	e[1] = (uint8_t)(eph_ctr >> 8);
	e[2] = 0x5Au;
	e[3] = 0xA5u;
	eph_pub_c[0] = 0x03u;
	hash2((const uint8_t *)"eph", 3u, e, sizeof(e), eph_pub_c + 1);
	hash2(peer_xy, 64u, e, sizeof(e), z);
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_crypto_sha256(const uint8_t *msg, size_t len, uint8_t out[32])
{
	calls++;
	fake_prov_crypto_hash(msg, len, out);
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_crypto_hkdf(const uint8_t *salt, size_t salt_len,
				 const uint8_t *ikm, size_t ikm_len,
				 const uint8_t *info, size_t info_len,
				 uint8_t *okm, size_t okm_len)
{
	uint8_t a[32];
	uint8_t b[32];

	calls++;
	hash2(salt, salt_len, ikm, ikm_len, a);
	for (size_t off = 0u; off < okm_len; off += 32u) {
		size_t n = (okm_len - off < 32u) ? okm_len - off : 32u;

		a[0] ^= (uint8_t)off;
		hash2(a, sizeof(a), info, info_len, b);
		memcpy(okm + off, b, n);
	}
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_crypto_random(uint8_t *out, size_t len)
{
	calls++;
	for (size_t i = 0u; i < len; i++) {
		out[i] = (uint8_t)(i * 13u + 1u);
	}
	return RADIANT_SEC_OK;
}

void radiant_sec_prov_crypto_test_fail_signs(uint32_t n)
{
	fail_signs = n;
}

void radiant_sec_prov_crypto_test_next_eph(const uint8_t *priv)
{
	(void)priv;
}

/* Suite 1, as the PSA seam exports it (radiant_sec_provenance_crypto.h). */
const struct radiant_sec_prov_suite radiant_sec_prov_suite_p256 = {
	.id          = RADIANT_SEC_PROV_SUITE_P256,
	.key_id_rule = RADIANT_SEC_PROV_KEYID_SHA256_8,
	.priv_bytes  = RADIANT_SEC_PROV_S1_PRIV_BYTES,
	.pub_bytes   = RADIANT_SEC_PROV_S1_PUB_BYTES,
	.sig_bytes   = RADIANT_SEC_PROV_S1_SIG_BYTES,
	.key_load    = radiant_sec_prov_crypto_key_load,
	.pub_export  = radiant_sec_prov_crypto_pub_export,
	.sign        = radiant_sec_prov_crypto_sign,
};
