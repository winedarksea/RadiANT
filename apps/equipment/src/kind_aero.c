/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_aero.c - the active aero element (kind 4, device type 0x64) on
 * apps/equipment: the board half of radiant/src/profiles/radiant_act_aero.c
 * (docs/radiant-future-components.md section 4).
 *
 * Provenance: this project's own specification; no ANT+ document was read
 * for it. The speed sensor is decoded by radiant_profile_bsc.c, this
 * project's own calculator.
 *
 * The element is built from Kconfig (src/Kconfig.kind_aero): listed
 * positions or a continuous range, feedback, element type, motion times,
 * fallback and lock positions, input records. Its overlays are the
 * reference devices of section 6: aero_helmet_vent.conf (device 3) and
 * aero_panel.conf (device 4).
 *
 * The mechanism is simulated: the position follows the request at the
 * declared motion times (the reference model's motion, in the protocol
 * ops), so the element completes its procedures, locks, re-locks after a
 * restart and answers on both radios with no hardware. The shell is its own
 * panel and its inputs:
 *
 *   eq aero                       position, request, mode, lock
 *   eq aero move <0-100>          its own control (the rider's rank: an
 *                                 override of automation)
 *   eq aero lock                  its own lock control (the lock motion)
 *   eq aero mode <manual|auto>    its own mode switch
 *   eq aero speed <0.01 m/s>      the wheel speed, as if heard (quantity 1)
 *   eq aero auto <0-100> [why]    an automatic change (the four guards)
 *   eq aero jam                   the mechanism jams (a fault, never cleared)
 *
 * With CONFIG_EQUIPMENT_AERO_SAMPLE_AUTOMATION the sample automation runs
 * every 100 ms (the owner's ruling: about 100 ms is plenty for aero). With
 * CONFIG_EQUIPMENT_AERO_SPEED_SENSOR a second ANT channel listens to one
 * speed sensor directly (2.13) and feeds its wheel speed in. With
 * CONFIG_EQUIPMENT_BLE the GATT service gets the Aero Element Data
 * characteristic (0x0140): read, and notified when it changes.
 */
#if defined(CONFIG_EQUIPMENT_KIND_AERO)

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>

#include <radiant/radiant_act_aero.h>

#include "eq_app.h"
#include "eq_kind.h"

static struct radiant_act_aero aero;
static struct radiant_act_core *core;

static void aero_config(struct radiant_act_aero_config *ac)
{
	radiant_act_aero_config_defaults(ac);
#if defined(CONFIG_EQUIPMENT_AERO_VENT)
	ac->npositions = 2;
	ac->positions[0].semantic = RADIANT_ACT_AERO_SEM_CLOSED;
	ac->positions[0].position = 0;
	ac->positions[1].semantic = RADIANT_ACT_AERO_SEM_OPEN;
	ac->positions[1].position = 100;
#else
	ac->npositions = 0;
	ac->resolution = CONFIG_EQUIPMENT_AERO_RESOLUTION;
#endif
	ac->feedback = CONFIG_EQUIPMENT_AERO_FEEDBACK;
	ac->element_type = CONFIG_EQUIPMENT_AERO_TYPE;
	ac->home_to_full_ms = CONFIG_EQUIPMENT_AERO_UP_MS;
	ac->full_to_home_ms = CONFIG_EQUIPMENT_AERO_HOME_MS;
	ac->fallback_position = CONFIG_EQUIPMENT_AERO_FALLBACK;
	ac->lock_position = CONFIG_EQUIPMENT_AERO_LOCK;
	ac->rises = CONFIG_EQUIPMENT_AERO_RISES;
	ac->falls = CONFIG_EQUIPMENT_AERO_FALLS;
	ac->input_records = IS_ENABLED(CONFIG_EQUIPMENT_AERO_INPUT_RECORDS);
	ac->power_loss_moves_to = 0xFFu;   /* stays where it is unpowered */
}

static void configure(struct radiant_act_config *cfg)
{
	struct radiant_act_aero_config ac;

	aero_config(&ac);
	radiant_act_aero_configure(&ac, cfg);
	/* the element's state before the core starts (its kind_state) */
	radiant_act_aero_init(&aero, &ac);
}

/* ── The sample automation (every 100 ms) ───────────────────────────────── */

#if defined(CONFIG_EQUIPMENT_AERO_SAMPLE_AUTOMATION)
static struct radiant_act_aero_sample sample;

static void auto_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(auto_work, auto_fn);

static void auto_fn(struct k_work *w)
{
	struct eq_glue *g;
	bool moved;

	ARG_UNUSED(w);
	g = eq_lock();
	moved = radiant_act_aero_sample_run(&sample, &g->core, eq_now());
	eq_unlock();
	if (moved) {
		eq_kick();
	}
	(void)k_work_reschedule(&auto_work, K_MSEC(100));
}
#endif

/* ── One ANT+ speed sensor, heard directly (2.13) ───────────────────────── */

#if defined(CONFIG_EQUIPMENT_AERO_SPEED_SENSOR)
#include <radiant/radiant_ant.h>
#include <radiant/radiant_profile_bsc.h>
#include <radiant/radiant_wire.h>

#define SPD_CH 1u
#if defined(CONFIG_EQUIPMENT_AERO_SPEED_COMBINED)
#define SPD_TYPE   RADIANT_PROFILE_BSC_DEVICE_TYPE_COMBINED
#define SPD_PERIOD RADIANT_PROFILE_BSC_PERIOD_COMBINED
#else
#define SPD_TYPE   RADIANT_PROFILE_BSC_DEVICE_TYPE_SPEED
#define SPD_PERIOD RADIANT_PROFILE_BSC_PERIOD_SPEED
#endif

struct spd_frame {
	uint8_t body[8];
	bool closed;            /* the channel closed: open it again */
};

K_MSGQ_DEFINE(spd_q, sizeof(struct spd_frame), 8, 4);
static struct radiant_profile_bsc_calc spd_calc;
static uint32_t spd_frames;
static uint32_t spd_dropped;
static int spd_rc;              /* the last open's result */

static int spd_open(void)
{
	int rc;

	rc = radiant_ant_channel_assign(SPD_CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u);
	if (rc == 0) {
		rc = radiant_ant_channel_id_set(SPD_CH, CONFIG_EQUIPMENT_AERO_SPEED_DEVNUM,
						SPD_TYPE, 0u);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(SPD_CH, SPD_PERIOD);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(SPD_CH, EQ_RF_CHANNEL);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_search_timeout_set(SPD_CH, 0xFFu);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_open(SPD_CH);
	}
	spd_rc = rc;
	return rc;
}

/* Open (again): a refusal retries every 5 s, so the input never stays dead
 * (its records go stale meanwhile and the guards fall back, 4.6). */
static void spd_open_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(spd_open_work, spd_open_fn);

static void spd_open_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	if (spd_open() != 0) {
		(void)k_work_reschedule(&spd_open_work, K_SECONDS(5));
	}
}

