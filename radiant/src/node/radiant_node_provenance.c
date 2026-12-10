/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_node_provenance.c - device provenance's node port: records, boot
 * sequence, worker thread, request intercept. See radiant_node_provenance.h.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 (12.1.8 "Boot check",
 * 12.3.9) and docs/decisions.md#adr-0026; the
 * PSA Certified Crypto API 1.1 through the seam
 * (include/radiant/radiant_sec_provenance_crypto.h) only. The worker and the
 * locked wrapper are ported from the phase 0 spike (branch wip/prov-spike:
 * spike_dev.c's worker, radiant_ant_prov_spike_locked()), not merged.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_node_nvm.h>
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_prov_session.h>
#include <radiant/radiant_sec_provenance.h>
#include <radiant/radiant_sec_provenance_crypto.h>

LOG_MODULE_REGISTER(radiant_provenance, LOG_LEVEL_INF);

/* The signing wait (12.1.8 point 3) is at most min(U, 1 s); the worker polls
 * the glue at this period while it waits, and gives the request up after
 * MANIFEST_GIVE_UP_MS (the 1 s bound and a margin), so a glue fault cannot
 * leave the device BUSY for ever. Slow profiles can request a bounded
 * override in the serving configuration (maximum 30 s). */
#define MANIFEST_RETRY_MS   20
#define MANIFEST_GIVE_UP_MS 1500

/* While the core has something on a clock (a hold, a held close, the
 * ignore list), the worker runs its housekeeping this often, so holds end
 * and a held close's slot and K_v2d go on time with no verifier in range
 * and no slot claimed (12.3.6). Holds are 30 s and 5 min, so a second's
 * lateness is immaterial. */
#define HOUSEKEEPING_MS     1000

static struct {
	enum radiant_sec_prov_state state;
	bool     have_key;
	uint8_t  pub_c[RADIANT_SEC_PROV_PUB_C_BYTES];
	volatile bool serving;
	uint8_t  ch;
	uint32_t manifest_wait_ms;
	radiant_node_provenance_manifest_fn fn;
	void    *fn_ctx;
	struct radiant_node_provenance_stats stats;
} p;

/* The one job in flight; lives across the lock release. */
static struct radiant_sec_prov_job job;

static K_SEM_DEFINE(work_sem, 0, 1);
static K_THREAD_STACK_DEFINE(worker_stack, CONFIG_RADIANT_SEC_PROVENANCE_STACK_SIZE);
static struct k_thread worker_thread;
static bool worker_started;

static void locked(void (*fn)(void *), void *arg)
{
	p.stats.lock_takes++;
	(void)radiant_ant_provenance_locked(fn, arg);
}

/* ── Port hooks the core calls (under the lock) ────────────────────────── */

int radiant_sec_prov_port_manifest(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES])
{
	if (p.fn == NULL) {
		return RADIANT_SEC_ENOTSUP;
	}
	return p.fn(out, p.fn_ctx);
}

void radiant_sec_prov_port_job_signal(void)
{
	k_sem_give(&work_sem);
}

/* The session layer's handlers. Each is swapped under api_lock, which every
 * core call that invokes it holds, so a handler never changes under a call
 * in progress; each call site reads its pointer once. A setter returns the
 * handler it replaced, so a caller can put it back. */
#define HANDLER_SWAP(name, type, var)                                         \
	static void name##_swap(void *arg)                                    \
	{                                                                     \
		type *fn = arg;                                               \
		type old = var;                                               \
									      \
		var = *fn;                                                    \
		*fn = old;                                                    \
	}                                                                     \
	type radiant_node_provenance_set_##name(type fn)                     \
	{                                                                     \
		locked(name##_swap, &fn);                                     \
		return fn;                                                    \
	}

static radiant_node_provenance_session_ctl_fn session_ctl_fn;
HANDLER_SWAP(session_ctl_fn, radiant_node_provenance_session_ctl_fn, session_ctl_fn)

bool radiant_sec_prov_port_session_ctl(uint32_t now_ms, uint8_t slot,
				       enum radiant_sec_prov_slot_state st,
				       const uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES])
{
	/* The session layer (provenance package 7a) registers the handler
	 * that verifies the frame under the slot's K_v2d and acts on it. With
	 * none, nothing takes a control frame. */
	radiant_node_provenance_session_ctl_fn fn = session_ctl_fn;

	p.stats.ctl_offered++;
	return (fn != NULL) && fn(now_ms, slot, st, frame);
}

static radiant_node_provenance_ctl_dup_fn ctl_dup_fn;
HANDLER_SWAP(ctl_duplicate_fn, radiant_node_provenance_ctl_dup_fn, ctl_dup_fn)

bool radiant_sec_prov_port_ctl_is_duplicate(uint8_t slot,
					     const uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES])
{
	/* The session layer (package 7a) registers the check; with none,
	 * nothing has been accepted, so nothing is a duplicate. */
	radiant_node_provenance_ctl_dup_fn fn = ctl_dup_fn;

	return (fn != NULL) && fn(slot, frame);
}

static radiant_node_provenance_close_expired_fn close_expired_fn;
HANDLER_SWAP(close_expired_fn, radiant_node_provenance_close_expired_fn, close_expired_fn)

void radiant_sec_prov_port_close_expired(uint8_t slot, uint32_t expiry_ms)
{
	/* Package 7a registers the session layer's handler. */
	radiant_node_provenance_close_expired_fn fn = close_expired_fn;

	if (fn != NULL) {
		fn(slot, expiry_ms);
	}
}

static radiant_node_provenance_slot_open_fn slot_open_fn;
HANDLER_SWAP(slot_open_fn, radiant_node_provenance_slot_open_fn, slot_open_fn)

void radiant_sec_prov_port_slot_open(uint32_t now_ms, uint8_t slot)
{
	/* Package 7a registers the handler that sends the start notice
	 * (12.3.6). */
	radiant_node_provenance_slot_open_fn fn = slot_open_fn;

	p.stats.slots_opened++;
	if (fn != NULL) {
		fn(now_ms, slot);
	}
}

static radiant_node_provenance_session_signed_fn session_signed_fn;
HANDLER_SWAP(session_signed_fn, radiant_node_provenance_session_signed_fn, session_signed_fn)

void radiant_sec_prov_port_session_signed(uint32_t now_ms, uint8_t slot,
					  const uint8_t manifest[RADIANT_SEC_PROV_MANIFEST_BYTES],
					  uint8_t t_code)
{
	radiant_node_provenance_session_signed_fn fn = session_signed_fn;

	if (fn != NULL) {
		fn(now_ms, slot, manifest, t_code);
	}
}

static radiant_node_provenance_session_poll_fn session_poll_fn;
HANDLER_SWAP(session_poll_fn, radiant_node_provenance_session_poll_fn, session_poll_fn)

void radiant_sec_prov_port_session_poll(uint32_t now_ms)
{
	radiant_node_provenance_session_poll_fn fn = session_poll_fn;

	if (fn != NULL) {
		fn(now_ms);
	}
}

static void use_session_fn(void *arg)
{
	bool on = *(bool *)arg;

	session_ctl_fn = on ? radiant_sec_prov_session_ctl : NULL;
	ctl_dup_fn = on ? radiant_sec_prov_session_is_duplicate : NULL;
	slot_open_fn = on ? radiant_sec_prov_session_slot_open : NULL;
	close_expired_fn = on ? radiant_sec_prov_session_close_expired : NULL;
	session_signed_fn = on ? radiant_sec_prov_session_signed : NULL;
	session_poll_fn = on ? radiant_sec_prov_session_poll : NULL;
}

void radiant_node_provenance_use_session_layer(bool on)
{
	locked(use_session_fn, &on);
}

/* ── The worker ────────────────────────────────────────────────────────── */

struct begin_arg {
	int rc;
};

static void begin_fn(void *arg)
{
	struct begin_arg *b = arg;

	b->rc = radiant_sec_prov_job_begin(k_uptime_get_32(), &job);
}

static void finish_fn(void *arg)
{
	ARG_UNUSED(arg);
	radiant_sec_prov_job_finish(k_uptime_get_32(), &job);
}

static void abandon_fn(void *arg)
{
	ARG_UNUSED(arg);
	radiant_sec_prov_job_abandon();
}

static void housekeeping_fn(void *arg)
{
	bool *timed = arg;

	*timed = radiant_sec_prov_housekeeping(k_uptime_get_32());
	p.stats.housekeeping++;
}

static void worker(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	bool timed = false;

	for (;;) {
		bool     waiting = false;
		uint32_t since = 0u;
		int      woke;

		woke = k_sem_take(&work_sem, timed ? K_MSEC(HOUSEKEEPING_MS) : K_FOREVER);
		/* The clocked part first. The unlocked hint keeps a device with
		 * nothing on a clock (no verifier) from taking the lock; a stale
		 * zero is safe, because the edge that sets it also gives the
		 * semaphore. */
		if (radiant_sec_prov_timer_hint != 0u) {
			locked(housekeeping_fn, &timed);
		} else {
			timed = false;
		}
		if (woke != 0 || radiant_sec_prov_job_hint == 0u) {
			/* A timeout, or a wake for the clock alone: no job. A
			 * stale zero is safe, because queueing a job sets the
			 * hint before it gives the semaphore. */
			continue;
		}
		for (;;) {
			struct begin_arg ba = { .rc = RADIANT_SEC_ENOKEY };

			/* Snapshot under the lock ... */
			locked(begin_fn, &ba);
			if (ba.rc == RADIANT_SEC_ENOKEY) {
				break;
			}
			if (ba.rc == RADIANT_SEC_EAGAIN) {
				if (!waiting) {
					waiting = true;
					since = k_uptime_get_32();
				} else if ((uint32_t)(k_uptime_get_32() - since) >=
					   (p.manifest_wait_ms != 0u ? p.manifest_wait_ms :
					    MANIFEST_GIVE_UP_MS)) {
					locked(abandon_fn, NULL);
					waiting = false;
					continue;
				}
				k_sleep(K_MSEC(MANIFEST_RETRY_MS));
				continue;
			}
			waiting = false;
			if (ba.rc != RADIANT_SEC_OK) {
				continue; /* the core dropped it; look again */
			}
			/* ... the PSA call with the lock released ... */
			radiant_sec_prov_job_run(&job);
			p.stats.jobs++;
			/* ... and publish in one step. */
			locked(finish_fn, NULL);
		}
	}
}

static void worker_start(void)
{
	if (worker_started) {
		return;
	}
	worker_started = true;
	(void)k_thread_create(&worker_thread, worker_stack,
			      K_THREAD_STACK_SIZEOF(worker_stack), worker, NULL, NULL,
			      NULL, CONFIG_RADIANT_SEC_PROVENANCE_PRIORITY, 0, K_NO_WAIT);
	(void)k_thread_name_set(&worker_thread, "radiant_prov");
}

/* ── Boot ──────────────────────────────────────────────────────────────── */

static const char *state_name(enum radiant_sec_prov_state s)
{
	switch (s) {
	case RADIANT_SEC_PROV_UNPROVISIONED:      return "no certificate yet";
	case RADIANT_SEC_PROV_ACTIVE:             return "active";
	case RADIANT_SEC_PROV_DISABLED_MISMATCH:  return "DISABLED: certificate key is not the device key";
	case RADIANT_SEC_PROV_DISABLED_NO_KEY:    return "DISABLED: certificate present, device key absent";
	case RADIANT_SEC_PROV_DISABLED_BAD_CERT:  return "DISABLED: stored certificate malformed";
	case RADIANT_SEC_PROV_DISABLED_STORAGE:   return "DISABLED: storage failure";
	case RADIANT_SEC_PROV_DISABLED_CRYPTO:    return "DISABLED: crypto backend refused the key";
	default:                                  return "off";
	}
}

static int store_confirmed(const char *key, const void *val, size_t len, void *scratch)
{
	int rc;

	p.stats.nvm_writes++;
	rc = radiant_node_nvm_store(key, val, len);
	if (rc != RADIANT_NODE_NVM_OK) {
		return rc;
	}
	/* Re-read: a backend that reports a write it did not make must not
	 * leave a key that exists only in RAM (ADR 0009's rule). */
	rc = radiant_node_nvm_load(key, scratch, len);
	if (rc != RADIANT_NODE_NVM_OK || memcmp(scratch, val, len) != 0) {
		return RADIANT_NODE_NVM_EIO;
	}
	return RADIANT_NODE_NVM_OK;
}

static enum radiant_sec_prov_state boot(void)
{
	uint8_t  priv[RADIANT_SEC_PROV_PRIV_BYTES];
	uint8_t  scratch[RADIANT_SEC_PROV_CERT_BYTES];
	uint8_t  cert[RADIANT_SEC_PROV_CERT_BYTES];
	uint32_t ctr = 0u;
	int      krc;
	int      crc;
	int      brc;
	enum radiant_sec_prov_state st;

	if (radiant_sec_prov_crypto_init() != RADIANT_SEC_OK) {
		return RADIANT_SEC_PROV_DISABLED_CRYPTO;
	}
	if (radiant_node_nvm_init() != RADIANT_NODE_NVM_OK) {
		return RADIANT_SEC_PROV_DISABLED_STORAGE;
	}
	krc = radiant_node_nvm_load(RADIANT_NODE_NVM_KEY_PROV_KEY, priv, sizeof(priv));
	crc = radiant_node_nvm_load(RADIANT_NODE_NVM_KEY_PROV_CERT, cert, sizeof(cert));
	brc = radiant_node_nvm_load(RADIANT_NODE_NVM_KEY_PROV_BOOT, &ctr, sizeof(ctr));
	if ((krc != RADIANT_NODE_NVM_OK && krc != RADIANT_NODE_NVM_ENOENT) ||
	    (crc != RADIANT_NODE_NVM_OK && crc != RADIANT_NODE_NVM_ENOENT) ||
	    (brc != RADIANT_NODE_NVM_OK && brc != RADIANT_NODE_NVM_ENOENT)) {
		/* A read error is never "absent": no key is generated over one. */
		st = RADIANT_SEC_PROV_DISABLED_STORAGE;
		goto out;
	}
	if (krc == RADIANT_NODE_NVM_OK && brc == RADIANT_NODE_NVM_ENOENT) {
		/* The boot counter is written with the key at first boot, so a
		 * key without one means the record was lost (Zephyr's NVS loader
		 * reports a faulted record as absent). Restarting it at 1 would
		 * repeat (boot, statement counter) pairs. */
		st = RADIANT_SEC_PROV_DISABLED_STORAGE;
		goto out;
	}
	if (krc == RADIANT_NODE_NVM_ENOENT) {
		if (crc == RADIANT_NODE_NVM_OK) {
			/* Certificate present, key absent: an error, never a
			 * silent re-roll (12.1.8). */
			st = RADIANT_SEC_PROV_DISABLED_NO_KEY;
			goto out;
		}
		/* First boot: the key is generated and written here, before
		 * any channel opens, never in the worker. The boot counter goes
		 * first (0, raised to 1 below), so a key always has a counter
		 * beside it and a power cut between the two writes is just
		 * another first boot. */
		if (brc == RADIANT_NODE_NVM_ENOENT) {
			ctr = 0u;
			if (store_confirmed(RADIANT_NODE_NVM_KEY_PROV_BOOT, &ctr,
					    sizeof(ctr), scratch) != RADIANT_NODE_NVM_OK) {
				st = RADIANT_SEC_PROV_DISABLED_STORAGE;
				goto out;
			}
			brc = RADIANT_NODE_NVM_OK;
		}
		if (radiant_sec_prov_crypto_keygen(priv) != RADIANT_SEC_OK) {
			st = RADIANT_SEC_PROV_DISABLED_CRYPTO;
			goto out;
		}
		if (store_confirmed(RADIANT_NODE_NVM_KEY_PROV_KEY, priv, sizeof(priv),
				    scratch) != RADIANT_NODE_NVM_OK) {
			st = RADIANT_SEC_PROV_DISABLED_STORAGE;
			goto out;
		}
		LOG_INF("provenance: device key generated");
	}
	if (radiant_sec_prov_device_suite()->key_load(priv, p.pub_c) != RADIANT_SEC_OK) {
		st = RADIANT_SEC_PROV_DISABLED_CRYPTO;
		goto out;
	}
	p.have_key = true;

	st = radiant_sec_prov_boot((crc == RADIANT_NODE_NVM_OK) ? cert : NULL, p.pub_c,
				   (brc == RADIANT_NODE_NVM_OK) ? ctr + 1u : 1u);
	if (st == RADIANT_SEC_PROV_ACTIVE || st == RADIANT_SEC_PROV_UNPROVISIONED) {
		/* +1 at every boot before any channel opens (12.1.5), from the
		 * first boot on (written beside the new key). A disabled device
		 * signs nothing and spends no write. */
		ctr = radiant_sec_prov_boot_counter();
		if (ctr == 0u ||
		    store_confirmed(RADIANT_NODE_NVM_KEY_PROV_BOOT, &ctr, sizeof(ctr),
				    scratch) != RADIANT_NODE_NVM_OK) {
			st = RADIANT_SEC_PROV_DISABLED_STORAGE;
		}
	}
out:
	radiant_sec_wipe(priv, sizeof(priv));
	radiant_sec_wipe(scratch, sizeof(scratch));
	if (radiant_sec_prov_state_is_disabled(st)) {
		radiant_sec_prov_disable(st);
		if (st != RADIANT_SEC_PROV_DISABLED_MISMATCH &&
		    st != RADIANT_SEC_PROV_DISABLED_BAD_CERT) {
			radiant_sec_prov_crypto_key_unload();
			p.have_key = false;
		}
	}
	return st;
}

static void boot_fn(void *arg)
{
	ARG_UNUSED(arg);
	p.state = boot();
}

enum radiant_sec_prov_state radiant_node_provenance_init(void)
{
	p.serving = false;
	p.fn = NULL;
	p.fn_ctx = NULL;
	p.have_key = false;
	memset(p.pub_c, 0, sizeof(p.pub_c));
	memset(&p.stats, 0, sizeof(p.stats));
	radiant_sec_prov_crypto_key_unload();

	/* Under api_lock, like every other core call (radiant_sec_prov_reset()
	 * destroys session keys): before main() nothing else can hold it, so
	 * the flash writes here still happen before any channel opens. */
	locked(boot_fn, NULL);
	if (radiant_sec_prov_state_is_disabled(p.state)) {
		LOG_ERR("provenance: %s; ANT channels run as normal", state_name(p.state));
	} else {
		LOG_INF("provenance: %s, boot %u", state_name(p.state),
			(unsigned int)radiant_sec_prov_boot_counter());
	}
	if (p.state == RADIANT_SEC_PROV_ACTIVE) {
		worker_start();
	}
	return p.state;
}

enum radiant_sec_prov_state radiant_node_provenance_state(void)
{
	return p.state;
}

/* ── Serving ───────────────────────────────────────────────────────────── */

struct serve_arg {
	const struct radiant_sec_prov_serve_cfg *cfg;
	int rc;
};

static void serve_fn(void *arg)
{
	struct serve_arg *a = arg;

	a->rc = radiant_sec_prov_serve(a->cfg);
}

int radiant_node_provenance_serve(uint8_t ch, const struct radiant_sec_prov_serve_cfg *cfg,
				  radiant_node_provenance_manifest_fn fn, void *ctx)
{
	struct serve_arg a = { .cfg = cfg, .rc = RADIANT_SEC_EINVAL };

	if (cfg == NULL || fn == NULL || cfg->manifest_wait_ms > 30000u) {
		return RADIANT_SEC_EINVAL;
	}
	if (p.state != RADIANT_SEC_PROV_ACTIVE) {
		return RADIANT_SEC_ESTATE;
	}
	p.fn = fn;
	p.fn_ctx = ctx;
	locked(serve_fn, &a);
	if (a.rc == RADIANT_SEC_OK) {
		p.ch = ch;
		p.manifest_wait_ms = cfg->manifest_wait_ms;
		p.serving = true;
	}
	return a.rc;
}

static void unserve_fn(void *arg)
{
	ARG_UNUSED(arg);
	radiant_sec_prov_unserve();
}

void radiant_node_provenance_quiesce(void)
{
	if (p.serving) {
		p.serving = false;
		locked(unserve_fn, NULL);
	}
}

