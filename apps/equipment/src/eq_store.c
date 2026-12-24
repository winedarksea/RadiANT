/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_store.c - the core's NVM records in Zephyr settings (subtree "eq").
 *
 * Provenance: this project's own code; the records are the core's
 * (radiant_act_core.h, enum radiant_act_nvm), packed by eq_glue.c.
 *
 *   eq/slot/<n>  struct eq_nvm_slot     a controller slot (10.3)
 *   eq/params    struct eq_nvm_params   every parameter value (19)
 *   eq/map       struct eq_nvm_map      the input map (16.3)
 *   eq/lock      struct eq_nvm_lock     the lock (12.12)
 *   eq/klist     struct eq_nvm_klist    a kind's persisting list (19)
 *   eq/xauth     struct eq_nvm_xauth    root, generation, epoch (28.2.5)
 *   eq/pairctr   uint32_t               the pairing-scalar counter (28.1.4)
 *   eq/reset     uint8_t                a reset of the pairings is under way
 *   eq/clwait    uint8_t                reset, and no controller heard since:
 *                                       communication loss moves nothing (9)
 *
 * params, map and lock carry the kind that wrote them, and another kind
 * boots without them (eq_glue.h); the rest survives a change of kind.
 *
 * The core asks from its own context, which can be the eq thread on a radio
 * slot: eq_store_note() only marks the record, and a work item packs it
 * under the lock and writes it after. A failed write is counted and tried
 * again at the next change.
 *
 * The X_AUTH record is the exception: written at once, in the caller's
 * context (the core holds the lock, which is recursive), because the core
 * asks for it before the new key epoch or root goes on the air (28.2.4: E
 * is advanced in flash before first use). Its result is the core's
 * fail-closed state. It is rare: a new session, a rotation, an index wrap.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>

#include "eq_app.h"

LOG_MODULE_DECLARE(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);

/* What settings_load found, before the core is up. */
static struct {
	struct eq_nvm_slot slots[RADIANT_ACT_SLOTS];
	uint32_t slots_have;
	struct eq_nvm_params params;
	bool params_have;
	struct eq_nvm_map map;
	bool map_have;
	struct eq_nvm_lock lock;
	bool lock_have;
	struct eq_nvm_klist klist;
	bool klist_have;
	uint32_t pair_counter; /* kept after eq_store_apply(): no secret */
	struct eq_nvm_xauth xauth;
	bool xauth_have;
	bool comm_loss_wait;
} loaded;

/* Records waiting to be written: one bit per slot, then the rest. */
#define DIRTY_PARAMS BIT(RADIANT_ACT_SLOTS + 0)
#define DIRTY_MAP    BIT(RADIANT_ACT_SLOTS + 1)
#define DIRTY_LOCK   BIT(RADIANT_ACT_SLOTS + 2)
#define DIRTY_KLIST  BIT(RADIANT_ACT_SLOTS + 3)
#define DIRTY_CLWAIT BIT(RADIANT_ACT_SLOTS + 4)
BUILD_ASSERT(RADIANT_ACT_SLOTS + 5 <= 32, "dirty bits");

static atomic_t dirty;
static bool reset_due;
static atomic_t klist_pid; /* the list parameter DIRTY_KLIST writes */
static uint32_t failures;
static uint32_t pair_counter;

static int read_exact(settings_read_cb read_cb, void *cb_arg, size_t len,
		      void *out, size_t want)
{
	if (len != want) {
		return -EINVAL; /* another layout: ignored, the default stands */
	}
	return read_cb(cb_arg, out, want) == (ssize_t)want ? 0 : -EIO;
}

