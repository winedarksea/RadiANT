/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_central.c - see radiant_ble_central.h.
 *
 * Thin GATT glue over the stock Zephyr host. All decisions about scanning
 * and the bonded reconnect are made in one place, kick_fn() on the system
 * workqueue, from flags the host callbacks set; the callbacks themselves only
 * record what happened. One mutex (recursive for its owner, so a host call
 * that calls back synchronously is safe) covers the peer table.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_ble_central.h>
#include <radiant/radiant_ble_decode.h>
#include <radiant/radiant_ble_source.h>

LOG_MODULE_REGISTER(radiant_ble_central, CONFIG_RADIANT_BLE_CENTRAL_LOG_LEVEL);

#define MAX_PEERS CONFIG_RADIANT_BLE_CENTRAL_MAX_PEERS
#define N_KINDS   RADIANT_BLE_SOURCE_KIND_COUNT

/* Every bond needs a peer slot, because the host keeps a bonded peer's
 * subscriptions in that slot's memory while it is disconnected. */
BUILD_ASSERT(CONFIG_BT_MAX_PAIRED <= MAX_PEERS,
	     "radiant_ble_central: CONFIG_BT_MAX_PAIRED must not exceed "
	     "CONFIG_RADIANT_BLE_CENTRAL_MAX_PEERS");
BUILD_ASSERT(CONFIG_BT_MAX_CONN >= MAX_PEERS,
	     "radiant_ble_central: CONFIG_BT_MAX_CONN must be at least "
	     "CONFIG_RADIANT_BLE_CENTRAL_MAX_PEERS");

#define MS_TO_SCAN_UNITS(ms) ((uint16_t)(((ms) * 1000u) / 625u))

#define UUID16_HRS  0x180Du
#define UUID16_CPS  0x1818u
#define UUID16_CSCS 0x1816u

struct sub {
	bool active; /* registered with the host */
	struct radiant_ble_source *src;
	struct bt_gatt_subscribe_params params;
	struct bt_gatt_discover_params ccc_disc;
};

struct peer {
	bool used;
	bool bonded;
	bool discovering;
	bool slowed;
	struct bt_conn *conn;
	bt_addr_le_t addr;
	uint16_t value_handle[N_KINDS]; /* found by discovery, 0 = absent */
	struct bt_gatt_discover_params disc;
	struct sub subs[N_KINDS];
};

static struct peer peers[MAX_PEERS];
static K_MUTEX_DEFINE(mtx);

static bool window_open;
static bool scanning;
static bool auto_running;
static bool accept_dirty;
static struct bt_conn *pending; /* our explicit bt_conn_le_create() */
/*
 * Connections forget_all() cancelled or disconnected before connected() had
 * seen them: our pending bt_conn_le_create(), and an auto-connect that
 * completed while forget_all() held the mutex (connected() was waiting on
 * it, so there was no peer entry to disconnect, and bt_conn_create_auto_stop()
 * no longer applied). connected() refuses each one, so none of them requests
 * security and bonds after the bonds were deleted. Each entry holds a
 * reference. While any is outstanding no new connection is created, so a
 * second forget_all() cannot race the first's leftovers.
 */
#define REFUSE_MAX (CONFIG_BT_MAX_CONN + 1)
static struct bt_conn *refused[REFUSE_MAX];

static bool refused_any(void)
{
	for (size_t i = 0u; i < REFUSE_MAX; i++) {
		if (refused[i] != NULL) {
			return true;
		}
	}
	return false;
}

static bool refused_has(const struct bt_conn *conn)
{
	for (size_t i = 0u; i < REFUSE_MAX; i++) {
		if (refused[i] == conn) {
			return true;
		}
	}
	return false;
}

/* Takes over the caller's reference. False (reference dropped) if full. */
static bool refuse_add(struct bt_conn *conn)
{
	for (size_t i = 0u; i < REFUSE_MAX; i++) {
		if (refused[i] == NULL) {
			refused[i] = conn;
			return true;
		}
	}
	bt_conn_unref(conn);
	return false;
}

