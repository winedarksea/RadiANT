/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_crypto.h - what Bluetooth's pairing and link encryption calculate, for a
 * chip with little SRAM and no crypto unit: AES-128 with its keys made on the
 * way, CCM for one link packet, CMAC, and P-256 cut into short steps.
 *
 * AES reads a table by secret values, so its time can depend on the key. P-256
 * has no branch and no address that depends on the private key.
 */

#ifndef BLE_CRYPTO_H_
#define BLE_CRYPTO_H_

#include <stdbool.h>
#include <stdint.h>

/* One block in place, the highest byte first, as FIPS-197 writes them. */
void ble_aes(const uint8_t key[16], uint8_t block[16]);

/* CMAC (RFC 4493), its message in pieces. The tag is left in x. */
struct ble_cmac {
	uint8_t x[16];
	const uint8_t *key;
	uint8_t n;
};
void ble_cmac_begin(struct ble_cmac *c, const uint8_t key[16]);
void ble_cmac_add(struct ble_cmac *c, const uint8_t *p, uint8_t len);
/* The same bytes, last first: the pairing's values travel lowest byte first. */
void ble_cmac_add_rev(struct ble_cmac *c, const uint8_t *p, uint8_t len);
void ble_cmac_end(struct ble_cmac *c);

/* A link packet: header, length, data (Core, Vol 6, Part E). Sealing puts 4
 * bytes behind the data and counts them in the length. Opening takes them away;
 * false: they are wrong. */
struct ble_ccm {
	uint8_t key[16]; /* highest byte first */
	uint8_t iv[8];
};
void ble_ccm_seal(const struct ble_ccm *k, uint32_t count, bool from_central, uint8_t *pdu);
bool ble_ccm_open(const struct ble_ccm *k, uint32_t count, bool from_central, uint8_t *pdu);

/* The pairing's functions (Core, Vol 3, Part H, 2.2). Values are as they travel,
 * the lowest byte first, but for keys to AES and CMAC, highest first: t, mackey
 * and what ble_f5() gives. An address is 6 bytes and its type. */
void ble_f4(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], uint8_t out[16]);
void ble_f5_t(const uint8_t secret[32], uint8_t t[16]);
void ble_f5(const uint8_t t[16], uint8_t counter, const uint8_t n1[16], const uint8_t n2[16],
	    const uint8_t a1[7], const uint8_t a2[7], uint8_t out[16]);
void ble_f6(const uint8_t mackey[16], const uint8_t n1[16], const uint8_t n2[16],
	    const uint8_t r[16], const uint8_t io[3], const uint8_t a1[7], const uint8_t a2[7],
	    uint8_t out[16]);
/* The hash in a resolvable private address: irk and r lowest first. */
void ble_ah(const uint8_t irk[16], const uint8_t r[3], uint8_t out[3]);

/* Memory that the compiler may not find unused. */
void ble_wipe(void *p, uint16_t n);

/* k times a point of P-256. Numbers are eight words, the lowest first, which on
 * this chip is also how pairing sends them. */
struct ble_p256 {
	uint32_t r[8][8]; /* 0 and 1: the result's x and y */
	uint32_t k[8];    /* set it first; ble_p256_k_ok() */
	uint8_t phase, pc, bit, neg;
	bool bad; /* the point is not on the curve */
};
#define BLE_P256_X 6u /* in r: the point, set it before ble_p256_start() */
#define BLE_P256_Y 7u

/* 1 to n - 1 */
bool ble_p256_k_ok(const uint32_t k[8]);
void ble_p256_generator(struct ble_p256 *s);
void ble_p256_start(struct ble_p256 *s);
/* One field operation. False when all is done, or the point was bad. k may have
 * become n - k by then: for the shared x that is the same. */
bool ble_p256_step(struct ble_p256 *s);

#endif /* BLE_CRYPTO_H_ */
