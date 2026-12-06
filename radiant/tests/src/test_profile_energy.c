/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * test_profile_energy.c - the one energy accumulator a power device keeps
 * (radiant_profile_energy.h, docs/radiant-provenance-spec.md 12.1.8 "Energy").
 *
 * The design's energy cases, each against arithmetic done in the comment
 * beside it rather than against a second copy of the code:
 *
 *   - 3 W for an hour is 10,800 J to within one joule (watt-ticks lose
 *     nothing where millijoules drop about 1.2 J an hour);
 *   - 8182/32768 s is not 0.25 s: crediting the nominal quarter second runs
 *     0.12 % high, the measured interval does not;
 *   - a coast credits nothing, and one stroke after it credits one stroke,
 *     not the coast at the stroke's power;
 *   - a delayed work queue: a periodic update that runs late credits the time
 *     that really passed, so energy equals the time integral on the device
 *     clock, where a fixed 250 ms reads low;
 *   - the second channel: one update feeds FE-C page 25 and Bicycle Power
 *     page 0x10 with the same legacy pair, and adding the second channel
 *     leaves the joules unchanged.
 *
 * And E(X), the accumulator at an instant, which the latch reads.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_profile_power.h>
#include <radiant/radiant_profile_sched.h>

#define HZ        RADIANT_PROFILE_ENERGY_HZ
#define BP_PERIOD RADIANT_PROFILE_POWER_PERIOD /* 8182 */

static struct radiant_profile_energy e;

static uint32_t rng;

static uint32_t rnd(void)
{
	rng = rng * 1664525u + 1013904223u;
	return rng >> 8;
}

static void before_each(void *f)
{
	ARG_UNUSED(f);
	radiant_profile_energy_init(&e);
	rng = 0x5EEDu;
}

ZTEST_SUITE(radiant_profile_energy, NULL, NULL, before_each, NULL, NULL);

/* ── The arithmetic ──────────────────────────────────────────────────────── */

/*
 * 3 W for exactly 3600 s, in 8182/32768 s updates: 3600 x 32768 = 117,964,800
 * ticks is 14,417 whole updates (117,959,894 ticks) and a last one of 4,906.
 * 3 W x 117,964,800 ticks / 32768 = 10,800 J exactly.
 *
 * Whole joules per update would credit floor(3 x 8182 / 32768) = 0 every time;
 * millijoules floor(749.08) = 749 per update, 14,417 x 0.0819 mJ short, about
 * 1.2 J an hour. Watt-ticks drop nothing.
 */
ZTEST(radiant_profile_energy, test_3_watts_for_an_hour_is_10800_joules)
{
	const uint64_t hour = 3600ull * HZ;
	uint64_t       now = 0u;
	uint64_t       mj = 0u;

	zassert_ok(radiant_profile_energy_start(&e, now));
	while (now < hour) {
		uint64_t next = MIN(now + BP_PERIOD, hour);

		zassert_ok(radiant_profile_energy_periodic(&e, 3u, next));
		mj += (3u * (next - now) * 1000u) / HZ; /* the millijoule design */
		now = next;
	}
	zassert_equal(14418u, e.updates);
	zassert_equal(3u * hour, e.acc);
	zassert_equal(10800u, radiant_profile_energy_joules(&e));
	/* What the rejected millijoule accumulator would have said. */
	zassert_true(mj < 10800000u - 1000u, "millijoules lose over a joule: %u mJ",
		     (unsigned)mj);
}

/*
 * 200 W for 4005 updates of the Bicycle Power period: 200 x 8182 x 4005 /
 * 32768 = 200,005 J (floor of 200,005.55). The nominal 0.25 s would credit
 * 200 x 0.25 x 4005 = 200,250 J: 245 J, 0.12 %, high.
 */
ZTEST(radiant_profile_energy, test_8182_is_not_a_quarter_second)
{
	uint64_t now = 1000u;

	zassert_ok(radiant_profile_energy_start(&e, now));
	for (uint32_t i = 0u; i < 4005u; i++) {
		now += BP_PERIOD;
		zassert_ok(radiant_profile_energy_periodic(&e, 200u, now));
	}
	zassert_equal(200ull * BP_PERIOD * 4005u, e.acc);
	zassert_equal(200005u, radiant_profile_energy_joules(&e));
	zassert_true(200250u - radiant_profile_energy_joules(&e) == 245u);
	/* The legacy pair: one event per update, the running sum of watts. */
	zassert_equal((uint8_t)4005u, e.event_count);
	zassert_equal((uint16_t)(200u * 4005u), e.acc_power_w);
	zassert_equal(200u, e.last_power_w);
}

/*
 * An event-driven meter: 30 strokes at 400 W, 90 rpm (each 2/3 s, 21845
 * ticks rounded), a 10 s coast, then one stroke. Each stroke credits
 * 400 x its own duration; the coast credits nothing; the stroke after the
 * coast credits one stroke, not 400 W x 10.67 s = 4,267 J.
 */
ZTEST(radiant_profile_energy, test_a_coast_credits_nothing_and_one_stroke_is_one_stroke)
{
	const uint32_t rev = 21845u;
	uint64_t       t = 5u * HZ;
	uint64_t       before;

	for (uint32_t i = 0u; i < 30u; i++) {
		struct radiant_profile_energy_update u = { .end = t + rev, .dt = rev, .power_w = 400u };

		zassert_ok(radiant_profile_energy_update(&e, &u));
		t += rev;
	}
	zassert_equal(30ull * 400u * rev, e.acc);

	/* Coast: no update at all, so nothing to credit and nothing to
	 * advance - the legacy event count stands still, as an
	 * event-synchronous sensor's does. */
	before = e.acc;
	t += 10u * HZ;

	{
		struct radiant_profile_energy_update u = { .end = t + rev, .dt = rev, .power_w = 400u };

		zassert_ok(radiant_profile_energy_update(&e, &u));
	}
	zassert_equal(400ull * rev, e.acc - before, "the stroke after a coast");
	zassert_equal(31u, e.event_count);
	/* 31 strokes of 400 W x 0.6667 s: 8,266 J, no spike. */
	zassert_equal((uint32_t)(31ull * 400u * rev / HZ), radiant_profile_energy_joules(&e));
	zassert_true(radiant_profile_energy_joules(&e) < 8300u);
}

/*
 * A periodic update driven by a delayed work item (the trainer's model tick):
 * nominally every 250 ms, really 250 ms plus the work's own run time plus
 * queue delay, sometimes much more. The power changes every tick. Energy is
 * the time integral of the power on the device clock - sum of P_i x (t_i -
 * t_{i-1}) - exactly, while 250 ms per tick would read low.
 */
ZTEST(radiant_profile_energy, test_a_delayed_work_queue_still_integrates_device_time)
{
	uint64_t t = 123456u;
	uint64_t integral = 0u;
	uint64_t nominal = 0u;

	zassert_ok(radiant_profile_energy_start(&e, t));
	for (uint32_t i = 0u; i < 20000u; i++) {
		uint16_t p = (uint16_t)(150u + rnd() % 300u);
		/* 250 ms = 8192 ticks, plus 0..40 ms of jitter, and a 300 ms
		 * stall one tick in fifty. */
		uint32_t dt = 8192u + rnd() % 1311u + ((i % 50u) == 0u ? 9830u : 0u);

		t += dt;
		zassert_ok(radiant_profile_energy_periodic(&e, p, t));
		integral += (uint64_t)p * dt;
		nominal += (uint64_t)p * 8192u;
	}
	zassert_equal(integral, e.acc);
	zassert_equal((uint32_t)(integral / HZ), radiant_profile_energy_joules(&e));
	zassert_true(nominal < integral, "a fixed 250 ms reads low");
}

/* ── The rules on intervals ──────────────────────────────────────────────── */

ZTEST(radiant_profile_energy, test_intervals_never_overlap_and_nothing_moves_on_a_refusal)
{
	struct radiant_profile_energy_update u = { .end = 1000u, .dt = 500u, .power_w = 100u };
	struct radiant_profile_energy        snap;

	zassert_equal(-ENODATA, radiant_profile_energy_periodic(&e, 100u, 10u));
	zassert_ok(radiant_profile_energy_update(&e, &u));
	snap = e;

	/* Starts at 900, before the last end at 1000: refused, nothing moves. */
	u.end = 1100u;
	u.dt = 200u;
	zassert_equal(-ERANGE, radiant_profile_energy_update(&e, &u));
	zassert_mem_equal(&snap, &e, sizeof(e));

	/* dt longer than the clock has run, NULL: refused. */
	u.end = 10u;
	u.dt = 11u;
	zassert_equal(-EINVAL, radiant_profile_energy_update(&e, &u));
	zassert_equal(-EINVAL, radiant_profile_energy_update(NULL, &u));
	zassert_equal(-EINVAL, radiant_profile_energy_update(&e, NULL));
	zassert_equal(-EINVAL, radiant_profile_energy_periodic(&e, 1u, 1000u));
	zassert_mem_equal(&snap, &e, sizeof(e));

	/* Exactly abutting, and after a gap: both fine. */
	u.end = 1500u;
	u.dt = 500u;
	zassert_ok(radiant_profile_energy_update(&e, &u));
	u.end = 9000u;
	u.dt = 1000u;
	zassert_ok(radiant_profile_energy_update(&e, &u));
	zassert_equal(100u * (500u + 500u + 1000u), e.acc);
	zassert_equal(-EALREADY, radiant_profile_energy_start(&e, 0u));

	/* A zero-length update at the last end is accepted (as the device
	 * model, tools/ant_provenance_model.py) and moves nothing derived from
	 * energy: not the legacy pair, not the last interval E(X) uses. */
	{
		uint8_t  ev = e.event_count;
		uint16_t ap = e.acc_power_w;
		uint64_t v;

		u.end = 9000u;
		u.dt = 0u;
		u.power_w = 700u;
		zassert_ok(radiant_profile_energy_update(&e, &u));
		zassert_equal(100u * (500u + 500u + 1000u), e.acc);
		zassert_equal(4u, e.updates);
		zassert_equal(ev, e.event_count, "no event without energy");
		zassert_equal(ap, e.acc_power_w);
		zassert_equal(100u, e.last_power_w);
		zassert_ok(radiant_profile_energy_at(&e, NULL, 8500u, &v));
		zassert_equal(100u * (500u + 500u + 500u), v);
	}
}

/*
 * A zero-length update still marks where the covered time ends, as the
 * device model's EnergyModel.credit() records it: after A = (0, 1000] and a
 * zero-length update at 2000, (1500, 2500] overlaps it and is refused;
 * (2000, 2500] is accepted; a periodic update covers from 2000.
 */
ZTEST(radiant_profile_energy, test_a_zero_length_update_is_an_overlap_floor)
{
	struct radiant_profile_energy_update u = { .end = 1000u, .dt = 1000u, .power_w = 100u };
	uint64_t                             v;

	zassert_ok(radiant_profile_energy_update(&e, &u));
	u.end = 2000u;
	u.dt = 0u;
	zassert_ok(radiant_profile_energy_update(&e, &u));

	u.end = 2500u;
	u.dt = 1000u;
	zassert_equal(-ERANGE, radiant_profile_energy_update(&e, &u));
	zassert_equal(100u * 1000u, e.acc);

	/* E(X) is untouched by the floor: still A's interval. */
	zassert_ok(radiant_profile_energy_at(&e, NULL, 500u, &v));
	zassert_equal(100u * 500u, v);

	u.dt = 500u;
	zassert_ok(radiant_profile_energy_update(&e, &u));
	zassert_equal(100u * 1500u, e.acc);

	zassert_ok(radiant_profile_energy_periodic(&e, 200u, 3000u));
	zassert_equal(100u * 1500u + 200u * 500u, e.acc, "periodic covers from the floor");

	/* The joules wrap modulo 2^32, as field 23 does. */
	e.acc = ((uint64_t)UINT32_MAX + 3u) * HZ;
	zassert_equal(2u, radiant_profile_energy_joules(&e));
}

/*
 * E(X): an update of 400 W over (10000, 18182] in hand and a boundary at
 * 12000 inside it. E(12000) = what is credited + 400 x 2000 ticks. Without
 * the pending update, an X inside the last processed interval takes only its
 * part at or before X; before that interval, -ERANGE and nothing written.
 */
ZTEST(radiant_profile_energy, test_e_of_x_apportions_the_straddling_update)
{
	struct radiant_profile_energy_update a = { .end = 10000u, .dt = 2000u, .power_w = 100u };
	struct radiant_profile_energy_update b = { .end = 18182u, .dt = 8182u, .power_w = 400u };
	uint64_t                             v;

	zassert_ok(radiant_profile_energy_update(&e, &a)); /* (8000, 10000] at 100 W */

	zassert_ok(radiant_profile_energy_at(&e, &b, 12000u, &v));
	zassert_equal(100u * 2000u + 400u * 2000u, v);
	zassert_ok(radiant_profile_energy_at(&e, &b, 10000u, &v));
	zassert_equal(100u * 2000u, v, "at the update's start: none of it");
	zassert_ok(radiant_profile_energy_at(&e, &b, 30000u, &v));
	zassert_equal(100u * 2000u + 400u * 8182u, v, "after its end: all of it");
	zassert_ok(radiant_profile_energy_at(&e, NULL, 9000u, &v));
	zassert_equal(100u * 1000u, v, "half of the last processed one");
	v = 0xA5A5A5A5u;
	zassert_equal(-ERANGE, radiant_profile_energy_at(&e, NULL, 7000u, &v));
	zassert_equal(0xA5A5A5A5u, v, "-ERANGE writes nothing");

	/* Crediting b then asking for 12000 gives the same number. */
	zassert_ok(radiant_profile_energy_update(&e, &b));
	zassert_ok(radiant_profile_energy_at(&e, NULL, 12000u, &v));
	zassert_equal(100u * 2000u + 400u * 2000u, v);

	/* A coast: the in-hand stroke starts after a gap; a boundary in the
	 * gap sees only what was credited. */
	{
		struct radiant_profile_energy_update c = { .end = 60000u, .dt = 20000u,
							   .power_w = 300u };

		zassert_ok(radiant_profile_energy_at(&e, &c, 30000u, &v));
		zassert_equal(e.acc, v);
	}
	zassert_equal(-EINVAL, radiant_profile_energy_at(NULL, NULL, 0u, &v));
	zassert_equal(-EINVAL, radiant_profile_energy_at(&e, NULL, 0u, NULL));
}

/* ── The second channel ──────────────────────────────────────────────────── */

static struct radiant_profile_fec_tx fec;
static struct radiant_profile_power  pw;

static void second_channel_up(void)
{
	struct radiant_profile_fec_tx_cfg fcfg;
	struct radiant_profile_power_cfg  pcfg;

	memset(&fcfg, 0, sizeof(fcfg));
	fcfg.id.hw_revision = 1u;
	fcfg.id.manufacturer_id = 0x00FFu;
	fcfg.id.model_number = 1u;
	fcfg.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	fcfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TRAINER;
	zassert_ok(radiant_profile_fec_tx_init(&fec, &fcfg));

	memset(&pcfg, 0, sizeof(pcfg));
	pcfg.id = fcfg.id;
	pcfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
	pcfg.n_pages = 1u;
	zassert_ok(radiant_profile_power_init(&pw, &pcfg));
}

/* What the trainer's tick hands FE-C: page 25's legacy pair from the
 * accumulator (apps/trainer's trainer_model_pages() does the same). */
static void feed_fec(const struct radiant_profile_energy *acc)
{
	struct radiant_profile_fec_trainer t;

	memset(&t, 0, sizeof(t));
	t.event_count = acc->event_count;
	t.acc_power_w = acc->acc_power_w;
	t.inst_power_w = acc->last_power_w;
	t.power_valid = true;
	t.cadence_rpm = 90u;
	t.cadence_valid = true;
	t.state = RADIANT_PROFILE_FEC_STATE_IN_USE;
	radiant_profile_fec_tx_set_trainer(&fec, &t);
}

/* The next page 25 FE-C transmits. */
static void next_page_25(struct radiant_profile_fec_trainer *out)
{
	for (uint32_t i = 0u; i < 64u; i++) {
		uint8_t body[8];

		if (radiant_profile_fec_tx_next(&fec, body) != RADIANT_PROFILE_SLOT_IDLE &&
		    body[0] == RADIANT_PROFILE_FEC_PAGE_TRAINER) {
			zassert_ok(radiant_profile_fec_decode_trainer(body, out));
			return;
		}
	}
	zassert_unreachable("no page 25 in 64 slots");
}

/* The next page 0x10 the power channel transmits. */
static void next_page_10(struct radiant_profile_power_std *out)
{
	for (uint32_t i = 0u; i < 8u; i++) {
		uint8_t body[8];

		if (radiant_profile_power_next(&pw, 0u, body) != RADIANT_PROFILE_SLOT_IDLE &&
		    body[0] == RADIANT_PROFILE_POWER_PAGE_STANDARD) {
			zassert_ok(radiant_profile_power_decode_std(body, out));
			return;
		}
	}
	zassert_unreachable("no page 0x10 in 8 slots");
}

/*
 * A dual-profile trainer: the same model tick drives two accumulators, one
 * device feeding FE-C alone and one feeding FE-C and Bicycle Power. Joules
 * are identical (the second channel adds no energy), and after every update
 * page 25 and page 0x10 carry the same event count and accumulated power -
 * one update, two channels, energy advanced once.
 */
ZTEST(radiant_profile_energy, test_a_second_channel_leaves_the_joules_unchanged)
{
	struct radiant_profile_energy one; /* FE-C only */
	uint64_t                      t = 0u;

	second_channel_up();
	radiant_profile_energy_init(&one);
	zassert_ok(radiant_profile_energy_start(&e, t));
	zassert_ok(radiant_profile_energy_start(&one, t));

	for (uint32_t i = 0u; i < 2000u; i++) {
		struct radiant_profile_fec_trainer fe;
		struct radiant_profile_power_std   bp;
		uint16_t                           p = (uint16_t)(100u + rnd() % 500u);

		t += 8192u + rnd() % 700u;
		zassert_ok(radiant_profile_energy_periodic(&one, p, t));

		zassert_ok(radiant_profile_energy_periodic(&e, p, t));
		feed_fec(&e);
		radiant_profile_power_event(&pw, &e, 90u);

		next_page_25(&fe);
		next_page_10(&bp);
		zassert_equal(fe.event_count, bp.event_count, "update %u", i);
		zassert_equal(fe.acc_power_w, bp.acc_power_w, "update %u", i);
		zassert_equal(fe.inst_power_w, bp.inst_power_w);
		zassert_equal(e.event_count, bp.event_count);
		zassert_equal(e.acc_power_w, bp.acc_power_w);
	}
	zassert_equal(one.acc, e.acc);
	zassert_equal(radiant_profile_energy_joules(&one), radiant_profile_energy_joules(&e));
	zassert_equal(2000u, e.updates, "energy advanced once per update");
}

/* radiant_profile_power_event() copies; calling it twice for one update
 * advances nothing (it used to add the watts again). */
ZTEST(radiant_profile_energy, test_power_event_copies_and_never_accumulates)
{
	struct radiant_profile_power_std bp;

	second_channel_up();
	zassert_ok(radiant_profile_energy_start(&e, 0u));
	zassert_ok(radiant_profile_energy_periodic(&e, 250u, BP_PERIOD));
	radiant_profile_power_event(&pw, &e, 85u);
	radiant_profile_power_event(&pw, &e, 85u);
	next_page_10(&bp);
	zassert_equal(1u, bp.event_count);
	zassert_equal(250u, bp.acc_power_w);
	zassert_equal(250u, bp.inst_power_w);
	zassert_equal(85u, bp.cadence_rpm);
	radiant_profile_power_event(&pw, NULL, 85u); /* ignored */
	next_page_10(&bp);
	zassert_equal(1u, bp.event_count);
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

/* ── The latch seam (package 6b's) ──────────────────────────────────────── */

struct hook_log {
	uint32_t calls;
	uint64_t acc_seen;
	uint64_t e_at_boundary;
	uint64_t boundary;
	int      rc;
};

static void hook(const struct radiant_profile_energy *acc,
		 const struct radiant_profile_energy_update *u, void *user)
{
	struct hook_log *log = (struct hook_log *)user;

	log->calls++;
	log->acc_seen = acc->acc;
	log->rc = radiant_profile_energy_at(acc, u, log->boundary, &log->e_at_boundary);
}

/*
 * The hook runs for every accepted update, before it is credited (12.1.8
 * latch point 1: "taken before that update's own processing of anything
 * else"), and E(B) it computes for a boundary B the update straddles is
 * exact: the energy before B, not a whole update early or late. A refused
 * update calls nothing.
 */
ZTEST(radiant_profile_energy, test_the_latch_hook_sees_the_update_before_it_is_credited)
{
	struct hook_log log = { .boundary = 2u * HZ }; /* B(1): C64 = 128, 2 s */
	uint64_t        t = 0u;
	uint64_t        want = 0u;

	radiant_profile_energy_set_hook(&e, hook, &log);
	zassert_ok(radiant_profile_energy_start(&e, t));
	for (uint32_t i = 0u; i < 12u; i++) {
		uint64_t before = e.acc;

		t += BP_PERIOD;
		zassert_ok(radiant_profile_energy_periodic(&e, 300u, t));
		zassert_equal(i + 1u, log.calls);
		zassert_equal(before, log.acc_seen, "the hook ran before the credit");
		if (t - BP_PERIOD < log.boundary && t >= log.boundary) {
			want = 300ull * log.boundary;
			zassert_ok(log.rc);
			zassert_equal(want, log.e_at_boundary, "E(B) exact at update %u", i);
		}
	}
	zassert_true(want != 0u, "an update straddled the boundary");

	{
		struct radiant_profile_energy_update bad = { .end = 1u, .dt = 1u, .power_w = 1u };

		zassert_equal(-ERANGE, radiant_profile_energy_update(&e, &bad));
		zassert_equal(12u, log.calls, "a refused update reaches no hook");
	}
	radiant_profile_energy_set_hook(&e, NULL, &log);
	zassert_is_null(e.before_update_user);
	zassert_ok(radiant_profile_energy_periodic(&e, 300u, t + BP_PERIOD));
	zassert_equal(12u, log.calls);
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */
