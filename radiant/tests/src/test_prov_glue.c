/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_prov_glue.c - device provenance's measurement side and application
 * glue (provenance package 6b):
 *
 *   prov_glue_set1   the frozen vector set 1's latch.json and energy.json
 *                    replayed through radiant_profile_provenance.c (via the
 *                    energy accumulator's latch hook, exactly as the power
 *                    nodes drive it): every latched boundary (tick, E(B(n)),
 *                    the instant and rule that took it, vouch, the 19-byte
 *                    settings record) and every statement manifest equal the
 *                    vectors', which tools/ant_provenance_model.py generated.
 *   prov_glue        the rules the vectors do not pin: malformed changes
 *                    refused, one epoch bump per tick boundary, the close's
 *                    latch and the tick/device-time relation, R72's "since
 *                    open" fold, the fault that refuses to sign, the
 *                    manifest layout, the treadmill's fixed fields.
 *   prov_glue_node   apps/common/prov_glue.c against the node port and the
 *                    fake crypto backend: the certificate and a statement on
 *                    air through the Bicycle Power capped seam and the FE-C
 *                    slot-3 seam, and "compiled in, no verifier": the channel
 *                    byte-identical to no client, no lock taken; a session
 *                    through the glue (package 7a): latch point 2's input
 *                    follows the session, the close's tick, device time and
 *                    energy on the one clock.
 *
 * Provenance: docs/radiant-provenance-spec.md 12.1.4, 12.1.5, 12.1.8, 12.1.11,
 * 12.3.5, 12.3.11, 12.3.12; tools/vectors/provenance/set1/README.md (the C
 * harness notes). The expected values come from the frozen vectors (through
 * tools/gen_prov_glue_vectors.py, data only) or from the spec text, never
 * from the code under test.
 *
 * Built with CONFIG_RADIANT_SEC_PROVENANCE (radiant.unit.provenance and
 * radiant.unit.provenance_psa); the node suite needs the fake crypto backend
 * and runs in radiant.unit.provenance only.
 */

#include <zephyr/ztest.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_provenance.h>
#include <radiant/radiant_sec_provenance.h>

#include "prov_glue_vectors.h"

/* ── The replay harness ─────────────────────────────────────────────────── */

static struct radiant_profile_prov prov;
static struct radiant_profile_energy acc;
static uint64_t hook_now;

#define GOT_MAX 64u
static struct radiant_profile_prov_latched got[GOT_MAX];
static size_t n_got;
static size_t n_state_changes;

/* Energy cases: the case being replayed and its answers. */
static const struct pgv_energy_case *ecase;
static bool     answered[16];
static uint32_t answer_j[16];
static size_t   bounds_seen;
static bool     bounds_ok;

static void on_latched(const struct radiant_profile_prov_latched *lt, void *user)
{
	ARG_UNUSED(user);
	if (ecase != NULL) {
		/* Every boundary the updates cover, E(B(n)) exact (point 1). */
		if (lt->tick != bounds_seen + 1u || bounds_seen >= ecase->n_bounds ||
		    lt->energy != ecase->bounds[bounds_seen] ||
		    lt->rule != RADIANT_PROFILE_PROV_RULE_UPDATE) {
			bounds_ok = false;
		}
		bounds_seen++;
		return;
	}
	if (n_got < GOT_MAX) {
		got[n_got] = *lt;
	}
	n_got++;
}

static void on_state(uint64_t at, uint8_t vouch, int8_t dev_norm, void *user)
{
	ARG_UNUSED(at);
	ARG_UNUSED(vouch);
	ARG_UNUSED(dev_norm);
	ARG_UNUSED(user);
	n_state_changes++;
}

static const struct radiant_profile_prov_hooks test_hooks = {
	.latched = on_latched,
	.state_changed = on_state,
	.user = NULL,
};

/* The power nodes' hook, minus the lock: latch point 1 at `hook_now`, and
 * for an energy case every E(x) query the update covers, answered from the
 * update in hand exactly as the latch computes E(B(n)). */
static void test_hook(const struct radiant_profile_energy *e,
		      const struct radiant_profile_energy_update *u, void *user)
{
	ARG_UNUSED(user);
	zassert_ok(radiant_profile_prov_update(&prov, e, u, hook_now));
	if (ecase == NULL) {
		return;
	}
	for (size_t i = 0u; i < ecase->n_queries; i++) {
		if (!answered[i] && ecase->queries[i].x <= u->end) {
			zassert_ok(radiant_profile_prov_energy_at(&prov, e, u, ecase->queries[i].x,
								  &answer_j[i]));
			answered[i] = true;
		}
	}
}

static void start(const struct radiant_profile_prov_cfg *cfg, uint64_t clock_start)
{
	radiant_profile_energy_init(&acc);
	zassert_ok(radiant_profile_energy_start(&acc, clock_start));
	zassert_ok(radiant_profile_prov_init(&prov, cfg, &acc));
	radiant_profile_prov_set_hooks(&prov, &test_hooks);
	radiant_profile_energy_set_hook(&acc, test_hook, NULL);
	n_got = 0u;
	n_state_changes = 0u;
}

static void update(uint64_t end, uint32_t dt, uint16_t w, uint64_t at)
{
	struct radiant_profile_energy_update u = { .end = end, .dt = dt, .power_w = w };

	hook_now = at;
	zassert_ok(radiant_profile_energy_update(&acc, &u));
}

static void check_latched(const char *name, size_t i, const struct pgv_latched *want,
			  const struct radiant_profile_prov_latched *have)
{
	zassert_equal(have->tick, want->tick, "%s latch %u: tick", name, (unsigned int)i);
	zassert_equal(have->energy, want->energy, "%s latch %u (tick %u): energy %u, want %u",
		      name, (unsigned int)i, want->tick, have->energy, want->energy);
	zassert_equal((uint32_t)have->at, want->at, "%s latch %u (tick %u): at %u, want %u",
		      name, (unsigned int)i, want->tick, (uint32_t)have->at, want->at);
	zassert_equal(have->rule, want->rule, "%s latch %u (tick %u): rule %u, want %u", name,
		      (unsigned int)i, want->tick, have->rule, want->rule);
	zassert_equal(have->vouch, want->vouch, "%s latch %u: vouch", name, (unsigned int)i);
	zassert_mem_equal(have->settings, want->settings, sizeof(want->settings),
			  "%s latch %u (tick %u): settings record", name, (unsigned int)i,
			  want->tick);
}

static void check_statement(const struct pgv_scenario *sc, size_t k, const uint8_t man[54])
{
	zassert_true(k < sc->n_stmts, "%s: more statements than the vector", sc->name);
	zassert_mem_equal(man, sc->stmts[k], 54u, "%s statement %u: manifest", sc->name,
			  (unsigned int)k);
}

static void replay(const struct pgv_scenario *sc)
{
	uint8_t  man[54];
	uint64_t wait = 0u;
	bool     pending = false;
	size_t   k = 0u;
	int      rc;

	ecase = NULL;
	start(&sc->cfg, 0u);
	check_latched(sc->name, 0u, &sc->latched[0], radiant_profile_prov_last(&prov));

	for (size_t i = 0u; i < sc->n_events; i++) {
		const struct pgv_event *ev = &sc->events[i];
		bool retry = false;

		/* The signing wait's deadline runs before anything at or after
		 * it (the model's advance()). */
		if (pending && ev->at >= wait) {
			rc = radiant_profile_prov_manifest(&prov, wait, man, NULL);
			zassert_ok(rc, "%s: the signing wait's deadline did not sign", sc->name);
			check_statement(sc, k++, man);
			pending = false;
		}
		hook_now = ev->at;
		switch (ev->op) {
		case PGV_UPDATE:
			update(ev->end, ev->dt, (uint16_t)ev->value, ev->at);
			retry = true;
			break;
		case PGV_TRANSMIT:
			radiant_profile_prov_transmit(&prov, ev->at);
			retry = true;
			break;
		case PGV_SESSIONS:
			radiant_profile_prov_set_sessions_open(&prov, ev->value != 0);
			break;
		case PGV_CHANGE:
			zassert_true(radiant_profile_prov_change(&prov, ev->at, &ev->f, ev->mask) >= 0,
				     "%s: change at %u refused", sc->name, ev->at);
			retry = true;
			break;
		case PGV_CALIBRATE:
			zassert_ok(radiant_profile_prov_calibrate(&prov, ev->at, (uint8_t)ev->value,
								  ev->over_air != 0u));
			retry = true;
			break;
		case PGV_DEV_NORM:
			zassert_ok(radiant_profile_prov_dev_norm(&prov, ev->at, (int8_t)ev->value));
			retry = true;
			break;
		case PGV_STATEMENT:
			zassert_false(pending, "%s: two statements waiting", sc->name);
			rc = radiant_profile_prov_manifest(&prov, ev->at, man, &wait);
			if (rc == 0) {
				check_statement(sc, k++, man);
			} else {
				zassert_equal(rc, -EAGAIN, "%s: manifest %d", sc->name, rc);
				zassert_true(wait > ev->at);
				pending = true;
			}
			break;
		default: /* PGV_ADVANCE */
			break;
		}
		if (pending && retry) {
			/* A statement waiting on point 3 signs as soon as its
			 * boundary is latched, by whatever latched it. */
			rc = radiant_profile_prov_manifest(&prov, ev->at, man, &wait);
			if (rc == 0) {
				check_statement(sc, k++, man);
				pending = false;
			} else {
				zassert_equal(rc, -EAGAIN);
			}
		}
	}
	zassert_false(pending, "%s: a statement still waiting at the end", sc->name);
	zassert_equal(k, sc->n_stmts, "%s: %u statements, want %u", sc->name, (unsigned int)k,
		      (unsigned int)sc->n_stmts);
	zassert_equal(n_got + 1u, sc->n_latched, "%s: %u latches, want %u", sc->name,
		      (unsigned int)(n_got + 1u), (unsigned int)sc->n_latched);
	for (size_t i = 0u; i < n_got && i < GOT_MAX; i++) {
		check_latched(sc->name, i + 1u, &sc->latched[i + 1u], &got[i]);
	}
	radiant_profile_energy_set_hook(&acc, NULL, NULL);
}

