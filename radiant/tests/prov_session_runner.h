/* SPDX-License-Identifier: Apache-2.0 */
/*
 * prov_session_runner.h - the differential session vectors against the C
 * device (provenance package 7a).
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 through the reference
 * device (tools/ant_provenance_model.py with tools/ant_provenance_session.py),
 * recorded into prov_session_vectors.h by tools/gen_prov_session_c_vectors.py.
 * Needs the PSA seam (real ECDH, HKDF and signatures, so the session keys
 * and every tag are the reference's), the test hooks (the reference's
 * device-ephemeral keys), the node port and fake_nvm.c.
 *
 * Every function returns 0 when every offered page matched, else 1 with the
 * first mismatch written into `msg`.
 */

#ifndef PROV_SESSION_RUNNER_H_
#define PROV_SESSION_RUNNER_H_

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

unsigned psv_scenario_count(void);
const char *psv_scenario_name(unsigned i);

/* Replay scenario i: every input fed to the C device at its instant, every
 * offered page compared with the reference's, byte for byte. */
int psv_scenario(unsigned i, char *msg, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* PROV_SESSION_RUNNER_H_ */
