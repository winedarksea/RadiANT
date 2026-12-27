/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_provenance.c - device provenance's core and node port against a fake
 * crypto backend: the boot check, the records, the ANT carriage's transport
 * (reassembly, RESEND, BUSY, pre-emption, rate limits, status frames), the
 * session table and the close transport, and "no flash write under an open
 * channel".
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 (12.1.3, 12.1.6, 12.1.8
 * "Boot check", 12.1.10, 12.3.2-12.3.10). The expected bytes (TBS layouts,
 * frame layouts) are written here from the spec text, not read back from the
 * core. Signatures are the fake's (tests/fake_prov_crypto.c); the real
 * primitives are test_provenance_psa.c's.
 *
 * Runs in radiant.unit.provenance only (CONFIG_RADIANT_SEC_PROVENANCE with
 * the PSA backend off).
 */

#include <zephyr/ztest.h>
#include <zephyr/sys/byteorder.h>

#include <string.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE) && !defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)

#include <radiant/radiant_node_nvm.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_provenance.h>

#include "fake_nvm.h"
#include "fake_prov_crypto.h"
#include "prov_test_util.h"
#include "rx_sweep.h"

extern uint32_t fake_ant_lock_takes;
extern bool fake_ant_radio_open;
bool fake_ant_lock_held(void);

static const uint8_t chan_bp[4] = { 0x34, 0x12, 0x0B, 0x05 };

static uint8_t man_vouch;
static uint32_t man_eagain;
static uint32_t man_calls;
static bool man_locked;
/* The manifest's class (the certificate's equipment type is 1) and its
 * sibling channel ID: by default the FE-C channel beside the Bicycle Power
 * one served here, which the certificate (0x03) permits. */
static uint8_t man_class;
static const uint8_t sib_fec[4] = { 0x34, 0x12, 0x11, 0x05 };
static uint8_t man_sib[4];

static int manifest_fn(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES], void *ctx)
{
	ARG_UNUSED(ctx);
	man_calls++;
	man_locked = fake_ant_lock_held();
	if (man_eagain > 0u) {
		man_eagain--;
		return RADIANT_SEC_EAGAIN;
	}
	for (uint32_t i = 0u; i < RADIANT_SEC_PROV_MANIFEST_BYTES; i++) {
		out[i] = (uint8_t)(0x40u + i);
	}
	out[0] = man_class;   /* class */
	out[1] = man_vouch;   /* vouch */
	memcpy(out + 27, man_sib, 4u);
	return RADIANT_SEC_OK;
}

static uint8_t cert_held[120];

static void settle(void)
{
	k_sleep(K_MSEC(20));
}

/* A factory-fresh device to ACTIVE: first boot generates the key, the
 * certificate is written with the radio quiet, and the reboot finds both. */
static void boot_active_type(uint8_t permitted, uint8_t equipment)
{
	uint8_t pub[33];

	fake_nvm_wipe();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_ok(radiant_node_provenance_pubkey(pub));
	pt_cert(cert_held, pub, permitted, equipment);
	zassert_ok(radiant_node_provenance_cert_replace(cert_held));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_ACTIVE);
}

static void boot_active(uint8_t permitted)
{
	boot_active_type(permitted, 1u);
}

static int serve(uint8_t floor_t, uint8_t budget16)
{
	struct radiant_sec_prov_serve_cfg cfg;

	memset(&cfg, 0, sizeof(cfg));
	memcpy(cfg.channel_id, chan_bp, 4u);
	cfg.floor_t = floor_t;
	cfg.budget16 = budget16;
	return radiant_node_provenance_serve(PT_CH, &cfg, manifest_fn, NULL);
}

static int serve_stateless_scale(void)
{
	struct radiant_sec_prov_serve_cfg cfg;

	memset(&cfg, 0, sizeof(cfg));
	memcpy(cfg.channel_id, (const uint8_t[]){0x34u, 0x12u, 0x77u, 5u}, 4u);
	cfg.floor_t = 0u;
	cfg.budget16 = 9u;
	/* Omit no_sessions: device type 0x77 is intrinsically stateless. */
	return radiant_node_provenance_serve(PT_CH, &cfg, manifest_fn, NULL);
}

static void prov_before(void *f)
{
	ARG_UNUSED(f);
	fake_prov_crypto_reset();
	man_vouch = 0u;
	man_eagain = 0u;
	man_calls = 0u;
	man_class = 1u;
	memcpy(man_sib, sib_fec, sizeof(man_sib));
	boot_active(0x03u);
	zassert_ok(serve(0u, 9u));
	/* Leave a clean status/rate window. */
	k_sleep(K_SECONDS(31));
}

static void prov_after(void *f)
{
	ARG_UNUSED(f);
	fake_ant_radio_open = false;
	radiant_node_provenance_quiesce();
}

ZTEST_SUITE(provenance, NULL, NULL, prov_before, prov_after, NULL);

/* Drain everything, then return the count of pages; pages into `out`. */
static uint8_t pages[512][8];

static uint32_t drain_all(void)
{
	return pt_drain(pages, ARRAY_SIZE(pages));
}

static bool status_of(uint32_t n, uint8_t want_st, uint8_t want_req, uint8_t want_detail)
{
	uint8_t st;
	uint8_t req;
	uint8_t d;

	return pt_find_status(pages, n, &st, &req, &d) && st == want_st &&
	       req == want_req && d == want_detail;
}

static bool any_status(uint32_t n)
{
	uint8_t st;
	uint8_t req;
	uint8_t d;

	return pt_find_status(pages, n, &st, &req, &d);
}

/* The expected cert_hash (12.1.1). */
static void cert_hash(uint8_t out[32])
{
	uint8_t pre[32 + 56];

	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_CERT, pre);
	memcpy(pre + 32, cert_held, 56u);
	fake_prov_crypto_hash(pre, sizeof(pre), out);
}

/* ── Boot check and records ──────────────────────────────────────────── */

ZTEST(provenance, test_first_boot_generates_the_key_and_writes_atk_synchronously)
{
	uint8_t priv[32];
	uint8_t pub[33];

	fake_nvm_wipe();
	fake_prov_crypto_reset();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_equal(fake_prov_crypto_keygens(), 1u);
	/* In NVM by the time init returns: synchronous, before any channel. */
	zassert_true(fake_nvm_peek(RADIANT_NODE_NVM_KEY_PROV_KEY, priv, sizeof(priv)));
	zassert_ok(radiant_node_provenance_pubkey(pub));
	/* No certificate yet: nothing on the air takes a provenance frame. */
	zassert_false(fake_nvm_peek(RADIANT_NODE_NVM_KEY_PROV_CERT, pub, 33u));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_equal(fake_prov_crypto_keygens(), 1u, "a second boot re-rolled the key");
}

ZTEST(provenance, test_scale_rejects_open_and_session_ctl_without_session_state)
{
	uint8_t f[8];
	uint32_t n;

	radiant_node_provenance_quiesce();
	boot_active_type(0x04u, 4u);
	zassert_ok(serve_stateless_scale());
	pt_frame(f, 0u, 16u, RADIANT_SEC_PROV_OP_OPEN_SESSION, 4u, NULL);
	zassert_true(pt_send(f));
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2], 0u));
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
	/* One status per interval (R56/R60): without this wait the second
	 * refusal is suppressed by the limit, not by the scale rule. */
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_STATUS_INTERVAL_S));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 5u, NULL);
	zassert_true(pt_send(f));
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2], 0u));
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
}

ZTEST(provenance, test_the_boot_counter_advances_at_every_active_boot)
{
	uint32_t a;
	uint32_t b;

	zassert_true(fake_nvm_peek_u32(RADIANT_NODE_NVM_KEY_PROV_BOOT, &a));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_ACTIVE);
	zassert_true(fake_nvm_peek_u32(RADIANT_NODE_NVM_KEY_PROV_BOOT, &b));
	zassert_equal(b, a + 1u);
	zassert_equal(radiant_sec_prov_boot_counter(), b);
}

ZTEST(provenance, test_a_certificate_for_another_key_disables_provenance_at_boot)
{
	uint8_t other[33];
	uint8_t cert[120];
	uint8_t f[8];

	memset(other, 0x77, sizeof(other));
	other[0] = 0x02u;
	pt_cert(cert, other, 0x03u, 1u);
	/* Written behind the port's back, as a corrupted or swapped record. */
	zassert_ok(radiant_node_nvm_store(RADIANT_NODE_NVM_KEY_PROV_CERT, cert, sizeof(cert)));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_DISABLED_MISMATCH);
	zassert_equal(serve(0u, 9u), RADIANT_SEC_ESTATE);
	/* Disabled: page 0xF6 goes to the application as any unknown page,
	 * so the legacy channel behaves as with provenance compiled out. */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	zassert_false(pt_send(f));
	zassert_false(radiant_node_provenance_tx_pending());
}

ZTEST(provenance, test_a_malformed_stored_certificate_disables_provenance)
{
	uint8_t cert[120];

	memcpy(cert, cert_held, sizeof(cert));
	cert[0] = 0x02u; /* version */
	zassert_ok(radiant_node_nvm_store(RADIANT_NODE_NVM_KEY_PROV_CERT, cert, sizeof(cert)));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_DISABLED_BAD_CERT);
}

ZTEST(provenance, test_certificate_present_key_absent_is_an_error_never_a_reroll)
{
	uint32_t stores;
	uint8_t priv[32];

	fake_nvm_forget(RADIANT_NODE_NVM_KEY_PROV_KEY);
	fake_nvm_reboot();
	fake_prov_crypto_reset();
	stores = fake_nvm_store_count();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_DISABLED_NO_KEY);
	zassert_equal(fake_prov_crypto_keygens(), 0u);
	zassert_equal(fake_nvm_store_count(), stores, "a disabled boot wrote flash");
	zassert_false(fake_nvm_peek(RADIANT_NODE_NVM_KEY_PROV_KEY, priv, sizeof(priv)));
}

ZTEST(provenance, test_a_read_error_is_not_absent_and_generates_nothing)
{
	fake_nvm_reboot();
	fake_prov_crypto_reset();
	fake_nvm_fail_loads(1u);
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_DISABLED_STORAGE);
	zassert_equal(fake_prov_crypto_keygens(), 0u);
	fake_nvm_fail_loads(0u);
}

ZTEST(provenance, test_a_failed_key_write_disables_and_retries_next_boot)
{
	fake_nvm_wipe();
	fake_nvm_fail_stores(1u);
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_DISABLED_STORAGE);
	fake_nvm_fail_stores(0u);
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
}

ZTEST(provenance, test_a_failed_boot_counter_write_disables)
{
	fake_nvm_reboot();
	fake_nvm_fail_stores(1u);
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_DISABLED_STORAGE);
	fake_nvm_fail_stores(0u);
}

ZTEST(provenance, test_certificate_replacement_is_refused_under_an_open_channel)
{
	uint32_t stores = fake_nvm_store_count();
	uint8_t pub[33];
	uint8_t other[33];
	uint8_t cert[120];

	/* Serving: the radio is live. */
	zassert_equal(radiant_node_provenance_cert_replace(cert_held), RADIANT_SEC_ESTATE);
	zassert_equal(fake_nvm_store_count(), stores);

	radiant_node_provenance_quiesce();
	/* A certificate for another key is refused before it is written. */
	memset(other, 0x66, sizeof(other));
	other[0] = 0x03u;
	pt_cert(cert, other, 0x03u, 1u);
	zassert_equal(radiant_node_provenance_cert_replace(cert), RADIANT_SEC_EBADMAC);
	zassert_equal(fake_nvm_store_count(), stores);
	/* With every channel closed, a reissued certificate for our key is. */
	zassert_ok(radiant_node_provenance_pubkey(pub));
	pt_cert(cert, pub, 0x01u, 1u);
	zassert_ok(radiant_node_provenance_cert_replace(cert));
	zassert_equal(fake_nvm_store_count(), stores + 1u);
}

ZTEST(provenance, test_serving_a_type_outside_the_permitted_set_is_refused)
{
	struct radiant_sec_prov_serve_cfg cfg = { .floor_t = 0u, .budget16 = 9u };

	radiant_node_provenance_quiesce();
	memcpy(cfg.channel_id, chan_bp, 4u);
	cfg.channel_id[2] = 0x78u; /* heart rate is not a provenance target */
	zassert_equal(radiant_node_provenance_serve(PT_CH, &cfg, manifest_fn, NULL),
		      RADIANT_SEC_EINVAL);
	/* A certificate that permits only 0x11 refuses 0x0B. */
	boot_active(0x02u);
	zassert_equal(serve(0u, 9u), RADIANT_SEC_EINVAL);
	cfg.channel_id[2] = 0x11u;
	zassert_ok(radiant_node_provenance_serve(PT_CH, &cfg, manifest_fn, NULL));
}

/* ── GET_CERT, segmentation, RESEND ──────────────────────────────────── */

ZTEST(provenance, test_get_cert_sends_the_certificate_in_21_frames_once_each_in_order)
{
	uint8_t f[8];
	struct pt_obj o;
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	zassert_true(pt_send(f));
	n = drain_all();
	zassert_equal(n, 21u);
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CERT);
	for (uint32_t i = 0u; i < n; i++) {
		zassert_equal(pages[i][1] & 0x1Fu, i, "frames out of index order");
		zassert_true(pt_obj_feed(&o, pages[i]));
	}
	zassert_true(pt_obj_done(&o));
	zassert_equal(o.len, 120u);
	zassert_equal(o.subtype, 0x00u);
	zassert_mem_equal(o.b, cert_held, 120u);
	/* The last frame's padding is zero. */
	zassert_equal(pages[20][7], 0x00u);
}

ZTEST(provenance, test_resend_re_sends_exactly_the_named_frames_in_index_order)
{
	uint8_t f[8];
	uint8_t pl[5] = {0};
	uint8_t toggle;
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	n = drain_all();
	zassert_equal(n, 21u);
	toggle = (pages[0][1] >> 5) & 1u;
	/* Frames 3, 7 and 20 missing. */
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) | (toggle << 5));
	pl[1] = (uint8_t)(1u << 3 | 1u << 7);
	pl[2] = 0u;
	pl[3] = (uint8_t)(1u << (20 - 16));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 2u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_equal(n, 3u);
	zassert_equal(pages[0][1] & 0x1Fu, 3u);
	zassert_equal(pages[1][1] & 0x1Fu, 7u);
	zassert_equal(pages[2][1] & 0x1Fu, 20u);
}

ZTEST(provenance, test_an_exact_repeat_of_a_resend_counts_once_and_the_cap_rate_limits)
{
	uint8_t f[8];
	uint8_t pl[5] = {0};
	uint8_t toggle;
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	(void)drain_all();
	toggle = (pages[0][1] >> 5) & 1u;
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) | (toggle << 5));
	pl[1] = 0x01u;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 2u, pl);
	(void)pt_send(f);
	(void)pt_send(f); /* lost ACK: the same frame again */
	zassert_equal(drain_all(), 1u, "an exact repeat re-sent twice");
	/* Three more distinct RESENDs reach the cap of 4 ... */
	for (uint8_t t = 3u; t <= 5u; t++) {
		pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, t, pl);
		(void)pt_send(f);
		zassert_equal(drain_all(), 1u);
	}
	/* ... and the fifth is RATE_LIMITED. */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 6u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_RATE_LIMITED, f[2], 255u));
}

ZTEST(provenance, test_a_new_request_pre_empts_holding_and_resend_then_finds_nothing)
{
	uint8_t f[8];
	uint8_t pl[5] = {0};
	uint8_t toggle;
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	(void)drain_all();
	toggle = (pages[0][1] >> 5) & 1u;
	/* HOLDING now; a new request takes over at once. */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 2u, NULL);
	(void)pt_send(f);
	n = drain_all();
	zassert_equal(n, 21u, "a held object made a new request wait");
	zassert_not_equal((pages[0][1] >> 5) & 1u, toggle, "the toggle did not flip");
	/* A RESEND naming the dropped object: NOT_SUPPORTED, detail 2. */
	k_sleep(K_SECONDS(3));
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) | (toggle << 5));
	pl[1] = 0x01u;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 3u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_NOT_HELD));
}

ZTEST(provenance, test_a_new_request_during_sending_gets_busy)
{
	uint8_t f[8];
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	n = pt_drain(pages, 5u);           /* part of the first pass */
	zassert_equal(n, 5u);
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 2u, NULL);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_BUSY, f[2], 0u));
	zassert_equal(n, 16u + 1u, "BUSY disturbed the object in SENDING");
}

ZTEST(provenance, test_an_exact_repeat_of_the_starting_request_starts_nothing)
{
	uint8_t f[8];

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	(void)pt_drain(pages, 3u);
	(void)pt_send(f);                  /* lost ACK: repeated */
	zassert_equal(drain_all(), 18u, "a repeat restarted or got BUSY");
	(void)pt_send(f);                  /* while held: still nothing */
	zassert_equal(drain_all(), 0u);
}

ZTEST(provenance, test_holding_ends_after_the_hold_and_resend_then_gets_not_held)
{
	uint8_t f[8];
	uint8_t pl[5] = {0};
	uint8_t toggle;
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	(void)drain_all();
	toggle = (pages[0][1] >> 5) & 1u;
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_HOLD_S + 1));
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) | (toggle << 5));
	pl[1] = 0x01u;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 2u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_NOT_HELD));
}

/* ── GET_STATEMENT, reassembly ───────────────────────────────────────── */

static void expect_plain_statement(const struct pt_obj *o, const uint8_t nonce[16],
				   uint8_t vouch, uint32_t stmt_ctr)
{
	uint8_t tbs[140];
	uint8_t sig[64];
	uint8_t priv[32];
	uint8_t man[54];

	zassert_true(pt_obj_done(o));
	zassert_equal(o->len, 118u);
	zassert_equal(o->subtype, 0x00u);
	manifest_fn(man, NULL);
	man[1] = vouch;
	man[3] = (uint8_t)radiant_sec_prov_boot_counter();
	man[4] = (uint8_t)(radiant_sec_prov_boot_counter() >> 8);
	man[5] = 0u;
	man[6] = 0u;
	man[7] = (uint8_t)stmt_ctr;
	man[8] = (uint8_t)(stmt_ctr >> 8);
	man[9] = 0u;
	man[10] = 0u;
	zassert_mem_equal(o->b, man, 54u, "manifest");
	/* TBS_plain = label || cert_hash || channel_id || 0x00 || 0x02 || nonce
	 * || manifest (12.1.6). */
	radiant_sec_prov_label(vouch == 0u ? RADIANT_SEC_PROV_LABEL_STMT
					   : RADIANT_SEC_PROV_LABEL_STMT_NEG, tbs);
	cert_hash(tbs + 32);
	memcpy(tbs + 64, chan_bp, 4u);
	tbs[68] = 0x00u;
	tbs[69] = 0x02u;
	memcpy(tbs + 70, nonce, 16u);
	memcpy(tbs + 86, man, 54u);
	fake_prov_crypto_loaded_priv(priv);
	fake_prov_crypto_sig_for(priv, tbs, sizeof(tbs), sig);
	zassert_mem_equal(o->b + 54, sig, 64u, "signature is not over TBS_plain");
}

ZTEST(provenance, test_get_statement_signs_tbs_plain_and_sends_manifest_and_signature)
{
	static const uint8_t nonce[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
	struct pt_obj o;
	uint32_t n;
	uint32_t ctr = radiant_sec_prov_statement_counter();

	pt_get_statement(1u, nonce);
	settle();
	n = drain_all();
	zassert_equal(n, 20u);
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		zassert_true(pt_obj_feed(&o, pages[i]));
	}
	zassert_true(man_locked, "the manifest was taken without the lock");
	expect_plain_statement(&o, nonce, 0u, ctr + 1u);
}

ZTEST(provenance, test_a_negative_manifest_is_signed_under_the_negative_label)
{
	static const uint8_t nonce[16] = { 0xAA };
	struct pt_obj o;
	uint32_t n;
	uint32_t ctr = radiant_sec_prov_statement_counter();

	man_vouch = 0x01u; /* simulated source */
	pt_get_statement(1u, nonce);
	settle();
	n = drain_all();
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	expect_plain_statement(&o, nonce, 0x01u, ctr + 1u);
}

ZTEST(provenance, test_duplicated_request_frames_are_accepted_idempotently)
{
	static const uint8_t nonce[16] = { 9, 9, 9 };
	uint8_t pl[20] = {0};
	struct pt_obj o;
	uint32_t n;
	uint32_t ctr = radiant_sec_prov_statement_counter();
	uint32_t signs = fake_prov_crypto_signs();

	memcpy(pl + 4, nonce, 16u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 0u, 0u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 0u, 1u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 1u, 2u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 2u, 3u);
	settle();
	n = drain_all();
	zassert_equal(n, 20u);
	zassert_false(any_status(n));
	zassert_equal(fake_prov_crypto_signs(), signs + 1u, "one request, one signature");
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	expect_plain_statement(&o, nonce, 0u, ctr + 1u);
}

ZTEST(provenance, test_frames_out_of_order_still_reassemble)
{
	static const uint8_t nonce[16] = { 7 };
	uint8_t pl[20] = {0};
	struct pt_obj o;
	uint32_t n;
	uint32_t ctr = radiant_sec_prov_statement_counter();

	memcpy(pl + 4, nonce, 16u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 0u, 0u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 2u, 3u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 1u, 1u);
	settle();
	n = drain_all();
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	expect_plain_statement(&o, nonce, 0u, ctr + 1u);
}

ZTEST(provenance, test_interleaved_requesters_are_never_merged_the_second_gets_busy)
{
	static const uint8_t na[16] = { 0xA1 };
	static const uint8_t nb[16] = { 0xB2 };
	uint8_t pa[20] = {0};
	uint8_t pb[20] = {0};
	struct pt_obj o;
	uint32_t n;
	uint32_t ctr = radiant_sec_prov_statement_counter();

	memcpy(pa + 4, na, 16u);
	memcpy(pb + 4, nb, 16u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pa, 0u, 1u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 2u, 4u, pb, 0u, 1u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pa, 2u, 2u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 2u, 4u, pb, 2u, 3u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pa, 3u, 3u);
	settle();
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_BUSY,
			       (RADIANT_SEC_PROV_OP_GET_STATEMENT << 4) | 2u, 0u));
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	/* The first requester's nonce, whole: no frame of B leaked in. */
	expect_plain_statement(&o, na, 0u, ctr + 1u);
}

ZTEST(provenance, test_a_partial_request_times_out_and_frees_the_buffer)
{
	static const uint8_t na[16] = { 0xA1 };
	static const uint8_t nb[16] = { 0xB2 };
	uint8_t pa[20] = {0};
	uint8_t pb[20] = {0};
	struct radiant_sec_prov_stats st;
	struct pt_obj o;
	uint32_t n;
	uint32_t ctr = radiant_sec_prov_statement_counter();

	memcpy(pa + 4, na, 16u);
	memcpy(pb + 4, nb, 16u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pa, 0u, 2u);
	k_sleep(K_MSEC(RADIANT_SEC_PROV_PARTIAL_MS + 100));
	/* The old request's last frame alone completes nothing ... */
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pa, 3u, 3u);
	settle();
	zassert_equal(drain_all(), 0u);
	radiant_sec_prov_get_stats(&st);
	zassert_true(st.partial_timeouts >= 1u);
	/* ... and another requester gets the buffer without BUSY. */
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 2u, 4u, pb, 0u, 3u);
	settle();
	n = drain_all();
	zassert_false(any_status(n));
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	expect_plain_statement(&o, nb, 0u, ctr + 1u);
}

ZTEST(provenance, test_a_late_repeat_of_the_final_frame_creates_nothing)
{
	static const uint8_t nonce[16] = { 5 };
	uint8_t pl[20] = {0};
	uint32_t signs;

	memcpy(pl + 4, nonce, 16u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 0u, 3u);
	settle();
	zassert_equal(drain_all(), 20u);
	signs = fake_prov_crypto_signs();
	/* Inside 10 s of completion the same (op, transfer id) is ignored
	 * outright: no new request, not even a RATE_LIMITED answer. */
	k_sleep(K_SECONDS(3));
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 3u, 3u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 0u, 3u);
	settle();
	zassert_equal(fake_prov_crypto_signs(), signs, "a late repeat signed again");
	zassert_equal(drain_all(), 0u, "a late repeat produced pages");
}

/* ── Refusals ────────────────────────────────────────────────────────── */

ZTEST(provenance, test_an_unknown_op_gets_not_supported_and_nothing_else)
{
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
	/* Op 6 is GET_SEGMENTS there (test_prov_lobj.c). */
	static const uint8_t ops[] = { 0u, 7u, 9u, 15u };
#else
	/* Op 6 (GET_SEGMENTS, 12.3.16) is unknown without large objects. */
	static const uint8_t ops[] = { 0u, 6u, 7u, 9u, 15u };
#endif
	uint32_t ctr = radiant_sec_prov_statement_counter();
	uint32_t calls = fake_prov_crypto_calls();
	uint8_t f[8];
	uint32_t n;

	for (uint32_t i = 0u; i < ARRAY_SIZE(ops); i++) {
		pt_frame(f, 0u, 1u, ops[i], 1u, NULL);
		zassert_true(pt_send(f));
		n = drain_all();
		zassert_equal(n, 1u, "op %u: more than the status frame", ops[i]);
		zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
				       RADIANT_SEC_PROV_NS_UNKNOWN_OP));
		k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_STATUS_INTERVAL_S));
	}
	zassert_equal(radiant_sec_prov_statement_counter(), ctr);
	zassert_equal(fake_prov_crypto_calls(), calls, "an unknown op reached the crypto");
	for (uint8_t s = 0u; s < 2u; s++) {
		zassert_equal(radiant_sec_prov_slot_state(s), RADIANT_SEC_PROV_SLOT_FREE);
	}
}

ZTEST(provenance, test_reserved_bits_and_count_mismatch_are_malformed)
{
	uint8_t f[8];
	uint8_t pl[5] = { 0, 0, 0, 0, 1 };
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, pl); /* reserved byte */
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_MALFORMED));
	zassert_equal(n, 1u);
	k_sleep(K_SECONDS(3));
	pt_frame(f, 0u, 3u, RADIANT_SEC_PROV_OP_GET_STATEMENT, 2u, NULL); /* count 3 */
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_MALFORMED));
	k_sleep(K_SECONDS(3));
	/* GET_STATEMENT's four reserved bytes. */
	{
		uint8_t p20[20] = { 0, 0, 1, 0 };

		pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 3u, 4u, p20, 0u, 3u);
		settle();
		n = drain_all();
		zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED,
				       (RADIANT_SEC_PROV_OP_GET_STATEMENT << 4) | 3u,
				       RADIANT_SEC_PROV_NS_MALFORMED));
		zassert_equal(n, 1u);
	}
}

ZTEST(provenance, test_not_a_provenance_frame_is_left_to_the_application)
{
	uint8_t f[8] = { 0x31, 0, 0, 0, 0, 0, 0, 0x64 }; /* an FE-C command */
	uint32_t takes = fake_ant_lock_takes;

	zassert_false(radiant_node_provenance_intercept(PT_CH, f, 8u));
	zassert_equal(fake_ant_lock_takes, takes, "an ordinary page took the lock");
	f[0] = 0xF6u;
	zassert_false(radiant_node_provenance_intercept(PT_CH + 1u, f, 8u),
		      "a non-serving channel's 0xF6 was taken");
}

/* ── Rate limits (12.3.10) ───────────────────────────────────────────── */

ZTEST(provenance, test_one_signature_per_interval_then_rate_limited_with_seconds)
{
	static const uint8_t nonce[16] = { 1 };
	uint32_t n;

	pt_get_statement(1u, nonce);
	settle();
	(void)drain_all();
	k_sleep(K_SECONDS(3));
	pt_get_statement(2u, nonce);
	settle();
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_RATE_LIMITED,
			       (RADIANT_SEC_PROV_OP_GET_STATEMENT << 4) | 2u,
			       CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S - 3));
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S));
	pt_get_statement(3u, nonce);
	settle();
	zassert_equal(drain_all(), 20u);
}

ZTEST(provenance, test_status_frames_are_limited_and_the_request_goes_unanswered)
{
	uint8_t f[8];
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;

	radiant_sec_prov_get_stats(&a);
	pt_frame(f, 0u, 1u, 9u, 1u, NULL);
	(void)pt_send(f);
	pt_frame(f, 0u, 1u, 9u, 2u, NULL);
	(void)pt_send(f);
	zassert_equal(drain_all(), 1u, "two status frames inside the limit");
	radiant_sec_prov_get_stats(&b);
	zassert_equal(b.status_suppressed, a.status_suppressed + 1u);
}

