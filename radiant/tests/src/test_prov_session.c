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
 *   prov_session  (radiant.unit.provenance, the fake crypto backend) what
 *       the differential vectors cannot show: the session layer's own seams
 *       against a stand-in measurement side - the signing opens the session
 *       and latch point 2's input, the latch side copies and defers (no
 *       lock, no CMAC), the close's own latch raises nothing for the
 *       closing session (R71), a refused close manifest ends the session
 *       with a terminal notice, the R83 close retry and a close whose two
 *       signatures fail, the bounded grant schedule, the start notice
 *       retried over a full queue, the echo's device time and the tick on
 *       one clock across the 32-bit wrap; fix round 1: one keepalive echo
 *       per slot and the turn after it (R131), replies and notices that
 *       meet a full queue (R132), a boundary latched just before a close,
 *       a re-attach without the core reset, the spare sub-op, a close latch
 *       fault (R125), frames while a close is being signed (R127).
 *
 * Provenance: docs/radiant-provenance-spec.md 12.1.7-12.1.11, 12.3.6-12.3.8;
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

/* A close accepted while a certificate is being sent, while a half-sent
 * open holds the reassembly buffer, and cancelling a pending set T (R80);
 * two-slot closes and their alternating repairs (R46), the duplicate
 * close, the held close's drops, a forged and a true release, the 5 min
 * expiry; F_dev reached by failed releases while the close is held (R68). */
ZTEST(prov_session_vectors, test_closes_match_the_reference)
{
	run_named("close-");
}

/* The idle timeout through a coast and the 8 h lifetime; dev_norm
 * unavailable for part of a session (the close's range and flag). */
ZTEST(prov_session_vectors, test_session_ends_match_the_reference)
{
	run_named("idle-");
	run_named("lifetime-");
	run_named("dev-norm-");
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

/* ── The session layer's own seams (fake crypto backend) ─────────────────── */

#if defined(CONFIG_RADIANT_SEC_PROVENANCE) && !defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_prov_session.h>
#include <radiant/radiant_sec_provenance.h>

#include "fake_nvm.h"
#include "fake_prov_crypto.h"
#include "prov_test_util.h"
#include "rx_sweep.h"

extern uint32_t fake_ant_lock_takes;
bool fake_ant_lock_held(void);

static const uint8_t chan[4] = { 0x34, 0x12, 0x0B, 0x05 };
static const uint8_t sib[4] = { 0x34, 0x12, 0x11, 0x05 };
static const uint8_t ctx15[15] = { 0xC1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };

/* The stand-in measurement side: the session clock, the last latch, the
 * R72 fold, the close's latch, and a record of latch point 2's input. */
static uint64_t now_c;
static uint32_t nb_next;
static uint16_t nb_epoch;
static uint32_t nb_first;
static bool     open_in;
static struct radiant_sec_prov_hist hist0;
static bool     hist_ok;
static uint8_t  close_man[54];
static uint32_t close_dt;
static uint32_t close_acc;
static int      close_rc;
/* Run inside the close's latch (the session layer holds the port's lock
 * and has already taken the closing session out of the open set). */
static bool     latch_inside_close;
static bool     locked_by_port;

static void man_fill(uint8_t m[54], uint32_t tick, uint32_t acc, uint16_t epoch)
{
	memset(m, 0x40, 54u);
	m[0] = 1u;                      /* class: the certificate's */
	m[1] = 0u;                      /* vouch */
	m[19] = (uint8_t)tick;
	m[20] = (uint8_t)(tick >> 8);
	m[21] = (uint8_t)(tick >> 16);
	m[22] = (uint8_t)(tick >> 24);
	m[23] = (uint8_t)acc;
	m[24] = (uint8_t)(acc >> 8);
	m[25] = (uint8_t)(acc >> 16);
	m[26] = (uint8_t)(acc >> 24);
	memcpy(m + 27, sib, 4u);
	m[RADIANT_SEC_PROV_MAN_EPOCH] = (uint8_t)epoch;
	m[RADIANT_SEC_PROV_MAN_EPOCH + 1] = (uint8_t)(epoch >> 8);
}

static unsigned int s_lock(void *u)
{
	ARG_UNUSED(u);
	zassert_false(locked_by_port, "the port's lock taken twice");
	locked_by_port = true;
	return 7u;
}

static void s_unlock(unsigned int k, void *u)
{
	ARG_UNUSED(u);
	zassert_equal(k, 7u);
	locked_by_port = false;
}

static uint64_t s_now(void *u)
{
	ARG_UNUSED(u);
	return now_c;
}

static void s_open(bool open, void *u)
{
	ARG_UNUSED(u);
	zassert_true(locked_by_port, "sessions_open without the port's lock");
	open_in = open;
}

static bool s_hist(struct radiant_sec_prov_hist *out, void *u)
{
	ARG_UNUSED(u);
	zassert_true(locked_by_port);
	*out = hist0;
	return hist_ok;
}

static void s_last(uint32_t *next, uint16_t *epoch, uint32_t *first, void *u)
{
	ARG_UNUSED(u);
	zassert_true(locked_by_port);
	*next = nb_next;
	*epoch = nb_epoch;
	*first = nb_first;
}

static int s_close(uint8_t man[54], uint32_t *dt, uint32_t *acc, void *u)
{
	ARG_UNUSED(u);
	zassert_true(locked_by_port);
	if (latch_inside_close) {
		/* The close's latch crosses a grid boundary with a new epoch:
		 * the measurement side calls the latch hook from inside it. */
		nb_epoch = 9u;
		nb_first = nb_next;
		radiant_sec_prov_session_latched(nb_next, 4321u, 9u, nb_next);
		nb_next++;
	}
	memcpy(man, close_man, 54u);
	*dt = close_dt;
	*acc = close_acc;
	return close_rc;
}

static const struct radiant_sec_prov_session_port sport = {
	.lock = s_lock, .unlock = s_unlock, .now = s_now, .sessions_open = s_open,
	.statement_hist = s_hist, .last_latch = s_last, .close_latch = s_close,
};

static int open_manifest(uint8_t out[54], void *ctx)
{
	ARG_UNUSED(ctx);
	man_fill(out, nb_next - 1u, 1000u, nb_epoch);
	return RADIANT_SEC_OK;
}

static uint8_t cert[120];
static uint8_t pages[64][8];

static void attach_fn(void *arg)
{
	radiant_sec_prov_session_attach(arg);
}

static void sess_before(void *f)
{
	struct radiant_sec_prov_serve_cfg cfg = { .floor_t = 0u, .budget16 = 9u };
	uint8_t pub[33];

	ARG_UNUSED(f);
	fake_prov_crypto_reset();
	fake_nvm_wipe();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_ok(radiant_node_provenance_pubkey(pub));
	pt_cert(cert, pub, 0x03u, 1u);
	zassert_ok(radiant_node_provenance_cert_replace(cert));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_ACTIVE);
	memcpy(cfg.channel_id, chan, 4u);
	zassert_ok(radiant_node_provenance_serve(PT_CH, &cfg, open_manifest, NULL));
	now_c = 40u * 32768u;
	nb_next = 21u;
	nb_epoch = 0u;
	nb_first = 0u;
	open_in = false;
	hist0 = (struct radiant_sec_prov_hist){ .vouch = 0u, .dn_low = 3, .dn_high = 3 };
	hist_ok = true;
	close_rc = 0;
	latch_inside_close = false;
	locked_by_port = false;
	(void)radiant_ant_provenance_locked(attach_fn, (void *)&sport);
	radiant_node_provenance_use_session_layer(true);
	/* A clean status and signature window (12.3.10). */
	k_sleep(K_SECONDS(31));
}

