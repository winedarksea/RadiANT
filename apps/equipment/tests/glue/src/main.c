/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/equipment's kernel-free half on native_sim: eq_glue.c (the channel
 * period, the standby grid's thinning, inbound burst assembly, the stored
 * records and the retained session) with the stub kind (kind_stub.c),
 * against the radiant module's core and controller compiled unmodified.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_aero.h>
#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_act_fan.h>
#include <radiant/radiant_act_tire.h>

#include "eq_glue.h"
#include "eq_strength_accept.h"
#include "kind_stub.h"

static const uint8_t K_SLOT[16] = {
	0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
	0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF,
};

#define DEVNUM 0x4321u

static struct eq_glue g;
static struct radiant_act_ctl ctl;
static uint32_t rng = 0x2468ACE1u;
static int64_t now;

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return bits >= 32 ? rng : (rng & ((1u << bits) - 1u));
}

static const struct radiant_act_io IO = { .random = rnd };

static void start(uint32_t observer_period, uint32_t awake_ms)
{
	struct radiant_act_config cfg;

	eq_glue_config(&eq_kind, &cfg);
	cfg.devnum = DEVNUM;
	if (observer_period != 0u) {
		cfg.observer_period = observer_period;
	}
	cfg.awake_ms = awake_ms;
	now = 1000;
	zassert_ok(eq_glue_init(&g, &eq_kind, &cfg, &IO, now));
	zassert_ok(eq_kind.init(&g.core));
}

/* One radio slot: the message the controller hears, then the period. */
static bool slot(uint32_t step_ms)
{
	struct radiant_act_tx tx;
	uint8_t buf[16];
	bool have = eq_glue_slot(&g, now, &tx);

	if (have && ctl.devnum != 0u) {
		memcpy(buf, tx.packets[0], 8);
		if (tx.npackets == 2u) {
			memcpy(&buf[8], tx.packets[1], 8);
		}
		(void)radiant_act_ctl_hear(&ctl, now, buf, 8u * tx.npackets, NULL);
	}
	now += step_ms;
	radiant_act_advance(&g.core, now);
	return have;
}

static void slots(int n, uint32_t step_ms)
{
	for (int i = 0; i < n; i++) {
		(void)slot(step_ms);
	}
}

/* A command as the radio delivers it: three burst packets. */
static uint32_t command(const uint8_t *body, size_t len)
{
	uint8_t burst[24];
	uint32_t counter;

	zassert_ok(radiant_act_ctl_command(&ctl, now, body, len, 0, burst, &counter));
	zassert_is_null(eq_glue_burst(&g, now, 0, false, &burst[0]));
	zassert_is_null(eq_glue_burst(&g, now, 1, false, &burst[8]));
	zassert_not_null(eq_glue_burst(&g, now, 2, true, &burst[16]));
	return counter;
}

static uint8_t result_of(uint32_t counter, int max_slots, uint32_t step_ms)
{
	uint8_t state = RADIANT_ACT_STATE_NONE;
	uint8_t reason = 0;

	for (int i = 0; i < max_slots; i++) {
		if (radiant_act_ctl_result(&ctl, counter, &state, &reason) &&
		    radiant_act_state_terminal(state)) {
			break;
		}
		(void)slot(step_ms);
	}
	return state;
}

static const uint8_t RC[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 0xFF, 0xFF };

static void request_control(void)
{
	zassert_equal(result_of(command(RC, sizeof(RC)), 40, 250), RADIANT_ACT_COMPLETED);
}

/* A RadiANT slot given directly (the app route), and its control session. */
static int paired_slot(void)
{
	int s = radiant_act_pair_radiant(&g.core, now, K_SLOT, RADIANT_ACT_ROUTE_APP,
					 RADIANT_ACT_ROLE_RIDER, false);

	zassert_true(s >= 0, "pair_radiant %d", s);
	radiant_act_ctl_init(&ctl, K_SLOT, (uint8_t)s, g.core.device_type, DEVNUM, 0, NULL);
	zassert_ok(radiant_act_ctl_set_session(&ctl, g.core.session_id));
	request_control();
	return s;
}

static void before(void *f)
{
	(void)f;
	memset(&ctl, 0, sizeof(ctl));
}

ZTEST_SUITE(eq_glue, NULL, NULL, before, NULL, NULL);

/* The battery source (CONFIG_EQUIPMENT_BATTERY): -ENOTSUP, "no battery
 * source" (the app's default), changes nothing; a level goes to the core and
 * its low-battery rule; any other error or a value past 100 is a reading
 * lost while the component runs (owner ruling R16, 2026-12-19): page 82
 * reports *low* (byte 7 0xCF), a page 53 notice says why, and nothing is
 * refused for it; a level again clears both. */
ZTEST(eq_glue, test_battery_source)
{
	bool had;
	uint8_t was;

	start(0, 0);
	g.core.cfg.low_battery = 20;
	had = g.core.has_battery;
	was = g.core.battery;
	zassert_false(eq_glue_battery(&g, -ENOTSUP));
	zassert_equal(g.core.has_battery, had, "no source is not a level");
	zassert_equal(g.core.battery, was);
	zassert_false(g.core.battery_unknown);
	zassert_true(eq_glue_battery(&g, 55));
	zassert_true(g.core.has_battery);
	zassert_equal(g.core.battery, 55);
	zassert_false(radiant_act_battery_low(&g.core));
	zassert_true(eq_glue_battery(&g, 5));
	zassert_true(radiant_act_battery_low(&g.core));
	zassert_true(eq_glue_battery(&g, 0));
	zassert_equal(g.core.battery, 0);
}

ZTEST(eq_glue, test_battery_reading_lost)
{
	static const int lost[] = { -ENODATA, -EIO, 101 };

	for (size_t i = 0; i < ARRAY_SIZE(lost); i++) {
		start(0, 0);
		g.core.cfg.low_battery = 20;
		zassert_true(eq_glue_battery(&g, 55));
		zassert_false(eq_glue_battery(&g, lost[i]), "%d", lost[i]);
		zassert_true(g.core.has_battery);
		zassert_true(g.core.battery_unknown);
		zassert_false(radiant_act_battery_low(&g.core),
			      "nothing refused for it");
		zassert_equal(g.core.nfaults, 1);
		zassert_equal(g.core.faults[0].severity, 0, "a notice");
		zassert_equal(g.core.faults[0].failure, 3, "no signal");
		/* again: one notice */
		zassert_false(eq_glue_battery(&g, lost[i]));
		zassert_equal(g.core.nfaults, 1);
		zassert_true(eq_glue_battery(&g, 40));
		zassert_false(g.core.battery_unknown);
		zassert_equal(g.core.nfaults, 0);
		zassert_equal(g.core.battery, 40);
	}
	/* a sensor dead from boot: still a battery, its reading unknown */
	start(0, 0);
	zassert_false(eq_glue_battery(&g, -EIO));
	zassert_true(g.core.has_battery);
	zassert_true(g.core.battery_unknown);
}

/* The tire's presets (parameter 29) persist (triage 2026-12-19): the
 * "eq/klist" record packs the kind's list as it reads back and applies it
 * after a restart; a kind without such a list stores nothing. */
static struct {
	struct radiant_act_core core;
	struct radiant_act_tire tire;
	struct radiant_act_tire_config tc;
	struct radiant_act_config cfg;
} tk[2];

static void tire_core(int i)
{
	memset(&tk[i], 0, sizeof(tk[i]));
	radiant_act_tire_defaults(&tk[i].tc);
	radiant_act_config_defaults(&tk[i].cfg, RADIANT_ACT_KIND_TIRE);
	radiant_act_tire_configure(&tk[i].tc, &tk[i].cfg);
	radiant_act_tire_init(&tk[i].tire, &tk[i].tc, 1000);
	zassert_ok(radiant_act_core_init(&tk[i].core, &tk[i].cfg,
					 &radiant_act_tire_ops, &tk[i].tire,
					 &IO, 1000));
}

ZTEST(eq_glue, test_kind_list_persists)
{
	struct eq_nvm_klist r;
	struct eq_nvm_klist bad;

	start(0, 0);
	zassert_equal(eq_nvm_klist_pack(&g.core, RADIANT_ACT_TIRE_P_PRESETS, &r),
		      -ENOTSUP, "the stub kind has no list");
	tire_core(0);
	tk[0].core.kind->set_list_param(&tk[0].core, RADIANT_ACT_TIRE_P_PRESETS,
					0, 4000);
	tk[0].core.kind->set_list_param(&tk[0].core, RADIANT_ACT_TIRE_P_PRESETS,
					2, 5500);
	zassert_ok(eq_nvm_klist_pack(&tk[0].core, RADIANT_ACT_TIRE_P_PRESETS,
				     &r));
	zassert_equal(r.pid, RADIANT_ACT_TIRE_P_PRESETS);
	zassert_equal(r.len, 2);
	zassert_true(r.n >= 3 && r.n <= EQ_KLIST_ENTRIES, "%u", r.n);
	zassert_equal(r.entries[0][0] | r.entries[0][1] << 8, 4000);
	zassert_equal(r.entries[1][0], 0xFF, "never written");
	zassert_equal(r.entries[1][1], 0xFF);
	zassert_equal(r.entries[2][0] | r.entries[2][1] << 8, 5500);
	zassert_equal(eq_nvm_klist_pack(&tk[0].core, 16, &bad), -ENOTSUP,
		      "not a list");

	tire_core(1);
	zassert_ok(eq_nvm_klist_apply(&tk[1].core, &r));
	zassert_equal(tk[1].tire.preset_set, 0x5);
	zassert_equal(tk[1].tire.preset[0], 4000);
	zassert_equal(tk[1].tire.preset[2], 5500);

	bad = r;
	bad.version++;
	zassert_equal(eq_nvm_klist_apply(&tk[1].core, &bad), -EINVAL);
	bad = r;
	bad.len = 4;
	zassert_equal(eq_nvm_klist_apply(&tk[1].core, &bad), -EINVAL);
	zassert_equal(eq_nvm_klist_apply(&g.core, &r), -EINVAL,
		      "another kind's list");
}

ZTEST(eq_glue, test_period_per_kind)
{
	bool grid = false;

	zassert_equal(eq_glue_period(RADIANT_ACT_PERIOD_STANDBY, &grid), 273);
	zassert_true(grid);
	zassert_equal(eq_glue_period(4096, &grid), 4096);
	zassert_false(grid);
	zassert_equal(eq_glue_period(8192, &grid), 8192);
	zassert_false(grid);
	zassert_equal(eq_glue_period(0, &grid), 8192, "no period: the fan's 4 Hz");
	zassert_equal(eq_glue_period(100000, NULL), 8192);
}

ZTEST(eq_glue, test_stub_kind_config)
{
	struct radiant_act_config cfg;

	eq_glue_config(&eq_kind, &cfg);
	zassert_equal(cfg.kind, STUB_KIND);
	zassert_true(cfg.device_type != 0u, "a manufacturer kind needs its own type");
	zassert_true(cfg.has_lock);
	zassert_true(cfg.moving);
	start(0, 0);
	zassert_equal(g.core.device_type, cfg.device_type);
	zassert_false(g.grid, "the stub runs at 4 Hz unless EQUIPMENT_STUB_GRID");
	zassert_equal(g.period, 8192);
	zassert_equal(eq_glue_every(&g), 1);
}

/* Level 4 for everything (CONFIG_RADIANT_BLE_ECOMP_L4_ALL, 10.2): the
 * build's choice reaches the configuration, so the service's attach guard
 * (radiant_ble_ecomp_svc_attach: L4_ALL needs ble_level4) holds, and page
 * 49 declares it. equipment.glue.l4_all builds it with the option on. */
ZTEST(eq_glue, test_l4_all_declares_level4)
{
	struct radiant_act_config cfg;
	struct radiant_act_p49_policy p;

	eq_glue_config(&eq_kind, &cfg);
	zassert_equal(cfg.ble_level4, IS_ENABLED(CONFIG_RADIANT_BLE_ECOMP_L4_ALL),
		      "ble_level4 follows the build's L4_ALL");
	start(0, 0);
	radiant_act_policy(&g.core, &p);
	zassert_equal(p.ble_level4, IS_ENABLED(CONFIG_RADIANT_BLE_ECOMP_L4_ALL));
	zassert_equal((radiant_act_policy_byte(&p) >> 4) & 1u,
		      IS_ENABLED(CONFIG_RADIANT_BLE_ECOMP_L4_ALL) ? 1u : 0u,
		      "page 49 bit 4");
}

/* The helper itself, either way: on sets the declaration, off leaves the
 * kind's own. */
ZTEST(eq_glue, test_ble_level_helper)
{
	struct radiant_act_config cfg;

	memset(&cfg, 0, sizeof(cfg));
	eq_glue_ble_level(&cfg, false);
	zassert_false(cfg.ble_level4);
	eq_glue_ble_level(&cfg, true);
	zassert_true(cfg.ble_level4);
	eq_glue_ble_level(&cfg, false);
	zassert_true(cfg.ble_level4, "off keeps a kind's own level 4");
}

/* The service did not start (an attach refused): the core stops declaring
 * BLE on page 49 (has_ble, app route, BLE latency). */
ZTEST(eq_glue, test_ble_down_not_declared)
{
	struct radiant_act_p49_policy p;

	start(0, 0);
	g.core.cfg.has_ble = true;
	radiant_act_policy(&g.core, &p);
	zassert_true(p.has_ble);
	zassert_true(p.app_route);
	eq_glue_ble_down(&g);
	radiant_act_policy(&g.core, &p);
	zassert_false(p.has_ble);
	zassert_false(p.app_route);
	zassert_equal(p.latency_ble, RADIANT_ACT_LATENCY_ABSENT);
	zassert_true(p.has_radiant, "RadiANT still declared");
}

/* Every slot is a message on a non-grid kind. */
ZTEST(eq_glue, test_every_slot_a_message)
{
	start(4096, 0);
	for (int i = 0; i < 20; i++) {
		zassert_true(slot(125));
	}
	zassert_equal(g.n.messages, 20);
	zassert_equal(g.n.left_out, 0);
}

/* The standby grid: awake every slot, then in standby one slot in 30, and
 * with the radio thinned each radio slot runs 30 core slots, one message. */
ZTEST(eq_glue, test_standby_grid_thins)
{
	start(RADIANT_ACT_PERIOD_STANDBY, 1000);
	zassert_true(g.grid);
	zassert_equal(g.period, 273);
	radiant_act_confirm_stationary(&g.core, now);   /* awake for 1 s */
	zassert_equal(eq_glue_every(&g), 1);
	slots(30, 8);
	now += 1200;
	radiant_act_advance(&g.core, now);
	zassert_true(radiant_act_standby(&g.core));
	zassert_equal(eq_glue_every(&g), EQ_GRID_EVERY);
	eq_glue_set_every(&g, EQ_GRID_EVERY);

	uint32_t msgs = g.n.messages;
	uint32_t left = g.n.left_out;

	for (int i = 0; i < 10; i++) {
		zassert_true(slot(250), "a thinned radio slot always carries a message");
	}
	zassert_equal(g.n.messages - msgs, 10);
	zassert_equal(g.n.left_out - left, 10 * (EQ_GRID_EVERY - 1));

	/* A window wakes the grid (28.1.1): every slot again. */
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_equal(eq_glue_every(&g), 1);
}

/* The radio's rate from power-on with no command at all: every slot for five
 * minutes, then one in 30, until a window or a command. */
ZTEST(eq_glue, test_no_command_after_power_on_thins)
{
	int64_t t0;

	start(RADIANT_ACT_PERIOD_STANDBY, 0);
	t0 = now;
	while (now < t0 + 5 * 60 * 1000) {
		zassert_equal(eq_glue_every(&g), 1u, "at %d ms", (int)(now - t0));
		(void)slot(8);
	}
	zassert_equal(eq_glue_every(&g), EQ_GRID_EVERY);
	eq_glue_set_every(&g, EQ_GRID_EVERY);
	zassert_true(slot(250));
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_equal(eq_glue_every(&g), 1u);
}

/* A slot that carries the kind's own page (a forwarded part) or burst runs the
 * clock only, not the core's slot (main.c). The core's count of the grid falls
 * behind by those slots, whole steps of 30 on the thinned grid, and any number
 * awake. Every thinned slot afterwards still has one message, no more. */
ZTEST(eq_glue, test_a_slot_the_kind_takes_leaves_the_grid_whole)
{
	for (int taken = 0; taken < (int)EQ_GRID_EVERY; taken++) {
		start(RADIANT_ACT_PERIOD_STANDBY, 1000);
		radiant_act_confirm_stationary(&g.core, now);
		eq_glue_set_every(&g, eq_glue_every(&g));
		slots(7, 8);
		now += 8 * (30 - taken);        /* awake, at every slot */
		radiant_act_advance(&g.core, now);
		slots(taken, 8);                /* the count ends anywhere */
		now += 1200;
		radiant_act_advance(&g.core, now);
		zassert_equal(eq_glue_every(&g), EQ_GRID_EVERY);
		eq_glue_set_every(&g, EQ_GRID_EVERY);
		for (int i = 0; i < 60; i++) {
			uint32_t msgs = g.n.messages;

			if ((i % 7) < (taken % 4)) {
				now += 250;     /* taken, on the thinned grid */
				radiant_act_advance(&g.core, now);
				continue;
			}
			zassert_true(slot(250), "%d, %d", taken, i);
			zassert_equal(g.n.messages - msgs, 1u);
		}
	}
}

/* A radio slot as eq_radio.c runs it: at the rate the glue asks for. */
static uint32_t rated_slot(void)
{
	uint32_t every = eq_glue_every(&g);

	eq_glue_set_every(&g, every);
	zassert_true(slot(every == 1u ? 8u : 250u), "every radio slot carries a message");
	return every;
}

/* Quiet (radiant_act_set_quiet): a gear changer that groups needs its radio
 * for the search, so it beacons at the standby rate although it is awake.
 * A command or a motion is given the fast rate, a window too, and the end of
 * the quiet puts the normal rate back at once. */
