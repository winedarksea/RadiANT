/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * RadiANT power meter: a simulated ANT+ Bicycle Power sensor (device type
 * 0x0B, channel period 8182/32768 s) on the RadiANT stack.
 *
 * The rider is set from the shell (`meter power=W cadence=RPM`), and the
 * sensor runs in one of two update modes (`meter mode time|crank`), which
 * are the two kinds of sensor the profile defines for these pages
 * (docs/device-profiles.md section 3.1; Rev 5.1 sections 4.1.2 and 7):
 *
 *   TIME   A power-only sensor (Table 7-2): page 0x10 alone, updated at a
 *          regular interval - 250 ms nominal, each update covering the time
 *          that really passed on the device clock. [MD_PWR_003] forbids a
 *          power-only sensor from updating event-synchronously.
 *   CRANK  An event-synchronous crank torque sensor (Table 7-3): page 0x12
 *          is the default broadcast and page 0x10 is interleaved every
 *          fourth message (the profile asks for at least one in nine,
 *          preferably one in five). One update per crank revolution: the
 *          event counts, crank ticks, accumulated period and torque advance
 *          together, and a coasting rider (cadence 0) sends no update at all,
 *          so the last pages repeat (section 10.4.1.2).
 *
 * ENERGY IS CREDITED IN EXACTLY ONE PLACE (docs/radiant-security.md 12.1.8):
 * meter_update(), with P and the interval the value covers - the measured
 * time since the last update in TIME mode, the revolution's own duration in
 * CRANK mode (a coast credits nothing; the first stroke after one credits
 * one stroke). Page 0x10 copies its event count and accumulated power from
 * the same accumulator.
 *
 * Calibration: a manual zero request (page 0x01, 0xAA) succeeds at once with
 * calibration data 0 (nothing here has a zero offset); an auto zero
 * configuration request fails, auto zero not supported. The response goes out
 * through the power master's own schedule.
 *
 * Device provenance (12.3.12; CONFIG_RADIANT_SEC_PROVENANCE, on by default
 * here, apps/power_meter/Kconfig) serves on 0x0B only in TIME mode: no
 * derivation exists for a torque rotation, and radiant_profile_power_set_ext()
 * refuses one, so in CRANK mode the meter serves nothing and a verifier's
 * probe reports "no provenance" (12.3.13). A simulated meter, class 2,
 * source "crank, single-sided doubled", negative (vouch bit 0, 12.1.4). The
 * wiring is apps/common/prov_glue.c: the intercept before the calibration
 * handling (12.3.9), the capped client installed after every
 * radiant_profile_power_init() in TIME mode, and the latch on meter_update()
 * (12.1.8 point 1), at EVENT_TX (point 2), at a calibration and at a mode
 * switch (point 4).
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>
#include <radiant/radiant_product.h>
#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_power.h>
#include "node_clock.h"
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_profile_provenance.h>
#include "prov_glue.h"
#endif

LOG_MODULE_REGISTER(power_meter, CONFIG_POWER_METER_LOG_LEVEL);

/* The public ANT+ network key - not a stack licence key. */
static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

#define ANT_NETWORK    0u
#define ANT_RF_FREQ    57u
#define ANT_TRANS_TYPE 5u
#define PWR_CHANNEL    0u

/* TIME mode's nominal update period, and how often a coasting CRANK-mode
 * meter looks at the cadence again. */
#define TICK_MS 250u

/* 1/32768 s per 1/2048 s: the crank period field's unit. */
#define TICKS_PER_PERIOD_UNIT (NODE_CLOCK_HZ / 2048u)

/* 2 x pi x 1024 x 10^6, rounded: watt-ticks to page 0x12's 1/32 N.m.
 * torque [N.m] = E / (2 pi) per revolution, E = P x dt [J] = watt-ticks /
 * 32768, so 1/32 N.m units = watt-ticks x 32 / (32768 x 2 pi)
 * = watt-ticks / (1024 x 2 pi). */
#define WT_PER_TORQUE_UNIT_E6 6433981132ull

enum meter_mode {
	METER_TIME = 0,
	METER_CRANK = 1,
};

static const char *const mode_names[] = { "time", "crank" };

/* ── State ──────────────────────────────────────────────────────────────── */

/*
 * The power master and the device's one energy accumulator. Every call into
 * the master - next(), the write and its result, the measurement update, the
 * calibration request and response, init - is made under pw_lock
 * (radiant_profile_power.h's THREADING rule), across the radiant event thread
 * (EVENT_TX, received calibration requests) and the system workqueue (the
 * updates, the mode switch). The energy accumulator is written on the
 * workqueue only, and only under pw_lock, so the radio path may read it under
 * the same lock.
 */
static struct radiant_profile_power  pw;
static struct radiant_profile_energy energy;
static K_MUTEX_DEFINE(pw_lock);

/* Workqueue-only. */
static enum meter_mode mode;
static uint16_t        power_w = 200u;
static uint8_t         cadence_rpm = 90u;
static uint64_t        cover_from;   /* where the next update's interval starts */
static bool            coasting;     /* CRANK: no revolution in progress */
static uint64_t        crank_ticks;  /* CRANK: revolution time, 1/32768 s, total */
static uint64_t        crank_wt;     /* CRANK: watt-ticks credited by revolutions */
static int             mode_pending = -1; /* a switch waiting for the close */

/*
 * The channel's state, as the EVENT_TX path sees it. EVENT_TX is acted on
 * only while CH_OPEN. A close is asynchronous: it ends at EVENT_CHANNEL_CLOSED,
 * and every EVENT_TX from before the close is delivered ahead of that event,
 * so dropping EVENT_TX from the close request until the channel is open again
 * drops exactly the stale ones. After an open, no page is written by hand:
 * the first EVENT_TX writes the first page, so there is exactly one
 * radiant_profile_power_next() per transmitted slot, never two.
 *
 * WHAT THE FIRST SLOT CARRIES. At boot, the unwritten buffer: eight zero
 * bytes, as apps/trainer's FE-C channel. A close does NOT clear the buffer
 * (only unassign does, radiant_ant.c), so a plain reopen would repeat the
 * last page written before the close - possibly a provenance page the
 * re-initialised master's cap no longer knows about (12.3.12 C1). So a mode
 * switch unassigns the channel and sets it up again before reopening, and its
 * first slot carries zeros exactly as at boot.
 * radiant/tests/api/src/test_api_sec.c's
 * test_sec_only_unassign_clears_a_masters_broadcast_buffer pins both halves
 * of that rule.
 */
enum ch_state {
	CH_CLOSED = 0,
	CH_OPEN,
	CH_CLOSING,
};
static atomic_t ch_state = ATOMIC_INIT(CH_CLOSED);

/* From the shell. -1 = no change pending. */
static atomic_t power_req = ATOMIC_INIT(-1);
static atomic_t cadence_req = ATOMIC_INIT(-1);
static atomic_t mode_req = ATOMIC_INIT(-1);

static void meter_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(meter_work, meter_work_fn);

/* ── The radio ──────────────────────────────────────────────────────────── */

/*
 * One slot: paced by EVENT_TX, so EXACTLY ONE radiant_profile_power_next() PER
 * TRANSMIT SLOT, and the write's verdict reported before the next one -
 * radiant_profile_power.h's two caller obligations (ORDERING), met here for
 * whatever client package 6b installs. One step under pw_lock.
 */
