/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_shift.c - ANT+ Shifting, device type 0x22. See
 * radiant_profile_shift.h for the provenance and the API-level rules.
 *
 * No cryptography in this file and no call to radiant_sec. No radiant header
 * and no bridge header, direct or transitive.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_sched.h>
#include <radiant/radiant_profile_shift.h>

/* ── Page 1 ──────────────────────────────────────────────────────────── */

static bool gear_ok(uint8_t gear, uint8_t unknown, uint8_t total)
{
	/* Table 7: a known gear must be below a known total. */
	return gear == unknown || total == 0u || gear < total;
}

int radiant_profile_shift_encode_status(const struct radiant_profile_shift_status *s,
					uint8_t *body)
{
	if (s == NULL || body == NULL) {
		return -EINVAL;
	}
	if (s->trim_seq > 0x0Fu || s->gear_rear > 31u || s->gear_front > 7u ||
	    s->total_rear > 31u || s->total_front > 7u ||
	    s->invalid_in_rear > 0x0Fu || s->invalid_out_rear > 0x0Fu ||
	    s->invalid_in_front > 0x0Fu || s->invalid_out_front > 0x0Fu ||
	    s->fail_rear > 0x0Fu || s->fail_front > 0x0Fu) {
		return -EINVAL;
	}
	if (!gear_ok(s->gear_rear, RADIANT_PROFILE_SHIFT_GEAR_REAR_UNKNOWN, s->total_rear) ||
	    !gear_ok(s->gear_front, RADIANT_PROFILE_SHIFT_GEAR_FRONT_UNKNOWN, s->total_front)) {
		return -EINVAL;
	}

	body[0] = RADIANT_PROFILE_SHIFT_PAGE_STATUS;
	body[1] = s->event_count;
	body[2] = (uint8_t)(0xF0u | s->trim_seq); /* bits 4-7 reserved 0xF */
	body[3] = (uint8_t)(s->gear_rear | (uint8_t)(s->gear_front << 5));
	body[4] = (uint8_t)(s->total_rear | (uint8_t)(s->total_front << 5));
	body[5] = (uint8_t)(s->invalid_in_rear | (uint8_t)(s->invalid_out_rear << 4));
	body[6] = (uint8_t)(s->invalid_in_front | (uint8_t)(s->invalid_out_front << 4));
	body[7] = (uint8_t)(s->fail_rear | (uint8_t)(s->fail_front << 4));
	return 0;
}

int radiant_profile_shift_decode_status(const uint8_t *body,
					struct radiant_profile_shift_status *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_SHIFT_PAGE_STATUS) {
		return -EINVAL;
	}
	out->event_count = body[1];
	out->trim_seq = (uint8_t)(body[2] & 0x0Fu);
	out->gear_rear = (uint8_t)(body[3] & 0x1Fu);
	out->gear_front = (uint8_t)(body[3] >> 5);
	out->total_rear = (uint8_t)(body[4] & 0x1Fu);
	out->total_front = (uint8_t)(body[4] >> 5);
	out->invalid_in_rear = (uint8_t)(body[5] & 0x0Fu);
	out->invalid_out_rear = (uint8_t)(body[5] >> 4);
	out->invalid_in_front = (uint8_t)(body[6] & 0x0Fu);
	out->invalid_out_front = (uint8_t)(body[6] >> 4);
	out->fail_rear = (uint8_t)(body[7] & 0x0Fu);
	out->fail_front = (uint8_t)(body[7] >> 4);
	return 0;
}

/* ── Page 2 ──────────────────────────────────────────────────────────── */

bool radiant_profile_shift_event_valid(uint8_t type, uint8_t id)
{
	if (type > RADIANT_PROFILE_SHIFT_EVENT_SYSTEM || id > 0x0Fu) {
		return false;
	}
	if (id == RADIANT_PROFILE_SHIFT_EVENT_ID_NONE) {
		return true;
	}
	if (type == RADIANT_PROFILE_SHIFT_EVENT_SYSTEM) {
		return id == RADIANT_PROFILE_SHIFT_EVENT_ID_CONFIG_CHANGED;
	}
	return id >= RADIANT_PROFILE_SHIFT_EVENT_ID_FS_FIRST &&
	       id <= RADIANT_PROFILE_SHIFT_EVENT_ID_FS_LAST;
}