ZTEST(eq_glue, test_quiet_beacons_at_the_standby_rate)
{
	static const uint8_t move[] = { RADIANT_ACT_OP_MOVE_TO, 80 };
	uint32_t msgs;
	uint32_t left;
	uint32_t n;
	int64_t t0;

	start(RADIANT_ACT_PERIOD_STANDBY, 60000);
	(void)paired_slot();
	radiant_act_confirm_stationary(&g.core, now);
	zassert_equal(rated_slot(), 1u, "awake");
	radiant_act_set_quiet(&g.core, now, true);
	msgs = g.n.messages;
	left = g.n.left_out;
	for (int i = 0; i < 10; i++) {
		zassert_equal(rated_slot(), EQ_GRID_EVERY);
	}
	zassert_equal(g.n.messages - msgs, 10);
	zassert_equal(g.n.left_out - left, 10 * (EQ_GRID_EVERY - 1));

	/* a command: the fast rate for 2 s, and its answer */
	n = command(RC, sizeof(RC));
	t0 = now;
	while (now - t0 < RADIANT_ACT_QUIET_FAST_MS - 8) {
		zassert_equal(rated_slot(), 1u, "at %d ms", (int)(now - t0));
	}
	zassert_equal(result_of(n, 0, 8), RADIANT_ACT_STATE_NONE);
	{
		uint8_t state = RADIANT_ACT_STATE_NONE;
		uint8_t reason;

		zassert_true(radiant_act_ctl_result(&ctl, n, &state, &reason));
		zassert_equal(state, RADIANT_ACT_COMPLETED);
	}
	slots(4, 8);
	zassert_equal(rated_slot(), EQ_GRID_EVERY, "quiet again");

	/* a motion: the fast rate to its end */
	(void)command(move, sizeof(move));
	zassert_equal(rated_slot(), 1u);
	for (n = 0; n < 4000u && (n < 300u || g.core.motion != RADIANT_ACT_NO_PROC); n++) {
		if (g.core.motion != RADIANT_ACT_NO_PROC) {
			zassert_equal(rated_slot(), 1u);
		} else {
			(void)rated_slot();
		}
	}
	zassert_equal(g.core.motion, RADIANT_ACT_NO_PROC);
	zassert_equal(rated_slot(), EQ_GRID_EVERY);

	/* over: awake as before, at once */
	radiant_act_set_quiet(&g.core, now, false);
	zassert_equal(eq_glue_every(&g), 1u);
	/* and its own window is fast, quiet or not (28.1.1) */
	radiant_act_set_quiet(&g.core, now, true);
	zassert_equal(eq_glue_every(&g), EQ_GRID_EVERY);
	zassert_ok(radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_equal(eq_glue_every(&g), 1u);
}

/* Bursts: three packets in order make a command; anything else is dropped
 * and counted, and the next start recovers. */
ZTEST(eq_glue, test_burst_assembly)
{
	static const uint8_t move[] = { RADIANT_ACT_OP_MOVE_TO, 40 };
	uint8_t burst[24];
	uint32_t counter;
	uint32_t whole;
	uint32_t broken;

	start(0, 0);
	(void)paired_slot();
	whole = g.n.rx_bursts;
	broken = g.n.rx_broken;

	/* a continuation with no start */
	zassert_is_null(eq_glue_burst(&g, now, 1, false, burst));
	zassert_is_null(eq_glue_burst(&g, now, 2, true, burst));
	zassert_equal(g.n.rx_bursts, whole);
	zassert_true(g.n.rx_broken > broken);

	/* a burst that ends after two packets */
	broken = g.n.rx_broken;
	zassert_ok(radiant_act_ctl_command(&ctl, now, move, sizeof(move), 0, burst, &counter));
	zassert_is_null(eq_glue_burst(&g, now, 0, false, &burst[0]));
	zassert_is_null(eq_glue_burst(&g, now, 1, true, &burst[8]));
	zassert_equal(g.n.rx_bursts, whole);
	zassert_equal(g.n.rx_broken, broken + 1u);

	/* the same command whole */
	counter = command(move, sizeof(move));
	zassert_equal(g.n.rx_bursts, whole + 1u);
	zassert_equal(result_of(counter, 40, 250), RADIANT_ACT_COMPLETED);
	zassert_equal(stub_state()->position, 40);
}

/* Bursts are assembled by their sequence numbers: packets out of order are
 * a broken burst, dropped before the core sees (and counts) a bad tag. */
ZTEST(eq_glue, test_burst_out_of_order)
{
	static const uint8_t move[] = { RADIANT_ACT_OP_MOVE_TO, 55 };
	uint8_t burst[24];
	uint32_t counter;
	uint32_t whole, broken, tags;
	int s;

	start(0, 0);
	s = paired_slot();
	whole = g.n.rx_bursts;
	broken = g.n.rx_broken;
	tags = g.core.slots[s].failed_tags;

	/* 0, 2, 1: the last packet's bytes would land in the middle */
	zassert_ok(radiant_act_ctl_command(&ctl, now, move, sizeof(move), 0, burst, &counter));
	zassert_is_null(eq_glue_burst(&g, now, 0, false, &burst[0]));
	zassert_is_null(eq_glue_burst(&g, now, 2, false, &burst[16]));
	zassert_is_null(eq_glue_burst(&g, now, 1, true, &burst[8]));
	zassert_equal(g.n.rx_bursts, whole, "never handed to the core");
	zassert_equal(g.n.rx_broken, broken + 1u, "one broken burst, counted once");
	zassert_equal(g.core.slots[s].failed_tags, tags, "not a bad tag");

	/* 0, 1, 1 (a repeated packet): broken too */
	broken = g.n.rx_broken;
	zassert_is_null(eq_glue_burst(&g, now, 0, false, &burst[0]));
	zassert_is_null(eq_glue_burst(&g, now, 1, false, &burst[8]));
	zassert_is_null(eq_glue_burst(&g, now, 1, true, &burst[8]));
	zassert_equal(g.n.rx_bursts, whole);
	zassert_equal(g.n.rx_broken, broken + 1u);
	zassert_equal(stub_state()->position, 0, "nothing ran");

	/* the same burst in order runs */
	zassert_is_null(eq_glue_burst(&g, now, 0, false, &burst[0]));
	zassert_is_null(eq_glue_burst(&g, now, 1, false, &burst[8]));
	zassert_not_null(eq_glue_burst(&g, now, 2, true, &burst[16]));
	zassert_equal(g.n.rx_bursts, whole + 1u);
	zassert_equal(result_of(counter, 40, 250), RADIANT_ACT_COMPLETED);
	zassert_equal(stub_state()->position, 55);
}

/* A single frame reaches the core: a public page 70 asks for page 48. */
ZTEST(eq_glue, test_frame_request)
{
	struct radiant_act_p70 r = {
		.command_type = 1, .serial = 0xFFFF, .descriptor_1 = 0xFF,
		.descriptor_2 = 0xFF, .page = RADIANT_ACT_PAGE_DISCOVERY, .times = 2,
	};
	uint8_t frame[8];
	bool seen48 = false;

	start(0, 0);
	slots(4, 250); /* past the first page 48 after the start */
	zassert_ok(radiant_act_p70_encode(&r, frame));
	(void)eq_glue_frame(&g, now, frame);
	zassert_equal(g.n.rx_frames, 1);
	for (int i = 0; i < 4 && !seen48; i++) {
		struct radiant_act_tx tx;

		(void)eq_glue_slot(&g, now, &tx);
		seen48 = tx.packets[0][0] == RADIANT_ACT_PAGE_DISCOVERY;
		now += 250;
	}
	zassert_true(seen48, "page 48 answers the request");
}

/* The stored records: a slot packed, a power cycle (a new core and a new
 * session), the slot applied: the controller's commands verify again once
 * it hears the new session's page 48. */
ZTEST(eq_glue, test_slot_record_survives_power_cycle)
{
	static const uint8_t move[] = { RADIANT_ACT_OP_MOVE_TO, 7 };
	struct eq_nvm_slot rec;
	struct eq_nvm_lock lock;
	struct eq_nvm_params params;
	struct eq_nvm_map map;
	uint32_t old_session;
	int s;

	start(0, 0);
	s = paired_slot();
	g.core.locked = true;
	eq_nvm_slot_pack(&g.core.slots[s], &rec);
	eq_nvm_lock_pack(&g.core, &lock);
	eq_nvm_params_pack(&g.core, &params);
	eq_nvm_map_pack(&g.core, &map);
	zassert_equal(rec.version, EQ_NVM_VERSION);
	zassert_mem_equal(rec.k_slot, K_SLOT, 16);
	/* values no fresh core holds: the restore, not the defaults, gives them */
	params.values[0] = 0x123456;
	params.set |= 1u;
	map.used = 0x0001u;
	memcpy(map.entries[0], (const uint8_t[5]){ 0x01, 0x02, 0x03, 0x04, 0x05 }, 5);
	old_session = g.core.session_id;

	start(0, 0);
	zassert_not_equal(g.core.session_id, old_session, "a cold start draws a new session");
	zassert_equal(radiant_act_used_slots(&g.core), 0);
	zassert_ok(eq_nvm_slot_apply(&g.core, (uint8_t)s, &rec));
	zassert_ok(eq_nvm_lock_apply(&g.core, &lock));
	zassert_ok(eq_nvm_params_apply(&g.core, &params));
	zassert_ok(eq_nvm_map_apply(&g.core, &map));
	zassert_equal(radiant_act_used_slots(&g.core), 1);
	zassert_true(g.core.locked);
	zassert_equal(g.core.params[0], 0x123456);
	zassert_true((g.core.params_set & 1u) != 0u);
	zassert_equal(g.core.map_used, 0x0001u);
	zassert_equal(g.core.input_map[0][4], 0x05);
	zassert_mem_equal(g.core.slots[s].k_slot, K_SLOT, 16);
	g.core.locked = false; /* the commands below need it open */
	g.core.map_used = 0;

	slots(4, 250); /* page 48: the controller moves to the new session */
	zassert_equal(ctl.session_id, g.core.session_id);
	/* a new session: no control session until Request Control */
	zassert_equal(result_of(command(move, sizeof(move)), 40, 250), RADIANT_ACT_REJECTED);
	request_control();
	zassert_equal(result_of(command(move, sizeof(move)), 40, 250), RADIANT_ACT_COMPLETED);
	zassert_equal(stub_state()->position, 7);

	/* a record of another layout is refused, the slot left alone */
	rec.version = EQ_NVM_VERSION + 1u;
	zassert_equal(eq_nvm_slot_apply(&g.core, (uint8_t)s, &rec), -EINVAL);
	zassert_equal(radiant_act_used_slots(&g.core), 1);
}

/* 28.1.6: a slot stored while it was pending is freed by the reset, its 10 s
 * being gone with the RAM. That is no removal: the root is not rotated
 * (28.2.5). A confirmed one comes back with its description. */
ZTEST(eq_glue, test_pending_slot_is_freed_by_a_reset)
{
	static const uint8_t K_NEW[16] = { 0x77, 1, 2, 3 };
	struct eq_nvm_slot rec;
	struct eq_nvm_slot conf;
	uint32_t generation;
	int s;

	start(0, 0);
	s = radiant_act_pair_radiant(&g.core, now, K_NEW, RADIANT_ACT_ROUTE_APP,
				     RADIANT_ACT_ROLE_RIDER, true);
	zassert_true(s >= 0);
	eq_nvm_slot_pack(&g.core.slots[s], &rec);
	zassert_equal(rec.pending, 1);
	zassert_equal(rec.unheard, 1);
	conf = rec;
	conf.pending = 0;
	conf.has_desc_rev = 1;
	conf.desc_rev = 3;

	start(0, 0);
	g.core.s28.x_auth = true;
	generation = g.core.s28.generation;
	zassert_ok(eq_nvm_slot_apply(&g.core, (uint8_t)s, &rec));
	zassert_equal(radiant_act_used_slots(&g.core), 0, "freed");
	zassert_false(g.core.slots[s].has_key);
	zassert_equal(g.core.s28.generation, generation, "not a removal");
	eq_nvm_slot_pack(&g.core.slots[s], &rec);
	zassert_equal(rec.used, 0, "and stored as empty next");

	zassert_ok(eq_nvm_slot_apply(&g.core, (uint8_t)s, &conf));
	zassert_equal(radiant_act_used_slots(&g.core), 1);
	zassert_true(g.core.slots[s].desc_held);
	zassert_equal(g.core.slots[s].desc_rev, 3);
}

/* Owner ruling 121: whether a slot was heard is stored with it, in the byte that was
 * the record's padding. Older firmware wrote 0 there: such a slot's loss counts. */
BUILD_ASSERT(offsetof(struct eq_nvm_slot, unheard) ==
	     offsetof(struct eq_nvm_slot, battery_status) + 1u);
BUILD_ASSERT(sizeof(struct eq_nvm_slot) == 112u);

ZTEST(eq_glue, test_slot_heard_is_stored)
{
	struct eq_nvm_slot rec;
	int s;

	start(0, 0);
	s = radiant_act_pair_radiant(&g.core, now, K_SLOT, RADIANT_ACT_ROUTE_APP,
				     RADIANT_ACT_ROLE_RIDER, false);
	zassert_true(s >= 0);
	for (int heard = 0; heard < 2; heard++) {
		g.core.slots[s].heard = heard != 0;
		eq_nvm_slot_pack(&g.core.slots[s], &rec);
		zassert_equal(rec.unheard, heard == 0);
		zassert_ok(eq_nvm_slot_apply(&g.core, (uint8_t)s, &rec));
		zassert_equal(g.core.slots[s].heard, heard != 0);
	}
	g.core.slots[s].heard = false;
	rec.unheard = 0;                /* older firmware */
	zassert_ok(eq_nvm_slot_apply(&g.core, (uint8_t)s, &rec));
	zassert_true(g.core.slots[s].heard);
}

/* The retained block: after a warm reset the session id and the counters
 * resume, so the controller's next command verifies with no page 48. */
ZTEST(eq_glue, test_retained_session_resumes)
{
	static const uint8_t move[] = { RADIANT_ACT_OP_MOVE_TO, 9 };
	struct radiant_act_retained ret;
	struct eq_nvm_slot rec;
	uint32_t session;
	int s;

	start(0, 0);
	s = paired_slot();
	zassert_equal(result_of(command(move, sizeof(move)), 40, 250), RADIANT_ACT_COMPLETED);
	radiant_act_retain(&g.core, &ret);
	eq_nvm_slot_pack(&g.core.slots[s], &rec);
	session = g.core.session_id;

	start(0, 0);
	zassert_ok(eq_nvm_slot_apply(&g.core, (uint8_t)s, &rec));
	zassert_true(eq_glue_resume(&g, &ret));
	zassert_equal(g.core.session_id, session);
	zassert_true(g.core.slots[s].session_active, "the control session resumes too");

	/* the controller never heard a new page 48, and asks nothing again */
	static const uint8_t back[] = { RADIANT_ACT_OP_MOVE_TO, 3 };
	uint32_t counter = command(back, sizeof(back));

	zassert_equal(result_of(counter, 40, 250), RADIANT_ACT_COMPLETED);
	zassert_equal(stub_state()->position, 3);

	/* a block that fails its check starts a new session */
	ret.session_id ^= 1u;
	start(0, 0);
	zassert_ok(eq_nvm_slot_apply(&g.core, (uint8_t)s, &rec));
	zassert_false(eq_glue_resume(&g, &ret));
	zassert_false(g.core.slots[s].session_active);
}

/* Owner ruling 103: after a crash or a hang the block is not used though it
 * verifies. The command that ran last may not be in it, and must not run
 * again when the controller repeats it. */
ZTEST(eq_glue, test_a_crash_starts_a_new_session)
{
	static const uint8_t move[] = { RADIANT_ACT_OP_MOVE_TO, 9 };
	struct radiant_act_retained ret;
	struct eq_nvm_slot rec;
	uint8_t burst[24];
	uint32_t session, counter;
	int s;

	start(0, 0);
	s = paired_slot();
	radiant_act_retain(&g.core, &ret);      /* the block before the command */
	eq_nvm_slot_pack(&g.core.slots[s], &rec);
	zassert_ok(radiant_act_ctl_command(&ctl, now, move, sizeof(move), 0, burst, &counter));
	for (uint8_t i = 0; i < 3; i++) {
		(void)eq_glue_burst(&g, now, i, i == 2u, &burst[8u * i]);
	}
	zassert_equal(result_of(counter, 40, 250), RADIANT_ACT_COMPLETED);
	session = g.core.session_id;

	start(0, 0);
	zassert_ok(eq_nvm_slot_apply(&g.core, (uint8_t)s, &rec));
	zassert_true(radiant_act_retained_ok(&ret));
	zassert_false(eq_glue_restart(&g, &ret, true));
	zassert_false(radiant_act_retained_ok(&ret), "nor by a later warm reset");
	zassert_not_equal(g.core.session_id, session);
	zassert_false(g.core.slots[s].session_active);
	zassert_false(g.core.slots[s].has_last_counter);
	zassert_true(g.core.slots[s].used, "still paired");
	for (uint8_t i = 0; i < 3; i++) {
		(void)eq_glue_burst(&g, now, i, i == 2u, &burst[8u * i]);
	}
	for (int i = 0; i < 40; i++) {
		now += 250;
		radiant_act_advance(&g.core, now);
	}
	zassert_equal(stub_state()->position, 0, "the repeated command does not run");

	/* any other reset resumes as before */
	start(0, 0);
	zassert_ok(eq_nvm_slot_apply(&g.core, (uint8_t)s, &rec));
	radiant_act_retain(&g.core, &ret);
	session = ret.session_id;
	start(0, 0);
	zassert_ok(eq_nvm_slot_apply(&g.core, (uint8_t)s, &rec));
	zassert_true(eq_glue_restart(&g, &ret, false));
	zassert_equal(g.core.session_id, session);
}

/* 28.2.5: the root, its generation and the epoch as one record, back into
 * the next start's configuration. */
ZTEST(eq_glue, test_xauth_record)
{
	struct eq_nvm_xauth x;
	struct radiant_act_config cfg;

	start(0, 0);
	g.core.s28.has_root = true;
	memset(g.core.s28.k_bcast, 0x5A, 16);
	g.core.s28.generation = 6;
	g.core.s28.epoch = 2;
	eq_nvm_xauth_pack(&g.core, &x);
	zassert_equal(x.generation, 6);
	zassert_equal(x.epoch, 2);

	eq_glue_config(&eq_kind, &cfg);
	zassert_ok(eq_nvm_xauth_config(&cfg, &x));
	zassert_true(cfg.has_root);
	zassert_equal(cfg.generation, 6);
	zassert_equal(cfg.k_bcast[15], 0x5A);
	zassert_true(cfg.has_epoch, "the epoch comes back with its root");
	zassert_equal(cfg.epoch, 2);

	/* a restart under that root advances E before first use (28.2.4):
	 * the first session of the new core is epoch 3, never 0 again */
	cfg.devnum = DEVNUM;
	cfg.x_auth = true;
	now = 1000;
	zassert_ok(eq_glue_init(&g, &eq_kind, &cfg, &IO, now));
	zassert_equal(g.core.s28.epoch, 3);
	zassert_equal(g.core.s28.generation, 6);
	zassert_equal(g.core.s28.k_bcast[0], 0x5A);

	/* no root stored: no epoch either */
	x.version = EQ_NVM_VERSION;
	x.has_root = 0;
	zassert_ok(eq_nvm_xauth_config(&cfg, &x));
	zassert_false(cfg.has_epoch);
	x.version = 0;
	zassert_equal(eq_nvm_xauth_config(&cfg, &x), -EINVAL);
}

/* A failed tagged burst (actuator 14.3, owner ruling 66, 2026-12-21): the
 * app hands the message in flight back after EVENT_TRANSFER_TX_FAILED, and
 * a terminal answer goes again once, counted; the controller that lost it
 * learns the result from the resend. A second failure sends nothing more. */
ZTEST(eq_glue, test_failed_tagged_answer_goes_again_once)
{
	struct radiant_act_tx tx;
	uint32_t n;
	bool found = false;

	start(0, 0);
	(void)paired_slot();
	n = command(RC, sizeof(RC));
	for (int i = 0; i < 40 && !found; i++) {
		/* not heard: lost on the air */
		found = eq_glue_slot(&g, now, &tx) && tx.npackets == 2u && tx.counter == n &&
			radiant_act_state_terminal(tx.packets[0][1] & 0x0Fu);
		now += 250;
		radiant_act_advance(&g.core, now);
	}
	zassert_true(found, "a terminal tagged answer");
	zassert_false(radiant_act_ctl_result(&ctl, n, NULL, NULL));
	zassert_true(eq_glue_tagged_failed(&g, &tx));
	zassert_equal(g.n.resent, 1u);
	zassert_equal(result_of(n, 8, 250), RADIANT_ACT_COMPLETED);
	zassert_false(eq_glue_tagged_failed(&g, &tx), "once");
	zassert_equal(g.n.resent, 1u);
}

/* A slot whose answers the kind sends its own way (a front's to its rear) has
 * none on this channel, and the pages go on in their place. */
ZTEST(eq_glue, test_relayed_slot_gets_no_tagged_answers_here)
{
	struct radiant_act_tx tx;
	uint8_t burst[24];
	uint32_t counter;
	uint32_t pages = 0u;

	start(0, 0);
	g.relayed_slot = (uint8_t)paired_slot();
	/* on the controller's own channel: the core gets it, not eq_glue */
	zassert_ok(radiant_act_ctl_command(&ctl, now, RC, sizeof(RC), 0, burst,
					   &counter));
	zassert_not_null(radiant_act_radiant_receive(&g.core, now, burst, 24));
	for (int i = 0; i < 40; i++) {
		if (eq_glue_slot(&g, now, &tx)) {
			zassert_equal(1u, tx.npackets, "a tagged answer at %d", i);
			pages++;
		}
		now += 250;
		radiant_act_advance(&g.core, now);
	}
	zassert_true(pages >= 30u, "%u", pages);
}

/* The same controller on this channel (a regrouping removes the old slot
 * here): it is answered here, or it waits in vain for each step. */
ZTEST(eq_glue, test_relayed_slot_is_answered_where_it_asks)
{
	uint32_t counter;

	start(0, 0);
	g.relayed_slot = (uint8_t)paired_slot();
	counter = command(RC, sizeof(RC));
	zassert_equal(result_of(counter, 40, 250), RADIANT_ACT_COMPLETED);
}

/* The radio's side of the slot divisor (radiant_ant_master_slot_every_set()),
 * on the 273 grid from `rad.t0`: the slot after a transmission is staged at
 * once, a larger divisor counts from that one, a smaller one takes it back to
 * the first slot still to come. */
static struct {
	int64_t t0;
	int64_t at;             /* the slot last sent */
	int64_t next;           /* the slot staged */
} rad;

static int64_t slot_ms(int64_t n)
{
	return rad.t0 + (n * 273 * 1000) / 32768;
}

static void radio_rate(void)
{
	uint8_t want = eq_glue_every(&g);
	int64_t first = rad.at + 1;

	if (want < g.every) {
		while (slot_ms(first) <= now) {
			first++;
		}
		rad.next = MIN(rad.next, first);
	}
	eq_glue_set_every(&g, want);
}

/* The staged slot goes out. Returns which it was. */
static int64_t radio_slot(void)
{
	struct radiant_act_tx tx;

	rad.at = rad.next;
	rad.next += g.every;
	now = slot_ms(rad.at);
	radiant_act_advance(&g.core, now);
	(void)eq_glue_slot(&g, now, &tx);
	radio_rate();
	return rad.at;
}

/* A front with a coordinator that commands it on the coordinator's channel,
 * at rest, its own beacon at the standby rate. Returns a kept slot. */
static int64_t followed_front(void)
{
	start(RADIANT_ACT_PERIOD_STANDBY, 60000);
	g.coordinator_elsewhere = true;
	(void)paired_slot();
	radiant_act_confirm_stationary(&g.core, now);
	for (uint8_t i = 0; i < g.core.cfg.table_size; i++) {
		if (g.core.slots[i].used) {
			g.core.slots[i].role = RADIANT_ACT_ROLE_COORDINATOR;
		}
	}
	rad.t0 = now + 8;
	rad.at = 0;
	rad.next = 0;
	while (now < rad.t0 + EQ_GLUE_OWN_MS + 500) {
		(void)radio_slot();
	}
	zassert_equal(rad.next - rad.at, EQ_GRID_EVERY);
	return radio_slot();
}

/* A window has ended with a controller paired in it: a configuration app slot,
 * which waits for its role. */
static struct radiant_act_slot *app_joins(void)
{
	uint8_t key[16];
	int slot;

	memset(key, 0x6B, sizeof(key));
	(void)radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_APP,
				      RADIANT_ACT_LOCAL);
	radio_rate();
	slot = radiant_act_pair_radiant(&g.core, now, key, RADIANT_ACT_ROUTE_APP,
					RADIANT_ACT_ROLE_CONFIG_APP, false);
	zassert_true(slot >= 0);
	(void)radio_slot();
	g.core.s28.win = RADIANT_ACT_WIN_NONE;
	(void)radio_slot();
	return radiant_act_slot_of(&g.core, (uint8_t)slot);
}

