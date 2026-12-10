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
 * ONE SNAPSHOT, BOTH RADIOS. The simulated driver reports to the module's
 * power publisher (radiant_sensor_power.h): a periodic report every tick in
 * TIME mode, one revolution event (event time in 1/1024 s and the
 * revolution's energy) per revolution in CRANK mode. The publisher drives the
 * ANT+ master (pages 0x10 and 0x12) and, with CONFIG_POWER_METER_BLE, the SIG
 * Cycling Power Service's snapshot (meter_ble.c) from the same report.
 *
 * ENERGY IS CREDITED IN EXACTLY ONE PLACE (docs/radiant-provenance-spec.md 12.1.8):
 * the publisher, called only from meter_update(), with P and the interval the
 * value covers - the measured time since the last update in TIME mode, the
 * revolution's own duration in CRANK mode (a coast credits nothing; the first
 * stroke after one is a baseline). Page 0x10 copies its event count and
 * accumulated power from the same accumulator.
 *
 * Calibration: one seam (radiant_sensor_power's) reached from an ANT+ page
 * 0x01 manual zero (0xAA) and from the CPS Control Point's Start Offset
 * Compensation; one at a time, the result back to whichever radio asked. The
 * simulated zero_offset() hook succeeds at once with offset 0 (nothing here
 * has a zero offset). An auto zero configuration request fails, auto zero
 * not supported. The ANT+ response goes out through the power master's own
 * schedule.
 *
 * DEVICE NUMBER. The ANT+-only builds transmit on the fixed
 * CONFIG_POWER_METER_DEVICE_NUMBER. With a node identity (ble.conf,
 * dual.conf: CONFIG_RADIANT_NODE_IDENT) the number and serial come from
 * radiant_product_unit_boot(), as apps/hrm_ble and apps/smart_trainer.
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
#include <radiant/radiant_sensor_power.h>
#include "node_clock.h"
#include "meter_idle.h"
#if defined(CONFIG_POWER_METER_BLE)
#include <radiant/radiant_ble_cps.h>
#include "meter_ble.h"
#endif
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
#include <zephyr/settings/settings.h>
#include <radiant/radiant_sensor_settings.h>
#endif
#if defined(CONFIG_POWER_METER_SIM_BUTTON)
#include <zephyr/drivers/gpio.h>
#include <hal/nrf_gpio.h>
#endif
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

/* 1/32768 s per 1/1024 s: the revolution event time's unit. */
#define TICKS_PER_1024 (NODE_CLOCK_HZ / 1024u)

/* A calibration the driver never answers fails after this long (well inside
 * the 30 s a CPS client waits for its Control Point indication). */
#define CAL_TIMEOUT_MS 10000u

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

/* The publisher both radios read (radiant_sensor_power.h). Under pw_lock,
 * like the master it drives: every report, the calibration seam (its driver
 * hook runs inside), the BLE tick. */
static struct radiant_sensor_power sp;

/* The device number and serial: the fixed Kconfig number, or the node
 * identity's (CONFIG_RADIANT_NODE_IDENT). Set once in main(). */
static uint16_t meter_devnum = CONFIG_POWER_METER_DEVICE_NUMBER;
static uint32_t meter_serial = CONFIG_POWER_METER_DEVICE_NUMBER;

/* The slowest cadence the shell takes in CRANK mode: one revolution must end before
 * CONFIG_POWER_METER_STALE_MS, or radiant_sensor_power counts it as a coast
 * (12 rpm is exactly 5 s, so 13 at the default 5000). */
#define METER_MIN_CRANK_RPM (60000u / CONFIG_POWER_METER_STALE_MS + 1u)

/* Workqueue-only. */
static enum meter_mode mode;
static uint16_t        power_w = 200u;
static uint8_t         cadence_rpm = 90u;
static uint64_t        cover_from;   /* where the next update's interval starts */
static bool            coasting;     /* CRANK: no revolution in progress */
static uint64_t        crank_wt;     /* CRANK: watt-ticks of the revolutions, total */
static int             mode_pending = -1; /* a switch waiting for the close */
static struct meter_idle idle;       /* CONFIG_POWER_METER_IDLE_SLEEP_S */
static struct meter_ride ride = {    /* what sw0 resumes */
	.power_w = METER_IDLE_DEFAULT_POWER_W,
	.cadence_rpm = METER_IDLE_DEFAULT_CADENCE_RPM,
};
/* A close for sleep is in flight, or the meter is asleep: meter_sleep_step()
 * owns the channel until the wake. */
static bool            sleep_closing;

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
/* From sw0: toggle the rider (applied on the workqueue). */
static atomic_t toggle_req = ATOMIC_INIT(0);

/*
 * Asleep: channel closed, meter_work not rescheduled. Written on the
 * workqueue; read by the shell to decide whether a command must kick the work
 * item, and by a debugger (scripts/jlink_peek.ps1 -ExtraSymbol meter_asleep)
 * in a build with no console.
 */
static atomic_t meter_asleep = ATOMIC_INIT(0);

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

/*
 * The zero_offset() hook of the simulated driver, reached through the
 * publisher's one calibration seam from either radio (under pw_lock). It
 * answers at once: success, offset 0.
 */
static int meter_zero_offset(void *user, uint32_t token)
{
	ARG_UNUSED(user);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* A triggered calibration (docs/radiant-provenance-spec.md 12.1.8, epoch
	 * rule 2): the settings latch (point 4), method 3 (manual zero),
	 * calibration state bit 5 (over the air: an unauthenticated request,
	 * ANT+ page 0x01 or the CPS Control Point alike, 12.1.4), the
	 * calibration age restarted, and an epoch bump. Ruling R77: within 10 s
	 * of the last calibration performed, the request is answered with that
	 * calibration's stored result and performs none. This simulator's
	 * result is always the same (success, data 0), so the response below
	 * IS the stored one. Recorded in CRANK mode too: the measurement state
	 * is the device's, whichever rotation it sends. */
	if (prov_glue_calibrate(RADIANT_PROFILE_PROV_CAL_MANUAL, true) == -EALREADY) {
		LOG_INF("calibration within 10 s of the last: stored result");
	}
#endif
	(void)radiant_sensor_power_cal_result(&sp, token, true, 0);
	return 0;
}

/* A page 0x01 request, acknowledged data from the display (section 14). */
static void calibration_request(const uint8_t *body)
{
	int rc;

	k_mutex_lock(&pw_lock, K_FOREVER);
	rc = radiant_sensor_power_ant_cal(&sp, body, node_clock_now());
	k_mutex_unlock(&pw_lock);
	if (rc != -EALREADY && rc != -EINVAL) {
		LOG_INF("ANT+ calibration request 0x%02x: %s (%d)", body[1],
			rc == 0 ? "zeroed" : "refused", rc);
	}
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

/* The channel is assigned: set by a successful assign, cleared by a successful
 * unassign (workqueue and boot only). meter_reopen() unassigns only an
 * assigned channel, so a reopen that failed part-way - after the unassign, or
 * between the assign and the open - starts over cleanly at the next try. */
static bool ch_assigned;

static int channel_setup(uint16_t devnum)
{
	radiant_ant_err_t rc;

	rc = radiant_ant_channel_assign(PWR_CHANNEL, RADIANT_WIRE_CHANNEL_TYPE_MASTER,
					ANT_NETWORK, 0u);
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		ch_assigned = true;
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
	(void)radiant_product_fill_common_id(radiant_product_get(), meter_serial, &cfg.id);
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
		radiant_sensor_power_set_mode(&sp, m == METER_CRANK ? RADIANT_SENSOR_POWER_CRANK
								    : RADIANT_SENSOR_POWER_PERIODIC);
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
 * The simulated meter's measurement side (docs/radiant-provenance-spec.md 12.1.4,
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
	uint16_t             devnum = meter_devnum;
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
#if defined(CONFIG_POWER_METER_BLE)
	/* The persisted CPS crank length (meter_crank_length_set()). */
	cfg.prov.fields.crank_length = (uint8_t)(meter_crank_length() -
						 RADIANT_BLE_CPS_CRANK_MIN_HALF_MM);
#endif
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
 * THE ONE PLACE THIS DEVICE CREDITS ENERGY (docs/radiant-provenance-spec.md 12.1.8):
 * the publisher, from here only. P over (now - dt, now] - a periodic report,
 * or in CRANK mode one revolution event (event time on the device clock in
 * 1/1024 s, the revolution's energy as a difference of running watt-tick
 * totals, so no rounding accumulates) - then page 0x10 copies the legacy
 * pair, page 0x12 advances, and the CPS snapshot follows. With provenance,
 * latch point 1 runs inside radiant_profile_energy_update(), through the hook
 * prov_glue_init() installed, before the update is credited (under pw_lock,
 * here). A part revolution (`revolution` false in CRANK mode: a mode switch
 * or a sleep) is a periodic report with no crank data.
 */
static void meter_update(uint64_t now, uint32_t dt, bool revolution)
{
	/* One step under pw_lock, so a reader on the radio path (EVENT_TX)
	 * never sees energy and page 0x10 from different updates. */
	k_mutex_lock(&pw_lock, K_FOREVER);
	if (mode == METER_CRANK && revolution) {
		uint64_t wt_before = crank_wt;
		struct radiant_sensor_power_rev r = {
			.now = now,
			.time_1024 = (uint16_t)(now / TICKS_PER_1024),
			.by_energy = true,
		};

		crank_wt += (uint64_t)power_w * dt;
		r.energy_mj = (uint32_t)((crank_wt * 1000u) / NODE_CLOCK_HZ -
					 (wt_before * 1000u) / NODE_CLOCK_HZ);
		(void)radiant_sensor_power_revolution(&sp, &r);
	} else {
		struct radiant_sensor_power_sample u = {
			.end = now,
			.dt = dt,
			.power_w = power_w,
			.cadence_rpm = cadence_rpm,
		};

		(void)radiant_sensor_power_update(&sp, &u);
	}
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
 * Put a closed channel back on air in `mode`: serve provenance (TIME mode),
 * unassign and set the channel up again, so the reopened channel starts from
 * the unwritten buffer (see ch_state), initialise the master, open. The tail
 * of a mode switch and the whole of a wake. A failure anywhere leaves the
 * channel closed; the next call redoes the whole setup (ch_assigned).
 */
static int meter_reopen(void)
{
	radiant_ant_err_t rc = RADIANT_WIRE_RESPONSE_NO_ERROR;

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	meter_provenance_serve(mode);
#endif
	if (ch_assigned) {
		rc = radiant_ant_channel_unassign(PWR_CHANNEL);
		if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
			ch_assigned = false;
		}
	}
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    channel_setup(meter_devnum) != 0) {
		LOG_ERR("mode %s: unassign/setup failed: %d", mode_names[mode], (int)rc);
		return -EIO;
	}
	if (master_init(mode) != 0) {
		LOG_ERR("mode %s: init failed", mode_names[mode]);
		return -EIO;
	}
	/* TIME's first update covers from cover_from on (the closing update,
	 * or the wake); a CRANK meter starts its first stroke at its next
	 * look. */
	coasting = true;
	return channel_open();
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
#endif
		if (meter_reopen() != 0) {
			return true;
		}
		LOG_INF("mode %s", mode_names[mode]);
		return false;
	}
}

/* ── Idle sleep (CONFIG_POWER_METER_IDLE_SLEEP_S) ───────────────────────── */

static bool meter_moving(enum meter_mode m)
{
	return meter_idle_moving(m == METER_CRANK, power_w, cadence_rpm);
}

static bool provenance_busy(void)
{
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	return radiant_node_provenance_tx_pending();
#else
	return false;
#endif
}

/*
 * Awake and on air: once idle long enough, credit the interval in progress
 * and start the close (as a mode switch does). Returns true if a close for
 * sleep is now in flight. A refused close leaves the channel open and the
 * meter awake; the next look tries again.
 */
static bool meter_sleep_begin(uint64_t now)
{
	radiant_ant_err_t rc;

	if (meter_idle_step(&idle, k_uptime_get_32(), meter_moving(mode), provenance_busy()) !=
	    METER_IDLE_SLEEP) {
		return false;
	}
	meter_close_interval(now);
	if (!atomic_cas(&ch_state, CH_OPEN, CH_CLOSING)) {
		return false;
	}
	rc = radiant_ant_channel_close(PWR_CHANNEL);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		atomic_set(&ch_state, CH_OPEN);
		LOG_WRN("sleep: close refused: %d; retrying", (int)rc);
		return false;
	}
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* Off air with the master it served, as at a mode switch. */
	prov_glue_unserve();
#endif
	/* Nothing ticks the publisher while asleep, so nothing would time out
	 * a calibration still in flight and every later request would be
	 * refused until wake: fail it now, to the radio that asked (its token
	 * goes stale, so a late driver answer is dropped). */
	k_mutex_lock(&pw_lock, K_FOREVER);
	(void)radiant_sensor_power_cal_cancel(&sp);
	k_mutex_unlock(&pw_lock);
	sleep_closing = true;
	LOG_INF("idle %u s: closing", (unsigned)CONFIG_POWER_METER_IDLE_SLEEP_S);
	return true;
}

