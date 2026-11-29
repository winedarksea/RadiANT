/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The FE-C master's provenance slot-3 seam (radiant_profile_fec_tx_set_ext()),
 * against docs/radiant-security.md 12.3.11's rules F1 to F5:
 *
 *   F1  provenance pages in available slots 3 only, every FE-C interleave
 *       minimum held with every available slot 3 claimed;
 *   F2  with provenance idle, slot 3 chosen exactly as with provenance off;
 *   F3  round robin page 71 -> on-request -> provenance while provenance is
 *       pending;
 *   F4  page 71 waits at most 14 messages (19 across a common-page group),
 *       including under a Zwift-rate command script;
 *   F5  provenance gets at least one of every three available slots 3 while
 *       pending, including under that script.
 *
 * Plus the seam's own contract: claim() is a peek and sent() settles each
 * true claim exactly once, a refused transmit costs provenance neither its
 * page (its turn is spent, so page 71 keeps F4's bound under refusals), the
 * common group is never offered, and a claim made
 * while another thread publishes the page never pairs one page's payload with
 * another's MAC. Built only with CONFIG_RADIANT_SEC_PROVENANCE (scenario
 * radiant.unit.provenance); with the symbol off this file is empty and
 * test_profile_fec_tx.c's cases are the provenance-off reference, run
 * unchanged in both builds.
 *
 * Message index i is counted from radiant_profile_fec_tx_init(), one per
 * non-idle radiant_profile_fec_tx_next(): group i / 5, group slot i % 5, and
 * group g is the common-page group when g % 13 == 12. The tests compute that
 * position themselves rather than reading the master's counters, so a master
 * that miscounted its own groups would fail here.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_profile_sched.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

/* 12.3.1: session pages and response frames. */
#define PAGE_SESSION  0xF5u
#define PAGE_RESPONSE 0xF6u

/* Body byte [1] of the test client's pages, so a test can tell them apart. */
#define KIND_FILL  0x01u /* the "always something pending" client */
#define KIND_CKPT  0x02u /* a checkpoint */
#define KIND_OWED  0x03u /* a notice or a transfer frame (12.3.8's owed class) */

/* FE-C at 8192/32768 s: 4 messages a second. */
#define MSG_MS 250u

/* ── Position of a message in the five-message group ────────────────────── */

static uint32_t slot_of(uint32_t i)
{
	return i % RADIANT_PROFILE_FEC_TX_GROUP_SLOTS;
}

static bool common_group_at(uint32_t i)
{
	uint32_t g = i / RADIANT_PROFILE_FEC_TX_GROUP_SLOTS;

	return (g % RADIANT_PROFILE_FEC_TX_COMMON_GROUP) ==
	       (RADIANT_PROFILE_FEC_TX_COMMON_GROUP - 1u);
}

static bool available_slot3_at(uint32_t i)
{
	return slot_of(i) == 3u && !common_group_at(i);
}

/* Available slots 3 among the first n messages. */
static uint32_t available_slots3(uint32_t n)
{
	uint32_t k = 0u;

	for (uint32_t i = 0; i < n; i++) {
		k += available_slot3_at(i) ? 1u : 0u;
	}
	return k;
}

/* Messages of common-page groups in [from, to): what F4 leaves uncounted. */
static uint32_t common_messages_between(uint32_t from, uint32_t to)
{
	uint32_t n = 0u;

	for (uint32_t i = from; i < to; i++) {
		n += common_group_at(i) ? 1u : 0u;
	}
	return n;
}

/* Common-page groups that have at least one message in [from, to). */
static uint32_t common_groups_between(uint32_t from, uint32_t to)
{
	uint32_t n = 0u;

	for (uint32_t i = from; i < to; i++) {
		if (common_group_at(i) && slot_of(i) == 0u) {
			n++;
		} else if (i == from && common_group_at(i)) {
			n++;
		}
	}
	return n;
}

/* ── The masters ────────────────────────────────────────────────────────── */

static void init_trainer(struct radiant_profile_fec_tx *tx)
{
	struct radiant_profile_fec_tx_cfg cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 255u;
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 1u;
	cfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TRAINER;
	cfg.caps.capabilities = RADIANT_PROFILE_FEC_CAP_BASIC_RESISTANCE |
				RADIANT_PROFILE_FEC_CAP_TARGET_POWER |
				RADIANT_PROFILE_FEC_CAP_SIMULATION;

	zassert_equal(radiant_profile_fec_tx_init(tx, &cfg), 0);
}

static const uint8_t echo4[4] = { 0xFFu, 0x4Cu, 0x4Fu, 0xFFu };

static void answer(struct radiant_profile_fec_tx *tx, uint8_t seq)
{
	radiant_profile_fec_tx_command_answered(
		tx, RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE, seq,
		RADIANT_PROFILE_FEC_CMD_STATUS_PASS, echo4);
}

/* ── The test client ────────────────────────────────────────────────────── */

static uint8_t mac_of(const uint8_t *p)
{
	uint8_t m = 0xA5u;

	for (int k = 0; k < 7; k++) {
		m = (uint8_t)((m << 1) | (m >> 7));
		m ^= p[k];
	}
	return m;
}

static void make_page(uint8_t *p, uint8_t page, uint8_t kind, uint32_t seq)
{
	p[0] = page;
	p[1] = kind;
	p[2] = (uint8_t)seq;
	p[3] = (uint8_t)(seq >> 8);
	p[4] = (uint8_t)(seq >> 16);
	p[5] = (uint8_t)(seq >> 24);
	p[6] = (uint8_t)~seq;
	p[7] = mac_of(p);
}

static uint32_t seq_of(const uint8_t *p)
{
	return (uint32_t)p[2] | ((uint32_t)p[3] << 8) | ((uint32_t)p[4] << 16) |
	       ((uint32_t)p[5] << 24);
}

static bool page_whole(const uint8_t *p)
{
	return p[6] == (uint8_t)~seq_of(p) && p[7] == mac_of(p);
}

enum client_mode {
	CLIENT_IDLE,    /* nothing ever pending */
	CLIENT_ALWAYS,  /* a page pending at every claim */
	CLIENT_BAD,     /* a page the seam must refuse (byte [0] below 0xE0) */
	CLIENT_SESSION, /* checkpoints every T plus an owed queue (12.3.8) */
};

struct client {
	enum client_mode mode;
	uint8_t          bad_page;

	/* CLIENT_ALWAYS: the next page's number, consumed by sent(true). */
	uint32_t seq;

	/* CLIENT_SESSION. */
	uint32_t T_msgs;
	uint32_t next_ckpt_at;
	bool     ckpt_pending;
	uint32_t ckpt_id;
	uint32_t merges;
	uint32_t owed_left;
	uint32_t owed_seq;
	uint8_t  since_owed; /* provenance pages since the owed class last went */

	/* The exactly-once ledger. */
	bool     outstanding;
	uint8_t  last_claim[8];
	uint32_t claims;     /* claim() returned true */
	uint32_t claims_any; /* claim() was called */
	uint32_t sent_true;
	uint32_t sent_false;
	uint32_t sent_wrong_body;
	uint32_t claim_while_outstanding;

	/* Where claim() was asked: the runner's message index. */
	uint32_t now;
	uint32_t asked_outside_available_slot3;

	/* A test that wants claim() to call back into the master. */
	struct radiant_profile_fec_tx *reenter;
	int      reenter_set_ext_rc;
	enum radiant_profile_slot_kind reenter_next_kind;
};

static void session_tick(struct client *c, uint32_t i)
{
	if (c->mode != CLIENT_SESSION || c->T_msgs == 0u) {
		return;
	}
	if (i >= c->next_ckpt_at) {
		/* An unsent checkpoint is superseded by the next interval's:
		 * the two intervals merge (12.3.8's T = 2 s caveat). */
		if (c->ckpt_pending) {
			c->merges++;
		}
		c->ckpt_pending = true;
		c->ckpt_id++;
		c->next_ckpt_at += c->T_msgs;
	}
}

