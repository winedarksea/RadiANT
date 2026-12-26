/* SPDX-License-Identifier: Apache-2.0 */
/* ble_smp.c - see ble_smp.h. Section numbers: Bluetooth Core, Vol 3, Part H. */

#include <stddef.h>
#include <string.h>

#include "ble_conn.h"
#include "ble_crypto.h"
#include "ble_smp.h"

enum {
	REQUEST = 0x01,
	RESPONSE = 0x02,
	CONFIRM = 0x03,
	RANDOM = 0x04,
	FAILED = 0x05,
	PUBLIC_KEY = 0x0C,
	DHKEY_CHECK = 0x0D,
};
enum { E_AUTH = 0x03, E_UNSUPPORTED = 0x05, E_KEY_SIZE = 0x06, E_UNSPECIFIED = 0x08, E_DHKEY = 0x0B };

#define IO_NONE 3u           /* no display, no keys: Just Works */
#define AUTH 0x09u           /* bonding, Secure Connections */
#define NOISE 512u           /* readings for a seed: four times what is needed */
#define QUIET_CMAC_US 3500u
#define QUIET_EC_US 1500u    /* EC_STEPS of 0.2 ms, and the loop */
#define EC_STEPS 4u
#define QUIET_SAVE_US 3000u

enum step {
	WAIT_KEY,    /* the central's public key */
	SEED,        /* our random numbers */
	KEYGEN,
	SEND_KEY,
	SEND_CONFIRM,
	WAIT_RANDOM,
	SEND_RANDOM,
	SECRET,      /* the shared x */
	F5_T, F5_MAC, F5_LTK,
	WAIT_CHECK,
	CHECK,
	SEND_CHECK,
	SAVE,
	DONE,
};

struct pairing {
	/* Down to mackey: in the end, ble_chip_bond_save()'s room. */
	struct ble_p256 ec;
	uint8_t key[65];     /* a public key with its opcode: theirs, */
	uint8_t have;        /* and how much of it is here, or sent of ours */
	uint8_t io_a[3];     /* IO, OOB, AuthReq as the central sent them */
	uint8_t na[16], nb[16]; /* lowest byte first */
	uint8_t check[16];
	uint8_t mackey[16];     /* highest first, and so is ltk */
	uint8_t ltk[16];
	uint8_t step;
	uint8_t seed[16];
	uint16_t noise;
	bool ready;     /* the confirm value is in check */
	bool got_check; /* theirs is */
};
_Static_assert(sizeof(struct pairing) <= BLE_SMP_POOL, "too large for the pool");
_Static_assert(offsetof(struct pairing, ltk) >= BLE_SMP_ROOM, "no room to store a bond");

struct ble_smp_addr ble_smp_central, ble_smp_own;

static struct pairing *p;
static uint8_t fail; /* a reason to send */

static void end(uint8_t why)
{
	if (p != NULL) {
		volatile uint8_t *v = (volatile uint8_t *)p;

		for (uint16_t i = 0u; i < sizeof(*p); i++) {
			v[i] = 0u;
		}
		(void)ble_chip_pool(false);
		p = NULL;
	}
	fail = why;
}

void ble_smp_closed(void)
{
	end(0u);
}

const uint8_t *ble_smp_ltk(void)
{
	return p != NULL && p->step >= SEND_CHECK ? p->ltk : ble_chip_bond();
}

static void begin(const uint8_t *req)
{
	end(0u);
	if ((req[3] & 0x08u) == 0u) {
		fail = E_AUTH;
	} else if (req[4] != 16u) {
		fail = E_KEY_SIZE;
	} else {
		p = ble_chip_pool(true);
		if (p == NULL) {
			fail = E_UNSPECIFIED;
			return;
		}
		memset(p, 0, sizeof(*p));
		memcpy(p->io_a, &req[1], 3u);
		p->step = WAIT_KEY;
	}
}

void ble_smp_rx(const uint8_t *d, uint8_t len, bool first)
{
	if (first && d[0] == REQUEST && len == 7u) {
		begin(d);
	} else if (p == NULL) {
		fail = first && d[0] != FAILED ? E_UNSPECIFIED : 0u;
	} else if (p->step == WAIT_KEY && (first ? d[0] == PUBLIC_KEY : p->have != 0u) &&
		   (first ? 0u : p->have) + len <= 65u) {
		if (first) {
			p->have = 0u;
		}
		memcpy(&p->key[p->have], d, len);
		p->have += len;
		if (p->have == 65u) {
			p->step = SEED;
		}
	} else if (first && len == 17u && d[0] == RANDOM && p->step == WAIT_RANDOM) {
		memcpy(p->na, &d[1], 16u);
		p->step = SEND_RANDOM;
	} else if (first && len == 17u && d[0] == DHKEY_CHECK && p->step >= SECRET &&
		   p->step <= WAIT_CHECK) {
		memcpy(p->check, &d[1], 16u);
		p->got_check = true;
	} else {
		end(first && d[0] == FAILED ? 0u : E_UNSPECIFIED);
	}
}

