/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_node_provenance_size_stub.c - TEST ONLY. A stand-in caller for the
 * provenance trainer size row (CONFIG_RADIANT_SEC_PROVENANCE_SIZE_STUB, whose
 * help says why): it references every node-port entry a serving application
 * calls, behind a flag nothing ever sets, so the linker keeps the intercept,
 * the request path and the transmit path and the row measures them. Nothing
 * here ever runs.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12.3 (the entry points are
 * include/radiant/radiant_node_provenance.h's). No protocol logic.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>

#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_provenance.h>

/* Never set. volatile, so the compiler cannot prove the calls dead. */
static volatile bool size_stub_run;

static int size_stub_manifest(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES], void *ctx)
{
	ARG_UNUSED(ctx);
	memset(out, 0, RADIANT_SEC_PROV_MANIFEST_BYTES);
	return RADIANT_SEC_OK;
}

static int size_stub_init(void)
{
	if (size_stub_run) {
		static uint8_t cert[RADIANT_SEC_PROV_CERT_BYTES];
		struct radiant_sec_prov_serve_cfg cfg = { 0 };
		struct radiant_node_provenance_stats st;
		uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES] = { 0 };
		uint8_t pub[RADIANT_SEC_PROV_PUB_C_BYTES];

		(void)radiant_node_provenance_serve(0u, &cfg, size_stub_manifest, NULL);
		(void)radiant_node_provenance_intercept(0u, page, sizeof(page));
		if (radiant_node_provenance_tx_pending() &&
		    radiant_node_provenance_tx_peek(page)) {
			radiant_node_provenance_tx_commit();
		}
		(void)radiant_node_provenance_pubkey(pub);
		(void)radiant_node_provenance_cert_replace(cert);
		(void)radiant_node_provenance_state();
		radiant_node_provenance_get_stats(&st);
		radiant_node_provenance_quiesce();
	}
	return 0;
}

SYS_INIT(size_stub_init, APPLICATION, 99);
