/* SPDX-License-Identifier: Apache-2.0 */
/*
 * prov_set1_runner.h - provenance vector set 1 against the C device core.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 through the frozen vectors
 * (tools/vectors/provenance/set1/, generated into prov_set1_vectors.h by
 * tools/gen_provenance_c_vectors.py). No ztest dependency: the radiant/tests
 * suite (src/test_provenance_vectors.c) and the nRF52840 shell self-test
 * (prov_selftest) both call it. Needs the PSA seam
 * (CONFIG_RADIANT_SEC_PROVENANCE_PSA) for the signatures, ECDH and HKDF, the
 * node port and a fake_nvm.c storage seam.
 *
 * Every function returns 0 when every check passed, else 1 with the first
 * mismatch written into `msg`.
 */

#ifndef PROV_SET1_RUNNER_H_
#define PROV_SET1_RUNNER_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* objects.json and labels.json: labels, keys and key ids, both certificates
 * and their hashes and signatures, the five statements (TBS, object,
 * signature, statement hash) built by the core from the vector manifests,
 * the session keys (Z, PRK, OKM, K_d2v, K_v2d) and the malleated opening
 * signature, the 12 MAC tags (vector keys and the core's own session keys),
 * the request frames and the certificate, plain, open, close and status
 * frame sequences. Signatures are compared byte for byte when the backend
 * signs deterministically, verified otherwise; `*deterministic` says which. */
int pv1_objects(char *msg, size_t n, bool *deterministic);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)
/* transport.json then latch.json: the scripted scenarios. */
unsigned pv1_scenario_count(void);
unsigned pv1_transport_count(void);
const char *pv1_scenario_name(unsigned i);

/* What a scenario holds that only the latch glue (package 6b) can check:
 * latch calls, latched boundaries and measurement updates. */
void pv1_scenario_left_for_6b(unsigned i, uint32_t *latch_calls, uint32_t *latched,
			      uint32_t *updates);

/* Replay scenario i through the core: every offer's page (or none), every
 * session-layer call (session_opened, first_pass_done, session_ctl,
 * close_expired with its instant, refused checkpoints and duplicate
 * replies) compared with the vector. */
int pv1_scenario(unsigned i, char *msg, size_t n);
#endif

#ifdef __cplusplus
}
#endif

#endif /* PROV_SET1_RUNNER_H_ */
