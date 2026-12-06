/* SPDX-License-Identifier: Apache-2.0 */
/*
 * prov_session_runner.c - the differential session vectors against the C
 * device. See prov_session_runner.h.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 through the reference
 * device's record (prov_session_vectors.h, tools/gen_prov_session_c_vectors.py).
 *
 * WHAT IS UNDER TEST. The C device end to end below the application: the
 * core (radiant_sec_provenance.c: transport, slots, jobs), the session
 * layer (radiant_sec_prov_session.c) and the measurement side
 * (radiant_profile_provenance.c: latch, epoch, manifest, the close's latch)
 * on one energy accumulator, wired as apps/common/prov_glue.c wires them -
 * the measurement side's hooks hand the session layer plain integers, the
 * session layer reaches the measurement side through its port - but with
 * this harness's clock, so every instant is the reference's own. The node
 * port boots the device from the set-1 key and certificate and forwards
 * the core's hooks to the session layer (radiant_node_provenance_use_
 * session_layer()).
 *
 * HOW IT DRIVES IT. Every event runs inside radiant_ant_provenance_locked()
 * (api_lock in the product; CMAC asserts it), so the node port's worker,
 * which takes the same lock, never runs a job or a housekeeping pass of its
 * own meanwhile; and this thread never sleeps. Jobs are begun, run and
 * finished at the instants the reference signed. The port's lock is a
 * no-op: this is one thread. Times: counts for the measurement side and the
 * session layer, ms = at * 1000 / 32768 for the core.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_node_nvm.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_provenance.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_prov_session.h>
#include <radiant/radiant_sec_provenance.h>
#include <radiant/radiant_sec_provenance_crypto.h>

#include "fake_nvm.h"
#include "prov_session_runner.h"
#include "prov_session_vectors.h"

#define PSV_CH 3u

static char  *g_msg;
static size_t g_n;
static bool   g_fail;

static void failf(const char *fmt, ...)
{
	va_list ap;

	if (g_fail) {
		return;
	}
	g_fail = true;
	va_start(ap, fmt);
	(void)vsnprintk(g_msg, g_n, fmt, ap);
	va_end(ap);
}

static void hex8(char out[17], const uint8_t *p)
{
	static const char d[] = "0123456789abcdef";

	for (int i = 0; i < 8; i++) {
		out[2 * i] = d[p[i] >> 4];
		out[2 * i + 1] = d[p[i] & 15u];
	}
	out[16] = '\0';
}

/* ── The device's measurement side and the harness clock ─────────────── */

static struct radiant_profile_prov prov;
static struct radiant_profile_energy acc;
static uint64_t clk;
static struct radiant_sec_prov_job job;

static uint16_t rec_epoch(const uint8_t *rec)
{
	return (uint16_t)(rec[RADIANT_PROFILE_PROV_SET_EPOCH] |
			  (rec[RADIANT_PROFILE_PROV_SET_EPOCH + 1] << 8));
}

static uint32_t rec_first(const uint8_t *rec)
{
	const uint8_t *p = rec + RADIANT_PROFILE_PROV_SET_FIRST_TICK;

	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static unsigned int h_lock(void *u)
{
	ARG_UNUSED(u);
	return 0u;
}

static void h_unlock(unsigned int k, void *u)
{
	ARG_UNUSED(k);
	ARG_UNUSED(u);
}

static uint64_t h_now(void *u)
{
	ARG_UNUSED(u);
	return clk;
}

static void h_open(bool open, void *u)
{
	ARG_UNUSED(u);
	radiant_profile_prov_set_sessions_open(&prov, open);
}

static bool h_hist(struct radiant_sec_prov_hist *out, void *u)
{
	struct radiant_profile_prov_hist h;
	bool ok = radiant_profile_prov_statement_hist(&prov, &h);

	ARG_UNUSED(u);
	out->vouch = h.vouch;
	out->dn_low = h.dn_low;
	out->dn_high = h.dn_high;
	out->dn_unavailable = h.dn_unavailable;
	return ok;
}

static void h_last(uint32_t *next, uint16_t *epoch, uint32_t *first, void *u)
{
	const struct radiant_profile_prov_latched *lt = radiant_profile_prov_last(&prov);

	ARG_UNUSED(u);
	*next = (uint32_t)prov.next_n;
	*epoch = rec_epoch(lt->settings);
	*first = rec_first(lt->settings);
}

static int h_close(uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES], uint32_t *dt, uint32_t *a,
		   void *u)
{
	ARG_UNUSED(u);
	return radiant_profile_prov_close(&prov, clk, man, dt, a);
}

