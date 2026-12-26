/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_crypto.c - see ble_crypto.h.
 *
 * Provenance: FIPS-197, RFC 4493, Bluetooth Core Vol 6 Part E, FIPS 186-5
 * (the curve). The point formulas (Cohen, Miyaji and Ono, 1998), the signed
 * ladder and the constants in Montgomery's form are those of p256-m by Manuel
 * Pegourie-Gonnard (Mbed TLS, Apache-2.0), which was read; the code is new.
 */

#include <string.h>

#include "ble_crypto.h"

#ifndef BLE_AES_FAST
#define BLE_AES_FAST /* a section, to try AES in SRAM */
#endif
#ifndef BLE_AES_TABLE
#define BLE_AES_TABLE
#endif
#ifndef BLE_P256_FAST
#define BLE_P256_FAST
#endif

/* ── AES-128, encryption only ─────────────────────────────────────────── */

static const uint8_t sbox[256] BLE_AES_TABLE = {
	0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5,
	0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
	0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
	0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
	0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc,
	0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
	0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a,
	0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
	0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
	0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
	0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
	0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
	0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85,
	0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
	0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
	0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
	0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17,
	0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
	0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88,
	0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
	0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
	0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
	0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9,
	0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
	0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6,
	0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
	0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
	0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
	0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94,
	0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
	0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68,
	0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static inline __attribute__((always_inline)) uint32_t ror(uint32_t x, unsigned int n)
{
	return (x >> n) | (x << (32u - n));
}

/* Column words, row 0 in the lowest byte. Two short loops a round, because of a
 * flash whose cache holds 128 bytes (port/ch572/README.md): the first shape,
 * four loops and a function for the table, took twice as long there. */
BLE_AES_FAST void ble_aes(const uint8_t key[16], uint8_t block[16])
{
	uint32_t k[4], s[4], t[4];
	uint8_t rcon = 1u;

	memcpy(k, key, 16u);
	memcpy(s, block, 16u);
	for (;;) {
		uint32_t w, v;

		for (uint8_t i = 0u; i < 4u; i++) {
			t[i] = s[i] ^ k[i];
		}
		if (rcon == 0x6Cu) { /* what follows 0x36: ten rounds are done */
			break;
		}
		for (uint8_t i = 0u; i < 4u; i++) {
			w = 0u;
			/* SubBytes and ShiftRows, the highest row first. */
			for (uint8_t r = 4u; r-- != 0u;) {
				w = w << 8 | sbox[(t[(i + r) & 3u] >> (8u * r)) & 0xFFu];
			}
			if (rcon != 0x36u) {
				v = ror(w, 8u);
				w ^= v;
				v ^= ror(w, 16u);
				w = ((w & 0x7F7F7F7Fu) << 1) ^
				    (((w >> 7) & 0x01010101u) * 0x1Bu) ^ v;
			}
			s[i] = w;
		}
		v = ror(k[3], 8u);
		w = rcon;
		for (uint8_t i = 0u; i < 32u; i += 8u) {
			w ^= (uint32_t)sbox[(v >> i) & 0xFFu] << i;
		}
		for (uint8_t i = 0u; i < 4u; i++) {
			w ^= k[i];
			k[i] = w;
		}
		rcon = (uint8_t)((rcon << 1) ^ ((rcon >> 7) * 0x1Bu));
	}
	memcpy(block, t, 16u);
}

/* ── CMAC ─────────────────────────────────────────────────────────────── */

void ble_cmac_begin(struct ble_cmac *c, const uint8_t key[16])
{
	memset(c, 0, sizeof(*c));
	c->key = key;
}

static void cmac_byte(struct ble_cmac *c, uint8_t v)
{
	if (c->n == 16u) {
		ble_aes(c->key, c->x);
		c->n = 0u;
	}
	c->x[c->n++] ^= v;
}

void ble_cmac_add(struct ble_cmac *c, const uint8_t *p, uint8_t len)
{
	while (len-- != 0u) {
		cmac_byte(c, *p++);
	}
}

void ble_cmac_add_rev(struct ble_cmac *c, const uint8_t *p, uint8_t len)
{
	while (len-- != 0u) {
		cmac_byte(c, p[len]);
	}
}

void ble_cmac_end(struct ble_cmac *c)
{
	uint8_t k[16] = {0};
	uint8_t twice = c->n == 16u ? 1u : 2u;

	if (c->n != 16u) {
		c->x[c->n] ^= 0x80u;
	}
	ble_aes(c->key, k);
	while (twice-- != 0u) {
		uint8_t carry = 0u;

		for (uint8_t i = 16u; i-- != 0u;) {
			uint8_t v = k[i];

			k[i] = (uint8_t)(v << 1) | carry;
			carry = v >> 7;
		}
		k[15] ^= (uint8_t)(carry * 0x87u);
	}
	for (uint8_t i = 0u; i < 16u; i++) {
		c->x[i] ^= k[i];
	}
	ble_aes(c->key, c->x);
}

/* ── CCM: M 4, L 2, one byte of additional data ───────────────────────── */

static void ccm_block(const struct ble_ccm *k, uint32_t count, bool from_central, uint8_t flags,
		      uint8_t last, uint8_t b[16])
{
	b[0] = flags;
	memcpy(&b[1], &count, 4u);
	b[5] = from_central ? 0x80u : 0u; /* 39 bits of count: 32 do for years */
	memcpy(&b[6], k->iv, 8u);
	b[14] = 0u;
	b[15] = last;
}

/* The data one way or the other, and the 4 bytes that belong behind it. */
static void ccm(const struct ble_ccm *k, uint32_t count, bool from_central, uint8_t *pdu,
		uint8_t len, bool open, uint8_t mic[4])
{
	uint8_t mac[16], key[16];

	ccm_block(k, count, from_central, 0x49u, len, mac);
	ble_aes(k->key, mac);
	mac[1] ^= 1u;
	mac[2] ^= pdu[0] & 0xE3u; /* without NESN, SN and MD */
	ble_aes(k->key, mac);
	for (uint8_t i = 0u; i < len; i++) {
		uint8_t j = i & 15u;
		uint8_t in = pdu[2u + i];

		if (j == 0u) {
			ccm_block(k, count, from_central, 1u, 1u + (i >> 4), key);
			ble_aes(k->key, key);
		}
		pdu[2u + i] = in ^ key[j];
		mac[j] ^= open ? pdu[2u + i] : in;
		if (j == 15u || i == len - 1u) {
			ble_aes(k->key, mac);
		}
	}
	ccm_block(k, count, from_central, 1u, 0u, key);
	ble_aes(k->key, key);
	for (uint8_t i = 0u; i < 4u; i++) {
		mic[i] = mac[i] ^ key[i];
	}
}

void ble_ccm_seal(const struct ble_ccm *k, uint32_t count, bool from_central, uint8_t *pdu)
{
	uint8_t len = pdu[1];

	ccm(k, count, from_central, pdu, len, false, &pdu[2u + len]);
	pdu[1] = len + 4u;
}

bool ble_ccm_open(const struct ble_ccm *k, uint32_t count, bool from_central, uint8_t *pdu)
{
	uint8_t mic[4];
	uint8_t len, bad = 0u;

	if (pdu[1] < 5u) {
		return false;
	}
	len = pdu[1] - 4u;
	ccm(k, count, from_central, pdu, len, true, mic);
	for (uint8_t i = 0u; i < 4u; i++) {
		bad |= mic[i] ^ pdu[2u + len + i];
	}
	pdu[1] = len;
	return bad == 0u;
}

/* ── Pairing's functions ──────────────────────────────────────────────── */

static void reversed(uint8_t *to, const uint8_t *from)
{
	for (uint8_t i = 0u; i < 16u; i++) {
		to[i] = from[15u - i];
	}
}

void ble_f4(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], uint8_t out[16])
{
	static const uint8_t zero; /* Just Works: no digit */
	struct ble_cmac c;
	uint8_t key[16];

	reversed(key, x);
	ble_cmac_begin(&c, key);
	ble_cmac_add_rev(&c, u, 32u);
	ble_cmac_add_rev(&c, v, 32u);
	ble_cmac_add(&c, &zero, 1u);
	ble_cmac_end(&c);
	reversed(out, c.x);
}