static void sess_after(void *f)
{
	ARG_UNUSED(f);
	radiant_node_provenance_use_session_layer(false);
	radiant_node_provenance_quiesce();
	(void)radiant_ant_provenance_locked(attach_fn, NULL);
	fake_prov_crypto_fail_signs(0u);
}

ZTEST_SUITE(prov_session, NULL, NULL, sess_before, sess_after, NULL);

/* A full CMAC under api_lock (radiant_sec_cmac() asserts it). */
struct mac_arg {
	uint8_t kind;      /* 0 control, 1 t_change, 2 checkpoint, 3 state,
			    * 4 echo */
	uint8_t slot;
	uint8_t a, b, c;
	uint32_t x, y;
	uint16_t e;
	uint8_t tag[16];
	int rc;
};

static void mac_fn(void *arg)
{
	struct mac_arg *m = arg;
	const struct radiant_sec_key *k;

	if (m->kind == 0u) {
		k = radiant_sec_prov_slot_k_v2d(m->slot);
		m->rc = radiant_sec_prov_mac_control(k, m->a, m->slot, m->b, m->x, m->tag);
		return;
	}
	k = radiant_sec_prov_slot_k_d2v(m->slot);
	switch (m->kind) {
	case 1:
		m->rc = radiant_sec_prov_mac_t_change(k, m->slot, m->x, m->a, m->b, m->c, m->y,
						      m->tag);
		break;
	case 2:
		m->rc = radiant_sec_prov_mac_checkpoint(k, m->slot, m->x, m->a, m->y, m->e,
							m->tag);
		break;
	case 4:
		m->rc = radiant_sec_prov_mac_echo(k, m->slot, m->x, m->y, m->tag);
		break;
	default:
		m->rc = radiant_sec_prov_mac_state(k, m->slot, m->x, m->e, m->tag);
		break;
	}
}

static void mac(struct mac_arg *m)
{
	(void)radiant_ant_provenance_locked(mac_fn, m);
	zassert_ok(m->rc);
}

/* One SESSION_CTL frame (12.3.3 op 5) under the slot's K_v2d. */
static void ctl_frame(uint8_t f[8], uint8_t slot, uint8_t sub_op, uint8_t t, uint32_t counter,
		      uint8_t tid)
{
	struct mac_arg m = { .kind = 0u, .slot = slot, .a = sub_op, .b = t, .x = counter };
	uint8_t pl[5];

	mac(&m);
	pl[0] = (uint8_t)((slot << 7) | (sub_op << 5) | (t << 3) | (counter & 7u));
	memcpy(pl + 1, m.tag, 4u);
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_SESSION_CTL, tid, pl);
}

static void ctl(uint8_t slot, uint8_t sub_op, uint8_t t, uint32_t counter, uint8_t tid)
{
	uint8_t f[8];

	ctl_frame(f, slot, sub_op, t, counter, tid);
	zassert_true(pt_send(f));
}

/* A frame handed to the session layer's handler directly, under api_lock,
 * with no housekeeping before it (the core runs one for every frame it
 * receives). */
struct direct_arg {
	uint8_t f[8];
	uint8_t slot;
	bool    ret;
};

static void direct_fn(void *arg)
{
	struct direct_arg *a = arg;

	a->ret = radiant_sec_prov_session_ctl(k_uptime_get_32(), a->slot,
					      radiant_sec_prov_slot_state(a->slot), a->f);
}

static uint32_t count(uint32_t n, const uint8_t want[8])
{
	uint32_t c = 0u;

	for (uint32_t i = 0u; i < n; i++) {
		c += (memcmp(pages[i], want, 8u) == 0) ? 1u : 0u;
	}
	return c;
}

/* Pages of a session page type: byte [1] bits 7..4 (notice bit, slot,
 * type). */
static uint32_t count_kind(uint32_t n, uint8_t hi)
{
	uint32_t c = 0u;

	for (uint32_t i = 0u; i < n; i++) {
		c += (pages[i][0] == 0xF5u && (pages[i][1] & 0xF0u) == hi) ? 1u : 0u;
	}
	return c;
}

static uint32_t drain(void)
{
	return pt_drain(pages, ARRAY_SIZE(pages));
}

static bool find(uint32_t n, const uint8_t want[8])
{
	for (uint32_t i = 0u; i < n; i++) {
		if (memcmp(pages[i], want, 8u) == 0) {
			return true;
		}
	}
	return false;
}

static void notice(uint8_t out[8], uint8_t slot, uint8_t type, uint32_t v, const uint8_t tag[16])
{
	out[0] = 0xF5u;
	out[1] = (uint8_t)(0x80u | (slot << 6) | (type << 4) | ((v >> 16) & 0xFu));
	out[2] = (uint8_t)v;
	out[3] = (uint8_t)(v >> 8);
	memcpy(out + 4, tag, 4u);
}

/* Open slot `slot` at T code `t` and send its opening statement and the
 * start notice; checks the session exists from the signing. */
static void open_slot(uint8_t slot, uint8_t t, uint8_t tid)
{
	uint8_t vkey[64];
	struct radiant_sec_prov_session_info info;

	for (uint32_t i = 0u; i < 64u; i++) {
		vkey[i] = (uint8_t)(0x11u + i + tid);
	}
	pt_open(tid, vkey, t, ctx15);
	k_sleep(K_MSEC(20));          /* the worker signs */
	zassert_true(radiant_sec_prov_session_info(slot, &info));
	zassert_equal(info.state, RADIANT_SEC_PROV_SESS_OPENING, "a session from the signing");
	zassert_true(open_in, "latch point 2's input from the signing (12.1.10)");
	(void)drain();
	zassert_equal(radiant_sec_prov_slot_state(slot), RADIANT_SEC_PROV_SLOT_OPEN);
}

/* 12.3.6, 12.1.9: the start notice names the session's T and the first
 * boundary of that T not yet latched; checkpoints follow it. */
ZTEST(prov_session, test_signing_opens_the_session_and_the_start_notice_places_the_first)
{
	struct mac_arg m = { .kind = 1u, .slot = 0u, .a = 3u, .x = 24u };
	uint8_t want[8];
	uint8_t vkey[64];
	uint32_t n;

	memset(vkey, 0x21, sizeof(vkey));
	pt_open(1u, vkey, 3u, ctx15);
	k_sleep(K_MSEC(20));
	zassert_true(open_in);
	n = drain();
	zassert_true(n >= 26u);
	mac(&m);
	/* T code 3, next boundary 21: the first grid tick of 8 is 24. */
	notice(want, 0u, 1u, (3u << 17) | 24u, m.tag);
	zassert_true(find(n, want), "the start notice: T 3, effective tick 24, counter 0");
}

/* The latch side runs inside the measurement side's lock from any thread:
 * it copies and decides, takes no api_lock and computes no CMAC (the core's
 * CMAC asserts api_lock). The pages are MACed at the next housekeeping. */
ZTEST(prov_session, test_the_latch_side_copies_and_defers)
{
	struct mac_arg ck = { .kind = 2u, .slot = 0u, .a = 0u, .x = 22u, .y = 0x12345u, .e = 1u };
	struct mac_arg st = { .kind = 3u, .slot = 0u, .x = 22u, .e = 1u };
	uint8_t want_ck[8], want_st[8];
	uint32_t takes;
	uint32_t n;

	open_slot(0u, 0u, 1u);
	takes = fake_ant_lock_takes;
	zassert_false(fake_ant_lock_held());
	locked_by_port = true;
	radiant_sec_prov_session_latched(22u, 0x12345u, 1u, 22u);
	locked_by_port = false;
	zassert_equal(fake_ant_lock_takes, takes, "the latch side took api_lock");
	zassert_equal(radiant_sec_prov_session_hint, 1u, "work left for the lock");
	zassert_equal(radiant_sec_prov_tx_hint, 1u, "the next claim takes the lock");
	n = drain();
	mac(&ck);
	mac(&st);
	want_ck[0] = 0xF5u;
	want_ck[1] = (uint8_t)((1u << 5) | 22u);
	want_ck[2] = 0x45u;
	want_ck[3] = 0x23u;
	memcpy(want_ck + 4, ck.tag, 4u);
	notice(want_st, 0u, 0u, (1u << 14) | 22u, st.tag);
	zassert_true(find(n, want_ck), "the checkpoint at tick 22 (T 2 s)");
	zassert_true(find(n, want_st), "the state notice for epoch 1");
}

/* 12.1.8 "Close", R71, 12.1.11: the close's own latch (here crossing a grid
 * tick with a new epoch) raises no checkpoint and no state notice for the
 * closing session; the session leaves latch point 2's input; the close
 * carries the latched manifest, the acceptance device time and the fold. */
ZTEST(prov_session, test_the_close_latch_raises_nothing_for_the_closing_session)
{
	struct pt_obj o;
	uint32_t n;

	open_slot(0u, 0u, 1u);
	man_fill(close_man, 21u, 0xABCDu, 0u);
	close_dt = (21u << 7) | 5u;
	close_acc = 0xABCDu;
	latch_inside_close = true;
	ctl(0u, 1u, 0u, 1u, 2u);
	zassert_false(open_in, "a held close is not a session (latch point 2)");
	k_sleep(K_MSEC(20));
	n = drain();
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 0u; i < n; i++) {
		/* Nothing from the close's latch: no checkpoint (bit 7 clear) and
		 * no state notice (type 0) for slot 0. */
		zassert_false(pages[i][0] == 0xF5u && (pages[i][1] & 0x80u) == 0u,
			      "a checkpoint from the close's latch");
		zassert_false(pages[i][0] == 0xF5u && (pages[i][1] & 0xB0u) == 0x80u,
			      "a state notice from the close's latch");
		(void)pt_obj_feed(&o, pages[i]);
	}
	zassert_true(pt_obj_done(&o), "the signed close");
	zassert_equal(o.len, RADIANT_SEC_PROV_OBJ_CLOSE_BYTES);
	zassert_mem_equal(o.b + 19, close_man + 19, 8u, "the latched tick and accumulator");
	zassert_equal(o.b[54], 0u, "slot 0");
	zassert_equal(o.b[55] | (o.b[56] << 8) | (o.b[57] << 16) | ((uint32_t)o.b[58] << 24),
		      close_dt, "the acceptance device time");
	zassert_equal((int8_t)o.b[59], 3, "lowest dev_norm since open");
	zassert_equal((int8_t)o.b[60], 3, "highest dev_norm since open");
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_HELD);
}

/* The core refuses a close manifest failing the class or sibling check
 * (a device fault): nothing is signed and the session ends with a
 * terminal notice, never left open; the slot frees after its copies. */
ZTEST(prov_session, test_a_refused_close_manifest_ends_with_a_terminal_notice)
{
	struct mac_arg m = { .kind = 1u, .slot = 0u, .a = 0u, .b = 0u, .c = 1u, .x = 20u,
			     .y = 0xFFFFFFFFu };
	struct radiant_sec_prov_session_info info;
	uint8_t want[8];
	uint32_t n;

	open_slot(0u, 0u, 1u);
	mac(&m);                        /* while K_d2v exists */
	man_fill(close_man, 21u, 1u, 0u);
	close_man[0] = 2u;              /* not the certificate's class */
	ctl(0u, 1u, 0u, 1u, 2u);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_TERMINAL);
	n = drain();
	notice(want, 0u, 1u, (1u << 14) | 20u, m.tag);
	zassert_true(find(n, want), "terminal notice: end_reason 1, the last tick latched");
	(void)radiant_sec_prov_housekeeping(k_uptime_get_32());
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
	zassert_true(radiant_sec_prov_session_info(0u, &info));
	zassert_equal(info.state, RADIANT_SEC_PROV_SESS_FREE);
	zassert_false(open_in);
}

/* R83 with the close: one failed signature consumes its counter value and
 * the close is signed again at once over the manifest stored at
 * acceptance; two failures end the slot with no close, and the session
 * layer forgets it at the next housekeeping. */
ZTEST(prov_session, test_the_close_retry_and_a_close_that_never_signs)
{
	struct radiant_sec_prov_session_info info;
	struct pt_obj o;
	uint32_t ctr, n;

	open_slot(0u, 0u, 1u);
	man_fill(close_man, 21u, 77u, 0u);
	ctr = radiant_sec_prov_statement_counter();
	fake_prov_crypto_fail_signs(1u);
	ctl(0u, 1u, 0u, 1u, 2u);
	k_sleep(K_MSEC(50));
	n = drain();
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	zassert_true(pt_obj_done(&o));
	zassert_equal(o.b[7] | (o.b[8] << 8), (ctr + 2u) & 0xFFFFu, "the next counter value");
	zassert_mem_equal(o.b + 19, close_man + 19, 8u, "the manifest stored at acceptance");

	/* A second session in the other slot, whose close never signs: R129,
	 * the slot frees with no terminal notice and no close. */
	k_sleep(K_SECONDS(31));
	open_slot(1u, 3u, 3u);
	fake_prov_crypto_fail_signs(2u);
	ctl(1u, 1u, 0u, 1u, 4u);
	k_sleep(K_MSEC(50));
	n = drain();
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 0u; i < n; i++) {
		zassert_false(pt_obj_feed(&o, pages[i]), "a close object frame (R129)");
	}
	zassert_equal(count_kind(n, 0xD0u), 0u, "a terminal notice for slot 1 (R129)");
	(void)radiant_sec_prov_housekeeping(k_uptime_get_32());
	zassert_equal(count_kind(drain(), 0xD0u), 0u, "a terminal notice for slot 1 (R129)");
	zassert_equal(radiant_sec_prov_slot_state(1u), RADIANT_SEC_PROV_SLOT_FREE);
	zassert_true(radiant_sec_prov_session_info(1u, &info));
	zassert_equal(info.state, RADIANT_SEC_PROV_SESS_FREE);
}

/* R64 bounded: two grants not yet applied (a reached one whose boundary is
 * not latched, and a pending one) are kept; a set T that would need a
 * third is refused, naming the latest grant's code, so no announced grant
 * is ever broken. */
ZTEST(prov_session, test_the_grant_schedule_holds_two_and_refuses_a_third)
{
	struct radiant_sec_prov_session_info info;
	struct mac_arg m = { .kind = 1u, .slot = 0u, .a = 2u, .b = 1u };
	uint8_t want[8];
	uint32_t n;

	open_slot(0u, 3u, 1u);
	now_c = 21u * 65536u + 100u;           /* tick 21 */
	ctl(0u, 2u, 1u, 1u, 2u);               /* T 1: effective at 22 */
	now_c = 23u * 65536u;                  /* 22 reached, not latched */
	ctl(0u, 2u, 2u, 2u, 3u);               /* T 2: effective at 24 */
	now_c = 25u * 65536u;                  /* 24 reached, not latched */
	zassert_true(radiant_sec_prov_session_info(0u, &info));
	zassert_equal(info.grants, 2u);
	ctl(0u, 2u, 0u, 3u, 4u);               /* a third: refused */
	zassert_true(radiant_sec_prov_session_info(0u, &info));
	zassert_equal(info.grants, 2u, "no announced grant broken");
	zassert_equal(info.latest_t, 2u);
	n = drain();
	/* Refused: the latest grant's code (2), effective at its first
	 * boundary after the request (28), the request's counter. */
	m.x = 28u;
	m.y = 3u;
	mac(&m);
	notice(want, 0u, 1u, (1u << 19) | (2u << 17) | 28u, m.tag);
	zassert_true(find(n, want), "the refusal names T 2 at tick 28");
	/* The boundaries latched: the grants apply in order. */
	locked_by_port = true;
	radiant_sec_prov_session_latched(22u, 1u, 0u, 0u);
	radiant_sec_prov_session_latched(24u, 2u, 0u, 0u);
	locked_by_port = false;
	zassert_true(radiant_sec_prov_session_info(0u, &info));
	zassert_equal(info.grants, 0u);
	zassert_equal(info.t_code, 2u);
}

/* R58: the start notice is posted through its own entry point; when the
 * page queue is full of pages that may not be evicted, the session layer
 * posts it again at the next housekeeping, and the slot's checkpoints wait
 * for its first copy meanwhile. */