/* True if conn was refused; its entry and reference are released. */
static bool refuse_take(struct bt_conn *conn)
{
	for (size_t i = 0u; i < REFUSE_MAX; i++) {
		if (refused[i] == conn) {
			bt_conn_unref(refused[i]);
			refused[i] = NULL;
			return true;
		}
	}
	return false;
}

static void kick_fn(struct k_work *w);
static K_WORK_DEFINE(kick_work, kick_fn);
static int scan_start(void);
static void window_end_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(window_end, window_end_fn);

static void kick(void)
{
	(void)k_work_submit(&kick_work);
}

static uint16_t kind_uuid(size_t k)
{
	return radiant_ble_source_char_uuid16((enum radiant_ble_source_kind)k);
}

static uint64_t now_us(void)
{
	return k_ticks_to_us_floor64(k_uptime_ticks());
}

/* ── Peer table ─────────────────────────────────────────────────────────── */

static bool peer_has_subs(const struct peer *p)
{
	for (size_t k = 0u; k < N_KINDS; k++) {
		if (p->subs[k].active) {
			return true;
		}
	}
	return false;
}

/* A slot is reusable once it holds no connection, no bond and no
 * subscription the host still links to. */
static bool peer_reusable(const struct peer *p)
{
	return !p->used ||
	       (p->conn == NULL && !p->bonded && !peer_has_subs(p));
}

static struct peer *peer_by_conn(const struct bt_conn *conn)
{
	for (size_t i = 0u; i < MAX_PEERS; i++) {
		if (peers[i].used && peers[i].conn == conn) {
			return &peers[i];
		}
	}
	return NULL;
}

static struct peer *peer_by_addr(const bt_addr_le_t *addr)
{
	for (size_t i = 0u; i < MAX_PEERS; i++) {
		if (peers[i].used && bt_addr_le_eq(&peers[i].addr, addr)) {
			return &peers[i];
		}
	}
	return NULL;
}

static struct sub *sub_by_params(const struct bt_gatt_subscribe_params *params,
				 struct peer **p_out, size_t *k_out)
{
	for (size_t i = 0u; i < MAX_PEERS; i++) {
		for (size_t k = 0u; k < N_KINDS; k++) {
			if (&peers[i].subs[k].params == params) {
				*p_out = &peers[i];
				*k_out = k;
				return &peers[i].subs[k];
			}
		}
	}
	return NULL;
}

static uint32_t connected_count(void)
{
	uint32_t n = 0u;

	for (size_t i = 0u; i < MAX_PEERS; i++) {
		if (peers[i].used && peers[i].conn != NULL) {
			n++;
		}
	}
	return n;
}

static void bond_unslotted(const struct bt_bond_info *info, void *user_data)
{
	uint32_t *n = user_data;

	if (peer_by_addr(&info->addr) == NULL) {
		(*n)++;
	}
}

/* Room for a NEW sensor: more reusable slots than bonds still waiting for
 * one (after a reboot a bond has no slot until it first reconnects, and it
 * must find one free when it does). */
static bool room_for_new(void)
{
	uint32_t reusable = 0u;
	uint32_t waiting = 0u;

	for (size_t i = 0u; i < MAX_PEERS; i++) {
		if (peer_reusable(&peers[i])) {
			reusable++;
		}
	}
	bt_foreach_bond(BT_ID_DEFAULT, bond_unslotted, &waiting);
	return reusable > waiting;
}

/* By identity, never through a kept handle: a detached source slot may have
 * been handed to another peer since (radiant_ble_source_forget_identity()). */
static void forget_sources(struct peer *p)
{
	if (p->used) {
		radiant_ble_source_forget_identity(&p->addr);
	}
	for (size_t k = 0u; k < N_KINDS; k++) {
		p->subs[k].src = NULL;
	}
}

/* The handles are dropped here: once detached, a slot can be reused for
 * another peer, and on_subscribed() attaches again on the reconnect. */
static void detach_sources(struct peer *p)
{
	for (size_t k = 0u; k < N_KINDS; k++) {
		radiant_ble_source_detach(p->subs[k].src);
		p->subs[k].src = NULL;
	}
}

/* ── Accept list and the bonded reconnect ───────────────────────────────── */

struct bond_walk {
	uint32_t bonds;
	uint32_t missing;
	int err;
};