static const struct radiant_sec_prov_session_port port = {
	.lock = h_lock,
	.unlock = h_unlock,
	.now = h_now,
	.sessions_open = h_open,
	.statement_hist = h_hist,
	.last_latch = h_last,
	.close_latch = h_close,
	.user = NULL,
};

static void hook_latched(const struct radiant_profile_prov_latched *lt, void *u)
{
	ARG_UNUSED(u);
	radiant_sec_prov_session_latched(lt->tick, lt->energy, rec_epoch(lt->settings),
					 rec_first(lt->settings));
}

static void hook_state(uint64_t at, uint8_t vouch, int8_t dn, void *u)
{
	ARG_UNUSED(at);
	ARG_UNUSED(u);
	radiant_sec_prov_session_state_changed(vouch, dn);
}

static const struct radiant_profile_prov_hooks hooks = {
	.latched = hook_latched,
	.state_changed = hook_state,
	.user = NULL,
};

static void energy_hook(const struct radiant_profile_energy *e,
			const struct radiant_profile_energy_update *u, void *user)
{
	ARG_UNUSED(user);
	if (radiant_profile_prov_update(&prov, e, u, clk) != 0) {
		failf("the latch refused E(B(n)) at %u", (unsigned int)clk);
	}
}

static int manifest_fn(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES], void *ctx)
{
	int rc;

	ARG_UNUSED(ctx);
	rc = radiant_profile_prov_manifest(&prov, clk, out, NULL);
	return (rc == 0) ? RADIANT_SEC_OK : (rc == -EAGAIN ? RADIANT_SEC_EAGAIN : RADIANT_SEC_ESTATE);
}

/* ── Set-up ──────────────────────────────────────────────────────────── */

static const struct psv_scenario *sc;
static size_t ev_i;

static bool params_ok(void)
{
	static const struct {
		const char *what;
		uint32_t vec;
		uint32_t build;
	} p[] = {
		{ "hold_ms", 0, CONFIG_RADIANT_SEC_PROVENANCE_HOLD_S * 1000u },
		{ "sign_ms", 1, CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S * 1000u },
		{ "open_ms", 2, CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S * 1000u },
		{ "status_ms", 3, CONFIG_RADIANT_SEC_PROVENANCE_STATUS_INTERVAL_S * 1000u },
		{ "dup_ms", 4, CONFIG_RADIANT_SEC_PROVENANCE_DUP_REPLY_S * 1000u },
		{ "keepalive_per_s", 5, CONFIG_RADIANT_SEC_PROVENANCE_KEEPALIVE_PER_S },
		{ "burst", 6, CONFIG_RADIANT_SEC_PROVENANCE_REQ_BURST },
		{ "refill", 7, CONFIG_RADIANT_SEC_PROVENANCE_REQ_REFILL },
		{ "f_dev", 8, CONFIG_RADIANT_SEC_PROVENANCE_F_DEV },
		{ "sessions", 9, CONFIG_RADIANT_SEC_PROVENANCE_SESSIONS },
		{ "notice copies", 10, RADIANT_SEC_PROV_NOTICE_COPIES },
		{ "echo copies", 11, RADIANT_SEC_PROV_ECHO_COPIES },
		{ "final copies", 12, RADIANT_SEC_PROV_FINAL_COPIES },
		{ "idle", 13, RADIANT_SEC_PROV_IDLE_COUNTS },
		{ "lifetime", 14, RADIANT_SEC_PROV_LIFETIME_COUNTS },
	};
	const uint32_t vec[] = {
		sc->hold_ms, sc->sign_ms, sc->open_ms, sc->status_ms, sc->dup_ms,
		sc->keepalive_per_s, sc->burst, sc->refill, sc->f_dev, sc->sessions,
		sc->notice, sc->echo, sc->final, sc->idle, sc->lifetime,
	};

	for (size_t i = 0u; i < ARRAY_SIZE(p); i++) {
		if (vec[p[i].vec] != p[i].build) {
			failf("%s: params %s = %u, this build %u", sc->name, p[i].what,
			      (unsigned int)vec[p[i].vec], (unsigned int)p[i].build);
			return false;
		}
	}
	/* The RESEND cap has a test override (vector set 1 raises it). */
	radiant_sec_prov_test_resend_max(sc->resend_max);
	return true;
}