struct rx_arg {
	const uint8_t *frame;
	enum radiant_sec_prov_rx res;
};

static void rx_fn(void *arg)
{
	struct rx_arg *a = arg;

	a->res = radiant_sec_prov_rx(k_uptime_get_32(), a->frame);
}

bool radiant_node_provenance_intercept(uint8_t ch, const uint8_t *frame, size_t len)
{
	struct rx_arg a;

	/* Everything a frame that is not ours needs is read without the lock,
	 * so an ordinary control page costs no lock take. */
	if (!p.serving || ch != p.ch || frame == NULL ||
	    len < RADIANT_SEC_PROV_PAGE_BYTES || frame[0] != RADIANT_SEC_PROV_PAGE_FRAME) {
		return false;
	}
	a.frame = frame;
	a.res = RADIANT_SEC_PROV_RX_NOT_MINE;
	locked(rx_fn, &a);
	if (a.res == RADIANT_SEC_PROV_RX_TAKEN) {
		p.stats.intercepted++;
		return true;
	}
	return false;
}

bool radiant_node_provenance_tx_pending(void)
{
	return p.serving && radiant_sec_prov_tx_hint != 0u;
}

struct peek_arg {
	uint8_t *out;
	bool got;
};

static void peek_fn(void *arg)
{
	struct peek_arg *a = arg;

	a->got = radiant_sec_prov_tx_peek(k_uptime_get_32(), a->out);
}

bool radiant_node_provenance_tx_peek(uint8_t out[RADIANT_SEC_PROV_PAGE_BYTES])
{
	struct peek_arg a = { .out = out, .got = false };

	if (!radiant_node_provenance_tx_pending() || out == NULL) {
		return false;
	}
	locked(peek_fn, &a);
	return a.got;
}

static void commit_fn(void *arg)
{
	ARG_UNUSED(arg);
	radiant_sec_prov_tx_commit(k_uptime_get_32());
}