static bool client_claim(uint8_t *body, void *user)
{
	struct client *c = user;
	bool           owed;

	c->claims_any++;
	if (!available_slot3_at(c->now)) {
		c->asked_outside_available_slot3++;
	}
	if (c->reenter != NULL) {
		uint8_t                           tmp[8];
		struct radiant_profile_fec_tx_ext e = { 0 };

		c->reenter_set_ext_rc = radiant_profile_fec_tx_set_ext(c->reenter, &e);
		c->reenter_next_kind = radiant_profile_fec_tx_next(c->reenter, tmp);
		radiant_profile_fec_tx_result(c->reenter, false);
	}

	switch (c->mode) {
	case CLIENT_ALWAYS:
		make_page(body, PAGE_SESSION, KIND_FILL, c->seq);
		break;
	case CLIENT_BAD:
		make_page(body, c->bad_page, KIND_FILL, c->seq);
		break;
	case CLIENT_SESSION:
		/* 12.3.8: checkpoints first, but a pending owed page gets at
		 * least one provenance slot in three. */
		owed = c->owed_left != 0u;
		if (owed && (!c->ckpt_pending || c->since_owed >= 2u)) {
			make_page(body, PAGE_RESPONSE, KIND_OWED, c->owed_seq);
		} else if (c->ckpt_pending) {
			make_page(body, PAGE_SESSION, KIND_CKPT, c->ckpt_id);
		} else {
			return false;
		}
		break;
	case CLIENT_IDLE:
	default:
		return false;
	}

	if (c->outstanding) {
		c->claim_while_outstanding++;
	}
	c->outstanding = true;
	memcpy(c->last_claim, body, 8);
	c->claims++;
	return true;
}

static void client_sent(const uint8_t *body, bool transmitted, void *user)
{
	struct client *c = user;

	if (!c->outstanding || memcmp(body, c->last_claim, 8) != 0) {
		c->sent_wrong_body++;
	}
	c->outstanding = false;
	if (!transmitted) {
		c->sent_false++;
		return;
	}
	c->sent_true++;

	switch (c->mode) {
	case CLIENT_ALWAYS:
		c->seq++;
		break;
	case CLIENT_SESSION:
		if (body[1] == KIND_OWED) {
			c->owed_left--;
			c->owed_seq++;
			c->since_owed = 0u;
		} else {
			if (seq_of(body) == c->ckpt_id) {
				c->ckpt_pending = false;
			}
			if (c->owed_left != 0u) {
				c->since_owed++;
			}
		}
		break;
	default:
		break;
	}
}

static void attach(struct radiant_profile_fec_tx *tx, struct client *c,
		   enum client_mode mode)
{
	struct radiant_profile_fec_tx_ext ext = {
		.claim = client_claim,
		.sent = client_sent,
		.user = c,
	};

	memset(c, 0, sizeof(*c));
	c->mode = mode;
	zassert_equal(radiant_profile_fec_tx_set_ext(tx, &ext), 0);
}

/* Every true claim settled once, with its own body, and none overlapping. */
static void assert_ledger(const struct client *c)
{
	zassert_false(c->outstanding, "a claim is still unsettled");
	zassert_equal(c->claims, c->sent_true + c->sent_false,
		      "claims %u, sent %u + %u", c->claims, c->sent_true,
		      c->sent_false);
	zassert_equal(c->sent_wrong_body, 0u);
	zassert_equal(c->claim_while_outstanding, 0u);
	zassert_equal(c->asked_outside_available_slot3, 0u,
		      "claim() asked outside an available slot 3");
}

/* ── One message ────────────────────────────────────────────────────────── */

/* The long runs: 4000 messages (about 17 min of 4 Hz traffic) on native_sim.
 * On a board (the nRF54L15 DK's hardware run shares one RAM image with every
 * suite) a short version, four common-page cycles of 65 messages, as
 * test_profile_power.c does for its own long runs: the full-length runs stay
 * native-only. Every assert below scales with LONG_RUN (n_80 needs a
 * multiple of 65 or 4000's remainder, both exact). */
#if defined(CONFIG_ARCH_POSIX)
#define LONG_RUN 4000u
#else
#define LONG_RUN (65u * 4u)
#endif

static uint8_t run_page[LONG_RUN];
static uint8_t run_kind[LONG_RUN];
static uint8_t run_body1[LONG_RUN];

/* The round-robin runs read run_page[], so they stay inside it. */
#define F3_RUN ((LONG_RUN < 1300u) ? LONG_RUN : 1300u)

/* Page 71's pending episodes, measured from the runner's side: from the
 * message before which a command was answered with no page 71 pending, to the
 * message that carried page 71. */
struct wait71 {
	bool     pending;
	uint32_t since;
	uint32_t episodes;
	uint32_t max_plain;  /* no common group in between */
	uint32_t max_common; /* one in between */
	uint32_t over;       /* episodes beyond F4's bound */
};

static void wait71_arm(struct wait71 *w, uint32_t i)
{
	if (!w->pending) {
		w->pending = true;
		w->since = i;
	}
}

static void wait71_sent(struct wait71 *w, uint32_t i)
{
	uint32_t waited;
	uint32_t commons;

	if (!w->pending) {
		return;
	}
	w->pending = false;
	w->episodes++;
	waited = i - w->since;
	commons = common_groups_between(w->since, i);
	if (commons == 0u) {
		w->max_plain = MAX(w->max_plain, waited);
		if (waited > RADIANT_PROFILE_FEC_TX_EXT_MAX_WAIT_71) {
			w->over++;
		}
	} else {
		w->max_common = MAX(w->max_common, waited);
		/* F4 does not count the common-group messages that actually
		 * fell inside the wait - all five of an intervening group, or
		 * only the remainder of one the wait started in. */
		if (waited > RADIANT_PROFILE_FEC_TX_EXT_MAX_WAIT_71_COMMON ||
		    waited - common_messages_between(w->since, i) >
			    RADIANT_PROFILE_FEC_TX_EXT_MAX_WAIT_71) {
			w->over++;
		}
	}
}

/* Set by a test that wants every provenance write refused by the "radio". */
static bool refuse_prov_writes;

static uint8_t step(struct radiant_profile_fec_tx *tx, struct client *c,
		    uint32_t i, bool transmitted)
{
	uint8_t                        body[8];
	enum radiant_profile_slot_kind kind;

	if (c != NULL) {
		c->now = i;
		session_tick(c, i);
	}
	zassert_equal(radiant_profile_fec_tx_messages(tx), i);
	kind = radiant_profile_fec_tx_next(tx, body);
	zassert_not_equal(kind, RADIANT_PROFILE_SLOT_IDLE, "message %u", i);
	if (refuse_prov_writes && body[0] >= RADIANT_PROFILE_FEC_TX_EXT_PAGE_FIRST) {
		transmitted = false;
	}
	radiant_profile_fec_tx_result(tx, transmitted);

	if (i < LONG_RUN) {
		run_page[i] = body[0];
		run_kind[i] = (uint8_t)kind;
		run_body1[i] = body[1];
	}

	/* F1, on every message of every run in this file. */
	if (body[0] >= RADIANT_PROFILE_FEC_TX_EXT_PAGE_FIRST) {
		zassert_true(available_slot3_at(i),
			     "provenance page at message %u (slot %u%s)", i,
			     slot_of(i), common_group_at(i) ? ", common group" : "");
	}
	return body[0];
}

static bool is_prov(uint8_t page)
{
	return page >= RADIANT_PROFILE_FEC_TX_EXT_PAGE_FIRST;
}

