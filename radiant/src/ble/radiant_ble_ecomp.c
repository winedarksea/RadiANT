/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_ecomp.c - the Zephyr glue of the Equipment Component Service
 * on BLE (CONFIG_RADIANT_BLE_ECOMP): the GATT service of
 * docs/radiant-actuator.md section 23, the connection callbacks, the
 * radiant_ble_pairing hooks of 10.2 (bond to slot, LE Secure Connections
 * only, no silent eviction, revocation by bt_unpair) and the work item that
 * sends what radiant_ble_ecomp_core.c queued. See
 * <radiant/radiant_ble_ecomp.h>.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md
 * sections 10.2 and 23) and Zephyr's public Bluetooth host API. No ANT+
 * document was read.
 *
 * CONTEXTS. The GATT callbacks, connected, disconnected, security_changed
 * and the pairing hooks run on the Bluetooth RX thread; the application
 * calls the core from its own thread. Both hold `lock` (a k_mutex) around
 * every call into the core and the kernel-free half. Nothing is sent and no
 * bond is deleted while it is held: drain_work does that on the system work
 * queue, where bt_gatt_notify does not wait for a buffer (-ENOMEM: the
 * value is kept and retried).
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_act_strength.h>
#include <radiant/radiant_ble_ecomp.h>
#include <radiant/radiant_ble_pairing.h>

LOG_MODULE_DECLARE(radiant_ble_adv, CONFIG_RADIANT_BLE_LOG_LEVEL);

#define KIND   CONFIG_RADIANT_BLE_ECOMP_KIND
#define EXTRAS CONFIG_RADIANT_BLE_ECOMP_EXTRA_DATA
#define CHR(x) RADIANT_BLE_ECOMP_CHR_##x
#define ATT(x) RADIANT_BLE_ECOMP_ATT_##x

BUILD_ASSERT(RADIANT_BLE_ECOMP_LINKS >= CONFIG_BT_MAX_CONN,
	     "a link per connection");
BUILD_ASSERT(CONFIG_RADIANT_ACT_SLOTS <= CONFIG_BT_MAX_PAIRED - 1,
	     "10.3: the controller table is at most CONFIG_BT_MAX_PAIRED - 1 "
	     "(radiant_ble_pairing keeps one key slot spare)");

#define ECOMP_UUID(alias)                                                     \
	BT_UUID_DECLARE_128(BT_UUID_128_ENCODE(                                \
		RADIANT_BLE_ECOMP_UUID_W32(alias), RADIANT_BLE_ECOMP_UUID_W1,  \
		RADIANT_BLE_ECOMP_UUID_W2, RADIANT_BLE_ECOMP_UUID_W3,          \
		RADIANT_BLE_ECOMP_UUID_W48))

#define DATA_ALIAS RADIANT_BLE_ECOMP_ALIAS_DATA(KIND)

/* The connection parameters the component asks for when idle: its PPCP. */
#if defined(CONFIG_BT_GAP_PERIPHERAL_PREF_PARAMS)
#define IDLE_MIN     CONFIG_BT_PERIPHERAL_PREF_MIN_INT
#define IDLE_MAX     CONFIG_BT_PERIPHERAL_PREF_MAX_INT
#define IDLE_LATENCY CONFIG_BT_PERIPHERAL_PREF_LATENCY
#define IDLE_TIMEOUT CONFIG_BT_PERIPHERAL_PREF_TIMEOUT
#else   /* none: the interval is the central's, never asked for */
#define IDLE_MIN     0
#define IDLE_MAX     0
#define IDLE_LATENCY 0
#define IDLE_TIMEOUT 400
#endif

static K_MUTEX_DEFINE(lock);
static struct radiant_ble_ecomp ecomp;
static struct bt_conn *conns[CONFIG_BT_MAX_CONN];
/* Counts the connections each link index has carried: a message taken
 * from the queue for one connection is never sent on the next. */
static uint32_t conn_gen[CONFIG_BT_MAX_CONN];
/* Notifications of stored records the host holds: at most all of its
 * buffers but one, so a history transfer to a slow or lost link leaves one
 * for live values. A lost connection drops its callbacks: a new epoch
 * starts the count again. */
#define STORED_MAX MAX(CONFIG_BT_ATT_TX_COUNT - 1, 1)
static atomic_t stored_n;
static atomic_t stored_epoch;
static void (*adv_cb)(const uint8_t sd[RADIANT_BLE_ECOMP_ADV_LEN]);
static uint8_t adv_flags_sent = 0xFF;
static bool ready;

static void drain_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(drain_work, drain_fn);

static int64_t now_ms(void)
{
	return k_uptime_get();
}

/* The application's own lock of the core, when it has one. */
static void (*app_lock)(void);
static void (*app_unlock)(void);

void radiant_ble_ecomp_svc_set_lock(void (*lock_fn)(void), void (*unlock_fn)(void))
{
	app_lock = lock_fn;
	app_unlock = unlock_fn;
}

void radiant_ble_ecomp_svc_lock(void)
{
	if (app_lock != NULL) {
		app_lock();
	} else {
		(void)k_mutex_lock(&lock, K_FOREVER);
	}
}

void radiant_ble_ecomp_svc_unlock(void)
{
	if (app_unlock != NULL) {
		app_unlock();
	} else {
		(void)k_mutex_unlock(&lock);
	}
}

void radiant_ble_ecomp_svc_kick(void)
{
	(void)k_work_reschedule(&drain_work, K_NO_WAIT);
}

static void wake(void *user)
{
	ARG_UNUSED(user);
	radiant_ble_ecomp_svc_kick();
}

/* ── The service ────────────────────────────────────────────────────────── */

/* Levels per operation (10.2): 0, or the BT_GATT_ERR of a read of `chr`
 * on `conn`. Under the lock. */
static ssize_t access_err(struct bt_conn *conn, uint8_t chr)
{
	uint8_t att = radiant_ble_ecomp_access(&ecomp, bt_conn_index(conn),
					       chr, RADIANT_BLE_ECOMP_OP_READ);

	return att == ATT(OK) ? 0 : BT_GATT_ERR(att);
}

/* True when `conn` is at the level a subscription to `chr` needs: a
 * notification or indication goes only there (10.2). Without the lock
 * (it may run inside a send, which holds it, and the lock may be the
 * application's own non-recursive one): reads only constants. */
static bool level_ok(struct bt_conn *conn, uint8_t chr)
{
	return (uint8_t)bt_conn_get_security(conn) >=
	       radiant_ble_ecomp_level_needed(&ecomp, chr,
					      RADIANT_BLE_ECOMP_OP_SUBSCRIBE,
					      0xFFu);
}

static ssize_t read_feature(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			    void *buf, uint16_t len, uint16_t offset)
{
	static uint8_t value[CONFIG_RADIANT_BLE_ECOMP_FEATURE_MAX];
	static int n = -ENODEV;
	static const struct bt_conn *owner;
	ssize_t r;

	/* value is static and shared: it is copied out under the lock. One
	 * snapshot per Read Long (23.7: no torn value): taken at offset 0,
	 * and again only when another link reads. */
	radiant_ble_ecomp_svc_lock();
	r = access_err(conn, RADIANT_BLE_ECOMP_CHR_FEATURE);
	if (r != 0) {
		radiant_ble_ecomp_svc_unlock();
		return r;
	}
	if (offset == 0u || owner != conn || n < 0) {
		n = ready ? radiant_ble_ecomp_feature(&ecomp, value, sizeof(value))
			  : -ENODEV;
		owner = conn;
	}
	/* Read Long: the client reads on at offsets (23.7) */
	r = n < 0 ? BT_GATT_ERR(BT_ATT_ERR_UNLIKELY)
		  : bt_gatt_attr_read(conn, attr, buf, len, offset, value,
				      (uint16_t)n);
	radiant_ble_ecomp_svc_unlock();
	return r;
}

static ssize_t read_data(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			 void *buf, uint16_t len, uint16_t offset)
{
	uint8_t which = (uint8_t)(uintptr_t)attr->user_data;
	/* static (the RX stack is small), copied out under the lock */
	static uint8_t value[CONFIG_RADIANT_BLE_ECOMP_FEATURE_MAX];
	int n = 0;
	ssize_t r;

	radiant_ble_ecomp_svc_lock();
	r = access_err(conn, CHR(DATA) + which);
	if (r != 0) {
		radiant_ble_ecomp_svc_unlock();
		return r;
	}
	if (ready && ecomp.kind != NULL && ecomp.kind->data != NULL) {
		n = ecomp.kind->data(ecomp.kind->user, which, value, sizeof(value));
		n = MIN(n, (int)sizeof(value));
	}
	r = n < 0 ? BT_GATT_ERR(BT_ATT_ERR_UNLIKELY)
		  : bt_gatt_attr_read(conn, attr, buf, len, offset, value,
				      (uint16_t)n);
	radiant_ble_ecomp_svc_unlock();
	return r;
}

static ssize_t write_cp(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			const void *buf, uint16_t len, uint16_t offset,
			uint8_t flags);
static ssize_t write_racp(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			  const void *buf, uint16_t len, uint16_t offset,
			  uint8_t flags);

static void ccc_noop(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(value);
}

static uint8_t chr_of_ccc(const struct bt_gatt_attr *ccc);
static ssize_t ccc_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			 uint16_t value);
static bool ccc_match(struct bt_conn *conn, const struct bt_gatt_attr *attr);

/* The CCCD of every characteristic: its static permission (a write needs
 * level 2, 23.3), and the level per operation (10.2) checked on a write
 * that subscribes and on every broadcast notification. */
#define ECOMP_CCC(perm)                                                       \
	BT_GATT_CCC_MANAGED(((struct bt_gatt_ccc_managed_user_data[]){         \
		BT_GATT_CCC_MANAGED_USER_DATA_INIT(ccc_noop, ccc_write,        \
						   ccc_match)}),               \
			    perm)

#define DATA_CHAR(n, _)                                                       \
	BT_GATT_CHARACTERISTIC(ECOMP_UUID(DATA_ALIAS + 1 + (n)),               \
			       BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL,   \
			       NULL, (void *)(uintptr_t)(1 + (n))),            \
	ECOMP_CCC(BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),

BT_GATT_SERVICE_DEFINE(
	radiant_ecomp_svc,
	BT_GATT_PRIMARY_SERVICE(ECOMP_UUID(RADIANT_BLE_ECOMP_ALIAS_SERVICE)),

	BT_GATT_CHARACTERISTIC(ECOMP_UUID(RADIANT_BLE_ECOMP_ALIAS_FEATURE),
			       BT_GATT_CHRC_READ, BT_GATT_PERM_READ, read_feature,
			       NULL, NULL),

	/* 23.3 and 10.2: the write and its CCCD need level 2; level 4 and
	 * LE Secure Connections are checked in the handler */
	BT_GATT_CHARACTERISTIC(ECOMP_UUID(RADIANT_BLE_ECOMP_ALIAS_CP),
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_INDICATE,
			       BT_GATT_PERM_WRITE_ENCRYPT |
				       BT_GATT_PERM_PREPARE_WRITE,
			       NULL, write_cp, NULL),
	ECOMP_CCC(BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),

	/* 10.2: display (Status, Event, Data) needs level 2; Feature alone
	 * is open, for discovery before pairing */
	BT_GATT_CHARACTERISTIC(ECOMP_UUID(RADIANT_BLE_ECOMP_ALIAS_STATUS),
			       BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL, NULL,
			       NULL),
	ECOMP_CCC(BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),

	BT_GATT_CHARACTERISTIC(ECOMP_UUID(RADIANT_BLE_ECOMP_ALIAS_EVENT),
			       BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL, NULL,
			       NULL),
	ECOMP_CCC(BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),

	/* 23.6: the SIG Record Access Control Point, inside the service */
	BT_GATT_CHARACTERISTIC(BT_UUID_RECORD_ACCESS_CONTROL_POINT,
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_INDICATE,
			       BT_GATT_PERM_WRITE_ENCRYPT, NULL, write_racp, NULL),
	ECOMP_CCC(BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),

	/* 23.2: the kind's Data, then its extra characteristics */
	BT_GATT_CHARACTERISTIC(ECOMP_UUID(DATA_ALIAS),
			       BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ_ENCRYPT, read_data, NULL,
			       (void *)(uintptr_t)0),
	ECOMP_CCC(BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),
	LISTIFY(EXTRAS, DATA_CHAR, ())
);

