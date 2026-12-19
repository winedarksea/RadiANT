/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_relay.c - see act_relay.h.
 *
 * Provenance: this project's own specification
 * (docs/radiant-future-components.md 3.8).
 */
#include <string.h>

#include <radiant/radiant_act_brake.h>

#include "act_relay.h"

void act_relay_init(struct act_relay *r)
{
	memset(r, 0, sizeof(*r));
}

static struct act_relay_brake *find(struct act_relay *r, uint32_t id)
{
	for (uint8_t i = 0u; i < ACT_RELAY_BRAKES; i++) {
		if (r->b[i].used && r->b[i].id == id) {
			return &r->b[i];
		}
	}
	return NULL;
}

bool act_relay_brake(struct act_relay *r, uint32_t id, int64_t now, int applied,
		     uint16_t refresh_ms)
{
	struct act_relay_brake *b = find(r, id);

	for (uint8_t i = 0u; i < ACT_RELAY_BRAKES && b == NULL; i++) {
		if (!r->b[i].used) {
			b = &r->b[i];
			memset(b, 0, sizeof(*b));
			b->used = true;
			b->id = id;
			b->heard = now;
		}
	}
	if (b == NULL) {
		return false; /* more brakes than slots: the first ones keep it */
	}
	b->refresh_ms = refresh_ms != 0u ? refresh_ms : ACT_RELAY_DEFAULT_REFRESH_MS;
	if (b->refresh_ms < ACT_RELAY_MIN_REFRESH_MS) {
		b->refresh_ms = ACT_RELAY_MIN_REFRESH_MS; /* review 10 */
	}
	if (applied < 0) {
		/* Neither signal available (owner ruling 9): the last state
		 * holds, and this is no report, so the silence rule still
		 * runs from the last one. */
		return true;
	}
	b->applied = applied == 1;
	b->heard = now;
	return true;
}

uint16_t act_relay_refresh_of(const uint8_t page[8])
{
	struct radiant_act_brake_sources s;

	if (page == NULL || radiant_act_brake_decl16_decode(page, &s) != 0 ||
	    s.refresh_10ms == 0u || s.refresh_10ms > 0xFCu) {
		return 0u;
	}
	return (uint16_t)(s.refresh_10ms * 10u);
}

void act_relay_forget(struct act_relay *r, uint32_t id)
{
	struct act_relay_brake *b = find(r, id);

	if (b != NULL) {
		memset(b, 0, sizeof(*b));
	}
}

bool act_relay_applied(const struct act_relay *r, int64_t now)
{
	for (uint8_t i = 0u; i < ACT_RELAY_BRAKES; i++) {
		const struct act_relay_brake *b = &r->b[i];

		/* rule 2: any brake; rule 4: silence for 3 intervals clears */
		if (b->used && b->applied &&
		    now - b->heard < (int64_t)ACT_RELAY_SILENT_INTERVALS * b->refresh_ms) {
			return true;
		}
	}
	return false;
}

enum act_relay_action act_relay_tick(struct act_relay *r, int64_t now)
{
	for (uint8_t i = 0u; i < ACT_RELAY_BRAKES; i++) {
		struct act_relay_brake *b = &r->b[i];

		/* rule 4: silent for 3 intervals no longer counts as applied
		 * (and no longer keeps act_relay_busy() true) */
		if (b->used && b->applied &&
		    now - b->heard >= (int64_t)ACT_RELAY_SILENT_INTERVALS * b->refresh_ms) {
			b->applied = false;
		}
	}
	if (act_relay_applied(r, now)) {
		r->cancels_left = 0u;
		/* rule 3: force at once, then again before 1 s */
		if (!r->lit || now - r->last_force >= ACT_RELAY_REFRESH_MS) {
			r->lit = true;
			r->last_force = now;
			r->forces++;
			return ACT_RELAY_FORCE;
		}
		return ACT_RELAY_NONE;
	}
	if (r->lit) {
		/* rule 4: released or silent - cancel, three times */
		r->lit = false;
		r->cancels_left = ACT_RELAY_CANCELS;
		r->cancel_retries = 0u;
		r->last_cancel = now - ACT_RELAY_CANCEL_GAP_MS;
	}
	if (r->cancels_left != 0u && now - r->last_cancel >= ACT_RELAY_CANCEL_GAP_MS) {
		r->cancels_left--;
		r->last_cancel = now;
		r->cancels++;
		return ACT_RELAY_CANCEL;
	}
	return ACT_RELAY_NONE;
}

void act_relay_missed(struct act_relay *r, int64_t now, enum act_relay_action a)
{
	if (a == ACT_RELAY_FORCE && r->lit) {
		/* again after the cancel gap, not a whole refresh later */
		r->last_force = now - ACT_RELAY_REFRESH_MS + ACT_RELAY_CANCEL_GAP_MS;
	} else if (a == ACT_RELAY_CANCEL && !r->lit &&
		   r->cancel_retries < ACT_RELAY_CANCELS) {
		r->cancel_retries++;
		r->cancels_left++;
	}
}

bool act_relay_busy(const struct act_relay *r)
{
	for (uint8_t i = 0u; i < ACT_RELAY_BRAKES; i++) {
		if (r->b[i].used && r->b[i].applied) {
			return true;
		}
	}
	return r->lit || r->cancels_left != 0u;
}