/* The worst gap between pages, as test_profile_fec_tx.c measures it. */
static uint32_t worst_gap(uint32_t n, uint8_t page)
{
	uint32_t last = 0u;
	uint32_t worst = 0u;
	bool     seen = false;

	for (uint32_t i = 0; i < n; i++) {
		if (run_page[i] != page) {
			continue;
		}
		if (seen && (i - last) > worst) {
			worst = i - last;
		}
		if (!seen && (i + 1u) > worst) {
			worst = i + 1u;
		}
		seen = true;
		last = i;
	}
	return seen ? worst : n;
}

/* Keep the one on-request slot busy: page 54, refilled when it runs out. */
static void keep_requesting(struct radiant_profile_fec_tx *tx)
{
	if (tx->on_request_left == 0u) {
		zassert_equal(radiant_profile_fec_tx_request(
				      tx, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 127u),
			      0);
	}
}

/* ── F2: idle provenance is provenance off ──────────────────────────────── */

#define F2_RUN 264u

/* The same command and request script on two masters, one with a client. */
static void f2_script(struct radiant_profile_fec_tx *tx, uint32_t i)
{
	if ((i % 17u) == 0u) {
		answer(tx, (uint8_t)i);
	}
	if ((i % 50u) == 7u) {
		zassert_equal(radiant_profile_fec_tx_request(
				      tx, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 2u),
			      0);
	}
}

static void f2_compare(enum client_mode mode, uint8_t bad_page)
{
	struct radiant_profile_fec_tx off;
	struct radiant_profile_fec_tx on;
	struct client                 c;

	init_trainer(&off);
	init_trainer(&on);
	attach(&on, &c, mode);
	c.bad_page = bad_page;

	for (uint32_t i = 0; i < F2_RUN; i++) {
		uint8_t a[8];
		uint8_t b[8];

		f2_script(&off, i);
		f2_script(&on, i);
		c.now = i;
		zassert_equal(radiant_profile_fec_tx_next(&off, a),
			      radiant_profile_fec_tx_next(&on, b), "message %u", i);
		radiant_profile_fec_tx_result(&on, true);
		zassert_mem_equal(a, b, 8, "message %u", i);
	}

	/* It was asked, on every available slot 3, and declined or was
	 * refused each time. */
	zassert_equal(c.claims_any, available_slots3(F2_RUN),
		      "asked %u times", c.claims_any);
	zassert_equal(c.sent_true, 0u);
	assert_ledger(&c);
}

ZTEST(radiant_profile_fec_tx_prov, test_f2_an_idle_client_transmits_exactly_as_none)
{
	f2_compare(CLIENT_IDLE, 0u);
}

ZTEST(radiant_profile_fec_tx_prov, test_f2_a_refused_body_transmits_exactly_as_none)
{
	/* Pages a legacy receiver would read: page 71, page 25, page 80 and
	 * the last value below the manufacturer range. */
	f2_compare(CLIENT_BAD, RADIANT_PROFILE_FEC_PAGE_CMD_STATUS);
	f2_compare(CLIENT_BAD, RADIANT_PROFILE_FEC_PAGE_TRAINER);
	f2_compare(CLIENT_BAD, RADIANT_PROFILE_COMMON_PAGE_80);
	f2_compare(CLIENT_BAD, RADIANT_PROFILE_FEC_TX_EXT_PAGE_FIRST - 1u);
}

ZTEST(radiant_profile_fec_tx_prov, test_f2_a_detached_client_transmits_exactly_as_none)
{
	struct radiant_profile_fec_tx off;
	struct radiant_profile_fec_tx on;
	struct client                 c;

	init_trainer(&off);
	init_trainer(&on);
	attach(&on, &c, CLIENT_ALWAYS);
	zassert_equal(radiant_profile_fec_tx_set_ext(&on, NULL), 0);

	for (uint32_t i = 0; i < F2_RUN; i++) {
		uint8_t a[8];
		uint8_t b[8];

		f2_script(&off, i);
		f2_script(&on, i);
		(void)radiant_profile_fec_tx_next(&off, a);
		(void)radiant_profile_fec_tx_next(&on, b);
		zassert_mem_equal(a, b, 8, "message %u", i);
	}
	zassert_equal(c.claims_any, 0u);
}

/* ── F1: every available slot 3 claimed ─────────────────────────────────── */

ZTEST(radiant_profile_fec_tx_prov, test_f1_every_available_slot3_claimed_and_nothing_else)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	uint32_t                      n_prov = 0u;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);

	for (uint32_t i = 0; i < LONG_RUN; i++) {
		uint8_t page = step(&tx, &c, i, true);

		/* With nothing else pending, every available slot 3 is
		 * provenance's and nothing else is. */
		zassert_equal(is_prov(page), available_slot3_at(i), "message %u", i);
		if (is_prov(page)) {
			n_prov++;
		}
	}

	zassert_equal(n_prov, available_slots3(LONG_RUN), "%u", n_prov);
	zassert_equal(c.sent_true, n_prov);
	assert_ledger(&c);
}

/* The four SS10.1 minimums and the common pair, over a run where every
 * available slot 3 goes to provenance or page 71 (commands every 1.3 s). */
ZTEST(radiant_profile_fec_tx_prov, test_f1_fec_minimums_hold_with_every_slot3_claimed)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	uint32_t                      next_cmd_ms = 0u;
	uint32_t                      n_80 = 0u;
	uint32_t                      last_80 = 0u;
	bool                          pair16 = false;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);

	for (uint32_t i = 0; i < LONG_RUN; i++) {
		if (i * MSG_MS >= next_cmd_ms) {
			answer(&tx, (uint8_t)i);
			next_cmd_ms += 1300u;
		}
		(void)step(&tx, &c, i, true);

		/* No available slot 3 carries the equipment page: it is
		 * claimed by somebody every time. */
		if (available_slot3_at(i)) {
			zassert_not_equal(run_page[i], RADIANT_PROFILE_FEC_PAGE_TRAINER,
					  "message %u", i);
		}
		if (run_page[i] == RADIANT_PROFILE_COMMON_PAGE_80) {
			zassert_equal(run_kind[i], RADIANT_PROFILE_SLOT_COMMON_80);
			if (n_80 != 0u) {
				zassert_equal(i - last_80,
					      RADIANT_PROFILE_FEC_TX_COMMON_INTERVAL);
			}
			n_80++;
			last_80 = i;
		}
		if (i != 0u && run_page[i] == RADIANT_PROFILE_COMMON_PAGE_81) {
			zassert_equal(run_page[i - 1u], RADIANT_PROFILE_COMMON_PAGE_80,
				      "message %u", i);
		}
		if (i != 0u && run_page[i] == RADIANT_PROFILE_FEC_PAGE_GENERAL &&
		    run_page[i - 1u] == RADIANT_PROFILE_FEC_PAGE_GENERAL) {
			pair16 = true;
		}
	}

	zassert_true(worst_gap(LONG_RUN, RADIANT_PROFILE_FEC_PAGE_GENERAL) <=
		     RADIANT_PROFILE_FEC_TX_MAX_GAP_16);
	zassert_true(worst_gap(LONG_RUN, RADIANT_PROFILE_FEC_PAGE_TRAINER) <=
		     RADIANT_PROFILE_FEC_TX_MAX_GAP_19);
	zassert_true(worst_gap(LONG_RUN, RADIANT_PROFILE_FEC_PAGE_SETTINGS) <=
		     RADIANT_PROFILE_FEC_TX_MAX_GAP_SETTINGS);
	zassert_true(pair16);
#if defined(CONFIG_ARCH_POSIX)
	zassert_true(LONG_RUN >= 4000u, "the native run is the full-length one");
#endif
	zassert_equal(n_80, LONG_RUN / 65u);
	assert_ledger(&c);
}

/*
 * F1 as 12.3.11 states it (1b round 2): slots 0, 1, 2 and 4 carry exactly what
 * they carry with provenance off, no common-page group carries a provenance
 * page, and a provenance page appears only in an available slot 3, in place of
 * the equipment page as page 71 takes it. Compared byte for byte against a
 * master with no client running the same command and request script, with
 * every available slot 3 claimed.
 */
ZTEST(radiant_profile_fec_tx_prov, test_f1_other_slots_and_common_group_match_provenance_off)
{
	struct radiant_profile_fec_tx off;
	struct radiant_profile_fec_tx on;
	struct client                 c;
	uint32_t                      next_cmd_ms = 0u;
	uint32_t                      n_prov = 0u;

	init_trainer(&off);
	init_trainer(&on);
	attach(&on, &c, CLIENT_ALWAYS);

	for (uint32_t i = 0; i < LONG_RUN; i++) {
		uint8_t a[8];
		uint8_t b[8];

		if (i * MSG_MS >= next_cmd_ms) {
			answer(&off, (uint8_t)i);
			answer(&on, (uint8_t)i);
			next_cmd_ms += 1300u;
		}
		if ((i % 97u) == 11u) {
			zassert_equal(radiant_profile_fec_tx_request(
					      &off, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 2u), 0);
			zassert_equal(radiant_profile_fec_tx_request(
					      &on, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 2u), 0);
		}
		c.now = i;
		zassert_not_equal(radiant_profile_fec_tx_next(&off, a),
				  RADIANT_PROFILE_SLOT_IDLE);
		zassert_not_equal(radiant_profile_fec_tx_next(&on, b),
				  RADIANT_PROFILE_SLOT_IDLE);
		radiant_profile_fec_tx_result(&on, true);

		if (!available_slot3_at(i)) {
			zassert_mem_equal(a, b, 8, "message %u (slot %u%s)", i, slot_of(i),
					  common_group_at(i) ? ", common group" : "");
			zassert_false(is_prov(b[0]));
			continue;
		}
		/* An available slot 3: provenance, page 71, the on-request
		 * page or the equipment page - never anything else. */
		zassert_true(is_prov(b[0]) ||
			     b[0] == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS ||
			     b[0] == RADIANT_PROFILE_FEC_PAGE_CAPABILITIES ||
			     b[0] == RADIANT_PROFILE_FEC_PAGE_TRAINER,
			     "message %u page 0x%02x", i, b[0]);
		if (is_prov(b[0])) {
			n_prov++;
		}
	}
	zassert_true(n_prov > 300u, "%u provenance pages", n_prov);
	assert_ledger(&c);
}

/*
 * The same F1 and F2 comparisons on a treadmill with page 18 on: page 19 in
 * slots 2 and 3, and slot 4 alternating pages 17 and 18 - an alternation that
 * advances only when a settings page goes out, so it is the slot-4 state a
 * seam bug would most easily disturb. Against a master with no client, same
 * command and request script.
 */
static void init_treadmill_metabolic(struct radiant_profile_fec_tx *tx)
{
	struct radiant_profile_fec_tx_cfg cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 255u;
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 1u;
	cfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TREADMILL;
	cfg.caps.capabilities = RADIANT_PROFILE_FEC_CAP_SIMULATION;
	cfg.metabolic = true;

	zassert_equal(radiant_profile_fec_tx_init(tx, &cfg), 0);
}

static void treadmill_compare(enum client_mode mode)
{
	struct radiant_profile_fec_tx off;
	struct radiant_profile_fec_tx on;
	struct client                 c;
	uint32_t                      next_cmd_ms = 0u;
	uint32_t                      n_prov = 0u;
	uint32_t                      n_18 = 0u;

	init_treadmill_metabolic(&off);
	init_treadmill_metabolic(&on);
	attach(&on, &c, mode);

	for (uint32_t i = 0; i < LONG_RUN; i++) {
		uint8_t a[8];
		uint8_t b[8];

		if (i * MSG_MS >= next_cmd_ms) {
			answer(&off, (uint8_t)i);
			answer(&on, (uint8_t)i);
			next_cmd_ms += 1300u;
		}
		if ((i % 97u) == 11u) {
			zassert_equal(radiant_profile_fec_tx_request(
					      &off, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 2u), 0);
			zassert_equal(radiant_profile_fec_tx_request(
					      &on, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 2u), 0);
		}
		c.now = i;
		zassert_not_equal(radiant_profile_fec_tx_next(&off, a),
				  RADIANT_PROFILE_SLOT_IDLE);
		zassert_not_equal(radiant_profile_fec_tx_next(&on, b),
				  RADIANT_PROFILE_SLOT_IDLE);
		radiant_profile_fec_tx_result(&on, true);
		if (a[0] == RADIANT_PROFILE_FEC_PAGE_METABOLIC) {
			n_18++;
		}

		if (mode == CLIENT_IDLE || !available_slot3_at(i)) {
			/* F2 everywhere with an idle client; F1 off slot 3. */
			zassert_mem_equal(a, b, 8, "message %u (slot %u%s)", i, slot_of(i),
					  common_group_at(i) ? ", common group" : "");
			zassert_false(is_prov(b[0]));
			continue;
		}
		zassert_true(is_prov(b[0]) ||
			     b[0] == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS ||
			     b[0] == RADIANT_PROFILE_FEC_PAGE_CAPABILITIES ||
			     b[0] == RADIANT_PROFILE_FEC_PAGE_TREADMILL,
			     "message %u page 0x%02x", i, b[0]);
		if (is_prov(b[0])) {
			n_prov++;
		}
	}
	/* Slot 4's alternation really ran: page 18 went out, as often as
	 * the provenance-off master sent it. */
	zassert_true(n_18 > 300u, "%u pages 18", n_18);
	if (mode == CLIENT_ALWAYS) {
		zassert_true(n_prov > 300u, "%u provenance pages", n_prov);
	} else {
		zassert_equal(c.sent_true, 0u);
	}
	assert_ledger(&c);
}

ZTEST(radiant_profile_fec_tx_prov, test_f1_treadmill_with_page_18_matches_provenance_off)
{
	treadmill_compare(CLIENT_ALWAYS);
}

ZTEST(radiant_profile_fec_tx_prov, test_f2_treadmill_with_page_18_idle_client_is_byte_identical)
{
	treadmill_compare(CLIENT_IDLE);
}

/* The common group is never offered: claim() is asked exactly once on each
 * available slot 3, never in a common group and never in another slot.
 * "Exactly once" holds because every encode succeeds in this run: a slot 3
 * whose page fails to encode is declined, the group does not advance, and
 * the same slot 3 is offered (and the client asked) again on the next call. */
ZTEST(radiant_profile_fec_tx_prov, test_f1_claim_is_never_asked_in_the_common_group)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	uint32_t                      available = 0u;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_IDLE);

	for (uint32_t i = 0; i < LONG_RUN; i++) {
		uint32_t before = c.claims_any;

		(void)step(&tx, &c, i, true);
		/* Once per available slot 3, given every encode succeeds. */
		zassert_equal(c.claims_any - before, available_slot3_at(i) ? 1u : 0u,
			      "message %u", i);
		if (available_slot3_at(i)) {
			available++;
		}
		if (common_group_at(i) && slot_of(i) == 3u) {
			zassert_equal(run_page[i], RADIANT_PROFILE_COMMON_PAGE_80);
		}
	}
	zassert_equal(c.claims_any, available);
	assert_ledger(&c);
}

/* ── F3: the round robin ────────────────────────────────────────────────── */

ZTEST(radiant_profile_fec_tx_prov, test_f3_three_classes_take_turns)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	uint32_t                      turn = 0u;
	static const uint8_t          order[3] = {
		RADIANT_PROFILE_FEC_PAGE_CMD_STATUS,
		RADIANT_PROFILE_FEC_PAGE_CAPABILITIES,
		PAGE_SESSION,
	};

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);

	for (uint32_t i = 0; i < F3_RUN; i++) {
		/* All three pending before every message. */
		answer(&tx, (uint8_t)i);
		keep_requesting(&tx);
		(void)step(&tx, &c, i, true);
		if (!available_slot3_at(i)) {
			continue;
		}
		/* The first round starts at page 71, the provenance-off
		 * order, then cycles exactly. */
		zassert_equal(run_page[i], order[turn % 3u], "slot 3 #%u at %u",
			      turn, i);
		turn++;
	}
	assert_ledger(&c);
}