int radiant_profile_shift_encode_events(const struct radiant_profile_shift_events *e,
					uint8_t *body)
{
	if (e == NULL || body == NULL) {
		return -EINVAL;
	}
	for (unsigned int i = 0u; i < RADIANT_PROFILE_SHIFT_EVENTS; i++) {
		if (!radiant_profile_shift_event_valid(e->ev[i].type, e->ev[i].id)) {
			return -EINVAL;
		}
	}

	body[0] = RADIANT_PROFILE_SHIFT_PAGE_EVENTS;
	body[1] = e->event_count;
	for (unsigned int i = 0u; i < RADIANT_PROFILE_SHIFT_EVENTS; i++) {
		/* Bits 6-7 reserved 0. */
		body[2u + i] = (uint8_t)(e->ev[i].id | (uint8_t)(e->ev[i].type << 4));
	}
	body[7] = 0u; /* reserved */
	return 0;
}

int radiant_profile_shift_decode_events(const uint8_t *body,
					struct radiant_profile_shift_events *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_SHIFT_PAGE_EVENTS) {
		return -EINVAL;
	}
	out->event_count = body[1];
	for (unsigned int i = 0u; i < RADIANT_PROFILE_SHIFT_EVENTS; i++) {
		out->ev[i].id = (uint8_t)(body[2u + i] & 0x0Fu);
		out->ev[i].type = (uint8_t)((body[2u + i] >> 4) & 0x03u);
	}
	return 0;
}

/* ── Page 3 ──────────────────────────────────────────────────────────── */

int radiant_profile_shift_encode_functions(const struct radiant_profile_shift_functions *f,
					   uint8_t *body)
{
	if (f == NULL || body == NULL) {
		return -EINVAL;
	}
	for (unsigned int i = 0u; i < RADIANT_PROFILE_SHIFT_FUNCTION_SETS; i++) {
		if ((f->flags[i] & (uint8_t)~RADIANT_PROFILE_SHIFT_FS_MASK) != 0u) {
			return -EINVAL;
		}
	}

	body[0] = RADIANT_PROFILE_SHIFT_PAGE_FUNCTIONS;
	for (unsigned int i = 0u; i < 4u; i++) {
		body[1u + i] = (uint8_t)(f->flags[2u * i] |
					 (uint8_t)(f->flags[2u * i + 1u] << 4));
	}
	body[5] = 0u;
	body[6] = 0u;
	body[7] = 0u;
	return 0;
}

int radiant_profile_shift_decode_functions(const uint8_t *body,
					   struct radiant_profile_shift_functions *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_SHIFT_PAGE_FUNCTIONS) {
		return -EINVAL;
	}
	for (unsigned int i = 0u; i < 4u; i++) {
		out->flags[2u * i] = (uint8_t)(body[1u + i] & RADIANT_PROFILE_SHIFT_FS_MASK);
		out->flags[2u * i + 1u] =
			(uint8_t)((body[1u + i] >> 4) & RADIANT_PROFILE_SHIFT_FS_MASK);
	}
	return 0;
}

/* ── Page 4 ──────────────────────────────────────────────────────────── */

int radiant_profile_shift_encode_trim(const struct radiant_profile_shift_trim *t,
				      uint8_t *body)
{
	if (t == NULL || body == NULL || t->trim_seq > 0x0Fu ||
	    t->trim_rear > t->max_rear || t->trim_front > t->max_front) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_SHIFT_PAGE_TRIM;
	body[1] = t->trim_seq; /* bits 4-7 reserved 0 */
	body[2] = t->max_rear;
	body[3] = t->max_front;
	body[4] = t->trim_rear;
	body[5] = t->trim_front;
	body[6] = 0u;
	body[7] = 0u;
	return 0;
}

int radiant_profile_shift_decode_trim(const uint8_t *body,
				      struct radiant_profile_shift_trim *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_SHIFT_PAGE_TRIM) {
		return -EINVAL;
	}
	out->trim_seq = (uint8_t)(body[1] & 0x0Fu);
	out->max_rear = body[2];
	out->max_front = body[3];
	out->trim_rear = body[4];
	out->trim_front = body[5];
	return 0;
}

/* ── Page 5 ──────────────────────────────────────────────────────────── */

int radiant_profile_shift_encode_api(uint8_t type, uint32_t level, uint8_t *body)
{
	if (body == NULL || type > RADIANT_PROFILE_SHIFT_API_TYPE_FOLLOWER) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_SHIFT_PAGE_API;
	body[1] = type;
	body[2] = (uint8_t)(level & 0xFFu);
	body[3] = (uint8_t)((level >> 8) & 0xFFu);
	body[4] = (uint8_t)((level >> 16) & 0xFFu);
	body[5] = (uint8_t)((level >> 24) & 0xFFu);
	body[6] = 0xFFu;
	body[7] = 0xFFu;
	return 0;
}