static void spd_fn(struct k_work *w)
{
	struct spd_frame f;

	ARG_UNUSED(w);
	while (k_msgq_get(&spd_q, &f, K_NO_WAIT) == 0) {
		struct radiant_profile_bsc_event cad, spd;
		struct radiant_profile_bsc_result r;
		struct eq_glue *g;
		int rc;

		if (f.closed) {
			(void)k_work_reschedule(&spd_open_work, K_NO_WAIT);
			continue;
		}
#if defined(CONFIG_EQUIPMENT_AERO_SPEED_COMBINED)
		rc = radiant_profile_bsc_decode_combined(f.body, &cad, &spd);
#else
		ARG_UNUSED(cad);
		rc = radiant_profile_bsc_decode_event(f.body, &spd);
#endif
		if (rc != 0) {
			continue;
		}
		rc = radiant_profile_bsc_calc_update(&spd_calc, &spd, k_uptime_get_32(),
						     RADIANT_PROFILE_BSC_KIND_SPEED,
						     CONFIG_EQUIPMENT_AERO_WHEEL_MM, &r);
		if (rc == RADIANT_PROFILE_BSC_BASELINE || rc < 0) {
			continue;       /* no value yet */
		}
		spd_frames++;
		g = eq_lock();
		/* mm/s to the dictionary's 0.01 m/s; heard now (age 0) */
		(void)radiant_act_aero_hear_input(&g->core, eq_now(),
						  RADIANT_ACT_AERO_Q_WHEEL_SPEED,
						  (uint16_t)(r.value / 10u),
						  RADIANT_ACT_AERO_SRC_HEARD, 0, true);
		eq_unlock();
	}
}

static K_WORK_DEFINE(spd_work, spd_fn);

static bool ant_message(const struct radiant_ant_msg *msg)
{
	struct spd_frame f = { 0 };

	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID) {
		if (msg->len < RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE ||
		    msg->data[0] != SPD_CH) {
			return false;
		}
		if (msg->data[1] == RADIANT_WIRE_MESG_EVENT_ID &&
		    msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			f.closed = true;
		} else {
			return true;    /* the channel's other events */
		}
	} else if (msg->len >= 9u &&
		   (msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK) == SPD_CH) {
		if (msg->id != RADIANT_WIRE_MESG_BROADCAST_DATA_ID) {
			return true;
		}
		memcpy(f.body, &msg->data[1], 8u);
	} else {
		return false;
	}
	if (k_msgq_put(&spd_q, &f, K_NO_WAIT) != 0) {
		spd_dropped++;
	}
	(void)k_work_submit(&spd_work);
	return true;
}

