/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Published answers for port/ble/ble_crypto.c: FIPS-197 appendix B and C.1,
 * RFC 4493 section 4, and the Bluetooth Core specification's sample data, Vol 6
 * Part C 1 (encrypted packets) and Vol 3 Part H appendix D (f4, f5, f6, ah) with
 * its debug key pairs. Then the generator's health tests (ble_rand.c).
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "ble_crypto.h"
#include "ble_rand.h"
#include "fake_chip.h"

static void before(void *f)
{
	ARG_UNUSED(f);
	fake_chip_reset();
}

ZTEST_SUITE(ble_crypto, NULL, NULL, before, NULL, NULL);

static const uint8_t key[16] = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
				0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};

ZTEST(ble_crypto, test_aes)
{
	static const uint8_t in[16] = {0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d,
				       0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34};
	static const uint8_t want[16] = {0x39, 0x25, 0x84, 0x1d, 0x02, 0xdc, 0x09, 0xfb,
					 0xdc, 0x11, 0x85, 0x97, 0x19, 0x6a, 0x0b, 0x32};
	static const uint8_t want_c1[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
					    0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
	uint8_t b[16], k[16];

	memcpy(b, in, 16u);
	ble_aes(key, b);
	zassert_mem_equal(b, want, 16u);
	for (uint8_t i = 0u; i < 16u; i++) {
		k[i] = i;
		b[i] = i * 0x11u;
	}
	ble_aes(k, b);
	zassert_mem_equal(b, want_c1, 16u);
}

ZTEST(ble_crypto, test_cmac)
{
	static const uint8_t m[64] = {
		0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73,
		0x93, 0x17, 0x2a, 0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7,
		0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51, 0x30, 0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4,
		0x11, 0xe5, 0xfb, 0xc1, 0x19, 0x1a, 0x0a, 0x52, 0xef, 0xf6, 0x9f, 0x24, 0x45,
		0xdf, 0x4f, 0x9b, 0x17, 0xad, 0x2b, 0x41, 0x7b, 0xe6, 0x6c, 0x37, 0x10};
	static const struct {
		uint8_t len, tag[16];
	} want[] = {
		{0, {0xbb, 0x1d, 0x69, 0x29, 0xe9, 0x59, 0x37, 0x28, 0x7f, 0xa3, 0x7d, 0x12,
		     0x9b, 0x75, 0x67, 0x46}},
		{16, {0x07, 0x0a, 0x16, 0xb4, 0x6b, 0x4d, 0x41, 0x44, 0xf7, 0x9b, 0xdd, 0x9d,
		      0xd0, 0x4a, 0x28, 0x7c}},
		{40, {0xdf, 0xa6, 0x67, 0x47, 0xde, 0x9a, 0xe6, 0x30, 0x30, 0xca, 0x32, 0x61,
		      0x14, 0x97, 0xc8, 0x27}},
		{64, {0x51, 0xf0, 0xbe, 0xbf, 0x7e, 0x3b, 0x9d, 0x92, 0xfc, 0x49, 0x74, 0x17,
		      0x79, 0x36, 0x3c, 0xfe}},
	};
	uint8_t back[64];

	for (uint8_t i = 0u; i < 64u; i++) {
		back[i] = m[63u - i];
	}
	ARRAY_FOR_EACH(want, i) {
		/* In pieces of any size, and from the last byte to the first. */
		for (uint8_t piece = 1u; piece < 40u; piece += 7u) {
			struct ble_cmac c;

			ble_cmac_begin(&c, key);
			for (uint8_t at = 0u; at < want[i].len; at += piece) {
				ble_cmac_add(&c, &m[at], MIN(piece, want[i].len - at));
			}
			ble_cmac_end(&c);
			zassert_mem_equal(c.x, want[i].tag, 16u, "%u in pieces of %u",
					  want[i].len, piece);
			ble_cmac_begin(&c, key);
			ble_cmac_add_rev(&c, &back[64u - want[i].len], want[i].len);
			ble_cmac_end(&c);
			zassert_mem_equal(c.x, want[i].tag, 16u);
		}
	}
}

ZTEST(ble_crypto, test_link_packets)
{
	static const uint8_t ltk[16] = {0x4C, 0x68, 0x38, 0x41, 0x39, 0xF5, 0x74, 0xD8,
					0x36, 0xBC, 0xF3, 0x4E, 0x9D, 0xFB, 0x01, 0xBF};
	static const uint8_t skd[16] = {0x02, 0x13, 0x24, 0x35, 0x46, 0x57, 0x68, 0x79,
					0xAC, 0xBD, 0xCE, 0xDF, 0xE0, 0xF1, 0x02, 0x13};
	static const uint8_t sk[16] = {0x99, 0xAD, 0x1B, 0x52, 0x26, 0xA3, 0x7E, 0x3E,
				       0x05, 0x8E, 0x3B, 0x8E, 0x27, 0xC2, 0xC6, 0x66};
	struct ble_ccm k = {.iv = {0x24, 0xAB, 0xDC, 0xBA, 0xBE, 0xBA, 0xAF, 0xDE}};
	/* LL_START_ENC_RSP each way, then a data packet each way. */
	static const struct {
		bool central;
		uint32_t count;
		uint8_t clear[29], sealed[33];
	} v[] = {
		{true, 0u, {0x0F, 0x01, 0x06}, {0x0F, 0x05, 0x9F, 0xCD, 0xA7, 0xF4, 0x48}},
		{false, 0u, {0x07, 0x01, 0x06}, {0x07, 0x05, 0xA3, 0x4C, 0x13, 0xA4, 0x15}},
		{true, 1u,
		 {0x0E, 0x1B, 0x17, 0x00, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x6B, 0x6C,
		  0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
		  0x30},
		 {0x0E, 0x1F, 0x7A, 0x70, 0xD6, 0x64, 0x15, 0x22, 0x6D, 0xF2, 0x6B, 0x17,
		  0x83, 0x9A, 0x06, 0x04, 0x05, 0x59, 0x6B, 0xD6, 0x56, 0x4F, 0x79, 0x6B,
		  0x5B, 0x9C, 0xE6, 0xFF, 0x32, 0xF7, 0x5A, 0x6D, 0x33}},
		{false, 1u,
		 {0x06, 0x1B, 0x17, 0x00, 0x37, 0x36, 0x35, 0x34, 0x33, 0x32, 0x31, 0x30, 0x41, 0x42,
		  0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F, 0x50,
		  0x51},
		 {0x06, 0x1F, 0xF3, 0x88, 0x81, 0xE7, 0xBD, 0x94, 0xC9, 0xC3, 0x69, 0xB9,
		  0xA6, 0x68, 0x46, 0xDD, 0x47, 0x86, 0xAA, 0x8C, 0x39, 0xCE, 0x54, 0x0D,
		  0x0D, 0xAE, 0x3A, 0xDC, 0xDF, 0x89, 0xB9, 0x60, 0x88}},
	};
	uint8_t p[36];

	memcpy(k.key, skd, 16u);
	ble_aes(ltk, k.key);
	zassert_mem_equal(k.key, sk, 16u);
	ARRAY_FOR_EACH(v, i) {
		uint8_t n = v[i].sealed[1];

		memcpy(p, v[i].clear, sizeof(v[i].clear));
		ble_ccm_seal(&k, v[i].count, v[i].central, p);
		zassert_mem_equal(p, v[i].sealed, 2u + n, "packet %u", (unsigned int)i);
		/* SN, NESN and MD may change on the way, nothing else. */
		p[0] ^= 0x1Cu;
		zassert_true(ble_ccm_open(&k, v[i].count, v[i].central, p));
		zassert_equal(p[1], v[i].clear[1]);
		zassert_mem_equal(&p[2], &v[i].clear[2], p[1]);
		for (uint16_t bit = 0u; bit < 8u * (2u + n); bit++) {
			if (bit >= 2u && bit < 5u) {
				continue;
			}
			if (bit >= 8u && bit < 16u) {
				continue; /* the length: below */
			}
			memcpy(p, v[i].sealed, 2u + n);
			p[bit / 8u] ^= 1u << (bit % 8u);
			zassert_false(ble_ccm_open(&k, v[i].count, v[i].central, p), "bit %u", bit);
		}
		for (uint8_t l = 0u; l < n; l++) {
			memcpy(p, v[i].sealed, 2u + n);
			p[1] = l;
			zassert_false(ble_ccm_open(&k, v[i].count, v[i].central, p), "length %u", l);
		}
		memcpy(p, v[i].sealed, 2u + n);
		zassert_false(ble_ccm_open(&k, v[i].count + 1u, v[i].central, p));
		memcpy(p, v[i].sealed, 2u + n);
		zassert_false(ble_ccm_open(&k, v[i].count, !v[i].central, p));
	}
}

/* The debug pairs: private keys, public points, their secret; lowest word first. */
static const uint32_t ka[8] = {0xcd3c1abdu, 0x5899b8a6u, 0xeb40b799u, 0x4aff607bu,
			       0xd2103f50u, 0x74c9b3e3u, 0xa3c55f38u, 0x3f49f6d4u};
static const uint32_t kb[8] = {0xf47fc5fdu, 0x6b4fdd49u, 0xf19d7cfbu, 0x59cb9ac2u,
			       0xeed4e72au, 0x900afcfbu, 0x32f6bb9au, 0x55188b3du};
static const uint32_t pa[16] = {
	0x0e359de6u, 0xcc030148u, 0xacf4fddbu, 0xeff49111u, 0xe9f9a5b9u, 0x5e2c83a7u,
	0xf297be2cu, 0x20b003d2u, 0x1589d28bu, 0x741c8ed0u, 0x8fed3024u, 0x766345c2u,
	0x5a52155cu, 0x63329abfu, 0x652aeb6du, 0xdc809c49u};
static const uint32_t pb[16] = {
	0x2faaa190u, 0x559077b2u, 0x8615a69fu, 0x47b58afdu, 0xf19e4c00u, 0x09592284u,
	0x1faf1d96u, 0x1ea1f0f0u, 0x15b1214au, 0x5f89aff9u, 0xe28e3676u, 0x472d1130u,
	0x9ab85160u, 0x7356703au, 0x429dad37u, 0x4c55f33eu};
static const uint32_t dh[8] = {0x73bfa698u, 0x868d34f3u, 0xb4f866f1u, 0x99796b13u,
			       0x0a397d9bu, 0x341010a6u, 0x57c8ad05u, 0xec0234a3u};

static bool multiply(struct ble_p256 *s, const uint32_t k[8])
{
	memcpy(s->k, k, 32u);
	ble_p256_start(s);
	while (ble_p256_step(s)) {
	}
	return !s->bad;
}

void ble_p256_test_mul(uint32_t z[8], const uint32_t a[8], const uint32_t b[8]);

/* The one place where a carry needs 33 bits, which random numbers do not reach:
 * a * b / 2^256 with a = 2^160 - 1 and b = p - 2^97 + 2, either way round. */
ZTEST(ble_crypto, test_p256_carry)
{
	static const uint32_t a[8] = {~0u, ~0u, ~0u, ~0u, ~0u};
	static const uint32_t b[8] = {1u, 0u, 0u, ~0u, ~0u, ~0u, 0u, ~0u};
	static const uint32_t want[8] = {0xFFFFFFFEu, 0xFFFFFFFDu, 0x00000001u, 0x00000002u,
					 0xFFFFFFFCu, 0x00000005u, 0xFFFFFFFCu, 0x00000001u};
	uint32_t z[8];

	ble_p256_test_mul(z, a, b);
	zassert_mem_equal(z, want, sizeof(z));
	ble_p256_test_mul(z, b, a);
	zassert_mem_equal(z, want, sizeof(z));
}

ZTEST(ble_crypto, test_p256)
{
	static struct ble_p256 s;
	uint32_t steps = 0u;

	ble_p256_generator(&s);
	zassert_true(multiply(&s, ka));
	zassert_mem_equal(s.r[0], pa, 64u);
	ble_p256_generator(&s);
	zassert_true(multiply(&s, kb));
	zassert_mem_equal(s.r[0], pb, 64u);
	/* Each one's private key with the other's point. */
	memcpy(s.r[BLE_P256_X], pb, 64u);
	zassert_true(multiply(&s, ka));
	zassert_mem_equal(s.r[0], dh, 32u);
	memcpy(s.r[BLE_P256_X], pa, 64u);
	zassert_true(multiply(&s, kb));
	zassert_mem_equal(s.r[0], dh, 32u);
	/* n - 1 gives the generator's x again; 1 gives the generator. */
	{
		static const uint32_t g[8] = {0xD898C296u, 0xF4A13945u, 0x2DEB33A0u, 0x77037D81u,
					      0x63A440F2u, 0xF8BCE6E5u, 0xE12C4247u, 0x6B17D1F2u};
		static const uint32_t last[8] = {0xFC632550u, 0xF3B9CAC2u, 0xA7179E84u,
						 0xBCE6FAADu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u,
						 0xFFFFFFFFu};
		static const uint32_t one[8] = {1u};

		ble_p256_generator(&s);
		zassert_true(multiply(&s, one));
		zassert_mem_equal(s.r[0], g, 32u);
		ble_p256_generator(&s);
		zassert_true(multiply(&s, last));
		zassert_mem_equal(s.r[0], g, 32u);
		zassert_true(ble_p256_k_ok(last));
		zassert_true(ble_p256_k_ok(one));
	}
	/* The same number of steps for any key. */
	for (uint8_t i = 0u; i < 4u; i++) {
		uint32_t n = 0u, k[8] = {i + 2u};

		k[7] = i << 28;
		ble_p256_generator(&s);
		memcpy(s.k, k, 32u);
		ble_p256_start(&s);
		do {
			n++;
		} while (ble_p256_step(&s));
		zassert_true(i == 0u || n == steps);
		steps = n;
	}
}

ZTEST(ble_crypto, test_p256_refuses)
{
	static struct ble_p256 s;
	static const uint32_t p[8] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u, 0u, 1u,
				      0xFFFFFFFFu};
	static const uint32_t n[8] = {0xFC632551u, 0xF3B9CAC2u, 0xA7179E84u, 0xBCE6FAADu,
				      0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0xFFFFFFFFu};
	static const uint32_t none[8] = {0u};

	/* Any one bit of a good point changed. */
	for (uint16_t bit = 0u; bit < 512u; bit++) {
		memcpy(s.r[BLE_P256_X], pa, 64u);
		s.r[BLE_P256_X + bit / 256u][(bit / 32u) & 7u] ^= 1u << (bit & 31u);
		zassert_false(multiply(&s, ka), "bit %u", bit);
	}
	memset(s.r, 0, sizeof(s.r)); /* the point at infinity as some write it */
	zassert_false(multiply(&s, ka));
	memcpy(s.r[BLE_P256_X], pa, 64u); /* a coordinate of p */
	memcpy(s.r[BLE_P256_X], p, 32u);
	zassert_false(multiply(&s, ka));
	memcpy(s.r[BLE_P256_X], pa, 64u);
	memcpy(s.r[BLE_P256_Y], p, 32u);
	zassert_false(multiply(&s, ka));
	zassert_false(ble_p256_k_ok(n));
	zassert_false(ble_p256_k_ok(p));
	zassert_false(ble_p256_k_ok(none));
}

