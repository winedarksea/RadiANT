/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fake_nvm.c - include/radiant/radiant_node_nvm.h against RAM, with a reboot you can call.
 *
 * Provenance: docs/decisions/0009-hostless-node-identity.md and
 * include/radiant/radiant_node_nvm.h.
 *
 * See fake_nvm.h for why this exists: the properties this phase must assert
 * (a counter that survives a power cycle, a write that fails) belong to the
 * seam, not to NVS, so the seam gets an implementation that can do both on
 * demand - as fake_radio.c is to the radio HAL.
 *
 * No allocation, no threads, fixed records. The record set is closed because
 * radiant_node_nvm.h's is: five names, eight with device provenance (whose
 * 120-byte certificate is why a record holds up to 120 bytes, not 16).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "fake_nvm.h"
#include <radiant/radiant_node_nvm.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
#define REC_MAX_LEN 120
#else
#define REC_MAX_LEN 16
#endif

struct rec {
	const char *key;
	uint8_t     buf[REC_MAX_LEN];
	size_t      len;      /* the length actually stored, 0 when absent */
};

static struct rec parts[] = {
	{ RADIANT_NODE_NVM_KEY_BOOT, { 0 }, 0u },
	{ RADIANT_NODE_NVM_KEY_PAIR, { 0 }, 0u },
	{ RADIANT_NODE_NVM_KEY_KDEV, { 0 }, 0u },
	{ RADIANT_NODE_NVM_KEY_EPOCH, { 0 }, 0u },
	{ RADIANT_NODE_NVM_KEY_FMT, { 0 }, 0u },
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	{ RADIANT_NODE_NVM_KEY_PROV_KEY, { 0 }, 0u },
	{ RADIANT_NODE_NVM_KEY_PROV_CERT, { 0 }, 0u },
	{ RADIANT_NODE_NVM_KEY_PROV_BOOT, { 0 }, 0u },
#endif
};

static bool     initialised;
static uint32_t fail_remaining;
static uint32_t fail_skip;
static uint32_t load_fail_remaining;
static bool     swallow;
static uint32_t stores;

static struct rec *find(const char *key)
{
	for (size_t i = 0u; i < sizeof(parts) / sizeof(parts[0]); i++) {
		if (strcmp(parts[i].key, key) == 0) {
			return &parts[i];
		}
	}
	return NULL;
}

/* ── The control surface ──────────────────────────────────────────────────── */

void fake_nvm_wipe(void)
{
	for (size_t i = 0u; i < sizeof(parts) / sizeof(parts[0]); i++) {
		memset(parts[i].buf, 0, sizeof(parts[i].buf));
		parts[i].len = 0u;
	}
	initialised = false;
	fail_remaining = 0u;
	fail_skip = 0u;
	load_fail_remaining = 0u;
	swallow = false;
	stores = 0u;
}

void fake_nvm_reboot(void)
{
	/* Contents survive - the whole point - so this is not a memset. */
	initialised = false;
}

void fake_nvm_fail_stores(uint32_t n)
{
	fail_remaining = n;
}

void fake_nvm_fail_stores_after(uint32_t skip, uint32_t n)
{
	fail_skip = skip;
	fail_remaining = n;
}

void fake_nvm_forget(const char *key)
{
	struct rec *r = find(key);

	if (r != NULL) {
		memset(r->buf, 0, sizeof(r->buf));
		r->len = 0u;
	}
}

void fake_nvm_swallow_stores(bool on)
{
	swallow = on;
}

void fake_nvm_fail_loads(uint32_t n)
{
	load_fail_remaining = n;
}

bool fake_nvm_peek_u32(const char *key, uint32_t *out)
{
	return fake_nvm_peek(key, out, sizeof(uint32_t));
}

bool fake_nvm_peek(const char *key, void *out, size_t len)
{
	const struct rec *r = find(key);

	if (r == NULL || r->len == 0u || r->len != len || out == NULL) {
		return false;
	}
	memcpy(out, r->buf, len);
	return true;
}

uint32_t fake_nvm_store_count(void)
{
	return stores;
}

/* ── radiant_node_nvm.h ───────────────────────────────────────────────────────────── */

int radiant_node_nvm_init(void)
{
	initialised = true;
	return RADIANT_NODE_NVM_OK;
}

int radiant_node_nvm_load(const char *key, void *out, size_t len)
{
	const struct rec *r;

	if (key == NULL || out == NULL || len == 0u || len > REC_MAX_LEN) {
		return RADIANT_NODE_NVM_EINVAL;
	}
	if (!initialised) {
		return RADIANT_NODE_NVM_EIO;
	}
	r = find(key);
	if (r == NULL) {
		return RADIANT_NODE_NVM_EINVAL;
	}
	if (load_fail_remaining > 0u) {
		/* A read error, present record or not: never ENOENT, which is
		 * the one answer a caller may act on as "first boot". */
		load_fail_remaining--;
		return RADIANT_NODE_NVM_EIO;
	}
	if (r->len == 0u) {
		return RADIANT_NODE_NVM_ENOENT;
	}
	if (r->len != len) {
		return RADIANT_NODE_NVM_EIO;
	}
	memcpy(out, r->buf, len);
	return RADIANT_NODE_NVM_OK;
}

int radiant_node_nvm_store(const char *key, const void *val, size_t len)
{
	struct rec *r;

	if (key == NULL || val == NULL || len == 0u || len > REC_MAX_LEN) {
		return RADIANT_NODE_NVM_EINVAL;
	}
	if (!initialised) {
		return RADIANT_NODE_NVM_EIO;
	}
	r = find(key);
	if (r == NULL) {
		return RADIANT_NODE_NVM_EINVAL;
	}

	stores++;

	if (fail_skip > 0u) {
		fail_skip--;
	} else if (fail_remaining > 0u) {
		fail_remaining--;
		return RADIANT_NODE_NVM_EIO;
	}
	if (swallow) {
		/* Reported as durable, never written; radiant_node_ident.c's re-read
		 * has to catch this. */
		return RADIANT_NODE_NVM_OK;
	}

	memcpy(r->buf, val, len);
	r->len = len;
	return RADIANT_NODE_NVM_OK;
}

/* A write like any other: counted, and failed or swallowed by the same
 * controls, so an interrupted radiant_node_ident_wipe() is assertable. */
int radiant_node_nvm_delete(const char *key)
{
	struct rec *r;

	if (key == NULL) {
		return RADIANT_NODE_NVM_EINVAL;
	}
	if (!initialised) {
		return RADIANT_NODE_NVM_EIO;
	}
	r = find(key);
	if (r == NULL) {
		return RADIANT_NODE_NVM_EINVAL;
	}

	stores++;

	if (fail_skip > 0u) {
		fail_skip--;
	} else if (fail_remaining > 0u) {
		fail_remaining--;
		return RADIANT_NODE_NVM_EIO;
	}
	if (swallow) {
		return RADIANT_NODE_NVM_OK;
	}

	memset(r->buf, 0, sizeof(r->buf));
	r->len = 0u;
	return RADIANT_NODE_NVM_OK;
}
