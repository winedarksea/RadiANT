/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_cscs.c - the GATT half of the Cycling Speed and Cadence Service
 * (CONFIG_RADIANT_BLE_CSCS). Thin on purpose: the Measurement bytes come from
 * radiant_ble_cscs_encode.c, the SC Control Point decision from
 * radiant_ble_sc_core.c, the counts from the application's publisher
 * (radiant_sensor_csc). See <radiant/radiant_ble_cscs.h>.
 *
 * The Control Point follows radiant_ble_ftms.c: the pure decision runs in the
 * write handler (ATT errors are returned there), the action and the
 * indication run on the system workqueue, and one procedure is in flight at a
 * time - from the accepted write until its indication is confirmed (or the
 * link drops).
 *
 * Open permissions, as CSCS specifies none.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_ble_cscs.h>
#include <radiant/radiant_ble_sc.h>
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
#include <radiant/radiant_sensor_settings.h>
#endif

LOG_MODULE_DECLARE(radiant_ble_adv, CONFIG_RADIANT_BLE_LOG_LEVEL);

#define HAS_WHEEL IS_ENABLED(CONFIG_RADIANT_BLE_CSCS_WHEEL)
#define HAS_CRANK IS_ENABLED(CONFIG_RADIANT_BLE_CSCS_CRANK)
#define HAS_MULTI IS_ENABLED(CONFIG_RADIANT_BLE_CSCS_MULTI_LOCATION)

BUILD_ASSERT(HAS_WHEEL || HAS_CRANK,
	     "CSCS needs wheel or crank revolution data (or both)");

static const struct radiant_ble_cscs_sensor *sensor;
static struct radiant_ble_sc_sensor sc_sensor;
static uint8_t location;
#define FEATURE ((HAS_WHEEL ? RADIANT_BLE_CSCS_FEAT_WHEEL : 0u) |   \
		 (HAS_CRANK ? RADIANT_BLE_CSCS_FEAT_CRANK : 0u) |   \
		 (HAS_MULTI ? RADIANT_BLE_CSCS_FEAT_MULTI_LOC : 0u))
static const uint8_t feature_le[2] = { (uint8_t)(FEATURE & 0xFFu), (uint8_t)(FEATURE >> 8) };

static ssize_t read_feature(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			    void *buf, uint16_t len, uint16_t offset)
{
	return bt_gatt_attr_read(conn, attr, buf, len, offset, feature_le, sizeof(feature_le));
}

static ssize_t read_location(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			     void *buf, uint16_t len, uint16_t offset)
{
	uint8_t loc = location;

	return bt_gatt_attr_read(conn, attr, buf, len, offset, &loc, sizeof(loc));
}

static void ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(value);
}

#if HAS_WHEEL || HAS_MULTI
#define CSCS_HAS_CP 1
static ssize_t write_cp(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			const void *buf, uint16_t len, uint16_t offset, uint8_t flags);
#define CSCS_CP_ATTRS                                                                  \
	BT_GATT_CHARACTERISTIC(BT_UUID_SC_CONTROL_POINT,                               \
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_INDICATE,             \
			       BT_GATT_PERM_WRITE, NULL, write_cp, NULL),              \
	BT_GATT_CCC(ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
#else
#define CSCS_HAS_CP 0
#define CSCS_CP_ATTRS
#endif

BT_GATT_SERVICE_DEFINE(radiant_cscs_svc,
	BT_GATT_PRIMARY_SERVICE(BT_UUID_CSC),
	BT_GATT_CHARACTERISTIC(BT_UUID_CSC_MEASUREMENT, BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
	BT_GATT_CHARACTERISTIC(BT_UUID_CSC_FEATURE, BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ, read_feature, NULL, NULL),
	BT_GATT_CHARACTERISTIC(BT_UUID_SENSOR_LOCATION, BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ, read_location, NULL, NULL),
	CSCS_CP_ATTRS
);

/* Resolved by UUID, not by attrs[] index (radiant_ble_ftms.c's rule), so a
 * change to the table above cannot repoint a notification or an indication at
 * the wrong attribute. The value attributes: bt_gatt_notify/indicate and
 * bt_gatt_is_subscribed find the CCC after them. */
static const struct bt_gatt_attr *find_attr(const struct bt_uuid *uuid)
{
	return bt_gatt_find_by_uuid(radiant_cscs_svc.attrs, radiant_cscs_svc.attr_count, uuid);
}

#define MEAS_ATTR find_attr(BT_UUID_CSC_MEASUREMENT)

static void persist(const char *key, const void *val, size_t len, bool set)
{
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
	int rc = set ? radiant_sensor_settings_set(key, val, len)
		     : radiant_sensor_settings_update(key, val, len);

	if (rc != 0) {
		LOG_WRN("CSCS: store %s: %d", key, rc);
	}
#else
	ARG_UNUSED(key);
	ARG_UNUSED(val);
	ARG_UNUSED(len);
	ARG_UNUSED(set);
#endif
}

static __maybe_unused void persist_wheel(uint32_t revs, bool set)
{
	uint8_t le[4];

	sys_put_le32(revs, le);
	persist(RADIANT_BLE_CSCS_KEY_WHEEL, le, sizeof(le), set);
}

/* ── The SC Control Point ───────────────────────────────────────────────── */

#if CSCS_HAS_CP
#define CP_ATTR find_attr(BT_UUID_SC_CONTROL_POINT)

static struct bt_gatt_indicate_params cp_ind_params;
static uint8_t cp_ind_data[3u + RADIANT_BLE_SC_LOCATIONS_MAX];
static atomic_t cp_indicating;

static struct {
	struct bt_conn *conn; /* referenced while pending */
	struct radiant_ble_sc_cp_decision dec;
} cp_pending;
static atomic_t cp_pending_valid;

static void cp_indicate_destroy(struct bt_gatt_indicate_params *params)
{
	ARG_UNUSED(params);
	atomic_set(&cp_indicating, 0);
}

static int run_action(const struct radiant_ble_sc_cp_decision *dec)
{
	int rc;

	switch (dec->action) {
	case RADIANT_BLE_SC_ACT_SET_CUMULATIVE:
		if (sensor == NULL || sensor->set_cumulative == NULL) {
			return -EIO;
		}
		rc = sensor->set_cumulative(dec->cumulative, sensor->ctx);
		if (rc == 0) {
			persist_wheel(dec->cumulative, true);
		}
		return rc;
	case RADIANT_BLE_SC_ACT_SET_LOCATION:
		location = dec->location;
		persist(RADIANT_BLE_CSCS_KEY_LOC, &location, sizeof(location), true);
		if (sensor != NULL && sensor->location_changed != NULL) {
			sensor->location_changed(location, sensor->ctx);
		}
		return 0;
	default:
		return 0;
	}
}

static void cp_work_fn(struct k_work *w)
{
	struct bt_conn *conn = cp_pending.conn;
	struct radiant_ble_sc_cp_decision dec = cp_pending.dec;
	struct bt_conn_info info;
	int len;

	ARG_UNUSED(w);

	if (conn == NULL) {
		atomic_set(&cp_pending_valid, 0);
		return;
	}
	if (bt_conn_get_info(conn, &info) != 0 || info.state != BT_CONN_STATE_CONNECTED) {
		/* Gone before its procedure ran: nobody to answer, and a
		 * command from a client no longer there is not applied. */
		LOG_WRN("CSCS: op 0x%02x dropped - client disconnected", dec.request_op);
		goto done;
	}

	if (dec.action == RADIANT_BLE_SC_ACT_SET_CUMULATIVE ||
	    dec.action == RADIANT_BLE_SC_ACT_SET_LOCATION) {
		dec.result = radiant_ble_sc_result_for(run_action(&dec));
	}
	/* UNKNOWN_OP keeps its Op Code Not Supported: CSCS has no op of its own. */

	len = radiant_ble_sc_cp_respond(&radiant_ble_sc_dialect_sc, &sc_sensor, &dec,
					cp_ind_data, sizeof(cp_ind_data));
	if (len < 0 || !atomic_cas(&cp_indicating, 0, 1)) {
		goto done;
	}
	memset(&cp_ind_params, 0, sizeof(cp_ind_params));
	cp_ind_params.attr = CP_ATTR;
	cp_ind_params.data = cp_ind_data;
	cp_ind_params.len = (uint16_t)len;
	cp_ind_params.destroy = cp_indicate_destroy;
	if (bt_gatt_indicate(conn, &cp_ind_params) != 0) {
		atomic_set(&cp_indicating, 0);
	}

done:
	bt_conn_unref(conn);
	cp_pending.conn = NULL;
	/* Last: write_cp() does not touch the slot until it sees this. */
	atomic_set(&cp_pending_valid, 0);
}

static K_WORK_DEFINE(cp_work, cp_work_fn);

static ssize_t write_cp(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	struct radiant_ble_sc_cp_decision dec;
	bool in_progress;

	ARG_UNUSED(attr);
	ARG_UNUSED(flags);

	if (offset != 0u) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}
	if (sensor == NULL) {
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY); /* not registered yet */
	}
	in_progress = atomic_get(&cp_indicating) != 0 || atomic_get(&cp_pending_valid) != 0;
	dec = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &sc_sensor, buf, len,
				       bt_gatt_is_subscribed(conn, CP_ATTR, BT_GATT_CCC_INDICATE),
				       in_progress);
	if (dec.att_err != 0u) {
		return BT_GATT_ERR(dec.att_err);
	}

	cp_pending.dec = dec;
	cp_pending.conn = bt_conn_ref(conn);
	atomic_set(&cp_pending_valid, 1);
	(void)k_work_submit(&cp_work);
	return len;
}
#endif /* CSCS_HAS_CP */

/* ── Registration ───────────────────────────────────────────────────────── */

