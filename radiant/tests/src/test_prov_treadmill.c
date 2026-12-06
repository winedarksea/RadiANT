/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_prov_treadmill.c - device provenance on apps/treadmill (provenance
 * package 9): the time and distance class, served on FE-C through the
 * slot-3 seam.
 *
 *   prov_treadmill       apps/treadmill/src/treadmill_prov.c, kernel-free:
 *                        the distance update (speed x dt in centimetres x
 *                        1/32768 s, 12.1.8) against exact arithmetic over
 *                        hours of jittered ticks; its refusals; the latch
 *                        it drives (E(B(n)) in centimetres, point 1); and
 *                        the class 3 configuration (12.1.4, 12.1.5): the
 *                        settings record's time and distance column, the
 *                        vouch floor and the fixed source (R107), firmware
 *                        id variant 3 (R108), no sibling, the reported-speed
 *                        kind by source (R153); and the legacy distance of
 *                        treadmill_state.c against the signed one (R151).
 *   prov_treadmill_node  apps/common/prov_glue.c with that configuration,
 *                        against the node port and the fake crypto backend,
 *                        on a treadmill FE-C master (equipment type 19,
 *                        page 18 on): the certificate and a class 3
 *                        statement in available slots 3 only; "compiled in,
 *                        no verifier" byte-identical to no client with no
 *                        lock taken; 12.3.11's fairness through the real
 *                        core under Zwift-rate commands (page 71 at most 14
 *                        messages, 19 across a common group; provenance at
 *                        least one available slot 3 in three while it has a
 *                        page); and a session on FE-C - checkpoints and the
 *                        close carry centimetres, on the one clock, and a
 *                        transfer beside it still gets its share (12.3.8).
 *
 * Provenance: docs/radiant-provenance-spec.md 12.1.4, 12.1.5, 12.1.8, 12.1.11,
 * 12.3.7, 12.3.9, 12.3.11; tools/vectors/provenance/examples.md (the
 * treadmill manifest's settings column). The expected values come from the
 * spec text and exact integer arithmetic written here, never from the code
 * under test.
 *
 * Built with CONFIG_RADIANT_SEC_PROVENANCE (radiant.unit.provenance and
 * radiant.unit.provenance_psa) when apps/treadmill is beside radiant/; the
 * node suite needs the fake crypto backend and runs in
 * radiant.unit.provenance only.
 */

#include <zephyr/ztest.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE) && defined(RADIANT_TESTS_HAVE_TREADMILL_PROV)

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_provenance.h>

#include "prov_glue.h"
#include "treadmill_prov.h"
#include "treadmill_state.h"

#define TICK 65536u
#define S    32768u
/* The node tick: 100 ms nominal, 3276.8 counts. */
#define NODE_TICK 3277u

static struct radiant_profile_energy tacc;
static struct treadmill_prov_distance tcarry;

static struct treadmill_prov_params tparams(void)
{
	struct treadmill_prov_params p = {
		.devnum = 0x0777u,
		.trans_type = 5u,
		.serve_ch = 2u,
		.source = RADIANT_PROFILE_PROV_SOURCE_TREADMILL_MOTOR,
		.simulated = true,
		.update_period = (2u * 100u * S) / 1000u,
		.version = "1.3.0",
		.build_id = 0x0A0B0C0Du,
		.floor_t = 1u,
		.budget16 = 4u,
	};

	return p;
}

/* A small deterministic generator (xorshift32), so the long runs below are
 * reproducible. */
static uint32_t rng_state;

static uint32_t rnd(void)
{
	uint32_t x = rng_state;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	rng_state = x;
	return x;
}

/* ── The distance update ────────────────────────────────────────────────── */

/* 12.1.8: speed x dt, in centimetres x 1/32768 s, converted to whole
 * centimetres only when read. An hour of a node tick that runs late by up
 * to 30 ms, at 10 km/h (2 778 mm/s, not a whole number of cm/s): the
 * accumulator's centimetres equal the exact integral of the belt speed over
 * the measured intervals to within one centimetre, where truncating each
 * update to whole cm/s would lose 0.8 cm/s x 3 600 s = 28.8 m. */
ZTEST(prov_treadmill, test_distance_tracks_speed_times_dt)
{
	uint64_t now = 12345u;
	uint64_t exact_mm_counts = 0u;  /* sum of speed_mm_s x dt */
	uint64_t trunc_cm_counts = 0u;  /* sum of floor(speed / 10) x dt */
	const uint32_t mm_s = 2778u;
	uint64_t exact_cm;

	rng_state = 0x1234567u;
	radiant_profile_energy_init(&tacc);
	zassert_ok(radiant_profile_energy_start(&tacc, now));
	treadmill_prov_distance_init(&tcarry);
	while (now < 12345u + 3600u * S) {
		uint32_t dt = NODE_TICK + rnd() % 983u; /* up to 30 ms late */

		now += dt;
		zassert_ok(treadmill_prov_distance_update(&tcarry, &tacc, mm_s, now));
		exact_mm_counts += (uint64_t)mm_s * dt;
		trunc_cm_counts += (uint64_t)(mm_s / 10u) * dt;
	}
	exact_cm = exact_mm_counts / (10u * S);
	zassert_true(radiant_profile_energy_joules(&tacc) <= exact_cm,
		     "credited %u cm, more than %llu", radiant_profile_energy_joules(&tacc),
		     exact_cm);
	zassert_true(radiant_profile_energy_joules(&tacc) + 1u >= exact_cm,
		     "credited %u cm, exact %llu", radiant_profile_energy_joules(&tacc), exact_cm);
	zassert_true(exact_cm - trunc_cm_counts / S > 2800u,
		     "the truncation this replaces would have lost %llu cm",
		     exact_cm - trunc_cm_counts / S);
	/* The accumulator counted every update once (its legacy pair is not
	 * read on a treadmill, but it is the same update count). */
	zassert_true(tacc.updates > 30000u);
}

/* Any speed from a standing belt to SDM's 15 996 mm/s ceiling, any interval:
 * after every update the credited distance is never ahead of the exact
 * integral and never behind it by a whole centimetre-per-second over the
 * last update (the carry bound). */
ZTEST(prov_treadmill, test_distance_bound_holds_for_any_speed_and_interval)
{
	uint64_t now = 0u;
	uint64_t exact = 0u; /* mm x counts */

	rng_state = 0xC0FFEEu;
	radiant_profile_energy_init(&tacc);
	zassert_ok(radiant_profile_energy_start(&tacc, now));
	treadmill_prov_distance_init(&tcarry);
	for (uint32_t i = 0u; i < 20000u; i++) {
		uint32_t mm_s = (i % 7u == 0u) ? 0u : rnd() % 15997u;
		uint32_t dt = 1u + rnd() % (2u * S);
		uint64_t credited;

		now += dt;
		zassert_ok(treadmill_prov_distance_update(&tcarry, &tacc, mm_s, now));
		exact += (uint64_t)mm_s * dt;
		credited = tacc.acc * 10u; /* cm/s x counts -> mm x counts */
		zassert_true(credited <= exact, "update %u: ahead", i);
		zassert_true(exact - credited < 10u * (uint64_t)dt, "update %u: behind by %llu",
			     i, exact - credited);
	}
}

/* The refusals, each changing nothing. */
ZTEST(prov_treadmill, test_distance_refusals)
{
	struct radiant_profile_energy before;

	radiant_profile_energy_init(&tacc);
	treadmill_prov_distance_init(&tcarry);
	zassert_equal(treadmill_prov_distance_update(&tcarry, &tacc, 3000u, 100u), -ENODATA,
		      "no clock start");
	zassert_equal(treadmill_prov_distance_update(NULL, &tacc, 3000u, 100u), -EINVAL);
	zassert_equal(treadmill_prov_distance_update(&tcarry, NULL, 3000u, 100u), -EINVAL);
	zassert_ok(radiant_profile_energy_start(&tacc, 1000u));
	before = tacc;
	zassert_ok(treadmill_prov_distance_update(&tcarry, &tacc, 3000u, 1000u),
		   "nothing to cover");
	zassert_equal(tacc.updates, before.updates, "a zero interval is no update");
	zassert_equal(treadmill_prov_distance_update(&tcarry, &tacc, 3000u, 999u), -ERANGE,
		      "an instant before the floor");
	zassert_equal(treadmill_prov_distance_update(&tcarry, &tacc, 3000u,
						     1000u + (uint64_t)UINT32_MAX + 1u),
		      -ERANGE, "longer than 2^32 counts");
	zassert_equal(tacc.acc, before.acc);
	zassert_equal(tacc.floor_end, before.floor_end);
	zassert_equal(tacc.updates, before.updates);
	zassert_equal(tcarry.carry, 0u);
	zassert_ok(treadmill_prov_distance_update(&tcarry, &tacc, 3000u,
						  1000u + (uint64_t)UINT32_MAX));
	zassert_equal(tacc.updates, before.updates + 1u);
}

/* ── The class 3 configuration ──────────────────────────────────────────── */

static struct radiant_profile_prov tprov;
static struct radiant_profile_prov_latched tlatched[32];
static size_t tn_latched;
static uint64_t thook_now;

static void t_on_latched(const struct radiant_profile_prov_latched *lt, void *user)
{
	ARG_UNUSED(user);
	if (tn_latched < ARRAY_SIZE(tlatched)) {
		tlatched[tn_latched] = *lt;
	}
	tn_latched++;
}

static const struct radiant_profile_prov_hooks t_hooks = {
	.latched = t_on_latched,
	.state_changed = NULL,
	.user = NULL,
};

static void t_hook(const struct radiant_profile_energy *e,
		   const struct radiant_profile_energy_update *u, void *user)
{
	ARG_UNUSED(user);
	zassert_ok(radiant_profile_prov_update(&tprov, e, u, thook_now));
}

/* 12.1.5's time and distance column, in the record a verifier decodes: kind
 * 2 for the simulator's source 10 (ruling R153), the belt gain at unity
 * (factory), right gain 0xFFFF and crank 0xFF with status 2 for both, no
 * calibration (state 0, age unavailable), dev_norm, its threshold and the
 * epoch reference at their fixed values, epoch 0 from tick 0. The same
 * column as examples.md's treadmill manifest, except its kind (that example
 * is belt measured, source 9, kind 0) and its calibration state (it declares
 * a factory calibration, method 1; this machine performs none). */
ZTEST(prov_treadmill, test_cfg_is_the_time_and_distance_column)
{
	static const uint8_t want_settings[19] = {
		0x02u, 0x10u, 0x27u, 0xFFu, 0xFFu, 0xFFu, 0x28u, 0x00u, 0xFFu, 0xFFu,
		0x80u, 0x00u, 0x80u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
	};
	static const uint8_t want_fw[8] = { 1u, 3u, 0u, 3u, 0x0Du, 0x0Cu, 0x0Bu, 0x0Au };
	struct treadmill_prov_params p = tparams();
	struct prov_glue_cfg c;
	uint8_t settings[19];
	uint8_t man[54];

	treadmill_prov_cfg(&p, &c);
	zassert_equal(c.prov.cls, 3u, "class 3, the certificate's equipment type");
	zassert_equal(c.serve_ch, 2u);
	zassert_mem_equal(c.channel_id, ((const uint8_t[]){ 0x77u, 0x07u, 0x11u, 0x05u }), 4u,
			  "the FE-C channel ID, devnum little-endian");
	zassert_equal(c.floor_t, 1u);
	zassert_equal(c.budget16, 4u);
	zassert_mem_equal(c.prov.firmware, want_fw, 8u, "variant 3 and the build id (R108)");
	zassert_mem_equal(c.prov.sibling, ((const uint8_t[]){ 0u, 0u, 0u, 0u }), 4u,
			  "FE-C only: no sibling");
	zassert_equal(c.prov.update_period, 6553u);

	radiant_profile_energy_init(&tacc);
	zassert_ok(radiant_profile_energy_start(&tacc, 0u));
	zassert_ok(radiant_profile_prov_init(&tprov, &c.prov, &tacc),
		   "a configuration a verifier accepts");
	radiant_profile_prov_settings_now(&tprov, 0u, settings);
	zassert_mem_equal(settings, want_settings, 19u);

	/* The manifest at boot (latched B(0)): class, negative vouch, source
	 * 10, firmware, tick 0, 0 cm, no sibling, that record, a zero tail. */
	zassert_ok(radiant_profile_prov_manifest(&tprov, 0u, man, NULL));
	zassert_equal(man[RADIANT_PROFILE_PROV_MAN_CLASS], 3u);
	zassert_equal(man[RADIANT_PROFILE_PROV_MAN_VOUCH], RADIANT_PROFILE_PROV_VOUCH_SIMULATED,
		      "the simulator is negative");
	zassert_equal(man[RADIANT_PROFILE_PROV_MAN_SOURCE], 10u);
	zassert_mem_equal(man + RADIANT_PROFILE_PROV_MAN_FIRMWARE, want_fw, 8u);
	zassert_mem_equal(man + RADIANT_PROFILE_PROV_MAN_SIBLING,
			  ((const uint8_t[]){ 0u, 0u, 0u, 0u }), 4u);
	zassert_mem_equal(man + RADIANT_PROFILE_PROV_MAN_SETTINGS, want_settings, 19u);
	zassert_mem_equal(man + RADIANT_PROFILE_PROV_MAN_TAIL,
			  ((const uint8_t[]){ 0u, 0u, 0u, 0u }), 4u, "the class tail is reserved");
}

/* R107 on the treadmill: the simulator's bit 0 is a floor no change clears,
 * and the source is fixed; a machine with a real belt encoder declares 9
 * and signs positive. The time and distance class keeps dev_norm
 * unavailable (12.1.5): a sample is refused. */
ZTEST(prov_treadmill, test_cfg_vouch_floor_fixed_source_and_no_dev_norm)
{
	struct treadmill_prov_params p = tparams();
	struct radiant_profile_prov_fields f;
	struct prov_glue_cfg c;

	treadmill_prov_cfg(&p, &c);
	radiant_profile_energy_init(&tacc);
	zassert_ok(radiant_profile_energy_start(&tacc, 0u));
	zassert_ok(radiant_profile_prov_init(&tprov, &c.prov, &tacc));
	f = tprov.f;
	f.vouch = 0u;
	zassert_equal(radiant_profile_prov_change(&tprov, 10u, &f, RADIANT_PROFILE_PROV_F_VOUCH),
		      -EINVAL, "the simulated floor is never cleared");
	f = tprov.f;
	f.source = RADIANT_PROFILE_PROV_SOURCE_TREADMILL_BELT;
	zassert_equal(radiant_profile_prov_change(&tprov, 10u, &f, RADIANT_PROFILE_PROV_F_SOURCE),
		      -EPERM, "the source is fixed");
	zassert_equal(radiant_profile_prov_dev_norm(&tprov, 10u, 0), -EINVAL,
		      "no dev_norm on the time and distance class");
	zassert_equal(tprov.epoch, 0u, "nothing bumped");

	p.source = RADIANT_PROFILE_PROV_SOURCE_TREADMILL_BELT;
	p.simulated = false;
	treadmill_prov_cfg(&p, &c);
	zassert_ok(radiant_profile_prov_init(&tprov, &c.prov, &tacc));
	zassert_equal(tprov.f.vouch, 0u, "a measuring machine signs positive");
	zassert_equal(tprov.vouch_floor, 0u);
	zassert_equal(tprov.f.source, 9u);
	zassert_true(tprov.source_fixed);

	/* A source outside class 3's row (12.1.4) is refused at init. */
	p.source = RADIANT_PROFILE_PROV_SOURCE_TRAINER_MODELLED;
	treadmill_prov_cfg(&p, &c);
	zassert_equal(radiant_profile_prov_init(&tprov, &c.prov, &tacc), -EINVAL);
}

/* 12.1.8 point 1 with the distance update as the measurement update: at a
 * constant 3 000 mm/s (300 cm/s, so no carry) from a clock start at 0,
 * E(B(n)) is 300 x 65536 n / 32768 = 600 n cm exactly, whatever the phase
 * of the 100 ms ticks against the 2 s boundaries, and every boundary is
 * latched by the first update covering it, before it is credited. */
ZTEST(prov_treadmill, test_the_latch_takes_centimetres_at_each_boundary)
{
	struct treadmill_prov_params p = tparams();
	struct prov_glue_cfg c;
	uint64_t now = 0u;

	treadmill_prov_cfg(&p, &c);
	radiant_profile_energy_init(&tacc);
	zassert_ok(radiant_profile_energy_start(&tacc, 0u));
	treadmill_prov_distance_init(&tcarry);
	zassert_ok(radiant_profile_prov_init(&tprov, &c.prov, &tacc));
	radiant_profile_prov_set_hooks(&tprov, &t_hooks);
	radiant_profile_energy_set_hook(&tacc, t_hook, NULL);
	tn_latched = 0u;
	rng_state = 0xBEEFu;
	while (now < 20u * TICK + 100u) {
		now += NODE_TICK + rnd() % 400u;
		thook_now = now;
		zassert_ok(treadmill_prov_distance_update(&tcarry, &tacc, 3000u, now));
	}
	radiant_profile_energy_set_hook(&tacc, NULL, NULL);
	zassert_true(tn_latched >= 20u, "%u boundaries", (unsigned int)tn_latched);
	for (size_t i = 0u; i < 20u; i++) {
		zassert_equal(tlatched[i].tick, i + 1u);
		zassert_equal(tlatched[i].energy, 600u * (i + 1u), "E(B(%u)) = %u cm",
			      (unsigned int)(i + 1u), tlatched[i].energy);
		zassert_equal(tlatched[i].rule, RADIANT_PROFILE_PROV_RULE_UPDATE);
		zassert_equal(tlatched[i].settings[RADIANT_PROFILE_PROV_SET_KIND], 2u,
			      "source 10 latches kind 2 (R153)");
	}
}

/* Ruling R151: the legacy page 16 distance and the signed distance come
 * from the same measured update. apps/treadmill's node tick reads the device
 * clock once, credits the accumulator over (last, now] and hands the state
 * the same interval in milliseconds of that clock (node_clock_ms(), absolute
 * and so telescoping). Driven the same way here, through the real
 * treadmill_state.c, over a run of jittered ticks and speed steps: the
 * state's distance_mm / 10 tracks the accumulator's centimetres, within
 * 2 cm plus what a speed step can move across a millisecond boundary
 * (|dv| x 1 ms per step). */
ZTEST(prov_treadmill, test_legacy_distance_tracks_the_signed_one)
{
	static struct treadmill_state st;
	uint64_t now = 777u;
	uint64_t ms_prev = (now * 1000u) / S;
	uint64_t bound_um = 20000u; /* 2 cm */
	uint32_t prev_speed = 0u;

	rng_state = 0x5151u;
	treadmill_state_init(&st);
	radiant_profile_energy_init(&tacc);
	zassert_ok(radiant_profile_energy_start(&tacc, now));
	treadmill_prov_distance_init(&tcarry);
	for (uint32_t i = 0u; i < 36000u; i++) {
		uint64_t ms;
		int64_t diff_um;

		if (i % 300u == 0u) {
			treadmill_state_set_speed(&st, rnd() % 6000u);
			bound_um += (uint64_t)((st.belt_speed_mm_s > prev_speed)
						       ? st.belt_speed_mm_s - prev_speed
						       : prev_speed - st.belt_speed_mm_s);
			prev_speed = st.belt_speed_mm_s;
		}
		now += NODE_TICK + rnd() % 983u;
		ms = (now * 1000u) / S;
		/* The node tick's order: the accumulator, then the state. */
		zassert_ok(treadmill_prov_distance_update(&tcarry, &tacc, st.belt_speed_mm_s,
							  now));
		treadmill_state_tick(&st, (uint32_t)(ms - ms_prev));
		ms_prev = ms;
		diff_um = (int64_t)st.distance_mm * 1000 -
			  (int64_t)radiant_profile_energy_joules(&tacc) * 10000;
		if (diff_um < 0) {
			diff_um = -diff_um;
		}
		zassert_true((uint64_t)diff_um <= bound_um,
			     "tick %u: page 16 distance %llu mm, signed %u cm", i,
			     (unsigned long long)st.distance_mm, radiant_profile_energy_joules(&tacc));
	}
	zassert_true(st.distance_mm > 100000u, "a run worth comparing");
}

/* Ruling R153 (R104 by analogy): the reported-speed kind follows the
 * source and is fixed at boot. Source 10 (modelled from the motor command)
 * signs kind 2, the setpoint reported in place of a measurement, whether or
 * not the build is the simulator; source 9 (belt measured) signs kind 0. */
ZTEST(prov_treadmill, test_kind_2_for_a_motor_modelled_source)
{
	struct treadmill_prov_params p = tparams();
	struct prov_glue_cfg c;
	uint8_t settings[19];

	p.simulated = false;
	treadmill_prov_cfg(&p, &c);
	zassert_equal(c.prov.fields.source, 10u);
	zassert_equal(c.prov.fields.reported_kind, 2u);
	radiant_profile_energy_init(&tacc);
	zassert_ok(radiant_profile_energy_start(&tacc, 0u));
	zassert_ok(radiant_profile_prov_init(&tprov, &c.prov, &tacc));
	radiant_profile_prov_settings_now(&tprov, 0u, settings);
	zassert_equal(settings[RADIANT_PROFILE_PROV_SET_KIND], 2u);
}

ZTEST(prov_treadmill, test_kind_0_for_a_belt_measured_source)
{
	struct treadmill_prov_params p = tparams();
	struct prov_glue_cfg c;
	uint8_t settings[19];

	p.source = RADIANT_PROFILE_PROV_SOURCE_TREADMILL_BELT;
	treadmill_prov_cfg(&p, &c);
	zassert_equal(c.prov.fields.source, 9u);
	zassert_equal(c.prov.fields.reported_kind, 0u);
	radiant_profile_energy_init(&tacc);
	zassert_ok(radiant_profile_energy_start(&tacc, 0u));
	zassert_ok(radiant_profile_prov_init(&tprov, &c.prov, &tacc));
	radiant_profile_prov_settings_now(&tprov, 0u, settings);
	zassert_equal(settings[RADIANT_PROFILE_PROV_SET_KIND], 0u);
}

ZTEST_SUITE(prov_treadmill, NULL, NULL, NULL, NULL, NULL);

/* ── apps/common/prov_glue.c on a treadmill FE-C master ────────────────── */

#if defined(RADIANT_TESTS_HAVE_PROV_GLUE) && !defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)

#include <radiant/radiant_ant.h>
#include <radiant/radiant_node_nvm.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_sec_prov_session.h>
#include <radiant/radiant_sec_provenance.h>

#include "fake_nvm.h"
#include "fake_prov_crypto.h"
#include "node_clock.h"
#include "prov_test_util.h"

extern uint32_t fake_ant_lock_takes;

#define T_FEC_CH 2u
#define T_DEVNUM 0x0777u
/* The belt at a whole 300 cm/s, so E(x) = 300 (x - start) / 32768 exactly. */
#define T_MM_S   3000u
#define T_CM_S   300u

static uint8_t t_cert[120];
static struct radiant_profile_energy tdist;
static struct treadmill_prov_distance tdcarry;
static uint64_t t_start;
static struct radiant_profile_fec_tx tfec;
static struct radiant_profile_fec_tx tfec_ref;
static uint32_t t_msg;  /* messages of tfec since its init */
static uint8_t tpages[1500][8];

static void tm_fec_init(struct radiant_profile_fec_tx *tx)
{
	struct radiant_profile_fec_tx_cfg cfg;
	struct radiant_profile_fec_treadmill t;

	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 255u;
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 13u;
	cfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TREADMILL;
	cfg.caps.capabilities = RADIANT_PROFILE_FEC_CAP_SIMULATION;
	cfg.metabolic = true;
	zassert_ok(radiant_profile_fec_tx_init(tx, &cfg));
	memset(&t, 0, sizeof(t));
	t.cadence_strides_min = 80u;
	t.cadence_valid = true;
	t.capabilities = RADIANT_PROFILE_FEC_TREADMILL_CAP_NEG_VERTICAL |
			 RADIANT_PROFILE_FEC_TREADMILL_CAP_POS_VERTICAL;
	radiant_profile_fec_tx_set_treadmill(tx, &t);
}

static uint32_t slot_of(uint32_t i)
{
	return i % RADIANT_PROFILE_FEC_TX_GROUP_SLOTS;
}

static bool common_group_at(uint32_t i)
{
	return ((i / RADIANT_PROFILE_FEC_TX_GROUP_SLOTS) % RADIANT_PROFILE_FEC_TX_COMMON_GROUP) ==
	       (RADIANT_PROFILE_FEC_TX_COMMON_GROUP - 1u);
}

static bool available_slot3_at(uint32_t i)
{
	return slot_of(i) == 3u && !common_group_at(i);
}

static bool is_prov(const uint8_t p[8])
{
	return p[0] == 0xF5u || p[0] == 0xF6u;
}

/* One FE-C message, as apps/treadmill's load_fec_page() takes it: latch
 * point 2, the prefetch, next(), the write (accepted) and its result. F1 is
 * asserted on every message. */
static void tm_step(uint8_t out[8])
{
	uint8_t body[8];

	prov_glue_transmit();
	prov_glue_prefetch();
	zassert_not_equal(radiant_profile_fec_tx_next(&tfec, body), RADIANT_PROFILE_SLOT_IDLE);
	radiant_profile_fec_tx_result(&tfec, true);
	if (is_prov(body)) {
		zassert_true(available_slot3_at(t_msg), "F1: provenance at message %u (slot %u%s)",
			     t_msg, slot_of(t_msg), common_group_at(t_msg) ? ", common" : "");
	}
	if (out != NULL) {
		memcpy(out, body, 8u);
	}
	t_msg++;
}

/* The belt for `ms`, a node tick every 100 ms, with latch point 2 at a
 * transmit every 250 ms as the FE-C channel would. */
static void tm_run_ms(uint32_t ms)
{
	for (uint32_t t = 0u; t < ms;) {
		uint32_t step = MIN(100u, ms - t);

		k_sleep(K_MSEC(step));
		zassert_ok(treadmill_prov_distance_update(&tdcarry, &tdist, T_MM_S,
							  node_clock_now()));
		if (t % 250u < 100u) {
			prov_glue_transmit();
		}
		t += step;
	}
}

/* E(x) in cm for the constant belt, computed here. */
static uint32_t tm_e(uint64_t x)
{
	return (uint32_t)(((uint64_t)T_CM_S * (x - t_start)) / S);
}

static void tm_request(uint8_t op, uint8_t tid, uint8_t count, const uint8_t *payload)
{
	uint8_t fr[8];

	for (uint8_t i = 0u; i < count; i++) {
		pt_frame(fr, i, count, op, tid, payload + 5u * i);
		zassert_true(prov_glue_intercept(T_FEC_CH, fr, 8u), "the intercept takes 0xF6");
	}
}

static void tm_node_before(void *f)
{
	struct treadmill_prov_params p = tparams();
	struct prov_glue_cfg c;
	uint8_t pub[33];

	ARG_UNUSED(f);
	fake_prov_crypto_reset();
	fake_nvm_wipe();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_ok(radiant_node_provenance_pubkey(pub));
	/* A treadmill certificate: FE-C only (permitted bit 1), equipment 3. */
	pt_cert(t_cert, pub, 0x02u, RADIANT_PROFILE_PROV_CLASS_TREADMILL);
	zassert_ok(radiant_node_provenance_cert_replace(t_cert));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_ACTIVE);

	radiant_profile_energy_init(&tdist);
	treadmill_prov_distance_init(&tdcarry);
	t_start = node_clock_now();
	zassert_ok(radiant_profile_energy_start(&tdist, t_start));
	p.devnum = T_DEVNUM;
	p.serve_ch = T_FEC_CH;
	treadmill_prov_cfg(&p, &c);
	zassert_ok(prov_glue_init(&c, &tdist));
	zassert_ok(prov_glue_serve());
	tm_fec_init(&tfec);
	t_msg = 0u;
	zassert_ok(radiant_profile_fec_tx_set_ext(&tfec, &prov_glue_fec_ext));
	/* A clean status and signature window (12.3.10). */
	k_sleep(K_SECONDS(31));
}

