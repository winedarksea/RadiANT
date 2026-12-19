/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_ble.c - the BLE half of apps/equipment: the Equipment Component GATT
 * service (radiant/src/ble/radiant_ble_ecomp*.c, docs/radiant-actuator.md
 * section 23) on this app's core, with its advertising service data (23.8)
 * and the bonding of 10.2 through radiant_ble_pairing's hooks.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md
 * 10.2, 23 and 23.8); no ANT+ document was read.
 *
 * eq_ble_init(), before the core starts: the Bluetooth stack and its bonds
 * (settings), so a slot whose bond was lost can be told at attach. 0 means
 * the service will run and the core declares BLE (has_ble).
 *
 * eq_ble_start(), once the core is up: the glue takes this app's core lock
 * as its own (one lock for the radio path, the shell and the Bluetooth
 * thread), wraps the core's io so the core's BLE outputs (report, answer,
 * event, status) become Control Point indications and Status, Event and
 * RACP notifications, removes BLE slots whose bonds are gone, and
 * advertises. A one-second timer sends the service data again when a
 * pairing window opens or closes.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/bluetooth/bluetooth.h>

#include <radiant/radiant_ble_adv.h>
#include <radiant/radiant_ble_ecomp.h>

#include "eq_app.h"
#include "eq_kind.h"

LOG_MODULE_DECLARE(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);

/* The connection interval by the kind's latency class (Kconfig,
 * dual-radio 5.3): the 1 s kinds hold their floor with the shared policy,
 * and what the component asks for (PPCP) is never below it; a class A or
 * B kind has no floor. */
#if defined(CONFIG_RADIANT_BLE_CONN_POLICY) && defined(CONFIG_BT_GAP_PERIPHERAL_PREF_PARAMS)
BUILD_ASSERT(CONFIG_BT_PERIPHERAL_PREF_MIN_INT >= CONFIG_RADIANT_BLE_CONN_MIN_INTERVAL_UNITS,
	     "the PPCP interval is below the policy's own floor");
#endif

static const struct bt_le_adv_param adv_param =
	BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN, BT_GAP_ADV_FAST_INT_MIN_2,
			     BT_GAP_ADV_FAST_INT_MAX_2, NULL);

static uint8_t svc_data[RADIANT_BLE_ECOMP_ADV_LEN];
static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA(BT_DATA_SVC_DATA128, svc_data, sizeof(svc_data)),
};
static const struct bt_data sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME,
		sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

/* The io the app gave the core; the glue chains to it. */
static struct radiant_act_io app_io;

static void lock(void)
{
	(void)eq_lock();
}

static void unlock(void)
{
	eq_unlock();
}

/* From the glue's work item when the 23.8 flags change. */
static void adv_changed(const uint8_t data[RADIANT_BLE_ECOMP_ADV_LEN])
{
	memcpy(svc_data, data, sizeof(svc_data));
	(void)bt_le_adv_update_data(ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
}

/* A window opens and closes with the core's clock, not with a queued
 * message: look again once a second (the drain is a work item). */
static void watch_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	radiant_ble_ecomp_svc_kick();
}

static K_TIMER_DEFINE(watch, watch_fn, NULL);

int eq_ble_init(void)
{
	int err;

	if (eq_kind.kind != CONFIG_RADIANT_BLE_ECOMP_KIND) {
		LOG_ERR("BLE: CONFIG_RADIANT_BLE_ECOMP_KIND %d is not this kind (%u): "
			"no GATT service", CONFIG_RADIANT_BLE_ECOMP_KIND, eq_kind.kind);
		return -EINVAL;
	}
	err = bt_enable(NULL);
	if (err != 0) {
		LOG_ERR("BLE: bt_enable %d", err);
		return err;
	}
#if defined(CONFIG_BT_SETTINGS)
	/* the bonds, before attach compares them with the slots */
	err = settings_load_subtree("bt");
	if (err != 0) {
		LOG_WRN("BLE: loading the bonds: %d", err);
	}
#endif
	return 0;
}

int eq_ble_start(struct eq_glue *g)
{
	int err;

	radiant_ble_ecomp_svc_set_lock(lock, unlock);
	(void)eq_lock();
	app_io = g->core.io;
	radiant_ble_ecomp_svc_init(&app_io, eq_kind.ble, &g->core.io);
	eq_unlock();
	err = radiant_ble_ecomp_svc_attach(&g->core);
	if (err != 0) {
		LOG_ERR("BLE: attach %d", err);
		return err;
	}
	radiant_ble_ecomp_svc_adv_data(svc_data);
	radiant_ble_ecomp_svc_set_adv_cb(adv_changed);
	err = radiant_ble_adv_init(&adv_param, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
	if (err == 0) {
		err = radiant_ble_adv_ensure();
	}
	if (err != 0 && err != -EALREADY) {
		LOG_WRN("BLE: advertising %d (retried)", err);
	}
	k_timer_start(&watch, K_SECONDS(1), K_SECONDS(1));
#if defined(CONFIG_EQUIPMENT_BLE_REMOTE)
	(void)eq_ble_remote_start(g);
#endif
	LOG_INF("BLE: Equipment Component service, kind %u", eq_kind.kind);
	return 0;
}
