/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_provenance_idle.c - the "compiled in, no verifier" goal gate for
 * device provenance, as one script run in radiant.unit (provenance compiled
 * out) and in radiant.unit.provenance / .provenance_psa (compiled in, node
 * port booted and serving, zero requests).
 *
 * Provenance: the provenance run plan's goal gate 2 ("no cost to ordinary
 * users": transmitted bytes identical, zero provenance pages, zero AES and
 * PSA calls, zero lock takes, no flash write after init, no wake-up beyond
 * the measurement update) and docs/radiant-provenance-spec.md 12.1.8 ("Free with no
 * verifier") and 12.3.11 F2.
 *
 * Over 34 s of virtual time (more than the gate's 32 s) an FE-C trainer
 * master emits a message every 250 ms and receives a control page every
 * 1.25 s, each first offered to the provenance intercept as an application's
 * radiant_ant_on_message() would. The digest of every transmitted byte is
 * pinned: the SAME constant in every scenario, so a provenance build that
 * changed one byte of the legacy channel fails here. The glue that will put
 * provenance pages on the channel (packages 2a, 2b, 6b) inherits the script.
 */

#include <zephyr/ztest.h>

#include <string.h>

#include <radiant/radiant_profile_fec_tx.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_sec_provenance.h>

#include "fake_nvm.h"
#include "prov_test_util.h"
#if !defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)
#include "fake_prov_crypto.h"
#endif
extern uint32_t fake_ant_lock_takes;
#if defined(CONFIG_RADIANT_SEC_LOCK_CHECK)
extern uint32_t sec_lock_hook_calls_total;
#endif
#endif

/* FNV-1a over every transmitted body, in order. Pinned from the
 * provenance-off run (radiant.unit). */
#define IDLE_TX_DIGEST 0x9231ce39u

#define IDLE_MESSAGES 136u   /* 34 s at 4 Hz */
#define IDLE_CMD_EVERY 5u

static uint32_t fnv(uint32_t h, const uint8_t *b, size_t n)
{
	for (size_t i = 0u; i < n; i++) {
		h = (h ^ b[i]) * 16777619u;
	}
	return h;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
static int idle_manifest(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES], void *ctx)
{
	ARG_UNUSED(ctx);
	memset(out, 0, RADIANT_SEC_PROV_MANIFEST_BYTES);
	return RADIANT_SEC_OK;
}

static void idle_boot(bool provisioned)
{
	uint8_t pub[33];
	uint8_t cert[120];
	struct radiant_sec_prov_serve_cfg cfg = {
		.channel_id = { 0x34, 0x12, 0x11, 0x05 }, .floor_t = 1u, .budget16 = 4u,
	};

	fake_nvm_wipe();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	if (!provisioned) {
		zassert_equal(radiant_node_provenance_serve(PT_CH, &cfg, idle_manifest, NULL),
			      RADIANT_SEC_ESTATE);
		return;
	}
	zassert_ok(radiant_node_provenance_pubkey(pub));
	pt_cert(cert, pub, 0x03u, 1u);
	zassert_ok(radiant_node_provenance_cert_replace(cert));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_ACTIVE);
	zassert_ok(radiant_node_provenance_serve(PT_CH, &cfg, idle_manifest, NULL));
}
#endif

static void assert_legacy_transmit_digest(bool provisioned)
{
	struct radiant_profile_fec_tx tx;
	struct radiant_profile_fec_tx_cfg cfg;
	uint8_t body[8];
	uint32_t h = 2166136261u;
	uint8_t seq = 0u;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	struct radiant_node_provenance_stats st0;
	struct radiant_node_provenance_stats st1;
	uint32_t stores;
	uint32_t takes;
#if !defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)
	uint32_t crypto;
#endif
#if defined(CONFIG_RADIANT_SEC_LOCK_CHECK)
	uint32_t aes;
#endif

	idle_boot(provisioned);
	/* The window starts after init: init's own writes (key, boot counter)
	 * happen before any channel opens and are not "after init". */
	stores = fake_nvm_store_count();
	takes = fake_ant_lock_takes;
	radiant_node_provenance_get_stats(&st0);
#if !defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)
	crypto = fake_prov_crypto_calls();
#endif
#if defined(CONFIG_RADIANT_SEC_LOCK_CHECK)
	aes = sec_lock_hook_calls_total;
#endif
#else
	ARG_UNUSED(provisioned);
#endif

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
	cfg.caps.max_resistance_n = 2000u;
	cfg.caps.max_resistance_valid = true;
	zassert_equal(radiant_profile_fec_tx_init(&tx, &cfg), 0);

	for (uint32_t m = 0u; m < IDLE_MESSAGES; m++) {
		if (m % IDLE_CMD_EVERY == 0u) {
			/* A controller's page 0x31 (target), acknowledged to us. */
			uint8_t cmd[8] = { 0x31, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x20, 0x03 };

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
			zassert_false(radiant_node_provenance_intercept(PT_CH, cmd, 8u),
				      "the intercept took a control page");
#endif
			radiant_profile_fec_tx_command_answered(&tx, cmd[0], seq++, 0u, cmd + 4);
		}
		(void)radiant_profile_fec_tx_next(&tx, body);
		h = fnv(h, body, sizeof(body));
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		zassert_false(radiant_node_provenance_tx_pending(),
			      "a provenance page became due with no verifier");
#endif
		k_sleep(K_MSEC(250));
	}

	zassert_equal(h, IDLE_TX_DIGEST, "transmitted bytes changed: digest 0x%08x", h);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	radiant_node_provenance_get_stats(&st1);
	zassert_equal(fake_nvm_store_count(), stores, "flash written after init");
	zassert_equal(fake_ant_lock_takes, takes, "api_lock taken with no verifier");
	zassert_equal(st1.lock_takes, st0.lock_takes);
	zassert_equal(st1.jobs, st0.jobs, "the worker ran with no verifier");
	zassert_equal(st1.intercepted, st0.intercepted);
#if !defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)
	zassert_equal(fake_prov_crypto_calls(), crypto, "a crypto (PSA) call with no verifier");
#endif
#if defined(CONFIG_RADIANT_SEC_LOCK_CHECK)
	zassert_equal(sec_lock_hook_calls_total, aes, "an AES call with no verifier");
#endif
	radiant_node_provenance_quiesce();
#endif
}

ZTEST(provenance_idle, test_compiled_in_with_no_verifier_transmits_as_compiled_out)
{
	assert_legacy_transmit_digest(true);
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
ZTEST(provenance_idle, test_unprovisioned_transmits_as_compiled_out)
{
	assert_legacy_transmit_digest(false);
}
#endif

ZTEST_SUITE(provenance_idle, NULL, NULL, NULL, NULL, NULL);