static void load_page(void)
{
	uint8_t                        body[8];
	enum radiant_profile_slot_kind kind;
	radiant_ant_err_t              rc;

	k_mutex_lock(&pw_lock, K_FOREVER);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* 12.1.8 point 2: a transmit on the serving channel (nothing while no
	 * session is open), and the client's page, fetched here so its claim
	 * inside next() never blocks. */
	prov_glue_transmit();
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

/* A page 0x01 request, acknowledged data from the display (section 14). */
static void calibration_request(const uint8_t *body)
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
			 * 12.1.8, epoch rule 2): the settings latch (point 4),
			 * then method 3 (manual zero), calibration state bit 5
			 * (over the air: an unauthenticated page from any radio,
			 * 12.1.4), the calibration age restarted, and an epoch
			 * bump; within 10 s of the last calibration performed
			 * none of that (ruling R77, below), so a request stream
			 * bumps at most once per 10 s. The one place a
			 * calibration is triggered in this image; a refused auto
			 * zero request (0xAB) and a repeat (-EALREADY) change
			 * nothing. Recorded in CRANK mode too: the measurement
			 * state is the device's, whichever rotation it sends. */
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
		LOG_INF("calibration request 0x%02x: %s", cal_id,
			cal_id == RADIANT_PROFILE_POWER_CAL_MANUAL_ZERO ? "zeroed" : "refused");
	}
	k_mutex_unlock(&pw_lock);
}

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg == NULL || msg->data == NULL) {
		return;
	}

	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE) {
		if (msg->data[0] != PWR_CHANNEL) {
			return;
		}
		if (msg->data[2] == RADIANT_WIRE_EVENT_TX &&
		    atomic_get(&ch_state) == CH_OPEN) {
			load_page();
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_CLOSED &&
			   atomic_cas(&ch_state, CH_CLOSING, CH_CLOSED)) {
			/* The close is complete: the workqueue may reopen. */
			(void)k_work_reschedule(&meter_work, K_NO_WAIT);
		}
		return;
	}

	if ((msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	     msg->id == RADIANT_WIRE_MESG_EXT_ACKNOWLEDGED_DATA_ID) &&
	    msg->len >= 9u && msg->data[0] == PWR_CHANNEL) {
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		/* 12.3.9: taken first. Not serving (CRANK mode, or not active),
		 * the intercept answers false without a lock, and a page 0xF6
		 * is not page 0x01: nothing is sent (12.3.13). */
		if (prov_glue_intercept(PWR_CHANNEL, &msg->data[1], msg->len - 1u)) {
			return;
		}
#endif
		calibration_request(&msg->data[1]);
	}
}

static int channel_setup(uint16_t devnum)
{
	radiant_ant_err_t rc;

	rc = radiant_ant_channel_assign(PWR_CHANNEL, RADIANT_WIRE_CHANNEL_TYPE_MASTER,
					ANT_NETWORK, 0u);
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_id_set(PWR_CHANNEL, devnum,
						RADIANT_PROFILE_POWER_DEVICE_TYPE, ANT_TRANS_TYPE);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_period_set(PWR_CHANNEL, RADIANT_PROFILE_POWER_PERIOD);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_radio_freq_set(PWR_CHANNEL, ANT_RF_FREQ);
	}
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("channel setup: %d", (int)rc);
		return -EIO;
	}
	return 0;
}

static int channel_open(void)
{
	radiant_ant_err_t rc;

	/* Open before the radio's first EVENT_TX can arrive, so it is not
	 * dropped; the first EVENT_TX writes the first page (see ch_state). */
	atomic_set(&ch_state, CH_OPEN);
	rc = radiant_ant_channel_open(PWR_CHANNEL);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		atomic_set(&ch_state, CH_CLOSED);
		LOG_ERR("channel open: %d", (int)rc);
		return -EIO;
	}
	return 0;
}

/* ── The master ─────────────────────────────────────────────────────────── */

/*
 * (Re)initialise the master for `m`. Only with the channel closed
 * (radiant_profile_power.h's LIFECYCLE rule). The page 0x10 pair is the energy
 * accumulator's and carries on across a switch; page 0x12's series starts
 * again, as a different sensor's would.
 *
 * An init clears any capped client, so with provenance served (TIME mode
 * only, meter_provenance_serve()) the client is installed again here, after
 * the init and under the same lock. In CRANK mode there is none:
 * radiant_profile_power_set_ext() would answer -ENOTSUP (12.3.12: no
 * derivation for a torque rotation), the meter serves no provenance, and a
 * verifier probing 0x0B reports "no provenance" (12.3.13).
 */
