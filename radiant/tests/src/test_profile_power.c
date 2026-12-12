/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * test_profile_power.c - the Bicycle Power (0x0B) master's page scheduler and
 * its capped client seam (radiant_profile_power_set_ext()).
 *
 * The seam is the provenance glue's way onto this channel. It enforces
 * docs/radiant-provenance-spec.md 12.3.12's rules C1 to C5 (one client page in any
 * four slots; page 0x10 twice in any four, so none beside the 80/81 pair;
 * pages 80/81 fixed; calibration first; a declined slot to the rotation)
 * under the decision gate's 1.00 s power-page ceiling. These tests assert
 * them at slot level with a client that claims every slot it is offered,
 * from every phase of the 121-message cycle and over more than 10,000 slots
 * - a property of the worst slot over a long run, as the FE-C master's
 * 264-message interleave test argues.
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
/* At least 10,000 slots on native_sim, as docs/radiant-provenance-spec.md 12.3.12
 * asks. The run arrays are about 300 KB there; on a DK (package 5 runs
 * radiant/tests on hardware) the run is four cycles so they fit. */
#if defined(CONFIG_ARCH_POSIX)
#define LONG_RUN  (CYCLE * 83u)
#else
#define LONG_RUN  (CYCLE * 4u)
/* run() keeps every slot in arrays of LONG_RUN, so on hardware the eight-cycle
 * runs shrink to four. Four still meets the page 80/81 pair at every phase. */
#undef RUN_SLOTS
#define RUN_SLOTS LONG_RUN
#endif

#define PAGE_STD    RADIANT_PROFILE_POWER_PAGE_STANDARD
#define CLIENT_PAGE 0xF5u /* a manufacturer-specific page, as provenance's */

/* 1.00 s in the channel period's own counts: 1/32768 s. */
#define ONE_SECOND_COUNTS 32768u

static uint32_t cur_slot;
static uint32_t rng;

static uint32_t rnd(void)
{
	/* Numerical Recipes' LCG: reproducible, and nothing here needs more. */
	rng = rng * 1664525u + 1013904223u;
	return rng >> 8;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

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

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

/* Page 82 every N messages (the profile's 0 = never), for the next
 * power_cfg(); before_each() resets it to never. */
static uint16_t p82_every;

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
	cfg->common_82_every = p82_every;
	cfg->battery.operating_time = 0x123456u;
	cfg->battery.coarse_voltage = 3u;
	if (torque) {
		cfg->pages[1] = RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE;
		cfg->n_pages = 2u;
	}
}

/* The device's one energy accumulator: run() feeds it one 8182/32768 s update
 * of 200 W before every slot, and page 0x10 copies its legacy pair. */
static struct radiant_profile_energy en;

static void feed(struct radiant_profile_power *pw, uint16_t watts, uint8_t cadence)
{
	struct radiant_profile_energy_update u = {
		.end = en.last_end + RADIANT_PROFILE_POWER_PERIOD,
		.dt = RADIANT_PROFILE_POWER_PERIOD,
		.power_w = watts,
	};

	zassert_ok(radiant_profile_energy_update(&en, &u));
	radiant_profile_power_event(pw, &en, cadence);
}

static void power_up(struct radiant_profile_power *pw, bool torque)
{
	struct radiant_profile_power_cfg cfg;

	power_cfg(&cfg, torque);
	zassert_ok(radiant_profile_power_init(pw, &cfg));
	radiant_profile_energy_init(&en);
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
	bool     last_unreported;  /* the run's last slot was not reported */
};

static struct run r;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
static struct run r_off; /* the provenance-off run of the same length */
#endif /* CONFIG_RADIANT_SEC_PROVENANCE */
static uint32_t refuse_until;

/* The caller's verdict on a slot; without the seam there is nobody to tell. */
static void report(struct radiant_profile_power *pw, bool transmitted)
{
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	radiant_profile_power_tx_result(pw, transmitted);
#else
	ARG_UNUSED(pw);
	ARG_UNUSED(transmitted);
#endif
}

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
		bool unreported = false;

		cur_slot = s;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		tc.offered_now = false;
		tc2.offered_now = false;
#endif
		feed(pw, 200u, 80u);
		kind = radiant_profile_power_next(pw, 0u, r.body[s]);
		r.kind[s] = kind;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		r.offered[s] = tc.offered_now || tc2.offered_now;
#endif
		zassert_not_equal(RADIANT_PROFILE_SLOT_IDLE, kind, "slot %u", s);

		switch (pol) {
		case TX_REPORT_OK:
			report(pw, true);
			break;
		case TX_NO_REPORT:
			break;
		case TX_REFUSE_CLIENT:
			accepted = !(kind == RADIANT_PROFILE_SLOT_CLIENT && s < refuse_until);
			report(pw, accepted);
			break;
		case TX_RANDOM: {
			uint32_t x = rnd() % 100u;

			if (x < 10u) {
				accepted = false;
				report(pw, false);
			} else if (x >= 20u) {
				report(pw, true);
			} else {
				unreported = true;
			}
			break;
		}
		}

		r.accepted[s] = accepted;
		r.last_unreported = unreported || pol == TX_NO_REPORT;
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

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

static bool is_client(uint32_t s)
{
	return r.kind[s] == RADIANT_PROFILE_SLOT_CLIENT;
}

/* A slot a client may have at all: not page 80's or 81's (C3), and not
 * m = 117, 118, 0 or 1 (C2), written out rather than derived from the
 * module's constant. */
static bool offerable(uint32_t s)
{
	uint32_t m = s % CYCLE;

	return m >= 2u && m <= 116u;
}

/* How many slots of a run the client is asked about with nothing held. */
#define OFFERABLE_PER_CYCLE 115u

