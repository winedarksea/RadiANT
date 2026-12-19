/* SPDX-License-Identifier: Apache-2.0 */
/* The test kind: see test_kind.h. */
#include <string.h>

#include "test_kind.h"

static bool handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct test_kind *k = c->kind_state;

	if (p->opcode != RADIANT_ACT_OP_MOVE_TO) {
		return false;
	}
	if (radiant_act_motion_gate(c, p, true, false, false)) {
		return true;
	}
	radiant_act_supersede_motion(c, p);
	p->data[0] = p->f.p[0];
	k->handled++;
	radiant_act_set(c, p, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE, -1,
			-1);
	return true;
}

static void tick(struct radiant_act_core *c)
{
	struct test_kind *k = c->kind_state;
	struct radiant_act_proc *m = radiant_act_motion(c);

	if (m != NULL && m->state == RADIANT_ACT_EXECUTING &&
	    c->now - m->arrived >= TEST_KIND_MOVE_MS) {
		k->position = (uint8_t)m->data[0];
		radiant_act_done(c, m, RADIANT_ACT_BASIS_MEASURED);
	}
}

static void page1(struct radiant_act_core *c, uint8_t out[8])
{
	struct test_kind *k = c->kind_state;
	uint8_t state;
	uint8_t slot;

	radiant_act_last(c, &state, &slot);
	out[1] = k->position;
	out[2] = c->mode;
	out[3] = c->locked ? 1u : 0u;
	out[4] = (uint8_t)((state & 0x0Fu) | (uint8_t)(slot << 4));
	out[5] = 0xFF;
	out[6] = 0xFF;
}

const struct radiant_act_kind_ops test_kind_ops = {
	.handle = handle,
	.tick = tick,
	.page1 = page1,
};

void test_kind_config(struct radiant_act_config *cfg)
{
	radiant_act_config_defaults(cfg, 0);
	cfg->has_lock = true;
	cfg->moving = true;
	cfg->motion_ops_20 = 1u << (RADIANT_ACT_OP_MOVE_TO - 0x20u);
}
