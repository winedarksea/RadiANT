/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote, CONFIG_REMOTE_BLE: the lever on Bluetooth LE (rm_ble.h),
 * compiled instead of main.c. The remote is the peripheral and a GATT
 * client of the component's Equipment Component Service Control Point; the
 * component is the central and the GATT server (docs/radiant-dual-radio.md
 * 5.4, 5.5). RadiANT is not used (build with -DRADIANT_BACKEND=null).
 *
 * Provenance: this project's own specification; the Bluetooth host calls
 * follow the Phase 4 spike's peripheral and GATT client
 * (archive/spikes/act_latency/src/ble.c). No Bluetooth SIG profile document
 * was read for it.
 *
 * Connection parameters (dual-radio 5.4, "what the bench adds"):
 *   - latency 0 while the link is encrypted, raised after (a remote that
 *     sleeps through events while it is encrypted can miss a packet and
 *     sleep for seconds): done, bt_conn_le_param_update() once secure;
 *   - no latency while an answer is awaited (rm_ble.h, io.listen): listen_apply();
 *   - a short connection event, and a slow standby interval or subrating
 *     while the component is in standby: the central's to choose
 *     (apps/equipment eq_ble_remote.c); OWNER-PENDING here.
 *
 * Bonds: while a call runs, a new bond is made beside the old one (two places,
 * shift_lever_ble.conf). The record names the component that counts, and every other
 * bond is removed when a call ends and at the start (bonds_tidy()).
 *
 * Contexts: Bluetooth callbacks and the button work items post to `evq`;
 * the `rm` thread runs rm_ble under one mutex and makes the host calls.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/settings/settings.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/hci.h>
#if defined(CONFIG_BT_LL_SOFTDEVICE)
#include <bluetooth/hci_vs_sdc.h>
#endif
#if defined(CONFIG_REMOTE_SHELL)
#include <zephyr/shell/shell.h>
#endif

#include "app_restart.h"
#include "rm_ble.h"
#include "rm_buttons.h"
#include "rm_wait.h"

LOG_MODULE_REGISTER(remote, CONFIG_REMOTE_LOG_LEVEL);

#define RM_REVISION  1u
/* After encryption: the central's interval, latency raised so the remote
 * sleeps between presses and still sends at the next event after one.
 *
 * It sleeps on after it has sent, too: at latency 30 and 7.5 ms the answer can wait
 * 233 ms, and at 15 ms 465 ms, where RM_RETRY_MS gives a write 300 ms. Nordic's
 * controller can be told to listen at every event meanwhile (listen_apply()). No
 * standard command does that and a connection update takes several intervals, so with
 * another controller the latency is low all the time: at most 90 ms, room for two
 * events lost, at the cost of the lever's battery. */
#if defined(CONFIG_BT_LL_SOFTDEVICE)
#define RM_LATENCY   30u
#else
#define RM_LATENCY   5u
#endif
#define RM_TIMEOUT   400u    /* 4 s */

/* A press with no link: directed advertising at high duty, to the component joined alone. An
 * advertisement at least every 3.75 ms, so that one, mostly two, fall into each of the
 * component's scan windows (7.5 ms in every 500, eq_ble_scan.h). The controller ends it after 1.28 s, and an
 * input lives 1 s. Then undirected advertising for the rest of the 10 s, on which a
 * component that takes no directed one connects, too: every 20 ms, the shortest there is.
 * The same value twice, or the controller picks one between them. */
#define RM_ADV_INTERVAL 0x0020u

static const struct rm_control controls[] = {
	{ 0u, CONFIG_REMOTE_FN_SW0 },
	{ 1u, CONFIG_REMOTE_FN_SW1 },
	{ 2u, CONFIG_REMOTE_FN_SW2 },
	{ 3u, CONFIG_REMOTE_FN_SW3 },
};

/* CCA4xxxx-D02F-4955-9D18-249D5C55801B, little-endian (actuator 23.1). */
#define ECOMP_UUID(alias)                                                             \
	BT_UUID_128_ENCODE(0xCCA40000u | (alias), 0xD02Fu, 0x4955u, 0x9D18u, 0x249D5C55801Bull)

static const struct bt_uuid_128 cp_uuid = BT_UUID_INIT_128(ECOMP_UUID(0x0003u));
static const struct bt_uuid_128 status_uuid = BT_UUID_INIT_128(ECOMP_UUID(0x0004u));

static K_MUTEX_DEFINE(rm_mutex);
static struct rm_ble ble;

/* ── Events ─────────────────────────────────────────────────────────────── */

enum ev_type {
	EV_TICK = 0,
	EV_INPUT,
	EV_CONNECTED,
	EV_DISCONNECTED,
	EV_READY,
	EV_WRITTEN,
	EV_CP,
	EV_STATUS,
	EV_PAIR,
	EV_FORGET,
};

struct ev {
	uint8_t type;
	uint8_t a;       /* control index; written ok; ready: bonded now */
	uint8_t b;       /* pressed; CP or Status length */
	uint8_t data[8];
};

K_MSGQ_DEFINE(evq, sizeof(struct ev), 24, 4);
static atomic_t queue_full;
static atomic_t lost_release;     /* of a button, a bit each: likewise */
static atomic_t lost_disconnect;  /* an EV_DISCONNECTED the queue could not take */

static void post(const struct ev *e)
{
	if (k_msgq_put(&evq, e, K_NO_WAIT) != 0) { /* rm_wait.h: a flag, then the wake */
		atomic_inc(&queue_full);
		if (e->type == EV_DISCONNECTED) {
			atomic_set(&lost_disconnect, 1);
		} else if (e->type == EV_INPUT && e->b == 0u) {
			/* a lost *released* would leave the button down for good */
			(void)atomic_set_bit(&lost_release, e->a);
		}
	} else if (e->type == EV_INPUT && e->b != 0u) {
		(void)atomic_clear_bit(&lost_release, e->a); /* it ends the old press */
	}
	rm_wake();
}

static void post_type(uint8_t type, uint8_t a)
{
	struct ev e = { .type = type, .a = a };

	post(&e);
}

/* Set by on_connected (the host's thread), cleared and unreferenced by the
 * rm thread at EV_DISCONNECTED: no callback takes rm_mutex, so a host call
 * the rm thread makes under it cannot wait on one that does. */
static struct bt_conn *volatile conn;

/* ── The steps of a first press (CONFIG_REMOTE_BLE_TIMES) ───────────────── */

enum step {
	ST_ADVERTISED = 0,
	ST_CONNECTED,           /* these three: of the newest link */
	ST_SECURED,
	ST_FOUND,               /* the Control Point, and subscribed to it */
	ST_JOINED,
	ST_WRITTEN,             /* the first input */
	ST_ANSWERED,
	ST_N,
};

#if defined(CONFIG_REMOTE_BLE_TIMES)
/* Written on the Bluetooth host's threads and the rm thread, read by the shell: always
 * under times_lock. */
static struct {
	atomic_t n;             /* presses made with no link */
	atomic_t pressed;       /* uptime, ms */
	atomic_t at[ST_N];      /* uptime, ms; 0: not yet */
	atomic_t links;
	atomic_t ended;         /* the newest link's end: uptime, ms, and why */
	atomic_t reason;
} times;

static struct k_spinlock times_lock;

static void stamp(enum step s)
{
	atomic_set(&times.at[s], (atomic_val_t)k_uptime_get_32());
}

/* A step of the link `c`. Late, from a link that is no longer the lever's, it is not
 * stamped: it would stand in the record of the next one. (`c` is not used again for a new
 * link while a callback still has it.) */
static void step_done(struct bt_conn *c, enum step s)
{
	k_spinlock_key_t key = k_spin_lock(&times_lock);

	if (c == conn) {
		stamp(s);
	}
	k_spin_unlock(&times_lock, key);
}

/* The rm thread, which alone lets `conn` go. But for the advertising, a step without a
 * link is an old one's, too. */
static void step_first(enum step s)
{
	k_spinlock_key_t key = k_spin_lock(&times_lock);

	if (atomic_get(&times.at[s]) == 0 && (s == ST_ADVERTISED || conn != NULL)) {
		stamp(s);
	}
	k_spin_unlock(&times_lock, key);
}

static void step_link(void)
{
	k_spinlock_key_t key = k_spin_lock(&times_lock);

	atomic_inc(&times.links);
	for (int s = ST_CONNECTED; s < ST_N; s++) {
		atomic_clear(&times.at[s]);
	}
	stamp(ST_CONNECTED);
	k_spin_unlock(&times_lock, key);
}

static void step_ended(uint8_t reason)
{
	atomic_set(&times.ended, (atomic_val_t)k_uptime_get_32());
	atomic_set(&times.reason, reason);
}

/* The rm thread, before the press goes to rm_ble. A link can come meanwhile (the host's
 * thread sets `conn`, then calls step_link()): `conn` is looked at again under the lock,
 * so that a link's stamps are never cleared. Such a press is not a first one. */
static void step_press(int64_t now)
{
	k_spinlock_key_t key = k_spin_lock(&times_lock);

	if (conn != NULL) {
		k_spin_unlock(&times_lock, key);
		return;
	}
	for (int s = 0; s < ST_N; s++) {
		atomic_clear(&times.at[s]);
	}
	atomic_clear(&times.links);
	atomic_set(&times.pressed, (atomic_val_t)(uint32_t)now);
	atomic_inc(&times.n);
	k_spin_unlock(&times_lock, key);
}
#else
static inline void step_done(struct bt_conn *c, enum step s)
{
	ARG_UNUSED(c);
	ARG_UNUSED(s);
}

static inline void step_first(enum step s)
{
	ARG_UNUSED(s);
}

static inline void step_link(void)
{
}

static inline void step_ended(uint8_t reason)
{
	ARG_UNUSED(reason);
}

static inline void step_press(int64_t now)
{
	ARG_UNUSED(now);
}
#endif

/* ── The Bluetooth glue ─────────────────────────────────────────────────── */

static uint16_t cp_handle;
static struct bt_gatt_discover_params disc;
static struct bt_gatt_discover_params ccc_disc;
static struct bt_gatt_subscribe_params sub;
static struct bt_gatt_write_params wp;
static struct bt_gatt_discover_params status_disc;
static struct bt_gatt_discover_params status_ccc_disc;
static struct bt_gatt_subscribe_params status_sub;
static bool status_asked;               /* on this link; the rm thread's */
static atomic_t status_waits;           /* its answers are still to come */
static uint8_t wbuf[RM_BLE_BODY];
static atomic_t write_pending;

/* The component's handles, so that a press with no link does not wait some 300 ms for them.
 * They count only for the component that said them and while its table of attributes is the
 * same: its Database Hash is read first on every link, and any other answer means looking
 * for them again. In RAM: after a restart the first link looks for them. The host's thread
 * writes it, and the rm thread asks only whether it is there (`known_have`). */
static struct {
	bt_addr_le_t peer;
	uint8_t hash[16];
	uint16_t cp;
	uint16_t ccc;
} known;
static atomic_t known_have;
static bool by_known;                   /* this link uses them: the host's thread's */
static bool hash_asked;                 /* to keep, on this link; the rm thread's */
static struct bt_gatt_read_params hash_read;
static atomic_t directed_over;          /* the controller ended the directed advertising */
static bool fell_back;                  /* undirected since then; the rm thread's */
static atomic_t pairing_open;           /* pairing_accept takes a bond only now */
static atomic_t paired_now;             /* this connection began a pairing */
static atomic_t call_bonded;            /* call_bond is the bond made in this call */
static bt_addr_le_t call_bond;

static uint8_t on_indicate(struct bt_conn *c, struct bt_gatt_subscribe_params *p,
			   const void *data, uint16_t len)
{
	struct ev e = { .type = EV_CP };

	ARG_UNUSED(c);
	if (data == NULL) {
		p->value_handle = 0u;
		return BT_GATT_ITER_STOP;
	}
	e.b = (uint8_t)MIN(len, sizeof(e.data));
	memcpy(e.data, data, e.b);
	post(&e);
	return BT_GATT_ITER_CONTINUE;
}

static void discover(struct bt_conn *c);

/* The handles kept did not serve: look for them. They are forgotten, but not when the link
 * broke before its answer (BT_ATT_ERR_UNLIKELY, as in on_written()): that says nothing about
 * them, and the next link asks for the hash again anyway. */
static void discover_again(struct bt_conn *c, uint8_t err)
{
	by_known = false;
	cp_handle = 0u;
	if (err != BT_ATT_ERR_UNLIKELY) {
		atomic_set(&known_have, 0);
	}
	discover(c);
}

static void on_subscribed(struct bt_conn *c, uint8_t err, struct bt_gatt_subscribe_params *p)
{
	ARG_UNUSED(p);
	if (err != 0u) {
		LOG_WRN("BLE: subscribe %u", err);
		if (by_known && c == conn) {
			discover_again(c, err);
		}
		return;
	}
	step_done(c, ST_FOUND);
	post_type(EV_READY, (uint8_t)atomic_get(&paired_now));
}

/* `ccc` 0: found by the host. */
static void subscribe_cp(struct bt_conn *c, uint16_t cp, uint16_t ccc)
{
	int rc;

	cp_handle = cp;
	memset(&sub, 0, sizeof(sub));
	sub.notify = on_indicate;
	sub.subscribe = on_subscribed;
	sub.value = BT_GATT_CCC_INDICATE;
	sub.value_handle = cp;
	sub.ccc_handle = ccc;
	sub.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	sub.disc_params = &ccc_disc;
	/* it ends with the link: the host would else keep it for a bonded
	 * component, and one `sub` serves the next component too */
	atomic_set_bit(sub.flags, BT_GATT_SUBSCRIBE_FLAG_VOLATILE);
	rc = bt_gatt_subscribe(c, &sub);
	if (rc != 0 && rc != -EALREADY) {
		LOG_WRN("BLE: subscribe %d", rc);
	} else if (rc == -EALREADY) {
		post_type(EV_READY, (uint8_t)atomic_get(&paired_now));
	}
}

static uint8_t on_discover(struct bt_conn *c, const struct bt_gatt_attr *attr,
			   struct bt_gatt_discover_params *params)
{
	const struct bt_gatt_chrc *chrc;

	ARG_UNUSED(params);
	if (attr == NULL) {
		if (cp_handle == 0u) {
			LOG_WRN("BLE: no Control Point");
			(void)bt_conn_disconnect(c, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		}
		return BT_GATT_ITER_STOP;
	}
	chrc = attr->user_data;
	subscribe_cp(c, chrc->value_handle, 0u);
	return BT_GATT_ITER_STOP;
}

static void discover(struct bt_conn *c)
{
	memset(&disc, 0, sizeof(disc));
	disc.uuid = &cp_uuid.uuid;
	disc.func = on_discover;
	disc.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
	disc.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	disc.type = BT_GATT_DISCOVER_CHARACTERISTIC;
	if (bt_gatt_discover(c, &disc) != 0) {
		(void)bt_conn_disconnect(c, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
}

static int hash_get(struct bt_conn *c, bt_gatt_read_func_t func)
{
	memset(&hash_read, 0, sizeof(hash_read));
	hash_read.func = func;
	hash_read.handle_count = 0u; /* by its UUID */
	hash_read.by_uuid.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
	hash_read.by_uuid.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	hash_read.by_uuid.uuid = BT_UUID_GATT_DB_HASH;
	return bt_gatt_read(c, &hash_read);
}

/* The hash of a component whose handles are kept. */
static uint8_t on_hash(struct bt_conn *c, uint8_t err, struct bt_gatt_read_params *p,
		       const void *data, uint16_t len)
{
	ARG_UNUSED(p);
	if (c != conn) {
		return BT_GATT_ITER_STOP;
	}
	if (err == 0u && data != NULL && len == sizeof(known.hash) &&
	    memcmp(data, known.hash, sizeof(known.hash)) == 0) {
		subscribe_cp(c, known.cp, known.ccc);
	} else {
		discover_again(c, err);
	}
	return BT_GATT_ITER_STOP;
}

/* Encrypted: the Control Point, by the shorter way if there is one. */
static void find(struct bt_conn *c)
{
	if (!bt_addr_le_eq(&known.peer, bt_conn_get_dst(c))) {
		atomic_set(&known_have, 0); /* another component: status_discover() keeps its own */
	}
	by_known = atomic_get(&known_have) != 0;
	if (!by_known || hash_get(c, on_hash) != 0) {
		by_known = false;
		discover(c);
	}
}

/* The hash that belongs to the handles found on this link. A component without one is
 * searched on every link, as before. */
static uint8_t on_hash_keep(struct bt_conn *c, uint8_t err, struct bt_gatt_read_params *p,
			    const void *data, uint16_t len)
{
	ARG_UNUSED(p);
	if (c == conn && err == 0u && data != NULL && len == sizeof(known.hash) &&
	    cp_handle != 0u && sub.ccc_handle != 0u) {
		bt_addr_le_copy(&known.peer, bt_conn_get_dst(c));
		memcpy(known.hash, data, sizeof(known.hash));
		known.cp = cp_handle;
		known.ccc = sub.ccc_handle;
		atomic_set(&known_have, 1);
	}
	atomic_set(&status_waits, 0);
	return BT_GATT_ITER_STOP;
}

/* Why an input was refused (actuator 15.3). Of the records, only those of a refused
 * input go on. */
static uint8_t on_status(struct bt_conn *c, struct bt_gatt_subscribe_params *p,
			 const void *data, uint16_t len)
{
	struct ev e = { .type = EV_STATUS };
	const uint8_t *v = data;

	ARG_UNUSED(c);
	if (data == NULL) {
		atomic_set(&status_waits, 0); /* no CCC, or the subscription ended */
		p->value_handle = 0u;
		return BT_GATT_ITER_STOP;
	}
	if (len >= 7u && v[4] == RADIANT_ACT_OP_INPUT && v[5] > RADIANT_ACT_COMPLETED) {
		e.b = (uint8_t)MIN(len, sizeof(e.data));
		memcpy(e.data, v, e.b);
		post(&e);
	}
	return BT_GATT_ITER_CONTINUE;
}

static void on_status_subscribed(struct bt_conn *c, uint8_t err,
				 struct bt_gatt_subscribe_params *p)
{
	ARG_UNUSED(c);
	ARG_UNUSED(err);
	ARG_UNUSED(p);
	atomic_set(&status_waits, 0);
}

static uint8_t on_status_found(struct bt_conn *c, const struct bt_gatt_attr *attr,
			       struct bt_gatt_discover_params *params)
{
	const struct bt_gatt_chrc *chrc;
	int rc;

	ARG_UNUSED(params);
	if (attr == NULL) {
		atomic_set(&status_waits, 0);
		LOG_WRN("BLE: no Status, a refused press is not shown");
		return BT_GATT_ITER_STOP;
	}
	chrc = attr->user_data;
	memset(&status_sub, 0, sizeof(status_sub));
	status_sub.notify = on_status;
	status_sub.subscribe = on_status_subscribed;
	status_sub.value = BT_GATT_CCC_NOTIFY;
	status_sub.value_handle = chrc->value_handle;
	status_sub.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	status_sub.disc_params = &status_ccc_disc;
	atomic_set_bit(status_sub.flags, BT_GATT_SUBSCRIBE_FLAG_VOLATILE); /* as `sub` */
	rc = bt_gatt_subscribe(c, &status_sub);
	if (rc != 0) {
		atomic_set(&status_waits, 0);
	}
	if (rc != 0 && rc != -EALREADY) {
		LOG_WRN("BLE: subscribe to Status %d", rc);
	}
	return BT_GATT_ITER_STOP;
}

/* Once a link, when it is joined and no input waits: the first press after a
 * reconnection does not wait for it. The lever listens until it is done, or a press
 * made meanwhile waits for it. Then the hash, when no handles are kept. The rm thread,
 * before the tick. */
static void status_discover(int64_t now)
{
	if (atomic_get(&status_waits) == 0) {
		ble.listen_until = 0;
	}
	if (conn == NULL || ble.state != RM_BLE_READY || ble.q_n != 0u) {
		return;
	}
	if (status_asked) {
		if (!hash_asked && atomic_get(&status_waits) == 0) {
			hash_asked = true;
			if (atomic_get(&known_have) == 0) {
				atomic_set(&status_waits, 1);
				if (hash_get(conn, on_hash_keep) != 0) {
					atomic_set(&status_waits, 0);
				} else {
					ble.listen_until = now + RM_BLE_SECURE_MS;
				}
			}
		}
		return;
	}
	status_asked = true;
	memset(&status_disc, 0, sizeof(status_disc));
	status_disc.uuid = &status_uuid.uuid;
	status_disc.func = on_status_found;
	status_disc.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
	status_disc.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	status_disc.type = BT_GATT_DISCOVER_CHARACTERISTIC;
	atomic_set(&status_waits, 1);
	if (bt_gatt_discover(conn, &status_disc) != 0) {
		atomic_set(&status_waits, 0);
		return;
	}
	ble.listen_until = now + RM_BLE_SECURE_MS;
}

/* ── Listening at every event ───────────────────────────────────────────── */

/* The rm thread's. rm_ble asks under rm_mutex; the command goes after unlocking, as it
 * waits for the controller. A Bluetooth callback may not send it: it would wait for
 * itself. */
static bool listen_want;
static bool listen_on;          /* what this link's controller was told */
static int64_t listen_again;    /* after a failure */

static void io_listen(void *user, bool on)
{
	ARG_UNUSED(user);
	listen_want = on;
}

static void conn_drop(void)
{
	if (conn != NULL) {
		bt_conn_unref(conn);
		conn = NULL;
	}
	listen_want = false;
	listen_on = false;      /* a new link starts with its latency */
	listen_again = 0;
}

/* The controller's own setting: no word to the component, no connection update. If it
 * fails, the link works as before, and it is tried again (a lever left listening would
 * empty its battery). `conn` stays valid: only this thread lets it go. */
static void listen_apply(int64_t now)
{
#if defined(CONFIG_BT_LL_SOFTDEVICE)
	sdc_hci_cmd_vs_peripheral_latency_mode_set_t p = {
		.mode = listen_want ? SDC_HCI_VS_PERIPHERAL_LATENCY_MODE_DISABLE
				    : SDC_HCI_VS_PERIPHERAL_LATENCY_MODE_ENABLE,
	};
	uint16_t handle;
	int rc;

	if (conn == NULL || listen_want == listen_on || now < listen_again ||
	    bt_hci_get_conn_handle(conn, &handle) != 0) {
		return;
	}
	p.conn_handle = handle;
	rc = hci_vs_sdc_peripheral_latency_mode_set(&p);
	if (rc != 0) {
		LOG_WRN("BLE: latency mode %d", rc);
		listen_again = now + 1000;
		return;
	}
	listen_on = listen_want;
#else
	ARG_UNUSED(now);
#endif
}

static void on_connected(struct bt_conn *c, uint8_t err)
{
	if (err == BT_HCI_ERR_ADV_TIMEOUT) {
		atomic_set(&directed_over, 1);
		rm_wake();
	}
	if (err != 0u) {
		return;
	}
	if (conn != NULL) {
		(void)bt_conn_disconnect(c, BT_HCI_ERR_CONN_LIMIT_EXCEEDED);
		return;
	}
	cp_handle = 0u;
	conn = bt_conn_ref(c);
	step_link();
	atomic_set(&paired_now, 0);
	atomic_set(&write_pending, 0);
	post_type(EV_CONNECTED, 0u);
}

static void on_disconnected(struct bt_conn *c, uint8_t reason)
{
	if (conn == c) {
		step_ended(reason);
		cp_handle = 0u;
		post_type(EV_DISCONNECTED, 0u);
	}
}

static void on_security(struct bt_conn *c, bt_security_t level, enum bt_security_err err)
{
	if (err != BT_SECURITY_ERR_SUCCESS || level < BT_SECURITY_L2) {
		LOG_WRN("BLE: security %d err %d", level, err);
		(void)bt_conn_disconnect(c, BT_HCI_ERR_AUTH_FAIL);
		return;
	}
	if (atomic_get(&paired_now) != 0) {
		bt_addr_le_copy(&call_bond, bt_conn_get_dst(c));
		atomic_set(&call_bonded, 1);
	} else if (atomic_get(&pairing_open) != 0 && atomic_get(&call_bonded) != 0 &&
		   bt_addr_le_eq(&call_bond, bt_conn_get_dst(c))) {
		atomic_set(&paired_now, 1); /* its link broke before it had joined */
	}
	if (atomic_get(&pairing_open) != 0 && atomic_get(&paired_now) == 0) {
		/* the call is for a new bond, and this is one of the old ones:
		 * its component connects whenever this lever advertises. The call
		 * goes on (rm_ble_disconnected()) */
		(void)bt_conn_disconnect(c, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		return;
	}
	step_done(c, ST_SECURED);
	/* encrypted: the remote may now sleep through events */
	(void)bt_conn_le_param_update(c, BT_LE_CONN_PARAM(6, 12, RM_LATENCY, RM_TIMEOUT));
	find(c);
}

BT_CONN_CB_DEFINE(rm_conn_cb) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
	.security_changed = on_security,
};

static enum bt_security_err on_pairing_accept(struct bt_conn *c,
					      const struct bt_conn_pairing_feat *feat)
{
	ARG_UNUSED(c);
	ARG_UNUSED(feat);
	/* only while the remote calls: a stranger does not bond outside it */
	if (atomic_get(&pairing_open) == 0) {
		return BT_SECURITY_ERR_PAIR_NOT_ALLOWED;
	}
	/* a pairing that fails ends the link (on_security), so an encrypted link
	 * with this set has the new bond */
	atomic_set(&paired_now, 1);
	return BT_SECURITY_ERR_SUCCESS;
}

static const struct bt_conn_auth_cb auth_cb = {
	.pairing_accept = on_pairing_accept,
};

static void on_pairing_failed(struct bt_conn *c, enum bt_security_err reason)
{
	LOG_WRN("BLE: pairing failed (%d)", reason);
	(void)bt_conn_disconnect(c, BT_HCI_ERR_AUTH_FAIL);
}

static struct bt_conn_auth_info_cb auth_info_cb = {
	.pairing_failed = on_pairing_failed,
};

/* ── The bonds ──────────────────────────────────────────────────────────── */

struct bonds {
	bt_addr_le_t addr[CONFIG_BT_MAX_PAIRED];
	uint8_t n;
};

static void bond_one(const struct bt_bond_info *info, void *user)
{
	struct bonds *b = user;

	if (b->n < ARRAY_SIZE(b->addr)) {
		b->addr[b->n++] = info->addr;
	}
}

static void peer_of(const bt_addr_le_t *a, uint8_t peer[RM_BLE_PEER_LEN])
{
	peer[0] = a->type;
	memcpy(&peer[1], a->a.val, 6);
}

/* Only the bond of the component joined stays. The rm thread, or before it, under
 * rm_mutex. */
static void bonds_tidy(void)
{
	struct bonds all = { 0 };
	uint8_t peer[RM_BLE_PEER_LEN];

	bt_foreach_bond(BT_ID_DEFAULT, bond_one, &all);
	if (ble.r.joined != 0u && ble.r.have_peer == 0u) {
		if (all.n != 1u) {
			return;         /* an old record, and no way to tell */
		}
		peer_of(&all.addr[0], ble.r.peer);
		ble.r.have_peer = 1u;   /* stored with the next write */
	}
	for (uint8_t i = 0; i < all.n; i++) {
		peer_of(&all.addr[i], peer);
		if (ble.r.joined == 0u || memcmp(peer, ble.r.peer, sizeof(peer)) != 0) {
			(void)bt_unpair(BT_ID_DEFAULT, &all.addr[i]);
		}
	}
}

/* The component joined, by its bond's address. False when the record names none, or one
 * without a bond. */
static bool component(bt_addr_le_t *peer)
{
	peer->type = ble.r.peer[0];
	memcpy(peer->a.val, &ble.r.peer[1], sizeof(peer->a.val));
	return IS_ENABLED(CONFIG_BT_CTLR_PRIVACY) && ble.r.have_peer != 0u &&
	       bt_le_bond_exists(BT_ID_DEFAULT, peer);
}

/* Only the component joined may connect, outside the call. False: open to all, or its rider
 * would be locked out. The controller resolves a private address. Advertising is stopped:
 * the list may not change under it. */
static bool only_component(void)
{
	bt_addr_le_t peer;

	return component(&peer) && bt_le_filter_accept_list_clear() == 0 &&
	       bt_le_filter_accept_list_add(&peer) == 0;
}

static void on_written(struct bt_conn *c, uint8_t err, struct bt_gatt_write_params *p)
{
	ARG_UNUSED(c);
	ARG_UNUSED(p);
	atomic_set(&write_pending, 0);
	/* BT_ATT_ERR_UNLIKELY is the host's code for a write the link took down
	 * with it (gatt.c att_err_from_int(-ECONNRESET)), never one the
	 * component's service returns: it may have arrived and run, so it is
	 * not a refusal (rm_ble_written), and the disconnection that follows
	 * drops it unanswered (owner ruling 23) */
	post_type(EV_WRITTEN, err == 0u || err == BT_ATT_ERR_UNLIKELY);
}

/* rm_ble's io: the rm thread, under rm_mutex. */

static int advertise(bool pairing, bool directed)
{
	/* the call: service data under alias 0x0007, one byte, the role */
	static uint8_t call[17] = { ECOMP_UUID(RM_BLE_CALL_ALIAS), RM_BLE_CALL_ROLE };
	static const uint8_t flags_call = BT_LE_AD_LIMITED | BT_LE_AD_NO_BREDR;
	static const uint8_t flags_bonded = BT_LE_AD_NO_BREDR;
	const struct bt_data ad_call[] = {
		BT_DATA(BT_DATA_FLAGS, &flags_call, 1),
		BT_DATA(BT_DATA_SVC_DATA128, call, sizeof(call)),
	};
	const struct bt_data ad_bonded[] = {
		BT_DATA(BT_DATA_FLAGS, &flags_bonded, 1),
	};
	uint32_t opt = BT_LE_ADV_OPT_CONN;
	bt_addr_le_t peer;
	int rc;

	if (conn != NULL) {
		return -EBUSY; /* rm_ble asks again once the link is down */
	}
	atomic_set(&pairing_open, pairing ? 1 : 0);
	(void)bt_le_adv_stop();
	atomic_clear(&directed_over);
	fell_back = false;
	if (directed && !pairing && component(&peer)) {
		/* It carries no data, and only the component it names may answer. */
		rc = bt_le_adv_start(BT_LE_ADV_CONN_DIR(&peer), NULL, 0, NULL, 0);
		if (rc == 0) {
			step_first(ST_ADVERTISED);
			return 0;
		}
		LOG_WRN("BLE: directed advertising %d", rc);
	}
	if (!pairing && only_component()) {
		opt |= BT_LE_ADV_OPT_FILTER_CONN;
	}
	/* the call: the component listens for it far more often (eq_ble_call.h) */
	rc = bt_le_adv_start(BT_LE_ADV_PARAM(opt,
					     pairing ? BT_GAP_ADV_FAST_INT_MIN_1 : RM_ADV_INTERVAL,
					     pairing ? BT_GAP_ADV_FAST_INT_MAX_1 : RM_ADV_INTERVAL,
					     NULL),
			     pairing ? ad_call : ad_bonded,
			     pairing ? ARRAY_SIZE(ad_call) : ARRAY_SIZE(ad_bonded), NULL, 0);
	if (rc != 0) {
		LOG_WRN("BLE: advertising %d", rc);
	} else {
		step_first(ST_ADVERTISED);
	}
	return rc;
}

static int io_advertise(void *user, bool pairing)
{
	ARG_UNUSED(user);
	return advertise(pairing, true);
}

/* After the directed advertising. An input that still waits is of a later press: it gets
 * its own. And a press while the lever advertises undirected gets one again. The rm thread,
 * after the event. */
static void directed_again(bool pressed)
{
	bool over = atomic_clear(&directed_over) != 0;

	if (conn != NULL || ble.state != RM_BLE_ADVERTISING || ble.pairing) {
		return;
	}
	if (over) {
		bool later = ble.q_n != 0u;

		(void)advertise(false, later);
		fell_back = !later;     /* advertise() cleared it */
	} else if (pressed && fell_back) {
		(void)advertise(false, true);
	}
}

static void io_stop_advertising(void *user)
{
	ARG_UNUSED(user);
	atomic_set(&pairing_open, 0);
	(void)bt_le_adv_stop();
}

static void io_disconnect(void *user)
{
	ARG_UNUSED(user);
	if (conn != NULL) {
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
}

static int io_write_cp(void *user, const uint8_t *body, size_t len)
{
	int rc;

	ARG_UNUSED(user);
	if (conn == NULL || cp_handle == 0u) {
		return -ENOTCONN;
	}
	if (len > sizeof(wbuf) || !atomic_cas(&write_pending, 0, 1)) {
		return -EBUSY;
	}
	memcpy(wbuf, body, len);
	memset(&wp, 0, sizeof(wp));
	wp.func = on_written;
	wp.handle = cp_handle;
	wp.data = wbuf;
	wp.length = (uint16_t)len;
	rc = bt_gatt_write(conn, &wp);
	if (rc != 0) {
		atomic_set(&write_pending, 0);
	} else if (body[0] == RADIANT_ACT_OP_INPUT) {
		step_first(ST_WRITTEN);
	}
	return rc;
}

static int io_persist(void *user, const struct rm_ble_record *r)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMOTE_SETTINGS)
	int rc = settings_save_one("rm/ble", r, sizeof(*r));

	if (rc != 0) {
		LOG_ERR("settings: record write failed (%d)", rc);
	}
	return rc;
#else
	ARG_UNUSED(r);
	return 0;
#endif
}

#if defined(CONFIG_REMOTE_SETTINGS)
static struct rm_ble_record stored;
static bool stored_have;

static int h_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	const char *next;

	if (settings_name_steq(name, "ble", &next) && next == NULL) {
		/* a record from before the press id ends, or before the peer:
		 * its first bytes, the rest 0 (the same version; beta
		 * structures stay at v1) */
		if (len != sizeof(stored) && len != RM_BLE_RECORD_BASE_LEN &&
		    len != RM_BLE_RECORD_NO_PEER_LEN) {
			return -EINVAL;
		}
		memset(&stored, 0, sizeof(stored));
		stored_have = read_cb(cb_arg, &stored, len) == (ssize_t)len;
		return stored_have ? 0 : -EIO;
	}
	return -ENOENT;
}

SETTINGS_STATIC_HANDLER_DEFINE(rm, "rm", NULL, h_set, NULL, NULL);
#endif

/* ── Inputs ─────────────────────────────────────────────────────────────── */

void rm_post_input(uint8_t index, bool pressed)
{
	struct ev e = { .type = EV_INPUT, .a = index, .b = pressed };

	post(&e);
}

static uint32_t identity(void)
{
	uint8_t id[16];
	ssize_t n = hwinfo_get_device_id(id, sizeof(id));
	uint32_t v = 0x52414E54u;

	for (ssize_t i = 0; i + 3 < n; i += 4) {
		v ^= (uint32_t)id[i] | ((uint32_t)id[i + 1] << 8) |
		     ((uint32_t)id[i + 2] << 16) | ((uint32_t)id[i + 3] << 24);
	}
	return v;
}

/* ── What the buttons do, and the light ─────────────────────────────────── */

static atomic_t to_do;          /* enum rm_btn_do, a bit each */

void rm_button_do(enum rm_btn_do what)
{
	(void)atomic_or(&to_do, BIT(what));
	rm_wake();
}

/* These run in the rm thread, under rm_mutex. */

static bool by_button;          /* the call under way was begun by a hold */

static void pair(int64_t now, bool button)
{
	int rc;

	atomic_set(&call_bonded, 0);
	rc = rm_ble_pair(&ble, now);
	by_button = button;
	if (rc != 0 && rc != -EBUSY) {
		LOG_WRN("pair: %d", rc);
	}
}

static void forget(void)
{
	rm_ble_forget(&ble);
	(void)bt_unpair(BT_ID_DEFAULT, NULL);
	rm_buttons_show(EQ_LIGHT_CLEARED);
}

static void run_buttons(int64_t now)
{
	atomic_val_t what = atomic_clear(&to_do);

	if ((what & BIT(RM_BTN_PAIR)) != 0) {
		LOG_INF("buttons: ready to pair for 30 s");
		pair(now, true);
	}
	if ((what & BIT(RM_BTN_WARN)) != 0 && by_button) {
		rm_ble_pair_stop(&ble);
	}
	if ((what & BIT(RM_BTN_FORGET)) != 0) {
		LOG_WRN("buttons: the pairing is forgotten");
		forget();
	}
}

/* As main.c's: a press that failed blinks, but while a pairing runs the light belongs
 * to it. Before show_pairing(). */
static void show_presses(void)
{
	if (!rm_ble_take_failed(&ble)) {
		return;
	}
	LOG_WRN("remote: a press was not confirmed (`rm status`)");
	if (!ble.pairing) {
		rm_buttons_show(EQ_LIGHT_FAILED);
	}
}

static void show_pairing(void)
{
	static enum rm_ble_pair_end was;

	if (ble.pair_end != was) {
		was = ble.pair_end;
		if (was != RM_BLE_PAIR_RUNS) {
			bonds_tidy();
		}
		if (was == RM_BLE_PAIR_JOINED) {
			rm_buttons_show(EQ_LIGHT_JOINED);
		} else if (was == RM_BLE_PAIR_FAILED) {
			LOG_WRN("pairing failed%s",
				ble.r.joined != 0u ? ", the old one stays" : "");
			rm_buttons_show(EQ_LIGHT_FAILED);
		}
	}
	rm_buttons_state(ble.r.joined != 0u, ble.pairing);
}

/* ── The rm thread ──────────────────────────────────────────────────────── */

static void rm_thread_fn(void *a, void *b, void *c)
{
	bool idle = false;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		struct ev e;
		int64_t now;
		int rc;

		if (!rm_wait(&evq, &e, idle)) {
			e.type = EV_TICK;
		}
		now = k_uptime_get();
		app_restart_alive(now, false);
		(void)k_mutex_lock(&rm_mutex, K_FOREVER);
		if (atomic_set(&lost_disconnect, 0) != 0 && e.type != EV_DISCONNECTED) {
			conn_drop();
			atomic_set(&write_pending, 0);
			rm_ble_disconnected(&ble, now);
		}
		switch (e.type) {
		case EV_INPUT:
			if (e.b != 0u && conn == NULL && ble.state == RM_BLE_IDLE) {
				step_press(now);
			}
			rc = rm_ble_input(&ble, now, e.a, e.b != 0u);
			if (rc != 0) {
				LOG_WRN("input %u: %d", e.a, rc);
			}
			break;
		case EV_CONNECTED:
			status_asked = false;
			hash_asked = false;
			rm_ble_connected(&ble, now);
			break;
		case EV_DISCONNECTED:
			conn_drop();
			atomic_set(&write_pending, 0);
			rm_ble_disconnected(&ble, now);
			break;
		case EV_READY: {
			uint8_t peer[RM_BLE_PEER_LEN];

			if (conn == NULL) {
				break;
			}
			if (ble.state == RM_BLE_IDLE || ble.state == RM_BLE_ADVERTISING) {
				status_asked = false;
				hash_asked = false;
				rm_ble_connected(&ble, now); /* its event was lost */
			}
			peer_of(bt_conn_get_dst(conn), peer);
			rm_ble_ready(&ble, now, e.a != 0u, peer);
			break;
		}
		case EV_WRITTEN:
			rm_ble_written(&ble, now, e.a != 0u);
			break;
		case EV_CP:
			rm_ble_cp_response(&ble, now, e.data, e.b);
			if (e.b >= 2u && e.data[1] == RADIANT_ACT_OP_INPUT) {
				step_first(ST_ANSWERED);
			}
			if (ble.state == RM_BLE_READY) {
				step_first(ST_JOINED);
			}
			break;
		case EV_STATUS:
			rm_ble_status(&ble, e.data, e.b);
			break;
		case EV_PAIR:
			pair(now, false);
			break;
		case EV_FORGET:
			forget();
			break;
		default:
			break;
		}
		if (k_msgq_num_used_get(&evq) == 0u) { /* after the press it ends */
			atomic_val_t up = atomic_clear(&lost_release);

			for (uint8_t i = 0; up != 0 && i < ARRAY_SIZE(controls); i++) {
				if ((up & BIT(i)) != 0) {
					(void)rm_ble_input(&ble, now, i, false);
				}
			}
		}
		run_buttons(now);
		directed_again(e.type == EV_INPUT && e.b != 0u);
		status_discover(now);
		rm_ble_tick(&ble, now);
		show_presses();
		show_pairing();
		/* a link that ends has `conn` until the host says so */
		idle = rm_ble_idle(&ble) && conn == NULL;
		k_mutex_unlock(&rm_mutex);
		listen_apply(now);
	}
}

K_THREAD_DEFINE(rm_thread, 4096, rm_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(2), 0,
		SYS_FOREVER_MS);

/* ── The shell ──────────────────────────────────────────────────────────── */

#if defined(CONFIG_REMOTE_SHELL)
static const char *const state_names[] = {
	"idle", "advertising", "connected", "joining", "ready", "failed",
};

/* Copied under rm_mutex and printed after unlocking: shell_print() blocks
 * while the console's host does not read, and the BLE thread takes the same
 * mutex for every event (as apps/equipment, bench 2026-12-21). */
static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	enum rm_ble_state state;
	bool pairing;
	uint8_t joined, described, seq, last_result;
	uint32_t idle_ms;
	struct rm_ble_counts n;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!app_restart_shell_status(sh)) {
		return 0;
	}
	(void)k_mutex_lock(&rm_mutex, K_FOREVER);
	state = ble.state;
	pairing = ble.pairing;
	joined = ble.r.joined;
	described = ble.r.described;
	seq = ble.seq;
	idle_ms = ble.idle_ms;
	last_result = ble.last_result;
	n = ble.n;
	k_mutex_unlock(&rm_mutex);

	shell_print(sh, "state %s%s; joined %u, described rev %u, next seq %u, idle end %u s",
		    state_names[state < ARRAY_SIZE(state_names) ? state : 0],
		    pairing ? " (pairing call)" : "", joined, described, seq, idle_ms / 1000u);
	shell_print(sh, "presses %u writes %u resends %u results %u refused %u (last 0x%02x) "
		    "expired %u dropped %u; missed %u unknown %u; connects %u idle ends %u "
		    "lost %u resets %u drained %u; queue full %u",
		    n.presses, n.writes, n.resends, n.results, n.refused, last_result,
		    n.expired, n.dropped, n.missed, n.unknown, n.connects, n.idle_ends,
		    n.lost, n.resets, n.drained, (uint32_t)atomic_get(&queue_full));
	return 0;
}

static int cmd_pair(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	post_type(EV_PAIR, 0u);
	shell_print(sh, "calling for 30 s (open the component's remote window)");
	return 0;
}

static int cmd_forget(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	post_type(EV_FORGET, 0u);
	/* no slot is lost: the component knows the lever by its address, and
	 * its next pairing takes the same slot (dual-radio 5.5) */
	shell_print(sh, "forgotten here only; the component keeps the slot for this lever's "
		    "next pairing (hold its button for 15 s to clear it)");
	return 0;
}

#if defined(CONFIG_REMOTE_BLE_TIMES)
/* One line, that a script reads (tools/first_press_bench.py): "-" for what did not happen. */
static int cmd_times(const struct shell *sh, size_t argc, char **argv)
{
	static const char *const names[ST_N] = {
		"advertised", "connected", "secured", "found", "joined", "written", "answered",
	};
	uint32_t at[ST_N];
	uint32_t n, t0, links, expired;
	k_spinlock_key_t key;
	char line[160];
	int len = 0;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	(void)k_mutex_lock(&rm_mutex, K_FOREVER);
	expired = ble.n.expired;
	k_mutex_unlock(&rm_mutex);
	key = k_spin_lock(&times_lock); /* one press's, and one link's */
	n = (uint32_t)atomic_get(&times.n);
	t0 = (uint32_t)atomic_get(&times.pressed);
	links = (uint32_t)atomic_get(&times.links);
	for (int s = 0; s < ST_N; s++) {
		at[s] = (uint32_t)atomic_get(&times.at[s]);
	}
	k_spin_unlock(&times_lock, key);
	for (int s = 0; s < ST_N; s++) {
		if (at[s] != 0u) {
			len += snprintk(&line[len], sizeof(line) - len, " %s %u", names[s],
					at[s] - t0);
		} else {
			len += snprintk(&line[len], sizeof(line) - len, " %s -", names[s]);
		}
	}
	shell_print(sh, "first %u at %u:%s; links %u expired %u now %u ms",
		    n, t0, line, links, expired, k_uptime_get_32());
	/* `rm status` says idle as soon as the lever wants the link to end */
	shell_print(sh, "link %s, the last one ended at %u, reason 0x%02x",
		    conn != NULL ? "up" : "down", (uint32_t)atomic_get(&times.ended),
		    (uint32_t)atomic_get(&times.reason));
	return 0;
}

static int cmd_idle(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t s = strtoul(argv[1], NULL, 0);

	ARG_UNUSED(argc);
	if (s < 1u || s > 86400u) {
		shell_error(sh, "1-86400 s");
		return -EINVAL;
	}
	(void)k_mutex_lock(&rm_mutex, K_FOREVER);
	ble.idle_ms = s * 1000u;
	k_mutex_unlock(&rm_mutex);
	shell_print(sh, "idle end %u s until the next restart", s);
	return 0;
}
#endif

static struct k_work_delayable release_work[ARRAY_SIZE(controls)];

static void release_fn(struct k_work *w)
{
	struct k_work_delayable *d = k_work_delayable_from_work(w);

	rm_post_input((uint8_t)(d - release_work), false);
}

static int cmd_press(const struct shell *sh, size_t argc, char **argv)
{
	static bool ready;
	unsigned long v = strtoul(argv[1], NULL, 0);
	uint8_t i = (uint8_t)(v < ARRAY_SIZE(controls) ? v : 0xFFu);
	uint32_t ms = argc > 2 ? strtoul(argv[2], NULL, 0) : 80u;

	if (i >= ARRAY_SIZE(controls)) {
		shell_error(sh, "control 0-%u", (unsigned int)ARRAY_SIZE(controls) - 1u);
		return -EINVAL;
	}
	if (!ready) {
		for (uint8_t k = 0; k < ARRAY_SIZE(controls); k++) {
			k_work_init_delayable(&release_work[k], release_fn);
		}
		ready = true;
	}
	rm_post_input(i, true);
	(void)k_work_reschedule(&release_work[i], K_MSEC(ms));
	shell_print(sh, "control %u pressed for %u ms", i, ms);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(rm_cmds,
	SHELL_CMD_ARG(status, NULL, "link, join, counters", cmd_status, 1, 0),
#if defined(CONFIG_APP_RESTART_TEST)
	SHELL_CMD_ARG(crash, NULL, APP_RESTART_CRASH_HELP, app_restart_shell_crash, 2, 1),
#endif
	SHELL_CMD_ARG(pair, NULL, "call for a component's remote window (30 s)", cmd_pair, 1, 0),
	SHELL_CMD_ARG(forget, NULL, "forget the pairing and the bond", cmd_forget, 1, 0),
#if defined(CONFIG_REMOTE_BLE_TIMES)
	SHELL_CMD_ARG(times, NULL, "the steps of the newest press made with no link",
		      cmd_times, 1, 0),
	SHELL_CMD_ARG(idle, NULL, "<s>: end the link after this long without an input",
		      cmd_idle, 2, 0),
#endif
	SHELL_CMD_ARG(press, NULL, "<control> [ms]: press a control (default 80 ms)", cmd_press,
		      2, 1),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(rm, &rm_cmds, "Equipment Component remote (BLE)", NULL);
#endif

int main(void)
{
	const struct rm_ble_io io = {
		.advertise = io_advertise,
		.stop_advertising = io_stop_advertising,
		.disconnect = io_disconnect,
		.write_cp = io_write_cp,
		.persist = io_persist,
		.listen = io_listen,
	};
	const struct rm_ble_record *restored = NULL;
	int rc;

	/* Under the lock: after repeated crashes the start waits, and no `rm`
	 * command but `rm status` and `rm uf2` reaches a link not set up. */
	(void)k_mutex_lock(&rm_mutex, K_FOREVER);
	(void)app_restart_begin();
	app_restart_wait();
	k_mutex_unlock(&rm_mutex);

	rc = bt_enable(NULL);
	if (rc != 0) {
		LOG_ERR("bt_enable %d", rc);
		app_restart_idle();
		return 0;
	}
	(void)bt_conn_auth_cb_register(&auth_cb);
	(void)bt_conn_auth_info_cb_register(&auth_info_cb);
#if defined(CONFIG_SETTINGS)
	rc = settings_load();
	if (rc != 0) {
		LOG_WRN("settings: load %d, starting unpaired", rc);
	}
#endif
#if defined(CONFIG_REMOTE_SETTINGS)
	restored = stored_have ? &stored : NULL;
#endif
	(void)k_mutex_lock(&rm_mutex, K_FOREVER);
	rm_ble_init(&ble, &io, controls, ARRAY_SIZE(controls), RM_REVISION, identity(),
		    (uint32_t)CONFIG_REMOTE_BLE_IDLE_S * 1000u, restored);
	ble.keepalive_ms = CONFIG_REMOTE_KEEPALIVE_MS;
	ble.hold_max_ms = CONFIG_REMOTE_HOLD_MAX_S * 1000u;
	ble.side = CONFIG_REMOTE_SIDE;
	bonds_tidy();           /* the power went in the middle of a pairing */
	rm_buttons_state(ble.r.joined != 0u, false);
	k_mutex_unlock(&rm_mutex);

	rm_buttons_start();
	k_thread_start(rm_thread);
	LOG_INF("remote (BLE): %s", ble.r.joined ? "paired; a press connects"
						 : "not paired (`rm pair` during a window)");
	return 0;
}
