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

#include "app_restart.h"
#include "rm_app.h"

static const char *const state_names[] = {
	"unpaired", "pairing", "joining", "ready", "failed", "leaving",
};

/*
 * The status commands copy what they show under the link mutex and print
 * after unlocking: shell_print() blocks while the console's host does not
 * read (a USB CDC port closed mid-output), and the radio's thread takes the
 * same mutex for every event (as apps/equipment, bench 2026-12-21).
 */
struct link_view {
	uint8_t state;
	uint8_t device_type;
	uint16_t devnum;
	uint8_t slot;
	uint16_t period;        /* the channel's, while it is open */
	uint16_t message_period;
	bool session_known;
	uint32_t session_id;
	uint32_t counter;
	uint32_t counter_end;
	bool has_root;
	uint8_t last_state;
	uint8_t last_reason;
	struct rm_counts n;
};

/* Under the link mutex. */
static void link_view(const struct rm_link *l, struct link_view *v)
{
	v->state = (uint8_t)l->state;
	v->device_type = l->p.device_type;
	v->devnum = l->p.devnum;
	v->slot = l->p.slot;
	v->period = rm_channel_period(&l->p, CONFIG_REMOTE_PERIOD);
	v->message_period = l->p.period;
	v->session_known = l->ctl_ready && l->ctl.have_session;
	v->session_id = l->p.session_id;
	v->counter = l->ctl_ready ? l->ctl.counter : 0u;
	v->counter_end = l->p.counter_end;
	v->has_root = l->p.has_root;
	v->last_state = l->last_state;
	v->last_reason = l->last_reason;
	v->n = l->n;
}

/* Not under the mutex. */
static void print_link(const struct shell *sh, const struct link_view *v)
{
	shell_print(sh, "state %s; component 0x%02x #%u slot %u, period %u "
		    "(messages %u)",
		    state_names[v->state < ARRAY_SIZE(state_names) ? v->state : 0],
		    v->device_type, v->devnum, v->slot, v->period, v->message_period);
	shell_print(sh, "session %s%08x, next counter %u (reserved to %u)%s",
		    v->session_known ? "" : "unknown, last ", v->session_id,
		    v->counter, v->counter_end, v->has_root ? ", root held" : "");
	shell_print(sh, "inputs: presses %u frames %u failed %u expired %u; commands %u, results "
		    "%u (refused %u, last state %u reason %u); session asks %u, dropped %u, "
		    "unanswered %u, repeats %u",
		    v->n.presses, v->n.frames, v->n.failed, v->n.expired, v->n.commands,
		    v->n.results, v->n.refused, v->last_state, v->last_reason, v->n.session_asks,
		    v->n.dropped, v->n.unheard, v->n.repeats);
	shell_print(sh, "presses: %u confirmed, %u unconfirmed, %u given up, %u refused",
		    v->n.confirmed, v->n.unconfirmed, v->n.given_up, v->n.not_run);
}

static void print_radio(const struct shell *sh)
{
	static const char *const ends[] = { "none", "runs", "joined", "failed" };
	const struct rm_radio_counts *rc = rm_radio_counts();
	uint8_t end = (uint8_t)rm_multi_lock()->pair_end;

	rm_unlock();
	shell_print(sh, "newest pairing attempt: %s", ends[end & 3u]);
	shell_print(sh, "radio: %s, opens %u closes %u heard %u excluded %u refused %u queue full %u",
		    rc->open ? "open" : "closed", rc->opens, rc->closes, rc->heard, rc->excluded,
		    rc->refused, rc->queue_full);
#if defined(CONFIG_REMOTE_QUIET_LEVER)
	shell_print(sh, "quiet lever: %u answers left to others", rm_answers_left());
#endif
}

#if defined(CONFIG_REMOTE_MULTI)
static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct link_view links[RM_MULTI_MAX];
	struct link_view fresh = { 0 };
	bool pairing;
	uint8_t gc_type[RM_MULTI_MAX];
	struct {
		uint8_t function;
		uint8_t route_kind;
		uint8_t to;
	} ctrls[RM_CONTROLS_MAX];
	struct rm_multi_counts mn;
	uint8_t nlinks, nctrls;
	struct rm_multi *m;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!app_restart_shell_status(sh)) {
		return 0;
	}
	m = rm_multi_lock();
	nlinks = MIN(m->n, (uint8_t)RM_MULTI_MAX);
	for (uint8_t i = 0; i < nlinks; i++) {
		const struct rm_link *l = rm_multi_at(m, i);

		gc_type[i] = m->r.gc_type[i];
		memset(&links[i], 0, sizeof(links[i])); /* unpaired */
		if (l != NULL) {
			link_view(l, &links[i]);
		}
	}
	pairing = m->fresh != RM_LINK_NONE;
	if (pairing) {
		link_view(&m->link[m->fresh], &fresh);
	}
	nctrls = MIN(m->ncontrols, (uint8_t)RM_CONTROLS_MAX);
	for (uint8_t c = 0; c < nctrls; c++) {
		ctrls[c].function = m->controls[c].function;
		ctrls[c].route_kind = m->r.route[c];
		ctrls[c].to = rm_multi_route(m, c);
	}
	mn = m->n_;
	rm_unlock();

	for (uint8_t i = 0; i < nlinks; i++) {
		shell_print(sh, "pairing %u (gear changer type %u):", i, gc_type[i]);
		print_link(sh, &links[i]);
	}
	if (pairing) {
		shell_print(sh, "new pairing:");
		print_link(sh, &fresh);
	}
	for (uint8_t c = 0; c < nctrls; c++) {
		shell_print(sh, "control %u fn 0x%02x: route %s -> %u", c, ctrls[c].function,
			    ctrls[c].route_kind == RM_ROUTE_AUTO ? "auto" :
			    ctrls[c].route_kind == RM_ROUTE_NONE ? "none" : "set",
			    ctrls[c].to);
	}
	shell_print(sh, "unrouted %u refused %u learned %u", mn.unrouted, mn.refused,
		    mn.learned);
	print_radio(sh);
	return 0;
}
#else
static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct link_view v;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!app_restart_shell_status(sh)) {
		return 0;
	}
	link_view(rm_lock(), &v);
	rm_unlock();
	print_link(sh, &v);
	print_radio(sh);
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

/* Waits for the component's answer, at most RM_LEAVE_MS, and says which of the
 * two sides has forgotten. */
static void print_left(const struct shell *sh, uint8_t i)
{
	switch (rm_forget_wait(i)) {
	case RM_LEFT_NOTHING:
		shell_print(sh, "pairing %u: there was none", i);
		break;
	case RM_LEFT_FREED:
		shell_print(sh, "pairing %u: forgotten, and the component freed its slot", i);
		break;
	case RM_LEFT_REFUSED:
		shell_print(sh, "pairing %u: forgotten here only; the component refused to "
			    "free its slot", i);
		break;
	case RM_LEFT_UNHEARD:
	default:
		shell_print(sh, "pairing %u: forgotten here; no answer, so the component "
			    "may still keep the slot (hold its button for 15 s, or an app)", i);
		break;
	}
}

#if defined(CONFIG_REMOTE_MULTI)
static int cmd_forget(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		uint8_t i = (uint8_t)strtoul(argv[1], NULL, 0);

		if (i >= CONFIG_REMOTE_LINKS) {
			shell_error(sh, "pairing 0-%u", CONFIG_REMOTE_LINKS - 1);
			return -EINVAL;
		}
		rm_forget_one(i);
		print_left(sh, i);
		return 0;
	}
	rm_forget();
	for (uint8_t i = 0; i < CONFIG_REMOTE_LINKS; i++) {
		print_left(sh, i);
	}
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
	print_left(sh, 0u);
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
	int64_t at;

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
	at = k_uptime_get();
	rm_post_input(i, true);
	(void)k_work_reschedule(&release_work[i], K_MSEC(ms));
	shell_print(sh, "control %u pressed for %u ms, now %lld ms", i, ms, (long long)at);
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

#if defined(CONFIG_APP_RESTART_TEST)
SHELL_SUBCMD_ADD((rm), crash, NULL, APP_RESTART_CRASH_HELP, app_restart_shell_crash, 2, 1);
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