ZTEST(provenance, test_the_request_frame_bucket_drops_a_flood_but_never_session_control)
{
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;
	uint8_t f[8];

	radiant_sec_prov_get_stats(&a);
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	for (uint32_t i = 0u; i < CONFIG_RADIANT_SEC_PROVENANCE_REQ_BURST + 8u; i++) {
		(void)pt_send(f);
	}
	radiant_sec_prov_get_stats(&b);
	zassert_equal(b.frames_dropped - a.frames_dropped, 8u);
	/* The bucket is empty; session control is still processed. */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 1u, NULL);
	(void)pt_send(f);
	radiant_sec_prov_get_stats(&a);
	zassert_equal(a.frames_dropped, b.frames_dropped);
	zassert_equal(a.ctl_dropped, b.ctl_dropped + 1u);
	(void)drain_all();
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
/* 12.7: a Bluetooth request is one charge to the request-frame bucket (four
 * tokens for a multi-frame request, one otherwise, session control free).
 * Charged per synthesised ANT frame, a 16-frame OPEN arriving in one instant
 * overran the burst and was dropped mid-reassembly with no status (bench
 * 2026-12-01: the session never opened). */
ZTEST(provenance, test_ble_request_is_one_bucket_charge)
{
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;
	uint8_t f[8];
	uint8_t body[80] = { 0 };

	BUILD_ASSERT(CONFIG_RADIANT_SEC_PROVENANCE_REQ_BURST >= 8,
		     "the case needs room for four spare tokens");
	/* Leave four tokens: the OPEN's 16 frames charged one by one would
	 * need sixteen. */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	for (uint32_t i = 0u; i < CONFIG_RADIANT_SEC_PROVENANCE_REQ_BURST - 4u; i++) {
		(void)pt_send(f);
	}
	radiant_sec_prov_get_stats(&a);
	zassert_equal(radiant_node_provenance_ble_request(RADIANT_SEC_PROV_OP_OPEN_SESSION,
							  2u, body, 80u),
		      RADIANT_SEC_OK);
	radiant_sec_prov_get_stats(&b);
	zassert_equal(b.frames_dropped, a.frames_dropped, "no synthesised frame dropped");
	zassert_equal(b.frames_in - a.frames_in, 16u, "all 16 frames reached the parser");

	/* The bucket is empty: the next request is refused whole, and the
	 * caller is told (the GATT write fails) instead of a silent drop. */
	zassert_equal(radiant_node_provenance_ble_request(RADIANT_SEC_PROV_OP_GET_CERT,
							  3u, body, 5u),
		      RADIANT_SEC_EAGAIN);
	radiant_sec_prov_get_stats(&a);
	zassert_equal(a.frames_in, b.frames_in);
	zassert_equal(a.frames_dropped, b.frames_dropped + 1u);

	/* Session control is never charged, so a close is never refused
	 * (12.3.10). */
	zassert_equal(radiant_node_provenance_ble_request(RADIANT_SEC_PROV_OP_SESSION_CTL,
							  4u, body, 5u),
		      RADIANT_SEC_OK);
	radiant_sec_prov_get_stats(&b);
	zassert_equal(b.frames_in, a.frames_in + 1u);
	zassert_equal(b.frames_dropped, a.frames_dropped);
	(void)drain_all();
}
#endif

/* ── Sessions ────────────────────────────────────────────────────────── */

static uint8_t vkey[64];
static const uint8_t ctx15[15] = { 0xC0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };

static void open_session(uint8_t tid, uint8_t t)
{
	for (uint32_t i = 0u; i < 64u; i++) {
		vkey[i] = (uint8_t)(i + tid);
	}
	pt_open(tid, vkey, t, ctx15);
	settle();
}

ZTEST(provenance, test_an_identity_verifier_key_is_refused_before_any_work)
{
	uint8_t zero[64] = {0};
	uint32_t calls = fake_prov_crypto_calls();
	uint32_t n;

	pt_open(1u, zero, 3u, ctx15);
	settle();
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED,
			       (RADIANT_SEC_PROV_OP_OPEN_SESSION << 4) | 1u,
			       RADIANT_SEC_PROV_NS_MALFORMED));
	zassert_equal(n, 1u);
	zassert_equal(fake_prov_crypto_calls(), calls);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
}

ZTEST(provenance, test_an_off_curve_verifier_key_is_refused_and_nothing_is_signed)
{
	uint8_t bad[64];
	uint32_t signs = fake_prov_crypto_signs();
	uint32_t n;

	memset(bad, 0x12, sizeof(bad));
	bad[63] = FAKE_PROV_OFF_CURVE;
	pt_open(1u, bad, 3u, ctx15);
	settle();
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED,
			       (RADIANT_SEC_PROV_OP_OPEN_SESSION << 4) | 1u,
			       RADIANT_SEC_PROV_NS_MALFORMED));
	zassert_equal(n, 1u);
	zassert_equal(fake_prov_crypto_signs(), signs, "signed for an off-curve key");
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
}

ZTEST(provenance, test_an_open_sends_the_opening_statement_then_the_slot_is_open)
{
	struct pt_obj o;
	uint32_t n;

	open_session(1u, 3u);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPENING);
	/* The session exists from its signing (12.1.10): K_d2v MACs the state
	 * notices raised during the first pass (R67), but no control frame is
	 * taken until the slot is OPEN (rule 6), so K_v2d is not usable yet. */
	zassert_not_null(radiant_sec_prov_slot_k_d2v(0u), "K_d2v from the signing");
	zassert_is_null(radiant_sec_prov_slot_k_v2d(0u),
			"K_v2d usable before the first pass ended");
	n = pt_drain(pages, 25u);
	zassert_equal(n, 25u);
	/* No checkpoint before the verifier can check them: still OPENING
	 * with one frame to go (12.3.6). */
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPENING);
	n += pt_drain(pages + n, 10u);
	zassert_equal(n, 26u);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN);
	zassert_not_null(radiant_sec_prov_slot_k_d2v(0u));
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		zassert_true(pt_obj_feed(&o, pages[i]));
	}
	zassert_true(pt_obj_done(&o));
	zassert_equal(o.len, 152u);
	zassert_equal(o.subtype, 0x01u);
	zassert_equal(o.b[54], 0x03u, "device_eph_pub prefix");
	/* session_byte: slot 0, granted T code 3. */
	zassert_equal(o.b[87], (uint8_t)(0u | (3u << 1)));
}

ZTEST(provenance, test_admission_grants_the_floor_raises_t_to_fit_and_says_slots_full)
{
	struct pt_obj o;
	uint32_t n;

	/* FE-C-like carriage: floor T code 1, budget 4/16. */
	radiant_node_provenance_quiesce();
	zassert_ok(serve(1u, 4u));
	k_sleep(K_SECONDS(31));
	open_session(1u, 0u);           /* asks 2 s, gets 4 s (load 4) */
	n = drain_all();
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	zassert_equal(o.b[87] >> 1, 1u, "floor not applied");
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	/* The budget is spent: even T code 3 does not fit. */
	open_session(2u, 3u);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_SLOTS_FULL,
			       (RADIANT_SEC_PROV_OP_OPEN_SESSION << 4) | 2u, 0u));
	zassert_equal(radiant_sec_prov_slot_state(1u), RADIANT_SEC_PROV_SLOT_FREE);
}

ZTEST(provenance, test_session_opens_are_rate_limited)
{
	uint32_t n;

	open_session(1u, 3u);
	(void)drain_all();
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S + 1));
	open_session(2u, 3u);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_RATE_LIMITED,
			       (RADIANT_SEC_PROV_OP_OPEN_SESSION << 4) | 2u,
			       CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S -
			       CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S - 1));
	zassert_equal(radiant_sec_prov_slot_state(1u), RADIANT_SEC_PROV_SLOT_FREE);
}

ZTEST(provenance, test_session_control_for_a_slot_with_no_session_is_dropped)
{
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;
	uint8_t f[8];
	uint8_t pl[5] = { 0x80 | 0x01, 1, 2, 3, 4 };

	radiant_sec_prov_get_stats(&a);
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 1u, pl);
	zassert_true(pt_send(f));
	zassert_equal(drain_all(), 0u, "a control frame for no session was answered");
	radiant_sec_prov_get_stats(&b);
	zassert_equal(b.ctl_dropped, a.ctl_dropped + 1u);
}

static void open_and_finish(uint8_t tid, uint8_t slot_expect)
{
	open_session(tid, 3u);
	(void)drain_all();
	zassert_equal(radiant_sec_prov_slot_state(slot_expect), RADIANT_SEC_PROV_SLOT_OPEN);
}

static const uint8_t tail0[9] = { 0, 1, 2, 3, 4, 0xF0, 0x10, 0, 0 };

static void accept_close(uint8_t slot)
{
	uint8_t man[54];

	manifest_fn(man, NULL);
	zassert_ok(radiant_sec_prov_close_accept(k_uptime_get_32(), slot, man, tail0));
}

/* The slot's start notice (type 1, end_reason 0), one copy, sent: the
 * slot's checkpoints may follow (12.3.6, ruling R58). */
static void send_start_notice(uint8_t slot)
{
	uint8_t n[8] = { 0xF5, (uint8_t)(0x80u | ((slot & 1u) << 6) | (1u << 4)), 0, 0, 9, 9, 9, 9 };

	zassert_ok(radiant_sec_prov_start_notice_post(slot, n, 1u));
	zassert_equal(drain_all(), 1u);
}

ZTEST(provenance, test_a_close_pre_empts_an_object_being_sent_which_then_resumes)
{
	uint8_t f[8];
	struct pt_obj cert;
	struct pt_obj close;
	uint32_t n;
	uint32_t first_close = 0xFFFFFFFFu;

	open_and_finish(1u, 0u);
	k_sleep(K_SECONDS(3));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 2u, NULL);
	(void)pt_send(f);
	n = pt_drain(pages, 6u);       /* the certificate is SENDING */
	zassert_equal(n, 6u);
	accept_close(0u);
	settle();
	n += pt_drain(pages + n, ARRAY_SIZE(pages) - n);
	zassert_equal(n, 21u + 22u);
	pt_obj_init(&cert, RADIANT_SEC_PROV_KIND_CERT);
	pt_obj_init(&close, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 0u; i < n; i++) {
		if (pt_obj_feed(&close, pages[i]) && first_close == 0xFFFFFFFFu) {
			first_close = i;
		}
		(void)pt_obj_feed(&cert, pages[i]);
	}
	zassert_equal(first_close, 6u, "the close did not go first");
	/* The close's 22 frames run back to back, then the certificate resumes
	 * from frame 6, not from 0. */
	zassert_equal(pages[6u + 22u][1] & 0x1Fu, 6u);
	zassert_true(pt_obj_done(&cert));
	zassert_true(pt_obj_done(&close));
	zassert_equal(close.len, 127u);
	zassert_equal(close.subtype, 0x02u);
	zassert_mem_equal(close.b + 54, tail0, 9u);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_HELD);
}

ZTEST(provenance, test_a_held_close_survives_a_probe_and_resend_still_returns_it)
{
	uint8_t f[8];
	uint8_t pl[5] = {0};
	struct pt_obj close;
	uint8_t toggle;
	uint32_t n;

	open_and_finish(1u, 0u);
	accept_close(0u);
	settle();
	n = drain_all();
	zassert_equal(n, 22u);
	toggle = (pages[0][1] >> 5) & 1u;
	/* A GET_CERT probe pre-empts the shared buffer ... */
	k_sleep(K_SECONDS(3));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 2u, NULL);
	(void)pt_send(f);
	zassert_equal(drain_all(), 21u);
	/* ... and a RESEND naming slot 0's close is still served (12.3.6). */
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_CLOSE << 6) | (toggle << 5) | (0u << 4));
	pl[1] = 0xFFu;
	pl[2] = 0xFFu;
	pl[3] = 0x3Fu;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 3u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_equal(n, 22u);
	pt_obj_init(&close, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 0u; i < n; i++) {
		zassert_true(pt_obj_feed(&close, pages[i]));
	}
	zassert_true(pt_obj_done(&close));
	/* The same RESEND for slot 1 finds nothing there. */
	k_sleep(K_SECONDS(3));
	pl[0] |= 0x10u;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 4u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_NOT_HELD));
}

ZTEST(provenance, test_a_close_queues_behind_the_other_slots_close)
{
	struct pt_obj c0;
	struct pt_obj c1;
	uint32_t n;

	open_and_finish(1u, 0u);
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_and_finish(2u, 1u);
	accept_close(0u);
	settle();
	n = pt_drain(pages, 4u);
	accept_close(1u);
	settle();
	n += pt_drain(pages + n, ARRAY_SIZE(pages) - n);
	zassert_equal(n, 44u);
	/* Slot 0's close completes its first pass before slot 1's starts. */
	pt_obj_init(&c0, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 0u; i < 22u; i++) {
		zassert_equal(pages[i][1] & 0x1Fu, i);
	}
	pt_obj_init(&c1, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 22u; i < 44u; i++) {
		zassert_equal(pages[i][1] & 0x1Fu, i - 22u);
	}
	zassert_not_equal((pages[0][1] >> 5) & 1u, (pages[22][1] >> 5) & 1u);
}

ZTEST(provenance, test_a_slot_is_not_reused_while_its_close_is_held_until_released)
{
	uint32_t n;

	/* One slot only in use; fill slot 1 too so the device is full. */
	open_and_finish(1u, 0u);
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_and_finish(2u, 1u);
	accept_close(0u);
	settle();
	(void)drain_all();
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_HELD);
	zassert_is_null(radiant_sec_prov_slot_k_d2v(0u));
	zassert_not_null(radiant_sec_prov_slot_k_v2d(0u), "K_v2d must outlive the close");
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_session(3u, 3u);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_SLOTS_FULL,
			       (RADIANT_SEC_PROV_OP_OPEN_SESSION << 4) | 3u, 0u),
		     "a held close's slot was reused");
	/* The release (verified by the session layer) frees it at once. */
	zassert_ok(radiant_sec_prov_slot_release(0u));
	zassert_is_null(radiant_sec_prov_slot_k_v2d(0u));
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_and_finish(4u, 0u);
}

ZTEST(provenance, test_a_held_close_frees_its_slot_after_five_minutes)
{
	open_and_finish(1u, 0u);
	accept_close(0u);
	settle();
	(void)drain_all();
	k_sleep(K_MSEC(RADIANT_SEC_PROV_CLOSE_HOLD_MS + 1000));
	{
		uint8_t pg[8];

		/* Housekeeping runs on the next look at the core. */
		(void)radiant_sec_prov_tx_peek(k_uptime_get_32(), pg);
	}
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
	zassert_is_null(radiant_sec_prov_slot_k_v2d(0u));
}