/* As the specification prints them, highest byte first, turned round. */
static void lsb(uint8_t *to, const uint8_t *from, uint8_t n)
{
	for (uint8_t i = 0u; i < n; i++) {
		to[i] = from[n - 1u - i];
	}
}

static const uint8_t n1[16] = {0xab, 0xae, 0x2b, 0x71, 0xec, 0xb2, 0xff, 0xff,
			       0x3e, 0x73, 0x77, 0xd1, 0x54, 0x84, 0xcb, 0xd5};
static const uint8_t n2[16] = {0xcf, 0xc4, 0x3d, 0xff, 0xf7, 0x83, 0x65, 0x21,
			       0x6e, 0x5f, 0xa7, 0x25, 0xcc, 0xe7, 0xe8, 0xa6};
static const uint8_t a1[7] = {0xce, 0xbf, 0x37, 0x37, 0x12, 0x56, 0x00};
static const uint8_t a2[7] = {0xc1, 0xcf, 0x2d, 0x70, 0x13, 0xa7, 0x00};
static const uint8_t mackey[16] = {0x29, 0x65, 0xf1, 0x76, 0xa1, 0x08, 0x4a, 0x02,
				   0xfd, 0x3f, 0x6a, 0x20, 0xce, 0x63, 0x6e, 0x20};