/* Worst gap, in slots, between successive pages `page` ON THE AIR. */
static uint32_t worst_gap_in(const struct run *x, uint8_t page)
{
	uint32_t last = 0u;
	uint32_t worst = 0u;
	bool     seen = false;

	for (uint32_t s = 0u; s < x->n; s++) {
		if (x->onair[s] != page) {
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

static uint32_t worst_gap(uint8_t page)
{
	return worst_gap_in(&r, page);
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

/* C2: page 0x10 on the air at least twice in every four consecutive slots. */
static void assert_twice_in_four(void)
{
	for (uint32_t s = 0u; s + 3u < r.n; s++) {
		uint32_t n = 0u;

		for (uint32_t k = 0u; k < 4u; k++) {
			n += (r.onair[s + k] == PAGE_STD) ? 1u : 0u;
		}
		zassert_true(n >= 2u, "%u pages 0x10 in slots %u..%u", n, s, s + 3u);
	}
}

/* C5: every slot that is neither a client page nor page 80/81 carries page
 * 0x10 - a slot the client declined or was not offered went to the
 * rotation. */
static void assert_rest_is_std(void)
{
	for (uint32_t s = 0u; s < r.n; s++) {
		uint32_t m = s % CYCLE;

		if (is_client(s) || m == RADIANT_PROFILE_TLM_SLOT_PAGE_80 ||
		    m == RADIANT_PROFILE_TLM_SLOT_PAGE_81) {
			continue;
		}
		zassert_equal(RADIANT_PROFILE_SLOT_DATA, r.kind[s], "slot %u", s);
		zassert_equal(PAGE_STD, r.body[s][0], "slot %u", s);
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
	/* Exactly one sent() per claim, except the run's last slot when it is
	 * a client page nobody has reported yet. */
	uint32_t open = (r.n != 0u && is_client(r.n - 1u) && r.last_unreported) ? 1u : 0u;

	zassert_equal(tc.claimed, tc.sent_ok + tc.sent_refused + open,
		      "claimed %u ok %u refused %u open %u", tc.claimed, tc.sent_ok,
		      tc.sent_refused, open);
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

static void before_each(void *f)
{
	ARG_UNUSED(f);
	memset(&r, 0, sizeof(r));
	cur_slot = 0u;
	rng = 0x2B2Bu;
	refuse_until = 0u;
	p82_every = 0u;
}

ZTEST_SUITE(radiant_profile_power, NULL, NULL, before_each, NULL, NULL);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

/* ═══ The decision, as numbers ═══════════════════════════════════════════ */

ZTEST(radiant_profile_power, test_the_rules_are_section_12_3_12s_and_fit_one_second)
{
	zassert_equal(4u, RADIANT_PROFILE_POWER_EXT_SPACING);           /* C1 */
	zassert_equal(2u, RADIANT_PROFILE_POWER_EXT_PAIR_GUARD);        /* C2 */
	zassert_equal(3u, RADIANT_PROFILE_POWER_EXT_82_GUARD);          /* C2 */
	zassert_equal(3u, RADIANT_PROFILE_POWER_EXT_CAL_HOLD);          /* C4 */
	zassert_equal(8u, RADIANT_PROFILE_POWER_EXT_CAL_MAX_SLOTS);     /* C4, 2 s */
	zassert_equal(41u, RADIANT_PROFILE_POWER_EXT_CAL_REOPEN_SLOTS); /* C4, 10 s */
	zassert_equal(29u, RADIANT_PROFILE_POWER_EXT_MAX_PER_CYCLE);
	zassert_equal(8182u, RADIANT_PROFILE_POWER_PERIOD);
	/* 3 x 8182 = 24546 counts = 0.749 s, under the decision gate's 1.00 s
	 * ceiling. */
	zassert_equal(3u, RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD);
	zassert_true(RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD * RADIANT_PROFILE_POWER_PERIOD <=
		     ONE_SECOND_COUNTS);
	zassert_equal(0xE0u, RADIANT_PROFILE_POWER_EXT_PAGE_FIRST);
	/* Provenance's pages lie in the client range, the compat pages below. */
	zassert_true(CLIENT_PAGE >= RADIANT_PROFILE_POWER_EXT_PAGE_FIRST);
	zassert_true(RADIANT_PROFILE_COMPAT_PAGE_BEACON < RADIANT_PROFILE_POWER_EXT_PAGE_FIRST);
	/* Page 0x10 rate with every permitted slot claimed: (121 - 29 - 2) of
	 * 121 slots, 2.979 Hz, which 12.3.12's proof rounds to 2.98 Hz. */
	zassert_true((uint64_t)(CYCLE - RADIANT_PROFILE_POWER_EXT_MAX_PER_CYCLE - 2u) * 32768u * 1000u >=
		     (uint64_t)2975u * CYCLE * RADIANT_PROFILE_POWER_PERIOD);
	zassert_true((uint64_t)(CYCLE - RADIANT_PROFILE_POWER_EXT_MAX_PER_CYCLE - 2u) * 32768u * 1000u <
		     (uint64_t)2985u * CYCLE * RADIANT_PROFILE_POWER_PERIOD);
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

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
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* Twice in four already holds with no client (the 80/81 pair is the
	 * longest run without page 0x10). */
	assert_twice_in_four();
#endif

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

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* A calibration hold with no client changes nothing either. */
	power_up(&pw, false);
	radiant_profile_power_set_cal_pending(&pw, true);
	run(&pw, CYCLE, TX_NO_REPORT);
	radiant_profile_power_set_cal_pending(&pw, false);
	assert_matches_oracle();
#endif
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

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
	zassert_equal(OFFERABLE_PER_CYCLE * (RUN_SLOTS / CYCLE), tc.offered);
	zassert_equal(0u, tc.claimed);
	zassert_equal(0u, tc.sent_ok + tc.sent_refused);
}

/* ═══ Every permitted slot claimed ══════════════════════════════════════ */

/* Both neighbours of a client page are page 0x10, so a client page shares a
 * window of four with page 80 (from m = 116) or page 81 (from m = 2) but
 * never both, and never with page 82. */
static void assert_client_neighbours_std(void)
{
	for (uint32_t s = 0u; s < r.n; s++) {
		if (!is_client(s)) {
			continue;
		}
		if (s > 0u) {
			zassert_equal(PAGE_STD, r.body[s - 1u][0], "before client %u", s);
		}
		if (s + 1u < r.n) {
			zassert_equal(PAGE_STD, r.body[s + 1u][0], "after client %u", s);
		}
		for (uint32_t w = (s >= 3u) ? s - 3u : 0u; w <= s && w + 3u < r.n; w++) {
			bool p80 = false;
			bool p81 = false;

			for (uint32_t k = 0u; k < 4u; k++) {
				uint8_t pg = r.body[w + k][0];

				p80 = p80 || pg == RADIANT_PROFILE_COMMON_PAGE_80;
				p81 = p81 || pg == RADIANT_PROFILE_COMMON_PAGE_81;
				zassert_not_equal(RADIANT_PROFILE_COMMON_PAGE_82, pg,
						  "client %u window %u", s, w);
			}
			zassert_false(p80 && p81, "client %u window %u", s, w);
		}
	}
}

/* Everything 12.3.12 asks of a saturated run, on one run. */
static void assert_saturated(uint32_t start)
{
	assert_spacing_on_written();          /* C1 */
	assert_twice_in_four();               /* C2 */
	assert_common_pages_in_place();       /* C3 */
	assert_rest_is_std();                 /* C5 */
	assert_client_neighbours_std();
	assert_exactly_one_in_four(start);
	assert_sent_accounting();
	zassert_true(worst_gap(PAGE_STD) <= RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD);
	zassert_true(worst_gap(PAGE_STD) * RADIANT_PROFILE_POWER_PERIOD <= ONE_SECOND_COUNTS);
	for (uint32_t s = 0u; s < r.n; s++) {
		if (is_client(s)) {
			uint32_t m = s % CYCLE;

			zassert_true(m >= 2u && m <= 116u, "client page at m %u", m);
		}
	}
}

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

		assert_saturated(start);
		zassert_equal(tc.claimed, tc.sent_ok);
		zassert_equal(0u, tc.sent_refused);

		for (uint32_t s = 0u; s < r.n; s++) {
			if (is_client(s)) {
				zassert_equal(CLIENT_PAGE, r.body[s][0]);
				zassert_equal((uint8_t)s, r.body[s][1]);
			}
		}
	}

	/* And over more than 10,000 slots, where the share is measured: 29
	 * client pages in every cycle (m = 2, 6, ..., 114). */
	power_up(&pw, false);
	tc_reset(&tc, &pw, 0u);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
	run(&pw, LONG_RUN, TX_REPORT_OK);
#if defined(CONFIG_ARCH_POSIX)
	zassert_true(LONG_RUN >= 10000u);
#endif
	assert_saturated(0u);
	for (uint32_t c = 0u; c < LONG_RUN / CYCLE; c++) {
		uint32_t n = 0u;
		uint32_t std = 0u;

		for (uint32_t m = 0u; m < CYCLE; m++) {
			n += is_client(c * CYCLE + m) ? 1u : 0u;
			std += (r.body[c * CYCLE + m][0] == PAGE_STD) ? 1u : 0u;
		}
		zassert_equal(RADIANT_PROFILE_POWER_EXT_MAX_PER_CYCLE, n, "cycle %u: %u", c, n);
		zassert_equal(CYCLE - RADIANT_PROFILE_POWER_EXT_MAX_PER_CYCLE - 2u, std);
	}
}

ZTEST(radiant_profile_power, test_the_worst_power_page_gap_stays_the_pairs)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint32_t                         worst_any = 0u;

	/* The baseline: no client, the 80/81 pair alone - 0.749 s. */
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

	/* No client page widens the pair's gap: the client never sits beside
	 * it (C2). */
	zassert_equal(RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD, worst_any);
}

/*
 * Pages 80/81 with every permitted slot claimed (C3): message 119 and 120 of
 * every cycle, every 121 messages, and the longest run without a rotation
 * page is the pair itself, as with no client.
 */
ZTEST(radiant_profile_power, test_pages_80_81_keep_their_slots)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;

	power_up(&pw, false);
	run(&pw, RUN_SLOTS, TX_REPORT_OK);
	assert_common_pages_in_place();
	zassert_equal(2u, longest_held());

	for (uint32_t start = 0u; start < CYCLE; start++) {
		power_up(&pw, false);
		tc_reset(&tc, &pw, start);
		ext = tc_ext(&tc);
		zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
		run(&pw, RUN_SLOTS, TX_REPORT_OK);

		assert_common_pages_in_place();
		zassert_equal(CYCLE, worst_gap(RADIANT_PROFILE_COMMON_PAGE_80));
		zassert_equal(CYCLE, worst_gap(RADIANT_PROFILE_COMMON_PAGE_81));
		zassert_equal(2u, longest_held(), "start %u", start);
	}
}

/*
 * C4 harness: a client that never claims (so C1 never interferes) and a
 * hand-stepped run in which `request` and `respond` are called before and
 * after the slots named. Records which slots the client was offered.
 */
static bool c4_offered[CYCLE];

static void c4_run(struct radiant_profile_power *pw, uint32_t end,
		   const uint32_t *req, size_t n_req,
		   const uint32_t *resp, size_t n_resp)
{
	struct radiant_profile_power_ext ext;
	uint8_t                          body[8];

	zassert_true(end <= CYCLE);
	power_up(pw, false);
	tc_reset(&tc, pw, UINT32_MAX);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(pw, &ext));
	memset(c4_offered, 0, sizeof(c4_offered));

	for (cur_slot = 0u; cur_slot < end; cur_slot++) {
		enum radiant_profile_slot_kind kind;
		uint32_t                       m = cur_slot % CYCLE;

		for (size_t i = 0u; i < n_req; i++) {
			if (req[i] == cur_slot) {
				radiant_profile_power_set_cal_pending(pw, true);
			}
		}
		tc.offered_now = false;
		kind = radiant_profile_power_next(pw, 0u, body);
		radiant_profile_power_tx_result(pw, true);
		c4_offered[cur_slot] = tc.offered_now;
		/* Nothing the client was refused changed a byte (C5): the
		 * provenance-off master's page in every slot. */
		if (m != RADIANT_PROFILE_TLM_SLOT_PAGE_80 &&
		    m != RADIANT_PROFILE_TLM_SLOT_PAGE_81) {
			zassert_equal(RADIANT_PROFILE_SLOT_DATA, kind);
			zassert_equal(PAGE_STD, body[0]);
		}
		for (size_t i = 0u; i < n_resp; i++) {
			if (resp[i] == cur_slot) {
				radiant_profile_power_set_cal_pending(pw, false);
			}
		}
	}
}

/*
 * C4, calibration first: a request before slot p and a response page handed
 * out at slot q hold the client off p..q+3, and the client is offered again
 * at exactly q+4. The master builds no page 1 itself; that the response
 * lands in its provenance-off slot is asserted by whoever adds one (6a).
 */
ZTEST(radiant_profile_power, test_a_calibration_exchange_holds_the_client_to_q_plus_3)
{
	struct radiant_profile_power pw;

	for (uint32_t p = 10u; p <= 90u; p++) {
		uint32_t req[1] = { p };
		uint32_t resp[1] = { p + (p % 5u) };   /* response 0..4 slots on */
		uint32_t q = resp[0];

		c4_run(&pw, q + 12u, req, 1u, resp, 1u);
		zassert_true(c4_offered[p - 1u], "p %u", p);
		for (uint32_t s = p; s <= q + RADIANT_PROFILE_POWER_EXT_CAL_HOLD; s++) {
			zassert_false(c4_offered[s], "p %u slot %u", p, s);
		}
		zassert_true(c4_offered[q + RADIANT_PROFILE_POWER_EXT_CAL_HOLD + 1u],
			     "p %u: not offered at q+4", p);
	}

	/* A second response page restarts the three slots, inside the 2 s. */
	{
		uint32_t req[1] = { 20u };
		uint32_t resp[2] = { 20u, 22u };

		c4_run(&pw, 40u, req, 1u, resp, 2u);
		for (uint32_t s = 20u; s <= 25u; s++) {
			zassert_false(c4_offered[s], "slot %u", s);
		}
		zassert_true(c4_offered[26u]);
	}
}

/* An exchange ends at most 2 s after its request, with or without a
 * response: eight slots held (1.998 s), the ninth offered. */
ZTEST(radiant_profile_power, test_a_calibration_exchange_ends_2_s_after_its_request)
{
	struct radiant_profile_power pw;
	uint32_t                     max = RADIANT_PROFILE_POWER_EXT_CAL_MAX_SLOTS;

	for (uint32_t p = 10u; p <= 60u; p += 5u) {
		uint32_t req[1] = { p };
		/* No response at all, then a response too late to hold. */
		uint32_t late[1] = { p + max + 2u };

		c4_run(&pw, p + max + 12u, req, 1u, NULL, 0u);
		for (uint32_t s = p; s < p + max; s++) {
			zassert_false(c4_offered[s], "p %u slot %u", p, s);
		}
		zassert_true(c4_offered[p + max], "p %u", p);
		zassert_true(max * RADIANT_PROFILE_POWER_PERIOD <= 2u * ONE_SECOND_COUNTS);

		c4_run(&pw, p + max + 12u, req, 1u, late, 1u);
		for (uint32_t s = p + max; s < p + max + 12u; s++) {
			zassert_true(c4_offered[s], "p %u slot %u", p, s);
		}
	}

	/* A response page late in the exchange does not stretch it past 2 s. */
	{
		uint32_t req[1] = { 30u };
		uint32_t resp[1] = { 30u + max - 2u };

		c4_run(&pw, 60u, req, 1u, resp, 1u);
		zassert_false(c4_offered[30u + max - 1u]);
		zassert_true(c4_offered[30u + max]);
	}
}

/* A request within 10 s of the previous exchange's start opens none: at 40
 * slots (9.988 s) the client is still offered, at 41 (10.237 s) a new
 * exchange holds it. Requests repeated inside an exchange do not extend it. */
ZTEST(radiant_profile_power, test_a_request_within_10_s_opens_no_exchange)
{
	struct radiant_profile_power pw;
	uint32_t                     reopen = RADIANT_PROFILE_POWER_EXT_CAL_REOPEN_SLOTS;

	zassert_equal(41u, reopen);
	zassert_true((reopen - 1u) * RADIANT_PROFILE_POWER_PERIOD < 10u * ONE_SECOND_COUNTS);
	zassert_true(reopen * RADIANT_PROFILE_POWER_PERIOD >= 10u * ONE_SECOND_COUNTS);

	{
		/* 10 opens; 12 (inside it), 20 and 50 (= 10 + 40) open none. */
		uint32_t req[4] = { 10u, 12u, 20u, 50u };
		uint32_t resp[1] = { 10u };

		c4_run(&pw, 70u, req, 4u, resp, 1u);
		for (uint32_t s = 10u; s <= 13u; s++) {
			zassert_false(c4_offered[s], "slot %u", s);
		}
		zassert_true(c4_offered[14u]);
		zassert_true(c4_offered[20u]);
		zassert_true(c4_offered[50u]);
	}
	{
		/* 10 opens; 51 (= 10 + 41) opens the next. */
		uint32_t req[2] = { 10u, 51u };
		uint32_t resp[1] = { 10u };

		c4_run(&pw, 70u, req, 2u, resp, 1u);
		zassert_true(c4_offered[50u]);
		zassert_false(c4_offered[51u]);
	}
	{
		/* A stream of requests every slot denies at most 8 slots in
		 * every 41. */
		static uint32_t req[60];
		uint32_t        held = 0u;

		for (uint32_t i = 0u; i < ARRAY_SIZE(req); i++) {
			req[i] = 5u + i;
		}
		c4_run(&pw, 5u + 60u, req, ARRAY_SIZE(req), NULL, 0u);
		for (uint32_t s = 5u; s < 5u + reopen; s++) {
			held += c4_offered[s] ? 0u : 1u;
		}
		zassert_equal(RADIANT_PROFILE_POWER_EXT_CAL_MAX_SLOTS, held);
		zassert_false(c4_offered[5u + reopen]);
	}
}

/* 12.3.12 covers a power-only rotation; a device with a torque page in its
 * rotation does not serve provenance on 0x0B, and the seam refuses it. */
ZTEST(radiant_profile_power, test_a_torque_rotation_is_refused)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_cfg cfg;
	struct radiant_profile_power_ext ext;

	tc_reset(&tc, &pw, 0u);
	ext = tc_ext(&tc);

	power_up(&pw, true);
	zassert_equal(-ENOTSUP, radiant_profile_power_set_ext(&pw, &ext));
	zassert_false(pw.have_ext);

	power_cfg(&cfg, false);
	cfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE;
	zassert_ok(radiant_profile_power_init(&pw, &cfg));
	zassert_equal(-ENOTSUP, radiant_profile_power_set_ext(&pw, &ext));

	power_up(&pw, false);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
}