static void tm_node_after(void *f)
{
	ARG_UNUSED(f);
	(void)radiant_profile_fec_tx_set_ext(&tfec, NULL);
	prov_glue_unserve();
	radiant_profile_energy_set_hook(&tdist, NULL, NULL);
}

/* The serving channel is FE-C and only FE-C: a 0x11 channel ID under a
 * certificate that permits 0x11 alone. A provenance frame is taken there;
 * an ordinary control page (page 51) and a frame on another channel are
 * not (12.3.9). */
ZTEST(prov_treadmill_node, test_the_intercept_takes_provenance_frames_on_fec_only)
{
	static const uint8_t zero5[5];
	static const uint8_t page51[8] = { 0x33u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x20u, 0x4Eu, 0xFFu };
	uint8_t fr[8];

	zassert_true(prov_glue_serving());
	zassert_false(prov_glue_intercept(T_FEC_CH, page51, 8u), "page 51 goes to page 71");
	pt_frame(fr, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, zero5);
	zassert_false(prov_glue_intercept(T_FEC_CH + 1u, fr, 8u), "another channel");
	zassert_true(prov_glue_intercept(T_FEC_CH, fr, 8u));
}

/* 12.3.13, 12.3.11 F1: the probe answered with the certificate in
 * available slots 3 of the treadmill's FE-C groups only; pages 16, 19, 17
 * and 18 and the common group keep their slots. */
ZTEST(prov_treadmill_node, test_certificate_in_available_slots3)
{
	static const uint8_t zero5[5];
	struct pt_obj o;

	tm_request(RADIANT_SEC_PROV_OP_GET_CERT, 1u, 1u, zero5);
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CERT);
	for (uint32_t i = 0u; i < 600u; i++) {
		uint8_t *p = tpages[i];

		tm_step(p);
		(void)pt_obj_feed(&o, p);
		if (!is_prov(p)) {
			switch (slot_of(i)) {
			case 0u:
			case 1u:
				if (!common_group_at(i)) {
					zassert_equal(p[0], 0x10u, "message %u", i);
				}
				break;
			case 2u:
				if (!common_group_at(i)) {
					zassert_equal(p[0], 0x13u, "page 19 at message %u", i);
				}
				break;
			default:
				break;
			}
		}
	}
	zassert_true(pt_obj_done(&o), "the whole certificate in 600 messages");
	zassert_mem_equal(o.b, t_cert, 120u);
}

/* 12.1.6 and 12.1.8 point 3 through the glue: a class 3 statement on FE-C
 * carries the last latched tick and the belt distance at it in centimetres
 * (300 cm/s from the clock start, computed here), the simulator's negative
 * vouch, source 10, variant 3, no sibling and the time and distance
 * column. */