ZTEST(radiant_profile_fec_tx_prov, test_f3_two_pending_classes_alternate)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	uint8_t                       prev = 0u;
	uint32_t                      n = 0u;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);

	/* Page 71 and provenance only: on-request is skipped, not waited for. */
	for (uint32_t i = 0; i < F3_RUN; i++) {
		answer(&tx, (uint8_t)i);
		(void)step(&tx, &c, i, true);
		if (!available_slot3_at(i)) {
			continue;
		}
		zassert_true(run_page[i] == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS ||
			     is_prov(run_page[i]));
		if (n != 0u) {
			zassert_not_equal(is_prov(run_page[i]), is_prov(prev),
					  "message %u", i);
		}
		prev = run_page[i];
		n++;
	}

	/* And on-request with provenance, no page 71. */
	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);
	n = 0u;
	for (uint32_t i = 0; i < F3_RUN; i++) {
		keep_requesting(&tx);
		(void)step(&tx, &c, i, true);
		if (!available_slot3_at(i)) {
			continue;
		}
		zassert_true(run_page[i] == RADIANT_PROFILE_FEC_PAGE_CAPABILITIES ||
			     is_prov(run_page[i]));
		if (n != 0u) {
			zassert_not_equal(is_prov(run_page[i]), is_prov(prev),
					  "message %u", i);
		}
		prev = run_page[i];
		n++;
	}
	assert_ledger(&c);
}

/* A class that took no slot (the equipment page went) leaves the order where
 * it was: provenance goes quiet for a while and page 71 is not skipped. */
ZTEST(radiant_profile_fec_tx_prov, test_f3_a_slot3_nobody_took_keeps_the_order)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_IDLE);

	/* Message 3: page 71 (provenance idle, F2). Message 8: nobody, page
	 * 25. Then provenance and page 71 both pending at message 13: page 71
	 * took the last slot, so provenance goes first. */
	answer(&tx, 1u);
	for (uint32_t i = 0; i < 13u; i++) {
		(void)step(&tx, &c, i, true);
	}
	zassert_equal(run_page[3], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS);
	zassert_equal(run_page[8], RADIANT_PROFILE_FEC_PAGE_TRAINER);

	c.mode = CLIENT_ALWAYS;
	answer(&tx, 2u);
	for (uint32_t i = 13u; i < 19u; i++) {
		(void)step(&tx, &c, i, true);
	}
	zassert_true(is_prov(run_page[13]));
	zassert_equal(run_page[18], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS);
	assert_ledger(&c);
}

/* ── F4: page 71's bound ────────────────────────────────────────────────── */

/*
 * Every phase: page 71 armed at every distance 0..24 after its last send,
 * against every position in the 65-message cycle, with on-request and
 * provenance pending throughout - the worst case F4's proof names. The bound
 * must hold and must be reached, so this measures the rule rather than a
 * schedule that happens to be kinder.
 */
ZTEST(radiant_profile_fec_tx_prov, test_f4_page_71_waits_at_most_14_messages)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	struct wait71                 w = { 0 };
	uint32_t                      last_sent = 0u;
	uint32_t                      dist = 0u;
	uint32_t                      n = 0u;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);

	for (uint32_t i = 0; i < 40000u; i++) {
		uint8_t page;

		keep_requesting(&tx);
		if (!w.pending && (i - last_sent) >= dist) {
			answer(&tx, (uint8_t)i);
			wait71_arm(&w, i);
		}
		page = step(&tx, &c, i, true);
		if (page == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS) {
			wait71_sent(&w, i);
			last_sent = i;
			n++;
			dist = (n * 7u) % 25u;
		}
	}

	zassert_true(w.episodes > 1000u);
	zassert_equal(w.over, 0u);
	zassert_equal(w.max_plain, RADIANT_PROFILE_FEC_TX_EXT_MAX_WAIT_71,
		      "worst %u", w.max_plain);
	zassert_true(w.max_common <= RADIANT_PROFILE_FEC_TX_EXT_MAX_WAIT_71_COMMON &&
		     w.max_common > RADIANT_PROFILE_FEC_TX_EXT_MAX_WAIT_71,
		     "worst across a common group %u", w.max_common);
	assert_ledger(&c);
}

/*
 * F4 under refusals: every provenance write refused by the radio, page 71
 * armed at every distance, on-request pending throughout. A refused write
 * still spends provenance's turn, so page 71's bound holds exactly as with
 * accepted writes, and provenance's page is never consumed.
 */
ZTEST(radiant_profile_fec_tx_prov, test_f4_holds_when_every_provenance_write_is_refused)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	struct wait71                 w = { 0 };
	uint32_t                      last_sent = 0u;
	uint32_t                      n = 0u;
	uint32_t                      dist = 0u;
	uint32_t                      prov_slots = 0u;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);
	refuse_prov_writes = true;

	for (uint32_t i = 0; i < 20000u; i++) {
		uint8_t page;

		keep_requesting(&tx);
		if (!w.pending && (i - last_sent) >= dist) {
			answer(&tx, (uint8_t)i);
			wait71_arm(&w, i);
		}
		page = step(&tx, &c, i, true);
		if (is_prov(page)) {
			prov_slots++;
		}
		if (page == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS) {
			wait71_sent(&w, i);
			last_sent = i;
			n++;
			dist = (n * 7u) % 25u;
		}
	}
	refuse_prov_writes = false;

	zassert_true(w.episodes > 500u);
	zassert_equal(w.over, 0u, "worst %u / %u", w.max_plain, w.max_common);
	zassert_true(prov_slots > 500u);
	/* Every provenance slot refused: the client's first page is still
	 * its to send. */
	zassert_equal(c.seq, 0u);
	zassert_equal(c.sent_true, 0u);
	assert_ledger(&c);
}

/* With provenance idle the provenance-off bound holds (F2): page 71 goes in
 * the next available slot 3, at most 4 messages (9 across a common group). */
ZTEST(radiant_profile_fec_tx_prov, test_f4_idle_provenance_keeps_the_four_message_bound)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	struct wait71                 w = { 0 };
	uint32_t                      max_plain = 0u;
	uint32_t                      max_common = 0u;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_IDLE);

	for (uint32_t i = 0; i < 2000u; i++) {
		keep_requesting(&tx);
		if (!w.pending && (i % 3u) == 0u) {
			answer(&tx, (uint8_t)i);
			wait71_arm(&w, i);
		}
		if (step(&tx, &c, i, true) == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS) {
			uint32_t since = w.since;

			wait71_sent(&w, i);
			if (common_groups_between(since, i) == 0u) {
				max_plain = MAX(max_plain, i - since);
			} else {
				max_common = MAX(max_common, i - since);
			}
		}
	}
	/* On-request is pending throughout and still loses to page 71. */
	zassert_true(max_plain <= 4u, "%u", max_plain);
	zassert_true(max_common <= 9u, "%u", max_common);
	assert_ledger(&c);
}

/* ── F4 + F5 under Zwift ────────────────────────────────────────────────── */

/*
 * The ride the spike measured (docs spike-ride-results-20261128.md, segments
 * 4 and 7): a controller answering one command every 1.3 s, page 71 pending
 * almost always, and with "page 71 first" provenance got no slot 3 at all.
 * Ten minutes at 4 Hz. Provenance must get at least one of every three
 * consecutive available slots 3 (F5), page 71 must keep F4's bound for every
 * command, and the share must come out near F5's "about every second".
 */