/*
 * The rider moved while the channel is closed for sleep: back on air. A mode
 * switch requested meanwhile is applied here. cover_from restarts at now, so
 * the sleep is never credited as an energy interval (the close credited
 * everything before it).
 */
static void meter_wake(uint64_t now)
{
	if (mode_pending >= 0) {
		if ((enum meter_mode)mode_pending != mode) {
			mode = (enum meter_mode)mode_pending;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
			/* As at an awake switch (meter_switch_step()). */
			prov_glue_settings_event();
#endif
		}
		mode_pending = -1;
	}
	cover_from = now;
	if (meter_reopen() != 0) {
		/* Stay asleep; the next press or command tries again (no
		 * retry loop: a refusal here is not transient). */
		atomic_set(&meter_asleep, 1);
		return;
	}
	sleep_closing = false;
	atomic_set(&meter_asleep, 0);
	meter_idle_init(&idle, CONFIG_POWER_METER_IDLE_SLEEP_S, k_uptime_get_32());
	LOG_INF("awake: %s mode, %u W, %u rpm", mode_names[mode], power_w, cadence_rpm);
	(void)k_work_schedule(&meter_work, K_MSEC(TICK_MS));
}

/*
 * The channel is closed or closing for sleep. Closing: wait for
 * EVENT_CHANNEL_CLOSED, which reschedules this work at once. Closed: wake if
 * the rider moved (in the mode it will wake in), otherwise sleep - and do not
 * reschedule: nothing runs until sw0 or the shell kicks the work item.
 */
