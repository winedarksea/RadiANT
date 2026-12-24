/* SPDX-License-Identifier: Apache-2.0 */
/*
 * src/eq_reset.c with the real store, glue and core on a store in RAM: every
 * pairing goes, what is the component's own stays, and a power cut or a failed
 * write at any of its writes leaves all of it or none after the next start.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/settings/settings.h>
#include <zephyr/ztest.h>

#include "eq_app.h"
#include "eq_kind.h"

LOG_MODULE_REGISTER(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);

/* ── The store ──────────────────────────────────────────────────────────── */

#define RECS 24

static struct {
	char name[24];
	uint8_t val[256];
	size_t len;             /* 0: none */
} recs[RECS];
static int writes;
static int cut_after;           /* the power goes after so many: -1 never */
static int fail_at;             /* this one gives an error: -1 none */
static int fail_from;           /* ... and every one from this: -1 none */

static ssize_t rec_read(void *arg, void *data, size_t len)
{
	size_t i = (size_t)(uintptr_t)arg;

	len = MIN(len, recs[i].len);
	memcpy(data, recs[i].val, len);
	return (ssize_t)len;
}

static int s_load(struct settings_store *cs, const struct settings_load_arg *arg)
{
	ARG_UNUSED(cs);
	for (size_t i = 0; i < RECS; i++) {
		if (recs[i].len != 0u) {
			(void)settings_call_set_handler(recs[i].name, recs[i].len, rec_read,
							(void *)(uintptr_t)i, arg);
		}
	}
	return 0;
}

static int find(const char *name)
{
	for (int i = 0; i < RECS; i++) {
		if (recs[i].len != 0u && strcmp(recs[i].name, name) == 0) {
			return i;
		}
	}
	return -1;
}

static int s_save(struct settings_store *cs, const char *name, const char *value,
		  size_t len)
{
	int i = find(name);
	int n = writes++;

	ARG_UNUSED(cs);
	if (n == fail_at || (fail_from >= 0 && n >= fail_from)) {
		return -EIO;
	}
	if (cut_after >= 0 && n >= cut_after) {
		return 0;               /* nobody is there to write it */
	}
	if (value == NULL || len == 0u) {
		if (i >= 0) {
			recs[i].len = 0u;
		}
		return 0;
	}
	for (int k = 0; i < 0 && k < RECS; k++) {
		i = recs[k].len == 0u ? k : i;
	}
	zassert_true(i >= 0 && len <= sizeof(recs[0].val), "%s %zu", name, len);
	strcpy(recs[i].name, name);
	memcpy(recs[i].val, value, len);
	recs[i].len = len;
	return 0;
}

static const struct settings_store_itf ITF = { .csi_load = s_load, .csi_save = s_save };
static struct settings_store store = { .cs_itf = &ITF };

int settings_backend_init(void)
{
	settings_src_register(&store);
	settings_dst_register(&store);
	return 0;
}

/* ── The app around it ──────────────────────────────────────────────────── */

static K_MUTEX_DEFINE(mutex);
static struct eq_glue glue;

struct eq_glue *eq_lock(void)
{
	(void)k_mutex_lock(&mutex, K_FOREVER);
	return &glue;
}

void eq_unlock(void)
{
	(void)k_mutex_unlock(&mutex);
}

int64_t eq_now(void)
{
	return k_uptime_get();
}

void eq_kick(void)
{
}

void eq_retain(void)
{
}

static uint32_t rnd(void *user, uint8_t bits)
{
	uint32_t v = sys_rand32_get();

	ARG_UNUSED(user);
	return bits >= 32u ? v : (v & ((1u << bits) - 1u));
}

/* A kind with a partner of its own, as a gear changer has. */
static bool partner;

static int forget(void)
{
	partner = false;
	return settings_delete("eq/gfwd");
}

static int partner_cb(const char *key, size_t len, settings_read_cb read_cb, void *arg,
		      void *param)
{
	ARG_UNUSED(key);
	ARG_UNUSED(read_cb);
	ARG_UNUSED(arg);
	ARG_UNUSED(param);
	partner = len != 0u;
	return 0;
}

static void page1(struct radiant_act_core *c, uint8_t out[8])
{
	ARG_UNUSED(c);
	memset(&out[1], 0, 6);
}

static const struct radiant_act_kind_ops ops = { .page1 = page1 };

const struct eq_kind eq_kind = {
	.name = "test", .kind = 240, .device_type = 0x7D, .ops = &ops, .forget = forget,
};

