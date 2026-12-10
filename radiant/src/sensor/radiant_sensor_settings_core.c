/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sensor_settings_core.c - the rate-limit and table decisions of
 * <radiant/radiant_sensor_settings.h>, pure: no kernel, no settings subsystem.
 * Compiled into an image by CONFIG_RADIANT_SENSOR_SETTINGS and, unmodified,
 * by radiant/tests/sensor on native_sim.
 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_sensor_settings.h>

void radiant_sensor_settings_core_init(struct radiant_sensor_settings_core *c,
				       struct radiant_sensor_settings_entry *entries,
				       size_t n, uint32_t set_guard_ms,
				       uint32_t flush_min_ms)
{
	if (c == NULL) {
		return;
	}
	memset(c, 0, sizeof(*c));
	c->entries = entries;
	c->n = (entries != NULL) ? n : 0u;
	c->set_guard_ms = set_guard_ms;
	c->flush_min_ms = flush_min_ms;
	if (entries != NULL) {
		memset(entries, 0, n * sizeof(entries[0]));
	}
}

bool radiant_sensor_settings_key_valid(const char *key)
{
	size_t i;

	if (key == NULL || key[0] == '\0') {
		return false;
	}
	for (i = 0u; key[i] != '\0'; i++) {
		if (i >= RADIANT_SENSOR_SETTINGS_KEY_MAX || key[i] == '/' || key[i] == '=') {
			return false;
		}
	}
	return true;
}

static struct radiant_sensor_settings_entry *find(const struct radiant_sensor_settings_core *c,
						  const char *key)
{
	for (size_t i = 0u; i < c->n; i++) {
		if (c->entries[i].used && strcmp(c->entries[i].key, key) == 0) {
			return &c->entries[i];
		}
	}
	return NULL;
}

static struct radiant_sensor_settings_entry *claim_slot(struct radiant_sensor_settings_entry *e,
							const char *key)
{
	memset(e, 0, sizeof(*e));
	strcpy(e->key, key);
	e->used = true;
	return e;
}

/* `evict`: a full table may give up a slot only settings_load() filled. */
static struct radiant_sensor_settings_entry *find_or_add(struct radiant_sensor_settings_core *c,
							 const char *key, bool evict)
{
	struct radiant_sensor_settings_entry *e = find(c, key);

	if (e != NULL) {
		return e;
	}
	for (size_t i = 0u; i < c->n; i++) {
		if (!c->entries[i].used) {
			return claim_slot(&c->entries[i], key);
		}
	}
	if (!evict) {
		return NULL;
	}
	for (size_t i = 0u; i < c->n; i++) {
		e = &c->entries[i];
		if (!e->claimed && !e->dirty && !e->pending) {
			return claim_slot(e, key);
		}
	}
	return NULL;
}

static bool args_ok(const struct radiant_sensor_settings_core *c, const char *key,
		    const void *val, size_t len)
{
	return c != NULL && val != NULL && len > 0u &&
	       len <= RADIANT_SENSOR_SETTINGS_VAL_MAX && radiant_sensor_settings_key_valid(key);
}

bool radiant_sensor_settings_core_dirty(const struct radiant_sensor_settings_core *c)
{
	if (c == NULL) {
		return false;
	}
	for (size_t i = 0u; i < c->n; i++) {
		if (c->entries[i].used && c->entries[i].dirty) {
			return true;
		}
	}
	return false;
}

uint32_t radiant_sensor_settings_core_due_in(const struct radiant_sensor_settings_core *c,
					     uint32_t now_ms)
{
	uint32_t gap;
	uint32_t elapsed;

	if (c == NULL || !radiant_sensor_settings_core_dirty(c)) {
		return RADIANT_SENSOR_SETTINGS_NEVER;
	}
	if (c->urgent) {
		gap = c->set_guard_ms;
	} else if (c->flush_wanted) {
		gap = c->flush_min_ms;
	} else {
		return RADIANT_SENSOR_SETTINGS_NEVER;
	}
	if (c->retry_ms > gap) {
		gap = c->retry_ms;
	}
	if (!c->written) {
		return 0u;
	}
	elapsed = now_ms - c->last_write_ms; /* modular: wraps cleanly */
	return (elapsed >= gap) ? 0u : gap - elapsed;
}

