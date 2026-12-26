/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What Bluetooth's cryptography costs on the CH572: k known answers, t time and
 * stack of each operation, n a million raw samples of the noise source, p the
 * 7000 taken right after the start, r restart.
 *
 * Provenance of the answers: FIPS-197 appendix B, RFC 4493 section 4, Core Vol 6
 * Part C 1 (the encrypted packets), Vol 3 Part H appendix D (f4; P-256 data set).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_sec.h>

#include "CH57x_common.h"

#include "ble_crypto.h"
#include "ble_rand.h"
#include "ch572_board.h"
#include "ch572_usb.h"
#ifdef ENC_P256M
#include "p256-m.h"
#endif

static const uint8_t aes_key[16] = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
				    0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};
static const uint8_t msg[40] = {
	0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93,
	0x17, 0x2a, 0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac,
	0x45, 0xaf, 0x8e, 0x51, 0x30, 0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4, 0x11};
static const uint8_t cmac_40[16] = {0xdf, 0xa6, 0x67, 0x47, 0xde, 0x9a, 0xe6, 0x30,
				    0x30, 0xca, 0x32, 0x61, 0x14, 0x97, 0xc8, 0x27};

/* The debug key pairs' numbers, lowest word first. */
static const uint32_t ka[8] = {0xcd3c1abdu, 0x5899b8a6u, 0xeb40b799u, 0x4aff607bu,
			       0xd2103f50u, 0x74c9b3e3u, 0xa3c55f38u, 0x3f49f6d4u};
static const uint32_t kb[8] = {0xf47fc5fdu, 0x6b4fdd49u, 0xf19d7cfbu, 0x59cb9ac2u,
			       0xeed4e72au, 0x900afcfbu, 0x32f6bb9au, 0x55188b3du};
static const uint32_t ax[8] = {0x0e359de6u, 0xcc030148u, 0xacf4fddbu, 0xeff49111u,
			       0xe9f9a5b9u, 0x5e2c83a7u, 0xf297be2cu, 0x20b003d2u};
static const uint32_t dh[8] = {0x73bfa698u, 0x868d34f3u, 0xb4f866f1u, 0x99796b13u,
			       0x0a397d9bu, 0x341010a6u, 0x57c8ad05u, 0xec0234a3u};

static struct ble_p256 ec;
static uint8_t pdu[36] __attribute__((aligned(4)));
static struct ble_ccm link_key;
static uint32_t pub[16];
static uint32_t secret[8];
static uint32_t steps, step_max;
#ifdef ENC_P256M
static uint8_t m_priv[32], m_pub[64], m_secret[32];
int p256_generate_random(uint8_t *out, unsigned int n);
#endif

/* ── What is measured ─────────────────────────────────────────────────── */

static void nothing(void)
{
}

static void one_block(void)
{
	ble_aes(aes_key, pdu);
}

static struct radiant_sec_key repo_key;
static void repo_expand(void)
{
	(void)radiant_sec_key_import(&repo_key, aes_key, 128u);
	(void)radiant_sec_aes_ecb(&repo_key, pdu, pdu);
}

static void repo_block(void)
{
	(void)radiant_sec_aes_ecb(&repo_key, pdu, pdu);
}

static void seal(void)
{
	pdu[1] = 27u;
	ble_ccm_seal(&link_key, 5u, false, pdu);
}

static void open_it(void)
{
	(void)ble_ccm_open(&link_key, 5u, false, pdu);
}

static void seal_9(void)
{
	pdu[1] = 9u;
	ble_ccm_seal(&link_key, 5u, false, pdu);
}

static void cmac_65(void)
{
	struct ble_cmac c;

	ble_cmac_begin(&c, aes_key);
	ble_cmac_add_rev(&c, (const uint8_t *)ax, 32u);
	ble_cmac_add_rev(&c, (const uint8_t *)kb, 32u);
	ble_cmac_add(&c, pdu, 1u);
	ble_cmac_end(&c);
	memcpy(secret, c.x, 16u);
}

static void ec_run(void)
{
	bool more;

	ble_p256_start(&ec);
	steps = 0u;
	step_max = 0u;
	do {
		uint32_t t = SysTick->CNT;

		more = ble_p256_step(&ec);
		t = SysTick->CNT - t;
		step_max = t > step_max ? t : step_max;
		steps++;
		R8_WDOG_COUNT = 0u;
	} while (more);
}

