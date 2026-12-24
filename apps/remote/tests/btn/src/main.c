/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote/tests/btn - a lever's buttons (rm_btn.h, owner ruling 119,
 * 2026-12-23): when a press is an input, when two are the combination, and the
 * edges of every hold. A look every 25 ms, as rm_buttons.c gives.
 *
 * Provenance: this project's own specification (docs/radiant-dual-radio.md 5.5).
 */
#include <string.h>

#include <zephyr/ztest.h>

#include "rm_btn.h"

#define LOOK 25

static const uint8_t FOUR[4] = { 0x10, 0x11, 0x12, 0x13 };  /* no chord */
static const uint8_t NO_CHORD[2] = { 0x09, 0x0C };
static const uint8_t TWO[2] = { 0x10, 0x11 };               /* a chord */

static struct rm_btn b;
static int64_t now;
static bool is_paired;

static struct {
	struct {
		int64_t t;
		uint8_t i;
		bool pressed;
	} in[64];
	int n;
	struct {
		int64_t t;
		enum rm_btn_do what;
	} did[16];
	int n_did;
} log_;

static void input(uint8_t i, bool pressed)
{
	zassert_true(log_.n < (int)ARRAY_SIZE(log_.in));
	log_.in[log_.n].t = now;
	log_.in[log_.n].i = i;
	log_.in[log_.n++].pressed = pressed;
}

static void did(enum rm_btn_do what)
{
	if (what != RM_BTN_NOTHING) {
		zassert_true(log_.n_did < (int)ARRAY_SIZE(log_.did));
		log_.did[log_.n_did].t = now;
		log_.did[log_.n_did++].what = what;
	}
}

static void start_down(uint8_t n, const uint8_t *functions, const bool *down)
{
	memset(&log_, 0, sizeof(log_));
	rm_btn_init(&b, n, true, functions, down, input);
}

static void start(uint8_t n, const uint8_t *functions)
{
	static const bool up[RM_BTN_MAX];

	start_down(n, functions, up);
}

static void set(uint8_t i, bool down)
{
	did(rm_btn_edge(&b, now, i, down, is_paired));
}

static void pass(int64_t ms)
{
	for (int64_t end = now + ms; now < end;) {
		now += MIN(LOOK, end - now);
		if (rm_btn_looks(&b)) {
			did(rm_btn_look(&b, now));
		} else if (b.n == 1u) {
			/* rm_buttons.c stops looking: nothing may be owed */
			zassert_false(b.sent[0] && now - b.t0[0] > RM_BTN_RELEASE_MS + LOOK);
		}
	}
}

static void before(void *f)
{
	(void)f;
	now = 100000;
	is_paired = true;
}

/* Input k: button i, pressed or released, at time t. */
#define IN(k, idx, down, at) do {                                                 \
		zassert_true(log_.n > (k), "only %d inputs", log_.n);             \
		zassert_equal(log_.in[k].i, (idx));                               \
		zassert_equal(log_.in[k].pressed, (down));                        \
		zassert_within(log_.in[k].t, (at), LOOK, "%d ms late",            \
			       (int)(log_.in[k].t - (at)));                       \
	} while (0)

#define DID(k, w, at) do {                                                        \
		zassert_true(log_.n_did > (k), "only %d", log_.n_did);            \
		zassert_equal(log_.did[k].what, (w));                             \
		zassert_within(log_.did[k].t, (at), LOOK);                        \
		zassert_true(log_.did[k].t >= (at));                              \
	} while (0)

ZTEST_SUITE(rm_btn, NULL, NULL, before, NULL, NULL);

/* No press waits for anything: it goes in the call that brings it. */
ZTEST(rm_btn, test_a_single_press_is_not_delayed)
{
	for (uint8_t n = 1; n <= 4u; n++) {
		start(n, FOUR);
		for (uint8_t i = 0; i < n; i++) {
			int k = log_.n;

			set(i, true);
			zassert_equal(log_.n, k + 1);
			zassert_true(log_.in[k].pressed);
			pass(80);
			set(i, false);
			zassert_equal(log_.n, k + 2);
			zassert_equal(log_.in[k + 1].t, now);
			pass(20);
		}
		zassert_equal(log_.n_did, 0);
	}
}

/* One button of several, however long: an input that goes on, and no pairing. */
ZTEST(rm_btn, test_one_button_of_four_never_pairs)
{
	start(4, FOUR);
	set(2, true);
	pass(40000);
	zassert_equal(log_.n, 1);
	set(2, false);
	zassert_equal(log_.n, 2);
	zassert_equal(log_.n_did, 0);
}

