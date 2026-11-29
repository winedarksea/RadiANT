/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * test_profile_power.c - the Bicycle Power (0x0B) master's page scheduler and
 * its capped client seam (radiant_profile_power_set_ext()).
 *
 * The seam is the provenance glue's way onto this channel, and the decision
 * it carries is ONE CLIENT PAGE IN FOUR SLOTS, NEVER TWO BACK TO BACK, with a
 * worst gap of 1.00 s between pages 0x10. These tests assert the rule at slot
 * level, with a client that claims every slot it is offered, from every
 * phase of the 121-message cycle - a property of the worst slot over a long
 * run, as the FE-C master's 264-message interleave test argues - and the
 * three things the rule must not break: page 0x10's gap, pages 80/81 in
 * their slots, and how long a page held for the rotation can wait.
 *
 * And the zero-cost half: with no client installed, the bytes are the
 * engine's alone, checked against an oracle written from the page tables
 * rather than against the code under test.
 *
 * The client here is a test client; the provenance client arrives later.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_compat.h>
#include <radiant/radiant_profile_power.h>
#include <radiant/radiant_profile_sched.h>
#include <radiant/radiant_profile_telemetry.h>

#define CYCLE     RADIANT_PROFILE_TLM_CYCLE
/* Eight cycles: every phase of the cycle meets the page 80/81 pair several
 * times over, and a sweep of 121 start phases stays well under a second. */
#define RUN_SLOTS (CYCLE * 8u)
#define LONG_RUN  (CYCLE * 32u)

#define PAGE_STD    RADIANT_PROFILE_POWER_PAGE_STANDARD
#define CLIENT_PAGE 0xF5u /* a manufacturer-specific page, as provenance's */

/* 1.00 s in the channel period's own counts: 1/32768 s. */
#define ONE_SECOND_COUNTS 32768u

/* ── The test client ──────────────────────────────────────────────────── */

enum misbehave {
	MB_NONE = 0,
	MB_NESTED_NEXT,     /* claim() calls radiant_profile_power_next() */
	MB_NESTED_SET,      /* claim() tries to remove or replace itself */
	MB_NESTED_RESULT,   /* claim() reports its own slot as refused */
	MB_SENT_NESTED,     /* sent() calls radiant_profile_power_next() */
};

struct test_client {
	struct radiant_profile_power *pw;
	uint32_t start;       /* first slot it claims in */
	uint32_t permille;    /* claim probability per offer; 1000 = every one */
	uint8_t  page;        /* byte [0] it writes */
	enum misbehave mb;

	uint32_t offered;
	uint32_t claimed;
	uint32_t sent_ok;
	uint32_t sent_refused;
	int      nested_rc;
	enum radiant_profile_slot_kind nested_kind;
	bool     offered_now;
	uint32_t sent_slot[LONG_RUN];
	bool     sent_tx[LONG_RUN];
	uint32_t n_sent;
};

static struct test_client tc;
static struct test_client tc2;
static uint32_t cur_slot;
static uint32_t rng;

static uint32_t rnd(void)
{
	/* Numerical Recipes' LCG: reproducible, and nothing here needs more. */
	rng = rng * 1664525u + 1013904223u;
	return rng >> 8;
}

static bool tc_claim(uint32_t m, uint8_t *body, void *user)
{
	struct test_client *c = (struct test_client *)user;

	ARG_UNUSED(m);

	c->offered++;
	c->offered_now = true;

	if (c->mb == MB_NESTED_NEXT) {
		uint8_t inner[8];

		c->nested_kind = radiant_profile_power_next(c->pw, 0u, inner);
	} else if (c->mb == MB_NESTED_SET) {
		c->nested_rc = radiant_profile_power_set_ext(c->pw, NULL);
		zassert_equal(-EBUSY, c->nested_rc);
		c->nested_rc = radiant_profile_power_set_compat(c->pw, NULL);
	} else if (c->mb == MB_NESTED_RESULT) {
		radiant_profile_power_tx_result(c->pw, false);
	}

	if (cur_slot < c->start) {
		return false;
	}
	if (c->permille < 1000u && (rnd() % 1000u) >= c->permille) {
		return false;
	}
	memset(body, 0xA5, 8);
	body[0] = c->page;
	body[1] = (uint8_t)cur_slot;
	c->claimed++;
	return true;
}

static void tc_sent(bool transmitted, void *user)
{
	struct test_client *c = (struct test_client *)user;

	if (transmitted) {
		c->sent_ok++;
	} else {
		c->sent_refused++;
	}
	if (c->n_sent < ARRAY_SIZE(c->sent_slot)) {
		c->sent_slot[c->n_sent] = cur_slot;
		c->sent_tx[c->n_sent] = transmitted;
		c->n_sent++;
	}
	if (c->mb == MB_SENT_NESTED) {
		uint8_t inner[8];

		c->nested_kind = radiant_profile_power_next(c->pw, 0u, inner);
	}
}