ZTEST(ble_crypto, test_f4_f5_f6)
{
	static const uint8_t f4[16] = {0x2d, 0x87, 0x74, 0xa9, 0xbe, 0xa1, 0xed, 0xf1,
				       0x1c, 0xbd, 0xa9, 0x07, 0xf1, 0x16, 0xc9, 0xf2};
	static const uint8_t ltk[16] = {0x69, 0x86, 0x79, 0x11, 0x69, 0xd7, 0xcd, 0x23,
					0x98, 0x05, 0x22, 0xb5, 0x94, 0x75, 0x0a, 0x38};
	static const uint8_t r[16] = {0xc8, 0x0f, 0x2d, 0x0c, 0xd2, 0x42, 0xda, 0x08,
				      0x54, 0xbb, 0x53, 0xb4, 0x3b, 0x34, 0xa3, 0x12};
	static const uint8_t io[3] = {0x02, 0x01, 0x01};
	static const uint8_t f6[16] = {0x61, 0x8f, 0x95, 0xda, 0x09, 0x0b, 0x6c, 0xd2,
				       0xc5, 0xe8, 0xd0, 0x9c, 0x98, 0x73, 0xc4, 0xe3};
	uint8_t out[16], t[16];

	/* The sample's V is the second private key. */
	ble_f4((const uint8_t *)pa, (const uint8_t *)kb, n1, out);
	zassert_mem_equal(out, f4, 16u);
	ble_f5_t((const uint8_t *)dh, t);
	ble_f5(t, 0u, n1, n2, a1, a2, out);
	zassert_mem_equal(out, mackey, 16u);
	ble_f5(t, 1u, n1, n2, a1, a2, out);
	zassert_mem_equal(out, ltk, 16u);
	ble_f6(mackey, n1, n2, r, io, a1, a2, out);
	zassert_mem_equal(out, f6, 16u);
}

