/* SPDX-License-Identifier: Apache-2.0 */
/*
 * scale_ble.c - the optional Bluetooth SIG Weight Scale Service beside the
 * ANT+ scale, on the shared RadiANT BLE layer:
 *
 *   - the service itself is radiant_ble_wss (<radiant/radiant_ble_wss.h>):
 *     the held stable reading, indicated once to an encrypted subscriber;
 *   - advertising through radiant_ble_adv_payload / radiant_ble_adv (restart
 *     from `recycled`, retry with backoff, the watchdog from scale_ble_tick());
 *   - the connection-parameter policy (radiant_ble_conn) and the PPCP values
 *     from apps/scale/Kconfig, which shape BLE's demand around the ANT+ slot;
 *   - the Device Information Service from radiant_product
 *     (radiant_ble_dis_apply()), replacing the hard-coded DIS strings;
 *   - when to advertise at all (scale_adv.h): an idle scale does not;
 *   - with CONFIG_RADIANT_BLE_PAIRING_WINDOW (ble.conf), new bonds only inside
 *     a pairing window (at boot, or `scale pair`).
 *
 * The advertising payload is flags 3 + the WSS UUID 4 + the name 2 + N; the
 * appearance (CONFIG_BT_DEVICE_APPEARANCE, 3200 Generic Weight Scale) goes in
 * the scan response.
 */

#include <errno.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include <radiant/radiant_ble_adv.h>
#include <radiant/radiant_ble_adv_payload.h>
#include <radiant/radiant_ble_dis.h>
#include <radiant/radiant_ble_wss.h>
#if defined(CONFIG_RADIANT_BLE_PAIRING_WINDOW)
#include <radiant/radiant_ble_pairing.h>
#endif

#include "scale_adv.h"
#include "scale_ble.h"

LOG_MODULE_REGISTER(scale_ble, CONFIG_LOG_DEFAULT_LEVEL);

#define ADV_UNITS(ms) ((uint32_t)(((uint32_t)(ms) * 1000u) / 625u))

#define NAME_SUFFIX_BUDGET \
	(IS_ENABLED(CONFIG_RADIANT_BLE_NAME_DEVNUM_SUFFIX) ? RADIANT_BLE_NAME_SUFFIX_MAX : 0u)

BUILD_ASSERT(RADIANT_BLE_ADV_BYTES_FLAGS + RADIANT_BLE_ADV_BYTES_UUID16(1u) +
		     RADIANT_BLE_ADV_BYTES_NAME(sizeof(CONFIG_BT_DEVICE_NAME) - 1u +
						NAME_SUFFIX_BUDGET) <=
	     RADIANT_BLE_ADV_DATA_MAX,
	     "CONFIG_BT_DEVICE_NAME (plus the devnum suffix when "
	     "CONFIG_RADIANT_BLE_NAME_DEVNUM_SUFFIX is on) does not fit the 31-byte "
	     "advertising payload beside the flags and the WSS UUID: 22 characters.");

static const uint16_t adv_uuids[] = { BT_UUID_WSS_VAL };
static struct bt_le_adv_param adv_param;
static struct scale_adv adv;
static bool started; /* the advertiser is set up */
static bool stop_due; /* the last stop failed: try it again */

int scale_ble_start(uint16_t devnum, uint32_t serial)
{
	int err;

	/* What a collector reads: the configured weight resolution, no time
	 * stamp, one user, no BMI. */
	radiant_ble_wss_set_feature(radiant_ble_wss_feature(
		false, false, false, radiant_ble_wss_weight_res_code(CONFIG_SCALE_RESOLUTION),
		0u));

	err = bt_enable(NULL);
	if (err != 0) {
		LOG_ERR("bt_enable: %d", err);
		return err;
	}
	/* Bonds, CCC state and the identity address, before any collector. */
	err = settings_load();
	if (err != 0) {
		LOG_WRN("settings_load: %d - bonds will not persist", err);
	}
	/* After settings_load(), which would replace the strings. */
	(void)radiant_ble_dis_apply(serial);

	adv_param = *BT_LE_ADV_CONN_FAST_1;
	adv_param.interval_min = ADV_UNITS(CONFIG_SCALE_BLE_ADV_INTERVAL_MS);
	adv_param.interval_max = ADV_UNITS(CONFIG_SCALE_BLE_ADV_INTERVAL_MS) + 16u;

	err = radiant_ble_adv_payload_init(&adv_param, &(const struct radiant_ble_adv_payload_cfg){
		.uuid16 = adv_uuids,
		.uuid16_count = ARRAY_SIZE(adv_uuids),
		.appearance_in = RADIANT_BLE_ADV_IN_SD,
		.name_in = RADIANT_BLE_ADV_IN_AD,
		.name = CONFIG_BT_DEVICE_NAME,
		.devnum = devnum,
	});
	if (err != 0) {
		LOG_ERR("radiant_ble_adv_payload_init: %d", err);
		return err;
	}
	adv.on = true;
	started = true;
	err = radiant_ble_adv_ensure();
	if (err != 0) {
		LOG_WRN("BLE advertising not started yet (%d); retrying in the background", err);
		return 0;
	}
	LOG_INF("BLE: WSS advertising every %u ms as '%s'",
		(unsigned)CONFIG_SCALE_BLE_ADV_INTERVAL_MS, radiant_ble_adv_payload_name());
	return 0;
}

static bool pairing_open(void)
{
#if defined(CONFIG_RADIANT_BLE_PAIRING_WINDOW)
	return radiant_ble_pairing_window_is_open();
#else
	return false;
#endif
}

void scale_ble_tick(bool awake)
{
	bool want;

	if (!started) {
		return;
	}
	want = scale_adv_wanted(&adv, awake, pairing_open(), k_uptime_get_32(),
				CONFIG_RADIANT_BLE_WSS_HOLD_S);
	if (want && !adv.on) {
		adv.on = true;
		stop_due = false;
		(void)radiant_ble_adv_ensure(); /* retries by itself */
	} else if (!want && (adv.on || stop_due)) {
		/* A connected collector keeps its link. `on` is false after a
		 * failed stop too: the helper restarts nothing until it is asked. */
		adv.on = false;
		stop_due = radiant_ble_adv_suspend() != 0;
	}
	radiant_ble_adv_watchdog();
}

void scale_ble_indicate(uint16_t weight_kg_100)
{
	struct radiant_ble_wss_meas m = {
		.imperial = false,
		.weight = radiant_ble_wss_weight_si(weight_kg_100),
	};

	if (radiant_ble_wss_measurement(&m) == 0) {
		scale_adv_reading(&adv, k_uptime_get_32());
	}
}

void scale_ble_clear_reading(void)
{
	radiant_ble_wss_clear();
	scale_adv_clear(&adv);
}

int scale_ble_pairing_window(uint32_t seconds)
{
#if defined(CONFIG_RADIANT_BLE_PAIRING_WINDOW)
	return radiant_ble_pairing_window_open(seconds);
#else
	ARG_UNUSED(seconds);
	return -ENOTSUP;
#endif
}
