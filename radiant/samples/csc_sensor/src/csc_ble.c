/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The BLE half: the SIG Cycling Speed and Cadence Service, advertised with
 * RadiANT's shared BLE layer (radiant_ble_adv: restart and retry; the
 * connection policy that keeps BLE's demand shaped around the ANT+ slots;
 * DIS). apps/power_meter/src/meter_ble.c is the same shape for CPS.
 */

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_ble_adv.h>
#include <radiant/radiant_ble_adv_payload.h>
#include <radiant/radiant_ble_cscs.h>
#include <radiant/radiant_ble_dis.h>
#include <radiant/radiant_ble_sc.h>

#include "csc.h"

/* A 1 s advertising interval leaves the radio to ANT+ most of the time. */
#define ADV_INTERVAL_MS 1000u
#define ADV_UNITS(ms)   ((uint32_t)(((uint32_t)(ms) * 1000u) / 625u))

#define NAME_SUFFIX_BUDGET \
	(IS_ENABLED(CONFIG_RADIANT_BLE_NAME_DEVNUM_SUFFIX) ? RADIANT_BLE_NAME_SUFFIX_MAX : 0u)

/* Advertising data: flags 3 + the CSC service UUID 4 + the name; the
 * appearance goes in the scan response. The name budget is 22. */
BUILD_ASSERT(RADIANT_BLE_ADV_BYTES_FLAGS + RADIANT_BLE_ADV_BYTES_UUID16(1u) +
		     RADIANT_BLE_ADV_BYTES_NAME(sizeof(CONFIG_BT_DEVICE_NAME) - 1u +
						NAME_SUFFIX_BUDGET) <=
	     RADIANT_BLE_ADV_DATA_MAX,
	     "CONFIG_BT_DEVICE_NAME (plus the devnum suffix) does not fit the 31-byte "
	     "advertising payload beside the flags and the CSC UUID: 22 characters at most");

static const uint16_t adv_uuids[] = { BT_UUID_CSC_VAL };
static struct bt_le_adv_param adv_param;

void csc_ble_tick(struct radiant_sensor_csc *csc)
{
	struct radiant_ble_cscs_meas m;

	if (radiant_sensor_csc_ble_step(csc, k_uptime_get_32(), radiant_ble_cscs_subscribed(),
					&m)) {
		(void)radiant_ble_cscs_notify(&m);
	}
	radiant_ble_adv_watchdog();
}

int csc_ble_start(struct radiant_sensor_csc *csc, uint16_t devnum, uint32_t serial)
{
	int err = bt_enable(NULL);

	if (err != 0) {
		printk("bt_enable: %d\n", err);
		return err;
	}
	/* DIS from radiant_product and the unit's serial. */
	(void)radiant_ble_dis_apply(serial);

	/* One location, so no Update Sensor Location procedure. Set Cumulative
	 * Value replaces the BLE lifetime count only (radiant_sensor_csc.h).
	 * Static: the service keeps this pointer and calls set_cumulative
	 * through it for as long as it runs. */
	static struct radiant_ble_cscs_sensor cscs_sensor = {
		.location = IS_ENABLED(CONFIG_CSC_SENSOR_CADENCE) ? RADIANT_BLE_SC_LOC_LEFT_CRANK
								  : RADIANT_BLE_SC_LOC_REAR_WHEEL,
		.set_cumulative = radiant_sensor_csc_set_cumulative_cb,
	};

	cscs_sensor.ctx = csc;
	err = radiant_ble_cscs_register(&cscs_sensor);
	if (err != 0) {
		printk("radiant_ble_cscs_register: %d\n", err);
		return err;
	}

	adv_param = *BT_LE_ADV_CONN_FAST_1;
	adv_param.interval_min = ADV_UNITS(ADV_INTERVAL_MS);
	adv_param.interval_max = ADV_UNITS(ADV_INTERVAL_MS) + 16u;
	err = radiant_ble_adv_payload_init(&adv_param, &(const struct radiant_ble_adv_payload_cfg){
		.uuid16 = adv_uuids,
		.uuid16_count = ARRAY_SIZE(adv_uuids),
		.appearance_in = RADIANT_BLE_ADV_IN_SD,
		.name_in = RADIANT_BLE_ADV_IN_AD,
		.name = CONFIG_BT_DEVICE_NAME,
		.devnum = devnum,
	});
	if (err != 0) {
		printk("radiant_ble_adv_payload_init: %d\n", err);
		return err;
	}
	/* A refused start is retried in the background by radiant_ble_adv. */
	(void)radiant_ble_adv_ensure();
	printk("BLE: CSCS advertising as '%s'\n", radiant_ble_adv_payload_name());
	return 0;
}
