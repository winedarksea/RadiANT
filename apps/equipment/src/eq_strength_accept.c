/* SPDX-License-Identifier: Apache-2.0 */
/* eq_strength_accept.c - see eq_strength_accept.h. */
#include <string.h>

#include "eq_strength_accept.h"

void eq_sacc_start(struct eq_sacc *a, uint16_t first_id, int64_t now)
{
	a->run = false;
	memset(a, 0, sizeof(*a));
	a->first = first_id;
	a->due_ms = now;
	a->run = true;
}

bool eq_sacc_due(const struct eq_sacc *a, int64_t now)
{
	return a->run && a->made < EQ_SACC_TOTAL && now >= a->due_ms;
}

int eq_sacc_made(struct eq_sacc *a, int32_t id, int64_t now)
{
	if (id != (int32_t)a->first + a->made) {
		return -1;
	}
	if (a->made == 0u) {
		a->first_ms = now;
		a->due_ms = now;
	} else {
		if (now - a->last_ms > (int64_t)a->max_gap_ms) {
			a->max_gap_ms = (uint32_t)(now - a->last_ms);
		}
		if (now - a->due_ms > EQ_SACC_LATE_MS) {
			a->late++;
			a->due_ms = now;
		}
	}
	a->last_ms = now;
	a->due_ms += EQ_SACC_PERIOD_MS;
	a->made++;
	return a->made % EQ_SACC_SET == 0u ? 1 : 0;
}

int32_t eq_sacc_sent(struct eq_sacc *a, const uint8_t page[8])
{
	uint16_t id = (uint16_t)(page[1] | (page[2] << 8));
	uint16_t k = (uint16_t)(id - a->first);

	/* page 2, byte 5 bit 6: stored (a history reply) */
	if (!a->run || page[0] != 2u || (page[5] & 0x40u) != 0u || k >= EQ_SACC_TOTAL) {
		return -1;
	}
	a->sends++;
	if (!eq_sacc_seen(a, k)) {
		a->seen[k / 8u] |= (uint8_t)(1u << (k % 8u));
		a->unique++;
	}
	return id;
}

bool eq_sacc_over(const struct eq_sacc *a, int64_t now)
{
	return a->run && a->made == EQ_SACC_TOTAL && now - a->last_ms >= EQ_SACC_DRAIN_MS;
}

bool eq_sacc_seen(const struct eq_sacc *a, uint16_t k)
{
	return (a->seen[k / 8u] & (1u << (k % 8u))) != 0u;
}