ZTEST(prov_treadmill_node, test_statement_carries_centimetres)
{
	static const uint8_t nonce[16] = { 9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6 };
	struct radiant_profile_prov snap;
	uint8_t pl[20] = { 0 };
	struct pt_obj o;
	uint32_t tick, cm;

	tm_run_ms(5000u);
	memcpy(pl + 4, nonce, sizeof(nonce));
	tm_request(RADIANT_SEC_PROV_OP_GET_STATEMENT, 2u, 4u, pl);
	tm_run_ms(600u); /* the signing wait (min(U, 1 s)) and the signature */
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < 1000u && !pt_obj_done(&o); i++) {
		tm_step(tpages[0]);
		(void)pt_obj_feed(&o, tpages[0]);
	}
	zassert_true(pt_obj_done(&o), "the statement on FE-C");
	zassert_equal(o.len, RADIANT_SEC_PROV_OBJ_PLAIN_BYTES);
	zassert_equal(o.b[0], 3u, "class 3");
	zassert_equal(o.b[1], RADIANT_PROFILE_PROV_VOUCH_SIMULATED);
	zassert_equal(o.b[2], RADIANT_PROFILE_PROV_SOURCE_TREADMILL_MOTOR);
	zassert_equal(o.b[11 + 3], RADIANT_PROFILE_PROV_VARIANT_TREADMILL);
	tick = o.b[19] | (o.b[20] << 8) | (o.b[21] << 16) | ((uint32_t)o.b[22] << 24);
	cm = o.b[23] | (o.b[24] << 8) | (o.b[25] << 16) | ((uint32_t)o.b[26] << 24);
	zassert_true(tick >= 1u);
	zassert_equal(cm, tm_e((uint64_t)tick * TICK), "E(B(%u)) = %u cm, not %u", tick, cm,
		      tm_e((uint64_t)tick * TICK));
	zassert_true(cm > 0u);
	zassert_mem_equal(o.b + 27, ((const uint8_t[]){ 0u, 0u, 0u, 0u }), 4u, "no sibling");
	zassert_equal(o.b[31 + RADIANT_PROFILE_PROV_SET_KIND], 2u, "source 10 signs kind 2 (R153)");
	zassert_equal(o.b[31 + RADIANT_PROFILE_PROV_SET_RGAIN], 0xFFu);
	zassert_equal(o.b[31 + RADIANT_PROFILE_PROV_SET_CRANK], 0xFFu);
	zassert_equal(o.b[31 + RADIANT_PROFILE_PROV_SET_DEV_NORM], 0x80u);
	zassert_equal(o.b[31 + RADIANT_PROFILE_PROV_SET_THRESHOLD], 0u);
	zassert_equal(o.b[31 + RADIANT_PROFILE_PROV_SET_EPOCH_REF], 0x80u);
	zassert_true(prov_glue_snapshot(&snap));
	/* The last tick latched before signing: the belt kept running after
	 * it, so at most one more boundary has been latched since. */
	zassert_true(tick <= snap.last.tick && snap.last.tick - tick <= 1u,
		     "statement tick %u, last latched %u", tick, snap.last.tick);
}

