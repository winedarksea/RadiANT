/* SPDX-License-Identifier: Apache-2.0 */
/* ble_smp.c - see ble_smp.h. Section numbers: Bluetooth Core, Vol 3, Part H. */

#include <stddef.h>
#include <string.h>

#include "ble_crypto.h"
#include "ble_pair.h"
#include "ble_rand.h"
#include "ble_smp.h"

enum {
	REQUEST = 0x01,
	RESPONSE = 0x02,
	CONFIRM = 0x03,
	RANDOM = 0x04,
	FAILED = 0x05,
	IDENTITY_KEY = 0x08,
	IDENTITY_ADDRESS = 0x09,
	PUBLIC_KEY = 0x0C,
	DHKEY_CHECK = 0x0D,
};
/* Reasons (3.5.5) */
enum {
	E_OOB = 0x02,
	E_AUTH = 0x03,
	E_NO_PAIRING = 0x05,
	E_KEY_SIZE = 0x06,
	E_UNSPECIFIED = 0x08,
	E_INVALID = 0x0A,
	E_DHKEY = 0x0B,
};

#define IO_NONE 3u    /* no display, no keys: Just Works */
#define AUTH_BOND 1u  /* of the two bits for it */
#define AUTH_SC 0x08u /* Secure Connections */
#define DIST_ID 0x02u

/* What each step may take, with the loop round it. */
#define QUIET_NOISE_US 2500u
#define QUIET_CMAC_US 3500u
#define QUIET_EC_US 1500u /* EC_STEPS of 0.2 ms */
#define EC_STEPS 4u
#define QUIET_AES_US 1500u
#define QUIET_SAVE_US 3000u

/* In this order, and none can be left out but the last three. */
enum step {
	SEND_RESPONSE,
	WAIT_KEY,    /* the central's public key */
	NOISE,       /* our random numbers */
	DRAW,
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
	WAIT_ENCRYPTION, /* with the new key */
	WAIT_IRK,
	WAIT_ID,
	SAVE,
};

struct pairing {
	/* Down to mackey: in the end, ble_chip_bond_save()'s room. */
	union {
		struct ble_p256 ec;
		struct ble_rand_in noise;
		uint8_t t[16]; /* f5's key, when ec has given its result */
	} u;
	uint8_t key[65];     /* a public key with its opcode: theirs, */
	uint8_t have;        /* and how much of it is here, or sent of ours */
	uint8_t io_a[3];     /* IO, OOB, AuthReq as the central sent them */
	uint8_t io_b[3];     /* ours */
	uint8_t na[16], nb[16]; /* lowest byte first */
	uint8_t check[16];
	uint8_t mackey[16];     /* highest first */
	struct ble_bond bond;
	uint32_t since;   /* the last message, */
	bool fresh;       /* or there has been one since then */
	uint8_t step;
	bool ready;       /* the confirm value is in check */
	bool got_check;   /* theirs is */
	bool id_due;      /* the central will send its identity */
};
_Static_assert(sizeof(struct pairing) <= BLE_SMP_POOL, "too large for the pool");
_Static_assert(offsetof(struct pairing, bond) >= BLE_SMP_ROOM, "no room to store a bond");

struct ble_smp_addr ble_smp_central, ble_smp_own;

static struct pairing *p;
static uint8_t fail;  /* a reason to send */
static bool dead;     /* timed out: no pairing before the next connection (3.4) */
static uint8_t looked; /* so many bonds compared with the client */
static const struct ble_bond *known;

static void end(uint8_t why)
{
	if (p != NULL) {
		ble_wipe(p, sizeof(*p));
		(void)ble_chip_pool(false);
		p = NULL;
	}
	fail = why;
}

/* The client has paired. */
static void done(void)
{
#ifdef BLE_PAIR_BUTTON
	ble_pair_done();
#endif
	end(0u);
}

void ble_smp_closed(void)
{
	end(0u);
	dead = false;
	looked = 0u;
	known = NULL;
}

void ble_smp_forgotten(void)
{
	known = NULL;
}

#ifdef BLE_PAIR_BUTTON
bool ble_smp_pairing(void)
{
	return p != NULL;
}
#endif

void ble_smp_tick(uint32_t now_ms)
{
	if (p == NULL) {
		return;
	}
	if (p->fresh) {
		p->fresh = false;
		p->since = now_ms;
	} else if (now_ms - p->since > BLE_SMP_TIMEOUT_MS) {
		end(0u);
		dead = true;
	}
}

