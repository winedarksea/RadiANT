/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_multi.h - the kernel-free half of a multi-component pod
 * (CONFIG_REMOTE_MULTI): one lever or button pod that holds several
 * pairings (one rm_link each, each on its own slave channel) and drives
 * several components: a rear and a front gear changer, a dropper, a
 * lockout, a tire step.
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
 *   - Pairing a new component takes a free pairing and leaves the others
 *     as they are. A full pod refuses (-ENOSPC); it never drops one.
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

#define RM_MULTI_MAX     4u
#define RM_ROUTE_AUTO    0xFEu   /* the rule decides */
#define RM_ROUTE_NONE    0xFFu   /* the control sends nothing */
#define RM_GC_UNKNOWN    0xFFu   /* declaration 16 byte 2 not heard yet */
#define RM_GC_FRONT      2u      /* declaration 16 byte 2: front derailleur */
#define RM_GEAR_CHANGER  0x67u   /* the gear changer's device type */

#define RM_ROUTE_VERSION 1u

/* What survives a power cycle besides each link's rm_pairing. */
struct rm_route_record {
	uint8_t version;
	uint8_t route[RM_CONTROLS_MAX];   /* a pairing index, AUTO or NONE */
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

struct rm_multi {
	struct rm_link link[RM_MULTI_MAX];
	uint8_t n;
	struct rm_route_record r;
	struct rm_multi_io io;
	const struct rm_control *controls;
	uint8_t ncontrols;
	/* the pairing each control's open press went to (RM_ROUTE_NONE: none) */
	uint8_t pressed_to[RM_CONTROLS_MAX];
	struct rm_multi_counts n_;
};

/* `n` pairings (1-RM_MULTI_MAX), link i with io[i] and restored[i] (NULL
 * entries, or `restored` NULL: unpaired); `route` the stored record or NULL
 * (every control AUTO, every type unknown). */
void rm_multi_init(struct rm_multi *m, uint8_t n, const struct rm_io io[],
		   const struct rm_control *controls, uint8_t ncontrols,
		   uint8_t revision, uint32_t identity,
		   const struct rm_pairing *const restored[],
		   const struct rm_route_record *route,
		   const struct rm_multi_io *mio);

/* The pairing control `index` goes to now: its explicit route if that
 * pairing is joined, else the rule's. RM_ROUTE_NONE: nowhere. */
uint8_t rm_multi_route(const struct rm_multi *m, uint8_t index);

/* An explicit route for control `index`: a pairing index, RM_ROUTE_AUTO or
 * RM_ROUTE_NONE. -EINVAL for a control or pairing out of range. */
int rm_multi_set_route(struct rm_multi *m, uint8_t index, uint8_t route);

/* Control `index` pressed or released: to the one pairing of its route
 * (a release and the held keep-alives to the pairing of its press).
 * -ENOTCONN: no route; otherwise rm_link_input()'s result. */
int rm_multi_input(struct rm_multi *m, int64_t now, uint8_t index, bool pressed);

/* A message heard on pairing `i`'s channel: its declaration 16 (page 57
 * id 16) gives the gear changer type, then rm_link_hear(). */
void rm_multi_hear(struct rm_multi *m, uint8_t i, int64_t now, uint16_t devnum,
		   const uint8_t *data, size_t len);

/* The first pairing that is free (unpaired, or a pairing attempt that
 * failed; never one holding a pairing), or -ENOSPC. */
int rm_multi_free(const struct rm_multi *m);

/* Forget pairing `i`: its link and what was learned about it. Explicit
 * routes to it are kept (they name a pairing place, as a lever's own app
 * would; the rule takes over while it is empty). */
void rm_multi_forget(struct rm_multi *m, uint8_t i);
/* The same, and its component is asked to free the slot (rm_link_leave());
 * the place is free for a new pairing once that has ended. */
void rm_multi_leave(struct rm_multi *m, uint8_t i, int64_t now);
/* A pairing that is leaving, and so free in RM_LEAVE_MS at most, or -ENOSPC. */
int rm_multi_leaving(const struct rm_multi *m);

void rm_multi_tick(struct rm_multi *m, int64_t now);

#ifdef __cplusplus
}
#endif

#endif /* RM_MULTI_H_ */