static int master_init(enum meter_mode m)
{
	struct radiant_profile_power_cfg cfg;
	int                              err;

	memset(&cfg, 0, sizeof(cfg));
	(void)radiant_product_fill_common_id(radiant_product_get(),
					     CONFIG_POWER_METER_DEVICE_NUMBER, &cfg.id);
	if (m == METER_TIME) {
		cfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
		cfg.n_pages = 1u;
	} else {
		cfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE;
		cfg.pages[1] = RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE;
		cfg.pages[2] = RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE;
		cfg.pages[3] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
		cfg.n_pages = 4u;
	}
	/* No page 82: nothing here has a battery to report. */
	cfg.common_82_every = 0u;

	k_mutex_lock(&pw_lock, K_FOREVER);
	err = radiant_profile_power_init(&pw, &cfg);
	if (err == 0) {
		radiant_profile_power_event(&pw, &energy, cadence_rpm);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		if (m == METER_TIME && prov_glue_serving()) {
			err = radiant_profile_power_set_ext(&pw, &prov_glue_power_ext);
			if (err != 0) {
				/* The meter still runs, serving nothing. */
				LOG_ERR("provenance: the capped client was refused (%d)", err);
				k_mutex_unlock(&pw_lock);
				prov_glue_unserve();
				return 0;
			}
		}
#endif
	}
	k_mutex_unlock(&pw_lock);
	return err;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
/*
 * The simulated meter's measurement side (docs/radiant-security.md 12.1.4,
 * 12.1.5): class 2; source 4, crank, single-sided doubled (one gain, the
 * other side unavailable); vouch bit 0, simulated, so every statement is
 * negative; reported as measured; crank length 172.5 mm, user-set as on any
 * crank meter (12.1.5); no auto-zero (its configuration request is refused);
 * no calibration yet, kept in RAM only; dev_norm unavailable. Reported-power
 * kind 0: it reports what it measures in both modes (ruling R104). The vouch
 * floor is bit 0 and the source is fixed (ruling R107). U is twice TIME
 * mode's nominal 250 ms, the margin for a late work item (provenance is
 * served only in TIME mode).
 */
static void meter_provenance_init(void)
{
	struct prov_glue_cfg cfg;
	uint16_t             devnum = CONFIG_POWER_METER_DEVICE_NUMBER;
	int                  err;

	if (radiant_node_provenance_state() != RADIANT_SEC_PROV_ACTIVE) {
		LOG_INF("provenance: not active (see `provenance status`); nothing served");
		return;
	}
	memset(&cfg, 0, sizeof(cfg));
	cfg.prov.cls = RADIANT_PROFILE_PROV_CLASS_POWER_METER;
	cfg.prov.fields.left_gain = RADIANT_PROFILE_PROV_GAIN_UNITY;
	cfg.prov.fields.right_gain = RADIANT_PROFILE_PROV_GAIN_UNAVAILABLE;
	cfg.prov.fields.crank_length = 125u; /* (172.5 mm - 110 mm) / 0.5 mm */
	cfg.prov.fields.field_status = RADIANT_PROFILE_PROV_STATUS(
		RADIANT_PROFILE_PROV_STATUS_FACTORY, RADIANT_PROFILE_PROV_STATUS_UNAVAILABLE,
		RADIANT_PROFILE_PROV_STATUS_USER);
	cfg.prov.fields.cal_method = RADIANT_PROFILE_PROV_CAL_NONE;
	cfg.prov.fields.vouch = RADIANT_PROFILE_PROV_VOUCH_SIMULATED;
	cfg.prov.vouch_floor = RADIANT_PROFILE_PROV_VOUCH_SIMULATED;
	cfg.prov.fields.source = RADIANT_PROFILE_PROV_SOURCE_CRANK_SINGLE;
	cfg.prov.source_fixed = true;
	cfg.prov.dev_norm = RADIANT_PROFILE_PROV_DEV_NORM_NONE;
	cfg.prov.cal_age_boot = RADIANT_PROFILE_PROV_CAL_AGE_NONE;
	cfg.prov.update_period = (2u * TICK_MS * NODE_CLOCK_HZ) / 1000u;
	prov_glue_firmware_id(radiant_product_get()->version,
			      RADIANT_PROFILE_PROV_VARIANT_POWER_METER, CONFIG_PROV_GLUE_BUILD_ID,
			      cfg.prov.firmware);
	/* No sibling: one channel. */
	cfg.serve_ch = PWR_CHANNEL;
	cfg.channel_id[0] = (uint8_t)devnum;
	cfg.channel_id[1] = (uint8_t)(devnum >> 8);
	cfg.channel_id[2] = RADIANT_PROFILE_POWER_DEVICE_TYPE;
	cfg.channel_id[3] = ANT_TRANS_TYPE;
	cfg.floor_t = CONFIG_RADIANT_SEC_PROVENANCE_BP_FLOOR_T;
	cfg.budget16 = CONFIG_RADIANT_SEC_PROVENANCE_BP_BUDGET;
	/* The accumulator is quiescent: the meter work is not scheduled yet. */
	err = prov_glue_init(&cfg, &energy);
	if (err != 0) {
		LOG_ERR("provenance: set-up refused (%d)", err);
	}
}

/* Serve in TIME mode, with the channel closed (before master_init(), which
 * installs the client). */
static void meter_provenance_serve(enum meter_mode m)
{
	int err;

	if (m != METER_TIME || !prov_glue_ready()) {
		return;
	}
	err = prov_glue_serve();
	if (err != 0) {
		LOG_ERR("provenance: not served (%d)", err);
	}
}

/* `prov cert <hex>`: the channel closes before the record is written
 * (12.1.8: no flash write under an open channel); the device then reboots. */
int prov_glue_app_close_channels(void)
{
	atomic_set(&ch_state, CH_CLOSING);
	(void)radiant_ant_channel_close(PWR_CHANNEL);
	return 0;
}
#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

/* ── The measurement update ─────────────────────────────────────────────── */

/*
 * THE ONE PLACE THIS DEVICE CREDITS ENERGY (docs/radiant-security.md 12.1.8):
 * P over (now - dt, now], then page 0x10 copies the legacy pair. With
 * provenance, latch point 1 runs inside radiant_profile_energy_update(),
 * through the hook prov_glue_init() installed, before the update is credited
 * (under pw_lock, here).
 */
static void meter_update(uint64_t now, uint32_t dt, bool revolution)
{
	struct radiant_profile_energy_update u = {
		.end = now,
		.dt = dt,
		.power_w = power_w,
	};

	/* The update and the pages it feeds in one step under pw_lock, so a
	 * reader on the radio path (EVENT_TX) never sees energy and page 0x10
	 * from different updates. */
	k_mutex_lock(&pw_lock, K_FOREVER);
	if (radiant_profile_energy_update(&energy, &u) != 0) {
		k_mutex_unlock(&pw_lock);
		return;
	}
	if (mode == METER_CRANK && revolution) {
		/* Page 0x12's accumulators, from the same revolution: the
		 * period field is the revolution time in 1/2048 s and the
		 * torque the revolution's energy over 2 pi. Both differences
		 * of running totals, so no rounding accumulates. */
		uint64_t ticks_before = crank_ticks;
		uint64_t wt_before = crank_wt;

		crank_ticks += dt;
		crank_wt += (uint64_t)power_w * dt;
		radiant_profile_power_torque_event(
			&pw, true,
			(uint16_t)(crank_ticks / TICKS_PER_PERIOD_UNIT -
				   ticks_before / TICKS_PER_PERIOD_UNIT),
			(uint16_t)((crank_wt * 1000000ull) / WT_PER_TORQUE_UNIT_E6 -
				   (wt_before * 1000000ull) / WT_PER_TORQUE_UNIT_E6));
	}
	radiant_profile_power_event(&pw, &energy, cadence_rpm);
	k_mutex_unlock(&pw_lock);
}

/*
 * Energy is never lost (12.1.8): before the mode changes, the interval in
 * progress is closed with an update - the time since the last TIME update, or
 * the part of the revolution in progress - at the current power. It is not a
 * revolution, so page 0x12 does not move.
 */
static void meter_close_interval(uint64_t now)
{
	bool riding = (mode == METER_TIME) || (!coasting && cadence_rpm != 0u);

	if (riding && now > cover_from && now - cover_from <= UINT32_MAX) {
		meter_update(now, (uint32_t)(now - cover_from), false);
	}
	cover_from = now;
}

/*
 * A mode switch in two steps on the workqueue: close (the interval in
 * progress credited first), then, once EVENT_CHANNEL_CLOSED has arrived,
 * re-initialise and reopen. Close and open run outside pw_lock: the event
 * thread takes pw_lock on EVENT_TX, and nothing here may wait on it while it
 * waits on us. Returns true while the switch is in progress (no update then:
 * the master is being replaced).
 */
static bool meter_switch_step(uint64_t now)
{
	radiant_ant_err_t rc;

	if (mode_pending < 0) {
		return false;
	}
	if ((enum meter_mode)mode_pending == mode && atomic_get(&ch_state) == CH_OPEN) {
		mode_pending = -1;
		return false;
	}
	switch (atomic_get(&ch_state)) {
	case CH_OPEN:
		meter_close_interval(now);
		atomic_set(&ch_state, CH_CLOSING);
		rc = radiant_ant_channel_close(PWR_CHANNEL);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
			/* The channel goes off air with the master it served:
			 * nothing queued or held for it survives
			 * (radiant_node_provenance_quiesce()), and the client
			 * goes with the next init. Served again on the reopen in
			 * TIME mode only. A refused close keeps serving, as the
			 * channel stays open with its client (below). */
			prov_glue_unserve();
		}
#endif
		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			/* The switch is abandoned and the channel stays as it
			 * was. In CRANK mode the closing update above already
			 * moved cover_from, so the next revolution is one short
			 * page 0x12 period: energy stays exact (the closing
			 * update credited the time before it), the legacy
			 * cadence reads one short revolution. Fails safe. */
			atomic_set(&ch_state, CH_OPEN);
			LOG_ERR("mode %s: close refused: %d", mode_names[mode_pending], (int)rc);
			mode_pending = -1;
			return false;
		}
		return true;
	case CH_CLOSING:
		return true;
	default: /* CH_CLOSED */
		mode = (enum meter_mode)mode_pending;
		mode_pending = -1;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		/* A switch changes how the reported watts are computed (a
		 * power-only update every 250 ms, or one per revolution) though
		 * no settings-record field moves: a settings change all the
		 * same (latch point 4, then an epoch bump), failing closed
		 * where 12.1.8's epoch rules do not name it (package 6b's G1).
		 * The interval in progress was credited at the close. */
		prov_glue_settings_event();
		meter_provenance_serve(mode);
#endif
		/* Unassign and set up again, so the reopened channel starts
		 * from the unwritten buffer (see ch_state). */
		rc = radiant_ant_channel_unassign(PWR_CHANNEL);
		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR ||
		    channel_setup(CONFIG_POWER_METER_DEVICE_NUMBER) != 0) {
			LOG_ERR("mode %s: unassign/setup failed: %d", mode_names[mode], (int)rc);
			return true;
		}
		if (master_init(mode) != 0) {
			LOG_ERR("mode %s: init failed", mode_names[mode]);
			return true;
		}
		/* TIME's first update covers from the closing update on; a
		 * CRANK meter starts its first stroke at its next look. */
		coasting = true;
		(void)channel_open();
		LOG_INF("mode %s", mode_names[mode]);
		return false;
	}
}

static void meter_work_fn(struct k_work *w)
{
	atomic_val_t p = atomic_set(&power_req, -1);
	atomic_val_t c = atomic_set(&cadence_req, -1);
	atomic_val_t m = atomic_set(&mode_req, -1);
	uint64_t     now = node_clock_now();

	ARG_UNUSED(w);

	if (p >= 0) {
		power_w = (uint16_t)p;
	}
	if (c >= 0) {
		cadence_rpm = (uint8_t)c;
	}
	if (m >= 0) {
		mode_pending = (int)m;
	}
	if (meter_switch_step(now)) {
		/* Mid-switch: look again soon (EVENT_CHANNEL_CLOSED also
		 * reschedules this work at once). */
		(void)k_work_schedule(&meter_work, K_MSEC(TICK_MS));
		return;
	}

	if (mode == METER_TIME) {
		/* A power-only sensor: an update every tick, covering the time
		 * since the last one, whatever the queue delay was. */
		if (now > cover_from && now - cover_from <= UINT32_MAX) {
			meter_update(now, (uint32_t)(now - cover_from), false);
		}
		cover_from = now;
		(void)k_work_schedule(&meter_work, K_MSEC(TICK_MS));
		return;
	}

	/* CRANK. */
	if (cadence_rpm == 0u) {
		/* Coasting: no revolution, no update, nothing credited; the
		 * last pages repeat. Look again in a while. */
		coasting = true;
		(void)k_work_schedule(&meter_work, K_MSEC(TICK_MS));
		return;
	}
	if (coasting) {
		/* The first stroke after a coast starts now: the coast is
		 * not part of it. */
		coasting = false;
	} else if (now > cover_from && now - cover_from <= UINT32_MAX) {
		/* A revolution ended: P over its own duration. */
		meter_update(now, (uint32_t)(now - cover_from), true);
	}
	cover_from = now;
	(void)k_work_schedule(&meter_work, K_USEC(60000000u / cadence_rpm));
}

