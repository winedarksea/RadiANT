/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provenance: clean-room. See act.h. Written against Zephyr's public
 * Bluetooth host API (zephyr/bluetooth).
 *
 * BLE candidates of Phase 0B, beside the RadiANT channel (MPSL gate):
 *   B1  remote = peripheral, component = central at a 7.5 ms interval with
 *       peripheral latency, so the remote may sleep; the press goes up as a
 *       notification on an encrypted link (Just Works, no bond).
 *   B3  remote = non-connectable advertiser for a short burst after a press;
 *       component scans continuously. The payload carries a 64-bit tag.
 * Component side also offers a connectable "phone" advertiser
 * (`act phone`) for the cross-radio and phone-path runs.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/hci.h>

#include "act.h"

/* 128-bit UUIDs of the spike service (not a registry allocation). */
#define ACT_SVC_UUID BT_UUID_128_ENCODE(0xcca40b00, 0xd02f, 0x4955, 0x9d18, 0x249d5c55801b)
#define ACT_CMD_UUID BT_UUID_128_ENCODE(0xcca40b01, 0xd02f, 0x4955, 0x9d18, 0x249d5c55801b)
#define ACT_REP_UUID BT_UUID_128_ENCODE(0xcca40b03, 0xd02f, 0x4955, 0x9d18, 0x249d5c55801b)
#define ACT_PH_UUID  BT_UUID_128_ENCODE(0xcca40b02, 0xd02f, 0x4955, 0x9d18, 0x249d5c55801b)
static const struct bt_uuid_128 svc_uuid = BT_UUID_INIT_128(ACT_SVC_UUID);
static __maybe_unused const struct bt_uuid_128 cmd_uuid = BT_UUID_INIT_128(ACT_CMD_UUID);
static __maybe_unused const struct bt_uuid_128 rep_uuid = BT_UUID_INIT_128(ACT_REP_UUID);
static __maybe_unused const struct bt_uuid_128 ph_uuid = BT_UUID_INIT_128(ACT_PH_UUID);

#define MFG_ID 0xFFFFu
static __maybe_unused const char remote_name[] = "act0b-r";
static __maybe_unused const char comp_name[] = "act0b-c";

static bool bt_ready;
static __maybe_unused uint16_t b1_latency = 29u;   /* peripheral latency, events */
static __maybe_unused uint16_t b1_interval = 6u;   /* 1.25 ms units */
static __maybe_unused atomic_t n_adv_rx, n_notify_rx, n_sec_fail;
static atomic_t n_conn, n_disc;

static int ensure_bt(void)
{
	int rc;

	if (bt_ready) {
		return 0;
	}
	rc = bt_enable(NULL);
	if (rc == 0 || rc == -EALREADY) {
		bt_ready = true;
		rc = 0;
	}
	return rc;
}

#if defined(CONFIG_ACT_ROLE_COMPONENT)
/* ══ Component ══════════════════════════════════════════════════════════ */

static enum act_link mode = LINK_ACK;
static struct bt_conn *remote_conn;
static struct bt_conn *phone_conn;
static bool scanning;
static struct bt_gatt_discover_params disc;
static struct bt_gatt_subscribe_params sub;
static bool phone_adv;
static uint16_t rep_handle;

static uint8_t on_notify(struct bt_conn *conn, struct bt_gatt_subscribe_params *p,
			 const void *data, uint16_t len)
{
	const uint8_t *d = data;
	struct bt_conn_info info;

	if (data == NULL) {
		p->value_handle = 0u;
		return BT_GATT_ITER_STOP;
	}
	atomic_inc(&n_notify_rx);
	if (len < 5u || d[0] != ACT_OP_BLE) {
		return BT_GATT_ITER_CONTINUE;
	}
	/* Authentication on BLE is the encrypted link. */
	if (bt_conn_get_info(conn, &info) != 0 || info.security.level < BT_SECURITY_L2) {
		stats_note("badtag");
		return BT_GATT_ITER_CONTINUE;
	}
	comp_execute(sys_get_le32(&d[1]), 2);
	return BT_GATT_ITER_CONTINUE;
}

