/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_wss.c - the GATT half of the Weight Scale Service
 * (CONFIG_RADIANT_BLE_WSS). The bytes come from the pure encoder in
 * radiant_ble_wss_encode.c; see <radiant/radiant_ble_wss.h> for the delivery
 * rules. Carried over from apps/scale/src/scale_ble.c, which delivered to one
 * connection.
 *
 *   - Weight Measurement: indicate only, CCC writable on an encrypted link.
 *   - Weight Scale Feature: read, encrypted (as the scale always had it).
 *
 * LOCKING. wss_lock guards the state below and is never held across a
 * Bluetooth host call that can block or call back (bt_gatt_indicate()), so
 * the host's RX thread, which runs indicate_done/destroy and the CCC and
 * connection callbacks, can always take it. Only the work item sends: the
 * API and every callback store state and submit retry_work.
 *
 * DELIVERY IS PER PEER. Each subscribed, encrypted link gets the held reading
 * once. A peer that confirmed it is remembered by its address (the identity
 * address for a bonded peer) until the next reading, so a reconnect does not
 * repeat it but a second or late collector still gets it.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include <zephyr/bluetooth/addr.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_ble_wss.h>

LOG_MODULE_DECLARE(radiant_ble_adv, CONFIG_RADIANT_BLE_LOG_LEVEL);

/* Transient bt_gatt_indicate() failures (no buffer, busy) are retried after
 * 100 ms, doubling to 1.6 s, at most this many times per link and reading
 * before that link is skipped until its subscription or security changes. */
#define RETRY_MIN_MS    100u
#define RETRY_MAX_MS    1600u
#define RETRY_MAX_TRIES 8u
/* After a link's CCC write, before the worker looks (see ccc_write()). */
#define CCC_WRITE_SETTLE_MS 20u

/* Peers remembered as having confirmed the current reading. Past this many
 * collectors per reading the oldest is forgotten (it could then be sent the
 * same reading again: a duplicate, never a loss). */
#define SEEN_MAX (CONFIG_BT_MAX_CONN + CONFIG_BT_MAX_PAIRED)

static K_MUTEX_DEFINE(wss_lock);
static atomic_t feature;

/* All under wss_lock. Generation 0 is "none". */
static struct radiant_ble_wss_meas held;
static bool have_reading;
static uint32_t held_at_ms;
static uint32_t generation;
static bt_addr_le_t seen[SEEN_MAX];
static uint8_t seen_count;
static uint8_t seen_next;
/* Per bt_conn_index(): the generation this link gave up on (a refused or
 * failed indication), and its transient-retry count for that generation. */
static uint32_t skip_gen[CONFIG_BT_MAX_CONN];
static uint32_t retry_gen[CONFIG_BT_MAX_CONN];
static uint8_t retries[CONFIG_BT_MAX_CONN];
static uint32_t retry_delay_ms;
static bool in_flight;
static uint32_t in_flight_generation;
static bt_addr_le_t in_flight_addr;
static struct bt_gatt_indicate_params ind_params;
/* Zephyr requires the data and params to stay valid until `destroy`. */
static uint8_t ind_buf[RADIANT_BLE_WSS_MEAS_MAX];

static void retry_fn(struct k_work *work);
static void forget_link(struct bt_conn *conn);
static K_WORK_DELAYABLE_DEFINE(retry_work, retry_fn);

static void kick(void)
{
	(void)k_work_reschedule(&retry_work, K_NO_WAIT);
}

static bool seen_has(const bt_addr_le_t *a)
{
	for (uint8_t i = 0u; i < seen_count; i++) {
		if (bt_addr_le_eq(&seen[i], a)) {
			return true;
		}
	}
	return false;
}

static void seen_add(const bt_addr_le_t *a)
{
	if (seen_has(a)) {
		return;
	}
	bt_addr_le_copy(&seen[seen_next], a);
	seen_next = (uint8_t)((seen_next + 1u) % SEEN_MAX);
	if (seen_count < SEEN_MAX) {
		seen_count++;
	}
}

static void forget_all_links(void)
{
	memset(skip_gen, 0, sizeof(skip_gen));
	memset(retries, 0, sizeof(retries));
}

static void ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	LOG_INF("WSS indications %s", (value & BT_GATT_CCC_INDICATE) ? "on" : "off");
	/* The aggregate value says nothing about which link changed: every
	 * link may try the held reading again. */
	k_mutex_lock(&wss_lock, K_FOREVER);
	forget_all_links();
	k_mutex_unlock(&wss_lock);
	kick();
}

/*
 * Every link's own CCC write. Zephyr calls ccc_changed() only when the
 * aggregate over all links changes, so a second peer subscribing while the
 * first stays subscribed would not wake delivery. Called before the host
 * stores the value: the worker looks a little later, by which time
 * bt_gatt_is_subscribed() sees it.
 */
static ssize_t ccc_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	if ((value & BT_GATT_CCC_INDICATE) != 0u) {
		forget_link(conn);
		(void)k_work_reschedule(&retry_work, K_MSEC(CCC_WRITE_SETTLE_MS));
	}
	return sizeof(value);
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
	BT_GATT_CCC_WITH_WRITE_CB(ccc_changed, ccc_write,
				  BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
	BT_GATT_CHARACTERISTIC(BT_UUID_GATT_WSF, BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ_ENCRYPT, read_feature, NULL, NULL),
);

/* The Weight Measurement value attribute. */
#define MEAS_ATTR (&radiant_wss_svc.attrs[2])

/* Under wss_lock: the first link still owed the held reading, returned
 * REFERENCED (the caller unrefs). */
struct pick_ctx {
	struct bt_conn *conn;
};

static void pick_one(struct bt_conn *conn, void *user_data)
{
	struct pick_ctx *ctx = user_data;
	struct bt_conn_info info;
	uint8_t i;

	if (ctx->conn != NULL) {
		return;
	}
	if (bt_conn_get_info(conn, &info) != 0 || info.state != BT_CONN_STATE_CONNECTED) {
		return;
	}
	i = bt_conn_index(conn);
	if (skip_gen[i] == generation || seen_has(bt_conn_get_dst(conn)) ||
	    bt_conn_get_security(conn) < BT_SECURITY_L2 ||
	    !bt_gatt_is_subscribed(conn, MEAS_ATTR, BT_GATT_CCC_INDICATE)) {
		return;
	}
	ctx->conn = bt_conn_ref(conn); /* NULL if it is going away: skipped */
}

static void indicate_done(struct bt_conn *conn, struct bt_gatt_indicate_params *params,
			  uint8_t err)
{
	ARG_UNUSED(params);
	k_mutex_lock(&wss_lock, K_FOREVER);
	if (err == 0u) {
		/* Remembered only while that reading is still the held one: an
		 * older one confirmed after a clear or a newer reading counts
		 * for nothing. */
		if (in_flight_generation == generation) {
			seen_add(&in_flight_addr);
		}
	} else {
		/* Refused or timed out: this link waits for its subscription or
		 * security to change. */
		skip_gen[bt_conn_index(conn)] = in_flight_generation;
		LOG_WRN("WSS indication failed: 0x%02x", err);
	}
	k_mutex_unlock(&wss_lock);
}

static void indicate_destroy(struct bt_gatt_indicate_params *params)
{
	ARG_UNUSED(params);
	k_mutex_lock(&wss_lock, K_FOREVER);
	in_flight = false;
	k_mutex_unlock(&wss_lock);
	/* Another link, or a newer reading, may be waiting. */
	kick();
}

static bool transient(int rc)
{
	return rc == -ENOMEM || rc == -EAGAIN || rc == -EBUSY || rc == -ENOBUFS;
}

static void retry_fn(struct k_work *work)
{
	struct pick_ctx ctx;
	uint32_t gen;
	uint8_t idx;
	int len;
	int rc;

	ARG_UNUSED(work);

	for (;;) {
		k_mutex_lock(&wss_lock, K_FOREVER);
		if (have_reading && !held.has_time && CONFIG_RADIANT_BLE_WSS_HOLD_S > 0 &&
		    (uint32_t)(k_uptime_get_32() - held_at_ms) >=
			    (uint32_t)CONFIG_RADIANT_BLE_WSS_HOLD_S * 1000u) {
			have_reading = false;
		}
		if (!have_reading || in_flight) {
			k_mutex_unlock(&wss_lock);
			return;
		}
		ctx.conn = NULL;
		bt_conn_foreach(BT_CONN_TYPE_LE, pick_one, &ctx);
		if (ctx.conn == NULL) {
			k_mutex_unlock(&wss_lock);
			return;
		}
		len = radiant_ble_wss_encode(&held, ind_buf, sizeof(ind_buf));
		if (len < 0) {
			k_mutex_unlock(&wss_lock);
			bt_conn_unref(ctx.conn);
			return;
		}
		ind_params = (struct bt_gatt_indicate_params){
			.attr = MEAS_ATTR,
			.func = indicate_done,
			.destroy = indicate_destroy,
			.data = ind_buf,
			.len = (uint16_t)len,
		};
		gen = generation;
		idx = bt_conn_index(ctx.conn);
		in_flight = true;
		in_flight_generation = gen;
		bt_addr_le_copy(&in_flight_addr, bt_conn_get_dst(ctx.conn));
		k_mutex_unlock(&wss_lock);

		/* Not under the lock: the host may block here, and its RX
		 * thread must still be able to run our callbacks. */
		rc = bt_gatt_indicate(ctx.conn, &ind_params);
		bt_conn_unref(ctx.conn);
		if (rc == 0) {
			k_mutex_lock(&wss_lock, K_FOREVER);
			retry_delay_ms = 0u;
			k_mutex_unlock(&wss_lock);
			return;
		}

		k_mutex_lock(&wss_lock, K_FOREVER);
		in_flight = false;
		if (retry_gen[idx] != gen) {
			retry_gen[idx] = gen;
			retries[idx] = 0u;
		}
		if (transient(rc) && retries[idx] < RETRY_MAX_TRIES) {
			/* No buffer, or busy: the same link again, later. */
			retries[idx]++;
			retry_delay_ms = (retry_delay_ms == 0u) ? RETRY_MIN_MS
				       : MIN(retry_delay_ms * 2u, RETRY_MAX_MS);
			rc = (int)retry_delay_ms;
			k_mutex_unlock(&wss_lock);
			(void)k_work_reschedule(&retry_work, K_MSEC(rc));
			return;
		}
		/* Refused for good, or out of retries: skip this link for this
		 * reading and try the next one. */
		skip_gen[idx] = gen;
		k_mutex_unlock(&wss_lock);
		LOG_WRN("WSS indicate: %d", rc);
	}
}

static void forget_link(struct bt_conn *conn)
{
	uint8_t i = bt_conn_index(conn);

	k_mutex_lock(&wss_lock, K_FOREVER);
	skip_gen[i] = 0u;
	retries[i] = 0u;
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
	kick();
}

BT_CONN_CB_DEFINE(radiant_wss_conn_cb) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
	.security_changed = on_security_changed,
};

/* Under wss_lock: a new reading (or none). Every peer is owed it afresh. */
static void next_generation(void)
{
	generation++;
	if (generation == 0u) {
		generation = 1u;
	}
	seen_count = 0u;
	seen_next = 0u;
	forget_all_links();
	retry_delay_ms = 0u;
}

void radiant_ble_wss_set_feature(uint32_t f)
{
	(void)atomic_set(&feature, (atomic_val_t)f);
}

int radiant_ble_wss_measurement(const struct radiant_ble_wss_meas *m)
{
	if (m == NULL ||
	    !radiant_ble_wss_meas_fits_feature(m, (uint32_t)atomic_get(&feature))) {
		return -EINVAL;
	}
	k_mutex_lock(&wss_lock, K_FOREVER);
	held = *m;
	have_reading = true;
	held_at_ms = k_uptime_get_32();
	next_generation();
	k_mutex_unlock(&wss_lock);
	/* Sent from the work item, never from the caller's thread. */
	kick();
	return 0;
}

void radiant_ble_wss_clear(void)
{
	k_mutex_lock(&wss_lock, K_FOREVER);
	have_reading = false;
	next_generation();
	k_mutex_unlock(&wss_lock);
}
