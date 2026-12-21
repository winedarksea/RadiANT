/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_brake.c - the brake kind on apps/equipment: reference devices 1 and
 * 2 of docs/radiant-future-components.md section 6 (src/eq_kind.h).
 *
 * Provenance: this project's own specification; the protocol half is
 * radiant/src/profiles/radiant_act_brake.c, and the devices are
 * tools/ec_reference.py's brake-lever-switch and brake-hydraulic-abs.
 *
 * A development kit has no brake sensors: they are calls made from the
 * shell (`eq brake ...`) or, with CONFIG_EQUIPMENT_BRAKE_SIM, from a work
 * item running the reference scripts. Every call takes the core's lock and
 * then runs the core at once (eq_kick), so an edge reaches the next message.
 *
 * On BLE the kind gives the service its Brake Data read (eq_kind.ble) and
 * notifies the value at every change of the signals (3.7).
 */
#if defined(CONFIG_EQUIPMENT_KIND_BRAKE)

#include <stdlib.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include <radiant/radiant_act_brake.h>

#include "eq_kind.h"

static struct radiant_act_brake brake;

static void configure(struct radiant_act_config *cfg)
{
#if defined(CONFIG_EQUIPMENT_BRAKE_HYDRAULIC_ABS)
	(void)radiant_act_brake_init(&brake, true, RADIANT_ACT_BRAKE_DEMAND_SWITCH,
				     RADIANT_ACT_BRAKE_ENGAGE_PRESSURE,
				     RADIANT_ACT_BRAKE_EFFORT_PRESSURE, 8000u);
	/* the maker's choice, off by default (3.1) */
	brake.abs_off_by_command =
		IS_ENABLED(CONFIG_EQUIPMENT_BRAKE_ABS_OFF_BY_COMMAND);
	cfg->position = 0x0101u; /* scheme 1 wheel, 1 centre front */
#else
	(void)radiant_act_brake_init(&brake, false, RADIANT_ACT_BRAKE_DEMAND_SWITCH,
				     RADIANT_ACT_BRAKE_SRC_NONE,
				     RADIANT_ACT_BRAKE_SRC_NONE, 0u);
	cfg->position = 0x0201u; /* scheme 1 wheel, 2 centre rear */
#endif
	radiant_act_brake_configure(&brake, cfg);
}

#if defined(CONFIG_EQUIPMENT_BLE)
#include <radiant/radiant_ble_ecomp.h>

static void notify(void *user, const uint8_t *v, size_t len)
{
	(void)user;
	if (radiant_ble_ecomp_svc()->core != NULL) {   /* the service is up */
		(void)radiant_ble_ecomp_svc_notify_data(0, v, len);
	}
}

static int data(void *user, uint8_t which, uint8_t *out, size_t cap)
{
	struct radiant_act_core *c = user;

	if (which != 0u || c == NULL) {
		return 0;
	}
	return radiant_act_brake_data(c, out, cap);
}

static struct radiant_ble_ecomp_kind ble_kind = { .data = data };
#endif

#if defined(CONFIG_EQUIPMENT_BRAKE_SIM)
#include <zephyr/kernel.h>

#include "eq_app.h"

/* tools/ec_reference.py _brake_switch and _brake_abs, run every 100 ms. */
static void sim_fn(struct k_work *w)
{
	static int64_t last = -1;
	struct eq_glue *g;
	int64_t now = eq_now();
#if defined(CONFIG_EQUIPMENT_BRAKE_HYDRAULIC_ABS)
	int64_t n = now / 3000;
#else
	int64_t n = now / 2000;
#endif

	if (last < 0) {
		last = n;
	}
	if (n != last) {
		last = n;
		g = eq_lock();
		now = eq_now();	/* after the lock: time never runs back */
#if defined(CONFIG_EQUIPMENT_BRAKE_HYDRAULIC_ABS)
		if (n % 2 == 1) {
			radiant_act_brake_apply(&g->core, now, true, 60);
			radiant_act_brake_abs_cycle(&g->core, now);
			radiant_act_brake_abs_cycle(&g->core, now);
		} else {
			radiant_act_brake_apply(&g->core, now, false, 0);
			radiant_act_brake_abs_end(&g->core, now);
		}
#else
		radiant_act_brake_lever(&g->core, now, n % 2 == 1, -1);
#endif
		eq_unlock();
		eq_kick();
	}
	k_work_reschedule(k_work_delayable_from_work(w), K_MSEC(100));
}

static K_WORK_DELAYABLE_DEFINE(sim_work, sim_fn);
#endif

static int init(struct radiant_act_core *c)
{
	int64_t mode;

	/* a stored ABS mode (parameter 21) restored: off is ABS state 4 */
	if (brake.abs_fitted &&
	    radiant_act_param(c, RADIANT_ACT_BRAKE_P_ABS_MODE, &mode)) {
		brake.abs_state = mode == 0 ? RADIANT_ACT_BRAKE_ABS_OFF
					    : RADIANT_ACT_BRAKE_ABS_READY;
	}
#if defined(CONFIG_EQUIPMENT_BLE)
	brake.notify = notify;
	ble_kind.user = c;
#endif
#if defined(CONFIG_EQUIPMENT_BRAKE_SIM)
	k_work_schedule(&sim_work, K_MSEC(100));
#endif
	return 0;
}

const struct eq_kind eq_kind = {
	.name = "brake",
	.kind = RADIANT_ACT_KIND_BRAKE,
	.ops = &radiant_act_brake_ops,
	.state = &brake,
	.configure = configure,
	.init = init,
#if defined(CONFIG_EQUIPMENT_BLE)
	.ble = &ble_kind,
#endif
};

#if defined(CONFIG_EQUIPMENT_SHELL)
#include <zephyr/shell/shell.h>

#include "eq_app.h"

static const char *const sig[] = { "released", "applied", "n/a", "unsupported" };

static int on_off(const struct shell *sh, const char *arg, bool *out)
{
	if (strcmp(arg, "on") == 0 || strcmp(arg, "1") == 0) {
		*out = true;
	} else if (strcmp(arg, "off") == 0 || strcmp(arg, "0") == 0) {
		*out = false;
	} else {
		shell_error(sh, "on|off");
		return -EINVAL;
	}
	return 0;
}

/* The optional effort, 0-100 %; -1 none, -2 out of range. */
static int effort_arg(size_t argc, char **argv)
{
	char *end;
	long v;

	if (argc <= 2) {
		return -1;
	}
	v = strtol(argv[2], &end, 10);
	return (*end != '\0' || v < 0 || v > 100) ? -2 : (int)v;
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint8_t p[8];
	uint32_t v[10];

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	/* copied under the lock, printed after it (eq_shell.c) */
	g = eq_lock();
	radiant_act_brake_page1_raw(&g->core, p);
	v[0] = brake.demand & 3u;
	v[1] = brake.engagement & 3u;
	v[2] = brake.effort;
	v[3] = brake.count;
	v[4] = brake.abs_state;
	v[5] = brake.episodes;
	v[6] = brake.cycles;
	v[7] = brake.wheel_lift;
	v[8] = brake.sum_n;
	v[9] = brake.sum_dropped;
	eq_unlock();
	shell_print(sh, "demand %s, engagement %s, effort %u, count %u, change age %u0 ms",
		    sig[v[0]], sig[v[1]], v[2], v[3], p[4]);
	shell_print(sh, "ABS: state %u, episodes %u, cycles %u, wheel lift %u; summaries "
		    "waiting %u (dropped %u)", v[4], v[5], v[6], v[7], v[8], v[9]);
	return 0;
}

/* `eq brake lever|engage|apply on|off [effort]` */
static int cmd_signal(const struct shell *sh, size_t argc, char **argv,
		      void (*fn)(struct radiant_act_core *, radiant_act_ms_t, bool, int))
{
	struct eq_glue *g;
	bool on;

	int effort = effort_arg(argc, argv);

	if (on_off(sh, argv[1], &on) != 0) {
		return -EINVAL;
	}
	if (effort == -2) {
		shell_error(sh, "effort 0-100");
		return -EINVAL;
	}
	g = eq_lock();
	fn(&g->core, eq_now(), on, effort);
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_lever(const struct shell *sh, size_t argc, char **argv)
{
	return cmd_signal(sh, argc, argv, radiant_act_brake_lever);
}

static int cmd_engage(const struct shell *sh, size_t argc, char **argv)
{
	return cmd_signal(sh, argc, argv, radiant_act_brake_engage);
}

static int cmd_apply(const struct shell *sh, size_t argc, char **argv)
{
	return cmd_signal(sh, argc, argv, radiant_act_brake_apply);
}

/* `eq brake sensor ok|fail`: the engagement sensor */
static int cmd_sensor(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	bool ok = strcmp(argv[1], "ok") == 0;

	ARG_UNUSED(argc);
	if (!ok && strcmp(argv[1], "fail") != 0) {
		shell_error(sh, "ok|fail");
		return -EINVAL;
	}
	g = eq_lock();
	radiant_act_brake_engagement_sensor(&g->core, eq_now(), ok, true);
	eq_unlock();
	eq_kick();
	return 0;
}

/* `eq brake abs cycle|end|lift` */
static int cmd_abs(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;

	ARG_UNUSED(argc);
	g = eq_lock();
	if (strcmp(argv[1], "cycle") == 0) {
		radiant_act_brake_abs_cycle(&g->core, eq_now());
	} else if (strcmp(argv[1], "end") == 0) {
		radiant_act_brake_abs_end(&g->core, eq_now());
	} else if (strcmp(argv[1], "lift") == 0) {
		radiant_act_brake_wheel_lift(&g->core);
	} else {
		eq_unlock();
		shell_error(sh, "cycle|end|lift");
		return -EINVAL;
	}
	eq_unlock();
	eq_kick();
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(brake_cmds,
	SHELL_CMD_ARG(status, NULL, "the signals, counts and ABS", cmd_status, 1, 0),
	SHELL_CMD_ARG(lever, NULL, "on|off [effort %]: the demand sensor", cmd_lever, 2, 1),
	SHELL_CMD_ARG(engage, NULL, "on|off [effort %]: the engagement sensor", cmd_engage,
		      2, 1),
	SHELL_CMD_ARG(apply, NULL, "on|off [effort %]: lever and brake together", cmd_apply,
		      2, 1),
	SHELL_CMD_ARG(sensor, NULL, "ok|fail: the engagement sensor's health", cmd_sensor,
		      2, 0),
	SHELL_CMD_ARG(abs, NULL, "cycle|end|lift: the ABS unit", cmd_abs, 2, 0),
	SHELL_SUBCMD_SET_END);
SHELL_SUBCMD_ADD((eq), brake, &brake_cmds, "the brake's sensors", NULL, 1, 0);
#endif /* CONFIG_EQUIPMENT_SHELL */

#endif /* CONFIG_EQUIPMENT_KIND_BRAKE */