/* ═══ Page 82: every other page keeps its provenance-off slot ════════════ */

/*
 * C2 and C3 with page 82 enabled, against a provenance-off run of the same
 * length: every slot without a client page byte-identical to the off run
 * (page 82 included, so its schedule is the off schedule); every client page
 * where the off run has page 0x10; no client page within three slots of a
 * page 82 or beside the 80/81 pair; every window of four with two pages
 * 0x10 wherever the off run has two; C1 and the 1.00 s gap.
 */
static void assert_against_off_run(void)
{
	zassert_equal(r_off.n, r.n);
	for (uint32_t s = 0u; s < r.n; s++) {
		if (!is_client(s)) {
			zassert_mem_equal(r_off.body[s], r.body[s], 8u, "slot %u", s);
			zassert_equal(r_off.kind[s], r.kind[s], "slot %u", s);
			continue;
		}
		zassert_equal(PAGE_STD, r_off.body[s][0], "slot %u", s);
		zassert_true(offerable(s), "slot %u", s);
		for (uint32_t k = 0u; k <= RADIANT_PROFILE_POWER_EXT_82_GUARD; k++) {
			if (s >= k) {
				zassert_not_equal(RADIANT_PROFILE_COMMON_PAGE_82,
						  r_off.body[s - k][0], "client %u, 82 at %u", s, s - k);
			}
			if (s + k < r.n) {
				zassert_not_equal(RADIANT_PROFILE_COMMON_PAGE_82,
						  r_off.body[s + k][0], "client %u, 82 at %u", s, s + k);
			}
		}
	}
	for (uint32_t s = 0u; s + 3u < r.n; s++) {
		uint32_t on = 0u;
		uint32_t off = 0u;

		for (uint32_t k = 0u; k < 4u; k++) {
			on += (r.body[s + k][0] == PAGE_STD) ? 1u : 0u;
			off += (r_off.body[s + k][0] == PAGE_STD) ? 1u : 0u;
		}
		if (off >= 2u) {
			zassert_true(on >= 2u, "window %u: %u, off run %u", s, on, off);
		}
	}
	assert_spacing_on_written();
	assert_common_pages_in_place();
	/* 12.3.12's gap rule: no power-page gap above the provenance-off
	 * run's longest, and none above three slots (so none above 1.00 s)
	 * where that run has none above three. Page 82 beside the 80/81 pair
	 * gives four on master today (0x10, 82, 80, 81, 0x10), which C3
	 * keeps. */
	{
		uint32_t on = worst_gap(PAGE_STD);
		uint32_t off = worst_gap_in(&r_off, PAGE_STD);

		zassert_true(on <= off, "gap %u, off run %u", on, off);
		if (off <= RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD) {
			zassert_true(on <= RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD);
			zassert_true(on * RADIANT_PROFILE_POWER_PERIOD <= ONE_SECOND_COUNTS);
		}
		if (p82_every == 0u) {
			zassert_equal(RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD, off);
		}
	}
	assert_client_neighbours_std();
}