void ble_f5_t(const uint8_t secret[32], uint8_t t[16])
{
	static const uint8_t salt[16] = {0x6C, 0x88, 0x83, 0x91, 0xAA, 0xF5, 0xA5, 0x38,
					 0x60, 0x37, 0x0B, 0xDB, 0x5A, 0x60, 0x83, 0xBE};
	struct ble_cmac c;

	ble_cmac_begin(&c, salt);
	ble_cmac_add_rev(&c, secret, 32u);
	ble_cmac_end(&c);
	memcpy(t, c.x, 16u);
}

void ble_f5(const uint8_t t[16], uint8_t counter, const uint8_t n1[16], const uint8_t n2[16],
	    const uint8_t a1[7], const uint8_t a2[7], uint8_t out[16])
{
	static const uint8_t id[4] = {0x62, 0x74, 0x6C, 0x65}; /* "btle" */
	static const uint8_t bits[2] = {0x01, 0x00};
	struct ble_cmac c;

	ble_cmac_begin(&c, t);
	ble_cmac_add(&c, &counter, 1u);
	ble_cmac_add(&c, id, 4u);
	ble_cmac_add_rev(&c, n1, 16u);
	ble_cmac_add_rev(&c, n2, 16u);
	ble_cmac_add_rev(&c, a1, 7u);
	ble_cmac_add_rev(&c, a2, 7u);
	ble_cmac_add(&c, bits, 2u);
	ble_cmac_end(&c);
	memcpy(out, c.x, 16u);
}

