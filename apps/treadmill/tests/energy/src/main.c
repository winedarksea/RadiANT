/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The treadmill calorie estimate. See ../CMakeLists.txt.
 */

#include <stdlib.h>

#include <zephyr/ztest.h>

#include "treadmill_energy.h"
#include "treadmill_state.h"

#include "energy_vectors.h"

/* Table interpolation and integer rounding against the float reference:
 * the generator holds interpolation inside 1 %; the rest is slack for
 * the per-term integer divides. */
static bool within(uint32_t got, uint32_t want, uint32_t pct_x10, uint32_t abs_mw)
{
	uint32_t diff = (got > want) ? got - want : want - got;

	return diff <= abs_mw || (uint64_t)diff * 1000u <= (uint64_t)want * pct_x10;
}

static void eval_fixed(uint8_t gait, uint32_t v, int32_t g,
		       const struct treadmill_energy_profile *p, struct treadmill_energy_out *out)
{
	struct treadmill_energy_ctx c;
	struct treadmill_energy_in in = { .speed_mm_s = v, .grade_centi_pct = g, .gait_hint = gait };

	treadmill_energy_init(&c, 0u, 0u);
	treadmill_energy_eval(&c, p, &in, out);
}

ZTEST(treadmill_energy, test_generated_vectors)
{
	for (size_t i = 0; i < ARRAY_SIZE(energy_vectors); i++) {
		const struct energy_vector *v = &energy_vectors[i];
		struct treadmill_energy_profile p = {
			.mass_10g = v->mass_10g,
			.height_mm = v->height_mm,
			.age_y = v->age_y,
			.sex = v->sex,
		};
		struct treadmill_energy_out out;

		eval_fixed(v->gait, v->speed_mm_s, v->grade_centi_pct, &p, &out);
		zassert_equal(out.gait, v->gait, "vector %u: gait", (unsigned int)i);
		zassert_true(within(out.gross_mw, v->gross_mw, 10u, 100u),
			     "vector %u: gross %u mW, reference %u", (unsigned int)i,
			     out.gross_mw, v->gross_mw);
		zassert_true(within(out.resting_mw, v->resting_mw, 2u, 2u),
			     "vector %u: resting %u mW, reference %u", (unsigned int)i,
			     out.resting_mw, v->resting_mw);
	}
}

/* On the flat, height known: HWS exactly - 2 x resting + 5.6 V^2/Ht at
 * 20.1 J/ml - with nothing of LCDA's grade term left in it. */
ZTEST(treadmill_energy, test_height_composite_is_hws_on_the_flat)
{
	const struct treadmill_energy_profile p = { .mass_10g = 7500u, .height_mm = 1780u };
	const struct treadmill_energy_profile no_height = { .mass_10g = 7500u };
	struct treadmill_energy_out out;
	struct treadmill_energy_out lcda;
	uint64_t resting = 7500u * 1029u / 100u;
	uint64_t hws_kg = (11256ull * 1337u * 1337u) / (6000ull * 1780u);
	uint64_t want = 2u * resting + hws_kg * 7500u / 100u;

	eval_fixed(TREADMILL_GAIT_WALK, 1337u, 0, &p, &out);
	zassert_equal(out.gross_mw, (uint32_t)want, "HWS %u mW, want %u", out.gross_mw,
		      (uint32_t)want);

	/* And height does change the answer (it is not LCDA under another name). */
	eval_fixed(TREADMILL_GAIT_WALK, 1337u, 0, &no_height, &lcda);
	zassert_not_equal(out.gross_mw, lcda.gross_mw, NULL);

	/* A shorter person walks the same speed at a higher mass-specific cost. */
	{
		const struct treadmill_energy_profile short_p = { .mass_10g = 7500u,
								  .height_mm = 1550u };
		struct treadmill_energy_out s;

		eval_fixed(TREADMILL_GAIT_WALK, 1337u, 0, &short_p, &s);
		zassert_true(s.gross_mw > out.gross_mw, NULL);
	}
}

ZTEST(treadmill_energy, test_mifflin_st_jeor_textbook)
{
	/* 80 kg, 180 cm, 30 y, male: 1780 kcal/day = 1 780 000 mkcal x 4184 / 86400 mW */
	const struct treadmill_energy_profile m = {
		.mass_10g = 8000u, .height_mm = 1800u, .age_y = 30u, .sex = TREADMILL_SEX_MALE
	};
	/* 60 kg, 165 cm, 40 y, female: 1270.25 kcal/day */
	const struct treadmill_energy_profile f = {
		.mass_10g = 6000u, .height_mm = 1650u, .age_y = 40u, .sex = TREADMILL_SEX_FEMALE
	};
	struct treadmill_energy_profile partial = m;

	zassert_equal(treadmill_energy_mifflin_mw(&m), 86198u, "%u",
		      treadmill_energy_mifflin_mw(&m));
	zassert_equal(treadmill_energy_mifflin_mw(&f), 61513u, "%u",
		      treadmill_energy_mifflin_mw(&f));

	/* Any of height, age or sex unknown: no Mifflin figure. */
	partial.sex = TREADMILL_SEX_UNKNOWN;
	zassert_equal(treadmill_energy_mifflin_mw(&partial), 0u, NULL);
	partial = m;
	partial.age_y = 0u;
	zassert_equal(treadmill_energy_mifflin_mw(&partial), 0u, NULL);
	partial = m;
	partial.height_mm = 0u;
	zassert_equal(treadmill_energy_mifflin_mw(&partial), 0u, NULL);
}

ZTEST(treadmill_energy, test_full_profile_swaps_the_standing_term)
{
	const struct treadmill_energy_profile m = {
		.mass_10g = 8000u, .height_mm = 1800u, .age_y = 30u, .sex = TREADMILL_SEX_MALE
	};
	struct treadmill_energy_out out;

	/* Stopped belt: standing = 1.4 x Mifflin. */
	eval_fixed(TREADMILL_GAIT_RUN, 0u, 0, &m, &out);
	zassert_equal(out.resting_mw, 86198u, NULL);
	zassert_equal(out.gross_mw, 86198u * 1400u / 1000u, "%u", out.gross_mw);
}

ZTEST(treadmill_energy, test_missing_mass_uses_the_default)
{
	const struct treadmill_energy_profile none = { 0 };
	const struct treadmill_energy_profile dflt = { .mass_10g = TREADMILL_DEFAULT_MASS_10G };
	struct treadmill_energy_out a;
	struct treadmill_energy_out b;

	eval_fixed(TREADMILL_GAIT_RUN, 3000u, 250, &none, &a);
	eval_fixed(TREADMILL_GAIT_RUN, 3000u, 250, &dflt, &b);
	zassert_equal(a.gross_mw, b.gross_mw, NULL);
	zassert_equal(a.resting_mw, b.resting_mw, NULL);

	eval_fixed(TREADMILL_GAIT_WALK, 1300u, 0, NULL, &a);
	eval_fixed(TREADMILL_GAIT_WALK, 1300u, 0, &dflt, &b);
	zassert_equal(a.gross_mw, b.gross_mw, NULL);
}

ZTEST(treadmill_energy, test_gait_hysteresis)
{
	struct treadmill_energy_ctx c;
	struct treadmill_energy_out out;
	struct treadmill_energy_in in = { .gait_hint = TREADMILL_GAIT_AUTO };
	uint32_t walk_at_switch = 0u;

	treadmill_energy_init(&c, 0u, 0u);

	/* Up: walking until 2100 mm/s. */
	for (in.speed_mm_s = 1500u; in.speed_mm_s <= 2400u; in.speed_mm_s += 10u) {
		treadmill_energy_eval(&c, NULL, &in, &out);
		zassert_equal(out.gait,
			      (in.speed_mm_s >= 2100u) ? TREADMILL_GAIT_RUN : TREADMILL_GAIT_WALK,
			      "%u mm/s up", in.speed_mm_s);
		if (in.speed_mm_s == 2090u) {
			walk_at_switch = out.gross_mw;
		}
		if (in.speed_mm_s == 2100u) {
			/* The models differ where they meet; the step is the
			 * models' own, a few percent, not a fault. */
			zassert_true(out.gross_mw > walk_at_switch &&
					     out.gross_mw < walk_at_switch + walk_at_switch / 8u,
				     "step %u -> %u mW", walk_at_switch, out.gross_mw);
		}
	}
	/* Down: running until below 1900. */
	for (in.speed_mm_s = 2400u; in.speed_mm_s >= 1500u; in.speed_mm_s -= 10u) {
		treadmill_energy_eval(&c, NULL, &in, &out);
		zassert_equal(out.gait,
			      (in.speed_mm_s < 1900u) ? TREADMILL_GAIT_WALK : TREADMILL_GAIT_RUN,
			      "%u mm/s down", in.speed_mm_s);
	}
	/* No chatter inside the band, from either side. */
	for (int i = 0; i < 50; i++) {
		in.speed_mm_s = (i & 1) ? 2050u : 1950u;
		treadmill_energy_eval(&c, NULL, &in, &out);
		zassert_equal(out.gait, TREADMILL_GAIT_WALK, NULL);
	}
	in.speed_mm_s = 2200u;
	treadmill_energy_eval(&c, NULL, &in, &out);
	for (int i = 0; i < 50; i++) {
		in.speed_mm_s = (i & 1) ? 2050u : 1950u;
		treadmill_energy_eval(&c, NULL, &in, &out);
		zassert_equal(out.gait, TREADMILL_GAIT_RUN, NULL);
	}
}

ZTEST(treadmill_energy, test_gait_hint_overrides_and_releases)
{
	struct treadmill_energy_ctx c;
	struct treadmill_energy_out out;
	struct treadmill_energy_in in = { .speed_mm_s = 2600u, .gait_hint = TREADMILL_GAIT_WALK };

	treadmill_energy_init(&c, 0u, 0u);
	treadmill_energy_eval(&c, NULL, &in, &out);
	zassert_equal(out.gait, TREADMILL_GAIT_WALK, "a race walker at 2.6 m/s");
	in.speed_mm_s = 1500u;
	in.gait_hint = TREADMILL_GAIT_RUN;
	treadmill_energy_eval(&c, NULL, &in, &out);
	zassert_equal(out.gait, TREADMILL_GAIT_RUN, "a slow jog at 1.5 m/s");
	/* Released inside the band: stays where the source left it. */
	in.speed_mm_s = 2000u;
	in.gait_hint = TREADMILL_GAIT_AUTO;
	treadmill_energy_eval(&c, NULL, &in, &out);
	zassert_equal(out.gait, TREADMILL_GAIT_RUN, NULL);
}

ZTEST(treadmill_energy, test_clamps)
{
	struct treadmill_energy_out a;
	struct treadmill_energy_out b;

	/* Running: beyond 6.5 m/s and +/-45 % evaluates at the clamp. */
	eval_fixed(TREADMILL_GAIT_RUN, 15996u, 10000, NULL, &a);
	eval_fixed(TREADMILL_GAIT_RUN, 6500u, 4500, NULL, &b);
	zassert_equal(a.gross_mw, b.gross_mw, NULL);
	eval_fixed(TREADMILL_GAIT_RUN, 15996u, -10000, NULL, &a);
	eval_fixed(TREADMILL_GAIT_RUN, 6500u, -4500, NULL, &b);
	zassert_equal(a.gross_mw, b.gross_mw, NULL);

	/* Walking: 3 m/s and -40 % .. +45 %. */
	eval_fixed(TREADMILL_GAIT_WALK, 9000u, 10000, NULL, &a);
	eval_fixed(TREADMILL_GAIT_WALK, 3000u, 4500, NULL, &b);
	zassert_equal(a.gross_mw, b.gross_mw, NULL);
	eval_fixed(TREADMILL_GAIT_WALK, 1000u, -10000, NULL, &a);
	eval_fixed(TREADMILL_GAIT_WALK, 1000u, -4000, NULL, &b);
	zassert_equal(a.gross_mw, b.gross_mw, NULL);

	/* Never below rest. */
	zassert_true(a.gross_mw >= a.resting_mw, NULL);
}

ZTEST(treadmill_energy, test_downhill_is_cheaper_then_dearer)
{
	struct treadmill_energy_out flat;
	struct treadmill_energy_out gentle;
	struct treadmill_energy_out steep;

	/* The J shape both papers model: a gentle descent is cheaper than the
	 * flat, a steep one dearer again. */
	eval_fixed(TREADMILL_GAIT_RUN, 3000u, 0, NULL, &flat);
	eval_fixed(TREADMILL_GAIT_RUN, 3000u, -1500, NULL, &gentle);
	eval_fixed(TREADMILL_GAIT_RUN, 3000u, -4500, NULL, &steep);
	zassert_true(gentle.gross_mw < flat.gross_mw, NULL);
	zassert_true(steep.gross_mw > flat.gross_mw, NULL);

	eval_fixed(TREADMILL_GAIT_WALK, 1300u, 0, NULL, &flat);
	eval_fixed(TREADMILL_GAIT_WALK, 1300u, -1000, NULL, &gentle);
	eval_fixed(TREADMILL_GAIT_WALK, 1300u, -4000, NULL, &steep);
	zassert_true(gentle.gross_mw < flat.gross_mw, NULL);
	zassert_true(steep.gross_mw > flat.gross_mw, NULL);
}

/* Height known: the walk-run step is the models' few percent, not the ~36 %
 * HWS's quadratic would give at 2.1 m/s (review 2026-12-11). */
ZTEST(treadmill_energy, test_height_known_switch_step_is_small)
{
	const struct treadmill_energy_profile p = { .mass_10g = 7500u, .height_mm = 1750u };
	struct treadmill_energy_out walk;
	struct treadmill_energy_out run;

	eval_fixed(TREADMILL_GAIT_WALK, 2100u, 0, &p, &walk);
	eval_fixed(TREADMILL_GAIT_RUN, 2100u, 0, &p, &run);
	zassert_true(run.gross_mw > walk.gross_mw &&
			     run.gross_mw < walk.gross_mw + walk.gross_mw / 8u,
		     "walk %u, run %u mW", walk.gross_mw, run.gross_mw);

	/* And the blend is continuous at both ends: no 10 mm/s increment above
	 * 12 W. The steepest is ~8.3 W at 1.9 m/s (LCDA's own S^4 slope plus the
	 * blend); a step at either end would be 90-180 W. */
	for (uint32_t v = 1550u; v <= 1950u; v += 10u) {
		struct treadmill_energy_out a;
		struct treadmill_energy_out b;

		eval_fixed(TREADMILL_GAIT_WALK, v, 0, &p, &a);
		eval_fixed(TREADMILL_GAIT_WALK, v + 10u, 0, &p, &b);
		zassert_true(b.gross_mw >= a.gross_mw && b.gross_mw - a.gross_mw < 12000u,
			     "%u -> %u mm/s: %u -> %u mW", v, v + 10u, a.gross_mw, b.gross_mw);
	}
}

ZTEST(treadmill_energy, test_implausible_height_is_ignored)
{
	const struct treadmill_energy_profile tiny = { .mass_10g = 7500u, .height_mm = 1u };
	const struct treadmill_energy_profile none = { .mass_10g = 7500u };
	struct treadmill_energy_out a;
	struct treadmill_energy_out b;

	eval_fixed(TREADMILL_GAIT_WALK, 1400u, 0, &tiny, &a);
	eval_fixed(TREADMILL_GAIT_WALK, 1400u, 0, &none, &b);
	zassert_equal(a.gross_mw, b.gross_mw, NULL);
}

ZTEST(treadmill_energy, test_extreme_profile_keeps_a_sane_resting_rate)
{
	struct treadmill_energy_profile p = {
		.height_mm = 1000u, .age_y = 120u, .sex = TREADMILL_SEX_FEMALE
	};
	uint32_t prev = 0u;

	/* An impossible age is unknown, not a Mifflin input. */
	p.mass_10g = 8000u;
	p.age_y = 255u;
	zassert_equal(treadmill_energy_mifflin_mw(&p), 0u, NULL);

	/* At the oldest accepted age Mifflin would go to zero and below for a
	 * light, short person: the floor (half the default resting rate) keeps
	 * it sane, and the rate never falls as mass rises. */
	p.age_y = 120u;
	for (uint32_t m = 100u; m <= 15000u; m += 50u) {
		uint32_t r;

		p.mass_10g = (uint16_t)m;
		r = treadmill_energy_mifflin_mw(&p);
		/* 1029 mW/kg is TE_REST_DEFAULT_MW_KG (generated table header). */
		zassert_true(r >= (m * 1029u / 100u) / 2u - 2u,
			     "%u x10 g: %u mW", m, r);
		zassert_true(r >= prev, "%u x10 g: %u < %u mW", m, r, prev);
		prev = r;
	}
}

/* ── Through the state integrator ───────────────────────────────────────── */

static void run_ms(struct treadmill_state *s, uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += 100u) {
		treadmill_state_tick(s, 100u);
	}
}

ZTEST(treadmill_energy, test_gross_minus_net_is_resting)
{
	struct treadmill_state g;
	struct treadmill_state n;
	struct treadmill_energy_out out;

	treadmill_state_init(&g);
	treadmill_state_init(&n);
	treadmill_state_set_energy_config(&n, 0u, 0u, true);
	treadmill_state_set_speed(&g, 1400u);
	treadmill_state_set_speed(&n, 1400u);
	treadmill_state_set_incline(&g, 300);
	treadmill_state_set_incline(&n, 300);
	run_ms(&g, 1000u);
	run_ms(&n, 1000u);

	eval_fixed(TREADMILL_GAIT_WALK, 1400u, 300, NULL, &out);
	zassert_equal(g.burn_rate_deci, (uint32_t)(((uint64_t)out.gross_mw * 36u) / 4184u), NULL);
	zassert_equal(n.burn_rate_deci,
		      (uint32_t)(((uint64_t)(out.gross_mw - out.resting_mw) * 36u) / 4184u), NULL);

	/* A stopped belt nets to standing - resting, not to zero: standing
	 * costs 0.4 x rest above lying still. 108 000 - 77 175 = 30 825 mW,
	 * x 36 / 4184 = 265. */
	treadmill_state_set_speed(&n, 0u);
	run_ms(&n, 200u);
	zassert_equal(n.burn_rate_deci, 265u, "net standing %u", n.burn_rate_deci);
}

ZTEST(treadmill_energy, test_external_rate_overrides_then_lapses)
{
	struct treadmill_state s;
	uint32_t estimate;

	treadmill_state_init(&s);
	treadmill_state_set_speed(&s, 3000u);
	run_ms(&s, 500u);
	estimate = s.burn_rate_deci;

	/* 500 W from the console: 500 000 x 36 / 4184 = 4302. */
	treadmill_state_set_external_rate(&s, 500000u);
	run_ms(&s, 1000u);
	zassert_equal(s.burn_rate_deci, 4302u, "%u", s.burn_rate_deci);
	/* Still fresh at 3 s ... */
	run_ms(&s, 2000u);
	zassert_equal(s.burn_rate_deci, 4302u, NULL);
	/* ... lapsed after, and the estimate is back. */
	run_ms(&s, 200u);
	zassert_equal(s.burn_rate_deci, estimate, "%u vs %u", s.burn_rate_deci, estimate);

	/* The net choice does not touch the console's own figure. */
	treadmill_state_set_energy_config(&s, 0u, 0u, true);
	treadmill_state_set_external_rate(&s, 500000u);
	run_ms(&s, 100u);
	zassert_equal(s.burn_rate_deci, 4302u, NULL);
}

ZTEST(treadmill_energy, test_profile_precedence)
{
	struct treadmill_state s;
	const struct treadmill_energy_profile src = { .height_mm = 1700u, .age_y = 33u,
						      .sex = TREADMILL_SEX_FEMALE };
	const struct treadmill_energy_profile src_mass = { .mass_10g = 6400u };

	treadmill_state_init(&s);
	treadmill_state_set_user_mass(&s, 7000u);   /* page 55 */
	treadmill_state_set_profile(&s, &src);      /* no mass: keeps page 55's */
	zassert_equal(s.profile.mass_10g, 7000u, NULL);
	zassert_equal(s.profile.height_mm, 1700u, NULL);
	treadmill_state_set_profile(&s, &src_mass); /* later, non-zero: wins */
	zassert_equal(s.profile.mass_10g, 6400u, NULL);
	zassert_equal(s.profile.age_y, 33u, "a mass-only report keeps the age");
	treadmill_state_set_user_mass(&s, 0u);      /* zero: no change */
	zassert_equal(s.profile.mass_10g, 6400u, NULL);
	treadmill_state_set_user_mass(&s, 8100u);   /* later page 55 wins */
	zassert_equal(s.profile.mass_10g, 8100u, NULL);
}

ZTEST(treadmill_energy, test_gait_hint_reaches_the_estimate)
{
	struct treadmill_state s;

	treadmill_state_init(&s);
	treadmill_state_set_speed(&s, 2500u);
	run_ms(&s, 100u);
	zassert_equal(s.energy_gait, TREADMILL_GAIT_RUN, NULL);
	treadmill_state_set_gait_hint(&s, TREADMILL_GAIT_WALK);
	run_ms(&s, 100u);
	zassert_equal(s.energy_gait, TREADMILL_GAIT_WALK, NULL);
	treadmill_state_set_gait_hint(&s, 7u); /* nonsense: ignored */
	zassert_equal(s.gait_hint, TREADMILL_GAIT_WALK, NULL);
}

ZTEST_SUITE(treadmill_energy, NULL, NULL, NULL, NULL, NULL);
