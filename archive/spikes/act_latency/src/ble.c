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
 *   bw  B1's roles with a bond, and the remote writes the Control Point
 *       (write request; the response is its acknowledgement). The component
 *       has three standby modes (`act bsb`): a longer interval, subrating, or
 *       the remote drops the link (`act drop`) and reconnects on a press.
 *   The forward hop (`act fwd ble`) uses the same roles once more: the primary
 *       is a lever to its member, which runs `act want p` and `act link bw`.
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

#define ACT_CP_UUID  BT_UUID_128_ENCODE(0xcca40b04, 0xd02f, 0x4955, 0x9d18, 0x249d5c55801b)
static __maybe_unused const struct bt_uuid_128 cp_uuid = BT_UUID_INIT_128(ACT_CP_UUID);

#define MFG_ID 0xFFFFu
static __maybe_unused const char remote_name[] = "act0b-r";
static __maybe_unused const char prim_name[] = "act0b-p";   /* same length as remote_name */
static __maybe_unused const char comp_name[] = "act0b-c";

static bool bt_ready;
static __maybe_unused uint16_t b1_latency = 29u;   /* peripheral latency, events */
static __maybe_unused uint16_t b1_interval = 6u;   /* 1.25 ms units */
static __maybe_unused uint16_t b1_timeout = 400u;  /* 10 ms units */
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
static const char *want_name = remote_name;

/* The forward hop: this primary as a peripheral of its member. */
static struct bt_conn *fwd_conn;
static bool fwd_adv, fwd_want, fwd_writing;
static uint16_t fwd_handle;          /* kept across connections */
static bool fwd_secured;
static uint8_t fwd_buf[5];
static struct bt_gatt_write_params fwd_wr;
static struct bt_gatt_discover_params fwd_dp;

static int fwd_adv_start(void)
{
	const struct bt_data ad[] = {
		BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR),
		BT_DATA(BT_DATA_NAME_COMPLETE, prim_name, sizeof(prim_name) - 1u),
	};
	int rc = bt_le_adv_start(BT_LE_ADV_PARAM(BT_LE_ADV_OPT_CONN, 0x0020, 0x0020, NULL),
				 ad, ARRAY_SIZE(ad), NULL, 0);

	fwd_adv = (rc == 0);
	return rc;
}

int ble_fwd_start(void)
{
	int rc = ensure_bt();

	fwd_want = true;
	return (rc == 0 && fwd_conn == NULL && !fwd_adv) ? fwd_adv_start() : rc;
}

void ble_fwd_drop(void)
{
	fwd_want = false;
	if (fwd_adv) {
		(void)bt_le_adv_stop();
		fwd_adv = false;
	}
	if (fwd_conn != NULL) {
		(void)bt_conn_disconnect(fwd_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
}

static void fwd_written(struct bt_conn *conn, uint8_t err, struct bt_gatt_write_params *params)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	fwd_writing = false;
	fwd_ble_done(err);
}

int ble_fwd_send(uint32_t c)
{
	int rc;

	if (fwd_conn == NULL || !fwd_secured || fwd_handle == 0u || fwd_writing) {
		return -EBUSY;
	}
	fwd_buf[0] = ACT_OP_BLE;
	sys_put_le32(c, &fwd_buf[1]);
	fwd_wr.func = fwd_written;
	fwd_wr.handle = fwd_handle;
	fwd_wr.offset = 0u;
	fwd_wr.data = fwd_buf;
	fwd_wr.length = sizeof(fwd_buf);
	fwd_writing = true;
	rc = bt_gatt_write(fwd_conn, &fwd_wr);
	if (rc != 0) {
		fwd_writing = false;
	}
	return rc;
}

static uint8_t fwd_disc(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			struct bt_gatt_discover_params *params)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	if (attr != NULL) {
		fwd_handle = ((const struct bt_gatt_chrc *)attr->user_data)->value_handle;
	}
	return BT_GATT_ITER_STOP;
}