int radiant_profile_shift_decode_api(const uint8_t *body, uint8_t *type, uint32_t *level)
{
	if (body == NULL || type == NULL || level == NULL ||
	    body[0] != RADIANT_PROFILE_SHIFT_PAGE_API) {
		return -EINVAL;
	}
	*type = body[1];
	*level = (uint32_t)body[2] | ((uint32_t)body[3] << 8) |
		 ((uint32_t)body[4] << 16) | ((uint32_t)body[5] << 24);
	return 0;
}

/* ── The leader ──────────────────────────────────────────────────────── */

static bool level1(const struct radiant_profile_shift *sh)
{
	return sh->cfg.api_level >= 1u;
}

static int find_component(const struct radiant_profile_shift *sh, uint8_t component_id)
{
	for (unsigned int i = 0u; i < sh->cfg.n_components; i++) {
		if (sh->cfg.comp[i].component_id == component_id) {
			return (int)i;
		}
	}
	return -1;
}

/* 8.13.1: only the battery with the lowest state of charge is broadcast
 * regularly. Status 1 New .. 5 Critical orders by charge; 6 Charging and 7
 * Invalid rank below every real level so they are chosen only when nothing
 * else reports. */
static int lowest_battery(const struct radiant_profile_shift *sh)
{
	int best = -1;
	int best_rank = -1;

	for (unsigned int i = 0u; i < sh->cfg.n_components; i++) {
		const struct radiant_profile_shift_component *c = &sh->cfg.comp[i];
		int rank;

		if (!c->has_battery) {
			continue;
		}
		rank = (c->battery.status >= 1u && c->battery.status <= 5u)
			       ? (int)c->battery.status
			       : 0;
		if (rank > best_rank) {
			best = (int)i;
			best_rank = rank;
		}
	}
	return best;
}

static int build_78(const struct radiant_profile_shift *sh, unsigned int i, uint8_t *body)
{
	return radiant_profile_common_78(&sh->cfg.comp[i].id, sh->cfg.n_components,
					 sh->cfg.comp[i].component_id, body);
}

static int build_79(const struct radiant_profile_shift *sh, unsigned int i, uint8_t *body)
{
	return radiant_profile_common_79(&sh->cfg.comp[i].id, sh->cfg.n_components,
					 sh->cfg.comp[i].component_id, body);
}

static uint8_t battery_count(const struct radiant_profile_shift *sh)
{
	uint8_t n = 0u;

	for (unsigned int i = 0u; i < sh->cfg.n_components; i++) {
		n += sh->cfg.comp[i].has_battery ? 1u : 0u;
	}
	return n;
}

static int build_82(const struct radiant_profile_shift *sh, unsigned int i, uint8_t *body)
{
	struct radiant_profile_common_battery b = sh->cfg.comp[i].battery;

	/* 8.13: "total number of batteries in the system", not components; the
	 * identifier shares page 78's component table. */
	b.battery_count = battery_count(sh);
	b.battery_index = sh->cfg.comp[i].component_id;
	return radiant_profile_common_82(&b, body);
}

static int shift_common_80(uint8_t *body, void *user)
{
	struct radiant_profile_shift *sh = user;

	return build_78(sh, sh->comp_rr, body);
}

static int shift_common_81(uint8_t *body, void *user)
{
	struct radiant_profile_shift *sh = user;
	int rc = build_79(sh, sh->comp_rr, body);

	/* 78 then 79 for one component per cycle, then the next component. */
	sh->comp_rr = (uint8_t)((sh->comp_rr + 1u) % sh->cfg.n_components);
	return rc;
}

static int shift_common_82(uint8_t *body, void *user)
{
	struct radiant_profile_shift *sh = user;
	int i = lowest_battery(sh);

	return (i < 0) ? -ENOENT : build_82(sh, (unsigned int)i, body);
}