static void meter_sleep_step(uint64_t now)
{
	enum meter_mode next = mode_pending >= 0 ? (enum meter_mode)mode_pending : mode;

	if (atomic_get(&ch_state) == CH_CLOSING) {
		(void)k_work_schedule(&meter_work, K_MSEC(TICK_MS));
		return;
	}
	if (meter_moving(next)) {
		meter_wake(now);
	} else if (!atomic_get(&meter_asleep)) {
		atomic_set(&meter_asleep, 1);
		LOG_INF("asleep: channel closed; sw0 or `meter` wakes");
	}
	/*
	 * No lost wake-up. cmd_meter() posts power_req/cadence_req, then kicks
	 * only if it reads meter_asleep set. A command that posted after this
	 * run took the requests and read meter_asleep before the set above did
	 * not kick: its request is still posted, so look again. Either the
	 * shell sees the flag or this sees the request. (Not reachable with
	 * the cooperative system workqueue on one core; cheap all the same.)
	 */
	if (atomic_get(&meter_asleep) &&
	    (atomic_get(&power_req) >= 0 || atomic_get(&cadence_req) >= 0)) {
		(void)k_work_reschedule(&meter_work, K_NO_WAIT);
	}
}

static void meter_work_fn(struct k_work *w)
{
	atomic_val_t p = atomic_set(&power_req, -1);
	atomic_val_t c = atomic_set(&cadence_req, -1);
	atomic_val_t m = atomic_set(&mode_req, -1);
	uint64_t     now = node_clock_now();

	ARG_UNUSED(w);

	if (p >= 0 || c >= 0 || atomic_get(&toggle_req) != 0) {
		/*
		 * The rider is about to change (shell or sw0). Whatever it was
		 * doing, it did up to now, not up to the last update:
		 *  - TIME, on air: credit the time since the last update at the
		 *    old wattage before the new one applies. Otherwise a stop
		 *    drops the tail of the ride, and a resume credits the idle
		 *    stretch before it at the resumed wattage. (CRANK credits per
		 *    revolution at the power of the revolution's end, as a crank
		 *    sensor reports; a revolution cut short by a stop is none.)
		 *  - A moving rider moved until now: the idle count starts at the
		 *    change, not at the last sample (one look a minute at 1 rpm).
		 */
		if (mode == METER_TIME && !sleep_closing && atomic_get(&ch_state) == CH_OPEN) {
			meter_close_interval(now);
		}
		meter_idle_rider_changed(&idle, k_uptime_get_32(), meter_moving(mode));
	}
	if (p >= 0) {
		power_w = (uint16_t)p;
	}
	if (c >= 0) {
		cadence_rpm = (uint8_t)c;
	}
	if (m >= 0) {
		mode_pending = (int)m;
	}
	if ((p >= 0 || c >= 0) && meter_moving(mode_pending >= 0 ? (enum meter_mode)mode_pending
								 : mode)) {
		/* The shell's latest moving rider is what sw0 resumes. */
		ride.power_w = power_w;
		ride.cadence_rpm = cadence_rpm;
	}
	if (atomic_set(&toggle_req, 0) != 0) {
		enum meter_mode next = mode_pending >= 0 ? (enum meter_mode)mode_pending : mode;
		bool            on = meter_idle_toggle(next == METER_CRANK, &power_w,
						       &cadence_rpm, &ride);

		LOG_INF("sw0: rider %s (%u W, %u rpm)", on ? "pedalling" : "stopped", power_w,
			cadence_rpm);
	}
	{
		/* The one place the crank floor holds, whatever set the rider:
		 * the shell's check is feedback only, and sw0 may resume a slow
		 * cadence remembered in TIME mode (or a mode switch the shell
		 * raced). Slower than the floor, a revolution is a coast and
		 * nothing would move. */
		enum meter_mode next = mode_pending >= 0 ? (enum meter_mode)mode_pending : mode;

		if (next == METER_CRANK && cadence_rpm != 0u &&
		    cadence_rpm < METER_MIN_CRANK_RPM) {
			LOG_WRN("crank cadence %u rpm raised to %u (STALE_MS %d)", cadence_rpm,
				METER_MIN_CRANK_RPM, CONFIG_POWER_METER_STALE_MS);
			cadence_rpm = (uint8_t)METER_MIN_CRANK_RPM;
		}
		/* The remembered rider (ride) is left alone: a sw0 resume
		 * copies it into cadence_rpm above, in this same tick, and the
		 * floor then applies only if CRANK is what it resumes into. A
		 * stopped rider's TIME cadence survives a CRANK round trip. */
	}
	if (sleep_closing) {
		meter_sleep_step(now);
		return;
	}
	if (meter_switch_step(now)) {
		/* Mid-switch: look again soon (EVENT_CHANNEL_CLOSED also
		 * reschedules this work at once). */
		(void)k_work_schedule(&meter_work, K_MSEC(TICK_MS));
		return;
	}
	if (meter_sleep_begin(now)) {
		/* EVENT_CHANNEL_CLOSED reschedules at once; this is the
		 * fallback look. */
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
		 * not part of it - a baseline for the publisher. */
		coasting = false;
		k_mutex_lock(&pw_lock, K_FOREVER);
		radiant_sensor_power_crank_baseline(&sp, (uint16_t)(now / TICKS_PER_1024), now);
		k_mutex_unlock(&pw_lock);
	} else if (now > cover_from && now - cover_from <= UINT32_MAX) {
		/* A revolution ended: P over its own duration. */
		meter_update(now, (uint32_t)(now - cover_from), true);
	}
	cover_from = now;
	(void)k_work_schedule(&meter_work, K_USEC(60000000u / cadence_rpm));
}