int radiant_ble_cscs_register(const struct radiant_ble_cscs_sensor *s)
{
	if (s == NULL || (s->n_locations > 0u && s->locations == NULL) ||
	    s->n_locations > RADIANT_BLE_SC_LOCATIONS_MAX ||
	    s->location > RADIANT_BLE_SC_LOC_MAX) {
		return -EINVAL;
	}
	if (HAS_MULTI && s->n_locations < 2u) {
		return -EINVAL;
	}
	if (!HAS_MULTI && s->n_locations > 1u) {
		return -EINVAL;
	}
	if (sensor != NULL) {
		return -EALREADY;
	}

	sc_sensor.cumulative_supported = HAS_WHEEL;
	sc_sensor.calibration_supported = false; /* not part of CSCS */
	sc_sensor.multiple_locations = HAS_MULTI;
	sc_sensor.locations = s->locations;
	sc_sensor.n_locations = s->n_locations;
	if (s->n_locations > 0u && !radiant_ble_sc_location_supported(&sc_sensor, s->location)) {
		return -EINVAL;
	}
	location = s->location;

#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
	{
		uint8_t loc;
		uint8_t le[4];

		if (radiant_sensor_settings_get(RADIANT_BLE_CSCS_KEY_LOC, &loc, sizeof(loc)) == 1 &&
		    radiant_ble_sc_location_supported(&sc_sensor, loc)) {
			location = loc;
		}
		if (HAS_WHEEL && s->set_cumulative != NULL &&
		    radiant_sensor_settings_get(RADIANT_BLE_CSCS_KEY_WHEEL, le, sizeof(le)) == 4) {
			(void)s->set_cumulative(sys_get_le32(le), s->ctx);
		}
	}
#endif
	sensor = s;
	return 0;
}

void radiant_ble_cscs_record_wheel(uint32_t wheel_revs)
{
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
	/* One context (the system workqueue), like every caller here. */
	static uint32_t last_flush_ms;
	static bool started;
	uint32_t now = k_uptime_get_32();

	/* A running value: RAM, written on a disconnect ... */
	persist_wheel(wheel_revs, false);
#if defined(CONFIG_RADIANT_BLE_CSCS_PERSIST_S) && (CONFIG_RADIANT_BLE_CSCS_PERSIST_S > 0)
	/* ... and, mid-ride, at most every PERSIST_S: a power cut otherwise
	 * restores the count from the last disconnect, and the collector sees
	 * it go backwards. An unchanged count is not dirty, so a parked bike
	 * writes nothing. The settings helper's FLUSH_MIN_S still applies. */
	if (!started) {
		started = true;
		last_flush_ms = now;
	} else if ((uint32_t)(now - last_flush_ms) >=
		   (uint32_t)CONFIG_RADIANT_BLE_CSCS_PERSIST_S * 1000u) {
		last_flush_ms = now;
		radiant_sensor_settings_disconnected();
	}
#else
	ARG_UNUSED(now);
	ARG_UNUSED(started);
	ARG_UNUSED(last_flush_ms);
#endif
#else
	ARG_UNUSED(wheel_revs);
#endif
}

uint8_t radiant_ble_cscs_location(void)
{
	return location;
}

/* ── Measurement notifications ──────────────────────────────────────────── */

struct notify_ctx {
	const uint8_t *buf;
	uint16_t len;
	int sent;
	bool probe_only;
};

static void notify_one(struct bt_conn *conn, void *user_data)
{
	struct notify_ctx *ctx = user_data;
	struct bt_conn_info info;

	if (bt_conn_get_info(conn, &info) != 0 || info.state != BT_CONN_STATE_CONNECTED ||
	    !bt_gatt_is_subscribed(conn, MEAS_ATTR, BT_GATT_CCC_NOTIFY)) {
		return;
	}
	if (ctx->probe_only) {
		ctx->sent++;
		return;
	}
	/* 11 bytes at most: inside every ATT MTU (23 - 3). */
	if (bt_gatt_notify(conn, MEAS_ATTR, ctx->buf, ctx->len) == 0) {
		ctx->sent++;
	}
}

bool radiant_ble_cscs_subscribed(void)
{
	struct notify_ctx ctx = { .probe_only = true };

	bt_conn_foreach(BT_CONN_TYPE_LE, notify_one, &ctx);
	return ctx.sent > 0;
}

int radiant_ble_cscs_notify(const struct radiant_ble_cscs_meas *m)
{
	struct radiant_ble_cscs_meas mm;
	uint8_t buf[RADIANT_BLE_CSCS_MEAS_MAX];
	struct notify_ctx ctx = { 0 };
	int len;

	if (m == NULL) {
		return -EINVAL;
	}
	mm = *m;
	mm.wheel_present = mm.wheel_present && HAS_WHEEL;
	mm.crank_present = mm.crank_present && HAS_CRANK;
	if (mm.wheel_present) {
		radiant_ble_cscs_record_wheel(mm.wheel_revs);
	}

	len = radiant_ble_cscs_encode(&mm, buf, sizeof(buf));
	if (len < 0) {
		return len;
	}
	ctx.buf = buf;
	ctx.len = (uint16_t)len;
	bt_conn_foreach(BT_CONN_TYPE_LE, notify_one, &ctx);
	return ctx.sent;
}