ZTEST(ble_crypto, test_ah)
{
	static const uint8_t irk[16] = {0xec, 0x02, 0x34, 0xa3, 0x57, 0xc8, 0xad, 0x05,
					0x34, 0x10, 0x10, 0xa6, 0x0a, 0x39, 0x7d, 0x9b};
	static const uint8_t prand[3] = {0x70, 0x81, 0x94}, want[3] = {0x0d, 0xfb, 0xaa};
	uint8_t k[16], r[3], w[3], out[3];

	lsb(k, irk, 16u);
	lsb(r, prand, 3u);
	lsb(w, want, 3u);
	ble_ah(k, r, out);
	zassert_mem_equal(out, w, 3u);
}

/* ── Random numbers ───────────────────────────────────────────────────── */

ZTEST(ble_crypto, test_random_moves_on)
{
	static uint8_t seen[400][16];
	uint8_t three[48];

	for (unsigned int i = 0u; i < ARRAY_SIZE(seen); i++) {
		zassert_true(ble_rand(seen[i], 1u));
		for (unsigned int j = 0u; j < i; j++) {
			zassert_true(memcmp(seen[i], seen[j], 16u) != 0);
		}
	}
	zassert_true(ble_rand(three, 3u));
	zassert_true(memcmp(three, &three[16], 16u) != 0 &&
		     memcmp(&three[16], &three[32], 16u) != 0);
}