static void tc_reset(struct test_client *c, struct radiant_profile_power *pw,
		     uint32_t start)
{
	memset(c, 0, sizeof(*c));
	c->pw = pw;
	c->start = start;
	c->permille = 1000u;
	c->page = CLIENT_PAGE;
	c->nested_rc = 1;
	c->nested_kind = RADIANT_PROFILE_SLOT_DATA;
}

static struct radiant_profile_power_ext tc_ext(struct test_client *c)
{
	struct radiant_profile_power_ext ext = {
		.claim = tc_claim,
		.sent = tc_sent,
		.user = c,
	};

	return ext;
}

/* ── The master and the runner ───────────────────────────────────────── */

static void power_cfg(struct radiant_profile_power_cfg *cfg, bool torque)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->id.hw_revision = 1u;
	cfg->id.manufacturer_id = 0x00FFu; /* the ANT+ development id */
	cfg->id.model_number = 0x0001u;
	cfg->id.sw_revision_main = 1u;
	cfg->id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg->id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg->pages[0] = PAGE_STD;
	cfg->n_pages = 1u;
	if (torque) {
		cfg->pages[1] = RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE;
		cfg->n_pages = 2u;
	}
}

static void power_up(struct radiant_profile_power *pw, bool torque)
{
	struct radiant_profile_power_cfg cfg;

	power_cfg(&cfg, torque);
	zassert_ok(radiant_profile_power_init(pw, &cfg));
}

enum tx_policy {
	TX_REPORT_OK,      /* every write taken, every result reported */
	TX_NO_REPORT,      /* every write taken, nothing reported */
	TX_REFUSE_CLIENT,  /* client writes before refuse_until refused */
	TX_RANDOM,         /* 10 % refused, 10 % unreported, rest taken */
};

struct run {
	uint32_t n;
	enum radiant_profile_slot_kind kind[LONG_RUN];
	uint8_t  body[LONG_RUN][8];
	bool     accepted[LONG_RUN];   /* the write went to the radio */
	bool     offered[LONG_RUN];    /* the client was asked */
	uint8_t  onair[LONG_RUN];      /* byte [0] actually on the air */
	bool     onair_client[LONG_RUN];
};

static struct run r;
static uint32_t refuse_until;

static void run(struct radiant_profile_power *pw, uint32_t slots,
		enum tx_policy pol)
{
	bool    prev_client = false;
	uint8_t prev_page = 0u;

	zassert_true(slots <= LONG_RUN);
	memset(&r, 0, sizeof(r));
	r.n = slots;

	for (uint32_t s = 0u; s < slots; s++) {
		enum radiant_profile_slot_kind kind;
		bool accepted = true;

		cur_slot = s;
		tc.offered_now = false;
		tc2.offered_now = false;
		radiant_profile_power_event(pw, 200u, 80u);
		kind = radiant_profile_power_next(pw, 0u, r.body[s]);
		r.kind[s] = kind;
		r.offered[s] = tc.offered_now || tc2.offered_now;
		zassert_not_equal(RADIANT_PROFILE_SLOT_IDLE, kind, "slot %u", s);

		switch (pol) {
		case TX_REPORT_OK:
			radiant_profile_power_tx_result(pw, true);
			break;
		case TX_NO_REPORT:
			break;
		case TX_REFUSE_CLIENT:
			accepted = !(kind == RADIANT_PROFILE_SLOT_CLIENT && s < refuse_until);
			radiant_profile_power_tx_result(pw, accepted);
			break;
		case TX_RANDOM: {
			uint32_t x = rnd() % 100u;

			if (x < 10u) {
				accepted = false;
				radiant_profile_power_tx_result(pw, false);
			} else if (x >= 20u) {
				radiant_profile_power_tx_result(pw, true);
			}
			break;
		}
		}

		r.accepted[s] = accepted;
		/* A refused write leaves the radio's buffer as it was: the slot
		 * carries the previous page again. */
		if (accepted) {
			prev_page = r.body[s][0];
			prev_client = kind == RADIANT_PROFILE_SLOT_CLIENT;
		}
		r.onair[s] = prev_page;
		r.onair_client[s] = prev_client;
	}
}

static bool is_client(uint32_t s)
{
	return r.kind[s] == RADIANT_PROFILE_SLOT_CLIENT;
}

/* A slot the engine offers a client at all: not page 80's, not page 81's. */
static bool offerable(uint32_t s)
{
	uint32_t m = s % CYCLE;

	return m != RADIANT_PROFILE_TLM_SLOT_PAGE_80 &&
	       m != RADIANT_PROFILE_TLM_SLOT_PAGE_81;
}