static void bond_add(const struct bt_bond_info *info, void *user_data)
{
	struct bond_walk *w = user_data;
	int rc = bt_le_filter_accept_list_add(&info->addr);

	w->bonds++;
	if (rc != 0 && w->err == 0) {
		w->err = rc;
	}
}

static void bond_count(const struct bt_bond_info *info, void *user_data)
{
	struct bond_walk *w = user_data;
	struct peer *p = peer_by_addr(&info->addr);

	w->bonds++;
	if (p == NULL || p->conn == NULL) {
		w->missing++;
	}
}

static void accept_list_rebuild(void)
{
	struct bond_walk w = { 0 };
	int rc;

	rc = bt_le_filter_accept_list_clear();
	if (rc != 0) {
		LOG_WRN("accept list clear failed (%d)", rc);
		return;
	}
	bt_foreach_bond(BT_ID_DEFAULT, bond_add, &w);
	if (w.err != 0) {
		LOG_WRN("accept list add failed (%d)", w.err);
		return;
	}
	accept_dirty = false;
	LOG_DBG("accept list: %u bonds", w.bonds);
}

static void kick_fn(struct k_work *w)
{
	struct bond_walk bw = { 0 };
	bool want_scan;
	bool want_auto;
	bool slot_free;
	int rc;

	ARG_UNUSED(w);
	k_mutex_lock(&mtx, K_FOREVER);

	bt_foreach_bond(BT_ID_DEFAULT, bond_count, &bw);
	slot_free = connected_count() < MAX_PEERS;
	want_scan = window_open && pending == NULL && !refused_any() &&
		    room_for_new();
	/* The controller scans for bonded sensors only while one is missing:
	 * with every bond connected this costs no radio time at all. */
	want_auto = !window_open && pending == NULL && !refused_any() &&
		    slot_free && bw.missing > 0u;

	if (scanning && !want_scan) {
		(void)bt_le_scan_stop();
		scanning = false;
	}
	if (auto_running && !want_auto) {
		rc = bt_conn_create_auto_stop();
		if (rc != 0 && rc != -EINVAL) {
			LOG_WRN("auto-connect stop failed (%d)", rc);
		}
		auto_running = false;
	}
	if (accept_dirty && !auto_running) {
		accept_list_rebuild();
	}

	if (want_scan && !scanning) {
		rc = scan_start();
		if (rc == 0) {
			scanning = true;
		} else {
			LOG_WRN("pairing scan failed to start (%d)", rc);
		}
	}
	if (want_auto && !auto_running && !accept_dirty) {
		rc = bt_conn_le_create_auto(
			BT_CONN_LE_CREATE_PARAM(
				BT_CONN_LE_OPT_NONE,
				MS_TO_SCAN_UNITS(CONFIG_RADIANT_BLE_CENTRAL_RECONNECT_INTERVAL_MS),
				MS_TO_SCAN_UNITS(CONFIG_RADIANT_BLE_CENTRAL_RECONNECT_WINDOW_MS)),
			BT_LE_CONN_PARAM_DEFAULT);
		if (rc == 0) {
			auto_running = true;
		} else {
			LOG_WRN("bonded reconnect failed to start (%d)", rc);
		}
	}

	k_mutex_unlock(&mtx);
}

/* ── Pairing window: the bounded scan ───────────────────────────────────── */

struct ad_match {
	bool found;
};

static bool ad_parse(struct bt_data *data, void *user_data)
{
	struct ad_match *m = user_data;

	if (data->type != BT_DATA_UUID16_SOME && data->type != BT_DATA_UUID16_ALL) {
		return true;
	}
	for (size_t i = 0u; i + 1u < data->data_len; i += 2u) {
		uint16_t u = (uint16_t)data->data[i] |
			     ((uint16_t)data->data[i + 1u] << 8);

		if (u == UUID16_HRS || u == UUID16_CPS || u == UUID16_CSCS) {
			m->found = true;
			return false;
		}
	}
	return true;
}

static void device_found(const bt_addr_le_t *addr, int8_t rssi, uint8_t type,
			 struct net_buf_simple *ad)
{
	struct ad_match m = { false };
	struct bt_conn *conn = NULL;
	int rc;

	ARG_UNUSED(rssi);
	/* Connectable advertising, or the scan response to it (where many
	 * sensors put their service list). */
	if (type != BT_GAP_ADV_TYPE_ADV_IND &&
	    type != BT_GAP_ADV_TYPE_ADV_DIRECT_IND &&
	    type != BT_GAP_ADV_TYPE_SCAN_RSP) {
		return;
	}
	bt_data_parse(ad, ad_parse, &m);
	if (!m.found) {
		return;
	}

	k_mutex_lock(&mtx, K_FOREVER);
	if (!window_open || !scanning || pending != NULL || refused_any() ||
	    (peer_by_addr(addr) != NULL && peer_by_addr(addr)->conn != NULL)) {
		k_mutex_unlock(&mtx);
		return;
	}
	(void)bt_le_scan_stop();
	scanning = false;
	rc = bt_conn_le_create(addr, BT_CONN_LE_CREATE_CONN,
			       BT_LE_CONN_PARAM_DEFAULT, &conn);
	if (rc == 0) {
		pending = conn; /* our reference, dropped in connected() */
	} else {
		LOG_WRN("connect failed (%d)", rc);
	}
	k_mutex_unlock(&mtx);
	if (rc != 0) {
		kick();
	}
}

static int scan_start(void)
{
	struct bt_le_scan_param param = {
		.type = BT_LE_SCAN_TYPE_ACTIVE,
		.options = BT_LE_SCAN_OPT_FILTER_DUPLICATE,
		.interval = MS_TO_SCAN_UNITS(CONFIG_RADIANT_BLE_CENTRAL_SCAN_INTERVAL_MS),
		.window = MS_TO_SCAN_UNITS(CONFIG_RADIANT_BLE_CENTRAL_SCAN_WINDOW_MS),
	};

	return bt_le_scan_start(&param, device_found);
}

static void window_end_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	radiant_ble_central_pair_window_close();
}

int radiant_ble_central_pair_window_open(uint32_t seconds)
{
	bool room;

	if (seconds == 0u || seconds > 600u) {
		return -EINVAL;
	}
	k_mutex_lock(&mtx, K_FOREVER);
	room = room_for_new();
	if (room) {
		window_open = true;
	}
	k_mutex_unlock(&mtx);
	if (!room) {
		return -ENOSPC;
	}
	(void)k_work_reschedule(&window_end, K_SECONDS(seconds));
	LOG_INF("pairing window open for %u s", seconds);
	kick();
	return 0;
}

void radiant_ble_central_pair_window_close(void)
{
	(void)k_work_cancel_delayable(&window_end);
	k_mutex_lock(&mtx, K_FOREVER);
	window_open = false;
	k_mutex_unlock(&mtx);
	kick();
}

/* ── Discovery and subscription ─────────────────────────────────────────── */

static uint8_t on_notify(struct bt_conn *conn,
			 struct bt_gatt_subscribe_params *params,
			 const void *data, uint16_t length)
{
	struct peer *p;
	struct sub *s;
	size_t k;

	ARG_UNUSED(conn);
	k_mutex_lock(&mtx, K_FOREVER);
	s = sub_by_params(params, &p, &k);
	if (s == NULL) {
		k_mutex_unlock(&mtx);
		return BT_GATT_ITER_STOP;
	}
	if (data == NULL) {
		/* The host dropped the subscription (an unbonded peer's
		 * disconnect, or a bond deleted). */
		s->active = false;
		k_mutex_unlock(&mtx);
		return BT_GATT_ITER_STOP;
	}
	if (s->src != NULL) {
		(void)radiant_ble_source_on_notify(s->src, kind_uuid(k), data,
						   length, now_us());
	}
	k_mutex_unlock(&mtx);
	return BT_GATT_ITER_CONTINUE;
}

/* The CCC write's answer: on the first subscribe and, for a bonded peer, on
 * every reconnect (BT_GATT_AUTO_RESUBSCRIBE calls it unprompted). */
static void on_subscribed(struct bt_conn *conn, uint8_t err,
			  struct bt_gatt_subscribe_params *params)
{
	struct peer *p;
	struct sub *s;
	size_t k;
	bool slow = false;

	k_mutex_lock(&mtx, K_FOREVER);
	s = sub_by_params(params, &p, &k);
	if (s == NULL || p->conn != conn) {
		k_mutex_unlock(&mtx);
		return;
	}
	if (err != 0u) {
		LOG_WRN("subscribe to 0x%04x failed (ATT 0x%02x)",
			kind_uuid(k), err);
		k_mutex_unlock(&mtx);
		return;
	}
	if (params->value != 0u) {
		s->src = radiant_ble_source_attach(&p->addr,
						   (enum radiant_ble_source_kind)k);
		if (s->src == NULL) {
			LOG_WRN("no source for 0x%04x (binding table full?)",
				kind_uuid(k));
		}
		if (!p->slowed) {
			p->slowed = true;
			slow = true;
		}
	}
	k_mutex_unlock(&mtx);

	if (slow) {
		int rc = bt_conn_le_param_update(
			conn,
			BT_LE_CONN_PARAM(CONFIG_RADIANT_BLE_CENTRAL_CONN_INTERVAL_UNITS,
					 CONFIG_RADIANT_BLE_CENTRAL_CONN_INTERVAL_UNITS,
					 0,
					 CONFIG_RADIANT_BLE_CENTRAL_SUPERVISION_TIMEOUT_10MS));

		if (rc != 0) {
			LOG_WRN("connection interval update failed (%d)", rc);
		}
	}
}

static void subscribe_found(struct peer *p)
{
	for (size_t k = 0u; k < N_KINDS; k++) {
		struct sub *s = &p->subs[k];
		int rc;

		if (p->value_handle[k] == 0u || s->active) {
			continue;
		}
		memset(&s->params, 0, sizeof(s->params));
		s->params.notify = on_notify;
		s->params.subscribe = on_subscribed;
		s->params.value_handle = p->value_handle[k];
		s->params.ccc_handle = BT_GATT_AUTO_DISCOVER_CCC_HANDLE;
		s->params.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
		s->params.disc_params = &s->ccc_disc;
		s->params.value = BT_GATT_CCC_NOTIFY;
		rc = bt_gatt_subscribe(p->conn, &s->params);
		if (rc == 0 || rc == -EALREADY) {
			s->active = true;
		} else {
			LOG_WRN("subscribe 0x%04x failed (%d)",
				kind_uuid(k), rc);
		}
	}
}

static uint8_t on_discover(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			   struct bt_gatt_discover_params *params)
{
	struct peer *p;
	bool none = true;

	k_mutex_lock(&mtx, K_FOREVER);
	p = peer_by_conn(conn);
	if (p == NULL) {
		k_mutex_unlock(&mtx);
		return BT_GATT_ITER_STOP;
	}

	if (attr != NULL) {
		const struct bt_gatt_chrc *chrc = attr->user_data;

		if (chrc->uuid->type == BT_UUID_TYPE_16 &&
		    (chrc->properties & BT_GATT_CHRC_NOTIFY) != 0u) {
			uint16_t u = BT_UUID_16(chrc->uuid)->val;

			for (size_t k = 0u; k < N_KINDS; k++) {
				if (u == kind_uuid(k) &&
				    p->value_handle[k] == 0u) {
					p->value_handle[k] = chrc->value_handle;
				}
			}
		}
		k_mutex_unlock(&mtx);
		return BT_GATT_ITER_CONTINUE;
	}

	/* Discovery complete. */
	p->discovering = false;
	for (size_t k = 0u; k < N_KINDS; k++) {
		if (p->value_handle[k] != 0u) {
			none = false;
		}
	}
	if (!none) {
		subscribe_found(p);
	}
	k_mutex_unlock(&mtx);

	if (none) {
		LOG_INF("no fitness measurement on this peer: disconnecting");
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
	return BT_GATT_ITER_STOP;
}

/* After the security procedure (whatever its outcome): the address is now
 * the identity address if the peer bonded, which is what the binding uuid is
 * derived from. A peer with live subscriptions (a bonded reconnect) needs no
 * discovery: the host resubscribes it. */
static void start_discovery(struct peer *p)
{
	int rc;

	if (p->discovering || peer_has_subs(p)) {
		return;
	}
	memset(p->value_handle, 0, sizeof(p->value_handle));
	memset(&p->disc, 0, sizeof(p->disc));
	p->disc.uuid = NULL;
	p->disc.func = on_discover;
	p->disc.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
	p->disc.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	p->disc.type = BT_GATT_DISCOVER_CHARACTERISTIC;
	rc = bt_gatt_discover(p->conn, &p->disc);
	if (rc == 0) {
		p->discovering = true;
	} else {
		LOG_WRN("discovery failed to start (%d)", rc);
	}
}

/* ── Connection callbacks ───────────────────────────────────────────────── */

static void connected(struct bt_conn *conn, uint8_t err)
{
	struct bt_conn_info info;
	const bt_addr_le_t *dst;
	struct peer *p = NULL;
	bool ours;
	int rc;

	if (bt_conn_get_info(conn, &info) != 0 || info.role != BT_CONN_ROLE_CENTRAL) {
		return;
	}

	k_mutex_lock(&mtx, K_FOREVER);
	if (refuse_take(conn)) {
		k_mutex_unlock(&mtx);
		if (err == 0u) {
			(void)bt_conn_disconnect(conn,
						 BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		}
		kick();
		return;
	}
	ours = (conn == pending);
	if (ours) {
		bt_conn_unref(pending);
		pending = NULL;
	} else {
		/* bt_conn_le_create_auto() ends with each connection, or
		 * failure, it makes. */
		auto_running = false;
	}
	if (err != 0u) {
		k_mutex_unlock(&mtx);
		kick();
		return;
	}

	dst = bt_conn_get_dst(conn);
	p = peer_by_addr(dst);
	if (p == NULL) {
		for (size_t i = 0u; i < MAX_PEERS; i++) {
			if (peer_reusable(&peers[i])) {
				p = &peers[i];
				memset(p, 0, sizeof(*p));
				p->used = true;
				bt_addr_le_copy(&p->addr, dst);
				break;
			}
		}
	}
	if (p == NULL || p->conn != NULL) {
		k_mutex_unlock(&mtx);
		LOG_WRN("no peer slot: disconnecting");
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		kick();
		return;
	}
	p->conn = bt_conn_ref(conn);
	p->bonded = bt_le_bond_exists(BT_ID_DEFAULT, dst);
	p->slowed = false;
	k_mutex_unlock(&mtx);

	/* Encrypts a bonded peer (and so lets the host resubscribe it) or
	 * bonds a new one, Just Works: no auth callbacks are registered. */
	rc = bt_conn_set_security(conn, BT_SECURITY_L2);
	if (rc != 0) {
		LOG_WRN("security request failed (%d): continuing without", rc);
		k_mutex_lock(&mtx, K_FOREVER);
		start_discovery(p);
		k_mutex_unlock(&mtx);
	}
	kick();
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	struct peer *p;

	k_mutex_lock(&mtx, K_FOREVER);
	/* A refused connection that connected() had already passed (one it
	 * was disconnecting itself, for want of a slot) ends here instead;
	 * left listed it would block new connections for good. */
	(void)refuse_take(conn);
	p = peer_by_conn(conn);
	if (p != NULL) {
		LOG_INF("sensor disconnected (0x%02x)", reason);
		detach_sources(p);
		bt_conn_unref(p->conn);
		p->conn = NULL;
		p->discovering = false;
		p->slowed = false;
		if (!p->bonded) {
			/* The host has dropped its subscriptions already
			 * (on_notify(NULL)); its sources are not coming back
			 * under this address. */
			forget_sources(p);
		}
	}
	k_mutex_unlock(&mtx);
	kick();
}

static void security_changed(struct bt_conn *conn, bt_security_t level,
			     enum bt_security_err err)
{
	struct peer *p;

	ARG_UNUSED(level);
	k_mutex_lock(&mtx, K_FOREVER);
	p = peer_by_conn(conn);
	if (p != NULL) {
		if (err != BT_SECURITY_ERR_SUCCESS) {
			LOG_WRN("security failed (%d): continuing without", err);
		}
		/* After pairing the host has resolved the peer to its
		 * identity address. */
		bt_addr_le_copy(&p->addr, bt_conn_get_dst(conn));
		start_discovery(p);
	}
	k_mutex_unlock(&mtx);
}

BT_CONN_CB_DEFINE(radiant_ble_central_conn_cb) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
};

static void pairing_complete(struct bt_conn *conn, bool bonded)
{
	struct peer *p;

	k_mutex_lock(&mtx, K_FOREVER);
	p = peer_by_conn(conn);
	if (p != NULL && bonded) {
		p->bonded = true;
		accept_dirty = true;
	}
	k_mutex_unlock(&mtx);
	kick();
}

static void bond_deleted(uint8_t id, const bt_addr_le_t *peer_addr)
{
	struct peer *p;

	ARG_UNUSED(id);
	k_mutex_lock(&mtx, K_FOREVER);
	p = peer_by_addr(peer_addr);
	if (p != NULL) {
		p->bonded = false;
		forget_sources(p);
	}
	accept_dirty = true;
	k_mutex_unlock(&mtx);
	kick();
}

static struct bt_conn_auth_info_cb auth_info_cb = {
	.pairing_complete = pairing_complete,
	.bond_deleted = bond_deleted,
};

/* ── Public ─────────────────────────────────────────────────────────────── */

int radiant_ble_central_init(void)
{
	int rc = bt_conn_auth_info_cb_register(&auth_info_cb);

	if (rc != 0 && rc != -EALREADY) {
		return rc;
	}
	k_mutex_lock(&mtx, K_FOREVER);
	accept_dirty = true;
	k_mutex_unlock(&mtx);
	kick();
	return 0;
}

uint32_t radiant_ble_central_connected(void)
{
	uint32_t n;

	k_mutex_lock(&mtx, K_FOREVER);
	n = connected_count();
	k_mutex_unlock(&mtx);
	return n;
}

static void refuse_unknown(struct bt_conn *conn, void *user_data)
{
	struct bt_conn_info info;

	ARG_UNUSED(user_data);
	if (bt_conn_get_info(conn, &info) != 0 ||
	    info.role != BT_CONN_ROLE_CENTRAL || peer_by_conn(conn) != NULL ||
	    refused_has(conn)) {
		return;
	}
	/* -ENOTCONN: the walk found a connection that is already down and
	 * kept alive only by someone's reference. Its disconnected() has run
	 * (or never will), so nothing would ever take a refusal back out, and
	 * a stuck entry stops scanning and bonded reconnects for good. Any
	 * other failure (no HCI buffer) leaves it connected: refuse it. */
	if (bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN) == -ENOTCONN) {
		return;
	}
	(void)refuse_add(bt_conn_ref(conn));
}

int radiant_ble_central_forget_all(void)
{
	int rc;

	radiant_ble_central_pair_window_close();

	k_mutex_lock(&mtx, K_FOREVER);
	if (auto_running) {
		(void)bt_conn_create_auto_stop();
		auto_running = false;
	}
	for (size_t i = 0u; i < MAX_PEERS; i++) {
		if (peers[i].used && peers[i].conn != NULL) {
			(void)bt_conn_disconnect(peers[i].conn,
						 BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		}
	}
	/* A connection we are still creating has no peer entry yet. The
	 * disconnect cancels it; if it completes first, connected() refuses
	 * it before it can request security and bond. */
	if (pending != NULL) {
		(void)bt_conn_disconnect(pending, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		(void)refuse_add(pending); /* our reference moves with it */
		pending = NULL;
	}
	/* And any connection we are central of that has no peer entry: an
	 * auto-connect that completed while we held the mutex, its
	 * connected() still waiting for it. */
	bt_conn_foreach(BT_CONN_TYPE_LE, refuse_unknown, NULL);
	/* bond_deleted() forgets each bonded peer's sources. */
	rc = bt_unpair(BT_ID_DEFAULT, BT_ADDR_LE_ANY);
	for (size_t i = 0u; i < MAX_PEERS; i++) {
		peers[i].bonded = false;
		forget_sources(&peers[i]);
	}
	accept_dirty = true;
	k_mutex_unlock(&mtx);
	kick();
	return rc;
}