ZTEST(provenance, test_the_statement_counter_orders_open_statement_and_close)
{
	uint8_t f[8];
	struct pt_obj o;
	struct pt_obj c;
	uint32_t n;
	uint32_t ctr_open;
	uint32_t ctr_close;

	open_session(1u, 3u);
	n = drain_all();
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	ctr_open = (uint32_t)o.b[7] | ((uint32_t)o.b[8] << 8);
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S + 1));
	{
		static const uint8_t nonce[16] = { 3 };

		pt_get_statement(2u, nonce);
		settle();
		(void)drain_all();
	}
	accept_close(0u);
	settle();
	n = drain_all();
	pt_obj_init(&c, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&c, pages[i]);
	}
	ctr_close = (uint32_t)c.b[7] | ((uint32_t)c.b[8] << 8);
	zassert_equal(ctr_close, ctr_open + 2u);
	ARG_UNUSED(f);
}

ZTEST(provenance, test_a_close_is_never_busy_and_never_rate_limited)
{
	static const uint8_t nonce[16] = { 4 };

	open_and_finish(1u, 0u);
	/* A statement signed a moment ago: the signature limit is spent and
	 * its object is SENDING. */
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S + 1));
	pt_get_statement(2u, nonce);
	settle();
	(void)pt_drain(pages, 2u);
	accept_close(0u);
	settle();
	zassert_equal(drain_all(), 18u + 22u);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_HELD);
}

/* ── Page sharing (12.3.7, 12.3.8) ───────────────────────────────────── */

ZTEST(provenance, test_a_pending_transfer_gets_at_least_one_provenance_slot_in_three)
{
	uint8_t f[8];
	uint8_t ck[8] = { 0xF5, 0x01, 2, 3, 4, 5, 6, 7 };
	uint8_t page[8];
	uint32_t run = 0u;

	open_and_finish(1u, 0u);
	send_start_notice(0u);
	k_sleep(K_SECONDS(3));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 2u, NULL);
	(void)pt_send(f);
	for (uint32_t i = 0u; i < 60u; i++) {
		/* A checkpoint always waiting: the worst case for the share. */
		zassert_ok(radiant_sec_prov_checkpoint_post(0u, ck));
		zassert_true(radiant_node_provenance_tx_peek(page));
		radiant_node_provenance_tx_commit();
		if (page[0] == 0xF5u) {
			run++;
			zassert_true(run <= 2u, "three checkpoints in a row with a transfer pending");
		} else {
			run = 0u;
		}
	}
}

ZTEST(provenance, test_echo_and_final_go_before_notices_objects_and_replies)
{
	uint8_t a[8] = { 0xF5, 0x80 | 0x20, 1 };   /* echo */
	uint8_t b[8] = { 0xF5, 0x80, 2 };          /* notice */
	const uint8_t c[8] = { 0xF5, 0x80, 3 };          /* duplicate reply */
	uint32_t n;

	zassert_ok(radiant_sec_prov_dup_reply_post(k_uptime_get_32(), 0u, &c, 1u, 1u));
	zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, b, 1u));
	zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_ECHO_FINAL, a, 2u));
	n = drain_all();
	zassert_equal(n, 4u);
	zassert_equal(pages[0][2], 1u);
	zassert_equal(pages[1][2], 1u);
	zassert_equal(pages[2][2], 2u);
	zassert_equal(pages[3][2], 3u);
}

ZTEST(provenance, test_a_peek_without_commit_leaks_nothing)
{
	uint8_t f[8];
	uint8_t p1[8];
	uint8_t p2[8];

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	zassert_true(radiant_node_provenance_tx_peek(p1));
	/* The slot was refused: the next claim offers the same page. */
	zassert_true(radiant_node_provenance_tx_peek(p2));
	zassert_mem_equal(p1, p2, 8u);
	zassert_equal(drain_all(), 21u);
}

ZTEST(provenance, test_a_newer_checkpoint_replaces_the_unsent_older_one)
{
	uint8_t c1[8] = { 0xF5, 1 };
	uint8_t c2[8] = { 0xF5, 2 };

	open_and_finish(1u, 0u);
	send_start_notice(0u);
	zassert_ok(radiant_sec_prov_checkpoint_post(0u, c1));
	zassert_ok(radiant_sec_prov_checkpoint_post(0u, c2));
	zassert_equal(drain_all(), 1u);
	zassert_equal(pages[0][1], 2u);
}

/* ── The signing wait and the worker ─────────────────────────────────── */

ZTEST(provenance, test_the_worker_waits_for_the_manifest_then_signs)
{
	static const uint8_t nonce[16] = { 8 };

	man_eagain = 3u;
	pt_get_statement(1u, nonce);
	k_sleep(K_MSEC(200));
	zassert_equal(man_eagain, 0u);
	zassert_equal(drain_all(), 20u);
}

/* Ruling R83: a failed signature and its one retry both failed - the
 * request goes unanswered, both counter values are spent, and the device is
 * free for the next request. */
ZTEST(provenance, test_a_failed_signature_answers_nothing_and_frees_the_device)
{
	static const uint8_t nonce[16] = { 8 };
	uint32_t ctr = radiant_sec_prov_statement_counter();
	uint8_t f[8];

	fake_prov_crypto_fail_signs(2u);
	pt_get_statement(1u, nonce);
	settle();
	zassert_equal(drain_all(), 0u);
	zassert_equal(radiant_sec_prov_statement_counter(), ctr + 2u,
		      "a failed signature and its retry each spend a counter value");
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 2u, NULL);
	(void)pt_send(f);
	zassert_equal(drain_all(), 21u, "a failed job left the device BUSY");
}

/* Ruling R83 (12.1.5 gap; frozen set 1 calibration-age-and-counter): a
 * failed signature consumes its counter value and the worker signs the same
 * request again at once with the next value, which answers it. */
ZTEST(provenance, test_a_failed_signature_leaves_a_counter_gap)
{
	static const uint8_t nonce[16] = { 9 };
	struct pt_obj o;
	uint32_t n;
	uint32_t ctr = radiant_sec_prov_statement_counter();

	fake_prov_crypto_fail_signs(1u);
	pt_get_statement(1u, nonce);
	settle();
	n = drain_all();
	zassert_equal(n, 20u, "the retry did not answer the request");
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		zassert_true(pt_obj_feed(&o, pages[i]));
	}
	expect_plain_statement(&o, nonce, 0u, ctr + 2u);
	zassert_equal(radiant_sec_prov_statement_counter(), ctr + 2u);
}

/* Ruling R83 for a session open: one failed signature is retried at once
 * (the slot stays OPENING and opens); a failed retry frees the slot and
 * sends nothing. */
ZTEST(provenance, test_r83_a_failed_open_signature_is_retried_once)
{
	uint32_t ctr = radiant_sec_prov_statement_counter();

	fake_prov_crypto_fail_signs(1u);
	open_session(1u, 3u);
	zassert_equal(drain_all(), 26u, "the retried opening statement was not sent");
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN);
	zassert_equal(radiant_sec_prov_statement_counter(), ctr + 2u);

	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	ctr = radiant_sec_prov_statement_counter();
	fake_prov_crypto_fail_signs(2u);
	open_session(2u, 3u);
	zassert_equal(drain_all(), 0u, "an open whose retry failed was answered");
	zassert_equal(radiant_sec_prov_slot_state(1u), RADIANT_SEC_PROV_SLOT_FREE);
	zassert_equal(radiant_sec_prov_statement_counter(), ctr + 2u);
}

/* Ruling R83 for a close: one failed signature is retried at once and the
 * close goes out; a failed retry ends the slot without one. */
ZTEST(provenance, test_r83_a_failed_close_signature_is_retried_once)
{
	uint32_t ctr;

	open_and_finish(1u, 0u);
	ctr = radiant_sec_prov_statement_counter();
	fake_prov_crypto_fail_signs(1u);
	accept_close(0u);
	settle();
	zassert_equal(drain_all(), 22u, "the retried close was not sent");
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_HELD);
	zassert_equal(radiant_sec_prov_statement_counter(), ctr + 2u);

	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_and_finish(2u, 1u);
	ctr = radiant_sec_prov_statement_counter();
	fake_prov_crypto_fail_signs(2u);
	accept_close(1u);
	settle();
	zassert_equal(drain_all(), 0u, "a close whose retry failed was sent");
	zassert_equal(radiant_sec_prov_slot_state(1u), RADIANT_SEC_PROV_SLOT_FREE);
	zassert_equal(radiant_sec_prov_statement_counter(), ctr + 2u);
}

/* ── Review round 1 (Fable) regressions ──────────────────────────────── */

ZTEST(provenance, test_a_state_change_between_peek_and_commit_voids_the_commit)
{
	uint8_t f[8];
	uint8_t pl[5] = {0};
	uint8_t page[8];
	uint8_t toggle;

	/* A held certificate with a RESEND frame due ... */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	(void)drain_all();
	toggle = (pages[0][1] >> 5) & 1u;
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) | (toggle << 5));
	pl[1] = 0x01u;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 2u, pl);
	(void)pt_send(f);
	/* ... is claimed, then an open is accepted before the commit. */
	zassert_true(radiant_node_provenance_tx_peek(page));
	k_sleep(K_SECONDS(3)); /* the request bucket refills */
	open_session(3u, 3u);
	radiant_node_provenance_tx_commit();
	(void)drain_all();
	/* The open was not corrupted by the stale commit: it ran to OPEN
	 * with its keys. */
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN);
	zassert_not_null(radiant_sec_prov_slot_k_d2v(0u));
}

static uint32_t frames_only(uint32_t n)
{
	uint32_t f = 0u;

	for (uint32_t i = 0u; i < n; i++) {
		if (pages[i][0] == 0xF6u && (pages[i][1] >> 6) != RADIANT_SEC_PROV_KIND_STATUS) {
			f++;
		}
	}
	return f;
}

ZTEST(provenance, test_a_resend_naming_no_frame_is_malformed_and_not_counted)
{
	uint8_t f[8];
	uint8_t pl[5] = {0};
	uint8_t toggle;
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	(void)drain_all();
	toggle = (pages[0][1] >> 5) & 1u;
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) | (toggle << 5));
	/* An empty mask is malformed (ruling R6) ... */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 2u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_MALFORMED));
	/* ... and so is a mask naming no frame of the object: bit 31, beyond
	 * the certificate's 21 frames, counts as empty (12.3.3) ... */
	k_sleep(K_SECONDS(3));
	pl[4] = 0x80u;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 3u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_MALFORMED),
		     "a mask naming only frames beyond the object was not malformed");
	zassert_equal(frames_only(n), 0u);
	/* ... and neither nor any number of them from "any radio" counts. */
	for (uint8_t t = 4u; t < 12u; t++) {
		pl[4] = (t & 1u) ? 0x80u : 0x00u; /* bit 31: beyond 21 frames */
		pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, t, pl);
		(void)pt_send(f);
	}
	zassert_equal(frames_only(drain_all()), 0u);
	pl[4] = 0u;
	for (uint8_t t = 12u; t < 16u; t++) {
		pl[1] = (uint8_t)(1u << (t - 12u));
		pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, t, pl);
		(void)pt_send(f);
		n = drain_all();
		zassert_equal(frames_only(n), 1u, "RESEND %u refused", t - 11u);
	}
}

ZTEST(provenance, test_resend_h_is_only_for_kind_1_and_bits_2_to_0_are_reserved)
{
	uint8_t f[8];
	uint8_t pl[5] = { (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) | 0x08u), 1, 0, 0, 0 };
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 2u, pl); /* H on kind 0 */
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_MALFORMED));
	k_sleep(K_SECONDS(3));
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_STATEMENT << 6) | 0x01u); /* bit 0 */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 3u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_MALFORMED));
	k_sleep(K_SECONDS(3));
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_STATEMENT << 6) | 0x10u); /* slot, no H */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 4u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_MALFORMED));
}

ZTEST(provenance, test_a_resend_naming_a_status_frame_is_malformed)
{
	uint8_t f[8];
	uint8_t pl[5] = { (uint8_t)(RADIANT_SEC_PROV_KIND_STATUS << 6), 1, 0, 0, 0 };
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 2u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_MALFORMED));
}

ZTEST(provenance, test_a_malformed_open_refunds_its_rate_limits_and_keeps_the_held_object)
{
	uint8_t bad[64];
	uint8_t f[8];
	uint8_t pl[5] = {0};
	uint8_t toggle;
	uint32_t n;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	(void)drain_all();
	toggle = (pages[0][1] >> 5) & 1u;
	memset(bad, 0x12, sizeof(bad));
	bad[63] = FAKE_PROV_OFF_CURVE;
	k_sleep(K_SECONDS(3));
	pt_open(2u, bad, 3u, ctx15);
	settle();
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED,
			       (RADIANT_SEC_PROV_OP_OPEN_SESSION << 4) | 2u,
			       RADIANT_SEC_PROV_NS_MALFORMED));
	/* The held certificate is still there for RESEND ... */
	k_sleep(K_SECONDS(3));
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) | (toggle << 5));
	pl[1] = 0x01u;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 3u, pl);
	(void)pt_send(f);
	zassert_equal(drain_all(), 1u, "a refused open evicted the held object");
	/* ... and an honest open is not rate limited by the refused one. */
	k_sleep(K_SECONDS(3));
	open_and_finish(4u, 0u);
}

ZTEST(provenance, test_unserving_drops_every_transfer_and_session)
{
	open_and_finish(1u, 0u);
	radiant_node_provenance_quiesce();
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
	zassert_is_null(radiant_sec_prov_slot_k_d2v(0u));
	zassert_ok(serve(0u, 9u));
	zassert_equal(drain_all(), 0u);
}

ZTEST(provenance, test_a_manifest_that_never_comes_is_abandoned_and_frees_the_device)
{
	static const uint8_t nonce[16] = { 6 };
	struct radiant_sec_prov_stats st;
	uint32_t n;
	uint8_t f[8];

	man_eagain = 1000000u;
	pt_get_statement(1u, nonce);
	k_sleep(K_SECONDS(2));
	man_eagain = 0u;
	zassert_equal(drain_all(), 0u);
	radiant_sec_prov_get_stats(&st);
	zassert_equal(st.job_failures, 1u, "not abandoned (manifest calls %u)", man_calls);
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 2u, NULL);
	(void)pt_send(f);
	n = drain_all();
	zassert_equal(n, 21u, "the device stayed BUSY (%u pages)", n);
}

ZTEST(provenance, test_a_lost_boot_counter_beside_a_key_disables_and_never_restarts_it)
{
	fake_nvm_forget(RADIANT_NODE_NVM_KEY_PROV_BOOT);
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_DISABLED_STORAGE);
}

