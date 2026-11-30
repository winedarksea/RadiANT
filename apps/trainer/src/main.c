/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * RadiANT trainer: an ANT+ FE-C bike trainer (equipment type 25) SIMULATOR,
 * with acknowledgement behaviour that can be programmed at runtime.
 *
 * TWO JOBS, ONE IMAGE:
 *
 *   A USABLE EXAMPLE. A spec-conformant controllable trainer: pages 16, 25 and
 *   17 in SS10.1's interleave, page 54 declaring basic resistance, target
 *   power and simulation, and every control page answered with a page 71.
 *   Zwift or any head unit pairs with it like a real one, and the simulated
 *   rider's power and cadence come from the shell.
 *
 *   A TEST INSTRUMENT. Every radiant master acknowledges at exactly data
 *   t_sync + 1560 us, the centre of the dongle's own 1560 +/- 250 us window,
 *   so pairing a dongle with one reproduces only the case that already
 *   passes. This one can be told, from the shell, to acknowledge late, early
 *   or jittered, to apply a command and lose its ACK, to never hear it, to
 *   lose them in bursts, or to go busy after each one - and it records the
 *   ground truth for every command at the far end. See trainer_ackfault.h for
 *   the model and trainer_shell.c for the record.
 *
 * NO BLE, AND THAT IS NOT AN OMISSION. MPSL would add arbitration and a
 * follow-on reserve around exactly the transmit instant under test, so an
 * image with the arbiter in it would measure the arbiter. CMakeLists.txt
 * refuses the combination.
 *
 * It is apps/treadmill's FE-C skeleton - the EVENT_TX-paced page load, the
 * radiant_event-thread -> workqueue hop for control pages, and the rule that
 * every path through apply_control_page() ends in a page 71 - with the
 * treadmill's state and simulator replaced by trainer_model.h. The treadmill
 * itself is untouched.
 *
 * DUAL-PROFILE (CONFIG_TRAINER_POWER_CHANNEL, default y; off in
 * instrument.conf): a second master, ANT+ Bicycle Power 0x0B, page 0x10, on
 * the FE-C channel's device number, as a real dual-profile trainer. One
 * measurement update feeds both: the model tick measures the time since the
 * last tick on the device clock (node_clock.h), credits that power over that
 * interval once in the energy accumulator (radiant_profile_energy.h), and
 * page 25 and page 0x10 both copy the same event count and accumulated power
 * from it. It also answers a Bicycle Power calibration request (page 0x01,
 * manual zero) with a success response through the power master's own
 * schedule. With provenance compiled in, this channel is the serving one by
 * default (Kconfig TRAINER_PROVENANCE_SERVE).
 *
 * DEVICE PROVENANCE (CONFIG_RADIANT_SEC_PROVENANCE, on by default here;
 * instrument.conf turns it off; docs/radiant-security.md section 12): a
 * simulated trainer, class 1, source "trainer internal, modelled", and
 * negative (vouch bit 0, simulated: 12.1.4). Once the node port is ACTIVE
 * (a certificate provisioned with `prov cert`) the trainer serves on
 * the channel TRAINER_PROVENANCE_SERVE picks, through apps/common/prov_glue.c:
 * the request intercept before any control-page handling (12.3.9), the slot
 * client on that channel's seam, and the latch on the model tick (12.1.8
 * point 1), at that channel's EVENT_TX (point 2) and at a calibration (point
 * 4, epoch rule 2). The other channel stays byte-identical. Unprovisioned or
 * disabled, nothing is served and both channels transmit as with provenance
 * compiled out.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>
#include <radiant/radiant_node_ident.h>
#include <radiant/radiant_product.h>
#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#if defined(CONFIG_TRAINER_POWER_CHANNEL)
#include <radiant/radiant_profile_power.h>
#endif
#include "node_clock.h"
#include "trainer_model.h"
#include "trainer_node.h"
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_profile_provenance.h>
#include "prov_glue.h"
#endif

LOG_MODULE_REGISTER(trainer, CONFIG_TRAINER_LOG_LEVEL);

/* The public ANT+ network key - not a stack licence key. */
static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

#define ANT_NETWORK    0u
#define ANT_RF_FREQ    57u
#define ANT_TRANS_TYPE 5u

#define FEC_CHANNEL 0u
#define PWR_CHANNEL 1u

#if defined(CONFIG_RADIANT_SEC_PROVENANCE) && defined(CONFIG_TRAINER_PROVENANCE_SERVE_FEC)
/* FE-C serves provenance: its slot step is serialised (see load_fec_page()). */
#define TRAINER_PROV_FEC 1
#endif
#if defined(CONFIG_RADIANT_SEC_PROVENANCE) && defined(CONFIG_TRAINER_PROVENANCE_SERVE_POWER)
#define TRAINER_PROV_PWR 1
#endif

/* One measurement update per tick, nominally at the channel rate: 4 Hz. The
 * NOMINAL period only: each tick measures the time that really passed. */
#define MODEL_TICK_MS 250u

static struct trainer_model model;
static struct radiant_profile_fec_tx fec;

/*
 * The device's one energy accumulator (docs/radiant-security.md 12.1.8).
 * Written by the model tick on the system workqueue only (with the 0x0B
 * channel, only under pw_lock); read there (page 25, page 0x10) and, under the
 * scheduler lock, by the shell's status print.
 * model_ms is the device clock in milliseconds at the last tick, for the
 * model's page 16 accumulators.
 */
static struct radiant_profile_energy energy;
static uint64_t                      model_ms;

#if defined(CONFIG_TRAINER_POWER_CHANNEL)
/*
 * The Bicycle Power master. Every call into it - next(), the write and its
 * result, the measurement update, the calibration request and response - is
 * made under pw_lock: radiant_profile_power.h's THREADING rule (one
 * serialised context), across the radiant event thread (EVENT_TX, received
 * calibration requests) and the system workqueue (the model tick). The write
 * takes the radiant_ant API mutex inside pw_lock; nothing takes them in the
 * other order (radiant_ant_on_message() runs outside the API lock).
 */
static struct radiant_profile_power pw;
static K_MUTEX_DEFINE(pw_lock);
#endif

/* The rider, from the shell thread. -1 = no change pending. */
static atomic_t rider_power_req = ATOMIC_INIT(-1);
static atomic_t rider_cadence_req = ATOMIC_INIT(-1);

static void model_tick_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(model_tick, model_tick_fn);

/* `silence <ms>`: the FE-C master stops transmitting, then comes back. */
static void silence_end_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(silence_end, silence_end_fn);

/* ── Model -> pages ─────────────────────────────────────────────────────── */

static void publish(void)
{
	struct radiant_profile_fec_general              g;
	struct radiant_profile_fec_settings             s;
	struct radiant_profile_fec_trainer              t;
	struct radiant_profile_fec_cmd_wind_resistance  w;
	struct radiant_profile_fec_cmd_track_resistance tr;

	trainer_model_pages(&model, &energy, &g, &s, &t);
	radiant_profile_fec_tx_set_general(&fec, &g);
	radiant_profile_fec_tx_set_settings(&fec, &s);
	radiant_profile_fec_tx_set_trainer(&fec, &t);

	trainer_model_echo(&model, &w, &tr);
	radiant_profile_fec_tx_set_wind(&fec, &w);
	radiant_profile_fec_tx_set_track(&fec, &tr);
}

/* ── The control path: acknowledged pages in, page 71 out ───────────────── */

/* FE-C control pages carry no sequence number, so page 71's is this FE's own
 * count of commands received - see apps/treadmill/src/main.c. */
static uint8_t fec_sequence;

/*
 * One acknowledged control page, ON THE SYSTEM WORKQUEUE. Every path ends in
 * radiant_profile_fec_tx_command_answered(), refusals included: SS8.8 makes page 71
 * an obligation, and silence is what a controller reports as broken.
 *
 * A command the fault model marked MUTE arrives here like any other - MUTE is
 * "applied, ACK lost" - so page 71 still advances for it. A DEAF one never
 * arrives at all. That difference is exactly what a controller can use to
 * tell the two apart from its side.
 */
static void apply_control_page(const uint8_t *body)
{
	uint8_t status = RADIANT_PROFILE_FEC_CMD_STATUS_NOT_SUPPORTED;
	uint8_t page = body[0];

	fec_sequence++;

	switch (page) {
	case RADIANT_PROFILE_FEC_PAGE_BASIC_RESISTANCE: {
		struct radiant_profile_fec_cmd_basic_resistance cmd;

		if (radiant_profile_fec_decode_basic_resistance(body, &cmd) == 0) {
			trainer_model_basic_resistance(&model,
						       cmd.resistance_half_pct);
			status = RADIANT_PROFILE_FEC_CMD_STATUS_PASS;
		}
		break;
	}

	case RADIANT_PROFILE_FEC_PAGE_TARGET_POWER: {
		struct radiant_profile_fec_cmd_target_power cmd;

		if (radiant_profile_fec_decode_target_power(body, &cmd) == 0) {
			trainer_model_target_power(&model, cmd.power_quarter_w);
			status = RADIANT_PROFILE_FEC_CMD_STATUS_PASS;
		}
		break;
	}

	case RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE: {
		struct radiant_profile_fec_cmd_wind_resistance cmd;

		if (radiant_profile_fec_decode_wind_resistance(body, &cmd) == 0) {
			trainer_model_wind(&model, &cmd);
			status = RADIANT_PROFILE_FEC_CMD_STATUS_PASS;
		}
		break;
	}

	case RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE: {
		struct radiant_profile_fec_cmd_track_resistance cmd;

		if (radiant_profile_fec_decode_track_resistance(body, &cmd) == 0) {
			trainer_model_track(&model, &cmd);
			status = RADIANT_PROFILE_FEC_CMD_STATUS_PASS;
			LOG_DBG("page 51: grade %d", (int)cmd.grade_centi_pct);
		}
		break;
	}

	case RADIANT_PROFILE_FEC_PAGE_USER_CONFIG: {
		struct radiant_profile_fec_cmd_user_config cmd;

		if (radiant_profile_fec_decode_user_config(body, &cmd) == 0) {
			trainer_model_user(&model, &cmd);
			status = RADIANT_PROFILE_FEC_CMD_STATUS_PASS;
		}
		break;
	}

	case RADIANT_PROFILE_FEC_PAGE_REQUEST: {
		struct radiant_profile_fec_cmd_request cmd;

		if (radiant_profile_fec_decode_request(body, &cmd) == 0 &&
		    radiant_profile_fec_tx_request(&fec, cmd.page, cmd.tx_count) == 0) {
			status = RADIANT_PROFILE_FEC_CMD_STATUS_PASS;
		}
		break;
	}

	default:
		status = RADIANT_PROFILE_FEC_CMD_STATUS_NOT_SUPPORTED;
		break;
	}

	/* The road changed, so the echo pages and page 17 change with it now
	 * rather than at the next tick. */
	publish();

	radiant_profile_fec_tx_command_answered(&fec, page, fec_sequence, status,
					&body[4]);
}

/*
 * The thread hop, as apps/treadmill's: radiant_ant_on_message() runs on radiant's
 * event thread and the model is workqueue-only, so the command is copied into
 * a small ring and the workqueue applies it. Invisible on air - page 71 goes
 * out on the next data slot either way.
 */
#define FEC_CMD_QUEUE_DEPTH 4u

static struct {
	uint8_t body[8];
} fec_cmd_q[FEC_CMD_QUEUE_DEPTH];

static uint8_t fec_cmd_head;
static uint8_t fec_cmd_tail;
static uint8_t fec_cmd_drop_page;
static bool    fec_cmd_dropped;
static struct k_spinlock fec_cmd_lock;

static void fec_cmd_work_fn(struct k_work *w)
{
	ARG_UNUSED(w);

	for (;;) {
		k_spinlock_key_t key;
		uint8_t          body[8];
		uint8_t          drop_page = 0u;
		bool             have = false;
		bool             dropped = false;

		key = k_spin_lock(&fec_cmd_lock);
		if (fec_cmd_tail != fec_cmd_head) {
			memcpy(body, fec_cmd_q[fec_cmd_tail].body, sizeof(body));
			fec_cmd_tail = (uint8_t)((fec_cmd_tail + 1u) %
						 FEC_CMD_QUEUE_DEPTH);
			have = true;
		} else if (fec_cmd_dropped) {
			drop_page = fec_cmd_drop_page;
			fec_cmd_dropped = false;
			dropped = true;
		}
		k_spin_unlock(&fec_cmd_lock, key);

		if (have) {
			apply_control_page(body);
			continue;
		}
		if (dropped) {
			static const uint8_t no_echo[4] = { 0u, 0u, 0u, 0u };

			fec_sequence++;
			LOG_WRN("FE-C page %u dropped: the command queue was "
				"full", drop_page);
			radiant_profile_fec_tx_command_answered(
				&fec, drop_page, fec_sequence,
				RADIANT_PROFILE_FEC_CMD_STATUS_FAIL, no_echo);
			continue;
		}
		break;
	}
}

static K_WORK_DEFINE(fec_cmd_work, fec_cmd_work_fn);

static void queue_control_page(const uint8_t *body)
{
	k_spinlock_key_t key;
	uint8_t          next;

	key = k_spin_lock(&fec_cmd_lock);
	next = (uint8_t)((fec_cmd_head + 1u) % FEC_CMD_QUEUE_DEPTH);
	if (next == fec_cmd_tail) {
		fec_cmd_dropped = true;
		fec_cmd_drop_page = body[0];
	} else {
		memcpy(fec_cmd_q[fec_cmd_head].body, body, 8u);
		fec_cmd_head = next;
	}
	k_spin_unlock(&fec_cmd_lock, key);

	(void)k_work_submit(&fec_cmd_work);
}

/* ── The radio ──────────────────────────────────────────────────────────── */

/* Paced by EVENT_TX, as the treadmill's: the next page is staged exactly when
 * the last one went out. The encode is locked against the workqueue's
 * setters; the send is not, because it takes a mutex. */
#if defined(TRAINER_PROV_FEC)
/*
 * FE-C SERVES PROVENANCE (12.3.11): the slot-3 client is attached, so
 * radiant_profile_fec_tx.h's caller obligations hold here - next(), the
 * radio write of exactly that body and radiant_profile_fec_tx_result() as ONE
 * serialised step under fec_step_lock (this function runs on radiant's event
 * thread at EVENT_TX and on the workqueue after a `silence`), and a result()
 * for every write. F1 is an on-air property: a refused write leaves the
 * radio's buffer as it was - possibly slot 3's provenance page - so the slot
 * is rewritten with its own page before the next message leaves (the only
 * refusals here are a closed channel, where the retry is moot, and a host
 * transfer in flight, which this master never starts). The write's final
 * verdict is the one reported (F3: a refused provenance page stays pending).
 * The lock order is fec_step_lock -> api_lock (the write, the claim's peek)
 * -> the glue's spinlock; nothing takes them the other way.
 */
static K_MUTEX_DEFINE(fec_step_lock);

static void load_fec_page(void)
{
	uint8_t                        body[8];
	enum radiant_profile_slot_kind kind;
	radiant_ant_err_t              rc;

	k_mutex_lock(&fec_step_lock, K_FOREVER);
	/* 12.1.8 point 2: a transmit on the serving channel. */
	prov_glue_transmit();
	/* The slot client's page, fetched here - outside the scheduler lock -
	 * so the claim inside next() never blocks (prov_glue.h). */
	prov_glue_prefetch();
	k_sched_lock();
	kind = radiant_profile_fec_tx_next(&fec, body);
	k_sched_unlock();
	if (kind != RADIANT_PROFILE_SLOT_IDLE) {
		rc = radiant_ant_broadcast_message_tx(FEC_CHANNEL, sizeof(body), body);
		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			/* The slot's own page again, before the next message. */
			rc = radiant_ant_broadcast_message_tx(FEC_CHANNEL, sizeof(body), body);
		}
		radiant_profile_fec_tx_result(&fec, rc == RADIANT_WIRE_RESPONSE_NO_ERROR);
	}
	k_mutex_unlock(&fec_step_lock);
}
#else
static void load_fec_page(void)
{
	uint8_t                body[8];
	enum radiant_profile_slot_kind kind;

	k_sched_lock();
	kind = radiant_profile_fec_tx_next(&fec, body);
	k_sched_unlock();
	if (kind == RADIANT_PROFILE_SLOT_IDLE) {
		return;
	}
	(void)radiant_ant_broadcast_message_tx(FEC_CHANNEL, sizeof(body), body);
}
#endif /* TRAINER_PROV_FEC */