void ble_f6(const uint8_t mackey[16], const uint8_t n1[16], const uint8_t n2[16],
	    const uint8_t r[16], const uint8_t io[3], const uint8_t a1[7], const uint8_t a2[7],
	    uint8_t out[16])
{
	struct ble_cmac c;

	ble_cmac_begin(&c, mackey);
	ble_cmac_add_rev(&c, n1, 16u);
	ble_cmac_add_rev(&c, n2, 16u);
	ble_cmac_add_rev(&c, r, 16u);
	ble_cmac_add_rev(&c, io, 3u);
	ble_cmac_add_rev(&c, a1, 7u);
	ble_cmac_add_rev(&c, a2, 7u);
	ble_cmac_end(&c);
	reversed(out, c.x);
}

void ble_ah(const uint8_t irk[16], const uint8_t r[3], uint8_t out[3])
{
	uint8_t key[16], b[16] = {0};

	reversed(key, irk);
	for (uint8_t i = 0u; i < 3u; i++) {
		b[15u - i] = r[i];
	}
	ble_aes(key, b);
	for (uint8_t i = 0u; i < 3u; i++) {
		out[i] = b[15u - i];
	}
}

void ble_wipe(void *p, uint16_t n)
{
	volatile uint8_t *v = p;

	while (n-- != 0u) {
		*v++ = 0u;
	}
}

/* ── P-256, a field operation at a time ───────────────────────────────── */

enum { X, Y, Z, T1, T2, T3, PX, PY, R2, B, GX, GY, ONE, ONE_M }; /* from R2: constants */

static const uint32_t constant[][8] = {
	{3u, 0u, 0xFFFFFFFFu, 0xFFFFFFFBu, 0xFFFFFFFEu, 0xFFFFFFFFu, 0xFFFFFFFDu, 4u},
	{0x29C4BDDFu, 0xD89CDF62u, 0x78843090u, 0xACF005CDu,
	 0xF7212ED6u, 0xE5A220ABu, 0x04874834u, 0xDC30061Du},
	{0x18A9143Cu, 0x79E730D4u, 0x5FEDB601u, 0x75BA95FCu,
	 0x77622510u, 0x79FB732Bu, 0xA53755C6u, 0x18905F76u},
	{0xCE95560Au, 0xDDF25357u, 0xBA19E45Cu, 0x8B4AB8E4u,
	 0xDD21F325u, 0xD2E88688u, 0x25885D85u, 0x8571FF18u},
	{1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u},
	{1u, 0u, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFEu, 0u},
};
static const uint32_t prime[8] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u, 0u, 1u,
				  0xFFFFFFFFu};
static const uint32_t order[8] = {0xFC632551u, 0xF3B9CAC2u, 0xA7179E84u, 0xBCE6FAADu,
				  0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0xFFFFFFFFu};

/* z += p where the mask is ones. */
static void back(uint32_t z[8], uint32_t mask)
{
	uint64_t c = 0u;

	for (uint8_t i = 0u; i < 8u; i++) {
		c += (uint64_t)z[i] + (prime[i] & mask);
		z[i] = (uint32_t)c;
		c >>= 32;
	}
}

static void fe_add(uint32_t z[8], const uint32_t a[8], const uint32_t b[8])
{
	int64_t c = 0;

	for (uint8_t i = 0u; i < 8u; i++) {
		c += (int64_t)a[i] + b[i] - prime[i];
		z[i] = (uint32_t)c;
		c >>= 32;
	}
	back(z, (uint32_t)c);
}

static void fe_sub(uint32_t z[8], const uint32_t a[8], const uint32_t b[8])
{
	int64_t c = 0;

	for (uint8_t i = 0u; i < 8u; i++) {
		c += (int64_t)a[i] - b[i];
		z[i] = (uint32_t)c;
		c >>= 32;
	}
	back(z, (uint32_t)c);
}

/* a * b / 2^256. For this p Montgomery's factor is the lowest word itself, and
 * u * p = u * (2^256 - 2^224 + 2^192 + 2^96 - 1) needs no multiplication. */
static BLE_P256_FAST void fe_mul(uint32_t z[8], const uint32_t a[8], const uint32_t b[8])
{
	uint32_t t[9] = {0};
	int64_t c;

	for (uint8_t i = 0u; i < 8u; i++) {
		uint32_t ai = a[i];
		uint32_t carry = 0u;
		uint32_t u;
		uint64_t top;

		for (uint8_t j = 0u; j < 8u; j++) {
			uint64_t v = (uint64_t)ai * b[j] + t[j] + carry;

			t[j] = (uint32_t)v;
			carry = (uint32_t)(v >> 32);
		}
		top = (uint64_t)carry + t[8]; /* it can take 33 bits */
		u = t[0];
		t[0] = t[1];
		t[1] = t[2];
		c = (int64_t)t[3] + u;
		t[2] = (uint32_t)c;
		c = (c >> 32) + t[4];
		t[3] = (uint32_t)c;
		c = (c >> 32) + t[5];
		t[4] = (uint32_t)c;
		c = (c >> 32) + t[6] + u;
		t[5] = (uint32_t)c;
		c = (c >> 32) + t[7] - u;
		t[6] = (uint32_t)c;
		c = (c >> 32) + (int64_t)top + u;
		t[7] = (uint32_t)c;
		t[8] = (uint32_t)(c >> 32);
	}
	c = 0;
	for (uint8_t i = 0u; i < 8u; i++) {
		c += (int64_t)t[i] - prime[i];
		z[i] = (uint32_t)c;
		c >>= 32;
	}
	back(z, (uint32_t)(c + t[8]));
}

#ifdef BLE_CRYPTO_TEST
void ble_p256_test_mul(uint32_t z[8], const uint32_t a[8], const uint32_t b[8])
{
	fe_mul(z, a, b);
}
#endif

enum { MUL, ADD, SUB, PICK };
#define OP(op, d, a, b) (uint16_t)((op) << 12 | (d) << 8 | (a) << 4 | (b))

/* Is y^2 = x^3 - 3x + b? Then the ladder's start, R = (+-P). */
static const uint16_t load[] = {
	OP(MUL, PX, PX, R2), OP(MUL, PY, PY, R2), OP(MUL, T1, PY, PY), OP(MUL, T2, PX, PX),
	OP(MUL, T2, T2, PX), OP(SUB, T2, T2, PX), OP(SUB, T2, T2, PX), OP(SUB, T2, T2, PX),
	OP(ADD, T2, T2, B),  OP(SUB, T1, T1, T2),
};
/* R = 2R, then R = R +- P */
static const uint16_t ladder[] = {
	OP(MUL, T2, Z, Z),   OP(ADD, T1, X, T2),  OP(SUB, T3, X, T2),  OP(MUL, T2, T1, T3),
	OP(ADD, T1, T2, T2), OP(ADD, T1, T1, T2), OP(MUL, T3, Y, Y),   OP(ADD, T3, T3, T3),
	OP(MUL, T2, X, T3),  OP(ADD, T2, T2, T2), OP(MUL, T3, T3, T3), OP(ADD, T3, T3, T3),
	OP(MUL, X, T1, T1),  OP(SUB, X, X, T2),   OP(SUB, X, X, T2),   OP(MUL, Z, Y, Z),
	OP(ADD, Z, Z, Z),    OP(SUB, Y, T2, X),   OP(MUL, Y, Y, T1),   OP(SUB, Y, Y, T3),

	OP(MUL, T1, Z, Z),   OP(MUL, T2, T1, Z),  OP(MUL, T1, T1, PX), OP(PICK, T3, 0, 0),
	OP(MUL, T2, T2, T3), OP(SUB, T1, T1, X),  OP(SUB, T2, T2, Y),  OP(MUL, Z, Z, T1),
	OP(MUL, T3, T1, T1), OP(MUL, T1, T3, T1), OP(MUL, T3, T3, X),  OP(MUL, X, T2, T2),
	OP(SUB, X, X, T3),   OP(SUB, X, X, T3),   OP(SUB, X, X, T1),   OP(SUB, T3, T3, X),
	OP(MUL, T3, T3, T2), OP(MUL, T1, T1, Y),  OP(SUB, Y, T3, T1),
};
static const uint16_t affine[] = {
	OP(MUL, T1, Z, Z), OP(MUL, X, X, T1),   OP(MUL, T1, T1, Z),
	OP(MUL, Y, Y, T1), OP(MUL, X, X, ONE),  OP(MUL, Y, Y, ONE),
};
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

bool ble_p256_k_ok(const uint32_t k[8])
{
	int64_t c = 0;
	uint32_t any = 0u;

	for (uint8_t i = 0u; i < 8u; i++) {
		c = (c + (int64_t)k[i] - order[i]) >> 32;
		any |= k[i];
	}
	return c < 0 && any != 0u;
}

void ble_p256_generator(struct ble_p256 *s)
{
	fe_mul(s->r[PX], constant[GX - R2], constant[ONE - R2]);
	fe_mul(s->r[PY], constant[GY - R2], constant[ONE - R2]);
}

/* z = P's y where sel is 1, -y where it is 0. */
static void pick(struct ble_p256 *s, uint8_t to, uint32_t sel)
{
	uint32_t *z = s->r[to];

	/* 0 - y, or y - 0, with the zero masked in. */
	uint32_t m = 0u - sel;
	int64_t c = 0;

	for (uint8_t i = 0u; i < 8u; i++) {
		c += (int64_t)(s->r[PY][i] & m) - (s->r[PY][i] & ~m);
		z[i] = (uint32_t)c;
		c >>= 32;
	}
	back(z, (uint32_t)c);
}

void ble_p256_start(struct ble_p256 *s)
{
	int64_t c = 0;
	uint32_t m;

	/* An odd k: n - k if it is even, and then the point's negative. */
	s->neg = (uint8_t)(~s->k[0] & 1u);
	m = 0u - s->neg;
	for (uint8_t i = 0u; i < 8u; i++) {
		c += (int64_t)(order[i] & m) - (s->k[i] & m) + (s->k[i] & ~m);
		s->k[i] = (uint32_t)c;
		c >>= 32;
	}
	s->phase = 0u;
	s->pc = 0u;
	s->bit = 255u;
	s->bad = false;
	/* A coordinate of p or more is as bad as a point beside the curve. */
	for (uint8_t j = PX; j <= PY; j++) {
		c = 0;
		for (uint8_t i = 0u; i < 8u; i++) {
			c = (c + (int64_t)s->r[j][i] - prime[i]) >> 32;
		}
		s->bad = s->bad || c == 0;
	}
}

static void run(struct ble_p256 *s, uint16_t op)
{
	uint32_t *z = s->r[(op >> 8) & 15u];
	uint8_t a = (op >> 4) & 15u;
	uint8_t b = op & 15u;
	const uint32_t *pa = a < R2 ? s->r[a] : constant[a - R2];
	const uint32_t *pb = b < R2 ? s->r[b] : constant[b - R2];

	switch (op >> 12) {
	case MUL:
		fe_mul(z, pa, pb);
		break;
	case ADD:
		fe_add(z, pa, pb);
		break;
	case SUB:
		fe_sub(z, pa, pb);
		break;
	default:
		pick(s, (op >> 8) & 15u, ((s->k[s->bit >> 5] >> (s->bit & 31u)) & 1u) ^ s->neg);
		break;
	}
}

bool ble_p256_step(struct ble_p256 *s)
{
	uint32_t e;

	if (s->bad) {
		return false;
	}
	switch (s->phase) {
	case 0u:
		run(s, load[s->pc++]);
		if (s->pc == COUNT(load)) {
			e = 0u;
			for (uint8_t i = 0u; i < 8u; i++) {
				e |= s->r[T1][i];
			}
			s->bad = e != 0u;
			memcpy(s->r[X], s->r[PX], 32u);
			pick(s, Y, 1u ^ s->neg);
			memcpy(s->r[Z], constant[ONE_M - R2], 32u);
			s->pc = 0u;
			s->phase = 1u;
		}
		return !s->bad;
	case 1u:
		run(s, ladder[s->pc++]);
		if (s->pc == COUNT(ladder)) {
			s->pc = 0u;
			if (--s->bit == 0u) {
				memcpy(s->r[T1], s->r[Z], 32u);
				s->bit = 255u; /* the exponent p - 2, below its top bit */
				s->phase = 2u;
			}
		}
		return true;
	case 2u: /* 1 / Z = Z^(p - 2); the exponent is no secret */
		if (s->pc == 0u) {
			s->bit--;
			run(s, OP(MUL, Z, Z, Z));
			e = prime[s->bit >> 5] - (s->bit < 32u ? 2u : 0u);
			s->pc = (uint8_t)((e >> (s->bit & 31u)) & 1u);
		} else {
			run(s, OP(MUL, Z, Z, T1));
			s->pc = 0u;
		}
		if (s->pc == 0u && s->bit == 0u) {
			s->phase = 3u;
		}
		return true;
	default:
		run(s, affine[s->pc++]);
		return s->pc != COUNT(affine);
	}
}