ZTEST(radiant_profile_fec_tx_prov, test_f5_zwift_rate_commands_still_leave_provenance_its_share)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	struct wait71                 w = { 0 };
	uint32_t                      next_cmd_ms = 0u;
	uint32_t                      cmds = 0u;
	uint32_t                      avail = 0u;
	uint32_t                      prov = 0u;
	uint32_t                      run_without = 0u;
	uint32_t                      max_run_without = 0u;
	const uint32_t                n = 10u * 60u * 1000u / MSG_MS;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);

	for (uint32_t i = 0; i < n; i++) {
		uint8_t page;

		if (i * MSG_MS >= next_cmd_ms) {
			answer(&tx, (uint8_t)cmds);
			wait71_arm(&w, i);
			cmds++;
			next_cmd_ms += 1300u;
		}
		page = step(&tx, &c, i, true);
		if (page == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS) {
			wait71_sent(&w, i);
		}
		if (!available_slot3_at(i)) {
			continue;
		}
		avail++;
		if (is_prov(page)) {
			prov++;
			run_without = 0u;
		} else {
			run_without++;
			max_run_without = MAX(max_run_without, run_without);
		}
	}

	zassert_true(cmds >= 460u, "%u commands", cmds);
	/* F5: never three available slots 3 in a row without provenance. */
	zassert_true(max_run_without <= 2u, "%u in a row", max_run_without);
	/* "About every second": page 71 cannot take more than half, since a
	 * command every 5.2 messages is one per available slot 3 at most. */
	zassert_true(prov * 100u >= avail * 45u, "%u of %u", prov, avail);
	/* F4, for every command. */
	zassert_equal(w.over, 0u, "worst %u / %u", w.max_plain, w.max_common);
	/* One page 71 every other available slot 3 or so: a command answered
	 * while an earlier one's page 71 is still pending replaces it (one
	 * status slot, as with provenance off), so about half the commands'
	 * own page 71 is superseded - the cost 12.3.11 states as a longer
	 * wait. */
	zassert_true(w.episodes > 200u, "%u page 71 episodes", w.episodes);
	TC_PRINT("zwift: %u commands, %u page 71, provenance %u of %u slots 3, "
		 "worst page 71 wait %u (%u across a common group)\n",
		 cmds, w.episodes, prov, avail, w.max_plain, w.max_common);
	assert_ledger(&c);
}

/* ── A session at T = 2 s with a transfer active ────────────────────────── */

/*
 * The seam lets the client keep 12.3.8's sharing rule: checkpoints first, an
 * owed page (notice or transfer frame) at least one provenance slot in three.
 * It can, because claim() is a peek: the client's counters move only in
 * sent(true), so the slots it was asked about and did not get (page 71's
 * turns, F3) do not count against the owed class.
 */
static void run_session(bool zwift, uint32_t *transfer_done_at,
			uint32_t *merges_after)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	struct wait71                 w = { 0 };
	uint32_t                      next_cmd_ms = 0u;
	uint32_t                      since_owed_page = 0u;
	uint32_t                      merges_at_done = 0u;
	const uint32_t                start = 40u; /* 10 s in */
	const uint32_t                frames = 64u;
	const uint32_t                n = 3000u;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_SESSION);
	c.T_msgs = 2000u / MSG_MS;
	c.next_ckpt_at = c.T_msgs;
	*transfer_done_at = 0u;

	for (uint32_t i = 0; i < n; i++) {
		uint8_t page;

		if (i == start) {
			c.owed_left = frames;
		}
		if (zwift && i * MSG_MS >= next_cmd_ms) {
			answer(&tx, (uint8_t)i);
			wait71_arm(&w, i);
			next_cmd_ms += 1300u;
		}
		page = step(&tx, &c, i, true);
		if (page == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS) {
			wait71_sent(&w, i);
		}
		if (!is_prov(page)) {
			continue;
		}
		/* Within provenance's own slots: an owed page at least one
		 * in three while one is pending. */
		if (run_body1[i] == KIND_OWED) {
			since_owed_page = 0u;
		} else if (c.owed_left != 0u && i > start) {
			since_owed_page++;
			zassert_true(since_owed_page <= 2u,
				     "owed class starved at message %u", i);
		}
		if (*transfer_done_at == 0u && c.owed_left == 0u && i > start) {
			*transfer_done_at = i;
			merges_at_done = c.merges;
		}
	}

	zassert_not_equal(*transfer_done_at, 0u, "the transfer never finished");
	zassert_equal(w.over, 0u);
	*merges_after = c.merges - merges_at_done;
	assert_ledger(&c);
}

ZTEST(radiant_profile_fec_tx_prov, test_t2s_session_with_a_transfer_active)
{
	uint32_t done_at;
	uint32_t merges_after;

	/* No controller: provenance has every available slot 3 (12 in 65
	 * messages, 0.74 a second). The transfer's 64 frames get one slot in
	 * three at least, so they finish within 3 x 64 provenance slots; and
	 * once it is done T = 2 s (0.5 a second) keeps up. */
	run_session(false, &done_at, &merges_after);
	zassert_true(done_at - 40u <= (3u * 64u + 3u) * 65u / 12u,
		     "transfer took %u messages", done_at - 40u);
	/* Bar one merge where the common group's ten-message gap between
	 * available slots 3 spans two 8-message intervals: at most one a
	 * 65-message cycle (T = 2 s is below 12.3.11's 4 s floor). */
	zassert_true(merges_after <= (3000u - done_at) / 65u + 1u,
		     "%u merges after the transfer", merges_after);

	/* Under Zwift's commands the transfer still finishes and is never
	 * starved; T = 2 s needs more than FE-C can give there (12.3.11), so
	 * intervals merge - that is the documented cost, not a failure. */
	run_session(true, &done_at, &merges_after);
	zassert_true(done_at - 40u <= (3u * 64u + 3u) * 2u * 65u / 12u + 65u,
		     "transfer took %u messages under commands", done_at - 40u);
}

/* ── The seam's contract ────────────────────────────────────────────────── */

/*
 * A refused transmit leaks no slot: the client's page is not consumed (sent()
 * false with the same body) and goes out, unchanged, at provenance's next
 * turn. The turn itself is spent: the refused message still went out (the
 * radio repeats its old buffer) and counts toward page 71's wait, so page 71
 * goes next as with an accepted provenance page and F4 holds under refusals.
 */
ZTEST(radiant_profile_fec_tx_prov, test_a_refused_transmit_leaks_no_slot)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	uint32_t                      seq_refused = 0u;
	uint8_t                       refused[8] = { 0 };

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);

	for (uint32_t i = 0; i < 29u; i++) {
		bool     refuse = (i == 13u);
		uint32_t false_before = c.sent_false;

		answer(&tx, (uint8_t)i);
		keep_requesting(&tx);
		(void)step(&tx, &c, i, !refuse);
		if (refuse) {
			zassert_true(is_prov(run_page[13]));
			/* Exactly one sent(false), for this slot's own page. */
			zassert_equal(c.sent_false - false_before, 1u);
			seq_refused = seq_of(c.last_claim);
			memcpy(refused, c.last_claim, sizeof(refused));
			zassert_equal(c.seq, seq_refused, "a refused page was consumed");
		}
	}
	zassert_equal(run_page[3], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS);
	zassert_equal(run_page[8], RADIANT_PROFILE_FEC_PAGE_CAPABILITIES);
	zassert_true(is_prov(run_page[13]));
	/* Page 71 and on-request go on in turn: page 71 waited 14 messages
	 * (pending from message 4, sent at 18), not 19. */
	zassert_equal(run_page[18], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS);
	zassert_equal(run_page[23], RADIANT_PROFILE_FEC_PAGE_CAPABILITIES);
	/* Provenance's next turn carries the refused page, unchanged. */
	zassert_true(is_prov(run_page[28]));
	zassert_equal(run_body1[28], KIND_FILL);
	/* All eight bytes: message 28's claim, the body sent() settled as
	 * transmitted (assert_ledger), is the body refused at 13. */
	zassert_mem_equal(c.last_claim, refused, sizeof(refused));
	zassert_equal(c.seq, seq_refused + 1u);
	assert_ledger(&c);

	/* A refused page 71 or on-request slot changes nothing for provenance:
	 * the order moves on as with an accepted one. */
	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);
	for (uint32_t i = 0; i < 19u; i++) {
		answer(&tx, (uint8_t)i);
		keep_requesting(&tx);
		(void)step(&tx, &c, i, !(i == 3u || i == 8u));
	}
	zassert_true(is_prov(run_page[13]));
	zassert_equal(run_page[18], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS);
	/* Only the "not your turn" peeks at messages 3, 8 and 18. */
	zassert_equal(c.sent_false, 3u);
	assert_ledger(&c);
}

/*
 * 12.3.11 F3: a refused page 71 is handled as with provenance off - consumed,
 * never re-sent, and the order moves past it. With an idle client the master
 * matches a provenance-off one byte for byte through the refusal; with a busy
 * client, provenance takes the next available slot 3 and page 71 does not
 * come back until a new command arms it.
 */
ZTEST(radiant_profile_fec_tx_prov, test_a_refused_page_71_is_consumed_as_with_provenance_off)
{
	struct radiant_profile_fec_tx off;
	struct radiant_profile_fec_tx on;
	struct client                 c;

	init_trainer(&off);
	init_trainer(&on);
	attach(&on, &c, CLIENT_IDLE);
	answer(&off, 1u);
	answer(&on, 1u);
	for (uint32_t i = 0; i < 70u; i++) {
		uint8_t a[8];
		uint8_t b[8];

		c.now = i;
		(void)radiant_profile_fec_tx_next(&off, a);
		(void)radiant_profile_fec_tx_next(&on, b);
		/* Message 3 is page 71; its write is refused. */
		radiant_profile_fec_tx_result(&on, i != 3u);
		zassert_mem_equal(a, b, 8, "message %u", i);
		if (i == 3u) {
			zassert_equal(b[0], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS);
		} else {
			zassert_not_equal(b[0], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS,
					  "page 71 re-sent at %u", i);
		}
	}
	assert_ledger(&c);

	init_trainer(&on);
	attach(&on, &c, CLIENT_ALWAYS);
	answer(&on, 1u);
	for (uint32_t i = 0; i < 70u; i++) {
		(void)step(&on, &c, i, i != 3u);
	}
	zassert_equal(run_page[3], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS);
	zassert_true(is_prov(run_page[8]));
	for (uint32_t i = 4u; i < 70u; i++) {
		zassert_not_equal(run_page[i], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS,
				  "page 71 re-sent at %u", i);
	}
	assert_ledger(&c);
}

/* A slot the caller never reports is settled as transmitted by the next
 * next(): its bytes may be on the air. A second report does nothing. */
ZTEST(radiant_profile_fec_tx_prov, test_an_unreported_slot_counts_as_transmitted)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;
	uint8_t                       body[8];

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);

	for (uint32_t i = 0; i < 4u; i++) {
		c.now = i;
		(void)radiant_profile_fec_tx_next(&tx, body);
	}
	zassert_true(is_prov(body[0]));
	zassert_true(c.outstanding);
	zassert_equal(c.sent_true, 0u);

	c.now = 4u;
	(void)radiant_profile_fec_tx_next(&tx, body);
	zassert_false(c.outstanding);
	zassert_equal(c.sent_true, 1u);
	zassert_equal(c.seq, 1u);

	/* Reported late, and twice: neither does anything. */
	radiant_profile_fec_tx_result(&tx, false);
	radiant_profile_fec_tx_result(&tx, false);
	zassert_equal(c.sent_false, 0u);
	zassert_equal(c.sent_true, 1u);
	assert_ledger(&c);
}

ZTEST(radiant_profile_fec_tx_prov, test_set_ext_refusals_and_detach)
{
	struct radiant_profile_fec_tx     tx;
	struct client                     c;
	struct client                     c2;
	struct radiant_profile_fec_tx_ext half = { .claim = client_claim, .user = &c };
	struct radiant_profile_fec_tx_ext other = {
		.claim = client_claim, .sent = client_sent, .user = &c2,
	};
	uint8_t                           body[8];

	init_trainer(&tx);
	zassert_equal(radiant_profile_fec_tx_set_ext(NULL, NULL), -EINVAL);
	zassert_equal(radiant_profile_fec_tx_set_ext(&tx, &half), -EINVAL);
	half.claim = NULL;
	half.sent = client_sent;
	zassert_equal(radiant_profile_fec_tx_set_ext(&tx, &half), -EINVAL);

	attach(&tx, &c, CLIENT_ALWAYS);
	memset(&c2, 0, sizeof(c2));
	c2.mode = CLIENT_ALWAYS;
	/* Nothing is replaced silently. */
	zassert_equal(radiant_profile_fec_tx_set_ext(&tx, &other), -EBUSY);

	/* Detached with its slot open: settled without telling it. */
	for (uint32_t i = 0; i < 4u; i++) {
		c.now = i;
		(void)radiant_profile_fec_tx_next(&tx, body);
	}
	zassert_true(is_prov(body[0]));
	zassert_equal(radiant_profile_fec_tx_set_ext(&tx, NULL), 0);
	radiant_profile_fec_tx_result(&tx, true);
	zassert_equal(c.sent_true + c.sent_false, 0u);

	/* The order survives: the new client had the last turn, so with page
	 * 71 pending at the next available slot 3 page 71 goes first. */
	zassert_equal(radiant_profile_fec_tx_set_ext(&tx, &other), 0);
	answer(&tx, 9u);
	for (uint32_t i = 4u; i < 9u; i++) {
		c2.now = i;
		(void)radiant_profile_fec_tx_next(&tx, body);
		radiant_profile_fec_tx_result(&tx, true);
	}
	zassert_equal(body[0], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS);
	assert_ledger(&c2);
	zassert_equal(c2.sent_false, 1u);

	/* No master: nothing to do and nothing to crash. */
	radiant_profile_fec_tx_result(NULL, true);
}

/* claim() calling back into the master gets nothing: no nested slot, no
 * client swap from inside, no settle. */
ZTEST(radiant_profile_fec_tx_prov, test_claim_cannot_reenter_the_master)
{
	struct radiant_profile_fec_tx tx;
	struct client                 c;

	init_trainer(&tx);
	attach(&tx, &c, CLIENT_ALWAYS);
	c.reenter = &tx;
	c.reenter_set_ext_rc = 0;
	c.reenter_next_kind = RADIANT_PROFILE_SLOT_DATA;

	for (uint32_t i = 0; i < 9u; i++) {
		(void)step(&tx, &c, i, true);
	}
	zassert_equal(c.reenter_set_ext_rc, -EBUSY);
	zassert_equal(c.reenter_next_kind, RADIANT_PROFILE_SLOT_IDLE);
	zassert_true(is_prov(run_page[3]) && is_prov(run_page[8]));
	zassert_equal(c.sent_false, 0u);
	assert_ledger(&c);
}

/* ── Threads: the claim runs on two, the page is built on a third ───────── */

/*
 * apps/trainer drives the master from radiant's event thread and from the
 * system workqueue, serialised by k_sched_lock(), and the provenance latch
 * builds the page on yet another thread. The client hands the page over the
 * way the seam's contract asks - finished, then one 8-byte copy under a
 * spinlock - and this case checks that no claim, through the seam or
 * directly, ever sees one page's payload with another's MAC, while the
 * publisher deliberately yields half way through building every page.
 */
#define CC_STACK 2048
#define CC_PAGES 3000u
#define CC_LOOPS 4000u