/* ── The shell ──────────────────────────────────────────────────────────── */

/* Not in the battery build (lowpower.conf: CONFIG_SHELL=n), whose rider is
 * sw0 alone. */
#if defined(CONFIG_SHELL)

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

	shell_print(sh, "mode=%s power=%u W cadence=%u rpm device=#%u%s", mode_names[md], p, c,
		    meter_devnum,
		    atomic_get(&meter_asleep) ? " (asleep)" : "");
	shell_print(sh, "energy=%u J updates=%u events=%u acc_power=%u W%s",
		    (unsigned)radiant_profile_energy_joules(&en), (unsigned)en.updates,
		    en.event_count, en.acc_power_w,
		    md == METER_CRANK ? " (no provenance on a torque rotation, 12.3.12)" : "");
}

/* The mode and cadence the rider will have once pending shell requests and
 * an in-flight mode switch apply (a scheduler-locked snapshot of the
 * workqueue's values). Feedback for the shell only: meter_work enforces the
 * crank floor itself, so a race here cannot get a slow crank rider on air. */
static void meter_effective(enum meter_mode *md, long *cad)
{
	atomic_val_t m;
	atomic_val_t c;

	k_sched_lock();
	m = atomic_get(&mode_req);
	c = atomic_get(&cadence_req);
	if (m >= 0) {
		*md = (enum meter_mode)m;
	} else if (mode_pending >= 0) {
		*md = (enum meter_mode)mode_pending;
	} else {
		*md = mode;
	}
	*cad = (c >= 0) ? (long)c : (long)cadence_rpm;
	k_sched_unlock();
}

/* CRANK only: a revolution this slow outlasts the stale limit and counts as
 * a coast, so nothing would move. TIME refreshes power on its own tick and
 * takes any cadence. */
static bool meter_too_slow_for_crank(enum meter_mode md, long cad)
{
	return md == METER_CRANK && cad > 0 && cad < (long)METER_MIN_CRANK_RPM;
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
			enum meter_mode md;
			long cad;

			meter_effective(&md, &cad);
			if (meter_too_slow_for_crank(METER_CRANK, cad)) {
				shell_error(sh, "cadence %ld rpm is below crank mode's %u (STALE_MS %d)",
					    cad, METER_MIN_CRANK_RPM, CONFIG_POWER_METER_STALE_MS);
				return -EINVAL;
			}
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
			enum meter_mode md;
			long cur;

			cadence = strtol(argv[i] + 8, &end, 0);
			if (*end != '\0' || cadence < 0 || cadence > 254) {
				shell_error(sh, "cadence is 0..254 rpm");
				return -EINVAL;
			}
			meter_effective(&md, &cur);
			if (meter_too_slow_for_crank(md, cadence)) {
				shell_error(sh, "crank mode takes cadence 0 or %u..254 rpm (STALE_MS %d)",
					    METER_MIN_CRANK_RPM, CONFIG_POWER_METER_STALE_MS);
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
	if ((power >= 0 || cadence >= 0) && atomic_get(&meter_asleep)) {
		/* Asleep, nothing is scheduled: the work item applies the
		 * rider and wakes if it now moves. */
		(void)k_work_reschedule(&meter_work, K_NO_WAIT);
	}
	meter_print(sh);
	return 0;
}

SHELL_CMD_ARG_REGISTER(meter, NULL,
		       "meter [power=W] [cadence=RPM] | meter mode time|crank - the simulated rider",
		       cmd_meter, 1, 2);

#endif /* CONFIG_SHELL */

/* ── sw0 (CONFIG_POWER_METER_SIM_BUTTON) ────────────────────────────────── */

#if defined(CONFIG_POWER_METER_SIM_BUTTON)

#define BTN_QUIET_MS 30u

static const struct gpio_dt_spec sw0 = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);
static struct gpio_callback      sw0_cb;
static bool                      sw0_pressed; /* workqueue only */

