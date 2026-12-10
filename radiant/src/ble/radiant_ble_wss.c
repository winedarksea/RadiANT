/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_wss.c - the GATT half of the Weight Scale Service
 * (CONFIG_RADIANT_BLE_WSS). The bytes come from the pure encoder in
 * radiant_ble_wss_encode.c; see <radiant/radiant_ble_wss.h> for the delivery
 * rules. Carried over from apps/scale/src/scale_ble.c, which delivered to one
 * connection; this delivers to each subscribed encrypted connection in turn,
 * one indication in flight.
 *
 *   - Weight Measurement: indicate only, CCC writable on an encrypted link.
 *   - Weight Scale Feature: read, encrypted (as the scale always had it).
 *
 * Every trigger from a Bluetooth callback (CCC, security, connection) goes
 * through the system workqueue: bt_gatt_indicate() is never called from the
 * host's RX thread.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_ble_wss.h>

LOG_MODULE_DECLARE(radiant_ble_adv, CONFIG_RADIANT_BLE_LOG_LEVEL);

static K_MUTEX_DEFINE(wss_lock);
static atomic_t feature;

/* All under wss_lock. Generation 0 is "none". */
static struct radiant_ble_wss_meas held;
static bool have_reading;
static uint32_t held_at_ms;
static uint32_t generation;
static uint32_t delivered_generation;
static uint32_t tried[CONFIG_BT_MAX_CONN]; /* per bt_conn_index() */
static bool in_flight;
static uint32_t in_flight_generation;
static struct bt_conn *in_flight_conn;
static struct bt_gatt_indicate_params ind_params;
/* Zephyr requires the data and params to stay valid until `destroy`. */
static uint8_t ind_buf[RADIANT_BLE_WSS_MEAS_MAX];

static void retry_fn(struct k_work *work);
static K_WORK_DEFINE(retry_work, retry_fn);

static void ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	LOG_INF("WSS indications %s", (value & BT_GATT_CCC_INDICATE) ? "on" : "off");
	/* The aggregate value says nothing about which link changed: every
	 * link may try the held reading once more. */
	k_mutex_lock(&wss_lock, K_FOREVER);
	memset(tried, 0, sizeof(tried));
	k_mutex_unlock(&wss_lock);
	(void)k_work_submit(&retry_work);
}

static ssize_t read_feature(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			    void *buf, uint16_t len, uint16_t offset)
{
	uint32_t f = (uint32_t)atomic_get(&feature);
	uint8_t v[4] = { (uint8_t)f, (uint8_t)(f >> 8), (uint8_t)(f >> 16), (uint8_t)(f >> 24) };

	return bt_gatt_attr_read(conn, attr, buf, len, offset, v, sizeof(v));
}