/* ── What goes out ────────────────────────────────────────────────────── */

uint8_t ble_smp_outgoing(uint8_t *out, bool *start)
{
	uint8_t n = 0u;

	*start = true;
	if (fail != 0u) {
		out[4] = FAILED;
		out[5] = fail;
		fail = 0u;
		n = 2u;
	} else if (p == NULL) {
		return 0u;
	} else if (p->step == WAIT_KEY && p->noise == 0u) {
		out[4] = RESPONSE;
		out[5] = IO_NONE;
		out[6] = 0u;
		out[7] = AUTH;
		out[8] = 16u;
		out[9] = 0u;
		out[10] = 0u;
		p->noise = 1u; /* once */
		n = 7u;
	} else if (p->step == SEND_KEY) {
		/* 65 bytes in three packets; ours are in ec.r[0] and [1]. */
		*start = p->have == 0u;
		if (*start) {
			out[0] = 65u;
			out[1] = 0u;
			out[2] = 6u;
			out[3] = 0u;
			out[4] = PUBLIC_KEY;
			memcpy(&out[5], p->ec.r[0], 22u);
			p->have = 22u;
			return 27u;
		}
		n = 64u - p->have < 27u ? 64u - p->have : 27u;
		memcpy(out, (const uint8_t *)p->ec.r[0] + p->have, n);
		p->have += n;
		if (p->have == 64u) {
			p->step = SEND_CONFIRM;
		}
		return n;
	} else if (p->step == SEND_CONFIRM && p->ready) {
		out[4] = CONFIRM;
		memcpy(&out[5], p->check, 16u);
		p->step = WAIT_RANDOM;
		n = 17u;
	} else if (p->step == SEND_RANDOM) {
		out[4] = RANDOM;
		memcpy(&out[5], p->nb, 16u);
		/* Their point, for the shared secret; k is still in ec. */
		memcpy(p->ec.r[BLE_P256_X], &p->key[1], 64u);
		ble_p256_start(&p->ec);
		p->step = SECRET;
		n = 17u;
	} else if (p->step == SEND_CHECK) {
		out[4] = DHKEY_CHECK;
		memcpy(&out[5], p->check, 16u);
		p->step = SAVE;
		n = 17u;
	}
	if (n == 0u) {
		return 0u;
	}
	out[0] = n;
	out[1] = 0u;
	out[2] = 6u;
	out[3] = 0u;
	return 4u + n;
}

/* ── The calculation ──────────────────────────────────────────────────── */

static void reversed(uint8_t *to, const uint8_t *from)
{
	for (uint8_t i = 0u; i < 16u; i++) {
		to[i] = from[15u - i];
	}
}

/* Four seeds in: a public value and a counter, out: 16 random bytes. */
static void draw(uint8_t *to, uint8_t which)
{
	memset(to, which, 16u);
	ble_aes(p->seed, to);
}

static void seed(void)
{
	for (uint8_t i = 0u; i < 8u; i++) {
		uint32_t v = ble_chip_noise();

		p->seed[p->noise & 15u] ^= (uint8_t)(v ^ (v >> 8));
		if ((++p->noise & 15u) == 0u) {
			/* Any 16 bytes as the key will do: it is a mixer. */
			ble_aes(&p->key[1], p->seed);
		}
	}
	if (p->noise < NOISE) {
		return;
	}
	draw((uint8_t *)p->ec.k, 1u);
	draw((uint8_t *)&p->ec.k[4], 2u);
	draw(p->nb, 3u);
	if (!ble_p256_k_ok(p->ec.k)) {
		p->noise = 1u;
		return;
	}
	ble_p256_generator(&p->ec);
	ble_p256_start(&p->ec);
	p->step = KEYGEN;
}

/* f4 (2.2.6): Cb = CMAC with Nb over both x. */
static void confirm(void)
{
	static const uint8_t zero;
	struct ble_cmac c;
	uint8_t key[16];

	reversed(key, p->nb);
	ble_cmac_begin(&c, key);
	ble_cmac_add_rev(&c, (const uint8_t *)p->ec.r[0], 32u);
	ble_cmac_add_rev(&c, &p->key[1], 32u);
	ble_cmac_add(&c, &zero, 1u);
	ble_cmac_end(&c);
	reversed(p->check, c.x);
}