ZTEST(radiant_profile_power, test_page_82_keeps_its_slots_and_its_distance)
{
	static const uint16_t everies[] = { 0u, 61u, 30u, 13u };
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;

	for (size_t e = 0u; e < ARRAY_SIZE(everies); e++) {
		uint32_t claimed_any = 0u;

		p82_every = everies[e];
		power_up(&pw, false);
		run(&pw, LONG_RUN, TX_REPORT_OK);
		memcpy(&r_off, &r, sizeof(r));
		if (p82_every != 0u) {
			uint32_t n82 = 0u;

			for (uint32_t s = 0u; s < r_off.n; s++) {
				n82 += (r_off.body[s][0] == RADIANT_PROFILE_COMMON_PAGE_82) ? 1u : 0u;
			}
			zassert_true(n82 > 0u);
		}

		/* Over more than 10,000 slots from slot 0, then from a sweep of
		 * phases over a shorter run. */
		power_up(&pw, false);
		tc_reset(&tc, &pw, 0u);
		ext = tc_ext(&tc);
		zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
		run(&pw, LONG_RUN, TX_REPORT_OK);
		assert_against_off_run();
		for (uint32_t c = 0u; c < LONG_RUN / CYCLE; c++) {
			uint32_t n = 0u;

			for (uint32_t m = 0u; m < CYCLE; m++) {
				n += is_client(c * CYCLE + m) ? 1u : 0u;
			}
			zassert_true(n <= RADIANT_PROFILE_POWER_EXT_MAX_PER_CYCLE);
			if (p82_every == 0u) {
				zassert_equal(RADIANT_PROFILE_POWER_EXT_MAX_PER_CYCLE, n);
			}
			claimed_any += n;
		}
		zassert_true(claimed_any > 0u, "every %u", p82_every);

		for (uint32_t start = 0u; start < CYCLE; start += 7u) {
			power_up(&pw, false);
			run(&pw, RUN_SLOTS, TX_REPORT_OK);
			memcpy(&r_off, &r, sizeof(r));

			power_up(&pw, false);
			tc_reset(&tc, &pw, start);
			ext = tc_ext(&tc);
			zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
			run(&pw, RUN_SLOTS, TX_REPORT_OK);
			assert_against_off_run();
		}
	}
}