static void ant_opened(void)
{
	radiant_profile_bsc_calc_init(&spd_calc, 0);
	(void)k_work_reschedule(&spd_open_work, K_NO_WAIT);
}
#define AERO_ANT_OPENED  ant_opened
#define AERO_ANT_MESSAGE ant_message
#else
#define AERO_ANT_OPENED  NULL
#define AERO_ANT_MESSAGE NULL
#endif /* CONFIG_EQUIPMENT_AERO_SPEED_SENSOR */

/* ── BLE: Aero Element Data (0x0140) ────────────────────────────────────── */

#if defined(CONFIG_EQUIPMENT_BLE)
#include <radiant/radiant_ble_ecomp.h>

/* Read under the service's lock, which is the app's core lock. */
static int ble_data(void *user, uint8_t which, uint8_t *out, size_t cap)
{
	ARG_UNUSED(user);
	if (which != 0u || core == NULL) {
		return 0;
	}
	return radiant_act_aero_data(core, out, cap);
}

static const struct radiant_ble_ecomp_kind aero_ble = { .data = ble_data };

/* Aero Element Data notified when it changed. */
static void data_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(data_work, data_fn);

static void data_fn(struct k_work *w)
{
	static uint8_t last[RADIANT_ACT_AERO_DATA_MAX];
	static int last_n;
	uint8_t v[RADIANT_ACT_AERO_DATA_MAX];
	struct eq_glue *g;
	int n;

	ARG_UNUSED(w);
	g = eq_lock();
	n = g->core.cfg.has_ble ? radiant_act_aero_data(&g->core, v, sizeof(v)) : 0;
	eq_unlock();
	if (n > 0 && (n != last_n || memcmp(v, last, (size_t)n) != 0)) {
		if (radiant_ble_ecomp_svc_notify_data(0, v, (size_t)n) == 0) {
			memcpy(last, v, (size_t)n);
			last_n = n;
		}
	}
	(void)k_work_reschedule(&data_work, K_MSEC(CONFIG_EQUIPMENT_AERO_DATA_MS));
}
#define AERO_BLE (&aero_ble)
#else
#define AERO_BLE NULL
#endif /* CONFIG_EQUIPMENT_BLE */

/* Under the app's core lock, the lock record restored: a locked element
 * re-locks now (4.5). */
static int init(struct radiant_act_core *c)
{
	core = c;
	radiant_act_aero_restart(c, eq_now());
#if defined(CONFIG_EQUIPMENT_AERO_SAMPLE_AUTOMATION)
	radiant_act_aero_sample_init(&sample, CONFIG_EQUIPMENT_AERO_DEPLOY_CMS,
				     CONFIG_EQUIPMENT_AERO_STOW_CMS,
				     CONFIG_EQUIPMENT_AERO_DEPLOYED,
				     CONFIG_EQUIPMENT_AERO_STOWED);
	(void)k_work_reschedule(&auto_work, K_MSEC(100));
#endif
#if defined(CONFIG_EQUIPMENT_BLE)
	(void)k_work_reschedule(&data_work, K_MSEC(CONFIG_EQUIPMENT_AERO_DATA_MS));
#endif
	return 0;
}

const struct eq_kind eq_kind = {
	.name = "aero",
	.kind = RADIANT_ACT_KIND_AERO,
	.device_type = RADIANT_ACT_AERO_DEVICE_TYPE,
	.ops = &radiant_act_aero_ops,
	.state = &aero,
	.configure = configure,
	.init = init,
	.ble = AERO_BLE,
	.ant_opened = AERO_ANT_OPENED,
	.ant_message = AERO_ANT_MESSAGE,
};

#if defined(CONFIG_EQUIPMENT_SHELL)
#include <zephyr/shell/shell.h>

static int number_arg(const struct shell *sh, const char *s, long max,
		      long *out)
{
	char *end;
	long v = strtol(s, &end, 0);

	if (end == s || *end != '\0' || v < 0 || v > max) {
		shell_error(sh, "a number 0-%ld", max);
		return -EINVAL;
	}
	*out = v;
	return 0;
}

static int cmd_aero(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_aero_page1 p;
	struct eq_glue *g;
	uint8_t ninputs;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	radiant_act_aero_page1_now(&g->core, &p);
	ninputs = aero.ninputs;
	eq_unlock();
	shell_print(sh, "aero: position %u %% (basis %u)%s, requested %u, mode %u%s%s%s, "
		    "lock %u, last state %u, reason %u, inputs %u",
		    p.position, p.basis, p.moving ? " moving" : "", p.requested, p.mode,
		    p.override ? ", override" : "", p.at_fallback ? ", at fallback" : "",
		    p.fault ? ", fault" : "", p.lock, p.last_state, p.decision_reason,
		    ninputs);
#if defined(CONFIG_EQUIPMENT_AERO_SPEED_SENSOR)
	shell_print(sh, "speed sensor: channel %s (0x%02x), %u values, %u dropped",
		    spd_rc == 0 ? "open" : "refused", spd_rc, spd_frames, spd_dropped);
#endif
	return 0;
}

static int cmd_move(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_proc *p;
	struct eq_glue *g;
	long pct;
	uint8_t state = 0, reason = 0;

	ARG_UNUSED(argc);
	if (number_arg(sh, argv[1], 100, &pct) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	p = radiant_act_aero_local_move(&g->core, eq_now(), (uint8_t)pct);
	if (p != NULL) {
		state = p->state;
		reason = p->reason;
	}
	eq_unlock();
	eq_kick();
	if (p == NULL) {
		shell_print(sh, "own control: refused (locked, low battery, a fault)");
	} else {
		shell_print(sh, "own control: %ld %%, state %u reason %u", pct, state,
			    reason);
	}
	return 0;
}

static int cmd_lock(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;

	ARG_UNUSED(sh);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	radiant_act_aero_lock_local(&g->core, eq_now());
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_mode(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint8_t mode;
	bool ok;

	ARG_UNUSED(argc);
	if (strcmp(argv[1], "auto") == 0) {
		mode = RADIANT_ACT_MODE_AUTOMATIC;
	} else if (strcmp(argv[1], "manual") == 0) {
		mode = RADIANT_ACT_MODE_MANUAL;
	} else {
		shell_error(sh, "manual or auto");
		return -EINVAL;
	}
	g = eq_lock();
	g->core.now = eq_now();
	ok = radiant_act_set_mode(&g->core, mode, RADIANT_ACT_LOCAL,
				  RADIANT_ACT_CR_NONE);
	eq_unlock();
	eq_kick();
	shell_print(sh, "mode %s: %s", argv[1], ok ? "set" : "refused");
	return 0;
}

static int cmd_speed(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	long cms;

	ARG_UNUSED(argc);
	if (number_arg(sh, argv[1], 65533, &cms) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	(void)radiant_act_aero_hear_input(&g->core, eq_now(),
					  RADIANT_ACT_AERO_Q_WHEEL_SPEED, (uint16_t)cms,
					  RADIANT_ACT_AERO_SRC_HEARD, 0, true);
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_auto(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	long pct;
	long why = RADIANT_ACT_AERO_DR_SPEED;
	bool ok;

	if (number_arg(sh, argv[1], 100, &pct) != 0) {
		return -EINVAL;
	}
	if (argc > 2 && number_arg(sh, argv[2], 255, &why) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	ok = radiant_act_aero_automatic(&g->core, eq_now(), (uint8_t)pct, (uint8_t)why,
					-1);
	eq_unlock();
	eq_kick();
	shell_print(sh, "automatic change to %ld %%: %s", pct,
		    ok ? "taken" : "refused (not automatic, locked, an override, or a guard)");
	return 0;
}

static int cmd_jam(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;

	ARG_UNUSED(sh);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	radiant_act_aero_jam(&g->core, eq_now());
	eq_unlock();
	eq_kick();
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(aero_cmds,
	SHELL_CMD_ARG(move, NULL, "<0-100>: the element's own control", cmd_move, 2, 0),
	SHELL_CMD_ARG(lock, NULL, "the element's own lock control", cmd_lock, 1, 0),
	SHELL_CMD_ARG(mode, NULL, "<manual|auto>: its own mode switch", cmd_mode, 2, 0),
	SHELL_CMD_ARG(speed, NULL, "<0.01 m/s>: the wheel speed, as heard", cmd_speed,
		      2, 0),
	SHELL_CMD_ARG(auto, NULL, "<0-100> [reason]: an automatic change", cmd_auto,
		      2, 1),
	SHELL_CMD_ARG(jam, NULL, "the mechanism jams", cmd_jam, 1, 0),
	SHELL_SUBCMD_SET_END);
SHELL_SUBCMD_ADD((eq), aero, &aero_cmds, "the aero element: position, lock, mode",
		 cmd_aero, 1, 0);
#endif /* CONFIG_EQUIPMENT_SHELL */

#endif /* CONFIG_EQUIPMENT_KIND_AERO */
