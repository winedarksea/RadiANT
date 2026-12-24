/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_suspension.c - the suspension element (kind 2, device type 0x74) on
 * apps/equipment: the board half of
 * radiant/src/profiles/radiant_act_suspension.c (docs/radiant-actuator.md
 * section 25).
 *
 * Provenance: this project's own specification; the devices are
 * tools/ec_reference.py's suspension-fork and suspension-shock. No ANT+
 * document was read for it.
 *
 * The valve is simulated: a change of setting takes
 * CONFIG_EQUIPMENT_SUSPENSION_CHANGE_MS and completes with the basis
 * *assumed* (the protocol ops' change model). The element's own automation
 * and its travel sensor are calls made from the shell or, with
 * CONFIG_EQUIPMENT_SUSPENSION_SIM, from a work item running the reference
 * script (every 5 s the next setting, reason terrain). The shell:
 *
 *   eq susp                       setting, request, mode, lock, override
 *   eq susp auto <id> [reason]    an automatic change to semantic id <id>
 *                                 (mode automatic only; 19 terrain default)
 *   eq susp at <id>               the simulated element is at <id> now
 *   eq susp travel <0.1mm|none>   the travel sensor (with the travel page)
 *
 * With CONFIG_EQUIPMENT_BLE the GATT service gets the Suspension Data
 * characteristic (0x0120): read, and notified when it changes (at most
 * every CONFIG_EQUIPMENT_SUSPENSION_DATA_MS).
 */
#if defined(CONFIG_EQUIPMENT_KIND_SUSPENSION)

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <radiant/radiant_act_suspension.h>

#include "eq_kind.h"

#define DR_TERRAIN 19u   /* decision reason (12.7) */

static struct radiant_act_susp susp;
static struct radiant_act_core *core;

static void element(struct radiant_act_susp_config *sc)
{
#if defined(CONFIG_EQUIPMENT_SUSPENSION_SHOCK)
	radiant_act_susp_config_shock(sc);
#else
	radiant_act_susp_config_fork(sc);
#endif
	sc->change_ms = CONFIG_EQUIPMENT_SUSPENSION_CHANGE_MS;
	sc->total_travel = CONFIG_EQUIPMENT_SUSPENSION_TOTAL_TRAVEL;
#if defined(CONFIG_EQUIPMENT_SUSPENSION_TRAVEL)
	sc->travel = true;
#endif
}

static void configure(struct radiant_act_config *cfg)
{
	struct radiant_act_susp_config sc;

	element(&sc);
	radiant_act_susp_configure(&sc, cfg);
#if defined(CONFIG_EQUIPMENT_SUSPENSION_SAFE_AFTER_T)
	cfg->comm_loss = RADIANT_ACT_COMM_SAFE_AFTER_T;
#else
	cfg->comm_loss = RADIANT_ACT_COMM_HOLD;
#endif
	cfg->comm_loss_t_s = CONFIG_EQUIPMENT_SUSPENSION_COMM_LOSS_T_S;
	/* the element's state before the core starts (its kind_state); the
	 * reference lists are valid */
	(void)radiant_act_susp_init(&susp, &sc);
}

#if defined(CONFIG_EQUIPMENT_BLE) || defined(CONFIG_EQUIPMENT_SUSPENSION_SIM)
#include <zephyr/kernel.h>

#include "eq_app.h"
#endif

#if defined(CONFIG_EQUIPMENT_BLE)
#include <radiant/radiant_ble_ecomp.h>

/* Read under the service's lock, which is the app's core lock. */
static int ble_data(void *user, uint8_t which, uint8_t *out, size_t cap)
{
	ARG_UNUSED(user);
	if (which != 0u || core == NULL) {
		return 0;
	}
	return radiant_act_susp_data(core, out, cap);
}

static const struct radiant_ble_ecomp_kind susp_ble = { .data = ble_data };

/* Suspension Data notified when it changed. */
static void data_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(data_work, data_fn);

static void data_fn(struct k_work *w)
{
	static uint8_t last[RADIANT_ACT_SUSP_DATA_MAX];
	static int last_n;
	uint8_t v[RADIANT_ACT_SUSP_DATA_MAX];
	struct eq_glue *g;
	int n;

	ARG_UNUSED(w);
	g = eq_lock();
	n = g->core.cfg.has_ble ? radiant_act_susp_data(&g->core, v, sizeof(v))
				: 0;
	eq_unlock();
	if (n > 0 && (n != last_n || memcmp(v, last, (size_t)n) != 0)) {
		if (radiant_ble_ecomp_svc_notify_data(0, v, (size_t)n) == 0) {
			memcpy(last, v, (size_t)n);
			last_n = n;
		}
	}
	(void)k_work_reschedule(&data_work,
				K_MSEC(CONFIG_EQUIPMENT_SUSPENSION_DATA_MS));
}
#define SUSP_BLE (&susp_ble)
#else
#define SUSP_BLE NULL
#endif /* CONFIG_EQUIPMENT_BLE */

#if defined(CONFIG_EQUIPMENT_SUSPENSION_SIM)
/* tools/ec_reference.py _suspension: every 5 s the automation goes to the
 * next setting of the list (reason terrain). The travel sensor, when
 * fitted, sweeps 0-60 % of the total meanwhile. */
static void sim_fn(struct k_work *w)
{
	static int64_t last = -1;
	struct eq_glue *g;
	int64_t now = eq_now();
	int64_t n = now / 5000;

	if (last < 0) {
		last = n;
	}
	g = eq_lock();
	now = eq_now();	/* after the lock: time never runs back */
	if (n != last) {
		last = n;
		(void)radiant_act_susp_automatic(
			&g->core, now,
			susp.cfg.settings[n % susp.cfg.nsettings].semantic,
			DR_TERRAIN);
	}
#if defined(CONFIG_EQUIPMENT_SUSPENSION_TRAVEL)
	if (susp.cfg.total_travel != RADIANT_ACT_SUSP_TRAVEL_UNKNOWN) {
		uint32_t phase = (uint32_t)(now / 100) % 60u;
		uint32_t pct = phase < 30u ? phase * 2u : (60u - phase) * 2u;

		radiant_act_susp_travel(&g->core,
					(uint16_t)(susp.cfg.total_travel * pct / 100u));
	}
#endif
	eq_unlock();
	eq_kick();
	k_work_reschedule(k_work_delayable_from_work(w), K_MSEC(100));
}

static K_WORK_DELAYABLE_DEFINE(sim_work, sim_fn);
#endif /* CONFIG_EQUIPMENT_SUSPENSION_SIM */

static int init(struct radiant_act_core *c)
{
	if (susp.cfg.nsettings == 0u) {
		return -EINVAL; /* radiant_act_susp_init refused the element */
	}
	core = c;
#if defined(CONFIG_EQUIPMENT_BLE)
	(void)k_work_reschedule(&data_work,
				K_MSEC(CONFIG_EQUIPMENT_SUSPENSION_DATA_MS));
#endif
#if defined(CONFIG_EQUIPMENT_SUSPENSION_SIM)
	(void)k_work_schedule(&sim_work, K_MSEC(100));
#endif
	return 0;
}

const struct eq_kind eq_kind = {
	.name = "suspension",
	.kind = RADIANT_ACT_KIND_SUSPENSION,
	.device_type = RADIANT_ACT_SUSP_DEVICE_TYPE,
	.ops = &radiant_act_susp_ops,
	.state = &susp,
	.configure = configure,
	.init = init,
	.ble = SUSP_BLE,
};

#if defined(CONFIG_EQUIPMENT_SHELL)
#include <zephyr/shell/shell.h>

#include "eq_app.h"

static int byte_arg(const struct shell *sh, const char *s, uint8_t *out)
{
	char *end;
	unsigned long v = strtoul(s, &end, 0);

	if (end == s || *end != '\0' || v > 0xFFu) {
		shell_error(sh, "a number 0-255");
		return -EINVAL;
	}
	*out = (uint8_t)v;
	return 0;
}

static int cmd_susp(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_susp_page1 p;
	struct eq_glue *g;
	uint16_t travel;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	radiant_act_susp_page1_now(&g->core, &p);
	travel = susp.travel_in_use;
	eq_unlock();
	shell_print(sh, "%s: setting %u, requested %u%s, mode %u%s%s%s%s, "
		    "last state %u slot %u, reason 0x%02x",
		    susp.cfg.element_type == RADIANT_ACT_SUSP_TYPE_SHOCK ? "shock"
									 : "fork",
		    p.setting, p.requested, p.changing ? " changing" : "",
		    p.mode, p.locked ? ", locked" : "",
		    p.override ? ", override" : "",
		    p.at_fallback ? ", at fallback" : "",
		    p.fault ? ", fault" : "", p.last_state, p.last_slot,
		    p.decision_reason);
	if (susp.cfg.travel) {
		shell_print(sh, "travel in use %u (0.1 mm), total %u", travel,
			    susp.cfg.total_travel);
	}
	return 0;
}

static int cmd_auto(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint8_t sem;
	uint8_t why = DR_TERRAIN;
	bool ok;

	if (byte_arg(sh, argv[1], &sem) != 0 ||
	    (argc > 2 && byte_arg(sh, argv[2], &why) != 0)) {
		return -EINVAL;
	}
	g = eq_lock();
	ok = radiant_act_susp_automatic(&g->core, eq_now(), sem, why);
	eq_unlock();
	eq_kick();
	shell_print(sh, "automatic change to %u: %s", sem,
		    ok ? "taken" : "refused (not automatic, locked, an "
				   "override, already there, or no such setting)");
	return 0;
}

/* The simulated element is at a setting that no command chose. */
static int cmd_at(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	bool ok = false;
	uint8_t sem;

	ARG_UNUSED(argc);
	if (byte_arg(sh, argv[1], &sem) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	for (uint8_t i = 0; i < susp.cfg.nsettings; i++) {
		ok = ok || susp.cfg.settings[i].semantic == sem;
	}
	ok = ok && radiant_act_motion(&g->core) == NULL;
	if (ok) {
		susp.setting = sem;
		radiant_act_state_page_changed(&g->core);
	}
	eq_unlock();
	if (!ok) {
		shell_error(sh, "no such setting, or it is changing");
		return -EINVAL;
	}
	eq_kick();
	return 0;
}

static int cmd_travel(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint16_t t = RADIANT_ACT_SUSP_TRAVEL_UNKNOWN;

	ARG_UNUSED(argc);
	if (!susp.cfg.travel) {
		shell_error(sh, "no travel sensor (EQUIPMENT_SUSPENSION_TRAVEL)");
		return -ENOTSUP;
	}
	if (strcmp(argv[1], "none") != 0) {
		char *end;
		unsigned long v = strtoul(argv[1], &end, 0);

		if (end == argv[1] || *end != '\0' || v >= 0xFFFFu) {
			shell_error(sh, "travel in 0.1 mm (0-65534), or none");
			return -EINVAL;
		}
		t = (uint16_t)v;
	}
	g = eq_lock();
	radiant_act_susp_travel(&g->core, t);
	eq_unlock();
	eq_kick();
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(susp_cmds,
	SHELL_CMD_ARG(auto, NULL, "<semantic id> [reason]: an automatic change",
		      cmd_auto, 2, 1),
	SHELL_CMD_ARG(at, NULL, "<semantic id>: the simulated element is there now",
		      cmd_at, 2, 0),
	SHELL_CMD_ARG(travel, NULL, "<0.1 mm|none>: the travel sensor",
		      cmd_travel, 2, 0),
	SHELL_SUBCMD_SET_END);
SHELL_SUBCMD_ADD((eq), susp, &susp_cmds,
		 "the suspension element: setting, request, mode", cmd_susp, 1, 0);
#endif /* CONFIG_EQUIPMENT_SHELL */

#endif /* CONFIG_EQUIPMENT_KIND_SUSPENSION */
