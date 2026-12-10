/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The power meter's BLE half: the SIG Cycling Power Service (radiant_ble_cps)
 * beside the ANT+ Bicycle Power master on one radio, arbitrated by the MPSL
 * gate. The intervals are the arbitration policy, as apps/hrm_ble/src/hrm_ble.c
 * explains: a 1 s advertising interval and a 1 s connection interval keep the
 * SoftDevice Controller's demand shaped around the ANT+ slots.
 *
 * No pairing and no bonds: CPS 1.1 requires no security, and a power meter
 * is read by any collector (Zwift, a phone, a head unit).
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_ble_adv.h>
#include <radiant/radiant_ble_adv_payload.h>
#include <radiant/radiant_ble_cps.h>
#include <radiant/radiant_ble_dis.h>

#include "meter_ble.h"

LOG_MODULE_DECLARE(power_meter, CONFIG_POWER_METER_LOG_LEVEL);

#define ADV_UNITS(ms) ((uint32_t)(((uint32_t)(ms) * 1000u) / 625u))

#define NAME_SUFFIX_BUDGET \
	(IS_ENABLED(CONFIG_RADIANT_BLE_NAME_DEVNUM_SUFFIX) ? RADIANT_BLE_NAME_SUFFIX_MAX : 0u)

/* Advertising data: flags 3 + the CPS UUID 4 + the name 2 + N; the
 * appearance (0x0484) in the scan response. The name budget is 22. */
BUILD_ASSERT(RADIANT_BLE_ADV_BYTES_FLAGS + RADIANT_BLE_ADV_BYTES_UUID16(1u) +
		     RADIANT_BLE_ADV_BYTES_NAME(sizeof(CONFIG_BT_DEVICE_NAME) - 1u +
						NAME_SUFFIX_BUDGET) <=
	     RADIANT_BLE_ADV_DATA_MAX,
	     "CONFIG_BT_DEVICE_NAME (plus the devnum suffix) does not fit the 31-byte "
	     "advertising payload beside the flags and the CPS UUID: 22 characters at most");

/*
 * What the simulated meter offers. Crank revolution data (real in crank mode,
 * from the cadence in time mode), crank torque (crank mode; a supported field
 * may be absent), accumulated energy, offset compensation (the one zero-offset
 * hook ANT+ page 0x01 also reaches), crank length adjustment, several sensor
 * locations, torque-based context.
 */
#define METER_CPS_FEATURES                                                              \
	(RADIANT_BLE_CPS_F_TORQUE | RADIANT_BLE_CPS_F_CRANK | RADIANT_BLE_CPS_F_ENERGY |   \
	 RADIANT_BLE_CPS_F_OFFSET_COMP | RADIANT_BLE_CPS_F_MULTI_LOCATION |                \
	 RADIANT_BLE_CPS_F_CRANK_LENGTH | RADIANT_BLE_CPS_F_CONTEXT_TORQUE)

static const uint8_t meter_locations[] = {
	RADIANT_BLE_SC_LOC_LEFT_CRANK, RADIANT_BLE_SC_LOC_RIGHT_CRANK,
	RADIANT_BLE_SC_LOC_LEFT_PEDAL, RADIANT_BLE_SC_LOC_RIGHT_PEDAL,
	RADIANT_BLE_SC_LOC_SPIDER,
};

static const uint16_t adv_uuids[] = { BT_UUID_CPS_VAL };
static struct bt_le_adv_param adv_param;

static int op_set_location(uint8_t location, void *user)
{
	ARG_UNUSED(user);
	return meter_location_set(location);
}

static int op_set_crank_length(uint16_t half_mm, void *user)
{
	ARG_UNUSED(user);
	return meter_crank_length_set(half_mm);
}

static uint16_t op_get_crank_length(void *user)
{
	ARG_UNUSED(user);
	return meter_crank_length();
}

static int op_start_offset(void *user)
{
	ARG_UNUSED(user);
	return meter_offset_request();
}

static const struct radiant_ble_cps_ops cps_ops = {
	.set_location = op_set_location,
	.set_crank_length = op_set_crank_length,
	.get_crank_length = op_get_crank_length,
	.start_offset_compensation = op_start_offset,
};

bool meter_ble_subscribed(void)
{
	return radiant_ble_cps_subscribed();
}

int meter_ble_notify(const struct radiant_ble_cps_meas *m)
{
	return radiant_ble_cps_notify(m);
}

void meter_ble_tick(void)
{
	radiant_ble_adv_watchdog();
}

int meter_ble_start(uint16_t devnum, uint32_t serial, uint8_t location)
{
	bool known = false;
	int err;

	for (size_t i = 0; i < ARRAY_SIZE(meter_locations); i++) {
		known = known || (meter_locations[i] == location);
	}
	err = radiant_ble_cps_init(&(const struct radiant_ble_cps_cfg){
		.features = METER_CPS_FEATURES,
		.locations = meter_locations,
		.n_locations = ARRAY_SIZE(meter_locations),
		.location = known ? location : meter_locations[0],
		.ops = &cps_ops,
	});
	if (err != 0) {
		LOG_ERR("radiant_ble_cps_init: %d", err);
		return err;
	}

	err = bt_enable(NULL);
	if (err != 0) {
		LOG_ERR("bt_enable: %d", err);
		return err;
	}
	/* DIS from radiant_product and the unit's serial; a failure keeps the
	 * Kconfig strings. */
	(void)radiant_ble_dis_apply(serial);

	adv_param = *BT_LE_ADV_CONN_FAST_1;
	adv_param.interval_min = ADV_UNITS(CONFIG_POWER_METER_BLE_ADV_INTERVAL_MS);
	adv_param.interval_max = ADV_UNITS(CONFIG_POWER_METER_BLE_ADV_INTERVAL_MS) + 16u;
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
	/* A refused start is retried in the background by radiant_ble_adv. */
	err = radiant_ble_adv_ensure();
	if (err != 0) {
		LOG_WRN("BLE advertising not started yet (%d); retrying", err);
		return 0;
	}
	LOG_INF("BLE: SIG CPS advertising every %u ms as '%s'",
		(unsigned)CONFIG_POWER_METER_BLE_ADV_INTERVAL_MS, radiant_ble_adv_payload_name());
	return 0;
}