/* Worst gap, in slots, between successive pages `page` ON THE AIR. */
static uint32_t worst_gap(uint8_t page)
{
	uint32_t last = 0u;
	uint32_t worst = 0u;
	bool     seen = false;

	for (uint32_t s = 0u; s < r.n; s++) {
		if (r.onair[s] != page) {
			continue;
		}
		if (seen && (s - last) > worst) {
			worst = s - last;
		}
		seen = true;
		last = s;
	}
	zassert_true(seen);
	return worst;
}

/* The longest run of consecutive slots carrying no rotation (data) page: how
 * long a page served from the rotation - a calibration response, if one is
 * added - can be held off. */
static uint32_t longest_held(void)
{
	uint32_t run_len = 0u;
	uint32_t worst = 0u;

	for (uint32_t s = 0u; s < r.n; s++) {
		if (r.kind[s] == RADIANT_PROFILE_SLOT_DATA) {
			run_len = 0u;
			continue;
		}
		run_len++;
		if (run_len > worst) {
			worst = run_len;
		}
	}
	return worst;
}

/* Pages 80 and 81 where the cadence puts them, every cycle, and nowhere
 * else: an interval of exactly CYCLE slots. */
static void assert_common_pages_in_place(void)
{
	for (uint32_t s = 0u; s < r.n; s++) {
		uint32_t m = s % CYCLE;

		if (m == RADIANT_PROFILE_TLM_SLOT_PAGE_80) {
			zassert_equal(RADIANT_PROFILE_SLOT_COMMON_80, r.kind[s], "slot %u", s);
			zassert_equal(RADIANT_PROFILE_COMMON_PAGE_80, r.body[s][0]);
		} else if (m == RADIANT_PROFILE_TLM_SLOT_PAGE_81) {
			zassert_equal(RADIANT_PROFILE_SLOT_COMMON_81, r.kind[s], "slot %u", s);
			zassert_equal(RADIANT_PROFILE_COMMON_PAGE_81, r.body[s][0]);
		} else {
			zassert_not_equal(RADIANT_PROFILE_COMMON_PAGE_80, r.body[s][0]);
			zassert_not_equal(RADIANT_PROFILE_COMMON_PAGE_81, r.body[s][0]);
		}
	}
}

/*
 * The slot-level rule, on what the radio took: any two client writes at
 * least RADIANT_PROFILE_POWER_EXT_SPACING apart, so no four consecutive slots
 * hold two and no two are adjacent.
 */
static void assert_spacing_on_written(void)
{
	bool     seen = false;
	uint32_t last = 0u;

	for (uint32_t s = 0u; s < r.n; s++) {
		if (!is_client(s) || !r.accepted[s]) {
			continue;
		}
		if (seen) {
			zassert_true(s - last >= RADIANT_PROFILE_POWER_EXT_SPACING,
				     "client pages at %u and %u", last, s);
		}
		seen = true;
		last = s;
	}
	for (uint32_t s = 0u; s + 3u < r.n; s++) {
		uint32_t n = 0u;

		for (uint32_t k = 0u; k < 4u; k++) {
			n += (is_client(s + k) && r.accepted[s + k]) ? 1u : 0u;
		}
		zassert_true(n <= 1u, "%u client pages in slots %u..%u", n, s, s + 3u);
	}
}

/*
 * The other half of "enforced by the scheduler": a client claiming every
 * offer from slot `start` gets EXACTLY the slots the rule permits - the first
 * offerable slot at or after start, then the first offerable slot at least
 * four after each one. Neither more (the cap) nor fewer (an over-throttled
 * seam would make the 1-in-4 airtime figure a lie).
 */
static void assert_exactly_one_in_four(uint32_t start)
{
	uint32_t want = start;

	for (uint32_t s = 0u; s < r.n; s++) {
		while (!offerable(want)) {
			want++;
		}
		if (s == want) {
			zassert_true(is_client(s), "start %u: slot %u not claimed", start, s);
			want = s + RADIANT_PROFILE_POWER_EXT_SPACING;
		} else {
			zassert_false(is_client(s), "start %u: slot %u claimed", start, s);
		}
	}
}

static void assert_sent_accounting(void)
{
	/* One sent() per claim, except the run's last slot when nobody has
	 * reported it yet. */
	uint32_t open = (r.n != 0u && is_client(r.n - 1u)) ? 1u : 0u;

	zassert_true(tc.claimed == tc.sent_ok + tc.sent_refused ||
		     tc.claimed == tc.sent_ok + tc.sent_refused + open,
		     "claimed %u ok %u refused %u", tc.claimed, tc.sent_ok,
		     tc.sent_refused);
}

static void before_each(void *f)
{
	ARG_UNUSED(f);
	memset(&r, 0, sizeof(r));
	cur_slot = 0u;
	rng = 0x2B2Bu;
	refuse_until = 0u;
}

ZTEST_SUITE(radiant_profile_power, NULL, NULL, before_each, NULL, NULL);