ZTEST(provenance, test_the_boot_counter_starts_at_the_first_boot)
{
	uint32_t b;

	fake_nvm_wipe();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_true(fake_nvm_peek_u32(RADIANT_NODE_NVM_KEY_PROV_BOOT, &b));
	zassert_equal(b, 1u);
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_true(fake_nvm_peek_u32(RADIANT_NODE_NVM_KEY_PROV_BOOT, &b));
	zassert_equal(b, 2u);
}

ZTEST(provenance, test_certificate_replacement_is_refused_while_any_channel_is_open)
{
	uint8_t pub[33];
	uint8_t cert[120];
	uint32_t stores;

	/* UNPROVISIONED: nothing is served, but the legacy channel runs. */
	fake_nvm_wipe();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_ok(radiant_node_provenance_pubkey(pub));
	pt_cert(cert, pub, 0x03u, 1u);
	stores = fake_nvm_store_count();
	fake_ant_radio_open = true;
	zassert_equal(radiant_node_provenance_cert_replace(cert), RADIANT_SEC_ESTATE);
	zassert_equal(fake_nvm_store_count(), stores, "flash written under an open channel");
	fake_ant_radio_open = false;
	zassert_ok(radiant_node_provenance_cert_replace(cert));
}

ZTEST(provenance, test_a_released_slot_takes_its_queued_session_pages_with_it)
{
	uint8_t echo[8] = { 0xF5, 0xA0, 0x11 }; /* slot 0 (bit 6 clear) */

	open_and_finish(1u, 0u);
	accept_close(0u);
	settle();
	(void)drain_all();
	zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_ECHO_FINAL, echo, 3u));
	zassert_equal(radiant_sec_prov_page_queued(0u), 3u);
	zassert_ok(radiant_sec_prov_slot_release(0u));
	zassert_equal(radiant_sec_prov_page_queued(0u), 0u);
}

/* ── Review round 2 (Fable) regressions ──────────────────────────────── */

ZTEST(provenance, test_junk_frames_between_claim_and_send_never_stall_a_transfer)
{
	uint8_t f[8];
	uint8_t junk[8];
	uint8_t page[8];
	uint32_t n = 0u;

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	/* A radio drops a control frame for no session (bucket-exempt) between
	 * every claim and its transmission. */
	pt_frame(junk, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 2u, NULL);
	while (n < 100u && radiant_node_provenance_tx_peek(page)) {
		(void)pt_send(junk);
		radiant_node_provenance_tx_commit();
		memcpy(pages[n], page, 8u);
		n++;
	}
	zassert_equal(n, 21u, "the first pass did not end (%u pages)", n);
}

ZTEST(provenance, test_a_held_opening_statement_survives_another_request)
{
	uint8_t f[8];
	uint8_t pl[5] = {0};
	uint8_t toggle;
	uint32_t n;

	open_and_finish(1u, 0u);
	toggle = (pages[0][1] >> 5) & 1u; /* the opening statement's toggle */
	/* A second verifier's probe is accepted (ruling R16: per-slot hold) ... */
	k_sleep(K_SECONDS(3));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 2u, NULL);
	(void)pt_send(f);
	zassert_equal(drain_all(), 21u);
	/* ... and the opening statement is still there for RESEND, named by
	 * H (byte [0] bit 3) and the slot (ruling R43). Without H the shared
	 * buffer is meant, which holds the certificate: not held. */
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_STATEMENT << 6) | (toggle << 5));
	pl[1] = 0x01u;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 5u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_NOT_HELD));
	k_sleep(K_SECONDS(3));
	pl[0] |= 0x08u; /* H, slot 0 */
	pl[1] = 0x01u;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 3u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_equal(n, 1u);
	zassert_equal(pages[0][1] >> 6, RADIANT_SEC_PROV_KIND_STATEMENT);
	zassert_equal(pages[0][1] & 0x1Fu, 0u);
	zassert_equal(pages[0][3], RADIANT_SEC_PROV_SUBTYPE_OPEN);
	/* Released with its slot. */
	accept_close(0u);
	settle();
	(void)drain_all();
	zassert_ok(radiant_sec_prov_slot_release(0u));
	k_sleep(K_SECONDS(3));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 4u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_NOT_HELD));
}

ZTEST(provenance, test_a_held_close_is_exempt_from_the_resend_cap)
{
	uint8_t f[8];
	uint8_t pl[5] = {0};
	uint8_t toggle;

	open_and_finish(1u, 0u);
	accept_close(0u);
	settle();
	zassert_equal(drain_all(), 22u);
	toggle = (pages[0][1] >> 5) & 1u;
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_CLOSE << 6) | (toggle << 5));
	k_sleep(K_SECONDS(3)); /* the open's 16 frames emptied the request bucket */
	for (uint8_t t = 2u; t < 2u + CONFIG_RADIANT_SEC_PROVENANCE_RESEND_MAX + 4u; t++) {
		pl[1] = (uint8_t)(1u << (t & 7u));
		pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, t & 0x0Fu, pl);
		(void)pt_send(f);
		zassert_equal(drain_all(), 1u, "close RESEND %u refused", t - 1u);
	}
}

ZTEST(provenance, test_keepalives_over_the_per_slot_limit_are_dropped_and_counted)
{
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;
	uint8_t f[8];
	uint8_t pl[5] = { 0x00 | 0x01, 1, 2, 3, 4 }; /* slot 0, keepalive, ctr 1 */

	open_and_finish(1u, 0u);
	radiant_sec_prov_get_stats(&a);
	for (uint8_t t = 0u; t < 10u; t++) {
		pl[0] = (uint8_t)(t & 7u);
		pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, t, pl);
		(void)pt_send(f);
	}
	radiant_sec_prov_get_stats(&b);
	zassert_equal(b.keepalive_limited - a.keepalive_limited,
		      10u - CONFIG_RADIANT_SEC_PROVENANCE_KEEPALIVE_PER_S);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN,
		      "the limit ended the session");
	/* A second later the slot may send again. */
	k_sleep(K_SECONDS(1));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 11u, pl);
	(void)pt_send(f);
	radiant_sec_prov_get_stats(&a);
	zassert_equal(a.keepalive_limited, b.keepalive_limited);
}

ZTEST(provenance, test_a_duplicate_frame_does_not_restart_the_partial_timer)
{
	static const uint8_t nonce[16] = { 0x31 };
	uint8_t pl[20] = {0};

	memcpy(pl + 4, nonce, 16u);
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 0u, 0u);
	k_sleep(K_SECONDS(9));
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 0u, 0u);
	k_sleep(K_MSEC(1500));
	/* 10.5 s after the first frame: the buffer is gone, so the rest of the
	 * request completes nothing. */
	pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 1u, 4u, pl, 1u, 3u);
	settle();
	zassert_equal(drain_all(), 0u);
}

ZTEST(provenance, test_a_power_cut_between_the_first_boot_writes_is_another_first_boot)
{
	/* The counter landed, the key did not. */
	fake_nvm_wipe();
	fake_nvm_fail_stores_after(1u, 1u);
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_DISABLED_STORAGE);
	fake_nvm_fail_stores(0u);
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	/* The counter write itself failed. */
	fake_nvm_wipe();
	fake_nvm_fail_stores(1u);
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_DISABLED_STORAGE);
	fake_nvm_fail_stores(0u);
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
}

ZTEST(provenance, test_page_post_takes_session_pages_only_and_purge_checks_the_slot)
{
	uint8_t frame[8] = { 0xF6, 0x80 };
	uint8_t ck[8] = { 0xF5, 0x80 };

	zassert_equal(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, frame, 1u),
		      RADIANT_SEC_EINVAL);
	zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, ck, 1u));
	radiant_sec_prov_page_purge(2u); /* no slot 2: slot 0's page stays */
	zassert_equal(radiant_sec_prov_page_queued(0u), 1u);
	radiant_sec_prov_page_purge(0u);
	zassert_equal(radiant_sec_prov_page_queued(0u), 0u);
}

/* R76: a session holds at most one queued state notice. A newer one drops
 * the copies of the older still queued and gets all of its own; another
 * slot's is untouched; a page that is not a state notice naming the slot is
 * refused. */
ZTEST(provenance, test_r76_a_newer_state_notice_replaces_the_queued_one)
{
	const uint8_t s1[8] = { 0xF5, 0x80, 1 };   /* slot 0, type 0 */
	const uint8_t s2[8] = { 0xF5, 0x80, 2 };
	const uint8_t o1[8] = { 0xF5, 0xC0, 3 };   /* slot 1, type 0 */
	const uint8_t tc[8] = { 0xF5, 0x90, 4 };   /* slot 0, type 1 */
	const uint8_t ck[8] = { 0xF5, 0x00, 5 };   /* a checkpoint */
	uint32_t n, c1 = 0u, c2 = 0u, c3 = 0u;

	zassert_equal(radiant_sec_prov_state_notice_post(0u, tc, 4u), RADIANT_SEC_EINVAL);
	zassert_equal(radiant_sec_prov_state_notice_post(0u, ck, 4u), RADIANT_SEC_EINVAL);
	zassert_equal(radiant_sec_prov_state_notice_post(0u, o1, 4u), RADIANT_SEC_EINVAL);
	zassert_ok(radiant_sec_prov_state_notice_post(0u, s1, 4u));
	zassert_ok(radiant_sec_prov_state_notice_post(1u, o1, 1u));
	zassert_equal(pt_drain(pages, 1u), 1u);
	zassert_equal(pages[0][2], 1u, "one copy of the older");
	zassert_ok(radiant_sec_prov_state_notice_post(0u, s2, 4u));
	zassert_equal(radiant_sec_prov_page_queued(0u), 4u, "the older's three copies dropped");
	n = drain_all();
	for (uint32_t i = 0u; i < n; i++) {
		c1 += (pages[i][2] == 1u) ? 1u : 0u;
		c2 += (pages[i][2] == 2u) ? 1u : 0u;
		c3 += (pages[i][2] == 3u) ? 1u : 0u;
	}
	zassert_equal(c1, 0u);
	zassert_equal(c2, 4u);
	zassert_equal(c3, 1u);
}

/* R131: one queued keepalive echo per slot, the newest with all of its
 * copies; after a keepalive echo the next page goes to a waiting notice
 * (alternation). A close's echo and final page (radiant_sec_prov_page_post)
 * keep their rank and start no turn. */
ZTEST(provenance, test_r131_one_keepalive_echo_per_slot_and_the_turn_after_it)
{
	const uint8_t e1[8] = { 0xF5, 0xA0, 1 };   /* slot 0, type 2 */
	const uint8_t e2[8] = { 0xF5, 0xA0, 2 };
	const uint8_t nt[8] = { 0xF5, 0xD0, 3 };   /* slot 1, type 1 */
	const uint8_t fi[8] = { 0xF5, 0xB0, 4 };   /* slot 0, type 3 */
	const uint8_t want1[] = { 2, 3, 2, 3, 2 };
	const uint8_t want2[] = { 4, 4, 3 };
	uint32_t n;

	zassert_equal(radiant_sec_prov_echo_post(0u, nt, 3u), RADIANT_SEC_EINVAL);
	zassert_equal(radiant_sec_prov_echo_post(1u, e1, 3u), RADIANT_SEC_EINVAL);
	zassert_ok(radiant_sec_prov_echo_post(0u, e1, 3u));
	zassert_ok(radiant_sec_prov_echo_post(0u, e2, 3u));
	zassert_equal(radiant_sec_prov_page_queued(0u), 3u, "echo 1 replaced");
	zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, nt, 2u));
	n = drain_all();
	zassert_equal(n, ARRAY_SIZE(want1));
	for (uint32_t i = 0u; i < n; i++) {
		zassert_equal(pages[i][2], want1[i], "page %u", i);
	}
	zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_ECHO_FINAL, fi, 2u));
	zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, nt, 1u));
	n = drain_all();
	zassert_equal(n, ARRAY_SIZE(want2));
	for (uint32_t i = 0u; i < n; i++) {
		zassert_equal(pages[i][2], want2[i], "page %u", i);
	}
}

/* R144: one queued T-change notice per slot, the newest with all of its
 * copies; the slot's start notice and terminal notice (also type 1, their
 * own entry points) are never replaced by it. */
ZTEST(provenance, test_r144_one_t_change_notice_per_slot)
{
	const uint8_t t1[8] = { 0xF5, 0x90, 1 };   /* slot 0, type 1 */
	const uint8_t t2[8] = { 0xF5, 0x90, 2 };
	const uint8_t te[8] = { 0xF5, 0x90, 3 };   /* a terminal notice */
	const uint8_t ec[8] = { 0xF5, 0xA0, 4 };   /* type 2 */
	uint32_t n, c1 = 0u, c2 = 0u, c3 = 0u;

	zassert_equal(radiant_sec_prov_tchange_post(0u, ec, 4u), RADIANT_SEC_EINVAL);
	zassert_equal(radiant_sec_prov_tchange_post(1u, t1, 4u), RADIANT_SEC_EINVAL);
	zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, te, 1u));
	zassert_ok(radiant_sec_prov_tchange_post(0u, t1, 4u));
	zassert_ok(radiant_sec_prov_tchange_post(0u, t2, 4u));
	zassert_equal(radiant_sec_prov_page_queued(0u), 1u + 4u, "t1 replaced, te kept");
	n = drain_all();
	for (uint32_t i = 0u; i < n; i++) {
		c1 += (pages[i][2] == 1u) ? 1u : 0u;
		c2 += (pages[i][2] == 2u) ? 1u : 0u;
		c3 += (pages[i][2] == 3u) ? 1u : 0u;
	}
	zassert_equal(c1, 0u);
	zassert_equal(c2, 4u);
	zassert_equal(c3, 1u);
}

/* ── Conformance review fixes (package 5) ────────────────────────────── */

/* The certificate's toggle, then a RESEND of its frame 0 under `tid`. */
static void resend_cert0(uint8_t tid, uint8_t toggle)
{
	uint8_t f[8];
	uint8_t pl[5] = { (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) | (toggle << 5)), 1, 0, 0, 0 };

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, tid, pl);
	(void)pt_send(f);
}

static uint8_t get_cert_held(uint8_t tid)
{
	uint8_t f[8];

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, tid, NULL);
	(void)pt_send(f);
	zassert_equal(drain_all(), 21u);
	return (pages[0][1] >> 5) & 1u;
}

