/* SPDX-License-Identifier: Apache-2.0 */
/*
 * trainer_main.c - an ANT+ smart trainer (FE-C, equipment type 25) with no
 * operating system, for any chip with a RadiANT port (port/README.md). One
 * main loop.
 *
 * What the trainer decides is apps/smart_trainer's: the equipment state, the
 * commands, the session and the page 71 answers are that application's own
 * files, compiled here as they are. This file is what its main.c,
 * trainer_source.c and trainer_sim.c do with threads.
 *
 * The brake and the rider are simulated, by apps/trainer's physics model; the
 * console sets the rider. A real trainer supplies its own trainer_source_ops
 * and calls report() with what it measures, never with the target
 * (trainer_source.h).
 *
 * TRAINER_BLE: the same trainer over Bluetooth too (trainer_ble.c). One state;
 * the arbiter decides which side's commands count. With TRAINER_ANT 0 it is over
 * Bluetooth only, for a chip that runs one radio or the other: no RadiANT call is
 * made.
 */

#ifndef TRAINER_ANT
#define TRAINER_ANT 1
#endif

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_profile_fec_inbox.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_radio_simple.h>

#include "app_board.h"
#include "trainer_cmd.h"
#include "trainer_equip.h"
#include "trainer_inbox.h"
#include "trainer_logic.h"
#include "trainer_sim_model.h"
#if defined(TRAINER_BLE)
#include <radiant/radiant_ctrl_arbiter.h>

#include "trainer_ble.h"
#include "trainer_node.h"
#endif

#if !TRAINER_ANT && !defined(TRAINER_BLE)
#error "a trainer with no radio"
#endif

/* A build that gives no number: every unit has this one. */
#define TRAINER_DEFAULT_NUMBER 40278u
#ifndef TRAINER_DEVICE_NUMBER
#define TRAINER_DEVICE_NUMBER TRAINER_DEFAULT_NUMBER
#endif
/* Before the radio is started the console is read this long, so that `q` and
 * the RAM loader are reached even if starting the radio hangs: the watchdog
 * resets the chip and the wait comes again. 0: no wait. */
#ifndef TRAINER_CONSOLE_WAIT_MS
#define TRAINER_CONSOLE_WAIT_MS 0u
#endif
#ifndef TRAINER_TRANS_TYPE
#define TRAINER_TRANS_TYPE 5u
#endif
#ifndef TRAINER_MIN_POWER_W
#define TRAINER_MIN_POWER_W 0u
#endif
#ifndef TRAINER_MAX_POWER_W
#define TRAINER_MAX_POWER_W 2000u
#endif
/* radiant_ant_channel_radio_tx_power_set()'s level: 3 is 0 dBm. */
#ifndef TRAINER_TX_POWER_LEVEL
#define TRAINER_TX_POWER_LEVEL 3u
#endif
/* The model's tick waits until the radio is this long free, or a command would
 * be acknowledged late. A chip without an FPU builds the model in integers
 * (TRAINER_MODEL_INTEGER, trainer_model.h): in software floating point one tick
 * is 30 ms at 100 MHz. */
#ifndef TRAINER_MODEL_US
#define TRAINER_MODEL_US 1000u
#endif

/* An ANT+ controller that has said nothing for this long has gone. */
#ifndef TRAINER_CTRL_ANT_TIMEOUT_MS
#define TRAINER_CTRL_ANT_TIMEOUT_MS 30000u
#endif

#define TICK_MS 250u

#if TRAINER_ANT
#define FEC_CHANNEL 0u
#define FEC_NETWORK 0u
#define FEC_RF_FREQ 57u

/* The ANT+ network key, as published by thisisant.com for ANT+ products. */
static const uint8_t ant_plus_key[8] = {0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45};

static struct radiant_profile_fec_tx fec;
static struct radiant_profile_fec_inbox commands;
#endif
static struct trainer_equip equip;
static struct trainer_inbox reports;
static struct trainer_sim_model sim;
static radiant_time_t tick_due;

static struct {
	uint32_t tx, rx_acked, rx_other, dropped, collisions, skipped;
	uint32_t poll_max_us;  /* the longest radiant_ant_poll() */
	uint32_t loop_max_us;  /* the longest time between two of them */
	uint32_t model_max_us; /* the longest tick of the model */
} counts;

/* ── The brake: simulated ─────────────────────────────────────────────── */

static int sim_target_power(uint16_t watts)
{
	return trainer_sim_model_set_target_power(&sim, watts);
}

static int sim_resistance(uint16_t permille)
{
	return trainer_sim_model_set_resistance(&sim, permille);
}

static int sim_road(const struct trainer_sim_params *p)
{
	return trainer_sim_model_set_sim(&sim, p);
}

