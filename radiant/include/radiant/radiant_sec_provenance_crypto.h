/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec_provenance_crypto.h - the device-provenance crypto seam.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 (conventions: P-256 per
 * FIPS 186-5 and SEC 1 v2, ECDSA with SHA-256 and RFC 6979, raw r || s, ECDH
 * x-coordinate per SEC 1 3.3.1, HKDF-SHA256 per RFC 5869, SHA-256 per
 * FIPS 180-4); the PSA Certified Crypto API 1.1 for the shipping
 * implementation (src/radiant_sec_provenance_psa.c).
 *
 * Synchronous, one call per primitive, no state the caller can see except
 * the one device key this seam holds. The provenance core
 * (src/radiant_sec_provenance.c) and the node port call only these; nothing
 * outside the seam's implementation names PSA. The unit tests supply a fake
 * implementation (radiant/tests/fake_prov_crypto.c) that counts calls.
 *
 * THREADING: the node port's worker calls the expensive ones (sign, the
 * ephemeral ECDH, HKDF) with no lock held; the boot sequence calls keygen
 * and key_load before any channel opens. peer_check() runs on the receive
 * path (an open's curve check at reassembly, under api_lock) and MAY RUN
 * CONCURRENTLY WITH THE WORKER's calls. An implementation must therefore be
 * safe for two concurrent callers: the PSA seam relies on
 * CONFIG_MBEDTLS_THREADING_C where the build has it (every nrf_security
 * image) and serialises itself with a mutex where it does not (native_sim's
 * mbedTLS); a backend that cannot do either must make peer_check()
 * independent of the state the other calls use.
 *
 * Every function returns RADIANT_SEC_OK (0) or a negative RADIANT_SEC_*
 * code. Output buffers are zeroed on any failure.
 */

#ifndef RADIANT_SEC_PROVENANCE_CRYPTO_H_
#define RADIANT_SEC_PROVENANCE_CRYPTO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_SEC_PROV_PRIV_BYTES   32u  /* big-endian scalar d */
#define RADIANT_SEC_PROV_PUB_C_BYTES  33u  /* SEC 1 compressed, 0x02/0x03 */
#define RADIANT_SEC_PROV_PUB_XY_BYTES 64u  /* X || Y, big-endian, no prefix */
#define RADIANT_SEC_PROV_SIG_BYTES    64u  /* r || s, big-endian */
#define RADIANT_SEC_PROV_HASH_BYTES   32u

/* Prepare the backend (psa_crypto_init()). Idempotent. */
int radiant_sec_prov_crypto_init(void);

/* A fresh device private key, exported so the node port can persist it as
 * the "atk" record. The backend keeps no copy. */
int radiant_sec_prov_crypto_keygen(uint8_t priv[RADIANT_SEC_PROV_PRIV_BYTES]);

/* Make `priv` the device key used by radiant_sec_prov_crypto_sign(), and
 * return its compressed public key. Replaces any key loaded before. A scalar
 * outside [1, n-1] is refused (RADIANT_SEC_EINVAL). */
int radiant_sec_prov_crypto_key_load(const uint8_t priv[RADIANT_SEC_PROV_PRIV_BYTES],
				     uint8_t pub_c[RADIANT_SEC_PROV_PUB_C_BYTES]);

/* Forget the device key (a reboot does the same). */
void radiant_sec_prov_crypto_key_unload(void);

/* ECDSA P-256 / SHA-256 over `msg` with the device key: deterministic
 * (RFC 6979) where the backend offers it, randomised otherwise (see
 * radiant_sec_prov_crypto_deterministic()). RADIANT_SEC_ENOKEY with no key
 * loaded. */
int radiant_sec_prov_crypto_sign(const uint8_t *msg, size_t len,
				 uint8_t sig[RADIANT_SEC_PROV_SIG_BYTES]);

/* True once the backend has signed deterministically; false after it fell
 * back to randomised ECDSA (wire-compatible; that backend's signature
 * vectors become verify-only). Before the first signature it reports what
 * the build asks for. */
bool radiant_sec_prov_crypto_deterministic(void);

/* ECDSA verify of `sig` over `msg` under the uncompressed key `pub_xy`.
 * RADIANT_SEC_OK, RADIANT_SEC_EBADMAC for a signature that does not verify,
 * RADIANT_SEC_EINVAL for a key that is not a valid point. For self-tests and
 * the hardware vector run; the device itself never verifies anything. */
int radiant_sec_prov_crypto_verify(const uint8_t pub_xy[RADIANT_SEC_PROV_PUB_XY_BYTES],
				   const uint8_t *msg, size_t len,
				   const uint8_t sig[RADIANT_SEC_PROV_SIG_BYTES]);

/* Is `xy` (X || Y) a point on P-256 other than the identity? The identity
 * has no X || Y encoding, so an all-zero `xy` (and any off-curve value, and
 * any coordinate >= p) answers RADIANT_SEC_EINVAL. */
int radiant_sec_prov_crypto_peer_check(const uint8_t xy[RADIANT_SEC_PROV_PUB_XY_BYTES]);

/* One session's ephemeral half, start to finish: generate a fresh P-256
 * key, return its compressed public key, compute Z = ECDH(eph, peer_xy) and
 * destroy the ephemeral private key before returning. The private key never
 * leaves this call, so it cannot outlive the session. RADIANT_SEC_EINVAL for
 * a peer key that is not a valid point. */
int radiant_sec_prov_crypto_eph_ecdh(const uint8_t peer_xy[RADIANT_SEC_PROV_PUB_XY_BYTES],
				     uint8_t eph_pub_c[RADIANT_SEC_PROV_PUB_C_BYTES],
				     uint8_t z[RADIANT_SEC_PROV_HASH_BYTES]);

int radiant_sec_prov_crypto_sha256(const uint8_t *msg, size_t len,
				   uint8_t out[RADIANT_SEC_PROV_HASH_BYTES]);

/* HKDF-SHA256 (RFC 5869), extract and expand in one call. `salt` and
 * `info` may be empty (NULL with length 0). okm_len <= 255 * 32. */
int radiant_sec_prov_crypto_hkdf(const uint8_t *salt, size_t salt_len,
				 const uint8_t *ikm, size_t ikm_len,
				 const uint8_t *info, size_t info_len,
				 uint8_t *okm, size_t okm_len);

int radiant_sec_prov_crypto_random(uint8_t *out, size_t len);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)
/* Test images only: the next radiant_sec_prov_crypto_eph_ecdh() imports
 * `priv` instead of generating a key, once, so a session-opening statement
 * can be checked against fixed vectors. NULL cancels. */
void radiant_sec_prov_crypto_test_next_eph(const uint8_t *priv);

/* Test images only: the next `n` radiant_sec_prov_crypto_sign() calls fail
 * (RADIANT_SEC_ESTATE, nothing signed), so a test injects real signature
 * failures (ruling R83's retry). 0 cancels. */
void radiant_sec_prov_crypto_test_fail_signs(uint32_t n);
#endif

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_SEC_PROVENANCE_CRYPTO_H_ */