/* By UUID, not by index: inserting a characteristic cannot repoint one. */
#define ECOMP_UUID_INIT(alias)                                                \
	BT_UUID_INIT_128(BT_UUID_128_ENCODE(                                   \
		RADIANT_BLE_ECOMP_UUID_W32(alias), RADIANT_BLE_ECOMP_UUID_W1,  \
		RADIANT_BLE_ECOMP_UUID_W2, RADIANT_BLE_ECOMP_UUID_W3,          \
		RADIANT_BLE_ECOMP_UUID_W48))

static const struct bt_uuid_128 chr_uuid[CHR(COUNT)] = {
	[CHR(CP)] = ECOMP_UUID_INIT(RADIANT_BLE_ECOMP_ALIAS_CP),
	[CHR(STATUS)] = ECOMP_UUID_INIT(RADIANT_BLE_ECOMP_ALIAS_STATUS),
	[CHR(EVENT)] = ECOMP_UUID_INIT(RADIANT_BLE_ECOMP_ALIAS_EVENT),
	[CHR(DATA)] = ECOMP_UUID_INIT(DATA_ALIAS),
	[CHR(DATA_X1)] = ECOMP_UUID_INIT(DATA_ALIAS + 1),
	[CHR(DATA_X2)] = ECOMP_UUID_INIT(DATA_ALIAS + 2),
	[CHR(DATA_X3)] = ECOMP_UUID_INIT(DATA_ALIAS + 3),
};

static const struct bt_gatt_attr *chr_attr(uint8_t chr)
{
	static const struct bt_gatt_attr *cached[CHR(COUNT)];

	if (chr >= CHR(COUNT)) {
		return NULL;
	}
	if (cached[chr] == NULL) {
		cached[chr] = bt_gatt_find_by_uuid(
			radiant_ecomp_svc.attrs, radiant_ecomp_svc.attr_count,
			chr == CHR(RACP) ? BT_UUID_RECORD_ACCESS_CONTROL_POINT
					 : &chr_uuid[chr].uuid);
	}
	return cached[chr];
}

static bool indicates(uint8_t chr)
{
	return chr == CHR(CP) || chr == CHR(RACP);
}

/* The characteristic a CCCD belongs to (its value attribute is the one
 * before it), or CHR(COUNT). */
static uint8_t chr_of_ccc(const struct bt_gatt_attr *ccc)
{
	for (uint8_t c = 0; c < CHR(COUNT); c++) {
		const struct bt_gatt_attr *a = chr_attr(c);

		if (a != NULL && a == ccc - 1) {
			return c;
		}
	}
	return CHR(COUNT);
}

static ssize_t ccc_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			 uint16_t value)
{
	uint8_t chr = chr_of_ccc(attr);
	uint8_t att = ATT(OK);

	/* turning off is always allowed */
	if (value != 0u && chr < CHR(COUNT)) {
		radiant_ble_ecomp_svc_lock();
		att = radiant_ble_ecomp_access(&ecomp, bt_conn_index(conn), chr,
					       RADIANT_BLE_ECOMP_OP_SUBSCRIBE);
		radiant_ble_ecomp_svc_unlock();
	}
	return att == ATT(OK) ? (ssize_t)sizeof(value) : BT_GATT_ERR(att);
}

static bool ccc_match(struct bt_conn *conn, const struct bt_gatt_attr *attr)
{
	uint8_t chr = chr_of_ccc(attr);

	return chr >= CHR(COUNT) || level_ok(conn, chr);
}

/* ── Links ──────────────────────────────────────────────────────────────── */

static void link_view(struct bt_conn *conn, uint8_t link)
{
	struct bt_conn_info info;
	const bt_addr_le_t *dst = bt_conn_get_dst(conn);
	bool bonded = bt_le_bond_exists(BT_ID_DEFAULT, dst);

	if (bt_conn_get_info(conn, &info) != 0) {
		return;
	}
	if (!ecomp.links[link].used) {
		radiant_ble_ecomp_connected(&ecomp, link, dst->a.val, bonded);
	}
	memcpy(ecomp.links[link].address, dst->a.val, 6);
	radiant_ble_ecomp_mtu(&ecomp, link, bt_gatt_get_mtu(conn));
	radiant_ble_ecomp_interval(&ecomp, link,
				   (uint16_t)(info.le.interval_us / 1250u));
	radiant_ble_ecomp_security(&ecomp, link, (uint8_t)info.security.level,
				   (info.security.flags & BT_SECURITY_FLAG_SC) != 0,
				   bonded);
	for (uint8_t c = CHR(CP); c <= CHR(RACP); c++) {
		const struct bt_gatt_attr *a = chr_attr(c);

		radiant_ble_ecomp_subscribe(
			&ecomp, link, c,
			a != NULL && bt_gatt_is_subscribed(conn, a,
							   indicates(c)
								   ? BT_GATT_CCC_INDICATE
								   : BT_GATT_CCC_NOTIFY));
	}
}

static void on_connected(struct bt_conn *conn, uint8_t err)
{
	uint8_t link = bt_conn_index(conn);

	if (err != 0u || link >= CONFIG_BT_MAX_CONN) {
		return;
	}
	radiant_ble_ecomp_svc_lock();
	if (conns[link] != NULL) {
		bt_conn_unref(conns[link]);
	}
	conns[link] = bt_conn_ref(conn);
	conn_gen[link]++;
	ecomp.links[link].used = false;
	link_view(conn, link);
	radiant_ble_ecomp_svc_unlock();
	radiant_ble_ecomp_svc_kick(); /* its time without encryption starts */
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	uint8_t link = bt_conn_index(conn);

	ARG_UNUSED(reason);
	if (link >= CONFIG_BT_MAX_CONN) {
		return;
	}
	radiant_ble_ecomp_svc_lock();
	if (ready) {
		radiant_ble_ecomp_disconnected(&ecomp, now_ms(), link);
	} else {
		ecomp.links[link].used = false;
	}
	if (conns[link] != NULL) {
		bt_conn_unref(conns[link]);
		conns[link] = NULL;
	}
	conn_gen[link]++;
	(void)atomic_inc(&stored_epoch);
	(void)atomic_set(&stored_n, 0);
	radiant_ble_ecomp_svc_unlock();
	radiant_ble_ecomp_svc_kick();
}

static void on_security_changed(struct bt_conn *conn, bt_security_t level,
				enum bt_security_err err)
{
	uint8_t link = bt_conn_index(conn);

	ARG_UNUSED(level);
	ARG_UNUSED(err);
	if (link >= CONFIG_BT_MAX_CONN) {
		return;
	}
	radiant_ble_ecomp_svc_lock();
	link_view(conn, link);
	radiant_ble_ecomp_svc_unlock();
}

static void on_param_updated(struct bt_conn *conn, uint16_t interval,
			     uint16_t latency, uint16_t timeout)
{
	uint8_t link = bt_conn_index(conn);

	ARG_UNUSED(latency);
	ARG_UNUSED(timeout);
	if (link >= CONFIG_BT_MAX_CONN) {
		return;
	}
	radiant_ble_ecomp_svc_lock();
	radiant_ble_ecomp_interval(&ecomp, link, interval);
	radiant_ble_ecomp_svc_unlock();
	radiant_ble_ecomp_svc_kick();
}

BT_CONN_CB_DEFINE(radiant_ble_ecomp_conn_cb) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
	.le_param_updated = on_param_updated,
	.security_changed = on_security_changed,
};

/* 23.2: a value longer than 20 bytes (the tire's Data) is notified only on
 * a link whose ATT_MTU holds it; the exchange tells the kernel-free half. */
static void on_mtu_updated(struct bt_conn *conn, uint16_t tx, uint16_t rx)
{
	uint8_t link = bt_conn_index(conn);

	ARG_UNUSED(tx);
	ARG_UNUSED(rx);
	if (link >= CONFIG_BT_MAX_CONN) {
		return;
	}
	radiant_ble_ecomp_svc_lock();
	radiant_ble_ecomp_mtu(&ecomp, link, bt_gatt_get_mtu(conn));
	radiant_ble_ecomp_svc_unlock();
}

static struct bt_gatt_cb gatt_cb = {
	.att_mtu_updated = on_mtu_updated,
};
static bool gatt_cb_registered;

/* ── Writes ─────────────────────────────────────────────────────────────── */

static ssize_t write_chr(struct bt_conn *conn, uint8_t chr, const void *buf,
			 uint16_t len, uint16_t offset, uint8_t flags)
{
	uint8_t link = bt_conn_index(conn);
	uint8_t att;

	/* a long write (Add Controller, 11 #33): the host keeps the
	 * prepared parts and hands the whole value over at execute */
	if (flags & BT_GATT_WRITE_FLAG_PREPARE) {
		return 0;
	}
	if (offset != 0u) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}
	if (link >= CONFIG_BT_MAX_CONN) {
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}
	radiant_ble_ecomp_svc_lock();
	if (!ready) {
		radiant_ble_ecomp_svc_unlock();
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}
	link_view(conn, link);
	att = radiant_ble_ecomp_write(&ecomp, now_ms(), link, chr, buf, len);
	radiant_ble_ecomp_svc_unlock();
	if (att != RADIANT_BLE_ECOMP_ATT_OK) {
		return BT_GATT_ERR(att);
	}
	return len;
}

static ssize_t write_cp(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			const void *buf, uint16_t len, uint16_t offset,
			uint8_t flags)
{
	ARG_UNUSED(attr);
	return write_chr(conn, CHR(CP), buf, len, offset, flags);
}

static ssize_t write_racp(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			  const void *buf, uint16_t len, uint16_t offset,
			  uint8_t flags)
{
	ARG_UNUSED(attr);
	return write_chr(conn, CHR(RACP), buf, len, offset, flags);
}

/* ── Sending ────────────────────────────────────────────────────────────── */

#define IND_N 4
static struct {
	struct bt_gatt_indicate_params p;
	uint8_t data[RADIANT_BLE_ECOMP_VALUE_MAX];
} ind[IND_N];
/* bit i: ind[i] in flight. Indications go to one link each (CP, RACP),
 * so destroy runs once per send. */
static atomic_t ind_busy;

static void ind_destroy(struct bt_gatt_indicate_params *params)
{
	for (int i = 0; i < IND_N; i++) {
		if (&ind[i].p == params) {
			atomic_clear_bit(&ind_busy, i);
		}
	}
	radiant_ble_ecomp_svc_kick();
}

static void stored_sent(struct bt_conn *conn, void *user_data)
{
	ARG_UNUSED(conn);
	if ((atomic_val_t)(intptr_t)user_data == atomic_get(&stored_epoch)) {
		(void)atomic_dec(&stored_n);
		radiant_ble_ecomp_svc_kick();
	}
}

static int send_stored(struct bt_conn *conn, const struct bt_gatt_attr *attr,
		       const struct radiant_ble_ecomp_msg *m)
{
	struct bt_gatt_notify_params p = {
		.attr = attr,
		.data = m->data,
		.len = m->len,
		.func = stored_sent,
		.user_data = (void *)(intptr_t)atomic_get(&stored_epoch),
	};
	int err;

	if (atomic_get(&stored_n) >= STORED_MAX) {
		return -EAGAIN;   /* stored_sent kicks */
	}
	(void)atomic_inc(&stored_n);
	err = bt_gatt_notify_cb(conn, &p);
	if (err != 0) {
		(void)atomic_dec(&stored_n);
	}
	return err == -ENOMEM ? -EAGAIN : (err != 0 ? -EIO : 0);
}

/* The connection of a message taken for link index `link` while it carried
 * connection number `gen`: referenced, or NULL when that connection is
 * gone (the message is dropped). Under the lock. */
static struct bt_conn *conn_of(uint8_t link, uint32_t gen)
{
	if (link >= CONFIG_BT_MAX_CONN || conns[link] == NULL ||
	    conn_gen[link] != gen) {
		return NULL;
	}
	return bt_conn_ref(conns[link]);
}

/* 0 sent (or dropped: nobody to send it to), -EAGAIN keep and retry, -EIO
 * a stored record's notification that cannot be sent.
 * `conn` is referenced (NULL: to every subscriber). */
static int send_one(struct bt_conn *conn, const struct radiant_ble_ecomp_msg *m)
{
	const struct bt_gatt_attr *attr = chr_attr(m->chr);
	int err;

	if (attr == NULL) {
		return radiant_ble_ecomp_is_stored(m) ? -EIO : 0;
	}
	/* a send to one link skips ccc_match: the level is checked here */
	if (conn != NULL &&
	    (!bt_gatt_is_subscribed(conn, attr,
				    indicates(m->chr) ? BT_GATT_CCC_INDICATE
						      : BT_GATT_CCC_NOTIFY) ||
	     !level_ok(conn, m->chr))) {
		return radiant_ble_ecomp_is_stored(m) ? -EIO : 0;
	}
	if (radiant_ble_ecomp_is_stored(m)) {
		return send_stored(conn, attr, m);
	}
	if (!indicates(m->chr)) {
		err = bt_gatt_notify(conn, attr, m->data, m->len);
		return err == -ENOMEM ? -EAGAIN : 0;
	}
	if (conn == NULL) {
		return 0; /* an indication always has its link */
	}
	for (int i = 0; i < IND_N; i++) {
		if (atomic_test_and_set_bit(&ind_busy, i)) {
			continue;
		}
		memcpy(ind[i].data, m->data, m->len);
		memset(&ind[i].p, 0, sizeof(ind[i].p));
		ind[i].p.attr = attr;
		ind[i].p.data = ind[i].data;
		ind[i].p.len = m->len;
		ind[i].p.destroy = ind_destroy;
		err = bt_gatt_indicate(conn, &ind[i].p);
		if (err != 0) {
			atomic_clear_bit(&ind_busy, i);
		}
		return err == -ENOMEM ? -EAGAIN : 0;
	}
	return -EAGAIN; /* every indication in flight: ind_destroy kicks */
}

struct find_bond {
	const uint8_t *val;
	bt_addr_le_t found;
	bool ok;
};

static void match_bond(const struct bt_bond_info *info, void *user)
{
	struct find_bond *f = user;

	if (!f->ok && memcmp(info->addr.a.val, f->val, 6) == 0) {
		f->found = info->addr;
		f->ok = true;
	}
}

/* A bond with no BLE slot behind it (ecomp.sweep): under this service
 * every bond is a slot's (hook_bonded refuses the rest). */
static void sweep_bond(const struct bt_bond_info *info, void *user)
{
	struct find_bond *f = user;

	if (!f->ok && radiant_act_ble_slot(ecomp.core, info->addr.a.val) < 0) {
		f->found = info->addr;
		f->ok = true;
	}
}

static void sweep(void)
{
	for (int i = 0; i < CONFIG_BT_MAX_PAIRED; i++) {
		struct find_bond f = { 0 };

		radiant_ble_ecomp_svc_lock();
		bt_foreach_bond(BT_ID_DEFAULT, sweep_bond, &f);
		radiant_ble_ecomp_svc_unlock();
		if (!f.ok) {
			return;
		}
		LOG_WRN("Equipment Component: a bond without a slot: deleted (%d)",
			bt_unpair(BT_ID_DEFAULT, &f.found));
	}
}

/* The short connection interval of a RACP transfer, and back to the idle
 * parameters (PPCP) after it. The next look is scheduled here. */
static void conn_params(bool sending)
{
	struct bt_conn *conn = NULL;
	uint32_t wait_ms;
	uint8_t link = 0;
	uint8_t ask;
	int err;

	radiant_ble_ecomp_svc_lock();
	ask = radiant_ble_ecomp_conn_ask(&ecomp, now_ms(), sending, &link, &wait_ms);
	if (ask != RADIANT_BLE_ECOMP_ASK_NONE && link < CONFIG_BT_MAX_CONN &&
	    conns[link] != NULL) {
		conn = bt_conn_ref(conns[link]);
	}
	radiant_ble_ecomp_svc_unlock();
	if (conn != NULL) {
		const struct bt_le_conn_param *p =
			ask == RADIANT_BLE_ECOMP_ASK_FAST
				? BT_LE_CONN_PARAM(RADIANT_BLE_ECOMP_FAST_MIN,
						   RADIANT_BLE_ECOMP_FAST_MAX, 0,
						   IDLE_TIMEOUT)
				: BT_LE_CONN_PARAM(IDLE_MIN, IDLE_MAX, IDLE_LATENCY,
						   IDLE_TIMEOUT);

		err = bt_conn_le_param_update(conn, p);
		LOG_INF("Equipment Component: link %u: asked for the %s interval (%d)",
			link, ask == RADIANT_BLE_ECOMP_ASK_FAST ? "transfer" : "idle",
			err);
		if (err != 0) {
			/* another update in progress, or no buffer: soon again */
			radiant_ble_ecomp_svc_lock();
			ecomp.links[link].ask_next = now_ms() + 1000;
			radiant_ble_ecomp_svc_unlock();
		}
		bt_conn_unref(conn);
	}
	if (wait_ms != 0u) {
		/* a retry already scheduled is sooner, and stays */
		(void)k_work_schedule(&drain_work, K_MSEC(wait_ms));
	}
}

/* Lets go of the centrals that hold a link and never encrypt it. The links to
 * remotes, where this end is the central, are the application's. */
static void end_stale(void)
{
	uint32_t stale;

	radiant_ble_ecomp_svc_lock();
	stale = ready ? radiant_ble_ecomp_stale_links(&ecomp, now_ms()) : 0u;
	radiant_ble_ecomp_svc_unlock();
	for (uint8_t i = 0; i < CONFIG_BT_MAX_CONN && stale != 0u; i++) {
		struct bt_conn_info info;
		struct bt_conn *conn = NULL;

		if ((stale & (1u << i)) == 0u) {
			continue;
		}
		radiant_ble_ecomp_svc_lock();
		if (conns[i] != NULL) {
			conn = bt_conn_ref(conns[i]);
		}
		radiant_ble_ecomp_svc_unlock();
		if (conn == NULL) {
			continue;
		}
		if (bt_conn_get_info(conn, &info) == 0 &&
		    info.role == BT_CONN_ROLE_PERIPHERAL &&
		    info.security.level < BT_SECURITY_L2 &&
		    bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL) == 0) {
			LOG_INF("Equipment Component: a link without encryption ended");
		}
		bt_conn_unref(conn);
	}
}

static void drain_fn(struct k_work *w)
{
	/* the system work queue's only: one drain at a time */
	static struct radiant_ble_ecomp_msg pending;
	static uint32_t pending_gen;
	static bool have_pending;
	static int64_t held_since;   /* no buffer since then; 0: not waiting */
	uint32_t send_wait;
	uint8_t addr[6];
	uint8_t sd[RADIANT_BLE_ECOMP_ADV_LEN];
	bool adv_changed = false;
	bool do_sweep;
	bool more;

	ARG_UNUSED(w);
	for (;;) {
		struct bt_conn *conn = NULL;
		int r;

		radiant_ble_ecomp_svc_lock();
		send_wait = radiant_ble_ecomp_send_wait_ms(&ecomp);
		if (!have_pending) {
			if (!radiant_ble_ecomp_pop(&ecomp, &pending)) {
				radiant_ble_ecomp_svc_unlock();
				break;
			}
			have_pending = true;
			if (pending.link < CONFIG_BT_MAX_CONN) {
				pending_gen = conn_gen[pending.link];
			}
		}
		if (pending.link != RADIANT_BLE_ECOMP_ALL) {
			conn = conn_of(pending.link, pending_gen);
			if (conn == NULL) {
				/* that connection is gone: dropped */
				held_since = 0;
				have_pending = false;
				radiant_ble_ecomp_svc_unlock();
				continue;
			}
		}
		radiant_ble_ecomp_svc_unlock();
		r = send_one(conn, &pending);
		if (conn != NULL) {
			bt_conn_unref(conn);
		}
		if (r == -EAGAIN && held_since == 0) {
			held_since = now_ms();
		}
		/* retried every 5 ms: a notification for send_wait at most, an
		 * indication (a response) until the link goes */
		if (r == -EAGAIN && (indicates(pending.chr) ||
				     now_ms() - held_since < send_wait)) {
			(void)k_work_reschedule(&drain_work, K_MSEC(5));
			break;
		}
		if (r == -EAGAIN) {
			/* the link takes nothing (L11): a notification is a
			 * latest value, the next one replaces it */
			LOG_WRN("Equipment Component: notification dropped");
		}
		if (r != 0) {
			radiant_ble_ecomp_svc_lock();
			radiant_ble_ecomp_not_sent(&ecomp, &pending);
			radiant_ble_ecomp_svc_unlock();
		}
		held_since = 0;
		have_pending = false;
	}
	conn_params(atomic_get(&ind_busy) != 0 ||
		    (have_pending && indicates(pending.chr)));
	/* revocation (10.2): the bonds of removed slots, once what was queued
	 * before is out - a link that removed its own slot gets its answer
	 * (the Control Point indication confirmed) before bt_unpair drops it.
	 * ind_destroy and the retry kick this work again. */
	for (; !have_pending && atomic_get(&ind_busy) == 0;) {
		struct find_bond f = { .val = addr };
		bool got;

		radiant_ble_ecomp_svc_lock();
		got = radiant_ble_ecomp_pop_unpair(&ecomp, addr);
		radiant_ble_ecomp_svc_unlock();
		if (!got) {
			break;
		}
		bt_foreach_bond(BT_ID_DEFAULT, match_bond, &f);
		if (f.ok) {
			int err = bt_unpair(BT_ID_DEFAULT, &f.found);

			LOG_INF("Equipment Component: slot removed, bond deleted "
				"(%d)", err);
		}
	}
	radiant_ble_ecomp_svc_lock();
	/* the sweep deletes slotless bonds, a self-removed requester's
	 * among them: it waits for the same gate as the revocation above */
	if (ready) {
		radiant_ble_ecomp_renew_check(&ecomp, now_ms());
	}
	do_sweep = ready && ecomp.sweep && !have_pending &&
		   atomic_get(&ind_busy) == 0;
	if (do_sweep) {
		ecomp.sweep = false;
	}
	radiant_ble_ecomp_svc_unlock();
	if (do_sweep) {
		sweep();
	}
	/* 23.8: the service data follows the window */
	radiant_ble_ecomp_svc_lock();
	/* a history transfer that waited for the revocations goes on */
	more = !have_pending && ecomp.racp_active && ecomp.unpair_n == 0u &&
	       !ecomp.sweep;
	if (ready && radiant_ble_ecomp_adv_flags(&ecomp) != adv_flags_sent) {
		adv_flags_sent = radiant_ble_ecomp_adv_flags(&ecomp);
		radiant_ble_ecomp_adv_data(&ecomp, sd);
		adv_changed = true;
	}
	radiant_ble_ecomp_svc_unlock();
	end_stale();
	if (adv_changed && adv_cb != NULL) {
		adv_cb(sd);
	}
	if (more) {
		radiant_ble_ecomp_svc_kick();
	}
}

/* ── The pairing hooks (10.2) ───────────────────────────────────────────── */

static bool hook_accept(struct bt_conn *conn, bool window_open, bool peer_sc)
{
	const bt_addr_le_t *dst = bt_conn_get_dst(conn);
	int r;

	ARG_UNUSED(window_open);
	if (!peer_sc) {
		LOG_WRN("Equipment Component: legacy pairing refused (LESC only)");
		return false;
	}
	radiant_ble_ecomp_svc_lock();
	r = ready ? radiant_ble_ecomp_may_pair(&ecomp, now_ms(), dst->a.val)
		  : -ENODEV;
	radiant_ble_ecomp_svc_unlock();
	return r == 0;
}

/* A slot knows its peer by the 6 bytes; the host's bonds tell a public address from a
 * random one. So a peer with a bonded one's bytes and the other type gets no bond, and
 * the end of its bond takes no slot. */
static void match_other_type(const struct bt_bond_info *info, void *user)
{
	struct find_bond *f = user;

	f->ok = f->ok || (bt_addr_eq(&info->addr.a, &f->found.a) &&
			  info->addr.type != f->found.type);
}

static bool other_type_bonded(const bt_addr_le_t *id)
{
	struct find_bond f = { .found = *id };

	bt_foreach_bond(BT_ID_DEFAULT, match_other_type, &f);
	return f.ok;
}

static bool hook_bonded(struct bt_conn *conn,
			const uint8_t identity[RADIANT_BLE_ADDR_BYTES])
{
	const bt_addr_le_t *id = (const bt_addr_le_t *)identity;
	struct bt_conn_info info;
	uint8_t link = bt_conn_index(conn);
	bool sc = false;
	uint8_t level = 1;
	int r;

	if (bt_conn_get_info(conn, &info) == 0) {
		sc = (info.security.flags & BT_SECURITY_FLAG_SC) != 0;
		level = (uint8_t)info.security.level;
	}
	if (other_type_bonded(id)) {
		LOG_WRN("Equipment Component: another peer's address: bond refused");
		return false;
	}
	radiant_ble_ecomp_svc_lock();
	r = ready ? radiant_ble_ecomp_bonded(&ecomp, now_ms(), link, id->a.val, sc,
					     level)
		  : -ENODEV;
	radiant_ble_ecomp_svc_unlock();
	radiant_ble_ecomp_svc_kick();
	if (r < 0) {
		LOG_WRN("Equipment Component: bond refused (%d)", r);
		/* radiant_ble_pairing deletes it; the sweep makes sure */
		radiant_ble_ecomp_svc_lock();
		ecomp.sweep = true;
		radiant_ble_ecomp_svc_unlock();
	}
	return r >= 0;
}

static bool hook_protect(const uint8_t identity[RADIANT_BLE_ADDR_BYTES])
{
	const bt_addr_le_t *id = (const bt_addr_le_t *)identity;
	bool p;

	radiant_ble_ecomp_svc_lock();
	p = ready && radiant_ble_ecomp_protected(&ecomp, id->a.val);
	radiant_ble_ecomp_svc_unlock();
	return p;
}

/* The bond radiant_ble_ecomp_svc_renew_bond() is deleting. Under the lock. */
static const uint8_t *renewing;

static void hook_deleted(const uint8_t identity[RADIANT_BLE_ADDR_BYTES])
{
	const bt_addr_le_t *id = (const bt_addr_le_t *)identity;

	if (other_type_bonded(id)) {
		return;
	}
	radiant_ble_ecomp_svc_lock();
	if (ready && renewing != NULL &&
	    memcmp(renewing, identity, RADIANT_BLE_ADDR_BYTES) == 0) {
		radiant_ble_ecomp_bond_renewed(&ecomp, now_ms(), id->a.val);
	} else if (ready) {
		radiant_ble_ecomp_bond_deleted(&ecomp, now_ms(), id->a.val);
	}
	radiant_ble_ecomp_svc_unlock();
	radiant_ble_ecomp_svc_kick();
}

int radiant_ble_ecomp_svc_renew_bond(const uint8_t identity[7])
{
	bt_addr_le_t addr;
	int err;

	BUILD_ASSERT(sizeof(addr) == RADIANT_BLE_ADDR_BYTES);
	memcpy(&addr, identity, sizeof(addr));
	radiant_ble_ecomp_svc_lock();
	renewing = identity;
	radiant_ble_ecomp_svc_unlock();
	err = bt_unpair(BT_ID_DEFAULT, &addr); /* calls hook_deleted() */
	radiant_ble_ecomp_svc_lock();
	renewing = NULL;
	radiant_ble_ecomp_svc_unlock();
	return err;
}

static const struct radiant_ble_pairing_hooks hooks = {
	.accept = hook_accept,
	.bonded = hook_bonded,
	.protect = hook_protect,
	.deleted = hook_deleted,
};

/* ── The application's calls ────────────────────────────────────────────── */

void radiant_ble_ecomp_svc_init(const struct radiant_act_io *app,
				const struct radiant_ble_ecomp_kind *kind,
				struct radiant_act_io *core_io)
{
	radiant_ble_ecomp_svc_lock();
	radiant_ble_ecomp_init(&ecomp, app, kind, core_io);
	ecomp.wake = wake;
	ecomp.idle_interval = IDLE_MIN;
	ready = false;
	radiant_ble_ecomp_svc_unlock();
}

static void bond_seen(const struct bt_bond_info *info, void *user)
{
	uint32_t *have = user;

	for (uint8_t i = 0; i < ecomp.core->cfg.table_size; i++) {
		if (memcmp(ecomp.core->slots[i].address, info->addr.a.val, 6) == 0) {
			*have |= 1u << i;
		}
	}
}

int radiant_ble_ecomp_svc_attach(struct radiant_act_core *core)
{
	uint32_t have = 0u;
	uint32_t gone;

	if (core == NULL) {
		return -EINVAL;
	}
	/* level 4 for everything needs a component that declares level 4
	 * (10.2): otherwise nothing could pair at the level it asks for */
	if (IS_ENABLED(CONFIG_RADIANT_BLE_ECOMP_L4_ALL) && !core->cfg.ble_level4) {
		LOG_ERR("Equipment Component: L4_ALL without ble_level4");
		return -EINVAL;
	}
	/* strength 6.1: Strength Live Data is in the table exactly when the
	 * device declares feature bit 22 */
	if (KIND == RADIANT_ACT_KIND_STRENGTH &&
	    ((core->cfg.features & RADIANT_STRENGTH_FB_LIVE) != 0u) !=
		    (EXTRAS >= RADIANT_STRENGTH_CHR_LIVE)) {
		LOG_ERR("Equipment Component: EXTRA_DATA %d does not agree with "
			"feature bit 22", EXTRAS);
		return -EINVAL;
	}
	radiant_ble_ecomp_svc_lock();
	radiant_ble_ecomp_attach(&ecomp, core);
	ecomp.l4_all = IS_ENABLED(CONFIG_RADIANT_BLE_ECOMP_L4_ALL);
	/* a BLE slot whose bond is gone (the bonds were reset while off)
	 * goes now; settings must be loaded */
	bt_foreach_bond(BT_ID_DEFAULT, bond_seen, &have);
	gone = radiant_ble_ecomp_tidy(&ecomp, now_ms(), have);
	for (uint8_t i = 0; i < core->cfg.table_size; i++) {
		if ((gone & (1u << i)) != 0u) {
			LOG_WRN("Equipment Component: slot %u has no bond of its own: "
				"removed", i);
		}
	}
	for (uint8_t l = 0; l < CONFIG_BT_MAX_CONN; l++) {
		if (conns[l] != NULL) {
			link_view(conns[l], l);
		}
	}
	ready = true;
	radiant_ble_ecomp_svc_unlock();
	if (!gatt_cb_registered) {
		gatt_cb_registered = true;
		bt_gatt_cb_register(&gatt_cb);
	}
	radiant_ble_pairing_set_hooks(&hooks);
	radiant_ble_ecomp_svc_kick();
	return 0;
}

struct radiant_ble_ecomp *radiant_ble_ecomp_svc(void)
{
	return &ecomp;
}

int radiant_ble_ecomp_svc_open_window(uint8_t window)
{
	int err;

	radiant_ble_ecomp_svc_lock();
	err = ready ? radiant_act_open_window(ecomp.core, now_ms(), window,
					      RADIANT_ACT_LOCAL)
		    : -ENODEV;
	radiant_ble_ecomp_svc_unlock();
	if (err == 0) {
		/* the BLE window of radiant_ble_pairing, for the logs and any
		 * other service; the hooks decide by the core's window */
		(void)radiant_ble_pairing_window_open(RADIANT_ACT_WINDOW_MS / 1000);
	}
	radiant_ble_ecomp_svc_kick();
	return err;
}

void radiant_ble_ecomp_svc_set_adv_cb(
	void (*cb)(const uint8_t sd[RADIANT_BLE_ECOMP_ADV_LEN]))
{
	adv_cb = cb;
}

void radiant_ble_ecomp_svc_adv_data(uint8_t sd[RADIANT_BLE_ECOMP_ADV_LEN])
{
	radiant_ble_ecomp_svc_lock();
	radiant_ble_ecomp_adv_data(&ecomp, sd);
	adv_flags_sent = sd[17];
	radiant_ble_ecomp_svc_unlock();
}

int radiant_ble_ecomp_svc_notify_data(uint8_t which, const uint8_t *v,
				      size_t len)
{
	int err;

	radiant_ble_ecomp_svc_lock();
	err = radiant_ble_ecomp_notify_data(&ecomp, which, v, len);
	radiant_ble_ecomp_svc_unlock();
	return err;
}
