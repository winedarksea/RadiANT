/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Pairing and encryption against a central that is played here: its link layer
 * (retransmission, counters, keys) and its side of LE Secure Connections. It can
 * be told to send any message wrong, twice, not at all or in the wrong order.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "ble_conn.h"
#include "ble_crypto.h"
#include "ble_ftms.h"
#include "ble_pair.h"
#include "ble_rand.h"
#include "fake_chip.h"
#include "peer.h"

#define EVENT_MS 30u

enum { REQ = 1, RSP, CONFIRM, RANDOM, FAILED, IRK = 8, ID, KEY = 12, CHECK = 13 };
enum fault { NONE, SKIP, TWICE, SHORTER, LONGER, FLIP, REQUEST_FIRST, CHECK_FIRST, ID_FIRST };

static struct {
	/* Link */
	uint8_t sn, nesn;
	uint8_t q[64][40];
	unsigned int in, out;
	struct ble_ccm k;
	uint32_t tx, rx;
	bool seal, open;
	uint8_t ltk[16], skd[8], iv[4];
	uint8_t last[33]; /* the last data packet that is not pairing's */
	unsigned int got;
	uint8_t ours[40]; /* the peripheral's packet in flight */
	unsigned int resent;
	/* Pairing */
	struct ble_smp_addr addr;
	struct ble_bond me; /* irk and id, if it gives them */
	uint8_t req[7], rsp[7];
	uint8_t na[16], nb[16], cb[16], mackey[16];
	uint8_t join[69];
	uint8_t joined;
	uint32_t pub[16], theirs[16]; /* public keys */
	uint8_t failed;
	bool paired, encrypted, manual;
	uint8_t reject;
	enum fault fault;
	uint8_t fault_at; /* the opcode */
	unsigned int events;
} c;
static uint32_t now_ms;
static unsigned int polls;
static struct ble_p256 ec;

/* The debug pair a: its secret is public, which does not matter here. */
static const uint32_t ka[8] = {0xcd3c1abdu, 0x5899b8a6u, 0xeb40b799u, 0x4aff607bu,
			       0xd2103f50u, 0x74c9b3e3u, 0xa3c55f38u, 0x3f49f6d4u};

static void ll(uint8_t llid, const uint8_t *d, uint8_t len)
{
	uint8_t *p = c.q[c.in++ % ARRAY_SIZE(c.q)];

	zassert_true(c.in - c.out < ARRAY_SIZE(c.q));
	p[0] = llid;
	p[1] = len;
	memcpy(&p[2], d, len);
	if (c.seal) {
		ble_ccm_seal(&c.k, c.tx++, true, p);
	}
}

static void ctrl1(uint8_t op)
{
	ll(3u, &op, 1u);
}

static void l2cap(uint8_t cid, const uint8_t *d, uint8_t len)
{
	uint8_t b[80] = {len, 0u, cid, 0u};
	uint8_t n = 4u + len;

	memcpy(&b[4], d, len);
	for (uint8_t at = 0u; at < n; at += 27u) {
		ll(at == 0u ? 2u : 1u, &b[at], MIN(27u, n - at));
	}
}

static void smp_raw(uint8_t op, const uint8_t *d, uint8_t len)
{
	uint8_t b[76] = {op};

	memcpy(&b[1], d, len);
	l2cap(6u, b, 1u + len);
}

static void smp(uint8_t op, const uint8_t *d, uint8_t len)
{
	uint8_t b[70] = {0};

	memcpy(b, d, len);
	if (op == c.fault_at) {
		switch (c.fault) {
		case SKIP:
			return;
		case TWICE:
			smp_raw(op, b, len);
			break;
		case SHORTER:
			len--;
			break;
		case LONGER:
			len++;
			break;
		case FLIP:
			b[len - 1u] ^= 1u;
			break;
		case REQUEST_FIRST:
			smp_raw(REQ, &c.req[1], 6u);
			break;
		case CHECK_FIRST:
			smp_raw(CHECK, b, 16u);
			break;
		case ID_FIRST:
			smp_raw(ID, b, 7u);
			break;
		default:
			break;
		}
	}
	smp_raw(op, b, len);
}

#ifdef BLE_PAIR_BUTTON
static void hold(void)
{
	ble_pair_button(now_ms, false);
	ble_pair_button(now_ms, true);
	ble_pair_button(now_ms + BLE_PAIR_HOLD_MS, true);
	ble_pair_button(now_ms + BLE_PAIR_HOLD_MS, false);
	zassert_true(ble_pair_open());
}
static bool no_hold;
#endif

static void request(void)
{
#ifdef BLE_PAIR_BUTTON
	if (!no_hold) {
		hold();
	}
#endif
	c.paired = false;
	c.failed = 0u;
	smp(REQ, &c.req[1], 6u);
}

static void enc_req(void)
{
	uint8_t d[23] = {0x03};

	for (uint8_t i = 0u; i < 8u; i++) {
		c.skd[i] = (uint8_t)peer_random();
	}
	for (uint8_t i = 0u; i < 4u; i++) {
		c.iv[i] = (uint8_t)peer_random();
	}
	memcpy(&d[11], c.skd, 8u);
	memcpy(&d[19], c.iv, 4u);
	ll(3u, d, 23u);
}

static void check_value(uint8_t *out, bool mine)
{
	static const uint8_t r[16];
	const uint8_t *a = c.addr.v;
	const uint8_t *b = ble_smp_own.v;

	if (mine) {
		ble_f6(c.mackey, c.na, c.nb, r, &c.req[1], a, b, out);
	} else {
		ble_f6(c.mackey, c.nb, c.na, r, &c.rsp[1], b, a, out);
	}
}

