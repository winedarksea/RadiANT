/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_cps.c - the GATT half of the Cycling Power Service
 * (CONFIG_RADIANT_BLE_CPS). The measurement bytes and every Control Point
 * decision come from the pure core in radiant_ble_cps_core.c; this file holds
 * the attribute table, the per-connection notify, and the Control Point's
 * procedure state. See <radiant/radiant_ble_cps.h>.
 *
 * ONE PROCEDURE AT A TIME, server-wide: from an accepted Control Point write
 * until its response indication is confirmed (or the requesting link drops),
 * every write - from any client - is refused with 0xFE Procedure Already In
 * Progress. Start Offset Compensation keeps it in progress across the
 * driver's calibration, so a second request cannot start a second one.
 *
 * Indications go out from the system workqueue, never from the write
 * handler or from radiant_ble_cps_offset_done()'s caller (which may hold the
 * application's own lock).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_ble_cps.h>

LOG_MODULE_DECLARE(radiant_ble_adv, CONFIG_RADIANT_BLE_LOG_LEVEL);

static struct k_spinlock lock;

/* The configuration (radiant_ble_cps_init()). */
static uint8_t locations[RADIANT_BLE_SC_LOCATIONS_MAX];
static struct radiant_ble_cps_sensor sensor = { .locations = locations };
static uint8_t location;
static const struct radiant_ble_cps_ops *ops;
static void *ops_user;
static uint8_t feature_le[4];

/* The procedure. */
static bool in_progress;
static bool offset_pending;       /* waiting for radiant_ble_cps_offset_done() */
static struct bt_conn *cp_conn;   /* the requester, referenced */
static uint8_t rsp[RADIANT_BLE_CPS_CP_RSP_MAX];
static uint8_t rsp_len;           /* > 0: a response waits for the workqueue */
static struct bt_gatt_indicate_params ind_params;

static void indicate_work_fn(struct k_work *w);
static K_WORK_DEFINE(indicate_work, indicate_work_fn);

static ssize_t read_feature(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			    uint16_t len, uint16_t offset)
{
	return bt_gatt_attr_read(conn, attr, buf, len, offset, feature_le, sizeof(feature_le));
}

static ssize_t read_location(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			     uint16_t len, uint16_t offset)
{
	uint8_t loc = location;

	return bt_gatt_attr_read(conn, attr, buf, len, offset, &loc, sizeof(loc));
}

static ssize_t write_cp(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			uint16_t len, uint16_t offset, uint8_t flags);

static void meas_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	LOG_INF("CPS notifications %s", (value == BT_GATT_CCC_NOTIFY) ? "on" : "off");
}

static void cp_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(value);
}

BT_GATT_SERVICE_DEFINE(radiant_cps_svc,
	BT_GATT_PRIMARY_SERVICE(BT_UUID_CPS),
	BT_GATT_CHARACTERISTIC(BT_UUID_GATT_CPS_CPM, BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(meas_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
	BT_GATT_CHARACTERISTIC(BT_UUID_GATT_CPS_CPF, BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ, read_feature, NULL, NULL),
	BT_GATT_CHARACTERISTIC(BT_UUID_SENSOR_LOCATION, BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ, read_location, NULL, NULL),
	BT_GATT_CHARACTERISTIC(BT_UUID_GATT_CPS_CPCP, BT_GATT_CHRC_WRITE | BT_GATT_CHRC_INDICATE,
			       BT_GATT_PERM_WRITE, NULL, write_cp, NULL),
	BT_GATT_CCC(cp_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);

/* The characteristic declarations: bt_gatt_notify()/_indicate() and
 * bt_gatt_is_subscribed() take them and find the value and the CCC. */
#define MEAS_ATTR (&radiant_cps_svc.attrs[1])
#define CP_ATTR   (&radiant_cps_svc.attrs[8])

/* Drop the procedure: clear the state and hand back the connection to
 * unreference (outside the lock). */
static struct bt_conn *procedure_end_locked(void)
{
	struct bt_conn *c = cp_conn;

	cp_conn = NULL;
	in_progress = false;
	offset_pending = false;
	rsp_len = 0u;
	return c;
}

static void indicated(struct bt_conn *conn, struct bt_gatt_indicate_params *params, uint8_t err)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	if (err != 0u) {
		LOG_DBG("CPS CP indication: 0x%02x", err);
	}
}

/* The indication is done (confirmed, failed or the link went): the procedure
 * ends. */
static void indicate_destroy(struct bt_gatt_indicate_params *params)
{
	struct bt_conn *c;
	k_spinlock_key_t key;

	ARG_UNUSED(params);
	key = k_spin_lock(&lock);
	c = procedure_end_locked();
	k_spin_unlock(&lock, key);
	if (c != NULL) {
		bt_conn_unref(c);
	}
}

static void indicate_work_fn(struct k_work *w)
{
	struct bt_conn *conn = NULL;
	k_spinlock_key_t key;
	int err;

	ARG_UNUSED(w);
	key = k_spin_lock(&lock);
	if (rsp_len > 0u && cp_conn != NULL) {
		conn = bt_conn_ref(cp_conn);
		memset(&ind_params, 0, sizeof(ind_params));
		ind_params.attr = CP_ATTR;
		ind_params.func = indicated;
		ind_params.destroy = indicate_destroy;
		ind_params.data = rsp;
		ind_params.len = rsp_len;
		rsp_len = 0u;
	}
	k_spin_unlock(&lock, key);
	if (conn == NULL) {
		return;
	}
	err = bt_gatt_indicate(conn, &ind_params);
	bt_conn_unref(conn);
	if (err != 0) {
		/* destroy is not called for a refused indication. */
		LOG_WRN("CPS CP indicate: %d", err);
		indicate_destroy(&ind_params);
	}
}

static ssize_t write_cp(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			uint16_t len, uint16_t offset, uint8_t flags)
{
	struct radiant_ble_cps_cp_decision dec;
	const struct radiant_ble_cps_ops *o;
	struct radiant_ble_cps_sensor s;
	void *user;
	uint16_t value = 0u;
	k_spinlock_key_t key;
	bool ind;
	bool busy;
	int rc = 0;
	int n;

	ARG_UNUSED(attr);
	ARG_UNUSED(flags);
	if (offset != 0u) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}
	ind = bt_gatt_is_subscribed(conn, CP_ATTR, BT_GATT_CCC_INDICATE);

	key = k_spin_lock(&lock);
	busy = in_progress;
	s = sensor;
	o = ops;
	user = ops_user;
	dec = radiant_ble_cps_cp_decide(&s, buf, len, ind, busy);
	if (dec.att_err == 0u) {
		/* Claimed before any action runs: a second write from another
		 * client now gets 0xFE. */
		in_progress = true;
		cp_conn = bt_conn_ref(conn);
	}
	k_spin_unlock(&lock, key);
	if (dec.att_err != 0u) {
		return BT_GATT_ERR(dec.att_err);
	}

	switch (dec.action) {
	case RADIANT_BLE_CPS_ACT_SET_CUMULATIVE:
		rc = (o != NULL && o->set_cumulative != NULL)
			     ? o->set_cumulative(dec.cumulative, user) : -ENOTSUP;
		break;
	case RADIANT_BLE_CPS_ACT_SET_LOCATION:
		rc = (o != NULL && o->set_location != NULL)
			     ? o->set_location(dec.location, user) : -ENOTSUP;
		if (rc == 0) {
			location = dec.location;
		}
		break;
	case RADIANT_BLE_CPS_ACT_SET_CRANK_LENGTH:
		rc = (o != NULL && o->set_crank_length != NULL)
			     ? o->set_crank_length(dec.crank_length, user) : -ENOTSUP;
		break;
	case RADIANT_BLE_CPS_ACT_REQUEST_CRANK_LENGTH:
		if (o != NULL && o->get_crank_length != NULL) {
			value = o->get_crank_length(user);
		} else {
			rc = -ENOTSUP;
		}
		break;
	case RADIANT_BLE_CPS_ACT_START_OFFSET:
		key = k_spin_lock(&lock);
		offset_pending = true;
		k_spin_unlock(&lock, key);
		rc = (o != NULL && o->start_offset_compensation != NULL)
			     ? o->start_offset_compensation(user) : -ENOTSUP;
		if (rc == 0) {
			/* The response follows radiant_ble_cps_offset_done(),
			 * which may already have run. */
			return len;
		}
		key = k_spin_lock(&lock);
		offset_pending = false;
		k_spin_unlock(&lock, key);
		break;
	default:
		break;
	}
	if (dec.action != RADIANT_BLE_CPS_ACT_NONE) {
		dec.result = radiant_ble_sc_result_for(rc);
	}

	key = k_spin_lock(&lock);
	n = radiant_ble_cps_cp_respond(&s, &dec, value, rsp, sizeof(rsp));
	rsp_len = (n > 0) ? (uint8_t)n : 0u;
	k_spin_unlock(&lock, key);
	if (n > 0) {
		k_work_submit(&indicate_work);
	} else {
		indicate_destroy(NULL);
	}
	return len;
}

void radiant_ble_cps_offset_done(bool success, int16_t raw_offset)
{
	struct radiant_ble_cps_cp_decision dec;
	k_spinlock_key_t key;
	int n;

	memset(&dec, 0, sizeof(dec));
	dec.action = RADIANT_BLE_CPS_ACT_START_OFFSET;
	dec.request_op = RADIANT_BLE_CPS_OP_START_OFFSET_COMP;
	dec.result = success ? RADIANT_BLE_SC_RESULT_SUCCESS
			     : RADIANT_BLE_SC_RESULT_OPERATION_FAILED;

	key = k_spin_lock(&lock);
	if (!offset_pending || cp_conn == NULL) {
		k_spin_unlock(&lock, key);
		return;
	}
	offset_pending = false;
	n = radiant_ble_cps_cp_respond(&sensor, &dec, (uint16_t)raw_offset, rsp, sizeof(rsp));
	rsp_len = (n > 0) ? (uint8_t)n : 0u;
	k_spin_unlock(&lock, key);
	k_work_submit(&indicate_work);
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	struct bt_conn *c = NULL;
	k_spinlock_key_t key;

	ARG_UNUSED(reason);
	key = k_spin_lock(&lock);
	/* A response still queued for a link that went: nobody to tell. An
	 * indication already handed to the host ends through its destroy. */
	if (cp_conn == conn && (rsp_len > 0u || offset_pending)) {
		c = procedure_end_locked();
	}
	k_spin_unlock(&lock, key);
	if (c != NULL) {
		bt_conn_unref(c);
	}
}

BT_CONN_CB_DEFINE(radiant_ble_cps_conn_cb) = {
	.disconnected = on_disconnected,
};

int radiant_ble_cps_init(const struct radiant_ble_cps_cfg *cfg)
{
	struct radiant_ble_cps_sensor s;
	struct radiant_ble_sc_sensor sc;
	const struct radiant_ble_cps_ops *o;
	k_spinlock_key_t key;

	if (cfg == NULL || !radiant_ble_cps_features_valid(cfg->features) ||
	    cfg->locations == NULL || cfg->n_locations == 0u ||
	    cfg->n_locations > RADIANT_BLE_SC_LOCATIONS_MAX || cfg->ops == NULL) {
		return -EINVAL;
	}
	s.features = cfg->features;
	s.locations = cfg->locations;
	s.n_locations = cfg->n_locations;
	sc = radiant_ble_cps_sc_sensor(&s);
	for (uint8_t i = 0u; i < cfg->n_locations; i++) {
		if (cfg->locations[i] > RADIANT_BLE_SC_LOC_MAX) {
			return -EINVAL;
		}
	}
	if (!radiant_ble_sc_location_supported(&sc, cfg->location)) {
		return -EINVAL;
	}
	o = cfg->ops;
	if (((cfg->features & RADIANT_BLE_CPS_F_WHEEL) != 0u && o->set_cumulative == NULL) ||
	    ((cfg->features & RADIANT_BLE_CPS_F_MULTI_LOCATION) != 0u && o->set_location == NULL) ||
	    ((cfg->features & RADIANT_BLE_CPS_F_CRANK_LENGTH) != 0u &&
	     (o->set_crank_length == NULL || o->get_crank_length == NULL)) ||
	    ((cfg->features & RADIANT_BLE_CPS_F_OFFSET_COMP) != 0u &&
	     o->start_offset_compensation == NULL)) {
		return -EINVAL;
	}

	key = k_spin_lock(&lock);
	memcpy(locations, cfg->locations, cfg->n_locations);
	sensor.features = cfg->features;
	sensor.n_locations = cfg->n_locations;
	location = cfg->location;
	ops = o;
	ops_user = cfg->user;
	sys_put_le32(cfg->features, feature_le);
	k_spin_unlock(&lock, key);
	return 0;
}

uint8_t radiant_ble_cps_location(void)
{
	return location;
}

struct notify_ctx {
	const struct radiant_ble_cps_meas *m;
	uint32_t features;
	int sent;
	int err;
	bool probe_only;
};

static void notify_one(struct bt_conn *conn, void *user_data)
{
	struct notify_ctx *ctx = user_data;
	struct bt_conn_info info;
	uint8_t buf[RADIANT_BLE_CPS_MEAS_MAX];
	uint16_t mtu;
	size_t cap;
	int len;

	if (bt_conn_get_info(conn, &info) != 0 || info.state != BT_CONN_STATE_CONNECTED ||
	    !bt_gatt_is_subscribed(conn, MEAS_ATTR, BT_GATT_CCC_NOTIFY)) {
		return;
	}
	if (ctx->probe_only) {
		ctx->sent++;
		return;
	}
	mtu = bt_gatt_get_mtu(conn);
	cap = (mtu > 3u) ? (size_t)(mtu - 3u) : 0u;
	if (cap > sizeof(buf)) {
		cap = sizeof(buf);
	}
	len = radiant_ble_cps_encode(ctx->m, ctx->features, buf, cap);
	if (len < 0) {
		ctx->err = len;
		return;
	}
	if (bt_gatt_notify(conn, MEAS_ATTR, buf, (uint16_t)len) == 0) {
		ctx->sent++;
	}
}

bool radiant_ble_cps_subscribed(void)
{
	struct notify_ctx ctx = { .probe_only = true };

	bt_conn_foreach(BT_CONN_TYPE_LE, notify_one, &ctx);
	return ctx.sent > 0;
}

int radiant_ble_cps_notify(const struct radiant_ble_cps_meas *m)
{
	struct notify_ctx ctx = { .m = m, .features = sensor.features };

	if (m == NULL) {
		return -EINVAL;
	}
	if (ops == NULL) {
		return -EAGAIN; /* radiant_ble_cps_init() has not run */
	}
	bt_conn_foreach(BT_CONN_TYPE_LE, notify_one, &ctx);
	return (ctx.sent > 0) ? ctx.sent : ctx.err;
}
