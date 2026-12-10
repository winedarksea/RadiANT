/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec_provenance_psa.c - the provenance crypto seam
 * (include/radiant/radiant_sec_provenance_crypto.h) over the PSA Crypto API.
 *
 * Provenance: PSA Certified Crypto API 1.1 (psa_generate_key,
 * psa_import_key, psa_export_key, psa_export_public_key, psa_sign_message
 * and psa_verify_message with PSA_ALG_DETERMINISTIC_ECDSA / PSA_ALG_ECDSA,
 * psa_raw_key_agreement with PSA_ALG_ECDH, psa_key_derivation_* with
 * PSA_ALG_HKDF, psa_hash_compute, psa_generate_random); FIPS 186-5 and
 * SEC 1 v2 (P-256, the uncompressed point 0x04 || X || Y, compression);
 * RFC 6979 (deterministic ECDSA); RFC 5869 (HKDF). Ported from the phase 0
 * spike's PSA module (radiant/spike/prov_crypto/src/spike_psa.c at commit
 * d2dbdc33, local tag archive/prov-spike), not merged from it.
 *
 * The only file in radiant besides src/radiant_sec_rng_psa.c that includes
 * <psa/crypto.h>. Every key is volatile: the device key is persisted by the
 * node port as the "atk" record and imported at boot (assurance level 0, a
 * software key, 12.1.4).
 *
 * Deterministic ECDSA: tried first. A backend that answers NOT_SUPPORTED
 * for it (none measured so far: mbedTLS, Oberon and CRACEN all build
 * PSA_ALG_DETERMINISTIC_ECDSA) makes this file re-import the device key
 * under PSA_ALG_ECDSA and sign randomised from then on. That is
 * wire-compatible (a verifier accepts any valid signature) and is reported
 * by radiant_sec_prov_crypto_deterministic(); that backend's signature
 * vectors become verify-only. The private scalar is kept here, in RAM, for
 * that re-import until the first signature settles the flavour, then wiped.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>

#include <psa/crypto.h>

#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_provenance.h>
#include <radiant/radiant_sec_provenance_crypto.h>

#define P256_BITS 256u

static psa_key_id_t dev_key = PSA_KEY_ID_NULL;
static uint8_t      dev_priv[RADIANT_SEC_PROV_PRIV_BYTES];
static bool         det = true;
static bool         det_known;

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)
static bool    test_eph_set;
static uint8_t test_eph[RADIANT_SEC_PROV_PRIV_BYTES];

void radiant_sec_prov_crypto_test_next_eph(const uint8_t *priv)
{
	test_eph_set = (priv != NULL);
	if (priv != NULL) {
		memcpy(test_eph, priv, sizeof(test_eph));
	} else {
		radiant_sec_wipe(test_eph, sizeof(test_eph));
	}
}
#endif

static int map(psa_status_t st)
{
	switch (st) {
	case PSA_SUCCESS:                 return RADIANT_SEC_OK;
	case PSA_ERROR_INVALID_ARGUMENT:  return RADIANT_SEC_EINVAL;
	case PSA_ERROR_INVALID_SIGNATURE: return RADIANT_SEC_EBADMAC;
	case PSA_ERROR_NOT_SUPPORTED:     return RADIANT_SEC_ENOTSUP;
	default:                          return RADIANT_SEC_ESTATE;
	}
}

static psa_algorithm_t sign_alg(bool deterministic)
{
	return deterministic ? PSA_ALG_DETERMINISTIC_ECDSA(PSA_ALG_SHA_256)
			     : PSA_ALG_ECDSA(PSA_ALG_SHA_256);
}