/* No cost to ordinary users (the goal gate): ACTIVE, the client attached,
 * no verifier, the belt running - the treadmill's FE-C carries exactly what
 * the same master with no client carries, and no lock is taken. */
ZTEST(prov_treadmill_node, test_idle_identical_and_lockless)
{
	static uint8_t ref[8];
	uint32_t takes;

	/* Both masters from message 0: before() sent nothing on tfec. */
	zassert_equal(t_msg, 0u);
	tm_fec_init(&tfec_ref);
	k_sleep(K_SECONDS(2));
	takes = fake_ant_lock_takes;
	for (uint32_t i = 0u; i < 1300u; i++) {
		if (i % 5u == 0u) {
			zassert_ok(treadmill_prov_distance_update(&tdcarry, &tdist, T_MM_S,
								  node_clock_now() + i * 820u));
		}
		tm_step(tpages[0]);
		(void)radiant_profile_fec_tx_next(&tfec_ref, ref);
		radiant_profile_fec_tx_result(&tfec_ref, true);
		zassert_mem_equal(tpages[0], ref, 8u, "message %u differs from no client",
				  (unsigned int)i);
		zassert_false(is_prov(tpages[0]));
	}
	zassert_equal(fake_ant_lock_takes, takes, "no lock taken with no verifier");
}

