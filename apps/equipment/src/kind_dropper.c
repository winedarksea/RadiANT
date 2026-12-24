/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_dropper.c - the dropper seatpost (kind 1, device type 0x73) on
 * apps/equipment: the board half of
 * radiant/src/profiles/radiant_act_dropper.c (docs/radiant-actuator.md
 * section 24).
 *
 * Provenance: this project's own specification; no ANT+ document was read
 * for it.
 *
 * The post is built from Kconfig (src/Kconfig.kind_dropper): its type,
 * position sensing, travel, maximum release time, default release kind,
 * speed and communication-loss behaviour. Its overlays are the reference
 * posts of tools/ec_reference.py: dropper_powered.conf (type 3) and
 * dropper_passive.conf (type 1, a hydraulic post with an electric valve).
 *
 * The post is simulated: a released passive post moves at the post's speed
 * under the force on it, a powered post moves to its target (the reference
 * model's mechanics, in the protocol ops), so releases end on their own
 * terms (the timer, the target, the condition) and the post reports its
 * position and its basis on both radios with no hardware. The shell is the
 * post and the rider on it:
 *
 *   eq dropper                  position, release, request, mode
 *   eq dropper force <down|up|none>
 *                               what moves a released passive post: the
 *                               rider's weight, the spring, nothing
 *
 * A lever (apps/remote, or any controller) releases it: an input on the
 * primary function is a momentary release kept by *held*.
 *
 * With CONFIG_EQUIPMENT_BLE the GATT service gets the Seatpost Data
 * characteristic (0x0110): read, and notified when it changes (at most
 * every CONFIG_EQUIPMENT_DROPPER_DATA_MS).
 */
#if defined(CONFIG_EQUIPMENT_KIND_DROPPER)

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include <radiant/radiant_act_dropper.h>

#include "eq_kind.h"

static struct radiant_act_dropper post;
static struct radiant_act_core *core;

static void post_config(struct radiant_act_dropper_config *dc)
{
	radiant_act_dropper_config_defaults(dc);
	dc->post_type = CONFIG_EQUIPMENT_DROPPER_TYPE;
	dc->position_sensing = IS_ENABLED(CONFIG_EQUIPMENT_DROPPER_SENSING);
	dc->travel = CONFIG_EQUIPMENT_DROPPER_TRAVEL;
	dc->max_release = CONFIG_EQUIPMENT_DROPPER_MAX_RELEASE;
	dc->default_release = CONFIG_EQUIPMENT_DROPPER_DEFAULT_RELEASE;
	dc->rate_pct_ms = (double)CONFIG_EQUIPMENT_DROPPER_RATE / 1000.0;
	dc->simulated = true; /* a development kit has no post: simulated */
}

static void configure(struct radiant_act_config *cfg)
{
	struct radiant_act_dropper_config dc;

	post_config(&dc);
	radiant_act_dropper_configure(&dc, cfg);
#if defined(CONFIG_EQUIPMENT_DROPPER_EXTEND_AFTER_T)
	cfg->comm_loss = RADIANT_ACT_COMM_SAFE_AFTER_T;
#else
	cfg->comm_loss = RADIANT_ACT_COMM_HOLD;
#endif
	cfg->comm_loss_t_s = CONFIG_EQUIPMENT_DROPPER_COMM_LOSS_T_S;
	/* the post's state before the core starts (its kind_state); the
	 * core's first session sets parameters 16 and 18 from it, and the
	 * app's stored parameters, restored after, win */
	radiant_act_dropper_init(&post, &dc);
}

#if defined(CONFIG_EQUIPMENT_BLE)
#include <zephyr/kernel.h>

#include <radiant/radiant_ble_ecomp.h>

#include "eq_app.h"

/* Read under the service's lock, which is the app's core lock. */
static int ble_data(void *user, uint8_t which, uint8_t *out, size_t cap)
{
	ARG_UNUSED(user);
	if (which != 0u || core == NULL) {
		return 0;
	}
	return radiant_act_dropper_data(core, out, cap);
}

static const struct radiant_ble_ecomp_kind dropper_ble = { .data = ble_data };

/* Seatpost Data notified when it changed. */
static void data_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(data_work, data_fn);

static void data_fn(struct k_work *w)
{
	static uint8_t last[RADIANT_ACT_DROPPER_DATA_LEN];
	static int last_n;
	uint8_t v[RADIANT_ACT_DROPPER_DATA_LEN];
	struct eq_glue *g;
	int n;

	ARG_UNUSED(w);
	g = eq_lock();
	n = g->core.cfg.has_ble ? radiant_act_dropper_data(&g->core, v,
							   sizeof(v))
				: 0;
	eq_unlock();
	if (n > 0 && (n != last_n || memcmp(v, last, (size_t)n) != 0)) {
		if (radiant_ble_ecomp_svc_notify_data(0, v, (size_t)n) == 0) {
			memcpy(last, v, (size_t)n);
			last_n = n;
		}
	}
	(void)k_work_reschedule(&data_work,
				K_MSEC(CONFIG_EQUIPMENT_DROPPER_DATA_MS));
}
#define DROPPER_BLE (&dropper_ble)
#else
#define DROPPER_BLE NULL
#endif /* CONFIG_EQUIPMENT_BLE */

static int init(struct radiant_act_core *c)
{
	core = c;
#if defined(CONFIG_EQUIPMENT_BLE)
	(void)k_work_reschedule(&data_work,
				K_MSEC(CONFIG_EQUIPMENT_DROPPER_DATA_MS));
#endif
	return 0;
}

const struct eq_kind eq_kind = {
	.name = "dropper",
	.kind = RADIANT_ACT_KIND_DROPPER,
	.device_type = RADIANT_ACT_DROPPER_DEVICE_TYPE,
	.ops = &radiant_act_dropper_ops,
	.state = &post,
	.configure = configure,
	.init = init,
	.ble = DROPPER_BLE,
};

#if defined(CONFIG_EQUIPMENT_SHELL)
#include <zephyr/shell/shell.h>

#include "eq_app.h"

static const char *const release_names[8] = {
	"holding", "latched", "momentary", "timed", "targeted", "conditional",
	"pending", "unknown",
};

static int cmd_dropper(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_dropper_page1 p;
	struct radiant_act_dropper_page2 p2;
	struct eq_glue *g;
	uint8_t post_type;
	int8_t force;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	radiant_act_dropper_page1_now(&g->core, &p);
	radiant_act_dropper_page2_now(&g->core, &p2);
	post_type = post.cfg.post_type;
	force = post.force;
	eq_unlock();
	shell_print(sh, "dropper: type %u, position %u %% (basis %u), height "
		    "%u of %u x0.1 mm, %s%s, requested %u, releases %u, mode "
		    "%u%s%s%s%s, last state %u slot %u, force %d",
		    post_type, p.position, p.basis, p2.height,
		    p2.travel, release_names[p.release & 7u],
		    p.moving ? " moving" : "", p.requested, p2.release_count,
		    p.mode, p.override ? ", override" : "",
		    p.at_fallback ? ", at fallback" : "",
		    p.locked ? ", locked" : "", p.fault ? ", fault" : "",
		    p.last_state, p.last_slot, force);
	return 0;
}

static int cmd_force(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	int8_t force;

	ARG_UNUSED(argc);
	if (strcmp(argv[1], "down") == 0) {
		force = -1;
	} else if (strcmp(argv[1], "up") == 0) {
		force = 1;
	} else if (strcmp(argv[1], "none") == 0) {
		force = 0;
	} else {
		shell_error(sh, "down (the rider's weight), up (the spring) "
			    "or none");
		return -EINVAL;
	}
	g = eq_lock();
	radiant_act_dropper_set_force(&g->core, eq_now(), force);
	eq_unlock();
	eq_kick();
	return 0;
}

/* The rider puts the simulated post at a height: what no command did. */
static int cmd_at(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	char *end;
	unsigned long v = strtoul(argv[1], &end, 0);
	bool busy;

	ARG_UNUSED(argc);
	if (end == argv[1] || *end != '\0' || v > 100u) {
		shell_error(sh, "a height 0-100 %%");
		return -EINVAL;
	}
	g = eq_lock();
	busy = radiant_act_motion(&g->core) != NULL;
	if (!busy) {
		post.position = (double)v;
		radiant_act_state_page_changed(&g->core);
	}
	eq_unlock();
	if (busy) {
		shell_error(sh, "it is moving");
		return -EBUSY;
	}
	eq_kick();
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(dropper_cmds,
	SHELL_CMD_ARG(at, NULL, "<0-100>: the rider puts the simulated post there",
		      cmd_at, 2, 0),
	SHELL_CMD_ARG(force, NULL,
		      "<down|up|none>: what moves a released passive post",
		      cmd_force, 2, 0),
	SHELL_SUBCMD_SET_END);
SHELL_SUBCMD_ADD((eq), dropper, &dropper_cmds,
		 "the dropper: position, release, request, mode", cmd_dropper,
		 1, 0);
#endif /* CONFIG_EQUIPMENT_SHELL */

#endif /* CONFIG_EQUIPMENT_KIND_DROPPER */