ZTEST(provenance, test_an_accepted_open_pre_empts_holding_before_it_signs)
{
	uint8_t toggle;
	uint32_t n;

	toggle = get_cert_held(1u);
	k_sleep(K_SECONDS(3));
	open_session(2u, 3u);
	/* Accepted: the held certificate is gone at acceptance (12.3.6), not
	 * kept beside the opening statement in its own buffer. */
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPENING);
	k_sleep(K_SECONDS(1));          /* the open took the request bucket */
	resend_cert0(3u, toggle);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED,
			       (RADIANT_SEC_PROV_OP_RESEND << 4) | 3u,
			       RADIANT_SEC_PROV_NS_NOT_HELD),
		     "an accepted open left the held object");
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN);
}

ZTEST(provenance, test_an_accepted_statement_pre_empts_holding_while_it_waits_to_sign)
{
	static const uint8_t nonce[16] = { 0x51 };
	uint32_t signs = fake_prov_crypto_signs();
	uint8_t toggle;
	uint32_t n;

	toggle = get_cert_held(1u);
	k_sleep(K_SECONDS(3));
	man_eagain = 1000000u;          /* the glue waits for the update */
	pt_get_statement(2u, nonce);
	settle();
	zassert_equal(fake_prov_crypto_signs(), signs, "signed before the manifest came");
	resend_cert0(3u, toggle);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED,
			       (RADIANT_SEC_PROV_OP_RESEND << 4) | 3u,
			       RADIANT_SEC_PROV_NS_NOT_HELD),
		     "the held object waited for the signature");
	man_eagain = 0u;
	settle();
	zassert_equal(drain_all(), 20u, "the statement did not follow");
}

ZTEST(provenance, test_the_first_object_after_boot_has_toggle_0_and_counter_1)
{
	static const uint8_t nonce[16] = { 0x52 };
	struct pt_obj o;
	uint32_t n;

	/* prov_before booted the device: these are the first objects. */
	zassert_equal(get_cert_held(1u), 0u, "the first object after boot is not toggle 0");
	k_sleep(K_SECONDS(3));
	pt_get_statement(2u, nonce);
	settle();
	n = drain_all();
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_STATEMENT);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	zassert_true(pt_obj_done(&o));
	zassert_equal(o.toggle, 1u);
	/* The first signed object after a boot carries counter 1, all 32 bits
	 * (12.1.5), and the boot counter in full beside it. */
	zassert_equal(sys_get_le32(o.b + 7), 1u, "statement counter 0x%08x",
		      sys_get_le32(o.b + 7));
	zassert_equal(sys_get_le32(o.b + 3), radiant_sec_prov_boot_counter());
}

ZTEST(provenance, test_the_toggle_sequence_survives_unserving)
{
	zassert_equal(get_cert_held(1u), 0u);
	radiant_node_provenance_quiesce();
	zassert_ok(serve(0u, 9u));
	k_sleep(K_SECONDS(3));
	zassert_equal(get_cert_held(2u), 1u, "unserving restarted the toggle");
}

ZTEST(provenance, test_the_opening_statement_goes_when_its_session_ends)
{
	uint8_t f[8];
	uint8_t pl[5] = {0};
	uint8_t toggle;
	uint32_t n;

	/* Ended by a close: released at acceptance (12.3.6). */
	open_and_finish(1u, 0u);
	toggle = (pages[0][1] >> 5) & 1u;
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_STATEMENT << 6) | (toggle << 5) | 0x08u);
	pl[1] = 0x01u;
	accept_close(0u);
	settle();
	(void)drain_all();
	k_sleep(K_SECONDS(3));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 2u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_NOT_HELD),
		     "the opening statement outlived its session's close");

	/* Ended otherwise (idle, lifetime, F_dev): released at the end. */
	zassert_ok(radiant_sec_prov_slot_release(0u));
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_and_finish(3u, 0u);
	toggle = (pages[0][1] >> 5) & 1u;
	pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_STATEMENT << 6) | (toggle << 5) | 0x08u);
	zassert_ok(radiant_sec_prov_slot_end(0u));
	k_sleep(K_SECONDS(3));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, 4u, pl);
	(void)pt_send(f);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
			       RADIANT_SEC_PROV_NS_NOT_HELD),
		     "the opening statement outlived its ended session");
}

ZTEST(provenance, test_an_open_rate_limited_names_the_larger_wait)
{
	static const uint8_t nonce[16] = { 0x53 };
	uint32_t n;

	open_and_finish(1u, 0u);
	/* 25 s later the open window has ~5 s left; a statement now restarts
	 * the signature window (10 s). */
	k_sleep(K_SECONDS(25));
	pt_get_statement(2u, nonce);
	settle();
	zassert_equal(drain_all(), 20u);
	k_sleep(K_SECONDS(1));          /* the request bucket refills */
	open_session(3u, 3u);
	n = drain_all();
	/* A retry succeeds only when both windows have passed: the signature
	 * window's 9 s, not the open window's 4 s. */
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_RATE_LIMITED,
			       (RADIANT_SEC_PROV_OP_OPEN_SESSION << 4) | 3u, 9u),
		     "detail %u", n ? pages[0][4] : 0u);
	zassert_equal(radiant_sec_prov_slot_state(1u), RADIANT_SEC_PROV_SLOT_FREE);
}

static uint32_t close_expired_calls;
static uint8_t close_expired_slot;
static uint32_t close_expired_at;

static void count_close_expired(uint8_t slot, uint32_t expiry_ms)
{
	close_expired_calls++;
	close_expired_slot = slot;
	close_expired_at = expiry_ms;
}

ZTEST(provenance, test_holds_end_with_no_frame_and_no_slot_claim)
{
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;
	struct radiant_node_provenance_stats na;
	struct radiant_node_provenance_stats nb;
	uint32_t signed_at;

	/* The shared object: held, then nothing at all reaches the core - no
	 * request, no peek. Its hold still ends (12.3.6). */
	(void)get_cert_held(1u);
	radiant_sec_prov_get_stats(&a);
	radiant_node_provenance_get_stats(&na);
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_HOLD_S + 3));
	radiant_sec_prov_get_stats(&b);
	radiant_node_provenance_get_stats(&nb);
	zassert_equal(b.holds_expired, a.holds_expired + 1u, "the hold did not end on its own");
	zassert_true(nb.housekeeping > na.housekeeping);

	/* A held close: its slot frees and K_v2d is destroyed at 5 min. */
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_and_finish(2u, 0u);
	accept_close(0u);
	settle();
	signed_at = k_uptime_get_32();
	(void)drain_all();
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_HELD);
	close_expired_calls = 0u;
	radiant_node_provenance_set_close_expired_fn(count_close_expired);
	k_sleep(K_MSEC(RADIANT_SEC_PROV_CLOSE_HOLD_MS + 3000));
	radiant_node_provenance_set_close_expired_fn(NULL);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE,
		      "a held close kept its slot with no frame");
	zassert_is_null(radiant_sec_prov_slot_k_v2d(0u));
	/* The session layer heard of it (radiant_sec_prov_port_close_expired). */
	zassert_equal(close_expired_calls, 1u);
	zassert_equal(close_expired_slot, 0u);
	/* The instant the hold ended (signing completion + 5 min), not the
	 * housekeeping pass that noticed it. */
	zassert_true(close_expired_at <= signed_at + RADIANT_SEC_PROV_CLOSE_HOLD_MS &&
		     close_expired_at + 100u >= signed_at + RADIANT_SEC_PROV_CLOSE_HOLD_MS,
		     "expiry %u, signed %u", close_expired_at, signed_at);

	/* With nothing left on a clock the worker stops polling. */
	k_sleep(K_SECONDS(3));
	radiant_node_provenance_get_stats(&na);
	k_sleep(K_SECONDS(5));
	radiant_node_provenance_get_stats(&nb);
	zassert_equal(nb.housekeeping, na.housekeeping, "the worker polls with nothing held");
}

ZTEST(provenance, test_a_checkpoint_is_taken_only_for_an_open_slot)
{
	uint8_t ck[8] = { 0xF5, 0x00, 1, 2, 3, 4, 5, 6 };

	zassert_equal(radiant_sec_prov_checkpoint_post(0u, ck), RADIANT_SEC_ESTATE);
	open_session(1u, 3u);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPENING);
	zassert_equal(radiant_sec_prov_checkpoint_post(0u, ck), RADIANT_SEC_ESTATE,
		      "a checkpoint during the opening statement's first pass");
	(void)drain_all();
	send_start_notice(0u);
	zassert_ok(radiant_sec_prov_checkpoint_post(0u, ck));
	zassert_equal(drain_all(), 1u);
	zassert_ok(radiant_sec_prov_slot_end(0u));
	zassert_equal(radiant_sec_prov_checkpoint_post(0u, ck), RADIANT_SEC_ESTATE);
}

ZTEST(provenance, test_session_control_reaches_the_session_layer_only_past_the_keyless_rules)
{
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;
	struct radiant_node_provenance_stats na;
	struct radiant_node_provenance_stats nb;
	uint8_t f[8];
	uint8_t pl[5] = { 0x00 | 0x01, 1, 2, 3, 4 }; /* slot 0, keepalive, ctr 1 */

	radiant_node_provenance_get_stats(&na);
	open_and_finish(1u, 0u);
	radiant_node_provenance_get_stats(&nb);
	zassert_equal(nb.slots_opened, na.slots_opened + 1u, "no OPENING -> OPEN notification");

	radiant_sec_prov_get_stats(&a);
	radiant_node_provenance_get_stats(&na);
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 1u, pl);  /* OPEN slot */
	(void)pt_send(f);
	pl[0] = (uint8_t)((3u << 5) | 0x02u);                          /* spare */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 2u, pl);
	(void)pt_send(f);
	pl[0] = (uint8_t)(0x80u | 0x01u);                              /* slot 1: free */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 3u, pl);
	(void)pt_send(f);
	radiant_sec_prov_get_stats(&b);
	radiant_node_provenance_get_stats(&nb);
	zassert_equal(nb.ctl_offered, na.ctl_offered + 1u,
		      "only the OPEN slot's keepalive reaches the session layer");
	/* Untaken (no session layer yet) or dropped before any key: all three. */
	zassert_equal(b.ctl_dropped, a.ctl_dropped + 3u);
	zassert_equal(drain_all(), 0u);
}

ZTEST(provenance, test_a_manifest_of_another_class_is_never_signed)
{
	static const uint8_t nonce[16] = { 0x54 };
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;
	uint32_t signs = fake_prov_crypto_signs();
	uint32_t n;

	radiant_sec_prov_get_stats(&a);
	man_class = 2u;                 /* power meter; the certificate says trainer */
	pt_get_statement(1u, nonce);
	settle();
	zassert_equal(drain_all(), 0u);
	radiant_sec_prov_get_stats(&b);
	zassert_equal(b.manifest_refused, a.manifest_refused + 1u);
	zassert_equal(fake_prov_crypto_signs(), signs, "signed a manifest of another class");
	/* No window spent, nothing left BUSY: the right class signs at once. */
	man_class = 1u;
	pt_get_statement(2u, nonce);
	settle();
	n = drain_all();
	zassert_equal(n, 20u, "%u pages", n);
	/* An open with the wrong class frees its slot. */
	man_class = 3u;
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S + 1));
	open_session(3u, 3u);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
	zassert_equal(drain_all(), 0u);
}

ZTEST(provenance, test_a_bad_sibling_channel_id_is_never_signed)
{
	static const uint8_t nonce[16] = { 0x55 };
	static const uint8_t same[4] = { 0x34, 0x12, 0x0B, 0x05 };  /* the serving type */
	static const uint8_t scale[4] = { 0x34, 0x12, 0x77, 0x05 }; /* not permitted */
	static const uint8_t pairing[4] = { 0x34, 0x12, 0x91, 0x05 };/* pairing bit set */
	const uint8_t *bad[3] = { same, scale, pairing };
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;
	uint8_t man[54];

	for (uint8_t i = 0u; i < 3u; i++) {
		radiant_sec_prov_get_stats(&a);
		memcpy(man_sib, bad[i], 4u);
		pt_get_statement((uint8_t)(1u + i), nonce);
		settle();
		zassert_equal(drain_all(), 0u, "sibling %u signed", i);
		radiant_sec_prov_get_stats(&b);
		zassert_equal(b.manifest_refused, a.manifest_refused + 1u);
		k_sleep(K_SECONDS(1));
	}
	/* None at all is fine. */
	memset(man_sib, 0, sizeof(man_sib));
	pt_get_statement(5u, nonce);
	settle();
	zassert_equal(drain_all(), 20u);
	/* A close is checked at acceptance and refused with nothing changed. */
	memcpy(man_sib, sib_fec, sizeof(man_sib));
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_and_finish(6u, 0u);
	manifest_fn(man, NULL);
	man[29] = 0x0Bu;
	zassert_equal(radiant_sec_prov_close_accept(k_uptime_get_32(), 0u, man, tail0),
		      RADIANT_SEC_EINVAL);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN);
	accept_close(0u);
}

/* ── Rulings R45-R60 (4a-model reviews, package 5b) ──────────────────── */

static void resend_close(uint8_t tid, uint8_t slot, uint8_t toggle, uint32_t mask)
{
	uint8_t f[8];
	uint8_t pl[5] = { (uint8_t)((RADIANT_SEC_PROV_KIND_CLOSE << 6) | (toggle << 5) |
				    ((slot & 1u) << 4)),
			  (uint8_t)mask, (uint8_t)(mask >> 8), (uint8_t)(mask >> 16),
			  (uint8_t)(mask >> 24) };

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_RESEND, tid, pl);
	(void)pt_send(f);
}

ZTEST(provenance, test_resends_of_frame_0_never_delay_a_close_first_pass)
{
	uint8_t page[8];
	uint8_t toggle = 0u;

	open_and_finish(1u, 0u);
	accept_close(0u);
	settle();
	/* After every emitted frame of the first pass, an unauthenticated
	 * RESEND names frame 0 again (12.3.5, ruling R45). */
	for (uint32_t i = 0u; i < 22u; i++) {
		zassert_true(radiant_node_provenance_tx_peek(page));
		radiant_node_provenance_tx_commit();
		zassert_equal(page[1] >> 6, RADIANT_SEC_PROV_KIND_CLOSE, "page %u", i);
		zassert_equal(page[1] & 0x1Fu, i, "first-pass frame %u came out of order", i);
		if (i == 0u) {
			toggle = (page[1] >> 5) & 1u;
		}
		k_sleep(K_MSEC(130)); /* within the request-frame bucket */
		resend_close((uint8_t)i, 0u, toggle, 0x1u);
	}
	/* The pass ended on time; the frame-0 RESENDs queued behind it
	 * collapse to one frame. */
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_HELD);
	zassert_equal(drain_all(), 1u);
	zassert_equal(pages[0][1] & 0x1Fu, 0u);
}

