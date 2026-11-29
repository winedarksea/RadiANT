/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_provenance_vectors.c - provenance vector set 1 (FROZEN,
 * tools/vectors/provenance/set1/) against the C code.
 *
 * Provenance: docs/radiant-security.md section 12 through the frozen
 * vectors, generated into prov_set1_vectors.h by
 * tools/gen_provenance_c_vectors.py (CI's generated-drift job runs it with
 * --check). What each case covers:
 *
 *   objects.json, labels.json  (PSA backend only: radiant.unit.provenance_psa
 *       and the nRF54L15 DK hardware image) - prov_set1_runner.c's
 *       pv1_objects(): labels, keys and key ids, both certificates, the five
 *       statements the core builds from the vector manifests, session keys,
 *       the malleated opening signature, the 12 MAC tags, request frames and
 *       the certificate, plain, open, close and status frame sequences.
 *       Signatures byte for byte on a deterministic backend (mbedTLS,
 *       CRACEN and Oberon all are).
 *   transport.json, latch.json  (PSA backend only) - every scripted
 *       scenario replayed through the core: offers and session-layer calls.
 *       latch.json's latch itself (latched boundaries, latch calls) is the
 *       glue's (package 6b) and is counted, not run.
 *   schedules.json  (both provenance scenarios) - race case 23 on the FE-C
 *       master's slot-3 seam (12.3.11) at the five group positions, and the
 *       saturated 0x0B run on the power master's capped seam (12.3.12).
 *   energy.json  (both provenance scenarios) - the five accumulator cases on
 *       the one energy accumulator (radiant_profile_energy.c, package 6a):
 *       every E(X) query and the exact raw total.
 */

#include <zephyr/ztest.h>

#include <string.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_profile_power.h>

#include <radiant/radiant_profile_energy.h>

#define PV1_WANT_SCHEDULES
#define PV1_WANT_ENERGY
#include "prov_set1_vectors.h"

/* The device's one energy accumulator, for the 0x0B run and energy.json. */
static struct radiant_profile_energy en;

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)
#include "prov_set1_runner.h"
#endif

ZTEST_SUITE(provenance_vectors, NULL, NULL, NULL, NULL, NULL);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)

static char why[200];

ZTEST(provenance_vectors, test_set1_objects_and_labels)
{
	bool det = false;
	int rc = pv1_objects(why, sizeof(why), &det);

	TC_PRINT("set1 objects: %s (backend deterministic=%d)\n", rc == 0 ? "PASS" : why,
		 (int)det);
	zassert_equal(rc, 0, "%s", why);
	/* mbedTLS, CRACEN and Oberon sign deterministically (RFC 6979). */
	zassert_true(det, "the backend fell back to randomised ECDSA");
}

static void run_scenarios(unsigned first, unsigned last)
{
	static char first_fail[200];
	unsigned fails = 0u;

	first_fail[0] = '\0';
	for (unsigned i = first; i < last; i++) {
		uint32_t lc, lt, up;
		int rc = pv1_scenario(i, why, sizeof(why));

		pv1_scenario_left_for_6b(i, &lc, &lt, &up);
		TC_PRINT("set1 %s: %s (left for 6b: %u latch calls, %u latched, %u updates)\n",
			 pv1_scenario_name(i), rc == 0 ? "PASS" : why, (unsigned int)lc,
			 (unsigned int)lt, (unsigned int)up);
		if (rc != 0 && fails++ == 0u) {
			strncpy(first_fail, why, sizeof(first_fail) - 1u);
		}
	}
	zassert_equal(fails, 0u, "%u scenarios failed; first: %s", fails, first_fail);
}

ZTEST(provenance_vectors, test_set1_transport_scenarios)
{
	run_scenarios(0u, pv1_transport_count());
}