static int sim_user(const struct trainer_user *u)
{
	return trainer_sim_model_set_user(&sim, u);
}

static int sim_workout(enum trainer_workout w)
{
	/* The brake moves only if its event was taken (trainer_sim.c). */
	struct trainer_sim_model next = sim;
	enum trainer_source_event evt;
	int rc = trainer_sim_model_workout(&next, w, &evt);

	if (rc == 0) {
		rc = trainer_inbox_event(&reports, evt);
	}
	if (rc == 0) {
		sim = next;
	}
	return rc;
}

static const struct trainer_source_ops brake = {
	.name = "simulated",
	.set_target_power = sim_target_power,
	.set_resistance = sim_resistance,
	.set_sim = sim_road,
	.set_user = sim_user,
	.workout = sim_workout,
	.max_resistance_n = TRAINER_MAX_RESISTANCE_N,
};

/* ── The equipment ────────────────────────────────────────────────────── */

#if TRAINER_ANT
static void publish(void)
{
	struct radiant_profile_fec_general g;
	struct radiant_profile_fec_settings s;
	struct radiant_profile_fec_trainer t;
	struct radiant_profile_fec_cmd_wind_resistance w;
	struct radiant_profile_fec_cmd_track_resistance tr;
	struct radiant_profile_fec_cmd_user_config u;

	trainer_equip_pages(&equip, &g, &s, &t);
	trainer_equip_echo(&equip, &w, &tr, &u);
	radiant_profile_fec_tx_set_general(&fec, &g);
	radiant_profile_fec_tx_set_settings(&fec, &s);
	radiant_profile_fec_tx_set_trainer(&fec, &t);
	radiant_profile_fec_tx_set_wind(&fec, &w);
	radiant_profile_fec_tx_set_track(&fec, &tr);
	radiant_profile_fec_tx_set_user(&fec, &u);
}
#else
static void publish(void)
{
}
#endif

#if defined(TRAINER_BLE)
/* trainer_node.h, for trainer_ble.c. */
struct trainer_equip *trainer_node_equip(void)
{
	return &equip;
}

uint32_t trainer_node_epoch(void)
{
	return equip.epoch;
}

void trainer_node_ftms_reset_done(void)
{
	trainer_logic_ftms_reset_done();
	publish();
}

static void on_session(enum trainer_run prev, enum trainer_run next, bool notify, void *ctx)
{
	(void)ctx;
	if (notify && prev != next) {
		trainer_ble_session_changed(prev, next);
	}
}

static void on_status(const uint8_t *msg, size_t len, void *ctx)
{
	(void)ctx;
	trainer_ble_notify_status(msg, len);
}
#endif

/* One command, and what the brake reported. True if there was something. */
static bool work(uint32_t ms)
{
	struct trainer_report r;
	enum trainer_source_event e;
	enum trainer_inbox_item item = trainer_inbox_pop(&reports, &r, &e);

	if (item == TRAINER_INBOX_EVENT) {
		(void)trainer_logic_event(e);
	} else if (item == TRAINER_INBOX_REPORT) {
		trainer_logic_report(&r);
	} else {
#if TRAINER_ANT
		struct radiant_profile_fec_inbox_entry in;

		if (radiant_profile_fec_inbox_pop(&commands, &in) !=
		    RADIANT_PROFILE_FEC_INBOX_PAGE) {
			return false;
		}
		trainer_logic_fec_page(in.body, in.epoch, in.sequence, ms);
#else
		(void)ms;
		return false;
#endif
	}
	return true;
}

static void __attribute__((noinline)) equipment(radiant_time_t now)
{
	uint32_t ms = (uint32_t)(now / 1000u);
	bool changed = work(ms);

#if defined(TRAINER_BLE)
	radiant_ctrl_tick(ms);
#endif

	if (now >= tick_due) {
		if (TRAINER_MODEL_US == 0u || rs_quiet_us() >= TRAINER_MODEL_US) {
			radiant_time_t t = radiant_radio_now();
			struct trainer_report r;

			trainer_sim_model_tick(&sim, TICK_MS, &r);
			trainer_inbox_report(&reports, &r);
			t = radiant_radio_now() - t;
			if (t > counts.model_max_us) {
				counts.model_max_us = (uint32_t)t;
			}
			trainer_equip_tick(&equip, TICK_MS);
			tick_due += TICK_MS * 1000u;
			changed = true;
		} else if (now >= tick_due + TICK_MS * 1000u) {
			/* The radio left no room for a whole tick. */
			trainer_equip_tick(&equip, TICK_MS);
			tick_due += TICK_MS * 1000u;
			counts.skipped++;
			changed = true;
		}
	}
	if (changed) {
		publish();
	}
}

/* ── The radio ────────────────────────────────────────────────────────── */

#if TRAINER_ANT
static void next_page(void)
{
	uint8_t body[8];

	if (radiant_profile_fec_tx_next(&fec, body) != RADIANT_PROFILE_SLOT_IDLE) {
		(void)radiant_ant_broadcast_message_tx(FEC_CHANNEL, sizeof(body), body);
	}
}

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID && msg->len >= 9u) {
		counts.rx_acked++;
		if (radiant_profile_fec_inbox_push(&commands, &msg->data[1], equip.epoch) ==
		    -ENOMEM) {
			counts.dropped++;
		}
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE && msg->data[0] == FEC_CHANNEL) {
		if (msg->data[2] == RADIANT_WIRE_EVENT_TX) {
			counts.tx++;
			next_page();
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_COLLISION) {
			counts.collisions++;
		}
		return;
	}
	counts.rx_other++;
}

static bool radio_open(void)
{
	return radiant_ant_init() == RADIANT_WIRE_RESPONSE_NO_ERROR &&
	       radiant_ant_network_address_set(FEC_NETWORK, ant_plus_key) == 0u &&
	       radiant_ant_channel_assign(FEC_CHANNEL, RADIANT_WIRE_CHANNEL_TYPE_MASTER,
					  FEC_NETWORK, 0u) == 0u &&
	       radiant_ant_channel_id_set(FEC_CHANNEL, TRAINER_DEVICE_NUMBER,
					  RADIANT_PROFILE_FEC_DEVICE_TYPE,
					  TRAINER_TRANS_TYPE) == 0u &&
	       radiant_ant_channel_period_set(FEC_CHANNEL, RADIANT_PROFILE_FEC_PERIOD) == 0u &&
	       radiant_ant_channel_radio_freq_set(FEC_CHANNEL, FEC_RF_FREQ) == 0u &&
	       radiant_ant_channel_radio_tx_power_set(FEC_CHANNEL, TRAINER_TX_POWER_LEVEL, 0u) ==
		       0u &&
	       radiant_ant_channel_open(FEC_CHANNEL) == 0u;
}

static void radio_poll(void)
{
	(void)radiant_ant_poll();
}
#else
/* trainer_ble_start() opened it, and trainer_ble_tick() polls it. */
static bool radio_open(void)
{
	return true;
}

static void next_page(void)
{
}

static void radio_poll(void)
{
}
#endif

/* ── The console ──────────────────────────────────────────────────────── */

static void status(void)
{
	static const char *const mode[] = {"free", "resistance", "power", "road"};
	static const char *const run[] = {"idle", "running", "paused", "stopped"};

	app_board_printf("trainer #%u%s: %s, mode %s, power %u W cadence %u speed %u mm/s, target "
			 "%u W, resistance %u/1000, grade %d/10000, epoch %u\r\n",
			 TRAINER_DEVICE_NUMBER,
			 TRAINER_DEVICE_NUMBER == TRAINER_DEFAULT_NUMBER
				 ? " (the default number: give each unit its own)"
				 : "",
			 run[equip.run], mode[equip.mode],
			 equip.rep.power_w, equip.rep.cadence_rpm,
			 (unsigned int)equip.rep.speed_mm_s, equip.target_power_w,
			 equip.resistance_permille, (int)equip.sim.grade_centi_pct,
			 (unsigned int)equip.epoch);
	app_board_printf("tx %u commands %u dropped %u other %u collisions %u skipped %u, poll %u "
			 "us loop %u us model %u us\r\n",
			 (unsigned int)counts.tx, (unsigned int)counts.rx_acked,
			 (unsigned int)counts.dropped, (unsigned int)counts.rx_other,
			 (unsigned int)counts.collisions, (unsigned int)counts.skipped,
			 (unsigned int)counts.poll_max_us, (unsigned int)counts.loop_max_us,
			 (unsigned int)counts.model_max_us);
	app_console_radio();
}

static void __attribute__((noinline)) console(void)
{
	const char *line = app_console_line();

	if (line == NULL) {
		return;
	}
	switch (line[0]) {
	case 's':
		status();
		break;
	case 'z': /* the maxima again */
		counts.poll_max_us = 0u;
		counts.loop_max_us = 0u;
		counts.model_max_us = 0u;
		break;
	case 'w':
		trainer_sim_model_set_rider(&sim, (uint16_t)app_console_number(&line[1]),
					    sim.rider_cadence_rpm);
		break;
	case 'c':
		trainer_sim_model_set_rider(&sim, sim.model.rider_power_w,
					    (uint8_t)app_console_number(&line[1]));
		break;
	case 'v':
		trainer_model_vary(&sim.model, app_console_number(&line[1]));
		break;
	case 'x':
		(void)trainer_inbox_event(&reports, TRAINER_EVT_CONSOLE_STOP);
		break;
	case 'r':
		(void)trainer_inbox_event(&reports, TRAINER_EVT_CONSOLE_RESET);
		break;
	default:
		app_board_printf("s status, z clear the maxima, w <rider's W>, c <cadence, 0 "
				 "stops>, v <seed, 0 steady>, x stop, r reset\r\n");
		break;
	}
}

/* Not in main(), whose frame lies under every other: its locals are large, and
 * needed once. */
static bool __attribute__((noinline)) trainer_init(void)
{
	const struct trainer_cmd_cfg cmd = {
		.equip = &equip,
		.src = &brake,
		.allow_erg = true,
		.allow_resistance = true,
		.allow_sim = true,
		.min_power_w = TRAINER_MIN_POWER_W,
		.max_power_w = TRAINER_MAX_POWER_W,
#if defined(TRAINER_BLE)
		.ctrl_owner = radiant_ctrl_owner,
		.ctrl_claim = radiant_ctrl_claim,
		.ctrl_gated = radiant_ctrl_fec_page_is_gated,
#endif
	};
	const struct trainer_logic_cfg logic = {
		.equip = &equip,
#if TRAINER_ANT
		.fec = &fec,
#endif
#if defined(TRAINER_BLE)
		.session_changed = on_session,
		.ftms_status = on_status,
#endif
	};
#if TRAINER_ANT
	struct radiant_profile_fec_tx_cfg cfg;
#endif

	trainer_sim_model_init(&sim);
	trainer_inbox_init(&reports);
	trainer_equip_init(&equip, brake.max_resistance_n);
	trainer_cmd_bind(&cmd);
	trainer_logic_init(&logic);
#if defined(TRAINER_BLE)
	radiant_ctrl_init(TRAINER_CTRL_ANT_TIMEOUT_MS, trainer_cmd_ctrl_gates());
#endif
#if TRAINER_ANT
	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 255u; /* development */
	cfg.id.model_number = 2u;
	cfg.id.sw_revision_main = 1u;
	cfg.id.sw_revision_supplemental = 0xFFu;
	cfg.id.serial_number = TRAINER_DEVICE_NUMBER;
	cfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TRAINER;
	cfg.caps.capabilities = trainer_cmd_fec_capabilities();
	cfg.caps.max_resistance_n = equip.max_resistance_n;
	cfg.caps.max_resistance_valid = equip.max_resistance_n != 0u;
	radiant_profile_fec_inbox_init(&commands, cfg.caps.capabilities, true);
	if (radiant_profile_fec_tx_init(&fec, &cfg) != 0) {
		return false;
	}
#endif
	publish();
#if defined(TRAINER_BLE)
	{
		struct radiant_ble_ftms_caps caps;

		trainer_cmd_ftms_caps(&caps);
		if (trainer_ble_start(TRAINER_DEVICE_NUMBER, TRAINER_DEVICE_NUMBER, &caps) != 0) {
			return false;
		}
	}
#endif
	return true;
}

int main(void)
{
	radiant_time_t last;

	app_board_init();
	if (TRAINER_CONSOLE_WAIT_MS != 0u) {
		/* R, C and q are the board's; L and J are taken after q. */
		radiant_time_t end = radiant_radio_now() + TRAINER_CONSOLE_WAIT_MS * 1000u;

		app_board_printf("trainer: radio in %u ms, q stops first\r\n",
				 (unsigned int)TRAINER_CONSOLE_WAIT_MS);
		while (radiant_radio_now() < end) {
			(void)app_console_line();
			app_board_poll();
		}
	}
	if (!trainer_init() || !radio_open()) {
		app_board_printf("trainer: start refused\r\n");
		for (;;) {
			(void)app_console_line();
			app_board_poll();
		}
	}
	last = radiant_radio_now();
	tick_due = last;
	/* The first page; EVENT_TX asks for each one after it. */
	next_page();
	status();
	for (;;) {
		radiant_time_t t = radiant_radio_now();
		radiant_time_t after;

		if (t - last > counts.loop_max_us) {
			counts.loop_max_us = (uint32_t)(t - last);
		}
		last = t;
		radio_poll();
		after = radiant_radio_now();
		if (after - t > counts.poll_max_us) {
			counts.poll_max_us = (uint32_t)(after - t);
		}
		equipment(after);
#if defined(TRAINER_BLE)
		trainer_ble_tick();
#endif
		console();
		app_board_poll();
	}
}
