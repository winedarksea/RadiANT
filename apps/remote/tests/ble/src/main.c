/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The BLE lever (apps/remote rm_ble.c) on native_sim, end to end against
 * apps/equipment's core (eq_glue.c, the stub kind) wrapped by the Equipment
 * Component Service's BLE binding (radiant_ble_ecomp_core.c) over a
 * simulated GATT link: the call in a remote window, the bond into a rider
 * slot, the join with its description, inputs that move the stub, the link
 * kept across presses and ended after the idle time, the next press making
 * it again without pairing, a lost response and a lost link resent and run
 * once. Then the component's call collector (eq_ble_call.c).
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_ecomp.h>

#include "eq_ble_call.h"
#include "eq_glue.h"
#include "kind_stub.h"
#include "rm_ble.h"

#define LINK   0u
#define IDLE_MS 5000u

static const struct rm_control CONTROLS[] = {
	{ 0u, RADIANT_ACT_FN_INCREASE },
	{ 1u, RADIANT_ACT_FN_DECREASE },
	{ 2u, RADIANT_ACT_FN_PRIMARY },
	{ 3u, RADIANT_ACT_FN_MODE },
};

static const uint8_t LEVER_ADDR[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0xC6 };

static struct eq_glue g;
static struct radiant_ble_ecomp e;
static struct rm_ble b;
static int64_t now;
static uint32_t rng = 0x2468ACE1u;

static struct {
	bool advertising;
	bool call;
	int adv_starts;
	bool connected;
	bool want_disconnect;
	bool pending;
	uint8_t w[RM_BLE_BODY];
	size_t wn;
	int writes;
	int describes;
	int requests;
	int helds;
	int lose_responses;      /* Control Point responses to lose */
	int cut_after_write;     /* links to cut after a write arrives */
	struct rm_ble_record rec;
	int persists;
} air;

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return bits >= 32 ? rng : (rng & ((1u << bits) - 1u));
}

static int io_advertise(void *user, bool pairing)
{
	(void)user;
	if (air.connected) {
		return -EBUSY;
	}
	air.advertising = true;
	air.call = pairing;
	air.adv_starts++;
	return 0;
}

static void io_stop(void *user)
{
	(void)user;
	air.advertising = false;
}

static void io_disconnect(void *user)
{
	(void)user;
	air.want_disconnect = true;
}

static int io_write(void *user, const uint8_t *body, size_t len)
{
	(void)user;
	if (!air.connected) {
		return -ENOTCONN;
	}
	if (air.pending) {
		return -EBUSY;
	}
	memcpy(air.w, body, len);
	air.wn = len;
	air.pending = true;
	return 0;
}

static void io_persist(void *user, const struct rm_ble_record *r)
{
	(void)user;
	air.rec = *r;
	air.persists++;
}

static const struct rm_ble_io IO = {
	.advertise = io_advertise,
	.stop_advertising = io_stop,
	.disconnect = io_disconnect,
	.write_cp = io_write,
	.persist = io_persist,
};

static void cut(void)
{
	radiant_ble_ecomp_disconnected(&e, now, LINK);
	air.connected = false;
	air.pending = false;
	air.want_disconnect = false;
	rm_ble_disconnected(&b, now);
}

/* 10 ms of both sides. */
static void step(void)
{
	struct radiant_ble_ecomp_msg msg;

	now += 10;
	radiant_act_advance(&g.core, now);
	if (air.want_disconnect && air.connected) {
		cut();
	}
	if (air.pending && air.connected) {
		uint8_t att = radiant_ble_ecomp_write(&e, now, LINK, RADIANT_BLE_ECOMP_CHR_CP,
						      air.w, air.wn);

		air.pending = false;
		air.writes++;
		if (air.w[0] == RADIANT_ACT_OP_DESCRIBE) {
			air.describes++;
		} else if (air.w[0] == RADIANT_ACT_OP_REQUEST_CONTROL) {
			air.requests++;
		} else if (air.w[0] == RADIANT_ACT_OP_INPUT && air.w[4] == 2u) {
			air.helds++;
		}
		rm_ble_written(&b, now, att == RADIANT_BLE_ECOMP_ATT_OK);
		if (air.cut_after_write > 0) {
			air.cut_after_write--;
			(void)radiant_ble_ecomp_pop(&e, &msg); /* the answer, lost with the link */
			cut();
		}
	}
	while (radiant_ble_ecomp_pop(&e, &msg)) {
		if (msg.link != LINK || msg.chr != RADIANT_BLE_ECOMP_CHR_CP || !air.connected) {
			continue;
		}
		if (air.lose_responses > 0) {
			air.lose_responses--;
			continue;
		}
		rm_ble_cp_response(&b, now, msg.data, msg.len);
	}
	rm_ble_tick(&b, now);
}

