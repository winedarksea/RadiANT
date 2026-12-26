/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote/tests/replace - a new pairing over an old one (owner rulings 119 and
 * 120, 2026-12-23; docs/radiant-dual-radio.md 5.5): the old one works until the new
 * one is complete, a failed one changes nothing, a full pod gives up the pairing made
 * longest ago, and the power may go at every write.
 *
 * Three gear changers (the module's core), and rm_multi with a channel per link. A
 * channel stays on the first component it may take, as the radio does.
 *
 * With CONFIG_REMOTE_QUIET_LEVER the lever asks rm_link_answers() before it acknowledges.
 * Nobody else is on the air here, so every tagged answer is its own, and channel() checks
 * that it takes each one: through pairing, join, replacement and leaving.
 *
 * Provenance: this project's own specification.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_core.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_profile_actuator.h>

#include "rm_multi.h"

#define COMPS   3u
#define SLOT_MS 8
#define GC      RADIANT_ACT_SHIFTING_DEVICE_TYPE
#define IDENT   0xC0FFEE01u

struct comp {
	struct radiant_act_core core;
	struct radiant_act_shifting gc;
	struct radiant_act_shifting_config sc;
	struct radiant_act_config cfg;
	struct radiant_act_tx tx;
	bool on_air;
};

static const struct rm_control CONTROLS[] = {
	{ 0u, RADIANT_ACT_SHIFTING_FN_HARDER },
	{ 1u, RADIANT_ACT_SHIFTING_FN_EASIER },
};

static struct comp comps[COMPS];
static struct rm_multi m;
static uint8_t places;
static int64_t now;
static uint32_t rng;

static struct {
	uint8_t out[24];
	uint8_t n;
	uint16_t excluded[COMPS];
	uint8_t n_excluded;
	uint16_t slots;         /* as main.c's own_slots */
} chans[RM_LINKS_MAX];
static uint32_t took;           /* tagged answers */

/* The lever's flash. With `writes_left` 0 the power is gone: `off`. */
static struct {
	struct rm_pairing rec[RM_LINKS_MAX];
	bool have[RM_LINKS_MAX];
	struct rm_route_record route;
	bool have_route;
	int writes;
	int writes_left;        /* -1: no power cut */
	bool off;
	int fail_valid;         /* so many writes of a valid record fail */
	int fail_blank;         /* and so many of a blank one */
	struct {
		uint8_t key[16];
		uint32_t end;
	} ends[32];             /* the counter each key was reserved to */
	uint8_t n_ends;
	uint8_t most_channels;  /* open at one component at a time */
	uint16_t newest;        /* the component of the newest pairing stored whole */
	uint32_t newest_seq;
} nv;

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return bits >= 32 ? rng : (rng & ((1u << bits) - 1u));
}

/* ── The lever's io ─────────────────────────────────────────────────────── */

static int send(void *user, const uint8_t *data, uint8_t n)
{
	uint8_t ch = (uint8_t)(uintptr_t)user;

	if (chans[ch].n != 0u) {
		return -EBUSY;
	}
	memcpy(chans[ch].out, data, n);
	chans[ch].n = n;
	chans[ch].slots = rm_multi_slots(&m, ch);
	return 0;
}

static int send_frame(void *user, const uint8_t frame[8])
{
	return send(user, frame, 8u);
}

static int send_burst(void *user, const uint8_t burst[24])
{
	return send(user, burst, 24u);
}

/* One write. False: the power is gone. */
static bool write_one(void)
{
	if (nv.writes_left == 0) {
		nv.off = true;
	}
	if (nv.off) {
		return false;
	}
	nv.writes++;
	if (nv.writes_left > 0) {
		nv.writes_left--;
	}
	return true;
}

static void check_counter(const struct rm_pairing *p)
{
	uint8_t i;

	for (i = 0; i < nv.n_ends; i++) {
		if (memcmp(nv.ends[i].key, p->k_slot, 16) == 0) {
			zassert_true(p->counter_end >= nv.ends[i].end, "a counter went back");
			break;
		}
	}
	zassert_true(i < ARRAY_SIZE(nv.ends));
	memcpy(nv.ends[i].key, p->k_slot, 16);
	nv.ends[i].end = p->counter_end;
	nv.n_ends = MAX(nv.n_ends, i + 1u);
}

static int persist(void *user, const struct rm_pairing *p)
{
	uint8_t i = (uint8_t)(uintptr_t)user;

	if (p->valid != 0u && nv.fail_valid > 0) {
		nv.fail_valid--;
		return -EIO;
	}
	if (p->devnum == 0u && nv.fail_blank > 0) {
		nv.fail_blank--;
		return -EIO;
	}
	if (!write_one()) {
		return -EIO;
	}
	if (p->counter_end != 0u) {
		check_counter(p);
	}
	nv.rec[i] = *p;
	nv.have[i] = true;
	if (p->valid != 0u && p->seq > nv.newest_seq) {
		nv.newest = p->devnum;
		nv.newest_seq = p->seq;
	}
	return 0;
}

static void persist_route(void *user, const struct rm_route_record *r)
{
	(void)user;
	if (write_one()) {
		nv.route = *r;
		nv.have_route = true;
	}
}

static void boot(void)
{
	static struct rm_pairing stored[RM_LINKS_MAX];
	static struct rm_route_record route;
	const struct rm_pairing *restored[RM_LINKS_MAX] = { 0 };
	const struct rm_multi_io mio = { .persist_route = persist_route };
	struct rm_io io[RM_LINKS_MAX];

	nv.writes_left = -1;
	nv.off = false;
	memset(chans, 0, sizeof(chans));
	for (uint8_t i = 0; i < RM_LINKS_MAX; i++) {
		io[i] = (struct rm_io){ .user = (void *)(uintptr_t)i, .send_frame = send_frame,
					.send_burst = send_burst, .persist = persist };
		stored[i] = nv.rec[i];
		restored[i] = nv.have[i] ? &stored[i] : NULL;
	}
	route = nv.route;
	rm_multi_init(&m, places, io, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, IDENT, restored,
		      nv.have_route ? &route : NULL, &mio);
	for (uint8_t i = 0; i < m.links; i++) {
		m.link[i].keepalive_ms = 100u;
	}
}

/* ── The air ────────────────────────────────────────────────────────────── */

static bool excluded(uint8_t ch, uint16_t devnum)
{
	for (uint8_t i = 0; i < chans[ch].n_excluded; i++) {
		if (chans[ch].excluded[i] == devnum) {
			return true;
		}
	}
	return false;
}

static struct comp *master(uint8_t ch)
{
	struct rm_link *l = &m.link[ch];

	for (uint8_t i = 0; i < COMPS; i++) {
		if (!comps[i].on_air) {
			continue;
		}
		if (l->p.devnum == comps[i].cfg.devnum) {
			return &comps[i];
		}
		if (l->p.devnum == 0u && l->state == RM_PAIRING &&
		    !excluded(ch, comps[i].cfg.devnum) &&
		    rm_link_candidate(l, now, comps[i].cfg.devnum)) {
			return &comps[i];
		}
	}
	return NULL;
}

static void channel(uint8_t ch)
{
	struct comp *c;
	uint8_t buf[16];
	uint16_t left;

	if (!rm_multi_want(&m, ch)) {
		return;
	}
	c = master(ch);
	if (c != NULL && c->tx.npackets != 0u) {
		memcpy(buf, c->tx.packets, 8u * c->tx.npackets);
		if (c->tx.npackets == 2u) {
			zassert_true(rm_link_answers(chans[ch].slots, buf),
				     "its own answer, slot %u of 0x%x", buf[1] >> 4,
				     chans[ch].slots);
			took++;
		}
		rm_multi_hear(&m, ch, now, c->cfg.devnum, buf, 8u * c->tx.npackets);
	}
	if (c != NULL && !nv.off && chans[ch].n != 0u) {
		uint8_t n = chans[ch].n;

		chans[ch].n = 0u;
		(void)radiant_act_radiant_receive(&c->core, now, chans[ch].out, n);
		rm_multi_sent(&m, ch, now, true);
	}
	left = rm_link_take_dropped(&m.link[ch]);
	if (left != 0u && chans[ch].n_excluded < COMPS) {
		chans[ch].excluded[chans[ch].n_excluded++] = left;
	}
}

static void slot(void)
{
	for (uint8_t i = 0; i < COMPS; i++) {
		uint8_t open = 0u;

		radiant_act_advance(&comps[i].core, now);
		radiant_act_radiant_slot(&comps[i].core, now, &comps[i].tx);
		for (uint8_t ch = 0; ch < m.links; ch++) {
			open += rm_multi_want(&m, ch) &&
					m.link[ch].p.devnum == comps[i].cfg.devnum ? 1u : 0u;
		}
		nv.most_channels = MAX(nv.most_channels, open);
	}
	for (uint8_t ch = 0; ch < m.links && !nv.off; ch++) {
		channel(ch);
	}
	if (!nv.off) {
		rm_multi_tick(&m, now);
		for (uint8_t ch = 0; ch < m.links; ch++) {
			chans[ch].slots = rm_multi_slots(&m, ch);
		}
	}
	now += SLOT_MS;
}

static void run(int64_t ms)
{
	for (int64_t end = now + ms; now < end;) {
		slot();
	}
}

static void comp_start(uint8_t i)
{
	static const struct radiant_act_io io = { .random = rnd };
	struct comp *c = &comps[i];

	memset(c, 0, sizeof(*c));
	radiant_act_shifting_config_defaults(&c->sc);
	c->sc.gear_count = 12;
	c->sc.gear = 4;
	zassert_ok(radiant_act_shifting_init(&c->gc, &c->sc));
	radiant_act_config_defaults(&c->cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
	radiant_act_shifting_configure(&c->sc, &c->cfg);
	c->cfg.devnum = (uint16_t)(100u + i);
	c->cfg.has_radiant = true;
	zassert_ok(radiant_act_core_init(&c->core, &c->cfg, &radiant_act_shifting_ops, &c->gc,
					 &io, now));
	radiant_act_shifting_start(&c->core);
	c->on_air = true;
}

static void window(uint8_t i)
{
	zassert_ok(radiant_act_open_window(&comps[i].core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
}

static uint8_t slots(uint8_t i)
{
	return radiant_act_used_slots(&comps[i].core);
}

/* ── The lever ──────────────────────────────────────────────────────────── */

/* The hold on the lever, and what follows it until the attempt has ended. */
static enum rm_pair_end attempt(void)
{
	int64_t t0 = now;
	uint8_t scalar[32];
	int rc;

	for (uint8_t i = 0; i < 32u; i++) {
		scalar[i] = (uint8_t)rnd(NULL, 8);
	}
	rc = rm_multi_pair(&m, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar, GC,
			   rm_period_for(GC, 0u));
	zassert_true(rc >= 0, "%d", rc);
	chans[rc].n_excluded = 0u;
	while (m.pair_end == RM_PAIR_RUNS && !nv.off) {
		zassert_true(now - t0 < 62000);
		slot();
	}
	return m.pair_end;
}

static void pair_with(uint8_t i)
{
	window(i);
	zassert_equal(attempt(), RM_PAIR_JOINED, "with %u", i);
	run(3500);              /* the replaced one leaves */
	zassert_false(rm_multi_leaving(&m));
}

static uint16_t at(uint8_t place)
{
	const struct rm_link *l = rm_multi_at(&m, place);

	return l == NULL ? 0u : l->p.devnum;
}

/* A tap of control 0: how far each component shifted. */
static void tap(int moved[COMPS])
{
	uint8_t was[COMPS];

	for (uint8_t i = 0; i < COMPS; i++) {
		was[i] = comps[i].gc.gear;
	}
	(void)rm_multi_input(&m, now, 0u, true);
	run(80);
	(void)rm_multi_input(&m, now, 0u, false);
	run(1500);
	for (uint8_t i = 0; i < COMPS; i++) {
		moved[i] = (int)comps[i].gc.gear - was[i];
	}
}

/* A tap shifts component `want`, once, and no other. */
#define SHIFTS(want) do {                                                         \
		int moved_[COMPS];                                                \
		tap(moved_);                                                      \
		for (uint8_t k_ = 0; k_ < COMPS; k_++) {                          \
			zassert_equal(moved_[k_], k_ == (want) ? 1 : 0,           \
				      "component %u moved %d", k_, moved_[k_]);   \
		}                                                                 \
	} while (0)

static void start(uint8_t n)
{
	places = n;
	boot();
}

static void before(void *f)
{
	(void)f;
	memset(&nv, 0, sizeof(nv));
	now = 1000;
	rng = 0x13579BDFu;
	took = 0u;
	for (uint8_t i = 0; i < COMPS; i++) {
		comp_start(i);
	}
}

ZTEST_SUITE(rm_replace, NULL, NULL, before, NULL, NULL);

/* The new component gets the lever, and then the old one frees the slot. Until
 * 2026-12-23 the old pairing went first. */
ZTEST(rm_replace, test_the_new_pairing_replaces_the_old)
{
	start(1);
	pair_with(0);
	SHIFTS(0);
	zassert_true(took >= 3u, "the join and two inputs: %u", took);
	window(1);
	zassert_equal(attempt(), RM_PAIR_JOINED);
	zassert_equal(at(0), 101u);
	zassert_equal(slots(0), 1, "the old one goes after the new one is stored");
	run(3500);
	zassert_equal(slots(0), 0);
	zassert_equal(slots(1), 1);
	SHIFTS(1);
	boot();
	SHIFTS(1);
}

/* Nobody has a window: the old pairing is there, stored and at work, also during
 * the 30 s. */
ZTEST(rm_replace, test_a_failed_pairing_keeps_the_old)
{
	uint8_t scalar[32] = { 0x11 };
	int64_t t0;

	start(1);
	pair_with(0);
	t0 = now;
	zassert_true(rm_multi_pair(&m, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar, GC,
				   rm_period_for(GC, 0u)) >= 0);
	run(1000);
	SHIFTS(0);
	while (m.pair_end == RM_PAIR_RUNS) {
		zassert_true(now - t0 < 32000);
		slot();
	}
	zassert_true(now - t0 >= 29000, "%d ms", (int)(now - t0));
	zassert_equal(m.pair_end, RM_PAIR_FAILED);
	SHIFTS(0);
	zassert_equal(slots(0), 1);
	boot();
	SHIFTS(0);
}

/* The new component goes out of range after it gave a slot, before the join. */
ZTEST(rm_replace, test_a_component_that_goes_away_replaces_nothing)
{
	uint8_t scalar[32] = { 0x12 };

	start(1);
	pair_with(0);
	window(1);
	zassert_true(rm_multi_pair(&m, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar, GC,
				   rm_period_for(GC, 0u)) >= 0);
	while (m.fresh != RM_LINK_NONE && m.link[m.fresh].state == RM_PAIRING) {
		slot();
	}
	zassert_not_equal(m.fresh, RM_LINK_NONE);
	comps[1].on_air = false;
	run(35000);
	zassert_equal(m.pair_end, RM_PAIR_FAILED);
	SHIFTS(0);
	boot();
	SHIFTS(0);
}

/* It goes away later still: Request Control was answered (the slot is confirmed, and
 * the pairer done), and the description is not. */
ZTEST(rm_replace, test_a_join_that_gets_no_further_ends)
{
	uint8_t scalar[32] = { 0x14 };
	int64_t t0;

	start(1);
	pair_with(0);
	window(1);
	zassert_true(rm_multi_pair(&m, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar, GC,
				   rm_period_for(GC, 0u)) >= 0);
	while (!(m.link[m.fresh].first_rc_answered && m.link[m.fresh].described)) {
		slot();
	}
	comps[1].on_air = false;
	t0 = now;
	while (m.pair_end == RM_PAIR_RUNS) {
		zassert_true(now - t0 < 35000);
		slot();
	}
	zassert_equal(m.pair_end, RM_PAIR_FAILED);
	SHIFTS(0);
}

/* A gear changer type learned wrongly is put right by pairing again. */
ZTEST(rm_replace, test_pairing_again_learns_the_type_anew)
{
	uint8_t d[8] = { 57u, 16u, RM_GC_FRONT, 0x01, 12, 3, 0x2C, 0x01 };

	start(1);
	pair_with(0);
	m.r.gc_type[0] = RM_GC_UNKNOWN;
	rm_multi_hear(&m, m.at[0], now, 100u, d, sizeof(d)); /* a stranger's, first */
	zassert_equal(m.r.gc_type[0], RM_GC_FRONT);
	pair_with(0);
	zassert_not_equal(m.r.gc_type[0], RM_GC_FRONT);
	d[2] = 1u;                                           /* the component's own */
	rm_multi_hear(&m, m.at[0], now, 100u, d, sizeof(d));
	zassert_true(m.r.gc_type[0] <= 1u);
	SHIFTS(0);
}

/* Again with the component it is paired with: one slot afterwards, a new key, and
 * never two channels on it. */
ZTEST(rm_replace, test_the_same_component_again)
{
	uint8_t key[16];
	uint8_t old;

	start(1);
	pair_with(0);
	for (int i = 0; i < 7; i++) { /* as many as there are gears */
		memcpy(key, rm_multi_at(&m, 0u)->p.k_slot, sizeof(key));
		window(0);
		old = m.at[0];
		zassert_equal(attempt(), RM_PAIR_JOINED);
		slot();
		zassert_equal(m.link[old].state, RM_LEAVING);
		zassert_false(rm_multi_want(&m, old), "over the new one's channel");
		run(3500);
		zassert_equal(slots(0), 1, "time %d", i);
		zassert_true(memcmp(key, rm_multi_at(&m, 0u)->p.k_slot, sizeof(key)) != 0);
		SHIFTS(0);
	}
	zassert_equal(nv.most_channels, 1);
}

static void fill(uint8_t i)
{
	struct radiant_act_core *c = &comps[i].core;

	for (uint8_t k = 0; k < c->cfg.table_size; k++) {
		if (!c->slots[k].used) {
			c->slots[k].used = true;
			c->slots[k].role = RADIANT_ACT_ROLE_RIDER;
		}
	}
}

/* A full component refuses (owner ruling, 2026-12-23: only levers replace), its own
 * lever too, and the pairing there was works on. */
ZTEST(rm_replace, test_a_full_component_refuses)
{
	start(1);
	pair_with(0);
	fill(0);
	fill(1);
	(void)radiant_act_open_window(&comps[1].core, now, RADIANT_ACT_WINDOW_REMOTE,
				      RADIANT_ACT_LOCAL);
	zassert_equal(attempt(), RM_PAIR_FAILED);
	SHIFTS(0);
	(void)radiant_act_open_window(&comps[0].core, now, RADIANT_ACT_WINDOW_REMOTE,
				      RADIANT_ACT_LOCAL);
	zassert_equal(attempt(), RM_PAIR_FAILED);
	zassert_equal(slots(0), comps[0].cfg.table_size, "nobody else lost a slot");
	SHIFTS(0);
	boot();
	SHIFTS(0);
}

/* The lever cannot store the new pairing: the old one would be back after a reboot,
 * so it stays, and the new component is asked for the slot back. */
ZTEST(rm_replace, test_a_record_that_cannot_be_stored_replaces_nothing)
{
	start(1);
	pair_with(0);
	window(1);
	nv.fail_valid = 1;
	zassert_equal(attempt(), RM_PAIR_FAILED);
	run(3500);
	zassert_equal(slots(1), 0);
	SHIFTS(0);
	boot();
	SHIFTS(0);
}

/* The same with no old one: it would be gone after a reboot, so it is *failed*, and the
 * component gets its slot back. */
ZTEST(rm_replace, test_a_first_pairing_that_cannot_be_stored_fails)
{
	start(2);
	pair_with(0);
	window(1);
	nv.fail_valid = 1;
	zassert_equal(attempt(), RM_PAIR_FAILED);
	run(3500);
	zassert_equal(slots(1), 0);
	zassert_equal(at(1), 0u);
	SHIFTS(0);
	pair_with(1);
	zassert_equal(at(1), 101u, "the next one is stored");
}

/* A forgotten or a replaced record that cannot be blanked at first is blanked later:
 * else a start would bring a forgotten pairing back. */
ZTEST(rm_replace, test_a_record_that_cannot_be_blanked_at_first)
{
	start(1);
	pair_with(0);
	nv.fail_blank = 3;
	rm_multi_leave(&m, 0u, now);
	run(5000);
	zassert_equal(nv.fail_blank, 0);
	zassert_equal(at(0), 0u);
	boot();
	zassert_equal(at(0), 0u, "it is back");

	pair_with(0);
	window(1);
	nv.fail_blank = 3;
	zassert_equal(attempt(), RM_PAIR_JOINED);
	run(5000);
	for (uint8_t i = 0; i < m.links; i++) {
		zassert_true(!nv.rec[i].valid || nv.rec[i].devnum == 101u, "record %u", i);
	}
	boot();
	SHIFTS(1);
}

/* It gives up: a flash that is broken is not written for ever. */
ZTEST(rm_replace, test_blanking_ends)
{
	start(1);
	pair_with(0);
	nv.fail_blank = 1000;
	rm_multi_leave(&m, 0u, now);
	run(60000);
	zassert_equal(nv.fail_blank, 1000 - 1 - (int)RM_BLANK_TRIES);
}

/* Stopped (12 s of the hold), while it searches and after it got a slot. */
ZTEST(rm_replace, test_a_stopped_pairing_replaces_nothing)
{
	uint8_t scalar[32] = { 0x13 };

	start(1);
	pair_with(0);
	for (int join = 0; join < 2; join++) {
		window(1);
		zassert_true(rm_multi_pair(&m, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar, GC,
					   rm_period_for(GC, 0u)) >= 0);
		scalar[1]++;
		while (join == 1 && m.link[m.fresh].state == RM_PAIRING) {
			slot();
		}
		rm_multi_pair_stop(&m, now);
		zassert_equal(m.pair_end, RM_PAIR_NONE);
		run(13000);     /* and the component's 10 s for a slot not confirmed */
		zassert_equal(slots(1), 0, "%d", join);
		SHIFTS(0);
	}
}

/* The power goes just before write `cut` of a new pairing. Afterwards the lever
 * has one whole pairing, the old one or the new one. */
static int cut_at(int cut, bool same)
{
	uint8_t new = same ? 0u : 1u;
	uint8_t on;
	int writes;

	before(NULL);
	start(1);
	pair_with(0);
	window(new);
	nv.writes = 0;
	nv.writes_left = cut;
	if (attempt() == RM_PAIR_JOINED && !nv.off) {
		run(3500);
	}
	writes = nv.writes;
	if (!nv.off) {
		nv.writes_left = -1;
		return 0;
	}
	run(1000);
	boot();
	zassert_not_equal(at(0), 0u, "cut %d: no pairing", cut);
	zassert_equal(at(0), nv.newest, "cut %d: not the newest stored", cut);
	on = (uint8_t)(at(0) - 100u);
	zassert_true(on == 0u || on == new);
	run(12000);
	printk("  %s, power gone before write %d: paired with %u, slots %u %u\n",
	       same ? "same" : "other", writes + 1, at(0), slots(0), slots(1));
	SHIFTS(on);
	boot();
	zassert_equal(at(0), 100u + on, "cut %d: another one after the next start", cut);
	SHIFTS(on);
	/* and it can pair again (the window of the attempt is still open there) */
	comps[new].on_air = false;
	pair_with(2);
	SHIFTS(2);
	return writes + 1;
}

ZTEST(rm_replace, test_power_cut_at_every_write)
{
	for (int same = 0; same < 2; same++) {
		int cut = 0;

		while (cut_at(cut, same != 0) != 0) {
			cut++;
		}
		zassert_true(cut >= 3, "only %d writes", cut);
	}
}

/* A pod with two places: an empty one first, then the pairing made longest ago, also
 * after a start. A route by hand names the place and goes to what is there. */
ZTEST(rm_replace, test_a_full_pod_replaces_the_oldest)
{
	start(2);
	pair_with(0);
	pair_with(1);
	zassert_equal(at(0), 100u);
	zassert_equal(at(1), 101u);
	zassert_equal(rm_multi_free(&m), -ENOSPC);
	zassert_ok(rm_multi_set_route(&m, 0u, 0u));
	SHIFTS(0);
	boot();
	pair_with(2);
	zassert_equal(at(0), 102u, "the first was the oldest");
	zassert_equal(at(1), 101u);
	zassert_equal(slots(0), 0);
	zassert_equal(slots(1), 1);
	SHIFTS(2);
	boot();
	pair_with(0);
	zassert_equal(at(0), 102u);
	zassert_equal(at(1), 100u, "now the second was");
	zassert_equal(slots(1), 0);
	SHIFTS(2);
	/* again with 102: its place, though 102 is the oldest anyway; and then 100 is */
	pair_with(2);
	zassert_equal(at(0), 102u);
	zassert_equal(at(1), 100u);
	pair_with(1);
	zassert_equal(at(0), 102u);
	zassert_equal(at(1), 101u);
	SHIFTS(2);
}

/* The same component again takes its own place, not the oldest one's or an empty
 * one. */
ZTEST(rm_replace, test_a_pod_pairs_the_same_component_in_its_place)
{
	start(3);
	pair_with(0);
	pair_with(1);
	pair_with(1);
	zassert_equal(at(0), 100u);
	zassert_equal(at(1), 101u);
	zassert_equal(at(2), 0u);
	zassert_equal(slots(1), 1);
	/* the one paired again counts from then on: 100 is older than 101 */
	pair_with(0);
	start(2);
	zassert_equal(at(0), 100u);
	zassert_equal(at(1), 101u);
	pair_with(2);
	zassert_equal(at(0), 100u);
	zassert_equal(at(1), 102u, "paired longest ago");
}

/* A failed pairing at a full pod costs nothing, and neither does a full component. */
ZTEST(rm_replace, test_a_full_pod_keeps_both_when_it_fails)
{
	start(2);
	pair_with(0);
	pair_with(1);
	zassert_equal(attempt(), RM_PAIR_FAILED);
	fill(2);
	(void)radiant_act_open_window(&comps[2].core, now, RADIANT_ACT_WINDOW_REMOTE,
				      RADIANT_ACT_LOCAL);
	zassert_equal(attempt(), RM_PAIR_FAILED);
	boot();
	zassert_equal(at(0), 100u);
	zassert_equal(at(1), 101u);
	SHIFTS(0);
	zassert_ok(rm_multi_set_route(&m, 0u, 1u));
	SHIFTS(1);
}

/* The power goes at every write while a full pod replaces: two whole pairings
 * always, the younger one among them. */
ZTEST(rm_replace, test_power_cut_at_every_write_of_a_full_pod)
{
	int cut;

	for (cut = 0;; cut++) {
		before(NULL);
		start(2);
		pair_with(0);
		pair_with(1);
		window(2);
		nv.writes_left = cut;
		if (attempt() == RM_PAIR_JOINED && !nv.off) {
			run(3500);
		}
		if (!nv.off) {
			break;
		}
		boot();
		run(4000);
		zassert_true(at(0) == 100u || at(0) == 102u, "cut %d: %u", cut, at(0));
		zassert_equal(at(1), 101u);
		SHIFTS((uint8_t)(at(0) - 100u));
		zassert_ok(rm_multi_set_route(&m, 0u, 1u));
		SHIFTS(1);
	}
	zassert_true(cut >= 3);
}

/* The records of a lever from before 2026-12-23 have neither place nor number: the
 * place is the record's, and they are the oldest. */
ZTEST(rm_replace, test_records_from_before)
{
	start(2);
	pair_with(0);
	pair_with(1);
	for (uint8_t i = 0; i < 2u; i++) {
		zassert_equal(nv.rec[i].devnum, 100u + i);
		memset((uint8_t *)&nv.rec[i] + RM_PAIRING_BASE_LEN, 0,
		       sizeof(nv.rec[i]) - RM_PAIRING_BASE_LEN);
	}
	boot();
	zassert_equal(at(0), 100u);
	zassert_equal(at(1), 101u);
	SHIFTS(0);
	pair_with(2);
	zassert_equal(at(0), 102u);
	zassert_equal(at(1), 101u);
	SHIFTS(2);
}
