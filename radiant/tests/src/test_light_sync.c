/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_light_sync.c - Bike Lights group sync across riders
 * (radiant_light_sync): page 0xFA's codec, the scan schedule, the
 * election (older domain, lower ID, hysteresis), in-domain corrections, the
 * lease and the circuit breaker. The light master's side (holds, the
 * beacon's fields, 0xFA) is test_light_master.c; whole riders are
 * apps/bike_light/tests/clock.
 */

#include <zephyr/ztest.h>

#include <errno.h>
#include <string.h>

#include <radiant/radiant_light_beacon.h>
#include <radiant/radiant_light_sync.h>

#define LEAD   RADIANT_LIGHT_SYNC_LEAD
#define FOLLOW RADIANT_LIGHT_SYNC_FOLLOW
#define OFF    RADIANT_LIGHT_SYNC_OFF
#define MIN_MS 60000u

static struct radiant_light_sync s;
static uint32_t now;

/* Runs the schedule to the next window and opens it. */
static void open_window(enum radiant_light_sync_role role)
{
	for (int i = 0; i < 100000; i++) {
		if (radiant_light_sync_step(&s, now, role, 0u, false)) {
			return;
		}
		now += 50u;
	}
	zassert_unreachable("no window opened");
}

static void close_window(enum radiant_light_sync_role role, uint16_t main_dev, bool busy)
{
	now += RADIANT_LIGHT_SYNC_WINDOW_MS;
	zassert_false(radiant_light_sync_step(&s, now, role, main_dev, busy), "window closes");
}

static void hear(uint16_t dev, uint16_t domain, uint8_t age, bool relay, int16_t off)
{
	struct radiant_light_group g = {.pos = 0u, .domain = domain, .age = age, .relay = relay};

	radiant_light_sync_heard(&s, dev, &g, off);
}

static int32_t take(void)
{
	int32_t c = 0;

	return radiant_light_sync_take(&s, &c) ? c : 0;
}

/* Self 100, founder of its own domain, at t = 1 s. */
static void setup(void)
{
	now = 1000u;
	radiant_light_sync_init(&s, 100u, now);
}

/* ── Codecs ─────────────────────────────────────────────────────────────── */

ZTEST(radiant_light_sync, test_cmd_codec)
{
	struct radiant_light_group_cmd c = {.index = 0u, .seq = 7u, .on = false};
	struct radiant_light_group_cmd o;
	uint8_t b[8];

	zassert_equal(radiant_light_group_cmd_encode(&c, b), 0);
	zassert_mem_equal(b, ((uint8_t[]){0xFA, 0x00, 0x52, 0x01, 0x07, 0x00, 0xFF, 0xFF}), 8);
	c.on = true;
	c.index = 3u;
	(void)radiant_light_group_cmd_encode(&c, b);
	zassert_equal(radiant_light_group_cmd_decode(b, &o), 0);
	zassert_equal(o.index, 3u);
	zassert_equal(o.seq, 7u);
	zassert_true(o.on);
	b[5] = 0x03u;
	zassert_equal(radiant_light_group_cmd_decode(b, &o), -EINVAL, "reserved flag bit");
	b[5] = 0x01u;
	b[1] = 64u;
	zassert_equal(radiant_light_group_cmd_decode(b, &o), -EINVAL, "index");
	c.index = 64u;
	zassert_equal(radiant_light_group_cmd_encode(&c, b), -EINVAL);
}

/* Any 8 bytes decode to a value that encodes back to them, or are refused. */
ZTEST(radiant_light_sync, test_decoders_fuzz)
{
	uint32_t x = 0x12345678u;
	unsigned int ok_g = 0u;
	unsigned int ok_c = 0u;

	for (int i = 0; i < 40000; i++) {
		uint8_t b[8];
		uint8_t e[8];
		struct radiant_light_group g;
		struct radiant_light_group_cmd c;
		uint16_t from;

		for (int k = 0; k < 8; k++) {
			x = x * 1664525u + 1013904223u;
			b[k] = (uint8_t)(x >> 24);
		}
		/* Steer half the cases past the header checks. */
		if ((i & 1) != 0) {
			b[0] = (i & 2) != 0 ? 0x01u : 0xFAu;
			if ((i & 2) == 0) {
				b[2] = 0x52u;
				b[3] = 0x01u;
			}
			if ((i & 2) == 0 && (i & 4) != 0) {
				b[1] &= 0x3Fu;
				b[5] &= 0x01u;
			}
		}
		if (radiant_light_beacon_decode(b, &g, &from) == 0) {
			ok_g++;
			zassert_true(g.domain != 0u && from != 0u && g.age <= RADIANT_LIGHT_SYNC_AGE_MAX);
			zassert_equal(radiant_light_beacon_encode(&g, from, e), 0);
			zassert_mem_equal(b, e, 8);
		}
		if (radiant_light_group_cmd_decode(b, &c) == 0) {
			ok_c++;
			zassert_true(c.index <= 63u);
			zassert_equal(radiant_light_group_cmd_encode(&c, e), 0);
			zassert_mem_equal(b, e, 6, "bytes 6-7 are reserved");
		}
	}
	zassert_true(ok_g > 100u && ok_c > 100u, "the fuzz reached the decoders");
}

ZTEST(radiant_light_sync, test_age_code)
{
	zassert_equal(radiant_light_sync_age_code(0u), 0u);
	zassert_equal(radiant_light_sync_age_code(MIN_MS - 1u), 0u);
	zassert_equal(radiant_light_sync_age_code(MIN_MS), 1u);
	zassert_equal(radiant_light_sync_age_code(2u * MIN_MS - 1u), 8u);
	zassert_equal(radiant_light_sync_age_code(2u * MIN_MS), 9u);
	zassert_equal(radiant_light_sync_age_code(3u * MIN_MS + 59000u), 16u);
	zassert_equal(radiant_light_sync_age_code(4u * MIN_MS), 17u);
	zassert_equal(radiant_light_sync_age_code(255u * MIN_MS), 64u);
	zassert_equal(radiant_light_sync_age_code(256u * MIN_MS), 65u);
	zassert_equal(radiant_light_sync_age_code(480u * MIN_MS), 72u, "8 h");
	zassert_equal(radiant_light_sync_age_code(0xFFFFFFFFu), RADIANT_LIGHT_SYNC_AGE_MAX);
	/* The floor is the exact inverse: the first ms of each code. */
	zassert_equal(radiant_light_sync_age_floor_ms(0u), 0u);
	for (uint8_t c = 1u; c <= RADIANT_LIGHT_SYNC_AGE_MAX; c++) {
		uint32_t f = radiant_light_sync_age_floor_ms(c);

		zassert_equal(radiant_light_sync_age_code(f), c, "code %u", c);
		zassert_equal(radiant_light_sync_age_code(f - 1u), c - 1u, "code %u", c);
	}
}

/* ── Schedule ───────────────────────────────────────────────────────────── */

ZTEST(radiant_light_sync, test_schedule_burst_then_fixed)
{
	uint32_t opens[8];
	int n = 0;
	bool was = false;

	setup();
	for (uint32_t t = now; t < now + 120000u && n < 8; t += 10u) {
		bool open = radiant_light_sync_step(&s, t, LEAD, 0u, false);

		if (open && !was) {
			opens[n++] = t - now;
		}
		if (!open && was) {
			zassert_within(t - now - opens[n - 1], RADIANT_LIGHT_SYNC_WINDOW_MS, 10u,
				       "window length");
		}
		was = open;
	}
	zassert_equal(opens[0], 0u, "a scan at switch-on");
	zassert_equal(opens[1], 5000u, "5 s for the first minute");
	zassert_equal(opens[7], 35000u);
	/* Past the minute: 20 s. */
	now += 60000u;
	open_window(LEAD);
	{
		uint32_t a = now;

		close_window(LEAD, 0u, false);
		open_window(LEAD);
		zassert_equal(now - a, RADIANT_LIGHT_SYNC_PERIOD_MS);
	}
}

/* The window after one that heard a domain to join comes 3 s after it, once:
 * one whose phase jumps never gets two of them in a row. */
ZTEST(radiant_light_sync, test_schedule_second_look_comes_soon)
{
	uint32_t at[5];

	setup();
	open_window(LEAD); /* the first minute starts here */
	close_window(LEAD, 0u, false);
	now += 100000u;
	open_window(LEAD);
	for (int i = 0; i < 4; i++) {
		at[i] = now;
		hear(200u, 200u, 40u, false, (int16_t)(1000 * i));
		close_window(LEAD, 0u, false);
		open_window(LEAD);
	}
	at[4] = now;
	zassert_equal(at[1] - at[0], RADIANT_LIGHT_SYNC_CONFIRM_PERIOD_MS);
	zassert_equal(at[2] - at[1], RADIANT_LIGHT_SYNC_PERIOD_MS);
	zassert_equal(at[3] - at[2], RADIANT_LIGHT_SYNC_PERIOD_MS);
	zassert_equal(at[4] - at[3], RADIANT_LIGHT_SYNC_PERIOD_MS);
	zassert_equal(s.stats.switches, 0u);
	/* A window without it: the next time it is heard counts as new. */
	at[0] = now;
	close_window(LEAD, 0u, false);
	open_window(LEAD);
	zassert_equal(now - at[0], RADIANT_LIGHT_SYNC_PERIOD_MS);
	at[0] = now;
	hear(200u, 200u, 40u, false, 100);
	close_window(LEAD, 0u, false);
	open_window(LEAD);
	zassert_equal(now - at[0], RADIANT_LIGHT_SYNC_CONFIRM_PERIOD_MS);
}

ZTEST(radiant_light_sync, test_off_role_scans_nothing_and_restarts_burst)
{
	uint16_t d;
	uint8_t a;

	setup();
	now += 200000u;
	for (int i = 0; i < 1000; i++) {
		zassert_false(radiant_light_sync_step(&s, now, OFF, 0u, false));
		now += 100u;
	}
	zassert_false(radiant_light_sync_advert(&s, &d, &a), "no beacon while off");
	zassert_true(radiant_light_sync_step(&s, now, LEAD, 0u, false), "back on: scans at once");
	close_window(LEAD, 0u, false);
	open_window(LEAD);
	zassert_true(radiant_light_sync_advert(&s, &d, &a));
	zassert_equal(d, 100u);
}

/* ── In-domain ──────────────────────────────────────────────────────────── */

ZTEST(radiant_light_sync, test_small_offset_moves_half_the_median)
{
	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 100);
	hear(300u, 100u, 0u, false, 120);
	hear(400u, 100u, 0u, false, 30000); /* a liar: the median ignores it */
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -60, "half of the median 120");
	zassert_equal(take(), 0, "consumed");
	zassert_equal(s.stats.last_members, 3u);
}

ZTEST(radiant_light_sync, test_two_members_take_the_mean)
{
	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, -100);
	hear(300u, 100u, 0u, false, -300);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), 100);
}

ZTEST(radiant_light_sync, test_relays_count_only_without_members)
{
	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, true, 0);   /* its own secondaries, say */
	hear(201u, 100u, 0u, true, 0);
	hear(300u, 100u, 0u, false, 400); /* the other rider */
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -200, "the member, not the relays");

	open_window(LEAD);
	hear(200u, 100u, 0u, true, 300);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -150, "a relay alone still carries the phase");
}

ZTEST(radiant_light_sync, test_large_offset_only_ahead_moves)
{
	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 5000); /* 150 ms ahead */
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -5000, "ahead: the whole offset, by holding");
	zassert_equal(s.stats.large, 1u);

	open_window(LEAD);
	hear(200u, 100u, 0u, false, -5000);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), 0, "behind: the other light moves");

	open_window(LEAD);
	hear(200u, 100u, 0u, false, -32768); /* exactly 1 s: behind */
	close_window(LEAD, 0u, false);
	zassert_equal(take(), 0);
}

/* A rejoining subgroup: one member in step, one 370 ms behind. The light
 * ahead moves once, all the way, not half way and again. */
ZTEST(radiant_light_sync, test_two_far_apart_middles_move_once)
{
	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 0);
	hear(300u, 100u, 0u, false, 12000);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -12000);
	zassert_equal(s.stats.large, 1u);
}

/* Offsets lie on the 2 s cycle: two members either side of +-1 s are
 * 20 counts apart, not 2 s. Taken as numbers they averaged to ~0 and the
 * light stayed half a cycle out of its domain. As a pair, the one ahead
 * moves, seen from either side. */