int64_t radiant_sensor_settings_core_put(struct radiant_sensor_settings_core *c,
					 const char *key, const void *val, size_t len,
					 enum radiant_sensor_settings_kind kind,
					 uint32_t now_ms)
{
	struct radiant_sensor_settings_entry *e;

	if (!args_ok(c, key, val, len) ||
	    (kind != RADIANT_SENSOR_SETTINGS_SET && kind != RADIANT_SENSOR_SETTINGS_UPDATE)) {
		return -EINVAL;
	}
	e = find_or_add(c, key, true);
	if (e == NULL) {
		return -ENOMEM;
	}
	e->claimed = true;
	if (e->len != len || memcmp(e->val, val, len) != 0) {
		memcpy(e->val, val, len);
		e->len = (uint8_t)len;
		e->dirty = true;
		if (kind == RADIANT_SENSOR_SETTINGS_SET) {
			c->urgent = true;
		}
	}
	return radiant_sensor_settings_core_due_in(c, now_ms);
}

int radiant_sensor_settings_core_load(struct radiant_sensor_settings_core *c,
				      const char *key, const void *val, size_t len)
{
	struct radiant_sensor_settings_entry *e;

	if (!args_ok(c, key, val, len)) {
		return -EINVAL;
	}
	e = find_or_add(c, key, false);
	if (e == NULL) {
		return -ENOMEM;
	}
	if (e->dirty || e->pending) {
		return 0; /* put since boot: newer than flash */
	}
	memcpy(e->val, val, len);
	e->len = (uint8_t)len;
	return 0;
}

int radiant_sensor_settings_core_get(struct radiant_sensor_settings_core *c,
				     const char *key, void *buf, size_t cap)
{
	struct radiant_sensor_settings_entry *e;

	if (c == NULL || buf == NULL || !radiant_sensor_settings_key_valid(key)) {
		return -EINVAL;
	}
	e = find(c, key);
	if (e == NULL || e->len == 0u) {
		return -ENOENT;
	}
	e->claimed = true;
	if (cap < e->len) {
		return -ENOMEM;
	}
	memcpy(buf, e->val, e->len);
	return (int)e->len;
}

uint32_t radiant_sensor_settings_core_disconnect(struct radiant_sensor_settings_core *c,
						 uint32_t now_ms)
{
	if (c == NULL) {
		return RADIANT_SENSOR_SETTINGS_NEVER;
	}
	if (radiant_sensor_settings_core_dirty(c)) {
		c->flush_wanted = true;
	}
	return radiant_sensor_settings_core_due_in(c, now_ms);
}

void radiant_sensor_settings_core_written(struct radiant_sensor_settings_core *c,
					  uint32_t now_ms)
{
	if (c == NULL) {
		return;
	}
	for (size_t i = 0u; i < c->n; i++) {
		struct radiant_sensor_settings_entry *e = &c->entries[i];

		e->pending = e->used && e->dirty;
		e->dirty = false;
	}
	c->urgent = false;
	c->flush_wanted = false;
	c->pass_failed = false;
	c->written = true;
	c->last_write_ms = now_ms;
}

int radiant_sensor_settings_core_next(struct radiant_sensor_settings_core *c,
				      struct radiant_sensor_settings_entry *out)
{
	if (c == NULL || out == NULL) {
		return -EINVAL;
	}
	for (size_t i = 0u; i < c->n; i++) {
		struct radiant_sensor_settings_entry *e = &c->entries[i];

		if (e->used && e->pending) {
			e->pending = false;
			*out = *e;
			return 0;
		}
	}
	return -ENOENT;
}

void radiant_sensor_settings_core_pass_end(struct radiant_sensor_settings_core *c)
{
	if (c == NULL) {
		return;
	}
	if (!c->pass_failed) {
		c->retry_ms = 0u;
		return;
	}
	if (c->retry_ms < RADIANT_SENSOR_SETTINGS_RETRY_MIN_MS) {
		c->retry_ms = RADIANT_SENSOR_SETTINGS_RETRY_MIN_MS;
	} else {
		c->retry_ms = (c->retry_ms > RADIANT_SENSOR_SETTINGS_RETRY_MAX_MS / 2u)
				      ? RADIANT_SENSOR_SETTINGS_RETRY_MAX_MS
				      : c->retry_ms * 2u;
	}
}

void radiant_sensor_settings_core_failed(struct radiant_sensor_settings_core *c,
					 const char *key)
{
	struct radiant_sensor_settings_entry *e;

	if (c == NULL || !radiant_sensor_settings_key_valid(key)) {
		return;
	}
	e = find(c, key);
	if (e != NULL) {
		e->dirty = true;
		c->flush_wanted = true;
		c->pass_failed = true;
	}
}
