/* SPDX-License-Identifier: Apache-2.0 */
/* Experimental Bluetooth carriage for the device provenance objects.
 * Wire contract: docs/provenance-ble-carriage.md. */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <radiant/radiant_node_provenance.h>

#include "trainer_prov_ble.h"

LOG_MODULE_DECLARE(smart_trainer, CONFIG_SMART_TRAINER_LOG_LEVEL);

#define BLE_REQ_MAX    80u
#define BLE_HEADER     4u

/* Bluetooth little-endian UUID byte order. */
static struct bt_uuid_128 prov_svc_uuid = {
	.uuid = { .type = BT_UUID_TYPE_128 },
	.val = { 0x00, 0x00, 0x3d, 0x6b, 0x4a, 0x1e, 0x72, 0x9c,
		 0x8f, 0x4d, 0x5a, 0x6b, 0x10, 0x2e, 0x3c, 0x8f },
};
static struct bt_uuid_128 prov_req_uuid = {
	.uuid = { .type = BT_UUID_TYPE_128 },
	.val = { 0x01, 0x00, 0x3d, 0x6b, 0x4a, 0x1e, 0x72, 0x9c,
		 0x8f, 0x4d, 0x5a, 0x6b, 0x10, 0x2e, 0x3c, 0x8f },
};
static struct bt_uuid_128 prov_obj_uuid = {
	.uuid = { .type = BT_UUID_TYPE_128 },
	.val = { 0x02, 0x00, 0x3d, 0x6b, 0x4a, 0x1e, 0x72, 0x9c,
		 0x8f, 0x4d, 0x5a, 0x6b, 0x10, 0x2e, 0x3c, 0x8f },
};

struct request_rx {
	bool active;
	uint8_t op;
	uint8_t tid;
	uint8_t count;
	uint8_t chunk;
	uint8_t mask;
	uint32_t updated_ms;
	uint8_t bytes[BLE_REQ_MAX];
};

static struct k_spinlock req_lock;
static struct k_spinlock conn_lock;
static struct request_rx req_rx;
static struct bt_conn *prov_conn;
static atomic_t conn_generation;
static struct radiant_sec_prov_ble_object pending;
static bool pending_valid;
static uint16_t pending_offset;
static uint16_t pending_chunk;
static atomic_val_t pending_generation;

static size_t request_size(uint8_t op)
{
	switch (op) {
	case RADIANT_SEC_PROV_OP_GET_CERT:
	case RADIANT_SEC_PROV_OP_SESSION_CTL: return 5u;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
	/* Large-object carriage only (12.3.16, ADR 0030). */
	case RADIANT_SEC_PROV_OP_GET_SEGMENTS: return 5u;
#endif
	case RADIANT_SEC_PROV_OP_GET_STATEMENT: return 20u;
	case RADIANT_SEC_PROV_OP_OPEN_SESSION: return 80u;
	default: return 0u;
	}
}

static ssize_t write_request(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			     const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	const uint8_t *v = buf;
	uint8_t op, tid, index, count, expected_count;
	uint16_t mtu, max_chunk;
	size_t total, off, n, chunk;
	uint8_t full[BLE_REQ_MAX];
	bool complete = false;
	k_spinlock_key_t key;
	k_spinlock_key_t conn_key;
	int rc;

	ARG_UNUSED(attr);
	ARG_UNUSED(flags);
	conn_key = k_spin_lock(&conn_lock);
	if (prov_conn != conn) {
		k_spin_unlock(&conn_lock, conn_key);
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}
	k_spin_unlock(&conn_lock, conn_key);
	mtu = bt_gatt_get_mtu(conn);
	if (offset != 0u || len < BLE_HEADER || mtu <= BLE_HEADER + 3u || len > mtu - 3u) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}
	op = v[0];
	tid = v[1];
	index = v[2];
	count = v[3];
	total = request_size(op);
	max_chunk = mtu - BLE_HEADER - 3u;
	n = len - BLE_HEADER;
	if (total == 0u || tid > 0x0fu || n == 0u || n > total || n > max_chunk ||
	    count == 0u || count > 8u || index >= count) {
		return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
	}
	key = k_spin_lock(&req_lock);
	if (req_rx.active && (uint32_t)(k_uptime_get_32() - req_rx.updated_ms) > 10000u) {
		memset(&req_rx, 0, sizeof(req_rx));
	}
	if (!req_rx.active || req_rx.op != op || req_rx.tid != tid) {
		if (index != 0u) {
			k_spin_unlock(&req_lock, key);
			return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
		}
		memset(&req_rx, 0, sizeof(req_rx));
		req_rx.active = true;
		req_rx.op = op;
		req_rx.tid = tid;
		req_rx.count = count;
		req_rx.chunk = (uint8_t)n;
	} else if (req_rx.count != count || req_rx.chunk > max_chunk) {
		k_spin_unlock(&req_lock, key);
		return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
	}
	chunk = req_rx.chunk;
	expected_count = (uint8_t)((total + chunk - 1u) / chunk);
	off = (size_t)index * chunk;
	if (count != expected_count || off >= total ||
	    n != ((total - off < chunk) ? total - off : chunk)) {
		k_spin_unlock(&req_lock, key);
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}
	if ((req_rx.mask & (1u << index)) != 0u &&
	    memcmp(req_rx.bytes + off, v + BLE_HEADER, n) != 0) {
		memset(&req_rx, 0, sizeof(req_rx));
		k_spin_unlock(&req_lock, key);
		return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
	}
	memcpy(req_rx.bytes + off, v + BLE_HEADER, n);
	req_rx.mask |= (uint8_t)(1u << index);
	req_rx.updated_ms = k_uptime_get_32();
	if (req_rx.mask == (uint8_t)((1u << count) - 1u)) {
		memcpy(full, req_rx.bytes, total);
		memset(&req_rx, 0, sizeof(req_rx));
		complete = true;
	}
	k_spin_unlock(&req_lock, key);

	if (complete) {
		rc = radiant_node_provenance_ble_request(op, tid, full, total);
		memset(full, 0, sizeof(full));
		if (rc != RADIANT_SEC_OK) {
			LOG_WRN("BLE provenance request refused: op=%u rc=%d", op, rc);
			return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
		}
	}
	return len;
}

static void object_ccc(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	LOG_INF("BLE provenance notifications %s", value == BT_GATT_CCC_NOTIFY ?
		"on" : "off");
}

BT_GATT_SERVICE_DEFINE(trainer_prov_svc,
	BT_GATT_PRIMARY_SERVICE(&prov_svc_uuid.uuid),
	BT_GATT_CHARACTERISTIC(&prov_req_uuid.uuid, BT_GATT_CHRC_WRITE,
			       BT_GATT_PERM_WRITE, NULL, write_request, NULL),
	BT_GATT_CHARACTERISTIC(&prov_obj_uuid.uuid, BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(object_ccc, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);

#define PROV_OBJECT_ATTR (&trainer_prov_svc.attrs[4])

static void on_connected(struct bt_conn *conn, uint8_t err)
{
	k_spinlock_key_t key;
	k_spinlock_key_t req_key;
	struct bt_conn *old;

	if (err != 0u) {
		return;
	}
	key = k_spin_lock(&conn_lock);
	old = prov_conn;
	prov_conn = bt_conn_ref(conn);
	atomic_inc(&conn_generation);
	k_spin_unlock(&conn_lock, key);
	if (old != NULL) {
		bt_conn_unref(old);
	}
	req_key = k_spin_lock(&req_lock);
	memset(&req_rx, 0, sizeof(req_rx));
	k_spin_unlock(&req_lock, req_key);
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	k_spinlock_key_t key;
	k_spinlock_key_t req_key;
	bool was_current = false;
	struct bt_conn *old = NULL;

	ARG_UNUSED(reason);
	key = k_spin_lock(&conn_lock);
	if (prov_conn == conn) {
		old = prov_conn;
		prov_conn = NULL;
		atomic_inc(&conn_generation);
		was_current = true;
	}
	k_spin_unlock(&conn_lock, key);
	if (old != NULL) {
		bt_conn_unref(old);
	}
	if (was_current) {
		req_key = k_spin_lock(&req_lock);
		memset(&req_rx, 0, sizeof(req_rx));
		k_spin_unlock(&req_lock, req_key);
	}
}

BT_CONN_CB_DEFINE(trainer_prov_ble_conn_cb) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
};

/* One notification: true when a fragment went out and another may follow. */
static bool send_one(void)
{
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
	/* Static: keeps the 260 B kind-5 body off the system work queue's
	 * stack. Safe because send_one has one caller context, the node tick
	 * work item (node_tick_fn -> trainer_ble_tick -> trainer_prov_ble_tick).
	 */
	static uint8_t wire[RADIANT_SEC_PROV_BLE_OBJ_BYTES + BLE_HEADER];
#else
	uint8_t wire[RADIANT_SEC_PROV_BLE_OBJ_BYTES + BLE_HEADER];
#endif
	uint16_t max_chunk, n;
	struct bt_conn *conn;
	k_spinlock_key_t key;
	atomic_val_t generation;
	int rc;

	key = k_spin_lock(&conn_lock);
	conn = (prov_conn != NULL) ? bt_conn_ref(prov_conn) : NULL;
	generation = atomic_get(&conn_generation);
	k_spin_unlock(&conn_lock, key);
	if (conn == NULL) {
		return false;
	}
	if (!bt_gatt_is_subscribed(conn, PROV_OBJECT_ATTR, BT_GATT_CCC_NOTIFY)) {
		bt_conn_unref(conn);
		return false;
	}
	if (pending_valid && pending_generation != generation) {
		memset(&pending, 0, sizeof(pending));
		pending_valid = false;
		pending_offset = 0u;
	}
	if (!pending_valid) {
		pending_valid = radiant_node_provenance_ble_object_take(&pending);
		pending_offset = 0u;
		if (pending_valid) {
			pending_chunk = (uint16_t)(bt_gatt_get_mtu(conn) - 7u);
			pending_generation = generation;
		}
	}
	if (!pending_valid) {
		bt_conn_unref(conn);
		return false;
	}
	max_chunk = pending_chunk;
	n = (uint16_t)(pending.len - pending_offset);
	if (n > max_chunk) {
		n = max_chunk;
	}
	wire[0] = pending.kind;
	wire[1] = pending.transfer_id;
	wire[2] = (uint8_t)(pending_offset / max_chunk);
	wire[3] = (uint8_t)((pending.len + max_chunk - 1u) / max_chunk);
	memcpy(wire + BLE_HEADER, pending.bytes + pending_offset, n);
	rc = bt_gatt_notify(conn, PROV_OBJECT_ATTR, wire, BLE_HEADER + n);
	bt_conn_unref(conn);
	if (generation != atomic_get(&conn_generation)) {
		return false;
	}
	if (rc == 0) {
		pending_offset = (uint16_t)(pending_offset + n);
		if (pending_offset >= pending.len) {
			memset(&pending, 0, sizeof(pending));
			pending_valid = false;
			pending_offset = 0u;
			pending_chunk = 0u;
		}
		return true;
	}
	if (rc != -ENOMEM && rc != -EAGAIN) {
		LOG_WRN("BLE provenance notify failed: %d", rc);
	}
	return false;
}

/* Called from the node tick on the system work queue, where an ATT buffer
 * allocation never blocks: -ENOMEM ends the burst and the next tick resumes.
 * Without the burst the 250 ms node tick, not the link, would set the object
 * transfer time (one fragment per tick). */
#define PROV_BLE_BURST 16u

void trainer_prov_ble_tick(void)
{
	for (uint8_t i = 0u; i < PROV_BLE_BURST && send_one(); i++) {
	}
}
