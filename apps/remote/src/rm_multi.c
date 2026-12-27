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

/* ── The links' io: the channel each goes over, and its place ───────────── */

static int link_send_frame(void *user, const uint8_t frame[8])
{
	const struct rm_multi_hook *h = user;
	struct rm_multi *m = h->m;
	uint8_t ch = m->via[h->i];
	int rc;

	if (m->owner[ch] != RM_LINK_NONE) {
		return -EBUSY;
	}
	rc = m->lio[ch].send_frame(m->lio[ch].user, frame);
	if (rc == 0) {
		m->owner[ch] = h->i;
	}
	return rc;
}

static int link_send_burst(void *user, const uint8_t burst[24])
{
	const struct rm_multi_hook *h = user;
	struct rm_multi *m = h->m;
	uint8_t ch = m->via[h->i];
	int rc;

	if (m->owner[ch] != RM_LINK_NONE) {
		return -EBUSY;
	}
	rc = m->lio[ch].send_burst(m->lio[ch].user, burst);
	if (rc == 0) {
		m->owner[ch] = h->i;
	}
	return rc;
}

static int link_persist(void *user, const struct rm_pairing *p)
{
	const struct rm_multi_hook *h = user;
	const struct rm_io *io = &h->m->lio[h->i];

	return io->persist != NULL ? io->persist(io->user, p) : 0;
}

static bool same_component(const struct rm_pairing *a, const struct rm_pairing *b)
{
	return a->devnum == b->devnum && a->device_type == b->device_type;
}

/* The place of a new pairing: that of the same component, else an empty one, else
 * the one of the oldest pairing. The record written next decides it: until then the
 * old one stands, and from then on the new one does (rm_multi_init()). */
static void link_claim(void *user, struct rm_pairing *p)
{
	const struct rm_multi_hook *h = user;
	struct rm_multi *m = h->m;
	uint8_t same = RM_LINK_NONE, empty = RM_LINK_NONE, oldest = 0u;
	uint32_t seq = 0u, low = UINT32_MAX;
	uint8_t place;

	for (uint8_t k = 0; k < m->n; k++) {
		const struct rm_pairing *q;

		if (m->at[k] == RM_LINK_NONE) {
			empty = empty == RM_LINK_NONE ? k : empty;
			continue;
		}
		q = &m->link[m->at[k]].p;
		if (same_component(p, q)) {
			same = k;
		}
		if (q->seq < low) {
			low = q->seq;
			oldest = k;
		}
		seq = q->seq > seq ? q->seq : seq;
	}
	place = same != RM_LINK_NONE ? same : empty != RM_LINK_NONE ? empty : oldest;
	p->place = (uint8_t)(place + 1u);
	p->seq = seq + 1u;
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
	m->links = (uint8_t)(m->n + 1u);
	m->controls = controls;
	m->ncontrols = ncontrols > RM_CONTROLS_MAX ? RM_CONTROLS_MAX : ncontrols;
	m->fresh = RM_LINK_NONE;
	memset(m->at, RM_LINK_NONE, sizeof(m->at));
	memset(m->owner, RM_LINK_NONE, sizeof(m->owner));
	if (mio != NULL) {
		m->io = *mio;
	}
	for (uint8_t i = 0; i < m->links; i++) {
		const struct rm_io hooked = {
			.user = &m->hook[i],
			.send_frame = link_send_frame,
			.send_burst = link_send_burst,
			.persist = link_persist,
			.claim = link_claim,
		};
		struct rm_link *l = &m->link[i];
		const struct rm_pairing *p = restored != NULL ? restored[i] : NULL;
		uint8_t place = p == NULL ? 0u : p->place != 0u ? (uint8_t)(p->place - 1u) : i;

		m->lio[i] = io[i];
		m->hook[i].m = m;
		m->hook[i].i = i;
		m->via[i] = i;
		/* a place this build does not have: as if it were not there */
		rm_link_init(l, &hooked, controls, ncontrols, revision, identity,
			     place < m->n ? p : NULL);
		if (l->p.valid == 0u) {
			continue;
		}
		l->p.place = (uint8_t)(place + 1u);
		/* Two for one place: the power went between the new record and the
		 * end of the old one. The newer one counts; the other leaves with
		 * the first tick (settle()). */
		if (m->at[place] == RM_LINK_NONE ||
		    l->p.seq > m->link[m->at[place]].p.seq) {
			m->at[place] = i;
		}
	}
	m->r.version = RM_ROUTE_VERSION;
	memset(m->r.route, RM_ROUTE_AUTO, sizeof(m->r.route));
	memset(m->r.gc_type, RM_GC_UNKNOWN, sizeof(m->r.gc_type));
	if (route != NULL && route->version == RM_ROUTE_VERSION) {
		m->r = *route;
	}
	memset(m->pressed_to, RM_LINK_NONE, sizeof(m->pressed_to));
	memset(m->left_link, RM_LINK_NONE, sizeof(m->left_link));
}