/* Its own slots come at the standby rate though it is awake and moving, and
 * every slot again for a window or for a while after a command on its own
 * channel. */
ZTEST(eq_glue, test_a_followed_coordinator_frees_the_own_channel)
{
	uint32_t msgs;
	int64_t kept;
	int64_t t0;

	start(RADIANT_ACT_PERIOD_STANDBY, 60000);
	g.coordinator_elsewhere = true;
	zassert_equal(rated_slot(), 1u, "no controller");
	(void)paired_slot();
	radiant_act_confirm_stationary(&g.core, now);
	zassert_equal(rated_slot(), 1u, "a remote only");

	kept = followed_front();
	msgs = g.n.messages;
	for (int i = 1; i <= 10; i++) {
		zassert_equal(radio_slot(), kept + i * EQ_GRID_EVERY);
	}
	zassert_equal(g.n.messages - msgs, 10, "a message in every radio slot");
	zassert_false(radiant_act_standby(&g.core), "awake all the time");
	/* its slot is lent (eq_gpair_old_lent()): it is still to be heard */
	for (int lent = 1; lent >= 0; lent--) {
		for (uint8_t i = 0; i < g.core.cfg.table_size; i++) {
			if (g.core.slots[i].used) {
				g.core.slots[i].role = lent != 0
					? RADIANT_ACT_ROLE_CONFIG_APP
					: RADIANT_ACT_ROLE_COORDINATOR;
			}
		}
		zassert_equal(eq_glue_every(&g), lent != 0 ? 1u : EQ_GRID_EVERY);
		g.followed_lent = lent != 0;
		zassert_equal(eq_glue_every(&g), EQ_GRID_EVERY);
	}
	radiant_act_wake(&g.core, now, true);
	radio_rate();
	kept = radio_slot();
	zassert_equal(rad.next, kept + EQ_GRID_EVERY, "a command heard elsewhere");

	(void)command(RC, sizeof(RC));
	radio_rate();
	t0 = now;
	while (now - t0 < EQ_GLUE_OWN_MS - 16) {
		int64_t was = rad.at;

		zassert_equal(radio_slot(), was + 1, "at %d ms", (int)(now - t0));
	}
	while (now - t0 < EQ_GLUE_OWN_MS + 300) {
		(void)radio_slot();
	}
	/* and back in the slots an observer at the standby rate listens to */
	zassert_equal((rad.at - kept) % EQ_GRID_EVERY, 0, "%d", (int)(rad.at - kept));
	zassert_equal(rad.next, rad.at + EQ_GRID_EVERY);

	radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_APP, RADIANT_ACT_LOCAL);
	radio_rate();
	kept = rad.at;
	zassert_equal(radio_slot(), kept + 1, "a window");

	/* the window ends: the one just paired still has steps to do here */
	(void)app_joins();
	t0 = now;
	while (now - t0 < EQ_GLUE_JOIN_MS - 16) {
		kept = rad.at;
		zassert_equal(radio_slot(), kept + 1, "%d ms after", (int)(now - t0));
		if ((now - t0) % 5000 < 9 && now - t0 < EQ_GLUE_JOIN_MS - EQ_GLUE_OWN_MS) {
			/* a step of it is a command here: no less time for that */
			(void)command(RC, sizeof(RC));
		}
	}
	while (now - t0 < EQ_GLUE_JOIN_MS + 300) {
		(void)radio_slot();
	}
	zassert_equal(rad.next, rad.at + EQ_GRID_EVERY);
}

