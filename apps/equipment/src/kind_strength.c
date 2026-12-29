/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_strength.c - strength (kind 6, device type 0x66) on apps/equipment:
 * the board half of radiant/src/profiles/radiant_act_strength.c
 * (docs/radiant-strength.md).
 *
 * Provenance: this project's own specification; no ANT+ document was read
 * for it.
 *
 * CONFIG_EQUIPMENT_STRENGTH_CLASS picks one of the seven reference devices
 * of section 1.2 (the same feature bits and declarations as
 * tools/ec_reference.py's strength-* entries). The sensing is simulated:
 * with CONFIG_EQUIPMENT_STRENGTH_SIM the reference model's rep or hold
 * pattern runs from the core's tick, and the shell reports attempts:
 *
 *   eq strength                     set, attempts, phase, history held
 *   eq strength rep [mcv_mm_s]      one counted rep (MCV 500 by default)
 *   eq strength hold [10ms] [peakN] one isometric hold
 *   eq strength start [target]      a set started at the device
 *   eq strength end                 the set ends at the device
 *   eq strength phase <0-6>         the movement phase (3.5)
 *   eq strength sim <on|off>        the timed pattern
 *   eq strength accept [stop]       the sustained run of bench block B6
 *                                   (CONFIG_EQUIPMENT_STRENGTH_ACCEPT)
 *
 * With CONFIG_EQUIPMENT_BLE the GATT service carries Strength Data and the
 * Attempt and Set Data characteristics (CONFIG_RADIANT_BLE_ECOMP_KIND 6:
 * strength_ble.conf), and RACP serves the stored attempts and sets. No
 * class declares live samples, so there is no Live Data characteristic.
 */
#if defined(CONFIG_EQUIPMENT_KIND_STRENGTH)

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include <radiant/radiant_act_strength.h>

#include "eq_kind.h"

#if defined(CONFIG_EQUIPMENT_STRENGTH_ACCEPT)
#include <zephyr/logging/log.h>

#include <radiant/radiant_ant.h>

#include "eq_app.h"
#include "eq_strength_accept.h"

LOG_MODULE_DECLARE(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);
#endif

/* Section 1.2, as tools/ec_reference.py builds them. */
#define FEATURES_1 0x10820044u   /* rep counter */
#define FEATURES_2 0x30A30044u   /* bar IMU */
#define FEATURES_3 0x11AB0044u   /* LPT */
#define FEATURES_4 0x548B0044u   /* flywheel */
#define FEATURES_5 0x119F0044u   /* machine */
#define FEATURES_6 0x118D0044u   /* pneumatic */
#define FEATURES_7 0x30840044u   /* force gauge */

#if defined(CONFIG_EQUIPMENT_BLE)
/* Strength Live Data is in the GATT table exactly when the device declares
 * feature bit 22 (6.1). */
BUILD_ASSERT(((UTIL_CAT(FEATURES_, CONFIG_EQUIPMENT_STRENGTH_CLASS) &
	       RADIANT_STRENGTH_FB_LIVE) != 0u) ==
		     (CONFIG_RADIANT_BLE_ECOMP_EXTRA_DATA >= RADIANT_STRENGTH_CHR_LIVE),
	     "feature bit 22 and CONFIG_RADIANT_BLE_ECOMP_EXTRA_DATA disagree");
#endif

struct strength_class {
	uint32_t features;
	bool two_sided;
	bool never_partial;
	uint8_t decls;
	uint8_t d16[4];
	uint16_t d17[2];
	uint16_t d18[2];
	uint8_t d22[3];
};

static const struct strength_class classes[8] = {
	[1] = { .features = FEATURES_1, .decls = 0x41u, .d16 = { 6, 3, 2, 0 },
		.d22 = { 0, 0, 1 } },                        /* rep counter */
	[2] = { .features = FEATURES_2, .decls = 0x73u, .d16 = { 1, 1, 1, 2 },
		.d17 = { 500, 0xFFFF }, .d22 = { 1, 1, 1 } }, /* bar IMU */
	[3] = { .features = FEATURES_3, .decls = 0x73u, .d16 = { 3, 1, 1, 2 },
		.d17 = { 50, 0xFFFF }, .d22 = { 1, 1, 1 } },  /* LPT */
	[4] = { .features = FEATURES_4, .decls = 0x73u, .d16 = { 5, 6, 2, 1 },
		.d17 = { 1000, 0xFFFF }, .d22 = { 0, 0, 3 } }, /* flywheel */
	[5] = { .features = FEATURES_5, .two_sided = true, .decls = 0x77u,
		.d16 = { 4, 2, 2, 3 }, .d17 = { 100, 0xFFFF },
		.d18 = { 3520, 2200 }, .d22 = { 3, 3, 2 } },  /* machine */
	[6] = { .features = FEATURES_6, .decls = 0x45u, .d16 = { 0, 3, 2, 1 },
		.d18 = { 4800, 3000 }, .d22 = { 4, 2, 4 } },  /* pneumatic */
	[7] = { .features = FEATURES_7, .never_partial = true, .decls = 0x41u,
		.d16 = { 9, 6, 0, 0 } },                      /* force gauge */
};

#define CLASS (&classes[CONFIG_EQUIPMENT_STRENGTH_CLASS])
#define HOLDS (CONFIG_EQUIPMENT_STRENGTH_CLASS == 7)

static struct radiant_strength st;
static struct radiant_act_core *core;
static bool sim_on = IS_ENABLED(CONFIG_EQUIPMENT_STRENGTH_SIM);
static radiant_act_ms_t sim_last;

static void attempt_rep(struct radiant_act_core *c, radiant_act_ms_t now,
			uint16_t mcv)
{
	struct radiant_strength_attempt_in in;

	radiant_act_strength_attempt_init(&in);
	in.mcv = mcv;
	(void)radiant_act_strength_attempt(c, now, &in);
}

static void attempt_hold(struct radiant_act_core *c, radiant_act_ms_t now,
			 uint16_t t_10ms, uint16_t peak_n, uint16_t mean_n)
{
	struct radiant_strength_attempt_in in;

	radiant_act_strength_attempt_init(&in);
	in.hold = true;
	in.d[RADIANT_STRENGTH_D_TIMING][2] = t_10ms;
	in.d[RADIANT_STRENGTH_D_POWER][2] = peak_n;
	in.d[RADIANT_STRENGTH_D_ECCENTRIC][2] = mean_n;
	(void)radiant_act_strength_attempt(c, now, &in);
}

#if defined(CONFIG_EQUIPMENT_STRENGTH_ACCEPT)
static struct eq_sacc acc;
static uint32_t acc_session;
static uint32_t acc_dropped;
static uint32_t acc_log_cyc;   /* the longest log call in the radio callback */

/* The callback below logs from the radio's interrupt. Deferred logging only
 * copies the arguments there; the log thread formats them later. */
BUILD_ASSERT(IS_ENABLED(CONFIG_LOG_MODE_DEFERRED),
	     "the acceptance run logs from the radio callback");

/* From the radio callback: what a slot really carried. */
void radiant_ant_on_broadcast_sent(uint8_t channel, const uint8_t *payload)
{
	int32_t id;

	if (channel != EQ_CH) {
		return;
	}
	id = eq_sacc_sent(&acc, payload);
	if (id >= 0) {
		uint32_t t0 = k_cycle_get_32();

		LOG_INF("accept: page2 sent id=%d set=%u n=%u", (int)id,
			payload[3] | (payload[4] << 8), acc.sends);
		t0 = k_cycle_get_32() - t0;
		if (t0 > acc_log_cyc) {
			acc_log_cyc = t0;
		}
	}
}

static void accept_abort(const char *why)
{
	acc.run = false;
	LOG_ERR("accept: aborted: %s, after %u attempts", why, acc.made);
}

static void accept_tick(struct radiant_act_core *c)
{
	if (c->session_id != acc_session) {
		accept_abort("the session changed");
		return;
	}
	if (eq_sacc_due(&acc, c->now)) {
		struct radiant_strength_attempt_in in;
		int ends;

		radiant_act_strength_attempt_init(&in);
		in.mcv = 500;
		ends = eq_sacc_made(&acc, radiant_act_strength_attempt(c, c->now, &in),
				    c->now);
		if (ends < 0) {
			accept_abort("another attempt came between");
		} else if (ends > 0) {
			(void)radiant_act_strength_end_set(c, c->now,
							   RADIANT_STRENGTH_END_LOCAL);
		}
		return;
	}
	if (eq_sacc_over(&acc, c->now)) {
		unsigned int listed = 0;

		acc.run = false;        /* the radio stops counting */
		for (uint16_t k = 0; k < acc.made && listed < 10u; k++) {
			if (!eq_sacc_seen(&acc, k)) {
				LOG_INF("accept: missing id=%u", (uint16_t)(acc.first + k));
				listed++;
			}
		}
		LOG_INF("accept: done attempts=%u first=%u last=%u span_ms=%u "
			"sends=%u unique=%u missing=%u dropped=%u "
			"max_gap_ms=%u late=%u log_us=%u",
			acc.made, acc.first, (uint16_t)(acc.first + acc.made - 1u),
			(uint32_t)(acc.last_ms - acc.first_ms), acc.sends, acc.unique,
			acc.made - acc.unique, st.dropped - acc_dropped,
			acc.max_gap_ms, acc.late,
			(uint32_t)k_cyc_to_us_ceil32(acc_log_cyc));
	}
}
#endif /* CONFIG_EQUIPMENT_STRENGTH_ACCEPT */

/* The reference model's patterns (ec_reference _strength_reps and
 * _strength_holds), from the core's tick under its lock. */
static void hw_tick(struct radiant_act_core *c, void *user)
{
	int64_t period = HOLDS ? 20000 : 10000;
	int64_t work = HOLDS ? 12000 : 5000;
	int64_t every = HOLDS ? 6000 : 500;
	int64_t cycle;

	ARG_UNUSED(user);
#if defined(CONFIG_EQUIPMENT_STRENGTH_ACCEPT)
	if (acc.run) {
		accept_tick(c);
		return;
	}
#endif
	if (!sim_on) {
		return;
	}
	cycle = c->now % period;
	if (cycle < work) {
		if (c->now - sim_last >= every) {
			sim_last = c->now;
			if (HOLDS) {
				attempt_hold(c, c->now, 500, 650, 480);
			} else {
				attempt_rep(c, c->now, (uint16_t)(500 + 50 * cycle / 1000));
			}
		}
	} else if (st.has_current) {
		(void)radiant_act_strength_end_set(c, c->now,
						   RADIANT_STRENGTH_END_LOCAL);
	}
}

#if defined(CONFIG_EQUIPMENT_BLE)
#include <zephyr/kernel.h>

#include <radiant/radiant_ble_ecomp.h>

/* The binding calls these under the service's lock (the app's core lock). */
static int ble_data(void *user, uint8_t which, uint8_t *out, size_t cap)
{
	ARG_UNUSED(user);
	return core == NULL ? 0
			    : radiant_act_strength_ble_data(core, which, out, cap);
}

static uint8_t ble_racp(void *user, struct radiant_ble_ecomp *e, uint8_t link,
			const struct radiant_ble_ecomp_racp *req)
{
	ARG_UNUSED(user);
	return core == NULL ? 0x09u /* operand not supported */
			    : radiant_act_strength_ble_racp(core, e, link, req);
}

static uint8_t ble_racp_next(void *user, struct radiant_ble_ecomp *e,
			     uint8_t link)
{
	ARG_UNUSED(user);
	return radiant_act_strength_ble_racp_next(core, e, link);
}

/* Data, Attempt and Set notifications to every subscriber: under the
 * core's lock already (the mutex nests). */
static void ble_notify(void *user, uint8_t which, const uint8_t *v, size_t len)
{
	ARG_UNUSED(user);
	(void)radiant_ble_ecomp_svc_notify_data(which, v, len);
}

static const struct radiant_ble_ecomp_kind strength_ble = {
	.data = ble_data,
	.racp = ble_racp,
	.racp_next = ble_racp_next,
};
#define STRENGTH_BLE (&strength_ble)
#else
#define STRENGTH_BLE NULL
#endif /* CONFIG_EQUIPMENT_BLE */

static void configure(struct radiant_act_config *cfg)
{
	struct radiant_strength_config sc = {
		.two_sided = CLASS->two_sided,
		.vl_first = IS_ENABLED(CONFIG_EQUIPMENT_STRENGTH_VL_FIRST),
		.never_partial = CLASS->never_partial,
		.max_rate = 120,
		.stored_sets = CONFIG_RADIANT_ACT_STRENGTH_STORED_SETS,
		.stored_attempts = CONFIG_RADIANT_ACT_STRENGTH_STORED_ATTEMPTS,
		.decls = CLASS->decls,
	};

	/* element by element: GCC's -Warray-bounds misreads a memcpy from the
	 * constant table */
	for (size_t i = 0; i < ARRAY_SIZE(sc.d16); i++) {
		sc.d16[i] = CLASS->d16[i];
	}
	for (size_t i = 0; i < 2u; i++) {
		sc.d17[i] = CLASS->d17[i];
		sc.d18[i] = CLASS->d18[i];
	}
	for (size_t i = 0; i < ARRAY_SIZE(sc.d22); i++) {
		sc.d22[i] = CLASS->d22[i];
	}
	/* resets st, then the board's hooks */
	radiant_act_strength_configure(cfg, &st, &sc, CLASS->features);
	st.hw_tick = hw_tick;
#if defined(CONFIG_EQUIPMENT_BLE)
	st.notify = ble_notify;
#endif
}

static int init(struct radiant_act_core *c)
{
	core = c;
	return 0;
}

const struct eq_kind eq_kind = {
	.name = "strength",
	.kind = RADIANT_ACT_KIND_STRENGTH,
	.ops = &radiant_act_strength_ops,
	.state = &st,
	.configure = configure,
	.init = init,
	.ble = STRENGTH_BLE,
};

#if defined(CONFIG_EQUIPMENT_SHELL)
#include <zephyr/shell/shell.h>

#include "eq_app.h"

static int u16_arg(const struct shell *sh, const char *s, unsigned long max,
		   uint16_t *out)
{
	char *end;
	unsigned long v = strtoul(s, &end, 0);

	if (*s == '\0' || *end != '\0' || v > max) {
		shell_error(sh, "a number 0-%lu", max);
		return -EINVAL;
	}
	*out = (uint16_t)v;
	return 0;
}

static int cmd_strength(const struct shell *sh, size_t argc, char **argv)
{
	uint16_t set_id, natt, nsets;
	uint8_t attempts, reps, phase;
	bool current, sim;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	(void)eq_lock();
	current = st.has_current;
	set_id = current ? st.current.id : 0u;
	attempts = current ? st.current.attempts : 0u;
	reps = current ? st.current.reps : 0u;
	phase = st.phase;
	natt = st.natt;
	nsets = st.nsets;
	sim = sim_on;
	eq_unlock();
	shell_print(sh, "strength class %d: %s%u, %u attempts (%u reps), phase %u; "
		    "stored %u attempts, %u sets; sim %s",
		    CONFIG_EQUIPMENT_STRENGTH_CLASS,
		    current ? "set " : "no set", current ? set_id : 0u,
		    attempts, reps, phase, natt, nsets, sim ? "on" : "off");
	return 0;
}

static int cmd_rep(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint16_t mcv = 500;

	if (argc > 1 && u16_arg(sh, argv[1], 0xFFFC, &mcv) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	attempt_rep(&g->core, eq_now(), mcv);
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_hold(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint16_t t = 500, peak = 650;

	if (argc > 1 && u16_arg(sh, argv[1], 0xFFFC, &t) != 0) {
		return -EINVAL;
	}
	if (argc > 2 && u16_arg(sh, argv[2], 0xFFFC, &peak) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	attempt_hold(&g->core, eq_now(), t, peak, (uint16_t)(peak * 3u / 4u));
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_start(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint16_t target = 0;
	uint16_t id;

	if (argc > 1 && u16_arg(sh, argv[1], 252, &target) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	id = radiant_act_strength_start_set(&g->core, eq_now(),
					    (uint8_t)target);
	eq_unlock();
	eq_kick();
	shell_print(sh, "set %u", id);
	return 0;
}

static int cmd_end(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	int32_t id;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	g = eq_lock();
	id = radiant_act_strength_end_set(&g->core, eq_now(),
					  RADIANT_STRENGTH_END_LOCAL);
	eq_unlock();
	eq_kick();
	if (id < 0) {
		shell_print(sh, "no set in progress");
	} else {
		shell_print(sh, "set %d ended", (int)id);
	}
	return 0;
}

static int cmd_phase(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint16_t ph;

	ARG_UNUSED(argc);
	if (u16_arg(sh, argv[1], RADIANT_STRENGTH_PH_HOLDING, &ph) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	radiant_act_strength_set_phase(&g->core, (uint8_t)ph);
	eq_unlock();
	eq_kick();
	return 0;
}

static int cmd_sim(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	if (strcmp(argv[1], "on") == 0) {
		(void)eq_lock();
		sim_on = true;
		eq_unlock();
	} else if (strcmp(argv[1], "off") == 0) {
		(void)eq_lock();
		sim_on = false;
		eq_unlock();
	} else {
		shell_error(sh, "on or off");
		return -EINVAL;
	}
	return 0;
}

#if defined(CONFIG_EQUIPMENT_STRENGTH_ACCEPT)
static int cmd_accept(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g;
	uint16_t first;

	if (argc > 1) {
		if (strcmp(argv[1], "stop") != 0) {
			shell_error(sh, "accept [stop]");
			return -EINVAL;
		}
		(void)eq_lock();
		if (acc.run) {
			accept_abort("stopped");
		}
		eq_unlock();
		return 0;
	}
	g = eq_lock();
	if (acc.run || st.next_attempt + EQ_SACC_TOTAL > 0x10000u) {
		eq_unlock();
		shell_error(sh, "a run is on, or too few attempt IDs are left (reboot)");
		return -EBUSY;
	}
	sim_on = false;
	(void)radiant_act_strength_end_set(&g->core, eq_now(),
					   RADIANT_STRENGTH_END_LOCAL);
	first = (uint16_t)st.next_attempt;
	acc_session = g->core.session_id;
	acc_dropped = st.dropped;
	acc_log_cyc = 0u;
	LOG_INF("accept: start total=%u first=%u period_ms=%u set=%u", EQ_SACC_TOTAL,
		first, EQ_SACC_PERIOD_MS, EQ_SACC_SET);
	eq_sacc_start(&acc, first, eq_now());
	eq_unlock();
	eq_kick();
	return 0;
}
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(strength_cmds,
	SHELL_CMD_ARG(rep, NULL, "[mcv mm/s]: one counted rep", cmd_rep, 1, 1),
	SHELL_CMD_ARG(hold, NULL, "[time 10 ms] [peak N]: one isometric hold",
		      cmd_hold, 1, 2),
	SHELL_CMD_ARG(start, NULL, "[target reps]: a set starts at the device",
		      cmd_start, 1, 1),
	SHELL_CMD_ARG(end, NULL, "the set ends at the device", cmd_end, 1, 0),
	SHELL_CMD_ARG(phase, NULL, "<0-6>: the movement phase", cmd_phase, 2, 0),
	SHELL_CMD_ARG(sim, NULL, "<on|off>: the timed pattern", cmd_sim, 2, 0),
#if defined(CONFIG_EQUIPMENT_STRENGTH_ACCEPT)
	SHELL_CMD_ARG(accept, NULL, "[stop]: 600 attempts at 120 a minute (B6)",
		      cmd_accept, 1, 1),
#endif
	SHELL_SUBCMD_SET_END);
SHELL_SUBCMD_ADD((eq), strength, &strength_cmds,
		 "strength: set, attempts, history", cmd_strength, 1, 0);
#endif /* CONFIG_EQUIPMENT_SHELL */

#endif /* CONFIG_EQUIPMENT_KIND_STRENGTH */