static int h_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	const char *next;
	int rc;

	if (settings_name_steq(name, "slot", &next) && next != NULL) {
		unsigned long i = strtoul(next, NULL, 10);

		if (i >= RADIANT_ACT_SLOTS) {
			return -EINVAL;
		}
		rc = read_exact(read_cb, cb_arg, len, &loaded.slots[i], sizeof(loaded.slots[i]));
		if (rc == 0) {
			loaded.slots_have |= BIT(i);
		}
		return rc;
	}
	if (settings_name_steq(name, "params", &next) && next == NULL) {
		rc = read_exact(read_cb, cb_arg, len, &loaded.params, sizeof(loaded.params));
		loaded.params_have = rc == 0;
		return rc;
	}
	if (settings_name_steq(name, "map", &next) && next == NULL) {
		rc = read_exact(read_cb, cb_arg, len, &loaded.map, sizeof(loaded.map));
		loaded.map_have = rc == 0;
		return rc;
	}
	if (settings_name_steq(name, "lock", &next) && next == NULL) {
		rc = read_exact(read_cb, cb_arg, len, &loaded.lock, sizeof(loaded.lock));
		loaded.lock_have = rc == 0;
		return rc;
	}
	if (settings_name_steq(name, "klist", &next) && next == NULL) {
		rc = read_exact(read_cb, cb_arg, len, &loaded.klist, sizeof(loaded.klist));
		loaded.klist_have = rc == 0;
		return rc;
	}
	if (settings_name_steq(name, "pairctr", &next) && next == NULL) {
		return read_exact(read_cb, cb_arg, len, &loaded.pair_counter,
				  sizeof(loaded.pair_counter));
	}
	if (settings_name_steq(name, "xauth", &next) && next == NULL) {
		rc = read_exact(read_cb, cb_arg, len, &loaded.xauth, sizeof(loaded.xauth));
		loaded.xauth_have = rc == 0;
		return rc;
	}
	if (settings_name_steq(name, "reset", &next) && next == NULL) {
		reset_due = true;       /* whatever it holds */
		return 0;
	}
	if (settings_name_steq(name, "clwait", &next) && next == NULL) {
		loaded.comm_loss_wait = true;   /* whatever it holds */
		return 0;
	}
	/* a key of the kind or the link (eq/gfwd, eq/glst, eq/gleft), which loads
	 * it itself: no error, which settings would log at each boot */
	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(eq, "eq", NULL, h_set, NULL, NULL);

int eq_store_load(struct radiant_act_config *cfg)
{
	int rc = settings_subsys_init();

	reset_due = false;
	if (rc == 0) {
		rc = settings_load_subtree("eq");
	}
	if (rc == 0 && loaded.xauth_have) {
		(void)eq_nvm_xauth_config(cfg, &loaded.xauth);
	}
	cfg->comm_loss_wait = loaded.comm_loss_wait;
	return rc;
}

static void note_apply(const char *key, int rc)
{
	if (rc == -ESTALE) {
		LOG_WRN("settings: %s is another kind's or from older firmware, "
			"defaults used", key);
	} else if (rc != 0) {
		LOG_WRN("settings: %s not restored (%d)", key, rc);
	}
}

void eq_store_apply(struct radiant_act_core *c)
{
	for (uint8_t i = 0; i < RADIANT_ACT_SLOTS; i++) {
		if ((loaded.slots_have & BIT(i)) != 0u &&
		    eq_nvm_slot_apply(c, i, &loaded.slots[i]) != 0) {
			LOG_WRN("settings: slot %u not restored", i);
		}
		if ((loaded.slots_have & BIT(i)) != 0u && loaded.slots[i].used != 0u &&
		    loaded.slots[i].pending != 0u) {
			LOG_WRN("settings: slot %u was never confirmed, freed", i);
			(void)eq_store_note(NULL, RADIANT_ACT_NVM_SLOT, i);
		}
	}
	if (loaded.params_have) {
		note_apply("eq/params", eq_nvm_params_apply(c, &loaded.params));
	}
	if (loaded.map_have) {
		note_apply("eq/map", eq_nvm_map_apply(c, &loaded.map));
	}
	if (loaded.lock_have) {
		note_apply("eq/lock", eq_nvm_lock_apply(c, &loaded.lock));
	}
	if (loaded.klist_have) {
		note_apply("eq/klist", eq_nvm_klist_apply(c, &loaded.klist));
	}
	pair_counter = loaded.pair_counter;
	memset(&loaded, 0, sizeof(loaded)); /* K_slot does not linger in RAM */
}

/*
 * The scalar rule of radiant_node_ident (ADR 0009, a component with an RNG):
 * the pairing counter advances and is written before the scalar exists, so
 * no key goes on the air under a counter a restart could hand out again; a
 * failed write opens no RadiANT window. Runs in the core's caller (the lock
 * held), as the X_AUTH record does: a window opens rarely.
 */
int eq_store_pair_scalar(void *user, uint8_t out[32])
{
	uint32_t next = pair_counter + 1u;
	int rc;

	ARG_UNUSED(user);
	if (next == 0u) {
		return -ERANGE; /* never wraps to a value already used */
	}
	rc = settings_save_one("eq/pairctr", &next, sizeof(next));
	if (rc != 0) {
		failures++;
		LOG_ERR("settings: eq/pairctr write failed (%d), no window", rc);
		return rc;
	}
	pair_counter = next;
	return sys_csrand_get(out, 32);
}

uint32_t eq_store_failures(void)
{
	return failures;
}