/* Every slot until `ms` from now, then the standby rate again. */
static void every_slot_for(int64_t ms)
{
	int64_t t0 = now;

	while (now - t0 < ms - 16) {
		int64_t was = rad.at;

		zassert_equal(radio_slot(), was + 1, "%d ms after", (int)(now - t0));
	}
	while (now - t0 < ms + 300) {
		(void)radio_slot();
	}
	zassert_equal(rad.next, rad.at + EQ_GRID_EVERY);
}

/* Owner ruling 112: the one that joins confirmed its slot and is gone. */
ZTEST(eq_glue, test_a_joining_that_goes_silent_ends)
{
	(void)followed_front();
	(void)app_joins();
	every_slot_for(EQ_GLUE_SILENT_MS);
}

/* Part `i` of a rear's key set (page 61) on the own channel. */
static void key_part(uint8_t i)
{
	uint8_t scalar[32];
	uint8_t pub[32];
	uint8_t set[36];
	uint8_t page[8];

	memset(scalar, 0x42, sizeof(scalar));
	zassert_ok(radiant_act_public_key(scalar, pub));
	zassert_ok(radiant_act_key_set(pub, set));
	zassert_ok(radiant_act_key_frame_encode(RADIANT_ACT_PAGE_PAIRING_REPLY, i, set, page));
	(void)eq_glue_frame(&g, now, page);
}

static void window(uint8_t which)
{
	(void)radiant_act_open_window(&g.core, now, which, RADIANT_ACT_LOCAL);
	radio_rate();
}

/* `ms` of slots, looked at in each as kind_shifting.c does twice a second: how
 * long until eq_glue_silent_window() ended the window, -1 not. */
static int64_t looked(int64_t ms)
{
	int64_t t0 = now;

	while (now - t0 < ms) {
		(void)radio_slot();
		if (eq_glue_silent_window(&g, now)) {
			radio_rate();
			return now - t0;
		}
	}
	return -1;
}

/* Owner ruling 112: a key exchange that stops half way ends the window, and the
 * coordinator is heard again at once. */
ZTEST(eq_glue, test_a_silent_key_exchange_ends_the_window)
{
	int64_t t;

	for (uint8_t parts = 1; parts < RADIANT_ACT_PAIR_KEY_FRAMES; parts++) {
		(void)followed_front();
		window(RADIANT_ACT_WINDOW_APP);
		zassert_equal(looked(8000), -1);
		for (uint8_t i = 0; i < parts; i++) {
			zassert_equal(looked(100), -1);
			key_part(i);
		}
		t = looked(RADIANT_ACT_WINDOW_MS);
		zassert_within(t, EQ_GLUE_SILENT_MS, 16, "%d parts: %d", parts, (int)t);
		zassert_equal(g.core.window, RADIANT_ACT_WINDOW_CLOSED);
		zassert_false(radiant_act_pairing_busy(&g.core));
		zassert_false(eq_glue_silent_window(&g, now), "once");
		(void)radio_slot();
		(void)radio_slot();     /* the kept one */
		zassert_equal(rad.next - rad.at, EQ_GRID_EVERY, "the standby rate at once");

		/* the next window is a new one: its whole time */
		window(RADIANT_ACT_WINDOW_APP);
		zassert_equal(looked(RADIANT_ACT_WINDOW_MS + 500), -1);
		zassert_equal(g.core.window, RADIANT_ACT_WINDOW_CLOSED);
	}
}

/* A key exchange as slow as the core lets it be succeeds; its slot is there to be
 * confirmed. */
ZTEST(eq_glue, test_a_slow_key_exchange_is_not_ended)
{
	(void)followed_front();
	window(RADIANT_ACT_WINDOW_APP);
	zassert_equal(looked(20000), -1, "the front's keys took long");
	for (uint8_t i = 0; i < RADIANT_ACT_PAIR_KEY_FRAMES; i++) {
		key_part(i);
		zassert_equal(looked(i == 0u ? 500 : RADIANT_ACT_PAIR_PARTIAL_MS - 50), -1);
		key_part(i);            /* its acknowledgement was lost */
	}
	zassert_equal(looked(RADIANT_ACT_PAIR_COLLECT_MS), -1);
	zassert_equal(g.core.s28.status, RADIANT_ACT_PAIR_ACCEPTED);
	zassert_true(g.core.s28.has_slot);
}

/* The coordinator joined and has the answer to its Set Role, or gave an old slot of
 * its own back: it goes on on its own channel, where this one must listen. Until
 * 2026-12-23 every own slot went on for 3 s and the first commands were not heard. */
ZTEST(eq_glue, test_a_delivered_answer_frees_the_own_channel)
{
	for (int gone = 0; gone < 2; gone++) {
		struct radiant_act_tx tx = { .npackets = 2u };
		struct radiant_act_slot *s;

		(void)followed_front();
		s = app_joins();
		tx.tagged_to = s->index;
		eq_glue_tagged_done(&g, now, &tx);
		for (int i = 0; i < 120; i++) {
			int64_t was = rad.at;

			zassert_equal(radio_slot(), was + 1, "it still waits for its role");
		}
		if (gone != 0) {
			s->used = false;
		} else {
			s->role = RADIANT_ACT_ROLE_COORDINATOR;
		}
		(void)radio_slot();
		eq_glue_tagged_done(&g, now, &tx);
		eq_glue_joined(&g, now);        /* the kind says so later */
		every_slot_for(EQ_GLUE_STEP_MS);
	}
}

/* A controller that removed itself: its answer alone is still to come. */
ZTEST(eq_glue, test_a_removal_of_itself_keeps_the_own_channel_for_a_second)
{
	uint8_t remove[2] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, 0u };
	uint8_t key[16];
	int slot;

	(void)followed_front();
	memset(key, 0x6D, sizeof(key));
	slot = radiant_act_pair_radiant(&g.core, now, key, RADIANT_ACT_ROUTE_APP,
					RADIANT_ACT_ROLE_COORDINATOR, false);
	zassert_true(slot >= 0);
	remove[1] = ctl.slot;
	(void)command(remove, sizeof(remove));
	zassert_is_null(radiant_act_slot_of(&g.core, ctl.slot));
	radio_rate();
	every_slot_for(EQ_GLUE_GONE_MS);
}

/* A window without room for the one it is open for: its coordinator is heard again
 * after a while, and frame 0 still says so to who asks. */
ZTEST(eq_glue, test_a_full_window_does_not_keep_the_own_channel)
{
	bool said = false;

	(void)followed_front();
	for (uint8_t i = 0; radiant_act_room_for(&g.core, RADIANT_ACT_ROLE_CONFIG_APP) != 0u;
	     i++) {
		uint8_t key[16];

		memset(key, 0x20 + i, sizeof(key));
		zassert_true(radiant_act_pair_radiant(&g.core, now, key, RADIANT_ACT_ROUTE_APP,
						      RADIANT_ACT_ROLE_RIDER, false) >= 0);
	}
	window(RADIANT_ACT_WINDOW_APP);
	every_slot_for(EQ_GLUE_SILENT_MS);
	zassert_equal(g.core.window, RADIANT_ACT_WINDOW_APP, "it is still open");
	for (int i = 0; i < 80; i++) {
		struct radiant_act_tx tx;

		rad.at = rad.next;
		rad.next += g.every;
		now = slot_ms(rad.at);
		if (eq_glue_slot(&g, now, &tx) && tx.packets[0][0] == RADIANT_ACT_PAGE_PAIRING) {
			struct radiant_act_pair_decoded fr;

			radiant_act_pair_decode(tx.packets[0], &fr);
			said = said || (fr.frame == RADIANT_ACT_PF_BEACON && fr.beacon.room == 0u);
		}
	}
	zassert_true(said, "no room, to who looks");
	/* a slot goes: a key exchange may come */
	for (uint8_t i = 0; i < g.core.cfg.table_size; i++) {
		if (g.core.slots[i].used && g.core.slots[i].role == RADIANT_ACT_ROLE_RIDER) {
			g.core.slots[i].used = false;
			break;
		}
	}
	(void)radio_slot();
	(void)radio_slot();
	zassert_equal(rad.next, rad.at + 1);
}

/* Not for these: no exchange begun, a window for remotes, a component whose
 * coordinator commands it on its own channel. */
ZTEST(eq_glue, test_other_windows_keep_their_time)
{
	for (int c = 0; c < 3; c++) {
		(void)followed_front();
		g.coordinator_elsewhere = c != 2;
		window(c == 1 ? RADIANT_ACT_WINDOW_REMOTE : RADIANT_ACT_WINDOW_APP);
		if (c != 0) {
			key_part(0);
		}
		zassert_equal(looked(RADIANT_ACT_WINDOW_MS - 100), -1, "case %d", c);
		zassert_not_equal(g.core.window, RADIANT_ACT_WINDOW_CLOSED);
		(void)looked(500);
		zassert_equal(g.core.window, RADIANT_ACT_WINDOW_CLOSED);
	}
}

/* Bench 2026-12-23, rounds 20 and 23: the primary has its role, but the kind
 * learns it only from a message of the primary, which a radio busy with every
 * own slot does not hear. The slot's role alone ends the joining; so does a
 * slot removed again. */
ZTEST(eq_glue, test_the_joining_ends_with_the_slots_role)
{
	for (int removed = 0; removed < 2; removed++) {
		struct radiant_act_slot *s;
		int64_t t0;

		(void)followed_front();
		s = app_joins();
		while (now - s->last_used < 6000) {
			int64_t was = rad.at;

			zassert_equal(radio_slot(), was + 1, "no role yet");
		}
		if (removed != 0) {
			s->used = false;
		} else {
			s->role = RADIANT_ACT_ROLE_COORDINATOR;
		}
		t0 = now;
		while (now - t0 < EQ_GLUE_OWN_MS - 16) {
			int64_t was = rad.at;

			zassert_equal(radio_slot(), was + 1, "%d ms after", (int)(now - t0));
		}
		while (now - t0 < EQ_GLUE_OWN_MS + 300) {
			(void)radio_slot();
		}
		zassert_equal(rad.next, rad.at + EQ_GRID_EVERY);
	}
}

/* The primary has its role: the own channel need not wait out the rest. */
ZTEST(eq_glue, test_the_joining_ends_with_the_role)
{
	int64_t t0;

	(void)followed_front();
	radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_APP, RADIANT_ACT_LOCAL);
	radio_rate();
	(void)radio_slot();
	g.core.s28.win = RADIANT_ACT_WIN_NONE;
	(void)radio_slot();
	eq_glue_joined(&g, now);
	t0 = now;
	while (now - t0 < EQ_GLUE_OWN_MS - 16) {
		int64_t was = rad.at;

		zassert_equal(radio_slot(), was + 1, "%d ms after", (int)(now - t0));
	}
	while (now - t0 < EQ_GLUE_OWN_MS + 300) {
		(void)radio_slot();
	}
	zassert_equal(rad.next, rad.at + EQ_GRID_EVERY);
}

/* Nobody joins, or the one that joined goes silent: no role, and the window
 * runs out. That ends too, without anything that says so. */
ZTEST(eq_glue, test_a_joining_that_fails_ends)
{
	int64_t t0;

	(void)followed_front();
	radiant_act_open_window(&g.core, now, RADIANT_ACT_WINDOW_APP, RADIANT_ACT_LOCAL);
	radio_rate();
	t0 = now;
	while (radiant_act_pairing_busy(&g.core)) {
		int64_t was = rad.at;

		zassert_equal(radio_slot(), was + 1);
		zassert_true(now - t0 <= RADIANT_ACT_WINDOW_MS + 1000, "the window ends");
	}
	t0 = now;
	while (now - t0 < EQ_GLUE_JOIN_MS / 2) {
		(void)radio_slot();
	}
	(void)command(RC, sizeof(RC));  /* its last try does not extend it */
	while (now - t0 < EQ_GLUE_JOIN_MS + 300) {
		(void)radio_slot();
	}
	zassert_equal(rad.next, rad.at + EQ_GRID_EVERY);
}

/* The listening channel starts to search between two own slots: one own slot
 * at once, so that the search does not wait behind the staged one, and then
 * the slots that were kept before. */
ZTEST(eq_glue, test_a_search_does_not_wait_for_the_own_slot)
{
	for (int into = 1; into < 240; into += 7) {
		int64_t kept = followed_front();
		int64_t from;

		now = slot_ms(kept) + into;
		radiant_act_advance(&g.core, now);
		from = now;
		eq_glue_pull_in(&g);
		radio_rate();
		(void)radio_slot();
		zassert_true(now - from <= 9, "%d ms after %d", (int)(now - from), into);
		(void)radio_slot();
		while (rad.at < kept + EQ_GRID_EVERY) {
			(void)radio_slot();
		}
		zassert_equal(rad.at, kept + EQ_GRID_EVERY, "from %d ms: %d", into,
			      (int)(rad.at - kept));
		zassert_equal(radio_slot(), kept + 2 * EQ_GRID_EVERY);
	}
	g.coordinator_elsewhere = false;
	eq_glue_pull_in(&g);
	zassert_false(g.pull_in, "for such a component only");
}

/* A gear changer whose member listens to its standby beacon (keeps_slot): each
 * standby has the same slots, however long it was awake before, and awake the
 * kept one is told apart too. */
ZTEST(eq_glue, test_every_standby_keeps_the_same_slot)
{
	int64_t kept = -1;

	start(RADIANT_ACT_PERIOD_STANDBY, 500);
	g.keeps_slot = true;
	rad.t0 = now + 8;
	rad.at = 0;
	rad.next = 0;
	for (int round = 0; round < 40; round++) {
		int seen = 0;

		radiant_act_wake(&g.core, now, true);
		radio_rate();
		for (int i = 0; i < 90 + round || seen < 4; i++) {
			bool is;

			zassert_true(i < 400);
			rad.at = rad.next;
			rad.next += g.every;
			now = slot_ms(rad.at);
			radiant_act_advance(&g.core, now);
			is = eq_glue_kept(&g, now);
			(void)eq_glue_slot(&g, now, &(struct radiant_act_tx){ 0 });
			radio_rate();
			if (is) {
				kept = kept < 0 ? rad.at % EQ_GRID_EVERY : kept;
				zassert_equal(rad.at % EQ_GRID_EVERY, kept, "round %d", round);
			}
			if (rad.next - rad.at == EQ_GRID_EVERY) {
				zassert_true(is, "round %d: standby at slot %d", round,
					     (int)(rad.at % EQ_GRID_EVERY));
				seen++;
			}
		}
	}
}

/* The radio beside a Bluetooth connection with an event every `iv` us: a slot that
 * begins within 6 ms of one is refused 4 ms ahead, nothing says so, and the next
 * one is g.every slots on. Runs `ms` of standby from a wake on, with the app's tick
 * of 20 ms. Returns the longest time without a slot, in ms; `*moved` counts the
 * standby beacons at another place of the grid than the one before. */
static int refused_slots(uint32_t iv, uint32_t shift, int ms, int *moved)
{
	const uint32_t lead = 4000u;
	int64_t us = (now + 8) * 1000, end = us + (int64_t)ms * 1000;
	int64_t t0 = us, tick = us, last = us;
	int64_t next = 0;
	int64_t worst = 0;
	int place = -1;

#define AT(n) (t0 + (n) * 273000000 / 32768)
	*moved = 0;
	g.slot_us = 0;
	radiant_act_wake(&g.core, now, true);
	while (us < end) {
		bool no = (AT(next) + shift) % iv < 6000u;
		int64_t ev = no ? AT(next) - lead : AT(next);
		uint8_t want;

		us = MAX(us, MIN(ev, tick));
		now = us / 1000;
		radiant_act_advance(&g.core, now);
		if (ev <= us && no) {
			next += g.every;
			continue;
		}
		if (ev <= us) {
			worst = MAX(worst, us - last);
			last = us;
			if (g.every == EQ_GRID_EVERY) {
				*moved += place >= 0 && next % EQ_GRID_EVERY != place;
				place = (int)(next % EQ_GRID_EVERY);
			}
			next += g.every;
			if (g.keeps_slot) {
				(void)eq_glue_kept(&g, now);
			}
			(void)eq_glue_slot(&g, now, &(struct radiant_act_tx){ 0 });
		} else {
			tick += 20000;
		}
		want = eq_glue_every(&g);
		if (want < g.every) {
			while (next - g.every >= 0 && AT(next - 1) >= us + lead &&
			       AT(next - 1) > last) {
				next--;
			}
		}
		eq_glue_set_every(&g, want);
	}
#undef AT
	return (int)(MAX(worst, end - last) / 1000);
}

/* A gear changer is never silent, whatever Bluetooth's interval: neither the divisor
 * that leads back to the kept slot (18 slots are 5 x 30 ms) nor the standby one (30
 * slots are 250 ms, less 61 us) may meet a Bluetooth event slot after slot. The
 * rear, and the front, whose own beacon is thinned the same way. Beside the usual
 * intervals the kept slot stays where it is. */
ZTEST(eq_glue, test_no_bluetooth_interval_silences_the_beacon)
{
	for (int front = 0; front < 2; front++) {
		int worst = 0;
		uint32_t at = 0u;

		for (uint32_t iv = 7500u; iv <= 500000u; iv += iv < 60000u ? 1250u : 5000u) {
			for (uint32_t k = 0u; k < 8u; k++) {
				int moved, ms;

				start(RADIANT_ACT_PERIOD_STANDBY, 500);
				g.keeps_slot = front == 0;
				g.coordinator_elsewhere = front != 0;
				g.followed_lent = front != 0;
				now += k * 37;
				ms = refused_slots(iv, k * iv / 8u, 30000, &moved);
				/* the grid's place against the events moves on by over
				 * 2 ms each time: soon free again */
				zassert_true(moved == 0 || iv < 15000u ||
					     MIN(249939u % iv, iv - 249939u % iv) < 2000u,
					     "%u us: %d moves", iv, moved);
				/* a place is free for 16 s at least */
				zassert_true(moved <= 3 || 250000u % iv != 0u, "%u us: %d moves",
					     iv, moved);
				if (ms > worst) {
					worst = ms;
					at = iv;
				}
			}
		}
		TC_PRINT("%s: at most %d ms without a slot, at %u us\n",
			 front ? "front" : "rear", worst, at);
		zassert_true(worst < 8 * 250, "%s silent for %d ms beside an interval of %u us",
			     front ? "front" : "rear", worst, at);
	}
}

/* Both in standby: a kept slot beside the coordinator's moves away once, any
 * other stays. */
ZTEST(eq_glue, test_the_kept_slot_steps_aside_for_the_coordinators)
{
	for (int off = 0; off < 250; off += 5) {
		int64_t kept = followed_front();
		int64_t gap = MIN(off, 250 - off);
		int moved = 0;

		for (int i = 0; i < 6; i++) {
			int64_t heard = slot_ms(kept + i * EQ_GRID_EVERY) + off;
			uint8_t was = g.phase;

			while (slot_ms(rad.next) <= heard) {
				(void)radio_slot();
			}
			was = g.phase;
			now = heard;
			eq_glue_step_aside(&g, now);
			moved += g.phase != was ? 1 : 0;
		}
		zassert_equal(moved, gap < EQ_GLUE_ASIDE_MS ? 1 : 0, "at %d: %d", off,
			      moved);
		(void)radio_slot();
		zassert_equal((rad.at - kept) % EQ_GRID_EVERY,
			      moved != 0 ? EQ_GRID_EVERY - EQ_GLUE_ASIDE_SLOTS : 0,
			      "at %d: %d", off, (int)(rad.at - kept));
	}
}

/* ── One board, flashed as another kind (records left in place) ─────────── */

/* The layout stored records already have: a kind byte in what was padding. */
BUILD_ASSERT(offsetof(struct eq_nvm_params, kind) == 1u);
BUILD_ASSERT(offsetof(struct eq_nvm_params, set) == 4u);
BUILD_ASSERT(offsetof(struct eq_nvm_params, values) == 8u);
BUILD_ASSERT(sizeof(struct eq_nvm_params) == 8u + 8u * RADIANT_ACT_PARAM_VALUES);
BUILD_ASSERT(offsetof(struct eq_nvm_map, kind) == 1u);
BUILD_ASSERT(offsetof(struct eq_nvm_map, used) == 2u);
BUILD_ASSERT(offsetof(struct eq_nvm_map, entries) == 4u);
BUILD_ASSERT(sizeof(struct eq_nvm_map) == 4u + 5u * RADIANT_ACT_MAP_ENTRIES);
BUILD_ASSERT(sizeof(struct eq_nvm_lock) == 2u);

static struct {
	struct radiant_act_core core;
	struct radiant_act_fan fan;
	struct radiant_act_aero aero;
	struct radiant_act_config cfg;
} fk, ak; /* the board as the fan, and as the aero element */

/* The bench fan: "safe position after 30 s". */
static void boot_fan(void)
{
	struct radiant_act_fan_config fc;

	memset(&fk, 0, sizeof(fk));
	radiant_act_fan_config_defaults(&fc);
	radiant_act_config_defaults(&fk.cfg, RADIANT_ACT_KIND_FAN);
	radiant_act_fan_configure(&fc, &fk.cfg);
	fk.cfg.comm_loss = RADIANT_ACT_COMM_SAFE_AFTER_T;
	fk.cfg.comm_loss_t_s = 30;
	radiant_act_fan_init(&fk.fan, &fc);
	zassert_ok(radiant_act_core_init(&fk.core, &fk.cfg, &radiant_act_fan_ops,
					 &fk.fan, &IO, 1000));
}

/* The bench panel: communication loss *hold*, its fallback 0 %. */
static void boot_aero(void)
{
	struct radiant_act_aero_config ac;

	memset(&ak, 0, sizeof(ak));
	radiant_act_aero_config_defaults(&ac);
	ac.npositions = 0;
	ac.fallback_position = 0;
	radiant_act_config_defaults(&ak.cfg, RADIANT_ACT_KIND_AERO);
	radiant_act_aero_configure(&ac, &ak.cfg);
	radiant_act_aero_init(&ak.aero, &ac);
	zassert_ok(radiant_act_core_init(&ak.core, &ak.cfg, &radiant_act_aero_ops,
					 &ak.aero, &IO, 1000));
}

/* The element deployed at 1 s, and its remote not heard until 40 s: its position. */
static uint8_t aero_after_silence(void)
{
	struct radiant_act_aero_page1 p;
	int s = radiant_act_pair_radiant(&ak.core, 1000, K_SLOT, RADIANT_ACT_ROUTE_APP,
					 RADIANT_ACT_ROLE_RIDER, false);

	zassert_true(s >= 0);
	ak.core.slots[s].heard = true;
	zassert_not_null(radiant_act_aero_local_move(&ak.core, 1000, 100));
	for (int64_t t = 1100; t <= 40000; t += 100) {
		radiant_act_advance(&ak.core, t);
	}
	radiant_act_aero_page1_now(&ak.core, &p);
	return p.position;
}

static int64_t param_of(const struct radiant_act_core *c, uint8_t pid)
{
	int64_t v = -1;

	zassert_true(radiant_act_param(c, pid, &v), "parameter %u", pid);
	return v;
}

/* Bench B3, 2026-12-21: a Feather was a fan that stops after 30 s, stored
 * its parameters, and was flashed as an aero panel whose default is *hold*:
 * the panel stowed itself 30 s after each command. */
ZTEST(eq_glue, test_fan_params_not_taken_by_aero)
{
	struct eq_nvm_params params;
	int rc;

	boot_fan();
	eq_nvm_params_pack(&fk.core, &params);
	boot_aero();
	rc = eq_nvm_params_apply(&ak.core, &params);
	zassert_equal(aero_after_silence(), 100, "the fan's rule stowed the panel");
	zassert_false(ak.core.at_fallback);
	zassert_equal(param_of(&ak.core, RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR),
		      RADIANT_ACT_COMM_HOLD);
	zassert_equal(param_of(&ak.core, RADIANT_ACT_P_OVERRIDE_TIMEOUT), 0,
		      "not the fan's 10 minutes");
	/* place 10 of the table: the fan's step size, the element's dwell */
	zassert_not_equal(param_of(&ak.core, RADIANT_ACT_AERO_P_MIN_DWELL),
			  RADIANT_ACT_FAN_STEP_SIZE_DEFAULT);
	zassert_equal(rc, -ESTALE);
}

/* The same rule chosen on the panel itself is the panel's: it comes back. */
ZTEST(eq_glue, test_params_restored_to_the_same_kind)
{
	struct eq_nvm_params params;

	boot_aero();
	zassert_equal(aero_after_silence(), 100, "the default holds");
	ak.core.params[RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR - 1u] =
		RADIANT_ACT_COMM_SAFE_AFTER_T;
	eq_nvm_params_pack(&ak.core, &params);
	boot_aero();
	zassert_ok(eq_nvm_params_apply(&ak.core, &params));
	zassert_equal(aero_after_silence(), 0, "stowed by its own rule");
	zassert_true(ak.core.at_fallback);
}

ZTEST(eq_glue, test_input_map_is_the_kinds)
{
	struct eq_nvm_map map;

	boot_fan();
	fk.core.map_used = 1u;
	memcpy(fk.core.input_map[0], (const uint8_t[5]){ 0x00, 1, 0xFF, 2, 60 }, 5);
	eq_nvm_map_pack(&fk.core, &map);
	boot_aero();
	zassert_equal(eq_nvm_map_apply(&ak.core, &map), -ESTALE);
	zassert_equal(ak.core.map_used, 0);
	zassert_equal(ak.core.input_map[0][0], 0xFF, "the entry stays empty");
	boot_fan();
	zassert_ok(eq_nvm_map_apply(&fk.core, &map));
	zassert_equal(fk.core.map_used, 1);
	zassert_equal(fk.core.input_map[0][4], 60);
}

/* 12.12: a locked component comes back locked, whatever its kind's number;
 * another kind is not held by it, and finds it again when it returns. */
ZTEST(eq_glue, test_lock_is_the_kinds)
{
	struct eq_nvm_lock lock;

	boot_aero();
	for (unsigned int kind = 1; kind <= 0xFFu; kind++) {
		ak.core.cfg.kind = (uint8_t)kind;
		ak.core.locked = true;
		eq_nvm_lock_pack(&ak.core, &lock);
		zassert_not_equal(lock.locked, 0, "older firmware reads it locked");
		ak.core.locked = false;
		zassert_ok(eq_nvm_lock_apply(&ak.core, &lock), "kind %u", kind);
		zassert_true(ak.core.locked, "kind %u came back unlocked", kind);
		ak.core.locked = false;
		eq_nvm_lock_pack(&ak.core, &lock);
		zassert_equal(lock.locked, 0);
		ak.core.locked = true;
		zassert_ok(eq_nvm_lock_apply(&ak.core, &lock));
		zassert_false(ak.core.locked, "kind %u", kind);
	}

	boot_aero();
	ak.core.locked = true;
	eq_nvm_lock_pack(&ak.core, &lock);
	boot_fan();
	zassert_equal(eq_nvm_lock_apply(&fk.core, &lock), -ESTALE);
	zassert_false(fk.core.locked, "a fan has no UNLOCK");
	boot_aero();
	zassert_ok(eq_nvm_lock_apply(&ak.core, &lock));
	zassert_true(ak.core.locked);
}

/* Records from before the kind was stored (its byte 0): the maker's
 * defaults and an empty map, but a lock holds where there is one. */
ZTEST(eq_glue, test_records_without_a_kind)
{
	struct eq_nvm_params params;
	struct eq_nvm_map map;
	struct eq_nvm_lock lock = { .version = EQ_NVM_VERSION, .locked = 1 };

	boot_fan();
	eq_nvm_params_pack(&fk.core, &params);
	params.kind = 0;
	fk.core.map_used = 1u;
	eq_nvm_map_pack(&fk.core, &map);
	map.kind = 0;

	boot_aero();
	zassert_equal(eq_nvm_params_apply(&ak.core, &params), -ESTALE);
	zassert_equal(eq_nvm_map_apply(&ak.core, &map), -ESTALE);
	zassert_equal(ak.core.map_used, 0);
	zassert_equal(aero_after_silence(), 100);

	boot_aero();
	zassert_ok(eq_nvm_lock_apply(&ak.core, &lock));
	zassert_true(ak.core.locked, "never unlocked by a firmware update");
	lock.locked = 0;
	zassert_ok(eq_nvm_lock_apply(&ak.core, &lock));
	zassert_false(ak.core.locked);
}

/* Owner ruling 84 (2026-12-22): a lock record from before the kind was stored
 * locks only a component that has a lock. A fan has none: it would start
 * locked with no UNLOCK to end it. */
ZTEST(eq_glue, test_old_lock_ignored_without_a_lock)
{
	struct eq_nvm_lock lock = { .version = EQ_NVM_VERSION, .locked = 1 };

	boot_fan();
	zassert_false(radiant_act_takes(&fk.core, RADIANT_ACT_OP_UNLOCK));
	zassert_equal(eq_nvm_lock_apply(&fk.core, &lock), -ESTALE);
	zassert_false(fk.core.locked, "locked with no way to unlock it");
	/* nor one that names this kind (a build of it that had a lock) */
	lock.locked = RADIANT_ACT_KIND_FAN + 1u;
	zassert_equal(eq_nvm_lock_apply(&fk.core, &lock), -ESTALE);
	zassert_false(fk.core.locked);
	/* unlocked is no lock: taken */
	lock.locked = 0;
	zassert_ok(eq_nvm_lock_apply(&fk.core, &lock));
	zassert_false(fk.core.locked);

	lock.locked = 1;
	boot_aero();
	zassert_true(radiant_act_takes(&ak.core, RADIANT_ACT_OP_UNLOCK));
	zassert_ok(eq_nvm_lock_apply(&ak.core, &lock));
	zassert_true(ak.core.locked);
}

/* Who is paired is not the kind's: slots and the X_AUTH root carry over. */
ZTEST(eq_glue, test_bonds_survive_a_change_of_kind)
{
	struct radiant_act_config cfg;
	struct eq_nvm_xauth x;
	struct eq_nvm_slot rec;
	int s;

	boot_fan();
	s = radiant_act_pair_radiant(&fk.core, 1000, K_SLOT, RADIANT_ACT_ROUTE_APP,
				     RADIANT_ACT_ROLE_RIDER, false);
	zassert_true(s >= 0, "%d", s);
	eq_nvm_slot_pack(&fk.core.slots[s], &rec);
	fk.core.s28.has_root = true;
	memset(fk.core.s28.k_bcast, 0x5A, 16);
	fk.core.s28.generation = 6;
	fk.core.s28.epoch = 2;
	eq_nvm_xauth_pack(&fk.core, &x);

	boot_aero();
	zassert_ok(eq_nvm_slot_apply(&ak.core, (uint8_t)s, &rec));
	zassert_equal(radiant_act_used_slots(&ak.core), 1);
	zassert_mem_equal(ak.core.slots[s].k_slot, K_SLOT, 16);
	zassert_true(ak.core.slots[s].has_key);
	zassert_equal(ak.core.slots[s].role, RADIANT_ACT_ROLE_RIDER);

	cfg = ak.cfg;
	zassert_ok(eq_nvm_xauth_config(&cfg, &x));
	zassert_true(cfg.has_root);
	zassert_equal(cfg.generation, 6);
	zassert_equal(cfg.epoch, 2, "the epoch never goes back");
}

/* A broadcast that no slot has taken is written to the radio again, every
 * EQ_GLUE_LATE_MS, unchanged; not after a slot, not while a burst has the
 * channel, and never at the standby rate, where slots are far apart. */
ZTEST(eq_glue, test_a_late_slot_writes_the_same_page_again)
{
	const uint8_t a[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	const uint8_t b[8] = { 9, 2, 3, 4, 5, 6, 7, 8 };
	uint8_t out[8] = { 0 };
	uint32_t slots;

	(void)followed_front();
	eq_glue_set_every(&g, 1u);
	slots = g.n.slots;
	zassert_false(eq_glue_late(&g, now + 1000, out), "nothing written yet");
	eq_glue_loaded(&g, now, a);
	zassert_false(eq_glue_late(&g, now + EQ_GLUE_LATE_MS - 1, out));
	zassert_true(eq_glue_late(&g, now + EQ_GLUE_LATE_MS, out));
	zassert_mem_equal(out, a, 8);
	zassert_false(eq_glue_late(&g, now + EQ_GLUE_LATE_MS + 1, out), "once a wait");
	zassert_true(eq_glue_late(&g, now + 2 * EQ_GLUE_LATE_MS, out));
	eq_glue_loaded(&g, now + 25, b);
	zassert_false(eq_glue_late(&g, now + 30, out), "a slot went by");
	zassert_true(eq_glue_late(&g, now + 35, out));
	zassert_mem_equal(out, b, 8, "the newest");
	eq_glue_loaded(&g, now + 40, NULL);
	zassert_false(eq_glue_late(&g, now + 1000, out), "a burst has the channel");
	eq_glue_loaded(&g, now + 50, a);
	eq_glue_set_every(&g, EQ_GRID_EVERY);
	zassert_false(eq_glue_late(&g, now + 1000, out), "standby");
	zassert_equal(g.n.slots, slots, "the core's pages do not move on");
}

/* A command of another controller keeps every own slot for EQ_GLUE_OWN_MS. An old
 * coordinator slot that removes itself meanwhile, and the answer to that, take
 * nothing from it. */
ZTEST(eq_glue, test_a_removal_leaves_another_controller_its_time)
{
	uint8_t remove[2] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, 0u };
	struct radiant_act_tx tx = { .npackets = 2u };
	struct radiant_act_ctl old;
	uint8_t key[16];
	int64_t t0;
	int slot;

	(void)followed_front();
	old = ctl;
	memset(key, 0x6D, sizeof(key));
	(void)radiant_act_pair_radiant(&g.core, now, key, RADIANT_ACT_ROUTE_APP,
				       RADIANT_ACT_ROLE_COORDINATOR, false);
	memset(key, 0x6E, sizeof(key));
	slot = radiant_act_pair_radiant(&g.core, now, key, RADIANT_ACT_ROUTE_APP,
					RADIANT_ACT_ROLE_CONFIG_APP, false);
	zassert_true(slot >= 0);
	radiant_act_ctl_init(&ctl, key, (uint8_t)slot, g.core.device_type, DEVNUM, 0, NULL);
	zassert_ok(radiant_act_ctl_set_session(&ctl, g.core.session_id));
	(void)command(RC, sizeof(RC));
	t0 = now;
	radio_rate();
	while (now - t0 < 200) {
		(void)radio_slot();
	}
	ctl = old;
	remove[1] = ctl.slot;
	(void)command(remove, sizeof(remove));
	zassert_is_null(radiant_act_slot_of(&g.core, ctl.slot));
	tx.tagged_to = ctl.slot;
	eq_glue_tagged_done(&g, now, &tx);
	radio_rate();
	every_slot_for(EQ_GLUE_OWN_MS - (now - t0));

	/* one that has just paired and sent nothing yet */
	(void)followed_front();
	memset(key, 0x6D, sizeof(key));
	(void)radiant_act_pair_radiant(&g.core, now, key, RADIANT_ACT_ROUTE_APP,
				       RADIANT_ACT_ROLE_COORDINATOR, false);
	(void)app_joins();
	remove[1] = ctl.slot;
	(void)command(remove, sizeof(remove));
	tx.tagged_to = ctl.slot;
	eq_glue_tagged_done(&g, now, &tx);
	for (int i = 0; i < 120; i++) {
		int64_t was = rad.at;

		zassert_equal(radio_slot(), was + 1, "it joins");
	}
}

/* ── The strength acceptance run (src/eq_strength_accept.c) ─────────────── */

static void head_page(uint8_t page[8], uint16_t id, bool stored)
{
	const uint8_t p[8] = { 2u, (uint8_t)id, (uint8_t)(id >> 8), 0u, 0u,
			       stored ? 0x70u : 0x30u, 0xF4u, 1u };

	memcpy(page, p, sizeof(p));
}

ZTEST(strength_accept, test_600_attempts_at_120_a_minute)
{
	static struct eq_sacc a;
	int64_t now = 1000;
	uint32_t sets = 0;

	eq_sacc_start(&a, 7u, now);
	/* a tick every 130 ms: late, never slower */
	while (a.made < EQ_SACC_TOTAL) {
		if (eq_sacc_due(&a, now)) {
			int ends = eq_sacc_made(&a, 7 + a.made, now);

			zassert_true(ends >= 0);
			sets += (uint32_t)ends;
		}
		now += 130;
	}
	zassert_equal(sets, 60u);
	zassert_within(a.last_ms - a.first_ms, 599 * EQ_SACC_PERIOD_MS, 130);
	zassert_false(eq_sacc_due(&a, now + 10000));
	zassert_false(eq_sacc_over(&a, a.last_ms + EQ_SACC_DRAIN_MS - 1));
	zassert_true(eq_sacc_over(&a, a.last_ms + EQ_SACC_DRAIN_MS));
}

ZTEST(strength_accept, test_a_stall_is_counted_and_not_caught_up)
{
	static struct eq_sacc a;
	int64_t now = 1000, last = 0, shortest = INT64_MAX;

	eq_sacc_start(&a, 0u, now);
	while (a.made < 40u) {
		if (eq_sacc_due(&a, now)) {
			(void)eq_sacc_made(&a, a.made, now);
			if (a.made > 1u && now - last < shortest) {
				shortest = now - last;
			}
			last = now;
			if (a.made == 10u) {
				now += 5000;    /* the tick stalls */
				continue;
			}
		}
		now += 20;
	}
	zassert_true(shortest >= EQ_SACC_PERIOD_MS - EQ_SACC_LATE_MS,
		     "a burst: two attempts %lld ms apart", (long long)shortest);
	zassert_equal(a.late, 1u);
	zassert_equal(a.max_gap_ms, 5000u);
}

ZTEST(strength_accept, test_only_this_runs_live_head_pages_count)
{
	static struct eq_sacc a;
	uint8_t page[8];

	eq_sacc_start(&a, 100u, 0);
	head_page(page, 100u, false);
	zassert_equal(eq_sacc_sent(&a, page), 100);
	zassert_equal(eq_sacc_sent(&a, page), 100);        /* the second copy */
	head_page(page, 101u, true);                       /* a history reply */
	zassert_equal(eq_sacc_sent(&a, page), -1);
	head_page(page, 99u, false);                       /* before the run */
	zassert_equal(eq_sacc_sent(&a, page), -1);
	head_page(page, 700u, false);                      /* after it */
	zassert_equal(eq_sacc_sent(&a, page), -1);
	page[0] = 3u;
	zassert_equal(eq_sacc_sent(&a, page), -1);
	zassert_equal(a.sends, 2u);
	zassert_equal(a.unique, 1u);
	zassert_true(eq_sacc_seen(&a, 0u));
	zassert_false(eq_sacc_seen(&a, 1u));

	a.run = false;
	head_page(page, 102u, false);
	zassert_equal(eq_sacc_sent(&a, page), -1);
}

ZTEST(strength_accept, test_a_foreign_attempt_is_refused)
{
	static struct eq_sacc a;

	eq_sacc_start(&a, 3u, 0);
	zassert_equal(eq_sacc_made(&a, 3, 0), 0);
	zassert_equal(eq_sacc_made(&a, 5, 500), -1);
}

ZTEST_SUITE(strength_accept, NULL, NULL, NULL, NULL, NULL);