/* 12.3.11 through the real core, as the treadmill runs it under Zwift: a
 * page 51 answered every 1.3 s while the verifier fetches the certificate
 * and a statement. Page 71 never waits more than 14 messages (19 across a
 * common group, F4); provenance pages only in available slots 3 (F1); while
 * provenance has a page, never three available slots 3 in a row without one
 * (F5); and both objects complete. */
ZTEST(prov_treadmill_node, test_fairness_under_zwift_rate_commands)
{
	static const uint8_t zero5[5];
	static const uint8_t echo4[4] = { 0xFFu, 0xFFu, 0x20u, 0x4Eu };
	static const uint8_t nonce[16] = { 1 };
	uint8_t pl[20] = { 0 };
	struct pt_obj cert, stmt;
	bool w_pending = false;
	uint32_t w_since = 0u, w_max = 0u, w_max_common = 0u, w_eps = 0u;
	uint32_t next_cmd_ms = 0u, cmds = 0u;
	uint32_t run_without = 0u, max_run_without = 0u;
	bool requested_stmt = false;

	tm_run_ms(3000u);
	pt_obj_init(&cert, RADIANT_SEC_PROV_KIND_CERT);
	pt_obj_init(&stmt, RADIANT_SEC_PROV_KIND_STATEMENT);
	tm_request(RADIANT_SEC_PROV_OP_GET_CERT, 1u, 1u, zero5);
	for (uint32_t i = 0u; i < 1500u; i++) {
		uint32_t msg = t_msg;
		bool pending;
		uint8_t *p = tpages[i];

		if (i * 250u >= next_cmd_ms) {
			radiant_profile_fec_tx_command_answered(
				&tfec, RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE, (uint8_t)cmds,
				RADIANT_PROFILE_FEC_CMD_STATUS_PASS, echo4);
			if (!w_pending) {
				w_pending = true;
				w_since = msg;
			}
			cmds++;
			next_cmd_ms += 1300u;
		}
		if (i % 2u == 0u) {
			/* The node tick and the clock, roughly in step. */
			k_sleep(K_MSEC(250));
			zassert_ok(treadmill_prov_distance_update(&tdcarry, &tdist, T_MM_S,
								  node_clock_now()));
		}
		if (!requested_stmt && pt_obj_done(&cert)) {
			memcpy(pl + 4, nonce, sizeof(nonce));
			tm_request(RADIANT_SEC_PROV_OP_GET_STATEMENT, 2u, 4u, pl);
			requested_stmt = true;
		}
		pending = radiant_node_provenance_tx_pending();
		tm_step(p);
		(void)pt_obj_feed(&cert, p);
		(void)pt_obj_feed(&stmt, p);
		if (p[0] == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS && w_pending) {
			uint32_t waited = msg - w_since;
			bool across = false;

			for (uint32_t m = w_since; m < msg; m++) {
				across = across || common_group_at(m);
			}
			w_pending = false;
			w_eps++;
			if (across) {
				w_max_common = MAX(w_max_common, waited);
			} else {
				w_max = MAX(w_max, waited);
			}
		}
		if (available_slot3_at(msg) && pending) {
			if (is_prov(p)) {
				run_without = 0u;
			} else {
				run_without++;
				max_run_without = MAX(max_run_without, run_without);
			}
		}
	}
	zassert_true(cmds > 250u, "%u commands", cmds);
	zassert_true(w_eps > 100u, "%u page 71 episodes", w_eps);
	zassert_true(w_max <= RADIANT_PROFILE_FEC_TX_EXT_MAX_WAIT_71, "F4: page 71 waited %u",
		     w_max);
	zassert_true(w_max_common <= RADIANT_PROFILE_FEC_TX_EXT_MAX_WAIT_71_COMMON,
		     "F4: page 71 waited %u across a common group", w_max_common);
	zassert_true(max_run_without <= 2u, "F5: %u available slots 3 in a row without provenance",
		     max_run_without);
	zassert_true(pt_obj_done(&cert), "the certificate under commands");
	zassert_mem_equal(cert.b, t_cert, 120u);
	zassert_true(pt_obj_done(&stmt), "the statement under commands");
	zassert_equal(stmt.b[0], 3u);
	TC_PRINT("treadmill zwift: %u commands, %u page 71, worst wait %u (%u across a common "
		 "group), worst run without provenance %u\n",
		 cmds, w_eps, w_max, w_max_common, max_run_without);
}