struct rm_link *rm_multi_at(struct rm_multi *m, uint8_t place)
{
	return place < m->n && m->at[place] != RM_LINK_NONE ? &m->link[m->at[place]] : NULL;
}

static uint8_t place_of(const struct rm_multi *m, uint8_t link)
{
	for (uint8_t k = 0; k < m->n; k++) {
		if (m->at[k] == link) {
			return k;
		}
	}
	return RM_LINK_NONE;
}

static bool paired(const struct rm_multi *m, uint8_t place)
{
	return place < m->n && m->at[place] != RM_LINK_NONE;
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
	if (m->n == 1u) {
		return paired(m, 0u) ? 0u : RM_ROUTE_NONE; /* every control */
	}
	if (route != RM_ROUTE_AUTO && paired(m, route)) {
		return route;
	}
	for (uint8_t k = 0; k < m->n; k++) {
		types[k] = paired(m, k) ? m->link[m->at[k]].p.device_type : 0u;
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
		m->pressed_to[index] = RM_LINK_NONE;
		return to == RM_LINK_NONE ? 0 : rm_link_input(&m->link[to], now, index, false);
	}
	if (m->pressed_to[index] != RM_LINK_NONE) {
		/* A press with no release seen: end the old one where it went. */
		(void)rm_link_input(&m->link[m->pressed_to[index]], now, index, false);
		m->pressed_to[index] = RM_LINK_NONE;
	}
	to = rm_multi_route(m, index);
	if (to == RM_ROUTE_NONE) {
		m->n_.unrouted++;
		return -ENOTCONN;
	}
	to = m->at[to];
	rc = rm_link_input(&m->link[to], now, index, true);
	if (rc == 0) {
		m->pressed_to[index] = to;
	} else {
		m->n_.refused++;
	}
	return rc;
}

/* ── Leaving, and a new pairing taking its place ────────────────────────── */

static void drop_presses(struct rm_multi *m, uint8_t link)
{
	for (uint8_t c = 0; c < RM_CONTROLS_MAX; c++) {
		if (m->pressed_to[c] == link) {
			m->pressed_to[c] = RM_LINK_NONE;
		}
	}
}

static void set_gc_type(struct rm_multi *m, uint8_t place, uint8_t type)
{
	if (m->r.gc_type[place] != type) {
		m->r.gc_type[place] = type;
		persist_route(m);
	}
}

static void leave(struct rm_multi *m, uint8_t link, int64_t now)
{
	drop_presses(m, link);
	rm_link_leave(&m->link[link], now);
	if (m->link[link].state == RM_LEAVING) {
		m->leaving |= (uint8_t)(1u << link);
	}
}

static void settle(struct rm_multi *m, int64_t now)
{
	if (m->fresh != RM_LINK_NONE) {
		uint8_t i = m->fresh;
		struct rm_link *l = &m->link[i];

		if (l->p.valid != 0u) {
			uint8_t place = (uint8_t)(l->p.place - 1u);

			m->at[place] = i;
			set_gc_type(m, place, m->fresh_gc);
			m->fresh = RM_LINK_NONE;
			m->pair_end = RM_PAIR_JOINED;
		} else if (l->state == RM_FAILED) {
			m->fresh = RM_LINK_NONE;
			m->pair_end = RM_PAIR_FAILED;
			leave(m, i, now); /* it may have a slot */
		}
	}
	for (uint8_t i = 0; i < m->links; i++) {
		struct rm_link *l = &m->link[i];
		uint8_t bit = (uint8_t)(1u << i);

		if (l->p.valid != 0u && i != m->fresh) {
			uint8_t by = m->at[l->p.place - 1u];

			if (by != i) {
				/* replaced. At the same component it goes over the
				 * new one's channel: two of one radio on one master
				 * would take each other's slots */
				if (by != RM_LINK_NONE &&
				    same_component(&l->p, &m->link[by].p)) {
					m->via[i] = by;
				}
				leave(m, i, now);
			}
		}
		if ((m->leaving & bit) != 0u && l->state != RM_LEAVING) {
			m->leaving &= (uint8_t)~bit;
			m->left |= bit;
			m->via[i] = i;
		}
	}
}

void rm_multi_hear(struct rm_multi *m, uint8_t ch, int64_t now, uint16_t devnum,
		   const uint8_t *data, size_t len)
{
	if (ch >= m->links) {
		return;
	}
	for (uint8_t i = 0; i < m->links; i++) {
		struct rm_link *l = &m->link[i];
		uint8_t place = place_of(m, i);

		if (m->via[i] != ch) {
			continue;
		}
		if (len >= 8u && data[0] == PAGE_DECLARATION && data[1] == DECL_GEAR_CHANGER &&
		    l->p.device_type == RM_GEAR_CHANGER && l->state != RM_LEAVING &&
		    (l->p.devnum == 0u || devnum == l->p.devnum)) {
			if (i == m->fresh) {
				m->fresh_gc = data[2];
			} else if (place != RM_LINK_NONE && data[2] != RM_GC_UNKNOWN &&
				   m->r.gc_type[place] == RM_GC_UNKNOWN) {
				/* once: the page has no tag, so a later one could
				 * be anyone's. A new pairing starts it anew. */
				m->n_.learned++;
				set_gc_type(m, place, data[2]);
			}
		}
		rm_link_hear(l, now, devnum, data, len);
	}
	settle(m, now);
}

void rm_multi_sent(struct rm_multi *m, uint8_t ch, int64_t now, bool ok)
{
	uint8_t i;

	if (ch >= m->links || m->owner[ch] == RM_LINK_NONE) {
		return;
	}
	i = m->owner[ch];
	m->owner[ch] = RM_LINK_NONE;
	rm_link_sent(&m->link[i], now, ok);
	settle(m, now);
}

bool rm_multi_want(const struct rm_multi *m, uint8_t ch)
{
	for (uint8_t i = 0; i < m->links; i++) {
		if (m->via[i] == ch && rm_link_busy(&m->link[i])) {
			return true;
		}
	}
	return false;
}

bool rm_multi_idle(const struct rm_multi *m)
{
	for (uint8_t i = 0; i < m->links; i++) {
		if (!rm_link_idle(&m->link[i])) {
			return false;
		}
	}
	return true;
}

#if defined(CONFIG_REMOTE_QUIET_LEVER)
uint16_t rm_multi_slots(const struct rm_multi *m, uint8_t ch)
{
	uint16_t slots = 0u;

	for (uint8_t i = 0; i < m->links; i++) {
		const struct rm_link *l = &m->link[i];

		if (m->via[i] != ch || l->state == RM_UNPAIRED) {
			continue;
		}
		if (!l->ctl_ready || l->ctl.slot >= 15u) {
			return 0u;
		}
		slots |= (uint16_t)(1u << l->ctl.slot);
	}
	return slots;
}
#endif

int rm_multi_free(const struct rm_multi *m)
{
	for (uint8_t k = 0; k < m->n; k++) {
		if (m->at[k] == RM_LINK_NONE) {
			return k;
		}
	}
	return -ENOSPC;
}

bool rm_multi_leaving(const struct rm_multi *m)
{
	for (uint8_t i = 0; i < m->links; i++) {
		if (m->link[i].state == RM_LEAVING) {
			return true;
		}
	}
	return false;
}

bool rm_multi_take_failed(struct rm_multi *m)
{
	bool failed = false;

	for (uint8_t i = 0; i < m->links; i++) {
		failed = rm_link_take_failed(&m->link[i]) || failed;
	}
	return failed;
}

uint8_t rm_multi_take_left(struct rm_multi *m)
{
	uint8_t left = m->left;

	m->left = 0u;
	return left;
}

#if defined(CONFIG_RADIANT_SEC_X25519)
void rm_multi_pair_stop(struct rm_multi *m, int64_t now)
{
	uint8_t i = m->fresh;

	if (m->pair_end == RM_PAIR_RUNS) {
		m->pair_end = RM_PAIR_NONE;
	}
	if (i != RM_LINK_NONE) {
		m->fresh = RM_LINK_NONE;
		leave(m, i, now);
	}
}

int rm_multi_pair(struct rm_multi *m, int64_t now, uint8_t window, uint8_t kind,
		  const uint8_t scalar[32], uint8_t device_type, uint16_t period)
{
	int rc;

	rm_multi_pair_stop(m, now);
	m->pair_end = RM_PAIR_RUNS;
	if (rm_multi_leaving(m)) {
		return -EAGAIN;
	}
	for (uint8_t i = 0; i < m->links; i++) {
		if (m->link[i].p.valid != 0u) {
			continue;
		}
		rc = rm_link_pair(&m->link[i], now, window, kind, scalar, device_type, period);
		if (rc != 0) {
			m->pair_end = RM_PAIR_FAILED;
			return rc;
		}
		m->fresh = i;
		m->fresh_gc = RM_GC_UNKNOWN;
		return i;
	}
	return -ENOSPC; /* never: one link more than places */
}
#endif

void rm_multi_leave(struct rm_multi *m, uint8_t place, int64_t now)
{
	uint8_t i;

	if (place >= m->n) {
		return;
	}
	i = m->at[place];
	m->left_link[place] = i;
	if (i != RM_LINK_NONE) {
		m->at[place] = RM_LINK_NONE;
		leave(m, i, now);
		set_gc_type(m, place, RM_GC_UNKNOWN);
	}
}

enum rm_left rm_multi_left(const struct rm_multi *m, uint8_t place, bool *leaving)
{
	uint8_t i = place < m->n ? m->left_link[place] : RM_LINK_NONE;

	*leaving = i != RM_LINK_NONE && m->link[i].state == RM_LEAVING;
	return i == RM_LINK_NONE ? RM_LEFT_NOTHING : m->link[i].left;
}

void rm_multi_tick(struct rm_multi *m, int64_t now)
{
	for (uint8_t i = 0; i < m->links; i++) {
		rm_link_tick(&m->link[i], now);
	}
	settle(m, now);
}