ZTEST(provenance, test_a_close_first_pass_goes_before_and_two_held_closes_alternate)
{
	uint8_t t0;
	uint8_t t1;
	uint32_t n;

	open_and_finish(1u, 0u);
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_and_finish(2u, 1u);
	accept_close(0u);
	settle();
	zassert_equal(drain_all(), 22u);
	t0 = (pages[0][1] >> 5) & 1u;
	/* Slot 0's held close has RESEND frames waiting when slot 1's close
	 * is accepted: slot 1's first pass goes first (ruling R46). */
	k_sleep(K_SECONDS(1));
	resend_close(3u, 0u, t0, 0xFu);
	accept_close(1u);
	settle();
	n = drain_all();
	zassert_equal(n, 22u + 4u);
	t1 = (pages[0][1] >> 5) & 1u;
	zassert_not_equal(t0, t1);
	for (uint32_t i = 0u; i < 22u; i++) {
		zassert_equal((pages[i][1] >> 5) & 1u, t1, "page %u", i);
		zassert_equal(pages[i][1] & 0x1Fu, i);
	}
	for (uint32_t i = 22u; i < 26u; i++) {
		zassert_equal((pages[i][1] >> 5) & 1u, t0, "page %u", i);
	}
	/* Both held closes with RESEND frames waiting: one frame each. */
	k_sleep(K_SECONDS(1));
	resend_close(4u, 0u, t0, 0xF0u);
	resend_close(5u, 1u, t1, 0xF0u);
	n = drain_all();
	zassert_equal(n, 8u);
	for (uint32_t i = 1u; i < n; i++) {
		zassert_not_equal((pages[i][1] >> 5) & 1u, (pages[i - 1u][1] >> 5) & 1u,
				  "two frames of one close in a row at %u", i);
	}
}

ZTEST(provenance, test_checkpoints_wait_for_the_start_notice)
{
	uint8_t ck[8] = { 0xF5, 0x00, 1, 2, 3, 4, 5, 6 };
	uint8_t bad[8] = { 0xF5, 0x80 | (2u << 4), 0, 0, 1, 1, 1, 1 }; /* a time echo */
	uint8_t sn[8] = { 0xF5, 0x80 | (1u << 4), 0, 0, 7, 7, 7, 7 };
	uint32_t n;

	open_and_finish(1u, 0u);
	/* OPEN, but no start notice yet: the checkpoint is kept, not sent. */
	zassert_ok(radiant_sec_prov_checkpoint_post(0u, ck));
	zassert_equal(drain_all(), 0u, "a checkpoint before the start notice");
	zassert_equal(radiant_sec_prov_start_notice_post(0u, bad, 3u), RADIANT_SEC_EINVAL);
	sn[1] |= 0x40u; /* names slot 1 */
	zassert_equal(radiant_sec_prov_start_notice_post(0u, sn, 3u), RADIANT_SEC_EINVAL);
	sn[1] &= (uint8_t)~0x40u;
	zassert_ok(radiant_sec_prov_start_notice_post(0u, sn, 3u));
	n = drain_all();
	/* The notice's first copy first, then the checkpoint may go. */
	zassert_equal(n, 4u);
	zassert_equal(pages[0][4], 7u, "the start notice was not first");
	zassert_true(pages[1][4] == 3u || pages[2][4] == 3u || pages[3][4] == 3u);
	/* Once is enough. */
	zassert_equal(radiant_sec_prov_start_notice_post(0u, sn, 1u), RADIANT_SEC_ESTATE);
}

/* A stand-in session layer's duplicate check: the last accepted frame. */
static uint8_t dup_frame[8];
static bool dup_frame_set;

static bool test_ctl_is_duplicate(uint8_t slot, const uint8_t frame[8])
{
	return slot == 0u && dup_frame_set && memcmp(frame, dup_frame, 8u) == 0;
}

ZTEST(provenance, test_the_keepalive_limit_charges_after_the_keyless_checks)
{
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;
	struct radiant_node_provenance_stats na;
	struct radiant_node_provenance_stats nb;
	uint8_t k[8];
	uint8_t f[8];
	uint8_t pl[5] = { 0x00 | 0x01, 1, 2, 3, 4 }; /* slot 0, keepalive, ctr 1 */

	open_and_finish(1u, 0u);
	pt_frame(k, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 1u, pl);
	memcpy(dup_frame, k, 8u);
	dup_frame_set = true;
	radiant_node_provenance_set_ctl_duplicate_fn(test_ctl_is_duplicate);
	/* Exact repeats of the accepted keepalive are duplicates the session
	 * layer finds without a CMAC (the port's duplicate hook): not charged
	 * (ruling R59), still offered to it, and it re-sends its stored echo. */
	radiant_sec_prov_get_stats(&a);
	radiant_node_provenance_get_stats(&na);
	for (uint8_t t = 0u; t < 10u; t++) {
		(void)pt_send(k);
	}
	radiant_sec_prov_get_stats(&b);
	radiant_node_provenance_get_stats(&nb);
	zassert_equal(b.keepalive_limited, a.keepalive_limited);
	zassert_equal(nb.ctl_offered, na.ctl_offered + 10u);
	/* Fresh keepalives are charged, and the excess dropped before the
	 * session layer sees it. */
	for (uint8_t t = 0u; t < 10u; t++) {
		pl[0] = (uint8_t)((t + 2u) & 7u);
		pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, t, pl);
		(void)pt_send(f);
	}
	radiant_sec_prov_get_stats(&a);
	radiant_node_provenance_get_stats(&na);
	zassert_equal(a.keepalive_limited - b.keepalive_limited,
		      10u - CONFIG_RADIANT_SEC_PROVENANCE_KEEPALIVE_PER_S);
	zassert_equal(na.ctl_offered - nb.ctl_offered, CONFIG_RADIANT_SEC_PROVENANCE_KEEPALIVE_PER_S);
	/* A HELD slot takes only a close frame to its session layer (rule 6's
	 * exceptions); a keepalive is dropped keyless, uncharged. */
	accept_close(0u);
	settle();
	(void)drain_all();
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_HELD);
	k_sleep(K_SECONDS(2));
	radiant_sec_prov_get_stats(&a);
	radiant_node_provenance_get_stats(&na);
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 12u, pl);
	(void)pt_send(f);
	pl[0] = (uint8_t)((1u << 5) | 0x03u); /* close */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, 13u, pl);
	(void)pt_send(f);
	radiant_sec_prov_get_stats(&b);
	radiant_node_provenance_get_stats(&nb);
	zassert_equal(nb.ctl_offered, na.ctl_offered + 1u, "only the close reaches the session layer");
	zassert_equal(b.keepalive_limited, a.keepalive_limited);
	radiant_node_provenance_set_ctl_duplicate_fn(NULL);
	dup_frame_set = false;
}

ZTEST(provenance, test_an_off_curve_open_is_malformed_before_busy_or_rate_limited)
{
	uint8_t bad[64];
	uint8_t f[8];
	uint32_t n;

	memset(bad, 0x12, sizeof(bad));
	bad[63] = FAKE_PROV_OFF_CURVE;
	/* While a certificate is being sent (SENDING): malformed, not BUSY
	 * (ruling R51). */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	(void)pt_drain(pages, 3u);
	k_sleep(K_SECONDS(3));
	pt_open(2u, bad, 3u, ctx15);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED,
			       (RADIANT_SEC_PROV_OP_OPEN_SESSION << 4) | 2u,
			       RADIANT_SEC_PROV_NS_MALFORMED));
	/* Inside the open window: malformed, not RATE_LIMITED. */
	k_sleep(K_SECONDS(3)); /* the refused open took the request bucket */
	open_and_finish(3u, 0u);
	k_sleep(K_SECONDS(3));
	pt_open(4u, bad, 3u, ctx15);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED,
			       (RADIANT_SEC_PROV_OP_OPEN_SESSION << 4) | 4u,
			       RADIANT_SEC_PROV_NS_MALFORMED));
}

ZTEST(provenance, test_one_status_buffer_and_the_limit_allows_exactly_t)
{
	uint8_t f[8];
	uint8_t page[8];
	uint8_t st;
	uint8_t req;
	uint8_t d;
	uint32_t t0;
	const uint32_t iv = (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_STATUS_INTERVAL_S * 1000u;

	/* Two refused requests inside the interval: the limit counts posted
	 * statuses, so the second posts none (12.3.10 as amended) and the one
	 * buffer keeps the first (ruling R56). */
	pt_frame(f, 0u, 1u, 0u, 1u, NULL);  /* op 0: NOT_SUPPORTED detail 0 */
	(void)pt_send(f);
	pt_frame(f, 0u, 1u, 0u, 2u, NULL);
	(void)pt_send(f);
	zassert_equal(drain_all(), 1u);
	zassert_true(pt_find_status(pages, 1u, &st, &req, &d));
	zassert_equal(req, 0x01u, "the second request posted a status inside T");
	/* The next may post at exactly T after the last posted one (R60),
	 * judged on explicit instants through the core. A status posted
	 * then replaces one still waiting (R56). */
	k_sleep(K_SECONDS(3));
	t0 = k_uptime_get_32();
	pt_frame(f, 0u, 1u, 0u, 3u, NULL);
	zassert_equal(radiant_sec_prov_rx(t0, f), RADIANT_SEC_PROV_RX_TAKEN);
	pt_frame(f, 0u, 1u, 0u, 4u, NULL);
	(void)radiant_sec_prov_rx(t0 + iv - 1u, f);
	zassert_true(radiant_sec_prov_tx_peek(t0 + iv - 1u, page));
	zassert_equal(page[3], 0x03u, "a status posted inside T");
	pt_frame(f, 0u, 1u, 0u, 5u, NULL);
	(void)radiant_sec_prov_rx(t0 + iv, f);
	zassert_true(radiant_sec_prov_tx_peek(t0 + iv, page));
	zassert_equal(page[3], 0x05u, "no status posted at exactly T, or it did not replace");
	radiant_sec_prov_tx_commit(t0 + iv);
}

/* ── 5b round 2 (conformance against frozen set 1) ───────────────────── */

ZTEST(provenance, test_the_open_window_runs_from_acceptance_not_after_the_signing_wait)
{
	uint32_t t0;
	uint32_t el;
	uint32_t n;

	/* Frozen set 1, open-held-per-slot: a 250 ms signing wait (latch rule
	 * 3) must not move the open window. */
	man_eagain = 12u;               /* ~12 x 20 ms polls before the manifest */
	open_session(1u, 3u);
	t0 = k_uptime_get_32() - 20u;   /* open_session's settle() */
	k_sleep(K_MSEC(400));
	zassert_equal(man_eagain, 0u);
	(void)drain_all();
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN);
	el = k_uptime_get_32() - t0;
	k_sleep(K_MSEC(28000u - el));
	open_session(2u, 3u);
	n = drain_all();
	zassert_true(status_of(n, RADIANT_SEC_PROV_ST_RATE_LIMITED,
			       (RADIANT_SEC_PROV_OP_OPEN_SESSION << 4) | 2u, 2u),
		     "detail %u (3 means the window ran from after the signing wait)",
		     n ? pages[0][4] : 0u);
}

ZTEST(provenance, test_resent_replies_are_limited_one_per_slot_and_evicted_first)
{
	struct radiant_sec_prov_stats a;
	struct radiant_sec_prov_stats b;
	const uint8_t d1[8] = { 0xF5, 0x80 | (2u << 4), 1 }; /* slot 0 time echo copy */
	const uint8_t d2[8] = { 0xF5, 0x80 | (2u << 4), 2 };
	const uint8_t d3[8] = { 0xF5, 0x80 | (2u << 4), 3 };
	uint8_t nt[8] = { 0xF5, 0x80, 9 };
	const uint32_t iv = (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_DUP_REPLY_S * 1000u;
	uint32_t t0 = k_uptime_get_32();

	radiant_sec_prov_get_stats(&a);
	zassert_ok(radiant_sec_prov_dup_reply_post(t0, 0u, &d1, 1u, 1u));
	zassert_equal(radiant_sec_prov_dup_reply_post(t0 + iv - 1u, 0u, &d2, 1u, 1u),
		      RADIANT_SEC_PROV_ELIMIT);
	radiant_sec_prov_get_stats(&b);
	zassert_equal(b.dup_reply_refused, a.dup_reply_refused + 1u);
	/* Exactly the interval later it is allowed (R60) and replaces the
	 * slot's queued one. */
	zassert_ok(radiant_sec_prov_dup_reply_post(t0 + iv, 0u, &d3, 1u, 1u));
	zassert_equal(radiant_sec_prov_page_queued(0u), 1u);
	/* Re-sent replies only through their own post. */
	zassert_equal(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_DUP_REPLY, d1, 1u),
		      RADIANT_SEC_EINVAL);
	/* A full queue: a notice evicts the re-sent reply rather than fail. */
	for (uint8_t i = 0u; i < 7u; i++) {
		zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, nt, 1u));
	}
	zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, nt, 1u));
	radiant_sec_prov_get_stats(&a);
	zassert_equal(a.dup_reply_evicted, b.dup_reply_evicted + 1u);
	zassert_equal(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, nt, 1u),
		      RADIANT_SEC_EAGAIN);
	zassert_equal(drain_all(), 8u);
	for (uint32_t i = 0u; i < 8u; i++) {
		zassert_equal(pages[i][2], 9u, "the re-sent reply survived at %u", i);
	}
}