ZTEST(radiant_light_sync, test_median_across_the_half_cycle)
{
	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 32740);
	hear(300u, 100u, 0u, false, -32760);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), 0, "about 1 s behind: the others move");

	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, -32740);
	hear(300u, 100u, 0u, false, 32760);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -32760, "about 1 s ahead: this light holds it all back");

	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 32760);
	hear(300u, 100u, 0u, false, 32755);
	hear(400u, 100u, 0u, false, -32740);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -32760, "the middle of three on the circle");

	/* The order heard does not matter. */
	setup();
	open_window(LEAD);
	hear(300u, 100u, 0u, false, -32760);
	hear(200u, 100u, 0u, false, 32740);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), 0, "behind, either order");

	setup();
	open_window(LEAD);
	hear(300u, 100u, 0u, false, 32760);
	hear(200u, 100u, 0u, false, -32740);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -32760, "ahead, either order");
}

/* A light 50 ppm fast against its one member: the rate takes the drift,
 * so between windows the error stays under 1 ms. */
ZTEST(radiant_light_sync, test_rate_tracks_a_50_ppm_drift)
{
	const int64_t d = 1638; /* counts per 1000 s: 50 ppm */
	int64_t err = 0;        /* own - member, counts x 1e6 */
	uint32_t last;
	int32_t worst = 0;

	setup();
	last = now;
	for (int w = 0; w < 40; w++) {
		int32_t c;

		open_window(LEAD);
		err += d * (int64_t)(now - last);
		last = now;
		hear(200u, 100u, 0u, false, (int16_t)(err / 1000000));
		close_window(LEAD, 0u, false);
		err += d * (int64_t)(now - last);
		last = now;
		if (w >= 20) {
			worst = MAX(worst, (int32_t)(err > 0 ? err : -err) / 1000000);
		}
		if (radiant_light_sync_take(&s, &c)) {
			err += (int64_t)c * 1000000;
		}
		if (radiant_light_sync_take_drift(&s, &c)) {
			err += (int64_t)c * 1000000;
		}
	}
	/* The leak leaves a third of it, one-sided (the member does not move). */
	zassert_true(s.rate <= -900 && s.rate >= -1800, "rate %d", s.rate);
	zassert_true(worst <= 33, "worst %d counts", worst);
	/* A switch drops it: the rate was against the old domain (13 min
	 * old by now: a far older one). */
	open_window(LEAD);
	hear(500u, 500u, RADIANT_LIGHT_SYNC_AGE_MAX, false, 100);
	close_window(LEAD, 0u, false);
	open_window(LEAD);
	hear(500u, 500u, RADIANT_LIGHT_SYNC_AGE_MAX, false, 100);
	close_window(LEAD, 0u, false);
	zassert_equal(s.domain, 500u);
	zassert_equal(s.rate, 0);
}

ZTEST(radiant_light_sync, test_busy_skips_corrections)
{
	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 100);
	close_window(LEAD, 0u, true);
	zassert_equal(take(), 0, "still absorbing the last one");
	{
		uint16_t d;
		uint8_t a;

		zassert_false(radiant_light_sync_advert(&s, &d, &a), "no beacon mid-hold");
		open_window(LEAD);
		hear(300u, 50u, RADIANT_LIGHT_SYNC_AGE_MAX, false, 1000); /* an older domain: not taken */
		close_window(LEAD, 0u, true);
		open_window(LEAD);
		hear(300u, 50u, RADIANT_LIGHT_SYNC_AGE_MAX, false, 1000);
		hear(200u, 100u, 0u, false, 100);
		close_window(LEAD, 0u, true);
		zassert_equal(s.stats.switches, 0u, "no switch mid-hold");
		zassert_equal(s.last_member_ms, now, "a member still keeps the lease");
	}
}

ZTEST(radiant_light_sync, test_members_table_is_bounded)
{
	setup();
	open_window(LEAD);
	for (uint16_t i = 0u; i < 40u; i++) {
		hear((uint16_t)(1000u + i), 100u, 0u, false, (int16_t)(i < 16u ? 40 : -600));
	}
	hear(1000u, 100u, 0u, false, 40); /* a repeat replaces its entry */
	zassert_equal(s.n_heard, RADIANT_LIGHT_SYNC_MEMBERS);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -20, "senders past 16 ignored");
}

ZTEST(radiant_light_sync, test_heard_outside_a_window_or_from_itself_is_ignored)
{
	setup();
	open_window(LEAD);
	close_window(LEAD, 0u, false);
	hear(200u, 100u, 0u, false, 100);
	open_window(LEAD);
	hear(100u, 100u, 0u, false, 100);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), 0);
}

/* ── Election ───────────────────────────────────────────────────────────── */

ZTEST(radiant_light_sync, test_older_domain_adopted_after_two_consistent_windows)
{
	uint16_t d;
	uint8_t a;

	setup();
	open_window(LEAD);
	hear(500u, 500u, 4u, false, 2000);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), 0, "one window: an oncoming rider changes nothing");
	zassert_equal(s.domain, 100u);
	open_window(LEAD);
	hear(500u, 500u, 4u, false, 2000 + 100); /* 3 ms of drift: consistent */
	close_window(LEAD, 0u, false);
	zassert_equal(s.domain, 500u, "joined");
	zassert_equal(take(), -2100, "the newcomer moves, back, by holding");
	zassert_true(radiant_light_sync_advert(&s, &d, &a));
	zassert_equal(d, 500u);
	zassert_equal(a, 4u, "takes the domain's age");
	zassert_equal(s.stats.switches, 1u);
}

ZTEST(radiant_light_sync, test_behind_newcomer_moves_back_the_rest_of_the_cycle)
{
	setup();
	open_window(LEAD);
	hear(500u, 500u, 4u, false, -3000);
	close_window(LEAD, 0u, false);
	open_window(LEAD);
	hear(500u, 500u, 4u, false, -3000);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -(65536 - 3000), "never shortened: lengthened round");

	setup();
	open_window(LEAD);
	hear(500u, 500u, 4u, false, -300);
	close_window(LEAD, 0u, false);
	open_window(LEAD);
	hear(500u, 500u, 4u, false, -300);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), 300, "within 20 ms: at once, either way");
}

ZTEST(radiant_light_sync, test_inconsistent_or_gapped_domain_is_not_adopted)
{
	setup();
	open_window(LEAD);
	hear(500u, 500u, 4u, false, 2000);
	close_window(LEAD, 0u, false);
	open_window(LEAD);
	hear(500u, 500u, 4u, false, 2000 + 400); /* 12 ms jump: a spoofer */
	close_window(LEAD, 0u, false);
	zassert_equal(s.domain, 100u);
	/* A window without it between: not "in a row". */
	open_window(LEAD);
	close_window(LEAD, 0u, false);
	open_window(LEAD);
	hear(500u, 500u, 4u, false, 2400);
	close_window(LEAD, 0u, false);
	zassert_equal(s.domain, 100u);
	open_window(LEAD);
	hear(500u, 500u, 4u, false, 2400);
	close_window(LEAD, 0u, false);
	zassert_equal(s.domain, 500u);
}

/* A spoofer minting ever-better domains, one per frame, does not block a
 * steady better domain heard behind it. */
ZTEST(radiant_light_sync, test_a_jumping_best_does_not_block_a_steady_one)
{
	setup();
	open_window(LEAD);
	hear(0xBADu, 7u, 9u, false, 1234);
	hear(500u, 500u, 2u, false, 2000);
	close_window(LEAD, 0u, false);
	zassert_equal(s.n_cand, 2u);
	zassert_equal(s.cand[0].domain, 7u, "best first");
	open_window(LEAD);
	hear(0xBADu, 8u, 9u, false, -3000); /* a new domain each time */
	hear(500u, 500u, 2u, false, 2000 + 20);
	close_window(LEAD, 0u, false);
	zassert_equal(s.domain, 500u, "the steady one, in two windows");
	zassert_equal(s.stats.switches, 1u);
}

ZTEST(radiant_light_sync, test_younger_domain_is_not_adopted_and_ties_go_to_lower_id)
{
	setup();
	/* Age our domain to code 25 (8 min) through a member. */
	open_window(LEAD);
	hear(200u, 100u, 25u, false, 0);
	close_window(LEAD, 0u, false);
	for (int i = 0; i < 3; i++) {
		open_window(LEAD);
		hear(200u, 100u, 25u, false, 0);
		hear(500u, 50u, 17u, false, 1000); /* half the age, lower ID */
		hear(400u, 40u, 0u, false, 2000); /* new, lower ID */
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.domain, 100u, "the group does not jump to a newcomer");
	for (int i = 0; i < 2; i++) {
		open_window(LEAD);
		hear(200u, 100u, 25u, false, 0);
		hear(600u, 99u, 18u, false, 1000); /* a bit younger, lower ID */
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.domain, 99u, "within a factor of 2 the ID decides");
	for (int i = 0; i < 3; i++) {
		open_window(LEAD);
		hear(700u, 101u, 25u, false, 0); /* older, higher ID */
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.domain, 99u);
}

ZTEST(radiant_light_sync, test_take_keeps_a_candidate_consistent)
{
	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 200);
	hear(500u, 500u, 4u, false, 2000);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -100, "in-domain move");
	open_window(LEAD);
	hear(500u, 500u, 4u, false, 1900); /* we moved back 100 */
	close_window(LEAD, 0u, false);
	zassert_equal(s.domain, 500u, "the move is allowed for");
}

/* ── Lease ──────────────────────────────────────────────────────────────── */

ZTEST(radiant_light_sync, test_lease_founds_a_new_domain_after_5_min_alone)
{
	uint16_t d;
	uint8_t a;

	setup();
	open_window(LEAD);
	hear(500u, 500u, 6u, false, 0);
	close_window(LEAD, 0u, false);
	open_window(LEAD);
	hear(500u, 500u, 6u, false, 0);
	close_window(LEAD, 0u, false);
	zassert_equal(s.domain, 500u);
	(void)take();
	/* Rides alone. */
	for (uint32_t t = 0u; t < RADIANT_LIGHT_SYNC_LEASE_MS - 30000u; t += 1000u) {
		(void)radiant_light_sync_step(&s, now, LEAD, 0u, false);
		now += 1000u;
	}
	zassert_equal(s.domain, 500u, "within the lease");
	for (uint32_t t = 0u; t < 40000u; t += 1000u) {
		(void)radiant_light_sync_step(&s, now, LEAD, 0u, false);
		now += 1000u;
	}
	zassert_true(radiant_light_sync_advert(&s, &d, &a));
	zassert_equal(d, 100u, "its own");
	zassert_equal(a, 0u, "age 0");
	zassert_equal(take(), 0, "the same phase");
}

/* ── Breaker ────────────────────────────────────────────────────────────── */

ZTEST(radiant_light_sync, test_breaker_trips_on_two_backwards_events)
{
	uint16_t d;
	uint8_t a;

	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 5000);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), -5000);
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 4000);
	close_window(LEAD, 0u, false);
	zassert_equal(take(), 0, "tripped: nothing");
	zassert_equal(s.stats.trips, 1u);
	zassert_false(radiant_light_sync_advert(&s, &d, &a), "no beacon while tripped");
	for (uint32_t t = 0u; t < RADIANT_LIGHT_SYNC_TRIP_MS - 1000u; t += 1000u) {
		zassert_false(radiant_light_sync_step(&s, now, LEAD, 0u, false), "no scan");
		now += 1000u;
	}
	now += 1000u;
	zassert_true(radiant_light_sync_step(&s, now, LEAD, 0u, false), "rejoins after 30 min");
	zassert_true(radiant_light_sync_advert(&s, &d, &a));
}

ZTEST(radiant_light_sync, test_events_10_min_apart_do_not_trip)
{
	setup();
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 5000);
	close_window(LEAD, 0u, false);
	now += RADIANT_LIGHT_SYNC_MEMORY_MS;
	open_window(LEAD);
	hear(200u, 100u, 0u, false, 5000);
	close_window(LEAD, 0u, false);
	zassert_equal(s.stats.trips, 0u);
	zassert_equal(take(), -5000);
}

ZTEST(radiant_light_sync, test_flip_back_counts_and_progress_does_not)
{
	setup();
	/* Progress: ever older domains (twice as old each), four times. */
	for (uint16_t k = 0u; k < 4u; k++) {
		for (int w = 0; w < 2; w++) {
			open_window(LEAD);
			hear((uint16_t)(900u - k), (uint16_t)(900u - k),
			     (uint8_t)(1u + RADIANT_LIGHT_SYNC_AGE_OCTAVE * k), false, 0);
			close_window(LEAD, 0u, false);
		}
	}
	zassert_equal(s.domain, 897u);
	zassert_equal(s.stats.trips, 0u);
	zassert_equal(s.stats.flip_backs, 0u);
	/* A domain it left (899) comes back as better: a flip-back. */
	for (int w = 0; w < 2; w++) {
		open_window(LEAD);
		hear(899u, 899u, RADIANT_LIGHT_SYNC_AGE_MAX, false, 0);
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.stats.flip_backs, 1u);
	zassert_equal(s.stats.trips, 0u, "one event");
	/* A large in-domain correction now: the second. */
	open_window(LEAD);
	hear(899u, 899u, RADIANT_LIGHT_SYNC_AGE_MAX, false, 3000);
	close_window(LEAD, 0u, false);
	zassert_equal(s.stats.trips, 1u);
}

/* Two domains of about one age, each light's view of the age rolling over
 * at its own moment: within a factor of 2 only the ID decides, so no
 * flip-back. */
ZTEST(radiant_light_sync, test_ages_within_an_octave_do_not_swap)
{
	setup();
	for (int w = 0; w < 2; w++) {
		open_window(LEAD);
		hear(200u, 150u, 25u, false, 0); /* joined: ours, code 25 */
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.domain, 150u);
	for (int w = 0; w < 2; w++) {
		open_window(LEAD);
		hear(200u, 150u, 25u, false, 0);
		hear(50u, 50u, 24u, false, 900); /* one code younger, lower ID */
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.domain, 50u);
	for (int w = 0; w < 4; w++) {
		open_window(LEAD);
		hear(50u, 50u, 24u, false, 0);
		hear(200u, 150u, 31u, false, 900); /* the old domain rolled over first */
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.domain, 50u, "7 codes older: no swap back");
	zassert_equal(s.stats.flip_backs, 0u);
	/* An established domain still takes a light that is new. */
	setup();
	for (int w = 0; w < 2; w++) {
		open_window(LEAD);
		hear(300u, 300u, 1u, false, 0);
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.domain, 300u);
}

/* Three domains whose ages span two octaves, IDs the other way round:
 * B -> A by ID, A -> C by age, C -> B by ID would be a cycle. Age is
 * measured against the oldest domain held in the last 10 min (B), so C,
 * 7 codes older than B, does not take the light off A. */
ZTEST(radiant_light_sync, test_three_domains_do_not_cycle)
{
	static const struct {
		uint16_t dev, domain;
		uint8_t code;
	} seq[] = {{220u, 20u, 27u}, {210u, 10u, 20u}, {230u, 30u, 34u}, {220u, 20u, 27u},
		   {230u, 30u, 34u}};

	setup();
	for (uint8_t i = 0u; i < ARRAY_SIZE(seq); i++) {
		for (int w = 0; w < 2; w++) {
			open_window(LEAD);
			hear(seq[i].dev, seq[i].domain, seq[i].code, false, 0);
			close_window(LEAD, 0u, false);
		}
	}
	zassert_equal(s.domain, 10u, "C is not twice as old as B");
	zassert_equal(s.stats.switches, 2u);
	zassert_equal(s.stats.flip_backs, 0u);
	/* C an octave older than B: then it does take the light. */
	for (int w = 0; w < 2; w++) {
		open_window(LEAD);
		hear(230u, 30u, 35u, false, 0);
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.domain, 30u);
	/* A member of C goes to B by ID, then A by ID (A is more than an
	 * octave younger than C, but not than B): the group ends on A. */
	setup();
	for (uint8_t i = 2u; i < ARRAY_SIZE(seq); i++) {
		for (int w = 0; w < 2; w++) {
			open_window(LEAD);
			hear(seq[i].dev, seq[i].domain, seq[i].code, false, 0);
			hear(210u, 10u, 20u, false, 0);
			close_window(LEAD, 0u, false);
		}
	}
	zassert_equal(s.domain, 10u);
	zassert_equal(s.stats.flip_backs, 0u);
}

/* Steps down by ID, each under an octave, then one up by age to a domain
 * left: 340 -> 299 -> 257 -> 67 -> 340 must not happen. */
ZTEST(radiant_light_sync, test_steps_down_by_id_do_not_climb_back)
{
	static const struct {
		uint16_t domain;
		uint8_t code;
	} seq[] = {{340u, 46u}, {299u, 46u}, {257u, 40u}, {67u, 34u}, {340u, 46u}};

	setup();
	for (uint8_t i = 0u; i < ARRAY_SIZE(seq); i++) {
		for (int w = 0; w < 2; w++) {
			open_window(LEAD);
			hear((uint16_t)(seq[i].domain + 1000u), seq[i].domain, seq[i].code, false, 0);
			close_window(LEAD, 0u, false);
		}
	}
	zassert_equal(s.domain, 67u);
	zassert_equal(s.stats.switches, 4u);
	zassert_equal(s.stats.flip_backs, 0u);
}

/* A founder that restarts founds a new domain under the ID its group
 * still carries (bench, 2026-12-13). It must join its old group and move;
 * the group must not take it for a member 150 ms off and move to it. */
ZTEST(radiant_light_sync, test_restarted_founder_joins_its_old_group)
{
	uint16_t d;
	uint8_t a;

	/* The founder, just restarted: its own ID heard at an established age. */
	setup();
	for (int w = 0; w < 2; w++) {
		open_window(LEAD);
		hear(200u, 100u, 25u, false, -5000);
		hear(300u, 100u, 25u, false, -5000);
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.stats.switches, 1u, "joined as a newcomer");
	zassert_equal(s.stats.large, 0u);
	zassert_equal(take(), -(int32_t)RADIANT_LIGHT_SYNC_CYCLE + 5000, "it moves, back");
	zassert_true(radiant_light_sync_advert(&s, &d, &a));
	zassert_equal(d, 100u);
	zassert_equal(a, 25u, "the old group's age, not 0");

	/* A member of that group: the founder heard at age 0 is not a member. */
	setup();
	for (int w = 0; w < 2; w++) {
		open_window(LEAD);
		hear(50u, 50u, 25u, false, 0);
		close_window(LEAD, 0u, false);
	}
	zassert_equal(s.domain, 50u);
	(void)take();
	for (int w = 0; w < 3; w++) {
		open_window(LEAD);
		hear(50u, 50u, 0u, false, -5000); /* restarted, behind us */
		hear(60u, 50u, 25u, false, 0);
		close_window(LEAD, 0u, false);
		zassert_equal(take(), 0, "the group stays");
	}
	zassert_equal(s.domain, 50u);
	zassert_equal(s.stats.large, 0u);
	zassert_equal(s.stats.switches, 1u);
}

/* A window that opened mid-hold is spoilt even if the hold ends before it
 * closes: its offsets were heard against a moving phase. */
ZTEST(radiant_light_sync, test_busy_during_a_window_spoils_it)
{
	setup();
	for (int i = 0; i < 100000 && !radiant_light_sync_step(&s, now, LEAD, 0u, true); i++) {
		now += 50u;
	}
	zassert_true(s.in_window);
	hear(200u, 100u, 0u, false, 5000);
	now += 500u;
	(void)radiant_light_sync_step(&s, now, LEAD, 0u, false); /* the hold ends */
	close_window(LEAD, 0u, false);
	zassert_equal(take(), 0);
	zassert_equal(s.stats.large, 0u);
}

ZTEST(radiant_light_sync, test_more_than_6_switches_in_10_min_is_an_event)
{
	setup();
	for (uint16_t k = 0u; k < 8u; k++) {
		for (int w = 0; w < 2; w++) {
			open_window(LEAD);
			hear((uint16_t)(900u - k), (uint16_t)(900u - k), 1u, false, 0);
			close_window(LEAD, 0u, false);
		}
	}
	/* The 7th switch in 10 min is one event, the 8th a second: tripped. */
	zassert_equal(s.stats.switches, 8u);
	zassert_equal(s.stats.trips, 1u);
}

/* ── Follow ─────────────────────────────────────────────────────────────── */

ZTEST(radiant_light_sync, test_follower_relays_its_mains_domain)
{
	uint16_t d;
	uint8_t a;

	setup();
	zassert_true(radiant_light_sync_step(&s, now, FOLLOW, 777u, false));
	zassert_false(radiant_light_sync_advert(&s, &d, &a), "nothing to relay yet");
	/* The main far from its place: restarted, and this light still searches
	 * for it with the old phase. Not a domain to advertise with that. */
	hear(777u, 4242u, 5u, false, 3000);
	close_window(FOLLOW, 777u, false);
	zassert_false(radiant_light_sync_advert(&s, &d, &a), "not in the main's phase");
	open_window(FOLLOW);
	hear(777u, 4242u, 5u, false, 300);
	hear(888u, 1u, 9u, false, 0); /* a better domain: not a follower's call */
	close_window(FOLLOW, 777u, false);
	zassert_true(radiant_light_sync_advert(&s, &d, &a));
	zassert_equal(d, 4242u);
	zassert_equal(a, 5u | RADIANT_LIGHT_GROUP_RELAY);
	zassert_equal(take(), 0, "never adjusts");
}

ZTEST_SUITE(radiant_light_sync, NULL, NULL, NULL, NULL, NULL);