/* ── A session on FE-C (package 7a's layer, through the glue) ──────────── */

struct tm_ctl_arg {
	uint8_t sub_op;
	uint32_t counter;
	uint8_t tag[16];
	int rc;
};

static void tm_ctl_mac_fn(void *arg)
{
	struct tm_ctl_arg *a = arg;

	a->rc = radiant_sec_prov_mac_control(radiant_sec_prov_slot_k_v2d(0u), a->sub_op, 0u, 0u,
					     a->counter, a->tag);
}

static void tm_ctl(uint8_t sub_op, uint32_t counter, uint8_t tid)
{
	struct tm_ctl_arg a = { .sub_op = sub_op, .counter = counter };
	uint8_t pl[5];

	(void)radiant_ant_provenance_locked(tm_ctl_mac_fn, &a);
	zassert_ok(a.rc);
	pl[0] = (uint8_t)((sub_op << 5) | (counter & 7u));
	memcpy(pl + 1, a.tag, 4u);
	tm_request(RADIANT_SEC_PROV_OP_SESSION_CTL, tid, 1u, pl);
}

/* 12.1.8, 12.1.10, 12.1.11, 12.3.7 on the treadmill's FE-C: the opening
 * statement through available slots 3, then checkpoints whose accumulator
 * is the belt distance at a latched boundary in centimetres (low 16 bits,
 * computed here from 300 cm/s), then a close latched at acceptance on the
 * one clock: its tick is bits 7..31 of the acceptance device time, its
 * accumulator E at that instant in centimetres, and the final page carries
 * the same low 16 bits. Every provenance page in an available slot 3. */
