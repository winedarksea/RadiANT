/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_shell.c - the `rm` shell: status, pair, press, forget, uf2.
 *
 * Provenance: this project's own code.
 */
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "rm_app.h"

static const char *const state_names[] = {
	"unpaired", "pairing", "joining", "ready", "failed",
};

#if defined(CONFIG_REMOTE_MULTI)
static void print_link(const struct shell *sh, const struct rm_link *l)
{
	shell_print(sh, "state %s; component 0x%02x #%u slot %u, period %u",
		    state_names[l->state < ARRAY_SIZE(state_names) ? l->state : 0],
		    l->p.device_type, l->p.devnum, l->p.slot, l->p.period);
	shell_print(sh, "session %s%08x, next counter %u (reserved to %u)%s",
		    l->ctl_ready && l->ctl.have_session ? "" : "unknown, last ", l->p.session_id,
		    l->ctl_ready ? l->ctl.counter : 0u, l->p.counter_end,
		    l->p.has_root ? ", root held" : "");
	shell_print(sh, "inputs: presses %u frames %u failed %u expired %u; commands %u, results "
		    "%u (refused %u, last state %u reason %u); session asks %u, dropped %u",
		    l->n.presses, l->n.frames, l->n.failed, l->n.expired, l->n.commands,
		    l->n.results, l->n.refused, l->last_state, l->last_reason, l->n.session_asks,
		    l->n.dropped);
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	const struct rm_radio_counts *rc = rm_radio_counts();
	struct rm_multi *m;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	m = rm_multi_lock();
	for (uint8_t i = 0; i < m->n; i++) {
		shell_print(sh, "pairing %u (gear changer type %u):", i, m->r.gc_type[i]);
		print_link(sh, &m->link[i]);
	}
	for (uint8_t c = 0; c < m->ncontrols; c++) {
		shell_print(sh, "control %u fn 0x%02x: route %s -> %u", c, m->controls[c].function,
			    m->r.route[c] == RM_ROUTE_AUTO ? "auto" :
			    m->r.route[c] == RM_ROUTE_NONE ? "none" : "set",
			    rm_multi_route(m, c));
	}
	shell_print(sh, "unrouted %u refused %u learned %u", m->n_.unrouted, m->n_.refused,
		    m->n_.learned);
	rm_unlock();
	shell_print(sh, "radio: %s, opens %u closes %u heard %u excluded %u refused %u queue full %u",
		    rc->open ? "open" : "closed", rc->opens, rc->closes, rc->heard, rc->excluded,
		    rc->refused, rc->queue_full);
	return 0;
}
#else
static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	const struct rm_radio_counts *rc = rm_radio_counts();
	struct rm_link *l;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	l = rm_lock();
	shell_print(sh, "state %s; component 0x%02x #%u slot %u, period %u",
		    state_names[l->state < ARRAY_SIZE(state_names) ? l->state : 0],
		    l->p.device_type, l->p.devnum, l->p.slot, l->p.period);
	shell_print(sh, "session %s%08x, next counter %u (reserved to %u)%s",
		    l->ctl_ready && l->ctl.have_session ? "" : "unknown, last ", l->p.session_id,
		    l->ctl_ready ? l->ctl.counter : 0u, l->p.counter_end,
		    l->p.has_root ? ", root held" : "");
	shell_print(sh, "inputs: presses %u frames %u failed %u expired %u; commands %u, results "
		    "%u (refused %u, last state %u reason %u); session asks %u, dropped %u",
		    l->n.presses, l->n.frames, l->n.failed, l->n.expired, l->n.commands,
		    l->n.results, l->n.refused, l->last_state, l->last_reason, l->n.session_asks,
		    l->n.dropped);
	rm_unlock();
	shell_print(sh, "radio: %s, opens %u closes %u heard %u excluded %u refused %u queue full %u",
		    rc->open ? "open" : "closed", rc->opens, rc->closes, rc->heard, rc->excluded,
		    rc->refused, rc->queue_full);
	return 0;
}
#endif

static int cmd_pair(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t type = argc > 1 ? (uint8_t)strtoul(argv[1], NULL, 16) : 0u;
	bool app = argc > 2 && strcmp(argv[2], "app") == 0;
	int rc = rm_pair_start(type, app);

	if (rc != 0) {
		shell_error(sh, "pair: %d (name the component's device type, e.g. `rm pair 74`)",
			    rc);
		return rc;
	}
	shell_print(sh, "searching for a %s window", app ? "app" : "remote");
	return 0;
}

#if defined(CONFIG_REMOTE_MULTI)
static int cmd_forget(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		uint8_t i = (uint8_t)strtoul(argv[1], NULL, 0);

		rm_forget_one(i);
		shell_print(sh, "pairing %u forgotten", i);
		return 0;
	}
	rm_forget();
	shell_print(sh, "every pairing forgotten");
	return 0;
}

/* `rm route <control> <pairing|auto|none>`: one route per control. */
static int cmd_route(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t c = (uint8_t)strtoul(argv[1], NULL, 0);
	uint8_t to = strcmp(argv[2], "auto") == 0 ? RM_ROUTE_AUTO
		     : strcmp(argv[2], "none") == 0 ? RM_ROUTE_NONE
						     : (uint8_t)strtoul(argv[2], NULL, 0);
	int rc;

	ARG_UNUSED(argc);
	rc = rm_multi_set_route(rm_multi_lock(), c, to);
	rm_unlock();
	if (rc != 0) {
		shell_error(sh, "route: %d (control 0-%u, pairing 0-%u, auto or none)", rc,
			    rm_controls() - 1u, CONFIG_REMOTE_LINKS - 1);
	}
	return rc;
}
SHELL_SUBCMD_ADD((rm), route, NULL, "<control> <pairing|auto|none>: where a control goes",
		 cmd_route, 3, 0);
#else
static int cmd_forget(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	rm_forget();
	shell_print(sh, "pairing forgotten");
	return 0;
}
#endif

/* One release per control, so overlapping presses each end. */
static struct k_work_delayable release_work[RM_CONTROLS_MAX];
static bool release_ready;

static void release_fn(struct k_work *w)
{
	struct k_work_delayable *d = k_work_delayable_from_work(w);

	rm_post_input((uint8_t)(d - release_work), false);
}

static int cmd_press(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t i = (uint8_t)strtoul(argv[1], NULL, 0);
	uint32_t ms = argc > 2 ? strtoul(argv[2], NULL, 0) : 80u;

	if (i >= rm_controls()) {
		shell_error(sh, "control 0-%u", rm_controls() - 1u);
		return -EINVAL;
	}
	if (!release_ready) {
		for (uint8_t k = 0; k < RM_CONTROLS_MAX; k++) {
			k_work_init_delayable(&release_work[k], release_fn);
		}
		release_ready = true;
	}
	rm_post_input(i, true);
	(void)k_work_reschedule(&release_work[i], K_MSEC(ms));
	shell_print(sh, "control %u pressed for %u ms", i, ms);
	return 0;
}

#if defined(CONFIG_REMOTE_UF2_REBOOT)
#include <zephyr/sys/reboot.h>
#include <hal/nrf_power.h>

/* DFU_MAGIC_UF2_RESET in the Adafruit nRF52 bootloader. */
static void uf2_reboot_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	NRF_POWER->GPREGRET = 0x57u;
	sys_reboot(SYS_REBOOT_COLD);
}
static K_WORK_DELAYABLE_DEFINE(uf2_reboot_work, uf2_reboot_fn);

static int cmd_uf2(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "rebooting into the UF2 bootloader");
	(void)k_work_schedule(&uf2_reboot_work, K_MSEC(200));
	return 0;
}
SHELL_SUBCMD_ADD((rm), uf2, NULL, "reboot into the UF2 bootloader", cmd_uf2, 1, 0);
#endif

SHELL_SUBCMD_ADD((rm), status, NULL, "pairing, session, counters", cmd_status, 1, 0);
SHELL_SUBCMD_ADD((rm), pair, NULL, "[device type, hex] [app]: pair in a component's window",
		 cmd_pair, 1, 2);
#if defined(CONFIG_REMOTE_MULTI)
SHELL_SUBCMD_ADD((rm), forget, NULL, "[pairing]: forget one pairing, or all", cmd_forget, 1, 1);
#else
SHELL_SUBCMD_ADD((rm), forget, NULL, "forget the pairing", cmd_forget, 1, 0);
#endif
SHELL_SUBCMD_ADD((rm), press, NULL, "<control> [ms]: press a control (default 80 ms)",
		 cmd_press, 2, 1);

SHELL_SUBCMD_SET_CREATE(rm_cmds, (rm));
SHELL_CMD_REGISTER(rm, &rm_cmds, "Equipment Component remote", NULL);