/* ═══ The decision, as numbers ═══════════════════════════════════════════ */

ZTEST(radiant_profile_power, test_the_cap_is_the_decision_gates_and_fits_one_second)
{
	zassert_equal(4u, RADIANT_PROFILE_POWER_EXT_SPACING);
	zassert_equal(8182u, RADIANT_PROFILE_POWER_PERIOD);
	/* 4 x 8182 = 32728 counts = 0.9988 s: inside 1.00 s, with nothing to
	 * spare for a fifth slot. */
	zassert_true(RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD * RADIANT_PROFILE_POWER_PERIOD <=
		     ONE_SECOND_COUNTS);
	zassert_true((RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD + 1u) * RADIANT_PROFILE_POWER_PERIOD >
		     ONE_SECOND_COUNTS);
	zassert_equal(3u, RADIANT_PROFILE_POWER_EXT_MAX_HELD);
	zassert_equal(0xE0u, RADIANT_PROFILE_POWER_EXT_PAGE_FIRST);
	/* The client range sits above the compat pages. */
	zassert_true(RADIANT_PROFILE_COMPAT_PAGE_BEACON < RADIANT_PROFILE_POWER_EXT_PAGE_FIRST);
}

/* ═══ No client: the output is today's, byte for byte ═══════════════════ */

/* What a plain 0x10-only master transmits at slot s of a run in which
 * radiant_profile_power_event(200 W, 80 rpm) precedes every slot: written from
 * the page tables (docs/device-profiles.md section 3.1 and the common pages),
 * not from the code under test. */
static void oracle(uint32_t s, const struct radiant_profile_common_id *id,
		   uint8_t *out)
{
	uint32_t m = s % CYCLE;
	uint32_t events = s + 1u;
	uint32_t acc = (200u * events) & 0xFFFFu;

	if (m == RADIANT_PROFILE_TLM_SLOT_PAGE_80) {
		zassert_ok(radiant_profile_common_80(id, out));
		return;
	}
	if (m == RADIANT_PROFILE_TLM_SLOT_PAGE_81) {
		zassert_ok(radiant_profile_common_81(id, out));
		return;
	}
	out[0] = PAGE_STD;
	out[1] = (uint8_t)events;
	out[2] = 0xFFu;           /* pedal power: not reported */
	out[3] = 80u;             /* cadence */
	out[4] = (uint8_t)(acc & 0xFFu);
	out[5] = (uint8_t)(acc >> 8);
	out[6] = 200u;            /* instantaneous power, LE */
	out[7] = 0u;
}

static void assert_matches_oracle(void)
{
	struct radiant_profile_power_cfg cfg;

	power_cfg(&cfg, false);
	for (uint32_t s = 0u; s < r.n; s++) {
		uint8_t want[8];

		oracle(s, &cfg.id, want);
		zassert_mem_equal(want, r.body[s], 8u, "slot %u", s);
		zassert_true(r.accepted[s]);
	}
}

ZTEST(radiant_profile_power, test_no_client_output_is_byte_identical_to_the_engine_alone)
{
	struct radiant_profile_power pw;

	power_up(&pw, false);
	run(&pw, RUN_SLOTS, TX_NO_REPORT);
	assert_matches_oracle();

	/* A caller that reports results, even refusals, changes nothing
	 * while no client is installed. */
	power_up(&pw, false);
	rng = 7u;
	run(&pw, RUN_SLOTS, TX_RANDOM);
	{
		struct radiant_profile_power_cfg cfg;

		power_cfg(&cfg, false);
		for (uint32_t s = 0u; s < r.n; s++) {
			uint8_t want[8];

			oracle(s, &cfg.id, want);
			zassert_mem_equal(want, r.body[s], 8u, "slot %u", s);
		}
	}
}

ZTEST(radiant_profile_power, test_an_installed_client_that_declines_costs_nothing)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;

	power_up(&pw, false);
	tc_reset(&tc, &pw, UINT32_MAX); /* never claims */
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

	run(&pw, RUN_SLOTS, TX_REPORT_OK);
	assert_matches_oracle();

	/* Asked on every slot it may have - the compiled-in-but-idle case -
	 * and charged for none of them. */
	zassert_equal(RUN_SLOTS - 2u * (RUN_SLOTS / CYCLE), tc.offered);
	zassert_equal(0u, tc.claimed);
	zassert_equal(0u, tc.sent_ok + tc.sent_refused);
}

/* ═══ Every permitted slot claimed ══════════════════════════════════════ */