ZTEST(prov_glue_set1, test_latch_vectors)
{
	zassert_equal(ARRAY_SIZE(pgv_scenarios), 6u, "latch.json holds six scenarios");
	for (size_t i = 0u; i < ARRAY_SIZE(pgv_scenarios); i++) {
		replay(&pgv_scenarios[i]);
	}
}

/* Each energy case through the accumulator and the latch hook: every
 * query, every boundary's E(B(n)) and the exact raw total. */
ZTEST(prov_glue_set1, test_energy_vectors)
{
	static const struct radiant_profile_prov_cfg cfg = {
		.cls = RADIANT_PROFILE_PROV_CLASS_TRAINER,
		.fields = { .left_gain = 10000u, .right_gain = 0xFFFFu, .crank_length = 0xFFu,
			    .field_status = 0x28u, .source = 1u },
		.dev_norm = -128, .cal_age_boot = 0xFFFFu, .update_period = 32768u,
	};

	zassert_equal(ARRAY_SIZE(pgv_energy), 5u, "energy.json holds five cases");
	for (size_t c = 0u; c < ARRAY_SIZE(pgv_energy); c++) {
		const struct pgv_energy_case *ec = &pgv_energy[c];
		uint64_t end = 0u;

		zassert_true(ec->n_queries <= ARRAY_SIZE(answered));
		memset(answered, 0, sizeof(answered));
		bounds_seen = 0u;
		bounds_ok = true;
		ecase = ec;
		start(&cfg, 0u);
		for (size_t s = 0u; s < ec->n_segments; s++) {
			end += ec->segments[s].gap;
			for (uint32_t n = 0u; n < ec->segments[s].count; n++) {
				end += ec->segments[s].dt;
				update(end, ec->segments[s].dt, (uint16_t)ec->segments[s].value, end);
			}
		}
		for (size_t q = 0u; q < ec->n_queries; q++) {
			if (!answered[q]) {
				/* After the last update: the mirror's E(x). */
				zassert_ok(radiant_profile_prov_energy_at(&prov, NULL, NULL,
									  ec->queries[q].x,
									  &answer_j[q]));
			}
			zassert_equal(answer_j[q], ec->queries[q].joules, "%s: E(%u) = %u, want %u",
				      ec->name, ec->queries[q].x, answer_j[q], ec->queries[q].joules);
		}
		zassert_true(bounds_ok, "%s: a boundary latched the wrong E(B(n))", ec->name);
		zassert_equal(bounds_seen, ec->n_bounds, "%s: %u boundaries latched, want %u",
			      ec->name, (unsigned int)bounds_seen, (unsigned int)ec->n_bounds);
		zassert_equal(acc.acc, ec->raw_total, "%s: raw total", ec->name);
		zassert_equal(prov.mirror.acc, ec->raw_total, "%s: the mirror's raw total",
			      ec->name);
		radiant_profile_energy_set_hook(&acc, NULL, NULL);
		ecase = NULL;
	}
}

ZTEST_SUITE(prov_glue_set1, NULL, NULL, NULL, NULL, NULL);

/* ── The rules the vectors leave open ───────────────────────────────────── */

#define TICK 65536u
#define S    32768u

/* A trainer: unity left gain, nothing else, dev_norm 0 with threshold 8,
 * U = 8192 (the simulators' 250 ms). */
static const struct radiant_profile_prov_cfg base_cfg = {
	.cls = RADIANT_PROFILE_PROV_CLASS_TRAINER,
	.fields = {
		.left_gain = RADIANT_PROFILE_PROV_GAIN_UNITY,
		.right_gain = RADIANT_PROFILE_PROV_GAIN_UNAVAILABLE,
		.crank_length = RADIANT_PROFILE_PROV_CRANK_UNAVAILABLE,
		.field_status = RADIANT_PROFILE_PROV_STATUS(0u, 2u, 2u),
		.dev_norm_threshold = 8u,
		.vouch = RADIANT_PROFILE_PROV_VOUCH_SIMULATED,
		.source = RADIANT_PROFILE_PROV_SOURCE_TRAINER_MODELLED,
	},
	.dev_norm = 0,
	.cal_age_boot = RADIANT_PROFILE_PROV_CAL_AGE_NONE,
	.update_period = 8192u,
	.firmware = { 1u, 3u, 0u, 1u, 0u, 0u, 0u, 0u },
	.sibling = { 0x34u, 0x12u, 0x11u, 0x05u },
};

static void glue_unit_before(void *f)
{
	ARG_UNUSED(f);
	ecase = NULL;
	start(&base_cfg, 0u);
}

static void glue_unit_after(void *f)
{
	ARG_UNUSED(f);
	radiant_profile_energy_set_hook(&acc, NULL, NULL);
}

/* Updates of `w` W every U from `from` to `to` (covered intervals). */
static void ride(uint64_t from, uint64_t to, uint16_t w)
{
	for (uint64_t t = from + 8192u; t <= to; t += 8192u) {
		update(t, 8192u, w, t);
	}
}

ZTEST(prov_glue, test_ble_tick_latches_energy_every_second)
{
	struct radiant_profile_prov_cfg cfg = base_cfg;
	uint8_t manifest[RADIANT_PROFILE_PROV_MANIFEST_BYTES];
	uint32_t device_time, energy;
	const uint64_t close_at = 2u * S + 8192u;

	cfg.one_second_ticks = true;
	zassert_equal(radiant_profile_prov_manifest(NULL, close_at, manifest, NULL), -EINVAL);
	zassert_equal(radiant_profile_prov_close(NULL, close_at, manifest, &device_time, &energy),
		      -EINVAL);
	start(&cfg, 0u);
	ride(0u, close_at, 200u);
	zassert_equal(n_got, 2u);
	zassert_equal(got[0].tick, 1u);
	zassert_equal(got[0].energy, 200u);
	zassert_equal(got[1].tick, 2u);
	zassert_equal(got[1].energy, 400u);
	zassert_ok(radiant_profile_prov_close(&prov, close_at, manifest, &device_time, &energy));
	zassert_mem_equal(&manifest[RADIANT_SEC_PROV_MAN_TICK],
			  ((uint8_t[]){2u, 0u, 0u, 0u}), 4u);
	zassert_equal(device_time >> 6, 2u);
	zassert_equal(energy, 450u);
}

/* 12.1.4, 12.1.5: a value a verifier would reject as malformed is refused,
 * and the refusal latches nothing and changes nothing. */
