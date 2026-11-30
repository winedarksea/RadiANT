/* SPDX-License-Identifier: Apache-2.0 */
/*
 * trainer_logic (main.c's decisions, now kernel-free) against the real FE-C
 * master, and trainer_inbox's ordering rule.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_ftms.h>
#include <radiant/radiant_ctrl_arbiter.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_profile_fec_inbox.h>

#include "fake.h"
#include "trainer_cmd.h"
#include "trainer_equip.h"
#include "trainer_inbox.h"
#include "trainer_ble_svc.h"
#include "trainer_logic.h"

static struct trainer_equip equip;
static struct radiant_profile_fec_inbox fec_inbox;
static struct radiant_profile_fec_tx fec;

static int session_calls;
static int session_notified;
static enum trainer_run last_prev, last_next;
static int status_calls;
static uint8_t last_status[RADIANT_BLE_FTMS_STATUS_MAX];

static void on_session(enum trainer_run prev, enum trainer_run next, bool notify, void *ctx)
{
	ARG_UNUSED(ctx);
	session_calls++;
	if (notify && prev != next) {
		session_notified++;
	}
	last_prev = prev;
	last_next = next;
}

static void on_status(const uint8_t *msg, size_t len, void *ctx)
{
	ARG_UNUSED(ctx);
	status_calls++;
	memcpy(last_status, msg, MIN(len, sizeof(last_status)));
}

/* What main.c's publish() does each tick for the echo pages. */
static void publish(void)
{
	struct radiant_profile_fec_cmd_wind_resistance w;
	struct radiant_profile_fec_cmd_track_resistance tr;
	struct radiant_profile_fec_cmd_user_config u;

	trainer_equip_echo(&equip, &w, &tr, &u);
	radiant_profile_fec_tx_set_wind(&fec, &w);
	radiant_profile_fec_tx_set_track(&fec, &tr);
	radiant_profile_fec_tx_set_user(&fec, &u);
}

static void setup(const struct trainer_source_ops *src)
{
	struct trainer_cmd_cfg c;
	struct radiant_profile_fec_tx_cfg fc;
	struct trainer_logic_cfg lc;

	fake_reset();
	session_calls = session_notified = status_calls = 0;
	trainer_equip_init(&equip, (src != NULL) ? src->max_resistance_n : 0u);
	memset(&c, 0, sizeof(c));
	c.equip = &equip;
	c.src = src;
	c.allow_erg = c.allow_resistance = c.allow_sim = true;
	c.max_power_w = 2000u;
	c.ctrl_owner = radiant_ctrl_owner;
	c.ctrl_claim = radiant_ctrl_claim;
	c.ctrl_gated = radiant_ctrl_fec_page_is_gated;
	trainer_cmd_bind(&c);
	radiant_ctrl_init(30000u, trainer_cmd_ctrl_gates());

	memset(&fc, 0, sizeof(fc));
	fc.id.manufacturer_id = 255u;
	fc.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	fc.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	fc.equipment_type = RADIANT_PROFILE_FEC_TYPE_TRAINER;
	fc.caps.capabilities = trainer_cmd_fec_capabilities();
	radiant_profile_fec_inbox_init(&fec_inbox, fc.caps.capabilities, true);
	fc.caps.max_resistance_n = equip.max_resistance_n;
	fc.caps.max_resistance_valid = true;
	zassert_equal(radiant_profile_fec_tx_init(&fec, &fc), 0);

	memset(&lc, 0, sizeof(lc));
	lc.equip = &equip;
	lc.fec = &fec;
	lc.session_changed = on_session;
	lc.ftms_status = on_status;
	trainer_logic_init(&lc);
	publish();
}

static void page(uint8_t *b, uint8_t p)
{
	memset(b, 0xFF, 8);
	b[0] = p;
}

static void power_page(uint8_t *b)
{
	page(b, RADIANT_PROFILE_FEC_PAGE_TARGET_POWER);
	b[6] = 0x20u; /* 0x0320 x 0.25 W = 200 W */
	b[7] = 0x03u;
}

static void request(uint8_t *b, uint8_t p)
{
	page(b, RADIANT_PROFILE_FEC_PAGE_REQUEST);
	b[5] = 1u;
	b[6] = p;
	b[7] = RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE;
}

static void queue_page(const uint8_t *body)
{
	zassert_equal(radiant_profile_fec_inbox_push(&fec_inbox, body, equip.epoch), 0);
}

static bool apply_next_page(uint32_t now_ms)
{
	struct radiant_profile_fec_inbox_entry entry;

	if (radiant_profile_fec_inbox_pop(&fec_inbox, &entry) != RADIANT_PROFILE_FEC_INBOX_PAGE) {
		return false;
	}
	trainer_logic_fec_page(entry.body, entry.epoch, entry.sequence, now_ms);
	publish();
	return true;
}

static void receive_page(const uint8_t *body, uint32_t now_ms)
{
	queue_page(body);
	zassert_true(apply_next_page(now_ms));
}

static bool find_page(uint8_t want, uint8_t *got)
{
	for (int i = 0; i < 40; i++) {
		uint8_t b[8];

		(void)radiant_profile_fec_tx_next(&fec, b);
		if (b[0] == want) {
			memcpy(got, b, 8);
			return true;
		}
	}
	return false;
}

/* ── Page 70 -> 54/55/71 round trips ─────────────────────────────────────── */

ZTEST(trainer_logic, test_page_70_round_trips_report_the_trainer)
{
	uint8_t b[8];
	uint8_t got[8];

	setup(&fake_full);

	request(b, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES);
	receive_page(b, 0u);
	zassert_equal(fec.status.sequence, RADIANT_PROFILE_FEC_CMD_NO_SEQ,
		      "a request is not a command");
	zassert_true(find_page(RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, got));
	zassert_equal(got[7], 0x07u);
	zassert_equal(got[5] | (got[6] << 8), 2000);

	/* A page 49; then 71 on request reports 49, not the request. */
	power_page(b);
	receive_page(b, 0u);
	zassert_equal(fec.status.sequence, 0u, "255 -> 0 at the first command");
	zassert_equal(status_calls, 1, "FTMS subscribers hear the new target");
	zassert_equal(last_status[0], RADIANT_BLE_FTMS_STATUS_TARGET_POWER);
	zassert_true(find_page(RADIANT_PROFILE_FEC_PAGE_CMD_STATUS, got));
	request(b, RADIANT_PROFILE_FEC_PAGE_CMD_STATUS);
	receive_page(b, 0u);
	zassert_true(find_page(RADIANT_PROFILE_FEC_PAGE_CMD_STATUS, got));
	zassert_equal(got[1], RADIANT_PROFILE_FEC_PAGE_TARGET_POWER);
	zassert_equal(got[2], 0u);
	zassert_equal(got[3], RADIANT_PROFILE_FEC_CMD_STATUS_PASS);
	zassert_equal(got[6], 0x20u, "Table 8-49: target power LSB echoed");
	zassert_equal(got[7], 0x03u);

	/* 55 after an FE-C page 55: not a command (no sequence), echoed. */
	page(b, RADIANT_PROFILE_FEC_PAGE_USER_CONFIG);
	b[1] = 0x40u; /* 80.00 kg */
	b[2] = 0x1Fu;
	b[4] = 0x40u;
	b[5] = 0x0Bu; /* bike 9.00 kg */
	b[6] = 70u;
	b[7] = 0x00u;
	receive_page(b, 0u);
	zassert_equal(fec.status.sequence, 0u);
	request(b, RADIANT_PROFILE_FEC_PAGE_USER_CONFIG);
	receive_page(b, 0u);
	zassert_true(find_page(RADIANT_PROFILE_FEC_PAGE_USER_CONFIG, got));
	zassert_equal(got[1] | (got[2] << 8), 8000);
	zassert_equal(got[6], 70u);
	zassert_equal((got[4] >> 4) | (got[5] << 4), 180);
}

ZTEST(trainer_logic, test_capabilities_request_is_served_during_grade_stream)
{
	uint8_t cmd[8];
	uint8_t req[8];
	uint8_t body[8];
	unsigned int requests_served = 0u;
	unsigned int statuses = 0u;

	setup(&fake_full);
	page(cmd, RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE);
	request(req, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES);

	for (unsigned int slot = 0u; slot < 60u * 4u; slot++) {
		if (slot % 4u == 0u) {
			uint16_t grade = 20000u + slot / 4u;

			cmd[5] = (uint8_t)grade;
			cmd[6] = (uint8_t)(grade >> 8);
			receive_page(cmd, slot * 250u);
			zassert_equal(fec.status.sequence, slot / 4u);
		}
		if (slot == 4u) {
			/* Page 71 just had the previous eligible slot, at slot 3. */
			receive_page(req, slot * 250u);
			zassert_equal(fec.status.sequence, 1u);
		}
		zassert_not_equal(radiant_profile_fec_tx_next(&fec, body),
				  RADIANT_PROFILE_SLOT_IDLE);
		if (body[0] == RADIANT_PROFILE_FEC_PAGE_CAPABILITIES) {
			zassert_equal(slot, 8u);
			zassert_equal(body[5] | (body[6] << 8), 2000);
			zassert_equal(body[7], 0x07u);
			requests_served++;
		} else if (body[0] == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS) {
			zassert_equal(body[1], cmd[0]);
			zassert_equal(body[2], slot / 4u);
			zassert_equal(body[3], RADIANT_PROFILE_FEC_CMD_STATUS_PASS);
			zassert_mem_equal(&body[4], &cmd[4], 4u);
			statuses++;
		}
	}
	zassert_equal(requests_served, 1u);
	zassert_true(statuses > 1u);
}

/* ── FE-C inbox and command status ─────────────────────────────────────── */

static void assert_command_status(const uint8_t *cmd, uint8_t sequence, uint8_t status)
{
	uint8_t got[8];

	zassert_true(find_page(RADIANT_PROFILE_FEC_PAGE_CMD_STATUS, got));
	zassert_equal(got[1], cmd[0]);
	zassert_equal(got[2], sequence);
	zassert_equal(got[3], status);
	zassert_mem_equal(&got[4], &cmd[4], 4u);
}

ZTEST(trainer_logic, test_sequence_counts_supported_commands_only)
{
	uint8_t b[8];

	setup(&fake_erg_only);
	page(b, RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE);
	zassert_equal(radiant_profile_fec_inbox_push(&fec_inbox, b, equip.epoch), -ENOTSUP);
	page(b, 0xFEu);
	zassert_equal(radiant_profile_fec_inbox_push(&fec_inbox, b, equip.epoch), -ENOTSUP);
	zassert_false(apply_next_page(0u));
	zassert_equal(fec.status.sequence, RADIANT_PROFILE_FEC_CMD_NO_SEQ);
	power_page(b);
	receive_page(b, 0u);
	assert_command_status(b, 0u, RADIANT_PROFILE_FEC_CMD_STATUS_PASS);
	for (int i = 0; i < 254; i++) {
		queue_page(b);
	}
	zassert_true(apply_next_page(0u));
	assert_command_status(b, 254u, RADIANT_PROFILE_FEC_CMD_STATUS_PASS);
	receive_page(b, 0u);
	assert_command_status(b, 0u, RADIANT_PROFILE_FEC_CMD_STATUS_PASS);
}

ZTEST(trainer_logic, test_power_burst_applies_only_the_newest_target)
{
	uint8_t b[8];

	setup(&fake_erg_only);
	power_page(b);
	for (uint8_t i = 0u; i < 5u; i++) {
		b[6] = 0x20u + i * 4u;
		queue_page(b);
	}

	zassert_equal(fake.n_power, 0);
	zassert_true(apply_next_page(0u));
	zassert_false(apply_next_page(0u));
	zassert_equal(fake.n_power, 1);
	zassert_equal(fake.power_w, 204u);
	assert_command_status(b, 4u, RADIANT_PROFILE_FEC_CMD_STATUS_PASS);
}

ZTEST(trainer_logic, test_power_burst_wraps_and_echoes_failed_target)
{
	uint8_t b[8];

	setup(&fake_erg_only);
	power_page(b);
	for (int i = 0; i < 253; i++) {
		queue_page(b);
	}
	zassert_true(apply_next_page(0u));
	assert_command_status(b, 252u, RADIANT_PROFILE_FEC_CMD_STATUS_PASS);
	fake.rc = -EIO;
	for (uint8_t i = 0u; i < 5u; i++) {
		b[6] = 0x20u + i * 4u;
		queue_page(b);
	}
	zassert_true(apply_next_page(0u));
	zassert_false(apply_next_page(0u));
	zassert_equal(fake.n_power, 2);
	zassert_equal(fake.power_w, 204u);
	zassert_equal(equip.target_power_w, 200u);
	assert_command_status(b, 2u, RADIANT_PROFILE_FEC_CMD_STATUS_FAIL);
}

ZTEST(trainer_logic, test_simulation_updates_are_independent_and_keep_receive_order)
{
	uint8_t wind[8];
	uint8_t track[8];
	uint8_t power[8];

	setup(&fake_full);
	page(wind, RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE);
	page(track, RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE);
	power_page(power);
	queue_page(wind);
	queue_page(track);
	queue_page(power);
	wind[6] = RADIANT_PROFILE_FEC_WIND_SPEED_BIAS + 10u;
	queue_page(wind);
	track[5] = 0x4Cu; /* 20300 wire units: 3% grade. */
	track[6] = 0x4Fu;
	queue_page(track);

	zassert_true(apply_next_page(0u));
	zassert_equal(equip.mode, TRAINER_EQUIP_ERG);
	zassert_equal(fake.n_sim, 0);
	zassert_true(apply_next_page(0u));
	zassert_equal(fake.n_sim, 1);
	zassert_equal(fake.sim.wind_mm_s, 2778);
	zassert_equal(fake.sim.grade_centi_pct, 0);
	zassert_true(apply_next_page(0u));
	zassert_equal(fake.n_sim, 2);
	zassert_equal(fake.sim.wind_mm_s, 2778);
	zassert_equal(fake.sim.grade_centi_pct, 300);
	zassert_equal(equip.mode, TRAINER_EQUIP_SIM);
	zassert_false(apply_next_page(0u));
	assert_command_status(track, 4u, RADIANT_PROFILE_FEC_CMD_STATUS_PASS);
}

ZTEST(trainer_logic, test_full_request_fifo_keeps_control_capacity_and_receive_order)
{
	static const uint8_t expected_order[] = {
		RADIANT_PROFILE_FEC_PAGE_USER_CONFIG,
		RADIANT_PROFILE_FEC_PAGE_TARGET_POWER,
		RADIANT_PROFILE_FEC_PAGE_REQUEST,
		RADIANT_PROFILE_FEC_PAGE_USER_CONFIG,
		RADIANT_PROFILE_FEC_PAGE_BASIC_RESISTANCE,
		RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE,
		RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE,
	};
	struct radiant_profile_fec_inbox_entry entry;
	uint8_t b[8];
	uint8_t sequence = 0u;

	setup(&fake_full);
	for (size_t i = 0; i < ARRAY_SIZE(expected_order); i++) {
		page(b, expected_order[i]);
		b[7] = (uint8_t)i;
		queue_page(b);
	}
	request(b, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES);
	zassert_equal(radiant_profile_fec_inbox_push(&fec_inbox, b, equip.epoch), -ENOMEM);

	for (size_t i = 0; i < ARRAY_SIZE(expected_order); i++) {
		zassert_equal(radiant_profile_fec_inbox_pop(&fec_inbox, &entry),
		      RADIANT_PROFILE_FEC_INBOX_PAGE);
		zassert_equal(entry.body[0], expected_order[i]);
		zassert_equal(entry.body[7], i);
		if (expected_order[i] == RADIANT_PROFILE_FEC_PAGE_USER_CONFIG ||
		    expected_order[i] == RADIANT_PROFILE_FEC_PAGE_REQUEST) {
			zassert_equal(entry.sequence, RADIANT_PROFILE_FEC_CMD_NO_SEQ);
		} else {
			zassert_equal(entry.sequence, sequence);
			sequence++;
		}
	}
	zassert_equal(radiant_profile_fec_inbox_pop(&fec_inbox, &entry),
		      RADIANT_PROFILE_FEC_INBOX_EMPTY);
	queue_page(b);
	zassert_equal(radiant_profile_fec_inbox_pop(&fec_inbox, &entry),
		      RADIANT_PROFILE_FEC_INBOX_PAGE);
	zassert_mem_equal(entry.body, b, sizeof(b));
}

ZTEST(trainer_logic, test_fifo_reports_latest_drop_before_a_newer_accepted_command)
{
	struct radiant_profile_fec_inbox_entry entry;
	uint8_t b[8];
	uint8_t dropped[8];

	radiant_profile_fec_inbox_init(&fec_inbox, RADIANT_PROFILE_FEC_CAP_TARGET_POWER, false);
	power_page(b);
	for (uint8_t i = 0u; i < 5u; i++) {
		b[6] = 0x20u + i * 4u;
		zassert_equal(radiant_profile_fec_inbox_push(&fec_inbox, b, 0u),
			      i < 3u ? 0 : -ENOMEM);
	}
	memcpy(dropped, b, sizeof(dropped));
	zassert_equal(radiant_profile_fec_inbox_pop(&fec_inbox, &entry),
		      RADIANT_PROFILE_FEC_INBOX_PAGE);
	zassert_equal(entry.sequence, 0u);
	zassert_equal(entry.body[6], 0x20u);

	b[6] += 4u;
	zassert_equal(radiant_profile_fec_inbox_push(&fec_inbox, b, 0u), 0);
	for (uint8_t i = 1u; i < 3u; i++) {
		zassert_equal(radiant_profile_fec_inbox_pop(&fec_inbox, &entry),
			      RADIANT_PROFILE_FEC_INBOX_PAGE);
		zassert_equal(entry.sequence, i);
		zassert_equal(entry.body[6], 0x20u + i * 4u);
	}
	zassert_equal(radiant_profile_fec_inbox_pop(&fec_inbox, &entry),
		      RADIANT_PROFILE_FEC_INBOX_DROPPED);
	zassert_equal(entry.sequence, 4u);
	zassert_mem_equal(entry.body, dropped, sizeof(dropped));
	zassert_equal(radiant_profile_fec_inbox_pop(&fec_inbox, &entry),
		      RADIANT_PROFILE_FEC_INBOX_PAGE);
	zassert_equal(entry.sequence, 5u);
	zassert_mem_equal(entry.body, b, sizeof(b));
	zassert_equal(radiant_profile_fec_inbox_pop(&fec_inbox, &entry),
		      RADIANT_PROFILE_FEC_INBOX_EMPTY);
}

ZTEST(trainer_logic, test_pending_power_rejected_after_console_stop)
{
	uint8_t b[8];

	setup(&fake_full);
	power_page(b);
	queue_page(b);
	b[6] += 4u;
	queue_page(b);
	zassert_equal(trainer_logic_event(TRAINER_EVT_CONSOLE_STOP), 0);
	zassert_true(apply_next_page(0u));
	zassert_false(apply_next_page(0u));
	zassert_equal(fake.n_power, 0);
	assert_command_status(b, 1u, RADIANT_PROFILE_FEC_CMD_STATUS_REJECTED);
}

ZTEST(trainer_logic, test_pending_power_rejected_when_ftms_takes_control)
{
	uint8_t b[8];

	setup(&fake_full);
	power_page(b);
	queue_page(b);
	b[6] += 4u;
	queue_page(b);
	zassert_equal(radiant_ctrl_claim(RADIANT_CTRL_BLE, true, 0u), 0);
	zassert_true(apply_next_page(0u));
	zassert_false(apply_next_page(0u));
	zassert_equal(fake.n_power, 0);
	assert_command_status(b, 1u, RADIANT_PROFILE_FEC_CMD_STATUS_REJECTED);
}

/* ── Resets ─────────────────────────────────────────────────────────────── */

ZTEST(trainer_logic, test_console_reset_releases_the_brake)
{
	uint8_t b[8];

	setup(&fake_full);
	power_page(b);
	receive_page(b, 0u);
	zassert_equal(equip.mode, TRAINER_EQUIP_ERG);

	zassert_equal(trainer_logic_event(TRAINER_EVT_CONSOLE_RESET), 0);
	zassert_equal(fake.n_sim, 1, "commanded through the hooks");
	zassert_equal(fake.sim.grade_centi_pct, 0);
	zassert_equal(equip.mode, TRAINER_EQUIP_FREE);
	zassert_equal(equip.run, TRAINER_RUN_IDLE);

	/* A brake that refuses: the error comes back, the mode is kept. */
	receive_page(b, 0u);
	fake.rc = -EIO;
	zassert_equal(trainer_logic_event(TRAINER_EVT_CONSOLE_RESET), -EIO);
	zassert_equal(equip.mode, TRAINER_EQUIP_ERG);
}

ZTEST(trainer_logic, test_ftms_reset_is_quiet_and_moves_the_epoch)
{
	uint8_t b[8];
	struct trainer_report r;
	uint32_t rx;

	setup(&fake_full);
	memset(&r, 0, sizeof(r));
	r.pedalling = true;
	trainer_logic_report(&r);
	zassert_equal(session_notified, 1, "IDLE -> RUNNING is notified");

	/* A page 49 received before the Reset, applied after it. */
	rx = equip.epoch;
	power_page(b);
	queue_page(b);
	trainer_logic_ftms_reset_done();
	zassert_equal(equip.run, TRAINER_RUN_IDLE);
	zassert_equal(last_next, TRAINER_RUN_IDLE);
	zassert_equal(session_notified, 1,
		      "no Stopped/Idle from here: the core sends Reset (0x01) and Idle");
	zassert_equal(equip.epoch, rx + 1u);

	zassert_true(apply_next_page(0u));
	zassert_equal(fake.n_power, 0, "the queued page does not re-apply a target");
	zassert_equal(fec.status.sequence, 0u);
	zassert_equal(fec.status.status, RADIANT_PROFILE_FEC_CMD_STATUS_REJECTED);
}

/* ── The inbox (R2) ─────────────────────────────────────────────────────── */

ZTEST(trainer_logic, test_an_event_drops_the_report_from_before_it)
{
	struct trainer_inbox ib;
	struct trainer_report r;
	struct trainer_report out;
	enum trainer_source_event evt;

	trainer_inbox_init(&ib);
	memset(&r, 0, sizeof(r));
	r.pedalling = true;
	r.power_w = 111u;
	trainer_inbox_report(&ib, &r);
	zassert_equal(trainer_inbox_event(&ib, TRAINER_EVT_PAUSED), 0);
	zassert_equal(trainer_inbox_pop(&ib, &out, &evt), TRAINER_INBOX_EVENT);
	zassert_equal(evt, TRAINER_EVT_PAUSED);
	zassert_equal(trainer_inbox_pop(&ib, &out, &evt), TRAINER_INBOX_EMPTY,
		      "the pedalling report from before the Pause is gone");

	/* A report after the event is kept, and comes after it. */
	(void)trainer_inbox_event(&ib, TRAINER_EVT_STOPPED);
	r.power_w = 222u;
	trainer_inbox_report(&ib, &r);
	zassert_equal(trainer_inbox_pop(&ib, &out, &evt), TRAINER_INBOX_EVENT);
	zassert_equal(trainer_inbox_pop(&ib, &out, &evt), TRAINER_INBOX_REPORT);
	zassert_equal(out.power_w, 222u);

	/* Through the logic: the Pause holds. */
	setup(&fake_full);
	trainer_logic_report(&r);
	zassert_equal(equip.run, TRAINER_RUN_RUNNING);
	(void)trainer_logic_event(TRAINER_EVT_PAUSED);
	trainer_logic_report(&r); /* even a late pedalling report */
	zassert_equal(equip.run, TRAINER_RUN_PAUSED);

	/* A full queue refuses the event and keeps the report. */
	trainer_inbox_init(&ib);
	trainer_inbox_report(&ib, &r);
	for (unsigned int i = 0; i < TRAINER_INBOX_EVENTS - 1u; i++) {
		zassert_equal(trainer_inbox_event(&ib, TRAINER_EVT_STARTED), 0);
	}
	trainer_inbox_report(&ib, &r);
	zassert_equal(trainer_inbox_event(&ib, TRAINER_EVT_STOPPED), -ENOMEM);
	zassert_true(ib.have_rep);
}

/* ── Advertising Service Data (B1) ──────────────────────────────────────── */

ZTEST(trainer_logic, test_indoor_bike_service_data_bytes)
{
	/* The very initialiser trainer_ble.c advertises. */
	static const uint8_t advertised[RADIANT_BLE_FTMS_SVC_DATA_LEN] =
		TRAINER_FTMS_SVC_DATA_INIT;
	static const uint8_t on_air[RADIANT_BLE_FTMS_SVC_DATA_LEN] = { 0x26, 0x18, 0x01, 0x20, 0x00 };
	uint8_t core[RADIANT_BLE_FTMS_SVC_DATA_LEN];

	zassert_equal(radiant_ble_ftms_service_data(core, sizeof(core), true,
						    RADIANT_BLE_FTMS_TYPE_INDOOR_BIKE),
		      sizeof(core));
	zassert_mem_equal(advertised, core, sizeof(core),
			  "trainer_ble_svc.h must equal the core's bytes");
	zassert_mem_equal(advertised, on_air, sizeof(on_air), "0x1826, available, bit 5");
}

ZTEST_SUITE(trainer_logic, NULL, NULL, NULL, NULL, NULL);