/* As main(). */
static void boot(void)
{
	static const struct radiant_act_io io = {
		.random = rnd, .nvm_write = eq_store_note, .pair_scalar = eq_store_pair_scalar,
	};
	struct radiant_act_config cfg;

	k_msleep(20);                   /* what was queued before goes nowhere */
	writes = 0;
	cut_after = -1;
	fail_at = -1;
	fail_from = -1;
	partner = false;
	eq_glue_config(&eq_kind, &cfg);
	cfg.devnum = 0x4321;
	cfg.has_radiant = true;
	cfg.x_auth = true;
	cfg.activity_gated = true;
	cfg.has_lock = true;
	cfg.comm_loss = RADIANT_ACT_COMM_SAFE_AFTER_T;
	cfg.comm_loss_t_s = 2;
	zassert_ok(eq_store_load(&cfg));
	(void)eq_lock();
	zassert_ok(eq_glue_init(&glue, &eq_kind, &cfg, &io, eq_now()));
	eq_store_apply(&glue.core);
	eq_unlock();
	(void)settings_load_subtree_direct("eq/gfwd", partner_cb, NULL);
	k_msleep(20);
	writes = 0;                     /* a start writes too: its epoch */
}

static void finish(void)
{
	if (eq_store_reset_due()) {
		zassert_ok(eq_reset(true));
	}
	k_msleep(20);
}

static void pair_one(uint8_t id, bool radiant_slot)
{
	uint8_t k[16] = { 0xA0, id };
	int got;

	(void)eq_lock();
	got = radiant_act_pair_radiant(&glue.core, eq_now(), k, RADIANT_ACT_ROUTE_APP,
				       radiant_slot ? RADIANT_ACT_ROLE_RIDER
						    : RADIANT_ACT_ROLE_CONFIG_APP, false);
	eq_unlock();
	zassert_true(got >= 0, "%d", got);
}

static struct eq_nvm_xauth xauth(void)
{
	struct eq_nvm_xauth x;
	int i = find("eq/xauth");

	zassert_true(i >= 0 && recs[i].len == sizeof(x));
	memcpy(&x, recs[i].val, sizeof(x));
	return x;
}

/* A full table, a partner, a parameter, a map entry, the lock and a pairing
 * counter, all stored. */
static void full(void)
{
	uint8_t scalar[32];
	uint8_t v = 1u;

	memset(recs, 0, sizeof(recs));
	boot();
	for (uint8_t i = 0; i < 8u; i++) {
		pair_one(i, i != 7u);
	}
	(void)eq_lock();
	glue.core.locked = true;
	glue.core.params[0] = 77;
	glue.core.params_set |= 1u;
	glue.core.input_map[0][0] = 0x01u;
	glue.core.map_used = 1u;
	eq_unlock();
	(void)eq_store_note(NULL, RADIANT_ACT_NVM_LOCK, 0);
	(void)eq_store_note(NULL, RADIANT_ACT_NVM_PARAMS, 0);
	(void)eq_store_note(NULL, RADIANT_ACT_NVM_INPUT_MAP, 0);
	zassert_ok(eq_store_pair_scalar(NULL, scalar));
	zassert_ok(settings_save_one("eq/gfwd", &v, sizeof(v)));
	boot();
	zassert_equal(radiant_act_used_slots(&glue.core), 8);
	zassert_true(partner);
	zassert_equal(glue.core.map_used, 1u);
}

static bool all_there(void)
{
	return radiant_act_used_slots(&glue.core) == 8u && partner &&
	       glue.core.map_used == 1u && find("eq/gfwd") >= 0 &&
	       !glue.core.comm_loss_wait && find("eq/clwait") < 0;
}

static bool all_gone(void)
{
	return radiant_act_used_slots(&glue.core) == 0u && !partner &&
	       glue.core.map_used == 0u && find("eq/gfwd") < 0 && find("eq/reset") < 0 &&
	       glue.core.comm_loss_wait && find("eq/clwait") >= 0;
}

static void own_stays(void)
{
	int i = find("eq/pairctr");
	uint32_t ctr = 0;

	zassert_equal(glue.core.params[0], 77);
	zassert_true(glue.core.locked);
	zassert_true(i >= 0);
	memcpy(&ctr, recs[i].val, sizeof(ctr));
	zassert_true(ctr >= 1u, "the pairing counter never goes back");
}

ZTEST_SUITE(eq_reset, NULL, NULL, NULL, NULL, NULL);