ZTEST(prov_session, test_the_start_notice_is_retried_over_a_full_queue)
{
	struct mac_arg m = { .kind = 1u, .slot = 0u, .a = 3u, .x = 24u };
	struct mac_arg ck = { .kind = 2u, .slot = 0u, .a = 3u, .x = 24u, .y = 0x777u };
	uint8_t fill[8] = { 0xF5u, 0xC0u | (1u << 4), 0, 0, 1, 2, 3, 4 };
	uint8_t want[8], want_ck[8];
	uint8_t vkey[64];
	uint32_t n, k, at_start = 0u, at_ck = 0u;

	memset(vkey, 0x31, sizeof(vkey));
	pt_open(1u, vkey, 3u, ctx15);
	k_sleep(K_MSEC(20));
	/* The opening statement but its last frame. */
	for (k = 0u; k < 25u; k++) {
		zassert_equal(pt_drain(pages, 1u), 1u);
	}
	/* The last frame is claimed; before it is committed the queue fills
	 * with another slot's notices, which nothing evicts. */
	zassert_true(radiant_node_provenance_tx_peek(pages[0]));
	for (k = 0u; k < 8u; k++) {
		zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, fill, 1u));
	}
	radiant_node_provenance_tx_commit();
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN);
	/* The first checkpoint's boundary latched meanwhile: its page waits for
	 * the start notice's first copy. */
	locked_by_port = true;
	radiant_sec_prov_session_latched(24u, 0x777u, 0u, 0u);
	locked_by_port = false;
	n = drain();
	zassert_true(n >= 10u, "the fill, then the start notice and the checkpoint");
	mac(&m);
	mac(&ck);
	notice(want, 0u, 1u, (3u << 17) | 24u, m.tag);
	want_ck[0] = 0xF5u;
	want_ck[1] = 24u >> 3;
	want_ck[2] = 0x77u;
	want_ck[3] = 0x07u;
	memcpy(want_ck + 4, ck.tag, 4u);
	for (k = 0u; k < n; k++) {
		if (at_start == 0u && memcmp(pages[k], want, 8u) == 0) {
			at_start = k + 1u;
		}
		if (memcmp(pages[k], want_ck, 8u) == 0) {
			at_ck = k + 1u;
		}
	}
	zassert_true(at_start != 0u, "the start notice, posted again once there was room");
	zassert_true(at_ck > at_start, "the checkpoint after the start notice (R58): %u, %u",
		     at_ck, at_start);
}

/* 12.1.8 "One clock": the echo's device time is C64 mod 2^32 and the tick
 * C64 >> 7, both from the one clock, so bits 7..31 of every echoed time
 * equal the low 25 bits of the tick at that instant - here across the
 * 32-bit wrap of device time, with a set T's effective tick on the same
 * grid. */
ZTEST(prov_session, test_echo_time_and_tick_share_one_clock_across_the_wrap)
{
	const uint64_t c64 = (1ull << 32) - 128u;   /* tick 0x1FFFFFF */
	struct mac_arg e1 = { .kind = 4u, .slot = 0u, .x = 1u, .y = (uint32_t)c64 };
	struct mac_arg t2 = { .kind = 1u, .slot = 0u, .a = 2u, .x = 0x2000000u, .y = 2u };
	struct mac_arg e3 = { .kind = 4u, .slot = 0u, .x = 3u, .y = 128u };
	uint8_t want[8];
	uint32_t n;

	now_c = c64 << 9;
	open_slot(0u, 3u, 1u);
	ctl(0u, 0u, 0u, 1u, 2u);                    /* keepalive at C64 c64 */
	ctl(0u, 2u, 2u, 2u, 3u);                    /* set T 2 in tick 0x1FFFFFF */
	n = drain();                                /* before echo 3 replaces it */
	mac(&e1);
	notice(want, 0u, 2u, (1u << 17) | (e1.y & 0x1FFFFu), e1.tag);
	zassert_true(find(n, want), "the echo before the wrap");
	zassert_equal(e1.y >> 7, 0x1FFFFFFu & (uint32_t)(c64 >> 7));
	mac(&t2);
	notice(want, 0u, 1u, (2u << 17) | (0x2000000u & 0x3FFFu), t2.tag);
	zassert_true(find(n, want), "the grant at the first boundary of T 2 after the request");
	now_c = (c64 + 256u) << 9;                  /* device time wrapped: 128 */
	ctl(0u, 0u, 0u, 3u, 4u);
	n = drain();
	mac(&e3);
	notice(want, 0u, 2u, (3u << 17) | 128u, e3.tag);
	zassert_true(find(n, want), "the echo after the wrap");
	zassert_equal(e3.y >> 7, 0x1FFFFFFu & (uint32_t)((c64 + 256u) >> 7));
}

/* ── Fix round 1 ─────────────────────────────────────────────────────── */

/* R131 (the 7a security review's M1): slot 1's holder sends a valid
 * keepalive before every provenance slot. Its echoes no longer hold off
 * slot 0's signed close: one echo per slot is queued, and after each echo
 * page the close takes the next. */
ZTEST(prov_session, test_r131_keepalives_on_one_slot_do_not_starve_the_others_close)
{
	struct pt_obj o;
	uint32_t ctr = 0u;
	bool done = false;

	open_slot(0u, 3u, 1u);
	k_sleep(K_SECONDS(31));
	open_slot(1u, 3u, 3u);
	man_fill(close_man, 21u, 77u, 0u);
	ctl(0u, 1u, 0u, 1u, 2u);
	k_sleep(K_MSEC(20));            /* the close is signed */
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CLOSE);
	for (uint32_t i = 0u; i < 120u && !done; i++) {
		k_sleep(K_MSEC(250));   /* inside the keepalive limit */
		ctr++;
		ctl(1u, 0u, 0u, ctr, (uint8_t)(4u + (ctr & 7u)));
		if (pt_drain(pages, 1u) == 1u) {
			(void)pt_obj_feed(&o, pages[0]);
		}
		done = pt_obj_done(&o);
	}
	zassert_true(done, "slot 0's close went out between slot 1's echoes");
	zassert_true(radiant_sec_prov_page_queued(1u) <= RADIANT_SEC_PROV_ECHO_COPIES,
		     "one keepalive echo queued for slot 1");
}

/* R131: a newer keepalive echo replaces one not yet sent and gets its full
 * copies. */
ZTEST(prov_session, test_r131_a_newer_keepalive_echo_replaces_the_queued_one)
{
	uint32_t dt = (uint32_t)(now_c >> 9);
	struct mac_arg e1 = { .kind = 4u, .slot = 0u, .x = 1u, .y = dt };
	struct mac_arg e2 = { .kind = 4u, .slot = 0u, .x = 2u, .y = dt };
	uint8_t w1[8], w2[8];
	uint32_t n;

	open_slot(0u, 3u, 1u);
	ctl(0u, 0u, 0u, 1u, 2u);
	ctl(0u, 0u, 0u, 2u, 3u);
	n = drain();
	mac(&e1);
	mac(&e2);
	notice(w1, 0u, 2u, (1u << 17) | (dt & 0x1FFFFu), e1.tag);
	notice(w2, 0u, 2u, (2u << 17) | (dt & 0x1FFFFu), e2.tag);
	zassert_equal(count(n, w1), 0u, "the replaced echo");
	zassert_equal(count(n, w2), RADIANT_SEC_PROV_ECHO_COPIES, "the newer echo, every copy");
}

/* R132: a keepalive echo, a state notice, a T-change notice and a close's
 * echo and final page that meet a full queue stay pending and go out once
 * there is room; nothing is dropped. The fill is another slot's notices,
 * which nothing evicts. */
static void fill_queue(void)
{
	static const uint8_t fill[8] = { 0xF5u, 0xC0u | (1u << 4), 0, 0, 1, 2, 3, 4 };

	for (uint32_t k = 0u; k < 8u; k++) {
		zassert_ok(radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, fill, 1u));
	}
}

ZTEST(prov_session, test_r132_replies_and_notices_wait_for_room_in_a_full_queue)
{
	uint32_t dt = (uint32_t)(now_c >> 9);
	struct mac_arg e1 = { .kind = 4u, .slot = 0u, .x = 1u, .y = dt };
	struct mac_arg st = { .kind = 3u, .slot = 0u, .x = 22u, .e = 1u };
	/* now_c is in tick 20: T 2 takes effect at 24. */
	struct mac_arg tc = { .kind = 1u, .slot = 0u, .a = 2u, .x = 24u, .y = 2u };
	uint8_t want[8];
	uint32_t n;

	open_slot(0u, 3u, 1u);
	mac(&st);
	mac(&tc);
	fill_queue();
	ctl(0u, 0u, 0u, 1u, 2u);
	locked_by_port = true;
	radiant_sec_prov_session_latched(22u, 5u, 1u, 22u);
	locked_by_port = false;
	n = drain();
	mac(&e1);
	notice(want, 0u, 2u, (1u << 17) | (dt & 0x1FFFFu), e1.tag);
	zassert_equal(count(n, want), RADIANT_SEC_PROV_ECHO_COPIES, "the keepalive echo");
	notice(want, 0u, 0u, (1u << 14) | 22u, st.tag);
	zassert_equal(count(n, want), RADIANT_SEC_PROV_NOTICE_COPIES, "the state notice");

	fill_queue();
	ctl(0u, 2u, 2u, 2u, 3u);
	n = drain();
	notice(want, 0u, 1u, (2u << 17) | 24u, tc.tag);
	zassert_equal(count(n, want), RADIANT_SEC_PROV_NOTICE_COPIES, "the T-change notice");

	man_fill(close_man, 22u, 9u, 1u);
	fill_queue();
	ctl(0u, 1u, 0u, 3u, 4u);
	k_sleep(K_MSEC(20));
	n = drain();
	zassert_equal(count_kind(n, 0xA0u), RADIANT_SEC_PROV_ECHO_COPIES, "the close's echo");
	zassert_equal(count_kind(n, 0xB0u), RADIANT_SEC_PROV_FINAL_COPIES, "the final page");
}

/* A boundary latched (on the measurement side's thread) just before a close
 * is accepted keeps its page: the latch work still pending is finished
 * before the close ends the session (the reference model queues it at the
 * latch). */
ZTEST(prov_session, test_a_boundary_latched_just_before_a_close_keeps_its_notice)
{
	struct mac_arg st = { .kind = 3u, .slot = 0u, .x = 22u, .e = 1u };
	struct direct_arg a = { .slot = 0u };
	uint8_t want[8];
	uint32_t n;

	open_slot(0u, 3u, 1u);
	mac(&st);
	ctl_frame(a.f, 0u, 1u, 0u, 1u, 2u);
	man_fill(close_man, 22u, 9u, 1u);
	locked_by_port = true;
	radiant_sec_prov_session_latched(22u, 9u, 1u, 22u);
	locked_by_port = false;
	(void)radiant_ant_provenance_locked(direct_fn, &a);
	zassert_true(a.ret);
	k_sleep(K_MSEC(20));
	n = drain();
	notice(want, 0u, 0u, (1u << 14) | 22u, st.tag);
	zassert_true(find(n, want), "the state notice of the boundary before the close");
}

/* The spare sub-op is dropped by the session layer itself before any MAC,
 * even with a tag that verifies, should the core ever pass one. */
ZTEST(prov_session, test_the_session_layer_drops_the_spare_sub_op)
{
	struct radiant_sec_prov_session_info info;
	struct direct_arg a = { .slot = 0u };

	open_slot(0u, 3u, 1u);
	ctl_frame(a.f, 0u, 3u, 0u, 1u, 2u);
	(void)radiant_ant_provenance_locked(direct_fn, &a);
	zassert_false(a.ret, "dropped");
	zassert_true(radiant_sec_prov_session_info(0u, &info));
	zassert_equal(info.state, RADIANT_SEC_PROV_SESS_OPEN);
	zassert_equal(info.n_last, 0u);
	zassert_equal(info.fails, 0u);
}

/* The session layer re-attached without the core reset beside it: no core
 * slot outlives its session. The next housekeeping ends it. */
ZTEST(prov_session, test_a_core_slot_with_no_session_is_ended)
{
	open_slot(0u, 3u, 1u);
	(void)radiant_ant_provenance_locked(attach_fn, (void *)&sport);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_OPEN);
	(void)radiant_sec_prov_housekeeping(k_uptime_get_32());
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
	zassert_equal(radiant_sec_prov_page_queued(0u), 0u);
}

/* R125: a close whose latch faults on the measurement side is not signed;
 * the slot ends with a terminal notice, end_reason 1. */
ZTEST(prov_session, test_r125_a_close_latch_fault_ends_with_a_terminal_notice)
{
	struct mac_arg m = { .kind = 1u, .slot = 0u, .a = 0u, .b = 0u, .c = 1u, .x = 20u,
			     .y = 0xFFFFFFFFu };
	uint8_t want[8];
	uint32_t n;

	open_slot(0u, 0u, 1u);
	mac(&m);                        /* while K_d2v exists */
	man_fill(close_man, 21u, 1u, 0u);
	close_rc = -5;
	ctl(0u, 1u, 0u, 1u, 2u);
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_TERMINAL);
	n = drain();
	notice(want, 0u, 1u, (1u << 14) | 20u, m.tag);
	zassert_true(find(n, want), "terminal notice: end_reason 1, the last tick latched");
	zassert_equal(count_kind(n, 0xA0u), 0u, "no echo for a close never signed");
	(void)radiant_sec_prov_housekeeping(k_uptime_get_32());
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_FREE);
}

/* R127: between a close's acceptance and its signature, control frames for
 * the slot - the close again included - are dropped at no charge. */
ZTEST(prov_session, test_r127_frames_while_a_close_is_signed_are_dropped)
{
	struct radiant_sec_prov_stats st0, st1;
	struct radiant_sec_prov_session_info info;
	uint8_t f[8];
	uint32_t n;

	open_slot(0u, 3u, 1u);
	man_fill(close_man, 21u, 77u, 0u);
	ctl_frame(f, 0u, 1u, 0u, 1u, 2u);
	zassert_true(pt_send(f));
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_CLOSING,
		      "the close waits for the worker");
	radiant_sec_prov_get_stats(&st0);
	f[2] = (uint8_t)((f[2] & 0xF0u) | 3u);  /* the same content, another tid */
	zassert_true(pt_send(f));
	ctl(0u, 0u, 0u, 2u, 4u);
	radiant_sec_prov_get_stats(&st1);
	zassert_equal(st1.ctl_dropped, st0.ctl_dropped + 2u);
	zassert_true(radiant_sec_prov_session_info(0u, &info));
	zassert_equal(info.fails, 0u);
	zassert_equal(info.n_last, 1u);
	k_sleep(K_MSEC(50));
	n = drain();
	zassert_equal(radiant_sec_prov_slot_state(0u), RADIANT_SEC_PROV_SLOT_HELD);
	zassert_equal(count_kind(n, 0xA0u), RADIANT_SEC_PROV_ECHO_COPIES,
		      "the close's echo only: no re-sent reply, no keepalive echo");
}

/* R72 after an R83 open retry: the fold starts from the manifest of the
 * signature that succeeded. */
ZTEST(prov_session, test_r72_fold_after_an_r83_open_retry)
{
	struct radiant_sec_prov_session_info info;

	hist0 = (struct radiant_sec_prov_hist){ .vouch = 0x04u, .dn_low = -2, .dn_high = 6,
						.dn_unavailable = true };
	fake_prov_crypto_fail_signs(1u);
	open_slot(0u, 3u, 1u);
	zassert_true(radiant_sec_prov_session_info(0u, &info));
	zassert_equal(info.hist.vouch, 0x04u);
	zassert_equal(info.hist.dn_low, -2);
	zassert_equal(info.hist.dn_high, 6);
	zassert_true(info.hist.dn_unavailable);
}

/* A port with no R72 fold for the opening manifest: the fold starts from
 * that manifest's own vouch byte and dev_norm. */
ZTEST(prov_session, test_no_port_fold_starts_from_the_opening_manifest)
{
	struct radiant_sec_prov_session_info info;

	hist_ok = false;
	open_slot(0u, 3u, 1u);
	zassert_true(radiant_sec_prov_session_info(0u, &info));
	zassert_equal(info.hist.vouch, 0u);
	/* man_fill() leaves 0x40 in every byte it does not set. */
	zassert_equal(info.hist.dn_low, 0x40);
	zassert_equal(info.hist.dn_high, 0x40);
	zassert_false(info.hist.dn_unavailable);
}

/* ── Fix round 2 (R144, R132) ──────────────────────────────────────────── */

/* Slots 0 and 1 open at T code 3. */
static void open_two(void)
{
	open_slot(0u, 3u, 1u);
	k_sleep(K_SECONDS(31));
	open_slot(1u, 3u, 3u);
}

static void set_t_burst(uint8_t slot, uint32_t n)
{
	for (uint32_t k = 0u; k < n; k++) {
		ctl(slot, 2u, (uint8_t)(2u + (k & 1u)), k + 1u, (uint8_t)((k + 4u) & 15u));
	}
}

/* R144 (probe_beat.py's set T rows): a set T burst on one slot leaves one
 * T-change notice queued for it, with its full copies. */
ZTEST(prov_session, test_r144_a_set_t_burst_queues_one_t_change_notice)
{
	open_two();
	set_t_burst(1u, 3u);
	zassert_equal(radiant_sec_prov_page_queued(1u), RADIANT_SEC_PROV_NOTICE_COPIES,
		      "one T-change notice, every copy");
}

/* R144: set T frames count toward the per-slot keepalive limit (burst one
 * second's worth), before any MAC. */
ZTEST(prov_session, test_r144_set_t_counts_toward_the_keepalive_limit)
{
	struct radiant_sec_prov_stats st0, st1;
	struct radiant_sec_prov_session_info info;

	open_two();
	radiant_sec_prov_get_stats(&st0);
	set_t_burst(1u, CONFIG_RADIANT_SEC_PROVENANCE_KEEPALIVE_PER_S + 2u);
	radiant_sec_prov_get_stats(&st1);
	zassert_equal(st1.keepalive_limited, st0.keepalive_limited + 2u);
	zassert_true(radiant_sec_prov_session_info(1u, &info));
	zassert_equal(info.n_last, CONFIG_RADIANT_SEC_PROVENANCE_KEEPALIVE_PER_S);
}

