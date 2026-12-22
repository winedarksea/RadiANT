/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_text.c - see act_text.h.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md,
 * docs/radiant-future-components.md 2.5 and 2.11).
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "act_text.h"

/* ── Topics ─────────────────────────────────────────────────────────────── */

static int hex16(const char *p, uint64_t *out)
{
	uint64_t v = 0u;

	for (size_t i = 0u; i < 16u; i++) {
		char c = p[i];
		uint8_t d;

		if (c >= '0' && c <= '9') {
			d = (uint8_t)(c - '0');
		} else if (c >= 'a' && c <= 'f') {
			d = (uint8_t)(c - 'a' + 10);
		} else {
			return -EINVAL;
		}
		v = (v << 4) | d;
	}
	*out = v;
	return 0;
}

/* "radiant/<bridge>/" and what follows: the rest, or NULL. */
static const char *after_bridge(const char *t, size_t len, const char *bridge, size_t *rest)
{
	static const char head[] = "radiant/";
	size_t hl = sizeof(head) - 1u;
	size_t bl;

	if (t == NULL || bridge == NULL) {
		return NULL;
	}
	bl = strlen(bridge);
	if (len < hl + bl + 1u || memcmp(t, head, hl) != 0 || memcmp(t + hl, bridge, bl) != 0 ||
	    t[hl + bl] != '/') {
		return NULL;
	}
	*rest = len - hl - bl - 1u;
	return t + hl + bl + 1u;
}

int act_text_topic_component(const char *t, size_t len, const char *bridge, uint64_t *uuid)
{
	static const char tail[] = "/act/set";
	size_t tl = sizeof(tail) - 1u;
	size_t rest;
	const char *p = after_bridge(t, len, bridge, &rest);

	if (p == NULL || uuid == NULL || rest != 16u + tl || memcmp(p + 16, tail, tl) != 0) {
		return -EINVAL;
	}
	return hex16(p, uuid);
}

int act_text_topic_group(const char *t, size_t len, const char *bridge, uint8_t *group)
{
	static const char head[] = "act/group/";
	static const char tail[] = "/set";
	size_t hl = sizeof(head) - 1u;
	size_t tl = sizeof(tail) - 1u;
	size_t rest;
	const char *p = after_bridge(t, len, bridge, &rest);

	if (p == NULL || group == NULL || rest != hl + 1u + tl || memcmp(p, head, hl) != 0 ||
	    memcmp(p + hl + 1u, tail, tl) != 0 || p[hl] < '0' || p[hl] > '9' ||
	    (uint8_t)(p[hl] - '0') >= ACT_COORD_GROUPS) {
		return -EINVAL;
	}
	*group = (uint8_t)(p[hl] - '0');
	return 0;
}

void act_text_uuid(uint64_t uuid, char out[17])
{
	(void)snprintf(out, 17, "%08x%08x", (unsigned int)(uuid >> 32), (unsigned int)uuid);
}

/* ── Payloads ───────────────────────────────────────────────────────────── */

#define MIN_LEN(a, b) ((a) < (b) ? (a) : (b))

static size_t trim(const char *p, size_t len)
{
	while (len > 0u && (p[len - 1u] == ' ' || p[len - 1u] == '\r' || p[len - 1u] == '\n')) {
		len--;
	}
	return len;
}

/* "id=<n>" in [0, 65535], as act_kind_command() takes it: 1 it is one, 0
 * not an id=, -EINVAL a bad one. */
static int id_token(const char *t, size_t tl, int32_t *id)
{
	uint32_t v = 0u;

	if (tl < 3u || memcmp(t, "id=", 3u) != 0) {
		return 0;
	}
	if (tl == 3u || tl > 8u) {
		return -EINVAL;
	}
	for (size_t i = 3u; i < tl; i++) {
		if (t[i] < '0' || t[i] > '9') {
			return -EINVAL;
		}
		v = v * 10u + (uint32_t)(t[i] - '0');
	}
	if (v > 0xFFFFu) {
		return -EINVAL;
	}
	*id = (int32_t)v;
	return 1;
}

/* The arguments of the dongle's own verbs: "pair [head_unit|coordinator]
 * [id=<n>]" (role != NULL) and "forget [id=<n>]". The id is taken first,
 * so that a refusal still carries it, as a component command's does: a
 * "pair id=7" refused for want of it was answered "pair refused 0" with
 * no id, and the id never reached the pairing's later results. */
static int own_verb_args(const char *rest, size_t rl, uint8_t *role, struct act_text_req *r)
{
	const char *q = rest;
	size_t ql = rl;
	const char *w;
	size_t wl;
	bool have_role = false;
	bool have_id = false;
	int32_t id = -1;

	while (act_token(&q, &ql, &w, &wl)) {
		if (id_token(w, wl, &id) > 0) {
			r->id = id;
		}
	}
	while (act_token(&rest, &rl, &w, &wl)) {
		int t = id_token(w, wl, &id);

		if (t < 0 || (t > 0 && have_id)) {
			return -EINVAL;
		}
		if (t > 0) {
			have_id = true;
			continue;
		}
		if (role == NULL || have_role) {
			return -EINVAL;
		}
		if (act_word_is(w, wl, "coordinator")) {
			*role = RADIANT_ACT_ROLE_COORDINATOR;
		} else if (!act_word_is(w, wl, "head_unit")) {
			return -EINVAL;
		}
		have_role = true;
	}
	return 0;
}

int act_text_component(const char *p, size_t len, const struct act_kind *k, uint8_t seq,
		       struct act_text_req *r)
{
	const char *rest = p;
	size_t rl;
	const char *w;
	size_t wl;
	int n;

	if (p == NULL || r == NULL) {
		return -EINVAL;
	}
	memset(r, 0, sizeof(*r));
	r->id = -1;
	len = trim(p, len);
	rl = len;
	if (!act_token(&rest, &rl, &w, &wl)) {
		return -EINVAL;
	}
	(void)snprintf(r->name, sizeof(r->name), "%.*s", (int)MIN_LEN(wl, sizeof(r->name) - 1u), w);
	if (act_word_is(w, wl, "forget")) {
		r->op = ACT_TEXT_FORGET;
		return own_verb_args(rest, rl, NULL, r);
	}
	if (act_word_is(w, wl, "pair")) {
		r->op = ACT_TEXT_PAIR;
		r->role = RADIANT_ACT_ROLE_HEAD_UNIT;
		return own_verb_args(rest, rl, &r->role, r);
	}
	n = act_kind_command(k, p, len, ACT_REASON_NONE, seq, r->body, r->name, &r->id);
	if (n <= 0) {
		return -EINVAL;
	}
	r->op = ACT_TEXT_COMMAND;
	r->len = (uint8_t)n;
	return 0;
}

static int uuid_token(const char *tok, size_t tl, uint64_t *uuid)
{
	if (tl != 16u || hex16(tok, uuid) != 0 || *uuid == 0u) {
		return -EINVAL;
	}
	return 0;
}

static int member_of(const struct act_coord_group *g, uint64_t uuid)
{
	for (uint8_t i = 0u; g != NULL && i < g->n; i++) {
		if (g->m[i].uuid == uuid) {
			return i;
		}
	}
	return -1;
}

/* "preset <p> <uuid>=<command>;<uuid>=<command>..." */
static int parse_preset(const char *rest, size_t rl, const struct act_coord_group *g,
			act_text_kind_of_fn kind_of, void *user, uint8_t seq,
			struct act_text_req *r)
{
	const char *tok;
	size_t tl;
	int32_t v;

	if (g == NULL || !g->used || !act_token(&rest, &rl, &tok, &tl) ||
	    act_parse_int(tok, tl, 0, ACT_COORD_PRESETS - 1, &v) != 0) {
		return -EINVAL;
	}
	r->op = ACT_TEXT_PRESET;
	r->preset = (uint8_t)v;
	while (rl > 0u) {
		const char *item;
		size_t il = 0u;
		uint64_t uuid;
		int m;
		int n;

		while (rl > 0u && (*rest == ' ' || *rest == ';')) {
			rest++;
			rl--;
		}
		if (rl == 0u) {
			break;
		}
		item = rest;
		while (il < rl && item[il] != ';') {
			il++;
		}
		rest += il;
		rl -= il;
		if (il < 18u || item[16] != '=' || uuid_token(item, 16u, &uuid) != 0) {
			return -EINVAL;
		}
		m = member_of(g, uuid);
		if (m < 0) {
			return -EINVAL; /* only a configured member takes part */
		}
		n = act_kind_command(kind_of != NULL ? kind_of(user, uuid) : NULL, item + 17,
				     il - 17u, ACT_REASON_PRESET, seq, r->bodies[m].body, NULL,
				     NULL);
		if (n <= 0) {
			return -EINVAL;
		}
		r->bodies[m].len = (uint8_t)n;
		r->n++;
	}
	return r->n != 0u ? 0 : -EINVAL;
}