/* Is sw0 in its port's sense-edge-mask (boards/sense_wake_<board>.overlay)? */
#define SW0_SENSED                                                                         \
	((DT_PROP_OR(DT_GPIO_CTLR(DT_ALIAS(sw0), gpios), sense_edge_mask, 0) &              \
	  BIT(DT_GPIO_PIN(DT_ALIAS(sw0), gpios))) != 0)

/*
 * The pin's SENSE field after set-up, for a debugger in a build with no
 * console: 0 = disabled (the edge takes a GPIOTE IN channel), 2/3 = high/low
 * (detected through SENSE and the PORT event, the low-power path). Not
 * static, so nm finds it under this name.
 */
uint32_t power_meter_sw0_sense;

/* 30 ms after the last edge: act on a settled press, once per press. */
static void sw0_settled(struct k_work *w)
{
	bool level = gpio_pin_get_dt(&sw0) > 0;

	ARG_UNUSED(w);
	if (level && !sw0_pressed) {
		sw0_pressed = true;
		atomic_set(&toggle_req, 1);
		(void)k_work_reschedule(&meter_work, K_NO_WAIT);
	} else if (!level) {
		sw0_pressed = false;
	}
}
static K_WORK_DELAYABLE_DEFINE(sw0_work, sw0_settled);

static void sw0_isr(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	(void)k_work_reschedule(&sw0_work, K_MSEC(BTN_QUIET_MS));
}

static int sw0_init(void)
{
	int err;

	if (!gpio_is_ready_dt(&sw0)) {
		return -ENODEV;
	}
	err = gpio_pin_configure_dt(&sw0, GPIO_INPUT);
	if (err != 0) {
		return err;
	}
	gpio_init_callback(&sw0_cb, sw0_isr, BIT(sw0.pin));
	err = gpio_add_callback_dt(&sw0, &sw0_cb);
	if (err != 0) {
		return err;
	}
	/* Both edges, so a release re-arms the press. With sw0 in the
	 * sense-edge-mask the driver emulates them on SENSE (flipping its
	 * polarity at each edge) and the PORT event; otherwise each is a
	 * GPIOTE IN channel event. */
	err = gpio_pin_interrupt_configure_dt(&sw0, GPIO_INT_EDGE_BOTH);
	if (err != 0) {
		return err;
	}
	power_meter_sw0_sense = (uint32_t)nrf_gpio_pin_sense_get(
		NRF_GPIO_PIN_MAP(DT_PROP(DT_GPIO_CTLR(DT_ALIAS(sw0), gpios), port), sw0.pin));
	LOG_INF("sw0: %s (SENSE=%u)",
		SW0_SENSED ? "PORT/SENSE edge, low power"
			   : "GPIOTE IN channel (not for a battery build: add sense_wake overlay)",
		(unsigned)power_meter_sw0_sense);
	return 0;
}
#endif /* CONFIG_POWER_METER_SIM_BUTTON */

#if defined(CONFIG_RADIANT_NODE_IDENT) && defined(CONFIG_RADIANT_SEC_PROVENANCE)
/* The identity boot under the port's lock, as apps/smart_trainer: provenance
 * shares the node NVM records. */
static void unit_boot_fn(void *arg)
{
	(void)radiant_product_unit_boot(CONFIG_POWER_METER_DEVICE_NUMBER, arg);
}
#endif

/* ── The Cycling Power Service's side (CONFIG_POWER_METER_BLE) ─────────── */

#if defined(CONFIG_POWER_METER_BLE)

/* The BLE tick: staleness and the calibration timeout, the 1 Hz Measurement,
 * the lifetime counters into the settings table (RAM; written on a
 * disconnect), the advertising watchdog. System workqueue, like meter_work. */
#define BLE_TICK_MS 250u

/* The persisted settings (radiant_sensor_settings, "rsens/<key>"). */
#define KEY_CRANK  "cps_crank"
#define KEY_LOC    "cps_loc"
#define KEY_REVS   "pm_revs"
#define KEY_ENERGY "pm_energy"

static uint16_t crank_half_mm = CONFIG_POWER_METER_CRANK_LENGTH_HALF_MM;
static uint8_t  sensor_location = RADIANT_BLE_SC_LOC_LEFT_CRANK;

/* The publisher's BLE result path: the Control Point indication. */
static void meter_ble_cal_done(bool success, int16_t raw_offset, void *user)
{
	ARG_UNUSED(user);
	radiant_ble_cps_offset_done(success, raw_offset);
	LOG_INF("CPS offset compensation: %s (%d)", success ? "done" : "failed", raw_offset);
}

/* Called on the BT RX thread (Control Point write), which blocks on pw_lock
 * here and in the other meter_* ops; no holder of pw_lock waits on the BT
 * host, so no cycle (review 2026-12-09). */
int meter_offset_request(void)
{
	int rc;

	k_mutex_lock(&pw_lock, K_FOREVER);
	rc = radiant_sensor_power_ble_cal(&sp, node_clock_now());
	k_mutex_unlock(&pw_lock);
	if (rc != 0) {
		LOG_INF("CPS offset compensation refused (%d)", rc);
	}
	return rc;
}

int meter_crank_length_set(uint16_t half_mm)
{
	if (!radiant_ble_cps_crank_length_valid(half_mm)) {
		return -EINVAL;
	}
	k_mutex_lock(&pw_lock, K_FOREVER);
	crank_half_mm = half_mm;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	{
		/* The settings record's crank length (12.1.5, user-set):
		 * latch point 4 and an epoch bump when it moves. */
		struct radiant_profile_prov_fields f;

		memset(&f, 0, sizeof(f));
		f.crank_length = (uint8_t)(half_mm - RADIANT_BLE_CPS_CRANK_MIN_HALF_MM);
		(void)prov_glue_change(&f, RADIANT_PROFILE_PROV_F_CRANK);
	}
#endif
	k_mutex_unlock(&pw_lock);
	LOG_INF("crank length %u.%u mm", half_mm / 2u, (half_mm % 2u) * 5u);
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
	return radiant_sensor_settings_set(KEY_CRANK, &half_mm, sizeof(half_mm));
#else
	return 0;
#endif
}

uint16_t meter_crank_length(void)
{
	return crank_half_mm;
}

int meter_location_set(uint8_t location)
{
	sensor_location = location;
	LOG_INF("sensor location %u", location);
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
	return radiant_sensor_settings_set(KEY_LOC, &location, sizeof(location));
#else
	return 0;
#endif
}

/* Stored values, before anything reports (settings_load() is ours to call:
 * no bonds here). */
static void meter_settings_restore(void)
{
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
	uint16_t half_mm;
	uint8_t  loc;
	uint32_t revs = 0u;
	uint64_t joules = 0u;
	uint32_t joules32;
	int      err;

	err = settings_subsys_init();
	if (err == 0) {
		err = settings_load_subtree("rsens");
	}
	if (err != 0) {
		LOG_WRN("sensor settings not loaded (%d): defaults", err);
		return;
	}
	if (radiant_sensor_settings_get(KEY_CRANK, &half_mm, sizeof(half_mm)) ==
		    (int)sizeof(half_mm) &&
	    radiant_ble_cps_crank_length_valid(half_mm)) {
		crank_half_mm = half_mm;
	}
	if (radiant_sensor_settings_get(KEY_LOC, &loc, sizeof(loc)) == (int)sizeof(loc)) {
		sensor_location = loc; /* meter_ble_start() checks it */
	}
	(void)radiant_sensor_settings_get(KEY_REVS, &revs, sizeof(revs));
	/* UINT64 joules; a 4-byte value is the UINT32 an earlier image wrote,
	 * taken as is (the next update rewrites it as 8). */
	err = radiant_sensor_settings_get(KEY_ENERGY, &joules, sizeof(joules));
	if (err == (int)sizeof(joules32)) {
		memcpy(&joules32, &joules, sizeof(joules32));
		joules = joules32;
	} else if (err != (int)sizeof(joules)) {
		joules = 0u;
	}
	k_mutex_lock(&pw_lock, K_FOREVER);
	radiant_sensor_power_restore(&sp, revs, joules);
	k_mutex_unlock(&pw_lock);
#endif
}

static void ble_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(ble_work, ble_work_fn);

