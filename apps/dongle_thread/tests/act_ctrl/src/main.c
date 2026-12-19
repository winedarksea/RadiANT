/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The dongle's Equipment Component control, kernel-free half: the kinds'
 * adapters (pages to bus values and state JSON, command words to bodies),
 * the coordinator's outcome rule and member missing, the brake-light
 * relay's four rules, and the MQTT topics and payloads.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_aero.h>
#include <radiant/radiant_act_brake.h>
#include <radiant/radiant_act_dropper.h>
#include <radiant/radiant_act_fan.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_act_suspension.h>
#include <radiant/radiant_act_tire.h>
#include <radiant/radiant_bridge.h>

#include "act_coord.h"
#include "act_kind.h"
#include "act_relay.h"
#include "act_text.h"

#define S(x) (x), (sizeof(x) - 1u)

static const struct act_value *find_value(const struct act_value *v, uint8_t n, uint8_t id)
{
	for (uint8_t i = 0u; i < n; i++) {
		if (v[i].field_id == id) {
			return &v[i];
		}
	}
	return NULL;
}

/* ── Kinds ──────────────────────────────────────────────────────────────── */

ZTEST_SUITE(act_kind, NULL, NULL, NULL, NULL, NULL);

ZTEST(act_kind, test_table_by_device_type)
{
	static const uint8_t types[] = { 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x73, 0x74 };

	zassert_equal(act_kind_count, ARRAY_SIZE(types));
	for (size_t i = 0u; i < ARRAY_SIZE(types); i++) {
		const struct act_kind *k = act_kind_for_device_type(types[i]);

		zassert_not_null(k, "0x%02x", types[i]);
		zassert_equal(radiant_act_device_type(k->kind), types[i], "%s", k->name);
		zassert_not_null(k->state_json);
		zassert_not_null(k->values);
		zassert_true(k->period == 4096u || k->period == 8192u ||
			     k->period == RADIANT_ACT_PERIOD_STANDBY);
	}
	zassert_is_null(act_kind_for_device_type(0x78));
	zassert_equal_ptr(act_kind_by_name(S("tire")), &act_kind_tire);
	zassert_equal_ptr(act_kind_by_name(S("gear_changer")), &act_kind_shifting);
	zassert_is_null(act_kind_by_name(S("gear")));
	/* only the brake feeds the relay */
	for (size_t i = 0u; i < act_kind_count; i++) {
		zassert_equal(act_kind_table[i]->applied != NULL,
			      act_kind_table[i] == &act_kind_brake);
	}
}

ZTEST(act_kind, test_fan_page1)
{
	struct radiant_act_fan_page1 p = {
		.mode = 0, .requested = 60, .speed = 42, .basis = 1, .changing = true,
		.request_present = true, .oscillating = true, .last_state = 2,
	};
	uint8_t page[8];
	struct act_value v[ACT_VALUES_MAX];
	char json[256];
	uint8_t n;
	int len;

	radiant_act_fan_page1_encode(&p, page);
	n = act_kind_fan.values(page, v, ACT_VALUES_MAX);
	zassert_not_null(find_value(v, n, ACT_FIELD_MAIN));
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 42);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->field_type, RADIANT_FIELD_PERCENTAGE);
	zassert_equal(find_value(v, n, ACT_FIELD_REQUESTED)->raw, 60);
	zassert_equal(find_value(v, n, ACT_FIELD_MOVING)->raw, 1);
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0)->raw, 1, "oscillating");
	len = act_kind_fan.state_json(page, json, sizeof(json));
	zassert_true(len > 0);
	zassert_not_null(strstr(json, "\"speed\":42"), "%s", json);
	zassert_not_null(strstr(json, "\"basis\":\"estimated\""), "%s", json);
	zassert_not_equal(json[len - 1], ',', "no trailing comma: %s", json);
	/* another page shows nothing */
	page[0] = 48;
	zassert_equal(act_kind_fan.values(page, v, ACT_VALUES_MAX), 0);
	zassert_equal(act_kind_fan.state_json(page, json, sizeof(json)), 0);
	/* a short buffer */
	page[0] = 1;
	zassert_equal(act_kind_fan.state_json(page, json, 10), -1);
}

ZTEST(act_kind, test_brake_applied_and_values)
{
	struct radiant_act_brake_p1 p = {
		.demand = 1, .engagement = 3, .count = 7, .effort = 55, .abs = 1,
	};
	uint8_t page[8];
	struct act_value v[ACT_VALUES_MAX];
	uint8_t n;

	radiant_act_brake_p1_encode(&p, page);
	zassert_equal(act_kind_brake.applied(page), 1, "demand when engagement n/s");
	p.engagement = 0;
	radiant_act_brake_p1_encode(&p, page);
	zassert_equal(act_kind_brake.applied(page), 0, "engagement wins when reported");
	p.engagement = 2;
	p.demand = 2;
	radiant_act_brake_p1_encode(&p, page);
	zassert_equal(act_kind_brake.applied(page), -1, "neither available");
	n = act_kind_brake.values(page, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN), "no applied value posted");
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0 + 2u)->raw, 55, "effort");
	page[0] = 2;
	zassert_equal(act_kind_brake.applied(page), -1);
}

ZTEST(act_kind, test_tire_pressure_in_pa)
{
	struct radiant_act_tire_p1 p = {
		.pressure = 2150, .target = 2200, .validity = 0, .target_set = true,
	};
	uint8_t page[8];
	struct act_value v[ACT_VALUES_MAX];
	uint8_t n;

	radiant_act_tire_p1_encode(&p, page);
	n = act_kind_tire.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->field_type, RADIANT_FIELD_PRESSURE);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->exp, 2, "hPa");
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 2150);
	zassert_equal(find_value(v, n, ACT_FIELD_REQUESTED)->raw, 2200);
	p.validity = 2; /* stale: not repeated as fresh */
	radiant_act_tire_p1_encode(&p, page);
	n = act_kind_tire.values(page, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN));
}

ZTEST(act_kind, test_other_page1s)
{
	struct radiant_act_dropper_page1 d = { .position = 80, .requested = 0xFF, .locked = true };
	struct radiant_act_susp_page1 s = { .setting = 3, .changing = true };
	struct radiant_act_aero_page1 a = { .position = 25, .lock = RADIANT_ACT_AERO_LOCK_VERIFIED };
	uint8_t strength[8] = { 1, 0x32, 0x05, 0x02, 9, 0x61, 12, 0xFF };
	uint8_t page[8];
	struct act_value v[ACT_VALUES_MAX];
	char json[256];
	uint8_t n;

	radiant_act_dropper_page1_encode(&d, page);
	n = act_kind_dropper.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 80);
	zassert_equal(find_value(v, n, ACT_FIELD_LOCKED)->raw, 1);

	radiant_act_susp_page1_encode(&s, page);
	n = act_kind_suspension.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 3);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->field_type, RADIANT_FIELD_ENUM_GENERIC);

	radiant_act_aero_page1_encode(&a, page);
	n = act_kind_aero.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 25);
	zassert_equal(find_value(v, n, ACT_FIELD_LOCKED)->raw, 1);

	/* strength page 1: phase 3 concentric, set in progress, 9 reps, VL 12 */
	n = act_kind_strength.values(strength, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 9);
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0)->raw, 3);
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0 + 1u)->raw, 1);
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0 + 2u)->raw, 12);
	zassert_true(act_kind_strength.state_json(strength, json, sizeof(json)) > 0);
	zassert_not_null(strstr(json, "\"phase\":\"concentric\""), "%s", json);
	zassert_not_null(strstr(json, "\"set_id_lo\":2"), "%s", json);
}

static void cmd_ok(const struct act_kind *k, const char *text, const uint8_t *want, size_t n)
{
	uint8_t body[RADIANT_ACT_BODY_MAX];
	int len = act_kind_command(k, text, strlen(text), 0x00, 7, body);

	zassert_equal(len, (int)n, "\"%s\": %d", text, len);
	zassert_mem_equal(body, want, n, "\"%s\"", text);
}

static void cmd_bad(const struct act_kind *k, const char *text)
{
	uint8_t body[RADIANT_ACT_BODY_MAX];

	zassert_true(act_kind_command(k, text, strlen(text), 0x00, 7, body) < 0, "\"%s\"", text);
}

/* The gear changer: page 1 and 2 values, its words. */
ZTEST(act_kind, test_gear_changer)
{
	struct radiant_act_shifting_p1 p = {
		.gear = 7, .requested_gear = 9, .request_present = true, .gear_count = 12,
		.moving = true, .basis = 1, .last_procedure = RADIANT_ACT_EXECUTING,
	};
	struct radiant_act_shifting_p2 p2 = { .trim = -2, .refused_harder = 3 };
	uint8_t page[8];
	struct act_value v[ACT_VALUES_MAX];
	char json[256];
	uint8_t n;

	radiant_act_shifting_p1_encode(&p, page);
	n = act_kind_shifting.values(page, v, ACT_VALUES_MAX);
	zassert_equal(find_value(v, n, ACT_FIELD_MAIN)->raw, 7);
	zassert_equal(find_value(v, n, ACT_FIELD_REQUESTED)->raw, 9);
	zassert_equal(find_value(v, n, ACT_FIELD_MOVING)->raw, 1);
	zassert_equal(find_value(v, n, ACT_FIELD_KIND_0)->raw, 12, "gear count");
	zassert_true(act_kind_shifting.state_json(page, json, sizeof(json)) > 0);
	zassert_not_null(strstr(json, "\"gear\":7,\"requested\":9,\"gear_count\":12"), "%s",
			 json);
	/* a lost position (0xFE) is no gear */
	p.gear = 0xFE;
	radiant_act_shifting_p1_encode(&p, page);
	n = act_kind_shifting.values(page, v, ACT_VALUES_MAX);
	zassert_is_null(find_value(v, n, ACT_FIELD_MAIN));
	radiant_act_shifting_p2_encode(&p2, page);
	zassert_true(act_kind_shifting.state_json(page, json, sizeof(json)) > 0);
	zassert_not_null(strstr(json, "\"trim\":-2"), "%s", json);
	zassert_not_null(strstr(json, "\"refused_harder\":3"), "%s", json);

	cmd_ok(&act_kind_shifting, "shift 2", (const uint8_t[]){ 0x10, 7, 2, 0x00 }, 4);
	cmd_ok(&act_kind_shifting, "shift -1", (const uint8_t[]){ 0x10, 7, 0xFF, 0x00 }, 4);
	cmd_ok(&act_kind_shifting, "gear 5", (const uint8_t[]){ 0x11, 5, 0x00 }, 3);
	cmd_ok(&act_kind_shifting, "front_toggle", (const uint8_t[]){ 0x12, 7, 0x00 }, 3);
	cmd_ok(&act_kind_shifting, "recover", (const uint8_t[]){ 0x13, 0x00 }, 2);
	cmd_ok(&act_kind_shifting, "trim -3", (const uint8_t[]){ 0x14, 7, 0xFD, 0x00 }, 4);
	cmd_bad(&act_kind_shifting, "shift 0");
	cmd_bad(&act_kind_shifting, "gear 0");
	cmd_bad(&act_kind_shifting, "shift 200");
	cmd_bad(&act_kind_shifting, "recover now");
}

ZTEST(act_kind, test_common_words)
{
	cmd_ok(NULL, "stop", (const uint8_t[]){ 0x05, 0x00 }, 2);
	cmd_ok(NULL, "mode 1\r\n", (const uint8_t[]){ 0x07, 1, 0x00 }, 3);
	cmd_ok(NULL, "preset 2", (const uint8_t[]){ 0x09, 2, 0x00 }, 3);
	cmd_ok(NULL, "move 100", (const uint8_t[]){ 0x28, 100, 0x00 }, 3);
	cmd_ok(NULL, "position 17", (const uint8_t[]){ 0x29, 17, 0x00 }, 3);
	cmd_ok(NULL, "step -2", (const uint8_t[]){ 0x2A, 7, 0xFE, 0x00 }, 4);
	cmd_ok(NULL, "toggle", (const uint8_t[]){ 0x2B, 7, 0x00 }, 3);
	cmd_ok(NULL, "unlock", (const uint8_t[]){ 0x0C }, 1);
	cmd_ok(NULL, "raw 2201ff", (const uint8_t[]){ 0x22, 0x01, 0xFF }, 3);
	cmd_bad(NULL, "");
	cmd_bad(NULL, "move 101");
	cmd_bad(NULL, "move");
	cmd_bad(NULL, "move 5 6");
	cmd_bad(NULL, "step 0");
	cmd_bad(NULL, "raw 2");
	cmd_bad(NULL, "raw 00112233445566778");
	cmd_bad(NULL, "stop now");
	cmd_bad(NULL, "speed 40");   /* the fan's word, no kind given */
}

ZTEST(act_kind, test_kind_words)
{
	cmd_ok(&act_kind_fan, "speed 40", (const uint8_t[]){ 0x28, 40, 0x00 }, 3);
	cmd_ok(&act_kind_fan, "oscillation on", (const uint8_t[]){ 0x10, 1, 0x00 }, 3);
	cmd_ok(&act_kind_fan, "stop", (const uint8_t[]){ 0x05, 0x00 }, 2);
	cmd_bad(&act_kind_fan, "oscillation maybe");
	cmd_ok(&act_kind_brake, "abs 2", (const uint8_t[]){ 0x10, 2, 0x00 }, 3);
	cmd_ok(&act_kind_tire, "pressure 2200", (const uint8_t[]){ 0x10, 0x98, 0x08, 0x00 }, 4);
	cmd_bad(&act_kind_tire, "pressure 70000");
	cmd_ok(&act_kind_strength, "start_set 10", (const uint8_t[]){ 0x10, 10 }, 2);
	cmd_ok(&act_kind_strength, "start_set", (const uint8_t[]){ 0x10, 0 }, 2);
	cmd_ok(&act_kind_strength, "end_set", (const uint8_t[]){ 0x11 }, 1);
	cmd_ok(&act_kind_strength, "exercise 1 258",
	       (const uint8_t[]){ 0x12, 1, 0, 2, 1 }, 5);
	cmd_ok(&act_kind_strength, "tare", (const uint8_t[]){ 0x15 }, 1);
	cmd_bad(&act_kind_strength, "start_set 253");
	cmd_ok(&act_kind_suspension, "setting 2", (const uint8_t[]){ 0x29, 2, 0x00 }, 3);
	cmd_ok(&act_kind_dropper, "drop", (const uint8_t[]){ 0x29, 0, 0x00 }, 3);
	cmd_ok(&act_kind_dropper, "extend", (const uint8_t[]){ 0x29, 1, 0x00 }, 3);
	{
		uint8_t want[5];
		size_t n = radiant_act_dropper_release_body(RADIANT_ACT_DROPPER_REL_TIMED, 30,
							    0x00, want);

		cmd_ok(&act_kind_dropper, "release timed 30", want, n);
		n = radiant_act_dropper_release_body(RADIANT_ACT_DROPPER_REL_TARGETED, 0xFF40u,
						     0x00, want);
		cmd_ok(&act_kind_dropper, "release targeted 64", want, n);
	}
	cmd_bad(&act_kind_dropper, "release sideways");
	/* aero has no word of its own: the common ones */
	cmd_ok(&act_kind_aero, "move 30", (const uint8_t[]){ 0x28, 30, 0x00 }, 3);
	cmd_bad(&act_kind_aero, "speed 30");
}

ZTEST(act_kind, test_records)
{
	struct radiant_act_record r = { .quantity = 1, .value = 1234, .validity = 0 };
	struct act_value v;

	zassert_true(act_record_value(&r, &v));
	zassert_equal(v.field_id, ACT_FIELD_RECORD_0 + 1u);
	zassert_equal(v.field_type, RADIANT_FIELD_SPEED);
	zassert_equal(v.exp, -2);
	zassert_equal(v.raw, 1234);
	r.quantity = 7;
	r.value = (uint16_t)(int16_t)-500; /* -5.00 degC */
	zassert_true(act_record_value(&r, &v));
	zassert_equal(v.raw, 27315 - 500, "in K, 0.01");
	r.quantity = 13;
	r.value = 3000; /* 300.0 degC */
	zassert_true(act_record_value(&r, &v));
	zassert_equal(v.raw, 30000 + 27315);
	r.validity = 2; /* stale */
	zassert_false(act_record_value(&r, &v));
	r.validity = 1;
	r.quantity = 3; /* lean angle: no decimal unit */
	zassert_false(act_record_value(&r, &v));
	r.quantity = 16; /* past 15: MQTT only */
	zassert_false(act_record_value(&r, &v));
}

/* ── Coordinator ────────────────────────────────────────────────────────── */

static struct {
	int sends;
	uint64_t uuid[8];
	uint32_t tag[8];
	uint8_t body0[8];
	uint64_t missing;     /* this member is not there */
	int outcomes;
	bool final;
	uint8_t state;
	uint8_t reason;
} co;

static int co_send(void *user, uint64_t uuid, const uint8_t *body, size_t len, uint32_t tag)
{
	(void)user;
	(void)len;
	if (uuid == co.missing) {
		return -ENOTCONN;
	}
	co.uuid[co.sends] = uuid;
	co.tag[co.sends] = tag;
	co.body0[co.sends] = body[0];
	co.sends++;
	return 0;
}

static void co_outcome(void *user, uint8_t group, const struct act_coord_group *g, bool final)
{
	(void)user;
	(void)group;
	co.outcomes++;
	co.final = final;
	co.state = g->state;
	co.reason = g->reason;
}

static struct act_coord coord;
static const uint64_t U[3] = { 0x1111u, 0x2222u, 0x3333u };

static void co_before(void *f)
{
	static const struct act_coord_io io = { .send = co_send, .outcome = co_outcome };

	(void)f;
	memset(&co, 0, sizeof(co));
	act_coord_init(&coord, &io);
	zassert_ok(act_coord_set_members(&coord, 0, U, 3));
}

ZTEST_SUITE(act_coord, NULL, NULL, co_before, NULL, NULL);

ZTEST(act_coord, test_aggregate_rule)
{
	uint8_t st;
	uint8_t rs;

	/* a pending member keeps the group pending (2.11: "rear waiting for speed") */
	act_coord_aggregate((const uint8_t[]){ 3, 1 }, (const uint8_t[]){ 0, 19 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_PENDING);
	zassert_equal(rs, RADIANT_ACT_R_WAIT_WHEEL_SPEED);
	act_coord_aggregate((const uint8_t[]){ 2, 0 }, (const uint8_t[]){ 0, 0 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_ACCEPTED, "the least advanced");
	act_coord_aggregate((const uint8_t[]){ 3, 3 }, (const uint8_t[]){ 0, 2 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_COMPLETED);
	act_coord_aggregate((const uint8_t[]){ 3, 9 }, (const uint8_t[]){ 0, 9 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_PARTIAL);
	act_coord_aggregate((const uint8_t[]){ 7, 7 }, (const uint8_t[]){ 26, 26 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_BLOCKED, "the shared state");
	zassert_equal(rs, RADIANT_ACT_R_LOCKED, "and the shared reason");
	act_coord_aggregate((const uint8_t[]){ 7, 7 }, (const uint8_t[]){ 26, 5 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_BLOCKED);
	zassert_equal(rs, RADIANT_ACT_R_NONE);
	act_coord_aggregate((const uint8_t[]){ 7, 8 }, (const uint8_t[]){ 0, 0 }, 2, &st, &rs);
	zassert_equal(st, RADIANT_ACT_FAILED, "terminal states that differ");
}

ZTEST(act_coord, test_members_validated)
{
	const uint64_t dup[2] = { 5, 5 };
	const uint64_t zero[1] = { 0 };

	zassert_equal(act_coord_set_members(&coord, 0, dup, 2), -EINVAL);
	zassert_equal(act_coord_set_members(&coord, 0, zero, 1), -EINVAL);
	zassert_equal(act_coord_set_members(&coord, ACT_COORD_GROUPS, U, 1), -EINVAL);
	zassert_equal(act_coord_member_index(&coord, 0, 0x2222u), 1);
	zassert_equal(act_coord_member_index(&coord, 0, 0x9999u), -1);
	zassert_equal(act_coord_apply(&coord, 0, 0), -ENOENT, "undefined preset");
}

ZTEST(act_coord, test_preset_partial_and_member_missing)
{
	const uint8_t firm[3] = { 0x29, 2, 0x10 };
	const uint8_t up[3] = { 0x29, 1, 0x10 };
	char json[512];

	zassert_ok(act_coord_set_preset(&coord, 0, 1, 0, firm, 3));
	zassert_ok(act_coord_set_preset(&coord, 0, 1, 2, up, 3));
	co.missing = 0x3333u;
	zassert_ok(act_coord_apply(&coord, 0, 1));
	zassert_equal(co.sends, 1, "member 1 has no part, member 2 is not there");
	zassert_equal(coord.g[0].m[2].reason, RADIANT_ACT_R_MEMBER_MISSING);
	zassert_false(co.final);
	zassert_equal(act_coord_apply(&coord, 0, 1), -EBUSY);
	zassert_true(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_EXECUTING, 0));
	zassert_equal(co.state, RADIANT_ACT_EXECUTING);
	zassert_true(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_COMPLETED, 0));
	zassert_true(co.final);
	zassert_equal(co.state, RADIANT_ACT_PARTIAL, "completed over a missing member is partial");
	zassert_true(act_coord_outcome_json(0, &coord.g[0], true, json, sizeof(json)) > 0);
	zassert_not_null(strstr(json, "\"state\":\"partially_completed\""), "%s", json);
	zassert_not_null(strstr(json, "\"reason\":\"member_missing\""), "%s", json);
	zassert_not_null(strstr(json, "\"op\":\"preset 1\""), "%s", json);
	zassert_is_null(strstr(json, "0000000000002222"), "member 1 took no part: %s", json);
	/* a late answer of the finished operation is ignored */
	zassert_false(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_FAILED, 7));
}

ZTEST(act_coord, test_no_answer_is_member_missing)
{
	const uint8_t stop[2] = { 0x05, 0x00 };

	zassert_ok(act_coord_do(&coord, 0, stop, 2));
	zassert_equal(co.sends, 3);
	for (int i = 0; i < 3; i++) {
		zassert_equal(co.body0[i], 0x05);
	}
	zassert_true(act_coord_member_result(&coord, co.tag[0], RADIANT_ACT_COMPLETED, 3));
	zassert_true(act_coord_member_result(&coord, co.tag[1], RADIANT_ACT_COMPLETED, 0));
	zassert_false(co.final);
	zassert_true(act_coord_member_result(&coord, co.tag[2], RADIANT_ACT_STATE_NONE,
					     RADIANT_ACT_R_TIMEOUT));
	zassert_true(co.final);
	zassert_equal(co.state, RADIANT_ACT_PARTIAL, "never completed over a silent member");
	zassert_equal(coord.g[0].m[2].state, RADIANT_ACT_FAILED);
	zassert_equal(coord.g[0].m[2].reason, RADIANT_ACT_R_MEMBER_MISSING);
}

ZTEST(act_coord, test_all_missing_fails)
{
	const uint8_t stop[2] = { 0x05, 0x00 };
	const uint64_t one[1] = { 0x4444u };

	zassert_ok(act_coord_set_members(&coord, 1, one, 1));
	co.missing = 0x4444u;
	zassert_ok(act_coord_do(&coord, 1, stop, 2));
	zassert_true(co.final);
	zassert_equal(co.state, RADIANT_ACT_FAILED);
	zassert_equal(co.reason, RADIANT_ACT_R_MEMBER_MISSING);
	zassert_false(coord.g[1].running);
}

/* ── Relay ──────────────────────────────────────────────────────────────── */

ZTEST_SUITE(act_relay, NULL, NULL, NULL, NULL, NULL);

ZTEST(act_relay, test_any_brake_lights_and_refresh)
{
	struct act_relay r;
	int64_t t = 1000;

	act_relay_init(&r);
	act_relay_brake(&r, 1, t, 0, 0);
	act_relay_brake(&r, 2, t, 0, 0);
	zassert_equal(act_relay_tick(&r, t), ACT_RELAY_NONE, "nothing applied");
	act_relay_brake(&r, 1, t, 1, 0);
	zassert_equal(act_relay_tick(&r, t), ACT_RELAY_FORCE, "rule 2: any brake");
	zassert_equal(act_relay_tick(&r, t + 100), ACT_RELAY_NONE);
	/* the rear applied too, the front released: still lit */
	act_relay_brake(&r, 2, t + 100, 1, 0);
	act_relay_brake(&r, 1, t + 150, 0, 0);
	zassert_equal(act_relay_tick(&r, t + 200), ACT_RELAY_NONE, "one released, one applied");
	/* rule 3: again before 1 s while applied (the brake keeps reporting) */
	for (int64_t s = t + 200; s <= t + 2000; s += 100) {
		act_relay_brake(&r, 2, s, 1, 0);
		if (act_relay_tick(&r, s) == ACT_RELAY_FORCE) {
			zassert_true(s - r.last_force < 1000);
		}
	}
	zassert_true(r.forces >= 3, "refreshed (%u)", r.forces);
	zassert_true(t + 2000 - r.last_force < 1000);
}

ZTEST(act_relay, test_release_cancels_three_times)
{
	struct act_relay r;
	int64_t t = 0;
	int cancels = 0;

	act_relay_init(&r);
	act_relay_brake(&r, 1, t, 1, 0);
	zassert_equal(act_relay_tick(&r, t), ACT_RELAY_FORCE);
	act_relay_brake(&r, 1, t + 100, 0, 0);
	for (int64_t s = t + 100; s < t + 3000; s += 50) {
		if (act_relay_tick(&r, s) == ACT_RELAY_CANCEL) {
			cancels++;
		}
	}
	zassert_equal(cancels, 3, "rule 4: cancel three times");
	zassert_false(act_relay_busy(&r));
}

ZTEST(act_relay, test_silence_clears)
{
	struct act_relay r;
	int64_t t = 0;
	int cancels = 0;
	bool forced_late = false;

	act_relay_init(&r);
	/* declared refresh 100 ms: silent for 300 ms clears it */
	act_relay_brake(&r, 1, t, 1, 100);
	zassert_equal(act_relay_tick(&r, t), ACT_RELAY_FORCE);
	for (int64_t s = 50; s < 2000; s += 50) {
		enum act_relay_action a = act_relay_tick(&r, s);

		if (a == ACT_RELAY_CANCEL) {
			cancels++;
			zassert_true(s >= 300, "not before 3 intervals (%d)", (int)s);
		}
		if (a == ACT_RELAY_FORCE) {
			forced_late = true;
		}
	}
	zassert_equal(cancels, 3);
	zassert_false(forced_late, "a silent brake is not refreshed");
	zassert_false(act_relay_applied(&r, 2000));
}

ZTEST(act_relay, test_reapplied_during_cancels)
{
	struct act_relay r;

	act_relay_init(&r);
	act_relay_brake(&r, 1, 0, 1, 0);
	zassert_equal(act_relay_tick(&r, 0), ACT_RELAY_FORCE);
	act_relay_brake(&r, 1, 100, 0, 0);
	zassert_equal(act_relay_tick(&r, 100), ACT_RELAY_CANCEL);
	act_relay_brake(&r, 1, 150, 1, 0);
	zassert_equal(act_relay_tick(&r, 150), ACT_RELAY_FORCE, "applied again: force at once");
	zassert_equal(r.cancels_left, 0, "the cancels stop");
	act_relay_forget(&r, 1);
	zassert_false(act_relay_applied(&r, 160), "an unpaired brake no longer counts");
}

/* ── MQTT text ──────────────────────────────────────────────────────────── */

ZTEST_SUITE(act_text, NULL, NULL, NULL, NULL, NULL);

ZTEST(act_text, test_topics)
{
	uint64_t uuid;
	uint8_t g;

	zassert_ok(act_text_topic_component(S("radiant/br0/0123456789abcdef/ecomp/set"), "br0",
					    &uuid));
	zassert_equal(uuid, 0x0123456789abcdefull);
	zassert_equal(act_text_topic_component(S("radiant/br0/0123456789abcdef/light/set"),
					       "br0", &uuid), -EINVAL);
	zassert_equal(act_text_topic_component(S("radiant/br1/0123456789abcdef/ecomp/set"),
					       "br0", &uuid), -EINVAL);
	zassert_equal(act_text_topic_component(S("radiant/br0/0123456789ABCDEF/ecomp/set"),
					       "br0", &uuid), -EINVAL);
	zassert_ok(act_text_topic_group(S("radiant/br0/ecomp/group/1/set"), "br0", &g));
	zassert_equal(g, 1);
	zassert_equal(act_text_topic_group(S("radiant/br0/ecomp/group/9/set"), "br0", &g),
		      -EINVAL, "past ACT_COORD_GROUPS");
	zassert_equal(act_text_topic_group(S("radiant/br0/ecomp/group/12/set"), "br0", &g),
		      -EINVAL);
}

ZTEST(act_text, test_component_payloads)
{
	struct act_text_req r;

	zassert_ok(act_text_component(S("pair"), &act_kind_fan, 0, &r));
	zassert_equal(r.op, ACT_TEXT_PAIR);
	zassert_equal(r.role, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_ok(act_text_component(S("pair coordinator\n"), NULL, 0, &r));
	zassert_equal(r.role, RADIANT_ACT_ROLE_COORDINATOR);
	zassert_equal(act_text_component(S("pair observer"), NULL, 0, &r), -EINVAL);
	zassert_ok(act_text_component(S("forget"), NULL, 0, &r));
	zassert_equal(r.op, ACT_TEXT_FORGET);
	zassert_ok(act_text_component(S("speed 30"), &act_kind_fan, 0, &r));
	zassert_equal(r.op, ACT_TEXT_COMMAND);
	zassert_equal(r.len, 3);
	zassert_equal(r.body[0], RADIANT_ACT_OP_MOVE_TO);
	zassert_equal(r.body[2], ACT_REASON_OPERATOR);
	zassert_equal(act_text_component(S("speed 30"), &act_kind_tire, 0, &r), -EINVAL);
}

static const struct act_kind *kind_of(void *user, uint64_t uuid)
{
	(void)user;
	return uuid == 0x0000000000000001ull ? &act_kind_suspension
	       : uuid == 0x0000000000000002ull ? &act_kind_dropper
					      : NULL;
}

ZTEST(act_text, test_group_payloads)
{
	struct act_text_req r;
	struct act_coord_group g;
	static const char preset[] = "preset 2 0000000000000001=setting 3; "
				     "0000000000000002=extend";

	zassert_ok(act_text_group(S("members 0000000000000001 0000000000000002"), NULL, kind_of,
				  NULL, 0, &r));
	zassert_equal(r.op, ACT_TEXT_MEMBERS);
	zassert_equal(r.n, 2);
	zassert_equal(r.uuids[1], 2u);
	zassert_equal(act_text_group(S("members 01"), NULL, kind_of, NULL, 0, &r), -EINVAL);

	memset(&g, 0, sizeof(g));
	g.used = true;
	g.n = 2;
	g.m[0].uuid = 1;
	g.m[1].uuid = 2;
	zassert_ok(act_text_group(preset, sizeof(preset) - 1u, &g, kind_of, NULL, 0, &r));
	zassert_equal(r.op, ACT_TEXT_PRESET);
	zassert_equal(r.preset, 2);
	zassert_equal(r.bodies[0].len, 3);
	zassert_equal(r.bodies[0].body[0], RADIANT_ACT_OP_SET_POSITION);
	zassert_equal(r.bodies[0].body[1], 3);
	zassert_equal(r.bodies[0].body[2], ACT_REASON_PRESET, "a preset's command reason");
	zassert_equal(r.bodies[1].body[1], 1, "extended");
	zassert_equal(act_text_group(S("preset 2 0000000000000009=stop"), &g, kind_of, NULL, 0,
				     &r), -EINVAL, "not a member");
	zassert_equal(act_text_group(S("preset 2 0000000000000001=extend"), &g, kind_of, NULL,
				     0, &r), -EINVAL, "the dropper's word on a suspension");

	zassert_ok(act_text_group(S("apply 3"), &g, kind_of, NULL, 0, &r));
	zassert_equal(r.preset, 3);
	zassert_ok(act_text_group(S("do setting 1"), &g, kind_of, NULL, 0, &r));
	zassert_equal(r.op, ACT_TEXT_DO);
	zassert_equal(r.bodies[0].len, 3, "the suspension takes it");
	zassert_equal(r.bodies[1].len, 0, "the dropper has no part");
	zassert_ok(act_text_group(S("do lock"), &g, kind_of, NULL, 0, &r));
	zassert_equal(r.n, 2);
	zassert_equal(act_text_group(S("do fly"), &g, kind_of, NULL, 0, &r), -EINVAL);
}

ZTEST(act_text, test_result_json)
{
	char out[160];

	zassert_true(act_text_result_json(4, 0x28, RADIANT_ACT_COMPLETED, 0, NULL, out,
					  sizeof(out)) > 0);
	zassert_equal(strcmp(out, "{\"id\":4,\"cmd\":\"move\",\"state\":\"completed\","
			     "\"basis\":\"measured\",\"final\":true}"), 0, "%s", out);
	zassert_true(act_text_result_json(5, 0x28, RADIANT_ACT_FAILED, RADIANT_ACT_R_RESTART,
					  NULL, out, sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"reason\":\"restart\""), "%s", out);
	zassert_true(act_text_result_json(6, 0x10, RADIANT_ACT_STATE_NONE, 8, NULL, out,
					  sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"state\":\"no_answer\""), "%s", out);
	zassert_not_null(strstr(out, "\"cmd\":\"op_10\""), "%s", out);
	zassert_true(act_text_result_json(7, 0x05, 0, 0, "not_paired", out, sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"state\":\"refused\",\"reason\":\"not_paired\""), "%s",
			 out);
	zassert_equal(act_text_result_json(7, 0x05, 3, 0, NULL, out, 20), -1);
}

ZTEST(act_text, test_view_json_records_age)
{
	struct act_view v;
	struct radiant_act_fan_page1 p = { .speed = 30, .last_state = 3 };
	struct radiant_act_p48 d = { .kind = 8, .session_id = 0xABCD, .config_rev = 2 };
	struct radiant_act_record rec = { .quantity = 7, .value = 2150, .validity = 0,
					  .age_ms = 400 };
	uint8_t page[8];
	char out[512];

	act_view_init(&v, &act_kind_fan);
	radiant_act_fan_page1_encode(&p, page);
	act_view_hear(&v, 1000, page);
	radiant_act_p48_encode(&d, page);
	act_view_hear(&v, 1000, page);
	radiant_act_record_encode(2, &rec, page);
	act_view_hear(&v, 1000, page);
	zassert_true(v.changed);
	zassert_true(act_view_json(&v, 1500, "ready", RADIANT_ACT_ROLE_HEAD_UNIT, out,
				   sizeof(out)) > 0);
	zassert_false(v.changed);
	zassert_not_null(strstr(out, "\"kind\":\"fan\""), "%s", out);
	zassert_not_null(strstr(out, "\"speed\":30"), "%s", out);
	zassert_not_null(strstr(out, "\"session\":43981"), "%s", out);
	zassert_not_null(strstr(out, "\"q\":7,\"value\":2150,\"validity\":\"valid\""), "%s", out);
	zassert_not_null(strstr(out, "\"age_ms\":900"), "carried age plus time since: %s", out);
	/* not heard again for 10 s: stale */
	zassert_true(act_view_json(&v, 12000, "ready", RADIANT_ACT_ROLE_NONE, out,
				   sizeof(out)) > 0);
	zassert_not_null(strstr(out, "\"validity\":\"stale\""), "%s", out);
	zassert_is_null(strstr(out, "\"role\""), "%s", out);
}