static void run(int ms)
{
	for (int t = 0; t < ms; t += 10) {
		step();
	}
}

/* The component connects to the advertising lever: a bond inside the
 * window when the lever calls, the known bond otherwise. */
static int connect(void)
{
	bool pairing = air.call;

	zassert_true(air.advertising, "the component connects to an advertiser");
	air.advertising = false;
	air.connected = true;
	rm_ble_connected(&b, now);
	radiant_ble_ecomp_connected(&e, LINK, LEVER_ADDR, !pairing);
	if (pairing) {
		int rc = radiant_ble_ecomp_may_pair(&e, now, LEVER_ADDR);

		if (rc != 0) {
			air.want_disconnect = true;
			return rc;
		}
		radiant_ble_ecomp_security(&e, LINK, 2, true, false);
		rc = radiant_ble_ecomp_bonded(&e, now, LINK, LEVER_ADDR, true, 2);
		if (rc < 0) {
			air.want_disconnect = true;
			return rc;
		}
	} else {
		radiant_ble_ecomp_security(&e, LINK, 2, true, true);
	}
	radiant_ble_ecomp_subscribe(&e, LINK, RADIANT_BLE_ECOMP_CHR_CP, true);
	radiant_ble_ecomp_subscribe(&e, LINK, RADIANT_BLE_ECOMP_CHR_STATUS, true);
	rm_ble_ready(&b, now, pairing);
	return 0;
}

static void lever_start(const struct rm_ble_record *rec)
{
	rm_ble_init(&b, &IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE02u, IDLE_MS, rec);
}

static void pair(void)
{
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rm_ble_pair(&b, now));
	zassert_true(air.advertising && air.call, "the call");
	run(200);
	zassert_ok(connect());
	for (int i = 0; i < 300 && b.state != RM_BLE_READY; i++) {
		step();
	}
	zassert_equal(b.state, RM_BLE_READY, "state %d", b.state);
}

static int tap(uint8_t index)
{
	int rc = rm_ble_input(&b, now, index, true);

	run(50);
	if (rc == 0) {
		rc = rm_ble_input(&b, now, index, false);
	}
	run(200);
	return rc;
}

static void before(void *f)
{
	static const struct radiant_act_io app = { .random = rnd };
	struct radiant_act_io core_io;
	struct radiant_act_config cfg;

	(void)f;
	memset(&air, 0, sizeof(air));
	now = 1000;
	eq_glue_config(&eq_kind, &cfg);
	cfg.has_ble = true;
	radiant_ble_ecomp_init(&e, &app, NULL, &core_io);
	zassert_ok(eq_glue_init(&g, &eq_kind, &cfg, &core_io, now));
	zassert_ok(eq_kind.init(&g.core));
	radiant_ble_ecomp_attach(&e, &g.core);
	lever_start(NULL);
}

ZTEST_SUITE(rm_ble, NULL, NULL, before, NULL, NULL);

/* The call in a remote window, the bond into a rider slot, the join:
 * the description (records 0, 1, 2, 7) then Request Control. */
ZTEST(rm_ble, test_pair_and_join)
{
	int slot;
	const struct radiant_act_slot *s;

	pair();
	slot = radiant_act_ble_slot(&g.core, LEVER_ADDR);
	zassert_true(slot >= 0);
	s = &g.core.slots[slot];
	zassert_equal(s->role, RADIANT_ACT_ROLE_RIDER, "the role is the window's");
	zassert_true(s->session_active);
	zassert_true(s->has_desc_rev);
	zassert_equal(s->desc_rev, 1);
	zassert_equal(air.describes, 4, "records 0, 1, 2 and 7");
	zassert_equal(air.requests, 1);
	zassert_true(air.rec.joined, "joined, stored");
	zassert_equal(air.rec.described, 1);
	zassert_false(b.pairing, "the call ends with the join");
}

/* Inputs move the stub, one write each way. */
ZTEST(rm_ble, test_inputs_move_the_stub)
{
	pair();
	zassert_equal(stub_state()->position, 0);
	zassert_ok(tap(0));
	zassert_equal(stub_state()->position, 1, "Increase steps +1");
	zassert_ok(tap(0));
	zassert_equal(stub_state()->position, 2);
	zassert_ok(tap(1));
	zassert_equal(stub_state()->position, 1, "Decrease steps -1");
	zassert_true(b.n.results >= 6, "a response for every write");
	zassert_equal(b.n.refused, 0u);
}