ZTEST(radiant_profile_power, test_every_permitted_slot_claimed_is_one_in_four_never_back_to_back)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;

	/* From every phase of the cycle, so the client meets the page 80/81
	 * pair from every side. */
	for (uint32_t start = 0u; start < CYCLE; start++) {
		power_up(&pw, false);
		tc_reset(&tc, &pw, start);
		ext = tc_ext(&tc);
		zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

		run(&pw, RUN_SLOTS, TX_REPORT_OK);

		assert_spacing_on_written();
		assert_exactly_one_in_four(start);
		assert_common_pages_in_place();
		assert_sent_accounting();
		zassert_equal(tc.claimed, tc.sent_ok);
		zassert_equal(0u, tc.sent_refused);

		for (uint32_t s = 0u; s < r.n; s++) {
			if (is_client(s)) {
				zassert_equal(CLIENT_PAGE, r.body[s][0]);
				zassert_equal((uint8_t)s, r.body[s][1]);
			}
		}
	}

	/* And once over a long run, where the share is measured: one in four
	 * of the slots the engine offers, to within the phase at the ends. */
	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
	run(&pw, LONG_RUN, TX_REPORT_OK);
	assert_spacing_on_written();
	assert_exactly_one_in_four(0u);
	{
		uint32_t n = 0u;

		for (uint32_t s = 0u; s < r.n; s++) {
			n += is_client(s) ? 1u : 0u;
		}
		zassert_true(n * 4u <= LONG_RUN, "%u of %u", n, LONG_RUN);
		/* 119 offerable slots a cycle, 30 claims a cycle. */
		zassert_equal(30u * (LONG_RUN / CYCLE), n, "%u", n);
	}
}

ZTEST(radiant_profile_power, test_the_worst_power_page_gap_is_one_second)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint32_t                         worst_any = 0u;

	/* The baseline: no client, the 80/81 pair alone - 0.75 s. */
	power_up(&pw, false);
	run(&pw, RUN_SLOTS, TX_REPORT_OK);
	zassert_equal(3u, worst_gap(PAGE_STD));

	for (uint32_t start = 0u; start < CYCLE; start++) {
		uint32_t gap;

		power_up(&pw, false);
		tc_reset(&tc, &pw, start);
		ext = tc_ext(&tc);
		zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
		run(&pw, RUN_SLOTS, TX_REPORT_OK);

		gap = worst_gap(PAGE_STD);
		zassert_true(gap <= RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD,
			     "start %u gap %u", start, gap);
		zassert_true(gap * RADIANT_PROFILE_POWER_PERIOD <= ONE_SECOND_COUNTS,
			     "start %u gap %u slots", start, gap);
		worst_any = MAX(worst_any, gap);
	}

	/* The bound is reached, not just respected: some phase puts a client
	 * page against the 80/81 pair. */
	zassert_equal(RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD, worst_any);
}

/*
 * Calibration page 1 and pages 80/81, with every permitted slot claimed.
 *
 * Pages 80 and 81 keep messages 119 and 120 of every cycle: the client is
 * never offered either. A calibration response is not implemented on this
 * master; whatever serves one through the rotation is held off at most
 * RADIANT_PROFILE_POWER_EXT_MAX_HELD slots (client, 80, 81: 0.75 s) instead
 * of two (80, 81), because no two client pages fit in one such run.
 */
ZTEST(radiant_profile_power, test_pages_80_81_and_a_held_page_keep_their_bounds)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint32_t                         worst_any = 0u;

	power_up(&pw, false);
	run(&pw, RUN_SLOTS, TX_REPORT_OK);
	assert_common_pages_in_place();
	zassert_equal(2u, longest_held());

	for (uint32_t start = 0u; start < CYCLE; start++) {
		uint32_t held;

		power_up(&pw, false);
		tc_reset(&tc, &pw, start);
		ext = tc_ext(&tc);
		zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
		run(&pw, RUN_SLOTS, TX_REPORT_OK);

		assert_common_pages_in_place();
		zassert_equal(CYCLE, worst_gap(RADIANT_PROFILE_COMMON_PAGE_80));
		zassert_equal(CYCLE, worst_gap(RADIANT_PROFILE_COMMON_PAGE_81));

		held = longest_held();
		zassert_true(held <= RADIANT_PROFILE_POWER_EXT_MAX_HELD,
			     "start %u held %u", start, held);
		worst_any = MAX(worst_any, held);
	}
	zassert_equal(RADIANT_PROFILE_POWER_EXT_MAX_HELD, worst_any);
}

/*
 * A torque meter's rotation (0x10 and 0x12 alternating) is outside the 1.00 s
 * statement: its baseline worst gap is already four slots, and two client
 * pages CAN sit in one gap there - 0x12, client, 0x10, 80, 81, client, 0x12 -
 * so either page's worst gap grows by two slots (1.50 s), never more. The
 * bound is asserted and shown to be reached, so a change to the rule shows.
 */