/* ── Which client this is ─────────────────────────────────────────────── */

static bool zero(const uint8_t *v, uint8_t n)
{
	uint8_t any = 0u;

	while (n-- != 0u) {
		any |= v[n];
	}
	return any == 0u;
}

/* A random address with these top bits: 1 resolvable, 3 static. */
static bool random_kind(const struct ble_smp_addr *a, uint8_t top)
{
	return a->v[6] != 0u && (a->v[5] >> 6) == top;
}

bool ble_smp_ready(void)
{
	return looked == BLE_BONDS;
}

static void look(void)
{
	const struct ble_bond *b = ble_chip_bond(looked++);
	uint8_t hash[3];

	if (b == NULL) {
		return;
	}
	if (memcmp(&b->id, &ble_smp_central, sizeof(b->id)) == 0) {
		known = b;
	} else if (random_kind(&ble_smp_central, 1u) && !zero(b->irk, 16u)) {
		ble_ah(b->irk, &ble_smp_central.v[3], hash);
		if (memcmp(hash, ble_smp_central.v, 3u) == 0) {
			known = b;
		}
	}
	if (known != NULL) {
		looked = BLE_BONDS;
	}
}

const uint8_t *ble_smp_ltk(void)
{
	if (p != NULL) {
		return p->step == WAIT_ENCRYPTION ? p->bond.ltk : NULL;
	}
	return known != NULL ? known->ltk : NULL;
}

/* A place with no bond in it, or BLE_BONDS. */
static uint8_t free_place(void)
{
	uint8_t i = 0u;

	while (i < BLE_BONDS && ble_chip_bond(i) != NULL) {
		i++;
	}
	return i;
}

/* ── What comes in ────────────────────────────────────────────────────── */

/* 0, or why not. */
static uint8_t begin(const uint8_t *req)
{
	bool id = (req[5] & DIST_ID) != 0u;
	/* To know a client again takes an address that stays, or its IRK. */
	bool bond = (req[3] & 3u) == AUTH_BOND &&
		    (id || ble_smp_central.v[6] == 0u || random_kind(&ble_smp_central, 3u));

#ifdef BLE_PAIR_BUTTON
	if (!ble_pair_open()) {
		return E_NO_PAIRING;
	}
#endif
	if ((req[3] & AUTH_SC) == 0u) {
		return E_AUTH;
	}
	if (req[2] != 0u) {
		return E_OOB; /* it cannot have any from us */
	}
	if (req[4] != 16u) {
		return E_KEY_SIZE;
	}
	if (bond && (!ble_chip_bond_room() ||
		     (known == NULL ? free_place() == BLE_BONDS
				    : !id || zero(known->irk, 16u)))) {
		return E_NO_PAIRING; /* before 5 s of work */
	}
	p = ble_rand_ok() ? ble_chip_pool(true) : NULL;
	if (p == NULL) {
		return E_UNSPECIFIED;
	}
	memset(p, 0, sizeof(*p));
	memcpy(p->io_a, &req[1], 3u);
	p->io_b[0] = IO_NONE;
	p->io_b[2] = AUTH_SC | (bond ? AUTH_BOND : 0u);
	p->id_due = bond && id;
	p->bond.id = ble_smp_central; /* unless it tells another */
	p->fresh = true;
	p->step = SEND_RESPONSE;
	return 0u;
}

static bool take(const uint8_t *d, uint8_t len, uint8_t whole)
{
	if (d[0] != PUBLIC_KEY && whole != len) {
		return false; /* it says that more follows */
	}
	switch (d[0]) {
	case PUBLIC_KEY:
		if (p->step != WAIT_KEY || p->have != 0u || whole != 65u) {
			return false;
		}
		memcpy(p->key, d, len);
		p->have = len;
		return true;
	case RANDOM:
		if (p->step != WAIT_RANDOM || len != 17u) {
			return false;
		}
		memcpy(p->na, &d[1], 16u);
		p->step = SEND_RANDOM;
		return true;
	case DHKEY_CHECK:
		if (p->step < SECRET || p->step > WAIT_CHECK || p->got_check || len != 17u) {
			return false;
		}
		memcpy(p->check, &d[1], 16u);
		p->got_check = true;
		return true;
	case IDENTITY_KEY:
		if (p->step != WAIT_IRK || len != 17u) {
			return false;
		}
		memcpy(p->bond.irk, &d[1], 16u);
		p->step = WAIT_ID;
		return true;
	case IDENTITY_ADDRESS:
		if (p->step != WAIT_ID || len != 8u || d[1] > 1u) {
			return false;
		}
		memcpy(p->bond.id.v, &d[2], 6u);
		p->bond.id.v[6] = d[1];
		if (d[1] != 0u && !random_kind(&p->bond.id, 3u)) {
			return false;
		}
		p->step = SAVE;
		return true;
	default:
		return false;
	}
}

