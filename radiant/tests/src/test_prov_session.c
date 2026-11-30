/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_prov_session.c - device provenance's session layer (package 7a):
 *
 *   prov_session_vectors  (radiant.unit.provenance_psa) the differential
 *       vectors: every scenario of prov_session_vectors.h - the honest rides
 *       under the plan's three seeded loss generators, and the scripted
 *       SESSION_CTL, set T, close and notice cases - replayed through the C
 *       device (prov_session_runner.c); every offered page equals the
 *       reference device's (tools/ant_provenance_model.py with
 *       tools/ant_provenance_session.py), byte for byte.
 *
 * Provenance: docs/radiant-security.md 12.1.7-12.1.11, 12.3.6-12.3.8;
 * the expected pages come from the reference model, never from the code
 * under test. Not on the nRF54L15 DK hardware image (radiant/tests/
 * CMakeLists.txt: that image has no RAM to spare).
 */

#include <zephyr/ztest.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE) && defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)

#include <string.h>

#include <zephyr/sys/printk.h>

#include "prov_session_runner.h"

static char why[240];

static void run_named(const char *prefix)
{
	unsigned ran = 0u;

	for (unsigned i = 0u; i < psv_scenario_count(); i++) {
		const char *name = psv_scenario_name(i);

		if (strncmp(name, prefix, strlen(prefix)) != 0) {
			continue;
		}
		ran++;
		zassert_equal(psv_scenario(i, why, sizeof(why)), 0, "%s", why);
	}
	zassert_true(ran > 0u, "no scenario named %s*", prefix);
}

/* The plan's loss gate, differential: honest rides under scattered 5 and
 * 8 %, clustered at crossings (0x0B and FE-C) and clustered on a sprint end
 * and a coast. The generator checked that the reference charged no genuine
 * page; the C device offers the same pages. */
ZTEST(prov_session_vectors, test_loss_rides_match_the_reference)
{
	run_named("loss-");
}

/* SESSION_CTL: replay, lost ACK, the window, the spare sub-op, six ahead,
 * a forged flood to F_dev. */
ZTEST(prov_session_vectors, test_session_control_matches_the_reference)
{
	run_named("ctl-");
}

/* Set T: granted, repeated, rescheduled while pending (R64), refused below
 * the floor and over the budget (R61, R65). */
ZTEST(prov_session_vectors, test_set_t_matches_the_reference)
{
	run_named("set-t-");
}

/* Two-slot closes, the duplicate close, the held close's drops, a forged
 * and a true release, the 5 min expiry. */
ZTEST(prov_session_vectors, test_closes_match_the_reference)
{
	run_named("close-");
}

/* The idle timeout through a coast and the 8 h lifetime. */
ZTEST(prov_session_vectors, test_session_ends_match_the_reference)
{
	run_named("idle-");
	run_named("lifetime-");
}

/* State notices and R76 coalescing; the close's own latch (R71); vouch
 * since open from before the open's acceptance (R72). */
ZTEST(prov_session_vectors, test_notices_and_since_open_match_the_reference)
{
	run_named("state-");
	run_named("vouch-");
}

ZTEST_SUITE(prov_session_vectors, NULL, NULL, NULL, NULL, NULL);

#endif /* CONFIG_RADIANT_SEC_PROVENANCE && CONFIG_RADIANT_SEC_PROVENANCE_PSA */
