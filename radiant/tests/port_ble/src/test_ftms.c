/* SPDX-License-Identifier: Apache-2.0 */
/* The Fitness Machine Service: the Control Point's answers and errors, the order
 * of what is sent, and what a lost client leaves behind. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ctrl_arbiter.h>

#include "ble_ftms.h"
#include "peer.h"

struct peer_machine peer_machine;
#define M peer_machine

static int set_target(struct radiant_ble_ftms_target *t, uint32_t epoch, void *ctx)
{
	ARG_UNUSED(epoch);
	ARG_UNUSED(ctx);
	M.targets++;
	M.last = *t;
	return M.answer;
}

static int workout(enum radiant_ble_ftms_workout w, uint32_t epoch, void *ctx)
{
	ARG_UNUSED(w);
	ARG_UNUSED(epoch);
	ARG_UNUSED(ctx);
	M.workouts++;
	return M.answer;
}

static int reset(bool motion_ok, uint32_t epoch, void *ctx)
{
	ARG_UNUSED(motion_ok);
	ARG_UNUSED(epoch);
	ARG_UNUSED(ctx);
	M.resets++;
	return M.answer;
}

static int encode(uint8_t *buf, size_t cap, void *ctx)
{
	ARG_UNUSED(ctx);
	zassert_equal(cap, BLE_ATT_NOTIFY_MAX);
	memset(buf, 0xDA, M.data_len);
	return M.data_len;
}

static void session(struct radiant_ble_ftms_session *s, void *ctx)
{
	ARG_UNUSED(ctx);
	s->run = M.run;
	s->epoch = M.epoch;
}

static uint32_t epoch(void *ctx)
{
	ARG_UNUSED(ctx);
	return M.epoch;
}

static void reset_done(void *ctx)
{
	ARG_UNUSED(ctx);
	M.reset_views++;
}

static const struct radiant_ble_ftms_machine machine = {
	.caps = {
		.features = 0x5086u,
		.targets = RADIANT_BLE_FTMS_TSF_RESISTANCE | RADIANT_BLE_FTMS_TSF_POWER,
		.resistance = {.min = 0, .max = 200, .step = 1, .valid = true},
		.power = {.min = 0, .max = 2000, .step = 1, .valid = true},
		.passive = true,
	},
	.machine_type = RADIANT_BLE_FTMS_TYPE_INDOOR_BIKE,
	.ops = {.set_target = set_target, .workout = workout, .reset = reset},
	.encode_data = encode,
	.session = session,
	.epoch = epoch,
	.reset_done = reset_done,
};

void peer_reset(void)
{
	memset(&M, 0, sizeof(M));
	M.data_len = 15u;
	radiant_ctrl_init(30000u, 0x0Fu);
	zassert_ok(radiant_ble_ftms_register(&machine));
	zassert_true(ble_att_init(&peer_server));
	ble_att_closed();
}

static uint8_t pkt[BLE_ATT_MTU];

static void subscribe(uint16_t h, uint8_t how)
{
	zassert_equal(peer_write(h, (const uint8_t[]){how, 0}, 2), 0u);
}

static void confirm(void)
{
	uint8_t none[BLE_ATT_MTU];

	zassert_equal(ble_att_request((const uint8_t[]){0x1E}, 1u, none), 0u);
}

/* One procedure through to its confirmation. Its result. */
static uint8_t procedure(const uint8_t *v, uint8_t len)
{
	zassert_equal(peer_write(H_CP, v, len), 0u);
	ble_ftms_poll(0u);
	zassert_equal(peer_next(pkt), 6u);
	zassert_mem_equal(pkt, ((uint8_t[]){0x1D, H_CP, 0, 0x80, v[0]}), 5);
	confirm();
	return pkt[5];
}
#define PROCEDURE(...) procedure((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

static void expect_status(const uint8_t *v, uint8_t len)
{
	zassert_equal(peer_next(pkt), 3u + len);
	zassert_mem_equal(pkt, ((uint8_t[]){0x1B, H_STATUS, 0}), 3);
	zassert_mem_equal(&pkt[3], v, len);
}

static void before(void *f)
{
	ARG_UNUSED(f);
	peer_reset();
}

ZTEST_SUITE(ble_ftms, NULL, NULL, before, NULL, NULL);

ZTEST(ble_ftms, test_reads)
{
	uint8_t v[BLE_ATT_VALUE_MAX];

	zassert_equal(ble_ftms_read(0x2ACCu, v), 8u);
	zassert_mem_equal(v, ((uint8_t[]){0x86, 0x50, 0, 0, 0x0C, 0, 0, 0}), 8);
	zassert_equal(ble_ftms_read(0x2AD6u, v), 6u);
	zassert_mem_equal(v, ((uint8_t[]){0, 0, 200, 0, 1, 0}), 6);
	zassert_equal(ble_ftms_read(0x2AD8u, v), 6u);
	zassert_mem_equal(v, ((uint8_t[]){0, 0, 0xD0, 7, 1, 0}), 6);
	zassert_equal(ble_ftms_read(0x2AD3u, v), 2u);
	zassert_equal(v[1], RADIANT_BLE_FTMS_TRAINING_IDLE);
}

ZTEST(ble_ftms, test_control_point_needs_indications)
{
	zassert_equal(peer_write(H_CP, (const uint8_t[]){0x00}, 1), 0xFD);
	zassert_equal(peer_write(H_CP, NULL, 0), 0x0D);
	ble_ftms_poll(0u);
	zassert_equal(peer_next(pkt), 0u);
}

ZTEST(ble_ftms, test_control_and_a_target)
{
	subscribe(H_CP_CFG, 2u);
	subscribe(H_STATUS_CFG, 1u);
	zassert_equal(PROCEDURE(0x05, 100, 0), 0x05, "a target without control");
	zassert_equal(M.targets, 0u);
	zassert_equal(PROCEDURE(0x00), 0x01);
	zassert_equal(radiant_ctrl_owner(), RADIANT_CTRL_BLE);
	zassert_equal(PROCEDURE(0x05, 100, 0), 0x01);
	zassert_equal(M.targets, 1u);
	zassert_equal(M.last.v.power_w, 100);
	expect_status((const uint8_t[]){0x08, 100, 0}, 3u);
	zassert_equal(PROCEDURE(0x05, 0xFF, 0x7F), 0x03, "outside the range");
	zassert_equal(PROCEDURE(0x05, 100), 0x03, "too short");
	zassert_equal(PROCEDURE(0x05, 1, 0, 3, 4, 5, 6, 7, 8, 9, 10), 0x03, "longer than kept");
	zassert_equal(PROCEDURE(0x7F), 0x02);
	M.answer = -EIO;
	zassert_equal(PROCEDURE(0x05, 100, 0), 0x04);
	zassert_equal(peer_next(pkt), 0u, "a status for a target that was not taken");
}

ZTEST(ble_ftms, test_one_procedure_at_a_time)
{
	static const uint8_t request[] = {0x00};

	subscribe(H_CP_CFG, 2u);
	zassert_equal(peer_write(H_CP, request, 1), 0u);
	zassert_equal(peer_write(H_CP, request, 1), 0xFE, "before it ran");
	ble_ftms_poll(0u);
	zassert_equal(peer_write(H_CP, request, 1), 0xFE, "before its answer went");
	zassert_equal(peer_next(pkt), 6u);
	zassert_equal(peer_write(H_CP, request, 1), 0xFE, "before the confirmation");
	zassert_equal(peer_next(pkt), 0u, "answered twice");
	confirm();
	zassert_equal(peer_write(H_CP, request, 1), 0u);
}

ZTEST(ble_ftms, test_reset)
{
	subscribe(H_CP_CFG, 2u);
	subscribe(H_STATUS_CFG, 1u);
	subscribe(H_TRAINING_CFG, 1u);
	radiant_ble_ftms_session_changed(RADIANT_BLE_FTMS_RUN_IDLE, RADIANT_BLE_FTMS_RUN_RUNNING);
	expect_status((const uint8_t[]){0x04}, 1u);
	zassert_equal(peer_next(pkt), 5u);
	zassert_mem_equal(pkt, ((uint8_t[]){0x1B, H_TRAINING, 0, 0, 0x0D}), 5);
	zassert_equal(PROCEDURE(0x00), 0x01);
	zassert_equal(PROCEDURE(0x01), 0x01);
	zassert_equal(M.resets, 1u);
	zassert_equal(M.reset_views, 1u);
	zassert_equal(radiant_ctrl_owner(), RADIANT_CTRL_NONE);
	expect_status((const uint8_t[]){0x01}, 1u);
	zassert_equal(peer_next(pkt), 5u);
	zassert_equal(pkt[4], RADIANT_BLE_FTMS_TRAINING_IDLE);
	zassert_equal(PROCEDURE(0x01), 0x05, "control outlived the Reset");
}

ZTEST(ble_ftms, test_order_answer_status_training_data)
{
	subscribe(H_CP_CFG, 2u);
	subscribe(H_STATUS_CFG, 1u);
	subscribe(H_TRAINING_CFG, 1u);
	subscribe(H_BIKE_CFG, 1u);
	radiant_ble_ftms_notify_data();
	radiant_ble_ftms_session_changed(RADIANT_BLE_FTMS_RUN_IDLE, RADIANT_BLE_FTMS_RUN_RUNNING);
	zassert_equal(peer_write(H_CP, (const uint8_t[]){0x00}, 1), 0u);
	ble_ftms_poll(0u);
	zassert_equal(peer_next(pkt), 6u);
	zassert_equal(pkt[0], 0x1D);
	/* What is not an indication does not wait for the confirmation. */
	expect_status((const uint8_t[]){0x04}, 1u);
	zassert_equal(peer_next(pkt), 5u);
	zassert_equal(pkt[1], H_TRAINING);
	zassert_equal(peer_next(pkt), 18u);
	zassert_equal(pkt[1], H_BIKE);
	zassert_equal(peer_next(pkt), 0u);
}

ZTEST(ble_ftms, test_statuses_that_wait)
{
	subscribe(H_STATUS_CFG, 1u);
	/* Of one kind only the latest, in its new place. */
	radiant_ble_ftms_notify_status((const uint8_t[]){0x08, 1, 0}, 3u);
	radiant_ble_ftms_notify_status((const uint8_t[]){0x02, 1}, 2u);
	radiant_ble_ftms_notify_status((const uint8_t[]){0x08, 2, 0}, 3u);
	expect_status((const uint8_t[]){0x02, 1}, 2u);
	expect_status((const uint8_t[]){0x08, 2, 0}, 3u);
	zassert_equal(peer_next(pkt), 0u);
	/* Of five kinds the last four. */
	for (uint8_t op = 1u; op <= 5u; op++) {
		radiant_ble_ftms_notify_status(&op, 1u);
	}
	for (uint8_t op = 2u; op <= 5u; op++) {
		expect_status(&op, 1u);
	}
	zassert_equal(peer_next(pkt), 0u);
	/* The longest there is, and one longer. */
	radiant_ble_ftms_notify_status((const uint8_t[]){0x12, 1, 2, 3, 4, 5, 6, 7}, 8u);
	zassert_equal(peer_next(pkt), 0u);
	radiant_ble_ftms_notify_status((const uint8_t[]){0x12, 1, 2, 3, 4, 5, 6}, 7u);
	expect_status((const uint8_t[]){0x12, 1, 2, 3, 4, 5, 6}, 7u);
}

ZTEST(ble_ftms, test_statuses_end_with_the_subscription)
{
	subscribe(H_STATUS_CFG, 1u);
	radiant_ble_ftms_notify_status((const uint8_t[]){0x04}, 1u);
	radiant_ble_ftms_notify_status((const uint8_t[]){0x02, 1}, 2u);
	subscribe(H_STATUS_CFG, 0u);
	zassert_equal(peer_next(pkt), 0u, "sent to a client that had unsubscribed");
	/* Nor when it subscribes again: they are old by then. */
	subscribe(H_STATUS_CFG, 1u);
	zassert_equal(peer_next(pkt), 0u);
	radiant_ble_ftms_notify_status((const uint8_t[]){0x08, 2, 0}, 3u);
	expect_status((const uint8_t[]){0x08, 2, 0}, 3u);
}

ZTEST(ble_ftms, test_nothing_unasked)
{
	radiant_ble_ftms_notify_data();
	radiant_ble_ftms_notify_status((const uint8_t[]){0x04}, 1u);
	radiant_ble_ftms_session_changed(RADIANT_BLE_FTMS_RUN_IDLE, RADIANT_BLE_FTMS_RUN_RUNNING);
	zassert_equal(peer_next(pkt), 0u);
	/* Nor what was due before it was asked for. */
	subscribe(H_BIKE_CFG, 1u);
	zassert_equal(peer_next(pkt), 0u);
	radiant_ble_ftms_notify_data();
	zassert_equal(peer_next(pkt), 18u);
}

ZTEST(ble_ftms, test_a_lost_client)
{
	subscribe(H_CP_CFG, 2u);
	subscribe(H_STATUS_CFG, 1u);
	zassert_equal(PROCEDURE(0x00), 0x01);
	zassert_equal(peer_write(H_CP, (const uint8_t[]){0x05, 100, 0}, 3), 0u);
	ble_att_closed();
	ble_ftms_poll(0u);
	zassert_equal(M.targets, 0u, "a request ran for a client that had gone");
	zassert_equal(radiant_ctrl_owner(), RADIANT_CTRL_NONE);
	/* The next client finds no answer meant for the last, and no control. */
	subscribe(H_CP_CFG, 2u);
	zassert_equal(peer_next(pkt), 0u);
	zassert_equal(PROCEDURE(0x05, 100, 0), 0x05);
	/* Gone while its indication was not confirmed: the next one can write. */
	zassert_equal(peer_write(H_CP, (const uint8_t[]){0x00}, 1), 0u);
	ble_ftms_poll(0u);
	zassert_equal(peer_next(pkt), 6u);
	ble_att_closed();
	subscribe(H_CP_CFG, 2u);
	zassert_equal(PROCEDURE(0x00), 0x01);
}

ZTEST(ble_ftms, test_a_lost_client_without_control_leaves_ant_in_charge)
{
	zassert_ok(radiant_ctrl_claim(RADIANT_CTRL_ANT, false, 0u));
	ble_att_closed();
	zassert_equal(radiant_ctrl_owner(), RADIANT_CTRL_ANT);
}

ZTEST(ble_ftms, test_a_stop_at_the_machine_cancels_a_waiting_target)
{
	subscribe(H_CP_CFG, 2u);
	zassert_equal(PROCEDURE(0x00), 0x01);
	zassert_equal(peer_write(H_CP, (const uint8_t[]){0x05, 100, 0}, 3), 0u);
	M.epoch++;
	ble_ftms_poll(0u);
	zassert_equal(peer_next(pkt), 6u);
	zassert_equal(pkt[5], 0x04);
	zassert_equal(M.targets, 0u);
}