ZTEST(prov_glue, test_malformed_changes_refused)
{
	struct radiant_profile_prov_fields f;
	static const struct {
		uint32_t mask;
		uint8_t  field;
		uint16_t value;
	} bad[] = {
		{ RADIANT_PROFILE_PROV_F_VOUCH, 0, 0x21u },    /* reserved vouch bit 5 */
		{ RADIANT_PROFILE_PROV_F_SOURCE, 1, 5u },      /* a pedal on a trainer */
		{ RADIANT_PROFILE_PROV_F_UPSTREAM, 2, 1u },    /* relayed bits, not relayed */
		{ RADIANT_PROFILE_PROV_F_KIND, 3, 3u },        /* reserved kind */
		{ RADIANT_PROFILE_PROV_F_CRANK, 4, 0xFEu },    /* auto-crank request */
		{ RADIANT_PROFILE_PROV_F_STATUS, 5, 0x2Bu },   /* status value 3 */
		{ RADIANT_PROFILE_PROV_F_STATUS, 5, 0x68u },   /* field 3 not zero */
		{ RADIANT_PROFILE_PROV_F_LGAIN, 6, 0xFFFFu },  /* sentinel, status 0 */
		{ RADIANT_PROFILE_PROV_F_CAL_METH, 7, 5u },    /* reserved method */
		{ RADIANT_PROFILE_PROV_F_AZ_ON, 8, 2u },       /* not a bit */
	};

	ride(0u, TICK + 100u, 200u);
	for (size_t i = 0u; i < ARRAY_SIZE(bad); i++) {
		size_t   latches = n_got;
		uint16_t epoch = prov.epoch;

		memset(&f, 0, sizeof(f));
		f.vouch = f.source = f.upstream = f.reported_kind = (uint8_t)bad[i].value;
		f.crank_length = f.field_status = f.cal_method = f.auto_zero_on = (uint8_t)bad[i].value;
		f.left_gain = bad[i].value;
		zassert_equal(radiant_profile_prov_change(&prov, 3u * TICK + 5u, &f, bad[i].mask),
			      -EINVAL, "case %u", (unsigned int)i);
		zassert_equal(n_got, latches, "case %u latched", (unsigned int)i);
		zassert_equal(prov.epoch, epoch, "case %u bumped", (unsigned int)i);
		zassert_equal(prov.f.source, base_cfg.fields.source);
		zassert_equal(prov.f.left_gain, base_cfg.fields.left_gain);
	}
	/* A change that changes nothing does nothing. */
	f = prov.f;
	zassert_equal(radiant_profile_prov_change(&prov, 3u * TICK + 5u, &f,
						  RADIANT_PROFILE_PROV_F_ALL), 0);
	zassert_equal(prov.epoch, 0u);
	zassert_equal(prov.next_n, 2u, "nothing latched past B(1)");
}

/* 12.1.8: at most one bump per tick boundary - every change between two
 * boundaries is one bump with one first affected tick. */
ZTEST(prov_glue, test_one_bump_per_boundary)
{
	struct radiant_profile_prov_fields f;

	ride(0u, 5u * TICK, 200u);
	memset(&f, 0, sizeof(f));
	f.reported_kind = 1u;
	zassert_equal(radiant_profile_prov_change(&prov, 5u * TICK + 100u, &f,
						  RADIANT_PROFILE_PROV_F_KIND), 1);
	zassert_equal(prov.epoch, 1u);
	zassert_equal(prov.first_affected, 6u);
	f.reported_kind = 2u;
	zassert_equal(radiant_profile_prov_change(&prov, 5u * TICK + S, &f,
						  RADIANT_PROFILE_PROV_F_KIND), 1);
	zassert_ok(radiant_profile_prov_dev_norm(&prov, 5u * TICK + S + 1u, 40));
	zassert_equal(prov.epoch, 1u, "three changes in one interval: one bump");
	zassert_equal(prov.epoch_ref, 40, "the reference is the last change's");
	f.reported_kind = 0u;
	zassert_equal(radiant_profile_prov_change(&prov, 6u * TICK + 10u, &f,
						  RADIANT_PROFILE_PROV_F_KIND), 1);
	zassert_equal(prov.epoch, 2u);
	zassert_equal(prov.first_affected, 7u);
	/* The change crossed B(6) with no update: latched first, by point 4,
	 * with the energy so far, and with the state before the change. */
	zassert_equal(prov.last.tick, 6u);
	zassert_equal(prov.last.rule, RADIANT_PROFILE_PROV_RULE_SETTINGS);
	zassert_equal(prov.last.settings[RADIANT_PROFILE_PROV_SET_KIND], 2u);
	zassert_equal(prov.last.energy, (5u * TICK * 200u) / S);
}

/* Ruling R77 (12.1.8 epoch rule 2): a calibration request within 10 s of the
 * last calibration the device performed performs none - no latch, no
 * setting, no bump - so a nearby radio bumps the epoch through calibration
 * at most once per 10 s. A performed one records the over-the-air bit and
 * restarts the age in ticks (12.1.4, 12.1.5). */
ZTEST(prov_glue, test_calibration_repeat_window)
{
	uint8_t r[19];
	size_t  latches;

	ride(0u, 5u * TICK, 200u);
	zassert_ok(radiant_profile_prov_calibrate(&prov, 5u * TICK + 100u,
						  RADIANT_PROFILE_PROV_CAL_MANUAL, true));
	zassert_equal(prov.epoch, 1u);
	zassert_equal(prov.first_affected, 6u);
	radiant_profile_prov_settings_now(&prov, 8u * TICK, r);
	zassert_equal(r[RADIANT_PROFILE_PROV_SET_CAL_STATE],
		      (RADIANT_PROFILE_PROV_CAL_MANUAL << 2) | 0x20u, "manual zero, over the air");
	zassert_equal(r[RADIANT_PROFILE_PROV_SET_CAL_AGE], 3u, "ticks since the calibration");
	zassert_equal(r[RADIANT_PROFILE_PROV_SET_CAL_AGE + 1], 0u);

	/* A request a second, and one 9.99 s, later - the second after two
	 * boundaries crossed with no update: nothing at all happens. */
	latches = n_got;
	zassert_equal(radiant_profile_prov_calibrate(&prov, 5u * TICK + 100u + S,
						     RADIANT_PROFILE_PROV_CAL_MANUAL, true),
		      -EALREADY);
	zassert_equal(radiant_profile_prov_calibrate(&prov, 5u * TICK + 100u + 10u * S - 1u,
						     RADIANT_PROFILE_PROV_CAL_SPINDOWN, false),
		      -EALREADY);
	zassert_equal(prov.epoch, 1u, "no bump inside the window");
	zassert_equal(n_got, latches, "no latch inside the window");
	zassert_equal(prov.f.cal_method, RADIANT_PROFILE_PROV_CAL_MANUAL, "no setting changed");
	zassert_equal(prov.f.cal_over_air, 1u);
	radiant_profile_prov_settings_now(&prov, 8u * TICK, r);
	zassert_equal(r[RADIANT_PROFILE_PROV_SET_CAL_AGE], 3u, "the age runs from the first");

	/* Exactly 10 s after the last performed: a new calibration. */
	zassert_ok(radiant_profile_prov_calibrate(&prov, 5u * TICK + 100u + 10u * S,
						  RADIANT_PROFILE_PROV_CAL_SPINDOWN, false));
	zassert_equal(prov.epoch, 2u);
	radiant_profile_prov_settings_now(&prov, 5u * TICK + 100u + 10u * S, r);
	zassert_equal(r[RADIANT_PROFILE_PROV_SET_CAL_STATE], RADIANT_PROFILE_PROV_CAL_SPINDOWN << 2,
		      "a local calibration clears bit 5");
	zassert_equal(r[RADIANT_PROFILE_PROV_SET_CAL_AGE], 0u);
	/* A request stream at one a second for a minute: six bumps at most. */
	for (uint32_t s = 1u; s <= 60u; s++) {
		(void)radiant_profile_prov_calibrate(&prov, 5u * TICK + 100u + (10u + s) * S,
						     RADIANT_PROFILE_PROV_CAL_MANUAL, true);
	}
	zassert_equal(prov.epoch, 8u, "one bump per 10 s");
	zassert_equal(radiant_profile_prov_calibrate(&prov, 100u * TICK, 5u, false), -EINVAL);
}

/* The power meter's mode switch (G1): a settings change with no field
 * change still latches first and bumps. */
ZTEST(prov_glue, test_settings_event_bumps)
{
	ride(0u, 2u * TICK, 100u);
	radiant_profile_prov_settings_event(&prov, 3u * TICK + 9u);
	zassert_equal(prov.last.tick, 3u, "B(3) latched first (point 4)");
	zassert_equal(prov.last.rule, RADIANT_PROFILE_PROV_RULE_SETTINGS);
	zassert_equal(prov.last.energy, (2u * TICK * 100u) / S, "the energy so far: B(3) uncovered");
	zassert_equal(prov.epoch, 1u);
	zassert_equal(prov.first_affected, 4u);
	zassert_equal(n_state_changes, 1u);
}

/* Latch point 2 does nothing while no session is open; with one, it latches
 * at the first transmit at or after B(n) + U, with the energy so far. */