static void on_smp(const uint8_t *d, uint8_t len)
{
	uint8_t v[16], t[16];

	switch (d[0]) {
	case RSP:
		zassert_equal(len, 7u);
		memcpy(c.rsp, d, 7u);
		smp(KEY, (const uint8_t *)c.pub, 64u);
		break;
	case KEY:
		zassert_equal(len, 65u);
		memcpy(c.theirs, &d[1], 64u);
		break;
	case CONFIRM:
		zassert_equal(len, 17u);
		memcpy(c.cb, &d[1], 16u);
		smp(RANDOM, c.na, 16u);
		break;
	case RANDOM:
		zassert_equal(len, 17u);
		memcpy(c.nb, &d[1], 16u);
		ble_f4((const uint8_t *)c.theirs, (const uint8_t *)c.pub, c.nb, v);
		zassert_mem_equal(v, c.cb, 16u, "their confirm value");
		memcpy(ec.r[BLE_P256_X], c.theirs, 64u);
		memcpy(ec.k, ka, 32u);
		ble_p256_start(&ec);
		while (ble_p256_step(&ec)) {
		}
		zassert_false(ec.bad, "their key is not on the curve");
		ble_f5_t((const uint8_t *)ec.r[0], t);
		ble_f5(t, 0u, c.na, c.nb, c.addr.v, ble_smp_own.v, c.mackey);
		ble_f5(t, 1u, c.na, c.nb, c.addr.v, ble_smp_own.v, c.ltk);
		check_value(v, true);
		smp(CHECK, v, 16u);
		break;
	case CHECK:
		zassert_equal(len, 17u);
		check_value(v, false);
		zassert_mem_equal(v, &d[1], 16u, "their check value");
		if (!c.manual) {
			enc_req();
		}
		c.paired = true;
		break;
	case FAILED:
		zassert_equal(len, 2u);
		c.failed = d[1];
		break;
	default:
		zassert_unreachable("pairing message %u", d[0]);
	}
}

static void on_control(const uint8_t *d, uint8_t len)
{
	switch (d[0]) {
	case 0x04: /* LL_ENC_RSP */
		zassert_equal(len, 13u);
		for (uint8_t i = 0u; i < 8u; i++) {
			c.k.key[i] = d[8u - i];
			c.k.key[8u + i] = c.skd[7u - i];
		}
		memcpy(c.k.iv, c.iv, 4u);
		memcpy(&c.k.iv[4], &d[9], 4u);
		ble_aes(c.ltk, c.k.key);
		c.tx = 0u;
		c.rx = 0u;
		break;
	case 0x05: /* LL_START_ENC_REQ */
		c.seal = true;
		c.open = true;
		ctrl1(0x06);
		break;
	case 0x06: /* LL_START_ENC_RSP */
		zassert_true(c.open);
		c.encrypted = true;
		if (c.paired && (c.rsp[5] & 2u) != 0u) {
			uint8_t id[7] = {c.me.id.v[6]};

			memcpy(&id[1], c.me.id.v, 6u);
			smp(IRK, c.me.irk, 16u);
			smp(ID, id, 7u);
		}
		c.paired = false;
		break;
	case 0x0B: /* LL_PAUSE_ENC_RSP */
		c.seal = false;
		c.open = false;
		c.encrypted = false;
		if (!c.manual) {
			ctrl1(0x0B);
			enc_req();
		}
		break;
	case 0x0D:
		c.reject = d[1];
		break;
	default:
		memcpy(c.last, d, len);
		break;
	}
}

static void on_packet(const uint8_t *ours)
{
	uint8_t p[40];

	memcpy(p, ours, 2u + ours[1]);
	if (c.open) {
		zassert_true(ble_ccm_open(&c.k, c.rx, false, p), "packet %u is not good", c.rx);
		c.rx++;
	}
	if ((p[0] & 3u) == 3u) {
		on_control(&p[2], p[1]);
		return;
	}
	/* As a real one does, it would lose a message with another inside it. */
	zassert_true((p[0] & 3u) != 2u || c.joined == 0u, "a message in the middle of another");
	if ((p[0] & 3u) == 2u && p[4] != 6u) {
		c.got++;
		memcpy(c.last, &p[6], p[1] - 4u);
		return;
	}
	memcpy(&c.join[c.joined], &p[2], p[1]);
	c.joined += p[1];
	if (c.joined == 4u + c.join[0]) {
		c.joined = 0u;
		on_smp(&c.join[4], c.join[0]);
	}
}

/* One connection event. up: the central's packet is lost, down: our answer. */
static void event(bool up, bool down)
{
	uint8_t p[40] = {1u, 0u};
	const uint8_t *ours = NULL;
	uint8_t copy[40];
	bool data = c.in != c.out;

	zassert_true(ble_conn.on);
	c.events++;
	if (data) {
		memcpy(p, c.q[c.out % ARRAY_SIZE(c.q)], sizeof(p));
	}
	p[0] |= (uint8_t)(c.nesn << 2) | (uint8_t)(c.sn << 3);
	if (!up) {
		ours = ble_conn_exchange(p, true);
		ble_conn.heard_at = ble_conn.anchor;
		ble_conn.heard_now = true;
		memcpy(copy, ours, 2u + ours[1]);
	}
	if (ours != NULL && !down) {
		if (((copy[0] >> 2) & 1u) != c.sn) {
			c.sn ^= 1u;
			c.out += data;
		}
		if (((copy[0] >> 3) & 1u) == c.nesn) {
			c.nesn ^= 1u;
			if (copy[1] != 0u) {
				on_packet(copy);
			}
		}
	}
	/* One sent again is the same, but for the two sequence bits. */
	if (ours != NULL && copy[1] != 0u) {
		if (((copy[0] ^ c.ours[0]) & 8u) == 0u && c.ours[1] == copy[1]) {
			c.resent++;
			zassert_mem_equal(&c.ours[1], &copy[1], 1u + copy[1]);
		}
		memcpy(c.ours, copy, sizeof(c.ours));
	} else if (ours != NULL) {
		c.ours[1] = 0u;
	}
	now_ms += EVENT_MS;
	ble_conn_event_over(now_ms);
	for (unsigned int i = 0u; i < polls && ble_conn.on; i++) {
		if (ble_conn_timed_out(now_ms)) {
			ble_conn_close(BLE_REASON_TIMEOUT);
			break;
		}
		ble_conn_poll();
	}
}

static void events(unsigned int n)
{
	while (n-- != 0u && ble_conn.on) {
		event(false, false);
	}
}