static void pair_attr(psa_key_attributes_t *a, psa_algorithm_t alg,
		      psa_key_usage_t usage)
{
	*a = psa_key_attributes_init();
	psa_set_key_type(a, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
	psa_set_key_bits(a, P256_BITS);
	psa_set_key_algorithm(a, alg);
	psa_set_key_usage_flags(a, usage);
	psa_set_key_lifetime(a, PSA_KEY_LIFETIME_VOLATILE);
}

static void zero(uint8_t *p, size_t n)
{
	if (p != NULL) {
		radiant_sec_wipe(p, n);
	}
}

/* 0x04 || X || Y from PSA's export into X || Y. */
static int export_xy(psa_key_id_t id, uint8_t xy[RADIANT_SEC_PROV_PUB_XY_BYTES])
{
	uint8_t raw[1u + RADIANT_SEC_PROV_PUB_XY_BYTES];
	size_t olen = 0u;
	psa_status_t st = psa_export_public_key(id, raw, sizeof(raw), &olen);

	if (st == PSA_SUCCESS && (olen != sizeof(raw) || raw[0] != 0x04u)) {
		st = PSA_ERROR_GENERIC_ERROR;
	}
	if (st == PSA_SUCCESS) {
		memcpy(xy, raw + 1, RADIANT_SEC_PROV_PUB_XY_BYTES);
	}
	radiant_sec_wipe(raw, sizeof(raw));
	return map(st);
}

static void seam_key_unload(void);

static int seam_init(void)
{
	return map(psa_crypto_init());
}

static int seam_keygen(uint8_t priv[RADIANT_SEC_PROV_PRIV_BYTES])
{
	psa_key_attributes_t a;
	psa_key_id_t id = PSA_KEY_ID_NULL;
	size_t olen = 0u;
	psa_status_t st;

	if (priv == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	st = psa_crypto_init();
	if (st == PSA_SUCCESS) {
		pair_attr(&a, sign_alg(true), PSA_KEY_USAGE_EXPORT);
		st = psa_generate_key(&a, &id);
		psa_reset_key_attributes(&a);
	}
	if (st == PSA_SUCCESS) {
		st = psa_export_key(id, priv, RADIANT_SEC_PROV_PRIV_BYTES, &olen);
		if (st == PSA_SUCCESS && olen != RADIANT_SEC_PROV_PRIV_BYTES) {
			st = PSA_ERROR_GENERIC_ERROR;
		}
	}
	if (id != PSA_KEY_ID_NULL) {
		(void)psa_destroy_key(id);
	}
	if (st != PSA_SUCCESS) {
		zero(priv, RADIANT_SEC_PROV_PRIV_BYTES);
	}
	return map(st);
}

static psa_status_t import_dev(bool deterministic)
{
	psa_key_attributes_t a;
	psa_status_t st;

	if (dev_key != PSA_KEY_ID_NULL) {
		(void)psa_destroy_key(dev_key);
		dev_key = PSA_KEY_ID_NULL;
	}
	pair_attr(&a, sign_alg(deterministic), PSA_KEY_USAGE_SIGN_MESSAGE);
	st = psa_import_key(&a, dev_priv, sizeof(dev_priv), &dev_key);
	psa_reset_key_attributes(&a);
	return st;
}

static int seam_key_load(const uint8_t priv[RADIANT_SEC_PROV_PRIV_BYTES],
				     uint8_t pub_c[RADIANT_SEC_PROV_PUB_C_BYTES])
{
	uint8_t xy[RADIANT_SEC_PROV_PUB_XY_BYTES];
	psa_status_t st;
	int rc;

	if (priv == NULL || pub_c == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	st = psa_crypto_init();
	if (st != PSA_SUCCESS) {
		zero(pub_c, RADIANT_SEC_PROV_PUB_C_BYTES);
		return map(st);
	}
	memcpy(dev_priv, priv, sizeof(dev_priv));
	st = import_dev(det);
	if (st != PSA_SUCCESS) {
		seam_key_unload();
		zero(pub_c, RADIANT_SEC_PROV_PUB_C_BYTES);
		/* PSA rejects a scalar outside [1, n-1] at import. */
		return (st == PSA_ERROR_INVALID_ARGUMENT) ? RADIANT_SEC_EINVAL : map(st);
	}
	rc = export_xy(dev_key, xy);
	if (rc == RADIANT_SEC_OK) {
		radiant_sec_prov_compress(xy, pub_c);
	} else {
		seam_key_unload();
		zero(pub_c, RADIANT_SEC_PROV_PUB_C_BYTES);
	}
	radiant_sec_wipe(xy, sizeof(xy));
	return rc;
}

static int seam_pub_export(uint8_t pub_c[RADIANT_SEC_PROV_PUB_C_BYTES])
{
	uint8_t xy[RADIANT_SEC_PROV_PUB_XY_BYTES];
	int rc;

	if (pub_c == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	if (dev_key == PSA_KEY_ID_NULL) {
		zero(pub_c, RADIANT_SEC_PROV_PUB_C_BYTES);
		return RADIANT_SEC_ENOKEY;
	}
	rc = export_xy(dev_key, xy);
	if (rc == RADIANT_SEC_OK) {
		radiant_sec_prov_compress(xy, pub_c);
	} else {
		zero(pub_c, RADIANT_SEC_PROV_PUB_C_BYTES);
	}
	radiant_sec_wipe(xy, sizeof(xy));
	return rc;
}

static void seam_key_unload(void)
{
	if (dev_key != PSA_KEY_ID_NULL) {
		(void)psa_destroy_key(dev_key);
		dev_key = PSA_KEY_ID_NULL;
	}
	radiant_sec_wipe(dev_priv, sizeof(dev_priv));
}

static int seam_sign(const uint8_t *msg, size_t len,
				 uint8_t sig[RADIANT_SEC_PROV_SIG_BYTES])
{
	size_t olen = 0u;
	psa_status_t st;

	if (sig == NULL || (msg == NULL && len != 0u)) {
		return RADIANT_SEC_EINVAL;
	}
	if (dev_key == PSA_KEY_ID_NULL) {
		zero(sig, RADIANT_SEC_PROV_SIG_BYTES);
		return RADIANT_SEC_ENOKEY;
	}
	st = psa_sign_message(dev_key, sign_alg(det), msg, len, sig,
			      RADIANT_SEC_PROV_SIG_BYTES, &olen);
	if (st == PSA_ERROR_NOT_SUPPORTED && det) {
		/* No RFC 6979 on this backend: randomised from now on. */
		det = false;
		st = import_dev(false);
		if (st == PSA_SUCCESS) {
			st = psa_sign_message(dev_key, sign_alg(false), msg, len, sig,
					      RADIANT_SEC_PROV_SIG_BYTES, &olen);
		}
	}
	if (st == PSA_SUCCESS && olen != RADIANT_SEC_PROV_SIG_BYTES) {
		st = PSA_ERROR_GENERIC_ERROR;
	}
	if (st == PSA_SUCCESS) {
		det_known = true;
		/* The scalar is kept only for the randomised fallback's re-import;
		 * once a signature has gone out the flavour is settled, so the
		 * extra RAM copy goes (it stays in flash as "atk"). */
		radiant_sec_wipe(dev_priv, sizeof(dev_priv));
	} else {
		zero(sig, RADIANT_SEC_PROV_SIG_BYTES);
	}
	return map(st);
}

bool radiant_sec_prov_crypto_deterministic(void)
{
	(void)det_known;
	return det;
}

static psa_status_t import_pub(const uint8_t xy[RADIANT_SEC_PROV_PUB_XY_BYTES],
			       psa_algorithm_t alg, psa_key_usage_t usage,
			       psa_key_id_t *id)
{
	uint8_t raw[1u + RADIANT_SEC_PROV_PUB_XY_BYTES];
	psa_key_attributes_t a = psa_key_attributes_init();
	psa_status_t st;

	raw[0] = 0x04u;
	memcpy(raw + 1, xy, RADIANT_SEC_PROV_PUB_XY_BYTES);
	psa_set_key_type(&a, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
	psa_set_key_bits(&a, P256_BITS);
	psa_set_key_algorithm(&a, alg);
	psa_set_key_usage_flags(&a, usage);
	/* psa_import_key validates the point (SEC 1 3.2.2: coordinates < p,
	 * on the curve); the identity has no uncompressed encoding. */
	st = psa_import_key(&a, raw, sizeof(raw), id);
	psa_reset_key_attributes(&a);
	return st;
}

static int seam_verify(const uint8_t pub_xy[RADIANT_SEC_PROV_PUB_XY_BYTES],
				   const uint8_t *msg, size_t len,
				   const uint8_t sig[RADIANT_SEC_PROV_SIG_BYTES])
{
	psa_key_id_t id = PSA_KEY_ID_NULL;
	psa_status_t st;

	if (pub_xy == NULL || sig == NULL || (msg == NULL && len != 0u)) {
		return RADIANT_SEC_EINVAL;
	}
	st = psa_crypto_init();
	if (st == PSA_SUCCESS) {
		st = import_pub(pub_xy, PSA_ALG_ECDSA(PSA_ALG_SHA_256),
				PSA_KEY_USAGE_VERIFY_MESSAGE, &id);
		if (st != PSA_SUCCESS) {
			return RADIANT_SEC_EINVAL;
		}
	}
	if (st == PSA_SUCCESS) {
		/* The verify equation is the same for both flavours. */
		st = psa_verify_message(id, PSA_ALG_ECDSA(PSA_ALG_SHA_256), msg, len,
					sig, RADIANT_SEC_PROV_SIG_BYTES);
	}
	if (id != PSA_KEY_ID_NULL) {
		(void)psa_destroy_key(id);
	}
	return map(st);
}

static int seam_peer_check(const uint8_t xy[RADIANT_SEC_PROV_PUB_XY_BYTES])
{
	psa_key_id_t id = PSA_KEY_ID_NULL;
	psa_status_t st;
	uint8_t acc = 0u;

	if (xy == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	for (size_t i = 0u; i < RADIANT_SEC_PROV_PUB_XY_BYTES; i++) {
		acc |= xy[i];
	}
	if (acc == 0u) {
		return RADIANT_SEC_EINVAL;
	}
	st = psa_crypto_init();
	if (st != PSA_SUCCESS) {
		return map(st);
	}
	st = import_pub(xy, PSA_ALG_ECDH, PSA_KEY_USAGE_DERIVE, &id);
	if (id != PSA_KEY_ID_NULL) {
		(void)psa_destroy_key(id);
	}
	return (st == PSA_SUCCESS) ? RADIANT_SEC_OK : RADIANT_SEC_EINVAL;
}

static int seam_eph_ecdh(const uint8_t peer_xy[RADIANT_SEC_PROV_PUB_XY_BYTES],
				     uint8_t eph_pub_c[RADIANT_SEC_PROV_PUB_C_BYTES],
				     uint8_t z[RADIANT_SEC_PROV_HASH_BYTES])
{
	uint8_t raw[1u + RADIANT_SEC_PROV_PUB_XY_BYTES];
	uint8_t xy[RADIANT_SEC_PROV_PUB_XY_BYTES];
	psa_key_attributes_t a;
	psa_key_id_t id = PSA_KEY_ID_NULL;
	size_t olen = 0u;
	psa_status_t st;
	int rc;

	if (peer_xy == NULL || eph_pub_c == NULL || z == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	if (seam_peer_check(peer_xy) != RADIANT_SEC_OK) {
		zero(eph_pub_c, RADIANT_SEC_PROV_PUB_C_BYTES);
		zero(z, RADIANT_SEC_PROV_HASH_BYTES);
		return RADIANT_SEC_EINVAL;
	}
	pair_attr(&a, PSA_ALG_ECDH, PSA_KEY_USAGE_DERIVE);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)
	if (test_eph_set) {
		test_eph_set = false;
		st = psa_import_key(&a, test_eph, sizeof(test_eph), &id);
		radiant_sec_wipe(test_eph, sizeof(test_eph));
	} else
#endif
	{
		st = psa_generate_key(&a, &id);
	}
	psa_reset_key_attributes(&a);
	rc = map(st);
	if (rc == RADIANT_SEC_OK) {
		rc = export_xy(id, xy);
	}
	if (rc == RADIANT_SEC_OK) {
		raw[0] = 0x04u;
		memcpy(raw + 1, peer_xy, RADIANT_SEC_PROV_PUB_XY_BYTES);
		st = psa_raw_key_agreement(PSA_ALG_ECDH, id, raw, sizeof(raw), z,
					   RADIANT_SEC_PROV_HASH_BYTES, &olen);
		if (st == PSA_SUCCESS && olen != RADIANT_SEC_PROV_HASH_BYTES) {
			st = PSA_ERROR_GENERIC_ERROR;
		}
		rc = map(st);
	}
	/* The ephemeral private key never outlives this call (12.1.7). */
	if (id != PSA_KEY_ID_NULL) {
		(void)psa_destroy_key(id);
	}
	if (rc == RADIANT_SEC_OK) {
		radiant_sec_prov_compress(xy, eph_pub_c);
	} else {
		zero(eph_pub_c, RADIANT_SEC_PROV_PUB_C_BYTES);
		zero(z, RADIANT_SEC_PROV_HASH_BYTES);
	}
	radiant_sec_wipe(xy, sizeof(xy));
	return rc;
}

static int seam_sha256(const uint8_t *msg, size_t len,
				   uint8_t out[RADIANT_SEC_PROV_HASH_BYTES])
{
	size_t olen = 0u;
	psa_status_t st;

	if (out == NULL || (msg == NULL && len != 0u)) {
		return RADIANT_SEC_EINVAL;
	}
	st = psa_crypto_init();
	if (st == PSA_SUCCESS) {
		st = psa_hash_compute(PSA_ALG_SHA_256, msg, len, out,
				      RADIANT_SEC_PROV_HASH_BYTES, &olen);
	}
	if (st != PSA_SUCCESS) {
		zero(out, RADIANT_SEC_PROV_HASH_BYTES);
	}
	return map(st);
}

static int seam_hkdf(const uint8_t *salt, size_t salt_len,
				 const uint8_t *ikm, size_t ikm_len,
				 const uint8_t *info, size_t info_len,
				 uint8_t *okm, size_t okm_len)
{
	psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
	psa_status_t st;

	if (okm == NULL || okm_len == 0u || okm_len > 255u * 32u ||
	    (salt == NULL && salt_len != 0u) || (ikm == NULL && ikm_len != 0u) ||
	    (info == NULL && info_len != 0u)) {
		return RADIANT_SEC_EINVAL;
	}
	st = psa_crypto_init();
	if (st == PSA_SUCCESS) {
		st = psa_key_derivation_setup(&op, PSA_ALG_HKDF(PSA_ALG_SHA_256));
	}
	if (st == PSA_SUCCESS) {
		st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT,
						    salt, salt_len);
	}
	if (st == PSA_SUCCESS) {
		st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SECRET,
						    ikm, ikm_len);
	}
	if (st == PSA_SUCCESS) {
		st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_INFO,
						    info, info_len);
	}
	if (st == PSA_SUCCESS) {
		st = psa_key_derivation_output_bytes(&op, okm, okm_len);
	}
	(void)psa_key_derivation_abort(&op);
	if (st != PSA_SUCCESS) {
		zero(okm, okm_len);
	}
	return map(st);
}

static int seam_random(uint8_t *out, size_t len)
{
	psa_status_t st;

	if (out == NULL && len != 0u) {
		return RADIANT_SEC_EINVAL;
	}
	if (len == 0u) {
		return RADIANT_SEC_OK;
	}
	st = psa_crypto_init();
	if (st == PSA_SUCCESS) {
		st = psa_generate_random(out, len);
	}
	if (st != PSA_SUCCESS) {
		zero(out, len);
	}
	return map(st);
}

/* ── The seam's threading contract (radiant_sec_provenance_crypto.h) ───────
 *
 * The worker signs and derives with no lock held while the receive path may
 * run peer_check() (an open's curve check, under api_lock). With
 * CONFIG_MBEDTLS_THREADING_C the PSA core serialises its own key store and
 * the calls need nothing more; every nrf_security image here has it (the
 * node images, the nRF54L15 DK test image and the Pro Micro self-test).
 * Builds without it (native_sim's mbedTLS PSA) serialise the seam with this
 * mutex instead. Zephyr
 * mutexes are recursive for their owner, so a seam call that calls another
 * (eph_ecdh -> peer_check) is fine. */
#if defined(CONFIG_MBEDTLS_THREADING_C)
#define SEAM_LOCK()   do { } while (0)
#define SEAM_UNLOCK() do { } while (0)
#else
static K_MUTEX_DEFINE(seam_mutex);
#define SEAM_LOCK()   (void)k_mutex_lock(&seam_mutex, K_FOREVER)
#define SEAM_UNLOCK() (void)k_mutex_unlock(&seam_mutex)
#endif

int radiant_sec_prov_crypto_init(void)
{
	int rc;

	SEAM_LOCK();
	rc = seam_init();
	SEAM_UNLOCK();
	return rc;
}

int radiant_sec_prov_crypto_keygen(uint8_t priv[RADIANT_SEC_PROV_PRIV_BYTES])
{
	int rc;

	SEAM_LOCK();
	rc = seam_keygen(priv);
	SEAM_UNLOCK();
	return rc;
}

int radiant_sec_prov_crypto_key_load(const uint8_t priv[RADIANT_SEC_PROV_PRIV_BYTES],
				     uint8_t pub_c[RADIANT_SEC_PROV_PUB_C_BYTES])
{
	int rc;

	SEAM_LOCK();
	rc = seam_key_load(priv, pub_c);
	SEAM_UNLOCK();
	return rc;
}

int radiant_sec_prov_crypto_pub_export(uint8_t pub_c[RADIANT_SEC_PROV_PUB_C_BYTES])
{
	int rc;

	SEAM_LOCK();
	rc = seam_pub_export(pub_c);
	SEAM_UNLOCK();
	return rc;
}

void radiant_sec_prov_crypto_key_unload(void)
{
	SEAM_LOCK();
	seam_key_unload();
	SEAM_UNLOCK();
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)
static uint32_t test_fail_signs;

void radiant_sec_prov_crypto_test_fail_signs(uint32_t n)
{
	test_fail_signs = n;
}
#endif

int radiant_sec_prov_crypto_sign(const uint8_t *msg, size_t len,
				 uint8_t sig[RADIANT_SEC_PROV_SIG_BYTES])
{
	int rc;

	SEAM_LOCK();
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)
	if (test_fail_signs > 0u) {
		/* A real failure, as a backend's would be: nothing signed. */
		test_fail_signs--;
		zero(sig, RADIANT_SEC_PROV_SIG_BYTES);
		SEAM_UNLOCK();
		return RADIANT_SEC_ESTATE;
	}
#endif
	rc = seam_sign(msg, len, sig);
	SEAM_UNLOCK();
	return rc;
}

int radiant_sec_prov_crypto_verify(const uint8_t pub_xy[RADIANT_SEC_PROV_PUB_XY_BYTES],
				   const uint8_t *msg, size_t len,
				   const uint8_t sig[RADIANT_SEC_PROV_SIG_BYTES])
{
	int rc;

	SEAM_LOCK();
	rc = seam_verify(pub_xy, msg, len, sig);
	SEAM_UNLOCK();
	return rc;
}

int radiant_sec_prov_crypto_peer_check(const uint8_t xy[RADIANT_SEC_PROV_PUB_XY_BYTES])
{
	int rc;

	SEAM_LOCK();
	rc = seam_peer_check(xy);
	SEAM_UNLOCK();
	return rc;
}

int radiant_sec_prov_crypto_eph_ecdh(const uint8_t peer_xy[RADIANT_SEC_PROV_PUB_XY_BYTES],
				     uint8_t eph_pub_c[RADIANT_SEC_PROV_PUB_C_BYTES],
				     uint8_t z[RADIANT_SEC_PROV_HASH_BYTES])
{
	int rc;

	SEAM_LOCK();
	rc = seam_eph_ecdh(peer_xy, eph_pub_c, z);
	SEAM_UNLOCK();
	return rc;
}

int radiant_sec_prov_crypto_sha256(const uint8_t *msg, size_t len,
				   uint8_t out[RADIANT_SEC_PROV_HASH_BYTES])
{
	int rc;

	SEAM_LOCK();
	rc = seam_sha256(msg, len, out);
	SEAM_UNLOCK();
	return rc;
}

int radiant_sec_prov_crypto_hkdf(const uint8_t *salt, size_t salt_len,
				 const uint8_t *ikm, size_t ikm_len,
				 const uint8_t *info, size_t info_len,
				 uint8_t *okm, size_t okm_len)
{
	int rc;

	SEAM_LOCK();
	rc = seam_hkdf(salt, salt_len, ikm, ikm_len, info, info_len, okm, okm_len);
	SEAM_UNLOCK();
	return rc;
}

int radiant_sec_prov_crypto_random(uint8_t *out, size_t len)
{
	int rc;

	SEAM_LOCK();
	rc = seam_random(out, len);
	SEAM_UNLOCK();
	return rc;
}

/* Suite 1 (spec 12.1.3, ADR 0030): this backend's device-key operations. */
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
