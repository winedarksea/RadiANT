/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_fan.c - the fan (kind 8, device type 0x62) on apps/equipment: the
 * board half of radiant/src/profiles/radiant_act_fan.c
 * (docs/radiant-future-components.md section 12).
 *
 * Provenance: this project's own specification; no ANT+ document was read
 * for it.
 *
 * The fan is built from Kconfig (src/Kconfig.kind_fan): its steps or lowest
 * running speed, spin times, feedback, oscillation, power source and
 * communication-loss behaviour. Its overlays are the reference fans:
 * fan_three_speed.conf (12.12) and fan_continuous.conf.
 *
 * The motor is simulated: the speed follows the request at the declared
 * spin times (the reference model's spin model, in the protocol ops), so
 * the fan completes its procedures, reports its speed and its basis, and
 * answers on both radios with no hardware. The shell is the fan's own
 * panel and its sensors:
 *
 *   eq fan                      speed, request, mode, oscillation
 *   eq fan speed <0-100>        the fan's own controls (the rider remote's
 *                               rank: an override, 10 minutes by default)
 *   eq fan auto <0-100> [why]   its automation (mode automatic): a change
 *                               with a decision reason (16 heart rate,
 *                               17 power, 5 speed, ...)
 *   eq fan tacho <ok|fail>      the tachometer (a feedback-2 fan): fail is
 *                               degraded, sensor, disconnected; the basis
 *                               falls to assumed
 *
 * With CONFIG_EQUIPMENT_BLE the GATT service gets the Fan Data
 * characteristic (0x0180): read, and notified when it changes (at most
 * every CONFIG_EQUIPMENT_FAN_DATA_MS).
 */
#if defined(CONFIG_EQUIPMENT_KIND_FAN)

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <radiant/radiant_act_fan.h>

#include "eq_kind.h"

static struct radiant_act_fan fan;
static struct radiant_act_core *core;

static void fan_config(struct radiant_act_fan_config *fc)
{
	radiant_act_fan_config_defaults(fc);
	fc->steps = CONFIG_EQUIPMENT_FAN_STEPS;
	fc->lowest = CONFIG_EQUIPMENT_FAN_LOWEST;
	fc->spin_up_ms = CONFIG_EQUIPMENT_FAN_SPIN_UP_MS;
	fc->spin_down_ms = CONFIG_EQUIPMENT_FAN_SPIN_DOWN_MS;
	fc->feedback = CONFIG_EQUIPMENT_FAN_FEEDBACK;
#if defined(CONFIG_EQUIPMENT_FAN_OSCILLATION)
	fc->oscillation = true;
#else
	fc->oscillation = false;
#endif
}

static void configure(struct radiant_act_config *cfg)
{
	struct radiant_act_fan_config fc;

	fan_config(&fc);
	radiant_act_fan_configure(&fc, cfg);
#if defined(CONFIG_EQUIPMENT_FAN_BATTERY)
	cfg->has_battery = true;
#else
	cfg->has_battery = false;      /* mains (12.12): no page 82; declaration 4
				 * is the core's (2 for mains once ec-3r lands) */
#endif
#if defined(CONFIG_EQUIPMENT_FAN_STOP_AFTER_T)
	cfg->comm_loss = RADIANT_ACT_COMM_SAFE_AFTER_T;
#else
	cfg->comm_loss = RADIANT_ACT_COMM_HOLD;
#endif
	cfg->comm_loss_t_s = CONFIG_EQUIPMENT_FAN_COMM_LOSS_T_S;
	/* the fan's state before the core starts (its kind_state) */
	radiant_act_fan_init(&fan, &fc);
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
	return radiant_act_fan_data(core, out, cap);
}

static const struct radiant_ble_ecomp_kind fan_ble = { .data = ble_data };

/* Fan Data notified when it changed. */
static void data_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(data_work, data_fn);

static void data_fn(struct k_work *w)
{
	static uint8_t last[RADIANT_ACT_FAN_DATA_LEN];
	static int last_n;
	uint8_t v[RADIANT_ACT_FAN_DATA_LEN];
	struct eq_glue *g;
	int n;

	ARG_UNUSED(w);
	g = eq_lock();
	n = g->core.cfg.has_ble ? radiant_act_fan_data(&g->core, v, sizeof(v))
				: 0;
	eq_unlock();
	if (n > 0 && (n != last_n || memcmp(v, last, (size_t)n) != 0)) {
		if (radiant_ble_ecomp_svc_notify_data(0, v, (size_t)n) == 0) {
			memcpy(last, v, (size_t)n);
			last_n = n;
		}
	}
	(void)k_work_reschedule(&data_work, K_MSEC(CONFIG_EQUIPMENT_FAN_DATA_MS));
}
#define FAN_BLE (&fan_ble)
#else
#define FAN_BLE NULL
#endif /* CONFIG_EQUIPMENT_BLE */

static int init(struct radiant_act_core *c)
{
	core = c;
#if defined(CONFIG_EQUIPMENT_BLE)
	(void)k_work_reschedule(&data_work, K_MSEC(CONFIG_EQUIPMENT_FAN_DATA_MS));
#endif
	return 0;
}

const struct eq_kind eq_kind = {
	.name = "fan",
	.kind = RADIANT_ACT_KIND_FAN,
	.device_type = RADIANT_ACT_FAN_DEVICE_TYPE,
	.ops = &radiant_act_fan_ops,
	.state = &fan,
	.configure = configure,
	.init = init,
	.ble = FAN_BLE,
};

#if defined(CONFIG_EQUIPMENT_SHELL)
#include <zephyr/shell/shell.h>

#include "eq_app.h"

static int percent_arg(const struct shell *sh, const char *s, uint8_t *out)
{
	char *end;
	long v = strtol(s, &end, 10);

	if (end == s || *end != '\0' || v < 0 || v > 100) {
		shell_error(sh, "a percentage 0-100");
		return -EINVAL;
	}
	*out = (uint8_t)v;
	return 0;
}

static int cmd_fan(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_fan_page1 p;
	struct eq_glue *g;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	radiant_act_fan_page1_now(&g->core, &p);
	eq_unlock();
	shell_print(sh, "fan: %s%u, requested %u %%, speed %u %% (basis %u)%s, "
		    "mode %u%s%s%s%s, last state %u, reason 0x%02x",
		    fan.cfg.steps != 0u ? "steps " : "lowest ",
		    fan.cfg.steps != 0u ? fan.cfg.steps : fan.cfg.lowest,
		    p.requested, p.speed, p.basis, p.changing ? " changing" : "",
		    p.mode, p.override ? ", override" : "",
		    p.at_fallback ? ", at fallback" : "",
		    p.oscillating ? ", oscillating" : "",
		    p.fault ? ", fault" : "", p.last_state, p.decision_reason);
	return 0;
}

static int cmd_speed(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_proc *p;
	struct eq_glue *g;
	uint8_t pct;
	uint8_t state, reason, req;

	ARG_UNUSED(argc);
	if (percent_arg(sh, argv[1], &pct) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	p = radiant_act_fan_local_speed(&g->core, eq_now(), pct);
	state = p->state;
	reason = p->reason;
	req = fan.requested;
	eq_unlock();
	eq_kick();
	shell_print(sh, "own controls: %u %% -> requested %u %%, state %u reason %u",
		    pct, req, state, reason);
	return 0;
}

static int cmd_auto(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint8_t pct;
	uint8_t why = 16; /* heart rate */
	bool ok;

	if (percent_arg(sh, argv[1], &pct) != 0) {
		return -EINVAL;
	}
	if (argc > 2) {
		char *end;
		unsigned long r = strtoul(argv[2], &end, 0);

		if (end == argv[2] || *end != '\0' || r > 0xFFu) {
			shell_error(sh, "a reason 0-255");
			return -EINVAL;
		}
		why = (uint8_t)r;
	}
	g = eq_lock();
	ok = radiant_act_fan_automatic(&g->core, eq_now(), pct, why);
	eq_unlock();
	eq_kick();
	shell_print(sh, "automatic change to %u %%: %s", pct,
		    ok ? "taken" : "refused (not automatic, an override, or a guard)");
	return 0;
}

static int cmd_tacho(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	bool failed;

	ARG_UNUSED(argc);
	if (strcmp(argv[1], "fail") == 0) {
		failed = true;
	} else if (strcmp(argv[1], "ok") == 0) {
		failed = false;
	} else {
		shell_error(sh, "ok or fail");
		return -EINVAL;
	}
	g = eq_lock();
	radiant_act_fan_tacho(&g->core, failed);
	eq_unlock();
	eq_kick();
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(fan_cmds,
	SHELL_CMD_ARG(speed, NULL, "<0-100>: the fan's own controls (an override)",
		      cmd_speed, 2, 0),
	SHELL_CMD_ARG(auto, NULL, "<0-100> [reason]: an automatic change",
		      cmd_auto, 2, 1),
	SHELL_CMD_ARG(tacho, NULL, "<ok|fail>: the tachometer", cmd_tacho, 2, 0),
	SHELL_SUBCMD_SET_END);
SHELL_SUBCMD_ADD((eq), fan, &fan_cmds, "the fan: speed, request, mode",
		 cmd_fan, 1, 0);
#endif /* CONFIG_EQUIPMENT_SHELL */

#endif /* CONFIG_EQUIPMENT_KIND_FAN */