static void attach_fn(void *arg)
{
	radiant_sec_prov_session_attach(arg);
}

static bool boot(void)
{
	struct radiant_sec_prov_serve_cfg cfg = { .floor_t = sc->floor_t,
						  .budget16 = sc->budget16 };
	uint32_t prev = PSV_BOOT_COUNTER - 1u;
	enum radiant_sec_prov_state st;

	radiant_node_provenance_quiesce();
	fake_nvm_wipe();
	if (radiant_node_nvm_init() != RADIANT_NODE_NVM_OK ||
	    radiant_node_nvm_store(RADIANT_NODE_NVM_KEY_PROV_KEY, psv_device_priv, 32u) !=
		    RADIANT_NODE_NVM_OK ||
	    radiant_node_nvm_store(RADIANT_NODE_NVM_KEY_PROV_CERT, psv_cert, 120u) !=
		    RADIANT_NODE_NVM_OK ||
	    radiant_node_nvm_store(RADIANT_NODE_NVM_KEY_PROV_BOOT, &prev, sizeof(prev)) !=
		    RADIANT_NODE_NVM_OK) {
		failf("%s: the device records could not be stored", sc->name);
		return false;
	}
	fake_nvm_reboot();
	st = radiant_node_provenance_init();
	if (st != RADIANT_SEC_PROV_ACTIVE || radiant_sec_prov_boot_counter() != PSV_BOOT_COUNTER) {
		failf("%s: boot state %d, boot counter %u", sc->name, (int)st,
		      (unsigned int)radiant_sec_prov_boot_counter());
		return false;
	}
	radiant_profile_energy_init(&acc);
	if (radiant_profile_energy_start(&acc, 0u) != 0 ||
	    radiant_profile_prov_init(&prov, &sc->cfg, &acc) != 0) {
		failf("%s: the measurement side refused the state", sc->name);
		return false;
	}
	radiant_profile_prov_set_hooks(&prov, &hooks);
	radiant_profile_energy_set_hook(&acc, energy_hook, NULL);
	memcpy(cfg.channel_id, psv_serving, 4u);
	clk = 0u;
	if (radiant_node_provenance_serve(PSV_CH, &cfg, manifest_fn, NULL) != RADIANT_SEC_OK) {
		failf("%s: serve refused", sc->name);
		return false;
	}
	(void)radiant_ant_provenance_locked(attach_fn, (void *)&port);
	radiant_node_provenance_use_session_layer(true);
	return true;
}

static void shut_down(void)
{
	radiant_node_provenance_use_session_layer(false);
	radiant_node_provenance_quiesce();
	(void)radiant_ant_provenance_locked(attach_fn, NULL);
	radiant_profile_energy_set_hook(&acc, NULL, NULL);
	radiant_sec_prov_crypto_test_next_eph(NULL);
	radiant_sec_prov_test_resend_max(CONFIG_RADIANT_SEC_PROVENANCE_RESEND_MAX);
}

/* ── One event ───────────────────────────────────────────────────────── */

static void sign(const struct psv_ev *e, uint32_t ms)
{
	static const enum radiant_sec_prov_job_kind kinds[] = {
		RADIANT_SEC_PROV_JOB_STATEMENT, RADIANT_SEC_PROV_JOB_OPEN,
		RADIANT_SEC_PROV_JOB_CLOSE,
	};
	int rc = radiant_sec_prov_job_begin(ms, &job);

	if (rc != RADIANT_SEC_OK || e->flag > 2u || job.kind != kinds[e->flag]) {
		failf("%s: event %u at %u: the reference signs (kind %u), the device "
		      "begins rc %d kind %d", sc->name, (unsigned int)ev_i, (unsigned int)e->at,
		      e->flag, rc, (rc == RADIANT_SEC_OK) ? (int)job.kind : -1);
		return;
	}
	if (job.kind == RADIANT_SEC_PROV_JOB_OPEN) {
		if (e->k >= sc->n_eph) {
			failf("%s: event %u: no ephemeral key %u", sc->name, (unsigned int)ev_i,
			      e->k);
			return;
		}
		radiant_sec_prov_crypto_test_next_eph(sc->eph[e->k]);
	}
	radiant_sec_prov_job_run(&job);
	if (job.rc != RADIANT_SEC_OK) {
		failf("%s: event %u: the signature failed (%d)", sc->name, (unsigned int)ev_i,
		      job.rc);
	}
	radiant_sec_prov_job_finish(ms, &job);
	radiant_sec_prov_crypto_test_next_eph(NULL);
}

