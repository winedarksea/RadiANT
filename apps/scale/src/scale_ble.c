/* SPDX-License-Identifier: Apache-2.0 */
/* Optional Bluetooth SIG Weight Scale Service for the simulated scale. */
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "scale_ble.h"

LOG_MODULE_REGISTER(scale_ble, CONFIG_LOG_DEFAULT_LEVEL);

static struct k_mutex state_lock;
static struct bt_conn *active_conn;
static struct bt_conn *indication_conn;
static bool subscribed;
static bool have_stable_reading;
static bool indication_pending;
static uint16_t latest_weight_kg_100;
static uint32_t stable_time_ms;
static uint32_t reading_generation;
static uint32_t indication_generation;
static uint32_t delivered_generation;
static uint8_t measurement[3];
static struct bt_gatt_indicate_params indication;
static void advertise_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(advertise_work, advertise_work_fn);
static void retry_indication_fn(struct k_work *work);
static K_WORK_DEFINE(retry_indication_work, retry_indication_fn);
static void try_indicate_locked(void);
static void ccc_changed(const struct bt_gatt_attr *attr, uint16_t value);
static ssize_t read_feature(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			    void *buf, uint16_t len, uint16_t offset);

BT_GATT_SERVICE_DEFINE(wss,
	BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_16(0x181D)),
	BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_16(0x2A9D),
		BT_GATT_CHRC_INDICATE, BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(ccc_changed, BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
	BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_16(0x2A9E),
		BT_GATT_CHRC_READ, BT_GATT_PERM_READ_ENCRYPT, read_feature, NULL, NULL),
);

static void indicate_done(struct bt_conn *conn,
			  struct bt_gatt_indicate_params *params, uint8_t err)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	if (err != 0) {
		LOG_WRN("WSS indication failed: %u", err);
	} else {
		k_mutex_lock(&state_lock, K_FOREVER);
		delivered_generation = indication_generation;
		k_mutex_unlock(&state_lock);
	}
}

/* Zephyr requires params and data to remain valid until destroy, not merely
 * until the Handle Value Confirmation callback. */
static void indicate_destroy(struct bt_gatt_indicate_params *params)
{
	ARG_UNUSED(params);
	k_mutex_lock(&state_lock, K_FOREVER);
	indication_pending = false;
	bool newer_reading_waiting = have_stable_reading &&
		reading_generation != indication_generation &&
		reading_generation != delivered_generation;
	if (indication_conn != NULL) {
		bt_conn_unref(indication_conn);
		indication_conn = NULL;
	}
	k_mutex_unlock(&state_lock);
	if (newer_reading_waiting) {
		(void)k_work_submit(&retry_indication_work);
	}
}

static void try_indicate_locked(void)
{
	/* Without a timestamp, WSS time-sensitive readings expire after five
	 * minutes. Unsigned subtraction handles uptime wraparound. */
	if (have_stable_reading &&
	    (uint32_t)(k_uptime_get_32() - stable_time_ms) >= 5u * 60u * 1000u) {
		have_stable_reading = false;
	}
	if (active_conn == NULL || !subscribed || !have_stable_reading ||
	    indication_pending || reading_generation == delivered_generation ||
	    bt_conn_get_security(active_conn) < BT_SECURITY_L2) {
		return;
	}
	/* The Weight Measurement uint16 has a maximum valid SI value of 327.67 kg
	 * at 0.005 kg resolution. 0xFFFF is the SIG unsuccessful-measurement code. */
	uint16_t units = latest_weight_kg_100 <= 32767u ?
		(uint16_t)(latest_weight_kg_100 * 2u) : UINT16_MAX;
	measurement[0] = 0; /* SI; no timestamp, user ID, BMI or height */
	measurement[1] = (uint8_t)units;
	measurement[2] = (uint8_t)(units >> 8);
	indication = (struct bt_gatt_indicate_params) {
		.attr = &wss.attrs[2],
		.func = indicate_done,
		.destroy = indicate_destroy,
		.data = measurement,
		.len = sizeof(measurement),
	};
	indication_conn = bt_conn_ref(active_conn);
	indication_pending = true;
	indication_generation = reading_generation;
	int rc = bt_gatt_indicate(active_conn, &indication);
	if (rc != 0) {
		indication_pending = false;
		bt_conn_unref(indication_conn);
		indication_conn = NULL;
		LOG_WRN("could not send WSS indication: %d", rc);
	}
}