ZTEST(radiant_profile_power, test_a_two_page_rotation_loses_at_most_one_slot)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint32_t                         base_std;
	uint32_t                         base_torque;
	uint32_t                         worst_any = 0u;

	power_up(&pw, true);
	run(&pw, RUN_SLOTS, TX_REPORT_OK);
	base_std = worst_gap(PAGE_STD);
	base_torque = worst_gap(RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE);

	for (uint32_t start = 0u; start < CYCLE; start++) {
		power_up(&pw, true);
		tc_reset(&tc, &pw, start);
		ext = tc_ext(&tc);
		zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
		run(&pw, RUN_SLOTS, TX_REPORT_OK);

		assert_spacing_on_written();
		assert_common_pages_in_place();
		zassert_true(worst_gap(PAGE_STD) <= base_std + 2u, "start %u", start);
		zassert_true(worst_gap(RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE) <=
			     base_torque + 2u, "start %u", start);
		zassert_true(longest_held() <= RADIANT_PROFILE_POWER_EXT_MAX_HELD);
		worst_any = MAX(worst_any, worst_gap(PAGE_STD));
		worst_any = MAX(worst_any,
				worst_gap(RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE));
	}
	zassert_equal(4u, base_std);
	zassert_equal(4u, base_torque);
	zassert_equal(6u, worst_any);
}

/* ═══ sent() and the radio's verdict ═══════════════════════════════════ */

ZTEST(radiant_profile_power, test_a_refused_transmit_leaks_no_slot)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint32_t                         refused = 0u;

	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

	/* Every client write refused for the first 300 slots: none counts
	 * against the cap, so the client is offered - and takes - every slot
	 * the engine offers, and none of its pages reaches the air. */
	refuse_until = 300u;
	run(&pw, RUN_SLOTS, TX_REFUSE_CLIENT);

	for (uint32_t s = 0u; s < refuse_until; s++) {
		zassert_equal(offerable(s), is_client(s), "slot %u", s);
		zassert_false(r.onair_client[s], "slot %u", s);
		refused += is_client(s) ? 1u : 0u;
	}
	zassert_equal(refused, tc.sent_refused);
	/* Each sent(false) in the slot it was refused in, not later. */
	for (uint32_t i = 0u; i < refused; i++) {
		zassert_false(tc.sent_tx[i]);
		zassert_true(is_client(tc.sent_slot[i]));
	}

	/* From slot 300 the first write is taken at once - the refusals
	 * left no spacing debt - and the rule resumes from it. */
	zassert_true(is_client(refuse_until) && r.accepted[refuse_until]);
	assert_spacing_on_written();
	for (uint32_t s = refuse_until + 1u; s < refuse_until + 4u; s++) {
		zassert_false(is_client(s), "slot %u", s);
	}
	zassert_true(is_client(refuse_until + 4u));
	assert_sent_accounting();
	assert_common_pages_in_place();
}

ZTEST(radiant_profile_power, test_one_refusal_then_the_next_slot)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint8_t                          body[8];

	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

	cur_slot = 0u;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
	radiant_profile_power_tx_result(&pw, false);
	zassert_equal(1u, tc.sent_refused);
	zassert_equal(0u, tc.sent_ok);

	/* A second verdict for the same slot changes nothing. */
	radiant_profile_power_tx_result(&pw, true);
	zassert_equal(1u, tc.sent_refused);
	zassert_equal(0u, tc.sent_ok);

	cur_slot = 1u;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
	radiant_profile_power_tx_result(&pw, true);
	zassert_equal(1u, tc.sent_ok);

	for (cur_slot = 2u; cur_slot < 5u; cur_slot++) {
		zassert_equal(RADIANT_PROFILE_SLOT_DATA,
			      radiant_profile_power_next(&pw, 0u, body));
		zassert_equal(PAGE_STD, body[0]);
		radiant_profile_power_tx_result(&pw, true);
	}
	cur_slot = 5u;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
}

ZTEST(radiant_profile_power, test_an_unreported_slot_counts_as_transmitted)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint32_t                         i = 0u;

	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

	run(&pw, RUN_SLOTS, TX_NO_REPORT);

	/* The cap is charged exactly as if every result had been "sent"... */
	assert_spacing_on_written();
	assert_exactly_one_in_four(0u);
	zassert_equal(0u, tc.sent_refused);

	/* ...and each sent(true) arrives from the next slot's next(). */
	for (uint32_t s = 0u; s + 1u < r.n; s++) {
		if (!is_client(s)) {
			continue;
		}
		zassert_true(i < tc.n_sent);
		zassert_equal(s + 1u, tc.sent_slot[i], "claim at %u", s);
		zassert_true(tc.sent_tx[i]);
		i++;
	}
	assert_sent_accounting();
}

/*
 * The radio repeats its last page when a write is refused. A client page
 * left in the buffer by a refusal in the slot after it is on the air twice,
 * which the seam cannot undo, but it counts the repeat: the next client page
 * waits four slots from the repeat, not from the original.
 */