ZTEST(prov_glue, test_transmit_needs_a_session)
{
	ride(0u, TICK - 1000u, 300u);
	radiant_profile_prov_transmit(&prov, TICK + 9000u);
	zassert_equal(prov.next_n, 1u, "no session: nothing latched");
	radiant_profile_prov_set_sessions_open(&prov, true);
	radiant_profile_prov_transmit(&prov, TICK + 8000u);
	zassert_equal(prov.next_n, 1u, "before B(1) + U");
	radiant_profile_prov_transmit(&prov, TICK + 8192u);
	zassert_equal(prov.next_n, 2u);
	zassert_equal(prov.last.rule, RADIANT_PROFILE_PROV_RULE_TRANSMIT);
	zassert_equal(prov.last.energy, ((uint64_t)(TICK - 1000u - ((TICK - 1000u) % 8192u)) *
					 300u) / S);
}

/* 12.1.8 point 3 never waits as long as the next boundary: min(U, 1 s). */
ZTEST(prov_glue, test_sign_wait_bound)
{
	static struct radiant_profile_prov_cfg slow;
	uint8_t  man[54];
	uint64_t until = 0u;

	slow = base_cfg;
	slow.update_period = 2u * S; /* an event-driven meter's U, 2 s */
	start(&slow, 0u);
	update(TICK - 10u, (uint32_t)(TICK - 10u), 100u, TICK - 10u);
	zassert_equal(radiant_profile_prov_manifest(&prov, TICK + 5u, man, &until), -EAGAIN);
	zassert_equal(until, TICK + S, "min(2 s, 1 s) after B(1)");
	zassert_ok(radiant_profile_prov_manifest(&prov, TICK + S, man, NULL));
	zassert_equal(prov.last.rule, RADIANT_PROFILE_PROV_RULE_SIGN);
	zassert_equal(man[RADIANT_PROFILE_PROV_MAN_TICK], 1u);
}

/* 12.1.5: the manifest's layout, field by field, from the spec's table. */
ZTEST(prov_glue, test_manifest_layout)
{
	uint8_t man[54];
	uint32_t e;

	ride(0u, 3u * TICK, 250u);
	zassert_ok(radiant_profile_prov_manifest(&prov, 3u * TICK + 4u, man, NULL));
	e = (3u * TICK * 250u) / S;
	zassert_equal(man[0], RADIANT_PROFILE_PROV_CLASS_TRAINER);
	zassert_equal(man[1], RADIANT_PROFILE_PROV_VOUCH_SIMULATED);
	zassert_equal(man[2], RADIANT_PROFILE_PROV_SOURCE_TRAINER_MODELLED);
	for (int i = 3; i <= 10; i++) {
		zassert_equal(man[i], 0u, "the counters are the core's");
	}
	zassert_mem_equal(man + 11, base_cfg.firmware, 8u);
	zassert_equal(man[19] | (man[20] << 8) | (man[21] << 16) | ((uint32_t)man[22] << 24), 3u);
	zassert_equal(man[23] | (man[24] << 8) | (man[25] << 16) | ((uint32_t)man[26] << 24), e);
	zassert_mem_equal(man + 27, base_cfg.sibling, 4u);
	zassert_mem_equal(man + 31, prov.last.settings, 19u);
	zassert_equal(man[31 + 6], 0x28u, "status: left factory, right and crank unavailable");
	zassert_equal(man[31 + 3] | (man[31 + 4] << 8), 0xFFFFu);
	zassert_equal(man[31 + 5], 0xFFu);
	zassert_equal(man[31 + 8] | (man[31 + 9] << 8), 0xFFFFu, "no calibration: unavailable");
	for (int i = 50; i < 54; i++) {
		zassert_equal(man[i], 0u, "the class tail is reserved");
	}
}

/* 12.1.8 "Close" and 12.1.11: no wait; tick = C64 >> 7 at acceptance and
 * E(acceptance) from the updates so far; the state in effect, so the first
 * affected tick can be the tick plus one; and bits 7..31 of the device time
 * equal the low 25 bits of the tick, across the 32-bit wrap of device time. */
ZTEST(prov_glue, test_close_latch)
{
	struct radiant_profile_prov_fields f;
	uint8_t  man[54];
	uint32_t dtime;
	uint32_t a;
	uint32_t tick;
	/* Just past the device-time wrap: C64 = 2^32 + 300. */
	const uint64_t base = ((uint64_t)1u << 41) - 5u * TICK;

	start(&base_cfg, base);
	/* White box: as if every boundary before the clock start had been
	 * latched, so the first update does not walk 2^25 of them. */
	prov.next_n = base >> 16;
	ride(base, base + 6u * TICK + 100u, 200u);
	memset(&f, 0, sizeof(f));
	f.reported_kind = 1u;
	zassert_equal(radiant_profile_prov_change(&prov, base + 6u * TICK + 8200u, &f,
						  RADIANT_PROFILE_PROV_F_KIND), 1);
	zassert_ok(radiant_profile_prov_close(&prov, base + 6u * TICK + 9000u, man, &dtime, &a));
	tick = man[19] | (man[20] << 8) | (man[21] << 16) | ((uint32_t)man[22] << 24);
	zassert_equal(tick, (uint32_t)((base + 6u * TICK + 9000u) >> 16));
	zassert_equal(dtime >> 7, tick & 0x1FFFFFFu, "device time bits 7..31 = tick bits 0..24");
	zassert_true(dtime < 0x1000u, "the device time wrapped");
	zassert_equal(a, (6u * TICK * 200u) / S, "E(acceptance), the updates so far");
	zassert_equal(man[31], 1u, "the kind in effect at acceptance");
	zassert_equal(man[31 + 15] | (man[31 + 16] << 8) | (man[31 + 17] << 16) |
		      ((uint32_t)man[31 + 18] << 24), tick + 1u,
		      "a change after the last boundary: first affected = tick + 1");
}

/* R72 (12.1.11): "since open" runs from the opening manifest's tick, and
 * includes a vouch bit set and cleared again between B(n) and the latch of
 * B(n)... and the exact dev_norm range with its unavailable flag. */
ZTEST(prov_glue, test_since_open_fold)
{
	struct radiant_profile_prov_fields f;
	struct radiant_profile_prov_hist h;
	uint8_t man[54];

	ride(0u, TICK - 100u, 150u);
	/* B(1) crossed, not yet latched: a non-bumping sample latches nothing
	 * and is kept (it is at or after B(1)). */
	zassert_ok(radiant_profile_prov_dev_norm(&prov, TICK + 10u, 5));
	zassert_equal(prov.next_n, 1u);
	/* A vouch bit set (latching B(1) first, point 4) and cleared again. */
	memset(&f, 0, sizeof(f));
	f.vouch = RADIANT_PROFILE_PROV_VOUCH_SIMULATED | RADIANT_PROFILE_PROV_VOUCH_FAULT;
	zassert_equal(radiant_profile_prov_change(&prov, TICK + 20u, &f,
						  RADIANT_PROFILE_PROV_F_VOUCH), 1);
	zassert_equal(prov.last.tick, 1u);
	zassert_equal(prov.last.vouch, RADIANT_PROFILE_PROV_VOUCH_SIMULATED,
		      "latched before the change");
	f.vouch = RADIANT_PROFILE_PROV_VOUCH_SIMULATED;
	zassert_equal(radiant_profile_prov_change(&prov, TICK + 30u, &f,
						  RADIANT_PROFILE_PROV_F_VOUCH), 1);
	zassert_ok(radiant_profile_prov_dev_norm(&prov, TICK + 40u, -3));
	/* A statement at tick 1: its manifest says vouch 1, but since its
	 * tick a fault bit came and went. */
	zassert_ok(radiant_profile_prov_manifest(&prov, TICK + 50u, man, NULL));
	zassert_equal(man[1], RADIANT_PROFILE_PROV_VOUCH_SIMULATED);
	zassert_true(radiant_profile_prov_statement_hist(&prov, &h));
	zassert_equal(h.vouch, RADIANT_PROFILE_PROV_VOUCH_SIMULATED |
			       RADIANT_PROFILE_PROV_VOUCH_FAULT);
	zassert_equal(h.dn_low, -3);
	zassert_equal(h.dn_high, 5);
	zassert_false(h.dn_unavailable);
	/* Later changes keep folding in until the next statement; the latch
	 * of B(2) drops the tick-1 changes from the latch fold only. */
	zassert_ok(radiant_profile_prov_dev_norm(&prov, TICK + 60u, -128));
	ride(TICK - 100u - ((TICK - 100u) % 8192u), 2u * TICK + 8192u, 150u);
	zassert_equal(prov.last.tick, 2u);
	zassert_true(radiant_profile_prov_statement_hist(&prov, &h));
	zassert_true(h.dn_unavailable);
	zassert_equal(h.vouch & RADIANT_PROFILE_PROV_VOUCH_FAULT, RADIANT_PROFILE_PROV_VOUCH_FAULT);
	radiant_profile_prov_latch_hist(&prov, &h);
	zassert_equal(h.vouch, RADIANT_PROFILE_PROV_VOUCH_SIMULATED,
		      "the fault bit was before B(2)");
	zassert_equal(h.dn_low, -128, "no available value since B(2)");
	zassert_true(h.dn_unavailable, "the state now is unavailable");
}

