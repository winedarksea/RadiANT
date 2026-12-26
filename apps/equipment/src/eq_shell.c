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

#if defined(CONFIG_EQUIPMENT_BLE)
#include <radiant/radiant_ble_adv.h>
#endif

#include "app_restart.h"
#include "eq_app.h"

static const char *const role_names[] = {
	"rider", "coordinator", "head unit", "config app", "service", "observer",
};

static const char *role_name(uint8_t role)
{
	return role < ARRAY_SIZE(role_names) ? role_names[role] : "?";
}

/*
 * Every command copies what it shows under eq_lock() and prints after
 * eq_unlock(). shell_print() blocks while the console's host does not read
 * (a USB CDC port closed mid-output), and the radio's thread takes the same
 * lock for every slot: a print under it froze the component, still sending
 * its last page 1 and answering nothing (bench 2026-12-21, fan Feather).
 */
static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	const struct eq_radio_counts *rc = eq_radio_counts();
	struct eq_glue *g;
	int64_t now = eq_now();
	struct eq_glue_counts n;
	const char *kname;
	uint8_t kkind, device_type, mode, window, nfaults, table_size, used;
	uint16_t period;
	uint8_t every;
	bool radiant_on, ble_on, grid, standby, locked;
	uint32_t session_id;
	int64_t window_until;
	uint32_t dropped;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!app_restart_shell_status(sh)) {
		return 0;
	}
	g = eq_lock();
	kname = g->kind->name;
	kkind = g->kind->kind;
	device_type = g->core.device_type;
	radiant_on = g->core.cfg.has_radiant;
	ble_on = g->core.cfg.has_ble;
	period = g->period;
	grid = g->grid;
	every = g->every;
	standby = radiant_act_standby(&g->core);
	session_id = g->core.session_id;
	mode = g->core.mode;
	locked = g->core.locked;
	used = radiant_act_used_slots(&g->core);
	table_size = g->core.cfg.table_size;
	nfaults = g->core.nfaults;
	window = g->core.window;
	window_until = g->core.window_until;
	n = g->n;
	dropped = g->core.dropped;
	eq_unlock();

	shell_print(sh, "kind %s (%u) device type 0x%02x #%u", kname, kkind, device_type,
		    eq_devnum());
	shell_print(sh, "radios: RadiANT %s, BLE %s%s; period %u%s, every %u%s",
		    radiant_on ? "on" : "off", ble_on ? "on" : "off",
#if defined(CONFIG_EQUIPMENT_BLE)
		    radiant_ble_adv_is_active() ? ", advertising" : "",
#else
		    "",
#endif
		    period,
		    grid ? " (standby grid)" : "", every, standby ? ", standby" : "");
	shell_print(sh, "session %08x%s, mode %u, %slocked, slots %u/%u, faults %u",
		    session_id, rc->resumed ? " (resumed)" : "", mode, locked ? "" : "un",
		    used, table_size, nfaults);
	if (window != RADIANT_ACT_WINDOW_CLOSED) {
		shell_print(sh, "window %s open, %lld ms left",
			    window == RADIANT_ACT_WINDOW_REMOTE ? "remote" : "app",
			    (long long)(window_until - now));
	} else {
		shell_print(sh, "window closed");
	}
	shell_print(sh, "core: slots %u messages %u tagged %u resent %u left out %u; rx bursts "
		    "%u frames %u broken %u ran %u; dropped pages %u",
		    n.slots, n.messages, n.tagged, n.resent, n.left_out, n.rx_bursts,
		    n.rx_frames, n.rx_broken, n.rx_ran, dropped);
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

/* The 15 s hold of the button: every pairing goes (eq_reset.c). */
static int cmd_forget(const struct shell *sh, size_t argc, char **argv)
{
	int rc;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	/* held back after crashes: the reset would wait for the core with the
	 * system work queue, and find it not started */
	if (!app_restart_shell_status(sh)) {
		return -EAGAIN;
	}
	rc = eq_reset(false);
	if (rc == -EBUSY) {
		shell_error(sh, "refused: in use (moving, or a sensor says active)");
	} else if (rc != 0) {
		shell_error(sh, "failed (%d): see the log", rc);
	} else {
		shell_print(sh, "every pairing removed");
	}
	return rc;
}