static void fwd_secure(struct bt_conn *conn)
{
	fwd_secured = true;
	if (fwd_handle != 0u) {
		return;
	}
	memset(&fwd_dp, 0, sizeof(fwd_dp));
	fwd_dp.uuid = &cp_uuid.uuid;
	fwd_dp.func = fwd_disc;
	fwd_dp.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
	fwd_dp.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	fwd_dp.type = BT_GATT_DISCOVER_CHARACTERISTIC;
	(void)bt_gatt_discover(conn, &fwd_dp);
}

/* bw: the bonded remote, reconnected through the accept list. */
static bt_addr_le_t peer;
static bool peer_known;
static uint16_t scan_int = 0x0060, scan_win = 0x0030;   /* 0.625 ms units */
/* bw standby */
enum bsb_mode { BSB_OFF, BSB_PARAM, BSB_SUBRATE };
static enum bsb_mode bsb;
static uint32_t bsb_idle_ms;
static uint16_t bsb_a, bsb_lat, bsb_cont;
static atomic_t bsb_slow;
static uint32_t n_slow, n_fast, n_bsb_err;
static uint16_t cur_factor = 1u;
static uint32_t rate_us;
static int bsb_rc;

static void bsb_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(bsb_work, bsb_fn);
static bool bsb_busy, bsb_cur, bsb_asked;
static void apply_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(apply_work, apply_fn);
static void fast_fn(struct k_work *w);
static K_WORK_DEFINE(fast_work, fast_fn);

static int bsb_set(bool slow)
{
	int rc = -ENOTCONN;

	if (remote_conn == NULL) {
		return rc;
	}
	if (bsb == BSB_PARAM) {
		rc = bt_conn_le_param_update(remote_conn, slow ?
			BT_LE_CONN_PARAM(bsb_a, bsb_a, bsb_lat, b1_timeout) :
			BT_LE_CONN_PARAM(b1_interval, b1_interval, b1_latency, b1_timeout));
	} else if (bsb == BSB_SUBRATE) {
		struct bt_conn_le_subrate_param sp = {
			.subrate_min = slow ? bsb_a : 1u,
			.subrate_max = slow ? bsb_a : 1u,
			.max_latency = slow ? bsb_lat : b1_latency,
			.continuation_number = slow ? bsb_cont : 0u,
			.supervision_timeout = b1_timeout,
		};

		rc = bt_conn_le_subrate_request(remote_conn, &sp);
	}
	if (rc != 0) {
		n_bsb_err++;
		bsb_rc = rc;
	} else if (slow) {
		n_slow++;
	} else {
		n_fast++;
	}
	return rc;
}

/* One procedure at a time: the controller refuses a second one, and a lever
 * asleep behind its latency answers the first only when it next listens. So
 * the wish is kept, and compared again when each procedure ends. */
static void apply_fn(struct k_work *w)
{
	bool want = atomic_get(&bsb_slow) != 0;

	ARG_UNUSED(w);
	if (mode != LINK_BW || bsb == BSB_OFF || remote_conn == NULL || bsb_busy ||
	    bsb_cur == want) {
		return;
	}
	if (bsb_set(want) == 0) {
		bsb_busy = true;
		bsb_asked = want;
	} else {
		k_work_reschedule(&apply_work, K_MSEC(100));
	}
}

static void bsb_ended(bool ok)
{
	if (bsb_busy) {
		bsb_busy = false;
		if (ok) {
			bsb_cur = bsb_asked;
		}
		k_work_reschedule(&apply_work, ok ? K_NO_WAIT : K_MSEC(100));
	}
}

static void bsb_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	if (mode == LINK_BW && bsb != BSB_OFF) {
		atomic_set(&bsb_slow, 1);
		k_work_reschedule(&apply_work, K_NO_WAIT);
	}
}

static void fast_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	if (bsb != BSB_OFF) {
		atomic_set(&bsb_slow, 0);
		k_work_reschedule(&apply_work, K_NO_WAIT);
		k_work_reschedule(&bsb_work, K_MSEC(bsb_idle_ms));
	}
}

bool ble_comp_slow(void)
{
	return mode == LINK_BW && (bsb_cur || remote_conn == NULL);
}

void ble_comp_input(void)
{
	if (mode == LINK_BW && bsb != BSB_OFF) {
		k_work_submit(&fast_work);
	}
}

/* Waits for the bonded remote: the controller connects on the first
 * advertisement it hears, without a round trip through the host. */
static int auto_start(void)
{
	struct bt_conn_le_create_param cp = {
		.options = BT_CONN_LE_OPT_NONE,
		.interval = scan_int,
		.window = scan_win,
	};
	int rc = bt_conn_le_create_auto(&cp, BT_LE_CONN_PARAM(b1_interval, b1_interval, b1_latency,
							       b1_timeout));

	scanning = (rc == 0);
	return rc;
}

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
	    memcmp(data->data, want_name, data->data_len) == 0) {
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
	if ((mode == LINK_B1 || mode == LINK_BW) && remote_conn == NULL &&
	    (type == BT_GAP_ADV_TYPE_ADV_IND || type == BT_GAP_ADV_TYPE_ADV_DIRECT_IND)) {
		bool hit = false;

		bt_data_parse(ad, find_name, &hit);
		if (hit) {
			struct bt_le_conn_param *cp =
				BT_LE_CONN_PARAM(b1_interval, b1_interval, b1_latency, b1_timeout);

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
			if (remote_conn != NULL) {
				bt_conn_unref(remote_conn);
				remote_conn = NULL;
			}
			if (mode == LINK_B1 || (mode == LINK_BW && !peer_known)) {
				(void)scan_start(false);
			}
			return;
		}
		scanning = false;
		if (remote_conn == NULL) {
			remote_conn = bt_conn_ref(conn);   /* from auto_start() */
		}
		atomic_set(&bsb_slow, 0);
		bsb_busy = bsb_cur = false;
		cur_factor = 1u;
		rate_us = 0u;
		atomic_inc(&n_conn);
		(void)bt_conn_set_security(conn, BT_SECURITY_L2);
	} else if (fwd_adv) {
		fwd_adv = false;
		if (err == 0u) {
			fwd_conn = bt_conn_ref(conn);
		}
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
		if (mode == LINK_B1 || (mode == LINK_BW && !peer_known)) {
			(void)scan_start(false);
		}
	} else if (conn == fwd_conn) {
		bt_conn_unref(fwd_conn);
		fwd_conn = NULL;
		fwd_secured = false;
	} else if (conn == phone_conn) {
		bt_conn_unref(phone_conn);
		phone_conn = NULL;
	}
}

static void security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err)
{
	if (conn == fwd_conn && err == 0 && level >= BT_SECURITY_L2) {
		fwd_secure(conn);
		return;
	}
	if (conn != remote_conn) {
		return;
	}
	if (err != 0) {
		atomic_inc(&n_sec_fail);
		return;
	}
	if (mode == LINK_BW) {
		if (level >= BT_SECURITY_L2 && !peer_known) {
			bt_addr_le_copy(&peer, bt_conn_get_dst(conn));
			peer_known = bt_le_filter_accept_list_add(&peer) == 0;
		}
		ble_comp_input();   /* starts the standby clock */
		return;
	}
	if (level >= BT_SECURITY_L2) {
		start_discovery(conn);
	}
}

/* The old connection object is free again. */
static void recycled(void)
{
	if (mode == LINK_BW && peer_known && remote_conn == NULL && !scanning) {
		(void)auto_start();
	}
	if (fwd_want && fwd_conn == NULL && !fwd_adv) {
		(void)fwd_adv_start();
	}
}

static void subrate_changed(struct bt_conn *conn, const struct bt_conn_le_subrate_changed *p)
{
	if (conn == remote_conn) {
		if (p->status == 0u) {
			cur_factor = p->factor;
		}
		bsb_ended(p->status == 0u);
	}
}

static void param_updated(struct bt_conn *conn, uint16_t interval, uint16_t latency,
			  uint16_t timeout)
{
	ARG_UNUSED(interval);
	ARG_UNUSED(latency);
	ARG_UNUSED(timeout);
	if (conn == remote_conn && bsb == BSB_PARAM) {
		bsb_ended(true);
	}
}

static void conn_rate_changed(struct bt_conn *conn, uint8_t status,
			      const struct bt_conn_le_conn_rate_changed *p)
{
	if (conn != remote_conn) {
		return;
	}
	if (status != 0u) {
		n_bsb_err++;
		bsb_rc = status;
	} else {
		rate_us = p->interval_us;
		cur_factor = p->subrate_factor;
	}
}

BT_CONN_CB_DEFINE(conn_cbs) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
	.recycled = recycled,
	.subrate_changed = subrate_changed,
	.le_param_updated = param_updated,
	.conn_rate_changed = conn_rate_changed,
};

/* The phone-path service on the component: a write lands, the component
 * answers by notification at once (round trip, `tools/act_phone.py`). */
static ssize_t ph_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			const void *buf, uint16_t len, uint16_t offset, uint8_t flags);

/* The Control Point of the bw link. */
static ssize_t cp_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	const uint8_t *d = buf;

	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(offset);
	ARG_UNUSED(flags);
	if (len < 5u || d[0] != ACT_OP_BLE) {
		return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
	}
	atomic_inc(&n_notify_rx);
	comp_execute_dir(sys_get_le32(&d[1]), 2, act_dir_of(sys_get_le32(&d[1])));
	return len;
}

BT_GATT_SERVICE_DEFINE(ph_svc,
	BT_GATT_PRIMARY_SERVICE(&svc_uuid),
	BT_GATT_CHARACTERISTIC(&ph_uuid.uuid, BT_GATT_CHRC_WRITE_WITHOUT_RESP |
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_WRITE, NULL, ph_write, NULL),
	BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
	BT_GATT_CHARACTERISTIC(&cp_uuid.uuid, BT_GATT_CHRC_WRITE,
			       BT_GATT_PERM_WRITE_ENCRYPT, NULL, cp_write, NULL),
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
	if (link == LINK_BW) {
		if (peer_known) {            /* the member of a primary keeps its bond */
			(void)bt_unpair(BT_ID_DEFAULT, &peer);
		}
		(void)bt_le_filter_accept_list_clear();
		peer_known = false;
	}
	mode = link;
	return scan_start(link == LINK_B3);
}

void ble_comp_stop(void)
{
	mode = LINK_ACK;
	k_work_cancel_delayable(&bsb_work);
	(void)bt_conn_create_auto_stop();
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
	shell_print(sh, "BSB mode=%d idle=%u slow=%ld n_slow=%u n_fast=%u err=%u rc=%d factor=%u "
		    "rate_us=%u known=%d scan=%u/%u",
		    bsb, bsb_idle_ms, atomic_get(&bsb_slow), n_slow, n_fast, n_bsb_err, bsb_rc,
		    cur_factor, rate_us, peer_known, scan_int, scan_win);
	if (fwd_conn != NULL && bt_conn_get_info(fwd_conn, &info) == 0) {
		shell_print(sh, "FWDBLE interval=%u us latency=%u sec=%d handle=%u",
			    info.le.interval_us, info.le.latency, info.security.level, fwd_handle);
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
	if (argc > 3) {
		b1_timeout = (uint16_t)strtoul(argv[3], NULL, 0);
	}
	shell_print(sh, "b1 interval %u (1.25 ms) latency %u timeout %u; applies at the next "
		    "connection",
		    b1_interval, b1_latency, b1_timeout);
	return 0;
}

/* act bsb off | param <interval> <latency> <idle_ms> | sub <factor> <latency> <cont> <idle_ms> */
static int cmd_bsb(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		k_work_cancel_delayable(&bsb_work);
		atomic_set(&bsb_slow, 0);
		bsb = BSB_OFF;   /* the live link keeps its rate: choose before `link` */
		n_slow = n_fast = n_bsb_err = 0u;
		bsb_rc = 0;
		if (strcmp(argv[1], "param") == 0 && argc > 4) {
			bsb = BSB_PARAM;
		} else if (strcmp(argv[1], "sub") == 0 && argc > 5) {
			bsb = BSB_SUBRATE;
			bsb_cont = (uint16_t)strtoul(argv[4], NULL, 0);
		}
		if (bsb != BSB_OFF) {
			bsb_a = (uint16_t)strtoul(argv[2], NULL, 0);
			bsb_lat = (uint16_t)strtoul(argv[3], NULL, 0);
			bsb_idle_ms = strtoul(argv[argc - 1], NULL, 0);
			k_work_reschedule(&bsb_work, K_MSEC(bsb_idle_ms));
		}
	}
	shell_print(sh, "bsb %d a=%u lat=%u idle=%u", bsb, bsb_a, bsb_lat, bsb_idle_ms);
	return 0;
}

static int cmd_want(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		want_name = (argv[1][0] == 'p') ? prim_name : remote_name;
	}
	shell_print(sh, "waits for %s", want_name);
	return 0;
}
SHELL_SUBCMD_ADD((act), want, NULL, "[p|r]: bond with a primary (as its member) or a lever",
		 cmd_want, 1, 1);

static int cmd_scan(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 2) {
		scan_int = (uint16_t)strtoul(argv[1], NULL, 0);
		scan_win = (uint16_t)strtoul(argv[2], NULL, 0);
	}
	shell_print(sh, "scan %u/%u (0.625 ms); from the next wait on", scan_int, scan_win);
	return 0;
}

/* act rate <us> <latency>: Bluetooth 6.2 shorter interval on the live link. */
static int cmd_rate(const struct shell *sh, size_t argc, char **argv)
{
	uint16_t min_us = 0u;
	int rc = bt_conn_le_read_min_conn_interval(&min_us);

	if (argc > 2 && remote_conn != NULL) {
		uint16_t u = (uint16_t)(strtoul(argv[1], NULL, 0) / 125u);
		const struct bt_conn_le_phy_param phy = {
			.options = BT_CONN_LE_PHY_OPT_NONE,
			.pref_tx_phy = BT_GAP_LE_PHY_2M,
			.pref_rx_phy = BT_GAP_LE_PHY_2M,
		};
		const struct bt_conn_le_frame_space_update_param fs = {
			.phys = BT_HCI_LE_FRAME_SPACE_UPDATE_PHY_2M_MASK,
			.spacing_types = BT_CONN_LE_FRAME_SPACE_TYPES_MASK_ACL_IFS,
			.frame_space_min = 0,
			.frame_space_max = 150,
		};
		const struct bt_conn_le_conn_rate_param rp = {
			.interval_min_125us = u,
			.interval_max_125us = u,
			.subrate_min = 1,
			.subrate_max = 1,
			.max_latency = (uint16_t)strtoul(argv[2], NULL, 0),
			.continuation_number = 0,
			.supervision_timeout_10ms = b1_timeout,
			.min_ce_len_125us = BT_HCI_LE_SCI_CE_LEN_MIN_125US,
			.max_ce_len_125us = BT_HCI_LE_SCI_CE_LEN_MAX_125US,
		};

		shell_print(sh, "phy %d", bt_conn_le_phy_update(remote_conn, &phy));
		k_sleep(K_MSEC(4000));
		shell_print(sh, "fsu %d", bt_conn_le_frame_space_update(remote_conn, &fs));
		k_sleep(K_MSEC(4000));
		rc = bt_conn_le_conn_rate_request(remote_conn, &rp);
		k_sleep(K_MSEC(5000));
	}
	shell_print(sh, "rate rc %d min %u us now %u us", rc, min_us, rate_us);
	return 0;
}
SHELL_SUBCMD_ADD((act), bsb, NULL,
		 "off | param <int> <lat> <idle_ms> | sub <factor> <lat> <cont> <idle_ms>", cmd_bsb,
		 1, 5);
SHELL_SUBCMD_ADD((act), scan, NULL, "[interval window]: wait for a bonded remote", cmd_scan, 1,
		 2);
SHELL_SUBCMD_ADD((act), rate, NULL, "[us latency]: shorter connection interval", cmd_rate, 1, 2);

SHELL_SUBCMD_ADD((act), phone, NULL, "[off | int <1.25ms units>]: phone/PC advertiser, or ask a new interval",
		 cmd_phone, 1, 2);
SHELL_SUBCMD_ADD((act), b1, NULL, "[interval latency [timeout]]: B1/bw connection parameters",
		 cmd_b1, 1, 3);

#else
/* ══ Remote ═════════════════════════════════════════════════════════════ */

static enum act_link mode = LINK_ACK;
static struct bt_conn *conn_c;
static bool notify_on;
static bool adv_on;
static atomic_t n_sent;
static uint16_t b3_interval = 0x20u;     /* 20 ms */
static uint32_t b3_burst_ms = 120u;

/* bw */
static uint16_t cp_handle;       /* kept across connections, as a bond allows */
static bool secured, pending, writing, directed;
static uint32_t pending_ctr, drop_ms, n_reconn;
static bt_addr_le_t peer;
static bool peer_known;
static uint64_t t_press, t_conn, t_sec;
static uint64_t conn_sum, sec_sum;
static uint8_t bw_buf[5];
static struct bt_gatt_write_params wr;
static struct bt_gatt_discover_params dp;
static void drop_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(drop_work, drop_fn);
static void bw_flush(void);

static void bw_written(struct bt_conn *conn, uint8_t err, struct bt_gatt_write_params *params)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	writing = false;
	remote_bw_done(err);
	bw_flush();                       /* a press made during this write */
	if (drop_ms != 0u) {
		k_work_reschedule(&drop_work, K_MSEC(drop_ms));
	}
}

static int bw_write(uint32_t c)
{
	int rc;

	if (writing) {
		return -EBUSY;
	}
	bw_buf[0] = ACT_OP_BLE;
	sys_put_le32(c, &bw_buf[1]);
	wr.func = bw_written;
	wr.handle = cp_handle;
	wr.offset = 0u;
	wr.data = bw_buf;
	wr.length = sizeof(bw_buf);
	writing = true;
	rc = bt_gatt_write(conn_c, &wr);
	if (rc != 0) {
		writing = false;
	} else {
		atomic_inc(&n_sent);
	}
	return rc;
}

static void bw_flush(void)
{
	if (pending && !writing && secured && cp_handle != 0u) {
		pending = false;
		if (bw_write(pending_ctr) != 0) {
			remote_bw_done(-EIO);
		}
	}
}

static uint8_t bw_disc(struct bt_conn *conn, const struct bt_gatt_attr *attr,
		       struct bt_gatt_discover_params *params)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	if (attr == NULL) {
		return BT_GATT_ITER_STOP;
	}
	cp_handle = ((const struct bt_gatt_chrc *)attr->user_data)->value_handle;
	if (drop_ms != 0u) {
		k_work_reschedule(&drop_work, K_MSEC(drop_ms));
	}
	return BT_GATT_ITER_STOP;
}

static void security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err)
{
	if (conn != conn_c || err != 0 || level < BT_SECURITY_L2 || mode != LINK_BW) {
		return;
	}
	secured = true;
	bt_addr_le_copy(&peer, bt_conn_get_dst(conn));
	peer_known = true;
	if (pending) {
		t_sec = act_now_us();
		conn_sum += t_conn - t_press;
		sec_sum += t_sec - t_press;
		n_reconn++;
	}
	if (cp_handle != 0u) {
		bw_flush();
		return;
	}
	memset(&dp, 0, sizeof(dp));
	dp.uuid = &cp_uuid.uuid;
	dp.func = bw_disc;
	dp.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
	dp.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	dp.type = BT_GATT_DISCOVER_CHARACTERISTIC;
	(void)bt_gatt_discover(conn, &dp);
}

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
	int rc;

	if (mode == LINK_BW && directed && peer_known) {
		/* High duty cycle: the controller ends it after 1.28 s. */
		rc = bt_le_adv_start(BT_LE_ADV_CONN_DIR(&peer), NULL, 0, NULL, 0);
	} else {
		rc = bt_le_adv_start(BT_LE_ADV_PARAM(BT_LE_ADV_OPT_CONN, 0x0020,
						     mode == LINK_BW ? 0x0020 : 0x0030, NULL),
				     ad, ARRAY_SIZE(ad), NULL, 0);
	}
	adv_on = (rc == 0);
	return rc;
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	adv_on = false;
	if (err == 0u) {
		t_conn = act_now_us();
		conn_c = bt_conn_ref(conn);
		atomic_inc(&n_conn);
	}
}

static void drop_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	if (mode == LINK_BW && conn_c != NULL && !pending && !writing) {
		(void)bt_conn_disconnect(conn_c, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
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
		secured = false;
	}
}

static void recycled(void)
{
	/* bw waits for a press, unless it never met its component. */
	if (mode == LINK_BW && conn_c == NULL && !adv_on &&
	    (pending || drop_ms == 0u || cp_handle == 0u)) {
		(void)conn_adv_start();
	}
	if (mode == LINK_B1 && conn_c == NULL && !adv_on) {
		(void)conn_adv_start();
	}
}

BT_CONN_CB_DEFINE(conn_cbs) = {
	.connected = connected,
	.disconnected = disconnected,
	.recycled = recycled,
	.security_changed = security_changed,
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
	if (link == LINK_BW) {
		(void)bt_unpair(BT_ID_DEFAULT, BT_ADDR_LE_ANY);
		cp_handle = 0u;
		pending = writing = peer_known = false;
	}
	if ((link == LINK_B1 || link == LINK_BW) && conn_c == NULL) {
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
	if (mode == LINK_BW) {
		t_press = act_now_us();
		if (conn_c != NULL && secured && cp_handle != 0u && bw_write(c) == 0) {
			return 0;
		}
		pending_ctr = c;
		pending = true;
		return (conn_c == NULL && !adv_on) ? conn_adv_start() : 0;
	}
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
		    bt_ready, conn_c != NULL, notify_on || (secured && cp_handle != 0u), adv_on,
		    atomic_get(&n_sent),
		    atomic_get(&n_conn), atomic_get(&n_disc), b3_interval, b3_burst_ms);
	shell_print(sh, "BW drop=%u dir=%d reconn=%u conn_mean=%u sec_mean=%u pending=%d", drop_ms,
		    directed, n_reconn, n_reconn ? (uint32_t)(conn_sum / n_reconn) : 0u,
		    n_reconn ? (uint32_t)(sec_sum / n_reconn) : 0u, pending);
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

/* act drop <ms> [dir]: disconnect ms after the last press, reconnect on one. */
static int cmd_drop(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		drop_ms = strtoul(argv[1], NULL, 0);
		directed = argc > 2 && strcmp(argv[2], "dir") == 0;
		n_reconn = 0u;
		conn_sum = sec_sum = 0u;
		if (drop_ms != 0u) {
			k_work_reschedule(&drop_work, K_MSEC(drop_ms));
		} else if (mode == LINK_BW && conn_c == NULL && !adv_on) {
			(void)conn_adv_start();
		}
	}
	shell_print(sh, "drop %u ms %s", drop_ms, directed ? "directed" : "undirected");
	return 0;
}
SHELL_SUBCMD_ADD((act), drop, NULL, "[ms [dir]]: bw: disconnect when idle (0 = never)", cmd_drop,
		 1, 2);
SHELL_SUBCMD_ADD((act), b3, NULL, "[interval burst_ms]: B3 advertising burst", cmd_b3, 1, 2);
#endif