ZTEST(radiant_profile_power, test_a_refused_write_after_a_client_page_counts_its_repeat)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint8_t                          body[8];

	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

	cur_slot = 0u;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
	radiant_profile_power_tx_result(&pw, true);

	cur_slot = 1u;
	zassert_equal(RADIANT_PROFILE_SLOT_DATA, radiant_profile_power_next(&pw, 0u, body));
	radiant_profile_power_tx_result(&pw, false); /* client page repeats */

	for (cur_slot = 2u; cur_slot < 5u; cur_slot++) {
		tc.offered_now = false;
		zassert_equal(RADIANT_PROFILE_SLOT_DATA,
			      radiant_profile_power_next(&pw, 0u, body));
		zassert_false(tc.offered_now, "slot %u", cur_slot);
		radiant_profile_power_tx_result(&pw, true);
	}
	cur_slot = 5u;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
}

/* Seeded refusals, unreported results and a client claiming 70 % of its
 * offers: on the air, every new client page is at least four slots from the
 * last client page the radio actually carried, repeats included. */
ZTEST(radiant_profile_power, test_random_refusals_keep_the_rule_on_the_air)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;

	for (uint32_t seed = 1u; seed <= 8u; seed++) {
		uint32_t written_ok = 0u;
		uint32_t written_refused = 0u;

		power_up(&pw, false);
		tc_reset(&tc, &pw, 0u);
		tc.permille = 700u;
		ext = tc_ext(&tc);
		zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
		rng = seed * 2654435761u;
		run(&pw, LONG_RUN, TX_RANDOM);

		for (uint32_t s = 0u; s < r.n; s++) {
			if (!is_client(s)) {
				continue;
			}
			if (r.accepted[s]) {
				written_ok++;
			} else {
				written_refused++;
				continue;
			}
			for (uint32_t k = 1u; k < RADIANT_PROFILE_POWER_EXT_SPACING && k <= s; k++) {
				zassert_false(r.onair_client[s - k],
					      "seed %u: client page at %u, %u on air at %u",
					      seed, s, r.onair[s - k], s - k);
			}
		}
		assert_common_pages_in_place();
		assert_sent_accounting();
		zassert_equal(written_refused, tc.sent_refused, "seed %u", seed);
		zassert_true(tc.sent_ok == written_ok || tc.sent_ok + 1u == written_ok,
			     "seed %u", seed);
		zassert_true(written_ok > 0u && written_refused > 0u);
	}
}

/* ═══ A misbehaving client gets no more than the cap ═══════════════════ */

ZTEST(radiant_profile_power, test_a_client_page_outside_the_range_is_refused_and_told)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;

	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	tc.page = PAGE_STD; /* forging a power page */
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

	run(&pw, RUN_SLOTS, TX_REPORT_OK);

	/* Not one byte of it goes out: the rotation rebuilt every body. */
	assert_matches_oracle();
	zassert_equal(tc.claimed, tc.sent_refused);
	zassert_equal(0u, tc.sent_ok);
	/* Told in the slot itself, and asked again in the next. */
	for (uint32_t i = 0u; i < tc.n_sent; i++) {
		zassert_false(tc.sent_tx[i]);
	}
	zassert_equal(RUN_SLOTS - 2u * (RUN_SLOTS / CYCLE), tc.offered);

	/* The compat pages and the common pages are refused alike. */
	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	tc.page = RADIANT_PROFILE_COMPAT_PAGE_BEACON;
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
	run(&pw, CYCLE, TX_REPORT_OK);
	assert_matches_oracle();

	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	tc.page = RADIANT_PROFILE_COMMON_PAGE_80;
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
	run(&pw, CYCLE, TX_REPORT_OK);
	assert_matches_oracle();
}

ZTEST(radiant_profile_power, test_a_client_calling_back_in_is_refused)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	static const enum misbehave modes[] = {
		MB_NESTED_NEXT, MB_NESTED_SET, MB_NESTED_RESULT, MB_SENT_NESTED,
	};

	for (size_t i = 0u; i < ARRAY_SIZE(modes); i++) {
		power_up(&pw, false);
		tc_reset(&tc, &pw, 0u);
		tc.mb = modes[i];
		ext = tc_ext(&tc);
		zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

		run(&pw, RUN_SLOTS, TX_REPORT_OK);

		/* Whatever it tried, the rule and the 80/81 pair held and it
		 * stayed installed. */
		assert_spacing_on_written();
		assert_exactly_one_in_four(0u);
		assert_common_pages_in_place();
		zassert_equal(tc.claimed, tc.sent_ok, "mode %d", modes[i]);
		if (modes[i] == MB_NESTED_NEXT || modes[i] == MB_SENT_NESTED) {
			zassert_equal(RADIANT_PROFILE_SLOT_IDLE, tc.nested_kind);
		}
		if (modes[i] == MB_NESTED_SET) {
			zassert_equal(-EBUSY, tc.nested_rc);
		}
	}
}

