/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_stub.c - the stub kind: a component with no hardware, so the app
 * builds, runs and pairs today, before any Phase 4 kind exists. It is also
 * the worked example of src/kind_<x>.c (eq_kind.h).
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md);
 * no ANT+ document was read for it. The protocol behaviour is the test kind
 * of radiant/tests/act (tools/ec_core_parity.py's ParityKind) with input
 * actions added.
 *
 * A manufacturer kind (240, section 12.1) with one motion verb, MOVE_TO
 * (0x28), done STUB_MOVE_MS after it starts, a lock, and the Input class:
 * STEP moves by the step, GOTO to the value, TOGGLE between 0 and 100.
 * Page 1: 01, position, mode, locked, last state | last slot << 4, FF, FF,
 * and byte 7 the core's.
 *
 * Kernel-free except the shell command at the end (CONFIG_EQUIPMENT_SHELL),
 * so the native_sim tests compile it unchanged with
 * CONFIG_EQUIPMENT_KIND_STUB defined.
 */
#if defined(CONFIG_EQUIPMENT_KIND_STUB)

#include <string.h>

#include "eq_kind.h"
#include "kind_stub.h"

#if defined(CONFIG_EQUIPMENT_STUB_DEVICE_TYPE)
#define STUB_DEVICE_TYPE CONFIG_EQUIPMENT_STUB_DEVICE_TYPE
#else
#define STUB_DEVICE_TYPE 0x7Du
#endif

static struct stub_state stub;

static void start_motion(struct radiant_act_core *c, struct radiant_act_proc *p,
			 int32_t target)
{
	if (target < 0) {
		target = 0;
	} else if (target > STUB_POSITION_MAX) {
		target = STUB_POSITION_MAX;
	}
	radiant_act_supersede_motion(c, p);
	p->data[0] = (uint8_t)target;
	stub.moves++;
	radiant_act_set(c, p, RADIANT_ACT_EXECUTING, RADIANT_ACT_R_NONE, -1, -1);
}

static bool handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	if (p->opcode != RADIANT_ACT_OP_MOVE_TO) {
		return false;
	}
	if (radiant_act_motion_gate(c, p, true, false, false)) {
		return true;
	}
	start_motion(c, p, p->f.p[0]);
	return true;
}

static bool action(struct radiant_act_core *c, struct radiant_act_proc *p,
		   uint8_t act, int32_t value)
{
	int32_t target;

	switch (act) {
	case RADIANT_ACT_A_STEP:
	case RADIANT_ACT_A_TRIM:
		target = (int32_t)stub.position + value;
		break;
	case RADIANT_ACT_A_GOTO:
		target = value;
		break;
	case RADIANT_ACT_A_TOGGLE:
		target = stub.position == 0u ? STUB_POSITION_MAX : 0;
		break;
	default:
		return false;
	}
	if (radiant_act_motion_gate(c, p, true, false, false)) {
		return true;
	}
	start_motion(c, p, target);
	return true;
}

static void tick(struct radiant_act_core *c)
{
	struct radiant_act_proc *m = radiant_act_motion(c);

	if (m != NULL && m->state == RADIANT_ACT_EXECUTING &&
	    c->now - m->arrived >= STUB_MOVE_MS) {
		stub.position = (uint8_t)m->data[0];
		radiant_act_done(c, m, RADIANT_ACT_BASIS_MEASURED);
	}
}

static void page1(struct radiant_act_core *c, uint8_t out[8])
{
	uint8_t state;
	uint8_t slot;

	radiant_act_last(c, &state, &slot);
	out[1] = stub.position;
	out[2] = c->mode;
	out[3] = c->locked ? 1u : 0u;
	out[4] = (uint8_t)((state & 0x0Fu) | (uint8_t)(slot << 4));
	out[5] = 0xFF;
	out[6] = 0xFF;
}

static const struct radiant_act_kind_ops stub_ops = {
	.handle = handle,
	.action = action,
	.tick = tick,
	.page1 = page1,
};

static void configure(struct radiant_act_config *cfg)
{
	cfg->has_lock = true;
	cfg->moving = true;
	cfg->motion_ops_20 = 1u << (RADIANT_ACT_OP_MOVE_TO - 0x20u);
#if defined(CONFIG_EQUIPMENT_STUB_GRID)
	cfg->observer_period = RADIANT_ACT_PERIOD_STANDBY;
#endif
}

static int init(struct radiant_act_core *c)
{
	(void)c;
	memset(&stub, 0, sizeof(stub));
	return 0;
}

const struct eq_kind eq_kind = {
	.name = "stub",
	.kind = STUB_KIND,
	.device_type = STUB_DEVICE_TYPE,
	.ops = &stub_ops,
	.state = &stub,
	.configure = configure,
	.init = init,
};

const struct stub_state *stub_state(void)
{
	return &stub;
}

#if defined(CONFIG_EQUIPMENT_SHELL)
#include <zephyr/shell/shell.h>

static int cmd_stub(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "stub position %u moves %u", stub.position, stub.moves);
	return 0;
}
SHELL_SUBCMD_ADD((eq), stub, NULL, "the stub kind's position", cmd_stub, 1, 0);
#endif /* CONFIG_EQUIPMENT_SHELL */

#endif /* CONFIG_EQUIPMENT_KIND_STUB */