static void link_up(void)
{
	static const uint8_t d[22] = {0x11, 0x22, 0x33, 0x44, 0xAA, 0xBB, 0xCC, 2, 4, 0, 24,
				      0, 0, 0, 200, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0x1F, 7};
	struct ble_smp_addr addr = c.addr;
	struct ble_bond me = c.me;
	uint8_t ltk[16], req[7];

	memcpy(ltk, c.ltk, 16u);
	memcpy(req, c.req, 7u);
	memset(&c, 0, sizeof(c));
	memcpy(c.ltk, ltk, 16u);
	memcpy(c.req, req, 7u);
	c.addr = addr;
	c.me = me;
	ble_p256_generator(&ec);
	memcpy(ec.k, ka, 32u);
	ble_p256_start(&ec);
	while (ble_p256_step(&ec)) {
	}
	memcpy(c.pub, ec.r[0], 64u);
	for (uint8_t i = 0u; i < 16u; i++) {
		c.na[i] = (uint8_t)peer_random();
	}
	ble_smp_central = c.addr;
	zassert_true(ble_conn_open(d, 0u, now_ms));
}

static void link_down(void)
{
	ble_conn_close(0x13u);
	zassert_false(fake_chip.lent);
	zassert_false(ble_conn_encrypted());
}

/* A client with a static address of its own, which has a secret identity key. */
static void client(uint8_t n)
{
	static const uint8_t req[7] = {REQ, 4, 0, 0x0D, 16, 2, 0};

	c.addr = (struct ble_smp_addr){{n, 2, 3, 4, 5, 0xC6, 1}};
	c.me.id = c.addr;
	memset(c.me.irk, 0x40 + n, 16u);
	memcpy(c.req, req, 7u);
}

/* It shows a resolvable private address instead. */
static void private_address(uint8_t salt)
{
	uint8_t r[3] = {salt, 0x21, 0x43};

	ble_ah(c.me.irk, r, c.addr.v);
	memcpy(&c.addr.v[3], r, 3u);
	c.addr.v[6] = 1u;
}

static bool pair(void)
{
	request();
	for (unsigned int i = 0u; i < 3000u && ble_conn.on && c.failed == 0u; i++) {
		event(false, false);
		if (c.encrypted && !fake_chip.lent && c.in == c.out) {
			events(4u); /* what may still fail does so now */
			break;
		}
	}
	return ble_conn.on && c.encrypted && c.failed == 0u;
}

/* The link works: a value read and answered, however it travels. */
static void link_works(void)
{
	static const uint8_t read[] = {0x0A, H_NAME, 0};
	unsigned int got = c.got;

	l2cap(4u, read, sizeof(read));
	events(6u);
	zassert_true(ble_conn.on);
	zassert_equal(c.got, got + 1u);
	zassert_mem_equal(c.last, "\x0BTester", 7u);
}

static bool reconnect(void)
{
	link_down();
	link_up();
	enc_req();
	events(12u);
	return ble_conn.on && c.encrypted;
}

static void before(void *f)
{
	ARG_UNUSED(f);
	ble_conn_close(0u);
	peer_reset();
	fake_chip_reset();
	memset(&c, 0, sizeof(c));
	ble_smp_own = (struct ble_smp_addr){{0x56, 0x9D, 0x52, 0x44, 0x41, 0xD2, 1}};
	now_ms = 1000u;
	polls = 64u;
#ifdef BLE_PAIR_BUTTON
	no_hold = false;
	ble_pair_begin();
#endif
	client(1u);
	link_up();
}

static void after(void *f)
{
	ARG_UNUSED(f);
	ble_conn_close(0u);
}

ZTEST_SUITE(ble_secure, NULL, NULL, before, after, NULL);

ZTEST(ble_secure, test_pair_then_reconnect)
{
	zassert_true(pair());
	zassert_true(ble_conn_encrypted());
	link_works();
	zassert_equal(fake_chip_bonds(), 1u);
	zassert_mem_equal(fake_chip.bond[0].ltk, c.ltk, 16u);
	zassert_mem_equal(fake_chip.bond[0].irk, c.me.irk, 16u);
	zassert_mem_equal(&fake_chip.bond[0].id, &c.me.id, 7u);
	zassert_equal(fake_chip.loans, 1u);
	for (unsigned int i = 0u; i < 3u; i++) {
		zassert_true(reconnect());
		link_works();
	}
	zassert_equal(fake_chip.loans, 1u, "no new pairing");
}

/* Phones read the server's table while they pair. */
ZTEST(ble_secure, test_pair_while_it_reads)
{
	static const uint8_t read[] = {0x0A, H_NAME, 0};
	unsigned int asked = 0u;

	request();
	for (unsigned int i = 0u; i < 3000u && !(c.encrypted && !fake_chip.lent); i++) {
		/* One at a time, not between the pieces of its own key, and none
		 * once it has asked for encryption. */
		if (c.in == c.out && c.got == asked && (!c.paired || c.encrypted)) {
			l2cap(4u, read, sizeof(read));
			asked++;
		}
		event(false, false);
		zassert_true(ble_conn.on);
		zassert_equal(c.failed, 0u);
	}
	zassert_true(c.encrypted);
	events(100u);
	zassert_equal(c.got, asked);
	zassert_equal(fake_chip_bonds(), 1u);
}

ZTEST(ble_secure, test_a_message_that_says_it_is_longer)
{
	uint8_t b[21] = {65u, 0u, 6u, 0u, RANDOM};
	static const uint8_t none[16];

	c.fault = SKIP;
	c.fault_at = RANDOM;
	request();
	for (unsigned int i = 0u; i < 1000u && memcmp(c.cb, none, 16u) == 0; i++) {
		event(false, false);
	}
	zassert_true(memcmp(c.cb, none, 16u) != 0);
	memcpy(&b[5], c.na, 16u);
	ll(2u, b, sizeof(b));
	events(10u);
	zassert_not_equal(c.failed, 0u);
	zassert_mem_equal(c.nb, none, 16u, "answered");
	zassert_false(fake_chip.lent);
}