/* E(B(n)) refused at point 1 faults the glue: nothing is latched, and from
 * then on nothing is signed or latched (fail closed). */
ZTEST(prov_glue, test_refused_energy_never_signed)
{
	struct radiant_profile_energy e;
	struct radiant_profile_energy_update u = { .end = TICK + 300u, .dt = 100u, .power_w = 9u };
	uint8_t man[54];
	uint32_t dtime;
	uint32_t a;
	size_t latches = n_got;

	/* An accumulator that has forgotten the interval B(1) lies in. */
	radiant_profile_energy_init(&e);
	e.acc = 1000u;
	e.last_start = TICK + 100u;
	e.last_end = TICK + 200u;
	e.last_power_w = 10u;
	e.floor_end = TICK + 200u;
	e.started = true;
	zassert_equal(radiant_profile_prov_update(&prov, &e, &u, TICK + 300u), -EIO);
	zassert_true(prov.fault);
	zassert_equal(n_got, latches);
	zassert_equal(radiant_profile_prov_manifest(&prov, TICK + 400u, man, NULL), -EIO);
	zassert_equal(radiant_profile_prov_close(&prov, TICK + 400u, man, &dtime, &a), -EIO);
	zassert_equal(n_got, latches);
}

/* A device whose energy clock started after a boundary (a slow boot) reads
 * 0 there: E(B(n)) before the first credited update is 0, not a fault. */
ZTEST(prov_glue, test_late_clock_start)
{
	start(&base_cfg, 3u * TICK + 5u);
	update(3u * TICK + 5u + 8192u, 8192u, 100u, 3u * TICK + 5u + 8192u);
	zassert_false(prov.fault);
	zassert_equal(prov.next_n, 4u);
	zassert_equal(prov.last.tick, 3u);
	zassert_equal(prov.last.energy, 0u);
}

/* 12.1.4/12.1.5: the time and distance class's fixed column, and a source
 * outside the class's row, are refused at init; a treadmill's dev_norm stays
 * unavailable. */
ZTEST(prov_glue, test_class_rules)
{
	static struct radiant_profile_prov_cfg c;

	c = base_cfg;
	c.fields.source = RADIANT_PROFILE_PROV_SOURCE_CRANK_SINGLE;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL, "crank on a trainer");
	c = base_cfg;
	c.cls = RADIANT_PROFILE_PROV_CLASS_POWER_METER;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL, "modelled on a meter");
	c.fields.source = RADIANT_PROFILE_PROV_SOURCE_CRANK_SINGLE;
	zassert_ok(radiant_profile_prov_init(&prov, &c, &acc));
	c.cls = 4u;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL, "class 4 reserved");
	c = base_cfg;
	c.update_period = 0u;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL);
	c.update_period = 2u * S + 1u;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL, "U at most 2 s");
	c = base_cfg;
	/* A boot-time age is a count of boots (bit 15 set) or unavailable:
	 * ticks (bit 15 clear) exist only for a calibration in this boot, and
	 * 0x7FFF is reserved either way. */
	c.cal_age_boot = 0x0005u;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL, "ticks at boot");
	c.cal_age_boot = 0x7FFFu;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL, "0x7FFF reserved");
	c.cal_age_boot = 0x8000u | 0x7FFEu;
	zassert_ok(radiant_profile_prov_init(&prov, &c, &acc), "saturated boots");
	c = base_cfg;
	c.fields.source = RADIANT_PROFILE_PROV_SOURCE_RELAYED;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL, "relayed, upstream 0");
	c.fields.upstream = 2u;
	zassert_ok(radiant_profile_prov_init(&prov, &c, &acc));

	/* The time and distance class: right gain, crank, dev_norm, threshold
	 * and reference fixed (12.1.5's last column). */
	c = base_cfg;
	c.cls = RADIANT_PROFILE_PROV_CLASS_TREADMILL;
	c.fields.source = 9u;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL,
		      "dev_norm 0 and threshold 8 on a treadmill");
	c.dev_norm = RADIANT_PROFILE_PROV_DEV_NORM_NONE;
	c.fields.dev_norm_threshold = 0u;
	zassert_ok(radiant_profile_prov_init(&prov, &c, &acc));
	zassert_equal(radiant_profile_prov_dev_norm(&prov, 10u, 3), -EINVAL);
	zassert_ok(radiant_profile_prov_dev_norm(&prov, 10u, RADIANT_PROFILE_PROV_DEV_NORM_NONE));
	start(&base_cfg, 0u); /* leave the instance as before() made it */
}

/* dev_norm beyond the manufacturer's limit sets vouch bit 2 (rule 1) and
 * leaves it alone while unavailable (R55); -64 to +64 is a step of 128. */
ZTEST(prov_glue, test_dev_norm_vouch_bit)
{
	zassert_ok(radiant_profile_prov_dev_norm(&prov, 100u, 65));
	zassert_equal(prov.f.vouch & RADIANT_PROFILE_PROV_VOUCH_DEV_NORM,
		      RADIANT_PROFILE_PROV_VOUCH_DEV_NORM);
	zassert_ok(radiant_profile_prov_dev_norm(&prov, TICK + 100u,
						 RADIANT_PROFILE_PROV_DEV_NORM_NONE));
	zassert_equal(prov.f.vouch & RADIANT_PROFILE_PROV_VOUCH_DEV_NORM,
		      RADIANT_PROFILE_PROV_VOUCH_DEV_NORM, "unchanged while unavailable");
	zassert_ok(radiant_profile_prov_dev_norm(&prov, 2u * TICK + 100u, -64));
	zassert_equal(prov.f.vouch & RADIANT_PROFILE_PROV_VOUCH_DEV_NORM, 0u);
	zassert_equal(prov.epoch, 3u, "each of the three bumped");
	zassert_ok(radiant_profile_prov_dev_norm(&prov, 3u * TICK + 100u, 64));
	zassert_equal(prov.epoch, 4u, "-64 to +64 moves 128");
	zassert_ok(radiant_profile_prov_dev_norm(&prov, 4u * TICK + 100u, 57));
	zassert_equal(prov.epoch, 4u, "7 inside the threshold of 8");
	zassert_equal(prov.dev_norm, 57);
	zassert_equal(prov.epoch_ref, 64);
}

/* Ruling R107: a simulator's vouch floor (bit 0) survives every change, and
 * its fixed source never moves - the shell's `prov set vouch 0` and
 * `prov set source 1` could otherwise make it sign positive, "measured"
 * statements. */
ZTEST(prov_glue, test_vouch_floor_and_fixed_source)
{
	static struct radiant_profile_prov_cfg c;
	struct radiant_profile_prov_fields f;

	c = base_cfg;
	c.vouch_floor = RADIANT_PROFILE_PROV_VOUCH_SIMULATED;
	c.source_fixed = true;
	start(&c, 0u);
	memset(&f, 0, sizeof(f));
	f.vouch = 0u;
	zassert_equal(radiant_profile_prov_change(&prov, 100u, &f, RADIANT_PROFILE_PROV_F_VOUCH),
		      -EINVAL, "the floor cannot be cleared");
	f.vouch = RADIANT_PROFILE_PROV_VOUCH_FAULT;
	zassert_equal(radiant_profile_prov_change(&prov, 100u, &f, RADIANT_PROFILE_PROV_F_VOUCH),
		      -EINVAL, "nor replaced by another bit");
	f.vouch = RADIANT_PROFILE_PROV_VOUCH_SIMULATED | RADIANT_PROFILE_PROV_VOUCH_FAULT;
	zassert_equal(radiant_profile_prov_change(&prov, 100u, &f, RADIANT_PROFILE_PROV_F_VOUCH),
		      1, "bits above the floor still come and go");
	zassert_equal(prov.f.vouch & RADIANT_PROFILE_PROV_VOUCH_SIMULATED,
		      RADIANT_PROFILE_PROV_VOUCH_SIMULATED);
	f.source = RADIANT_PROFILE_PROV_SOURCE_TRAINER_MEASURED;
	zassert_equal(radiant_profile_prov_change(&prov, 200u, &f, RADIANT_PROFILE_PROV_F_SOURCE),
		      -EPERM, "a fixed source never moves");
	f.upstream = 1u;
	zassert_equal(radiant_profile_prov_change(&prov, 200u, &f,
						  RADIANT_PROFILE_PROV_F_UPSTREAM), -EPERM);
	zassert_equal(prov.f.source, RADIANT_PROFILE_PROV_SOURCE_TRAINER_MODELLED);
	zassert_equal(prov.epoch, 1u, "only the accepted change bumped");
	/* A boot state that does not carry its own floor is refused. */
	c.fields.vouch = 0u;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL);
	c.fields.vouch = 0x21u;
	c.vouch_floor = 0x21u;
	zassert_equal(radiant_profile_prov_init(&prov, &c, &acc), -EINVAL, "a reserved floor bit");
	start(&base_cfg, 0u);
}

/* RADIANT_PROFILE_PROV_LATCH_WALK: a 12 h gap (21 600 boundaries) costs at
 * most 8 latches at each latch point, and the last one is still exact. */
ZTEST(prov_glue, test_long_gap_walk_is_bounded)
{
	const uint64_t gap = 12u * 3600u * S;
	uint8_t man[54];

	ride(0u, TICK, 100u);
	zassert_equal(n_got, 1u);
	/* Point 1: one update ending 12 h later (a coast, then one stroke). */
	update(TICK + gap, 8192u, 300u, TICK + gap);
	zassert_true(n_got - 1u <= RADIANT_PROFILE_PROV_LATCH_WALK, "%u latches",
		     (unsigned int)(n_got - 1u));
	zassert_equal(prov.last.tick, (uint32_t)((TICK + gap) >> 16));
	zassert_equal(prov.last.energy, (TICK * 100u) / S + (8192u * 300u) / S,
		      "the last boundary's E(B(n)) is exact");
	zassert_equal(prov.next_n, ((TICK + gap) >> 16) + 1u);

	/* Point 3: a statement 12 h after that, no update. */
	n_got = 0u;
	zassert_ok(radiant_profile_prov_manifest(&prov, TICK + 2u * gap + S, man, NULL));
	zassert_true(n_got <= RADIANT_PROFILE_PROV_LATCH_WALK + 1u, "%u latches",
		     (unsigned int)n_got);

	/* Point 2, with a session open: 12 h of no updates, one transmit. */
	n_got = 0u;
	radiant_profile_prov_set_sessions_open(&prov, true);
	radiant_profile_prov_transmit(&prov, TICK + 3u * gap);
	zassert_true(n_got >= 1u && n_got <= RADIANT_PROFILE_PROV_LATCH_WALK, "%u latches",
		     (unsigned int)n_got);
	zassert_equal(prov.last.rule, RADIANT_PROFILE_PROV_RULE_TRANSMIT);

	/* Point 4: a settings event 12 h later. */
	n_got = 0u;
	radiant_profile_prov_settings_event(&prov, TICK + 4u * gap);
	zassert_true(n_got >= 1u && n_got <= RADIANT_PROFILE_PROV_LATCH_WALK);
	zassert_equal(prov.last.tick, (uint32_t)((TICK + 4u * gap) >> 16));
	/* The kept walk holds a tick divisible by 8, so every T code's
	 * checkpoint tick is among the latches. */
	zassert_false(prov.fault);
}

/* Ruling R109: the dev_norm in effect at a boundary is folded before a
 * non-bumping sample overwrites it. */
ZTEST(prov_glue, test_value_at_boundary_folded)
{
	struct radiant_profile_prov_hist h;

	zassert_ok(radiant_profile_prov_dev_norm(&prov, 100u, 5));
	ride(0u, TICK + 8192u, 100u);
	zassert_equal(prov.last.tick, 1u);
	/* 5 was in force at B(1); a sample of 3 replaces it after. */
	zassert_ok(radiant_profile_prov_dev_norm(&prov, TICK + 9000u, 3));
	radiant_profile_prov_latch_hist(&prov, &h);
	zassert_equal(h.dn_low, 3);
	zassert_equal(h.dn_high, 5, "the value at B(1) is in the fold since B(1)");
}

/* A triggered calibration has a method: 0 (none or unknown) is refused. */
ZTEST(prov_glue, test_calibration_needs_a_method)
{
	zassert_equal(radiant_profile_prov_calibrate(&prov, 100u, RADIANT_PROFILE_PROV_CAL_NONE,
						     true), -EINVAL);
	zassert_equal(prov.epoch, 0u);
	zassert_false(prov.cal_this_boot);
}

ZTEST_SUITE(prov_glue, NULL, NULL, glue_unit_before, glue_unit_after, NULL);

/* ── apps/common/prov_glue.c against the node port ─────────────────────── */

#if defined(RADIANT_TESTS_HAVE_PROV_GLUE) && !defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)

#include <radiant/radiant_ant.h>
#include <radiant/radiant_node_nvm.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_profile_power.h>
#include <radiant/radiant_sec_prov_session.h>
#include <radiant/radiant_sec_provenance.h>

#include "fake_nvm.h"
#include "fake_prov_crypto.h"
#include "node_clock.h"
#include "prov_glue.h"
#include "prov_test_util.h"

extern uint32_t fake_ant_lock_takes;

#define G_PWR_CH 1u
#define G_FEC_CH 2u
#define G_DEVNUM 0x1234u

static uint8_t g_cert[120];
static struct radiant_profile_energy nacc;
static struct radiant_profile_power gpw;
static struct radiant_profile_power gpw_ref;
static struct radiant_profile_fec_tx gfec;
static uint8_t gpages[700][8];

static void glue_cfg(struct prov_glue_cfg *c, bool fec)
{
	memset(c, 0, sizeof(*c));
	c->prov = base_cfg;
	c->prov.dev_norm = RADIANT_PROFILE_PROV_DEV_NORM_NONE;
	c->prov.fields.dev_norm_threshold = 0u;
	c->channel_id[0] = (uint8_t)G_DEVNUM;
	c->channel_id[1] = (uint8_t)(G_DEVNUM >> 8);
	c->channel_id[3] = 5u;
	if (fec) {
		memset(c->prov.sibling, 0, sizeof(c->prov.sibling));
		c->serve_ch = G_FEC_CH;
		c->channel_id[2] = 0x11u;
		c->floor_t = 1u;
		c->budget16 = 4u;
	} else {
		c->serve_ch = G_PWR_CH;
		c->channel_id[2] = 0x0Bu;
		c->floor_t = 0u;
		c->budget16 = 9u;
	}
}

static void power_init(struct radiant_profile_power *pw)
{
	struct radiant_profile_power_cfg cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 255u;
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 13u;
	cfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg.id.serial_number = G_DEVNUM;
	cfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
	cfg.n_pages = 1u;
	zassert_ok(radiant_profile_power_init(pw, &cfg));
}

static void glue_node_before(void *f)
{
	struct prov_glue_cfg c;
	uint8_t pub[33];

	ARG_UNUSED(f);
	ecase = NULL;
	fake_prov_crypto_reset();
	fake_nvm_wipe();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_ok(radiant_node_provenance_pubkey(pub));
	pt_cert(g_cert, pub, 0x03u, RADIANT_PROFILE_PROV_CLASS_TRAINER);
	zassert_ok(radiant_node_provenance_cert_replace(g_cert));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_ACTIVE);

	radiant_profile_energy_init(&nacc);
	zassert_ok(radiant_profile_energy_start(&nacc, node_clock_now()));
	glue_cfg(&c, false);
	zassert_ok(prov_glue_init(&c, &nacc));
	zassert_ok(prov_glue_serve());
	power_init(&gpw);
	zassert_ok(radiant_profile_power_set_ext(&gpw, &prov_glue_power_ext));
	/* A clean status and signature window (12.3.10). */
	k_sleep(K_SECONDS(31));
}

static void glue_node_after(void *f)
{
	ARG_UNUSED(f);
	prov_glue_unserve();
	radiant_profile_energy_set_hook(&nacc, NULL, NULL);
}

static void glue_request(uint8_t ch, uint8_t op, uint8_t tid, uint8_t count,
			 const uint8_t *payload)
{
	uint8_t fr[8];

	for (uint8_t i = 0u; i < count; i++) {
		pt_frame(fr, i, count, op, tid, payload + 5u * i);
		zassert_true(prov_glue_intercept(ch, fr, 8u), "the intercept takes 0xF6");
	}
}

/* `n` 0x0B slots, every write accepted. */
static void power_slots(struct radiant_profile_power *pw, uint32_t n)
{
	for (uint32_t i = 0u; i < n; i++) {
		prov_glue_prefetch();
		(void)radiant_profile_power_next(pw, 0u, gpages[i]);
		radiant_profile_power_tx_result(pw, true);
	}
}

static bool is_prov(const uint8_t p[8])
{
	return p[0] == 0xF5u || p[0] == 0xF6u;
}

/* 12.3.13, 12.3.12: the probe answered with the certificate on 0x0B, one
 * provenance page in four slots at most, never beside pages 80/81. */