static void offer(const struct psv_ev *e, uint32_t ms)
{
	uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES];
	bool got = radiant_sec_prov_tx_peek(ms, page);
	bool want = (e->flag & 2u) != 0u;
	char g[17], w[17];

	if (got != want || (want && memcmp(page, sc->pool[e->k], 8u) != 0)) {
		hex8(g, got ? page : (const uint8_t *)"\0\0\0\0\0\0\0\0");
		hex8(w, want ? sc->pool[e->k] : (const uint8_t *)"\0\0\0\0\0\0\0\0");
		failf("%s: event %u at %u (%u ms): offered %s, reference %s", sc->name,
		      (unsigned int)ev_i, (unsigned int)e->at, (unsigned int)ms,
		      got ? g : "nothing", want ? w : "nothing");
		return;
	}
	if (got && (e->flag & 1u) != 0u) {
		radiant_sec_prov_tx_commit(ms);
	}
}

static void event_fn(void *arg)
{
	const struct psv_ev *e = arg;
	uint32_t ms = (uint32_t)(((uint64_t)e->at * 1000u) / 32768u);
	struct radiant_profile_energy_update u;
	struct radiant_profile_prov_fields f;
	int rc;

	clk = e->at;
	switch (e->op) {
	case PSV_RX:
		(void)radiant_sec_prov_rx(ms, sc->pool[e->k]);
		break;
	case PSV_OFFER:
		offer(e, ms);
		break;
	case PSV_UPDATE:
		u.end = e->at;
		u.dt = e->dt;
		u.power_w = e->val;
		if (radiant_profile_energy_update(&acc, &u) != 0) {
			failf("%s: event %u: the accumulator refused an update", sc->name,
			      (unsigned int)ev_i);
		}
		break;
	case PSV_TRANSMIT:
		radiant_profile_prov_transmit(&prov, e->at);
		break;
	case PSV_SIGN:
		sign(e, ms);
		break;
	case PSV_TIMER:
	case PSV_ADVANCE:
		(void)radiant_sec_prov_housekeeping(ms);
		break;
	case PSV_DEVNORM:
		rc = radiant_profile_prov_dev_norm(&prov, e->at, (int8_t)e->val);
		if (rc < 0) {
			failf("%s: event %u: dev_norm refused (%d)", sc->name, (unsigned int)ev_i,
			      rc);
		}
		break;
	case PSV_VOUCH:
		memset(&f, 0, sizeof(f));
		f.vouch = (uint8_t)e->val;
		rc = radiant_profile_prov_change(&prov, e->at, &f, RADIANT_PROFILE_PROV_F_VOUCH);
		if (rc < 0) {
			failf("%s: event %u: vouch change refused (%d)", sc->name,
			      (unsigned int)ev_i, rc);
		}
		break;
	default:
		failf("%s: event %u: unknown op %u", sc->name, (unsigned int)ev_i, e->op);
		break;
	}
}

unsigned psv_scenario_count(void)
{
	return ARRAY_SIZE(psv_scenarios);
}

const char *psv_scenario_name(unsigned i)
{
	return (i < ARRAY_SIZE(psv_scenarios)) ? psv_scenarios[i].name : "";
}

int psv_scenario(unsigned i, char *msg, size_t n)
{
	g_msg = msg;
	g_n = n;
	g_fail = false;
	if (n > 0u) {
		msg[0] = '\0';
	}
	if (i >= ARRAY_SIZE(psv_scenarios)) {
		failf("no scenario %u", i);
		return 1;
	}
	sc = &psv_scenarios[i];
	if (params_ok() && boot()) {
		for (ev_i = 0u; ev_i < sc->n_ev && !g_fail; ev_i++) {
			(void)radiant_ant_provenance_locked(event_fn, (void *)&sc->ev[ev_i]);
		}
	}
	shut_down();
	return g_fail ? 1 : 0;
}