/* With a client claiming 70 % of its offers at random, page 82 still keeps
 * every provenance-off slot: the count the engine skips on a client slot is
 * made up, never doubled. */
ZTEST(radiant_profile_power, test_page_82_keeps_its_slots_under_a_random_client)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;

	p82_every = 61u;
	power_up(&pw, false);
	run(&pw, LONG_RUN, TX_REPORT_OK);
	memcpy(&r_off, &r, sizeof(r));

	for (uint32_t seed = 1u; seed <= 4u; seed++) {
		power_up(&pw, false);
		tc_reset(&tc, &pw, 0u);
		tc.permille = 700u;
		ext = tc_ext(&tc);
		zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
		rng = seed * 40503u;
		run(&pw, LONG_RUN, TX_REPORT_OK);
		assert_against_off_run();
	}
}

/* The page 82 guard pinned at its edge: with a client that never claims,
 * no offer in the three slots before or after a page 82 and an offer at
 * exactly four on either side. */
ZTEST(radiant_profile_power, test_an_offer_lands_exactly_four_slots_from_page_82)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint32_t                         pinned = 0u;

	zassert_equal(3u, RADIANT_PROFILE_POWER_EXT_82_GUARD);
	p82_every = 61u;
	power_up(&pw, false);
	tc_reset(&tc, &pw, UINT32_MAX);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
	run(&pw, RUN_SLOTS, TX_REPORT_OK);

	for (uint32_t t = 0u; t < r.n; t++) {
		uint32_t m = t % CYCLE;

		if (r.body[t][0] != RADIANT_PROFILE_COMMON_PAGE_82 || m < 8u || m > 110u ||
		    t + 4u >= r.n) {
			continue;
		}
		for (uint32_t k = 1u; k <= RADIANT_PROFILE_POWER_EXT_82_GUARD; k++) {
			zassert_false(r.offered[t - k], "82 at %u, offer at %u", t, t - k);
			zassert_false(r.offered[t + k], "82 at %u, offer at %u", t, t + k);
		}
		zassert_false(r.offered[t]);
		zassert_true(r.offered[t - 4u], "82 at %u", t);
		zassert_true(r.offered[t + 4u], "82 at %u", t);
		pinned++;
	}
	zassert_true(pinned > 0u);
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

/* The hand-stepped tests start in mid-cycle, clear of the 80/81 pair (C2):
 * slots 0..B0-1 go by with the client not yet claiming. */
#define B0 10u

static void skip_to(struct radiant_profile_power *pw, uint32_t n)
{
	uint8_t body[8];

	for (cur_slot = 0u; cur_slot < n; cur_slot++) {
		zassert_equal(RADIANT_PROFILE_SLOT_DATA, radiant_profile_power_next(pw, 0u, body));
		radiant_profile_power_tx_result(pw, true);
	}
}

ZTEST(radiant_profile_power, test_one_refusal_then_the_next_slot)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint8_t                          body[8];

	power_up(&pw, false);
	tc_reset(&tc, &pw, B0);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
	skip_to(&pw, B0);

	cur_slot = B0;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
	radiant_profile_power_tx_result(&pw, false);
	zassert_equal(1u, tc.sent_refused);
	zassert_equal(0u, tc.sent_ok);

	/* A second verdict for the same slot changes nothing. */
	radiant_profile_power_tx_result(&pw, true);
	zassert_equal(1u, tc.sent_refused);
	zassert_equal(0u, tc.sent_ok);

	/* The refused slot carried the rotation's page 0x10 (C5), and the
	 * client may claim the very next slot. */
	cur_slot = B0 + 1u;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
	radiant_profile_power_tx_result(&pw, true);
	zassert_equal(1u, tc.sent_ok);

	for (cur_slot = B0 + 2u; cur_slot < B0 + 5u; cur_slot++) {
		zassert_equal(RADIANT_PROFILE_SLOT_DATA,
			      radiant_profile_power_next(&pw, 0u, body));
		zassert_equal(PAGE_STD, body[0]);
		radiant_profile_power_tx_result(&pw, true);
	}
	cur_slot = B0 + 5u;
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
	tc_reset(&tc, &pw, B0);
	ext = tc_ext(&tc);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
	skip_to(&pw, B0);

	cur_slot = B0;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
	radiant_profile_power_tx_result(&pw, true);

	cur_slot = B0 + 1u;
	zassert_equal(RADIANT_PROFILE_SLOT_DATA, radiant_profile_power_next(&pw, 0u, body));
	radiant_profile_power_tx_result(&pw, false); /* client page repeats */

	for (cur_slot = B0 + 2u; cur_slot < B0 + 5u; cur_slot++) {
		tc.offered_now = false;
		zassert_equal(RADIANT_PROFILE_SLOT_DATA,
			      radiant_profile_power_next(&pw, 0u, body));
		zassert_false(tc.offered_now, "slot %u", cur_slot);
		radiant_profile_power_tx_result(&pw, true);
	}
	cur_slot = B0 + 5u;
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
			zassert_true(offerable(s), "seed %u: client page at m %u", seed,
				     s % CYCLE);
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
	zassert_equal(OFFERABLE_PER_CYCLE * (RUN_SLOTS / CYCLE), tc.offered);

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
	tc_reset(&tc, &pw, B0);
	tc_reset(&tc2, &pw, 0u);
	ext = tc_ext(&tc);
	ext2 = tc_ext(&tc2);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
	skip_to(&pw, B0);

	cur_slot = B0;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));

	/* Swapped before the verdict: the old client's claim still counts
	 * against the cap, and neither client hears about it. */
	zassert_ok(radiant_profile_power_set_ext(&pw, NULL));
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext2));
	radiant_profile_power_tx_result(&pw, true);
	zassert_equal(0u, tc.sent_ok + tc.sent_refused);
	zassert_equal(0u, tc2.sent_ok + tc2.sent_refused);

	for (cur_slot = B0 + 1u; cur_slot < B0 + 4u; cur_slot++) {
		zassert_equal(RADIANT_PROFILE_SLOT_DATA,
			      radiant_profile_power_next(&pw, 0u, body));
		radiant_profile_power_tx_result(&pw, true);
	}
	zassert_equal(0u, tc2.offered);

	cur_slot = B0 + 4u;
	zassert_equal(RADIANT_PROFILE_SLOT_CLIENT, radiant_profile_power_next(&pw, 0u, body));
	zassert_equal(1u, tc2.offered);
	radiant_profile_power_tx_result(&pw, true);
	zassert_equal(1u, tc2.sent_ok);

	/* Slots with no client installed still count toward the spacing. */
	zassert_ok(radiant_profile_power_set_ext(&pw, NULL));
	for (cur_slot = B0 + 5u; cur_slot < B0 + 8u; cur_slot++) {
		zassert_equal(RADIANT_PROFILE_SLOT_DATA,
			      radiant_profile_power_next(&pw, 0u, body));
	}
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext2));
	cur_slot = B0 + 8u;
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

	/* No runtime switch: with the client removed, compat is still refused
	 * until the next init. */
	zassert_ok(radiant_profile_power_set_ext(&pw, NULL));
	zassert_equal(-EBUSY, radiant_profile_power_set_compat(&pw, &pc));
	zassert_is_null(pw.compat);
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));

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

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

