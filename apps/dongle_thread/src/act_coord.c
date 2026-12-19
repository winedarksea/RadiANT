/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_coord.c - see act_coord.h.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md
 * 12.10, docs/radiant-future-components.md 2.11).
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "act_coord.h"
#include "act_kind.h"

static uint32_t tag_of(uint16_t seq, uint8_t group, uint8_t member)
{
	return ACT_COORD_TAG_BIT | ((uint32_t)seq << 8) | ((uint32_t)group << 4) | member;
}

void act_coord_init(struct act_coord *c, const struct act_coord_io *io)
{
	memset(c, 0, sizeof(*c));
	c->io = *io;
}

int act_coord_set_members(struct act_coord *c, uint8_t group, const uint64_t *uuids, uint8_t n)
{
	struct act_coord_group *g;

	if (group >= ACT_COORD_GROUPS || uuids == NULL || n == 0u || n > ACT_COORD_MEMBERS) {
		return -EINVAL;
	}
	for (uint8_t i = 0u; i < n; i++) {
		if (uuids[i] == 0u) {
			return -EINVAL;
		}
		for (uint8_t k = 0u; k < i; k++) {
			if (uuids[k] == uuids[i]) {
				return -EINVAL;
			}
		}
	}
	g = &c->g[group];
	if (g->running) {
		return -EBUSY;
	}
	memset(g, 0, sizeof(*g));
	g->used = true;
	g->n = n;
	g->state = RADIANT_ACT_STATE_NONE;
	for (uint8_t i = 0u; i < n; i++) {
		g->m[i].uuid = uuids[i];
		g->m[i].state = RADIANT_ACT_STATE_NONE;
	}
	return 0;
}

int act_coord_member_index(const struct act_coord *c, uint8_t group, uint64_t uuid)
{
	if (group >= ACT_COORD_GROUPS || !c->g[group].used) {
		return -1;
	}
	for (uint8_t i = 0u; i < c->g[group].n; i++) {
		if (c->g[group].m[i].uuid == uuid) {
			return i;
		}
	}
	return -1;
}

int act_coord_set_preset(struct act_coord *c, uint8_t group, uint8_t preset, uint8_t member,
			 const uint8_t *body, size_t len)
{
	struct act_coord_group *g;

	if (group >= ACT_COORD_GROUPS || preset >= ACT_COORD_PRESETS ||
	    len > RADIANT_ACT_BODY_MAX || (len != 0u && body == NULL)) {
		return -EINVAL;
	}
	g = &c->g[group];
	if (!g->used || member >= g->n) {
		return -EINVAL;
	}
	g->preset[preset][member].len = (uint8_t)len;
	if (len != 0u) {
		memcpy(g->preset[preset][member].body, body, len);
	}
	g->preset_defined[preset] = false;
	for (uint8_t i = 0u; i < g->n; i++) {
		if (g->preset[preset][i].len != 0u) {
			g->preset_defined[preset] = true;
		}
	}
	return 0;
}

void act_coord_aggregate(const uint8_t *states, const uint8_t *reasons, uint8_t n,
			 uint8_t *state, uint8_t *reason)
{
	bool any_open = false;
	bool all_completed = true;
	bool any_completed = false;
	bool same_state = true;
	bool same_reason = true;
	uint8_t least = 0xFFu;
	uint8_t least_reason = RADIANT_ACT_R_NONE;

	*state = RADIANT_ACT_STATE_NONE;
	*reason = RADIANT_ACT_R_NONE;
	if (n == 0u) {
		return;
	}
	for (uint8_t i = 0u; i < n; i++) {
		if (!radiant_act_state_terminal(states[i])) {
			any_open = true;
			if (states[i] < least) {
				least = states[i];
				least_reason = reasons[i];
			}
		}
		if (states[i] == RADIANT_ACT_COMPLETED) {
			any_completed = true;
		} else {
			all_completed = false;
		}
		if (states[i] != states[0]) {
			same_state = false;
		}
		if (reasons[i] != reasons[0]) {
			same_reason = false;
		}
	}
	if (any_open) {
		/* the least advanced: accepted, pending, executing */
		*state = least;
		*reason = least_reason;
	} else if (all_completed) {
		*state = RADIANT_ACT_COMPLETED;
	} else if (any_completed) {
		*state = RADIANT_ACT_PARTIAL;
	} else if (same_state) {
		*state = states[0];
		*reason = same_reason ? reasons[0] : RADIANT_ACT_R_NONE;
	} else {
		*state = RADIANT_ACT_FAILED;
	}
}

static void update(struct act_coord *c, uint8_t group)
{
	struct act_coord_group *g = &c->g[group];
	uint8_t states[ACT_COORD_MEMBERS];
	uint8_t reasons[ACT_COORD_MEMBERS];
	uint8_t n = 0u;
	bool final = true;

	for (uint8_t i = 0u; i < g->n; i++) {
		if (!g->m[i].involved) {
			continue;
		}
		if (!g->m[i].done) {
			final = false;
		}
		/* a member not heard from yet counts as accepted */
		states[n] = g->m[i].state == RADIANT_ACT_STATE_NONE ? RADIANT_ACT_ACCEPTED
								     : g->m[i].state;
		reasons[n] = g->m[i].reason;
		n++;
	}
	if (g->starting) {
		return; /* start() updates once all are sent */
	}
	act_coord_aggregate(states, reasons, n, &g->state, &g->reason);
	if (final) {
		g->running = false;
	}
	if (c->io.outcome != NULL) {
		c->io.outcome(c->io.user, group, g, final);
	}
}

static void member_failed(struct act_coord_member *m, uint8_t reason)
{
	m->state = RADIANT_ACT_FAILED;
	m->reason = reason;
	m->done = true;
	m->retry.len = 0u;
}

/* Member `i`'s body to its link. `again`: this is the retry, so a full
 * queue now ends it *failed: busy* (owner ruling 19). */
static void send_member(struct act_coord *c, uint8_t group, uint8_t i,
			const struct act_coord_body *b, bool again)
{
	struct act_coord_group *g = &c->g[group];
	struct act_coord_member *m = &g->m[i];
	int rc;

	m->retry.len = 0u;
	rc = c->io.send(c->io.user, m->uuid, b->body, b->len, tag_of(g->op_seq, group, i));
	if (rc == 0 || m->done) {
		return; /* sent; or it ended inside the call */
	}
	if (rc == -EBUSY && !again) {
		m->retry = *b;
		return;
	}
	member_failed(m, rc == -EBUSY ? RADIANT_ACT_R_BUSY : RADIANT_ACT_R_MEMBER_MISSING);
}

static int start(struct act_coord *c, uint8_t group, uint8_t op,
		 const struct act_coord_body *bodies)
{
	struct act_coord_group *g = &c->g[group];
	bool any = false;

	g->running = true;
	g->op = op;
	g->op_seq = ++c->seq;
	for (uint8_t i = 0u; i < g->n; i++) {
		struct act_coord_member *m = &g->m[i];

		m->involved = bodies[i].len != 0u || bodies[i].fail != 0u;
		m->done = false;
		m->unknown = false;
		m->state = RADIANT_ACT_STATE_NONE;
		m->reason = RADIANT_ACT_R_NONE;
		m->retry.len = 0u;
		any = any || m->involved;
	}
	if (!any) {
		g->running = false;
		return -ENOENT;
	}
	/* A result can come back inside io.send: kept, and the outcome
	 * reported once, after every member was tried. */
	g->starting = true;
	for (uint8_t i = 0u; i < g->n; i++) {
		struct act_coord_member *m = &g->m[i];

		if (!m->involved) {
			continue;
		}
		if (bodies[i].fail != 0u) {
			member_failed(m, bodies[i].fail);
		} else {
			send_member(c, group, i, &bodies[i], false);
		}
	}
	g->starting = false;
	update(c, group);
	return 0;
}

void act_coord_tick(struct act_coord *c)
{
	for (uint8_t group = 0u; group < ACT_COORD_GROUPS; group++) {
		struct act_coord_group *g = &c->g[group];
		bool sent = false;

		if (!g->used || !g->running) {
			continue;
		}
		g->starting = true;
		for (uint8_t i = 0u; i < g->n; i++) {
			struct act_coord_member *m = &g->m[i];

			if (m->involved && !m->done && m->retry.len != 0u) {
				struct act_coord_body b = m->retry;

				send_member(c, group, i, &b, true);
				sent = true;
			}
		}
		g->starting = false;
		if (sent) {
			update(c, group);
		}
	}
}

int act_coord_apply(struct act_coord *c, uint8_t group, uint8_t preset)
{
	struct act_coord_group *g;

	if (group >= ACT_COORD_GROUPS || preset >= ACT_COORD_PRESETS) {
		return -EINVAL;
	}
	g = &c->g[group];
	if (!g->used || !g->preset_defined[preset]) {
		return -ENOENT;
	}
	if (g->running) {
		return -EBUSY;
	}
	return start(c, group, preset, g->preset[preset]);
}

int act_coord_do(struct act_coord *c, uint8_t group, const uint8_t *body, size_t len)
{
	struct act_coord_body all[ACT_COORD_MEMBERS];
	struct act_coord_group *g;

	if (group >= ACT_COORD_GROUPS || body == NULL || len == 0u ||
	    len > RADIANT_ACT_BODY_MAX) {
		return -EINVAL;
	}
	g = &c->g[group];
	if (!g->used || g->n == 0u) {
		return -ENOENT;
	}
	if (g->running) {
		return -EBUSY;
	}
	memset(all, 0, sizeof(all));
	for (uint8_t i = 0u; i < g->n; i++) {
		all[i].len = (uint8_t)len;
		memcpy(all[i].body, body, len);
	}
	return start(c, group, ACT_COORD_OP_DO, all);
}

int act_coord_do_each(struct act_coord *c, uint8_t group,
		      const struct act_coord_body bodies[ACT_COORD_MEMBERS])
{
	struct act_coord_group *g;

	if (group >= ACT_COORD_GROUPS || bodies == NULL) {
		return -EINVAL;
	}
	g = &c->g[group];
	if (!g->used || g->n == 0u) {
		return -ENOENT;
	}
	if (g->running) {
		return -EBUSY;
	}
	return start(c, group, ACT_COORD_OP_DO, bodies);
}

bool act_coord_member_result(struct act_coord *c, uint32_t tag, uint8_t state, uint8_t reason)
{
	uint8_t group = (uint8_t)((tag >> 4) & 0x0Fu);
	uint8_t member = (uint8_t)(tag & 0x0Fu);
	uint16_t seq = (uint16_t)((tag >> 8) & 0xFFFFu);
	struct act_coord_group *g;
	struct act_coord_member *m;

	if (!act_coord_is_tag(tag) || group >= ACT_COORD_GROUPS) {
		return false;
	}
	g = &c->g[group];
	if (!g->used || !g->running || g->op_seq != seq || member >= g->n) {
		return false;
	}
	m = &g->m[member];
	if (!m->involved || m->done) {
		return true;
	}
	if (state == RADIANT_ACT_STATE_NONE) {
		/* No state heard. Sent (a timeout): unknown, since it may have
		 * run unheard; never sent: missing. Either way *failed: member
		 * missing* for the group, never completed over it (2.11). */
		member_failed(m, RADIANT_ACT_R_MEMBER_MISSING);
		m->unknown = reason == RADIANT_ACT_R_TIMEOUT;
	} else {
		m->state = state;
		m->reason = reason;
		m->done = radiant_act_state_terminal(state);
	}
	update(c, group);
	return true;
}

int act_coord_outcome_json(uint8_t group, const struct act_coord_group *g, bool final,
			   char *out, size_t cap)
{
	struct act_json j;
	char tmp[96];
	bool first = true;

	act_json_init(&j, out, cap);
	act_json_raw(&j, "{");
	act_json_int(&j, "group", group);
	if (g->op == ACT_COORD_OP_DO) {
		act_json_str(&j, "op", "do");
	} else {
		(void)snprintf(tmp, sizeof(tmp), "preset %u", g->op);
		act_json_str(&j, "op", tmp);
	}
	act_json_str(&j, "state", act_state_name(g->state));
	act_json_str(&j, "reason", g->state == RADIANT_ACT_COMPLETED ? "none"
				   : (act_reason_name(g->reason) != NULL ? act_reason_name(g->reason)
									  : "kind"));
	act_json_bool(&j, "final", final);
	act_json_raw(&j, "\"members\":[");
	for (uint8_t i = 0u; i < g->n; i++) {
		const struct act_coord_member *m = &g->m[i];
		const char *rn;

		if (!m->involved) {
			continue;
		}
		if (m->unknown) {
			/* sent, never answered: it may have run (2.11) */
			(void)snprintf(tmp, sizeof(tmp), "%s{\"uuid\":\"%08x%08x\",\"state\":"
				       "\"unknown\",\"reason\":\"timeout\"}", first ? "" : ",",
				       (unsigned int)(m->uuid >> 32), (unsigned int)m->uuid);
			act_json_raw(&j, tmp);
			first = false;
			continue;
		}
		if (m->state == RADIANT_ACT_COMPLETED) {
			rn = act_basis_name(m->reason);
		} else {
			rn = act_reason_name(m->reason);
			rn = rn != NULL ? rn : "kind";
		}
		(void)snprintf(tmp, sizeof(tmp), "%s{\"uuid\":\"%08x%08x\",\"state\":\"%s\","
			       "\"reason\":\"%s\"}", first ? "" : ",",
			       (unsigned int)(m->uuid >> 32), (unsigned int)m->uuid,
			       act_state_name(m->state == RADIANT_ACT_STATE_NONE ?
					      RADIANT_ACT_ACCEPTED : m->state), rn);
		act_json_raw(&j, tmp);
		first = false;
	}
	act_json_raw(&j, "]}");
	return act_json_end(&j);
}