ZTEST(ble_crypto, test_random_renewed)
{
	struct ble_rand_in in;
	uint8_t a[16], b[16];
	unsigned int chunks = 0u;
	uint32_t from = fake_chip.noise_at;

	/* The same state, with new noise and without. */
	zassert_true(ble_rand(a, 1u));
	fake_chip_reset();
	zassert_equal(fake_chip.noise_at, BLE_RAND_START);
	zassert_equal(from, BLE_RAND_START);
	ble_rand_open(&in);
	do {
		chunks++;
	} while (!ble_rand_more(&in));
	zassert_equal(chunks, BLE_RAND_MORE / BLE_RAND_CHUNK);
	zassert_true(ble_rand(b, 1u));
	zassert_true(memcmp(a, b, 16u) != 0);
}

ZTEST(ble_crypto, test_random_health)
{
	static const uint8_t none[32];
	uint8_t out[32];

	for (int bad = NOISE_STUCK; bad <= NOISE_BIASED; bad++) {
		struct ble_rand_in in;

		/* At the start, */
		fake_chip.noise = bad;
		zassert_false(ble_rand_begin(), "%d", bad);
		zassert_false(ble_rand_ok());
		memset(out, 1, sizeof(out));
		zassert_false(ble_rand(out, 2u));
		zassert_mem_equal(out, none, sizeof(out));
		/* and later, for good. */
		fake_chip_reset();
		fake_chip.noise = bad;
		ble_rand_open(&in);
		while (!ble_rand_more(&in)) {
		}
		zassert_false(ble_rand_ok(), "%d", bad);
		fake_chip.noise = NOISE_GOOD;
		ble_rand_open(&in);
		zassert_true(ble_rand_more(&in));
		zassert_false(ble_rand_ok());
		zassert_false(ble_rand(out, 1u));
		fake_chip_reset();
		zassert_true(ble_rand_ok());
	}
}
