/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_tire.c - the tire (kind 5, device type 0x65) on apps/equipment: the
 * board half of radiant/src/profiles/radiant_act_tire.c
 * (docs/radiant-future-components.md section 5).
 *
 * Provenance: this project's own specification; no ANT+ document was read
 * for it.
 *
 * The tire is one of the reference devices of section 6
 * (CONFIG_EQUIPMENT_TIRE_DEVICE; overlays tire_reservoir.conf,
 * tire_wheel_pump.conf, tire_deflate_vent.conf). Its pump and valves are
 * simulated by the protocol ops (the pressure moves at the declared rates,
 * a static-only device settles before it verifies), and its sensor reads
 * every CONFIG_EQUIPMENT_TIRE_READ_MS as the reference script does. The
 * shell is the board's inputs:
 *
 *   eq tire                       pressure, target, activity, validity
 *   eq tire read <hPa>|invalid|ok a reading: a value, a failed sensor (until
 *                                 ok or a value), the sensor back
 *   eq tire wheel <0.1 m/s>       the wheel speed (a wheel-driven pump)
 *   eq tire hot <on|off>          the pump must cool
 *   eq tire empty <on|off>        the reservoir or cartridge is exhausted
 *   eq tire leak <0.1 hPa/s>      a loss (5.8 rule 6; 0 none)
 *   eq tire reservoir <level %> <10 hPa> [cartridges] [capacity]   page 4
 *
 * With CONFIG_EQUIPMENT_BLE the GATT service gets Tire Data: read always;
 * notified when it changes (at most every CONFIG_EQUIPMENT_TIRE_DATA_MS)
 * to each link whose ATT_MTU holds its 21 bytes (24 or more: the binding
 * checks it link by link at run time, actuator 23.2); a link at the
 * default 23 reads it.
 */
#if defined(CONFIG_EQUIPMENT_KIND_TIRE)

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>

#include <radiant/radiant_act_tire.h>

#include "eq_app.h"
#include "eq_kind.h"

static struct radiant_act_tire tire;
static struct radiant_act_core *core;
static bool sensor_failed;

static void configure(struct radiant_act_config *cfg)
{
	struct radiant_act_tire_config tc;

	/* 5-7, the Kconfig range: cannot fail */
	(void)radiant_act_tire_reference(&tc, CONFIG_EQUIPMENT_TIRE_DEVICE);
	tc.leak_effort_s = CONFIG_EQUIPMENT_TIRE_LEAK_EFFORT_S;
	radiant_act_tire_configure(&tc, cfg);
	/* the tire's state before the core starts (its kind_state) */
	radiant_act_tire_init(&tire, &tc, 0);
}

/* The sensor (tools/ec_reference.py _tire: a reading every second). */
static void read_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(read_work, read_fn);

static void read_fn(struct k_work *w)
{
	struct eq_glue *g;

	ARG_UNUSED(w);
	g = eq_lock();
	radiant_act_tire_measure(&g->core, eq_now(), -1, !sensor_failed);
	eq_unlock();
	eq_kick();
	(void)k_work_reschedule(&read_work, K_MSEC(CONFIG_EQUIPMENT_TIRE_READ_MS));
}

#if defined(CONFIG_EQUIPMENT_BLE)
#include <radiant/radiant_ble_ecomp.h>

/* Read under the service's lock, which is the app's core lock. */
static int ble_data(void *user, uint8_t which, uint8_t *out, size_t cap)
{
	ARG_UNUSED(user);
	if (core == NULL) {
		return 0;
	}
	return radiant_act_tire_ble_data(core, which, out, cap);
}

static const struct radiant_ble_ecomp_kind tire_ble = { .data = ble_data };

BUILD_ASSERT(RADIANT_BLE_ECOMP_VALUE_MAX >= RADIANT_ACT_TIRE_DATA_LEN,
	     "the binding's queue holds Tire Data");

/* Tire Data notified when it changed. */
static void data_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(data_work, data_fn);

static void data_fn(struct k_work *w)
{
	static uint8_t last[RADIANT_ACT_TIRE_DATA_LEN];
	static int last_n;
	uint8_t v[RADIANT_ACT_TIRE_DATA_LEN];
	struct eq_glue *g;
	int n;

	ARG_UNUSED(w);
	g = eq_lock();
	n = g->core.cfg.has_ble ? radiant_act_tire_data(&g->core, v, sizeof(v))
				: 0;
	eq_unlock();
	if (n > 0 && (n != last_n || memcmp(v, last, (size_t)n) != 0)) {
		if (radiant_ble_ecomp_svc_notify_data(0, v, (size_t)n) == 0) {
			memcpy(last, v, (size_t)n);
			last_n = n;
		}
	}
	(void)k_work_reschedule(&data_work,
				K_MSEC(CONFIG_EQUIPMENT_TIRE_DATA_MS));
}
#define TIRE_NOTIFY 1
#define TIRE_BLE (&tire_ble)
#else
#define TIRE_BLE NULL
#endif /* CONFIG_EQUIPMENT_BLE */

static int init(struct radiant_act_core *c)
{
	core = c;
#if defined(CONFIG_EQUIPMENT_TIRE_LIMITS)
	/* once: a stored value (eq_store) stays */
	if (!radiant_act_param(c, RADIANT_ACT_TIRE_P_INST_FLOOR, NULL)) {
		(void)radiant_act_tire_set_param(c, RADIANT_ACT_TIRE_P_INST_FLOOR,
						 RADIANT_ACT_TIRE_REF_FLOOR, true);
	}
	if (!radiant_act_param(c, RADIANT_ACT_TIRE_P_INST_CEILING, NULL)) {
		(void)radiant_act_tire_set_param(c,
						 RADIANT_ACT_TIRE_P_INST_CEILING,
						 RADIANT_ACT_TIRE_REF_CEILING,
						 true);
	}
#endif
	/* measured now: the start's reading */
	radiant_act_tire_measure(c, eq_now(), -1, true);
	(void)k_work_reschedule(&read_work, K_MSEC(CONFIG_EQUIPMENT_TIRE_READ_MS));
#if defined(TIRE_NOTIFY)
	(void)k_work_reschedule(&data_work, K_MSEC(CONFIG_EQUIPMENT_TIRE_DATA_MS));
#endif
	return 0;
}

const struct eq_kind eq_kind = {
	.name = "tire",
	.kind = RADIANT_ACT_KIND_TIRE,
	.device_type = RADIANT_ACT_TIRE_DEVICE_TYPE,
	.ops = &radiant_act_tire_ops,
	.state = &tire,
	.configure = configure,
	.init = init,
	.ble = TIRE_BLE,
};

#if defined(CONFIG_EQUIPMENT_SHELL)
#include <zephyr/shell/shell.h>

static int num_arg(const struct shell *sh, const char *s, long lo, long hi,
		   long *out)
{
	char *end;
	long v = strtol(s, &end, 10);

	if (end == s || *end != '\0' || v < lo || v > hi) {
		shell_error(sh, "a number %ld-%ld", lo, hi);
		return -EINVAL;
	}
	*out = v;
	return 0;
}

static int on_off(const struct shell *sh, const char *s, bool *out)
{
	if (strcmp(s, "on") == 0) {
		*out = true;
	} else if (strcmp(s, "off") == 0) {
		*out = false;
	} else {
		shell_error(sh, "on or off");
		return -EINVAL;
	}
	return 0;
}

static int cmd_tire(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint16_t pressure;
	uint8_t activity, validity;
	bool has_target, target_set;
	int32_t target;
	int64_t lo = 0, hi = 0;
	bool limits, hot, empty, failed;
	uint16_t wheel;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	pressure = radiant_act_tire_pressure(&g->core);
	activity = radiant_act_tire_activity(&g->core);
	validity = radiant_act_tire_validity(&g->core);
	limits = radiant_act_tire_limits(&g->core, &lo, &hi);
	has_target = tire.has_target;
	target = tire.target;
	target_set = tire.target_set;
	wheel = tire.wheel_speed;
	hot = tire.too_hot;
	empty = tire.reservoir_empty;
	failed = sensor_failed;
	eq_unlock();
	shell_print(sh, "tire (device %d): %u hPa, validity %u, activity %u, "
		    "target %d%s, limits %s%lld-%lld, wheel %u, %s%s%s",
		    CONFIG_EQUIPMENT_TIRE_DEVICE, pressure, validity, activity,
		    has_target ? (int)target : -1,
		    target_set ? " (set)" : "", limits ? "" : "not set ",
		    (long long)lo, (long long)hi, wheel, hot ? "hot " : "",
		    empty ? "empty " : "", failed ? "sensor failed" : "");
	return 0;
}

static int cmd_read(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	int32_t p = -1;
	long v;

	bool failed = false;

	ARG_UNUSED(argc);
	if (strcmp(argv[1], "invalid") == 0) {
		failed = true;
	} else if (strcmp(argv[1], "ok") != 0) {
		if (num_arg(sh, argv[1], 0, 0xFFFC, &v) != 0) {
			return -EINVAL;
		}
		p = (int32_t)v;
	}
	g = eq_lock();
	/* sensor_failed is read by read_fn under the same lock */
	sensor_failed = failed;
	radiant_act_tire_measure(&g->core, eq_now(), p, !sensor_failed);
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_wheel(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	long v;

	ARG_UNUSED(argc);
	if (num_arg(sh, argv[1], 0, 0xFFFF, &v) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	radiant_act_tire_set_wheel_speed(&g->core, (uint16_t)v);
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_hot(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	bool on;

	ARG_UNUSED(argc);
	if (on_off(sh, argv[1], &on) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	radiant_act_tire_set_too_hot(&g->core, on);
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_empty(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	bool on;

	ARG_UNUSED(argc);
	if (on_off(sh, argv[1], &on) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	radiant_act_tire_set_reservoir_empty(&g->core, on);
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_leak(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	long v;

	ARG_UNUSED(argc);
	if (num_arg(sh, argv[1], 0, 100000, &v) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	radiant_act_tire_set_leak(&g->core, (int32_t)v);
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_reservoir(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	long level, pressure, cartridges = 0xFF, capacity = 0xFFFF;

	if (num_arg(sh, argv[1], 0, 100, &level) != 0 ||
	    num_arg(sh, argv[2], 0, 0xFFFF, &pressure) != 0 ||
	    (argc > 3 && num_arg(sh, argv[3], 0, 0xFF, &cartridges) != 0) ||
	    (argc > 4 && num_arg(sh, argv[4], 0, 0xFFFF, &capacity) != 0)) {
		return -EINVAL;
	}
	g = eq_lock();
	radiant_act_tire_set_reservoir(&g->core, (uint8_t)level, (uint16_t)pressure,
				       (uint8_t)cartridges,
				       (uint16_t)capacity);
	eq_unlock();
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(tire_cmds,
	SHELL_CMD_ARG(read, NULL, "<hPa>|invalid|ok: a reading", cmd_read, 2, 0),
	SHELL_CMD_ARG(wheel, NULL, "<0.1 m/s>: the wheel speed", cmd_wheel, 2,
		      0),
	SHELL_CMD_ARG(hot, NULL, "<on|off>: the pump must cool", cmd_hot, 2, 0),
	SHELL_CMD_ARG(empty, NULL, "<on|off>: the reservoir is exhausted",
		      cmd_empty, 2, 0),
	SHELL_CMD_ARG(leak, NULL, "<0.1 hPa/s>: a loss", cmd_leak, 2, 0),
	SHELL_CMD_ARG(reservoir, NULL,
		      "<level %> <10 hPa> [cartridges] [capacity]: page 4",
		      cmd_reservoir, 3, 2),
	SHELL_SUBCMD_SET_END);
SHELL_SUBCMD_ADD((eq), tire, &tire_cmds,
		 "the tire: pressure, target, activity", cmd_tire, 1, 0);
#endif /* CONFIG_EQUIPMENT_SHELL */

#endif /* CONFIG_EQUIPMENT_KIND_TIRE */