ZTEST(prov_glue_node, test_certificate_on_0x0b)
{
	static const uint8_t zero5[5];
	struct pt_obj o;
	int32_t last = -100;

	glue_request(G_PWR_CH, RADIANT_SEC_PROV_OP_GET_CERT, 1u, 1u, zero5);
	power_slots(&gpw, 200u);
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CERT);
	for (int32_t i = 0; i < 200; i++) {
		if (!is_prov(gpages[i])) {
			continue;
		}
		zassert_true(i - last >= 4, "C1: provenance pages %d and %d", last, i);
		last = i;
		(void)pt_obj_feed(&o, gpages[i]);
	}
	zassert_true(pt_obj_done(&o), "the whole certificate in 200 slots");
	zassert_equal(o.len, 120u);
	zassert_mem_equal(o.b, g_cert, 120u);
}

/* 12.1.6 and 12.1.8 point 3 through the glue: a statement signed on the
 * worker carries the latched tick, its exact energy and the simulator's
 * settings record, class and negative vouch; the sibling travels. */
ZTEST(prov_glue_node, test_statement_on_0x0b)
{
	static const uint8_t nonce[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
	struct radiant_profile_prov snap;
	uint8_t pl[20] = { 0 };
	struct pt_obj o;
	uint32_t v;

	for (int i = 0; i < 12; i++) {
		k_sleep(K_MSEC(250));
		zassert_ok(radiant_profile_energy_periodic(&nacc, 180u, node_clock_now()));
	}
	memcpy(pl + 4, nonce, sizeof(nonce));
	glue_request(G_PWR_CH, RADIANT_SEC_PROV_OP_GET_STATEMENT, 2u, 4u, pl);
	/* The worker signs, after at most min(U, 1 s) of waiting for an
	 * update covering a fresh boundary. */
	k_sleep(K_MSEC(600));
	power_slots(&gpw, 400u);
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < 400u; i++) {
		(void)pt_obj_feed(&o, gpages[i]);
	}
	zassert_true(pt_obj_done(&o), "the statement on air in 400 slots");
	zassert_equal(o.len, RADIANT_SEC_PROV_OBJ_PLAIN_BYTES);
	zassert_equal(o.subtype, RADIANT_SEC_PROV_SUBTYPE_PLAIN);
	zassert_true(prov_glue_snapshot(&snap));
	zassert_equal(o.b[0], RADIANT_PROFILE_PROV_CLASS_TRAINER);
	zassert_equal(o.b[1], RADIANT_PROFILE_PROV_VOUCH_SIMULATED, "a simulator is negative");
	zassert_equal(o.b[2], RADIANT_PROFILE_PROV_SOURCE_TRAINER_MODELLED);
	v = o.b[3] | (o.b[4] << 8) | (o.b[5] << 16) | ((uint32_t)o.b[6] << 24);
	zassert_equal(v, radiant_sec_prov_boot_counter());
	v = o.b[7] | (o.b[8] << 8) | (o.b[9] << 16) | ((uint32_t)o.b[10] << 24);
	zassert_true(v >= 1u, "the statement counter starts at 1");
	zassert_mem_equal(o.b + 11, base_cfg.firmware, 8u);
	v = o.b[19] | (o.b[20] << 8) | (o.b[21] << 16) | ((uint32_t)o.b[22] << 24);
	zassert_equal(v, snap.last.tick, "the last tick latched before signing");
	zassert_true(snap.last.tick >= 2u);
	v = o.b[23] | (o.b[24] << 8) | (o.b[25] << 16) | ((uint32_t)o.b[26] << 24);
	zassert_equal(v, snap.last.energy, "E at that tick, as latched");
	zassert_true(snap.last.energy > 0u);
	zassert_mem_equal(o.b + 27, base_cfg.sibling, 4u, "the sibling channel ID travels");
	zassert_mem_equal(o.b + 31, snap.last.settings, 19u);
}

/* No cost to ordinary users (the goal gate): ACTIVE, the client installed, no
 * verifier, measurement updates running - the channel carries exactly what a
 * master with no client carries, and no lock is taken. */
ZTEST(prov_glue_node, test_idle_identical_and_lockless)
{
	static uint8_t ref[8];
	uint32_t takes;

	power_init(&gpw_ref);
	/* Settle anything the boot left on a clock. */
	k_sleep(K_SECONDS(2));
	takes = fake_ant_lock_takes;
	for (uint32_t i = 0u; i < 600u; i++) {
		if (i % 4u == 0u) {
			zassert_ok(radiant_profile_energy_periodic(&nacc, 200u, node_clock_now() + i));
		}
		prov_glue_transmit();
		prov_glue_prefetch();
		(void)radiant_profile_power_next(&gpw, 0u, gpages[i]);
		radiant_profile_power_tx_result(&gpw, true);
		(void)radiant_profile_power_next(&gpw_ref, 0u, ref);
		zassert_mem_equal(gpages[i], ref, 8u, "slot %u differs from no client",
				  (unsigned int)i);
		zassert_false(is_prov(gpages[i]));
	}
	zassert_equal(fake_ant_lock_takes, takes, "no lock taken with no verifier");
}

/* 12.3.11 F1 through the glue: on an FE-C-serving trainer the certificate
 * goes out in available slots 3 only. */
ZTEST(prov_glue_node, test_certificate_on_fec_slot3)
{
	static const uint8_t zero5[5];
	struct radiant_profile_fec_tx_cfg cfg;
	struct prov_glue_cfg c;
	struct pt_obj o;
	uint32_t msg = 0u;

	prov_glue_unserve();
	glue_cfg(&c, true);
	zassert_ok(prov_glue_init(&c, &nacc));
	zassert_ok(prov_glue_serve());
	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 255u;
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 13u;
	cfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TRAINER;
	zassert_ok(radiant_profile_fec_tx_init(&gfec, &cfg));
	zassert_ok(radiant_profile_fec_tx_set_ext(&gfec, &prov_glue_fec_ext));

	/* Not the 0x0B channel any more: its frames are not taken. */
	{
		uint8_t fr[8];

		pt_frame(fr, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 3u, zero5);
		zassert_false(prov_glue_intercept(G_PWR_CH, fr, 8u));
	}
	glue_request(G_FEC_CH, RADIANT_SEC_PROV_OP_GET_CERT, 1u, 1u, zero5);
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CERT);
	while (msg < ARRAY_SIZE(gpages)) {
		uint8_t body[8];

		prov_glue_prefetch();
		if (radiant_profile_fec_tx_next(&gfec, body) == RADIANT_PROFILE_SLOT_IDLE) {
			continue;
		}
		radiant_profile_fec_tx_result(&gfec, true);
		if (is_prov(body)) {
			zassert_equal(msg % 5u, 3u, "F1: message %u is not slot 3",
				      (unsigned int)msg);
			zassert_not_equal((msg / 5u) % 13u, 12u, "F1: a common-page group");
			(void)pt_obj_feed(&o, body);
		}
		msg++;
	}
	zassert_true(pt_obj_done(&o), "the whole certificate");
	zassert_mem_equal(o.b, g_cert, 120u);
}

/* The calibration hook through the glue (both apps' 0xAA path): one bump,
 * then R77's window. */
ZTEST(prov_glue_node, test_calibration_through_glue)
{
	struct radiant_profile_prov snap;

	zassert_true(prov_glue_snapshot(&snap));
	zassert_equal(snap.epoch, 0u);
	zassert_ok(prov_glue_calibrate(RADIANT_PROFILE_PROV_CAL_MANUAL, true));
	zassert_equal(prov_glue_calibrate(RADIANT_PROFILE_PROV_CAL_MANUAL, true), -EALREADY);
	zassert_true(prov_glue_snapshot(&snap));
	zassert_equal(snap.epoch, 1u);
	zassert_equal(snap.f.cal_over_air, 1u);
}

/* The FE-C slot-3 claim runs under k_sched_lock() inside next(), where it
 * must not block: it copies the page prov_glue_prefetch() fetched and takes
 * no lock itself, so 30 messages with a page pending and no prefetch take
 * no lock at all (on f5597a8d every available slot 3 took api_lock). With a
 * prefetch per message, the certificate flows. */
