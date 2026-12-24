/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_reset.c - remove every pairing: the button held for 10 s and `eq forget`
 * (owner ruling 114, docs/radiant-dual-radio.md 5.5).
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md 10.2,
 * 28.1.6, 28.2.5).
 *
 * The order, so that a power loss at any point leaves all of it or none:
 *
 *   1. the mark "eq/reset" is written. Before it nothing has changed;
 *   2. the core draws a new root (generation G + 1, written at once) and
 *      removes every slot. When the root cannot be written the mark goes
 *      again and every slot stays (28.2.5);
 *   3. the slots, now empty, are written, and that communication loss moves
 *      nothing until a controller is heard again (owner ruling 115);
 *   4. the kind drops its own partners (a gear changer's group);
 *   5. every bond goes (a bond is only ever a slot's, 10.2);
 *   6. the mark is deleted.
 *
 * A start that finds the mark does 2 to 6 again before a channel is open, a few
 * times when a write fails. Then the slots go from RAM whether the root can be written
 * or not: a controller that was to go never drives the component again. With the root
 * unwritten X_AUTH fails closed (28.2.4).
 *
 * What stays: the device number, the kind's settings, calibration and gear, the
 * lock (a locked component never comes back unlocked), the generation G and the
 * pairing counter "eq/pairctr". Neither of the two goes back, so no key and no
 * nonce comes twice; a slot's counters go with its key.
 *
 * On the system work queue: the kind's channel work and the store run there too,
 * so none of it is half way through meanwhile.
 */
#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "eq_app.h"
#include "eq_kind.h"

LOG_MODULE_DECLARE(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);

static int mark(bool on)
{
#if defined(CONFIG_EQUIPMENT_SETTINGS)
	return eq_store_reset_mark(on);
#else
	ARG_UNUSED(on);
	return 0;
#endif
}

/* The mark stands. The system work queue only. */
static bool unfinished;

static void unfinished_set(bool on)
{
	unfinished = on;
	eq_lock()->core.windows_held = on;
	eq_unlock();
}

static int reset(bool resume)
{
	struct eq_glue *g;
	uint8_t n;
	int rc;

	if (!resume) {
		bool refused;

		g = eq_lock();
		refused = radiant_act_forget_refused(&g->core, eq_now());
		eq_unlock();
		if (refused) {
			LOG_WRN("reset of the pairings refused: in use");
			return -EBUSY;
		}
		resume = unfinished;    /* the slots stored have yet to go */
		if (!resume && mark(true) != 0) {
			LOG_ERR("reset of the pairings: not written, nothing changed");
			return -EIO;
		}
	}
	g = eq_lock();
	n = radiant_act_used_slots(&g->core);
	rc = eq_glue_forget(g, eq_now(), resume);
	eq_unlock();
	if (rc != 0 && !resume) {
		if (mark(false) != 0) {
			unfinished_set(true);   /* the next start removes them all */
			LOG_ERR("reset of the pairings: not written (%d), the next start "
				"does it", rc);
			return rc;
		}
		LOG_ERR("reset of the pairings failed (%d), every slot stays", rc);
		return rc;
	}
#if defined(CONFIG_EQUIPMENT_SETTINGS)
	{
		int src;

		if (resume) {
			/* a slot whose write failed is empty in RAM already, and
			 * the core has nothing to say about it */
			for (uint8_t i = 0; i < RADIANT_ACT_SLOTS; i++) {
				(void)eq_store_note(NULL, RADIANT_ACT_NVM_SLOT, i);
			}
			(void)eq_store_note(NULL, RADIANT_ACT_NVM_INPUT_MAP, 0);
		}
		src = eq_store_flush();
		rc = rc != 0 ? rc : src;
	}
#endif
	if (eq_kind.forget != NULL) {
		int krc = eq_kind.forget();

		rc = rc != 0 ? rc : krc;
	}
#if defined(CONFIG_EQUIPMENT_BLE)
	eq_ble_forget();
#endif
	(void)eq_lock();
	eq_retain();
	eq_unlock();
	if (rc == 0) {
		rc = mark(false);
	}
	unfinished_set(rc != 0);
	eq_kick();
	if (rc != 0) {
		LOG_ERR("reset of the pairings: not all written (%d), the next start "
			"finishes it", rc);
		return -EIO;
	}
	LOG_INF("reset: every pairing removed (%u)%s", n,
		resume ? ", after a power loss" : "");
	return 0;
}

int eq_reset_run(bool resume)
{
	int rc = reset(resume);

#if defined(CONFIG_EQUIPMENT_BUTTON)
	eq_button_show_reset(rc);
#endif
	return rc;
}

/* From another thread: one at a time. */
static K_MUTEX_DEFINE(ask_mutex);
static bool ask_resume;
static int ask_rc;

static void reset_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	ask_rc = eq_reset_run(ask_resume);
}

static K_WORK_DEFINE(reset_work, reset_fn);

int eq_reset(bool resume)
{
	struct k_work_sync sync;
	int rc;

	(void)k_mutex_lock(&ask_mutex, K_FOREVER);
	ask_resume = resume;
	(void)k_work_submit(&reset_work);
	(void)k_work_flush(&reset_work, &sync);
	rc = ask_rc;
	(void)k_mutex_unlock(&ask_mutex);
	return rc;
}

int eq_reset_finish(void)
{
	int rc = eq_reset(true);

	for (int i = 1; i < EQ_RESET_TRIES && rc != 0; i++) {
		k_msleep(EQ_RESET_WAIT_MS);
		rc = eq_reset(true);
	}
	if (rc != 0) {
		LOG_ERR("reset: not finished: no controller, and none pairs until a "
			"reset or a start can write it");
	}
	return rc;
}