int act_text_group(const char *p, size_t len, const struct act_coord_group *g,
		   act_text_kind_of_fn kind_of, void *user, uint8_t seq, struct act_text_req *r)
{
	const char *rest = p;
	size_t rl;
	const char *w;
	size_t wl;
	const char *tok;
	size_t tl;
	int32_t v;

	if (p == NULL || r == NULL) {
		return -EINVAL;
	}
	memset(r, 0, sizeof(*r));
	rl = trim(p, len);
	if (!act_token(&rest, &rl, &w, &wl)) {
		return -EINVAL;
	}
	if (act_word_is(w, wl, "members")) {
		r->op = ACT_TEXT_MEMBERS;
		while (act_token(&rest, &rl, &tok, &tl)) {
			if (r->n == ACT_COORD_MEMBERS || uuid_token(tok, tl, &r->uuids[r->n]) != 0) {
				return -EINVAL;
			}
			r->n++;
		}
		return r->n != 0u ? 0 : -EINVAL;
	}
	if (act_word_is(w, wl, "preset")) {
		return parse_preset(rest, rl, g, kind_of, user, seq, r);
	}
	if (act_word_is(w, wl, "apply")) {
		if (!act_token(&rest, &rl, &tok, &tl) ||
		    act_parse_int(tok, tl, 0, ACT_COORD_PRESETS - 1, &v) != 0 ||
		    act_token(&rest, &rl, &tok, &tl)) {
			return -EINVAL;
		}
		r->op = ACT_TEXT_APPLY;
		r->preset = (uint8_t)v;
		return 0;
	}
	if (act_word_is(w, wl, "do")) {
		if (g == NULL || !g->used) {
			return -EINVAL;
		}
		r->op = ACT_TEXT_DO;
		for (uint8_t i = 0u; i < g->n; i++) {
			const struct act_kind *k =
				kind_of != NULL ? kind_of(user, g->m[i].uuid) : NULL;
			int n = act_kind_command(k, rest, rl, ACT_REASON_NONE, seq,
						 r->bodies[i].body, NULL, NULL);

			if (n > 0) {
				r->bodies[i].len = (uint8_t)n;
				r->n++;
			} else {
				/* a word this member cannot take: it takes part
				 * and fails, never left out silently (2.11) */
				r->bodies[i].len = 0u;
				r->bodies[i].fail = k != NULL ? RADIANT_ACT_R_NOT_SUPPORTED
							      : RADIANT_ACT_R_MEMBER_MISSING;
			}
		}
		return r->n != 0u ? 0 : -EINVAL;
	}
	return -EINVAL;
}

int act_text_result(const char *name, uint8_t state, uint8_t reason, const char *transport,
		    int32_t id, char *out, size_t cap)
{
	const char *sn = transport;
	int n;

	if (sn == NULL && state != RADIANT_ACT_STATE_NONE) {
		sn = act_state_name(state);
	} else {
		if (sn == NULL) {
			/* no state heard: sent and never answered (it may have
			 * run), or never sent */
			sn = reason == RADIANT_ACT_R_TIMEOUT ? "unknown" : "lost";
		}
		reason = 0u;
	}
	if (name == NULL || name[0] == '\0') {
		name = "?";
	}
	if (id >= 0) {
		n = snprintf(out, cap, "%s %s %u id=%ld", name, sn, reason, (long)id);
	} else {
		n = snprintf(out, cap, "%s %s %u", name, sn, reason);
	}
	return n < 0 || (size_t)n >= cap ? -1 : n;
}

int act_text_group_refused(uint8_t group, const char *op, int err, char *out, size_t cap)
{
	struct act_json j;
	char word[16];
	size_t n = 0u;

	/* the payload's first word, as far as it is a word (no JSON quoting) */
	while (op != NULL && op[n] != '\0' && n < sizeof(word) - 1u &&
	       ((op[n] >= 'a' && op[n] <= 'z') || (op[n] >= '0' && op[n] <= '9') ||
		op[n] == '_')) {
		word[n] = op[n];
		n++;
	}
	word[n] = '\0';
	act_json_init(&j, out, cap);
	act_json_raw(&j, "{");
	act_json_int(&j, "group", group);
	act_json_str(&j, "op", n != 0u ? word : "?");
	act_json_str(&j, "state", "refused");
	act_json_str(&j, "reason", err == -EINVAL   ? "invalid"
				   : err == -EBUSY  ? "busy"
				   : err == -ENOENT ? "undefined"
						    : "error");
	act_json_bool(&j, "final", true);
	act_json_raw(&j, "\"members\":[]}");
	return act_json_end(&j);
}

/* ── The view ───────────────────────────────────────────────────────────── */

void act_view_init(struct act_view *v, const struct act_kind *k)
{
	memset(v, 0, sizeof(*v));
	v->kind = k;
}

static void hear_record(struct act_view *v, int64_t now, const uint8_t page[8])
{
	struct radiant_act_record r;
	struct act_view_record *slot = NULL;

	if (radiant_act_record_decode(page, &r) != 0 || r.quantity == 0u) {
		return;
	}
	for (uint8_t i = 0u; i < ACT_VIEW_RECORDS && slot == NULL; i++) {
		if (v->rec[i].used && v->rec[i].r.quantity == r.quantity) {
			slot = &v->rec[i];
		}
	}
	for (uint8_t i = 0u; i < ACT_VIEW_RECORDS && slot == NULL; i++) {
		if (!v->rec[i].used) {
			slot = &v->rec[i];
		}
	}
	if (slot == NULL) {
		/* full: the one heard longest ago makes room */
		slot = &v->rec[0];
		for (uint8_t i = 1u; i < ACT_VIEW_RECORDS; i++) {
			if (v->rec[i].heard < slot->heard) {
				slot = &v->rec[i];
			}
		}
	}
	/* a new value or validity is a change; the same one again is not */
	if (!slot->used || slot->r.quantity != r.quantity || slot->r.value != r.value ||
	    slot->r.validity != r.validity) {
		v->changed = true;
	}
	slot->used = true;
	slot->r = r;
	slot->heard = now;
}

void act_view_hear(struct act_view *v, int64_t now, const uint8_t page[8])
{
	if (v == NULL || page == NULL) {
		return;
	}
	v->last_heard = now;
	if (page[0] == RADIANT_ACT_PAGE_DISCOVERY) {
		struct radiant_act_p48 p;

		if (radiant_act_p48_decode(page, &p) == 0 &&
		    (!v->have48 || p.session_id != v->session_id || p.config_rev != v->config_rev ||
		     p.state_rev != v->state_rev)) {
			v->have48 = true;
			v->session_id = p.session_id;
			v->config_rev = p.config_rev;
			v->state_rev = p.state_rev;
			v->changed = true;
		}
		return;
	}
	if (v->kind != NULL && v->kind->record_page != 0u && page[0] == v->kind->record_page) {
		hear_record(v, now, page);
		return;
	}
	if (page[0] == RADIANT_ACT_PAGE_STATE) {
		v->heard1 = now;
		v->n1++;
		if (!v->have1 || memcmp(v->page1, page, 8) != 0) {
			memcpy(v->page1, page, 8);
			v->have1 = true;
			v->changed = true;
		}
	}
}

void act_view_result(struct act_view *v, int64_t now)
{
	if (v == NULL) {
		return;
	}
	v->result_hold = true;
	v->result_n1 = v->n1;
	v->result_t = now;
}

bool act_view_held(const struct act_view *v, int64_t now)
{
	/* no page 1 yet: nothing older to show */
	return v != NULL && v->have1 && v->result_hold && v->n1 == v->result_n1 &&
	       now - v->result_t < ACT_VIEW_HOLD_MS;
}

int act_view_json(struct act_view *v, int64_t now, uint16_t devnum, const char *link,
		  uint8_t role, char *out, size_t cap)
{
	struct act_json j;
	bool first = true;

	act_json_init(&j, out, cap);
	act_json_raw(&j, "{");
	act_json_int(&j, "kind", v->kind != NULL ? v->kind->kind : 0);
	act_json_int(&j, "devnum", devnum);
	if (v->have1) {
		int n;

		act_json_raw(&j, "\"page1\":{");
		n = j.overflow ? -1 : act_kind_page1_json(v->kind, v->page1, &j.buf[j.len],
							   j.cap - j.len);
		if (n < 0) {
			j.overflow = true;
		} else {
			j.len += (size_t)n;
		}
		act_json_raw(&j, "},");
		act_json_int(&j, "age_ms", now - v->heard1);
	}
	act_json_str(&j, "link", link != NULL ? link : "unpaired");
	if (role != RADIANT_ACT_ROLE_NONE) {
		act_json_int(&j, "role", role);
	}
	if (v->have48) {
		act_json_uint(&j, "session", v->session_id);
	}
	act_json_raw(&j, "\"records\":[");
	for (uint8_t i = 0u; i < ACT_VIEW_RECORDS; i++) {
		const struct act_view_record *r = &v->rec[i];
		char tmp[128];
		int64_t age;
		uint8_t validity;

		if (!r->used) {
			continue;
		}
		age = (int64_t)r->r.age_ms + (now - r->heard);
		validity = r->r.validity;
		if (now - r->heard >= ACT_VIEW_STALE_MS && validity < 2u) {
			validity = 2u; /* not heard again: stale (2.5) */
		}
		(void)snprintf(tmp, sizeof(tmp),
			       "%s{\"q\":%u,\"value\":%u,\"validity\":\"%s\",\"source\":%u,"
			       "\"age_ms\":%ld}",
			       first ? "" : ",", r->r.quantity, r->r.value,
			       act_validity_name(validity), r->r.source, (long)age);
		act_json_raw(&j, tmp);
		first = false;
	}
	act_json_raw(&j, "]}");
	v->changed = false;
	return j.overflow ? -1 : (int)j.len;
}