ZTEST(ble_secure, test_a_client_that_never_pairs)
{
	static const uint8_t indicate[] = {0x12, H_CP_CFG, 0, 2, 0};
	static const uint8_t control[] = {0x12, H_CP, 0, 0};

	link_works();
	l2cap(4u, indicate, sizeof(indicate));
	l2cap(4u, control, sizeof(control));
	events(4u);
	ble_ftms_poll(0u);
	events(4u);
	zassert_equal(c.last[0], 0x1Du, "no indication");
	zassert_mem_equal(&c.last[3], "\x80\x00\x01", 3u);
	zassert_equal(fake_chip.loans, 0u);
	zassert_false(ble_conn_encrypted());
}

ZTEST(ble_secure, test_known_by_its_private_address)
{
	private_address(1u);
	link_down();
	link_up();
	zassert_true(pair());
	zassert_mem_equal(&fake_chip.bond[0].id, &c.me.id, 7u);
	private_address(2u);
	zassert_true(reconnect());
	/* An address that another key made. */
	c.addr.v[0] ^= 1u;
	zassert_false(reconnect());
	zassert_equal(c.reject, 0x06u);
	link_works();
}

ZTEST(ble_secure, test_key_missing_on_this_side)
{
	zassert_true(pair());
	fake_chip.have[0] = false;
	zassert_false(reconnect());
	zassert_equal(c.reject, 0x06u);
	link_works(); /* it may go on without */
	zassert_true(pair());
}

ZTEST(ble_secure, test_key_missing_on_their_side)
{
	/* It pairs again, and proves with its identity key that it may. */
	zassert_true(pair());
	link_down();
	link_up();
	zassert_true(pair());
	zassert_equal(fake_chip_bonds(), 1u);
	zassert_mem_equal(fake_chip.bond[0].ltk, c.ltk, 16u);
	zassert_true(reconnect());
}

ZTEST(ble_secure, test_a_wrong_key_ends_the_link)
{
	zassert_true(pair());
	c.ltk[3] ^= 1u;
	zassert_false(reconnect());
	zassert_false(ble_conn.on);
	zassert_equal(ble_conn.reason, BLE_REASON_MIC);
}

ZTEST(ble_secure, test_requests_refused)
{
	static const struct {
		uint8_t at, v, why;
	} bad[] = {
		{3, 0x05, 0x03}, /* legacy pairing */
		{2, 1, 0x02},    /* it says it has data from us by another way */
		{4, 7, 0x06},    /* a shorter key */
		{4, 15, 0x06},
		{4, 17, 0x06},
	};

	ARRAY_FOR_EACH(bad, i) {
		client(1u);
		c.req[bad[i].at] = bad[i].v;
		zassert_false(pair(), "case %u", (unsigned int)i);
		zassert_equal(c.failed, bad[i].why, "case %u: %u", (unsigned int)i, c.failed);
	}
	client(1u);
	zassert_equal(fake_chip.loans, 0u);
	fake_chip.no_pool = true;
	zassert_false(pair());
	fake_chip.no_pool = false;
	fake_chip.lent = false;
	link_works();
	zassert_true(pair());
}

ZTEST(ble_secure, test_every_message_wrong)
{
	static const uint8_t ops[] = {REQ, KEY, RANDOM, CHECK, IRK, ID};

	ARRAY_FOR_EACH(ops, i) {
		for (int f = SKIP; f <= ID_FIRST; f++) {
			bool harmless = f == FLIP && (ops[i] == RANDOM || ops[i] == IRK);

			if ((ops[i] == REQ && f != TWICE && f != SHORTER && f != LONGER) ||
			    (ops[i] == CHECK && f == CHECK_FIRST) ||
			    (ops[i] == ID && f == ID_FIRST)) {
				continue; /* tested by themselves, or the same as TWICE */
			}
			before(NULL);
			c.fault = f;
			c.fault_at = ops[i];
			request();
			events(1500u); /* over 30 s: a silent one times out */
			zassert_true(ble_conn.on);
			zassert_false(fake_chip.lent, "op %u fault %d", ops[i], f);
			if (harmless) {
				/* RANDOM: the central made its check value from another. */
				zassert_equal(fake_chip_bonds(), ops[i] == IRK ? 1u : 0u);
			} else if (ops[i] == ID && f == FLIP) {
				/* Another address: its own affair, the bond is for that one. */
				zassert_equal(fake_chip_bonds(), 1u);
			} else if (ops[i] == ID && f == TWICE) {
				/* The second may come when all is over. */
				zassert_true(fake_chip_bonds() <= 1u);
			} else {
				zassert_equal(fake_chip_bonds(), 0u, "op %u fault %d", ops[i], f);
			}
			/* A key of another length is not joined, so it is never here. */
			if (f != SKIP && !(f == FLIP && (ops[i] == IRK || ops[i] == ID)) &&
			    !(ops[i] == KEY && (f == SHORTER || f == LONGER))) {
				zassert_not_equal(c.failed, 0u, "op %u fault %d: not told", ops[i], f);
			}
			link_works();
			/* And then a good one, on a new connection. */
			client(1u);
			fake_chip.have[0] = false;
			link_down();
			link_up();
			zassert_true(pair(), "op %u fault %d: then a good one", ops[i], f);
		}
	}
}

/* As before(), from a generator that failed and so forgot what it had. */
static void same_random(void)
{
	fake_chip.noise = NOISE_STUCK;
	zassert_false(ble_rand_begin());
	before(NULL);
}

ZTEST(ble_secure, test_public_keys_refused)
{
	/* A point beside the curve, zeros, and x = p. */
	static const uint32_t p[8] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u, 0u, 1u,
				      0xFFFFFFFFu};
	uint32_t theirs[16];

	for (int i = 0; i < 4; i++) {
		before(NULL);
		if (i == 0) {
			c.pub[0] ^= 1u;
		} else if (i == 1) {
			c.pub[15] ^= 0x80000000u;
		} else if (i == 2) {
			memset(c.pub, 0, sizeof(c.pub));
		} else {
			memcpy(c.pub, p, 32u);
		}
		zassert_false(pair(), "key %d", i);
		zassert_equal(c.failed, 0x0Bu);
		zassert_equal(fake_chip_bonds(), 0u);
	}
	/* Our own, sent back: the generator starts from the same state each time. */
	same_random();
	zassert_true(pair());
	memcpy(theirs, c.theirs, 64u);
	for (int i = 0; i < 2; i++) {
		same_random();
		memcpy(c.pub, theirs, 64u);
		if (i == 1) { /* its negative has the same x */
			c.pub[8] ^= 1u;
		}
		zassert_false(pair());
		zassert_equal(c.failed, 0x08u);
		memset(c.theirs, 0, sizeof(c.theirs));
	}
}

