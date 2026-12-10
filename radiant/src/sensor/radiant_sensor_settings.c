/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sensor_settings.c - the Zephyr glue of
 * <radiant/radiant_sensor_settings.h>: a table under a spinlock, one delayable
 * work item on the system workqueue that writes what the core says is due,
 * and the settings handler that loads "rsens/<key>". Every decision is in
 * radiant_sensor_settings_core.c.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS_FLUSH_ON_DISCONNECT)
#include <zephyr/bluetooth/conn.h>
#endif

#include <radiant/radiant_sensor_settings.h>

LOG_MODULE_REGISTER(radiant_sensor_settings, CONFIG_RADIANT_SENSOR_SETTINGS_LOG_LEVEL);

#define SUBTREE "rsens"

static struct k_spinlock lock;
static struct radiant_sensor_settings_entry entries[CONFIG_RADIANT_SENSOR_SETTINGS_MAX_ENTRIES];
static struct radiant_sensor_settings_core core; /* guarded by lock */
static bool core_ready;                          /* guarded by lock */

/* Serialises write passes: the work item and radiant_sensor_settings_flush(). */
static K_MUTEX_DEFINE(write_mutex);

static void write_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(write_work, write_handler);

static uint32_t now_ms(void)
{
	return k_uptime_get_32();
}

/* Caller holds `lock`. */
static void ensure_core(void)
{
	if (!core_ready) {
		radiant_sensor_settings_core_init(
			&core, entries, ARRAY_SIZE(entries),
			CONFIG_RADIANT_SENSOR_SETTINGS_SET_GUARD_MS,
			(uint32_t)CONFIG_RADIANT_SENSOR_SETTINGS_FLUSH_MIN_S * 1000u);
		core_ready = true;
	}
}

static void schedule(uint32_t due_in)
{
	if (due_in != RADIANT_SENSOR_SETTINGS_NEVER) {
		/* An earlier deadline wins over a pending later one. */
		(void)k_work_reschedule(&write_work, K_MSEC(due_in));
	}
}

/* One write pass: every dirty entry, one at a time - one entry of stack
 * (about 24 bytes), not a table copy, because this runs on the system
 * workqueue, whose stack an OpenThread image pins small. */
static int write_pass(void)
{
	struct radiant_sensor_settings_entry one;
	char name[sizeof(SUBTREE) + RADIANT_SENSOR_SETTINGS_KEY_MAX + 1u];
	k_spinlock_key_t key;
	int first_err = 0;
	uint32_t due;

	k_mutex_lock(&write_mutex, K_FOREVER);
	key = k_spin_lock(&lock);
	ensure_core();
	radiant_sensor_settings_core_written(&core, now_ms());
	k_spin_unlock(&lock, key);

	for (;;) {
		int err;

		key = k_spin_lock(&lock);
		err = radiant_sensor_settings_core_next(&core, &one);
		k_spin_unlock(&lock, key);
		if (err != 0) {
			break;
		}
		(void)snprintf(name, sizeof(name), SUBTREE "/%.*s",
			       (int)RADIANT_SENSOR_SETTINGS_KEY_MAX, one.key);
		err = settings_save_one(name, one.val, one.len);
		if (err != 0) {
			LOG_ERR("settings_save_one(%s): %d", name, err);
			if (first_err == 0) {
				first_err = err;
			}
			key = k_spin_lock(&lock);
			radiant_sensor_settings_core_failed(&core, one.key);
			k_spin_unlock(&lock, key);
		}
	}

	key = k_spin_lock(&lock);
	radiant_sensor_settings_core_pass_end(&core);
	due = radiant_sensor_settings_core_due_in(&core, now_ms());
	k_spin_unlock(&lock, key);
	schedule(due);
	k_mutex_unlock(&write_mutex);
	return first_err;
}

static void write_handler(struct k_work *work)
{
	uint32_t due;
	k_spinlock_key_t key;

	ARG_UNUSED(work);
	/* Re-check: the deadline may have moved since this was scheduled. */
	key = k_spin_lock(&lock);
	ensure_core();
	due = radiant_sensor_settings_core_due_in(&core, now_ms());
	k_spin_unlock(&lock, key);
	if (due == 0u) {
		(void)write_pass();
	} else {
		schedule(due);
	}
}

static int put(const char *k, const void *val, size_t len,
	       enum radiant_sensor_settings_kind kind)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	int64_t due;

	ensure_core();
	due = radiant_sensor_settings_core_put(&core, k, val, len, kind, now_ms());
	k_spin_unlock(&lock, key);
	if (due < 0) {
		return (int)due;
	}
	schedule((uint32_t)due);
	return 0;
}

int radiant_sensor_settings_set(const char *key, const void *val, size_t len)
{
	return put(key, val, len, RADIANT_SENSOR_SETTINGS_SET);
}

int radiant_sensor_settings_update(const char *key, const void *val, size_t len)
{
	return put(key, val, len, RADIANT_SENSOR_SETTINGS_UPDATE);
}

int radiant_sensor_settings_get(const char *k, void *buf, size_t cap)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	int rc;

	ensure_core();
	rc = radiant_sensor_settings_core_get(&core, k, buf, cap);
	k_spin_unlock(&lock, key);
	return rc;
}

void radiant_sensor_settings_disconnected(void)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	uint32_t due;

	ensure_core();
	due = radiant_sensor_settings_core_disconnect(&core, now_ms());
	k_spin_unlock(&lock, key);
	schedule(due);
}

int radiant_sensor_settings_flush(void)
{
	bool dirty;
	int rc = 0;
	k_spinlock_key_t key;

	/* Wait out a pass already in flight first: it took its entries (and
	 * cleared their dirty marks) before saving them, so the marks alone
	 * would say "nothing to do" while that save is still running, and a
	 * shutdown after this returned could lose it. write_pass() takes the
	 * mutex again; Zephyr mutexes nest for their owner. */
	k_mutex_lock(&write_mutex, K_FOREVER);
	key = k_spin_lock(&lock);
	ensure_core();
	dirty = radiant_sensor_settings_core_dirty(&core);
	k_spin_unlock(&lock, key);
	if (dirty) {
		rc = write_pass();
	}
	k_mutex_unlock(&write_mutex);
	return rc;
}

static int h_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	uint8_t buf[RADIANT_SENSOR_SETTINGS_VAL_MAX];
	const char *next;
	ssize_t got;
	k_spinlock_key_t key;
	int rc;

	/* Only "rsens/<key>", one level. */
	if (settings_name_next(name, &next) == 0 || next != NULL) {
		return -ENOENT;
	}
	if (len == 0u || len > sizeof(buf) || !radiant_sensor_settings_key_valid(name)) {
		LOG_WRN("ignoring stored " SUBTREE "/%s (%u bytes)", name, (unsigned)len);
		return 0;
	}
	got = read_cb(cb_arg, buf, len);
	if (got != (ssize_t)len) {
		return (got < 0) ? (int)got : -EIO;
	}
	key = k_spin_lock(&lock);
	ensure_core();
	rc = radiant_sensor_settings_core_load(&core, name, buf, len);
	k_spin_unlock(&lock, key);
	if (rc != 0) {
		LOG_WRN("stored " SUBTREE "/%s not kept: %d", name, rc);
	}
	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(radiant_sensor_settings, SUBTREE, NULL, h_set, NULL, NULL);

#if defined(CONFIG_RADIANT_SENSOR_SETTINGS_FLUSH_ON_DISCONNECT)
static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(reason);
	radiant_sensor_settings_disconnected();
}

BT_CONN_CB_DEFINE(radiant_sensor_settings_conn_cb) = {
	.disconnected = on_disconnected,
};
#endif