static int encode_page(struct radiant_profile_shift *sh, uint8_t page, uint8_t desc1,
		       uint8_t *body)
{
	int i;

	switch (page) {
	case RADIANT_PROFILE_SHIFT_PAGE_STATUS:
		return radiant_profile_shift_encode_status(&sh->status, body);
	case RADIANT_PROFILE_SHIFT_PAGE_EVENTS:
		return radiant_profile_shift_encode_events(&sh->events, body);
	case RADIANT_PROFILE_SHIFT_PAGE_FUNCTIONS:
		return radiant_profile_shift_encode_functions(&sh->functions, body);
	case RADIANT_PROFILE_SHIFT_PAGE_TRIM:
		return radiant_profile_shift_encode_trim(&sh->trim, body);
	case RADIANT_PROFILE_SHIFT_PAGE_API:
		return radiant_profile_shift_encode_api(RADIANT_PROFILE_SHIFT_API_TYPE_LEADER,
							sh->cfg.api_level, body);
	case RADIANT_PROFILE_COMMON_PAGE_78:
	case RADIANT_PROFILE_COMMON_PAGE_79:
		i = (desc1 == RADIANT_PROFILE_COMMON_INVALID_U8) ? sh->comp_rr
								 : find_component(sh, desc1);
		if (i < 0) {
			return -ENOENT;
		}
		return (page == RADIANT_PROFILE_COMMON_PAGE_78)
			       ? build_78(sh, (unsigned int)i, body)
			       : build_79(sh, (unsigned int)i, body);
	case RADIANT_PROFILE_COMMON_PAGE_82:
		i = (desc1 == RADIANT_PROFILE_COMMON_INVALID_U8) ? lowest_battery(sh)
								 : find_component(sh, desc1);
		if (i < 0 || !sh->cfg.comp[i].has_battery) {
			return -ENOENT;
		}
		return build_82(sh, (unsigned int)i, body);
	default:
		return -ENOTSUP;
	}
}

/* Request copies interrupt everything, including page 82 (8.10: "promptly
 * ... interrupting its regular transmission pattern"). Only messages 119 and
 * 120 of the cycle, which the engine fills before asking, delay one. */
static bool shift_claim(uint32_t m, uint8_t *body, void *user)
{
	struct radiant_profile_shift *sh = user;

	(void)m;
	if (sh->req_left == 0u) {
		return false;
	}
	if (encode_page(sh, sh->req_page, sh->req_desc1, body) != 0) {
		sh->req_left = 0u;
		return false;
	}
	sh->req_left--;
	return true;
}

static int shift_data_page(uint8_t page, uint8_t counter, uint8_t *body, void *user)
{
	struct radiant_profile_shift *sh = user;
	uint32_t n;

	(void)page;    /* the rotation is a shape, not a page list */
	(void)counter; /* ANT+ page 1 carries its own event count */

	n = sh->data_slots++;

	if (sh->status_left != 0u) {
		sh->status_left--;
		return encode_page(sh, RADIANT_PROFILE_SHIFT_PAGE_STATUS, 0u, body);
	}
	if (sh->events_left != 0u) {
		sh->events_left--;
		return encode_page(sh, RADIANT_PROFILE_SHIFT_PAGE_EVENTS, 0u, body);
	}
	if (sh->functions_left != 0u) {
		sh->functions_left--;
		return encode_page(sh, RADIANT_PROFILE_SHIFT_PAGE_FUNCTIONS, 0u, body);
	}
	if (sh->trim_left != 0u) {
		sh->trim_left--;
		return encode_page(sh, RADIANT_PROFILE_SHIFT_PAGE_TRIM, 0u, body);
	}
	if (level1(sh)) {
		if ((n % RADIANT_PROFILE_SHIFT_API_EVERY) ==
		    RADIANT_PROFILE_SHIFT_API_EVERY / 2u) {
			return encode_page(sh, RADIANT_PROFILE_SHIFT_PAGE_API, 0u, body);
		}
		if (sh->cfg.events && (n % RADIANT_PROFILE_SHIFT_EVENTS_EVERY) ==
					      RADIANT_PROFILE_SHIFT_EVENTS_EVERY - 1u) {
			return encode_page(sh, RADIANT_PROFILE_SHIFT_PAGE_EVENTS, 0u, body);
		}
	}
	return encode_page(sh, RADIANT_PROFILE_SHIFT_PAGE_STATUS, 0u, body);
}

int radiant_profile_shift_init(struct radiant_profile_shift *sh,
			       const struct radiant_profile_shift_cfg *cfg)
{
	struct radiant_profile_sched_cfg    sc;
	struct radiant_profile_sched_client client;
	bool any_battery = false;
	int rc;

	if (sh == NULL || cfg == NULL || cfg->api_level > 1u ||
	    cfg->n_components == 0u ||
	    cfg->n_components > RADIANT_PROFILE_SHIFT_MAX_COMPONENTS) {
		return -EINVAL;
	}
	if (cfg->api_level == 0u && (cfg->events || cfg->functions || cfg->trim)) {
		return -EINVAL;
	}
	for (unsigned int i = 0u; i < cfg->n_components; i++) {
		if (cfg->comp[i].component_id > 0x0Fu) {
			return -EINVAL;
		}
		any_battery = any_battery || cfg->comp[i].has_battery;
	}

	memset(sh, 0, sizeof(*sh));
	sh->cfg = *cfg;
	sh->rotation[0] = RADIANT_PROFILE_SHIFT_PAGE_STATUS;
	sh->status.gear_rear = RADIANT_PROFILE_SHIFT_GEAR_REAR_UNKNOWN;
	sh->status.gear_front = RADIANT_PROFILE_SHIFT_GEAR_FRONT_UNKNOWN;
	sh->status.trim_seq = cfg->trim ? 0u : RADIANT_PROFILE_SHIFT_TRIM_SEQ_UNDEFINED;

	memset(&sc, 0, sizeof(sc));
	sc.desc = NULL;
	sc.pages = sh->rotation;
	sc.n_pages = 1u;
	sc.data_page = shift_data_page;
	/* 9.3: multi-component pages 78/79 replace 80/81. They take the
	 * engine's 119/120 slots. */
	sc.common_80 = shift_common_80;
	sc.common_81 = shift_common_81;
	sc.common_82 = any_battery ? shift_common_82 : NULL;
	sc.common_82_every = RADIANT_PROFILE_SHIFT_BATTERY_EVERY;
	sc.user = sh;

	rc = radiant_profile_sched_init(&sh->sched, &sc);
	if (rc != 0) {
		return rc;
	}
	client.claim = shift_claim;
	client.user = sh;
	return radiant_profile_sched_set_client(&sh->sched, &client);
}

int radiant_profile_shift_set_status(struct radiant_profile_shift *sh,
				     const struct radiant_profile_shift_status *s)
{
	struct radiant_profile_shift_status next;
	uint8_t scratch[8];

	if (sh == NULL || s == NULL) {
		return -EINVAL;
	}
	next = *s;
	next.event_count = sh->status.event_count;
	next.trim_seq = sh->status.trim_seq;
	if (radiant_profile_shift_encode_status(&next, scratch) != 0) {
		return -EINVAL;
	}
	if (memcmp(&next, &sh->status, sizeof(next)) == 0) {
		return 0;
	}
	next.event_count = (uint8_t)(sh->status.event_count + 1u);
	sh->status = next;
	sh->status_left = RADIANT_PROFILE_SHIFT_EVENT_COPIES;
	return 1;
}

static void push_event(struct radiant_profile_shift *sh, uint8_t type, uint8_t id)
{
	memmove(&sh->events.ev[1], &sh->events.ev[0],
		sizeof(sh->events.ev[0]) * (RADIANT_PROFILE_SHIFT_EVENTS - 1u));
	sh->events.ev[0].type = type;
	sh->events.ev[0].id = id;
	sh->events.event_count++;
	sh->events_left = RADIANT_PROFILE_SHIFT_EVENT_COPIES;
}

int radiant_profile_shift_add_event(struct radiant_profile_shift *sh, uint8_t type, uint8_t id)
{
	if (sh == NULL) {
		return -EINVAL;
	}
	if (!sh->cfg.events) {
		return -ENOTSUP;
	}
	if (id == RADIANT_PROFILE_SHIFT_EVENT_ID_NONE ||
	    !radiant_profile_shift_event_valid(type, id)) {
		return -EINVAL;
	}
	push_event(sh, type, id);
	return 0;
}

int radiant_profile_shift_set_functions(struct radiant_profile_shift *sh,
					const struct radiant_profile_shift_functions *f)
{
	uint8_t scratch[8];

	if (sh == NULL || f == NULL) {
		return -EINVAL;
	}
	if (!sh->cfg.functions) {
		return -ENOTSUP;
	}
	if (radiant_profile_shift_encode_functions(f, scratch) != 0) {
		return -EINVAL;
	}
	if (memcmp(f, &sh->functions, sizeof(*f)) == 0) {
		return 0;
	}
	sh->functions = *f;
	sh->functions_left = RADIANT_PROFILE_SHIFT_CHANGE_COPIES;
	if (sh->cfg.events) {
		push_event(sh, RADIANT_PROFILE_SHIFT_EVENT_SYSTEM,
			   RADIANT_PROFILE_SHIFT_EVENT_ID_CONFIG_CHANGED);
	}
	return 1;
}

int radiant_profile_shift_set_trim(struct radiant_profile_shift *sh,
				   const struct radiant_profile_shift_trim *t)
{
	struct radiant_profile_shift_trim next;
	uint8_t scratch[8];

	if (sh == NULL || t == NULL) {
		return -EINVAL;
	}
	if (!sh->cfg.trim) {
		return -ENOTSUP;
	}
	next = *t;
	next.trim_seq = sh->trim.trim_seq;
	if (radiant_profile_shift_encode_trim(&next, scratch) != 0) {
		return -EINVAL;
	}
	if (memcmp(&next, &sh->trim, sizeof(next)) == 0) {
		return 0;
	}
	next.trim_seq = (uint8_t)((sh->trim.trim_seq + 1u) & 0x0Fu);
	sh->trim = next;
	/* 8.4: the nibble stays in step in both pages, and does not advance
	 * page 1's event count. */
	sh->status.trim_seq = next.trim_seq;
	sh->trim_left = RADIANT_PROFILE_SHIFT_CHANGE_COPIES;
	return 1;
}

static bool serves(const struct radiant_profile_shift *sh, uint8_t page, uint8_t desc1)
{
	switch (page) {
	case RADIANT_PROFILE_SHIFT_PAGE_STATUS:
		return true;
	case RADIANT_PROFILE_SHIFT_PAGE_EVENTS:
		return sh->cfg.events;
	case RADIANT_PROFILE_SHIFT_PAGE_FUNCTIONS:
		return sh->cfg.functions;
	case RADIANT_PROFILE_SHIFT_PAGE_TRIM:
		return sh->cfg.trim;
	case RADIANT_PROFILE_SHIFT_PAGE_API:
		/* 8.8.1: only for descriptor 1 == 0; and a level-0 leader has no
		 * page 5 at all. */
		return level1(sh) && desc1 == 0u;
	case RADIANT_PROFILE_COMMON_PAGE_78:
	case RADIANT_PROFILE_COMMON_PAGE_79:
		return desc1 == RADIANT_PROFILE_COMMON_INVALID_U8 ||
		       find_component(sh, desc1) >= 0;
	case RADIANT_PROFILE_COMMON_PAGE_82:
		if (desc1 == RADIANT_PROFILE_COMMON_INVALID_U8) {
			return lowest_battery(sh) >= 0;
		}
		return find_component(sh, desc1) >= 0 &&
		       sh->cfg.comp[find_component(sh, desc1)].has_battery;
	default:
		return false;
	}
}

int radiant_profile_shift_rx(struct radiant_profile_shift *sh, const uint8_t *body)
{
	uint8_t  type;
	uint32_t level;
	uint8_t  count;

	if (sh == NULL || body == NULL) {
		return -EINVAL;
	}

	if (body[0] == RADIANT_PROFILE_SHIFT_PAGE_API) {
		(void)radiant_profile_shift_decode_api(body, &type, &level);
		/* 8.8: a leader reads the level only for type 1. */
		if (type != RADIANT_PROFILE_SHIFT_API_TYPE_FOLLOWER) {
			return -EINVAL;
		}
		sh->follower_api_known = true;
		sh->follower_api = level;
		return 0;
	}

	if (body[0] != RADIANT_PROFILE_SHIFT_PAGE_REQUEST ||
	    body[7] != RADIANT_PROFILE_COMMON_REQUEST_CMD_DATA_PAGE) {
		return -EINVAL;
	}
	/* Bit 7 (reply acknowledged) is ignored: replies are broadcast. */
	count = (uint8_t)(body[5] & 0x7Fu);
	if (count == 0u) {
		return -EINVAL;
	}
	if (!serves(sh, body[6], body[3])) {
		return -ENOTSUP;
	}
	sh->req_page = body[6];
	sh->req_desc1 = body[3];
	sh->req_left = count;
	return 0;
}

enum radiant_profile_slot_kind radiant_profile_shift_next(struct radiant_profile_shift *sh,
							  uint8_t *body)
{
	if (sh == NULL || body == NULL) {
		return RADIANT_PROFILE_SLOT_IDLE;
	}
	return radiant_profile_sched_next(&sh->sched, body);
}
