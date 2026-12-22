/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_light_adapter.c - see radiant_light_adapter.h.
 */

#include <string.h>

#include <radiant/radiant_light_adapter.h>

static void post(uint32_t source, uint8_t field_id, uint8_t field_type,
		 int64_t raw, uint64_t t_us)
{
	struct radiant_sample s = {
		.source = source,
		.field_id = field_id,
		.field_type = field_type,
		.flags = 0u,
		.exp = 0,
		.raw = raw,
		.t_us = t_us,
	};

	radiant_bridge_post(&s);
}

static void forget_values(struct radiant_light_adapter *a)
{
	a->last_on = -1;
	a->last_mode = -1;
	a->last_intensity = -1;
	a->last_type = -1;
	a->last_battery = -1;
	a->last_connected = -1;
	a->last_index = -1;
}

void radiant_light_adapter_init(struct radiant_light_adapter *a)
{
	if (a == NULL) {
		return;
	}
	memset(a, 0, sizeof(*a));
	forget_values(a);
}

static uint32_t post_available(struct radiant_light_adapter *a, uint32_t source,
			       bool available, bool force, uint64_t t_us)
{
	if (!force && a->posted_available && a->available == available) {
		return 0u;
	}
	struct radiant_sample s = {
		.source = source,
		.field_id = RADIANT_LIGHT_FIELD_AVAILABLE,
		.field_type = RADIANT_FIELD_BOOLEAN_STATE,
		/* a presence marker (the header): its 1 holds liveness, its 0
		 * does not re-arm it */
		.flags = RADIANT_SAMPLE_PRESENCE,
		.exp = 0,
		.raw = available ? 1 : 0,
		.t_us = t_us,
	};

	a->available = available;
	a->posted_available = true;
	if (available) {
		a->beat_us = t_us;
	}
	radiant_bridge_post(&s);
	return 1u;
}

static uint32_t post_if(int32_t *last, int32_t value, bool force, uint32_t source,
			uint8_t field_id, uint8_t field_type, uint64_t t_us)
{
	if (!force && *last == value) {
		return 0u;
	}
	*last = value;
	post(source, field_id, field_type, value, t_us);
	return 1u;
}

static bool adopt(struct radiant_light_adapter *a, uint8_t index, uint64_t t_us)
{
	a->own_index = index;
	a->have_own = true;
	a->have_cand = false;
	a->own_seen_us = t_us;
	return true;
}

/* Is this page 1 the light's own state (see the header)? */
static bool own_state(struct radiant_light_adapter *a, uint8_t index, uint64_t t_us)
{
	if (!a->have_own) {
		/* 0 (unconnected) and 1 (main) are only ever the light itself. */
		if (index <= RADIANT_PROFILE_LIGHT_INDEX_MAIN) {
			return adopt(a, index, t_us);
		}
		/* 2-63 heard first may be a main light's relayed secondary: hold
		 * it, and let a lower index heard meanwhile win. */
		if (!a->have_cand || index < a->cand_index) {
			a->cand_index = index;
			a->cand_since_us = t_us;
			a->have_cand = true;
			return false;
		}
		if (index == a->cand_index &&
		    t_us - a->cand_since_us >= RADIANT_LIGHT_INDEX_HOLD_US) {
			return adopt(a, index, t_us);
		}
		return false;
	}
	if (index <= a->own_index || t_us - a->own_seen_us >= RADIANT_LIGHT_INDEX_HOLD_US) {
		return adopt(a, index, t_us);
	}
	return false;
}

static uint32_t on_state(struct radiant_light_adapter *a, uint32_t source,
			 const struct radiant_profile_light_state *s, uint64_t t_us)
{
	uint32_t n = 0u;
	bool force = (++a->since_repost >= RADIANT_LIGHT_REPOST);

	if (force) {
		a->since_repost = 0u;
		n += post_available(a, source, true, true, t_us);
	}
	n += post_if(&a->last_on, s->mode != 0u ? 1 : 0, force, source,
		     RADIANT_LIGHT_FIELD_ON, RADIANT_FIELD_BOOLEAN_STATE, t_us);
	n += post_if(&a->last_mode, s->mode, force, source, RADIANT_LIGHT_FIELD_MODE,
		     RADIANT_FIELD_ENUM_GENERIC, t_us);
	if (s->intensity <= 100u) {
		n += post_if(&a->last_intensity, s->intensity, force, source,
			     RADIANT_LIGHT_FIELD_INTENSITY, RADIANT_FIELD_PERCENTAGE, t_us);
	} else {
		a->last_intensity = -1;
	}
	n += post_if(&a->last_type, s->light_type, force, source,
		     RADIANT_LIGHT_FIELD_LIGHT_TYPE, RADIANT_FIELD_ENUM_GENERIC, t_us);
	n += post_if(&a->last_battery, s->battery, force, source,
		     RADIANT_LIGHT_FIELD_BATTERY, RADIANT_FIELD_ENUM_GENERIC, t_us);
	n += post_if(&a->last_connected, s->light_index != 0u ? 1 : 0, force, source,
		     RADIANT_LIGHT_FIELD_CONNECTED, RADIANT_FIELD_BOOLEAN_STATE, t_us);
	n += post_if(&a->last_index, s->light_index, force, source,
		     RADIANT_LIGHT_FIELD_LIGHT_INDEX, RADIANT_FIELD_ENUM_GENERIC, t_us);
	return n;
}

uint32_t radiant_light_adapter_decode(struct radiant_light_adapter *a, uint32_t source,
				      const uint8_t body8[8], uint64_t t_us)
{
	struct radiant_profile_light_state s;
	uint32_t n = 0u;

	if (a == NULL || body8 == NULL) {
		return 0u;
	}
	a->last_any_us = t_us;
	if (!a->heard) {
		a->heard = true;
		n += post_available(a, source, true, false, t_us);
	} else if (t_us - a->beat_us >= RADIANT_LIGHT_KEEPALIVE_US) {
		/* the keepalive (the header): only a page sends it */
		n += post_available(a, source, true, true, t_us);
	}
	if (body8[0] != RADIANT_PROFILE_LIGHT_PAGE_STATE ||
	    radiant_profile_light_decode_state(body8, &s) != 0 ||
	    s.light_index > RADIANT_PROFILE_LIGHT_INDEX_MAX ||
	    !own_state(a, s.light_index, t_us)) {
		return n;
	}
	return n + on_state(a, source, &s, t_us);
}

uint32_t radiant_light_adapter_tick(struct radiant_light_adapter *a, uint32_t source,
				    uint64_t now_us)
{
	if (a == NULL) {
		return 0u;
	}
	if (!a->posted_available) {
		/* From connection until the first page: unavailable. */
		return post_available(a, source, false, true, now_us);
	}
	if (a->heard && now_us - a->last_any_us >= RADIANT_LIGHT_TIMEOUT_US) {
		a->heard = false;
		a->have_own = false;
		a->have_cand = false;
		forget_values(a);
		return post_available(a, source, false, false, now_us);
	}
	return 0u;
}