/* ═══ Page 0x01: the calibration response ════════════════════════════════
 *
 * In both builds. The master's own response (radiant_profile_power_cal_request()
 * and _cal_respond()) goes out RADIANT_PROFILE_POWER_CAL_REPEATS times through
 * radiant_profile_power_next(), at least four slots apart, never in a quiet
 * slot (m = 117, 118, 0, 1, or within three of a page 82). The slot table in
 * test_calibration_copies_land_in_the_slots_of_the_table is the same in both
 * builds, which is the cross-build half of "the response keeps its
 * provenance-off slot"; the provenance build adds the run with a client that
 * claims every slot it is offered.
 */

#define CAL_PAGE RADIANT_PROFILE_POWER_PAGE_CALIBRATION
#define CAL_DATA ((int16_t)-1234)

/* Written out from the rule, not from the module's predicates. */
static bool cal_quiet_m(uint32_t m)
{
	return m >= 117u || m <= 1u; /* 117, 118, 80 at 119, 81 at 120, 0, 1 */
}

/*
 * One run with one request before slot `req` and its result before slot
 * `resp` (UINT32_MAX: never). Every write accepted and reported. A client, if
 * the caller installed one, is recorded in r.offered.
 */
static void cal_run(struct radiant_profile_power *pw, uint32_t slots, uint32_t req,
		    uint32_t resp)
{
	zassert_true(slots <= LONG_RUN);
	memset(&r, 0, sizeof(r));
	r.n = slots;

	for (uint32_t s = 0u; s < slots; s++) {
		cur_slot = s;
		if (s == req) {
			zassert_ok(radiant_profile_power_cal_request(pw), "slot %u", s);
		}
		if (s == resp) {
			zassert_ok(radiant_profile_power_cal_respond(
				pw, true, RADIANT_PROFILE_POWER_AUTO_ZERO_NONE, CAL_DATA));
		}
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		tc.offered_now = false;
#endif
		feed(pw, 200u, 80u);
		r.kind[s] = radiant_profile_power_next(pw, 0u, r.body[s]);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		r.offered[s] = tc.offered_now;
#endif
		zassert_not_equal(RADIANT_PROFILE_SLOT_IDLE, r.kind[s]);
		report(pw, true);
		r.accepted[s] = true;
		r.onair[s] = r.body[s][0];
		r.onair_client[s] = r.kind[s] == RADIANT_PROFILE_SLOT_CLIENT;
	}
}

/* The slots of a run carrying a response copy; returns how many. */
static uint32_t cal_copies(const struct run *x, uint32_t *at, uint32_t max)
{
	uint32_t n = 0u;

	for (uint32_t s = 0u; s < x->n; s++) {
		if (x->body[s][0] != CAL_PAGE) {
			continue;
		}
		zassert_equal(RADIANT_PROFILE_SLOT_DATA, x->kind[s], "slot %u", s);
		if (n < max) {
			at[n] = s;
		}
		n++;
	}
	return n;
}

/* Page 0x10 at least twice in every four slots on the air. */
static void cal_assert_twice_in_four(const struct run *x)
{
	for (uint32_t s = 0u; s + 3u < x->n; s++) {
		uint32_t n = 0u;

		for (uint32_t k = 0u; k < 4u; k++) {
			n += (x->onair[s + k] == PAGE_STD) ? 1u : 0u;
		}
		zassert_true(n >= 2u, "%u pages 0x10 in slots %u..%u", n, s, s + 3u);
	}
}