void ble_smp_rx(const uint8_t *d, uint8_t len, uint8_t whole)
{
	if (dead || len == 0u) {
		return;
	}
	if (whole == 0u) {
		/* The rest of a public key, and of nothing else. */
		if (p == NULL) {
			return;
		}
		if (p->step != WAIT_KEY || p->have == 0u || p->have + len > 65u) {
			end(E_INVALID);
			return;
		}
		memcpy(&p->key[p->have], d, len);
		p->have += len;
	} else if (d[0] == FAILED) {
		end(0u);
		return;
	} else if (p == NULL) {
		fail = d[0] == REQUEST && whole == 7u ? begin(d) : E_UNSPECIFIED;
		return;
	} else if (!take(d, len, whole)) {
		/* Out of turn, twice, or the wrong length: a request too. */
		end(E_UNSPECIFIED);
		return;
	}
	p->fresh = true;
	if (p->step == WAIT_KEY && p->have == 65u) {
		p->step = NOISE;
		ble_rand_open(&p->u.noise);
	}
}

void ble_smp_encrypted(void)
{
	if (p == NULL || p->step != WAIT_ENCRYPTION) {
		return;
	}
	p->fresh = true;
	if (p->id_due) {
		p->step = WAIT_IRK;
	} else if ((p->io_b[2] & AUTH_BOND) != 0u) {
		p->step = SAVE;
	} else {
		done();
	}
}

/* ── What goes out ────────────────────────────────────────────────────── */

bool ble_smp_sending(void)
{
	return p != NULL && p->step == SEND_KEY && p->have != 0u;
}

uint8_t ble_smp_outgoing(uint8_t *out, bool *start)
{
	uint8_t n = 17u; /* most have an opcode and 16 bytes */

	*start = true;
	if (fail != 0u) {
		out[4] = FAILED;
		out[5] = fail;
		fail = 0u;
		n = 2u;
	} else if (p == NULL) {
		return 0u;
	} else if (p->step == SEND_RESPONSE) {
		out[4] = RESPONSE;
		memcpy(&out[5], p->io_b, 3u);
		out[8] = 16u;
		out[9] = p->id_due ? DIST_ID : 0u;
		out[10] = 0u;
		p->step = WAIT_KEY;
		n = 7u;
	} else if (p->step == SEND_KEY) {
		/* 65 bytes in three packets; ours are in ec.r[0] and [1]. */
		*start = p->have == 0u;
		if (*start) {
			out[4] = PUBLIC_KEY;
			memcpy(&out[5], p->u.ec.r[0], 22u);
			p->have = 22u;
			n = 65u;
		} else {
			n = 64u - p->have < 27u ? 64u - p->have : 27u;
			memcpy(out, (const uint8_t *)p->u.ec.r[0] + p->have, n);
			p->have += n;
			if (p->have == 64u) {
				p->step = SEND_CONFIRM;
			}
			return n;
		}
	} else if (p->step == SEND_CONFIRM && p->ready) {
		out[4] = CONFIRM;
		memcpy(&out[5], p->check, 16u);
		p->step = WAIT_RANDOM;
	} else if (p->step == SEND_RANDOM) {
		out[4] = RANDOM;
		memcpy(&out[5], p->nb, 16u);
		/* Their point, for the shared secret; k is still in ec. */
		memcpy(p->u.ec.r[BLE_P256_X], &p->key[1], 64u);
		ble_p256_start(&p->u.ec);
		p->step = SECRET;
	} else if (p->step == SEND_CHECK) {
		out[4] = DHKEY_CHECK;
		memcpy(&out[5], p->check, 16u);
		p->step = WAIT_ENCRYPTION;
	} else {
		return 0u;
	}
	if (p != NULL) {
		p->fresh = true;
	}
	out[0] = n;
	out[1] = 0u;
	out[2] = 6u;
	out[3] = 0u;
	return n == 65u ? 27u : 4u + n;
}

/* ── The calculation ──────────────────────────────────────────────────── */