/* Two buttons at once: one press at most, its *released* within 0.2 s, 3 s pairing,
 * 12 s warning, 15 s forgotten, once. Nothing goes until both are up. */
ZTEST(rm_btn, test_two_buttons_pair_warn_forget)
{
	int64_t t;

	start(4, FOUR);
	set(0, true);
	t = now;
	pass(60);
	set(1, true);
	zassert_equal(log_.n, 1, "the second press is held back");
	pass(2950);
	IN(0, 0, true, t);
	IN(1, 0, false, t + 60 + RM_BTN_COMBO_MS);
	zassert_equal(log_.n_did, 0);
	pass(37000);
	DID(0, RM_BTN_PAIR, t + 60 + 3000);
	DID(1, RM_BTN_WARN, t + 60 + 12000);
	DID(2, RM_BTN_FORGET, t + 60 + 15000);
	set(1, false);
	pass(100);
	set(2, true);           /* a third while one of them is still down */
	pass(100);
	set(2, false);
	set(0, false);
	zassert_equal(log_.n_did, 3);
	zassert_equal(log_.n, 2, "one shift at most");
	set(0, true);
	zassert_equal(log_.n, 3, "and then as ever");
}

/* Let go at 2.9 s: nothing. At 3.1 s: pairing, and it goes on. */
ZTEST(rm_btn, test_edge_at_3_s)
{
	start(2, NO_CHORD);
	set(0, true);
	set(1, true);
	pass(2950);
	set(0, false);
	set(1, false);
	pass(1000);
	zassert_equal(log_.n_did, 0);
	set(0, true);
	set(1, true);
	pass(3050);
	set(1, false);
	pass(20000);            /* the other one alone never warns */
	set(0, false);
	zassert_equal(log_.n_did, 1);
	zassert_equal(log_.did[0].what, RM_BTN_PAIR);
	zassert_equal(log_.n, 4, "one press each time");
}

/* Let go while it warns: that is said, and nothing is forgotten. */
ZTEST(rm_btn, test_let_go_in_the_warning)
{
	static const int at[] = { 12050, 14950 };

	for (size_t k = 0; k < ARRAY_SIZE(at); k++) {
		start(2, NO_CHORD);
		set(0, true);
		set(1, true);
		pass(at[k]);
		set(0, false);
		set(1, false);
		pass(5000);
		zassert_equal(log_.n_did, 3);
		zassert_equal(log_.did[0].what, RM_BTN_PAIR);
		zassert_equal(log_.did[1].what, RM_BTN_WARN);
		zassert_equal(log_.did[2].what, RM_BTN_LET_GO);
	}
	/* before it warned: only the pairing, which stays open */
	start(2, NO_CHORD);
	set(0, true);
	set(1, true);
	pass(11950);
	set(0, false);
	set(1, false);
	pass(5000);
	zassert_equal(log_.n_did, 1);
}

/* Two quick presses that overlap a little are two presses: the second goes when the
 * first is let go. */
ZTEST(rm_btn, test_overlapping_presses_both_go)
{
	int64_t t;

	start(4, FOUR);
	set(0, true);
	pass(70);
	set(2, true);
	t = now;
	pass(30);
	set(0, false);
	zassert_equal(log_.n, 3);
	IN(1, 0, false, t + 30);
	IN(2, 2, true, t + 30);
	pass(60);
	set(2, false);
	zassert_equal(log_.n, 4);
	pass(5000);
	zassert_equal(log_.n_did, 0);

	/* the second one let go first: it was a press too */
	start(4, FOUR);
	set(0, true);
	pass(70);
	set(2, true);
	pass(50);
	set(2, false);
	zassert_equal(log_.n, 3);
	zassert_equal(log_.in[1].i, 2);
	zassert_true(log_.in[1].pressed);
	zassert_false(log_.in[2].pressed);
	set(0, false);
	zassert_equal(log_.n, 4);
}

/* A press during a hold that repeats (longer than 1 s) goes at once, and two such
 * never pair. */
ZTEST(rm_btn, test_a_press_during_a_long_hold)
{
	start(4, FOUR);
	set(0, true);
	pass(1050);
	set(2, true);
	zassert_equal(log_.n, 2);
	zassert_true(log_.in[1].pressed);
	pass(20000);
	set(2, false);
	set(0, false);
	zassert_equal(log_.n, 4);
	zassert_equal(log_.n_did, 0);
}

/* *Harder* and *easier* of a lever without a front button are the gear changer's
 * chord (shifting 3.5 rule 5): both go at once, both ways round, and a hold of them
 * ends both and pairs. */
ZTEST(rm_btn, test_the_chord_of_one_lever)
{
	for (uint8_t first = 0; first < 2u; first++) {
		start(2, TWO);
		set(first, true);
		pass(150);
		set(1u - first, true);
		zassert_equal(log_.n, 2, "both at once");
		zassert_true(log_.in[0].pressed && log_.in[1].pressed);
		pass(100);
		set(0, false);
		set(1, false);
		zassert_equal(log_.n, 4);
	}
	start(2, TWO);
	set(0, true);
	set(1, true);
	pass(300);
	zassert_equal(log_.n, 4, "both released");
	pass(3000);
	zassert_equal(log_.n, 4);
	zassert_equal(log_.n_did, 1);
	/* later than a chord may be: held back */
	start(2, TWO);
	set(0, true);
	pass(225);
	set(1, true);
	zassert_equal(log_.n, 1);
}

/* One button, unpaired: 3 s pairs. *released* goes before that. */
ZTEST(rm_btn, test_one_button_unpaired)
{
	int64_t t;

	is_paired = false;
	start(1, FOUR);
	set(0, true);
	t = now;
	pass(2950);
	zassert_equal(log_.n_did, 0);
	zassert_equal(log_.n, 2);
	IN(1, 0, false, t + RM_BTN_RELEASE_MS);
	zassert_true(log_.in[1].t <= t + 3000);
	pass(60000);
	set(0, false);
	DID(0, RM_BTN_PAIR, t + 3000);
	zassert_equal(log_.n_did, 1, "nothing at 15 s, no forgetting");
	zassert_equal(log_.n, 2);
}

/* One button, paired: 3 s only ends the repeats; 15 s pairs. */
ZTEST(rm_btn, test_one_button_paired)
{
	int64_t t;

	start(1, FOUR);
	set(0, true);
	t = now;
	pass(14950);
	zassert_equal(log_.n_did, 0);
	IN(1, 0, false, t + RM_BTN_RELEASE_MS);
	set(0, false);
	pass(1000);
	zassert_equal(log_.n_did, 0);
	set(0, true);
	t = now;
	is_paired = false;      /* it was, as the hold began */
	pass(60000);
	DID(0, RM_BTN_PAIR, t + 15000);
	set(0, false);
	zassert_equal(log_.n_did, 1);
	zassert_equal(log_.n, 4);
}

/* Down at power-on: nothing, for as long as it takes, until it was up. The others
 * work, and one of them with it is no combination. */
ZTEST(rm_btn, test_down_at_the_start)
{
	const bool down[4] = { true };

	start_down(4, FOUR, down);
	pass(20000);
	set(1, true);
	pass(20000);
	set(1, false);
	zassert_equal(log_.n, 2, "button 1");
	zassert_equal(log_.n_did, 0);
	set(0, false);
	zassert_equal(log_.n, 2);
	set(0, true);
	zassert_equal(log_.n, 3, "seen up: it works");
	set(0, false);

	start_down(1, FOUR, down);
	is_paired = false;
	pass(20000);
	set(0, false);
	zassert_equal(log_.n + log_.n_did, 0);
}

/* The looks stop for a while: a release may have gone unseen, so the time starts
 * again, and nothing is forgotten early. */
ZTEST(rm_btn, test_a_gap_starts_the_time_again)
{
	start(2, NO_CHORD);
	set(0, true);
	set(1, true);
	pass(11000);
	now += 600;
	did(rm_btn_look(&b, now));
	pass(14000);
	zassert_equal(log_.did[log_.n_did - 1].what, RM_BTN_WARN);
	pass(1100);
	zassert_equal(log_.did[log_.n_did - 1].what, RM_BTN_FORGET);
	zassert_equal(log_.n_did, 3, "it paired once");
}

/* A build without the holds: every edge is an input, as before. */
ZTEST(rm_btn, test_without_holds)
{
	static const bool up[4];

	memset(&log_, 0, sizeof(log_));
	rm_btn_init(&b, 4, false, FOUR, up, input);
	set(0, true);
	set(1, true);
	set(2, true);
	zassert_equal(log_.n, 3);
	zassert_false(rm_btn_looks(&b));
	now += 20000;
	did(rm_btn_look(&b, now));
	set(1, false);
	zassert_equal(log_.n, 4);
	zassert_equal(log_.n_did, 0);
}
