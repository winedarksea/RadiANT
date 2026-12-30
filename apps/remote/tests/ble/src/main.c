/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The BLE lever (apps/remote rm_ble.c) on native_sim, end to end against
 * apps/equipment's core (eq_glue.c, the stub kind) wrapped by the Equipment
 * Component Service's BLE binding (radiant_ble_ecomp_core.c) over a
 * simulated GATT link: the call in a remote window, the bond into a rider
 * slot, the join with its description, inputs that move the stub, the link
 * kept across presses and ended after the idle time, the next press making
 * it again without pairing; a press whose response is missed or whose
 * link is lost never written again, and the link reset only on the second
 * miss in a row (owner rulings 23 and 28). Then the component's call
 * collector (eq_ble_call.c).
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
/* the component's, as the lever sees it */
static uint8_t peer[RM_BLE_PEER_LEN] = { 1u, 0xC0 };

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
	int fail_persist;        /* writes of the record to fail */
	bool hold;               /* Control Point responses held back (late) */
	struct radiant_ble_ecomp_msg held[16];
	int nheld;
	int inputs;              /* INPUT writes that reached the component */
	uint8_t last_press;      /* the press id of the last *pressed* written */
	int pressed_of[4];       /* *pressed* writes per control id */
	int released_of[4];      /* and *released* */
	uint8_t release_age;     /* the press age of the last *released* */
	bool refuse_input;       /* every INPUT is refused at the ATT layer */
	bool no_status;          /* the lever gets no Status record */
	bool refuse_join;        /* every join write is refused at the ATT layer */
	bool listening;          /* the lever listens at every event */
	int listens;             /* io.listen() calls */
	int sleep_ms;            /* else it hears an answer only this often */
	int64_t heard;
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

static int io_persist(void *user, const struct rm_ble_record *r)
{
	(void)user;
	if (air.fail_persist > 0) {
		air.fail_persist--;
		return -EIO;
	}
	air.rec = *r;
	air.persists++;
	return 0;
}

static void io_listen(void *user, bool on)
{
	(void)user;
	zassert_not_equal(on, air.listening, "asked for only on a change");
	air.listening = on;
	air.listens++;
}

static const struct rm_ble_io IO = {
	.advertise = io_advertise,
	.stop_advertising = io_stop,
	.disconnect = io_disconnect,
	.write_cp = io_write,
	.persist = io_persist,
	.listen = io_listen,
};

static void cut(void)
{
	radiant_ble_ecomp_disconnected(&e, now, LINK);
	air.connected = false;
	air.pending = false;
	air.want_disconnect = false;
	air.listening = false;  /* it was the link's */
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
	if (air.pending && air.connected &&
	    (air.w[0] == RADIANT_ACT_OP_INPUT ? air.refuse_input : air.refuse_join)) {
		air.pending = false;
		air.writes++;
		rm_ble_written(&b, now, false);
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
		if (air.w[0] == RADIANT_ACT_OP_INPUT) {
			air.inputs++;
			if (air.w[4] == 1u) {
				air.last_press = air.w[5];
				air.pressed_of[air.w[2] & 3u]++;
			} else if (air.w[4] == 0u) {
				air.released_of[air.w[2] & 3u]++;
				air.release_age = air.w[6];
			}
		}
		rm_ble_written(&b, now, att == RADIANT_BLE_ECOMP_ATT_OK);
		if (air.cut_after_write > 0) {
			air.cut_after_write--;
			(void)radiant_ble_ecomp_pop(&e, &msg); /* the answer, lost with the link */
			cut();
		}
	}
	if (!air.listening && air.sleep_ms != 0 && now - air.heard < air.sleep_ms) {
		rm_ble_tick(&b, now);   /* asleep: the answers wait at the component */
		return;
	}
	air.heard = now;
	while (radiant_ble_ecomp_pop(&e, &msg)) {
		if (msg.link == LINK && msg.chr == RADIANT_BLE_ECOMP_CHR_STATUS &&
		    air.connected && !air.no_status) {
			rm_ble_status(&b, msg.data, msg.len);
		}
		if (msg.link != LINK || msg.chr != RADIANT_BLE_ECOMP_CHR_CP || !air.connected) {
			continue;
		}
		if (air.lose_responses > 0) {
			air.lose_responses--;
			continue;
		}
		if (air.hold && air.nheld < (int)ARRAY_SIZE(air.held)) {
			air.held[air.nheld++] = msg;
			continue;
		}
		rm_ble_cp_response(&b, now, msg.data, msg.len);
	}
	rm_ble_tick(&b, now);
}