ZTEST(ble_secure, test_new_keys_each_time)
{
	uint32_t pub[16];
	uint8_t nb[16], ltk[16];

	zassert_true(pair());
	memcpy(pub, c.theirs, 64u);
	memcpy(nb, c.nb, 16u);
	memcpy(ltk, c.ltk, 16u);
	link_down();
	link_up();
	zassert_true(pair());
	zassert_true(memcmp(pub, c.theirs, 32u) != 0);
	zassert_true(memcmp(nb, c.nb, 16u) != 0);
	zassert_true(memcmp(ltk, c.ltk, 16u) != 0);
}

ZTEST(ble_secure, test_disconnect_at_every_event)
{
	unsigned int n = 0u;
	bool done = false;

	while (!done) {
		before(NULL);
		request();
		for (unsigned int i = 0u; i < n; i++) {
			event(false, false);
		}
		done = c.encrypted && !fake_chip.lent;
		link_down(); /* the fake chip checks that nothing is left in the pool */
		if (n % 8u == 0u || done) {
			link_up();
			if (fake_chip_bonds() == 0u) {
				zassert_true(pair(), "after a cut at event %u", n);
			} else {
				zassert_true(reconnect(), "after a cut at event %u", n);
			}
		}
		n++;
		zassert_true(n < 1000u);
	}
	zassert_true(n > 30u, "%u events", n);
}

ZTEST(ble_secure, test_timeout_ends_pairing_for_this_link)
{
	c.fault = SKIP;
	c.fault_at = KEY;
	request();
	events(900u); /* 27 s */
	zassert_true(fake_chip.lent);
	events(200u);
	zassert_false(fake_chip.lent);
	zassert_equal(c.failed, 0u);
	/* No more of it before the next connection (3.4), but the link goes on. */
	c.fault = NONE;
	request();
	events(50u);
	zassert_false(fake_chip.lent);
	link_works();
	link_down();
	link_up();
	zassert_true(pair());
}

ZTEST(ble_secure, test_lost_packets)
{
	polls = 48u; /* it has 30 s for it */
	fake_chip.busy_often = true;
	for (unsigned int run = 0u; run < 6u; run++) {
		static const uint8_t read[] = {0x0A, H_NAME, 0};
		unsigned int want = 0u;

		client(1u);
		link_down();
		link_up();
		request();
		while (!c.encrypted || fake_chip.lent) {
			event(peer_random() % 4u == 0u, peer_random() % 4u == 0u);
			zassert_true(ble_conn.on, "reason %u", ble_conn.reason);
			zassert_equal(c.failed, 0u);
			zassert_true(c.events < 20000u);
		}
		for (unsigned int i = 0u; i < 600u; i++) {
			if (c.in - c.out < 4u) {
				l2cap(4u, read, sizeof(read));
				want++;
			}
			event(peer_random() % 4u == 0u, peer_random() % 4u == 0u);
			zassert_true(ble_conn.on);
		}
		fake_chip.busy_often = false;
		events(40u);
		fake_chip.busy_often = true;
		zassert_equal(c.got, want);
		zassert_true(c.resent > 50u, "%u", c.resent);
	}
}

ZTEST(ble_secure, test_no_time_for_long)
{
	static const uint8_t read[] = {0x0A, H_NAME, 0};
	unsigned int got;

	/* Packets wait, sealed as they came, and are taken in their order. */
	zassert_true(pair());
	got = c.got;
	fake_chip.busy = true;
	for (unsigned int i = 0u; i < 6u; i++) {
		l2cap(4u, read, sizeof(read));
	}
	events(100u);
	zassert_true(ble_conn.on);
	zassert_equal(c.got, got);
	fake_chip.busy = false;
	events(30u);
	zassert_equal(c.got, got + 6u);
}

/* ── The link's encryption ────────────────────────────────────────────── */

ZTEST(ble_secure, test_a_changed_packet_ends_the_link)
{
	static const uint8_t read[] = {0x0A, H_NAME, 0};

	for (uint8_t at = 0u; at < 11u; at++) {
		before(NULL);
		zassert_true(pair());
		l2cap(4u, read, sizeof(read));
		c.q[c.out % ARRAY_SIZE(c.q)][2u + at] ^= 0x10u;
		events(3u);
		zassert_false(ble_conn.on, "byte %u", at);
		zassert_equal(ble_conn.reason, BLE_REASON_MIC);
	}
}

ZTEST(ble_secure, test_nothing_in_the_clear_once_encrypted)
{
	static const uint8_t terminate[] = {0x02, 0x13};
	static const uint8_t att[] = {3, 0, 4, 0, 0x0A, H_NAME, 0};
	static const uint8_t one[] = {0x55};

	for (int i = 0; i < 4; i++) {
		unsigned int got;

		before(NULL);
		zassert_true(pair());
		got = c.got;
		c.seal = false;
		if (i == 0) {
			ll(2u, att, sizeof(att));
		} else if (i == 1) {
			ll(3u, terminate, sizeof(terminate));
		} else if (i == 2) {
			ll(1u, one, 1u);
		} else {
			enc_req();
		}
		events(3u);
		zassert_false(ble_conn.on, "%d", i);
		zassert_equal(ble_conn.reason, BLE_REASON_MIC);
		zassert_equal(c.got, got);
	}
}

