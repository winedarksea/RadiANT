/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_ble_call.c - see eq_ble_call.h.
 *
 * Provenance: this project's own specification (docs/radiant-dual-radio.md
 * 5.5, docs/radiant-actuator.md 23.1/23.8).
 */
#include <string.h>

#include "eq_ble_call.h"

#define AD_SVC_DATA128 0x21u

/* CCA40007-D02F-4955-9D18-249D5C55801B, little-endian (23.1). */
static const uint8_t call_uuid[16] = {
	0x1B, 0x80, 0x55, 0x5C, 0x9D, 0x24, 0x18, 0x9D,
	0x55, 0x49, 0x2F, 0xD0, 0x07, 0x00, 0xA4, 0xCC,
};

bool eq_call_parse(const uint8_t *ad, size_t len)
{
	size_t i = 0;

	while (ad != NULL && i < len) {
		size_t n = ad[i];

		if (n == 0u || i + 1u + n > len) {
			return false;
		}
		/* type, the UUID, at least the role byte */
		if (ad[i + 1u] == AD_SVC_DATA128 && n >= 1u + 16u + 1u &&
		    memcmp(&ad[i + 2u], call_uuid, sizeof(call_uuid)) == 0) {
			return true;
		}
		i += 1u + n;
	}
	return false;
}

uint16_t eq_call_scan_interval(const struct eq_call *c)
{
	return c->any ? EQ_CALL_SCAN_INTERVAL_FAST : EQ_CALL_SCAN_INTERVAL;
}

bool eq_rescan_fast(uint32_t now, uint32_t ended, bool any)
{
	return any && now - ended < EQ_RESCAN_MS;
}

void eq_call_reset(struct eq_call *c)
{
	memset(c, 0, sizeof(*c));
}

void eq_call_heard(struct eq_call *c, int64_t now, const uint8_t addr[7])
{
	if (!c->any) {
		c->any = true;
		c->t0 = now;
		memcpy(c->addr, addr, sizeof(c->addr));
	} else if (memcmp(c->addr, addr, sizeof(c->addr)) != 0) {
		c->two = true;
	}
}

enum eq_call_verdict eq_call_decide(struct eq_call *c, int64_t now, uint8_t out[7])
{
	enum eq_call_verdict v;

	if (!c->any || now - c->t0 < EQ_CALL_COLLECT_MS) {
		return EQ_CALL_WAIT;
	}
	v = c->two ? EQ_CALL_TWO : EQ_CALL_TAKE;
	if (v == EQ_CALL_TAKE) {
		memcpy(out, c->addr, sizeof(c->addr));
	}
	eq_call_reset(c);
	return v;
}

void eq_again_reset(struct eq_again *a)
{
	memset(a, 0, sizeof(*a));
}

void eq_again_linked(struct eq_again *a, uint8_t link, const uint8_t addr[7], bool bonded)
{
	eq_again_reset(a);
	a->linked = bonded;
	a->link = link;
	memcpy(a->addr, addr, sizeof(a->addr));
}

void eq_again_secured(struct eq_again *a, int64_t now, uint8_t link)
{
	if (a->linked && a->link == link && !a->secured) {
		a->secured = true;
		a->t = now;
	}
}

void eq_again_ended(struct eq_again *a, int64_t now, uint8_t link, uint8_t reason)
{
	if (!a->linked || a->link != link) {
		return;
	}
	a->linked = false;
	a->proven = a->secured && reason == EQ_AGAIN_REASON &&
		    now - a->t <= EQ_AGAIN_AT_ONCE_MS;
	a->t = now;
}

bool eq_again_take(struct eq_again *a, int64_t now, int64_t left_ms, const uint8_t addr[7])
{
	bool take = a->proven && now - a->t <= EQ_AGAIN_VALID_MS &&
		    left_ms >= EQ_AGAIN_LEFT_MS && memcmp(a->addr, addr, sizeof(a->addr)) == 0;

	a->proven = false;
	return take;
}