ZTEST(provenance_vectors, test_set1_latch_scenarios_through_the_transport)
{
	run_scenarios(pv1_transport_count(), pv1_scenario_count());
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE_PSA */

/* ── schedules.json ───────────────────────────────────────────────────── */

/* A provenance client with a page pending at every claim. */
static bool fec_claim(uint8_t *body, void *user)
{
	ARG_UNUSED(user);
	memset(body, 0, 8u);
	body[0] = 0xF5u;
	return true;
}

static void fec_sent(const uint8_t *body, bool transmitted, void *user)
{
	ARG_UNUSED(body);
	ARG_UNUSED(transmitted);
	ARG_UNUSED(user);
}

static char fec_code(uint8_t page)
{
	if (page >= RADIANT_PROFILE_FEC_TX_EXT_PAGE_FIRST) {
		return 'P';
	}
	switch (page) {
	case 16: return 'G';
	case 25: return 'E';
	case 19: return 'E';
	case 17: return 'S';
	case 18: return 'M';
	case 80: return 'A';
	case 81: return 'B';
	case 71: return 'C';
	default: return '?';
	}
}

/* Race case 23 (12.3.11): a trainer, a control command every 4 messages
 * (answered, so page 71 is pending), provenance pending throughout, no
 * loss. The step's position only moves which page 25 is the first after
 * it: the schedule is the same at every position, and the vector says so. */
ZTEST(provenance_vectors, test_set1_fec_case23_schedule)
{
	static const uint8_t echo4[4] = { 0xFFu, 0x4Cu, 0x4Fu, 0xFFu };
	struct radiant_profile_fec_tx tx;
	struct radiant_profile_fec_tx_cfg cfg;
	struct radiant_profile_fec_tx_ext ext = { .claim = fec_claim, .sent = fec_sent };

	zassert_equal(PV1_FEC_COMMON_GROUP, RADIANT_PROFILE_FEC_TX_COMMON_GROUP,
		      "the vector's common-page cadence is the master's");
	zassert_equal(PV1_FEC_ATTACHED, 1);
	for (unsigned c = 0u; c < PV1_FEC_CASES; c++) {
		const struct pv1_fec_case *v = &pv1_fec_cases[c];
		uint32_t last = 0u, gap = 0u, latency = UINT32_MAX;
		bool seen = false;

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
		zassert_equal(radiant_profile_fec_tx_init(&tx, &cfg), 0);
		zassert_equal(radiant_profile_fec_tx_set_ext(&tx, &ext), 0);
		for (uint32_t m = 0u; m < PV1_FEC_MESSAGES; m++) {
			uint8_t body[8];
			char got;

			if (m % PV1_FEC_COMMAND_EVERY == 0u) {
				radiant_profile_fec_tx_command_answered(
					&tx, RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE, (uint8_t)m,
					RADIANT_PROFILE_FEC_CMD_STATUS_PASS, echo4);
			}
			zassert_not_equal(radiant_profile_fec_tx_next(&tx, body),
					  RADIANT_PROFILE_SLOT_IDLE, "message %u", m);
			radiant_profile_fec_tx_result(&tx, true);
			got = fec_code(body[0]);
			zassert_equal(got, v->pages[m],
				      "case %u (step at %u): message %u is %c, vector %c", c,
				      v->step_message, m, got, v->pages[m]);
			if (got == 'E') {
				if (seen && m - last > gap) {
					gap = m - last;
				}
				if (m >= v->step_message && latency == UINT32_MAX) {
					latency = m - v->step_message;
				}
				seen = true;
				last = m;
			}
		}
		zassert_equal(gap, v->longest_gap, "longest page-25 gap %u, vector %u", gap,
			      v->longest_gap);
		zassert_equal(latency, v->step_latency, "step latency %u, vector %u", latency,
			      v->step_latency);
	}
}

static uint32_t pw_claimed;

static bool pw_claim(uint32_t m, uint8_t *body, void *user)
{
	ARG_UNUSED(m);
	ARG_UNUSED(user);
	memset(body, 0xA5u, 8u);
	body[0] = 0xF5u;
	pw_claimed++;
	return true;
}

static void pw_sent(bool transmitted, void *user)
{
	ARG_UNUSED(transmitted);
	ARG_UNUSED(user);
}

static char pw_code(uint8_t page)
{
	if (page >= RADIANT_PROFILE_POWER_EXT_PAGE_FIRST) {
		return 'P';
	}
	switch (page) {
	case 0x10: return 'T';
	case 0x01: return '1';
	case 80: return 'A';
	case 81: return 'B';
	case 82: return 'D';
	default: return '?';
	}
}

/* 12.3.12 C1, C2 on a power-only 0x0B master (page 0x10, no page 82, no
 * calibration), provenance pending at every slot: the vector's 242 slots. */
ZTEST(provenance_vectors, test_set1_power_saturated_schedule)
{
	struct radiant_profile_power pw;
	struct radiant_profile_power_cfg cfg;
	struct radiant_profile_power_ext ext = { .claim = pw_claim, .sent = pw_sent };
	uint32_t last = 0u, gap = 0u;
	bool seen = false;

	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 0x00FFu;
	cfg.id.model_number = 0x0001u;
	cfg.id.sw_revision_main = 1u;
	cfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
	cfg.n_pages = 1u;
	cfg.battery.operating_time = 0x123456u;
	cfg.battery.coarse_voltage = 3u;
	zassert_ok(radiant_profile_power_init(&pw, &cfg));
	zassert_ok(radiant_profile_power_set_ext(&pw, &ext));
	radiant_profile_energy_init(&en);
	pw_claimed = 0u;
	zassert_equal(strlen(pv1_power_pages), PV1_POWER_SLOTS);
	for (uint32_t s = 0u; s < PV1_POWER_SLOTS; s++) {
		uint8_t body[8];
		char got;

		struct radiant_profile_energy_update u = {
			.end = en.last_end + RADIANT_PROFILE_POWER_PERIOD,
			.dt = RADIANT_PROFILE_POWER_PERIOD,
			.power_w = 200u,
		};

		zassert_ok(radiant_profile_energy_update(&en, &u));
		radiant_profile_power_event(&pw, &en, 80u);
		zassert_not_equal(radiant_profile_power_next(&pw, 0u, body),
				  RADIANT_PROFILE_SLOT_IDLE, "slot %u", s);
		radiant_profile_power_tx_result(&pw, true);
		got = pw_code(body[0]);
		zassert_equal(got, pv1_power_pages[s], "slot %u is %c, vector %c", s, got,
			      pv1_power_pages[s]);
		if (got == 'T') {
			if (seen && s - last > gap) {
				gap = s - last;
			}
			seen = true;
			last = s;
		}
	}
	zassert_equal(gap, PV1_POWER_LONGEST_GAP, "longest page 0x10 gap %u, vector %u", gap,
		      PV1_POWER_LONGEST_GAP);
}

/* ── energy.json, against the one energy accumulator (package 6a) ────── */

/* Update k of a case: (end, dt, value), the segments expanded in order. */
static bool energy_nth(const struct pv1_energy_case *c, uint32_t k,
		       struct radiant_profile_energy_update *u)
{
	uint64_t end = 0u;

	for (uint8_t g = 0u; g < c->nseg; g++) {
		const struct pv1_energy_seg *sg = &c->seg[g];

		end += sg->gap;
		if (k < sg->count) {
			u->end = end + (uint64_t)sg->dt * (k + 1u);
			u->dt = sg->dt;
			u->power_w = (uint16_t)sg->value;
			return true;
		}
		end += (uint64_t)sg->dt * sg->count;
		k -= sg->count;
	}
	return false;
}

/* 12.1.8's energy rule and E(X) (radiant_profile_energy.c): each query is
 * asked the moment a latch would ask it - with the first update ending at
 * or after X in hand (radiant_profile_energy_at()'s `pending`), or after
 * the last - and the raw total is exact. */
ZTEST(provenance_vectors, test_set1_energy_accumulator)
{
	for (unsigned c = 0u; c < PV1_ENERGY_CASES; c++) {
		const struct pv1_energy_case *v = &pv1_energy_cases[c];
		struct radiant_profile_energy_update u;
		uint64_t acc;

		for (uint8_t q = 0u; q < v->nq; q++) {
			const struct radiant_profile_energy_update *pending = NULL;
			uint32_t k = 0u;

			radiant_profile_energy_init(&en);
			while (energy_nth(v, k, &u)) {
				if (u.end >= v->q[q].x) {
					pending = &u;
					break;
				}
				zassert_ok(radiant_profile_energy_update(&en, &u), "%s update %u",
					   v->name, k);
				k++;
			}
			zassert_ok(radiant_profile_energy_at(&en, pending, v->q[q].x, &acc),
				   "%s E(%u)", v->name, (unsigned int)v->q[q].x);
			zassert_equal((uint32_t)(acc / RADIANT_PROFILE_ENERGY_HZ), v->q[q].e,
				      "%s: E(%u) = %u, vector %u", v->name, (unsigned int)v->q[q].x,
				      (unsigned int)(acc / RADIANT_PROFILE_ENERGY_HZ), v->q[q].e);
		}
		radiant_profile_energy_init(&en);
		for (uint32_t k = 0u; energy_nth(v, k, &u); k++) {
			zassert_ok(radiant_profile_energy_update(&en, &u), "%s update %u", v->name, k);
		}
		zassert_equal(en.acc, v->raw_total, "%s: raw total %llu, vector %llu", v->name,
			      (unsigned long long)en.acc, (unsigned long long)v->raw_total);
	}
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */
