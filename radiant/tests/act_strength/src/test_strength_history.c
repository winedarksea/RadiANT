/* SPDX-License-Identifier: Apache-2.0 */
/*
 * docs/radiant-strength.md 6.2, RACP: the stored history over BLE, streamed
 * from the store as the queue empties (owner ruling 85, 2026-12-22), at a
 * product's queue sizes and with a full store of 64 attempts. A client
 * reassembles what comes out by the spec's rule, and every stored record is
 * compared with the store as it was.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_strength.h>

#include "strength_fixture.h"

/* The linear position transducer (docs 1.2): three notifications a record. */
#define LPT 0x11AB0044u

#define CP       RADIANT_BLE_ECOMP_CHR_CP
#define RACP     RADIANT_BLE_ECOMP_CHR_RACP
#define ATTEMPT  RADIANT_BLE_ECOMP_CHR_DATA_X1
#define SET      RADIANT_BLE_ECOMP_CHR_DATA_X2
#define F_ATT    RADIANT_STRENGTH_FILTER_ATTEMPT
#define F_SET    RADIANT_STRENGTH_FILTER_SET
#define ALL      RADIANT_BLE_ECOMP_ALL
#define SUCCESS  RADIANT_ACT_RACP_SUCCESS
#define NOT_COMPLETED RADIANT_BLE_ECOMP_RACP_NOT_COMPLETED

/* The longest wait of a live value: the record being sent. */
#define RECORD_MAX 3

static struct rig rig;
static struct radiant_strength was;    /* the store when the request came */

/* ── The client of link 0 ───────────────────────────────────────────────── */

struct rec {
	bool set;
	uint16_t id;
	uint32_t hash;
};

static struct {
	struct rec stored[96];
	int nstored;
	int live_att;
	int live_set;
	int live_data;
	int responses;
	uint8_t response[4];
	int after;                     /* stored values after the response */
	/* the record open on Attempt [0] and Set [1] */
	struct {
		bool on;
		bool stored;
		uint16_t id;
		uint8_t next;
		uint32_t hash;
	} open[2];
} cl;

static uint32_t mix(uint32_t h, const uint8_t *v, size_t n)
{
	while (n-- > 0u) {
		h = (h ^ *v++) * 16777619u;
	}
	return h;
}

static void take(const struct radiant_ble_ecomp_msg *m)
{
	uint8_t w = m->chr == SET ? 1u : 0u;
	uint8_t index = (m->data[0] >> 2) & 0x0Fu;
	uint16_t id = (uint16_t)(m->data[2] | m->data[3] << 8);
	bool stored = (m->data[0] & 2u) != 0u;

	if (m->chr == RACP) {
		cl.responses++;
		memcpy(cl.response, m->data, 4);
		return;
	}
	if (m->chr == RADIANT_BLE_ECOMP_CHR_DATA) {
		cl.live_data++;
		return;
	}
	if (m->chr != ATTEMPT && m->chr != SET) {
		return;
	}
	zassert_equal(m->link, stored ? 0u : ALL, "stored: the requester only");
	cl.after += stored && cl.responses > 0;
	if (!cl.open[w].on) {
		zassert_equal(index, 0, "a record starts at index 0");
		cl.open[w].on = true;
		cl.open[w].stored = stored;
		cl.open[w].id = id;
		cl.open[w].next = 0;
		cl.open[w].hash = 2166136261u;
	}
	/* 6.2, Reassembly: another record's notification would close it */
	zassert_true(cl.open[w].id == id && cl.open[w].stored == stored &&
			     cl.open[w].next == index,
		     "record %u stored %d index %u inside record %u", id, stored,
		     index, cl.open[w].id);
	cl.open[w].next++;
	cl.open[w].hash = mix(cl.open[w].hash, m->data, m->len);
	if ((m->data[0] & 1u) != 0u) {
		return;
	}
	cl.open[w].on = false;
	if (!stored) {
		cl.live_att += w == 0u;
		cl.live_set += w == 1u;
		return;
	}
	zassert_true(cl.nstored < (int)ARRAY_SIZE(cl.stored));
	cl.stored[cl.nstored++] =
		(struct rec){ w == 1u, id, cl.open[w].hash };
}

static bool pop_one(void)
{
	struct radiant_ble_ecomp_msg m;

	if (!rig_pop(&rig, &m)) {
		return false;
	}
	take(&m);
	return true;
}

static int pop_n(int n)
{
	int k = 0;

	while (k < n && pop_one()) {
		k++;
	}
	return k;
}

static void pop_records(int n)
{
	while (cl.nstored < n) {
		zassert_true(pop_one(), "%d records", cl.nstored);
	}
}

static void drain(void)
{
	while (pop_one()) {
	}
}

/* ── What the store holds ───────────────────────────────────────────────── */

static void hash_note(void *ctx, uint8_t which, const uint8_t *v, size_t len)
{
	uint32_t *h = ctx;

	ARG_UNUSED(which);
	*h = mix(*h, v, len);
}

/* The stored records are in the order `want` (IDs; sets as 0x10000 | ID),
 * each whole and equal to the store's at the request. */
static void expect_records(const uint32_t *want, int n)
{
	zassert_equal(cl.nstored, n, "%d records, want %d", cl.nstored, n);
	for (int i = 0; i < n; i++) {
		const struct rec *r = &cl.stored[i];
		uint32_t h = 2166136261u;
		bool found = false;

		zassert_equal((r->set ? 0x10000u : 0u) | r->id, want[i],
			      "record %d: %s %u, want 0x%X", i,
			      r->set ? "set" : "attempt", r->id, want[i]);
		for (uint16_t k = 0; !r->set && k < was.natt; k++) {
			if (was.att[k].id == r->id) {
				(void)radiant_act_strength_attempt_record(
					&rig.core, &was.att[k], true, 23,
					hash_note, &h);
				found = true;
			}
		}
		for (uint16_t k = 0; r->set && k < was.nsets; k++) {
			if (was.sets[k].id == r->id) {
				(void)radiant_act_strength_set_record(
					&rig.core, &was.sets[k], true, 23,
					hash_note, &h);
				found = true;
			}
		}
		zassert_true(found, "record %d was not stored", i);
		zassert_equal(h, r->hash, "record %d changed", i);
	}
	zassert_false(cl.open[0].on || cl.open[1].on, "a record left open");
}

static uint32_t want[96];
static int nwant;

static void want_attempts(uint16_t first, uint16_t last)
{
	for (uint32_t id = first; id <= last; id++) {
		want[nwant++] = id;
	}
}

static void want_set(const struct radiant_strength_set *s)
{
	if (s->attempts > 0u) {
		want_attempts(s->first_attempt,
			      (uint16_t)(s->first_attempt + s->attempts - 1u));
	}
	want[nwant++] = 0x10000u | s->id;
}

/* ── The device ─────────────────────────────────────────────────────────── */

static void attempt(void)
{
	static uint16_t v;
	struct radiant_strength_attempt_in in;

	radiant_act_strength_attempt_init(&in);
	in.counted = true;
	in.mcv = (uint16_t)(300u + v % 500u);
	in.d[RADIANT_STRENGTH_D_MOTION][0] = (uint16_t)(700u + v);
	in.d[RADIANT_STRENGTH_D_POWER][1] = (uint16_t)(v * 3u);
	v++;
	zassert_true(radiant_act_strength_attempt(&rig.core, rig.now, &in) >= 0);
}

static void set_of(int n)
{
	for (int i = 0; i < n; i++) {
		attempt();
	}
	zassert_true(radiant_act_strength_end_set(&rig.core, rig.now,
						  RADIANT_STRENGTH_END_LOCAL) >= 0);
}

/* Link 0 bonded, link 1 a plain subscriber; `sets` closed sets of `n`. */
static void start(int sets, int n)
{
	rig_init(&rig, LPT, NULL);
	(void)rig_bond(&rig, 0);
	rig_plain(&rig, 1);
	for (int i = 0; i < sets; i++) {
		set_of(n);
		rig_drain(&rig);
	}
	rig_drain(&rig);
	rig.e.dropped = 0;
	memset(&cl, 0, sizeof(cl));
	nwant = 0;
}

static uint8_t request(uint8_t link, uint8_t opcode, uint8_t op, uint8_t ftype,
		       int a, int b)
{
	uint8_t v[7] = { opcode, op, ftype, (uint8_t)a, (uint8_t)(a >> 8),
			 (uint8_t)b, (uint8_t)(b >> 8) };

	was = rig.st;
	return rig_write(&rig, link, RACP, v, b >= 0 ? 7u : (a >= 0 ? 5u : 3u));
}

static uint8_t report_all(uint8_t ftype)
{
	return request(0, RADIANT_ACT_RACP_REPORT, RADIANT_ACT_RACP_OP_ALL, ftype,
		       -1, -1);
}

static void expect_response(uint8_t opcode, uint8_t code)
{
	zassert_equal(cl.responses, 1, "%d responses", cl.responses);
	zassert_mem_equal(cl.response, ((uint8_t[]){ 6, 0, opcode, code }), 4,
			  "response to %u: %u", cl.response[2], cl.response[3]);
	zassert_equal(cl.after, 0, "the response is last");
}

static int number(uint8_t ftype)
{
	int n;

	zassert_equal(request(0, RADIANT_ACT_RACP_REPORT_NUMBER,
			      RADIANT_ACT_RACP_OP_ALL, ftype, -1, -1), 0);
	drain();
	zassert_equal(cl.response[0], 5);
	n = cl.response[2] | cl.response[3] << 8;
	memset(&cl, 0, sizeof(cl));
	return n;
}

/* ── The whole store ────────────────────────────────────────────────────── */

ZTEST(strength_history, test_all_attempts_of_a_full_store)
{
	int n;

	start(8, 9);                   /* 72 attempts: 64 kept */
	zassert_equal(rig.st.natt, 64);
	n = number(F_ATT);
	zassert_equal(n, 64);
	zassert_equal(report_all(F_ATT), 0);
	drain();
	expect_response(1, SUCCESS);
	want_attempts(8, 71);
	expect_records(want, nwant);
	zassert_equal(cl.nstored, n, "the count reported");
	zassert_equal(rig.e.dropped, 0);
}

ZTEST(strength_history, test_all_sets_of_a_full_store)
{
	int n;

	start(8, 8);
	n = number(F_SET);
	zassert_equal(n, 64 + 8);
	zassert_equal(report_all(F_SET), 0);
	drain();
	expect_response(1, SUCCESS);
	for (int i = 0; i < 8; i++) {
		want_set(&was.sets[i]);
	}
	expect_records(want, nwant);
	zassert_equal(cl.nstored, n, "the count reported");
}

ZTEST(strength_history, test_ranges)
{
	static const struct {
		uint8_t op;
		int a;
		int b;
		uint16_t first;
		uint16_t last;
	} t[] = {
		{ RADIANT_ACT_RACP_OP_GE, 43, -1, 43, 63 },   /* the newest 21 */
		{ RADIANT_ACT_RACP_OP_LE, 30, -1, 0, 30 },
		{ 4, 10, 50, 10, 50 },
		{ RADIANT_ACT_RACP_OP_FIRST, -1, -1, 0, 0 },
		{ RADIANT_ACT_RACP_OP_LAST, -1, -1, 63, 63 },
	};

	for (size_t i = 0; i < ARRAY_SIZE(t); i++) {
		start(8, 8);
		zassert_equal(request(0, 1, t[i].op, F_ATT, t[i].a, t[i].b), 0);
		drain();
		expect_response(1, SUCCESS);
		want_attempts(t[i].first, t[i].last);
		expect_records(want, nwant);
	}
	/* sets 5 to 7, each after its attempts */
	start(8, 8);
	zassert_equal(request(0, 1, RADIANT_ACT_RACP_OP_GE, F_SET, 5, -1), 0);
	drain();
	expect_response(1, SUCCESS);
	for (int i = 5; i < 8; i++) {
		want_set(&was.sets[i]);
	}
	expect_records(want, nwant);
	/* none: at once */
	memset(&cl, 0, sizeof(cl));
	zassert_equal(request(0, 1, RADIANT_ACT_RACP_OP_GE, F_ATT, 64, -1), 0);
	drain();
	expect_response(1, RADIANT_ACT_RACP_NO_RECORDS);
	zassert_equal(cl.nstored, 0);
}

/* A new session in the middle: the records left carry their Session group,
 * none is lost or torn. */
ZTEST(strength_history, test_new_session_during_a_transfer)
{
	start(8, 8);
	zassert_equal(report_all(F_ATT), 0);
	(void)pop_n(RECORD_MAX * 10 + 2);       /* in the middle of the 11th */
	radiant_act_new_session(&rig.core, 2);
	drain();
	expect_response(1, SUCCESS);
	zassert_equal(cl.nstored, 64);
	for (int i = 0; i < 64; i++) {
		zassert_equal(cl.stored[i].id, i);
	}
}

/* ── Live values ────────────────────────────────────────────────────────── */

ZTEST(strength_history, test_live_records_during_a_transfer)
{
	int live = 0;
	int sets = 0;

	start(8, 4);                   /* 32 attempts: nothing is evicted */
	zassert_equal(report_all(F_ATT), 0);
	/* an attempt every seven notifications, a set after three */
	while (cl.responses == 0) {
		attempt();
		live++;
		if (live % 3 == 0) {
			(void)radiant_act_strength_end_set(
				&rig.core, rig.now, RADIANT_STRENGTH_END_LOCAL);
			sets++;
			break;
		}
		zassert_true(pop_n(7) > 0);
	}
	/* sets are stored too now (the oldest went, its attempts were sent) */
	for (int i = 0; i < 12; i++) {
		attempt();
		live++;
		zassert_true(pop_n(7) == 7);
	}
	drain();
	zassert_equal(cl.live_att, live, "%d of %d live attempts", cl.live_att,
		      live);
	zassert_equal(cl.live_set, sets);
	zassert_true(cl.live_data > 0, "Strength Data");
	zassert_equal(rig.e.dropped, 0, "nothing dropped");
	zassert_equal(cl.responses, 1);
	zassert_equal(cl.after, 0);
}

/* A Control Point response, a Status and a live attempt wait behind the
 * record being sent, never behind the history. */
ZTEST(strength_history, test_a_live_value_waits_for_one_record_at_most)
{
	static const uint8_t end[] = { RADIANT_STRENGTH_OP_END_SET };
	struct radiant_ble_ecomp_msg m;

	for (int at = 0; at < 9; at++) {
		bool cp = false, status = false;
		int k;

		start(8, 8);
		zassert_equal(report_all(F_ATT), 0);
		zassert_equal(pop_n(at), at);
		zassert_true(rig.e.q_n <= RECORD_MAX, "room for live values: %u",
			     rig.e.q_n);
		zassert_equal(rig_write(&rig, 0, CP, end, sizeof(end)), 0);
		for (k = 0; k < RECORD_MAX + 2 && !(cp && status); k++) {
			zassert_true(rig_pop(&rig, &m));
			cp = cp || m.chr == CP;
			status = status || m.chr == RADIANT_BLE_ECOMP_CHR_STATUS;
		}
		zassert_true(cp && status, "after %d values", at);
		start(8, 4);
		zassert_equal(report_all(F_ATT), 0);
		zassert_equal(pop_n(at), at);
		attempt();
		for (k = 0; cl.live_att == 0; k++) {
			zassert_true(pop_one());
		}
		/* the record, Strength Data twice, the attempt's three */
		zassert_true(k <= RECORD_MAX + 2 + RECORD_MAX, "after %d values: %d", at, k);
	}
}

/* A queue full of live values at the request: they go first, all of them. */
ZTEST(strength_history, test_request_with_a_full_queue)
{
	static const uint8_t v[RADIANT_STRENGTH_DATA_LEN];

	start(8, 8);
	while (rig.e.q_n < RADIANT_BLE_ECOMP_QUEUE) {
		zassert_ok(radiant_ble_ecomp_notify_data(&rig.e, 0, v, sizeof(v)));
	}
	zassert_equal(report_all(F_ATT), 0);
	drain();
	zassert_equal(cl.live_data, RADIANT_BLE_ECOMP_QUEUE);
	zassert_equal(cl.nstored, 64);
	expect_response(1, SUCCESS);
	zassert_equal(rig.e.dropped, 0);
}

/* Live values that come faster than the link takes them (a 1 s interval, 3
 * values an event): the queue never empties, and the history goes on - one
 * record after at most the live values the queue holds. */
ZTEST(strength_history, test_progress_beside_too_many_live_values)
{
	static const uint8_t v[RADIANT_STRENGTH_DATA_LEN];
	int waited = 0;
	int before;

	start(8, 8);
	zassert_ok(radiant_ble_ecomp_notify_data(&rig.e, 0, v, sizeof(v)));
	zassert_equal(report_all(F_ATT), 0);
	for (int s = 0; cl.responses == 0; s++) {
		zassert_true(s < 1000, "%d records after %d s", cl.nstored, s);
		for (int i = 0; i < 5; i++) {
			(void)radiant_ble_ecomp_notify_data(&rig.e, 0, v,
							    sizeof(v));
		}
		for (int i = 0; i < 3; i++) {
			before = cl.live_data;
			zassert_true(pop_one());
			waited = cl.live_data > before ? waited + 1 : 0;
			zassert_true(waited <= RADIANT_BLE_ECOMP_QUEUE -
						       RADIANT_BLE_ECOMP_RECORD_ROOM);
		}
	}
	expect_response(1, SUCCESS);
	want_attempts(0, 63);
	expect_records(want, nwant);
	zassert_true(cl.live_data > 64, "live values go on too");
}

/* The same with live attempts, none dropped: a stored record goes between
 * two of them, never inside one (take() checks every part). */
ZTEST(strength_history, test_records_never_cut_into_each_other)
{
	int live = 0;

	for (int at = 0; at < 8; at++) {
		start(8, 4);
		attempt();
		live = 1;
		(void)pop_n(at);
		zassert_equal(request(0, 1, RADIANT_ACT_RACP_OP_GE, F_ATT, 28, -1), 0);
		while (cl.responses == 0) {
			zassert_true(live < 31, "%d records", cl.nstored);
			while (rig.e.q_n <= 8u) {
				attempt();
				live++;
			}
			(void)pop_n(1);
		}
		drain();
		expect_response(1, SUCCESS);
		want_attempts(28, 32);
		expect_records(want, nwant);
		zassert_equal(cl.live_att, live);
		zassert_equal(rig.e.dropped, 0);
	}
}

/* ── The store moves on ─────────────────────────────────────────────────── */

/* An attempt evicted before its turn is left out, the rest is sent once
 * each, and the response is Procedure Not Completed. The new attempts are
 * live values, not part of the reply. */
ZTEST(strength_history, test_attempts_evicted_before_their_turn)
{
	start(8, 8);
	zassert_equal(rig.st.natt, 64);
	zassert_equal(report_all(F_ATT), 0);
	(void)pop_n(RECORD_MAX * 2 + 1);        /* 0, 1, and the first part of 2 */
	for (int i = 0; i < 5; i++) {
		attempt();             /* evicts 0 to 4 */
	}
	zassert_equal(rig.st.att[0].id, 5);
	drain();
	expect_response(1, NOT_COMPLETED);
	want_attempts(0, 2);
	want_attempts(5, 63);
	expect_records(want, nwant);
	zassert_equal(cl.live_att, 5);
}

/* One evicted after it was sent costs nothing. */
ZTEST(strength_history, test_attempts_evicted_after_they_were_sent)
{
	start(8, 8);
	zassert_equal(report_all(F_ATT), 0);
	pop_records(10);
	for (int i = 0; i < 5; i++) {
		attempt();
	}
	drain();
	expect_response(1, SUCCESS);
	want_attempts(0, 63);
	expect_records(want, nwant);
}

/* Every selected record evicted: no record, no corrupt one. */
ZTEST(strength_history, test_everything_evicted)
{
	start(8, 8);
	zassert_equal(request(0, 1, RADIANT_ACT_RACP_OP_LE, F_ATT, 2, -1), 0);
	for (int i = 0; i < 4; i++) {
		attempt();             /* before the transfer's first turn */
	}
	zassert_equal(rig.e.dropped, 0);
	drain();
	expect_response(1, NOT_COMPLETED);
	zassert_equal(cl.nstored, 0);
}

/* A set that closes evicts the oldest set with its attempts. */
ZTEST(strength_history, test_set_evicted_during_a_set_transfer)
{
	/* in the middle of the oldest set: its rest is left out */
	start(8, 4);
	zassert_equal(report_all(F_SET), 0);
	pop_records(2);
	set_of(1);
	zassert_equal(rig.st.sets[0].id, 1);
	drain();
	expect_response(1, NOT_COMPLETED);
	want_attempts(0, 1);
	for (int i = 1; i < 8; i++) {
		want_set(&was.sets[i]);
	}
	expect_records(want, nwant);
	/* after the oldest set was sent: nothing is missing */
	start(8, 4);
	zassert_equal(report_all(F_SET), 0);
	pop_records(4 + 1 + 2);
	set_of(1);
	drain();
	expect_response(1, SUCCESS);
	for (int i = 0; i < 8; i++) {
		want_set(&was.sets[i]);
	}
	expect_records(want, nwant);
}

/* The attempts go one by one while the set stays: a set still to send
 * keeps its record and the attempts it has. */
ZTEST(strength_history, test_attempts_evicted_during_a_set_transfer)
{
	start(7, 9);                   /* 63 attempts */
	attempt();                     /* 64, the last in an open set */
	rig_drain(&rig);
	zassert_equal(report_all(F_SET), 0);
	pop_records(3);                /* 0 to 2 */
	for (int i = 0; i < 5; i++) {
		attempt();             /* evicts 0 to 4 */
		if (i == 0) {          /* room, within the live values' turn */
			(void)pop_n(3);
		}
	}
	zassert_equal(cl.nstored, 3);
	zassert_equal(rig.e.dropped, 0);
	drain();
	expect_response(1, NOT_COMPLETED);
	want_attempts(0, 2);
	want_attempts(5, 8);
	want[nwant++] = 0x10000u;
	for (int i = 1; i < 7; i++) {
		want_set(&was.sets[i]);
	}
	expect_records(want, nwant);
}

/* ── How a transfer ends ────────────────────────────────────────────────── */

ZTEST(strength_history, test_abort)
{
	start(8, 8);
	zassert_equal(report_all(F_ATT), 0);
	zassert_equal(pop_n(RECORD_MAX * 5 + 1), 16);
	zassert_equal(report_all(F_ATT), RADIANT_BLE_ECOMP_ATT_IN_PROGRESS);
	zassert_equal(request(0, RADIANT_ACT_RACP_REPORT_NUMBER,
			      RADIANT_ACT_RACP_OP_ALL, F_SET, -1, -1),
		      RADIANT_BLE_ECOMP_ATT_IN_PROGRESS);
	zassert_equal(request(0, RADIANT_ACT_RACP_ABORT, 0, F_ATT, -1, -1), 0);
	drain();
	expect_response(RADIANT_ACT_RACP_ABORT, SUCCESS);
	want_attempts(0, 5);           /* the record begun is finished */
	expect_records(want, nwant);
	/* and the next request is served */
	memset(&cl, 0, sizeof(cl));
	zassert_equal(report_all(F_ATT), 0);
	drain();
	expect_response(1, SUCCESS);
	zassert_equal(cl.nstored, 64);
}

/* Another bonded link: in progress for its report; its Abort ends nothing
 * of the requester's. */
ZTEST(strength_history, test_second_link)
{
	struct radiant_ble_ecomp_msg m;
	int stored = 0;
	int done = 0;

	start(8, 8);
	(void)rig_bond(&rig, 2);
	zassert_equal(report_all(F_ATT), 0);
	(void)pop_n(9);
	zassert_equal(request(2, 1, 1, F_ATT, -1, -1),
		      RADIANT_BLE_ECOMP_ATT_IN_PROGRESS);
	zassert_equal(request(2, RADIANT_ACT_RACP_ABORT, 0, F_ATT, -1, -1), 0);
	while (rig_pop(&rig, &m)) {
		if (m.link == 2u) {
			zassert_equal(m.chr, RACP, "no record to link 2");
			zassert_equal(m.data[2], RADIANT_ACT_RACP_ABORT);
			continue;
		}
		stored += m.link == 0u && m.chr == ATTEMPT;
		if (m.link == 0u && m.chr == RACP) {
			done++;
			zassert_equal(m.data[3], SUCCESS);
		}
	}
	zassert_equal(stored, 64 * RECORD_MAX - 9);
	zassert_equal(done, 1);
}

static void expect_silence(void)
{
	struct radiant_ble_ecomp_msg m;

	while (rig_pop(&rig, &m)) {
		zassert_true(m.link == ALL, "chr %u to link %u", m.chr, m.link);
	}
	zassert_false(rig.e.racp_active);
}

ZTEST(strength_history, test_the_link_goes)
{
	uint8_t addr[6];
	uint8_t a[6];
	int slot;

	/* disconnected; the same phone comes back on the same index */
	start(8, 8);
	memcpy(addr, rig.e.links[0].address, 6);
	zassert_equal(report_all(F_ATT), 0);
	zassert_equal(pop_n(9), 9);
	radiant_ble_ecomp_disconnected(&rig.e, rig.now, 0);
	radiant_ble_ecomp_connected(&rig.e, 0, addr, true);
	radiant_ble_ecomp_security(&rig.e, 0, 2, true, true);
	expect_silence();
	/* encryption lost, and back before the next value */
	start(8, 8);
	zassert_equal(report_all(F_ATT), 0);
	zassert_equal(pop_n(8), 8);
	radiant_ble_ecomp_security(&rig.e, 0, 1, true, true);
	radiant_ble_ecomp_security(&rig.e, 0, 2, true, true);
	expect_silence();
	/* the bond deleted */
	start(8, 8);
	zassert_equal(report_all(F_ATT), 0);
	zassert_equal(pop_n(9), 9);
	radiant_ble_ecomp_bond_deleted(&rig.e, rig.now, rig.e.links[0].address);
	expect_silence();
	/* the slot removed: the bond is still there until bt_unpair */
	start(8, 8);
	slot = radiant_ble_ecomp_link_slot(&rig.e, 0);
	zassert_true(slot >= 0);
	zassert_equal(report_all(F_ATT), 0);
	zassert_equal(pop_n(9), 9);
	(void)radiant_act_ble_unpaired(&rig.core, rig.now, rig.e.links[0].address);
	zassert_true(rig.e.links[0].bonded);
	expect_silence();
	zassert_true(radiant_ble_ecomp_pop_unpair(&rig.e, a));
}

/* Another controller's revocation does not wait for the history. */
ZTEST(strength_history, test_a_revocation_goes_between_two_records)
{
	uint8_t a[6];

	start(8, 8);
	(void)rig_bond(&rig, 2);
	memset(&cl, 0, sizeof(cl));
	zassert_equal(report_all(F_ATT), 0);
	(void)pop_n(5);
	(void)radiant_act_ble_unpaired(&rig.core, rig.now, rig.e.links[2].address);
	drain();
	zassert_true(cl.nstored <= 3, "%d records before it", cl.nstored);
	zassert_true(rig.e.racp_active);
	zassert_true(radiant_ble_ecomp_pop_unpair(&rig.e, a));
	zassert_mem_equal(a, rig.e.links[2].address, 6);
	drain();
	expect_response(1, SUCCESS);
	zassert_equal(cl.nstored, 64);
}

/* The host could not send a part (not subscribed, no buffer for a second):
 * the transfer ends, never with Success; live values go on. */
ZTEST(strength_history, test_a_part_not_sent)
{
	struct radiant_ble_ecomp_msg m;

	start(8, 8);
	zassert_equal(report_all(F_ATT), 0);
	(void)pop_n(RECORD_MAX);
	zassert_true(rig_pop(&rig, &m));
	zassert_equal(m.chr, ATTEMPT);
	attempt();
	radiant_ble_ecomp_not_sent(&rig.e, &m);
	drain();
	expect_response(1, NOT_COMPLETED);
	zassert_equal(cl.nstored, 1);
	zassert_equal(cl.live_att, 1);
	/* a live value the host dropped ends nothing */
	memset(&cl, 0, sizeof(cl));
	zassert_equal(report_all(F_ATT), 0);
	attempt();
	zassert_true(rig_pop(&rig, &m));
	zassert_equal(m.link, ALL);
	radiant_ble_ecomp_not_sent(&rig.e, &m);
	zassert_true(rig.e.racp_active);
}

/* ── The Query command ──────────────────────────────────────────────────── */

/* A page 70 record request in a BLE Query is answered page by page at once:
 * one the queue has no room for is refused whole, not cut short. */
ZTEST(strength_history, test_query_too_long_is_refused)
{
	static const uint8_t all[] = { RADIANT_ACT_OP_QUERY, 0, 0, 1,
				       RADIANT_ACT_RACP_OP_ALL, 1, F_ATT,
				       RADIANT_ACT_REQ_RECORDS };
	static const uint8_t last[] = { RADIANT_ACT_OP_QUERY, 0, 0, 1,
					RADIANT_ACT_RACP_OP_LAST, 1, F_ATT,
					RADIANT_ACT_REQ_RECORDS };
	struct radiant_ble_ecomp_msg m;
	int pages = 0;

	start(8, 8);
	zassert_equal(rig_write(&rig, 0, CP, all, sizeof(all)), 0);
	zassert_equal(rig.e.dropped, 0);
	zassert_true(rig_pop_chr(&rig, CP, &m));
	/* page 34, end of transfer: Report, Procedure Not Completed, 0 */
	zassert_equal(m.data[3], 34);
	zassert_equal(m.data[6], RADIANT_ACT_EV_RECORD_END);
	zassert_mem_equal(&m.data[7], ((uint8_t[]){ 1, NOT_COMPLETED, 0, 0 }), 4);
	rig_drain(&rig);
	zassert_equal(rig_write(&rig, 0, CP, last, sizeof(last)), 0);
	while (rig_pop_chr(&rig, CP, &m)) {
		pages++;
	}
	zassert_equal(pages, 1 + rig.st.ndetail + 1);
	zassert_equal(rig.e.dropped, 0);
}

ZTEST_SUITE(strength_history, NULL, NULL, NULL, NULL, NULL);