void radiant_node_provenance_tx_commit(void)
{
	locked(commit_fn, NULL);
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
struct lobj_arg {
	struct radiant_sec_prov_lobj_chan *chan;
	uint8_t *out;
	size_t cap;
	size_t n;
	bool live;
};

static void lobj_chan_fn(void *arg)
{
	struct lobj_arg *a = arg;

	a->live = radiant_sec_prov_lobj_live(k_uptime_get_32()) &&
		  radiant_sec_prov_lobj_chan(a->chan);
}

bool radiant_node_provenance_lobj_chan(struct radiant_sec_prov_lobj_chan *out)
{
	struct lobj_arg a = { .chan = out };

	if (out == NULL) {
		return false;
	}
	locked(lobj_chan_fn, &a);
	return a.live;
}

static void lobj_peek_fn(void *arg)
{
	struct lobj_arg *a = arg;

	a->n = radiant_sec_prov_lobj_peek(k_uptime_get_32(), a->out, a->cap);
}

size_t radiant_node_provenance_lobj_peek(uint8_t *out, size_t cap)
{
	struct lobj_arg a = { .out = out, .cap = cap };

	locked(lobj_peek_fn, &a);
	return a.n;
}

static void lobj_commit_fn(void *arg)
{
	ARG_UNUSED(arg);
	radiant_sec_prov_lobj_commit(k_uptime_get_32());
}

void radiant_node_provenance_lobj_commit(void)
{
	locked(lobj_commit_fn, NULL);
}
#endif

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
struct ble_request_arg {
	uint8_t op;
	uint8_t tid;
	const uint8_t *payload;
	size_t len;
	int rc;
};

static void ble_request_fn(void *arg)
{
	struct ble_request_arg *a = arg;

	a->rc = radiant_sec_prov_ble_request(k_uptime_get_32(), a->op, a->tid,
					     a->payload, a->len);
}

int radiant_node_provenance_ble_request(uint8_t op, uint8_t transfer_id,
					const uint8_t *payload, size_t len)
{
	struct ble_request_arg a = {
		.op = op, .tid = transfer_id, .payload = payload, .len = len,
		.rc = RADIANT_SEC_ESTATE,
	};

	if (!p.serving || payload == NULL) {
		return RADIANT_SEC_ESTATE;
	}
	locked(ble_request_fn, &a);
	return a.rc;
}

struct ble_peek_arg {
	struct radiant_sec_prov_ble_object *out;
	bool got;
};

static void ble_peek_fn(void *arg)
{
	struct ble_peek_arg *a = arg;

	a->got = radiant_sec_prov_ble_object_peek(k_uptime_get_32(), a->out);
	if (a->got) {
		radiant_sec_prov_ble_object_commit(k_uptime_get_32());
	}
}

bool radiant_node_provenance_ble_object_take(struct radiant_sec_prov_ble_object *out)
{
	struct ble_peek_arg a = { .out = out, .got = false };

	if (out == NULL) {
		return false;
	}
#if !defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
	/* The lock-free hint covers the page carriage only; large-object
	 * segments (12.3.16) have none, so those builds always look. */
	if (!radiant_node_provenance_tx_pending()) {
		return false;
	}
#endif
	locked(ble_peek_fn, &a);
	return a.got;
}
#endif

/* ── Provisioning ──────────────────────────────────────────────────────── */

int radiant_node_provenance_pubkey(uint8_t pub_c[RADIANT_SEC_PROV_PUB_C_BYTES])
{
	if (pub_c == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	if (!p.have_key) {
		return RADIANT_SEC_ENOKEY;
	}
	memcpy(pub_c, p.pub_c, sizeof(p.pub_c));
	return RADIANT_SEC_OK;
}

struct cert_arg {
	const uint8_t *cert;
	uint8_t *scratch;
	int rc;
};

static void cert_fn(void *arg)
{
	struct cert_arg *a = arg;

	if (!radiant_ant_provenance_radio_quiet()) {
		a->rc = RADIANT_SEC_ESTATE;
		return;
	}
	a->rc = (store_confirmed(RADIANT_NODE_NVM_KEY_PROV_CERT, a->cert,
				 RADIANT_SEC_PROV_CERT_BYTES, a->scratch) ==
		 RADIANT_NODE_NVM_OK) ? RADIANT_SEC_OK : RADIANT_SEC_ESTATE;
}

int radiant_node_provenance_cert_replace(const uint8_t cert[RADIANT_SEC_PROV_CERT_BYTES])
{
	uint8_t scratch[RADIANT_SEC_PROV_CERT_BYTES];
	int rc;

	if (cert == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	/* Never under an open channel (12.1.8): not while serving, and not
	 * while the ANT layer has any channel open, whatever the application
	 * says (in UNPROVISIONED and the disabled states nothing is served
	 * but the legacy channels run). */
	if (p.serving) {
		return RADIANT_SEC_ESTATE;
	}
	if (!p.have_key) {
		return RADIANT_SEC_ENOKEY;
	}
	rc = radiant_sec_prov_cert_check(cert, p.pub_c);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}
	{
		struct cert_arg a = { .cert = cert, .scratch = scratch,
				      .rc = RADIANT_SEC_ESTATE };

		/* The quiet check and the write under one api_lock hold, so no
		 * channel can open between them. */
		locked(cert_fn, &a);
		rc = a.rc;
	}
	radiant_sec_wipe(scratch, sizeof(scratch));
	return rc;
}

#if defined(CONFIG_INIT_STACKS) && defined(CONFIG_THREAD_STACK_INFO)
int radiant_node_provenance_worker_stack_unused(size_t *unused)
{
	if (unused == NULL || !worker_started) {
		return RADIANT_SEC_ESTATE;
	}
	return (k_thread_stack_space_get(&worker_thread, unused) == 0) ? RADIANT_SEC_OK
									: RADIANT_SEC_ESTATE;
}
#endif

void radiant_node_provenance_get_stats(struct radiant_node_provenance_stats *out)
{
	if (out != NULL) {
		*out = p.stats;
	}
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BOOT_INIT)
static int provenance_sys_init(void)
{
	(void)radiant_node_provenance_init();
	return 0;
}

/* APPLICATION: after the flash and settings drivers, before main() and so
 * before any channel opens. */
SYS_INIT(provenance_sys_init, APPLICATION, 90);
#endif