/* Removing and reinstalling a client - or swapping in another - does not
 * reset the spacing: the last client page may still be on the air. */
ZTEST(radiant_profile_power, test_reinstalling_a_client_does_not_reset_the_spacing)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	struct radiant_profile_power_ext ext2;
	uint8_t                          body[8];

	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	tc_reset(&tc2, &pw, 0u);
	ext = tc_ext(&tc);
	ext2 = tc_ext(&tc2);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

	cur_slot = 0u;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));

	/* Swapped before the verdict: the old client's claim still counts
	 * against the cap, and neither client hears about it. */
	zassert_ok(radiant_profile_power_set_ext(&pw, NULL));
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext2));
	radiant_profile_power_tx_result(&pw, true);
	zassert_equal(0u, tc.sent_ok + tc.sent_refused);
	zassert_equal(0u, tc2.sent_ok + tc2.sent_refused);

	for (cur_slot = 1u; cur_slot < 4u; cur_slot++) {
		zassert_equal(RADIANT_PROFILE_SLOT_DATA,
			      radiant_profile_power_next(&pw, 0u, body));
		radiant_profile_power_tx_result(&pw, true);
	}
	zassert_equal(0u, tc2.offered);

	cur_slot = 4u;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
	zassert_equal(1u, tc2.offered);
	radiant_profile_power_tx_result(&pw, true);
	zassert_equal(1u, tc2.sent_ok);

	/* Slots with no client installed still count toward the spacing. */
	zassert_ok(radiant_profile_power_set_ext(&pw, NULL));
	for (cur_slot = 5u; cur_slot < 8u; cur_slot++) {
		zassert_equal(RADIANT_PROFILE_SLOT_DATA,
			      radiant_profile_power_next(&pw, 0u, body));
	}
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext2));
	cur_slot = 8u;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
}

/* ═══ One client seam: no silent replacement, compat excluded ══════════ */

ZTEST(radiant_profile_power, test_a_second_client_install_is_refused)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	struct radiant_profile_power_ext ext2;
	struct radiant_profile_power_ext bad;

	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	tc_reset(&tc2, &pw, 0u);
	ext = tc_ext(&tc);
	ext2 = tc_ext(&tc2);

	bad = ext;
	bad.sent = NULL;
	zassert_equal(-EINVAL, radiant_profile_power_set_ext(&pw, &bad));
	bad = ext;
	bad.claim = NULL;
	zassert_equal(-EINVAL, radiant_profile_power_set_ext(&pw, &bad));
	zassert_equal(-EINVAL, radiant_profile_power_set_ext(NULL, &ext));
	zassert_ok(radiant_profile_power_set_ext(&pw, NULL)); /* nothing to remove */

	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
	zassert_equal(-EBUSY, radiant_profile_power_set_ext(&pw, &ext2));
	zassert_equal(-EBUSY, radiant_profile_power_set_ext(&pw, &ext));

	/* The first client is still the one asked. */
	run(&pw, CYCLE, TX_REPORT_OK);
	zassert_true(tc.claimed > 0u);
	zassert_equal(0u, tc2.offered);

	/* Removed first, the second installs. */
	zassert_ok(radiant_profile_power_set_ext(&pw, NULL));
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext2));
}

ZTEST(radiant_profile_power, test_provenance_then_compat_is_refused_at_init)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	struct radiant_profile_compat    pc;
	static uint8_t                   sentinel;

	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

	/* Refused before the compat object is touched at all. */
	memset(&pc, 0, sizeof(pc));
	pc.cfg.user = &sentinel;
	zassert_equal(-EBUSY, radiant_profile_power_set_compat(&pw, &pc));
	zassert_equal_ptr(&sentinel, pc.cfg.user);
	zassert_is_null(pw.compat);

	/* Turning compat "off" does not remove the capped client. */
	zassert_ok(radiant_profile_power_set_compat(&pw, NULL));
	zassert_true(pw.have_ext);

	run(&pw, RUN_SLOTS, TX_REPORT_OK);
	assert_exactly_one_in_four(0u);
	assert_common_pages_in_place();
}

/* A compat layer the attach refuses is no longer left half-installed: the
 * master keeps transmitting plain pages and the seam stays free. */
ZTEST(radiant_profile_power, test_a_refused_compat_attach_installs_nothing)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	struct radiant_profile_compat    pc;

	power_up(&pw, false);
	memset(&pc, 0, sizeof(pc)); /* not armed */
	zassert_equal(-ENOTSUP, radiant_profile_power_set_compat(&pw, &pc));
	zassert_is_null(pw.compat);

	run(&pw, RUN_SLOTS, TX_NO_REPORT);
	assert_matches_oracle();

	tc_reset(&tc, &pw, 0u);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
}
