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
/* The policy rewrites a central's request with latency to latency 0, so the
 * component's own request (PPCP, the 5 s update) must not ask for any. The
 * fast-master class A/B builds ask for latency 3 (owner ruling 2026-12-20)
 * and have no policy. */
BUILD_ASSERT(CONFIG_BT_PERIPHERAL_PREF_LATENCY == 0,
	     "PPCP asks for peripheral latency the policy would rewrite to 0");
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

static bool bt_up;

void eq_ble_forget(void)
{
	if (bt_up) {
		(void)bt_unpair(BT_ID_DEFAULT, NULL);
	}
}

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
	bt_up = true;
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

#if defined(CONFIG_EQUIPMENT_BLE_LINK_DIAG)
/* Bench diagnostic (CONFIG_EQUIPMENT_BLE_LINK_DIAG): the links' parameters
 * on the log, and `eq link` to list them or ask the central for others. */
#include <stdlib.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/shell/shell.h>

static void diag_connected(struct bt_conn *conn, uint8_t err)
{
	struct bt_conn_info info;

	if (err == 0u && bt_conn_get_info(conn, &info) == 0) {
		LOG_INF("LINKDIAG up int=%u lat=%u to=%u", info.le.interval,
			info.le.latency, info.le.timeout);
	}
}

static void diag_disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(conn);
	LOG_INF("LINKDIAG down reason=0x%02x", reason);
}

static void diag_updated(struct bt_conn *conn, uint16_t interval,
			 uint16_t latency, uint16_t timeout)
{
	ARG_UNUSED(conn);
	LOG_INF("LINKDIAG param int=%u lat=%u to=%u", interval, latency, timeout);
}

BT_CONN_CB_DEFINE(eq_link_diag_cb) = {
	.connected = diag_connected,
	.disconnected = diag_disconnected,
	.le_param_updated = diag_updated,
};

struct diag_req {
	const struct shell *sh;
	struct bt_le_conn_param p;
	bool set;
};

static void diag_each(struct bt_conn *conn, void *data)
{
	struct diag_req *r = data;
	struct bt_conn_info info;

	if (bt_conn_get_info(conn, &info) != 0 ||
	    info.state != BT_CONN_STATE_CONNECTED) {
		return;
	}
	shell_print(r->sh, "link role=%u int=%u lat=%u to=%u sec=%u", info.role,
		    info.le.interval, info.le.latency, info.le.timeout,
		    (unsigned)bt_conn_get_security(conn));
#if defined(CONFIG_BT_USER_PHY_UPDATE)
	shell_print(r->sh, "  phy tx=%u rx=%u", info.le.phy->tx_phy, info.le.phy->rx_phy);
#endif
#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
	shell_print(r->sh, "  dle tx=%u/%u rx=%u/%u", info.le.data_len->tx_max_len,
		    info.le.data_len->tx_max_time, info.le.data_len->rx_max_len,
		    info.le.data_len->rx_max_time);
#endif
	if (r->set) {
		shell_print(r->sh, "update -> %d", bt_conn_le_param_update(conn, &r->p));
	}
}

static int cmd_link(const struct shell *sh, size_t argc, char **argv)
{
	struct diag_req r = {.sh = sh};

	if (argc >= 3) {
		r.set = true;
		r.p.interval_min = (uint16_t)strtoul(argv[1], NULL, 0);
		r.p.interval_max = (uint16_t)strtoul(argv[2], NULL, 0);
		r.p.latency = argc >= 4 ? (uint16_t)strtoul(argv[3], NULL, 0) : 0u;
		r.p.timeout = argc >= 5 ? (uint16_t)strtoul(argv[4], NULL, 0) : 400u;
	}
	bt_conn_foreach(BT_CONN_TYPE_LE, diag_each, &r);
	return 0;
}

SHELL_SUBCMD_ADD((eq), link, NULL,
		 "[min max [lat] [to]]: BLE links (diagnostic)", cmd_link, 1, 4);

#if defined(CONFIG_RADIANT_GATE_MPSL_STATS_LOG)
void radiant_gate_mpsl_probe_arm(void);
uint32_t radiant_gate_mpsl_probe_count(void);
bool radiant_gate_mpsl_probe_get(uint32_t i, uint32_t *start, int32_t *notice_us,
				 uint32_t *len_us, uint8_t *flags);

/* `eq probe`: the gate's next 480 requests, start/notice/length/outcome. */
static int cmd_probe(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	radiant_gate_mpsl_probe_arm();
	for (int k = 0; k < 100 && radiant_gate_mpsl_probe_count() < 480u; k++) {
		k_msleep(50);
	}
	k_msleep(50);
	for (uint32_t i = 0;; i++) {
		uint32_t start, len;
		int32_t notice;
		uint8_t flags;

		if (!radiant_gate_mpsl_probe_get(i, &start, &notice, &len, &flags)) {
			break;
		}
		shell_print(sh, "PRB %u %d %u %02x", start, notice, len, flags);
	}
	shell_print(sh, "PRB end");
	return 0;
}

SHELL_SUBCMD_ADD((eq), probe, NULL, "gate request probe (diagnostic)", cmd_probe, 1, 0);
#endif
#endif /* CONFIG_EQUIPMENT_BLE_LINK_DIAG */