ZTEST(prov_treadmill_node, test_a_session_on_fec_carries_centimetres)
{
	struct radiant_profile_prov snap;
	struct pt_obj o;
	uint8_t pl[80];
	uint32_t ckpts = 0u, ckpt_run = 0u, tick, dt, accm, final_v = 0u;
	bool have_final = false;

	tm_run_ms(3000u);
	for (uint32_t i = 0u; i < 64u; i++) {
		pl[i] = (uint8_t)(0x51u + i);
	}
	pl[64] = 1u; /* T = 4 s, the FE-C floor (provisional) */
	memset(pl + 65, 0xA7, 15u);
	tm_request(RADIANT_SEC_PROV_OP_OPEN_SESSION, 1u, 16u, pl);
	tm_run_ms(1500u);
	zassert_true(prov_glue_snapshot(&snap));
	zassert_true(snap.sessions_open, "latch point 2 from the signing");
	for (uint32_t i = 0u; i < 1500u && radiant_sec_prov_slot_state(0u) !=
					       RADIANT_SEC_PROV_SLOT_OPEN; i++) {
		tm_step(NULL);
	}
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN,
		      "the opening statement out through slot 3");

	/* 80 s of belt with one keepalive (the idle timeout is 300 s), FE-C
	 * stepping at 4 Hz, and
	 * the certificate fetched from 10 s in: a transfer beside the
	 * session's checkpoints (12.3.8: an owed page gets at least one
	 * provenance slot in three, so never three checkpoints in a row while
	 * the transfer is pending). The certificate ranks below the session's
	 * own echoes and notices (12.3.8, R146), so it takes most of a minute
	 * here. */
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CERT);
	for (uint32_t s = 0u; s < 80u; s++) {
		if (s == 7u) {
			tm_ctl(0u, 1u, 2u);
		}
		if (s == 10u) {
			static const uint8_t zero5[5];

			tm_request(RADIANT_SEC_PROV_OP_GET_CERT, 12u, 1u, zero5);
		}
		for (uint32_t q = 0u; q < 4u; q++) {
			uint8_t *p = tpages[s * 4u + q];

			tm_run_ms(250u);
			tm_step(p);
			if (is_prov(p)) {
				bool ckpt = p[0] == 0xF5u && (p[1] & 0x80u) == 0u;

				ckpt_run = (ckpt && s >= 10u && !pt_obj_done(&o)) ? ckpt_run + 1u
										  : 0u;
				zassert_true(ckpt_run < 3u, "three checkpoints in a row");
				(void)pt_obj_feed(&o, p);
			}
			if (p[0] == 0xF5u && (p[1] & 0x80u) == 0u && (p[1] & 0x40u) == 0u) {
				uint16_t acc16 = (uint16_t)(p[2] | (p[3] << 8));
				bool found = false;

				/* Some latched boundary's E(B(n)) in cm, between the
				 * clock start and now. */
				for (uint64_t n = t_start / TICK + 1u;
				     n * TICK <= node_clock_now() && !found; n++) {
					found = (uint16_t)tm_e(n * TICK) == acc16;
				}
				zassert_true(found, "checkpoint accumulator %u is no E(B(n)) in cm",
					     acc16);
				ckpts++;
			}
		}
	}
	zassert_true(ckpts >= 10u, "%u checkpoints in 80 s at T = 4 s", ckpts);
	zassert_true(pt_obj_done(&o), "the certificate beside the session");
	zassert_mem_equal(o.b, t_cert, 120u);

	tm_ctl(1u, 2u, 13u); /* close */
	zassert_true(prov_glue_snapshot(&snap));
	zassert_false(snap.sessions_open, "a held close is not a session");
	k_sleep(K_MSEC(50));
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 0u; i < 1500u; i++) {
		uint8_t *p = tpages[i];
		uint32_t v;

		tm_step(p);
		(void)pt_obj_feed(&o, p);
		v = ((p[1] & 0x0Fu) << 16) | p[2] | (p[3] << 8);
		if (p[0] == 0xF5u && (p[1] & 0xF0u) == 0xB0u) {
			final_v = v; /* type 3, slot 0 */
			have_final = true;
		}
	}
	zassert_true(pt_obj_done(&o), "the signed close");
	zassert_true(have_final, "the close's final page");
	zassert_equal(o.b[0], 3u, "class 3 in the close's manifest");
	/* 12.1.11's close tail for the time and distance class: slot 0, its
	 * dev_norm range never available (low and high -128, the unavailable
	 * flag set: the class fixes dev_norm at -128), and vouch since open the
	 * simulator's floor alone. */
	zassert_equal(o.b[54], 0u, "session byte: slot 0, reserved bits clear");
	zassert_equal(o.b[59], 0x80u, "lowest dev_norm since open: never available");
	zassert_equal(o.b[60], 0x80u, "highest dev_norm since open: never available");
	zassert_equal(o.b[61], 0x01u, "flags: dev_norm unavailable since open");
	zassert_equal(o.b[62], RADIANT_PROFILE_PROV_VOUCH_SIMULATED, "vouch since open");
	tick = o.b[19] | (o.b[20] << 8) | (o.b[21] << 16) | ((uint32_t)o.b[22] << 24);
	accm = o.b[23] | (o.b[24] << 8) | (o.b[25] << 16) | ((uint32_t)o.b[26] << 24);
	dt = o.b[55] | (o.b[56] << 8) | (o.b[57] << 16) | ((uint32_t)o.b[58] << 24);
	zassert_equal(tick & 0x01FFFFFFu, dt >> 7, "one clock: tick = device time >> 7");
	zassert_equal(final_v & 0xFFFFu, accm & 0xFFFFu, "the final page carries the same cm");
	/* E at the acceptance instant from the updates processed so far: at
	 * most the exact belt distance at that instant, and no further behind
	 * it than one node tick of belt. */
	zassert_true(accm <= tm_e(((uint64_t)dt << 9) + 511u), "close %u cm ahead of E", accm);
	zassert_true(accm + T_CM_S / 5u + 1u >= tm_e((uint64_t)dt << 9),
		     "close %u cm behind E %u", accm, tm_e((uint64_t)dt << 9));
}

ZTEST_SUITE(prov_treadmill_node, NULL, NULL, tm_node_before, tm_node_after, NULL);

#endif /* RADIANT_TESTS_HAVE_PROV_GLUE && !CONFIG_RADIANT_SEC_PROVENANCE_PSA */

#endif /* CONFIG_RADIANT_SEC_PROVENANCE && RADIANT_TESTS_HAVE_TREADMILL_PROV */