#if defined(CONFIG_TRAINER_POWER_CHANNEL)
/*
 * The 0x0B slot: paced by EVENT_TX like FE-C, so EXACTLY ONE
 * radiant_profile_power_next() PER TRANSMIT SLOT, and the write's verdict
 * reported before the next one - radiant_profile_power.h's two caller
 * obligations (ORDERING), met here for whatever client package 6b installs.
 * next(), the write and the report are one step under pw_lock.
 */
static void load_pwr_page(void)
{
	uint8_t                        body[8];
	enum radiant_profile_slot_kind kind;
	radiant_ant_err_t              rc;

	k_mutex_lock(&pw_lock, K_FOREVER);
#if defined(TRAINER_PROV_PWR)
	/* 12.1.8 point 2: a transmit on the serving channel. */
	prov_glue_transmit();
	/* The client's page, so its claim inside next() never blocks. */
	prov_glue_prefetch();
#endif
	kind = radiant_profile_power_next(&pw, 0u, body);
	if (kind != RADIANT_PROFILE_SLOT_IDLE) {
		rc = radiant_ant_broadcast_message_tx(PWR_CHANNEL, sizeof(body), body);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		radiant_profile_power_tx_result(&pw, rc == RADIANT_WIRE_RESPONSE_NO_ERROR);
#else
		ARG_UNUSED(rc);
#endif
	}
	k_mutex_unlock(&pw_lock);
}

/*
 * A page 0x01 request in acknowledged data on the 0x0B channel (Rev 5.1
 * section 14; Table 7-2 makes manual zero required). The simulated trainer
 * has no strain gauge to zero, so a manual zero succeeds at once, calibration
 * data 0. Auto zero is not supported: its configuration request fails, auto
 * zero status 0xFF. Any other calibration id gets no response. The response
 * goes out through the master's own schedule (radiant_profile_power_next()),
 * which also opens and closes the provenance calibration exchange (12.3.12
 * C4). A repeated request (the display repeats until acknowledged) is the
 * same calibration and is not answered twice.
 */
static void pwr_calibration_request(const uint8_t *body)
{
	uint8_t cal_id;
	uint8_t auto_zero;

	if (radiant_profile_power_decode_cal_request(body, &cal_id, &auto_zero) != 0 ||
	    (cal_id != RADIANT_PROFILE_POWER_CAL_MANUAL_ZERO &&
	     cal_id != RADIANT_PROFILE_POWER_CAL_AUTO_ZERO_CFG)) {
		return;
	}
	ARG_UNUSED(auto_zero);

	k_mutex_lock(&pw_lock, K_FOREVER);
	if (radiant_profile_power_cal_request(&pw) == 0) {
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		if (cal_id == RADIANT_PROFILE_POWER_CAL_MANUAL_ZERO) {
			/* A triggered calibration (docs/radiant-security.md
			 * 12.1.8, epoch rule 2): the settings latch (point 4)
			 * runs first, then method 3 (manual zero), calibration
			 * state bit 5 (requested over the air, by an
			 * unauthenticated page from any radio, 12.1.4) and the
			 * calibration age restart, and the epoch bumps. A
			 * request within 10 s of the last calibration performs
			 * none (ruling R77, below), so a stream of requests
			 * from any radio bumps at most once per 10 s. The one
			 * place a calibration is
			 * triggered in this image; a refused auto zero request
			 * (0xAB) changes nothing, and a repeat (-EALREADY above)
			 * is not a second calibration. */
			if (prov_glue_calibrate(RADIANT_PROFILE_PROV_CAL_MANUAL, true) ==
			    -EALREADY) {
				/* Ruling R77: within 10 s of the last
				 * calibration performed, the request is
				 * answered with that calibration's stored
				 * result and performs none - no setting, no
				 * epoch bump. This simulator's result is
				 * always the same (success, data 0, no auto
				 * zero), so the response below IS the stored
				 * one. */
				LOG_INF("calibration within 10 s of the last: stored result");
			}
		}
#endif
		(void)radiant_profile_power_cal_respond(
			&pw, cal_id == RADIANT_PROFILE_POWER_CAL_MANUAL_ZERO,
			RADIANT_PROFILE_POWER_AUTO_ZERO_NONE, 0);
		LOG_INF("0x0B calibration request 0x%02x: %s", cal_id,
			cal_id == RADIANT_PROFILE_POWER_CAL_MANUAL_ZERO ? "zeroed" : "refused");
	}
	k_mutex_unlock(&pw_lock);
}
#endif /* CONFIG_TRAINER_POWER_CHANNEL */

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg == NULL || msg->data == NULL) {
		return;
	}

	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE) {
		if (msg->data[2] == RADIANT_WIRE_EVENT_TX &&
		    msg->data[0] == FEC_CHANNEL) {
			load_fec_page();
		}
#if defined(CONFIG_TRAINER_POWER_CHANNEL)
		if (msg->data[2] == RADIANT_WIRE_EVENT_TX &&
		    msg->data[0] == PWR_CHANNEL) {
			load_pwr_page();
		}
#endif
		return;
	}

	/* The control pages: acknowledged data into a channel this node is the
	 * MASTER of - FE-C's "C". */
	if ((msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	     msg->id == RADIANT_WIRE_MESG_EXT_ACKNOWLEDGED_DATA_ID) &&
	    msg->len >= 9u && msg->data[0] == FEC_CHANNEL) {
#if defined(TRAINER_PROV_FEC)
		/* 12.3.9: a provenance request never reaches page 71. */
		if (prov_glue_intercept(FEC_CHANNEL, &msg->data[1], msg->len - 1u)) {
			return;
		}
#endif
		queue_control_page(&msg->data[1]);
	}