K_THREAD_STACK_DEFINE(cc_stack_pub, CC_STACK);
K_THREAD_STACK_DEFINE(cc_stack_a, CC_STACK);
K_THREAD_STACK_DEFINE(cc_stack_b, CC_STACK);
K_THREAD_STACK_DEFINE(cc_stack_c, CC_STACK);
static struct k_thread cc_thr_pub;
static struct k_thread cc_thr_a;
static struct k_thread cc_thr_b;
static struct k_thread cc_thr_c;

static struct radiant_profile_fec_tx cc_tx;
static struct k_spinlock             cc_lock;
static uint8_t                       cc_page[8];
static atomic_t                      cc_torn;
static atomic_t                      cc_seen;
static atomic_t                      cc_claims;
static atomic_t                      cc_settled;
static atomic_t                      cc_bad_settle;
static atomic_t                      cc_direct;
static atomic_t                      cc_pub_done;

static void cc_copy(uint8_t *out)
{
	k_spinlock_key_t key = k_spin_lock(&cc_lock);

	memcpy(out, cc_page, 8);
	k_spin_unlock(&cc_lock, key);
}

/* The client's claim: one finished page, copied under the lock. */
static bool cc_peek(uint8_t *body)
{
	cc_copy(body);
	return body[0] != 0u;
}

/* What the seam last claimed and what the drivers put on the air, kept
 * under the drivers' own serialisation (k_sched_lock()). */
static uint8_t cc_last_claim[8];
static uint8_t cc_last_written[8];
static bool    cc_written_is_prov;

static bool cc_claim(uint8_t *body, void *user)
{
	ARG_UNUSED(user);
	if (!cc_peek(body)) {
		return false;
	}
	memcpy(cc_last_claim, body, 8);
	(void)atomic_inc(&cc_claims);
	return true;
}

/* sent() must carry exactly the page it settles: the one claimed, and, when
 * transmitted, the one written. A page the latch replaced in between must
 * not be what sent() reports. */
static void cc_sent(const uint8_t *body, bool transmitted, void *user)
{
	ARG_UNUSED(user);
	if (!page_whole(body) || memcmp(body, cc_last_claim, 8) != 0) {
		(void)atomic_inc(&cc_bad_settle);
	}
	if (transmitted &&
	    (!cc_written_is_prov || memcmp(body, cc_last_written, 8) != 0)) {
		(void)atomic_inc(&cc_bad_settle);
	}
	(void)atomic_inc(&cc_settled);
}

static void cc_publisher(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (uint32_t n = 1u; n <= CC_PAGES; n++) {
		uint8_t          p[8];
		k_spinlock_key_t key;

		/* The latch's work: payload first, then the MAC over it, with
		 * a reschedule in between. Never visible half done. */
		p[0] = PAGE_SESSION;
		p[1] = KIND_CKPT;
		p[2] = (uint8_t)n;
		p[3] = (uint8_t)(n >> 8);
		k_yield();
		p[4] = (uint8_t)(n >> 16);
		p[5] = (uint8_t)(n >> 24);
		p[6] = (uint8_t)~n;
		p[7] = mac_of(p);

		key = k_spin_lock(&cc_lock);
		memcpy(cc_page, p, 8);
		k_spin_unlock(&cc_lock, key);
		k_yield();
	}
	atomic_set(&cc_pub_done, 1);
}

/* load_fec_page(), as apps/trainer has it, plus the result report. */
static void cc_driver(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (uint32_t k = 0; k < CC_LOOPS; k++) {
		uint8_t                        body[8];
		enum radiant_profile_slot_kind kind;

		k_sched_lock();
		kind = radiant_profile_fec_tx_next(&cc_tx, body);
		if (kind != RADIANT_PROFILE_SLOT_IDLE) {
			/* The "write": what the radio now holds. */
			memcpy(cc_last_written, body, 8);
			cc_written_is_prov = is_prov(body[0]);
			radiant_profile_fec_tx_result(&cc_tx, ((k + (uintptr_t)p1) % 11u) != 0u);
		}
		k_sched_unlock();
		if (kind != RADIANT_PROFILE_SLOT_IDLE && is_prov(body[0])) {
			(void)atomic_inc(&cc_seen);
			if (!page_whole(body)) {
				(void)atomic_inc(&cc_torn);
			}
		}
		k_yield();
	}
}

/* A claim straight through the client, outside the master's lock: the
 * contract says claim() must be safe from any thread. */
static void cc_direct_claimer(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (uint32_t k = 0; k < CC_LOOPS; k++) {
		uint8_t body[8];

		if (cc_peek(body)) {
			(void)atomic_inc(&cc_direct);
			if (!page_whole(body)) {
				(void)atomic_inc(&cc_torn);
			}
		}
		k_yield();
	}
}

ZTEST(radiant_profile_fec_tx_prov, test_concurrent_claims_never_pair_payload_and_mac_across_pages)
{
	struct radiant_profile_fec_tx_ext ext = {
		.claim = cc_claim, .sent = cc_sent, .user = NULL,
	};
	const int prio = K_PRIO_PREEMPT(5);

	memset(cc_page, 0, sizeof(cc_page));
	memset(cc_last_claim, 0, sizeof(cc_last_claim));
	memset(cc_last_written, 0, sizeof(cc_last_written));
	cc_written_is_prov = false;
	atomic_clear(&cc_torn);
	atomic_clear(&cc_seen);
	atomic_clear(&cc_claims);
	atomic_clear(&cc_settled);
	atomic_clear(&cc_bad_settle);
	atomic_clear(&cc_direct);
	atomic_clear(&cc_pub_done);
	init_trainer(&cc_tx);
	zassert_equal(radiant_profile_fec_tx_set_ext(&cc_tx, &ext), 0);

	k_thread_create(&cc_thr_pub, cc_stack_pub, CC_STACK, cc_publisher, NULL,
			NULL, NULL, prio, 0, K_NO_WAIT);
	k_thread_create(&cc_thr_a, cc_stack_a, CC_STACK, cc_driver, (void *)1,
			NULL, NULL, prio, 0, K_NO_WAIT);
	k_thread_create(&cc_thr_b, cc_stack_b, CC_STACK, cc_driver, (void *)6,
			NULL, NULL, prio, 0, K_NO_WAIT);
	k_thread_create(&cc_thr_c, cc_stack_c, CC_STACK, cc_direct_claimer, NULL,
			NULL, NULL, prio, 0, K_NO_WAIT);

	zassert_equal(k_thread_join(&cc_thr_pub, K_FOREVER), 0);
	zassert_equal(k_thread_join(&cc_thr_a, K_FOREVER), 0);
	zassert_equal(k_thread_join(&cc_thr_b, K_FOREVER), 0);
	zassert_equal(k_thread_join(&cc_thr_c, K_FOREVER), 0);

	/* Settle the last slot, then the books must balance. */
	radiant_profile_fec_tx_result(&cc_tx, true);

	zassert_equal(atomic_get(&cc_pub_done), 1);
	zassert_true(atomic_get(&cc_seen) > 100, "%ld provenance pages",
		     (long)atomic_get(&cc_seen));
	zassert_true(atomic_get(&cc_direct) > 100);
	zassert_equal(atomic_get(&cc_torn), 0, "%ld torn pages",
		      (long)atomic_get(&cc_torn));
	zassert_equal(atomic_get(&cc_bad_settle), 0);
	zassert_equal(atomic_get(&cc_claims), atomic_get(&cc_settled),
		      "claims %ld settled %ld", (long)atomic_get(&cc_claims),
		      (long)atomic_get(&cc_settled));
	zassert_equal(radiant_profile_fec_tx_set_ext(&cc_tx, NULL), 0);
}

ZTEST_SUITE(radiant_profile_fec_tx_prov, NULL, NULL, NULL, NULL, NULL);

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */
