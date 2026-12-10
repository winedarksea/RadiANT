/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sensor_settings.h - a small persisted key/value store for sensor
 * settings over Zephyr settings (CONFIG_RADIANT_SENSOR_SETTINGS).
 *
 * WHAT IT IS FOR. The values the SIG and ANT+ specifications expect a sensor to
 * keep across a power cycle: a power meter's crank length, a sensor location
 * chosen over the SC Control Point, the CSC/CPS cumulative counts after a Set
 * Cumulative Value, a calibration offset. A handful of values of a few bytes,
 * under short keys.
 *
 * THE RATE LIMIT IS THE POINT. Flash wears; a cumulative wheel count changes
 * every revolution. So there are two kinds of write:
 *
 *   - radiant_sensor_settings_set(): a SET CHANGE - somebody chose the value
 *     (a Control Point write, a button). Written soon: as soon as
 *     CONFIG_RADIANT_SENSOR_SETTINGS_SET_GUARD_MS has passed since the last
 *     write (a burst of sets costs one write per guard period, never one per
 *     set).
 *   - radiant_sensor_settings_update(): a RUNNING VALUE (a count). Held in
 *     RAM and NEVER written for its own sake: it goes out with the next set
 *     change, or when a link drops (radiant_sensor_settings_disconnected(),
 *     called automatically from a Bluetooth disconnect with
 *     CONFIG_RADIANT_SENSOR_SETTINGS_FLUSH_ON_DISCONNECT), at most once per
 *     CONFIG_RADIANT_SENSOR_SETTINGS_FLUSH_MIN_S - a later disconnect inside
 *     that period defers the write, it does not drop it.
 *
 *   An unchanged value is not a change. radiant_sensor_settings_flush() writes
 *   everything pending now, for a controlled power-down.
 *
 * BACKEND. Zephyr settings, under the subtree "rsens/<key>" - whatever backend
 * the application's bonds already use (NVS or ZMS); nothing here chooses one.
 * Stored values are read by settings_load(), which the application calls (a
 * Bluetooth application already does, for its bonds); read them with
 * radiant_sensor_settings_get() after it.
 *
 * The decisions are the kernel-free radiant_sensor_settings_core_* functions,
 * run by radiant/tests/sensor on native_sim; radiant_sensor_settings.c is the
 * glue (a spinlock, one delayable work item on the system workqueue, and
 * settings_save_one()).
 */
#ifndef RADIANT_SENSOR_SETTINGS_H_
#define RADIANT_SENSOR_SETTINGS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A key is 1..12 characters, none of them '/' or '='. */
#define RADIANT_SENSOR_SETTINGS_KEY_MAX 12u
/* A value is 1..8 bytes. */
#define RADIANT_SENSOR_SETTINGS_VAL_MAX 8u
/* "Nothing is due". */
#define RADIANT_SENSOR_SETTINGS_NEVER UINT32_MAX
/* After a write pass with a failure the next attempt waits at least this
 * long, doubling per failed pass up to the cap, whatever the guard and flush
 * periods are (both may be 0): a persistent flash error must not spin the
 * workqueue. */
#define RADIANT_SENSOR_SETTINGS_RETRY_MIN_MS 1000u
#define RADIANT_SENSOR_SETTINGS_RETRY_MAX_MS 300000u

/* ── Kernel-free decisions ──────────────────────────────────────────────── */

enum radiant_sensor_settings_kind {
	RADIANT_SENSOR_SETTINGS_SET = 0, /* a set change: written soon */
	RADIANT_SENSOR_SETTINGS_UPDATE,  /* a running value: on disconnect */
};

struct radiant_sensor_settings_entry {
	char    key[RADIANT_SENSOR_SETTINGS_KEY_MAX + 1u];
	uint8_t val[RADIANT_SENSOR_SETTINGS_VAL_MAX];
	uint8_t len;
	bool    used;
	bool    dirty;   /* differs from what was last written or loaded */
	bool    pending; /* taken by the current write pass, not written yet */
	bool    claimed; /* put or got since boot: a live key, never evicted */
};

struct radiant_sensor_settings_core {
	struct radiant_sensor_settings_entry *entries;
	size_t   n;
	uint32_t set_guard_ms;  /* least gap between a write and a set write */
	uint32_t flush_min_ms;  /* least gap between a write and a flush write */
	uint32_t last_write_ms;
	bool     written;       /* last_write_ms is meaningful */
	bool     urgent;        /* a set change is pending */
	bool     flush_wanted;  /* a disconnect asked for the running values */
	bool     pass_failed;   /* a write of the current pass failed */
	uint32_t retry_ms;      /* backoff after failed passes; 0 = none */
};

void radiant_sensor_settings_core_init(struct radiant_sensor_settings_core *c,
				       struct radiant_sensor_settings_entry *entries,
				       size_t n, uint32_t set_guard_ms,
				       uint32_t flush_min_ms);

/* Whether `key` is a legal key. */
bool radiant_sensor_settings_key_valid(const char *key);

/*
 * Store a value. Returns the delay in ms until a write is due
 * (RADIANT_SENSOR_SETTINGS_NEVER when none is), or -EINVAL for a bad key or
 * length, -ENOMEM when the table is full. A value equal to the stored one
 * changes nothing (and a SET of it does not make running values urgent).
 *
 * A full table gives up a slot that only settings_load() filled - a stored
 * key nobody has put or got since boot, e.g. one a firmware update retired -
 * so stale flash entries never lock out a live key. Its flash record stays;
 * it is only forgotten in RAM.
 */
int64_t radiant_sensor_settings_core_put(struct radiant_sensor_settings_core *c,
					 const char *key, const void *val, size_t len,
					 enum radiant_sensor_settings_kind kind,
					 uint32_t now_ms);

/*
 * A stored value read by settings_load(): kept clean. An entry already put
 * since boot (dirty) is newer and is not overwritten. 0, -EINVAL, -ENOMEM.
 */
int radiant_sensor_settings_core_load(struct radiant_sensor_settings_core *c,
				      const char *key, const void *val, size_t len);

/* Copy a value into buf[cap]. Returns its length, -ENOENT, or -ENOMEM when
 * cap is too small. A key that is found becomes a live key (never evicted). */
int radiant_sensor_settings_core_get(struct radiant_sensor_settings_core *c,
				     const char *key, void *buf, size_t cap);

/* A link dropped: the running values are wanted. Returns the delay until a
 * write is due, or RADIANT_SENSOR_SETTINGS_NEVER when nothing is pending. */
uint32_t radiant_sensor_settings_core_disconnect(struct radiant_sensor_settings_core *c,
						 uint32_t now_ms);

/*
 * The delay until a write is due: NEVER with nothing dirty, or dirty running
 * values nobody asked for yet; for a pending set change, what is left of
 * set_guard_ms since the last write; for a requested flush, what is left of
 * flush_min_ms; never less than what is left of retry_ms after a failed
 * pass. 0 when due (and always 0 before the first write).
 */
uint32_t radiant_sensor_settings_core_due_in(const struct radiant_sensor_settings_core *c,
					     uint32_t now_ms);

/* Whether any entry is dirty. */
bool radiant_sensor_settings_core_dirty(const struct radiant_sensor_settings_core *c);

/*
 * A write pass. _written() starts it at `now_ms`: every dirty entry becomes
 * pending (clean), nothing is urgent. _next() then hands out the pending
 * entries one at a time (a copy; 0, or -ENOENT when none is left), so the
 * writer needs one entry of stack, not a table. _failed() puts a key back
 * (dirty, retried as a flush), and _pass_end() closes the pass: after a
 * failure the next write waits at least retry_ms (RETRY_MIN_MS, doubling per
 * failed pass to RETRY_MAX_MS); a clean pass clears the backoff.
 */
void radiant_sensor_settings_core_written(struct radiant_sensor_settings_core *c,
					  uint32_t now_ms);
int radiant_sensor_settings_core_next(struct radiant_sensor_settings_core *c,
				      struct radiant_sensor_settings_entry *out);
void radiant_sensor_settings_core_failed(struct radiant_sensor_settings_core *c,
					 const char *key);
void radiant_sensor_settings_core_pass_end(struct radiant_sensor_settings_core *c);

/* ── Zephyr glue (CONFIG_RADIANT_SENSOR_SETTINGS) ─────────────────────────── */

/* A set change (see above). Any thread, not an ISR. 0, -EINVAL, -ENOMEM. */
int radiant_sensor_settings_set(const char *key, const void *val, size_t len);

/* A running value (see above). Any thread, not an ISR. 0, -EINVAL, -ENOMEM. */
int radiant_sensor_settings_update(const char *key, const void *val, size_t len);

/* The value, as set, updated or loaded. Length, -ENOENT, -ENOMEM. */
int radiant_sensor_settings_get(const char *key, void *buf, size_t cap);

/* A link dropped: write the running values (rate-limited). Called by the
 * layer itself on a Bluetooth disconnect with
 * CONFIG_RADIANT_SENSOR_SETTINGS_FLUSH_ON_DISCONNECT. */
void radiant_sensor_settings_disconnected(void);

/* Write everything pending now, in the caller's thread, ignoring the rate
 * limit (a controlled power-down). A background write already in flight is
 * waited for, so on return every value set before the call has reached
 * storage or failed. Returns 0 or the first settings error of this call's
 * own pass. */
int radiant_sensor_settings_flush(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_SENSOR_SETTINGS_H_ */