#if defined(CONFIG_TRAINER_POWER_CHANNEL)
	/* The display's half of Bicycle Power: calibration, acknowledged. */
	if ((msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	     msg->id == RADIANT_WIRE_MESG_EXT_ACKNOWLEDGED_DATA_ID) &&
	    msg->len >= 9u && msg->data[0] == PWR_CHANNEL) {
#if defined(TRAINER_PROV_PWR)
		if (prov_glue_intercept(PWR_CHANNEL, &msg->data[1], msg->len - 1u)) {
			return;
		}
#endif
		pwr_calibration_request(&msg->data[1]);
	}
#endif
}

/*
 * The master goes off air for `ms` and comes back on the same channel ID: the
 * dongle under test runs out its misses, drops to search, and reacquires
 * (TODO item 3, the bench half). Close, then reopen from the workqueue; the
 * broadcast buffer is reloaded so the first frame back carries a page.
 */
#if defined(TRAINER_PROV_FEC)
static int ant_master_start(uint8_t channel, uint16_t devnum, uint8_t device_type,
			    uint16_t period);
#endif

static void silence_end_fn(struct k_work *w)
{
	radiant_ant_err_t rc;

	ARG_UNUSED(w);
#if defined(TRAINER_PROV_FEC)
	/*
	 * FE-C serves provenance: a close does not clear the radio's broadcast
	 * buffer (only an unassign does: test_api_sec.c's
	 * test_sec_only_unassign_clears_a_masters_broadcast_buffer), so a plain
	 * reopen could re-air the last page written before the close - a 0xF5
	 * or 0xF6 that F1's accounting has already settled. Unassign and set the
	 * channel up again, so it comes back from the unwritten buffer, as
	 * apps/power_meter's mode switch does.
	 */
	rc = radiant_ant_channel_unassign(FEC_CHANNEL);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		/* Still closing: look again shortly. */
		(void)k_work_schedule(&silence_end, K_MSEC(50));
		return;
	}
	if (ant_master_start(FEC_CHANNEL, CONFIG_TRAINER_DEVICE_NUMBER,
			     RADIANT_PROFILE_FEC_DEVICE_TYPE, RADIANT_PROFILE_FEC_PERIOD) != 0) {
		LOG_ERR("silence: set-up refused");
		return;
	}
	rc = RADIANT_WIRE_RESPONSE_NO_ERROR;
#else
	rc = radiant_ant_channel_open(FEC_CHANNEL);
#endif
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("silence: reopen refused: %d", (int)rc);
		return;
	}
	load_fec_page();
	LOG_INF("silence over: transmitting again");
}

int trainer_node_silence(uint32_t ms)
{
	radiant_ant_err_t rc;

	if (k_work_delayable_is_pending(&silence_end)) {
		return -EBUSY;
	}
	rc = radiant_ant_channel_close(FEC_CHANNEL);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("silence: close refused: %d", (int)rc);
		return -EIO;
	}
	(void)k_work_schedule(&silence_end, K_MSEC(ms));
	LOG_INF("silence: off air for %u ms", (unsigned)ms);
	return 0;
}

static int ant_master_start(uint8_t channel, uint16_t devnum, uint8_t device_type,
			    uint16_t period)
{
	radiant_ant_err_t rc;

	rc = radiant_ant_channel_assign(channel, RADIANT_WIRE_CHANNEL_TYPE_MASTER, ANT_NETWORK,
				 0u);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ch%u assign: %d", channel, (int)rc);
		return -EIO;
	}
	rc = radiant_ant_channel_id_set(channel, devnum, device_type, ANT_TRANS_TYPE);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ch%u channel id: %d", channel, (int)rc);
		return -EIO;
	}
	rc = radiant_ant_channel_period_set(channel, period);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ch%u period: %d", channel, (int)rc);
		return -EIO;
	}
	rc = radiant_ant_channel_radio_freq_set(channel, ANT_RF_FREQ);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ch%u rf freq: %d", channel, (int)rc);
		return -EIO;
	}
#if defined(CONFIG_RADIANT_ACK_FAULTS)
	/* The fault hook goes on BEFORE the channel opens, so no command is
	 * ever answered half-registered. Only in the instrument build
	 * (instrument.conf); the plain trainer has no hook. FE-C only. */
	if (channel == FEC_CHANNEL && trainer_ackfault_attach(channel) != 0) {
		LOG_ERR("ch%u ack fault hook did not register", channel);
		return -EIO;
	}
#endif
	rc = radiant_ant_channel_open(channel);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ch%u open: %d", channel, (int)rc);
		return -EIO;
	}
	return 0;
}

/*
 * THE MEASUREMENT UPDATE (docs/radiant-security.md 12.1.8): the one place
 * this device credits energy. The tick measures the time since the last one
 * on the device clock - the work item runs late by its own duration and by
 * any queue delay, and a nominal 250 ms would read low - advances the model
 * by it, credits the model's power over exactly that interval once, and
 * hands both channels the same legacy pair.
 */
static void model_tick_fn(struct k_work *w)
{
	atomic_val_t power = atomic_set(&rider_power_req, -1);
	atomic_val_t cadence = atomic_set(&rider_cadence_req, -1);
	uint64_t     now = node_clock_now();
	uint64_t     ms = node_clock_ms(now);

	ARG_UNUSED(w);

	if (power >= 0 || cadence >= 0) {
		trainer_model_set_rider(
			&model,
			(power >= 0) ? (uint16_t)power : model.rider_power_w,
			(cadence >= 0) ? (uint8_t)cadence : model.cadence_rpm);
	}

	trainer_model_tick(&model, (uint32_t)(ms - model_ms));
	model_ms = ms;
#if defined(CONFIG_TRAINER_POWER_CHANNEL)
	/* The update and page 0x10 in one step under pw_lock, so the 0x0B
	 * radio path (EVENT_TX) may read the accumulator under the same lock
	 * and never sees it and page 0x10 from different updates. */
	k_mutex_lock(&pw_lock, K_FOREVER);
#endif
	/* With provenance, latch point 1 runs inside this call, through the
	 * hook prov_glue_init() installed, before the update is credited. */
	(void)radiant_profile_energy_periodic(&energy, model.power_w, now);
#if defined(CONFIG_TRAINER_POWER_CHANNEL)
	radiant_profile_power_event(&pw, &energy, model.cadence_rpm);
	k_mutex_unlock(&pw_lock);
#endif
	publish();

	k_work_schedule(&model_tick, K_MSEC(MODEL_TICK_MS));
}

void trainer_node_set_rider(int32_t power_w, int32_t cadence_rpm)
{
	if (power_w >= 0) {
		atomic_set(&rider_power_req, power_w);
	}
	if (cadence_rpm >= 0) {
		atomic_set(&rider_cadence_req, cadence_rpm);
	}
}

void trainer_node_print(const struct shell *sh)
{
	static const char *const modes[] = { "sim", "erg", "basic" };
	struct trainer_model          m;
	struct radiant_profile_energy en;

	/* The workqueue writes the model; a scheduler lock makes this copy a
	 * consistent snapshot without a mutex on the writer's side. */
	k_sched_lock();
	m = model;
	en = energy;
	k_sched_unlock();

	shell_print(sh,
		    "mode=%s rider=%uW/%urpm grade=%d.%02d%% crr=%u/5e-5 "
		    "wind=%dkph cw=%u.%02u draft=%u.%02u mass=%u.%02u+%u.%02ukg",
		    modes[m.mode], m.rider_power_w, m.cadence_rpm,
		    (int)(m.grade_centi_pct / 100),
		    (int)((m.grade_centi_pct < 0 ? -m.grade_centi_pct
						 : m.grade_centi_pct) % 100),
		    m.crr_5e5, m.wind_speed_kph, m.wind_coeff_centi / 100u,
		    m.wind_coeff_centi % 100u, m.drafting_centi / 100u,
		    m.drafting_centi % 100u, m.user_weight_10g / 100u,
		    m.user_weight_10g % 100u, (m.bike_weight_50g * 5u) / 100u,
		    (m.bike_weight_50g * 5u) % 100u);
	shell_print(sh,
		    "speed=%u mm/s power=%u W resistance=%d N target=%u qW "
		    "basic=%u half-pct events=%u",
		    (unsigned)m.speed_mm_s, m.power_w, (int)m.resistance_n,
		    m.target_power_qw, m.resistance_half_pct, en.event_count);
	shell_print(sh, "energy=%u J updates=%u acc_power=%u W%s",
		    (unsigned)radiant_profile_energy_joules(&en), (unsigned)en.updates,
		    en.acc_power_w,
		    IS_ENABLED(CONFIG_TRAINER_POWER_CHANNEL) ? " (page 25 and page 0x10)"
							     : " (page 25)");
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
static void ident_boot_fn(void *arg)
{
	*(int *)arg = radiant_node_ident_boot();
}

/*
 * The simulated trainer's measurement side (docs/radiant-security.md 12.1.4,
 * 12.1.5): class 1; source 2, trainer internal, modelled (the power comes
 * from trainer_model.h's physics, not a strain gauge), fixed; vouch bit 0,
 * simulated, as a floor no change can clear (ruling R107), so every
 * statement is negative; reported-power kind 2, the setpoint, FIXED at boot
 * (ruling R104: in ERG mode this trainer reports its target, so it signs 2
 * in every mode and a control page never moves it); one gain at unity
 * (factory), no right gain and no crank length (status 2, their sentinels);
 * no auto-zero; no calibration yet, and the calibration kept in RAM only, so
 * after a reboot its age is unavailable; dev_norm unavailable. U is twice
 * the model tick's nominal 250 ms: the work item runs late by its own
 * duration and by queue delay, and U is the LONGEST interval between updates
 * (12.1.8), so a late tick still covers the boundary before the signing wait
 * (min(U, 1 s)) gives up on it. The sibling is the other channel when the
 * trainer serves on 0x0B (12.1.5: it travels), none when FE-C serves alone.
 */
static void trainer_provenance_start(uint16_t devnum)
{
	struct prov_glue_cfg cfg;
	int                  err;

	if (radiant_node_provenance_state() != RADIANT_SEC_PROV_ACTIVE) {
		LOG_INF("provenance: not active (see `provenance status`); nothing served");
		return;
	}
	memset(&cfg, 0, sizeof(cfg));
	cfg.prov.cls = RADIANT_PROFILE_PROV_CLASS_TRAINER;
	cfg.prov.fields.reported_kind = 2u; /* R104: the setpoint, fixed */
	cfg.prov.fields.left_gain = RADIANT_PROFILE_PROV_GAIN_UNITY;
	cfg.prov.fields.right_gain = RADIANT_PROFILE_PROV_GAIN_UNAVAILABLE;
	cfg.prov.fields.crank_length = RADIANT_PROFILE_PROV_CRANK_UNAVAILABLE;
	cfg.prov.fields.field_status = RADIANT_PROFILE_PROV_STATUS(
		RADIANT_PROFILE_PROV_STATUS_FACTORY, RADIANT_PROFILE_PROV_STATUS_UNAVAILABLE,
		RADIANT_PROFILE_PROV_STATUS_UNAVAILABLE);
	cfg.prov.fields.cal_method = RADIANT_PROFILE_PROV_CAL_NONE;
	cfg.prov.fields.vouch = RADIANT_PROFILE_PROV_VOUCH_SIMULATED;
	cfg.prov.vouch_floor = RADIANT_PROFILE_PROV_VOUCH_SIMULATED;
	cfg.prov.fields.source = RADIANT_PROFILE_PROV_SOURCE_TRAINER_MODELLED;
	cfg.prov.source_fixed = true;
	cfg.prov.dev_norm = RADIANT_PROFILE_PROV_DEV_NORM_NONE;
	cfg.prov.cal_age_boot = RADIANT_PROFILE_PROV_CAL_AGE_NONE;
	cfg.prov.update_period = (2u * MODEL_TICK_MS * NODE_CLOCK_HZ) / 1000u;
	prov_glue_firmware_id(radiant_product_get()->version, RADIANT_PROFILE_PROV_VARIANT_TRAINER,
			      CONFIG_PROV_GLUE_BUILD_ID, cfg.prov.firmware);
#if defined(TRAINER_PROV_PWR)
	cfg.prov.sibling[0] = (uint8_t)devnum;
	cfg.prov.sibling[1] = (uint8_t)(devnum >> 8);
	cfg.prov.sibling[2] = RADIANT_PROFILE_FEC_DEVICE_TYPE;
	cfg.prov.sibling[3] = ANT_TRANS_TYPE;
	cfg.serve_ch = PWR_CHANNEL;
	cfg.channel_id[2] = RADIANT_PROFILE_POWER_DEVICE_TYPE;
	cfg.floor_t = CONFIG_RADIANT_SEC_PROVENANCE_BP_FLOOR_T;
	cfg.budget16 = CONFIG_RADIANT_SEC_PROVENANCE_BP_BUDGET;
#else
#if defined(CONFIG_TRAINER_POWER_CHANNEL)
	/* FE-C chosen while the 0x0B channel still runs: that is the sibling. */
	cfg.prov.sibling[0] = (uint8_t)devnum;
	cfg.prov.sibling[1] = (uint8_t)(devnum >> 8);
	cfg.prov.sibling[2] = RADIANT_PROFILE_POWER_DEVICE_TYPE;
	cfg.prov.sibling[3] = ANT_TRANS_TYPE;
#endif
	cfg.serve_ch = FEC_CHANNEL;
	cfg.channel_id[2] = RADIANT_PROFILE_FEC_DEVICE_TYPE;
	cfg.floor_t = CONFIG_RADIANT_SEC_PROVENANCE_FEC_FLOOR_T;
	cfg.budget16 = CONFIG_RADIANT_SEC_PROVENANCE_FEC_BUDGET;
#endif
	cfg.channel_id[0] = (uint8_t)devnum;
	cfg.channel_id[1] = (uint8_t)(devnum >> 8);
	cfg.channel_id[3] = ANT_TRANS_TYPE;

	/* The accumulator is quiescent: the model tick is not scheduled yet. */
	err = prov_glue_init(&cfg, &energy);
	if (err == 0) {
		err = prov_glue_serve();
	}
	if (err != 0) {
		LOG_ERR("provenance: not served (%d)", err);
		return;
	}
#if defined(TRAINER_PROV_PWR)
	k_mutex_lock(&pw_lock, K_FOREVER);
	err = radiant_profile_power_set_ext(&pw, &prov_glue_power_ext);
	k_mutex_unlock(&pw_lock);
#else
	k_mutex_lock(&fec_step_lock, K_FOREVER);
	err = radiant_profile_fec_tx_set_ext(&fec, &prov_glue_fec_ext);
	k_mutex_unlock(&fec_step_lock);
#endif
	if (err != 0) {
		prov_glue_unserve();
		LOG_ERR("provenance: the slot client was refused (%d); not served", err);
		return;
	}
	LOG_INF("provenance: serving on %s", IS_ENABLED(TRAINER_PROV_PWR) ? "0x0B" : "FE-C");
}

/* `prov cert <hex>`: every channel closes before the record is written
 * (12.1.8: no flash write under an open channel); the device then reboots. */
int prov_glue_app_close_channels(void)
{
	(void)k_work_cancel_delayable(&silence_end);
	(void)radiant_ant_channel_close(FEC_CHANNEL);
#if defined(CONFIG_TRAINER_POWER_CHANNEL)
	(void)radiant_ant_channel_close(PWR_CHANNEL);
#endif
	return 0;
}
#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

int main(void)
{
	struct radiant_profile_fec_tx_cfg fec_cfg;
	uint16_t                  devnum = CONFIG_TRAINER_DEVICE_NUMBER;
	int                       err;
	uint64_t                  now;
#if defined(CONFIG_TRAINER_POWER_CHANNEL)
	struct radiant_profile_power_cfg pw_cfg;
#endif

#if defined(CONFIG_RADIANT_ACK_FAULTS)
	LOG_INF("RadiANT trainer: ANT+ 0x11 FE-C, equipment type 25, "
		"programmable ACK faults");
#elif defined(CONFIG_TRAINER_POWER_CHANNEL)
	LOG_INF("RadiANT trainer: ANT+ 0x11 FE-C, equipment type 25, "
		"and 0x0B Bicycle Power");
#else
	LOG_INF("RadiANT trainer: ANT+ 0x11 FE-C, equipment type 25");
#endif

	if (radiant_ant_init() != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("radiant_ant_init failed");
		return 0;
	}

	/*
	 * THE FIXTURE KEEPS ITS FIXED NUMBER, whatever the identity record
	 * says. tools/fec_ack_sweep.py and the bench recipes address this
	 * board as CONFIG_TRAINER_DEVICE_NUMBER (4244), so prj.conf turns
	 * first-boot provisioning off (ADR 0020) - and a record left in
	 * storage by an hrm_ble or treadmill image flashed on the same DK
	 * without an erase is ignored here rather than silently moving the
	 * fixture to a derived number. radiant_node_ident_boot() still runs so the
	 * boot counter behaves as on the other nodes.
	 */
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* Under api_lock: with provenance, radiant_sec_kdf() and _cmac() assert
	 * it (the shared AES key schedule is not re-entrant, and provenance's
	 * worker reaches it too), and the boot's identity derivation is a
	 * caller like any other. */
	(void)radiant_ant_provenance_locked(ident_boot_fn, &err);
#else
	err = radiant_node_ident_boot();
#endif
	if (err == 0) {
		LOG_INF("device number %u, the fixture's fixed number (an "
			"identity record is present and ignored)", devnum);
	} else {
		LOG_INF("device number %u, the fixture's fixed number (%s)",
			devnum, radiant_node_ident_strerror(err));
	}

	trainer_model_init(&model);

	memset(&fec_cfg, 0, sizeof(fec_cfg));
	/* Pages 80/81 from the product record (CONFIG_RADIANT_PRODUCT_*). The
	 * serial is the fixture's fixed device number, as before: this node
	 * deliberately ignores the identity record (above), so it has no
	 * per-unit serial to give. */
	(void)radiant_product_fill_common_id(radiant_product_get(), devnum,
					     &fec_cfg.id);
	fec_cfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TRAINER;
	/* All three, because all three are honoured: page 48 drives BASIC,
	 * page 49 ERG, pages 50/51 SIM. Declaring a mode and refusing its
	 * page is the mistake radiant_profile_fec_tx.h warns about. */
	fec_cfg.caps.capabilities = RADIANT_PROFILE_FEC_CAP_BASIC_RESISTANCE |
				    RADIANT_PROFILE_FEC_CAP_TARGET_POWER |
				    RADIANT_PROFILE_FEC_CAP_SIMULATION;
	fec_cfg.caps.max_resistance_n = TRAINER_MAX_RESISTANCE_N;
	fec_cfg.caps.max_resistance_valid = true;
	fec_cfg.metabolic = false;

	err = radiant_profile_fec_tx_init(&fec, &fec_cfg);
	if (err != 0) {
		LOG_ERR("radiant_profile_fec_tx_init: %d", err);
		return 0;
	}

	/* The device clock starts: the first tick's update covers the time
	 * from here. No energy and no legacy event before it. */
	radiant_profile_energy_init(&energy);
	now = node_clock_now();
	(void)radiant_profile_energy_start(&energy, now);
	model_ms = node_clock_ms(now);
	trainer_model_tick(&model, 0u);
	publish();

#if defined(CONFIG_TRAINER_POWER_CHANNEL)
	/* Page 0x10 alone in the rotation (a power-only sensor, Table 7-2),
	 * pages 80/81 from the same product record and serial as FE-C, no
	 * page 82 (a mains-powered trainer has no battery to report). */
	memset(&pw_cfg, 0, sizeof(pw_cfg));
	pw_cfg.id = fec_cfg.id;
	pw_cfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
	pw_cfg.n_pages = 1u;
	pw_cfg.common_82_every = 0u;
	err = radiant_profile_power_init(&pw, &pw_cfg);
	if (err != 0) {
		LOG_ERR("radiant_profile_power_init: %d", err);
		return 0;
	}
	radiant_profile_power_event(&pw, &energy, model.cadence_rpm);
#endif

	if (radiant_ant_network_address_set(ANT_NETWORK, ant_plus_key) !=
	    RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("network key");
		return 0;
	}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* Before either channel opens, so the first slot already has its client
	 * and the first acknowledged frame its intercept. */
	trainer_provenance_start(devnum);
#endif

	if (ant_master_start(FEC_CHANNEL, devnum, RADIANT_PROFILE_FEC_DEVICE_TYPE,
			     RADIANT_PROFILE_FEC_PERIOD) != 0) {
		return 0;
	}
#if defined(CONFIG_TRAINER_POWER_CHANNEL)
	/* The same device number: one device, two profiles, as a real
	 * dual-profile trainer. A receiver tells them apart by device type. */
	if (ant_master_start(PWR_CHANNEL, devnum, RADIANT_PROFILE_POWER_DEVICE_TYPE,
			     RADIANT_PROFILE_POWER_PERIOD) != 0) {
		return 0;
	}
	/* No page is written by hand: the first EVENT_TX writes the first page,
	 * as on the FE-C channel (the first slot carries the unwritten buffer,
	 * eight zero bytes). A hand-written page could race that EVENT_TX and
	 * give two radiant_profile_power_next() calls for one slot. This channel
	 * is never closed and reopened in this image (`silence` is FE-C only),
	 * so no EVENT_TX from before a close can arrive either. */
#endif

	k_work_schedule(&model_tick, K_MSEC(MODEL_TICK_MS));
	LOG_INF("transmitting: device #%u", devnum);
	return 0;
}