static void ec_step(void)
{
	(void)ble_p256_step(&ec);
}

#ifdef ENC_P256M
static void m_keygen(void)
{
	(void)p256_gen_keypair(m_priv, m_pub);
}

static void m_ecdh(void)
{
	(void)p256_ecdh_shared_secret(m_secret, m_priv, m_pub);
}

int psa_generate_random(uint8_t *out, size_t n)
{
	for (size_t i = 0u; i < n; i++) {
		out[i] = ((const uint8_t *)ka)[(31u - i) & 31u];
	}
	return 0;
}

void mbedtls_platform_zeroize(void *p, size_t n)
{
	radiant_sec_wipe(p, n);
}
#endif

/* ── The measure ──────────────────────────────────────────────────────── */

#define PAINT 0x3C3C3C3Cu
#define WORDS 700u

/* p256-m runs longer than the watchdog allows: its reset is off for the time. */
static void __attribute__((noinline)) measure(const char *name, void (*f)(void))
{
	uint32_t *sp;
	uint32_t t, best = UINT32_MAX, worst = 0u, used, irq;
	uint8_t runs = f == ec_run ? 1u : 5u;

#ifdef ENC_P256M
	if (f == m_keygen || f == m_ecdh) {
		runs = 1u;
	}
#endif
	irq = __risc_v_disable_irq();
	sys_safe_access_enable();
	R8_RST_WDOG_CTRL &= (uint8_t)~RB_WDOG_RST_EN;
	sys_safe_access_disable();
	__asm volatile("mv %0, sp" : "=r"(sp));
	for (uint32_t i = 4u; i < WORDS; i++) {
		((volatile uint32_t *)sp)[-(int32_t)i] = PAINT;
	}
	for (uint8_t i = 0u; i < runs; i++) {
		t = SysTick->CNT;
		f();
		t = SysTick->CNT - t;
		best = t < best ? t : best;
		worst = t > worst ? t : worst;
	}
	for (used = WORDS - 1u; used > 4u && sp[-(int32_t)used] == PAINT; used--) {
	}
	R8_WDOG_COUNT = 0u;
	sys_safe_access_enable();
	R8_RST_WDOG_CTRL |= RB_WDOG_RST_EN;
	sys_safe_access_disable();
	__risc_v_enable_irq(irq);
	ch572_printf("%s: %u to %u us, stack %u B\r\n", name, (unsigned int)(best / 100u),
		     (unsigned int)(worst / 100u), (unsigned int)(used * 4u));
}

static void drain(void)
{
	for (uint8_t i = 0u; i < 30u; i++) {
		ch572_wait_us(1000u);
		ch572_board_poll();
	}
}

#define MEASURE(f)                                                                                 \
	do {                                                                                       \
		measure(#f, f);                                                                    \
		drain();                                                                           \
	} while (0)

static void ec_print(const char *what, uint32_t t)
{
	ch572_printf("%s: %u steps, %u ms, longest step %u us, x %08x..%08x bad %u\r\n", what,
		     (unsigned int)steps, (unsigned int)(t / 100000u), (unsigned int)(step_max / 100u),
		     (unsigned int)ec.r[0][7], (unsigned int)ec.r[0][0], ec.bad);
	drain();
}

static void times(void)
{
	uint32_t t;

	MEASURE(nothing);
	MEASURE(one_block);
	MEASURE(repo_expand);
	MEASURE(repo_block);
	MEASURE(seal);
	MEASURE(open_it);
	MEASURE(seal_9);
	MEASURE(cmac_65);
	memcpy(ec.k, ka, 32u);
	ble_p256_generator(&ec);
	ble_p256_start(&ec);
	MEASURE(ec_step);
	/* The same number of steps, whatever the key; and the cycles? */
	for (uint8_t i = 0u; i < 4u; i++) {
		memcpy(ec.k, (i & 1u) != 0u ? kb : ka, 32u);
		if (i == 2u) {
			memset(ec.k, 0, 32u);
			ec.k[0] = 2u;
		} else if (i == 3u) {
			memset(ec.k, 0xFF, 28u);
			ec.k[7] = 0x7FFFFFFFu;
		}
		ble_p256_generator(&ec);
		{
			uint32_t irq = __risc_v_disable_irq();

			t = SysTick->CNT;
			ec_run();
			t = SysTick->CNT - t;
			__risc_v_enable_irq(irq);
		}
		ch572_printf("key %u: %u cycles\r\n", i, (unsigned int)t);
		ec_print("base mult", t);
	}
	ble_p256_generator(&ec);
	MEASURE(ec_run);
#ifdef ENC_P256M
	MEASURE(m_keygen);
	MEASURE(m_ecdh);
#endif
}

/* ── Known answers ────────────────────────────────────────────────────── */

static void check(const char *name, const void *got, const void *want, uint32_t n)
{
	const uint8_t *g = got;

	ch572_printf("%s: %s", name, memcmp(got, want, n) == 0 ? "ok" : "WRONG");
	if (memcmp(got, want, n) != 0) {
		for (uint32_t i = 0u; i < n; i++) {
			ch572_printf(" %02x", g[i]);
		}
	}
	ch572_printf("\r\n");
	drain();
}

static void answers(void)
{
	static const uint8_t aes_in[16] = {0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d,
					   0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34};
	static const uint8_t aes_out[16] = {0x39, 0x25, 0x84, 0x1d, 0x02, 0xdc, 0x09, 0xfb,
					    0xdc, 0x11, 0x85, 0x97, 0x19, 0x6a, 0x0b, 0x32};
	/* Core, Vol 6, Part C, 1: LTK and SKD give SK; the two LL_START_ENC_RSP. */
	static const uint8_t ltk[16] = {0x4C, 0x68, 0x38, 0x41, 0x39, 0xF5, 0x74, 0xD8,
					0x36, 0xBC, 0xF3, 0x4E, 0x9D, 0xFB, 0x01, 0xBF};
	static const uint8_t skd[16] = {0x02, 0x13, 0x24, 0x35, 0x46, 0x57, 0x68, 0x79,
					0xAC, 0xBD, 0xCE, 0xDF, 0xE0, 0xF1, 0x02, 0x13};
	static const uint8_t sk[16] = {0x99, 0xAD, 0x1B, 0x52, 0x26, 0xA3, 0x7E, 0x3E,
				       0x05, 0x8E, 0x3B, 0x8E, 0x27, 0xC2, 0xC6, 0x66};
	static const uint8_t iv[8] = {0x24, 0xAB, 0xDC, 0xBA, 0xBE, 0xBA, 0xAF, 0xDE};
	static const uint8_t rsp1[7] = {0x0F, 0x05, 0x9F, 0xCD, 0xA7, 0xF4, 0x48};
	static const uint8_t rsp2[7] = {0x07, 0x05, 0xA3, 0x4C, 0x13, 0xA4, 0x15};
	static const uint8_t f4_x[16] = {0xd5, 0xcb, 0x84, 0x54, 0xd1, 0x77, 0x73, 0x3e,
					 0xff, 0xff, 0xb2, 0xec, 0x71, 0x2b, 0xae, 0xab};
	static const uint8_t f4_out[16] = {0xf2, 0xc9, 0x16, 0xf1, 0x07, 0xa9, 0xbd, 0x1c,
					   0xf1, 0xed, 0xa1, 0xbe, 0xa9, 0x74, 0x87, 0x2d};
	struct ble_cmac c;
	uint8_t b[16];
	bool good;

	memcpy(b, aes_in, 16u);
	ble_aes(aes_key, b);
	check("aes", b, aes_out, 16u);
	ble_cmac_begin(&c, aes_key);
	ble_cmac_add(&c, msg, 40u);
	ble_cmac_end(&c);
	check("cmac", c.x, cmac_40, 16u);
	ble_cmac_begin(&c, f4_x);
	ble_cmac_add_rev(&c, (const uint8_t *)ax, 32u);
	ble_cmac_add_rev(&c, (const uint8_t *)kb, 32u);
	b[0] = 0u;
	ble_cmac_add(&c, b, 1u);
	ble_cmac_end(&c);
	check("f4", c.x, f4_out, 16u);
	memcpy(b, skd, 16u);
	ble_aes(ltk, b);
	check("session key", b, sk, 16u);
	memcpy(link_key.key, sk, 16u);
	memcpy(link_key.iv, iv, 8u);
	memcpy(pdu, "\x0F\x01\x06", 3u);
	ble_ccm_seal(&link_key, 0u, true, pdu);
	check("ccm from central", pdu, rsp1, 7u);
	memcpy(pdu, "\x07\x01\x06", 3u);
	ble_ccm_seal(&link_key, 0u, false, pdu);
	check("ccm to central", pdu, rsp2, 7u);
	good = ble_ccm_open(&link_key, 0u, false, pdu);
	check("opened", pdu, "\x07\x01\x06", 3u);
	pdu[1] = 5u;
	memcpy(pdu, rsp2, 7u);
	pdu[4] ^= 1u;
	ch572_printf("good %u, one bit wrong %u\r\n", good,
		     ble_ccm_open(&link_key, 0u, false, pdu));

	memcpy(ec.k, ka, 32u);
	ble_p256_generator(&ec);
	ec_run();
	check("a's public x", ec.r[0], ax, 32u);
	memcpy(pub, ec.r[0], 64u);
	memcpy(ec.k, kb, 32u);
	ble_p256_generator(&ec);
	ec_run();
	/* a's key with b's public point, and the other way round */
	memcpy(ec.r[BLE_P256_X], ec.r[0], 64u);
	memcpy(ec.k, ka, 32u);
	ec_run();
	memcpy(secret, ec.r[0], 32u);
	memcpy(ec.r[BLE_P256_X], pub, 64u);
	memcpy(ec.k, kb, 32u);
	ec_run();
	check("both secrets", ec.r[0], secret, 32u);
	check("secret", secret, dh, 32u);
	memcpy(ec.r[BLE_P256_X], pub, 64u);
	ec.r[BLE_P256_X][0] ^= 1u;
	ec_run();
	ch572_printf("a point beside the curve: bad %u after %u steps\r\n", ec.bad,
		     (unsigned int)steps);
	drain();
}

/* ── The noise source (ch572_noise.c), raw ────────────────────────────── */

#define FRAME 60u /* samples, behind two bytes that count */
#define FRAMES 16700u

static uint8_t first[7000]; /* right after the start, before USB says anything */

/* Interrupts off: USB's would disturb it, and that must not count as noise. Its
 * traffic still does (docs/ch572-ble-encryption.md): p's samples have none. */
static bool noise(uint8_t *out, uint32_t n)
{
	bool ok = true;

	while (n != 0u && ok) {
		uint8_t k = n < 20u ? (uint8_t)n : 20u;
		uint32_t irq = __risc_v_disable_irq();

		ok = ble_chip_noise(out, k);
		__risc_v_enable_irq(irq);
		out += k;
		n -= k;
		ch572_board_poll();
	}
	return ok;
}

static void put(const uint8_t *p, uint32_t n)
{
	while (n-- != 0u) {
		ch572_usb_putc((char)*p++);
	}
}

static void stream(void)
{
	uint8_t f[2u + FRAME];

	for (uint32_t i = 0u; i < FRAMES; i++) {
		f[0] = (uint8_t)i;
		f[1] = (uint8_t)(i >> 8);
		if (!noise(&f[2], FRAME)) {
			ch572_printf("the source has stopped");
			return;
		}
		put(f, sizeof(f));
	}
}

static void restarted(void)
{
	for (uint32_t i = 0u; i < sizeof(first); i += 50u) {
		put(&first[i], 50u);
		for (uint8_t j = 0u; j < 3u; j++) {
			ch572_wait_us(1000u);
			ch572_board_poll();
		}
	}
}

int main(void)
{
	ch572_board_init();
	(void)noise(first, sizeof(first));
	for (;;) {
		int c = ch572_getc();

		ch572_board_poll();
		if (c == 'k') {
			answers();
		} else if (c == 't') {
			times();
		} else if (c == 'n') {
			stream();
		} else if (c == 'p') {
			restarted();
		} else if (c == 'r') {
			ch572_reset();
		} else if (c == 's') { /* flash.py asks */
			ch572_printf("ch572 enc bench: up %u ms, stack never used %u B\r\n",
				     (unsigned int)ch572_uptime_ms(),
				     (unsigned int)ch572_stack_unused());
		}
	}
}