/* The largest record, packed under the lock and written after it. */
union rec {
	struct eq_nvm_slot slot;
	struct eq_nvm_params params;
	struct eq_nvm_map map;
	struct eq_nvm_lock lock;
	struct eq_nvm_klist klist;
	uint8_t wait;
};

static void write_one(uint32_t bit)
{
	static union rec r;
	char key[16];
	size_t len;
	int rc;
	struct eq_glue *g = eq_lock();

	if (bit == DIRTY_PARAMS) {
		eq_nvm_params_pack(&g->core, &r.params);
		len = sizeof(r.params);
		strcpy(key, "eq/params");
	} else if (bit == DIRTY_MAP) {
		eq_nvm_map_pack(&g->core, &r.map);
		len = sizeof(r.map);
		strcpy(key, "eq/map");
	} else if (bit == DIRTY_LOCK) {
		eq_nvm_lock_pack(&g->core, &r.lock);
		len = sizeof(r.lock);
		strcpy(key, "eq/lock");
	} else if (bit == DIRTY_KLIST) {
		if (eq_nvm_klist_pack(&g->core, (uint8_t)atomic_get(&klist_pid),
				      &r.klist) != 0) {
			eq_unlock();
			return; /* no list of the kind's this record holds */
		}
		len = sizeof(r.klist);
		strcpy(key, "eq/klist");
	} else if (bit == DIRTY_CLWAIT) {
		r.wait = 1u;
		len = g->core.comm_loss_wait ? sizeof(r.wait) : 0u;
		strcpy(key, "eq/clwait");
	} else {
		uint8_t i = (uint8_t)(31u - __builtin_clz(bit));

		eq_nvm_slot_pack(&g->core.slots[i], &r.slot);
		len = sizeof(r.slot);
		(void)snprintf(key, sizeof(key), "eq/slot/%u", i);
	}
	eq_unlock();

	rc = len != 0u ? settings_save_one(key, &r, len) : settings_delete(key);
	memset(&r, 0, sizeof(r));
	if (rc != 0) {
		failures++;
		LOG_ERR("settings: %s write failed (%d)", key, rc);
	}
}

static void store_fn(struct k_work *w)
{
	uint32_t d = (uint32_t)atomic_set(&dirty, 0);

	ARG_UNUSED(w);
	while (d != 0u) {
		uint32_t bit = d & (~d + 1u);

		d &= ~bit;
		write_one(bit);
	}
}

static K_WORK_DEFINE(store_work, store_fn);

int eq_store_flush(void)
{
	uint32_t before = failures;

	store_fn(NULL);
	return failures == before ? 0 : -EIO;
}

int eq_store_reset_mark(bool on)
{
	uint8_t v = 1u;

	return on ? settings_save_one("eq/reset", &v, sizeof(v))
		  : settings_delete("eq/reset");
}

bool eq_store_reset_due(void)
{
	return reset_due;
}

static int write_xauth_now(void)
{
	static struct eq_nvm_xauth r;
	int rc;
	struct eq_glue *g = eq_lock();

	eq_nvm_xauth_pack(&g->core, &r);
	rc = settings_save_one("eq/xauth", &r, sizeof(r));
	memset(&r, 0, sizeof(r));
	eq_unlock();
	if (rc != 0) {
		failures++;
		LOG_ERR("settings: eq/xauth write failed (%d), X_AUTH fails closed", rc);
	}
	return rc;
}

int eq_store_note(void *user, uint8_t record, uint8_t index)
{
	uint32_t bit;

	ARG_UNUSED(user);
	if (record == RADIANT_ACT_NVM_XAUTH) {
		return write_xauth_now();
	}
	switch (record) {
	case RADIANT_ACT_NVM_SLOT:
		if (index >= RADIANT_ACT_SLOTS) {
			return -EINVAL;
		}
		bit = BIT(index);
		break;
	case RADIANT_ACT_NVM_PARAMS:
		bit = DIRTY_PARAMS;
		break;
	case RADIANT_ACT_NVM_INPUT_MAP:
		bit = DIRTY_MAP;
		break;
	case RADIANT_ACT_NVM_LOCK:
		bit = DIRTY_LOCK;
		break;
	case RADIANT_ACT_NVM_KIND_LIST:
		(void)atomic_set(&klist_pid, index);
		bit = DIRTY_KLIST;
		break;
	case RADIANT_ACT_NVM_COMM_LOSS_WAIT:
		bit = DIRTY_CLWAIT;
		break;
	default:
		return -EINVAL;
	}
	(void)atomic_or(&dirty, (atomic_val_t)bit);
	(void)k_work_submit(&store_work);
	return 0;
}