/* From the request on, and in a pause, only what belongs there. */
ZTEST(ble_secure, test_order_of_the_start)
{
	static const uint8_t att[] = {3, 0, 4, 0, 0x0A, H_NAME, 0};

	for (int i = 0; i < 5; i++) {
		uint32_t nonces;

		before(NULL);
		zassert_true(pair());
		link_down();
		link_up();
		c.manual = true;
		enc_req();
		if (i == 0) { /* data in the clear behind the request */
			ll(2u, att, sizeof(att));
			events(8u);
		} else if (i == 1) { /* the request again */
			enc_req();
			events(8u);
		} else { /* a sealed one that is not the answer */
			while (!c.seal) {
				event(false, false);
			}
			c.in--; /* its LL_START_ENC_RSP */
			c.tx--;
			nonces = c.tx;
			if (i == 2) {
				ll(2u, att, sizeof(att));
			} else if (i == 3) {
				ctrl1(0x08);
			} else {
				ll(3u, (const uint8_t[]){0x06, 0x06}, 2u);
			}
			zassert_equal(nonces, 0u);
			events(4u);
		}
		zassert_false(ble_conn.on, "%d", i);
		zassert_equal(ble_conn.reason, BLE_REASON_MIC, "%d", i);
		zassert_equal(c.got, 0u);
	}
}

ZTEST(ble_secure, test_control_packets_without_a_start)
{
	/* Nothing of the kind has begun: not understood, and nothing changes. */
	static const uint8_t ops[] = {0x04, 0x05, 0x06, 0x0A, 0x0B};

	ARRAY_FOR_EACH(ops, i) {
		memset(c.last, 0, sizeof(c.last));
		ctrl1(ops[i]);
		events(4u);
		zassert_true(ble_conn.on);
		zassert_equal(c.last[0], 0x07u, "op %u", ops[i]);
		zassert_equal(c.last[1], ops[i]);
	}
	/* A request with a legacy key's numbers, and one cut short. */
	zassert_true(pair());
	for (int i = 0; i < 2; i++) {
		uint8_t d[23] = {0x03};

		link_down();
		link_up();
		d[1] = i == 0;
		ll(3u, d, i == 0 ? 23u : 22u);
		events(6u);
		zassert_equal(c.reject, 0x06u);
		zassert_false(ble_conn_encrypted());
		link_works();
	}
}

ZTEST(ble_secure, test_a_start_that_stops)
{
	zassert_true(pair());
	link_down();
	link_up();
	enc_req();
	while (!c.seal) {
		event(false, false);
	}
	c.in = c.out; /* it never answers */
	events(1200u);
	zassert_true(ble_conn.on);
	events(200u); /* 40 s (5.2) */
	zassert_false(ble_conn.on);
}

ZTEST(ble_secure, test_pause_for_a_new_key)
{
	struct ble_ccm k;

	zassert_true(pair());
	for (unsigned int i = 0u; i < 5u; i++) {
		k = c.k;
		link_works();
		ctrl1(0x0A);
		events(20u);
		zassert_true(ble_conn.on, "reason %u", ble_conn.reason);
		zassert_true(c.encrypted);
		zassert_true(memcmp(&k, &c.k, sizeof(k)) != 0);
		link_works();
	}
	/* A pairing over the encrypted link, and then its new key. */
	c.encrypted = false;
	c.manual = true;
	request();
	for (unsigned int i = 0u; i < 2000u && !c.paired; i++) {
		event(false, false);
	}
	zassert_true(c.paired);
	c.manual = false;
	ctrl1(0x0A);
	events(40u);
	zassert_true(ble_conn.on);
	zassert_true(c.encrypted);
	zassert_mem_equal(fake_chip.bond[0].ltk, c.ltk, 16u);
	zassert_equal(fake_chip_bonds(), 1u);
	link_works();
}

ZTEST(ble_secure, test_order_of_a_pause)
{
	static const uint8_t att[] = {3, 0, 4, 0, 0x0A, H_NAME, 0};

	for (int i = 0; i < 6; i++) {
		unsigned int got;

		before(NULL);
		zassert_true(pair());
		got = c.got;
		c.manual = true;
		ctrl1(0x0A);
		if (i == 0) { /* its answer before it can have ours */
			c.seal = false;
			ctrl1(0x0B);
			fake_chip.busy = false;
			polls = 0u;
			events(1u);
			polls = 1u;
			events(2u);
			polls = 64u;
			if (!ble_conn.on) {
				continue;
			}
			/* It had it after all: then the link waits for a start. */
			ll(2u, att, sizeof(att));
		} else {
			while (c.seal) {
				event(false, false);
			}
			if (i == 1) {
				ll(2u, att, sizeof(att));
			} else if (i == 2) {
				enc_req(); /* without the answer */
			} else if (i == 3) {
				ctrl1(0x0B);
				ll(2u, att, sizeof(att));
			} else if (i == 4) {
				ctrl1(0x0B);
				ctrl1(0x0B);
			} else { /* the key is gone meanwhile */
				ctrl1(0x0B);
				ble_smp_forgotten();
				enc_req();
			}
		}
		events(6u);
		zassert_false(ble_conn.on, "%d", i);
		zassert_equal(ble_conn.reason, i == 5 ? BLE_REASON_NO_KEY : BLE_REASON_MIC, "%d", i);
		zassert_equal(c.got, got, "%d", i);
	}
}