/* The first `n` responses held back arrive now, late, in order. */
static void deliver_held(int n)
{
	int k;

	for (k = 0; k < n && k < air.nheld; k++) {
		rm_ble_cp_response(&b, now, air.held[k].data, air.held[k].len);
	}
	memmove(&air.held[0], &air.held[k], sizeof(air.held[0]) * (size_t)(air.nheld - k));
	air.nheld -= k;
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
	rm_ble_ready(&b, now, pairing, peer);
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
	peer[1] = 0xC0u;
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

/* Somebody else's central takes the lever's only link and never encrypts. */
static void stranger(void)
{
	zassert_true(air.advertising);
	air.advertising = false;
	air.connected = true;
	rm_ble_connected(&b, now);
}

ZTEST(rm_ble, test_a_stranger_cannot_hold_the_link)
{
	pair();
	air.want_disconnect = true;
	step();
	zassert_equal(b.state, RM_BLE_IDLE);

	(void)tap(0);
	stranger();
	run(RM_BLE_SECURE_MS - 100);
	zassert_true(air.connected, "a slow component has this long");
	run(200);
	zassert_false(air.connected);
	zassert_equal(b.state, RM_BLE_ADVERTISING, "for the rest of the press's time");
	zassert_true(air.advertising && !air.call);

	/* it comes again, and a press meets it */
	stranger();
	run(2000);
	(void)tap(0);
	run(1000);
	zassert_false(air.connected);
	zassert_ok(connect());
	run(300);
	zassert_equal(b.state, RM_BLE_READY);
	air.inputs = 0;
	zassert_ok(tap(0));
	zassert_equal(air.inputs, 2, "pressed and released arrive");

	/* no press: the lever sleeps, whatever the stranger does */
	air.want_disconnect = true;
	step();
	(void)tap(0);
	for (int i = 0; i < 100 && b.state != RM_BLE_IDLE; i++) {
		if (air.advertising) {
			stranger();
		}
		run(1000);
	}
	zassert_equal(b.state, RM_BLE_IDLE);
	zassert_false(air.connected || air.advertising);
}

/* The component of the bond refuses every join write: the link has an end, and the lever
 * does not advertise again by itself. The next press joins. */
ZTEST(rm_ble, test_a_refused_join_has_an_end)
{
	pair();
	run(IDLE_MS + 100);
	zassert_false(air.connected);
	air.refuse_join = true;
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_ok(rm_ble_input(&b, now, 0, false));
	zassert_ok(connect());
	run(RM_BLE_JOIN_MS - 100);
	zassert_equal(b.state, RM_BLE_JOINING);
	zassert_true(air.connected && air.listening);
	run(200);
	zassert_false(air.connected, "ended");
	zassert_equal(b.state, RM_BLE_IDLE);
	zassert_false(air.advertising || air.listening);
	zassert_true(b.r.joined, "the pairing stays");
	air.refuse_join = false;
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_ok(connect());
	run(100);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(200);
	zassert_equal(b.state, RM_BLE_READY);
	zassert_equal(stub_state()->position, 1);
}

/* In the call the limit is the call's: a pairing may wait for its rider. */
ZTEST(rm_ble, test_the_call_keeps_a_slow_link)
{
	zassert_ok(rm_ble_pair(&b, now));
	stranger();
	run(RM_BLE_SECURE_MS + 1000);
	zassert_true(air.connected);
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

static struct radiant_act_kind_ops refusing;
static uint8_t refuse_state;
static uint8_t refuse_reason;

static bool refuse(struct radiant_act_core *c, struct radiant_act_proc *p, uint8_t action,
		   int32_t value)
{
	(void)action;
	(void)value;
	radiant_act_set(c, p, refuse_state, refuse_reason, -1, -1);
	return true;
}

/* What the component refuses is shown, but for *at limit* (nothing to press again for);
 * the response is Operation Failed for both, and the Status record tells. */
ZTEST(rm_ble, test_a_refused_press_is_shown)
{
	static const struct {
		uint8_t state, reason;
		bool no_status, shown;
	} k[] = {
		{ RADIANT_ACT_BLOCKED, RADIANT_ACT_R_AT_LIMIT, false, false },
		{ RADIANT_ACT_BLOCKED, RADIANT_ACT_R_BUSY, false, true },
		{ RADIANT_ACT_REJECTED, RADIANT_ACT_R_NOT_SUPPORTED, false, true },
		{ RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_ALREADY, false, false },
		/* at limit, or not: it cannot tell */
		{ RADIANT_ACT_BLOCKED, RADIANT_ACT_R_BUSY, true, false },
	};

	pair();
	zassert_ok(tap(0));
	zassert_false(rm_ble_take_failed(&b), "it ran");
	refusing = *g.core.kind;
	refusing.action = refuse;
	g.core.kind = &refusing;
	for (size_t i = 0; i < ARRAY_SIZE(k); i++) {
		refuse_state = k[i].state;
		refuse_reason = k[i].reason;
		air.no_status = k[i].no_status;
		zassert_ok(tap(0));
		zassert_equal(rm_ble_take_failed(&b), k[i].shown, "case %u", (unsigned int)i);
		zassert_false(rm_ble_take_failed(&b), "once");
	}
}

/* The component waits for a long press, loses the keep-alives, and answers the late
 * *released* with *expired*: shown, though the *pressed* was taken. In time it is a tap. */
ZTEST(rm_ble, test_an_expired_long_press_is_shown)
{
	int slot;

	pair();
	slot = radiant_act_ble_slot(&g.core, LEVER_ADDR);
	memcpy(g.core.input_map[0],
	       ((const uint8_t[5]){ (uint8_t)(slot | RADIANT_ACT_PAT_LONG << 6), 0, 0xFF,
				    RADIANT_ACT_A_STEP, 0xFF }), 5);
	g.core.map_used = 1u;
	b.keepalive_ms = 100000u;
	for (int ms = 400; ms <= 600; ms += 200) {
		zassert_ok(rm_ble_input(&b, now, 0, true));
		run(ms);
		zassert_ok(rm_ble_input(&b, now, 0, false));
		run(200);
		zassert_equal(stub_state()->position, 1, "%d ms", ms);
		zassert_equal(rm_ble_take_failed(&b), ms > 500, "%d ms", ms);
	}
	zassert_false(rm_ble_take_failed(&b));
}

/* Never written, or written and not answered: shown, once. Without a pairing there is
 * no component to press for. */
ZTEST(rm_ble, test_a_dropped_press_is_shown)
{
	zassert_equal(rm_ble_input(&b, now, 0, true), -ENOTCONN);
	zassert_false(rm_ble_take_failed(&b));
	pair();
	air.hold = true;
	zassert_ok(tap(0));
	run(400);
	zassert_true(rm_ble_take_failed(&b), "no answer");
	air.hold = false;
	deliver_held(air.nheld);
	run(500);
	zassert_false(rm_ble_take_failed(&b));
	run(IDLE_MS + 100);
	zassert_false(air.connected);
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(500);
	zassert_false(rm_ble_take_failed(&b), "not yet");
	run(RM_INPUT_MAX_AGE_MS);
	zassert_true(rm_ble_take_failed(&b), "no link in its age");
	/* four taps fill the queue, and the fifth finds no room */
	for (int i = 0; i < 4; i++) {
		zassert_ok(rm_ble_input(&b, now, 0, true));
		zassert_ok(rm_ble_input(&b, now, 0, false));
	}
	zassert_false(rm_ble_take_failed(&b));
	zassert_equal(rm_ble_input(&b, now, 0, true), -ENOMEM);
	zassert_true(rm_ble_take_failed(&b));
}

/* The link comes back late in the press's second, and the answer after it: the press ran,
 * and nothing is shown. With no answer it is shown, once, and never written again. */
ZTEST(rm_ble, test_an_answer_past_the_age_still_counts)
{
	pair();
	for (int answered = 1; answered >= 0; answered--) {
		run(IDLE_MS + 100);
		zassert_false(air.connected);
		zassert_ok(rm_ble_input(&b, now, 0, true));
		zassert_ok(rm_ble_input(&b, now, 0, false));
		run(RM_INPUT_MAX_AGE_MS - 100);
		zassert_ok(connect());
		for (int i = 0; i < 9 && b.state != RM_BLE_READY; i++) {
			step();
		}
		zassert_equal(b.state, RM_BLE_READY);
		air.hold = true;
		run(200);
		zassert_equal(stub_state()->position, 2 - answered, "written in time");
		zassert_false(rm_ble_take_failed(&b), "not known yet");
		air.hold = false;
		if (answered != 0) {
			deliver_held(air.nheld);
		}
		air.nheld = 0;
		run(500);
		zassert_equal(rm_ble_take_failed(&b), answered == 0);
		zassert_equal(stub_state()->position, 2 - answered);
		zassert_equal(air.pressed_of[0], 2 - answered, "written once");
	}
}

/* Presses of 80 ms made with no link, which is ready again `at` ms after the first; the
 * answers are held back from there. */
static void taps_before_the_link(uint8_t first, uint8_t n, int at)
{
	run(IDLE_MS + 100);
	zassert_false(air.connected);
	for (uint8_t i = 0; i < n; i++) {
		zassert_ok(rm_ble_input(&b, now, (uint8_t)(first + i), true));
	}
	run(80);
	for (uint8_t i = 0; i < n; i++) {
		zassert_ok(rm_ble_input(&b, now, (uint8_t)(first + i), false));
	}
	run(at - 80 - 40);
	zassert_ok(connect());
	for (int i = 0; i < 9 && b.state != RM_BLE_READY; i++) {
		step();
	}
	zassert_equal(b.state, RM_BLE_READY);
	air.hold = true;
}

/* A tap whose *pressed* is written late in its second: its *released* is over a second old
 * when the answer comes, or fails to. It goes all the same. On a control with a long
 * press entry nothing would run without it. With no answer the press is shown as failed, and
 * the *released* does not run as the tap. */
ZTEST(rm_ble, test_a_late_tap_keeps_its_release)
{
	pair();
	memcpy(g.core.input_map[0],
	       ((const uint8_t[5]){ (uint8_t)(radiant_act_ble_slot(&g.core, LEVER_ADDR) |
					      RADIANT_ACT_PAT_LONG << 6),
				    0, 0xFF, RADIANT_ACT_A_STEP, 0xFF }), 5);
	g.core.map_used = 1u;
	for (int answered = 1; answered >= 0; answered--) {
		int released = air.released_of[0];

		taps_before_the_link(0u, 1u, 900);
		run(250);
		zassert_equal(air.pressed_of[0], 2 - answered);
		zassert_equal(air.released_of[0], released, "one write at a time");
		if (answered != 0) {
			deliver_held(air.nheld);
		}
		air.hold = false;
		air.nheld = 0;
		run(600);
		zassert_equal(air.released_of[0], released + 1, "the *released* is written");
		zassert_true(air.release_age > RM_INPUT_MAX_AGE_MS / 10, "age %u",
			     air.release_age);
		zassert_equal(rm_ble_take_failed(&b), answered == 0);
		zassert_equal(stub_state()->position, 1, "the answered tap ran, once");
		zassert_equal(b.q_n, 0u);
		/* an answer lost for good: the next one is taken for it, and two
		 * misses reset the link (rm_ble.c, the writes in flight) */
		zassert_equal(b.n.resets, answered != 0 ? 0u : 1u);
	}
}

/* Two controls. Both written in their second: both *released* go. The second never
 * written: nothing of it goes. The link lost meanwhile: nothing goes on the next one. */
ZTEST(rm_ble, test_late_taps_of_two_controls)
{
	pair();
	taps_before_the_link(2u, 2u, 700);
	run(200);
	deliver_held(air.nheld);
	run(250);
	zassert_equal(air.pressed_of[3], 1);
	zassert_equal(air.released_of[2] + air.released_of[3], 0);
	air.hold = false;
	deliver_held(air.nheld);
	run(100);
	zassert_equal(air.released_of[2], 1);
	zassert_equal(air.released_of[3], 1);
	zassert_false(rm_ble_take_failed(&b));

	taps_before_the_link(2u, 2u, 900);
	run(200);
	air.hold = false;
	deliver_held(air.nheld);
	run(100);
	zassert_equal(air.pressed_of[2], 2);
	zassert_equal(air.released_of[2], 2);
	zassert_equal(air.pressed_of[3], 1, "past its age, never written");
	zassert_equal(air.released_of[3], 1, "nor its *released*");
	zassert_true(rm_ble_take_failed(&b));

	taps_before_the_link(2u, 1u, 900);
	run(200);
	cut();
	air.hold = false;
	air.nheld = 0;
	zassert_equal(b.q_n, 0u);
	zassert_ok(rm_ble_input(&b, now, 3, true));
	zassert_ok(connect());
	run(200);
	zassert_equal(air.pressed_of[2], 3);
	zassert_equal(air.released_of[2], 2, "not on a new link");
}

/* A *released* that the stack refuses every time has an end. */
ZTEST(rm_ble, test_a_refused_release_has_an_end)
{
	pair();
	zassert_ok(rm_ble_input(&b, now, 2, true));
	run(50);
	air.refuse_input = true;
	zassert_ok(rm_ble_input(&b, now, 2, false));
	run(RM_INPUT_MAX_AGE_MS + (int)RM_BLE_QUEUE * RM_RETRY_MS - 50);
	zassert_equal(b.q_n, 1u);
	run(100);
	zassert_equal(b.q_n, 0u);
}

/* Four taps fill the queue and the join needs a place: the oldest tap goes whole. Its
 * *released* alone would run as a tap that the light has shown as failed. */
ZTEST(rm_ble, test_a_full_queue_drops_a_whole_tap)
{
	pair();
	run(IDLE_MS + 100);
	for (int i = 0; i < 4; i++) {
		zassert_ok(rm_ble_input(&b, now, 0, true));
		zassert_ok(rm_ble_input(&b, now, 0, false));
	}
	zassert_ok(connect());
	run(500);
	zassert_true(rm_ble_take_failed(&b));
	zassert_equal(air.pressed_of[0], 3);
	zassert_equal(air.released_of[0], 3);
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

/* A Control Point response past RM_RETRY_MS (was: a lost response, the
 * same write again, answered as a repeat). Owner ruling 23: a press whose
 * fate is unknown is never written again; ruling 28: one miss is no reset.
 * The *pressed* is written once and dropped at RM_RETRY_MS; its *released*
 * still goes on the same link and ends that press; the late answer is
 * drained. */
ZTEST(rm_ble, test_missed_press_not_resent)
{
	pair();
	b.keepalive_ms = 100000u;
	air.hold = true;
	zassert_ok(rm_ble_input(&b, now, 0, true));
	run(50);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(300);
	air.hold = false;
	deliver_held(air.nheld);
	run(200);
	zassert_equal(b.n.drained, 1u, "the pressed's late answer");
	zassert_equal(b.misses, 0u, "the release's answer");
	zassert_equal(air.pressed_of[0], 1, "the pressed written once, never again");
	zassert_equal(b.n.resends, 0u);
	zassert_equal(b.n.missed, 1u);
	zassert_equal(b.n.unknown, 1u);
	zassert_equal(b.n.resets, 0u, "one miss: no reset");
	zassert_true(air.connected);
	zassert_equal(stub_state()->position, 1, "it ran once; the release ended it");
	zassert_equal(b.q_n, 0u, "the release went");
}

/* The link lost with a write delivered and its answer not (was: the same
 * write on the next link, under its request sequence). Owner ruling 23:
 * its fate is unknown, so it is dropped with the link and never written
 * again; with nothing else queued the lever does not ask for the link. */
ZTEST(rm_ble, test_lost_link_drops_unknown_press)
{
	pair();
	air.cut_after_write = 1;
	zassert_ok(rm_ble_input(&b, now, 0, true));
	run(20);
	zassert_false(air.connected, "cut");
	zassert_true(air.writes >= 3, "the write arrived (description, RC, INPUT)");
	TC_PRINT("position after the cut: %u\n", stub_state()->position);
	zassert_equal(b.n.lost, 1u);
	zassert_equal(b.n.unknown, 1u, "dropped with the link");
	zassert_equal(b.q_n, 0u);
	zassert_false(air.advertising, "nothing queued asks for the link");
	zassert_ok(rm_ble_input(&b, now, 0, false), "a release with no press: nothing");
	zassert_equal(b.q_n, 0u);
	zassert_true(stub_state()->position <= 1u, "run once at most, never twice");
	zassert_equal(air.pressed_of[0], 1);
	/* the rider taps again: the next press makes the link and runs */
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_true(air.advertising && !air.call);
	zassert_ok(connect());
	run(100);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(200);
	zassert_equal(air.pressed_of[0], 2, "the new press, not the old one");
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

/* A button that something holds down in a bag: after hold_max_ms its *held* stop, the link
 * ends as with nobody there, and the lever sleeps with the button still down. No *released*
 * goes: with a double press entry it would run the short press. */
ZTEST(rm_ble, test_a_stuck_button_has_an_end)
{
	int64_t t0;
	int writes;

	pair();
	memcpy(g.core.input_map[0],
	       ((const uint8_t[5]){ (uint8_t)(radiant_act_ble_slot(&g.core, LEVER_ADDR) |
					      RADIANT_ACT_PAT_DOUBLE << 6), 0, 0xFF,
				    RADIANT_ACT_A_STEP, 0xFF }), 5);
	g.core.map_used = 1u;
	t0 = now;
	zassert_equal(b.hold_max_ms, 60000u);
	zassert_ok(rm_ble_input(&b, now, 0, true));
	run(59900);
	zassert_true(air.connected && b.down[0]);
	zassert_true(air.helds > 500, "%d", air.helds);
	while (!rm_ble_idle(&b)) {
		zassert_true(now - t0 < 60000 + IDLE_MS, "it has no end");
		step();
	}
	run(100);
	zassert_false(air.connected);
	writes = air.writes;
	run(60000);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(1000);
	zassert_equal(air.writes, writes);
	zassert_equal(air.released_of[0], 0);
	zassert_false(air.advertising);
	zassert_equal(stub_state()->position, 0);
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_ok(connect());
	run(50);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(1000);
	zassert_equal(stub_state()->position, 1, "let go: it works again");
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

/* A new pairing while the join is half done: the link ends there as a lost
 * one does - its join items, its writes in flight and its held controls go
 * at once (the disconnection then comes while advertising, which only
 * advertises), so nothing of the old join is left to go out, out of order,
 * on the next link. */
ZTEST(rm_ble, test_pair_while_joining_cleans_up)
{
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rm_ble_pair(&b, now));
	run(200);
	zassert_ok(connect());
	zassert_equal(b.state, RM_BLE_JOINING);
	run(20);                          /* a description step or two */
	zassert_equal(b.state, RM_BLE_JOINING);
	zassert_true(b.q_n != 0u && b.out, "a join step written, unanswered");
	(void)rm_ble_pair(&b, now);       /* the button again */
	zassert_equal(b.state, RM_BLE_ADVERTISING);
	zassert_equal(b.q_n, 0u, "the half-done join's items went");
	zassert_false(b.out);
	zassert_equal(b.fl_n, 0u, "nothing written on the old link is answered");
	zassert_true(air.want_disconnect);
	run(100);
	zassert_false(air.connected);
	zassert_true(air.advertising && air.call, "the call goes on");
	zassert_equal(b.state, RM_BLE_ADVERTISING);
	zassert_equal(b.q_n, 0u, "nothing waits for the next link");
	zassert_equal(air.requests, 0, "the old join never got to Request Control");
}

/* Joined, and called again, with nobody there: the old pairing stays, as it was
 * stored, and works (owner ruling 119). Until 2026-12-23 the call forgot it. */
ZTEST(rm_ble, test_a_call_that_fails_keeps_the_old_pairing)
{
	pair();
	zassert_equal(b.pair_end, RM_BLE_PAIR_JOINED);
	zassert_mem_equal(air.rec.peer, peer, sizeof(peer));
	run(50);
	(void)rm_ble_pair(&b, now);
	zassert_equal(rm_ble_input(&b, now, 0, true), -ENOTCONN, "no input in a call");
	run(100);
	zassert_true(air.advertising && air.call);
	run(RM_BLE_PAIR_MS);
	zassert_false(air.advertising);
	zassert_equal(b.pair_end, RM_BLE_PAIR_FAILED);
	zassert_true(air.rec.joined && b.r.joined);
	zassert_mem_equal(air.rec.peer, peer, sizeof(peer));
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_true(air.advertising && !air.call, "a press reconnects");
	zassert_ok(connect());
	run(200);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(200);
	zassert_equal(stub_state()->position, 1);
}

/* The old component connects to its lever whenever it advertises, so in a call
 * too: that link is ended, and the call goes on to its 30 s. */
ZTEST(rm_ble, test_the_old_component_does_not_take_the_call)
{
	int requests;

	pair();
	run(50);
	(void)rm_ble_pair(&b, now);
	run(100);
	requests = air.requests;
	for (int i = 0; i < 5; i++) {
		zassert_true(air.advertising && air.call, "%d", i);
		air.advertising = false;
		air.connected = true;
		rm_ble_connected(&b, now);
		radiant_ble_ecomp_connected(&e, LINK, LEVER_ADDR, true);
		rm_ble_ready(&b, now, false, peer);
		run(100);
		zassert_false(air.connected);
	}
	zassert_equal(air.requests, requests, "never joined again");
	zassert_equal(b.pair_end, RM_BLE_PAIR_RUNS);
	zassert_true(air.rec.joined);
}

/* The new pairing is one write of the record: up to it the old one is stored, from
 * it the new one. */
ZTEST(rm_ble, test_a_new_pairing_replaces_the_old_in_one_write)
{
	uint8_t old[RM_BLE_PEER_LEN];
	int persists;

	pair();
	run(50);
	memcpy(old, peer, sizeof(old));
	(void)rm_ble_pair(&b, now);
	run(100);
	persists = air.persists;
	peer[1] = 0xC1u;
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(connect());
	while (b.state != RM_BLE_READY) {
		zassert_equal(air.persists, persists, "nothing stored before the join");
		zassert_mem_equal(air.rec.peer, old, sizeof(old));
		step();
	}
	zassert_equal(air.persists, persists + 1);
	zassert_mem_equal(air.rec.peer, peer, sizeof(peer));
	zassert_equal(b.pair_end, RM_BLE_PAIR_JOINED);
	zassert_ok(tap(0));
	zassert_equal(stub_state()->position, 1);
}

/* The record of the new pairing cannot be written: *failed*, and the old one stays, in
 * RAM too, since main_ble.c removes every bond but that of the record in RAM. */
ZTEST(rm_ble, test_a_new_pairing_that_cannot_be_stored)
{
	uint8_t old[RM_BLE_PEER_LEN];

	pair();
	run(50);
	memcpy(old, peer, sizeof(old));
	(void)rm_ble_pair(&b, now);
	run(100);
	peer[1] = 0xC1u;
	air.fail_persist = 1;
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(connect());
	for (int i = 0; i < 300 && b.pair_end == RM_BLE_PAIR_RUNS; i++) {
		step();
	}
	zassert_equal(air.fail_persist, 0);
	zassert_equal(b.pair_end, RM_BLE_PAIR_FAILED);
	zassert_true(b.r.joined && air.rec.joined);
	zassert_mem_equal(b.r.peer, old, sizeof(old));
	zassert_mem_equal(air.rec.peer, old, sizeof(old));
	run(200);
	zassert_false(air.connected);
}

/* The first one that cannot be stored: failed, and the lever is unpaired. */
ZTEST(rm_ble, test_a_first_pairing_that_cannot_be_stored)
{
	air.fail_persist = 1;
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rm_ble_pair(&b, now));
	run(200);
	zassert_ok(connect());
	run(3000);
	zassert_equal(b.pair_end, RM_BLE_PAIR_FAILED);
	zassert_equal(b.r.joined, 0u);
	zassert_equal(rm_ble_input(&b, now, 0, true), -ENOTCONN);
}

/* Forgotten, and the record cannot be written at first: it is written later. */
ZTEST(rm_ble, test_a_forget_that_cannot_be_stored_at_first)
{
	pair();
	air.fail_persist = 3;
	rm_ble_forget(&b);
	zassert_true(air.rec.joined);
	run(5000);
	zassert_false(air.rec.joined);
}

/* The 12 s of a hold end the call, with nothing said and nothing replaced. */
ZTEST(rm_ble, test_a_call_is_stopped)
{
	pair();
	run(50);
	(void)rm_ble_pair(&b, now);
	run(100);
	rm_ble_pair_stop(&b);
	zassert_equal(b.pair_end, RM_BLE_PAIR_NONE);
	zassert_false(air.advertising);
	zassert_true(air.rec.joined);
	rm_ble_forget(&b);
	zassert_false(air.rec.joined || air.rec.have_peer);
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

/* Each input a new request sequence; the record reserves ahead of it. */
ZTEST(rm_ble, test_request_sequence)
{
	uint8_t seq;

	pair();
	seq = b.seq;
	zassert_ok(tap(0));
	zassert_equal((uint8_t)(b.seq - seq), 2u, "press and release");
	zassert_true((uint8_t)(air.rec.seq - b.seq) <= RM_BLE_SEQ_BLOCK,
		     "the stored end is ahead of every sequence used");
}

/* The lever restarts from its stored record, as after a power cycle, and
 * is reconnected by the component. */
static void reboot_and_press(uint8_t index)
{
	cut();
	lever_start(&air.rec);
	zassert_ok(rm_ble_input(&b, now, index, true));
	zassert_ok(connect());
	run(50);
	zassert_ok(rm_ble_input(&b, now, index, false));
	run(200);
}

/* Review 07: a reboot of the lever alone must not reuse a request
 * sequence: the component would answer the repeat and not run the press. */
ZTEST(rm_ble, test_reboot_keeps_request_sequence)
{
	pair();
	zassert_ok(tap(0));
	zassert_equal(stub_state()->position, 1);
	reboot_and_press(0);
	zassert_equal(stub_state()->position, 2, "the press after the reboot ran");
	zassert_equal(b.n.refused, 0u);
}

/* A block that could not be stored is stored at the next input, so that a restart after it
 * goes on past what was sent. The press goes all the same. */
ZTEST(rm_ble, test_a_block_not_stored_is_tried_again)
{
	int persists;

	pair();
	b.r.seq = b.seq;                /* the next input needs a new block */
	persists = air.persists;
	air.fail_persist = 1;
	zassert_ok(tap(0));
	zassert_equal(air.fail_persist, 0);
	zassert_equal(stub_state()->position, 1, "it went");
	zassert_true(air.persists > persists, "stored with the release");
	reboot_and_press(0);
	zassert_equal(stub_state()->position, 2, "the press after the reboot ran");
}

/* Review 07: nor go back on a control's press id: an older id fails the
 * component's new-press test. The first press after the reboot lies in the
 * forward half of the 8-bit window. */
ZTEST(rm_ble, test_reboot_keeps_press_ids)
{
	uint8_t last;

	pair();
	for (int i = 0; i < 3; i++) {
		zassert_ok(tap(0));
	}
	zassert_equal(stub_state()->position, 3);
	last = air.last_press;
	reboot_and_press(0);
	zassert_equal(stub_state()->position, 4, "the press after the reboot ran");
	zassert_true((uint8_t)(air.last_press - last) >= 1u &&
		     (uint8_t)(air.last_press - last) <= 127u,
		     "press id %u after %u", air.last_press, last);
}

/* Review 07: continuity is reserved in blocks, not written per press: many
 * presses across several blocks cost a few record writes, and a reboot
 * after them still lands. */
ZTEST(rm_ble, test_many_presses_then_reboot)
{
	int persists;
	uint8_t last;

	pair();
	persists = air.persists;
	for (int i = 0; i < 70; i++) {
		zassert_ok(tap(0));
		zassert_ok(tap(1));
	}
	zassert_equal(stub_state()->position, 0);
	zassert_true(air.persists - persists <= 16, "%d record writes for 140 taps",
		     air.persists - persists);
	last = air.last_press;
	reboot_and_press(0);
	zassert_equal(stub_state()->position, 1, "Increase after a reboot ran");
	zassert_true((uint8_t)(air.last_press - last) >= 1u &&
		     (uint8_t)(air.last_press - last) <= 127u);
	reboot_and_press(1);
	zassert_equal(stub_state()->position, 0, "Decrease after another reboot ran");
	zassert_equal(b.n.refused, 0u);
}

/* Review d55671e7 finding 05: restarts that each make only a tap the
 * component never hears (no link inside its age) reserve no press ids, so
 * however many come between, the press after them lies inside the
 * component's forward window (1..127) and runs. Two such restarts used to
 * put it 128 ahead, and every press after was ignored. Batching stays: the
 * record is written once for the block, not per press. */
ZTEST(rm_ble, test_offline_restarts_keep_press_ids_in_window)
{
	uint8_t seen;
	uint8_t seq_end;
	int persists;

	pair();
	zassert_ok(tap(0));
	zassert_equal(stub_state()->position, 1);
	seen = air.last_press;
	seq_end = air.rec.seq;
	for (int r = 0; r < 4; r++) {
		cut();
		lever_start(&air.rec);
		persists = air.persists;
		zassert_ok(rm_ble_input(&b, now, 0, true));
		zassert_ok(rm_ble_input(&b, now, 0, false));
		run(RM_INPUT_MAX_AGE_MS + 200);        /* never connected: expired */
		zassert_equal(air.persists, persists, "an unheard tap reserves nothing");
		zassert_equal(stub_state()->position, 1);
	}
	zassert_equal(air.rec.seq, seq_end, "nor request sequences");
	reboot_and_press(0);
	zassert_equal(stub_state()->position, 2, "the press after the restarts ran");
	zassert_true((uint8_t)(air.last_press - seen) >= 1u &&
		     (uint8_t)(air.last_press - seen) <= RM_BLE_PRESS_BLOCK,
		     "press id %u after %u", air.last_press, seen);
	persists = air.persists;
	for (int i = 0; i < 5; i++) {
		zassert_ok(tap(0));
	}
	zassert_equal(stub_state()->position, 7, "and every press after it");
	zassert_true(air.persists - persists <= 1, "one block, at most one record write");
	zassert_equal(b.n.refused, 0u);
}

/* An offline tap given up without a restart gives its press id back: taps
 * the component never hears do not run the ids ahead of its newest. */
ZTEST(rm_ble, test_expired_offline_tap_gives_back_press_id)
{
	uint8_t id;

	pair();
	zassert_ok(tap(0));
	run(IDLE_MS + 100);
	zassert_false(air.connected);
	id = b.press_id[0];
	for (int i = 0; i < 3; i++) {
		zassert_ok(rm_ble_input(&b, now, 0, true));
		zassert_ok(rm_ble_input(&b, now, 0, false));
		run(RM_INPUT_MAX_AGE_MS + 200);
		run(RM_BLE_RECONNECT_MS);
	}
	zassert_equal(b.press_id[0], id, "three unheard taps, no id used");
}

/* Review 07: a reconnection (no reboot) goes on from the counters in RAM:
 * the next sequence and the next press id, one each. */
ZTEST(rm_ble, test_reconnect_keeps_counters)
{
	uint8_t seq;
	uint8_t last;

	pair();
	zassert_ok(tap(0));
	seq = b.seq;
	last = air.last_press;
	run(IDLE_MS + 100);
	zassert_false(air.connected);
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_ok(connect());
	run(50);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(200);
	zassert_equal(stub_state()->position, 2);
	zassert_equal((uint8_t)(b.seq - seq), 2u);
	zassert_equal((uint8_t)(air.last_press - last), 1u);
}

/* Review 04: a tap queued while the link was down; the link comes back at
 * 900 ms and the first Request Control's response is lost, so the join ends
 * after 1.2 s. The tap is past its age at the write: never written. A fresh
 * tap then goes as usual. */
ZTEST(rm_ble, test_reconnect_drops_expired_tap)
{
	int inputs;

	pair();
	run(IDLE_MS + 100);
	zassert_false(air.connected);
	inputs = air.inputs;
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(900);
	zassert_ok(connect());
	air.lose_responses = 1;
	run(500);
	zassert_equal(b.state, RM_BLE_READY);
	zassert_equal(air.inputs, inputs, "no INPUT written");
	zassert_equal(stub_state()->position, 0, "the expired tap never moved the stub");
	zassert_equal(b.n.expired, 2u);
	zassert_ok(tap(0));
	zassert_equal(stub_state()->position, 1, "a fresh tap goes");
	zassert_equal(b.n.resets, 0u, "a late join answer holds back no INPUT");
}

/* Owner ruling 28 (replacing review 08's wait for a late answer, which
 * reset the link after a single miss): input A's response comes late, past
 * RM_RETRY_MS. A is a miss, dropped, and the link stays up; B goes at once.
 * Controls 2 and 3 have no default action on the stub, so no hold repeats. */
ZTEST(rm_ble, test_one_miss_no_reset_next_press_goes)
{
	pair();
	air.hold = true;
	zassert_ok(rm_ble_input(&b, now, 2, true));
	run(350);
	zassert_equal(b.n.missed, 1u);
	zassert_equal(b.misses, 1u);
	zassert_equal(b.n.resets, 0u, "one miss: no reset");
	zassert_true(air.connected);
	zassert_ok(rm_ble_input(&b, now, 3, true));
	run(20);
	zassert_equal(air.pressed_of[3], 1, "B written at once, not held for A's answer");
	air.hold = false;
	deliver_held(air.nheld);       /* A's late answer, then B's */
	run(50);
	zassert_equal(b.n.drained, 1u, "A's answer drained");
	zassert_equal(b.misses, 0u, "B's answer clears the count");
	zassert_equal(air.pressed_of[2], 1, "A never written again");
	zassert_ok(rm_ble_input(&b, now, 2, false));
	zassert_ok(rm_ble_input(&b, now, 3, false));
	run(300);
	zassert_equal(b.q_n, 0u);
	zassert_equal(b.n.resets, 0u);
	zassert_true(air.connected);
}

/* Two misses in a row reset the link, through the link's own end: neither
 * press is written again, and nothing is written on the dying link. */
ZTEST(rm_ble, test_two_misses_reset_link)
{
	int writes;

	pair();
	b.keepalive_ms = 100000u;
	air.hold = true;
	zassert_ok(rm_ble_input(&b, now, 2, true));
	run(350);
	zassert_equal(b.n.resets, 0u);
	zassert_ok(rm_ble_input(&b, now, 3, true));
	for (int i = 0; i < 40 && b.n.resets == 0u; i++) {
		step();
	}
	zassert_equal(b.n.missed, 2u);
	zassert_equal(b.n.resets, 1u, "the second miss in a row");
	zassert_true(b.resetting && air.connected, "asked for, not yet down");
	writes = air.writes;
	zassert_ok(rm_ble_input(&b, now, 0, true));   /* while it goes down */
	zassert_false(air.pending, "nothing written on the dying link");
	step();
	zassert_false(air.connected, "the link was reset");
	zassert_equal(air.writes, writes, "nothing written on the dying link");
	zassert_equal(b.misses, 0u, "a new count for the next link");
	zassert_false(b.resetting);
	air.hold = false;
	air.nheld = 0;
	zassert_true(air.advertising, "the queued press asks for the link");
	zassert_ok(connect());
	run(100);
	zassert_equal(air.pressed_of[0], 1, "the press never written goes, inside its age");
	zassert_equal(air.pressed_of[2], 1, "A never written again");
	zassert_equal(air.pressed_of[3], 1, "B never written again");
	zassert_equal(b.n.unknown, 2u);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(200);
	zassert_equal(stub_state()->position, 1);
	zassert_equal(b.q_n, 0u);
}

/* The lever listens at every event while an answer is awaited, and only then: from the
 * connection to the end of the join, and from a press to its answer. */
ZTEST(rm_ble, test_listens_while_an_answer_is_awaited)
{
	int listens;

	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rm_ble_pair(&b, now));
	run(200);
	zassert_false(air.listening, "no link");
	zassert_ok(connect());
	rm_ble_tick(&b, now);
	zassert_true(air.listening, "the join");
	run(3000);
	zassert_equal(b.state, RM_BLE_READY);
	zassert_false(air.listening, "joined, nothing awaited");
	zassert_equal(air.listens, 2);

	air.hold = true;
	for (int up = 0; up < 2; up++) {        /* pressed, then released */
		zassert_ok(rm_ble_input(&b, now, 0, up == 0));
		rm_ble_tick(&b, now);
		zassert_true(air.listening, "written");
		run(50);
		zassert_true(air.listening, "no answer yet");
		deliver_held(air.nheld);
		rm_ble_tick(&b, now);
		zassert_false(air.listening, "answered");
	}
	listens = air.listens;
	run(1000);
	zassert_equal(air.listens, listens, "nothing more to wait for");

	/* the glue's own question */
	b.listen_until = now + 100;
	run(50);
	zassert_true(air.listening);
	run(100);
	zassert_false(air.listening, "it does not wait for ever");
}

/* An answer that does not come: the lever sleeps again after the miss, unless more is
 * queued. The reset's new link is told afresh. */
ZTEST(rm_ble, test_listens_again_on_a_new_link)
{
	pair();
	step();
	zassert_false(air.listening);
	b.keepalive_ms = 100000u;
	air.lose_responses = 2;
	zassert_ok(rm_ble_input(&b, now, 2, true));
	run(350);
	zassert_equal(b.n.missed, 1u);
	zassert_false(air.listening, "given up");
	zassert_ok(rm_ble_input(&b, now, 3, true));
	step();
	zassert_true(air.listening);
	zassert_ok(rm_ble_input(&b, now, 0, true));     /* waits behind it */
	run(400);
	zassert_equal(b.n.resets, 1u);
	zassert_false(air.connected);
	zassert_false(air.listening);
	zassert_true(air.advertising, "the press left asks for the link");
	zassert_ok(connect());
	rm_ble_tick(&b, now);
	zassert_true(air.listening, "the new link starts with its latency");
	run(300);
	zassert_equal(b.state, RM_BLE_READY);
	zassert_false(air.listening);

	/* lost while it listens, and nothing waits */
	air.hold = true;
	zassert_ok(rm_ble_input(&b, now, 1, true));
	step();
	zassert_true(air.listening);
	cut();
	rm_ble_tick(&b, now);
	zassert_false(b.listening);
	zassert_false(air.listening);
}

/* A sleeping lever hears an answer 460 ms late (31 events of 15 ms), past RM_RETRY_MS:
 * the presses must miss nothing all the same. */
ZTEST(rm_ble, test_sleep_does_not_cost_an_answer)
{
	pair();
	step();
	air.sleep_ms = 460;
	for (int i = 0; i < 20; i++) {
		zassert_ok(tap((uint8_t)(i & 1)));
		run(170 + 30 * i);
	}
	zassert_equal(b.n.missed, 0u, "missed %u", b.n.missed);
	zassert_equal(b.n.resets, 0u);
	zassert_equal(air.inputs, 40);
}

/* The setting left out, as a controller without it: the lever works. */
ZTEST(rm_ble, test_no_listen_callback)
{
	b.io.listen = NULL;
	pair();
	zassert_ok(tap(0));
	zassert_equal(stub_state()->position, 1);
	zassert_equal(b.n.missed, 0u);
}

/* A response lost outright (the component never sent it), not late: the
 * next press still goes at once, but its own answer is drained in the lost
 * one's place (the answers name the opcode, not the write, so the lever
 * cannot tell them apart and never takes one for a write it may not
 * answer). That press misses too: two in a row, the link is reset. Neither
 * press is written again. */
ZTEST(rm_ble, test_lost_response_resets_on_next_miss)
{
	pair();
	b.keepalive_ms = 100000u;
	air.lose_responses = 1;
	zassert_ok(rm_ble_input(&b, now, 2, true));
	run(350);
	zassert_equal(b.n.missed, 1u);
	zassert_equal(b.n.resets, 0u, "one miss: no reset");
	zassert_ok(rm_ble_input(&b, now, 3, true));
	run(20);
	zassert_equal(air.pressed_of[3], 1, "the next press goes at once");
	zassert_equal(b.n.drained, 1u, "its answer, taken as the lost one's");
	run(320);
	zassert_equal(b.n.missed, 2u);
	zassert_equal(b.n.resets, 1u);
	run(20);
	zassert_false(air.connected);
	zassert_equal(air.pressed_of[2], 1);
	zassert_equal(air.pressed_of[3], 1);
	zassert_equal(b.q_n, 0u, "nothing of either press is left");
}

/* A response between two misses clears the count: miss, answer, miss is no
 * reset. A late answer alone (nothing written after it) clears it too. */
ZTEST(rm_ble, test_response_between_misses_clears_count)
{
	pair();
	b.keepalive_ms = 100000u;                       /* no *held* in the way */
	air.hold = true;
	zassert_ok(rm_ble_input(&b, now, 2, true));     /* A: missed */
	run(350);
	zassert_equal(b.misses, 1u);
	air.hold = false;
	deliver_held(air.nheld);                        /* A's late answer */
	zassert_equal(b.n.drained, 1u);
	zassert_equal(b.misses, 0u, "nothing else in flight: the late answer is A's");
	zassert_ok(rm_ble_input(&b, now, 3, true));     /* B: answered */
	run(50);
	zassert_equal(b.misses, 0u);
	air.hold = true;
	zassert_ok(rm_ble_input(&b, now, 3, false));    /* C: missed */
	run(350);
	zassert_equal(b.n.missed, 2u);
	zassert_equal(b.misses, 1u);
	zassert_equal(b.n.resets, 0u, "miss, answer, miss: no reset");
	zassert_true(air.connected);
	/* and a third miss right after C's is the second in a row */
	zassert_ok(rm_ble_input(&b, now, 0, true));
	run(350);
	zassert_equal(b.n.resets, 1u);
}

/* A late answer to a missed write while the next write is outstanding: it
 * is drained, in the order of the writes, never taken for the next one's;
 * the next one waits for its own, and the writes in flight end empty. */
ZTEST(rm_ble, test_late_response_harmless)
{
	pair();
	b.keepalive_ms = 100000u;
	air.hold = true;
	zassert_ok(rm_ble_input(&b, now, 2, true));     /* A */
	run(350);
	zassert_equal(air.nheld, 1, "A's answer, held back");
	zassert_ok(rm_ble_input(&b, now, 3, true));     /* B */
	run(20);
	zassert_equal(air.nheld, 2, "B's answer, held back");
	zassert_true(b.out);
	zassert_equal(b.fl_n, 2u, "A stale, B live");
	deliver_held(1);                                /* A's, late */
	zassert_equal(b.n.drained, 1u);
	zassert_true(b.out, "B still waits for its own answer");
	zassert_equal(b.q[b.q_head].control, 3u, "B is still the head");
	zassert_equal(b.misses, 1u, "B's could have been taken: the count stays");
	deliver_held(1);                                /* B's */
	zassert_false(b.out);
	zassert_equal(b.fl_n, 0u, "nothing left in flight");
	zassert_equal(b.misses, 0u);
	zassert_equal(b.n.missed, 1u);
	air.hold = false;
	zassert_ok(rm_ble_input(&b, now, 3, false));
	run(100);
	zassert_equal(b.q_n, 0u);
	zassert_equal(b.n.resets, 0u);
}

/* A *pressed* missed sends no *held* after it (shifting 3.4 rule 3): its
 * queued keep-alives go with it and none follow while the control stays
 * down. Its *released* still goes on the link. The next press of the
 * control sends keep-alives again. */
ZTEST(rm_ble, test_missed_press_no_keepalives)
{
	int helds;

	pair();
	b.keepalive_ms = 100u;
	air.hold = true;
	zassert_ok(rm_ble_input(&b, now, 2, true));
	run(350);
	zassert_equal(b.n.missed, 1u);
	air.hold = false;
	deliver_held(air.nheld);
	helds = air.helds;
	run(400);
	zassert_equal(air.helds, helds, "no keep-alive for a press not answered");
	zassert_equal(air.helds, 0);
	zassert_ok(rm_ble_input(&b, now, 2, false));
	run(100);
	zassert_equal(b.q_n, 0u, "the release went");
	zassert_ok(rm_ble_input(&b, now, 2, true));
	run(350);
	zassert_true(air.helds >= 2, "a new press keeps itself alive (%d)", air.helds);
	zassert_ok(rm_ble_input(&b, now, 2, false));
	run(100);
	zassert_equal(b.n.resets, 0u);
}

/* A join item missed goes again unchanged (the component stores the same
 * record, answers the same request): no reset on one miss. */
ZTEST(rm_ble, test_join_miss_resent)
{
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rm_ble_pair(&b, now));
	run(200);
	air.lose_responses = 1;
	zassert_ok(connect());
	for (int i = 0; i < 300 && b.state != RM_BLE_READY; i++) {
		step();
	}
	zassert_equal(b.state, RM_BLE_READY);
	/* The answer here is lost, not late: the copy written again is answered
	 * and its twin's answer (never coming) takes the next record's in its
	 * place, so each later record misses once too and goes again. Never two
	 * in a row: the join completes on the link, and Request Control (an
	 * opcode of its own) ends the skew. */
	TC_PRINT("join: missed %u resends %u describes %d\n", b.n.missed, b.n.resends,
		 air.describes);
	zassert_true(b.n.missed >= 1u);
	zassert_true(b.n.resends >= 1u, "the record again, unchanged");
	zassert_equal(b.n.resets, 0u);
	zassert_true(air.describes >= 5, "records 0, 1, 2 and 7, again where missed");
	zassert_ok(tap(0));
	zassert_equal(stub_state()->position, 1);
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

/* The call scan leaves the RadiANT master its slots until a remote calls,
 * and is dense only while calls are collected. */
ZTEST(rm_ble, test_call_scan_interval)
{
	static const uint8_t a1[7] = { 1, 1, 2, 3, 4, 5, 0xC0 };
	uint8_t out[7];
	struct eq_call c;

	eq_call_reset(&c);
	zassert_equal(eq_call_scan_interval(&c), EQ_CALL_SCAN_INTERVAL);
	zassert_true(EQ_CALL_SCAN_WINDOW * 10u <= EQ_CALL_SCAN_INTERVAL, "a tenth of the air");
	zassert_not_equal((EQ_CALL_SCAN_INTERVAL * 5u / 8u) % 250u, 0u,
			  "never in step with an 8190-count listener");
	eq_call_heard(&c, 100, a1);
	zassert_equal(eq_call_scan_interval(&c), EQ_CALL_SCAN_INTERVAL_FAST);
	zassert_equal(eq_call_decide(&c, 1100, out), EQ_CALL_TAKE);
	zassert_equal(eq_call_scan_interval(&c), EQ_CALL_SCAN_INTERVAL, "the next window");
}

/* After a link that was begun and not made, the bonded remotes are scanned for as densely
 * as calls are, and not for long. */
ZTEST(rm_ble, test_rescan_after_a_link_not_made)
{
	zassert_false(eq_rescan_fast(0u, 0u, false), "none yet");
	zassert_true(eq_rescan_fast(5000u, 5000u, true));
	zassert_true(eq_rescan_fast(5000u + EQ_RESCAN_MS - 1u, 5000u, true));
	zassert_false(eq_rescan_fast(5000u + EQ_RESCAN_MS, 5000u, true));
	zassert_true(eq_rescan_fast(10u, UINT32_MAX - 10u, true), "the counter comes round");
	zassert_true(EQ_RESCAN_MS <= RM_INPUT_MAX_AGE_MS, "no input lives longer");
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

/* A remote paired already calls for a new bond (dual-radio 5.5). */
static const uint8_t AGAIN_A[7] = { 1, 1, 2, 3, 4, 5, 0xC0 };
static const uint8_t AGAIN_B[7] = { 1, 1, 2, 3, 4, 6, 0xC0 };

/* The link of a call on link 1: encrypted at 1000, ended at `end`. */
static struct eq_again again_after(bool bonded, bool secured, int64_t end, uint8_t reason)
{
	struct eq_again a;

	eq_again_reset(&a);
	eq_again_linked(&a, 1, AGAIN_A, bonded);
	if (secured) {
		eq_again_secured(&a, 1000, 1);
	}
	eq_again_ended(&a, end, 1, reason);
	return a;
}

ZTEST(rm_ble, test_again_bond_goes_once)
{
	struct eq_again a = again_after(true, true, 1250, EQ_AGAIN_REASON);

	zassert_true(eq_again_take(&a, 4000, 40000, AGAIN_A));
	zassert_false(eq_again_take(&a, 4001, 40000, AGAIN_A), "one proof, one bond");
}

/* A stranger with the remote's address cannot encrypt the link. */
ZTEST(rm_ble, test_again_not_for_a_stranger)
{
	struct eq_again a = again_after(true, false, 250, EQ_AGAIN_REASON);

	zassert_false(eq_again_take(&a, 300, 40000, AGAIN_A), "never encrypted");
	/* nor can its own link, beside the remote's, end for it */
	eq_again_linked(&a, 1, AGAIN_A, true);
	eq_again_secured(&a, 1000, 1);
	eq_again_ended(&a, 1100, 2, EQ_AGAIN_REASON);
	zassert_false(eq_again_take(&a, 4000, 40000, AGAIN_A), "another link");
	eq_again_linked(&a, 1, AGAIN_A, true);
	eq_again_secured(&a, 1000, 2);
	eq_again_ended(&a, 1100, 1, EQ_AGAIN_REASON);
	zassert_false(eq_again_take(&a, 4000, 40000, AGAIN_A), "another link's encryption");
	/* and the proof is for its own address */
	a = again_after(true, true, 1250, EQ_AGAIN_REASON);
	zassert_false(eq_again_take(&a, 4000, 40000, AGAIN_B));
}

/* Out of range, ended by this side, a bad MIC: no proof. Nor a remote that stayed a
 * while, nor one that has just made its first bond. */
ZTEST(rm_ble, test_again_not_for_a_lost_link)
{
	static const uint8_t other[] = { 0x08, 0x16, 0x3D, 0x3E, 0x05, 0x15, 0x22 };
	struct eq_again a;

	for (size_t i = 0; i < ARRAY_SIZE(other); i++) {
		a = again_after(true, true, 1250, other[i]);
		zassert_false(eq_again_take(&a, 4000, 40000, AGAIN_A), "0x%02x", other[i]);
	}
	a = again_after(true, true, 1000 + EQ_AGAIN_AT_ONCE_MS + 1, EQ_AGAIN_REASON);
	zassert_false(eq_again_take(&a, 4000, 40000, AGAIN_A), "not at once");
	a = again_after(false, true, 1250, EQ_AGAIN_REASON);
	zassert_false(eq_again_take(&a, 4000, 40000, AGAIN_A), "a new bond");
}

/* The old bond stays when the call or the window is over. */
ZTEST(rm_ble, test_again_ends_with_the_window)
{
	struct eq_again a = again_after(true, true, 1250, EQ_AGAIN_REASON);

	zassert_false(eq_again_take(&a, 4000, EQ_AGAIN_LEFT_MS - 1, AGAIN_A), "no time left");
	a = again_after(true, true, 1250, EQ_AGAIN_REASON);
	zassert_false(eq_again_take(&a, 1250 + EQ_AGAIN_VALID_MS + 1, 40000, AGAIN_A), "old");
	a = again_after(true, true, 1250, EQ_AGAIN_REASON);
	eq_again_reset(&a);
	zassert_false(eq_again_take(&a, 4000, 40000, AGAIN_A), "the window closed");
	a = again_after(true, true, 1250, EQ_AGAIN_REASON);
	eq_again_linked(&a, 1, AGAIN_A, true);
	zassert_false(eq_again_take(&a, 4000, 40000, AGAIN_A), "a newer link");
}

/* rm_ble_idle(): the rm thread sleeps on it, so it is false whenever something has a time,
 * and true soon after. */
ZTEST(rm_ble, test_idle_only_with_nothing_to_do)
{
	zassert_true(rm_ble_idle(&b), "not paired");
	zassert_ok(rm_ble_pair(&b, now));
	zassert_false(rm_ble_idle(&b), "the call");
	run(RM_BLE_PAIR_MS + 100);
	zassert_true(rm_ble_idle(&b), "the call has ended");
	pair();
	zassert_false(rm_ble_idle(&b), "a link");
	run(IDLE_MS + 100);
	zassert_false(air.connected);
	zassert_true(rm_ble_idle(&b));

	/* a press, and nobody connects */
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_false(rm_ble_idle(&b), "advertising");
	run(RM_BLE_RECONNECT_MS + 100);
	zassert_equal(b.state, RM_BLE_IDLE);
	zassert_true(rm_ble_idle(&b), "given up, with its button still down");
	(void)rm_ble_input(&b, now, 0, false);
	run(100);
	zassert_true(rm_ble_idle(&b));

	/* a press after a long time */
	run(60000);
	zassert_ok(rm_ble_input(&b, now, 0, true));
	zassert_true(air.advertising, "at once");
	zassert_ok(connect());
	run(50);
	zassert_ok(rm_ble_input(&b, now, 0, false));
	run(200);
	zassert_equal(stub_state()->position, 1);
	run(IDLE_MS + 100);
	zassert_true(rm_ble_idle(&b));

	/* a record that could not be stored */
	air.fail_persist = 2;
	rm_ble_forget(&b);
	zassert_false(rm_ble_idle(&b), "the record is tried again");
	run(3000);
	zassert_equal(air.fail_persist, 0);
	zassert_true(rm_ble_idle(&b));
}
