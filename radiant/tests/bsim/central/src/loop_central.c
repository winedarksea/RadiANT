/* SPDX-License-Identifier: Apache-2.0 */
/*
 * loop_central.c - the stock-Zephyr central behind loop_central.h. See the
 * header for why it is a separate file: radiant_ble_central replaces it.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/printk.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gap.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/uuid.h>

#include "loop_bst.h"
#include "loop_central.h"

static struct bt_conn *conn;
static bt_addr_le_t peer_addr;

static K_SEM_DEFINE(sem_connected, 0, 1);
static K_SEM_DEFINE(sem_disconnected, 0, 1);
static K_SEM_DEFINE(sem_proc, 0, 1);

/* security_changed: a counter, so a waiter sees an event that happened after
 * it started even if another came first. */
static atomic_t sec_events;
static volatile enum bt_security_err sec_err;

/* The advertising data of the peer connected to last. */
static uint8_t last_ad[31];
static size_t last_ad_len;

K_MSGQ_DEFINE(value_q, sizeof(struct loop_value), 16, 4);

#define WAIT(sem, what)                                                                            \
	LOOP_CHECK(k_sem_take(&(sem), LOOP_CENTRAL_TIMEOUT) == 0, "timed out: %s", what)

/* ── Connection callbacks ───────────────────────────────────────────────── */

static void on_connected(struct bt_conn *c, uint8_t err)
{
	if (err != 0u) {
		TEST_FAIL("connection failed: 0x%02x", err);
		return;
	}
	if (conn == NULL) {
		/* bt_conn_le_create_auto() hands the object over only here. */
		conn = bt_conn_ref(c);
	}
	printk("central: connected to %s\n", bt_addr_le_str(bt_conn_get_dst(c)));
	k_sem_give(&sem_connected);
}

static void on_disconnected(struct bt_conn *c, uint8_t reason)
{
	if (c != conn) {
		return;
	}
	printk("central: disconnected (0x%02x)\n", reason);
	bt_conn_unref(conn);
	conn = NULL;
	k_sem_give(&sem_disconnected);
}

static void on_security_changed(struct bt_conn *c, bt_security_t level,
				enum bt_security_err err)
{
	ARG_UNUSED(c);
	printk("central: security level %d err %d\n", level, err);
	sec_err = err;
	atomic_inc(&sec_events);
}

BT_CONN_CB_DEFINE(loop_central_conn_cb) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
	.security_changed = on_security_changed,
};

void loop_central_init(void)
{
	int err = bt_enable(NULL);

	LOOP_CHECK(err == 0, "bt_enable %d", err);
}

/* ── Connecting ─────────────────────────────────────────────────────────── */

static void device_found(const bt_addr_le_t *addr, int8_t rssi, uint8_t type,
			 struct net_buf_simple *ad)
{
	int err;

	ARG_UNUSED(rssi);
	if (conn != NULL || type != BT_GAP_ADV_TYPE_ADV_IND) {
		return;
	}
	last_ad_len = MIN(ad->len, sizeof(last_ad));
	memcpy(last_ad, ad->data, last_ad_len);
	err = bt_le_scan_stop();
	LOOP_CHECK(err == 0, "bt_le_scan_stop %d", err);
	bt_addr_le_copy(&peer_addr, addr);
	err = bt_conn_le_create(addr, BT_CONN_LE_CREATE_CONN, BT_LE_CONN_PARAM_DEFAULT, &conn);
	LOOP_CHECK(err == 0, "bt_conn_le_create %d", err);
}

bt_addr_le_t loop_central_connect(void)
{
	int err;

	k_sem_reset(&sem_connected);
	err = bt_le_scan_start(BT_LE_SCAN_PASSIVE, device_found);
	LOOP_CHECK(err == 0, "bt_le_scan_start %d", err);
	WAIT(sem_connected, "connect");
	return peer_addr;
}

void loop_central_connect_auto(const bt_addr_le_t *peer)
{
	int err;

	LOOP_CHECK(conn == NULL, "already connected");
	k_sem_reset(&sem_connected);
	err = bt_le_filter_accept_list_add(peer);
	LOOP_CHECK(err == 0, "bt_le_filter_accept_list_add %d", err);
	err = bt_conn_le_create_auto(BT_CONN_LE_CREATE_CONN, BT_LE_CONN_PARAM_DEFAULT);
	LOOP_CHECK(err == 0, "bt_conn_le_create_auto %d", err);
	WAIT(sem_connected, "auto connect");
}

size_t loop_central_adv(uint8_t *buf, size_t cap)
{
	size_t n = MIN(cap, last_ad_len);

	memcpy(buf, last_ad, n);
	return n;
}

bool loop_central_is_connected(void)
{
	return conn != NULL;
}

void loop_central_wait_disconnected(void)
{
	int64_t deadline = k_uptime_get() + 10000;

	while (conn != NULL) {
		LOOP_CHECK(k_uptime_get() < deadline, "timed out: peer disconnect");
		k_sleep(K_MSEC(10));
	}
	loop_central_flush();
}

void loop_central_disconnect(void)
{
	int err;

	LOOP_CHECK(conn != NULL, "not connected");
	k_sem_reset(&sem_disconnected);
	err = bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	LOOP_CHECK(err == 0, "bt_conn_disconnect %d", err);
	WAIT(sem_disconnected, "disconnect");
	loop_central_flush();
}

/* ── Security ───────────────────────────────────────────────────────────── */

enum bt_security_err loop_central_secure(bt_security_t level)
{
	atomic_val_t start = atomic_get(&sec_events);
	int64_t deadline = k_uptime_get() + 10000;
	int err;

	LOOP_CHECK(conn != NULL, "not connected");
	if (bt_conn_get_security(conn) >= level) {
		return BT_SECURITY_ERR_SUCCESS;
	}
	err = bt_conn_set_security(conn, level);
	/* -EBUSY: a procedure the peripheral asked for is already running;
	 * its outcome is the answer. */
	LOOP_CHECK(err == 0 || err == -EBUSY, "bt_conn_set_security %d", err);
	while (atomic_get(&sec_events) == start) {
		LOOP_CHECK(k_uptime_get() < deadline, "timed out: security");
		k_sleep(K_MSEC(10));
	}
	return sec_err;
}

void loop_central_wait_security(bt_security_t level)
{
	int64_t deadline = k_uptime_get() + 10000;

	while (conn == NULL || bt_conn_get_security(conn) < level) {
		LOOP_CHECK(k_uptime_get() < deadline, "timed out: security level %d", level);
		k_sleep(K_MSEC(10));
	}
}

/* ── Discovery ──────────────────────────────────────────────────────────── */

static struct bt_gatt_discover_params disc;
static struct bt_uuid_16 disc_uuid;
static struct loop_svc *disc_svc;

static uint8_t discover_cb(struct bt_conn *c, const struct bt_gatt_attr *attr,
			   struct bt_gatt_discover_params *params)
{
	ARG_UNUSED(c);
	if (attr == NULL) {
		k_sem_give(&sem_proc);
		return BT_GATT_ITER_STOP;
	}
	if (params->type == BT_GATT_DISCOVER_PRIMARY) {
		const struct bt_gatt_service_val *sv = attr->user_data;

		disc_svc->start = attr->handle;
		disc_svc->end = sv->end_handle;
		k_sem_give(&sem_proc);
		return BT_GATT_ITER_STOP;
	}
	if (params->type == BT_GATT_DISCOVER_CHARACTERISTIC) {
		const struct bt_gatt_chrc *ch = attr->user_data;

		if (ch->uuid->type == BT_UUID_TYPE_16 && disc_svc->n_chrc < LOOP_CHRC_MAX) {
			struct loop_chrc *e = &disc_svc->chrc[disc_svc->n_chrc++];

			e->uuid16 = BT_UUID_16(ch->uuid)->val;
			e->value_handle = ch->value_handle;
			e->properties = ch->properties;
		} else if (ch->uuid->type == BT_UUID_TYPE_128 &&
			   disc_svc->n_chrc < LOOP_CHRC_MAX) {
			/* a vendor base: recorded by its 16-bit alias, the
			 * low half of bytes 12-15 (loop_central_discover_uuid) */
			struct loop_chrc *e = &disc_svc->chrc[disc_svc->n_chrc++];

			e->uuid16 = sys_get_le16(&BT_UUID_128(ch->uuid)->val[12]);
			e->value_handle = ch->value_handle;
			e->properties = ch->properties;
		}
	}
	return BT_GATT_ITER_CONTINUE;
}

static void discover(const struct bt_uuid *uuid, uint16_t uuid16, struct loop_svc *svc)
{
	int err;

	memset(svc, 0, sizeof(*svc));
	svc->uuid16 = uuid16;
	disc_svc = svc;

	memset(&disc, 0, sizeof(disc));
	disc.uuid = uuid;
	disc.func = discover_cb;
	disc.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
	disc.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	disc.type = BT_GATT_DISCOVER_PRIMARY;
	k_sem_reset(&sem_proc);
	err = bt_gatt_discover(conn, &disc);
	LOOP_CHECK(err == 0, "bt_gatt_discover %d", err);
	WAIT(sem_proc, "primary service discovery");
	LOOP_CHECK(svc->start != 0u, "service 0x%04x not found", uuid16);

	memset(&disc, 0, sizeof(disc));
	disc.func = discover_cb;
	disc.start_handle = svc->start + 1u;
	disc.end_handle = svc->end;
	disc.type = BT_GATT_DISCOVER_CHARACTERISTIC;
	k_sem_reset(&sem_proc);
	err = bt_gatt_discover(conn, &disc);
	LOOP_CHECK(err == 0, "bt_gatt_discover (chrc) %d", err);
	WAIT(sem_proc, "characteristic discovery");
	printk("central: service 0x%04x at 0x%04x..0x%04x, %u characteristics\n", uuid16,
	       svc->start, svc->end, svc->n_chrc);
}

void loop_central_discover(uint16_t uuid16, struct loop_svc *svc)
{
	disc_uuid = (struct bt_uuid_16)BT_UUID_INIT_16(uuid16);
	discover(&disc_uuid.uuid, uuid16, svc);
}

void loop_central_discover_uuid(const struct bt_uuid *uuid, uint16_t alias,
				struct loop_svc *svc)
{
	discover(uuid, alias, svc);
}

uint16_t loop_central_chrc(const struct loop_svc *svc, uint16_t uuid16)
{
	for (uint8_t i = 0u; i < svc->n_chrc; i++) {
		if (svc->chrc[i].uuid16 == uuid16) {
			return svc->chrc[i].value_handle;
		}
	}
	TEST_FAIL("characteristic 0x%04x not in service 0x%04x", uuid16, svc->uuid16);
	return 0u;
}

/* ── Subscriptions ──────────────────────────────────────────────────────── */

#define SUB_MAX 4
static struct bt_gatt_subscribe_params sub[SUB_MAX];
static struct bt_gatt_discover_params sub_disc[SUB_MAX];
static uint8_t sub_used;
static volatile uint8_t sub_err;

static uint8_t notify_cb(struct bt_conn *c, struct bt_gatt_subscribe_params *params,
			 const void *data, uint16_t length)
{
	struct loop_value v;

	ARG_UNUSED(c);
	if (data == NULL) {
		/* Unsubscribed (the link went). */
		params->value_handle = 0u;
		return BT_GATT_ITER_STOP;
	}
	memset(&v, 0, sizeof(v));
	v.handle = params->value_handle;
	v.len = MIN(length, (uint16_t)LOOP_VALUE_MAX);
	memcpy(v.data, data, v.len);
	if (k_msgq_put(&value_q, &v, K_NO_WAIT) != 0) {
		printk("central: value queue full, 0x%04x dropped\n", v.handle);
	}
	return BT_GATT_ITER_CONTINUE;
}

static void subscribe_cb(struct bt_conn *c, uint8_t err, struct bt_gatt_subscribe_params *params)
{
	ARG_UNUSED(c);
	ARG_UNUSED(params);
	sub_err = err;
	k_sem_give(&sem_proc);
}

uint8_t loop_central_subscribe(const struct loop_svc *svc, uint16_t value_handle,
			       uint16_t value)
{
	struct bt_gatt_subscribe_params *p;
	int err;

	LOOP_CHECK(sub_used < SUB_MAX, "too many subscriptions");
	p = &sub[sub_used];
	memset(p, 0, sizeof(*p));
	p->notify = notify_cb;
	p->subscribe = subscribe_cb;
	p->value_handle = value_handle;
	p->ccc_handle = BT_GATT_AUTO_DISCOVER_CCC_HANDLE;
	p->end_handle = svc->end;
	p->disc_params = &sub_disc[sub_used];
	p->value = value;
	k_sem_reset(&sem_proc);
	err = bt_gatt_subscribe(conn, p);
	LOOP_CHECK(err == 0, "bt_gatt_subscribe %d", err);
	WAIT(sem_proc, "CCC write");
	if (sub_err == 0u) {
		sub_used++;
	}
	return sub_err;
}

/* ── Write / read ───────────────────────────────────────────────────────── */

static struct bt_gatt_write_params wr;
static uint8_t wr_buf[32];
static volatile uint8_t wr_err;

static void write_cb(struct bt_conn *c, uint8_t err, struct bt_gatt_write_params *params)
{
	ARG_UNUSED(c);
	ARG_UNUSED(params);
	wr_err = err;
	k_sem_give(&sem_proc);
}

uint8_t loop_central_write(uint16_t handle, const void *data, uint16_t len)
{
	int err;

	LOOP_CHECK(len <= sizeof(wr_buf), "write too long");
	memcpy(wr_buf, data, len);
	memset(&wr, 0, sizeof(wr));
	wr.func = write_cb;
	wr.handle = handle;
	wr.data = wr_buf;
	wr.length = len;
	k_sem_reset(&sem_proc);
	err = bt_gatt_write(conn, &wr);
	LOOP_CHECK(err == 0, "bt_gatt_write %d", err);
	WAIT(sem_proc, "write response");
	return wr_err;
}

static struct bt_gatt_read_params rd;
static uint8_t *rd_buf;
static size_t rd_cap;
static size_t rd_len;
static volatile uint8_t rd_err;

static uint8_t read_cb(struct bt_conn *c, uint8_t err, struct bt_gatt_read_params *params,
		       const void *data, uint16_t length)
{
	ARG_UNUSED(c);
	ARG_UNUSED(params);
	if (err != 0u || data == NULL) {
		rd_err = err;
		k_sem_give(&sem_proc);
		return BT_GATT_ITER_STOP;
	}
	if (rd_len + length <= rd_cap) {
		memcpy(rd_buf + rd_len, data, length);
		rd_len += length;
	}
	return BT_GATT_ITER_CONTINUE;
}

size_t loop_central_read(uint16_t handle, uint8_t *buf, size_t cap)
{
	int err;

	rd_buf = buf;
	rd_cap = cap;
	rd_len = 0u;
	rd_err = 0u;
	memset(&rd, 0, sizeof(rd));
	rd.func = read_cb;
	rd.handle_count = 1u;
	rd.single.handle = handle;
	k_sem_reset(&sem_proc);
	err = bt_gatt_read(conn, &rd);
	LOOP_CHECK(err == 0, "bt_gatt_read %d", err);
	WAIT(sem_proc, "read response");
	LOOP_CHECK(rd_err == 0u, "read 0x%04x: ATT 0x%02x", handle, rd_err);
	return rd_len;
}

/* ── Values ─────────────────────────────────────────────────────────────── */

void loop_central_wait_value(uint16_t handle, struct loop_value *out, k_timeout_t timeout)
{
	k_timepoint_t end = sys_timepoint_calc(timeout);

	for (;;) {
		int rc = k_msgq_get(&value_q, out, sys_timepoint_timeout(end));

		LOOP_CHECK(rc == 0, "no value from handle 0x%04x", handle);
		if (out->handle == handle) {
			return;
		}
	}
}

bool loop_central_try_value(struct loop_value *out, k_timeout_t timeout)
{
	return k_msgq_get(&value_q, out, timeout) == 0;
}

void loop_central_flush(void)
{
	k_msgq_purge(&value_q);
}