ZTEST(prov_glue_node, test_claim_never_takes_a_lock)
{
	static const uint8_t zero5[5];
	struct radiant_profile_fec_tx_cfg cfg;
	struct prov_glue_cfg c;
	uint32_t takes;
	bool seen = false;

	prov_glue_unserve();
	glue_cfg(&c, true);
	zassert_ok(prov_glue_init(&c, &nacc));
	zassert_ok(prov_glue_serve());
	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 255u;
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 13u;
	cfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TRAINER;
	zassert_ok(radiant_profile_fec_tx_init(&gfec, &cfg));
	zassert_ok(radiant_profile_fec_tx_set_ext(&gfec, &prov_glue_fec_ext));
	glue_request(G_FEC_CH, RADIANT_SEC_PROV_OP_GET_CERT, 1u, 1u, zero5);
	/* A page is pending and prefetched once; the claims after copy it
	 * without a lock, and refused writes keep it pending. */
	prov_glue_prefetch();          /* this step's page ... */
	(void)radiant_profile_fec_tx_next(&gfec, gpages[0]);
	radiant_profile_fec_tx_result(&gfec, false); /* ... refused: still pending */
	takes = fake_ant_lock_takes;
	for (uint32_t i = 1u; i < 30u; i++) {
		(void)radiant_profile_fec_tx_next(&gfec, gpages[i]);
		zassert_equal(fake_ant_lock_takes, takes, "next() took a lock at message %u",
			      (unsigned int)i);
		radiant_profile_fec_tx_result(&gfec, false);
	}
	for (uint32_t i = 30u; i < 60u; i++) {
		prov_glue_prefetch();
		(void)radiant_profile_fec_tx_next(&gfec, gpages[i]);
		radiant_profile_fec_tx_result(&gfec, true);
		seen = seen || is_prov(gpages[i]);
	}
	zassert_true(seen, "with the prefetch the certificate flows");
}

/* A certificate the write would refuse costs no channel: it is checked
 * before serving stops and before the application is asked to close. */
ZTEST(prov_glue_node, test_bad_certificate_refused_before_quiescing)
{
	uint8_t bad[120];

	memcpy(bad, g_cert, sizeof(bad));
	bad[0] = 2u; /* version 2: malformed */
	zassert_not_equal(prov_glue_cert_write(bad), 0);
	zassert_true(prov_glue_serving(), "still serving");
	memcpy(bad, g_cert, sizeof(bad));
	bad[24] ^= 0x01u; /* another key */
	zassert_not_equal(prov_glue_cert_write(bad), 0);
	zassert_true(prov_glue_serving(), "still serving");
}

/* ── The session layer through the glue (package 7a) ────────────────────── */

struct ctl_arg {
	uint8_t sub_op;
	uint32_t counter;
	uint8_t tag[16];
	int rc;
};

static void ctl_mac_fn(void *arg)
{
	struct ctl_arg *a = arg;

	a->rc = radiant_sec_prov_mac_control(radiant_sec_prov_slot_k_v2d(0u), a->sub_op, 0u, 0u,
					     a->counter, a->tag);
}

/* A SESSION_CTL frame for slot 0 under its K_v2d, through the intercept. */
static void glue_ctl(uint8_t sub_op, uint32_t counter, uint8_t tid)
{
	struct ctl_arg a = { .sub_op = sub_op, .counter = counter };
	uint8_t pl[5];

	(void)radiant_ant_provenance_locked(ctl_mac_fn, &a);
	zassert_ok(a.rc);
	pl[0] = (uint8_t)((sub_op << 5) | (counter & 7u));
	memcpy(pl + 1, a.tag, 4u);
	glue_request(G_PWR_CH, RADIANT_SEC_PROV_OP_SESSION_CTL, tid, 1u, pl);
}

static void ride_ms(uint32_t ms)
{
	for (uint32_t t = 0u; t < ms; t += 250u) {
		k_sleep(K_MSEC(250));
		zassert_ok(radiant_profile_energy_periodic(&nacc, 200u, node_clock_now()));
		prov_glue_transmit();
	}
}

/* An OPEN_SESSION on 0x0B, then provenance slots until slot 0 is OPEN. */
static void glue_open(void)
{
	struct radiant_profile_prov snap;
	uint8_t pl[80];

	ride_ms(3000u);
	for (uint32_t i = 0u; i < 64u; i++) {
		pl[i] = (uint8_t)(0x51u + i);
	}
	pl[64] = 3u;
	memset(pl + 65, 0xA7, 15u);
	glue_request(G_PWR_CH, RADIANT_SEC_PROV_OP_OPEN_SESSION, 1u, 16u, pl);
	ride_ms(1500u);                 /* the signing wait and the signature */
	zassert_true(prov_glue_snapshot(&snap));
	zassert_true(snap.sessions_open, "latch point 2 from the signing");
	for (uint32_t i = 0u; i < 400u && radiant_sec_prov_slot_state(0u) !=
					      RADIANT_SEC_PROV_SLOT_OPEN; i++) {
		power_slots(&gpw, 1u);
	}
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN);
}

/* 12.1.8, 12.1.10, 12.1.11 through the glue, as the trainer runs it: the
 * session layer is attached when serving starts; the signing of the
 * opening statement turns latch point 2's input on, the close turns it
 * off; the close is latched at acceptance on the device's one clock - its
 * tick is bits 7..31 of the acceptance device time, its accumulator is E
 * at that instant from the updates processed so far, and the final page
 * and the echo carry the same instant and energy. */
ZTEST(prov_glue_node, test_a_session_through_the_glue)
{
	struct radiant_profile_prov snap;
	struct pt_obj o;
	uint32_t tick, dt, accm, j, echo_v = 0u, final_v = 0u;
	bool have_echo = false, have_final = false;

	glue_open();
	ride_ms(5000u);
	glue_ctl(0u, 1u, 2u);           /* keepalive */
	ride_ms(1000u);
	glue_ctl(1u, 2u, 3u);           /* close */
	zassert_true(prov_glue_snapshot(&snap));
	zassert_false(snap.sessions_open, "a held close is not a session");
	k_sleep(K_MSEC(50));            /* the close is signed */
	power_slots(&gpw, 600u);
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 0u; i < 600u; i++) {
		const uint8_t *p = gpages[i];
		uint32_t v = ((p[1] & 0x0Fu) << 16) | p[2] | (p[3] << 8);

		(void)pt_obj_feed(&o, p);
		if (p[0] == 0xF5u && (p[1] & 0xF0u) == 0xA0u && (v >> 17) == 2u) {
			echo_v = v;            /* type 2, slot 0, counter 2 */
			have_echo = true;
		}
		if (p[0] == 0xF5u && (p[1] & 0xF0u) == 0xB0u) {
			final_v = v;           /* type 3, slot 0 */
			have_final = true;
		}
	}
	zassert_true(pt_obj_done(&o), "the signed close");
	zassert_true(have_echo && have_final, "the close's echo and final page");
	tick = o.b[19] | (o.b[20] << 8) | (o.b[21] << 16) | ((uint32_t)o.b[22] << 24);
	accm = o.b[23] | (o.b[24] << 8) | (o.b[25] << 16) | ((uint32_t)o.b[26] << 24);
	dt = o.b[55] | (o.b[56] << 8) | (o.b[57] << 16) | ((uint32_t)o.b[58] << 24);
	zassert_equal(tick & 0x01FFFFFFu, dt >> 7, "one clock: tick = device time >> 7");
	zassert_equal(echo_v & 0x1FFFFu, dt & 0x1FFFFu, "the echo carries the same instant");
	zassert_equal(final_v & 0xFFFFu, accm & 0xFFFFu, "the final page carries the same energy");
	zassert_equal((final_v >> 16) & 0xFu, o.b[RADIANT_SEC_PROV_MAN_EPOCH] & 0xFu);
	/* E at the acceptance instant from the updates processed so far: the
	 * update in progress falls after the close. */
	zassert_true(prov_glue_snapshot(&snap));
	zassert_ok(radiant_profile_prov_energy_at(&snap, NULL, NULL, ((uint64_t)dt << 9) + 511u,
						  &j));
	zassert_true(accm <= j, "the close's energy %u after E %u", accm, j);
	zassert_ok(radiant_profile_prov_energy_at(&snap, NULL, NULL, (uint64_t)dt << 9, &j));
	zassert_true(accm >= j, "the close's energy %u before E %u", accm, j);
}

/* A second prov_glue_serve() while serving changes nothing: the session
 * and its core slot stay together. A re-init while serving stops serving
 * first, so both go together. */
ZTEST(prov_glue_node, test_serving_twice_keeps_the_session_and_a_re_init_ends_both)
{
	struct radiant_sec_prov_session_info info;
	struct prov_glue_cfg c;

	glue_open();
	zassert_ok(prov_glue_serve());
	zassert_true(prov_glue_serving());
	zassert_true(radiant_sec_prov_session_info(0u, &info));
	zassert_equal(info.state, RADIANT_SEC_PROV_SESS_OPEN, "the session kept");
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN);
	glue_cfg(&c, false);
	zassert_ok(prov_glue_init(&c, &nacc));
	zassert_false(prov_glue_serving());
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
	zassert_false(radiant_sec_prov_session_info(0u, &info), "the session layer detached");
}

ZTEST_SUITE(prov_glue_node, NULL, NULL, glue_node_before, glue_node_after, NULL);

#endif /* RADIANT_TESTS_HAVE_PROV_GLUE && !CONFIG_RADIANT_SEC_PROVENANCE_PSA */

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */
