/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_rscs.c - the GATT half of the Running Speed and Cadence Service
 * (CONFIG_RADIANT_BLE_RSCS). See <radiant/radiant_ble_rscs.h> for what it does
 * differently from NCS's bt_rscs and why; the measurement bytes come from the
 * pure encoder in radiant_ble_rscs_encode.c and the SC Control Point decision
 * from radiant_ble_sc_core.c.
 *
 * EVERYTHING THE TABLE SAYS IS KCONFIG: the Feature value, the initial Sensor
 * Location, the supported locations, and whether the SC Control Point exists
 * at all. Nothing here needs an init call to be correct.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_ble_rscs.h>
#include <radiant/radiant_ble_sc.h>
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
#include <radiant/radiant_sensor_settings.h>
#endif

LOG_MODULE_DECLARE(radiant_ble_adv, CONFIG_RADIANT_BLE_LOG_LEVEL);

/* ── What this build serves ─────────────────────────────────────────────── */

#define FEATURES                                                                              \
	((IS_ENABLED(CONFIG_RADIANT_BLE_RSCS_STRIDE_LENGTH) ? RADIANT_BLE_RSCS_FEAT_STRIDE : 0u) | \
	 (IS_ENABLED(CONFIG_RADIANT_BLE_RSCS_TOTAL_DISTANCE) ? RADIANT_BLE_RSCS_FEAT_TOTAL : 0u) | \
	 (IS_ENABLED(CONFIG_RADIANT_BLE_RSCS_WALKING_RUNNING) ? RADIANT_BLE_RSCS_FEAT_WALK_RUN     \
							       : 0u) |                       \
	 (IS_ENABLED(CONFIG_RADIANT_BLE_RSCS_CALIBRATION) ? RADIANT_BLE_RSCS_FEAT_CALIBRATION     \
							   : 0u) |                           \
	 (IS_ENABLED(CONFIG_RADIANT_BLE_RSCS_MULTIPLE_LOCATIONS) ? RADIANT_BLE_RSCS_FEAT_MULTI_LOC \
								  : 0u))

#if defined(CONFIG_RADIANT_BLE_RSCS_MULTIPLE_LOCATIONS)
#define LOC_MASK ((uint32_t)CONFIG_RADIANT_BLE_RSCS_LOCATIONS_MASK)
#else
#define LOC_MASK (1u << CONFIG_RADIANT_BLE_RSCS_LOCATION)
#endif

BUILD_ASSERT(CONFIG_RADIANT_BLE_RSCS_LOCATION <= RADIANT_BLE_SC_LOC_MAX,
	     "Sensor Location values above 16 are reserved");
BUILD_ASSERT((LOC_MASK & (1u << CONFIG_RADIANT_BLE_RSCS_LOCATION)) != 0u,
	     "CONFIG_RADIANT_BLE_RSCS_LOCATION must be one of "
	     "CONFIG_RADIANT_BLE_RSCS_LOCATIONS_MASK");
BUILD_ASSERT((LOC_MASK >> (RADIANT_BLE_SC_LOC_MAX + 1u)) == 0u,
	     "CONFIG_RADIANT_BLE_RSCS_LOCATIONS_MASK has reserved locations (bits 17+)");

#define KEY_LOCATION "rscs_loc"
#define KEY_TOTAL    "rscs_dist"

static const uint16_t features_le = sys_cpu_to_le16(FEATURES);

/* Written by the Control Point (BT RX thread) and radiant_ble_rscs_restore();
 * read by the Location read. One byte: no tearing. */
static uint8_t location = CONFIG_RADIANT_BLE_RSCS_LOCATION;

static const struct radiant_ble_rscs_ops *ops;

/* ── Reads ──────────────────────────────────────────────────────────────── */

static ssize_t read_feature(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			    void *buf, uint16_t len, uint16_t offset)
{
	return bt_gatt_attr_read(conn, attr, buf, len, offset, &features_le,
				 sizeof(features_le));
}

static ssize_t read_location(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			     void *buf, uint16_t len, uint16_t offset)
{
	uint8_t loc = location;

	return bt_gatt_attr_read(conn, attr, buf, len, offset, &loc, sizeof(loc));
}

static void meas_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	LOG_INF("RSCS notifications %s", (value == BT_GATT_CCC_NOTIFY) ? "on" : "off");
}

/* ── SC Control Point ───────────────────────────────────────────────────── */

#if defined(CONFIG_RADIANT_BLE_RSCS_CONTROL_POINT)

/* The previous Control Point response not yet confirmed (SC CP: Procedure
 * Already In Progress). */
static atomic_t indicating;
static struct bt_gatt_indicate_params ind_params;
/* Response Code, request op, result, up to every location. */
static uint8_t ind_buf[3u + RADIANT_BLE_SC_LOCATIONS_MAX];

static size_t supported_locations(uint8_t *out)
{
	size_t n = 0u;

	for (uint8_t loc = 0u; loc <= RADIANT_BLE_SC_LOC_MAX; loc++) {
		if ((LOC_MASK & (1u << loc)) != 0u) {
			out[n++] = loc;
		}
	}
	return n;
}

static void sensor_desc(struct radiant_ble_sc_sensor *s, uint8_t *locs)
{
	memset(s, 0, sizeof(*s));
	s->cumulative_supported = IS_ENABLED(CONFIG_RADIANT_BLE_RSCS_TOTAL_DISTANCE);
	s->calibration_supported = IS_ENABLED(CONFIG_RADIANT_BLE_RSCS_CALIBRATION);
	s->multiple_locations = IS_ENABLED(CONFIG_RADIANT_BLE_RSCS_MULTIPLE_LOCATIONS);
	s->locations = locs;
	s->n_locations = (uint8_t)supported_locations(locs);
}

static void ind_destroy(struct bt_gatt_indicate_params *params)
{
	ARG_UNUSED(params);
	atomic_clear(&indicating);
}

static void persist_location(uint8_t loc)
{
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
	int err = radiant_sensor_settings_set(KEY_LOCATION, &loc, sizeof(loc));

	if (err != 0) {
		LOG_WRN("RSCS location not persisted: %d", err);
	}
#else
	ARG_UNUSED(loc);
#endif
}

static void persist_total(uint32_t total_dm, bool set)
{
#if defined(CONFIG_RADIANT_BLE_RSCS_PERSIST_TOTAL)
	uint8_t le[4];
	int err;

	sys_put_le32(total_dm, le);
	err = set ? radiant_sensor_settings_set(KEY_TOTAL, le, sizeof(le))
		  : radiant_sensor_settings_update(KEY_TOTAL, le, sizeof(le));
	if (err != 0) {
		LOG_DBG("RSCS total not persisted: %d", err);
	}
#else
	ARG_UNUSED(total_dm);
	ARG_UNUSED(set);
#endif
}

static ssize_t write_cp(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			const void *buf, uint16_t len, uint16_t offset, uint8_t flags);

#define CP_ATTRS                                                                        \
	BT_GATT_CHARACTERISTIC(BT_UUID_SC_CONTROL_POINT,                                \
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_INDICATE,              \
			       BT_GATT_PERM_WRITE, NULL, write_cp, NULL),               \
	BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
#else
#define CP_ATTRS
#endif /* CONFIG_RADIANT_BLE_RSCS_CONTROL_POINT */

BT_GATT_SERVICE_DEFINE(radiant_rscs_svc,
	BT_GATT_PRIMARY_SERVICE(BT_UUID_RSCS),
	BT_GATT_CHARACTERISTIC(BT_UUID_RSC_MEASUREMENT, BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(meas_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
	BT_GATT_CHARACTERISTIC(BT_UUID_RSC_FEATURE, BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ, read_feature, NULL, NULL),
	BT_GATT_CHARACTERISTIC(BT_UUID_SENSOR_LOCATION, BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ, read_location, NULL, NULL),
	CP_ATTRS
);

/* The Measurement characteristic's declaration. */
#define MEAS_ATTR (&radiant_rscs_svc.attrs[1])

#if defined(CONFIG_RADIANT_BLE_RSCS_CONTROL_POINT)

/* Primary service (0), Measurement decl/value/CCC (1-3), Feature decl/value
 * (4-5), Location decl/value (6-7), Control Point declaration (8). */
#define CP_ATTR (&radiant_rscs_svc.attrs[8])

/* The confirmation, or its failure (timeout, disconnect). The procedure's
 * effect (a Set Cumulative Value already applied and persisted) stands
 * either way, as with NCS's bt_rscs: only the response was lost, so say so. */
static void ind_done(struct bt_conn *conn, struct bt_gatt_indicate_params *params, uint8_t err)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	if (err != 0u) {
		LOG_WRN("RSCS Control Point indication not confirmed: ATT 0x%02x", err);
	}
}

static void indicate(struct bt_conn *conn, size_t n)
{
	int err;

	ind_params.attr = CP_ATTR;
	ind_params.func = ind_done;
	ind_params.destroy = ind_destroy;
	ind_params.data = ind_buf;
	ind_params.len = (uint16_t)n;
	err = bt_gatt_indicate(conn, &ind_params);
	if (err != 0) {
		atomic_clear(&indicating);
		/* The write itself already succeeded (its effect stands, as with
		 * NCS's bt_rscs); the client just never hears the result. */
		LOG_WRN("RSCS Control Point indication not sent (%d): the procedure "
			"ran, its response is lost", err);
	}
}

static ssize_t write_cp(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	const struct radiant_ble_rscs_ops *o = ops;
	struct radiant_ble_sc_cp_decision dec;
	struct radiant_ble_sc_sensor s;
	uint8_t locs[RADIANT_BLE_SC_LOCATIONS_MAX];
	bool subscribed;
	int rc;
	int n;

	ARG_UNUSED(flags);
	if (offset != 0u) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}

	sensor_desc(&s, locs);
	subscribed = bt_gatt_is_subscribed(conn, attr, BT_GATT_CCC_INDICATE);
	dec = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, buf, len, subscribed,
				       atomic_get(&indicating) != 0);
	if (dec.att_err != 0u) {
		return BT_GATT_ERR(dec.att_err);
	}
	/* Claimed now: a second write before the confirmation is refused. */
	if (!atomic_cas(&indicating, 0, 1)) {
		return BT_GATT_ERR(RADIANT_BLE_SC_ATT_IN_PROGRESS);
	}

	switch (dec.action) {
	case RADIANT_BLE_SC_ACT_SET_CUMULATIVE:
		rc = (o != NULL && o->set_cumulative != NULL)
			     ? o->set_cumulative(dec.cumulative, o->user)
			     : -EIO;
		dec.result = radiant_ble_sc_result_for(rc);
		if (rc == 0) {
			persist_total(dec.cumulative, true);
		}
		break;
	case RADIANT_BLE_SC_ACT_START_CALIBRATION:
		rc = (o != NULL && o->calibrate != NULL) ? o->calibrate(o->user) : -EIO;
		dec.result = radiant_ble_sc_result_for(rc);
		break;
	case RADIANT_BLE_SC_ACT_SET_LOCATION:
		location = dec.location;
		persist_location(dec.location);
		if (o != NULL && o->location_changed != NULL) {
			o->location_changed(dec.location, o->user);
		}
		dec.result = RADIANT_BLE_SC_RESULT_SUCCESS;
		break;
	default:
		/* NONE (a refusal already decided) or UNKNOWN_OP: RSCS has no
		 * layer above the common procedures, so the decided result
		 * (Op Code Not Supported) is the answer. */
		break;
	}

	n = radiant_ble_sc_cp_respond(&radiant_ble_sc_dialect_sc, &s, &dec, ind_buf,
				      sizeof(ind_buf));
	if (n < 0) {
		atomic_clear(&indicating);
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}
	indicate(conn, (size_t)n);
	return len;
}

#endif /* CONFIG_RADIANT_BLE_RSCS_CONTROL_POINT */

/* ── API ────────────────────────────────────────────────────────────────── */

int radiant_ble_rscs_register(const struct radiant_ble_rscs_ops *o)
{
	if (o == NULL) {
		return -EINVAL;
	}
	ops = o;
	return 0;
}

uint16_t radiant_ble_rscs_features(void)
{
	return FEATURES;
}

uint8_t radiant_ble_rscs_location(void)
{
	return location;
}

int radiant_ble_rscs_restore(void)
{
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
	uint8_t loc;

	if (radiant_sensor_settings_get(KEY_LOCATION, &loc, sizeof(loc)) != (int)sizeof(loc) ||
	    loc > RADIANT_BLE_SC_LOC_MAX || (LOC_MASK & (1u << loc)) == 0u) {
		return -ENOENT;
	}
	location = loc;
	return 0;
#else
	return -ENOTSUP;
#endif
}

int radiant_ble_rscs_stored_total(uint32_t *total_dm)
{
#if defined(CONFIG_RADIANT_BLE_RSCS_PERSIST_TOTAL)
	uint8_t le[4];

	if (total_dm == NULL) {
		return -EINVAL;
	}
	if (radiant_sensor_settings_get(KEY_TOTAL, le, sizeof(le)) != (int)sizeof(le)) {
		return -ENOENT;
	}
	*total_dm = sys_get_le32(le);
	return 0;
#else
	ARG_UNUSED(total_dm);
	return -ENOTSUP;
#endif
}

struct notify_ctx {
	const uint8_t *buf;
	uint16_t len;
	bool probe_only;
	int sent;
	int err;
};

static void notify_one(struct bt_conn *conn, void *user_data)
{
	struct notify_ctx *ctx = user_data;
	struct bt_conn_info info;
	int err;

	if (bt_conn_get_info(conn, &info) != 0 || info.state != BT_CONN_STATE_CONNECTED ||
	    !bt_gatt_is_subscribed(conn, MEAS_ATTR, BT_GATT_CCC_NOTIFY)) {
		return;
	}
	if (ctx->probe_only) {
		ctx->sent++;
		return;
	}
	err = bt_gatt_notify(conn, MEAS_ATTR, ctx->buf, ctx->len);
	if (err == 0) {
		ctx->sent++;
	} else {
		ctx->err = err;
		LOG_DBG("RSCS notify: %d", err);
	}
}

bool radiant_ble_rscs_subscribed(void)
{
	struct notify_ctx ctx = { .probe_only = true };

	bt_conn_foreach(BT_CONN_TYPE_LE, notify_one, &ctx);
	return ctx.sent > 0;
}

int radiant_ble_rscs_notify(const struct radiant_ble_rscs_meas *m)
{
	uint8_t buf[RADIANT_BLE_RSCS_MEAS_MAX];
	struct notify_ctx ctx = { 0 };
	int len;

	if (m == NULL) {
		return -EINVAL;
	}
	len = radiant_ble_rscs_encode(m, FEATURES, buf, sizeof(buf));
	if (len < 0) {
		return len;
	}
#if defined(CONFIG_RADIANT_BLE_RSCS_PERSIST_TOTAL)
	if (m->total_present) {
		persist_total(m->total_dm, false);
	}
#endif
	ctx.buf = buf;
	ctx.len = (uint16_t)len;
	bt_conn_foreach(BT_CONN_TYPE_LE, notify_one, &ctx);
	return (ctx.sent > 0) ? 0 : ctx.err;
}