static void draw(void)
{
	/* k stays free of everything that is sent: another block of the
	 * generator, whose state has moved on. */
	if (!ble_rand((uint8_t *)p->u.ec.k, 2u) || !ble_rand(p->nb, 1u)) {
		end(E_UNSPECIFIED);
		return;
	}
	if (!ble_p256_k_ok(p->u.ec.k)) {
		return; /* one in 2^32: again */
	}
	ble_p256_generator(&p->u.ec);
	ble_p256_start(&p->u.ec);
	p->step = KEYGEN;
}

static void ec_steps(void)
{
	for (uint8_t i = 0u; i < EC_STEPS; i++) {
		if (ble_p256_step(&p->u.ec)) {
			continue;
		}
		if (p->u.ec.bad) { /* their key is not on the curve */
			end(E_DHKEY);
		} else if (p->step == SECRET) {
			p->step = F5_T;
		} else if (memcmp(p->u.ec.r[0], &p->key[1], 32u) == 0) {
			end(E_UNSPECIFIED); /* our own x, whatever the y (2.3.5.6.1) */
		} else {
			p->have = 0u;
			p->step = SEND_KEY;
		}
		return;
	}
}

static void cmac_step(void)
{
	static const uint8_t r[16];
	const uint8_t *a = ble_smp_central.v;
	const uint8_t *b = ble_smp_own.v;
	uint8_t want[16], bad = 0u;

	switch (p->step) {
	case SEND_CONFIRM:
		ble_f4((const uint8_t *)p->u.ec.r[0], &p->key[1], p->nb, p->check);
		p->ready = true;
		break;
	case F5_T:
		ble_f5_t((const uint8_t *)p->u.ec.r[0], want);
		ble_wipe(&p->u, sizeof(p->u)); /* the private key, and the secret */
		memcpy(p->u.t, want, 16u);
		ble_wipe(want, sizeof(want));
		p->step = F5_MAC;
		break;
	case F5_MAC:
		ble_f5(p->u.t, 0u, p->na, p->nb, a, b, p->mackey);
		p->step = F5_LTK;
		break;
	case F5_LTK:
		ble_f5(p->u.t, 1u, p->na, p->nb, a, b, p->bond.ltk);
		p->step = WAIT_CHECK;
		break;
	case WAIT_CHECK:
		ble_f6(p->mackey, p->na, p->nb, r, p->io_a, a, b, want);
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
		ble_f6(p->mackey, p->nb, p->na, r, p->io_b, b, a, p->check);
		p->step = SEND_CHECK;
		break;
	}
}

static void save(void)
{
	uint8_t i;

	for (i = 0u; i < BLE_BONDS; i++) {
		const struct ble_bond *b = ble_chip_bond(i);

		if (b != NULL && memcmp(&b->id, &p->bond.id, sizeof(b->id)) == 0) {
			break;
		}
	}
	if (i == BLE_BONDS) {
		i = free_place();
	} else if (zero(p->bond.irk, 16u) ||
		   memcmp(ble_chip_bond(i)->irk, p->bond.irk, 16u) != 0) {
		i = BLE_BONDS; /* anyone can claim an address */
	}
	if (i == BLE_BONDS || !ble_chip_bond_save(i, &p->bond, (uint32_t *)(void *)p)) {
		end(E_NO_PAIRING);
		return;
	}
	known = ble_chip_bond(i);
	done();
}

void ble_smp_work(void)
{
	uint32_t quiet = 0u;

	if (p != NULL || !ble_smp_ready()) {
		quiet = ble_chip_quiet_us();
	}
	if (!ble_smp_ready()) {
		if (quiet >= QUIET_AES_US) {
			look();
		}
		return;
	}
	if (p == NULL) {
		return;
	}
	switch (p->step) {
	case NOISE:
		if (quiet >= QUIET_NOISE_US && ble_rand_more(&p->u.noise)) {
			ble_wipe(&p->u, sizeof(p->u));
			p->step = DRAW; /* which fails if this did */
		}
		break;
	case DRAW:
		if (quiet >= QUIET_CMAC_US) {
			draw();
		}
		break;
	case KEYGEN:
	case SECRET:
		if (quiet >= QUIET_EC_US) {
			ec_steps();
		}
		break;
	case SEND_CONFIRM:
	case WAIT_CHECK:
		if (p->step == SEND_CONFIRM ? p->ready : !p->got_check) {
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
			save();
		}
		break;
	default:
		break;
	}
}