static int cmd_sessions(const struct shell *sh, size_t argc, char **argv)
{
	struct row {
		uint8_t i, role, route, desc_rev;
		bool radiant, pending, keyed, active, has_last, has_desc, heard;
		uint32_t last, failed_tags;
	} rows[RADIANT_ACT_SLOTS];
	uint8_t nrows = 0u;
	uint8_t used;
	uint8_t table_size;
	struct eq_glue *g;
	int64_t loss = 0, t = 0;
	uint32_t silent;
	bool ran;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	table_size = g->core.cfg.table_size;
	(void)radiant_act_param(&g->core, RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR, &loss);
	(void)radiant_act_param(&g->core, RADIANT_ACT_P_COMM_LOSS_T, &t);
	silent = (uint32_t)((eq_now() - g->core.last_rider_heard) / 1000);
	ran = g->core.comm_loss_acted;
	for (uint8_t i = 0; i < table_size && i < RADIANT_ACT_SLOTS; i++) {
		const struct radiant_act_slot *s = &g->core.slots[i];

		if (!s->used) {
			continue;
		}
		rows[nrows] = (struct row){
			.i = i, .role = s->role, .route = s->route, .desc_rev = s->desc_rev,
			.radiant = s->transport == RADIANT_ACT_TRANSPORT_RADIANT,
			.pending = s->pending, .keyed = s->has_key, .active = s->session_active,
			.has_last = s->has_last_counter, .has_desc = s->has_desc_rev,
			.last = s->last_counter, .failed_tags = s->failed_tags,
			.heard = s->heard && s->role <= RADIANT_ACT_ROLE_HEAD_UNIT,
		};
		nrows++;
	}
	used = radiant_act_used_slots(&g->core);
	eq_unlock();

	for (uint8_t k = 0; k < nrows; k++) {
		const struct row *r = &rows[k];

		shell_print(sh, "slot %u: %s, %s, route %u%s%s, session %s, last %s%u, desc rev %s%u, "
			    "failed tags %u%s",
			    r->i, role_name(r->role), r->radiant ? "RadiANT" : "BLE", r->route,
			    r->pending ? ", pending" : "", r->keyed ? ", keyed" : "",
			    r->active ? "active" : "idle", r->has_last ? "" : "-", r->last,
			    r->has_desc ? "" : "-", r->desc_rev, r->failed_tags,
			    r->heard ? ", can be lost" : "");
	}
	shell_print(sh, "%u of %u slots used", used, table_size);
	if (loss == RADIANT_ACT_COMM_SAFE_AFTER_T) {
		/* counted from power-up, or from the last command of one that may
		 * command motion while riding (section 9) */
		shell_print(sh, "communication loss: safe position after %u s, %u s passed%s",
			    (uint32_t)t, silent, ran ? ", done or waiting for a controller" : "");
	}
	return 0;
}

static int cmd_faults(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_fault faults[RADIANT_ACT_FAULTS_MAX];
	struct eq_glue *g = eq_lock();
	uint8_t nfaults;
	int bit;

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
	nfaults = g->core.nfaults;
	if (nfaults > RADIANT_ACT_FAULTS_MAX) {
		nfaults = RADIANT_ACT_FAULTS_MAX;
	}
	memcpy(faults, g->core.faults, sizeof(faults[0]) * nfaults);
	bit = radiant_act_fault_bit(&g->core);
	eq_unlock();
	eq_kick();
	for (uint8_t i = 0; i < nfaults; i++) {
		const struct radiant_act_fault *f = &faults[i];

		shell_print(sh, "fault %u: severity %u part %u failure %u maker %u", i, f->severity,
			    f->part, f->failure, f->maker_code);
	}
	shell_print(sh, "%u fault(s), fault bit %d", nfaults, bit);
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

#if defined(CONFIG_APP_RESTART_TEST)
SHELL_SUBCMD_ADD((eq), crash, NULL, APP_RESTART_CRASH_HELP, app_restart_shell_crash, 2, 1);
#endif

SHELL_SUBCMD_ADD((eq), status, NULL, "kind, radios, session, window, counters", cmd_status, 1, 0);
SHELL_SUBCMD_ADD((eq), pair, NULL, "[remote|app]: open a pairing window (60 s)", cmd_pair, 1, 1);
SHELL_SUBCMD_ADD((eq), forget, NULL, "remove every pairing, as the button held for 15 s",
		 cmd_forget, 1, 0);
SHELL_SUBCMD_ADD((eq), sessions, NULL, "the controller slots", cmd_sessions, 1, 0);
SHELL_SUBCMD_ADD((eq), faults, NULL, "[clear | raise <severity> <part> <failure>]", cmd_faults,
		 1, 4);

SHELL_SUBCMD_SET_CREATE(eq_cmds, (eq));
SHELL_CMD_REGISTER(eq, &eq_cmds, "Equipment Component", NULL);