/* ── The shell ──────────────────────────────────────────────────────────── */

static void meter_print(const struct shell *sh)
{
	struct radiant_profile_energy en;
	enum meter_mode               md;
	uint16_t                      p;
	uint8_t                       c;

	/* The workqueue writes these; a scheduler lock makes the copy a
	 * consistent snapshot. */
	k_sched_lock();
	en = energy;
	md = mode;
	p = power_w;
	c = cadence_rpm;
	k_sched_unlock();

	shell_print(sh, "mode=%s power=%u W cadence=%u rpm device=#%u", mode_names[md], p, c,
		    CONFIG_POWER_METER_DEVICE_NUMBER);
	shell_print(sh, "energy=%u J updates=%u events=%u acc_power=%u W%s",
		    (unsigned)radiant_profile_energy_joules(&en), (unsigned)en.updates,
		    en.event_count, en.acc_power_w,
		    md == METER_CRANK ? " (no provenance on a torque rotation, 12.3.12)" : "");
}

/* `meter [power=W] [cadence=RPM]`, `meter mode time|crank`. */
static int cmd_meter(const struct shell *sh, size_t argc, char **argv)
{
	long power = -1;
	long cadence = -1;

	if (argc == 3 && strcmp(argv[1], "mode") == 0) {
		if (strcmp(argv[2], "time") == 0) {
			atomic_set(&mode_req, METER_TIME);
		} else if (strcmp(argv[2], "crank") == 0) {
			atomic_set(&mode_req, METER_CRANK);
		} else {
			shell_error(sh, "mode is time or crank");
			return -EINVAL;
		}
		(void)k_work_reschedule(&meter_work, K_NO_WAIT);
		shell_print(sh, "MODE %s", argv[2]);
		return 0;
	}

	for (size_t i = 1; i < argc; i++) {
		char *end = NULL;

		if (strncmp(argv[i], "power=", 6) == 0) {
			power = strtol(argv[i] + 6, &end, 0);
			if (*end != '\0' || power < 0 || power > 65535) {
				shell_error(sh, "power is 0..65535 W");
				return -EINVAL;
			}
		} else if (strncmp(argv[i], "cadence=", 8) == 0) {
			cadence = strtol(argv[i] + 8, &end, 0);
			if (*end != '\0' || cadence < 0 || cadence > 254) {
				shell_error(sh, "cadence is 0..254 rpm");
				return -EINVAL;
			}
		} else {
			shell_error(sh, "expected power=W, cadence=RPM or mode time|crank");
			return -EINVAL;
		}
	}
	if (power >= 0) {
		atomic_set(&power_req, power);
	}
	if (cadence >= 0) {
		atomic_set(&cadence_req, cadence);
		/* A benign read of a workqueue flag: at worst one look early
		 * or one revolution cut short, each still credited exactly. */
		if (cadence > 0 && coasting) {
			/* A coasting crank meter starts its first stroke now
			 * rather than at its next look. */
			(void)k_work_reschedule(&meter_work, K_NO_WAIT);
		}
	}
	meter_print(sh);
	return 0;
}

