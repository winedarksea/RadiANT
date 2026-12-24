/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_multi.c - see rm_multi.h.
 *
 * Provenance: this project's own specification (docs/radiant-shifting.md,
 * docs/radiant-actuator.md, docs/radiant-dual-radio.md); no ANT+ document
 * was read for it.
 */
#include <errno.h>
#include <string.h>

#include "rm_multi.h"

#define FN_PRIMARY        0x09u
#define FN_MODE           0x0Cu
#define FN_HARDER         0x10u
#define FN_EASIER         0x11u
#define FN_FRONT_HARDER   0x12u
#define FN_FRONT_TOGGLE   0x14u
#define FN_ADJUST         0x15u

#define PAGE_DECLARATION  57u
#define DECL_GEAR_CHANGER 16u

uint8_t rm_route_rule(uint8_t function, uint8_t n, const uint8_t device_type[],
		      const uint8_t gc_type[])
{
	uint8_t first = RM_ROUTE_NONE, first_gc = RM_ROUTE_NONE;
	uint8_t front = RM_ROUTE_NONE, rear = RM_ROUTE_NONE, other = RM_ROUTE_NONE;

	if (n > RM_MULTI_MAX) {
		n = RM_MULTI_MAX;
	}
	for (uint8_t i = 0; i < n; i++) {
		if (device_type[i] == 0u) {
			continue;
		}
		if (first == RM_ROUTE_NONE) {
			first = i;
		}
		if (device_type[i] != RM_GEAR_CHANGER) {
			if (other == RM_ROUTE_NONE) {
				other = i;
			}
			continue;
		}
		if (first_gc == RM_ROUTE_NONE) {
			first_gc = i;
		}
		if (gc_type[i] == RM_GC_FRONT) {
			if (front == RM_ROUTE_NONE) {
				front = i;
			}
		} else if (rear == RM_ROUTE_NONE) {
			rear = i;
		}
	}
	if (function >= FN_FRONT_HARDER && function <= FN_FRONT_TOGGLE) {
		return front != RM_ROUTE_NONE ? front : first_gc;
	}
	if (function == FN_HARDER || function == FN_EASIER || function == FN_ADJUST) {
		return rear != RM_ROUTE_NONE ? rear : first_gc;
	}
	if (function >= FN_PRIMARY && function <= FN_MODE) {
		/* OWNER-PENDING: a generic control on a pod with only gear changers
		 * sends nothing (the gear changer ignores an Input it has no use
		 * for anyway). Alternative: the first pairing. */
		return other;
	}
	/* OWNER-PENDING: an unassigned, auxiliary or manufacturer control goes
	 * to the first pairing (an unassigned one-button control takes its side
	 * there, 3.5 rule 1). Alternative: none until routed explicitly. */
	return first;
}

static void persist_route(struct rm_multi *m)
{
	if (m->io.persist_route != NULL) {
		m->io.persist_route(m->io.user, &m->r);
	}
}

void rm_multi_init(struct rm_multi *m, uint8_t n, const struct rm_io io[],
		   const struct rm_control *controls, uint8_t ncontrols,
		   uint8_t revision, uint32_t identity,
		   const struct rm_pairing *const restored[],
		   const struct rm_route_record *route,
		   const struct rm_multi_io *mio)
{
	memset(m, 0, sizeof(*m));
	if (n == 0u) {
		n = 1u;
	}
	m->n = n > RM_MULTI_MAX ? RM_MULTI_MAX : n;
	m->controls = controls;
	m->ncontrols = ncontrols > RM_CONTROLS_MAX ? RM_CONTROLS_MAX : ncontrols;
	if (mio != NULL) {
		m->io = *mio;
	}
	for (uint8_t i = 0; i < m->n; i++) {
		rm_link_init(&m->link[i], &io[i], controls, ncontrols, revision, identity,
			     restored != NULL ? restored[i] : NULL);
	}
	m->r.version = RM_ROUTE_VERSION;
	memset(m->r.route, RM_ROUTE_AUTO, sizeof(m->r.route));
	memset(m->r.gc_type, RM_GC_UNKNOWN, sizeof(m->r.gc_type));
	if (route != NULL && route->version == RM_ROUTE_VERSION) {
		m->r = *route;
	}
	memset(m->pressed_to, RM_ROUTE_NONE, sizeof(m->pressed_to));
}

static bool paired(const struct rm_multi *m, uint8_t i)
{
	return i < m->n && m->link[i].p.valid != 0u;
}

uint8_t rm_multi_route(const struct rm_multi *m, uint8_t index)
{
	uint8_t types[RM_MULTI_MAX] = { 0 };
	uint8_t route;

	if (index >= m->ncontrols) {
		return RM_ROUTE_NONE;
	}
	route = m->r.route[index];
	if (route == RM_ROUTE_NONE) {
		return RM_ROUTE_NONE;
	}
	if (route != RM_ROUTE_AUTO && paired(m, route)) {
		return route;
	}
	for (uint8_t i = 0; i < m->n; i++) {
		types[i] = paired(m, i) ? m->link[i].p.device_type : 0u;
	}
	return rm_route_rule(m->controls[index].function, m->n, types, m->r.gc_type);
}

int rm_multi_set_route(struct rm_multi *m, uint8_t index, uint8_t route)
{
	if (index >= m->ncontrols ||
	    (route != RM_ROUTE_AUTO && route != RM_ROUTE_NONE && route >= m->n)) {
		return -EINVAL;
	}
	if (m->r.route[index] != route) {
		m->r.route[index] = route;
		persist_route(m);
	}
	return 0;
}

int rm_multi_input(struct rm_multi *m, int64_t now, uint8_t index, bool pressed)
{
	uint8_t to;
	int rc;

	if (index >= m->ncontrols) {
		return -EINVAL;
	}
	if (!pressed) {
		/* The release follows its press, wherever the route is now. */
		to = m->pressed_to[index];
		m->pressed_to[index] = RM_ROUTE_NONE;
		return to == RM_ROUTE_NONE ? 0 : rm_link_input(&m->link[to], now, index, false);
	}
	if (m->pressed_to[index] != RM_ROUTE_NONE) {
		/* A press with no release seen: end the old one where it went. */
		(void)rm_link_input(&m->link[m->pressed_to[index]], now, index, false);
		m->pressed_to[index] = RM_ROUTE_NONE;
	}
	to = rm_multi_route(m, index);
	if (to == RM_ROUTE_NONE) {
		m->n_.unrouted++;
		return -ENOTCONN;
	}
	rc = rm_link_input(&m->link[to], now, index, true);
	if (rc == 0) {
		m->pressed_to[index] = to;
	} else {
		m->n_.refused++;
	}
	return rc;
}

void rm_multi_hear(struct rm_multi *m, uint8_t i, int64_t now, uint16_t devnum,
		   const uint8_t *data, size_t len)
{
	struct rm_link *l;

	if (i >= m->n) {
		return;
	}
	l = &m->link[i];
	if (len >= 8u && data[0] == PAGE_DECLARATION && data[1] == DECL_GEAR_CHANGER &&
	    l->p.device_type == RM_GEAR_CHANGER && l->state != RM_LEAVING &&
	    (l->p.devnum == 0u || devnum == l->p.devnum) && m->r.gc_type[i] != data[2]) {
		m->r.gc_type[i] = data[2];
		m->n_.learned++;
		persist_route(m);
	}
	rm_link_hear(l, now, devnum, data, len);
}

int rm_multi_free(const struct rm_multi *m)
{
	for (uint8_t i = 0; i < m->n; i++) {
		const struct rm_link *l = &m->link[i];

		/* A FAILED link that holds a pairing (a Request Control refused
		 * after a new session) is still that pairing: not free. */
		if ((l->state == RM_UNPAIRED || l->state == RM_FAILED) && l->p.valid == 0u) {
			return i;
		}
	}
	return -ENOSPC;
}

int rm_multi_leaving(const struct rm_multi *m)
{
	for (uint8_t i = 0; i < m->n; i++) {
		if (m->link[i].state == RM_LEAVING) {
			return i;
		}
	}
	return -ENOSPC;
}

static void drop_learned(struct rm_multi *m, uint8_t i)
{
	for (uint8_t c = 0; c < RM_CONTROLS_MAX; c++) {
		if (m->pressed_to[c] == i) {
			m->pressed_to[c] = RM_ROUTE_NONE;
		}
	}
	if (m->r.gc_type[i] != RM_GC_UNKNOWN) {
		m->r.gc_type[i] = RM_GC_UNKNOWN;
		persist_route(m);
	}
}

void rm_multi_forget(struct rm_multi *m, uint8_t i)
{
	if (i < m->n) {
		rm_link_forget(&m->link[i]);
		drop_learned(m, i);
	}
}

void rm_multi_leave(struct rm_multi *m, uint8_t i, int64_t now)
{
	if (i < m->n) {
		rm_link_leave(&m->link[i], now);
		drop_learned(m, i);
	}
}

void rm_multi_tick(struct rm_multi *m, int64_t now)
{
	for (uint8_t i = 0; i < m->n; i++) {
		rm_link_tick(&m->link[i], now);
	}
}