ZTEST(ble_secure, test_the_same_request_makes_another_key)
{
	uint8_t keys[20][24];

	zassert_true(pair());
	for (unsigned int i = 0u; i < ARRAY_SIZE(keys); i++) {
		static uint8_t d[23] = {0x03, [11] = 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

		link_down();
		link_up();
		memcpy(c.skd, &d[11], 8u);
		memcpy(c.iv, &d[19], 4u);
		ll(3u, d, 23u);
		events(8u);
		zassert_true(c.encrypted);
		memcpy(keys[i], &c.k, 24u);
		for (unsigned int j = 0u; j < i; j++) {
			zassert_true(memcmp(keys[i], keys[j], 16u) != 0);
			zassert_true(memcmp(&keys[i][16], &keys[j][16], 8u) != 0);
		}
	}
}

/* ── Who may pair ─────────────────────────────────────────────────────── */

ZTEST(ble_secure, test_full_store_keeps_what_it_has)
{
	uint8_t ltk[16];

	for (uint8_t i = 1u; i <= BLE_BONDS; i++) {
		client(i);
		link_down();
		link_up();
		zassert_true(pair(), "client %u", i);
		if (i == 1u) {
			memcpy(ltk, c.ltk, 16u);
		}
	}
	zassert_equal(fake_chip_bonds(), BLE_BONDS);
	client(99u);
	link_down();
	link_up();
	zassert_false(pair());
	zassert_equal(c.failed, 0x05u);
	link_works();
	/* One that asks for no bond may, and one that is known. */
	c.req[3] = 0x08u;
	zassert_true(pair());
	zassert_equal(fake_chip.saves, BLE_BONDS);
	client(3u);
	link_down();
	link_up();
	zassert_true(pair());
	client(1u);
	memcpy(c.ltk, ltk, 16u);
	zassert_true(reconnect(), "the first one still works");
}

ZTEST(ble_secure, test_an_impostor_does_not_replace_a_bond)
{
	uint8_t ltk[16];

	zassert_true(pair());
	memcpy(ltk, c.ltk, 16u);
	/* The same address: with another identity key, with none, with zeros; and
	 * from an address of its own, claiming this one. */
	for (int i = 0; i < 4; i++) {
		client(1u);
		c.me.irk[0] ^= 1u;
		if (i == 1) {
			c.req[5] = 0u;
		} else if (i == 2) {
			memset(c.me.irk, 0, 16u);
		} else if (i == 3) {
			c.addr.v[0] = 77u;
		}
		link_down();
		link_up();
		zassert_false(pair(), "%d", i);
		zassert_equal(c.failed, 0x05u);
		zassert_mem_equal(fake_chip.bond[0].ltk, ltk, 16u);
		zassert_equal(fake_chip_bonds(), 1u);
	}
	client(1u);
	memcpy(c.ltk, ltk, 16u);
	zassert_true(reconnect());
}

ZTEST(ble_secure, test_clients_without_an_identity_key)
{
	/* A lasting address is enough to know it again, but not to pair again. */
	c.req[5] = 0u;
	zassert_true(pair());
	zassert_equal(fake_chip_bonds(), 1u);
	zassert_true(reconnect());
	link_down();
	link_up();
	c.req[5] = 0u;
	zassert_false(pair());
	zassert_equal(c.failed, 0x05u);
	/* One whose address changes could never be known: no bond, and told so. */
	client(2u);
	private_address(9u);
	c.req[5] = 0u;
	link_down();
	link_up();
	zassert_true(pair());
	zassert_equal(c.rsp[3], 0x08u);
	zassert_equal(fake_chip_bonds(), 1u);
}

ZTEST(ble_secure, test_a_store_that_fails)
{
	fake_chip.save_fails = true;
	zassert_false(pair());
	zassert_equal(c.failed, 0x05u);
	zassert_false(fake_chip.lent);
	link_works();
	fake_chip.save_fails = false;
	fake_chip.no_room = true;
	zassert_false(pair());
	zassert_equal(c.failed, 0x05u);
	zassert_equal(fake_chip_bonds(), 0u);
	fake_chip.no_room = false;
	link_down();
	link_up();
	zassert_true(pair());
}

ZTEST(ble_secure, test_no_random_numbers_no_encryption)
{
	zassert_true(pair());
	/* It breaks during a pairing, */
	fake_chip.noise = NOISE_STUCK;
	link_down();
	link_up();
	zassert_false(pair());
	zassert_equal(c.failed, 0x08u);
	zassert_false(fake_chip.lent);
	/* and then there is none, nor a new key for the link. */
	fake_chip.noise = NOISE_GOOD;
	zassert_false(pair());
	zassert_equal(c.failed, 0x08u);
	zassert_false(reconnect());
	zassert_equal(c.reject, 0x06u);
	link_works();
}

/* ── Anything at all ──────────────────────────────────────────────────── */

ZTEST(ble_secure, test_random_packets_at_any_point)
{
	unsigned int closed = 0u, sealed = 0u, bonds = 0u;

	polls = 24u;
	for (unsigned int run = 0u; run < 700u; run++) {
		unsigned int lead = peer_random() % 400u;

		fake_chip.busy_often = false;
		link_down();
		memset(fake_chip.have, 0, (run & 7u) == 0u ? sizeof(fake_chip.have) : 0u);
		bonds += fake_chip_bonds();
		client(1u + run % 4u);
		c.manual = false;
		link_up();
		if ((run & 3u) != 0u) {
			request();
		}
		for (unsigned int i = 0u; i < lead && ble_conn.on; i++) {
			event(false, false);
		}
		sealed += c.seal;
		for (unsigned int i = 0u; i < 30u && ble_conn.on; i++) {
			uint8_t p[2 + 255];
			uint32_t r = peer_random();

			for (unsigned int k = 0u; k < 40u; k++) {
				p[k] = (uint8_t)peer_random();
			}
			if ((r & 7u) != 0u) {
				p[1] %= 28u;
			}
			if ((r & 0x300u) != 0u && p[1] > 4u) { /* a pairing message */
				static const uint8_t len[16] = {1, 7, 7, 17, 17, 2, 17, 11,
								17, 8, 17, 2, 23, 17, 2, 1};
				p[0] = 2u;
				p[6] %= 16u;
				p[2] = p[6] == 12u ? 65u : len[p[6]];
				p[1] = 4u + len[p[6]];
				p[3] = 0u;
				p[4] = 6u;
				p[5] = 0u;
			} else if ((r & 0xC00u) != 0u) {
				p[0] = 3u;
				p[2] %= 16u;
				p[1] = (r & 0x1000u) != 0u ? 1u : p[2] == 3u ? 23u : p[1];
			}
			if (p[1] <= 27u && p[1] != 0u && c.seal && (r & 8u) != 0u) {
				ble_ccm_seal(&c.k, c.tx++, true, p);
			}
			p[0] = (p[0] & 3u) | (uint8_t)((r >> 4) & 0x0Cu);
			(void)ble_conn_exchange(p, true);
			ble_conn.heard_at = ble_conn.anchor;
			ble_conn.heard_now = true;
			now_ms += EVENT_MS;
			ble_conn_event_over(now_ms);
			for (unsigned int k = 0u; k < 24u && ble_conn.on; k++) {
				ble_conn_poll();
			}
		}
		closed += !ble_conn.on;
		zassert_true(ble_conn.on || !fake_chip.lent);
	}
	zassert_true(closed > 50u && sealed > 50u && bonds > 50u, "%u %u %u", closed, sealed, bonds);
}

#ifdef BLE_PAIR_BUTTON
ZTEST(ble_secure, test_button_needed_to_pair)
{
	uint8_t ltk[16];

	/* Refused before any work, and the link goes on without encryption. */
	no_hold = true;
	zassert_false(pair());
	zassert_equal(c.failed, 0x05u);
	zassert_equal(fake_chip.loans, 0u);
	link_works();
	hold();
	zassert_true(pair());
	zassert_equal(fake_chip_bonds(), 1u);
	memcpy(ltk, c.ltk, 16u);

	/* One client for each hold. */
	zassert_false(ble_pair_open());
	client(2u);
	link_down();
	link_up();
	zassert_false(pair());
	zassert_equal(c.failed, 0x05u);
	zassert_equal(fake_chip_bonds(), 1u);

	/* The first one needs no button to come back, but it does to pair again. */
	client(1u);
	memcpy(c.ltk, ltk, 16u);
	zassert_true(reconnect());
	link_works();
	link_down();
	link_up();
	zassert_false(pair());
	zassert_equal(c.failed, 0x05u);
	zassert_mem_equal(fake_chip.bond[0].ltk, ltk, 16u);
	hold();
	zassert_true(pair());
}

ZTEST(ble_secure, test_button_window_and_a_pairing_under_way)
{
	/* A pairing that fails leaves the window open. */
	no_hold = true;
	hold();
	c.fault = FLIP;
	c.fault_at = CHECK;
	zassert_false(pair());
	zassert_true(ble_pair_open());

	/* One that began inside the window may end after it. */
	link_down();
	link_up();
	request();
	events(3u);
	zassert_true(fake_chip.lent);
	ble_pair_button(now_ms + BLE_PAIR_HOLD_MS + BLE_PAIR_WINDOW_MS, false);
	zassert_false(ble_pair_open());
	for (unsigned int i = 0u; i < 3000u && fake_chip.lent; i++) {
		event(false, false);
	}
	zassert_true(c.encrypted);
	zassert_equal(fake_chip_bonds(), 1u);
}

ZTEST(ble_secure, test_button_and_a_client_that_wants_no_bond)
{
	no_hold = true;
	c.req[3] = 0x08u;
	zassert_false(pair());
	zassert_equal(c.failed, 0x05u);
	hold();
	zassert_true(pair());
	zassert_equal(fake_chip_bonds(), 0u);
	zassert_false(ble_pair_open());
}

/* The hold of 15 s, and what the chip's link does at its end. */
static void erase(void)
{
	static const uint32_t at[] = {0u, BLE_PAIR_HOLD_MS, BLE_PAIR_WARN_MS, BLE_PAIR_ERASE_MS};
	bool erase_now = false;

	(void)ble_pair_button(now_ms, false);
	for (unsigned int i = 0u; i < ARRAY_SIZE(at); i++) {
		zassert_false(erase_now);
		erase_now = ble_pair_button(now_ms + at[i], true);
	}
	zassert_true(erase_now);
	ble_conn_unpair();
	zassert_false(fake_chip.lent, "a pairing goes on");
	memset(fake_chip.have, 0, sizeof(fake_chip.have));
	ble_smp_forgotten();
	ble_pair_erased(now_ms + BLE_PAIR_ERASE_MS, true);
	(void)ble_pair_button(now_ms + BLE_PAIR_ERASE_MS, false);
	zassert_false(ble_pair_open());
}

/* The client of before comes back: without its key, and without a window. */
static void a_stranger_again(void)
{
	no_hold = true;
	link_down();
	link_up();
	enc_req();
	events(12u);
	zassert_true(ble_conn.on);
	zassert_false(c.encrypted);
	zassert_equal(c.reject, BLE_REASON_NO_KEY);
	link_works();
	zassert_false(pair());
	zassert_equal(c.failed, 0x05u);
	zassert_equal(fake_chip_bonds(), 0u);
	hold();
	zassert_true(pair());
	zassert_equal(fake_chip_bonds(), 1u);
	zassert_true(reconnect());
	link_works();
	no_hold = false;
}

ZTEST(ble_secure, test_erase_ends_an_encrypted_link)
{
	zassert_true(pair());
	link_works();
	erase();
	zassert_false(ble_conn.on);
	zassert_equal(ble_conn.reason, BLE_REASON_ERASED);
	a_stranger_again();

	/* In the middle of a pause for a new key, too. */
	c.manual = true;
	ctrl1(0x0Au);
	events(2u);
	zassert_false(c.encrypted);
	erase();
	zassert_false(ble_conn.on);
	a_stranger_again();
}

ZTEST(ble_secure, test_erase_leaves_a_link_in_the_clear)
{
	/* A client that never paired. */
	link_works();
	erase();
	link_works();

	/* One that has a bond and has not used it on this connection. */
	zassert_true(pair());
	link_down();
	link_up();
	events(4u);
	erase();
	link_works();
	enc_req();
	events(12u);
	zassert_equal(c.reject, BLE_REASON_NO_KEY);
	zassert_false(c.encrypted);
	link_works();
	a_stranger_again();
}

ZTEST(ble_secure, test_erase_at_every_event_of_a_pairing)
{
	unsigned int n = 1u, ended = 0u;
	bool done = false;

	for (; !done; n++) {
		before(NULL);
		request();
		events(n);
		done = c.encrypted && !fake_chip.lent;
		if (fake_chip.lent || c.encrypted) {
			erase();
			zassert_false(ble_conn.on, "event %u", n);
			ended++;
		} else {
			erase();
		}
		zassert_equal(fake_chip_bonds(), 0u, "event %u", n);
		if (n % 8u == 0u || done) {
			a_stranger_again();
		}
		zassert_true(n < 1000u);
	}
	zassert_true(ended > 30u, "%u events", ended);
}
#endif
