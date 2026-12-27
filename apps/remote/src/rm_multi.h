/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_multi.h - the pairings of a lever, kernel-free. A lever has one place for a
 * pairing; a pod (CONFIG_REMOTE_MULTI) has several and drives several components: a
 * rear and a front gear changer, a dropper, a lockout, a tire step. Each pairing is
 * an rm_link on its own slave channel.
 *
 * Provenance: this project's own specification, docs/radiant-shifting.md
 * sections 3.3 (the Input class is a class of every kind, so one pod
 * drives a dropper or a lockout too), 3.6 rule 2 and "One route for each
 * control" (a lever paired directly with the front gear changer sends its
 * front controls there and nowhere else), 4 ("a lever may hold several
 * pairings") and docs/radiant-dual-radio.md 5.5 (pairing a remote with a
 * derailleur should not drop the post). The reference is lever_route() in
 * tools/ec_reference.py; tests/multi checks the C rule against the vectors
 * it generates (tools/gen_lever_route_vectors.py).
 *
 * The rules:
 *   - One route per control: a press goes to exactly one pairing, never
 *     to two (a relative input sent twice would act twice), and its held
 *     and released follow the press to the same pairing even if the route
 *     changes meanwhile.
 *   - The route is an explicit one (`rm route`, stored) or, by default,
 *     rm_route_rule() over the function and what each pairing is.
 *   - Every pairing gets the pod's whole control description: the pod is
 *     one controller, and a gear changer's automatic chord (3.5 rule 5)
 *     must see that the pod offers a front function even when that
 *     function is routed to the front directly.
 *   - A new pairing takes the place of the same component, else an empty place,
 *     else that of the pairing made longest ago (owner rulings 119 and 120,
 *     2026-12-23). What is replaced works until the new one is complete, so a
 *     pairing that fails changes nothing. An explicit route names a place, and so
 *     goes to whatever is paired there now.
 *
 * How one replaces another. There is one link more than places, so a new pairing
 * has a link, a channel and a stored record of its own beside the old one:
 *   1. it pairs and joins: its record is stored, not valid yet, only for its
 *      counters;
 *   2. its record is stored as valid, with the place and the next `seq`. This one
 *      write is the change: of two records for one place the higher `seq` counts;
 *   3. the old link's record is blanked, and its component asked to free the slot
 *      (rm_link_leave(), at most RM_LEAVE_MS).
 * The power may go anywhere: before 2 the old one is there, after it the new one,
 * and after 3 the old one has gone from here (as after `rm forget`, its component
 * may keep the slot). A start between 2 and 3 does 3. No counter goes back: each
 * pairing has its own key and its own record.
 */
#ifndef RM_MULTI_H_
#define RM_MULTI_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rm_link.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RM_MULTI_MAX     4u      /* places */
#define RM_LINKS_MAX     (RM_MULTI_MAX + 1u)
#define RM_LINK_NONE     0xFFu
#define RM_ROUTE_AUTO    0xFEu   /* the rule decides */
#define RM_ROUTE_NONE    0xFFu   /* the control sends nothing */
#define RM_GC_UNKNOWN    0xFFu   /* declaration 16 byte 2 not heard yet */
#define RM_GC_FRONT      2u      /* declaration 16 byte 2: front derailleur */
#define RM_GEAR_CHANGER  0x67u   /* the gear changer's device type */

#define RM_ROUTE_VERSION 1u

/* What survives a power cycle besides each link's rm_pairing. */
struct rm_route_record {
	uint8_t version;
	uint8_t route[RM_CONTROLS_MAX];   /* a place, AUTO or NONE */
	uint8_t gc_type[RM_MULTI_MAX];    /* declaration 16 type heard, or UNKNOWN */
};

/*
 * The default route of a control with `function` (shifting 3.4 and actuator
 * 16.1 function ids) over `n` pairings: device_type[i] is pairing i's
 * component (0: not paired), gc_type[i] its gear changer type when it is a
 * gear changer (RM_GC_UNKNOWN until heard). The pairing index, or
 * RM_ROUTE_NONE.
 *
 *   - front functions (0x12-0x14): the gear changer known to be a front
 *     derailleur; else the first gear changer (a primary forwards them,
 *     3.6; a lone gear changer counts them, 3.5 rule 4); else none;
 *   - harder, easier, adjust (0x10, 0x11, 0x15): the first gear changer
 *     not known to be a front; else the first gear changer; else none;
 *   - the generic functions (0x09-0x0C: primary, increase, decrease, mode):
 *     the first pairing that is not a gear changer; else none;
 *   - anything else (unassigned, auxiliary, manufacturer): the first
 *     pairing (an unassigned control of a one-button pod takes its side on
 *     a gear changer, 3.5 rule 1; an auxiliary becomes an event).
 */
uint8_t rm_route_rule(uint8_t function, uint8_t n, const uint8_t device_type[],
		      const uint8_t gc_type[]);

struct rm_multi_io {
	void *user;
	/* Store the route record (called with every change). May be NULL. */
	void (*persist_route)(void *user, const struct rm_route_record *r);
};

struct rm_multi_counts {
	uint32_t unrouted;      /* presses with no route, not sent */
	uint32_t refused;       /* presses the routed link refused */
	uint32_t learned;       /* declaration 16 types heard */
};

/* The newest pairing attempt. */
enum rm_pair_end {
	RM_PAIR_NONE = 0,       /* none, or it was stopped */
	RM_PAIR_RUNS,           /* or waits for one that leaves (-EAGAIN) */
	RM_PAIR_JOINED,
	RM_PAIR_FAILED,
};

struct rm_multi;

struct rm_multi_hook {
	struct rm_multi *m;
	uint8_t i;
};

struct rm_multi {
	struct rm_link link[RM_LINKS_MAX];
	uint8_t n;                      /* places */
	uint8_t links;                  /* n + 1 */
	uint8_t at[RM_MULTI_MAX];       /* the link of the pairing at a place, or NONE */
	uint8_t via[RM_LINKS_MAX];      /* the channel a link uses: its own, but for a
					 * replaced one at the same component */
	uint8_t owner[RM_LINKS_MAX];    /* whose frame is out on a channel */
	uint8_t fresh;                  /* the link that pairs, or NONE */
	uint8_t fresh_gc;               /* its gear changer type */
	enum rm_pair_end pair_end;
	uint8_t leaving;                /* links, a bit each */
	uint8_t left;                   /* rm_multi_take_left() */
	uint8_t left_link[RM_MULTI_MAX]; /* who left a place last */
	struct rm_route_record r;
	struct rm_multi_io io;
	struct rm_io lio[RM_LINKS_MAX];
	struct rm_multi_hook hook[RM_LINKS_MAX];
	const struct rm_control *controls;
	uint8_t ncontrols;
	/* the link each control's open press went to, or NONE */
	uint8_t pressed_to[RM_CONTROLS_MAX];
	struct rm_multi_counts n_;
};

/* `n` places (1-RM_MULTI_MAX) and so n + 1 links: io[i] sends on channel i and
 * stores record i, restored[i] is record i (NULL entries, or `restored` NULL:
 * none); `route` the stored record or NULL (every control AUTO, every type
 * unknown). `m` must not move after this. */
void rm_multi_init(struct rm_multi *m, uint8_t n, const struct rm_io io[],
		   const struct rm_control *controls, uint8_t ncontrols,
		   uint8_t revision, uint32_t identity,
		   const struct rm_pairing *const restored[],
		   const struct rm_route_record *route,
		   const struct rm_multi_io *mio);

/* The pairing at a place, or NULL. */
struct rm_link *rm_multi_at(struct rm_multi *m, uint8_t place);

/* The place control `index` goes to now: its explicit route if there is a pairing,
 * else the rule's; with one place always that. RM_ROUTE_NONE: nowhere. */
uint8_t rm_multi_route(const struct rm_multi *m, uint8_t index);

/* An explicit route for control `index`: a place, RM_ROUTE_AUTO or
 * RM_ROUTE_NONE. -EINVAL for a control or place out of range. */
int rm_multi_set_route(struct rm_multi *m, uint8_t index, uint8_t route);

/* Control `index` pressed or released: to the one pairing of its route
 * (a release and the held keep-alives to the pairing of its press).
 * -ENOTCONN: no route; otherwise rm_link_input()'s result. */
int rm_multi_input(struct rm_multi *m, int64_t now, uint8_t index, bool pressed);

/* A message heard on channel `ch`: a declaration 16 (page 57 id 16) gives the gear
 * changer type, then rm_link_hear() of each link on it. */
void rm_multi_hear(struct rm_multi *m, uint8_t ch, int64_t now, uint16_t devnum,
		   const uint8_t *data, size_t len);
/* The frame or burst out on channel `ch` ended (rm_link_sent()). */
void rm_multi_sent(struct rm_multi *m, uint8_t ch, int64_t now, bool ok);
/* Channel `ch` should be open (rm_link_busy()). */
bool rm_multi_want(const struct rm_multi *m, uint8_t ch);
/* rm_link_idle() of every link. */
bool rm_multi_idle(const struct rm_multi *m);
#if defined(CONFIG_REMOTE_QUIET_LEVER)
/* Our controller slots at the component of channel `ch`, a bit each, for rm_link_answers():
 * more than one while a replaced pairing leaves over the new one's channel. 0: a link there
 * has no slot yet, or there is none. */
uint16_t rm_multi_slots(const struct rm_multi *m, uint8_t ch);
#endif

#if defined(CONFIG_RADIANT_SEC_X25519)
/* rm_link_pair() in a link of its own: its number, which is its channel's.
 * -EAGAIN while a pairing leaves (at most RM_LEAVE_MS): call it again after that,
 * so that only one of them needs the radio. One under way is stopped first. */
int rm_multi_pair(struct rm_multi *m, int64_t now, uint8_t window, uint8_t kind,
		  const uint8_t scalar[32], uint8_t device_type, uint16_t period);
/* Stop it: nothing is replaced, and a slot it may have is given back. */
void rm_multi_pair_stop(struct rm_multi *m, int64_t now);
#endif

/* The first empty place, or -ENOSPC: a new pairing then replaces the oldest. */
int rm_multi_free(const struct rm_multi *m);

/* Forget the pairing at a place, and ask its component to free the slot
 * (rm_link_leave()). The place is empty at once. Explicit routes to it stay; the
 * rule takes over while it is empty. */
void rm_multi_leave(struct rm_multi *m, uint8_t place, int64_t now);
/* How the last rm_multi_leave() of a place ended, once `*leaving` is false. */
enum rm_left rm_multi_left(const struct rm_multi *m, uint8_t place, bool *leaving);
/* Some link is still leaving. */
bool rm_multi_leaving(const struct rm_multi *m);
/* rm_link_take_failed() of any link. */
bool rm_multi_take_failed(struct rm_multi *m);
/* The links that have left since the last call, a bit each: their channels close,
 * the number they were on is gone. */
uint8_t rm_multi_take_left(struct rm_multi *m);

void rm_multi_tick(struct rm_multi *m, int64_t now);

#ifdef __cplusplus
}
#endif

#endif /* RM_MULTI_H_ */