static uint8_t disc_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
		       struct bt_gatt_discover_params *params)
{
	const struct bt_gatt_chrc *chrc;

	if (attr == NULL) {
		return BT_GATT_ITER_STOP;
	}
	chrc = attr->user_data;
	if (bt_uuid_cmp(chrc->uuid, &rep_uuid.uuid) == 0) {
		rep_handle = chrc->value_handle;
	} else if (bt_uuid_cmp(chrc->uuid, &cmd_uuid.uuid) == 0) {
		memset(&sub, 0, sizeof(sub));
		sub.notify = on_notify;
		sub.value_handle = chrc->value_handle;
		sub.ccc_handle = chrc->value_handle + 1u;
		sub.value = BT_GATT_CCC_NOTIFY;
		(void)bt_gatt_subscribe(conn, &sub);
	}
	return BT_GATT_ITER_CONTINUE;
}

static void start_discovery(struct bt_conn *conn)
{
	memset(&disc, 0, sizeof(disc));
	disc.uuid = NULL;
	disc.func = disc_cb;
	disc.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
	disc.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	disc.type = BT_GATT_DISCOVER_CHARACTERISTIC;
	(void)bt_gatt_discover(conn, &disc);
}

static bool find_name(struct bt_data *data, void *user)
{
	bool *hit = user;

	if ((data->type == BT_DATA_NAME_COMPLETE || data->type == BT_DATA_NAME_SHORTENED) &&
	    data->data_len == sizeof(remote_name) - 1u &&
	    memcmp(data->data, remote_name, data->data_len) == 0) {
		*hit = true;
		return false;
	}
	return true;
}

static bool find_mfg(struct bt_data *data, void *user)
{
	const uint8_t *d = data->data;

	ARG_UNUSED(user);
	if (data->type != BT_DATA_MANUFACTURER_DATA || data->data_len != 2u + 1u + 4u + 8u ||
	    sys_get_le16(d) != MFG_ID || d[2] != ACT_OP_ADV) {
		return true;
	}
	{
		uint8_t m[3 + 5];

		m[0] = ACT_DEV_TYPE;
		sys_put_le16(ACT_DEV_NUM, &m[1]);
		memcpy(&m[3], &d[2], 5u);
		if (act_tag_check(m, sizeof(m), &d[7], 8u) != 0) {
			stats_note("badtag");
		} else {
			comp_execute(sys_get_le32(&d[3]), 3);
		}
	}
	return false;
}

static void scan_cb(const bt_addr_le_t *addr, int8_t rssi, uint8_t type,
		    struct net_buf_simple *ad)
{
	ARG_UNUSED(rssi);
	if (mode == LINK_B3) {
		if (type == BT_GAP_ADV_TYPE_ADV_NONCONN_IND) {
			atomic_inc(&n_adv_rx);
			bt_data_parse(ad, find_mfg, NULL);
		}
		return;
	}
	if (mode == LINK_B1 && remote_conn == NULL &&
	    (type == BT_GAP_ADV_TYPE_ADV_IND || type == BT_GAP_ADV_TYPE_ADV_DIRECT_IND)) {
		bool hit = false;

		bt_data_parse(ad, find_name, &hit);
		if (hit) {
			struct bt_le_conn_param *cp =
				BT_LE_CONN_PARAM(b1_interval, b1_interval, b1_latency, 400);

			(void)bt_le_scan_stop();
			scanning = false;
			if (bt_conn_le_create(addr, BT_CONN_LE_CREATE_CONN, cp, &remote_conn) != 0) {
				remote_conn = NULL;
			}
		}
	}
}

static int scan_start(bool continuous)
{
	struct bt_le_scan_param sp = {
		.type = BT_LE_SCAN_TYPE_PASSIVE,
		.options = BT_LE_SCAN_OPT_NONE,
		.interval = continuous ? 0x0030 : 0x0060,
		.window = 0x0030,
	};
	int rc = bt_le_scan_start(&sp, scan_cb);

	scanning = (rc == 0);
	return rc;
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	struct bt_conn_info info;

	if (bt_conn_get_info(conn, &info) != 0) {
		return;
	}
	if (info.role == BT_CONN_ROLE_CENTRAL) {
		if (err != 0u) {
			bt_conn_unref(remote_conn);
			remote_conn = NULL;
			if (mode == LINK_B1) {
				(void)scan_start(false);
			}
			return;
		}
		atomic_inc(&n_conn);
		(void)bt_conn_set_security(conn, BT_SECURITY_L2);
	} else if (err == 0u) {
		phone_conn = bt_conn_ref(conn);
		phone_adv = false;
	}
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(reason);
	atomic_inc(&n_disc);
	if (conn == remote_conn) {
		bt_conn_unref(remote_conn);
		remote_conn = NULL;
		rep_handle = 0u;
		if (mode == LINK_B1) {
			(void)scan_start(false);
		}
	} else if (conn == phone_conn) {
		bt_conn_unref(phone_conn);
		phone_conn = NULL;
	}
}

static void security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err)
{
	if (conn != remote_conn) {
		return;
	}
	if (err != 0) {
		atomic_inc(&n_sec_fail);
		return;
	}
	if (level >= BT_SECURITY_L2) {
		start_discovery(conn);
	}
}

BT_CONN_CB_DEFINE(conn_cbs) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
};

/* The phone-path service on the component: a write lands, the component
 * answers by notification at once (round trip, `tools/act_phone.py`). */
static ssize_t ph_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			const void *buf, uint16_t len, uint16_t offset, uint8_t flags);

BT_GATT_SERVICE_DEFINE(ph_svc,
	BT_GATT_PRIMARY_SERVICE(&svc_uuid),
	BT_GATT_CHARACTERISTIC(&ph_uuid.uuid, BT_GATT_CHRC_WRITE_WITHOUT_RESP |
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_WRITE, NULL, ph_write, NULL),
	BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);

static ssize_t ph_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(offset);
	ARG_UNUSED(flags);
	(void)bt_gatt_notify(conn, &ph_svc.attrs[1], buf, len);
	return len;
}

static int phone_adv_start(void)
{
	const struct bt_data ad[] = {
		BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR),
		BT_DATA(BT_DATA_NAME_COMPLETE, comp_name, sizeof(comp_name) - 1u),
	};
	int rc = bt_le_adv_start(BT_LE_ADV_PARAM(BT_LE_ADV_OPT_CONN, 0x00A0, 0x00F0, NULL),
				 ad, ARRAY_SIZE(ad), NULL, 0);

	phone_adv = (rc == 0);
	return rc;
}

int ble_comp_report(uint8_t rep)
{
	if (remote_conn == NULL || rep_handle == 0u) {
		return -ENOTCONN;
	}
	return bt_gatt_write_without_response(remote_conn, rep_handle, &rep, 1u, false);
}

int ble_comp_start(enum act_link link)
{
	int rc = ensure_bt();

	if (rc != 0) {
		return rc;
	}
	mode = link;
	return scan_start(link == LINK_B3);
}

void ble_comp_stop(void)
{
	mode = LINK_ACK;
	if (scanning) {
		(void)bt_le_scan_stop();
		scanning = false;
	}
	if (remote_conn != NULL) {
		(void)bt_conn_disconnect(remote_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
}

void ble_status(const struct shell *sh)
{
	struct bt_conn_info info;

	shell_print(sh, "BLE ready=%d scanning=%d remote_conn=%d phone_conn=%d phone_adv=%d "
		    "conn=%ld disc=%ld secfail=%ld adv_rx=%ld notify_rx=%ld lat=%u int=%u rep_h=%u",
		    bt_ready, scanning, remote_conn != NULL, phone_conn != NULL, phone_adv,
		    atomic_get(&n_conn), atomic_get(&n_disc), atomic_get(&n_sec_fail),
		    atomic_get(&n_adv_rx), atomic_get(&n_notify_rx), b1_latency, b1_interval,
		    rep_handle);
	if (remote_conn != NULL && bt_conn_get_info(remote_conn, &info) == 0) {
		shell_print(sh, "BLE remote interval=%u us latency=%u sec=%d",
			    info.le.interval_us, info.le.latency, info.security.level);
	}
	if (phone_conn != NULL && bt_conn_get_info(phone_conn, &info) == 0) {
		shell_print(sh, "BLE phone interval=%u us latency=%u sec=%d",
			    info.le.interval_us, info.le.latency, info.security.level);
	}
}

static int cmd_phone(const struct shell *sh, size_t argc, char **argv)
{
	int rc = ensure_bt();

	if (rc == 0 && argc > 1 && strcmp(argv[1], "off") == 0) {
		(void)bt_le_adv_stop();
		phone_adv = false;
		if (phone_conn != NULL) {
			(void)bt_conn_disconnect(phone_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		}
	} else if (rc == 0 && argc > 2 && strcmp(argv[1], "int") == 0) {
		/* Ask the phone/PC for another interval (1.25 ms units, latency 0). */
		uint16_t u = (uint16_t)strtoul(argv[2], NULL, 0);

		rc = (phone_conn == NULL) ? -ENOTCONN :
		     bt_conn_le_param_update(phone_conn, BT_LE_CONN_PARAM(u, u, 0, 400));
	} else if (rc == 0) {
		rc = phone_adv_start();
	}
	shell_print(sh, "phone rc %d", rc);
	return rc;
}

static int cmd_b1(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 2) {
		b1_interval = (uint16_t)strtoul(argv[1], NULL, 0);
		b1_latency = (uint16_t)strtoul(argv[2], NULL, 0);
	}
	shell_print(sh, "b1 interval %u (1.25 ms) latency %u; applies at the next connection",
		    b1_interval, b1_latency);
	return 0;
}

SHELL_SUBCMD_ADD((act), phone, NULL, "[off | int <1.25ms units>]: phone/PC advertiser, or ask a new interval",
		 cmd_phone, 1, 2);
SHELL_SUBCMD_ADD((act), b1, NULL, "[interval latency]: B1 connection parameters", cmd_b1, 1,
		 2);

#else
/* ══ Remote ═════════════════════════════════════════════════════════════ */

static enum act_link mode = LINK_ACK;
static struct bt_conn *conn_c;
static bool notify_on;
static bool adv_on;
static atomic_t n_sent;
static uint16_t b3_interval = 0x20u;     /* 20 ms */
static uint32_t b3_burst_ms = 120u;

static void ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	notify_on = (value == BT_GATT_CCC_NOTIFY);
}

static ssize_t rep_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			 const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(offset);
	ARG_UNUSED(flags);
	if (len >= 1u) {
		remote_report_seen(((const uint8_t *)buf)[0]);
	}
	return len;
}

BT_GATT_SERVICE_DEFINE(cmd_svc,
	BT_GATT_PRIMARY_SERVICE(&svc_uuid),
	BT_GATT_CHARACTERISTIC(&cmd_uuid.uuid, BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE,
			       NULL, NULL, NULL),
	BT_GATT_CCC(ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),
	BT_GATT_CHARACTERISTIC(&rep_uuid.uuid, BT_GATT_CHRC_WRITE_WITHOUT_RESP,
			       BT_GATT_PERM_WRITE_ENCRYPT, NULL, rep_write, NULL),
);

static int conn_adv_start(void)
{
	const struct bt_data ad[] = {
		BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR),
		BT_DATA(BT_DATA_NAME_COMPLETE, remote_name, sizeof(remote_name) - 1u),
	};
	int rc = bt_le_adv_start(BT_LE_ADV_PARAM(BT_LE_ADV_OPT_CONN, 0x0020, 0x0030, NULL),
				 ad, ARRAY_SIZE(ad), NULL, 0);

	adv_on = (rc == 0);
	return rc;
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	adv_on = false;
	if (err == 0u) {
		conn_c = bt_conn_ref(conn);
		atomic_inc(&n_conn);
	}
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(reason);
	atomic_inc(&n_disc);
	if (conn == conn_c) {
		bt_conn_unref(conn_c);
		conn_c = NULL;
		notify_on = false;
	}
}

static void recycled(void)
{
	if (mode == LINK_B1 && conn_c == NULL && !adv_on) {
		(void)conn_adv_start();
	}
}

BT_CONN_CB_DEFINE(conn_cbs) = {
	.connected = connected,
	.disconnected = disconnected,
	.recycled = recycled,
};

static void adv_stop_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	(void)bt_le_adv_stop();
	adv_on = false;
}
static K_WORK_DELAYABLE_DEFINE(adv_stop_work, adv_stop_fn);

int ble_remote_start(enum act_link link)
{
	int rc = ensure_bt();

	if (rc != 0) {
		return rc;
	}
	mode = link;
	if (link == LINK_B1 && conn_c == NULL) {
		return conn_adv_start();
	}
	return 0;
}

void ble_remote_stop(void)
{
	mode = LINK_ACK;
	if (adv_on) {
		(void)bt_le_adv_stop();
		adv_on = false;
	}
	if (conn_c != NULL) {
		(void)bt_conn_disconnect(conn_c, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
}

int ble_remote_send(uint32_t c)
{
	if (mode == LINK_B1) {
		uint8_t d[5] = { ACT_OP_BLE };

		if (conn_c == NULL || !notify_on) {
			return -ENOTCONN;
		}
		sys_put_le32(c, &d[1]);
		atomic_inc(&n_sent);
		return bt_gatt_notify(conn_c, &cmd_svc.attrs[1], d, sizeof(d));
	}
	if (mode == LINK_B3) {
		static uint8_t mfg[2 + 1 + 4 + 8];
		struct bt_data ad[2] = {
			BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_NO_BREDR),
		};
		uint8_t m[3 + 5];
		int rc;

		k_work_cancel_delayable(&adv_stop_work);
		if (adv_on) {
			(void)bt_le_adv_stop();
		}
		sys_put_le16(MFG_ID, &mfg[0]);
		mfg[2] = ACT_OP_ADV;
		sys_put_le32(c, &mfg[3]);
		m[0] = ACT_DEV_TYPE;
		sys_put_le16(ACT_DEV_NUM, &m[1]);
		memcpy(&m[3], &mfg[2], 5u);
		if (act_tag(m, sizeof(m), &mfg[7], 8u) != 0) {
			return -EIO;
		}
		ad[1].type = BT_DATA_MANUFACTURER_DATA;
		ad[1].data_len = sizeof(mfg);
		ad[1].data = mfg;
		rc = bt_le_adv_start(BT_LE_ADV_PARAM(BT_LE_ADV_OPT_NONE, b3_interval, b3_interval,
						     NULL),
				     ad, ARRAY_SIZE(ad), NULL, 0);
		adv_on = (rc == 0);
		if (rc == 0) {
			atomic_inc(&n_sent);
			k_work_schedule(&adv_stop_work, K_MSEC(b3_burst_ms));
		}
		return rc;
	}
	return -EINVAL;
}

void ble_status(const struct shell *sh)
{
	struct bt_conn_info info;

	shell_print(sh, "BLE ready=%d conn=%d notify=%d adv=%d sent=%ld conns=%ld disc=%ld "
		    "b3_int=%u burst=%u",
		    bt_ready, conn_c != NULL, notify_on, adv_on, atomic_get(&n_sent),
		    atomic_get(&n_conn), atomic_get(&n_disc), b3_interval, b3_burst_ms);
	if (conn_c != NULL && bt_conn_get_info(conn_c, &info) == 0) {
		shell_print(sh, "BLE interval=%u us latency=%u sec=%d", info.le.interval_us,
			    info.le.latency, info.security.level);
	}
}

static int cmd_b3(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 2) {
		b3_interval = (uint16_t)strtoul(argv[1], NULL, 0);
		b3_burst_ms = strtoul(argv[2], NULL, 0);
	}
	shell_print(sh, "b3 interval %u (0.625 ms) burst %u ms", b3_interval, b3_burst_ms);
	return 0;
}
SHELL_SUBCMD_ADD((act), b3, NULL, "[interval burst_ms]: B3 advertising burst", cmd_b3, 1, 2);
#endif
