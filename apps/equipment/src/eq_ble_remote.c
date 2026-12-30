/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_ble_remote.c - CONFIG_EQUIPMENT_BLE_REMOTE: the component as the
 * Bluetooth central of its BLE remotes (docs/radiant-dual-radio.md 5.4,
 * 5.5). The remote is the peripheral and the GATT client; this side stays
 * the GATT server (eq_ble.c's service), so once connected everything is the
 * service's: the bond into a rider slot inside the remote window (10.2),
 * the Control Point, its responses.
 *
 * Provenance: this project's own specification; the host calls follow the
 * Phase 4 spike's central (archive/spikes/act_latency/src/ble.c:
 * bt_conn_le_create_auto on the filter accept list). No Bluetooth SIG
 * profile document was read for it.
 *
 * What it does, from a 250 ms work item:
 *   - In a remote window: a passive scan for the pairing call (service data
 *     under alias 0x0007), 30 ms every 300 ms until one is heard, then
 *     30 ms every 60 ms while calls are collected for 1 s (eq_ble_call.h:
 *     a RadiANT remote may be pairing in the same window). One remote:
 *     connect, and ask for encryption; the service's pairing hooks take the
 *     bond. Two: neither (5.5). A remote that is bonded already, and calls
 *     for a new bond, ends the link made with the old one: the old bond
 *     goes when its next call is answered (eq_ble_call.h, eq_again).
 *   - Otherwise: the bonded remotes (a BLE slot with the rider role and a
 *     bond) on the filter accept list, and an automatic connection to the
 *     first of them that advertises, while any is not connected. The scan
 *     runs every 500 ms for 31.25 ms (dual-radio 5.4: P95 0.5 s to a press),
 *     and for 1 s after a link that was begun and not made, 30 ms in 60.
 *     Reconnecting is not pairing: only bonded remotes, no call needed.
 *
 * Connection parameters: 7.5 ms, latency 0, a 4 s supervision timeout; the
 * remote raises its latency once encrypted. The connection event is kept
 * short by ble_remote.conf (2.5 ms, dual-radio 5.4). OWNER-PENDING: a slow
 * standby interval (250 ms) or subrating while the component is in
 * standby is not done: the connection keeps 7.5 ms with the remote's
 * latency.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>
#if defined(CONFIG_EQUIPMENT_BLE_REMOTE_TIMES)
#include <zephyr/shell/shell.h>
#endif

#include <radiant/radiant_ble_ecomp.h>

#include "eq_app.h"
#include "eq_ble_call.h"
#include "eq_ble_scan.h"

LOG_MODULE_DECLARE(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);

BUILD_ASSERT(EQ_AGAIN_REASON == BT_HCI_ERR_REMOTE_USER_TERM_CONN);

#define TICK_MS        250
#define MAX_REMOTES    CONFIG_RADIANT_ACT_SLOTS
/* A bonded remote encrypts in well under a second. Something else with its address
 * ignores the request, and would hold the link until the controller's 40 s run out. */
#define SECURE_MS      3000u

static struct eq_glue *glue;
static struct eq_call call;
static bool scanning;            /* our call scan */
static uint16_t scan_interval;   /* its interval, 0.625 ms */
static bool auto_on;             /* bt_conn_le_create_auto pending */
static bool auto_fast;           /* and it scans fast (eq_rescan_fast()) */
static atomic_t unmade;          /* a link with a bonded remote was not made */
static atomic_t unmade_at;       /* and when that was known, ms */
static bool create_on;           /* a bt_conn_le_create pending */
static struct bt_conn *creating;
static bt_addr_le_t called;      /* the last remote connected for its call */
static atomic_t call_link;       /* the newest link is that one */
static atomic_t called_no_key;   /* and it does not have its key any more */
static struct eq_again again;    /* or it has, and wants a new one; under eq_lock() */
static bt_addr_le_t listed[MAX_REMOTES];
static uint8_t n_listed;
/* Reconnected remotes that have not encrypted yet, by connection index, and since when */
static atomic_t waiting;
static uint32_t since[CONFIG_BT_MAX_CONN];

/* CONFIG_EQUIPMENT_BLE_REMOTE_TIMES, `eq times`: uptime, ms. Words, as the Bluetooth
 * host's thread writes some and the shell reads them all. */
#if defined(CONFIG_EQUIPMENT_BLE_REMOTE_TIMES)
static struct {
	atomic_t scan;           /* the newest scan for bonded remotes began */
	atomic_t link;           /* the newest link with a bonded remote */
	atomic_t link_scan;      /* the scan that found it */
	atomic_t secured;        /* 0: not yet */
	atomic_t links;
	atomic_t not_made;       /* links that the remote never answered on */
	atomic_t ended;          /* the newest end of a link, and why */
	atomic_t reason;
} times;

static void stamp(atomic_t *t)
{
	atomic_set(t, (atomic_val_t)k_uptime_get_32());
}

static void stamp_scan(void)
{
	stamp(&times.scan);
}

static void stamp_link(void)
{
	atomic_set(&times.link_scan, atomic_get(&times.scan));
	atomic_clear(&times.secured);
	stamp(&times.link);
	atomic_inc(&times.links);
}

static void stamp_secured(void)
{
	stamp(&times.secured);
}

static void stamp_ended(uint8_t reason)
{
	if (reason == BT_HCI_ERR_CONN_FAIL_TO_ESTAB) {
		atomic_inc(&times.not_made);
	}
	stamp(&times.ended);
	atomic_set(&times.reason, reason);
}
#else
static inline void stamp_scan(void)
{
}

static inline void stamp_link(void)
{
}

static inline void stamp_secured(void)
{
}

static inline void stamp_ended(uint8_t reason)
{
	ARG_UNUSED(reason);
}
#endif

static const struct bt_le_conn_param *conn_param(void)
{
	static const struct bt_le_conn_param p = BT_LE_CONN_PARAM_INIT(6, 6, 0, 400);

	return &p;
}

/* ── The call (a remote window) ─────────────────────────────────────────── */

static void addr7(uint8_t out[7], const bt_addr_le_t *addr)
{
	out[0] = addr->type;
	memcpy(&out[1], addr->a.val, 6);
}

/* The slot stays, and is the one the new pairing gets. */
static void drop_bond(const bt_addr_le_t *addr)
{
	uint8_t a[7];
	int rc;

	addr7(a, addr);
	rc = radiant_ble_ecomp_svc_renew_bond(a);
	if (rc != 0) {
		LOG_WRN("BLE remote: old bond not deleted (%d)", rc);
	}
}

static void on_scan(const bt_addr_le_t *addr, int8_t rssi, uint8_t adv_type,
		    struct net_buf_simple *buf)
{
	uint8_t a[7];

	ARG_UNUSED(rssi);
	if (adv_type != BT_GAP_ADV_TYPE_ADV_IND || !eq_call_parse(buf->data, buf->len)) {
		return;
	}
	addr7(a, addr);
	(void)eq_lock();
	eq_call_heard(&call, k_uptime_get(), a);
	eq_unlock();
}

static void scan_stop(void)
{
	if (scanning) {
		(void)bt_le_scan_stop();
		scanning = false;
	}
}

static void auto_stop(void)
{
	if (auto_on) {
		(void)bt_conn_create_auto_stop();
		auto_on = false;
	}
}

static void window_step(int64_t now)
{
	uint8_t a[7];
	enum eq_call_verdict v;
	bool anew;
	uint16_t want;
	int rc;

	auto_stop();
	if (create_on) {
		return;
	}
	(void)eq_lock();
	if (!scanning) {
		eq_call_reset(&call);
	}
	want = eq_call_scan_interval(&call);
	eq_unlock();
	if (scanning && want != scan_interval) {
		scan_stop();            /* the calls collected so far stay */
	}
	if (!scanning) {
		rc = bt_le_scan_start(BT_LE_SCAN_PARAM(BT_LE_SCAN_TYPE_PASSIVE,
						       BT_LE_SCAN_OPT_NONE, want,
						       EQ_CALL_SCAN_WINDOW),
				      on_scan);
		scanning = rc == 0;
		scan_interval = want;
		if (rc != 0) {
			LOG_WRN("BLE remote: scan %d", rc);
		}
		return;
	}
	(void)eq_lock();
	v = eq_call_decide(&call, now, a);
	anew = v == EQ_CALL_TAKE &&
	       eq_again_take(&again, now, glue->core.window_until - now, a);
	eq_unlock();
	if (v == EQ_CALL_TWO) {
		/* OWNER-PENDING: 5.5 has the component show *failed* and the
		 * rider try again; the window's light is the core's, so this
		 * only takes neither and goes on collecting. */
		LOG_WRN("BLE remote: two remotes called; taking neither");
		return;
	}
	if (v == EQ_CALL_TAKE) {
		bt_addr_le_t peer = { .type = a[0] };

		memcpy(peer.a.val, &a[1], 6);
		scan_stop();
		if (anew) {
			/* as late as this: a call that is not heard again
			 * leaves the old pairing as it was */
			LOG_INF("BLE remote: a bonded remote calls: paired anew");
			drop_bond(&peer);
		}
		rc = bt_conn_le_create(&peer,
				       BT_CONN_LE_CREATE_PARAM(BT_CONN_LE_OPT_NONE,
							       EQ_CALL_SCAN_INTERVAL_FAST,
							       EQ_CALL_SCAN_WINDOW),
				       conn_param(), &creating);
		create_on = rc == 0;
		if (rc != 0) {
			LOG_WRN("BLE remote: connect %d", rc);
		}
	}
}

/* ── Reconnecting the bonded remotes ────────────────────────────────────── */

struct want {
	uint8_t slot_addr[MAX_REMOTES][6];
	uint8_t n_slots;
	bt_addr_le_t addr[MAX_REMOTES];
	uint8_t n;
};

static void bond_one(const struct bt_bond_info *info, void *user)
{
	struct want *w = user;

	for (uint8_t i = 0; i < w->n_slots && w->n < MAX_REMOTES; i++) {
		if (memcmp(info->addr.a.val, w->slot_addr[i], 6) == 0) {
			w->addr[w->n++] = info->addr;
			return;
		}
	}
}

static void connected_one(struct bt_conn *c, void *user)
{
	struct want *w = user;
	const bt_addr_le_t *dst = bt_conn_get_dst(c);

	for (uint8_t i = 0; i < w->n; i++) {
		if (bt_addr_le_eq(&w->addr[i], dst)) {
			w->addr[i] = w->addr[--w->n];
			return;
		}
	}
}

static void reconnect_step(void)
{
	struct want w = { 0 };
	struct bt_conn_le_create_param cp =
		BT_CONN_LE_CREATE_PARAM_INIT(BT_CONN_LE_OPT_NONE, SCAN_INTERVAL, SCAN_WINDOW);
	bool fast = eq_rescan_fast(k_uptime_get_32(), (uint32_t)atomic_get(&unmade_at),
				   atomic_get(&unmade) != 0);
	int rc;

	scan_stop();
	if (create_on) {
		return;
	}
	/* the rider BLE slots: the remotes */
	(void)eq_lock();
	for (uint8_t i = 0; i < glue->core.cfg.table_size && w.n_slots < MAX_REMOTES; i++) {
		const struct radiant_act_slot *s = &glue->core.slots[i];

		if (s->used && s->transport == RADIANT_ACT_TRANSPORT_BLE &&
		    s->role == RADIANT_ACT_ROLE_RIDER) {
			memcpy(w.slot_addr[w.n_slots++], s->address, 6);
		}
	}
	eq_unlock();
	bt_foreach_bond(BT_ID_DEFAULT, bond_one, &w);
	bt_conn_foreach(BT_CONN_TYPE_LE, connected_one, &w);
	/* the same list as before and already waiting: nothing to do */
	if (!fast) {
		atomic_clear(&unmade);  /* before the ms counter comes round */
	}
	if (auto_on && fast == auto_fast && w.n == n_listed &&
	    memcmp(w.addr, listed, sizeof(listed[0]) * w.n) == 0) {
		return;
	}
	auto_stop();
	n_listed = w.n;
	memcpy(listed, w.addr, sizeof(listed[0]) * w.n);
	if (w.n == 0u) {
		return;
	}
	(void)bt_le_filter_accept_list_clear();
	for (uint8_t i = 0; i < w.n; i++) {
		(void)bt_le_filter_accept_list_add(&w.addr[i]);
	}
	if (fast) {
		cp.interval = EQ_CALL_SCAN_INTERVAL_FAST;
		cp.window = EQ_CALL_SCAN_WINDOW;
	}
	auto_fast = fast;
	rc = bt_conn_le_create_auto(&cp, conn_param());
	auto_on = rc == 0;
	if (rc == 0) {
		stamp_scan();
	}
	if (rc != 0 && rc != -EALREADY) {
		LOG_WRN("BLE remote: auto connect %d", rc);
	}
}

/* ── The work item and the connection callbacks ─────────────────────────── */

static void insecure_one(struct bt_conn *c, void *user)
{
	uint8_t i = bt_conn_index(c);

	ARG_UNUSED(user);
	if (atomic_test_bit(&waiting, i) && k_uptime_get_32() - since[i] >= SECURE_MS) {
		atomic_clear_bit(&waiting, i);
		LOG_WRN("BLE remote: not encrypted in time");
		(void)bt_conn_disconnect(c, BT_HCI_ERR_AUTH_FAIL);
	}
}

static void tick_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(tick, tick_fn);

static void tick_fn(struct k_work *w)
{
	bool window;
	int64_t now = k_uptime_get();

	ARG_UNUSED(w);
	if (atomic_clear(&called_no_key) != 0) {
		/* it forgot this component, and calls it: a new pairing
		 * (5.5). This ends the link; its call is heard again. The
		 * slot stays, and is the one it gets. */
		LOG_INF("BLE remote: a remote without its key: paired anew");
		drop_bond(&called);
	}
	bt_conn_foreach(BT_CONN_TYPE_LE, insecure_one, NULL);
	(void)eq_lock();
	window = glue->core.window == RADIANT_ACT_WINDOW_REMOTE &&
		 glue->core.now < glue->core.window_until;
	if (!window) {
		eq_again_reset(&again);
	}
	eq_unlock();
	if (window) {
		window_step(now);
	} else {
		reconnect_step();
	}
	(void)k_work_schedule(&tick, K_MSEC(TICK_MS));
}

static void on_connected(struct bt_conn *c, uint8_t err)
{
	struct bt_conn_info info;
	bool by_call = false;

	if (creating != NULL && c == creating) {
		bt_addr_le_copy(&called, bt_conn_get_dst(c));
		bt_conn_unref(creating);
		creating = NULL;
		create_on = false;
		by_call = true;
	}
	if (bt_conn_get_info(c, &info) != 0 || info.role != BT_CONN_ROLE_CENTRAL) {
		return;
	}
	if (err != 0u) {
		/* a create that failed or was stopped */
		auto_on = false;
		return;
	}
	auto_on = false; /* the automatic connection ends with its link */
	n_listed = 0u;
	atomic_set(&call_link, by_call ? 1 : 0);
	if (by_call) {
		uint8_t a[7];

		addr7(a, &called);
		(void)eq_lock();
		eq_again_linked(&again, bt_conn_index(c), a,
				bt_le_bond_exists(BT_ID_DEFAULT, &called));
		eq_unlock();
	}
	if (!by_call) { /* a new pairing has the host's own time limit, 30 s */
		stamp_link();
		since[bt_conn_index(c)] = k_uptime_get_32();
		atomic_set_bit(&waiting, bt_conn_index(c));
	}
	if (bt_conn_set_security(c, BT_SECURITY_L2) != 0) {
		(void)bt_conn_disconnect(c, BT_HCI_ERR_AUTH_FAIL);
	}
	(void)k_work_reschedule(&tick, K_NO_WAIT);
}

static void on_disconnected(struct bt_conn *c, uint8_t reason)
{
	if (atomic_test_and_clear_bit(&waiting, bt_conn_index(c)) &&
	    reason == BT_HCI_ERR_CONN_FAIL_TO_ESTAB) {
		atomic_set(&unmade_at, (atomic_val_t)k_uptime_get_32());
		atomic_set(&unmade, 1);
	}
	stamp_ended(reason);
	(void)eq_lock();
	eq_again_ended(&again, k_uptime_get(), bt_conn_index(c), reason);
	eq_unlock();
	n_listed = 0u;
	(void)k_work_reschedule(&tick, K_MSEC(10));
}

/* A remote that has not the key: nobody else ends the link, and it would stay,
 * not encrypted, for as long as the remote does. */
static void on_security(struct bt_conn *c, bt_security_t level, enum bt_security_err err)
{
	struct bt_conn_info info;

	if (err == BT_SECURITY_ERR_SUCCESS && level >= BT_SECURITY_L2) {
		if (atomic_test_and_clear_bit(&waiting, bt_conn_index(c))) {
			stamp_secured();
		}
		(void)eq_lock();
		eq_again_secured(&again, k_uptime_get(), bt_conn_index(c));
		eq_unlock();
	}
	if (err == BT_SECURITY_ERR_SUCCESS || bt_conn_get_info(c, &info) != 0 ||
	    info.role != BT_CONN_ROLE_CENTRAL) {
		return;
	}
	LOG_WRN("BLE remote: not encrypted (%d)", err);
	if (err == BT_SECURITY_ERR_PIN_OR_KEY_MISSING && atomic_get(&call_link) != 0 &&
	    bt_addr_le_eq(bt_conn_get_dst(c), &called)) {
		atomic_set(&called_no_key, 1);
		(void)k_work_reschedule(&tick, K_NO_WAIT);
		return;
	}
	(void)bt_conn_disconnect(c, BT_HCI_ERR_AUTH_FAIL);
}

BT_CONN_CB_DEFINE(eq_ble_remote_cb) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
	.security_changed = on_security,
};

#if defined(CONFIG_EQUIPMENT_BLE_REMOTE_TIMES)
/* One line, that a script reads (tools/first_press_bench.py). */
static int cmd_times(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "remote link %u at %u of the scan at %u, secured %u; not made %u "
		    "now %u ms", (uint32_t)atomic_get(&times.links),
		    (uint32_t)atomic_get(&times.link), (uint32_t)atomic_get(&times.link_scan),
		    (uint32_t)atomic_get(&times.secured), (uint32_t)atomic_get(&times.not_made),
		    k_uptime_get_32());
	shell_print(sh, "the last link ended at %u, reason 0x%02x",
		    (uint32_t)atomic_get(&times.ended), (uint32_t)atomic_get(&times.reason));
	return 0;
}

SHELL_SUBCMD_ADD((eq), times, NULL, "when the newest link of a paired remote was made",
		 cmd_times, 1, 0);
#endif

int eq_ble_remote_start(struct eq_glue *g)
{
	glue = g;
	eq_call_reset(&call);
	(void)k_work_schedule(&tick, K_MSEC(TICK_MS));
	LOG_INF("BLE remote: central for BLE remotes");
	return 0;
}