/* The link stays up between presses, not one per press. */
ZTEST(rm_ble, test_link_kept_across_presses)
{
	pair();
	zassert_ok(tap(0));
	run(IDLE_MS - 1000);
	zassert_true(air.connected, "still up inside the idle time");
	zassert_ok(tap(0));
	run(IDLE_MS - 1000);
	zassert_true(air.connected, "the idle time counts from the last input");
	zassert_equal(b.n.connects, 1u);
	zassert_equal(stub_state()->position, 2);
}

/* No input for the idle time ends the link; nothing advertises after. */
ZTEST(rm_ble, test_idle_end)
{
	pair();
	zassert_ok(tap(0));
	run(IDLE_MS + 100);
	zassert_false(air.connected, "ended");
	zassert_equal(b.n.idle_ends, 1u);
	zassert_equal(b.n.lost, 0u, "ended by the lever: not a fault");
	zassert_equal(b.state, RM_BLE_IDLE);
	zassert_false(air.advertising);
}

/* The next press advertises (no call), the component reconnects to its
 * bond, Request Control alone, and the press lands. */
ZTEST(rm_ble, test_next_press_reconnects)
{
	int describes;

	pair();
	run(IDLE_MS + 100);
	zassert_false(air.connected);
	describes = air.describes;
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_true(air.advertising, "a press advertises again");
	zassert_false(air.call, "reconnecting is not pairing");
	run(300); /* the component's scan */
	zassert_ok(connect());
	run(100);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(200);
	zassert_equal(b.state, RM_BLE_READY);
	zassert_equal(air.describes, describes, "no description on a reconnection");
	zassert_equal(air.requests, 2);
	zassert_equal(stub_state()->position, 1, "the press queued before the link landed");
	zassert_equal(b.n.connects, 2u);
}

/* A press with no link back in its age is dropped, and the advertising
 * for it ends. */
ZTEST(rm_ble, test_press_expires_without_link)
{
	pair();
	run(IDLE_MS + 100);
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(RM_INPUT_MAX_AGE_MS + 100);
	zassert_equal(b.n.expired, 2u, "the press and its release");
	zassert_true(air.advertising, "still advertising for the next press");
	run(RM_BLE_RECONNECT_MS);
	zassert_false(air.advertising);
	zassert_equal(b.state, RM_BLE_IDLE);
	zassert_equal(stub_state()->position, 0);
}

/* A lost Control Point response: the same write again, run once. */
ZTEST(rm_ble, test_lost_response_runs_once)
{
	pair();
	air.lose_responses = 1;
	zassert_ok(tap(0));
	run(500);
	zassert_true(b.n.resends >= 1u);
	zassert_equal(stub_state()->position, 1, "the repeat is answered, not run again");
}

/* The link lost with a write delivered and its answer not: the same write
 * on the next link, under its request sequence, run once. */
ZTEST(rm_ble, test_lost_link_runs_once)
{
	pair();
	air.cut_after_write = 1;
	zassert_ok(rm_ble_input(&b, now, 0, true));
	run(20);
	zassert_false(air.connected, "cut");
	zassert_true(air.writes >= 3, "the write arrived (description, RC, INPUT)");
	TC_PRINT("position after the cut: %u\n", stub_state()->position);
	zassert_equal(b.n.lost, 1u);
	zassert_true(air.advertising && !air.call, "the queued input asks for the link");
	zassert_ok(connect());
	run(200);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(200);
	/* whether the component ran the first copy before the link went
	 * (then the repeat is answered) or ended it with the link (then the
	 * repeat runs it): once */
	zassert_equal(stub_state()->position, 1, "run once, not twice");
	zassert_equal(b.q_n, 0u);
}

/* A held control sends *held* at the keep-alive; the release drops the
 * keep-alives not yet sent. */
ZTEST(rm_ble, test_held_keepalives)
{
	pair();
	b.keepalive_ms = 100u;
	zassert_ok(rm_ble_input(&b, now, 2, true));
	run(450);
	zassert_true(air.helds >= 3, "held %d", air.helds);
	zassert_ok(rm_ble_input(&b, now, 2, false));
	run(300);
	for (uint8_t k = 0; k < b.q_n; k++) {
		zassert_false(b.q[(b.q_head + k) % RM_BLE_QUEUE].action == 2u);
	}
	zassert_equal(b.q_n, 0u, "all sent");
}