ZTEST(eq_reset, test_everything_paired_goes)
{
	struct eq_nvm_xauth was;
	uint8_t scalar[32];

	full();
	was = xauth();
	zassert_ok(radiant_act_open_window(&glue.core, eq_now(), RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(eq_reset(false));
	zassert_true(all_gone());
	zassert_equal(glue.core.window, RADIANT_ACT_WINDOW_CLOSED);
	zassert_equal(xauth().generation, was.generation + 1u);
	zassert_true(memcmp(xauth().k_bcast, was.k_bcast, 16) != 0);
	boot();
	zassert_false(eq_store_reset_due());
	zassert_true(all_gone());
	zassert_equal(glue.core.params[0], 77);
	zassert_true(glue.core.locked);
	/* and it pairs again */
	zassert_ok(eq_store_pair_scalar(NULL, scalar));
	for (uint8_t i = 0; i < 8u; i++) {
		pair_one(0x40u + i, i != 7u);
	}
	boot();
	zassert_equal(radiant_act_used_slots(&glue.core), 8);
}

/* The power goes after any write of the reset, and again after any write of the
 * start that finishes it. */
ZTEST(eq_reset, test_power_cut_at_every_write)
{
	int total;

	full();
	zassert_ok(eq_reset(false));
	k_msleep(20);
	total = writes;
	zassert_true(total >= 12, "the mark, the root, 8 slots, the partner, the mark: %d",
		     total);
	for (int n = 0; n <= total; n++) {
		for (int m = 0; m <= total; m++) {
			uint32_t g;

			full();
			g = xauth().generation;
			cut_after = n;
			(void)eq_reset(false);
			boot();
			if (n == 0) {
				zassert_true(all_there(), "before the mark");
				own_stays();
				break;
			}
			if (eq_store_reset_due()) {
				cut_after = m;
				(void)eq_reset(true);
				boot();
				finish();
			}
			zassert_true(all_gone(), "cut after %d, then %d", n, m);
			zassert_true(xauth().generation > g, "G goes on");
			own_stays();
			boot();
			zassert_true(all_gone(), "and stays so");
		}
	}
}

/* A write fails: nothing has changed, or the mark stands and the next start
 * finishes it. It never says that it is done. */
ZTEST(eq_reset, test_failed_write_at_every_write)
{
	int total;

	full();
	zassert_ok(eq_reset(false));
	k_msleep(20);
	total = writes;
	for (int n = 0; n < total; n++) {
		full();
		fail_at = n;
		zassert_equal(eq_reset(false), -EIO, "write %d", n);
		if (n < 2) {            /* the mark, the root */
			zassert_true(all_there(), "write %d", n);
			zassert_true(find("eq/reset") < 0);
		} else {
			zassert_true(find("eq/reset") >= 0, "write %d", n);
		}
		boot();
		finish();
		zassert_true(n < 2 ? all_there() : all_gone(), "write %d", n);
		own_stays();
	}
}

/* A start with the mark, and every slot still stored. */
static void full_and_marked(void)
{
	full();
	cut_after = 1;
	(void)eq_reset(false);
	boot();
	zassert_true(eq_store_reset_due());
	zassert_true(all_there());
}

/* One write of the start that finishes a reset fails: it is tried again. */
ZTEST(eq_reset, test_start_tries_again)
{
	int total;

	full_and_marked();
	zassert_ok(eq_reset_finish());
	total = writes;
	for (int n = 0; n < total; n++) {
		full_and_marked();
		fail_at = n;
		zassert_ok(eq_reset_finish(), "write %d", n);
		zassert_true(all_gone(), "write %d", n);
		zassert_false(glue.core.windows_held);
		own_stays();
		boot();
		zassert_true(all_gone(), "and stays so: write %d", n);
	}
}

/* Nothing can be written from some point on: the component starts with no
 * controller and pairs none, whatever is stored. A later reset, or the next start,
 * finishes it. */
ZTEST(eq_reset, test_start_that_cannot_write)
{
	int total;

	full_and_marked();
	zassert_ok(eq_reset_finish());
	total = writes;
	for (int n = 0; n < total; n++) {
		for (int how = 0; how < 3; how++) {
			full_and_marked();
			fail_from = n;
			zassert_equal(eq_reset_finish(), -EIO, "write %d", n);
			zassert_equal(radiant_act_used_slots(&glue.core), 0, "write %d", n);
			zassert_false(partner);
			zassert_equal(glue.core.map_used, 0u);
			zassert_equal(radiant_act_open_window(&glue.core, eq_now(),
							      RADIANT_ACT_WINDOW_REMOTE,
							      RADIANT_ACT_LOCAL), -EIO);
			zassert_true(find("eq/reset") >= 0, "the mark stands");
			if (how == 0) {
				fail_from = -1;
				zassert_ok(eq_reset(false), "asked for again");
			} else {
				if (how == 1) {
					/* asked for again too early: the slots
					 * stored must not come back */
					(void)eq_reset(false);
				}
				boot();
				zassert_true(eq_store_reset_due());
				zassert_ok(eq_reset_finish());
			}
			zassert_true(all_gone(), "write %d", n);
			zassert_ok(radiant_act_open_window(&glue.core, eq_now(),
							   RADIANT_ACT_WINDOW_REMOTE,
							   RADIANT_ACT_LOCAL));
			boot();
			zassert_true(all_gone(), "and stays so");
			own_stays();
		}
	}
}

/* Neither the root nor the end of the mark can be written: every slot is there, but
 * the next start removes them, so nothing pairs meanwhile. */
ZTEST(eq_reset, test_mark_that_cannot_go)
{
	for (int how = 0; how < 2; how++) {
		full();
		fail_from = writes + 1;
		zassert_equal(eq_reset(false), -EIO);
		zassert_true(all_there());
		zassert_true(find("eq/reset") >= 0, "the mark stands");
		zassert_equal(radiant_act_open_window(&glue.core, eq_now(),
						      RADIANT_ACT_WINDOW_REMOTE,
						      RADIANT_ACT_LOCAL), -EIO);
		fail_from = -1;
		if (how == 0) {
			zassert_ok(eq_reset(false), "asked for again");
		} else {
			boot();
			zassert_ok(eq_reset_finish());
		}
		zassert_true(all_gone());
		zassert_ok(radiant_act_open_window(&glue.core, eq_now(),
						   RADIANT_ACT_WINDOW_REMOTE,
						   RADIANT_ACT_LOCAL));
	}
}

/* T seconds and more pass with nobody heard. True: the component went to its safe
 * position. */
static bool falls_back(void)
{
	bool fell;

	(void)eq_lock();
	glue.core.locked = false;       /* a locked one never moves */
	radiant_act_advance(&glue.core, eq_now() + 10000);
	fell = glue.core.at_fallback;
	eq_unlock();
	return fell;
}

/* Owner ruling 115: after a reset the component stays as it is when T passes, and
 * after a restart, also with a remote that is paired and not heard yet. Heard, the
 * record goes, and T counts again. */
ZTEST(eq_reset, test_stays_put_until_a_controller_is_heard)
{
	static const uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	static const uint8_t addr[6] = { 0xC0, 0xFF, 0xEE, 0, 0, 1 };
	uint8_t cp;
	int slot;

	full();
	zassert_true(falls_back(), "without a reset T counts from the start");
	full();
	zassert_ok(eq_reset(false));
	zassert_false(falls_back());
	boot();
	zassert_true(all_gone());
	zassert_false(falls_back(), "after a restart");

	boot();
	pair_one(1, true);
	boot();
	zassert_equal(radiant_act_used_slots(&glue.core), 1);
	zassert_false(falls_back(), "paired, not heard");

	boot();
	(void)eq_lock();
	zassert_ok(radiant_act_open_window(&glue.core, eq_now(), RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	slot = radiant_act_ble_pair(&glue.core, eq_now(), addr);
	zassert_true(slot >= 0, "%d", slot);
	zassert_not_null(radiant_act_ble_command(&glue.core, eq_now(), (uint8_t)slot, request,
						 sizeof(request), &cp));
	eq_unlock();
	k_msleep(20);
	zassert_true(find("eq/clwait") < 0, "heard: the record goes");
	boot();
	zassert_false(glue.core.comm_loss_wait);
	zassert_true(falls_back(), "T counts again");
}

ZTEST(eq_reset, test_refused_in_use)
{
	full();
	radiant_act_set_sensor(&glue.core, eq_now(), 1);
	zassert_equal(eq_reset(false), -EBUSY);
	k_msleep(20);
	zassert_equal(writes, 0, "nothing written");
	zassert_true(all_there());
	radiant_act_set_sensor(&glue.core, eq_now(), 0);
	zassert_ok(eq_reset(false));
	zassert_true(all_gone());
}