BT_GATT_SERVICE_DEFINE(radiant_wss_svc,
	BT_GATT_PRIMARY_SERVICE(BT_UUID_WSS),
	BT_GATT_CHARACTERISTIC(BT_UUID_GATT_WM, BT_GATT_CHRC_INDICATE,
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(ccc_changed, BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
	BT_GATT_CHARACTERISTIC(BT_UUID_GATT_WSF, BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ_ENCRYPT, read_feature, NULL, NULL),
);

/* The Weight Measurement value attribute. */
#define MEAS_ATTR (&radiant_wss_svc.attrs[2])

struct pick_ctx {
	struct bt_conn *conn;
};

static void pick_one(struct bt_conn *conn, void *user_data)
{
	struct pick_ctx *ctx = user_data;
	struct bt_conn_info info;

	if (ctx->conn != NULL) {
		return;
	}
	if (bt_conn_get_info(conn, &info) != 0 || info.state != BT_CONN_STATE_CONNECTED) {
		return;
	}
	if (tried[bt_conn_index(conn)] == generation ||
	    bt_conn_get_security(conn) < BT_SECURITY_L2 ||
	    !bt_gatt_is_subscribed(conn, MEAS_ATTR, BT_GATT_CCC_INDICATE)) {
		return;
	}
	ctx->conn = conn;
}

static void indicate_done(struct bt_conn *conn, struct bt_gatt_indicate_params *params,
			  uint8_t err)
{
	ARG_UNUSED(params);
	k_mutex_lock(&wss_lock, K_FOREVER);
	tried[bt_conn_index(conn)] = in_flight_generation;
	if (err == 0u) {
		delivered_generation = in_flight_generation;
	} else {
		LOG_WRN("WSS indication failed: 0x%02x", err);
	}
	k_mutex_unlock(&wss_lock);
}

static void indicate_destroy(struct bt_gatt_indicate_params *params)
{
	struct bt_conn *conn;

	ARG_UNUSED(params);
	k_mutex_lock(&wss_lock, K_FOREVER);
	in_flight = false;
	conn = in_flight_conn;
	in_flight_conn = NULL;
	k_mutex_unlock(&wss_lock);
	if (conn != NULL) {
		bt_conn_unref(conn);
	}
	/* A newer reading, or another subscriber, may be waiting. */
	(void)k_work_submit(&retry_work);
}

static void try_indicate_locked(void)
{
	if (have_reading && !held.has_time && CONFIG_RADIANT_BLE_WSS_HOLD_S > 0 &&
	    (uint32_t)(k_uptime_get_32() - held_at_ms) >=
		    (uint32_t)CONFIG_RADIANT_BLE_WSS_HOLD_S * 1000u) {
		have_reading = false;
	}

	while (have_reading && !in_flight && generation != delivered_generation) {
		struct pick_ctx ctx = { 0 };
		int len;
		int rc;

		bt_conn_foreach(BT_CONN_TYPE_LE, pick_one, &ctx);
		if (ctx.conn == NULL) {
			return;
		}
		len = radiant_ble_wss_encode(&held, ind_buf, sizeof(ind_buf));
		if (len < 0) {
			return;
		}
		ind_params = (struct bt_gatt_indicate_params){
			.attr = MEAS_ATTR,
			.func = indicate_done,
			.destroy = indicate_destroy,
			.data = ind_buf,
			.len = (uint16_t)len,
		};
		in_flight = true;
		in_flight_generation = generation;
		in_flight_conn = bt_conn_ref(ctx.conn);
		rc = bt_gatt_indicate(ctx.conn, &ind_params);
		if (rc == 0) {
			return;
		}
		/* Not sent: this link is skipped for this reading, and the next
		 * candidate (if any) is tried. */
		LOG_WRN("WSS indicate: %d", rc);
		tried[bt_conn_index(ctx.conn)] = generation;
		in_flight = false;
		bt_conn_unref(in_flight_conn);
		in_flight_conn = NULL;
	}
}

static void retry_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	k_mutex_lock(&wss_lock, K_FOREVER);
	try_indicate_locked();
	k_mutex_unlock(&wss_lock);
}

static void forget_link(struct bt_conn *conn)
{
	k_mutex_lock(&wss_lock, K_FOREVER);
	tried[bt_conn_index(conn)] = 0u;
	k_mutex_unlock(&wss_lock);
}

static void on_connected(struct bt_conn *conn, uint8_t err)
{
	int rc;

	if (err != 0u) {
		return;
	}
	forget_link(conn);
	/* The CCC needs encryption: ask now, so a phone pairs (or a bonded
	 * one re-encrypts) before it writes it. */
	rc = bt_conn_set_security(conn, BT_SECURITY_L2);
	if (rc != 0) {
		LOG_WRN("WSS: security request: %d", rc);
	}
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(reason);
	forget_link(conn);
}

static void on_security_changed(struct bt_conn *conn, bt_security_t level,
				enum bt_security_err err)
{
	ARG_UNUSED(level);
	ARG_UNUSED(err);
	forget_link(conn);
	(void)k_work_submit(&retry_work);
}

BT_CONN_CB_DEFINE(radiant_wss_conn_cb) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
	.security_changed = on_security_changed,
};

static uint32_t next_generation(void)
{
	generation++;
	if (generation == 0u) {
		generation = 1u;
	}
	return generation;
}

void radiant_ble_wss_set_feature(uint32_t f)
{
	(void)atomic_set(&feature, (atomic_val_t)f);
}

int radiant_ble_wss_measurement(const struct radiant_ble_wss_meas *m)
{
	if (m == NULL) {
		return -EINVAL;
	}
	k_mutex_lock(&wss_lock, K_FOREVER);
	held = *m;
	have_reading = true;
	held_at_ms = k_uptime_get_32();
	(void)next_generation();
	try_indicate_locked();
	k_mutex_unlock(&wss_lock);
	return 0;
}

void radiant_ble_wss_clear(void)
{
	k_mutex_lock(&wss_lock, K_FOREVER);
	have_reading = false;
	(void)next_generation();
	k_mutex_unlock(&wss_lock);
}
