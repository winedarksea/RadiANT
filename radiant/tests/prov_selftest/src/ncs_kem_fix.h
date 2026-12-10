/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ncs_kem_fix.h - ADR 0030 phase 3, pq.conf test images only. Force-included
 * into NCS v3.4.0's nrf_security/src/psa_crypto_driver_wrappers.c (see
 * CMakeLists.txt): that file calls oberon_key_encapsulate() and
 * oberon_key_decapsulate() without including a header that declares them, and
 * the Oberon PSA Crypto drop beside it names the same two functions, with the
 * same parameters, oberon_encapsulate() and oberon_decapsulate()
 * (oberon/drivers/oberon_key_encapsulation.h). Without this, any build with
 * PSA_WANT_ALG_ML_KEM stops at an implicit-declaration error.
 */
#ifndef NCS_KEM_FIX_H
#define NCS_KEM_FIX_H

/* Force-included ahead of the file's own includes, so it cannot pull in
 * psa/crypto.h (that changes the driver contexts the file sets up first). C11
 * allows these identical typedefs to be repeated when crypto_types.h comes. */
#include <stddef.h>
#include <stdint.h>
typedef int32_t psa_status_t;
typedef uint32_t psa_algorithm_t;
typedef struct psa_key_attributes_s psa_key_attributes_t;

psa_status_t oberon_encapsulate(const psa_key_attributes_t *attributes, const uint8_t *key,
				size_t key_length, psa_algorithm_t alg,
				const psa_key_attributes_t *output_attributes, uint8_t *output_key,
				size_t output_key_size, size_t *output_key_length,
				uint8_t *ciphertext, size_t ciphertext_size,
				size_t *ciphertext_length);
psa_status_t oberon_decapsulate(const psa_key_attributes_t *attributes, const uint8_t *key,
				size_t key_length, psa_algorithm_t alg, const uint8_t *ciphertext,
				size_t ciphertext_length,
				const psa_key_attributes_t *output_attributes, uint8_t *output_key,
				size_t output_key_size, size_t *output_key_length);

#define oberon_key_encapsulate oberon_encapsulate
#define oberon_key_decapsulate oberon_decapsulate

#endif