static void ble_work_fn(struct k_work *w)
{
	struct radiant_ble_cps_meas m;
	uint64_t now = node_clock_now();
	bool     subscribed = meter_ble_subscribed();
	uint32_t revs;
	uint64_t joules;
	bool     due;

	ARG_UNUSED(w);
	k_mutex_lock(&pw_lock, K_FOREVER);
	/* Not while asleep or closing for sleep: a sleeping meter's silence
	 * is not a stale driver, and nothing may move the master then. */
	if (!sleep_closing && !atomic_get(&meter_asleep)) {
		(void)radiant_sensor_power_tick(&sp, now);
	}
	due = radiant_sensor_power_ble_step(&sp, now, subscribed, &m);
	radiant_sensor_power_lifetime(&sp, &revs, &joules);
	k_mutex_unlock(&pw_lock);

	if (due) {
		(void)meter_ble_notify(&m);
	}
#if defined(CONFIG_RADIANT_SENSOR_SETTINGS)
	/* Running values: RAM only, written when a link drops. */
	(void)radiant_sensor_settings_update(KEY_REVS, &revs, sizeof(revs));
	(void)radiant_sensor_settings_update(KEY_ENERGY, &joules, sizeof(joules));
#endif
	meter_ble_tick();
	(void)k_work_schedule(&ble_work, K_MSEC(BLE_TICK_MS));
}

#endif /* CONFIG_POWER_METER_BLE */

/* ── Boot ───────────────────────────────────────────────────────────────── */

int main(void)
{
	uint64_t now;

	mode = IS_ENABLED(CONFIG_POWER_METER_BOOT_CRANK) ? METER_CRANK : METER_TIME;
	LOG_INF("RadiANT power meter: ANT+ 0x0B Bicycle Power%s, %s mode",
		IS_ENABLED(CONFIG_POWER_METER_BLE) ? " + BLE CPS" : "", mode_names[mode]);

	if (radiant_ant_init() != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("radiant_ant_init failed");
		return 0;
	}

#if defined(CONFIG_RADIANT_NODE_IDENT)
	{
		/* Per-unit device number and serial (ADR 0009/0020). A strict
		 * build does not return until the identity boots; a
		 * development build falls back to the Kconfig number, logged. */
		struct radiant_product_unit unit;

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		(void)radiant_ant_provenance_locked(unit_boot_fn, &unit);
#else
		(void)radiant_product_unit_boot(CONFIG_POWER_METER_DEVICE_NUMBER, &unit);
#endif
		meter_devnum = unit.devnum;
		meter_serial = unit.serial;
	}
#endif

	/* The device clock starts; no energy and no legacy event before the
	 * first update. The publisher reports into the master and the
	 * accumulator from here on. */
	radiant_profile_energy_init(&energy);
	now = node_clock_now();
	(void)radiant_profile_energy_start(&energy, now);
	cover_from = now;
	coasting = true;
	{
		struct radiant_sensor_power_cfg scfg = {
			.pw = &pw,
			.energy = &energy,
			.mode = (mode == METER_CRANK) ? RADIANT_SENSOR_POWER_CRANK
						      : RADIANT_SENSOR_POWER_PERIODIC,
			.stale_ms = CONFIG_POWER_METER_STALE_MS,
			.cal_timeout_ms = CAL_TIMEOUT_MS,
			.driver = { .zero_offset = meter_zero_offset },
#if defined(CONFIG_POWER_METER_BLE)
			.ble_cal_done = meter_ble_cal_done,
#endif
		};

		if (radiant_sensor_power_init(&sp, &scfg) != 0) {
			LOG_ERR("radiant_sensor_power_init failed");
			return 0;
		}
	}
#if defined(CONFIG_POWER_METER_BLE)
	meter_settings_restore();
#endif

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
	if (channel_setup(meter_devnum) != 0 || channel_open() != 0) {
		return 0;
	}

	meter_idle_init(&idle, CONFIG_POWER_METER_IDLE_SLEEP_S, k_uptime_get_32());
	(void)k_work_schedule(&meter_work, K_MSEC(TICK_MS));
#if defined(CONFIG_POWER_METER_SIM_BUTTON)
	{
		int err = sw0_init();

		if (err != 0) {
			LOG_WRN("sw0 unavailable (%d)", err);
		}
	}
#endif
	LOG_INF("transmitting: device #%u", meter_devnum);
#if defined(CONFIG_POWER_METER_BLE)
	/* BLE after ANT+ is on the air: a controller that fails to come up
	 * leaves an ANT+-only meter, not a dead one. */
	if (meter_ble_start(meter_devnum, meter_serial, sensor_location) == 0) {
		sensor_location = radiant_ble_cps_location();
		(void)k_work_schedule(&ble_work, K_MSEC(BLE_TICK_MS));
	} else {
		LOG_ERR("BLE unavailable: ANT+ only");
	}
#endif
	return 0;
}
