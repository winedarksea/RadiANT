/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote's multi-component pod (rm_multi.c) on native_sim: the
 * routing rule against the reference model's vectors (route_vectors.h,
 * tools/gen_lever_route_vectors.py), then the routes over two restored
 * pairings: each press to one pairing only, its release after it, the
 * front learned from declaration 16, explicit routes, a full pod.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "rm_multi.h"
#include "route_vectors.h"

#define GC 0x67u

static const struct rm_control CONTROLS[] = {
	{ 0u, 0x10 }, /* harder */
	{ 1u, 0x11 }, /* easier */
	{ 2u, 0x12 }, /* front harder */
	{ 3u, 0x09 }, /* primary */
};

static struct rm_multi m;
static int64_t now;

/* What each pairing put on its channel. */
static struct {
	int frames[RM_LINKS_MAX];
	uint8_t last[RM_LINKS_MAX][8];
	int route_persists;
	struct rm_route_record route;
} air;

static int send_frame(void *user, const uint8_t frame[8])
{
	uintptr_t i = (uintptr_t)user;

	air.frames[i]++;
	memcpy(air.last[i], frame, 8);
	return 0;
}

static int send_burst(void *user, const uint8_t burst[24])
{
	(void)user;
	(void)burst;
	return 0;
}

static void persist_route(void *user, const struct rm_route_record *r)
{
	(void)user;
	air.route = *r;
	air.route_persists++;
}

static struct rm_pairing pairing(uint8_t device_type, uint16_t devnum, uint8_t slot)
{
	struct rm_pairing p = {
		.version = RM_PAIRING_VERSION,
		.valid = 1u,
		.device_type = device_type,
		.slot = slot,
		.devnum = devnum,
		.period = 8192u,
		.counter_end = 0u,
		.have_session = 1u,
		.session_id = 0x12345678u,
	};

	for (uint8_t i = 0; i < 16u; i++) {
		p.k_slot[i] = (uint8_t)(0xA0u + i + slot);
	}
	return p;
}

/* `n` pairings, the first `paired` of them restored as `types`. */
static void start(uint8_t n, const uint8_t types[], uint8_t paired,
		  const struct rm_route_record *route)
{
	static struct rm_pairing stored[RM_LINKS_MAX];
	const struct rm_pairing *restored[RM_LINKS_MAX] = { 0 };
	struct rm_io io[RM_LINKS_MAX];
	const struct rm_multi_io mio = { .persist_route = persist_route };

	memset(&air, 0, sizeof(air));
	for (uint8_t i = 0; i <= n; i++) {
		io[i] = (struct rm_io){ .user = (void *)(uintptr_t)i, .send_frame = send_frame,
					.send_burst = send_burst };
		if (i < paired) {
			stored[i] = pairing(types[i], (uint16_t)(0x100u + i), i);
			restored[i] = &stored[i];
		}
	}
	rm_multi_init(&m, n, io, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, restored,
		      route, &mio);
}

/* The outstanding frame of every pairing acknowledged. */
static void ack_all(void)
{
	for (uint8_t ch = 0; ch < m.links; ch++) {
		rm_multi_sent(&m, ch, now, true);
	}
}

static int frames_total(void)
{
	int t = 0;

	for (uint8_t i = 0; i < RM_MULTI_MAX; i++) {
		t += air.frames[i];
	}
	return t;
}

/* A tap of control `c`: the pairing whose channel carried it, or -1. */
static int tap(uint8_t c)
{
	int before[RM_MULTI_MAX];
	int to = -1;

	memcpy(before, air.frames, sizeof(before));
	if (rm_multi_input(&m, now, c, true) != 0) {
		return -1;
	}
	ack_all();
	now += 20;
	zassert_ok(rm_multi_input(&m, now, c, false));
	ack_all();
	for (uint8_t i = 0; i < RM_MULTI_MAX; i++) {
		if (air.frames[i] != before[i]) {
			zassert_equal(to, -1, "one press went to two pairings");
			zassert_equal(air.frames[i] - before[i], 2, "a press and its release");
			to = i;
		}
	}
	return to;
}

static void hear_decl16(uint8_t i, uint8_t type)
{
	const uint8_t d[8] = { 57u, 16u, type, 0x01, 12, 3, 0x2C, 0x01 };

	rm_multi_hear(&m, i, now, (uint16_t)(0x100u + i), d, sizeof(d));
}

static void before(void *f)
{
	(void)f;
	now = 1000;
}

ZTEST_SUITE(rm_multi, NULL, NULL, before, NULL, NULL);

/* The C rule gives the reference model's answer for every vector. */
ZTEST(rm_multi, test_rule_matches_the_reference)
{
	for (size_t i = 0; i < ARRAY_SIZE(route_vectors); i++) {
		const struct route_vector *v = &route_vectors[i];

		zassert_equal(rm_route_rule(v->function, v->n, v->device_type, v->gc_type),
			      v->route, "vector %u: fn 0x%02x n %u", (unsigned int)i,
			      v->function, v->n);
	}
}

/* A rear and a front paired directly: harder/easier to the rear, the front
 * functions to the front once its declaration 16 says so. */
ZTEST(rm_multi, test_rear_and_front)
{
	const uint8_t types[] = { GC, GC };

	start(2, types, 2, NULL);
	zassert_equal(tap(2), 0, "type unknown: the first gear changer");
	hear_decl16(1, RM_GC_FRONT);
	hear_decl16(0, 0u);
	zassert_equal(m.r.gc_type[1], RM_GC_FRONT);
	zassert_equal(air.route.gc_type[1], RM_GC_FRONT, "learned and stored");
	zassert_equal(tap(0), 0);
	zassert_equal(tap(1), 0);
	zassert_equal(tap(2), 1, "front harder to the front");
	zassert_equal(m.n_.learned, 2u);
}

/* The frame carries the control's id: the component's page 35 `ri`. */
ZTEST(rm_multi, test_frame_is_the_controls)
{
	const uint8_t types[] = { GC, 0x73 };

	start(2, types, 2, NULL);
	zassert_equal(tap(3), 1, "primary to the dropper");
	zassert_equal(tap(0), 0, "harder to the gear changer");
	zassert_equal(air.last[0][0], RADIANT_ACT_PAGE_INPUT);
}

/* A release goes where its press went, even if the route changed. */
ZTEST(rm_multi, test_release_follows_press)
{
	const uint8_t types[] = { GC, GC };

	start(2, types, 2, NULL);
	zassert_ok(rm_multi_input(&m, now, 2, true));
	ack_all();
	zassert_equal(air.frames[0], 1);
	hear_decl16(1, RM_GC_FRONT);
	zassert_equal(rm_multi_route(&m, 2), 1, "the route moved");
	now += 30;
	zassert_ok(rm_multi_input(&m, now, 2, false));
	ack_all();
	zassert_equal(air.frames[0], 2, "the release to the press's pairing");
	zassert_equal(air.frames[1], 0);
	zassert_equal(tap(2), 1, "the next press takes the new route");
}

/* An explicit route overrides the rule; none sends nothing; auto again. */
ZTEST(rm_multi, test_explicit_route)
{
	const uint8_t types[] = { GC, 0x73 };
	int t;

	start(2, types, 2, NULL);
	zassert_ok(rm_multi_set_route(&m, 0, 1));
	zassert_equal(air.route_persists, 1);
	zassert_equal(air.route.route[0], 1);
	zassert_equal(tap(0), 1, "harder routed to the dropper by hand");
	zassert_ok(rm_multi_set_route(&m, 0, RM_ROUTE_NONE));
	t = frames_total();
	zassert_equal(rm_multi_input(&m, now, 0, true), -ENOTCONN);
	zassert_equal(frames_total(), t, "nothing sent");
	zassert_equal(m.n_.unrouted, 1u);
	zassert_ok(rm_multi_input(&m, now, 0, false), "a release with no press");
	zassert_ok(rm_multi_set_route(&m, 0, RM_ROUTE_AUTO));
	zassert_equal(tap(0), 0);
	zassert_equal(rm_multi_set_route(&m, 0, 2), -EINVAL, "no pairing 2");
	zassert_equal(rm_multi_set_route(&m, 9, 0), -EINVAL, "no control 9");
}

/* A route to an empty pairing falls back to the rule. */
ZTEST(rm_multi, test_route_to_empty_pairing)
{
	const uint8_t types[] = { GC };

	start(2, types, 1, NULL);
	zassert_ok(rm_multi_set_route(&m, 0, 1));
	zassert_equal(rm_multi_route(&m, 0), 0);
	zassert_equal(tap(0), 0);
	zassert_equal(tap(3), -1, "primary: no component for it");
}

/* The stored routes come back with the pod. */
ZTEST(rm_multi, test_route_record_restored)
{
	const uint8_t types[] = { GC, GC };
	struct rm_route_record r;

	memset(&r, 0, sizeof(r));
	r.version = RM_ROUTE_VERSION;
	memset(r.route, RM_ROUTE_AUTO, sizeof(r.route));
	memset(r.gc_type, RM_GC_UNKNOWN, sizeof(r.gc_type));
	r.gc_type[0] = RM_GC_FRONT;
	r.route[1] = RM_ROUTE_NONE;
	start(2, types, 2, &r);
	zassert_equal(tap(2), 0, "the front known from the record");
	zassert_equal(tap(0), 1, "the rear is the other");
	zassert_equal(tap(1), -1, "easier routed nowhere");
	r.version = 99u;
	start(2, types, 2, &r);
	zassert_equal(m.r.gc_type[0], RM_GC_UNKNOWN, "an unknown version is ignored");
}

/* A new pairing takes an empty place, if there is one (tests/replace has the full
 * pod); forgetting one leaves the other. */
ZTEST(rm_multi, test_free_full_forget)
{
	const uint8_t types[] = { GC, GC };

	start(2, types, 1, NULL);
	zassert_equal(rm_multi_free(&m), 1);
	start(2, types, 2, NULL);
	zassert_equal(rm_multi_free(&m), -ENOSPC);
	m.link[0].state = RM_FAILED; /* a refused Request Control */
	zassert_equal(rm_multi_free(&m), -ENOSPC, "a failed link still holds its pairing");
	m.link[0].state = RM_READY;
	hear_decl16(1, RM_GC_FRONT);
	rm_multi_leave(&m, 1, now);
	zassert_is_null(rm_multi_at(&m, 1));
	zassert_equal(m.r.gc_type[1], RM_GC_UNKNOWN);
	zassert_equal(m.link[0].state, RM_READY, "the other pairing stays");
	zassert_equal(rm_multi_free(&m), 1);
	zassert_equal(tap(2), 0, "the front functions back to the one left");
}

/* Declaration 16 has no tag: once a pairing's type is known, a forged one neither
 * swaps the routes nor wears the flash, also after a restart. */
ZTEST(rm_multi, test_a_forged_declaration_moves_no_route)
{
	const uint8_t types[] = { GC, GC };
	struct rm_route_record route;
	int stored;

	start(2, types, 2, NULL);
	hear_decl16(0, 1u);
	hear_decl16(1, RM_GC_FRONT);
	stored = air.route_persists;
	route = air.route;
	for (int i = 0; i < 100; i++) {
		hear_decl16(0, RM_GC_FRONT);
		hear_decl16(1, 1u);
		hear_decl16(1, RM_GC_UNKNOWN);
	}
	zassert_equal(air.route_persists, stored, "no write for a forged frame");
	zassert_equal(tap(0), 0, "harder still to the rear");
	zassert_equal(tap(2), 1, "front harder still to the front");
	start(2, types, 2, &route);
	hear_decl16(0, RM_GC_FRONT);
	hear_decl16(1, 1u);
	zassert_equal(air.route_persists, 0);
	zassert_equal(tap(0), 0);
	zassert_equal(tap(2), 1);
}

/* A declaration from another device number, or of a component that is no
 * gear changer, teaches nothing. */
ZTEST(rm_multi, test_declaration_filtered)
{
	const uint8_t types[] = { GC, 0x73 };
	const uint8_t d[8] = { 57u, 16u, RM_GC_FRONT, 0, 0, 0, 0, 0 };

	start(2, types, 2, NULL);
	rm_multi_hear(&m, 0, now, 0x999u, d, sizeof(d));
	zassert_equal(m.r.gc_type[0], RM_GC_UNKNOWN, "not this pairing's component");
	rm_multi_hear(&m, 1, now, 0x101u, d, sizeof(d));
	zassert_equal(m.r.gc_type[1], RM_GC_UNKNOWN, "a dropper's declaration 16");
	zassert_equal(air.route_persists, 0);
}

/* Review 09, as owner ruling 23 (2026-12-19) left it: a component restarts
 * (a new session in page 48) while a control routed to it is held. The
 * pairing rejoins in the background, still ready; the release clears the
 * hold, and no keep-alive follows. Changed by ruling 23: the release is no
 * longer sent under the new id, where it would run as a short press for a
 * press whose fate is unknown. The other pairing is untouched. */
ZTEST(rm_multi, test_release_while_pairing_rejoins)
{
	const uint8_t types[] = { GC, GC };
	const struct radiant_act_p48 p48 = { .kind = 0u, .session_id = 0x0BADCAFEu };
	uint8_t page[8];
	int frames;

	start(2, types, 2, NULL);
	zassert_ok(rm_multi_input(&m, now, 0, true));
	ack_all();
	zassert_equal(air.frames[0], 1);
	for (int i = 0; i < 3; i++) {
		now += 100;
		rm_multi_tick(&m, now);
		ack_all();
	}
	zassert_true(air.frames[0] >= 2, "keep-alives while held");
	radiant_act_p48_encode(&p48, page);
	rm_multi_hear(&m, 0, now, 0x100u, page, sizeof(page));
	zassert_true(m.link[0].rejoin);
	zassert_equal(m.link[0].state, RM_READY);
	frames = air.frames[0];
	zassert_ok(rm_multi_input(&m, now, 0, false));
	zassert_false(m.link[0].down[0], "the release cleared the hold");
	ack_all();
	zassert_equal(air.frames[0], frames,
		      "no release for a press of the old session");
	frames = air.frames[0];
	for (int i = 0; i < 10; i++) {
		now += 100;
		rm_multi_tick(&m, now);
		ack_all();
	}
	zassert_equal(air.frames[0], frames, "no frame for the old hold");
	zassert_equal(air.frames[1], 0);
	zassert_equal(m.link[1].state, RM_READY);
}

/* One pairing leaves: its place is free, its controls go to the other one at once,
 * and nothing is learned from it any more. A new pairing waits until it has gone. */
ZTEST(rm_multi, test_leave_one)
{
	const uint8_t types[] = { GC, GC };
	const uint8_t scalar[32] = { 0x5A, 1u };
	bool leaving;

	start(2, types, 2, NULL);
	hear_decl16(1, RM_GC_FRONT);
	zassert_equal(tap(2), 1);
	zassert_ok(rm_multi_input(&m, now, 2, true));
	ack_all();
	rm_multi_leave(&m, 1, now);
	zassert_equal(m.link[1].state, RM_LEAVING);
	zassert_equal(rm_multi_free(&m), 1);
	zassert_true(rm_multi_leaving(&m));
	zassert_equal(rm_multi_pair(&m, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar, GC, 8190u),
		      -EAGAIN);
	zassert_equal(m.r.gc_type[1], RM_GC_UNKNOWN);
	hear_decl16(1, RM_GC_FRONT);
	zassert_equal(m.r.gc_type[1], RM_GC_UNKNOWN);
	zassert_ok(rm_multi_input(&m, now, 2, false), "its press went with it");
	zassert_equal(tap(2), 0);
	now += RM_LEAVE_MS;
	rm_multi_tick(&m, now);
	zassert_equal(rm_multi_left(&m, 1, &leaving), RM_LEFT_UNHEARD);
	zassert_false(leaving);
	zassert_false(rm_multi_leaving(&m));
	zassert_equal(rm_multi_take_left(&m), 2u, "its channel closes");
	zassert_equal(rm_multi_take_left(&m), 0u);
	zassert_equal(rm_multi_pair(&m, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar, GC, 8190u),
		      1);
	zassert_equal(m.link[0].state, RM_READY);
}

/* CONFIG_REMOTE_QUIET_LEVER: what a lever leaves to others. Only a page 33 that names the
 * slot of another controller, and only once the lever has its own. */
ZTEST(rm_multi, test_what_a_quiet_lever_answers)
{
	static const uint8_t others[] = { 32u, 35u, 48u, 50u, 51u, 52u, 53u, 57u, 61u, 70u, 80u };
	uint8_t p[8] = { RADIANT_ACT_PAGE_STATUS };

	for (uint8_t slot = 0; slot < 16u; slot++) {
		for (uint8_t state = 0; state < 16u; state++) {
			p[1] = (uint8_t)(slot << 4 | state);
			zassert_equal(rm_link_answers(BIT(2), p), slot == 2u || slot == 15u,
				      "slot %u state %u", slot, state);
			zassert_equal(rm_link_answers(BIT(0) | BIT(14), p),
				      slot == 0u || slot >= 14u, "slot %u", slot);
			zassert_true(rm_link_answers(0u, p), "its own slot not known");
			for (size_t i = 0; i < ARRAY_SIZE(others); i++) {
				uint8_t q[8] = { others[i], p[1] };

				zassert_true(rm_link_answers(BIT(2), q), "page %u", others[i]);
			}
		}
	}
}

/* Its slots by channel: one component's do not count at another, a pairing under way has
 * none, and one that was forgotten and leaves keeps its slot until it has gone. */
ZTEST(rm_multi, test_the_slots_a_quiet_lever_knows)
{
	const uint8_t types[] = { GC, 0x73u };
	const uint8_t scalar[32] = { 0x5A, 1u };

	start(3, types, 2, NULL);       /* slots 0 and 1 */
	zassert_equal(rm_multi_slots(&m, 0), BIT(0));
	zassert_equal(rm_multi_slots(&m, 1), BIT(1));
	zassert_equal(rm_multi_slots(&m, 2), 0u, "no pairing there");
	m.link[0].ctl.have_session = false;
	zassert_equal(rm_multi_slots(&m, 0), BIT(0), "a new session: the same slot");
	/* a replaced pairing leaves over the channel of the new one */
	m.via[1] = 0u;
	zassert_equal(rm_multi_slots(&m, 0), BIT(0) | BIT(1));
	zassert_equal(rm_multi_slots(&m, 1), 0u);
	m.via[1] = 1u;
	zassert_equal(rm_multi_pair(&m, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar, GC, 8190u),
		      2);
	zassert_equal(m.link[2].state, RM_PAIRING);
	zassert_equal(rm_multi_slots(&m, 2), 0u, "no slot yet");
	m.via[2] = 0u;
	zassert_equal(rm_multi_slots(&m, 0), 0u, "one of the two has none: answer everything");
	m.via[2] = 2u;
	rm_multi_pair_stop(&m, now);
	rm_multi_leave(&m, 1, now);
	zassert_equal(m.link[1].state, RM_LEAVING);
	zassert_equal(rm_multi_slots(&m, 1), BIT(1));
	now += RM_LEAVE_MS;
	rm_multi_tick(&m, now);
	zassert_equal(rm_multi_slots(&m, 1), 0u);
}