SHELL_CMD_ARG_REGISTER(meter, NULL,
		       "meter [power=W] [cadence=RPM] | meter mode time|crank - the simulated rider",
		       cmd_meter, 1, 2);

/* ── Boot ───────────────────────────────────────────────────────────────── */

int main(void)
{
	uint64_t now;

	mode = IS_ENABLED(CONFIG_POWER_METER_BOOT_CRANK) ? METER_CRANK : METER_TIME;
	LOG_INF("RadiANT power meter: ANT+ 0x0B Bicycle Power, device #%u, %s mode",
		CONFIG_POWER_METER_DEVICE_NUMBER, mode_names[mode]);

	if (radiant_ant_init() != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("radiant_ant_init failed");
		return 0;
	}

	/* The device clock starts; no energy and no legacy event before the
	 * first update. */
	radiant_profile_energy_init(&energy);
	now = node_clock_now();
	(void)radiant_profile_energy_start(&energy, now);
	cover_from = now;
	coasting = true;

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* Before the master's init, which installs the client when served, and
	 * before the channel opens. */
	meter_provenance_init();
	meter_provenance_serve(mode);
#endif
	if (master_init(mode) != 0) {
		LOG_ERR("radiant_profile_power_init failed");
		return 0;
	}
	if (radiant_ant_network_address_set(ANT_NETWORK, ant_plus_key) !=
	    RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("network key");
		return 0;
	}
	if (channel_setup(CONFIG_POWER_METER_DEVICE_NUMBER) != 0 || channel_open() != 0) {
		return 0;
	}

	(void)k_work_schedule(&meter_work, K_MSEC(TICK_MS));
	LOG_INF("transmitting: device #%u", CONFIG_POWER_METER_DEVICE_NUMBER);
	return 0;
}
