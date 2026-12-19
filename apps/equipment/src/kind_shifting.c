/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_shifting.c - the gear changer (kind 7, device type 0x67) on
 * apps/equipment: the board half of
 * radiant/src/profiles/radiant_act_shifting.c (docs/radiant-shifting.md).
 *
 * Provenance: this project's own specification; the devices are
 * tools/ec_reference.py's shift-rear-primary (device 3),
 * shift-front-other-maker (device 4) and shift-hub (device 5). No ANT+
 * document was read for it.
 *
 * The mechanism is simulated: a gear takes the declared shift time and
 * completes with the basis *assumed* (the protocol ops' model). On the
 * channel the kind runs the 273/8190 standby grid: 120 Hz awake for 30 min
 * after a wake (a command, a press, `eq gear wake` standing for the
 * optional IMU), then the 4 Hz standby beacon. The shell:
 *
 *   eq gear                        gear, target, count, trim, counters, group
 *   eq gear impact                 an impact release (position unknown)
 *   eq gear auto <gear> [reason]   an automatic shift (mode automatic only)
 *   eq gear protect <mask>         gears the protection refuses (bit n: gear n)
 *   eq gear hear <gear> [age ms]   a member's page 1 heard (front trim, 3.7)
 *   eq gear wake                   a motion wake (the optional IMU)
 *   eq gear link on|off            the in-process front member reachable
 *
 * Device 4 with CONFIG_EQUIPMENT_SHIFTING_LISTEN hears the rear's page 1 on
 * a slave channel (3.7): at 8190 counts, at 273 once it sees a shift, back
 * to 8190 once it loses the rear.
 *
 * With CONFIG_EQUIPMENT_BLE the GATT service gets Gear Changer Data
 * (0x0170): read, and notified when it changes.
 */
#if defined(CONFIG_EQUIPMENT_KIND_SHIFTING)

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>

#include <radiant/radiant_act_shifting.h>

#include "eq_app.h"
#include "eq_kind.h"

static struct radiant_act_shifting gc;
static struct radiant_act_core *core;
static uint32_t protect_mask;

#if defined(CONFIG_EQUIPMENT_SHIFTING_HUB)
static const struct radiant_act_shifting_gear hub_table[] = {
	{ 1, 527 }, { 1, 644 }, { 1, 748 }, { 1, 851 },
	{ 1, 975 }, { 1, 1092 }, { 1, 1218 }, { 1, 1360 },
};
#endif

static void device(struct radiant_act_shifting_config *sc)
{
	radiant_act_shifting_config_defaults(sc);
#if defined(CONFIG_EQUIPMENT_SHIFTING_FRONT)
	sc->type = RADIANT_ACT_SHIFTING_FRONT;
	sc->max_gears = 2;
	sc->gear_count = 2;
	sc->gear = 0;
	sc->trim_steps = 3;
	sc->accepts_routed = true;
	sc->stationary_shift = false;
#elif defined(CONFIG_EQUIPMENT_SHIFTING_HUB)
	sc->type = RADIANT_ACT_SHIFTING_HUB;
	sc->max_gears = 14;
	sc->gear_count = 8;
	sc->gear = 0;
	sc->shift_time_ms = 150;
	sc->stationary_shift = true;
	sc->table = hub_table;
	sc->table_n = ARRAY_SIZE(hub_table);
#else
	sc->type = RADIANT_ACT_SHIFTING_REAR;
	sc->gear_count = 12;
	sc->gear = 4;
	sc->primary = true;
	sc->max_per_command = 3;
	sc->stationary_shift = false;
#endif
}

static bool protect(void *user, uint8_t g)
{
	ARG_UNUSED(user);
	return g < 32u && ((protect_mask >> g) & 1u) != 0u;
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
/* The in-process front member: two gears, a move takes 100 ms. */
static struct sim_front {
	bool reachable;
	uint8_t gear;
	uint32_t n;
	bool moving;
	uint8_t to;
	int64_t t0;
	uint8_t state;
	uint8_t reason;
	uint8_t seen[8];
	size_t seen_len;
	int64_t seen_age;
} front = { .reachable = true };

static bool front_send(void *user, const uint8_t *body, size_t len,
		       int64_t max_age_ms, uint32_t *handle)
{
	struct sim_front *f = user;
	int to = -1;

	if (!f->reachable || len < 1u) {
		return false;
	}
	f->seen_len = MIN(len, sizeof(f->seen));
	memcpy(f->seen, body, f->seen_len);
	f->seen_age = max_age_ms;
	f->n++;
	*handle = f->n;
	switch (body[0]) {
	case RADIANT_ACT_SHIFTING_OP_SHIFT:
		to = len >= 3u ? f->gear + (int8_t)body[2] : -1;
		break;
	case RADIANT_ACT_SHIFTING_OP_TOGGLE:
		to = 1 - f->gear;
		break;
	case RADIANT_ACT_SHIFTING_OP_SET_GEAR:
		to = len >= 2u ? body[1] : -1;
		break;
	default:
		break;
	}
	f->moving = false;
	if (to < 0 || to > 1) {
		f->state = RADIANT_ACT_REJECTED;
		f->reason = RADIANT_ACT_R_OUT_OF_RANGE;
	} else if (to == f->gear) {
		f->state = RADIANT_ACT_COMPLETED;
		f->reason = RADIANT_ACT_BASIS_ALREADY;
	} else {
		f->moving = true;
		f->to = (uint8_t)to;
		f->t0 = eq_now();
		f->state = RADIANT_ACT_EXECUTING;
		f->reason = RADIANT_ACT_R_NONE;
	}
	return true;
}

static bool front_result(void *user, uint32_t handle, uint8_t *state,
			 uint8_t *reason)
{
	struct sim_front *f = user;

	if (handle != f->n) {
		return false;
	}
	if (f->moving && eq_now() - f->t0 >= 100) {
		f->moving = false;
		f->gear = f->to;
		f->state = RADIANT_ACT_COMPLETED;
		f->reason = RADIANT_ACT_BASIS_ASSUMED;
	}
	*state = f->state;
	*reason = f->reason;
	return true;
}

static bool front_retransmit(void *user, uint32_t handle)
{
	struct sim_front *f = user;

	ARG_UNUSED(handle);
	return f->reachable;
}

static const struct radiant_act_shifting_link front_link = {
	.send = front_send,
	.result = front_result,
	.retransmit = front_retransmit,
};
#endif /* CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT */

/* ── Device 4: the rear's page 1, heard directly (3.7) ────────────────── */

#if defined(CONFIG_EQUIPMENT_SHIFTING_LISTEN)
#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

#define LST_CH 1u

enum lst_what { LST_PAGE, LST_LOST, LST_CLOSED };

struct lst_ev {
	uint8_t what;
	uint8_t body[8];
};

K_MSGQ_DEFINE(lst_q, sizeof(struct lst_ev), 8, 4);
static uint16_t lst_period;      /* the period open (0: not open) */
static uint16_t lst_want = RADIANT_ACT_PERIOD_STANDBY;
static int lst_last_count = -1;  /* the rear's last shift count heard */
static uint32_t lst_heard;
static uint32_t lst_dropped;
static int lst_rc;

static void lst_open_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(lst_open_work, lst_open_fn);

static void lst_open_fn(struct k_work *w)
{
	int rc;

	ARG_UNUSED(w);
	(void)radiant_ant_channel_unassign(LST_CH);
	rc = radiant_ant_channel_assign(LST_CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE,
					0u, 0u);
	if (rc == 0) {
		rc = radiant_ant_channel_id_set(LST_CH,
						CONFIG_EQUIPMENT_SHIFTING_REAR_DEVNUM,
						RADIANT_ACT_SHIFTING_DEVICE_TYPE,
						EQ_TRANS_TYPE);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(LST_CH, lst_want);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(LST_CH, EQ_RF_CHANNEL);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_search_timeout_set(LST_CH, 0xFFu);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_open(LST_CH);
	}
	lst_rc = rc;
	if (rc == 0) {
		lst_period = lst_want;
	} else {
		lst_period = 0;
		(void)k_work_reschedule(&lst_open_work, K_SECONDS(5));
	}
}

/* A change of period: close; the reopen follows EVENT_CHANNEL_CLOSED. */
static void lst_follow(uint16_t period)
{
	lst_want = period;
	if (lst_period != 0u && lst_period != period) {
		(void)radiant_ant_channel_close(LST_CH);
	}
}

static void lst_fn(struct k_work *w)
{
	struct lst_ev e;

	ARG_UNUSED(w);
	while (k_msgq_get(&lst_q, &e, K_NO_WAIT) == 0) {
		struct eq_glue *g;
		int count;

		switch (e.what) {
		case LST_CLOSED:
			lst_period = 0;
			(void)k_work_reschedule(&lst_open_work, K_NO_WAIT);
			break;
		case LST_LOST:
			lst_last_count = -1;
			lst_follow(RADIANT_ACT_PERIOD_STANDBY);
			break;
		default:
			if (e.body[0] != 1u) {
				break;           /* only page 1 carries the gear */
			}
			lst_heard++;
			g = eq_lock();
			radiant_act_shifting_hear_member(&g->core, eq_now(), e.body,
							 0);
			eq_unlock();
			count = e.body[6] & 0x0F;
			if (lst_last_count >= 0 && count != lst_last_count) {
				lst_follow(273u);   /* it shifted: awake */
			}
			lst_last_count = count;
			break;
		}
	}
}

static K_WORK_DEFINE(lst_work, lst_fn);

static bool ant_message(const struct radiant_ant_msg *msg)
{
	struct lst_ev e = { 0 };

	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID) {
		if (msg->len < RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE ||
		    msg->data[0] != LST_CH) {
			return false;
		}
		if (msg->data[1] != RADIANT_WIRE_MESG_EVENT_ID) {
			return true;
		}
		if (msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			e.what = LST_CLOSED;
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH) {
			e.what = LST_LOST;
		} else {
			return true;
		}
	} else if (msg->len >= 9u &&
		   (msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK) == LST_CH) {
		if (msg->id != RADIANT_WIRE_MESG_BROADCAST_DATA_ID) {
			return true;
		}
		e.what = LST_PAGE;
		memcpy(e.body, &msg->data[1], 8u);
	} else {
		return false;
	}
	if (k_msgq_put(&lst_q, &e, K_NO_WAIT) != 0) {
		lst_dropped++;
	}
	(void)k_work_submit(&lst_work);
	return true;
}

static void ant_opened(void)
{
	(void)k_work_reschedule(&lst_open_work, K_NO_WAIT);
}
#define GC_ANT_OPENED  ant_opened
#define GC_ANT_MESSAGE ant_message
#else
#define GC_ANT_OPENED  NULL
#define GC_ANT_MESSAGE NULL
#endif /* CONFIG_EQUIPMENT_SHIFTING_LISTEN */

#if defined(CONFIG_EQUIPMENT_BLE)
#include <radiant/radiant_ble_ecomp.h>

/* Read under the service's lock, which is the app's core lock. */
static int ble_data(void *user, uint8_t which, uint8_t *out, size_t cap)
{
	ARG_UNUSED(user);
	if (which != 0u || core == NULL) {
		return 0;
	}
	return radiant_act_shifting_data(core, out, cap);
}

static const struct radiant_ble_ecomp_kind gc_ble = { .data = ble_data };

/* Gear Changer Data notified when it changed: the kind's notify hook (under
 * the core lock) schedules this; it reads the value under the lock and
 * notifies outside it, at most every CONFIG_EQUIPMENT_SHIFTING_DATA_MS. */
static void data_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(data_work, data_fn);

static void data_fn(struct k_work *w)
{
	static uint8_t last[RADIANT_ACT_SHIFTING_DATA_MAX];
	static int last_n;
	static int64_t last_t = -CONFIG_EQUIPMENT_SHIFTING_DATA_MS;
	uint8_t v[RADIANT_ACT_SHIFTING_DATA_MAX];
	struct eq_glue *g;
	int64_t now = k_uptime_get();
	int n;

	ARG_UNUSED(w);
	if (now - last_t < CONFIG_EQUIPMENT_SHIFTING_DATA_MS) {
		(void)k_work_reschedule(&data_work,
					K_MSEC(CONFIG_EQUIPMENT_SHIFTING_DATA_MS -
					       (now - last_t)));
		return;
	}
	g = eq_lock();
	n = g->core.cfg.has_ble
		    ? radiant_act_shifting_data(&g->core, v, sizeof(v))
		    : 0;
	eq_unlock();
	if (n > 0 && (n != last_n || memcmp(v, last, (size_t)n) != 0) &&
	    radiant_ble_ecomp_svc_notify_data(0, v, (size_t)n) == 0) {
		memcpy(last, v, (size_t)n);
		last_n = n;
		last_t = now;
	}
}

static void notify(void *user, const uint8_t *v, size_t len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(v);
	ARG_UNUSED(len);
	(void)k_work_schedule(&data_work, K_NO_WAIT);
}
#define GC_BLE (&gc_ble)
#else
#define GC_BLE NULL
#endif /* CONFIG_EQUIPMENT_BLE */

static void configure(struct radiant_act_config *cfg)
{
	struct radiant_act_shifting_config sc;

	device(&sc);
	radiant_act_shifting_configure(&sc, cfg);
	/* the gear changer's state before the core starts (its kind_state) */
	if (radiant_act_shifting_init(&gc, &sc) != 0) {
		memset(&gc, 0, sizeof(gc));
	}
	gc.protection = protect;
#if defined(CONFIG_EQUIPMENT_BLE)
	gc.notify = notify;
#endif
}

static int init(struct radiant_act_core *c)
{
	if (gc.cfg.max_gears == 0u) {
		return -EINVAL; /* radiant_act_shifting_init refused it */
	}
	core = c;
	radiant_act_shifting_start(c);
#if defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
	(void)radiant_act_shifting_attach_member(c, 1, RADIANT_ACT_SHIFTING_FRONT,
						 true, &front_link, &front);
#endif
	return 0;
}

const struct eq_kind eq_kind = {
	.name = "gear changer",
	.kind = RADIANT_ACT_KIND_GEAR_CHANGER,
	.device_type = RADIANT_ACT_SHIFTING_DEVICE_TYPE,
	.ops = &radiant_act_shifting_ops,
	.state = &gc,
	.configure = configure,
	.init = init,
	.ble = GC_BLE,
	.ant_opened = GC_ANT_OPENED,
	.ant_message = GC_ANT_MESSAGE,
};

#if defined(CONFIG_EQUIPMENT_SHELL)
#include <zephyr/shell/shell.h>

static int num_arg(const struct shell *sh, const char *s, unsigned long max,
		   unsigned long *out)
{
	char *end;
	unsigned long v = strtoul(s, &end, 0);

	if (end == s || *end != '\0' || v > max) {
		shell_error(sh, "a number 0-%lu", max);
		return -EINVAL;
	}
	*out = v;
	return 0;
}

static int cmd_gear(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_shifting_p1 p1;
	struct radiant_act_shifting_p2 p2;
	uint8_t raw[8];
	struct eq_glue *g;
	int trim;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	radiant_act_shifting_page1_raw(&g->core, raw);
	(void)radiant_act_shifting_p1_decode(raw, &p1);
	radiant_act_shifting_page2_raw(&g->core, raw);
	(void)radiant_act_shifting_p2_decode(raw, &p2);
	trim = radiant_act_shifting_front_trim(&g->core, eq_now());
	eq_unlock();
	shell_print(sh, "gear %u of %u, requested %u%s, mode %u%s%s, shifts %u, "
		    "last state %u", p1.gear, p1.gear_count, p1.requested_gear,
		    p1.moving ? " moving" : "", p1.mode, p1.fault ? ", fault" : "",
		    gc.position_lost ? ", position unknown" : "",
		    p1.shift_count, p1.last_procedure);
	shell_print(sh, "trim %d, refused easier %u harder %u, failed %u, "
		    "source %u, heard gear %d", p2.trim, p2.refused_easier,
		    p2.refused_harder, p2.failed, p2.source, trim);
#if defined(CONFIG_EQUIPMENT_SHIFTING_LISTEN)
	shell_print(sh, "listening: period %u, %u pages heard, %u dropped, "
		    "open rc %d", lst_period, lst_heard, lst_dropped, lst_rc);
#endif
#if defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
	shell_print(sh, "front member: gear %u%s, %u sent", front.gear,
		    front.reachable ? "" : " (unreachable)", front.n);
#endif
	return 0;
}

static int cmd_impact(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	(void)eq_lock();
	radiant_act_shifting_impact(core, eq_now());
	eq_unlock();
	eq_kick();
	shell_print(sh, "impact release: position unknown until RECOVER");
	return 0;
}

static int cmd_auto(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long gear;
	unsigned long why = 1;
	bool ok;

	if (num_arg(sh, argv[1], 0xFF, &gear) != 0 ||
	    (argc > 2 && num_arg(sh, argv[2], 0xFF, &why) != 0)) {
		return -EINVAL;
	}
	(void)eq_lock();
	ok = radiant_act_shifting_automatic(core, eq_now(), (uint8_t)gear,
					    (uint8_t)why);
	eq_unlock();
	eq_kick();
	shell_print(sh, "automatic shift to %lu: %s", gear,
		    ok ? "taken" : "refused (not automatic, an override, a "
				   "guard, or out of range)");
	return 0;
}

static int cmd_protect(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long m;

	ARG_UNUSED(argc);
	if (num_arg(sh, argv[1], 0xFFFFFFFFul, &m) != 0) {
		return -EINVAL;
	}
	(void)eq_lock();
	protect_mask = (uint32_t)m;
	eq_unlock();
	return 0;
}

static int cmd_hear(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_act_shifting_p1 p = {
		.requested_gear = 0xFF, .gear_count = 12,
	};
	unsigned long gear;
	unsigned long age = 0;
	uint8_t raw[8];

	if (num_arg(sh, argv[1], 0xFC, &gear) != 0 ||
	    (argc > 2 && num_arg(sh, argv[2], 600000, &age) != 0)) {
		return -EINVAL;
	}
	p.gear = (uint8_t)gear;
	radiant_act_shifting_p1_encode(&p, raw);
	(void)eq_lock();
	radiant_act_shifting_hear_member(core, eq_now(), raw, (int64_t)age);
	eq_unlock();
	return 0;
}

static int cmd_wake(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(sh);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	(void)eq_lock();
	radiant_act_wake(core, eq_now(), true);
	eq_unlock();
	eq_kick();
	return 0;
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
static int cmd_link(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	if (strcmp(argv[1], "on") != 0 && strcmp(argv[1], "off") != 0) {
		shell_error(sh, "on or off");
		return -EINVAL;
	}
	(void)eq_lock();
	front.reachable = strcmp(argv[1], "on") == 0;
	eq_unlock();
	return 0;
}
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(gear_cmds,
	SHELL_CMD(impact, NULL, "an impact release", cmd_impact),
	SHELL_CMD_ARG(auto, NULL, "<gear> [reason]: an automatic shift",
		      cmd_auto, 2, 1),
	SHELL_CMD_ARG(protect, NULL, "<mask>: gears the protection refuses",
		      cmd_protect, 2, 0),
	SHELL_CMD_ARG(hear, NULL, "<gear> [age ms]: a member's page 1 heard",
		      cmd_hear, 2, 1),
	SHELL_CMD(wake, NULL, "a motion wake (IMU)", cmd_wake),
#if defined(CONFIG_EQUIPMENT_SHIFTING_SIM_FRONT)
	SHELL_CMD_ARG(link, NULL, "on|off: the front member reachable",
		      cmd_link, 2, 0),
#endif
	SHELL_SUBCMD_SET_END);
SHELL_SUBCMD_ADD((eq), gear, &gear_cmds,
		 "the gear changer: gear, target, counters, group", cmd_gear, 1,
		 0);
#endif /* CONFIG_EQUIPMENT_SHELL */

#endif /* CONFIG_EQUIPMENT_KIND_SHIFTING */