/* R144's bound: slot 0's close alone is out in 28 pages (its echo and final
 * page 3 each, 22 frames); beside a burst of four set T on slot 1 it is out
 * within 28 + 4 (one T-change notice), where each set T used to add four. */
ZTEST(prov_session, test_r144_a_set_t_burst_holds_the_others_close_back_by_one_notice)
{
	struct pt_obj o;
	uint32_t k;

	open_two();
	man_fill(close_man, 21u, 77u, 0u);
	set_t_burst(1u, 4u);
	ctl(0u, 1u, 0u, 1u, 2u);
	k_sleep(K_MSEC(20));            /* the close is signed */
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CLOSE);
	for (k = 0u; k < 28u + 4u && !pt_obj_done(&o); k++) {
		zassert_equal(pt_drain(pages, 1u), 1u);
		(void)pt_obj_feed(&o, pages[0]);
	}
	zassert_true(pt_obj_done(&o), "slot 0's close within 32 pages");
}

/* R132 (the re-check's LOW 3): a T-change notice that met a full queue is
 * not dropped by the next accepted keepalive; both go out. */
ZTEST(prov_session, test_r132_a_pending_t_change_notice_survives_a_keepalive)
{
	uint32_t dt = (uint32_t)(now_c >> 9);
	/* now_c is in tick 20: T 2 takes effect at 24. */
	struct mac_arg tc = { .kind = 1u, .slot = 0u, .a = 2u, .x = 24u, .y = 1u };
	struct mac_arg e2 = { .kind = 4u, .slot = 0u, .x = 2u, .y = dt };
	uint8_t want[8];
	uint32_t n;

	open_slot(0u, 3u, 1u);
	mac(&tc);
	mac(&e2);
	fill_queue();
	ctl(0u, 2u, 2u, 1u, 2u);        /* its T-change notice waits for room */
	ctl(0u, 0u, 0u, 2u, 3u);        /* then a keepalive */
	n = drain();
	notice(want, 0u, 1u, (2u << 17) | 24u, tc.tag);
	zassert_equal(count(n, want), RADIANT_SEC_PROV_NOTICE_COPIES, "the T-change notice");
	notice(want, 0u, 2u, (2u << 17) | (dt & 0x1FFFFu), e2.tag);
	zassert_equal(count(n, want), RADIANT_SEC_PROV_ECHO_COPIES, "the keepalive echo");
}

/* Arbitrary session control on an open session: a frame without its tag
 * accepts nothing, whatever sub-op it names; then keyholders' frames of
 * arbitrary sub-op, T and counter, to the close and past it. */
ZTEST(prov_session, test_arbitrary_session_control)
{
	static uint8_t f[8];
	struct radiant_sec_prov_session_info info;
	uint32_t seed = 0xF5u;
	uint32_t counter = 0u;
	uint32_t forged = 0u;
	uint32_t n;

	open_slot(0u, 3u, 1u);
	for (uint32_t i = 0u; i < 2000u; i++) {
		sweep_at(i);
		sweep_bytes(&seed, f, sizeof(f));
		f[0] = 0xF6u;
		f[1] = 0u;
		f[2] = (uint8_t)((RADIANT_SEC_PROV_OP_SESSION_CTL << 4) | (f[2] & 0x0Fu));
		(void)pt_send(f);
		if (!radiant_sec_prov_session_info(0u, &info) ||
		    info.state != RADIANT_SEC_PROV_SESS_OPEN) {
			break; /* ended by its failures (12.1.10) */
		}
		forged++;
		zassert_equal(info.n_last, 0u, "a forged frame was accepted");
		(void)drain();
	}
	zassert_true(forged >= CONFIG_RADIANT_SEC_PROVENANCE_F_DEV - 1 && forged < 2000u,
		     "ended after %u forged frames", forged);
	k_sleep(K_SECONDS(600));
	(void)drain();

	for (uint32_t i = 0u; i < 2000u; i++) {
		uint32_t r = sweep_rnd(&seed);

		sweep_at(2000u + i);
		if (!radiant_sec_prov_session_info(0u, &info) ||
		    info.state == RADIANT_SEC_PROV_SESS_FREE) {
			uint8_t vkey[64];

			k_sleep(K_SECONDS(600));
			(void)drain();
			sweep_bytes(&seed, vkey, sizeof(vkey));
			vkey[0] = 1u;
			vkey[63] = 2u;
			pt_open((uint8_t)(r & 15u), vkey, (uint8_t)(r >> 4) & 3u, ctx15);
			k_sleep(K_MSEC(20));
			(void)drain();
			continue;
		}
		if (info.state == RADIANT_SEC_PROV_SESS_HELD && sweep_rnd(&seed) % 16u == 0u) {
			k_sleep(K_SECONDS(600)); /* a closed session is forgotten */
		}
		if (radiant_sec_prov_slot_k_v2d(0u) != NULL) {
			uint8_t sub = (r & 0x700u) == 0u ? 2u : (uint8_t)((r >> 8) & 1u);
			uint32_t last = info.n_last;

			/* the last one again, or one of the next two */
			counter = last + (r >> 6) % 3u;
			ctl_frame(f, 0u, sub, (uint8_t)(r >> 12) & 3u, counter,
				  (uint8_t)(r >> 16) & 15u);
			(void)pt_send(f);
			for (uint8_t s = 0u; s < 3u; s++) { /* keepalive, set T, close */
				(void)sweep_took("control", s,
						 s == sub &&
						 radiant_sec_prov_session_info(0u, &info) &&
						 info.n_last > last);
			}
		}
		now_c += sweep_rnd(&seed) & 0xFFFFu;
		k_sleep(K_MSEC(sweep_rnd(&seed) % 200u));
		n = pt_drain(pages, r % 8u);
		for (uint32_t k = 0u; k < n; k++) {
			zassert_true(pages[k][0] == 0xF5u || pages[k][0] == 0xF6u);
		}
	}
	sweep_reached(10u);
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE && !CONFIG_RADIANT_SEC_PROVENANCE_PSA */
