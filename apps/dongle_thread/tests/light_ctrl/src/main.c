/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/dongle_thread/src/light_ctrl.c.
 *
 * Covers: a queued command checked against the binding it was queued for
 * (the light's and a join's main light's), its result under that uuid
 * rather than the index's current one, and a failed join's grown index
 * filled by that light's next join instead of growing the main light again,
 * and never by another light's. "sync off|on" (page 0xFA): on the main
 * light under index 1, on a secondary under its own index, and "failed"
 * from a light that does not know the page.
 *
 * The lights are fakes behind the acknowledged-transfer sink: each Connect,
 * Settings, Disconnect and (if the fake takes it) 0xFA changes the page 1
 * the test broadcasts for it before every poll, and every transfer
 * completes.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_binding.h>
#include <radiant/radiant_light_sync.h>
#include <radiant/radiant_profile_light.h>
#include <radiant/radiant_wire.h>

#include "bridge_app.h"
#include "light_ctrl.h"

#define N_CH 8u

/* ── The fakes light_ctrl.c links against ─────────────────────────────── */

static struct radiant_binding binds[RADIANT_BINDING_MAX];
static uint32_t chan[N_CH];

const struct radiant_binding *radiant_binding_get(uint32_t source)
{
	return source < RADIANT_BINDING_MAX && binds[source].used ? &binds[source] : NULL;
}

uint32_t ant_bridge_channel_source(uint8_t channel)
{
	return channel < N_CH ? chan[channel] : RADIANT_BINDING_NONE;
}

struct fake_light {
	bool     present;
	uint32_t src;
	uint8_t  ch;
	uint8_t  index;        /* page 1 byte 1: 0, 1 main, 2-63 secondary */
	uint8_t  seq;          /* page 1 byte 4 */
	uint8_t  n_sec;        /* main: the count its last Connect set */
	bool     deaf;         /* takes no Connect as a secondary */
	unsigned main_connects;
	unsigned sec_connects;
	uint8_t  sec_index;    /* the last secondary Connect's index */
	bool     group_sync;   /* takes page 0xFA (a RadiANT light) */
	bool     sync_off;     /* ...and the last one it took said off */
	unsigned sync_cmds;    /* 0xFA pages heard, taken or not */
	uint8_t  sync_index;   /* the last one's index */
};

static struct fake_light lights[4];

struct result {
	uint32_t source;
	uint64_t uuid;
	uint8_t  op;
	char     text[12];
};

static struct result results[16];
static unsigned n_results;

void light_ctrl_publish_result(uint32_t source, uint64_t uuid, uint8_t op,
			       const char *result)
{
	if (n_results < ARRAY_SIZE(results)) {
		results[n_results].source = source;
		results[n_results].uuid = uuid;
		results[n_results].op = op;
		strncpy(results[n_results].text, result, sizeof(results[n_results].text) - 1u);
		results[n_results].text[sizeof(results[n_results].text) - 1u] = '\0';
	}
	n_results++;
}

static struct fake_light *light_on(uint8_t ch)
{
	for (size_t i = 0u; i < ARRAY_SIZE(lights); i++) {
		if (lights[i].present && lights[i].ch == ch) {
			return &lights[i];
		}
	}
	return NULL;
}

static void light_hears(struct fake_light *f, const uint8_t *body)
{
	struct radiant_profile_light_connect k;
	struct radiant_profile_light_settings s;
	struct radiant_light_group_cmd g;

	switch (body[0]) {
	case RADIANT_PROFILE_LIGHT_PAGE_CONNECT:
		zassert_ok(radiant_profile_light_decode_connect(body, &k));
		if (k.light_index == RADIANT_PROFILE_LIGHT_INDEX_MAIN) {
			f->main_connects++;
			f->index = RADIANT_PROFILE_LIGHT_INDEX_MAIN;
			f->seq = k.controller_id;
			f->n_sec = k.n_secondaries == 0xFFu ? 0u : k.n_secondaries;
		} else {
			f->sec_connects++;
			f->sec_index = k.light_index;
			if (!f->deaf) {
				f->index = k.light_index;
				f->seq = k.controller_id;
			}
		}
		break;
	case RADIANT_PROFILE_LIGHT_PAGE_SETTINGS:
		zassert_ok(radiant_profile_light_decode_settings(body, &s));
		f->seq = s.seq;
		break;
	case RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT:
		f->index = 0u;
		break;
	case RADIANT_LIGHT_PAGE_GROUP_CMD:
		zassert_ok(radiant_light_group_cmd_decode(body, &g));
		f->sync_cmds++;
		f->sync_index = g.index;
		/* As radiant_light_master: under 0 or its own index, echoed on
		 * page 1 like Light Settings; unknown to a light without it. */
		if (f->group_sync && (g.index == 0u || g.index == f->index)) {
			f->sync_off = !g.on;
			f->seq = g.seq;
		}
		break;
	default:
		break; /* page 18, the keep-alive */
	}
}

radiant_ant_err_t radiant_ant_acknowledge_message_tx(uint8_t channel, uint8_t size,
						     const uint8_t *data)
{
	struct fake_light *f = light_on(channel);
	uint8_t ev[3] = {channel, RADIANT_WIRE_MESG_EVENT_ID,
			 RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED};
	struct radiant_ant_msg m = {
		.id = RADIANT_WIRE_MESG_RESPONSE_EVENT_ID,
		.len = sizeof(ev),
		.data = ev,
	};

	zassert_equal(size, 8u);
	if (f != NULL) {
		light_hears(f, data);
	}
	light_ctrl_on_event(&m);
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

/* ── Helpers ──────────────────────────────────────────────────────────── */

static void broadcast(const struct fake_light *f)
{
	struct radiant_profile_light_state st = {
		.light_index = f->index,
		.light_type = 2u,
		.battery = 3u,
		.seq = f->seq,
		.beam_focus = RADIANT_PROFILE_LIGHT_FOCUS_NONE,
	};
	uint8_t body[8];

	zassert_ok(radiant_profile_light_encode_state(&st, body));
	light_ctrl_on_page(f->src, body);
}

/* One poll, every light's page 1 heard first. */
static void step(void)
{
	for (size_t i = 0u; i < ARRAY_SIZE(lights); i++) {
		if (lights[i].present) {
			broadcast(&lights[i]);
		}
	}
	light_ctrl_idle(125u);
}

/* Up to 60 s of polls for the n-th result. */
static const struct result *wait_result(unsigned n)
{
	for (int i = 0; i < 480 && n_results < n; i++) {
		step();
	}
	zassert_true(n_results >= n, "no result %u (have %u)", n, n_results);
	return &results[n - 1u];
}

static void bind(uint32_t src, uint8_t ch, uint16_t devnum, uint8_t tt, uint64_t uuid)
{
	binds[src] = (struct radiant_binding){
		.used = true,
		.devnum = devnum,
		.devtype = RADIANT_PROFILE_LIGHT_DEVICE_TYPE,
		.trans_type = tt,
		.transport = RADIANT_BINDING_TRANSPORT_ANT,
		.uuid = uuid,
	};
	chan[ch] = src;
}

static struct fake_light *add_light(uint32_t src, uint8_t ch, uint16_t devnum, uint64_t uuid)
{
	for (size_t i = 0u; i < ARRAY_SIZE(lights); i++) {
		if (!lights[i].present) {
			memset(&lights[i], 0, sizeof(lights[i]));
			lights[i].present = true;
			lights[i].src = src;
			lights[i].ch = ch;
			lights[i].seq = RADIANT_PROFILE_LIGHT_SEQ_UNINIT;
			bind(src, ch, devnum, 0x75u, uuid);
			return &lights[i];
		}
	}
	zassert_unreachable("no room for a fake light");
	return NULL;
}

static int request(uint8_t op, uint32_t src, uint64_t uuid, uint32_t main_src,
		   uint64_t main_uuid)
{
	struct light_ctrl_req r = {
		.source = src,
		.op = op,
		.mode = op == LIGHT_CTRL_OP_MODE ? 5u : 0u,
		.main_uuid = main_uuid,
		.main_source = main_src,
		.uuid = uuid,
	};

	return light_ctrl_request(&r);
}

static int request_sync(uint32_t src, uint64_t uuid, bool on)
{
	struct light_ctrl_req r = {
		.source = src,
		.op = LIGHT_CTRL_OP_SYNC,
		.sync_on = on,
		.main_source = RADIANT_BINDING_NONE,
		.uuid = uuid,
	};

	return light_ctrl_request(&r);
}

static void expect(const struct result *r, uint32_t src, uint64_t uuid, uint8_t op,
		   const char *text)
{
	zassert_equal(r->source, src);
	zassert_equal(r->uuid, uuid, "result under 0x%llx", (unsigned long long)r->uuid);
	zassert_equal(r->op, op);
	zassert_str_equal(r->text, text);
}

/* Every light unbound and every slot dropped, so no test inherits one. */
static void reset(void *f)
{
	ARG_UNUSED(f);
	memset(binds, 0, sizeof(binds));
	for (size_t i = 0u; i < N_CH; i++) {
		chan[i] = RADIANT_BINDING_NONE;
	}
	memset(lights, 0, sizeof(lights));
	for (int i = 0; i < 3; i++) {
		step();
	}
	n_results = 0u;
}

#define A_UUID 0xA1A1A1A1A1A1A1A1ull
#define B_UUID 0xB2B2B2B2B2B2B2B2ull
#define C_UUID 0xC3C3C3C3C3C3C3C3ull

/* ── Finding: a queued command reaches the light it was queued for ───── */

ZTEST(light_ctrl, test_rebound_index_answers_no_light_under_the_requested_uuid)
{
	add_light(0u, 7u, 0x1111u, A_UUID);
	zassert_ok(request(LIGHT_CTRL_OP_MODE, 0u, A_UUID, RADIANT_BINDING_NONE, 0u));
	/* Before its turn the index is rebound: another light, another uuid. */
	memset(lights, 0, sizeof(lights));
	add_light(0u, 7u, 0x2222u, C_UUID);

	expect(wait_result(1u), 0u, A_UUID, LIGHT_CTRL_OP_MODE, "no_light");
	zassert_equal(lights[0].seq, RADIANT_PROFILE_LIGHT_SEQ_UNINIT,
		      "the replacement light was commanded");

	/* Its own command reaches it, under its own uuid. */
	zassert_ok(request(LIGHT_CTRL_OP_MODE, 0u, C_UUID, RADIANT_BINDING_NONE, 0u));
	expect(wait_result(2u), 0u, C_UUID, LIGHT_CTRL_OP_MODE, "ok");
}

ZTEST(light_ctrl, test_rebound_with_the_same_device_number_is_another_light)
{
	struct fake_light *a = add_light(0u, 7u, 0x1111u, A_UUID);

	zassert_ok(request(LIGHT_CTRL_OP_CONNECT, 0u, A_UUID, RADIANT_BINDING_NONE, 0u));
	expect(wait_result(1u), 0u, A_UUID, LIGHT_CTRL_OP_CONNECT, "ok");
	/* Another light with that device number (another trans type) takes
	 * the index: the slot's controller and its role are not its. */
	bind(0u, 7u, 0x1111u, 0x76u, C_UUID);
	zassert_ok(request(LIGHT_CTRL_OP_MODE, 0u, A_UUID, RADIANT_BINDING_NONE, 0u));
	expect(wait_result(2u), 0u, A_UUID, LIGHT_CTRL_OP_MODE, "no_light");
	zassert_equal(a->seq, 0x52u, "the replacement light was commanded");
}

ZTEST(light_ctrl, test_join_checks_the_main_light_it_named)
{
	struct fake_light *a = add_light(0u, 7u, 0x1111u, A_UUID);
	struct fake_light *b = add_light(1u, 6u, 0x2222u, B_UUID);

	zassert_ok(request(LIGHT_CTRL_OP_CONNECT, 0u, A_UUID, RADIANT_BINDING_NONE, 0u));
	expect(wait_result(1u), 0u, A_UUID, LIGHT_CTRL_OP_CONNECT, "ok");
	/* The main light's index now names another light, same device
	 * number: the join named A, so there is no network to join. */
	bind(0u, 7u, 0x1111u, 0x76u, C_UUID);
	zassert_ok(request(LIGHT_CTRL_OP_JOIN, 1u, B_UUID, 0u, A_UUID));
	expect(wait_result(2u), 1u, B_UUID, LIGHT_CTRL_OP_JOIN, "no_network");
	zassert_equal(a->main_connects, 1u, "the replacement light was grown");
	zassert_equal(b->sec_connects, 0u);
}

ZTEST(light_ctrl, test_queue_full_answers_busy_under_the_requested_uuid)
{
	add_light(0u, 7u, 0x1111u, A_UUID);
	for (int i = 0; i < 4; i++) {
		zassert_ok(request(LIGHT_CTRL_OP_MODE, 0u, A_UUID, RADIANT_BINDING_NONE, 0u));
	}
	zassert_equal(request(LIGHT_CTRL_OP_OFF, 0u, A_UUID, RADIANT_BINDING_NONE, 0u),
		      -ENOBUFS);
	expect(&results[0], 0u, A_UUID, LIGHT_CTRL_OP_OFF, "busy");
	(void)wait_result(5u);
}

/* ── Finding: a failed join does not cost the main light an index ────── */

ZTEST(light_ctrl, test_failed_join_retry_fills_the_index_it_grew)
{
	struct fake_light *a = add_light(0u, 7u, 0x1111u, A_UUID);
	struct fake_light *b = add_light(1u, 6u, 0x2222u, B_UUID);

	zassert_ok(request(LIGHT_CTRL_OP_CONNECT, 0u, A_UUID, RADIANT_BINDING_NONE, 0u));
	expect(wait_result(1u), 0u, A_UUID, LIGHT_CTRL_OP_CONNECT, "ok");
	zassert_equal(a->n_sec, 0u);

	/* The main light grows, the light never answers. */
	b->deaf = true;
	zassert_ok(request(LIGHT_CTRL_OP_JOIN, 1u, B_UUID, 0u, A_UUID));
	expect(wait_result(2u), 1u, B_UUID, LIGHT_CTRL_OP_JOIN, "failed");
	/* The spare index is the one the light was told: the new highest,
	 * after the main light confirmed the grow (0 -> 1 secondaries). */
	zassert_equal(a->n_sec, 1u);
	zassert_equal(b->sec_index, 2u);
	zassert_equal(b->sec_index, a->n_sec + 1u);

	/* Again: the index it grew is still empty, so no second grow. */
	zassert_ok(request(LIGHT_CTRL_OP_JOIN, 1u, B_UUID, 0u, A_UUID));
	expect(wait_result(3u), 1u, B_UUID, LIGHT_CTRL_OP_JOIN, "failed");
	zassert_equal(a->n_sec, 1u, "a failed join grew the main light again");
	zassert_equal(a->main_connects, 2u);
	zassert_equal(b->sec_index, 2u);

	/* It answers now: it takes index 2, and the main light polls one. */
	b->deaf = false;
	zassert_ok(request(LIGHT_CTRL_OP_JOIN, 1u, B_UUID, 0u, A_UUID));
	expect(wait_result(4u), 1u, B_UUID, LIGHT_CTRL_OP_JOIN, "ok");
	zassert_equal(a->n_sec, 1u);
	zassert_equal(a->main_connects, 2u);
	zassert_equal(b->index, 2u);
}

ZTEST(light_ctrl, test_another_light_does_not_take_a_failed_lights_index)
{
	struct fake_light *a = add_light(0u, 7u, 0x1111u, A_UUID);
	struct fake_light *b = add_light(1u, 6u, 0x2222u, B_UUID);
	struct fake_light *c = add_light(2u, 5u, 0x3333u, C_UUID);

	zassert_ok(request(LIGHT_CTRL_OP_CONNECT, 0u, A_UUID, RADIANT_BINDING_NONE, 0u));
	expect(wait_result(1u), 0u, A_UUID, LIGHT_CTRL_OP_CONNECT, "ok");
	b->deaf = true;
	zassert_ok(request(LIGHT_CTRL_OP_JOIN, 1u, B_UUID, 0u, A_UUID));
	expect(wait_result(2u), 1u, B_UUID, LIGHT_CTRL_OP_JOIN, "failed");
	zassert_equal(a->n_sec, 1u);
	zassert_equal(b->sec_index, 2u);

	/* B may have joined unconfirmed: C grows the main light again and
	 * takes the next index, never B's. */
	zassert_ok(request(LIGHT_CTRL_OP_JOIN, 2u, C_UUID, 0u, A_UUID));
	expect(wait_result(3u), 2u, C_UUID, LIGHT_CTRL_OP_JOIN, "ok");
	zassert_equal(a->n_sec, 2u);
	zassert_equal(a->main_connects, 3u);
	zassert_equal(c->sec_index, 3u);
	zassert_equal(c->index, 3u);

	/* C's grow took the spare's place: B's retry grows once more, to the
	 * next index (index 2 stays unused, one per failed light). */
	b->deaf = false;
	zassert_ok(request(LIGHT_CTRL_OP_JOIN, 1u, B_UUID, 0u, A_UUID));
	expect(wait_result(4u), 1u, B_UUID, LIGHT_CTRL_OP_JOIN, "ok");
	zassert_equal(a->n_sec, 3u);
	zassert_equal(a->main_connects, 4u);
	zassert_equal(b->index, 4u);
}

ZTEST(light_ctrl, test_next_join_after_a_filled_index_grows_again)
{
	struct fake_light *a = add_light(0u, 7u, 0x1111u, A_UUID);
	struct fake_light *b = add_light(1u, 6u, 0x2222u, B_UUID);
	struct fake_light *c = add_light(2u, 5u, 0x3333u, C_UUID);

	zassert_ok(request(LIGHT_CTRL_OP_CONNECT, 0u, A_UUID, RADIANT_BINDING_NONE, 0u));
	expect(wait_result(1u), 0u, A_UUID, LIGHT_CTRL_OP_CONNECT, "ok");
	zassert_ok(request(LIGHT_CTRL_OP_JOIN, 1u, B_UUID, 0u, A_UUID));
	expect(wait_result(2u), 1u, B_UUID, LIGHT_CTRL_OP_JOIN, "ok");
	zassert_ok(request(LIGHT_CTRL_OP_JOIN, 2u, C_UUID, 0u, A_UUID));
	expect(wait_result(3u), 2u, C_UUID, LIGHT_CTRL_OP_JOIN, "ok");
	zassert_equal(a->n_sec, 2u);
	zassert_equal(b->index, 2u);
	zassert_equal(c->index, 3u);
}

/* ── Group sync across riders (page 0xFA) ────────────────────────────── */

ZTEST(light_ctrl, test_sync_on_a_main_lights_topic_is_the_networks)
{
	struct fake_light *a = add_light(0u, 7u, 0x1111u, A_UUID);
	struct fake_light *b = add_light(1u, 6u, 0x2222u, B_UUID);

	a->group_sync = true;
	b->group_sync = true;
	zassert_ok(request(LIGHT_CTRL_OP_CONNECT, 0u, A_UUID, RADIANT_BINDING_NONE, 0u));
	expect(wait_result(1u), 0u, A_UUID, LIGHT_CTRL_OP_CONNECT, "ok");
	zassert_ok(request(LIGHT_CTRL_OP_JOIN, 1u, B_UUID, 0u, A_UUID));
	expect(wait_result(2u), 1u, B_UUID, LIGHT_CTRL_OP_JOIN, "ok");

	zassert_ok(request_sync(0u, A_UUID, false));
	expect(wait_result(3u), 0u, A_UUID, LIGHT_CTRL_OP_SYNC, "ok");
	zassert_true(a->sync_off);
	zassert_equal(a->sync_index, RADIANT_PROFILE_LIGHT_INDEX_MAIN, "the whole network");
	zassert_equal(b->sync_cmds, 0u, "the main light carries it, not the dongle");

	zassert_ok(request_sync(0u, A_UUID, true));
	expect(wait_result(4u), 0u, A_UUID, LIGHT_CTRL_OP_SYNC, "ok");
	zassert_false(a->sync_off);

	/* A secondary's own: on its own channel, under its own index. */
	zassert_ok(request_sync(1u, B_UUID, false));
	expect(wait_result(5u), 1u, B_UUID, LIGHT_CTRL_OP_SYNC, "ok");
	zassert_true(b->sync_off);
	zassert_equal(b->sync_index, 2u);
}

ZTEST(light_ctrl, test_sync_unknown_to_the_light_fails)
{
	struct fake_light *a = add_light(0u, 7u, 0x1111u, A_UUID);

	zassert_ok(request_sync(0u, A_UUID, false));
	expect(wait_result(1u), 0u, A_UUID, LIGHT_CTRL_OP_SYNC, "failed");
	zassert_equal(a->sync_cmds, 4u, "every try sent");
	zassert_equal(a->sync_index, 0u, "an unconnected light: index 0");
	zassert_false(a->sync_off);
}

ZTEST_SUITE(light_ctrl, NULL, NULL, reset, NULL, NULL);