/* f5 (2.2.7), its two outputs. */
static void f5(uint8_t counter, uint8_t *to)
{
	static const uint8_t id[4] = {0x62, 0x74, 0x6C, 0x65};
	static const uint8_t bits[2] = {0x01, 0x00};
	struct ble_cmac c;

	ble_cmac_begin(&c, p->seed);
	ble_cmac_add(&c, &counter, 1u);
	ble_cmac_add(&c, id, 4u);
	ble_cmac_add_rev(&c, p->na, 16u);
	ble_cmac_add_rev(&c, p->nb, 16u);
	ble_cmac_add_rev(&c, ble_smp_central.v, 7u);
	ble_cmac_add_rev(&c, ble_smp_own.v, 7u);
	ble_cmac_add(&c, bits, 2u);
	ble_cmac_end(&c);
	memcpy(to, c.x, 16u);
}

/* f6 (2.2.8), lowest byte first. */
static void f6(const uint8_t *n1, const uint8_t *n2, const uint8_t io[3],
	       const struct ble_smp_addr *a1, const struct ble_smp_addr *a2, uint8_t *to)
{
	static const uint8_t r[16];
	struct ble_cmac c;

	ble_cmac_begin(&c, p->mackey);
	ble_cmac_add_rev(&c, n1, 16u);
	ble_cmac_add_rev(&c, n2, 16u);
	ble_cmac_add(&c, r, 16u);
	ble_cmac_add_rev(&c, io, 3u);
	ble_cmac_add_rev(&c, a1->v, 7u);
	ble_cmac_add_rev(&c, a2->v, 7u);
	ble_cmac_end(&c);
	reversed(to, c.x);
}

static void ec_steps(void)
{
	for (uint8_t i = 0u; i < EC_STEPS; i++) {
		if (ble_p256_step(&p->ec)) {
			continue;
		}
		if (p->ec.bad) {
			end(E_DHKEY);
		} else if (p->step == SECRET) {
			p->step = F5_T;
		} else if (memcmp(p->ec.r[0], &p->key[1], 32u) == 0) {
			end(E_UNSPECIFIED); /* our own key sent back */
		} else {
			p->have = 0u;
			p->step = SEND_KEY;
		}
		return;
	}
}

static void cmac_step(void)
{
	static const uint8_t salt[16] = {0x6C, 0x88, 0x83, 0x91, 0xAA, 0xF5, 0xA5, 0x38,
					 0x60, 0x37, 0x0B, 0xDB, 0x5A, 0x60, 0x83, 0xBE};
	static const uint8_t io_b[3] = {IO_NONE, 0u, AUTH};
	struct ble_cmac c;
	uint8_t want[16], bad = 0u;

	switch (p->step) {
	case SEND_CONFIRM:
		confirm();
		p->ready = true;
		break;
	case F5_T:
		ble_cmac_begin(&c, salt);
		ble_cmac_add_rev(&c, (const uint8_t *)p->ec.r[0], 32u);
		ble_cmac_end(&c);
		memcpy(p->seed, c.x, 16u);
		p->step = F5_MAC;
		break;
	case F5_MAC:
		f5(0u, p->mackey);
		p->step = F5_LTK;
		break;
	case F5_LTK:
		f5(1u, p->ltk);
		p->step = WAIT_CHECK;
		break;
	case WAIT_CHECK:
		f6(p->na, p->nb, p->io_a, &ble_smp_central, &ble_smp_own, want);
		for (uint8_t i = 0u; i < 16u; i++) {
			bad |= want[i] ^ p->check[i];
		}
		if (bad != 0u) {
			end(E_DHKEY);
			break;
		}
		p->step = CHECK;
		break;
	default: /* CHECK */
		f6(p->nb, p->na, io_b, &ble_smp_own, &ble_smp_central, p->check);
		p->step = SEND_CHECK;
		break;
	}
}

void ble_smp_work(void)
{
	uint32_t quiet;

	if (p == NULL) {
		return;
	}
	quiet = ble_chip_quiet_us();
	switch (p->step) {
	case SEED:
		if (quiet >= QUIET_EC_US) {
			seed();
		}
		break;
	case KEYGEN:
	case SECRET:
		if (quiet >= QUIET_EC_US) {
			ec_steps();
		}
		break;
	case SEND_CONFIRM:
		if (!p->ready && quiet >= QUIET_CMAC_US) {
			cmac_step();
		}
		break;
	case WAIT_CHECK:
		if (!p->got_check) {
			break;
		}
		/* fall through */
	case F5_T:
	case F5_MAC:
	case F5_LTK:
	case CHECK:
		if (quiet >= QUIET_CMAC_US) {
			cmac_step();
		}
		break;
	case SAVE:
		if (quiet >= QUIET_SAVE_US) {
			(void)ble_chip_bond_save(p->ltk, (uint32_t *)(void *)p);
			p->step = DONE;
		}
		break;
	case DONE:
		if (ble_conn_encrypted()) {
			end(0u);
		}
		break;
	default:
		break;
	}
}
