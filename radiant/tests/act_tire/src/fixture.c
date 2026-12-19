/* SPDX-License-Identifier: Apache-2.0 */
/* The act_tire fixture: see fixture.h. */
#include <string.h>

#include <zephyr/ztest.h>

#include "fixture.h"

struct tf tf;

static uint32_t tf_random(void *user, uint8_t bits)
{
	ARG_UNUSED(user);
	tf.rng = tf.rng * 1103515245u + 12345u;
	return bits >= 32u ? tf.rng : (tf.rng >> 3) & ((1u << bits) - 1u);
}

static void init(uint8_t device,
		 void (*tweak)(struct radiant_act_tire_config *tc), bool limits)
{
	static const struct radiant_act_io app = { .random = tf_random };
	struct radiant_act_io io;

	memset(&tf, 0, sizeof(tf));
	tf.now = 1000;
	tf.rng = 1;
	zassert_ok(radiant_act_tire_reference(&tf.tc, device));
	if (tweak != NULL) {
		tweak(&tf.tc);
	}
	radiant_act_config_defaults(&tf.cfg, RADIANT_ACT_KIND_TIRE);
	radiant_act_tire_configure(&tf.tc, &tf.cfg);
	radiant_act_tire_init(&tf.tire, &tf.tc, tf.now);
	radiant_ble_ecomp_init(&tf.e, &app, NULL, &io);
	zassert_ok(radiant_act_core_init(&tf.core, &tf.cfg,
					 &radiant_act_tire_ops, &tf.tire, &io,
					 tf.now));
	radiant_ble_ecomp_attach(&tf.e, &tf.core);
	if (limits) {
		zassert_ok(radiant_act_tire_set_param(
			&tf.core, RADIANT_ACT_TIRE_P_INST_FLOOR,
			RADIANT_ACT_TIRE_REF_FLOOR, true));
		zassert_ok(radiant_act_tire_set_param(
			&tf.core, RADIANT_ACT_TIRE_P_INST_CEILING,
			RADIANT_ACT_TIRE_REF_CEILING, true));
	}
	(void)tf_drain();
}

void tf_init(uint8_t device, void (*tweak)(struct radiant_act_tire_config *tc))
{
	init(device, tweak, true);
}

void tf_init_unset(uint8_t device)
{
	init(device, NULL, false);
}

void tf_advance(int64_t ms)
{
	int64_t end = tf.now + ms;

	while (tf.now < end) {
		tf.now += (end - tf.now) < 5 ? (end - tf.now) : 5;
		radiant_act_advance(&tf.core, tf.now);
	}
	(void)tf_drain();
}

int tf_drain(void)
{
	struct radiant_ble_ecomp_msg m;
	uint8_t a[6];
	int got = 0;

	tf.n = 0;
	while (radiant_ble_ecomp_pop(&tf.e, &m)) {
		if (tf.n < TF_MSGS) {
			tf.out[tf.n++] = m;
		}
		got++;
	}
	while (radiant_ble_ecomp_pop_unpair(&tf.e, a)) {
	}
	return got;
}

void tf_control(void)
{
	static const uint8_t a[6] = { 0xC0, 0xFF, 0xEE, 0x00, 0x00, 0x01 };
	static const uint8_t rc[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 90,
				      0 };
	struct radiant_act_proc *p;

	zassert_ok(radiant_act_open_window(&tf.core, tf.now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	radiant_ble_ecomp_connected(&tf.e, 0, a, false);
	radiant_ble_ecomp_security(&tf.e, 0, 2, true, false);
	for (uint8_t c = 0; c < RADIANT_BLE_ECOMP_CHR_COUNT; c++) {
		radiant_ble_ecomp_subscribe(&tf.e, 0, c, true);
	}
	zassert_true(radiant_ble_ecomp_bonded(&tf.e, tf.now, 0, a, true, 2) >=
		     0, "bond refused");
	zassert_equal(tf_write(rc, sizeof(rc)), RADIANT_BLE_ECOMP_ATT_OK);
	p = tf_last();
	zassert_not_null(p);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED, "control: state %u "
		      "reason %u", p->state, p->reason);
	(void)tf_drain();
}

uint8_t tf_write(const uint8_t *v, size_t n)
{
	uint8_t att = radiant_ble_ecomp_write(&tf.e, tf.now, 0,
					      RADIANT_BLE_ECOMP_CHR_CP, v, n);

	(void)tf_drain();
	return att;
}

struct radiant_act_proc *tf_last(void)
{
	struct radiant_act_proc *best = NULL;

	for (size_t i = 0; i < ARRAY_SIZE(tf.core.procs); i++) {
		struct radiant_act_proc *p = &tf.core.procs[i];

		if (p->used && !p->internal &&
		    (best == NULL || p->serial > best->serial)) {
			best = p;
		}
	}
	return best;
}

static struct radiant_act_proc *cmd(const uint8_t *v, size_t n)
{
	zassert_equal(tf_write(v, n), RADIANT_BLE_ECOMP_ATT_OK);
	zassert_not_null(tf_last());
	return tf_last();
}

struct radiant_act_proc *tf_set_pressure(uint16_t target, uint8_t reason)
{
	uint8_t v[4] = { RADIANT_ACT_OP_TIRE_SET_PRESSURE, (uint8_t)target,
			 (uint8_t)(target >> 8), reason };

	return cmd(v, reason == 0xFFu ? 3u : 4u);
}

struct radiant_act_proc *tf_cmd1(uint8_t opcode)
{
	return cmd(&opcode, 1);
}

struct radiant_act_proc *tf_step(int8_t steps)
{
	static uint8_t seq;
	uint8_t v[3] = { RADIANT_ACT_OP_STEP, ++seq, (uint8_t)steps };

	return cmd(v, sizeof(v));
}

struct radiant_act_proc *tf_mode(uint8_t mode)
{
	uint8_t v[2] = { RADIANT_ACT_OP_SET_MODE, mode };

	return cmd(v, sizeof(v));
}

struct radiant_act_proc *tf_preset(uint8_t index)
{
	uint8_t v[2] = { RADIANT_ACT_OP_APPLY_PRESET, index };

	return cmd(v, sizeof(v));
}

struct radiant_act_proc *tf_param(uint8_t pid, uint16_t value)
{
	uint8_t v[4] = { RADIANT_ACT_OP_SET_PARAMETER, pid, (uint8_t)value,
			 (uint8_t)(value >> 8) };

	return cmd(v, sizeof(v));
}

struct radiant_act_proc *tf_list(uint8_t pid, uint8_t index, uint16_t value)
{
	uint8_t v[5] = { RADIANT_ACT_OP_SET_PARAMETER, pid, index,
			 (uint8_t)value, (uint8_t)(value >> 8) };

	return cmd(v, sizeof(v));
}

void tf_page(uint8_t page, uint8_t out[8])
{
	if (page == 1u) {
		radiant_act_tire_ops.page1(&tf.core, out);
	} else {
		zassert_true(radiant_act_tire_ops.kind_page(&tf.core, page,
							    out));
	}
}

bool tf_has_event(uint16_t code)
{
	for (uint8_t i = 0; i < tf.core.ring_n; i++) {
		struct radiant_act_p34 ev;

		radiant_act_p34_decode(
			tf.core.ring[(tf.core.ring_head + i) %
				     RADIANT_ACT_EVENT_RING], &ev);
		if (ev.code == code) {
			return true;
		}
	}
	return false;
}