ZTEST(radiant_profile_power, test_the_calibration_pages_are_table_14_5_and_14_3)
{
	uint8_t b[8];
	uint8_t id;
	uint8_t az;
	static const uint8_t ok[8] = { 0x01u, 0xACu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x2Eu, 0xFBu };
	static const uint8_t fail[8] = { 0x01u, 0xAFu, 0x01u, 0xFFu, 0xFFu, 0xFFu, 0x07u, 0x00u };
	static const uint8_t req_zero[8] = { 0x01u, 0xAAu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
	static const uint8_t req_az[8] = { 0x01u, 0xABu, 0x01u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };

	/* -1234 is 0xFB2E, little-endian; the reserved bytes 0xFF. */
	zassert_ok(radiant_profile_power_encode_cal_response(true, 0xFFu, CAL_DATA, b));
	zassert_mem_equal(ok, b, 8u);
	zassert_ok(radiant_profile_power_encode_cal_response(false, 0x01u, 7, b));
	zassert_mem_equal(fail, b, 8u);
	zassert_equal(-EINVAL, radiant_profile_power_encode_cal_response(true, 0u, 0, NULL));

	zassert_ok(radiant_profile_power_decode_cal_request(req_zero, &id, &az));
	zassert_equal(RADIANT_PROFILE_POWER_CAL_MANUAL_ZERO, id);
	zassert_equal(RADIANT_PROFILE_POWER_AUTO_ZERO_NONE, az);
	zassert_ok(radiant_profile_power_decode_cal_request(req_az, &id, &az));
	zassert_equal(RADIANT_PROFILE_POWER_CAL_AUTO_ZERO_CFG, id);
	zassert_equal(RADIANT_PROFILE_POWER_AUTO_ZERO_ON, az);
	b[0] = PAGE_STD;
	zassert_equal(-EINVAL, radiant_profile_power_decode_cal_request(b, &id, &az));
}

/*
 * From every phase of the cycle, a request answered at once: two copies, the
 * first in the first slot at or after the request that is not quiet, the
 * second in the first slot not quiet at least four later; every other slot
 * what the master sends with no calibration; page 0x10 twice in every four.
 */
ZTEST(radiant_profile_power, test_a_response_goes_out_twice_four_apart_and_never_quiet)
{
	struct radiant_profile_power pw;
	struct radiant_profile_power_cfg cfg;

	zassert_equal(2u, RADIANT_PROFILE_POWER_CAL_REPEATS);
	zassert_equal(4u, RADIANT_PROFILE_POWER_CAL_SPACING);
	power_cfg(&cfg, false);

	for (uint32_t p = CYCLE; p < 2u * CYCLE; p++) {
		uint32_t at[4];
		uint32_t want = p;
		uint8_t  body[8];

		power_up(&pw, false);
		cal_run(&pw, p + 20u, p, p);
		zassert_equal(2u, cal_copies(&r, at, ARRAY_SIZE(at)), "p %u", p);

		for (uint32_t i = 0u; i < 2u; i++) {
			while (cal_quiet_m(want % CYCLE)) {
				want++;
			}
			zassert_equal(want, at[i], "p %u copy %u", p, i);
			want = at[i] + RADIANT_PROFILE_POWER_CAL_SPACING;
		}
		zassert_ok(radiant_profile_power_encode_cal_response(
			true, RADIANT_PROFILE_POWER_AUTO_ZERO_NONE, CAL_DATA, body));
		zassert_mem_equal(body, r.body[at[0]], 8u);
		zassert_mem_equal(body, r.body[at[1]], 8u);

		/* Every slot that is not a copy is the plain master's. */
		for (uint32_t s = 0u; s < r.n; s++) {
			uint8_t want_body[8];

			if (s == at[0] || s == at[1]) {
				continue;
			}
			oracle(s, &cfg.id, want_body);
			zassert_mem_equal(want_body, r.body[s], 8u, "p %u slot %u", p, s);
		}
		cal_assert_twice_in_four(&r);

		/* Both copies out: the next request is a new calibration. */
		zassert_ok(radiant_profile_power_cal_request(&pw));
	}
}

/*
 * The same placement in both builds, as numbers: the cross-build half of C3
 * for calibration responses. (request slot, result slot) -> copy slots.
 */
ZTEST(radiant_profile_power, test_calibration_copies_land_in_the_slots_of_the_table)
{
	static const struct {
		uint32_t req;
		uint32_t resp;
		uint32_t at[2];
	} table[] = {
		{ 131u, 131u, { 131u, 135u } }, /* m = 10: at once, then +4 */
		{ 131u, 133u, { 133u, 137u } }, /* the result two slots later */
		{ 237u, 237u, { 237u, 244u } }, /* m = 116; +4 is page 81, then m = 2 */
		{ 238u, 238u, { 244u, 248u } }, /* m = 117: waits out the pair to m = 2 */
		{ 242u, 242u, { 244u, 248u } }, /* m = 0 */
		{ 244u, 244u, { 244u, 248u } }, /* m = 2 */
	};
	struct radiant_profile_power pw;

	for (size_t i = 0u; i < ARRAY_SIZE(table); i++) {
		uint32_t at[4];

		power_up(&pw, false);
		cal_run(&pw, table[i].resp + 30u, table[i].req, table[i].resp);
		zassert_equal(2u, cal_copies(&r, at, ARRAY_SIZE(at)), "row %u", (unsigned)i);
		zassert_equal(table[i].at[0], at[0], "row %u", (unsigned)i);
		zassert_equal(table[i].at[1], at[1], "row %u", (unsigned)i);
	}
}

/* With page 82 frequent, no copy within three slots of one; page 82 keeps
 * every slot it has with no calibration. */
ZTEST(radiant_profile_power, test_a_response_keeps_clear_of_page_82)
{
	struct radiant_profile_power pw;
	static struct run plain;

	p82_every = 13u;
	power_up(&pw, false);
	cal_run(&pw, 3u * CYCLE, UINT32_MAX, UINT32_MAX);
	memcpy(&plain, &r, sizeof(r));

	for (uint32_t p = CYCLE; p < 2u * CYCLE; p += 3u) {
		uint32_t at[4];

		power_up(&pw, false);
		cal_run(&pw, 3u * CYCLE, p, p);
		zassert_equal(2u, cal_copies(&r, at, ARRAY_SIZE(at)), "p %u", p);
		zassert_true(at[1] - at[0] >= RADIANT_PROFILE_POWER_CAL_SPACING);
		for (uint32_t i = 0u; i < 2u; i++) {
			zassert_false(cal_quiet_m(at[i] % CYCLE), "p %u copy at %u", p, at[i]);
			for (uint32_t k = 0u; k <= RADIANT_PROFILE_POWER_82_GUARD; k++) {
				zassert_not_equal(RADIANT_PROFILE_COMMON_PAGE_82, r.body[at[i] - k][0],
						  "p %u copy %u", p, at[i]);
				zassert_not_equal(RADIANT_PROFILE_COMMON_PAGE_82, r.body[at[i] + k][0],
						  "p %u copy %u", p, at[i]);
			}
		}
		for (uint32_t s = 0u; s < r.n; s++) {
			if (plain.body[s][0] == RADIANT_PROFILE_COMMON_PAGE_82) {
				zassert_equal(RADIANT_PROFILE_COMMON_PAGE_82, r.body[s][0],
					      "p %u slot %u", p, s);
			}
		}
	}
}

/* A display repeats its request until it is acknowledged: a repeat is the
 * same calibration, and a result is taken once. */
ZTEST(radiant_profile_power, test_a_repeated_request_is_the_same_calibration)
{
	struct radiant_profile_power pw;
	uint8_t                      body[8];
	uint32_t                     copies = 0u;

	power_up(&pw, false);
	zassert_equal(-EALREADY, radiant_profile_power_cal_respond(&pw, true, 0xFFu, 0));
	zassert_ok(radiant_profile_power_cal_request(&pw));
	zassert_equal(-EALREADY, radiant_profile_power_cal_request(&pw));
	zassert_ok(radiant_profile_power_cal_respond(&pw, false, 0xFFu, 3));
	zassert_equal(-EALREADY, radiant_profile_power_cal_respond(&pw, true, 0xFFu, 0));
	zassert_equal(-EALREADY, radiant_profile_power_cal_request(&pw));
	zassert_equal(-EINVAL, radiant_profile_power_cal_request(NULL));
	zassert_equal(-EINVAL, radiant_profile_power_cal_respond(NULL, true, 0xFFu, 0));

	for (uint32_t s = 0u; s < 20u; s++) {
		feed(&pw, 200u, 80u);
		(void)radiant_profile_power_next(&pw, 0u, body);
		report(&pw, true);
		if (body[0] == CAL_PAGE) {
			zassert_equal(RADIANT_PROFILE_POWER_CAL_FAILED, body[1]);
			copies++;
		}
	}
	zassert_equal(RADIANT_PROFILE_POWER_CAL_REPEATS, copies);
	zassert_ok(radiant_profile_power_cal_request(&pw));
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

/*
 * C3 and C4 for the calibration response, against the provenance-off run: a
 * client claiming every slot it is offered, a request from every phase, the
 * result at once or a few slots on. Every copy lands in exactly the slot it
 * takes with no client - inside the exchange (C3, C4) and after its 2 s cap
 * too, since the slot a copy is due in is never offered (12.3.12 proof 5:
 * zero slots of delay). No client page from the request until three
 * slots after the last copy or the cap; the client offered again in the slot
 * after, where C1 and C2 allow; page 0x10 twice in four on the air throughout.
 */
ZTEST(radiant_profile_power, test_a_calibration_response_keeps_its_provenance_off_slot)
{
	static const uint32_t delays[] = { 0u, 1u, 3u, 6u };
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint32_t                         max = RADIANT_PROFILE_POWER_EXT_CAL_MAX_SLOTS;
	uint32_t                         inside = 0u;
	uint32_t                         outside = 0u;
	uint32_t                         beside = 0u;

	for (size_t d = 0u; d < ARRAY_SIZE(delays); d++) {
		for (uint32_t p = CYCLE; p < 2u * CYCLE; p++) {
			uint32_t off_at[4];
			uint32_t on_at[4];
			uint32_t end;
			uint32_t slots = p + 40u;

			power_up(&pw, false);
			cal_run(&pw, slots, p, p + delays[d]);
			zassert_equal(2u, cal_copies(&r, off_at, ARRAY_SIZE(off_at)));

			power_up(&pw, false);
			tc_reset(&tc, &pw, 0u);
			ext = tc_ext(&tc);
			zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
			cal_run(&pw, slots, p, p + delays[d]);
			zassert_equal(2u, cal_copies(&r, on_at, ARRAY_SIZE(on_at)));

			for (uint32_t i = 0u; i < 2u; i++) {
				zassert_equal(off_at[i], on_at[i], "p %u d %u copy %u", p,
					      delays[d], i);
				if (off_at[i] < p + max) {
					inside++;
				} else {
					outside++;
				}
				/* A client page right before a copy: the two meet. */
				beside += (r.kind[on_at[i] - 1u] == RADIANT_PROFILE_SLOT_CLIENT) ? 1u : 0u;
			}

			/* The exchange: the request's slot until three after
			 * the last copy, or eight slots, the earlier. */
			end = MIN(on_at[1] + RADIANT_PROFILE_POWER_EXT_CAL_HOLD, p + max - 1u);
			for (uint32_t s = p; s <= end; s++) {
				zassert_false(r.offered[s], "p %u d %u slot %u", p, delays[d], s);
				zassert_not_equal(RADIANT_PROFILE_SLOT_CLIENT, r.kind[s]);
			}
			/* Offered again at once where nothing else holds it: the
			 * client has been silent since before the request (C1),
			 * the slot is not quiet (C2) and carries no copy. */
			if (!cal_quiet_m((end + 1u) % CYCLE) && r.body[end + 1u][0] != CAL_PAGE) {
				zassert_true(r.offered[end + 1u], "p %u d %u slot %u", p, delays[d],
					     end + 1u);
			}
			cal_assert_twice_in_four(&r);
		}
	}
	/* Copies met inside an exchange, after its cap, and right behind a
	 * client page. */
	zassert_true(inside > 0u);
	zassert_true(outside > 0u);
	zassert_true(beside > 0u);
}

/*
 * A request within 10 s of the last exchange's start opens none (C4). Its
 * copies still land in their provenance-off slots, with client pages around
 * them, and page 0x10 stays twice in every four.
 */
ZTEST(radiant_profile_power, test_a_response_outside_an_exchange_keeps_its_slot)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint32_t                         near = 0u;

	for (uint32_t p = CYCLE; p < 2u * CYCLE; p++) {
		uint32_t off_at[4];
		uint32_t on_at[4];
		uint32_t first = p - 20u; /* opens an exchange, answered at once */
		uint32_t slots = p + 30u;

		for (int on = 0; on <= 1; on++) {
			power_up(&pw, false);
			if (on) {
				tc_reset(&tc, &pw, 0u);
				ext = tc_ext(&tc);
				zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
			}
			cal_run(&pw, p, first, first);
			/* cal_run() records slots 0..p-1; carry on by hand. */
			for (uint32_t s = p; s < slots; s++) {
				cur_slot = s;
				if (s == p) {
					zassert_ok(radiant_profile_power_cal_request(&pw));
					zassert_ok(radiant_profile_power_cal_respond(
						&pw, true, RADIANT_PROFILE_POWER_AUTO_ZERO_NONE,
						CAL_DATA));
				}
				tc.offered_now = false;
				feed(&pw, 200u, 80u);
				r.kind[s] = radiant_profile_power_next(&pw, 0u, r.body[s]);
				r.offered[s] = tc.offered_now;
				report(&pw, true);
				r.onair[s] = r.body[s][0];
			}
			r.n = slots;
			zassert_equal(4u, cal_copies(&r, on ? on_at : off_at, 4u), "p %u", p);
			if (on) {
				cal_assert_twice_in_four(&r);
				/* The second request opened no exchange: the client
				 * is offered within its copies' span. */
				for (uint32_t s = on_at[2]; s <= on_at[3]; s++) {
					near += r.offered[s] ? 1u : 0u;
				}
			}
		}
		for (uint32_t i = 0u; i < 4u; i++) {
			zassert_equal(off_at[i], on_at[i], "p %u copy %u", p, i);
		}
	}
	zassert_true(near > 0u, "no exchange, yet the client was never offered");
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

/*
 * A crank torque sensor (Table 7-3: page 0x12 the default broadcast, page 0x10
 * at least once in every 9 messages): rotation 0x12, 0x12, 0x12, 0x10. A
 * calibration copy replaces its slot WITHOUT moving the rotation, so the page
 * it displaces goes out next and page 0x10 is never swallowed twice. From
 * every phase of the cycle (so every cursor phase against the 80/81 pair) and
 * with the result 0 to 3 slots on: page 0x10 in every 9 consecutive slots,
 * and both copies out.
 */
ZTEST(radiant_profile_power, test_a_crank_rotation_keeps_page_0x10_one_in_nine_through_a_response)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_cfg cfg;

	power_cfg(&cfg, false);
	cfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE;
	cfg.pages[1] = RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE;
	cfg.pages[2] = RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE;
	cfg.pages[3] = PAGE_STD;
	cfg.n_pages = 4u;

	for (uint32_t d = 0u; d <= 3u; d++) {
		for (uint32_t p = CYCLE; p < 2u * CYCLE; p++) {
			uint32_t at[4];
			uint32_t last_std = 0u;

			zassert_ok(radiant_profile_power_init(&pw, &cfg));
			radiant_profile_energy_init(&en);
			cal_run(&pw, p + 40u, p, p + d);
			zassert_equal(2u, cal_copies(&r, at, ARRAY_SIZE(at)), "p %u d %u", p, d);
			for (uint32_t s = 0u; s < r.n; s++) {
				if (r.body[s][0] == PAGE_STD) {
					last_std = s;
				}
				if (s >= 8u) {
					zassert_true(s - last_std < 9u,
						     "p %u d %u: no page 0x10 in slots %u..%u", p, d,
						     s - 8u, s);
				}
			}
		}
	}
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

/*
 * C3 and C5 for the calibration response with page 82 on (every 13 data
 * slots, so page 82's guard often meets the copies and the client): a client
 * claiming every offer, a request from every phase, the result at once or
 * two slots on. Against the provenance-off run of the same script: every
 * copy and every page 82 in the same slot, and every slot the client did not
 * take byte-identical to the off run.
 */
ZTEST(radiant_profile_power, test_a_response_with_page_82_keeps_its_provenance_off_slot)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_ext ext;
	uint32_t                         claimed = 0u;

	p82_every = 13u;
	for (uint32_t d = 0u; d <= 2u; d += 2u) {
		for (uint32_t p = CYCLE; p < 2u * CYCLE; p++) {
			uint32_t off_at[4];
			uint32_t on_at[4];
			uint32_t slots = p + 40u;

			power_up(&pw, false);
			cal_run(&pw, slots, p, p + d);
			memcpy(&r_off, &r, sizeof(r));
			zassert_equal(2u, cal_copies(&r_off, off_at, ARRAY_SIZE(off_at)));

			power_up(&pw, false);
			tc_reset(&tc, &pw, 0u);
			ext = tc_ext(&tc);
			zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
			cal_run(&pw, slots, p, p + d);
			zassert_equal(2u, cal_copies(&r, on_at, ARRAY_SIZE(on_at)));

			zassert_equal(off_at[0], on_at[0], "p %u d %u", p, d);
			zassert_equal(off_at[1], on_at[1], "p %u d %u", p, d);
			for (uint32_t s = 0u; s < slots; s++) {
				if (r.kind[s] == RADIANT_PROFILE_SLOT_CLIENT) {
					claimed++;
					zassert_equal(PAGE_STD, r_off.body[s][0], "p %u slot %u", p, s);
					continue;
				}
				zassert_mem_equal(r_off.body[s], r.body[s], 8u, "p %u d %u slot %u",
						  p, d, s);
			}
		}
	}
	zassert_true(claimed > 0u);
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */
