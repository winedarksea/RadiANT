/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_shell.c - the `eq` shell: status, the pairing window, sessions and
 * faults. A kind adds its own subcommands with
 * SHELL_SUBCMD_ADD((eq), <name>, ...) in its kind_<x>.c.
 *
 * Provenance: this project's own code.
 */
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "eq_app.h"

static const char *const role_names[] = {
	"rider", "coordinator", "head unit", "config app", "service", "observer",
};

static const char *role_name(uint8_t role)
{
	return role < ARRAY_SIZE(role_names) ? role_names[role] : "?";
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	const struct eq_radio_counts *rc = eq_radio_counts();
	struct eq_glue *g;
	int64_t now = eq_now();

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	shell_print(sh, "kind %s (%u) device type 0x%02x #%u", g->kind->name, g->kind->kind,
		    g->core.device_type, eq_devnum());
	shell_print(sh, "radios: RadiANT %s, BLE %s; period %u%s, every %u%s",
		    g->core.cfg.has_radiant ? "on" : "off", g->core.cfg.has_ble ? "on" : "off",
		    g->period, g->grid ? " (standby grid)" : "", g->every,
		    radiant_act_standby(&g->core) ? ", standby" : "");
	shell_print(sh, "session %08x%s, mode %u, %slocked, slots %u/%u, faults %u",
		    g->core.session_id, rc->resumed ? " (resumed)" : "", g->core.mode,
		    g->core.locked ? "" : "un", radiant_act_used_slots(&g->core),
		    g->core.cfg.table_size, g->core.nfaults);
	if (g->core.window != RADIANT_ACT_WINDOW_CLOSED) {
		shell_print(sh, "window %s open, %lld ms left",
			    g->core.window == RADIANT_ACT_WINDOW_REMOTE ? "remote" : "app",
			    (long long)(g->core.window_until - now));
	} else {
		shell_print(sh, "window closed");
	}
	shell_print(sh, "core: slots %u messages %u tagged %u left out %u; rx bursts %u frames "
		    "%u broken %u ran %u; dropped pages %u",
		    g->n.slots, g->n.messages, g->n.tagged, g->n.left_out, g->n.rx_bursts,
		    g->n.rx_frames, g->n.rx_broken, g->n.rx_ran, g->core.dropped);
	eq_unlock();
	shell_print(sh, "radio: slot events %u loaded %u refused %u queue full %u every set %u; "
		    "store failures %u",
		    rc->slot_events, rc->loaded, rc->load_refused, rc->queue_full, rc->every_set,
#if defined(CONFIG_EQUIPMENT_SETTINGS)
		    eq_store_failures()
#else
		    0u
#endif
	);
	return 0;
}

static int cmd_pair(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t window = RADIANT_ACT_WINDOW_REMOTE;
	struct eq_glue *g;
	int rc;

	if (argc > 1) {
		if (strcmp(argv[1], "app") == 0) {
			window = RADIANT_ACT_WINDOW_APP;
		} else if (strcmp(argv[1], "remote") != 0) {
			shell_error(sh, "remote|app");
			return -EINVAL;
		}
	}
	g = eq_lock();
	/* RADIANT_ACT_LOCAL: opened at the component, which confirms it is
	 * stationary (section 28.1). */
	rc = radiant_act_open_window(&g->core, eq_now(), window, RADIANT_ACT_LOCAL);
	eq_unlock();
	eq_kick();
	if (rc != 0) {
		shell_error(sh, "window refused (%d)", rc);
		return rc;
	}
	shell_print(sh, "%s window open for %u s", window == RADIANT_ACT_WINDOW_APP ? "app" : "remote",
		    RADIANT_ACT_WINDOW_MS / 1000u);
	return 0;
}

static int cmd_sessions(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	for (uint8_t i = 0; i < g->core.cfg.table_size; i++) {
		const struct radiant_act_slot *s = &g->core.slots[i];

		if (!s->used) {
			continue;
		}
		shell_print(sh, "slot %u: %s, %s, route %u%s%s, session %s, last %s%u, desc rev %s%u, "
			    "failed tags %u",
			    i, role_name(s->role),
			    s->transport == RADIANT_ACT_TRANSPORT_RADIANT ? "RadiANT" : "BLE",
			    s->route, s->pending ? ", pending" : "", s->has_key ? ", keyed" : "",
			    s->session_active ? "active" : "idle", s->has_last_counter ? "" : "-",
			    s->last_counter, s->has_desc_rev ? "" : "-", s->desc_rev, s->failed_tags);
	}
	shell_print(sh, "%u of %u slots used", radiant_act_used_slots(&g->core),
		    g->core.cfg.table_size);
	eq_unlock();
	return 0;
}

static int cmd_faults(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g = eq_lock();

	if (argc > 1 && strcmp(argv[1], "clear") == 0) {
		radiant_act_clear_faults(&g->core);
	} else if (argc > 4 && strcmp(argv[1], "raise") == 0) {
		/* A bench fault: severity, part, failure (section 12.17). */
		struct radiant_act_fault f = {
			.severity = (uint8_t)strtoul(argv[2], NULL, 0),
			.part = (uint8_t)strtoul(argv[3], NULL, 0),
			.failure = (uint8_t)strtoul(argv[4], NULL, 0),
			.maker_code = 0xFF,
		};

		radiant_act_raise_fault(&g->core, &f, false);
	}
	for (uint8_t i = 0; i < g->core.nfaults; i++) {
		const struct radiant_act_fault *f = &g->core.faults[i];

		shell_print(sh, "fault %u: severity %u part %u failure %u maker %u", i, f->severity,
			    f->part, f->failure, f->maker_code);
	}
	shell_print(sh, "%u fault(s), fault bit %d", g->core.nfaults,
		    radiant_act_fault_bit(&g->core));
	eq_unlock();
	eq_kick();
	return 0;
}

#if defined(CONFIG_EQUIPMENT_UF2_REBOOT)
#include <zephyr/sys/reboot.h>
#include <hal/nrf_power.h>

/* DFU_MAGIC_UF2_RESET in the Adafruit nRF52 bootloader: it reads GPREGRET
 * at reset and stays in UF2 mode. */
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
SHELL_SUBCMD_ADD((eq), uf2, NULL, "reboot into the UF2 bootloader", cmd_uf2, 1, 0);
#endif

SHELL_SUBCMD_ADD((eq), status, NULL, "kind, radios, session, window, counters", cmd_status, 1, 0);
SHELL_SUBCMD_ADD((eq), pair, NULL, "[remote|app]: open a pairing window (60 s)", cmd_pair, 1, 1);
SHELL_SUBCMD_ADD((eq), sessions, NULL, "the controller slots", cmd_sessions, 1, 0);
SHELL_SUBCMD_ADD((eq), faults, NULL, "[clear | raise <severity> <part> <failure>]", cmd_faults,
		 1, 4);

SHELL_SUBCMD_SET_CREATE(eq_cmds, (eq));
SHELL_CMD_REGISTER(eq, &eq_cmds, "Equipment Component", NULL);
