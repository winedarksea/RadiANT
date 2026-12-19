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

#include <radiant/radiant_ble_ecomp.h>
#include <radiant/radiant_ble_pairing.h>

LOG_MODULE_DECLARE(radiant_ble_adv, CONFIG_RADIANT_BLE_LOG_LEVEL);

#define KIND   CONFIG_RADIANT_BLE_ECOMP_KIND
#define EXTRAS CONFIG_RADIANT_BLE_ECOMP_EXTRA_DATA
#define CHR(x) RADIANT_BLE_ECOMP_CHR_##x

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

static K_MUTEX_DEFINE(lock);
static struct radiant_ble_ecomp ecomp;
static struct bt_conn *conns[CONFIG_BT_MAX_CONN];
static void (*adv_cb)(const uint8_t sd[RADIANT_BLE_ECOMP_ADV_LEN]);
static uint8_t adv_flags_sent = 0xFF;
static bool ready;

static void drain_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(drain_work, drain_fn);

static int64_t now_ms(void)
{
	return k_uptime_get();
}

void radiant_ble_ecomp_svc_lock(void)
{
	(void)k_mutex_lock(&lock, K_FOREVER);
}

void radiant_ble_ecomp_svc_unlock(void)
{
	(void)k_mutex_unlock(&lock);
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

static ssize_t read_feature(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			    void *buf, uint16_t len, uint16_t offset)
{
	static uint8_t value[CONFIG_RADIANT_BLE_ECOMP_FEATURE_MAX];
	int n;

	ssize_t r;

	/* value is static and shared: it is copied out under the lock */
	radiant_ble_ecomp_svc_lock();
	n = ready ? radiant_ble_ecomp_feature(&ecomp, value, sizeof(value))
		  : -ENODEV;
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
	if (ready && ecomp.kind != NULL && ecomp.kind->data != NULL) {
		n = ecomp.kind->data(ecomp.kind->user, which, value, sizeof(value));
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

#define DATA_CHAR(n, _)                                                       \
	BT_GATT_CHARACTERISTIC(ECOMP_UUID(DATA_ALIAS + 1 + (n)),               \
			       BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL,   \
			       NULL, (void *)(uintptr_t)(1 + (n))),            \
	BT_GATT_CCC(ccc_noop, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),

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
	BT_GATT_CCC(ccc_noop, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),

	BT_GATT_CHARACTERISTIC(ECOMP_UUID(RADIANT_BLE_ECOMP_ALIAS_STATUS),
			       BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL, NULL,
			       NULL),
	BT_GATT_CCC(ccc_noop, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),

	BT_GATT_CHARACTERISTIC(ECOMP_UUID(RADIANT_BLE_ECOMP_ALIAS_EVENT),
			       BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL, NULL,
			       NULL),
	BT_GATT_CCC(ccc_noop, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),

	/* 23.6: the SIG Record Access Control Point, inside the service */
	BT_GATT_CHARACTERISTIC(BT_UUID_RECORD_ACCESS_CONTROL_POINT,
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_INDICATE,
			       BT_GATT_PERM_WRITE_ENCRYPT, NULL, write_racp, NULL),
	BT_GATT_CCC(ccc_noop, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),

	/* 23.2: the kind's Data, then its extra characteristics */
	BT_GATT_CHARACTERISTIC(ECOMP_UUID(DATA_ALIAS),
			       BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ, read_data, NULL,
			       (void *)(uintptr_t)0),
	BT_GATT_CCC(ccc_noop, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
	LISTIFY(EXTRAS, DATA_CHAR, ())
);

/* By UUID, not by index: inserting a characteristic cannot repoint one. */
static const struct bt_gatt_attr *chr_attr(uint8_t chr)
{
	static const struct bt_gatt_attr *cached[CHR(COUNT)];
	const struct bt_uuid *u;

	if (chr >= CHR(COUNT)) {
		return NULL;
	}
	if (cached[chr] != NULL) {
		return cached[chr];
	}
	switch (chr) {
	case CHR(CP):
		u = ECOMP_UUID(RADIANT_BLE_ECOMP_ALIAS_CP);
		break;
	case CHR(STATUS):
		u = ECOMP_UUID(RADIANT_BLE_ECOMP_ALIAS_STATUS);
		break;
	case CHR(EVENT):
		u = ECOMP_UUID(RADIANT_BLE_ECOMP_ALIAS_EVENT);
		break;
	case CHR(RACP):
		u = BT_UUID_RECORD_ACCESS_CONTROL_POINT;
		break;
	case CHR(DATA):
		u = ECOMP_UUID(DATA_ALIAS);
		break;
	case CHR(DATA_X1):
		u = ECOMP_UUID(DATA_ALIAS + 1);
		break;
	case CHR(DATA_X2):
		u = ECOMP_UUID(DATA_ALIAS + 2);
		break;
	default:
		u = ECOMP_UUID(DATA_ALIAS + 3);
		break;
	}
	cached[chr] = bt_gatt_find_by_uuid(radiant_ecomp_svc.attrs,
					   radiant_ecomp_svc.attr_count, u);
	return cached[chr];
}

static bool indicates(uint8_t chr)
{
	return chr == CHR(CP) || chr == CHR(RACP);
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
	ecomp.links[link].used = false;
	link_view(conn, link);
	radiant_ble_ecomp_svc_unlock();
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

BT_CONN_CB_DEFINE(radiant_ble_ecomp_conn_cb) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
	.security_changed = on_security_changed,
};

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
	bool busy;
} ind[IND_N];

static void ind_destroy(struct bt_gatt_indicate_params *params)
{
	for (int i = 0; i < IND_N; i++) {
		if (&ind[i].p == params) {
			ind[i].busy = false;
		}
	}
	radiant_ble_ecomp_svc_kick();
}

/* 0 sent (or dropped: nobody to send it to), -EAGAIN keep and retry. */
static int send_one(const struct radiant_ble_ecomp_msg *m)
{
	const struct bt_gatt_attr *attr = chr_attr(m->chr);
	struct bt_conn *conn = NULL;
	int err;

	if (attr == NULL) {
		return 0;
	}
	if (m->link != RADIANT_BLE_ECOMP_ALL) {
		if (m->link >= CONFIG_BT_MAX_CONN || conns[m->link] == NULL) {
			return 0;
		}
		conn = conns[m->link];
		if (!bt_gatt_is_subscribed(conn, attr,
					   indicates(m->chr) ? BT_GATT_CCC_INDICATE
							     : BT_GATT_CCC_NOTIFY)) {
			return 0;
		}
	}
	if (!indicates(m->chr)) {
		err = bt_gatt_notify(conn, attr, m->data, m->len);
		return err == -ENOMEM ? -EAGAIN : 0;
	}
	for (int i = 0; i < IND_N; i++) {
		if (ind[i].busy) {
			continue;
		}
		memcpy(ind[i].data, m->data, m->len);
		memset(&ind[i].p, 0, sizeof(ind[i].p));
		ind[i].p.attr = attr;
		ind[i].p.data = ind[i].data;
		ind[i].p.len = m->len;
		ind[i].p.destroy = ind_destroy;
		ind[i].busy = true;
		err = bt_gatt_indicate(conn, &ind[i].p);
		if (err == -ENOMEM) {
			ind[i].busy = false;
			return -EAGAIN;
		}
		if (err != 0) {
			ind[i].busy = false;
		}
		return 0;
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

static void drain_fn(struct k_work *w)
{
	static struct radiant_ble_ecomp_msg pending;
	static bool have_pending;
	uint8_t addr[6];
	uint8_t sd[RADIANT_BLE_ECOMP_ADV_LEN];
	bool adv_changed = false;

	ARG_UNUSED(w);
	for (;;) {
		bool got;

		if (!have_pending) {
			radiant_ble_ecomp_svc_lock();
			got = radiant_ble_ecomp_pop(&ecomp, &pending);
			radiant_ble_ecomp_svc_unlock();
			if (!got) {
				break;
			}
			have_pending = true;
		}
		if (send_one(&pending) == -EAGAIN) {
			(void)k_work_reschedule(&drain_work, K_MSEC(5));
			break;
		}
		have_pending = false;
	}
	/* revocation (10.2): the bonds of removed slots */
	for (;;) {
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
	/* 23.8: the service data follows the window */
	radiant_ble_ecomp_svc_lock();
	if (ready && radiant_ble_ecomp_adv_flags(&ecomp) != adv_flags_sent) {
		adv_flags_sent = radiant_ble_ecomp_adv_flags(&ecomp);
		radiant_ble_ecomp_adv_data(&ecomp, sd);
		adv_changed = true;
	}
	radiant_ble_ecomp_svc_unlock();
	if (adv_changed && adv_cb != NULL) {
		adv_cb(sd);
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
	radiant_ble_ecomp_svc_lock();
	r = ready ? radiant_ble_ecomp_bonded(&ecomp, now_ms(), link, id->a.val, sc,
					     level)
		  : -ENODEV;
	radiant_ble_ecomp_svc_unlock();
	radiant_ble_ecomp_svc_kick();
	if (r < 0) {
		LOG_WRN("Equipment Component: bond refused (%d)", r);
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

static void hook_deleted(const uint8_t identity[RADIANT_BLE_ADDR_BYTES])
{
	const bt_addr_le_t *id = (const bt_addr_le_t *)identity;

	radiant_ble_ecomp_svc_lock();
	if (ready) {
		radiant_ble_ecomp_bond_deleted(&ecomp, now_ms(), id->a.val);
	}
	radiant_ble_ecomp_svc_unlock();
	radiant_ble_ecomp_svc_kick();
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
	ready = false;
	radiant_ble_ecomp_svc_unlock();
}

static void bond_seen(const struct bt_bond_info *info, void *user)
{
	uint8_t *have = user;
	int slot = radiant_act_ble_slot(ecomp.core, info->addr.a.val);

	if (slot >= 0) {
		have[slot] = 1;
	}
}

int radiant_ble_ecomp_svc_attach(struct radiant_act_core *core)
{
	uint8_t have[RADIANT_ACT_SLOTS] = { 0 };

	if (core == NULL) {
		return -EINVAL;
	}
	radiant_ble_ecomp_svc_lock();
	radiant_ble_ecomp_attach(&ecomp, core);
	/* a BLE slot whose bond is gone (the bonds were reset while off)
	 * goes now; settings must be loaded */
	bt_foreach_bond(BT_ID_DEFAULT, bond_seen, have);
	for (uint8_t i = 0; i < core->cfg.table_size; i++) {
		const struct radiant_act_slot *s = &core->slots[i];

		if (s->used && s->transport == RADIANT_ACT_TRANSPORT_BLE &&
		    s->id_type == RADIANT_ACT_ID_ADDRESS && !have[i]) {
			LOG_WRN("Equipment Component: slot %u has no bond: removed",
				i);
			(void)radiant_act_ble_unpaired(core, now_ms(), s->address);
		}
	}
	for (uint8_t l = 0; l < CONFIG_BT_MAX_CONN; l++) {
		if (conns[l] != NULL) {
			link_view(conns[l], l);
		}
	}
	ready = true;
	radiant_ble_ecomp_svc_unlock();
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
