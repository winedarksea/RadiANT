/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fake_prov_crypto.h - the control surface of the unit tests' provenance
 * crypto backend (fake_prov_crypto.c).
 *
 * Provenance: include/radiant/radiant_sec_provenance_crypto.h, whose seam it
 * implements without any real cryptography: deterministic, cheap, countable
 * and failable on demand, so the transport tests in src/test_provenance.c run
 * against the real core and node port. The real primitives are tested in
 * src/test_provenance_psa.c through mbedTLS's PSA.
 */

#ifndef FAKE_PROV_CRYPTO_H_
#define FAKE_PROV_CRYPTO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* An X || Y whose last byte is this is "off the curve" to the fake. */
#define FAKE_PROV_OFF_CURVE 0xEEu

void fake_prov_crypto_reset(void);

/* Every seam call since the last reset (init excluded). */
uint32_t fake_prov_crypto_calls(void);
uint32_t fake_prov_crypto_signs(void);
uint32_t fake_prov_crypto_keygens(void);

void fake_prov_crypto_fail_signs(uint32_t n);
void fake_prov_crypto_fail_keygens(uint32_t n);

/* The signature the fake makes over `msg` with device key `priv`. */
void fake_prov_crypto_sig_for(const uint8_t priv[32], const uint8_t *msg, size_t len,
			      uint8_t sig[64]);
/* The private key the last key_load loaded (all zero when none). */
void fake_prov_crypto_loaded_priv(uint8_t priv[32]);
/* The fake's hash (stands in for SHA-256). */
void fake_prov_crypto_hash(const uint8_t *msg, size_t len, uint8_t out[32]);

#endif /* FAKE_PROV_CRYPTO_H_ */