/* No window: the component takes no bond, and the call ends at 30 s. */
ZTEST(rm_ble, test_call_without_window)
{
	zassert_ok(rm_ble_pair(&b, now));
	run(100);
	zassert_not_equal(connect(), 0, "no window, no bond");
	run(100);
	zassert_false(air.connected);
	zassert_true(air.advertising && air.call, "the call goes on");
	run(RM_BLE_PAIR_MS);
	zassert_false(air.advertising, "ready for 30 s, and stops");
	zassert_false(air.rec.joined);
	zassert_equal(rm_ble_input(&b, now, 0, true), -ENOTCONN, "not joined");
}

/* The component lost the description: Request Control is refused, the
 * lever describes once and asks again. */
ZTEST(rm_ble, test_reconnect_describes_when_refused)
{
	int slot;

	pair();
	run(IDLE_MS + 100);
	slot = radiant_act_ble_slot(&g.core, LEVER_ADDR);
	g.core.slots[slot].has_desc_rev = false;
	g.core.slots[slot].desc_have = 0u;
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_ok(connect());
	run(400);
	zassert_equal(b.state, RM_BLE_READY);
	zassert_equal(air.requests, 3, "refused, then accepted");
	zassert_equal(air.describes, 8, "described again once");
	zassert_true(g.core.slots[slot].has_desc_rev);
}

/* The INPUT body (actuator 15.1). */
ZTEST(rm_ble, test_input_body)
{
	uint8_t v[RM_BLE_BODY];

	zassert_equal(rm_ble_input_body(7, &CONTROLS[1], 0, 9, 5000, v), 7u);
	zassert_equal(v[0], RADIANT_ACT_OP_INPUT);
	zassert_equal(v[1], 7, "request sequence");
	zassert_equal(v[2], 1, "control id");
	zassert_equal(v[3], RADIANT_ACT_FN_DECREASE);
	zassert_equal(v[4], 0, "released");
	zassert_equal(v[5], 9, "press id");
	zassert_equal(v[6], 0xFC, "age saturates");
	(void)rm_ble_input_body(0, &CONTROLS[0], 0, 1, 1234, v);
	zassert_equal(v[6], 123);
}

/* Each input a new request sequence, kept in the record. */
ZTEST(rm_ble, test_request_sequence)
{
	uint8_t seq;

	pair();
	seq = b.r.seq;
	zassert_ok(tap(0));
	zassert_equal((uint8_t)(b.r.seq - seq), 2u, "press and release");
}

/* ── The component's call collector ─────────────────────────────────────── */

static const uint8_t CALL_AD[] = {
	0x02, 0x01, 0x05,
	0x12, 0x21, 0x1B, 0x80, 0x55, 0x5C, 0x9D, 0x24, 0x18, 0x9D, 0x55, 0x49, 0x2F, 0xD0,
	0x07, 0x00, 0xA4, 0xCC, 0x00,
};

ZTEST(rm_ble, test_call_parse)
{
	uint8_t ad[sizeof(CALL_AD)];

	zassert_true(eq_call_parse(CALL_AD, sizeof(CALL_AD)));
	memcpy(ad, CALL_AD, sizeof(ad));
	ad[17] = 0x01; /* alias 0x0001: the service, not the call */
	zassert_false(eq_call_parse(ad, sizeof(ad)));
	zassert_false(eq_call_parse(CALL_AD, 3), "flags only");
	memcpy(ad, CALL_AD, sizeof(ad));
	ad[3] = 0x40; /* a length past the end */
	zassert_false(eq_call_parse(ad, sizeof(ad)));
	zassert_false(eq_call_parse(NULL, 0));
}

ZTEST(rm_ble, test_call_collect)
{
	static const uint8_t a1[7] = { 0, 1, 2, 3, 4, 5, 6 };
	static const uint8_t a2[7] = { 0, 1, 2, 3, 4, 5, 7 };
	struct eq_call c;
	uint8_t out[7];

	eq_call_reset(&c);
	zassert_equal(eq_call_decide(&c, 0, out), EQ_CALL_WAIT, "nothing heard");
	eq_call_heard(&c, 100, a1);
	eq_call_heard(&c, 600, a1);
	zassert_equal(eq_call_decide(&c, 1099, out), EQ_CALL_WAIT, "still collecting");
	zassert_equal(eq_call_decide(&c, 1100, out), EQ_CALL_TAKE);
	zassert_mem_equal(out, a1, 7);
	eq_call_heard(&c, 2000, a1);
	eq_call_heard(&c, 2500, a2);
	zassert_equal(eq_call_decide(&c, 3000, out), EQ_CALL_TWO, "two: neither");
	zassert_equal(eq_call_decide(&c, 5000, out), EQ_CALL_WAIT, "a new collection");
}