ZTEST(provenance, test_a_duplicate_close_re_sends_echo_and_final_page_as_one_reply)
{
	/* The stored echo (type 2) and final page (type 3) of slot 0's close. */
	const uint8_t rep1[2][8] = {
		{ 0xF5, 0x80 | (2u << 4), 0x11 },
		{ 0xF5, 0x80 | (3u << 4), 0x12 },
	};
	const uint8_t rep2[2][8] = {
		{ 0xF5, 0x80 | (2u << 4), 0x21 },
		{ 0xF5, 0x80 | (3u << 4), 0x22 },
	};
	const uint32_t iv = (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_DUP_REPLY_S * 1000u;
	uint32_t t0 = k_uptime_get_32();
	uint32_t n;

	/* Both pages are one reply, one charge (12.1.10 rule 3, 12.3.10). */
	zassert_ok(radiant_sec_prov_dup_reply_post(t0, 0u, rep1, 2u, 1u));
	zassert_equal(radiant_sec_prov_page_queued(0u), 2u);
	zassert_equal(radiant_sec_prov_dup_reply_post(t0 + 1u, 0u, rep1, 2u, 1u),
		      RADIANT_SEC_PROV_ELIMIT);
	/* A newer reply replaces both pages together. */
	zassert_ok(radiant_sec_prov_dup_reply_post(t0 + iv, 0u, rep2, 2u, 1u));
	zassert_equal(radiant_sec_prov_page_queued(0u), 2u);
	n = drain_all();
	zassert_equal(n, 2u);
	zassert_equal(pages[0][2], 0x21u, "the echo first");
	zassert_equal(pages[1][2], 0x22u, "then the final page");
	zassert_equal(radiant_sec_prov_dup_reply_post(t0, 0u, rep1, 3u, 1u), RADIANT_SEC_EINVAL);
}

ZTEST(provenance, test_the_first_close_alternation_starts_at_slot_0)
{
	uint8_t t0;
	uint8_t t1;

	open_and_finish(1u, 0u);
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_and_finish(2u, 1u);
	accept_close(1u);
	settle();
	zassert_equal(drain_all(), 22u);
	t1 = (pages[0][1] >> 5) & 1u;
	accept_close(0u);
	settle();
	zassert_equal(drain_all(), 22u);
	t0 = (pages[0][1] >> 5) & 1u;
	k_sleep(K_SECONDS(1));
	resend_close(4u, 1u, t1, 0x3u);
	resend_close(5u, 0u, t0, 0x3u);
	zassert_equal(drain_all(), 4u);
	/* No RESEND frame has gone yet, so slot 0 first, then turns. */
	zassert_equal((pages[0][1] >> 5) & 1u, t0, "the first alternation did not start at slot 0");
	zassert_equal((pages[1][1] >> 5) & 1u, t1);
	zassert_equal((pages[2][1] >> 5) & 1u, t0);
	zassert_equal((pages[3][1] >> 5) & 1u, t1);
}

/* ── No flash write under an open channel ────────────────────────────── */

ZTEST(provenance, test_no_flash_write_while_serving_a_whole_session)
{
	static const uint8_t nonce[16] = { 2 };
	uint32_t stores = fake_nvm_store_count();
	uint8_t f[8];

	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	(void)drain_all();
	k_sleep(K_SECONDS(3));
	pt_get_statement(2u, nonce);
	settle();
	(void)drain_all();
	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S + 1));
	open_and_finish(3u, 0u);
	accept_close(0u);
	settle();
	(void)drain_all();
	zassert_ok(radiant_sec_prov_slot_release(0u));
	(void)radiant_node_provenance_cert_replace(cert_held); /* refused: serving */
	zassert_equal(fake_nvm_store_count(), stores, "flash written under an open channel");
}

/* ── Session MAC inputs (12.1.9) ─────────────────────────────────────── */

ZTEST(provenance, test_session_mac_inputs_are_the_section_12_1_9_layouts)
{
	static const uint8_t raw[16] = { 0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
					 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c };
	struct radiant_sec_key k;
	uint8_t got[16];
	uint8_t want[16];

	zassert_ok(radiant_sec_key_import(&k, raw, 128u));
	{
		const uint8_t in[15] = { 0x07, 0x05, 0x00, 0x01, 0x78, 0x56, 0x34, 0x12, 0x03,
					 0xDD, 0xCC, 0xBB, 0xAA, 0x22, 0x11 };

		zassert_ok(radiant_sec_prov_mac_checkpoint(&k, 1u, 0x12345678u, 3u,
							   0xAABBCCDDu, 0x1122u, got));
		zassert_ok(radiant_sec_cmac(&k, in, sizeof(in), want));
		zassert_mem_equal(got, want, 16u, "checkpoint");
	}
	{
		const uint8_t in[10] = { 0x07, 0x05, 0x01, 0x00, 4, 3, 2, 1, 0x34, 0x12 };

		zassert_ok(radiant_sec_prov_mac_state(&k, 0u, 0x01020304u, 0x1234u, got));
		zassert_ok(radiant_sec_cmac(&k, in, sizeof(in), want));
		zassert_mem_equal(got, want, 16u, "state");
	}
	{
		const uint8_t in[15] = { 0x07, 0x05, 0x02, 0x01, 4, 3, 2, 1, 2, 1, 3,
					 0xFF, 0xFF, 0xFF, 0xFF };

		zassert_ok(radiant_sec_prov_mac_t_change(&k, 1u, 0x01020304u, 2u, 1u, 3u,
							 0xFFFFFFFFu, got));
		zassert_ok(radiant_sec_cmac(&k, in, sizeof(in), want));
		zassert_mem_equal(got, want, 16u, "t_change");
	}
	{
		const uint8_t in[12] = { 0x07, 0x05, 0x03, 0x00, 9, 0, 0, 0, 8, 7, 6, 5 };

		zassert_ok(radiant_sec_prov_mac_echo(&k, 0u, 9u, 0x05060708u, got));
		zassert_ok(radiant_sec_cmac(&k, in, sizeof(in), want));
		zassert_mem_equal(got, want, 16u, "echo");
	}
	{
		const uint8_t in[18] = { 0x07, 0x05, 0x04, 0x01, 9, 0, 0, 0, 8, 7, 6, 5,
					 4, 3, 2, 1, 0x22, 0x11 };

		zassert_ok(radiant_sec_prov_mac_final(&k, 1u, 9u, 0x05060708u, 0x01020304u,
						      0x1122u, got));
		zassert_ok(radiant_sec_cmac(&k, in, sizeof(in), want));
		zassert_mem_equal(got, want, 16u, "final");
	}
	{
		const uint8_t in[9] = { 0x07, 0x06, 0x02, 0x01, 0x03, 7, 0, 0, 0 };

		zassert_ok(radiant_sec_prov_mac_control(&k, 2u, 1u, 3u, 7u, got));
		zassert_ok(radiant_sec_cmac(&k, in, sizeof(in), want));
		zassert_mem_equal(got, want, 16u, "control");
	}
	radiant_sec_key_destroy(&k);
}

ZTEST(provenance, test_labels_are_the_section_12_1_2_text_zero_padded)
{
	uint8_t l[32];
	uint8_t want[32] = {0};

	memcpy(want, "RadiANT pv1 session kdf", 23u);
	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_KDF, l);
	zassert_mem_equal(l, want, 32u);
	memset(want, 0, sizeof(want));
	memcpy(want, "RadiANT pv1 negative close", 26u);
	radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_CLOSE_NEG, l);
	zassert_mem_equal(l, want, 32u);
}

/* ── Suites (12.1.2, 12.1.3, 12.3.3; ADR 0030) ───────────────────────── */

ZTEST(provenance, test_suite_labels_carry_the_suite_in_byte_31_except_suite_1)
{
	uint8_t s1[32];
	uint8_t l[32];

	for (uint32_t w = 0u; w < RADIANT_SEC_PROV_LABEL_COUNT; w++) {
		radiant_sec_prov_label((enum radiant_sec_prov_label)w, s1);
		zassert_equal(s1[31], 0u, "label %u uses byte 31", w);
		radiant_sec_prov_label_suite((enum radiant_sec_prov_label)w, 0x01u, l);
		zassert_mem_equal(l, s1, 32u, "suite 1 label %u changed", w);
		radiant_sec_prov_label_suite((enum radiant_sec_prov_label)w, 0x00u, l);
		zassert_mem_equal(l, s1, 32u, "selector-0 label %u changed", w);
		radiant_sec_prov_label_suite((enum radiant_sec_prov_label)w, 0xF0u, l);
		if (w == RADIANT_SEC_PROV_LABEL_KDF) {
			zassert_mem_equal(l, s1, 32u, "the KDF label took a suite");
		} else {
			zassert_mem_equal(l, s1, 31u);
			zassert_equal(l[31], 0xF0u);
		}
	}
	zassert_equal(radiant_sec_prov_device_suite()->id, RADIANT_SEC_PROV_SUITE_P256);
	zassert_equal(radiant_sec_prov_device_suite()->sig_bytes, 64u);
	zassert_equal(radiant_sec_prov_device_suite()->pub_bytes, 33u);
	zassert_equal(RADIANT_SEC_PROV_CERT_BYTES, 120u);
	zassert_equal(RADIANT_SEC_PROV_CERT_SIGNED, 56u);
	zassert_equal(RADIANT_SEC_PROV_OBJ_PLAIN_BYTES, 118u);
	zassert_equal(RADIANT_SEC_PROV_OBJ_OPEN_BYTES, 152u);
	zassert_equal(RADIANT_SEC_PROV_OBJ_CLOSE_BYTES, 127u);
}

ZTEST(provenance, test_get_cert_selector_0_and_1_serve_suite_1_others_are_malformed)
{
	static const uint8_t sel_refused[] = { 0x02u, 0x7Fu, 0xEFu, 0xF0u, 0xFEu, 0xFFu };
	uint8_t pl[5] = {0};
	uint8_t f[8];
	struct pt_obj o;
	uint32_t n;

	pl[0] = 0x01u;
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, pl);
	zassert_true(pt_send(f));
	n = drain_all();
	zassert_equal(n, 21u);
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CERT);
	for (uint32_t i = 0u; i < n; i++) {
		zassert_true(pt_obj_feed(&o, pages[i]));
	}
	zassert_true(pt_obj_done(&o));
	zassert_mem_equal(o.b, cert_held, 120u);
	for (uint32_t i = 0u; i < ARRAY_SIZE(sel_refused); i++) {
		k_sleep(K_SECONDS(3));
		pl[0] = sel_refused[i];
		pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, (uint8_t)(2u + i), pl);
		(void)pt_send(f);
		n = drain_all();
		zassert_equal(n, 1u, "selector 0x%02x", sel_refused[i]);
		zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2],
				       RADIANT_SEC_PROV_NS_MALFORMED),
			     "selector 0x%02x", sel_refused[i]);
	}
	/* GET_STATEMENT: byte 0 is the selector too. */
	k_sleep(K_SECONDS(3));
	{
		uint8_t p20[20] = { 0xF0u, 0, 0, 0 };

		pt_send_range(RADIANT_SEC_PROV_OP_GET_STATEMENT, 9u, 4u, p20, 0u, 3u);
		settle();
		n = drain_all();
		zassert_true(status_of(n, RADIANT_SEC_PROV_ST_NOT_SUPPORTED,
				       (RADIANT_SEC_PROV_OP_GET_STATEMENT << 4) | 9u,
				       RADIANT_SEC_PROV_NS_MALFORMED));
		zassert_equal(n, 1u);
	}
}

/* Arbitrary request frames of every op, in and out of order, and now and then
 * a whole request of any content, while pages go out: only provenance pages are sent, and a certificate request is still
 * answered whole afterwards. */
ZTEST(provenance, test_arbitrary_requests)
{
	static uint8_t f[8];
	uint32_t seed = 0xF6u;
	uint32_t taken = 0u;
	uint32_t opened = 0u;
	uint32_t n;

	for (uint32_t i = 0u; i < 8000u; i++) {
		uint32_t r = sweep_rnd(&seed);

		sweep_at(i);
		if (i % 64u == 0u) {
			static const uint8_t ops[] = { RADIANT_SEC_PROV_OP_GET_CERT,
						       RADIANT_SEC_PROV_OP_GET_STATEMENT,
						       RADIANT_SEC_PROV_OP_OPEN_SESSION };
			static const uint8_t frames[] = { 1u, 4u, 16u };
			const bool ble = IS_ENABLED(CONFIG_RADIANT_SEC_PROVENANCE_BLE) &&
					 (i & 64u) != 0u;
			static uint8_t pl[80];
			struct radiant_sec_prov_stats before;
			struct radiant_sec_prov_stats now;
			uint8_t k = (uint8_t)((i / 64u) % ARRAY_SIZE(ops));
			bool started;

			k_sleep(K_SECONDS(40)); /* the frame and signature limits end */
			(void)drain_all();
			sweep_bytes(&seed, pl, sizeof(pl));
			if ((r & 3u) != 0u) { /* the bytes that are checked: in order */
				if (ops[k] == RADIANT_SEC_PROV_OP_OPEN_SESSION) {
					pl[64] &= 3u;
				} else {
					pl[0] &= 1u;
					memset(&pl[1], 0, 4u);
				}
			}
			radiant_sec_prov_get_stats(&before);
			if (!ble) {
				pt_send_range(ops[k], (uint8_t)(r >> 8) & 15u, frames[k], pl, 0u,
					      (uint8_t)(frames[k] - 1u));
			}
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
			if (ble) {
				(void)radiant_node_provenance_ble_request(
					ops[k], (uint8_t)(r >> 8) & 15u, pl, 5u * frames[k]);
			}
#endif
			k_sleep(K_MSEC(20)); /* the worker signs */
			radiant_sec_prov_get_stats(&now);
			started = now.objects_started != before.objects_started;
			opened += k == 2u && started;
			for (uint8_t o = 0u; o < 2u; o++) {
				(void)sweep_took(ble ? "whole BLE request, op"
						     : "whole request, op",
						 ops[o], o == k && started);
			}
		}
		sweep_bytes(&seed, f, sizeof(f));
		if ((r & 7u) != 0u) {
			f[0] = 0xF6u;
			f[2] = (uint8_t)((((r >> 3) % 7u) << 4) | ((r >> 8) & 3u));
		}
		if ((r & 0x3000u) != 0u) { /* the frames of one request in order */
			uint8_t count = (f[2] >> 4) == RADIANT_SEC_PROV_OP_OPEN_SESSION ? 16u : 4u;

			f[1] = (uint8_t)(((i % count) << 4) | (count - 1u));
		}
		taken += pt_send(f);
		n = pt_drain(pages, r % 4u);
		for (uint32_t k = 0u; k < n; k++) {
			zassert_true(pages[k][0] == 0xF5u || pages[k][0] == 0xF6u);
		}
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
		{
			static uint8_t body[84];
			size_t len = sweep_rnd(&seed) % (sizeof(body) + 1u);

			sweep_bytes(&seed, body, sizeof(body));
			(void)radiant_node_provenance_ble_request((uint8_t)(r >> 16) & 15u,
								  (uint8_t)(r >> 20) & 15u,
								  &body[sizeof(body) - len], len);
		}
#endif
		k_sleep(K_MSEC(sweep_rnd(&seed) % 200u));
	}
	sweep_reached(10u);
	zassert_true(opened >= 2u, "%u sessions opened, of two slots", opened);
	zassert_true(taken > 6000u, "%u taken", taken);

	k_sleep(K_SECONDS(600)); /* holds, partial requests and rate limits end */
	(void)drain_all();
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	(void)pt_send(f);
	n = drain_all();
	zassert_equal(n, 21u, "%u pages", n);
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE && !CONFIG_RADIANT_SEC_PROVENANCE_PSA */