static void retry_indication_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	k_mutex_lock(&state_lock, K_FOREVER);
	try_indicate_locked();
	k_mutex_unlock(&state_lock);
}

static void ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	k_mutex_lock(&state_lock, K_FOREVER);
	subscribed = (value & BT_GATT_CCC_INDICATE) != 0;
	try_indicate_locked(); /* deliver the held stable result to late subscribers */
	k_mutex_unlock(&state_lock);
}

static ssize_t read_feature(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			    void *buf, uint16_t len, uint16_t offset)
{
	/* Weight resolution is encoded in Feature bits 3..6. The simulator uses
	 * 0.01 kg when configured with 1, and 0.1 kg for its default 10. */
#if CONFIG_SCALE_RESOLUTION == 1
	static const uint8_t feature[4] = { 0x30, 0, 0, 0 };
#elif CONFIG_SCALE_RESOLUTION == 10
	static const uint8_t feature[4] = { 0x18, 0, 0, 0 };
#else
	static const uint8_t feature[4] = { 0, 0, 0, 0 };
#endif
	return bt_gatt_attr_read(conn, attr, buf, len, offset, feature, sizeof(feature));
}

static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR),
	BT_DATA_BYTES(BT_DATA_UUID16_ALL, 0x1D, 0x18),
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME,
		sizeof(CONFIG_BT_DEVICE_NAME) - 1u),
};

static void advertise_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	int rc = bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, ad, ARRAY_SIZE(ad), NULL, 0);
	if (rc == -EALREADY) {
		return;
	}
	if (rc != 0) {
		LOG_WRN("WSS advertising restart failed: %d", rc);
		(void)k_work_reschedule(&advertise_work, K_SECONDS(1));
	}
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	if (err != 0) {
		return;
	}
	k_mutex_lock(&state_lock, K_FOREVER);
	if (active_conn != NULL) {
		bt_conn_unref(active_conn);
	}
	active_conn = bt_conn_ref(conn);
	k_mutex_unlock(&state_lock);
	int rc = bt_conn_set_security(conn, BT_SECURITY_L2);
	if (rc != 0) {
		LOG_WRN("could not request encrypted link: %d", rc);
	}
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(reason);
	k_mutex_lock(&state_lock, K_FOREVER);
	if (active_conn == conn) {
		bt_conn_unref(active_conn);
		active_conn = NULL;
		subscribed = false;
	}
	k_mutex_unlock(&state_lock);
	(void)k_work_reschedule(&advertise_work, K_MSEC(100));
}

static void security_changed(struct bt_conn *conn, bt_security_t level,
			     enum bt_security_err err)
{
	ARG_UNUSED(level);
	ARG_UNUSED(err);
	k_mutex_lock(&state_lock, K_FOREVER);
	if (active_conn == conn) {
		try_indicate_locked();
	}
	k_mutex_unlock(&state_lock);
}

BT_CONN_CB_DEFINE(scale_ble_conn_cb) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
};

int scale_ble_start(void)
{
	k_mutex_init(&state_lock);
	int rc = bt_enable(NULL);
	if (rc != 0) {
		return rc;
	}
	/* Load saved bonds and CCCD state before accepting a collector. */
	rc = settings_load();
	if (rc != 0) {
		LOG_WRN("settings load failed: %d", rc);
	}
	return bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, ad, ARRAY_SIZE(ad), NULL, 0);
}

void scale_ble_indicate(uint16_t weight_kg_100)
{
	k_mutex_lock(&state_lock, K_FOREVER);
	latest_weight_kg_100 = weight_kg_100;
	have_stable_reading = true;
	reading_generation++;
	if (reading_generation == 0u) {
		reading_generation = 1u;
	}
	stable_time_ms = k_uptime_get_32();
	try_indicate_locked();
	k_mutex_unlock(&state_lock);
}

void scale_ble_clear_reading(void)
{
	k_mutex_lock(&state_lock, K_FOREVER);
	have_stable_reading = false;
	reading_generation++;
	if (reading_generation == 0u) {
		reading_generation = 1u;
	}
	k_mutex_unlock(&state_lock);
}
