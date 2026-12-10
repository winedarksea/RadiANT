/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The peripheral image of the radiant BabbleSim GATT loop tests: every SIG
 * service the module serves (HRS, CPS, CSCS, RSCS, WSS and the FTMS machine
 * this build selects) in one GATT table, the RADIANT_BLE advertising and
 * pairing-window layers, and a producer that feeds the radiant_sensor_*
 * publishers (HR, CSC, RSC, power) and the module APIs (WSS, FTMS) with the
 * values in loop_values.h.
 *
 * The producer drives the publishers exactly as an application's tick does:
 * report into the publisher, ask it whether a notification is due
 * (radiant_sensor_*_ble_step), and hand the snapshot to the service's notify.
 * Nothing here formats a measurement; what reaches the air is the module's.
 *
 * Each test id selects which service the producer drives and what the
 * peripheral itself must have seen (a Control Point action reaching the
 * publisher, a pairing refused) before it passes. The central ends each test
 * by disconnecting; the peripheral then checks its own conditions and exits.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_ble_adv.h>
#include <radiant/radiant_ble_cps.h>
#include <radiant/radiant_ble_cscs.h>
#include <radiant/radiant_ble_ftms.h>
#include <radiant/radiant_ble_ftms_data.h>
#include <radiant/radiant_ble_hrs.h>
#include <radiant/radiant_ble_pairing.h>
#include <radiant/radiant_ble_rscs.h>
#include <radiant/radiant_ble_sc.h>
#include <radiant/radiant_ble_wss.h>
#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_sensor_csc.h>
#include <radiant/radiant_sensor_hr.h>
#include <radiant/radiant_sensor_power.h>
#include <radiant/radiant_sensor_rsc.h>

#include "loop_bst.h"

/* ── Which services the producer drives ─────────────────────────────────── */

#define DRIVE_HR   BIT(0)
#define DRIVE_CSC  BIT(1)
#define DRIVE_RSC  BIT(2)
#define DRIVE_PWR  BIT(3)
#define DRIVE_WSS  BIT(4)
#define DRIVE_FTMS BIT(5)

/* Everything the producer and the Control Point callbacks share. The
 * callbacks run on the BT RX thread (CPS, RSCS) or the system workqueue
 * (CSCS); the producer on the test's main thread. */
static K_MUTEX_DEFINE(pub_lock);

static struct radiant_sensor_hr hr;
static struct radiant_sensor_csc csc;
static struct radiant_sensor_rsc rsc;
static struct radiant_sensor_power sp;
static struct radiant_profile_energy energy;

/* What the Control Point callbacks saw. */
static atomic_t csc_set_value;   /* 0 = never called */
static atomic_t rsc_set_value;
static atomic_t cps_wheel;       /* the CPS wheel count the measurement carries */
static atomic_t cps_wheel_set;   /* 0 = never called */
static atomic_t cps_cal_done;    /* BLE calibrations reported to CPS */
static atomic_t hr_notified;
static atomic_t csc_notified;
static atomic_t pwr_notified;
static atomic_t ftms_ticks;

/* The connection, for the pass checks. */
static atomic_t connections;
static atomic_t disconnections;
static atomic_t encrypted_links;   /* security_changed with L2+ and no error */
static atomic_t encrypted_closed;  /* ... of them, while the pairing window was closed */
static atomic_t pairings_ok;
static atomic_t pairings_failed;

/* ── Connection and pairing observers ───────────────────────────────────── */

/* The newest link, referenced, for a test that drops it itself (periph_rc).
 * Connection callbacks run on one thread; the test reads it after they ran. */
static struct bt_conn *cur_conn;

static void on_connected(struct bt_conn *conn, uint8_t err)
{
	if (err == 0u) {
		if (cur_conn != NULL) {
			bt_conn_unref(cur_conn);
		}
		cur_conn = bt_conn_ref(conn);
		atomic_inc(&connections);
		printk("periph: connected\n");
	}
}

/* Set by the pairing test: what to do with the window on each disconnect. */
static void (*on_disconnect_hook)(int n);

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	int n;

	if (conn == cur_conn) {
		bt_conn_unref(cur_conn);
		cur_conn = NULL;
	}
	n = (int)atomic_inc(&disconnections) + 1;
	printk("periph: disconnected (0x%02x), #%d\n", reason, n);
	if (on_disconnect_hook != NULL) {
		on_disconnect_hook(n);
	}
}

static void on_security_changed(struct bt_conn *conn, bt_security_t level,
				enum bt_security_err err)
{
	ARG_UNUSED(conn);
	printk("periph: security level %d err %d (window %s)\n", level, err,
	       radiant_ble_pairing_window_is_open() ? "open" : "closed");
	if (err == BT_SECURITY_ERR_SUCCESS && level >= BT_SECURITY_L2) {
		atomic_inc(&encrypted_links);
		if (!radiant_ble_pairing_window_is_open()) {
			atomic_inc(&encrypted_closed);
		}
	}
}

BT_CONN_CB_DEFINE(periph_conn_cb) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
	.security_changed = on_security_changed,
};

static void on_pairing_complete(struct bt_conn *conn, bool bonded)
{
	ARG_UNUSED(conn);
	printk("periph: pairing complete (bonded %d)\n", bonded);
	atomic_inc(&pairings_ok);
}

static void on_pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
	ARG_UNUSED(conn);
	printk("periph: pairing failed (%d)\n", reason);
	atomic_inc(&pairings_failed);
}

/* A list in the host: registered beside radiant_ble_pairing.c's own. */
static struct bt_conn_auth_info_cb periph_auth_info = {
	.pairing_complete = on_pairing_complete,
	.pairing_failed = on_pairing_failed,
};

/* ── Service configuration ──────────────────────────────────────────────── */

/* CSCS: Set Cumulative Value reaches the publisher. */
static int csc_set_cumulative(uint32_t wheel_revs, void *ctx)
{
	int rc;

	k_mutex_lock(&pub_lock, K_FOREVER);
	rc = radiant_sensor_csc_set_cumulative_cb(wheel_revs, ctx);
	k_mutex_unlock(&pub_lock);
	if (rc == 0) {
		atomic_set(&csc_set_value, (atomic_val_t)wheel_revs);
	}
	printk("periph: CSCS Set Cumulative Value %u -> %d\n", wheel_revs, rc);
	return rc;
}

static const uint8_t csc_locations[] = { RADIANT_BLE_SC_LOC_REAR_WHEEL };
static const struct radiant_ble_cscs_sensor cscs_sensor = {
	.locations = csc_locations,
	.n_locations = ARRAY_SIZE(csc_locations),
	.location = RADIANT_BLE_SC_LOC_REAR_WHEEL,
	.set_cumulative = csc_set_cumulative,
	.ctx = &csc,
};

/* RSCS: Set Cumulative Value reaches the publisher's Total Distance. */
static int rsc_set_cumulative(uint32_t total_dm, void *user)
{
	ARG_UNUSED(user);
	k_mutex_lock(&pub_lock, K_FOREVER);
	radiant_sensor_rsc_set_total(&rsc, total_dm);
	k_mutex_unlock(&pub_lock);
	atomic_set(&rsc_set_value, (atomic_val_t)total_dm);
	printk("periph: RSCS Set Cumulative Value %u\n", total_dm);
	return 0;
}

static const struct radiant_ble_rscs_ops rscs_ops = {
	.set_cumulative = rsc_set_cumulative,
};

/* CPS: the wheel count is the application's (the publisher's PERIODIC mode
 * reports crank data only); offset compensation goes through the publisher's
 * one calibration seam to a simulated driver that answers later. */
static int cps_set_cumulative(uint32_t wheel_revs, void *user)
{
	ARG_UNUSED(user);
	atomic_set(&cps_wheel, (atomic_val_t)wheel_revs);
	atomic_set(&cps_wheel_set, (atomic_val_t)wheel_revs);
	printk("periph: CPS Set Cumulative Value %u\n", wheel_revs);
	return 0;
}

static uint32_t cal_token;

static void cal_answer_fn(struct k_work *w)
{
	enum radiant_sensor_power_origin o;

	ARG_UNUSED(w);
	k_mutex_lock(&pub_lock, K_FOREVER);
	o = radiant_sensor_power_cal_result(&sp, cal_token, true, (int16_t)LOOP_CPS_OFFSET);
	k_mutex_unlock(&pub_lock);
	printk("periph: driver zero offset done, routed to origin %d\n", (int)o);
}

static K_WORK_DELAYABLE_DEFINE(cal_answer, cal_answer_fn);

/* The driver hook: under pub_lock (the publisher's caller holds it). */
static int driver_zero_offset(void *user, uint32_t token)
{
	ARG_UNUSED(user);
	cal_token = token;
	(void)k_work_schedule(&cal_answer, K_MSEC(LOOP_CPS_OFFSET_DELAY_MS));
	return 0;
}

static void ble_cal_done(bool success, int16_t raw_offset, void *user)
{
	ARG_UNUSED(user);
	radiant_ble_cps_offset_done(success, raw_offset);
	atomic_inc(&cps_cal_done);
}

static uint64_t clock_now(void)
{
	return ((uint64_t)k_uptime_get() * RADIANT_PROFILE_ENERGY_HZ) / 1000u;
}

static int cps_start_offset(void *user)
{
	int rc;

	ARG_UNUSED(user);
	k_mutex_lock(&pub_lock, K_FOREVER);
	rc = radiant_sensor_power_ble_cal(&sp, clock_now());
	k_mutex_unlock(&pub_lock);
	printk("periph: CPS Start Offset Compensation -> %d\n", rc);
	return rc;
}

static const uint8_t cps_locations[] = { RADIANT_BLE_SC_LOC_LEFT_CRANK };
static const struct radiant_ble_cps_ops cps_ops = {
	.set_cumulative = cps_set_cumulative,
	.start_offset_compensation = cps_start_offset,
};

/* FTMS: a fixed data record, an idle session, every request permitted (the
 * loop tests exercise the data path, not the machine). */
#if defined(CONFIG_RADIANT_BLE_FTMS_INDOOR_BIKE)
static int ftms_encode(uint8_t *buf, size_t cap, void *ctx)
{
	const struct radiant_ble_ftms_indoor_bike_data d = {
		.flags = LOOP_IBD_FLAGS,
		.speed = LOOP_IBD_SPEED,
		.cadence = LOOP_IBD_CADENCE,
		.total_distance_m = LOOP_IBD_DISTANCE_M,
		.resistance = LOOP_IBD_RESISTANCE,
		.power_w = LOOP_IBD_POWER_W,
		.heart_rate_bpm = LOOP_IBD_HR_BPM,
		.elapsed_s = LOOP_IBD_ELAPSED_S,
	};

	ARG_UNUSED(ctx);
	return radiant_ble_ftms_indoor_bike_data_encode(&d, buf, cap);
}
#define FTMS_TYPE RADIANT_BLE_FTMS_TYPE_INDOOR_BIKE
#elif defined(CONFIG_RADIANT_BLE_FTMS_TREADMILL)
static int ftms_encode(uint8_t *buf, size_t cap, void *ctx)
{
	const struct radiant_ble_ftms_treadmill_data d = {
		.flags = LOOP_TMD_FLAGS,
		.speed = LOOP_TMD_SPEED,
		.total_distance_m = LOOP_TMD_DISTANCE_M,
		.inclination = LOOP_TMD_INCLINE,
		.ramp_angle = LOOP_TMD_RAMP,
		.heart_rate_bpm = LOOP_TMD_HR_BPM,
		.elapsed_s = LOOP_TMD_ELAPSED_S,
	};

	ARG_UNUSED(ctx);
	return radiant_ble_ftms_treadmill_data_encode(&d, buf, cap);
}
#define FTMS_TYPE RADIANT_BLE_FTMS_TYPE_TREADMILL
#endif

static void ftms_session(struct radiant_ble_ftms_session *out, void *ctx)
{
	ARG_UNUSED(ctx);
	out->run = RADIANT_BLE_FTMS_RUN_IDLE;
	out->epoch = 0u;
}

static uint32_t ftms_epoch(void *ctx)
{
	ARG_UNUSED(ctx);
	return 0u;
}

static const struct radiant_ble_ftms_machine ftms_machine = {
	.caps = {
		.passive = true,
	},
	.machine_type = FTMS_TYPE,
	.encode_data = ftms_encode,
	.session = ftms_session,
	.epoch = ftms_epoch,
};

/* ── Advertising ────────────────────────────────────────────────────────── */

static const struct bt_le_adv_param adv_param =
	BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN, BT_GAP_ADV_FAST_INT_MIN_2,
			     BT_GAP_ADV_FAST_INT_MAX_2, NULL);

static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA_BYTES(BT_DATA_UUID16_SOME, BT_UUID_16_ENCODE(BT_UUID_HRS_VAL),
		      BT_UUID_16_ENCODE(BT_UUID_CPS_VAL), BT_UUID_16_ENCODE(BT_UUID_CSC_VAL),
		      BT_UUID_16_ENCODE(BT_UUID_RSCS_VAL)),
};

/* ── Set-up ─────────────────────────────────────────────────────────────── */

/* The module's own unit conversions must produce the wire values the
 * central expects (loop_values.h). */
static void check_conversions(void)
{
	LOOP_CHECK(radiant_ble_rscs_speed_from_mm_s(LOOP_RSC_SPEED_MM_S) == LOOP_RSC_SPEED_256,
		   "RSC speed conversion moved");
	LOOP_CHECK(radiant_ble_rscs_cadence_from_strides16(LOOP_RSC_STRIDES16) ==
			   LOOP_RSC_CADENCE_SPM,
		   "RSC cadence conversion moved");
	LOOP_CHECK(radiant_ble_rscs_stride_cm(LOOP_RSC_SPEED_MM_S, LOOP_RSC_STRIDES16) ==
			   LOOP_RSC_STRIDE_CM,
		   "RSC stride conversion moved");
	LOOP_CHECK(radiant_ble_rscs_features() == LOOP_RSC_FEATURE, "RSC Feature 0x%04x",
		   radiant_ble_rscs_features());
	LOOP_CHECK(radiant_ble_wss_weight_si(LOOP_WSS_KG100) == LOOP_WSS_WEIGHT_SI,
		   "WSS weight conversion moved");
	LOOP_CHECK(CONFIG_RADIANT_BLE_HRS_BODY_SENSOR_LOCATION == LOOP_HR_BSL,
		   "Body Sensor Location");
}

static void setup(bool window_open)
{
	struct radiant_sensor_power_cfg pcfg = {
		.pw = NULL, /* a BLE-only power sensor */
		.energy = &energy,
		.mode = RADIANT_SENSOR_POWER_PERIODIC,
		.stale_ms = 3000u,
		.cal_timeout_ms = 5000u,
		.driver = { .zero_offset = driver_zero_offset },
		.ble_cal_done = ble_cal_done,
	};
	struct radiant_ble_cps_cfg cps_cfg = {
		.features = LOOP_CPS_FEATURES,
		.locations = cps_locations,
		.n_locations = ARRAY_SIZE(cps_locations),
		.location = cps_locations[0],
		.ops = &cps_ops,
	};
	int err;

	check_conversions();

	radiant_sensor_hr_init(&hr, true, 3000u);
	radiant_sensor_csc_init(&csc, true, true);
	LOOP_CHECK(radiant_sensor_rsc_init(&rsc, 3000u, 2200u) == 0, "rsc init");
	radiant_profile_energy_init(&energy);
	LOOP_CHECK(radiant_profile_energy_start(&energy, clock_now()) == 0, "energy start");
	LOOP_CHECK(radiant_sensor_power_init(&sp, &pcfg) == 0, "power init");
	atomic_set(&cps_wheel, LOOP_CPS_WHEEL_START);

	LOOP_CHECK(bt_conn_auth_info_cb_register(&periph_auth_info) == 0, "auth info cb");
	err = bt_enable(NULL);
	LOOP_CHECK(err == 0, "bt_enable %d", err);

	LOOP_CHECK(radiant_ble_cps_init(&cps_cfg) == 0, "radiant_ble_cps_init");
	LOOP_CHECK(radiant_ble_cscs_register(&cscs_sensor) == 0, "radiant_ble_cscs_register");
	LOOP_CHECK(radiant_ble_rscs_register(&rscs_ops) == 0, "radiant_ble_rscs_register");
	radiant_ble_wss_set_feature(LOOP_WSS_FEATURE);
	LOOP_CHECK(radiant_ble_ftms_register(&ftms_machine) == 0, "radiant_ble_ftms_register");

	if (window_open) {
		LOOP_CHECK(radiant_ble_pairing_window_open(RADIANT_BLE_PAIRING_WINDOW_MAX_S) == 0,
			   "window open");
	}
	LOOP_CHECK(radiant_ble_adv_init(&adv_param, ad, ARRAY_SIZE(ad), NULL, 0) == 0,
		   "radiant_ble_adv_init");
	err = radiant_ble_adv_ensure();
	LOOP_CHECK(err == 0, "radiant_ble_adv_ensure %d", err);
	printk("periph: advertising, window %s\n", window_open ? "open" : "closed");
}

/* ── The producer ───────────────────────────────────────────────────────── */

struct producer {
	uint32_t drive;
	/* HR beats. */
	uint16_t beat_seq;
	uint16_t beat_t1024;
	uint32_t beat_due_ms;
	/* CSC: injected counts, which set the event times. */
	uint32_t csc_wheel_in;
	uint32_t csc_crank_in;
	bool wss_sent;
};

static void produce_hr(struct producer *pr, uint32_t now)
{
	struct radiant_ble_hrs_meas m;
	size_t rr_sent = 0u;
	bool due;

	k_mutex_lock(&pub_lock, K_FOREVER);
	radiant_sensor_hr_rate(&hr, LOOP_HR_BPM, now);
	while ((int32_t)(now - pr->beat_due_ms) >= 0) {
		pr->beat_seq++;
		pr->beat_t1024 = (uint16_t)(pr->beat_t1024 + LOOP_HR_RR_1024);
		(void)radiant_sensor_hr_beat(&hr, pr->beat_seq, pr->beat_t1024, now);
		pr->beat_due_ms += (LOOP_HR_RR_1024 * 1000u) / 1024u;
	}
	due = radiant_sensor_hr_ble_step(&hr, now, radiant_ble_hrs_subscribed(), false, &m);
	k_mutex_unlock(&pub_lock);
	if (!due) {
		return;
	}
	/* m.rr points into the publisher: the producer is its only writer of
	 * the RR list, so it stays put until rr_consume below. */
	if (radiant_ble_hrs_notify(&m, &rr_sent) > 0) {
		k_mutex_lock(&pub_lock, K_FOREVER);
		radiant_sensor_hr_rr_consume(&hr, rr_sent);
		k_mutex_unlock(&pub_lock);
		atomic_inc(&hr_notified);
	}
}

static void produce_csc(struct producer *pr, uint32_t now)
{
	struct radiant_ble_cscs_meas m;
	bool due;

	k_mutex_lock(&pub_lock, K_FOREVER);
	pr->csc_wheel_in += LOOP_CSC_WHEEL_STEP;
	pr->csc_crank_in += 1u;
	(void)radiant_sensor_csc_wheel(&csc, LOOP_CSC_WHEEL_STEP,
				       (uint16_t)(pr->csc_wheel_in * LOOP_CSC_WHEEL_T));
	(void)radiant_sensor_csc_crank(&csc, 1u, (uint16_t)(pr->csc_crank_in * LOOP_CSC_CRANK_T));
	due = radiant_sensor_csc_ble_step(&csc, now, radiant_ble_cscs_subscribed(), &m);
	k_mutex_unlock(&pub_lock);
	if (due && radiant_ble_cscs_notify(&m) > 0) {
		atomic_inc(&csc_notified);
	}
}

static void produce_rsc(uint32_t now)
{
	struct radiant_ble_rscs_meas m;
	bool due;

	k_mutex_lock(&pub_lock, K_FOREVER);
	radiant_sensor_rsc_motion(&rsc, LOOP_RSC_SPEED_MM_S, LOOP_RSC_STRIDES16, now);
	radiant_sensor_rsc_strides(&rsc, 1u, LOOP_RSC_STRIDE_MM, now);
	due = radiant_sensor_rsc_ble_step(&rsc, now, radiant_ble_rscs_subscribed(), &m);
	k_mutex_unlock(&pub_lock);
	if (due) {
		(void)radiant_ble_rscs_notify(&m);
	}
}

static void produce_power(void)
{
	struct radiant_ble_cps_meas m;
	uint64_t now = clock_now();
	const struct radiant_sensor_power_sample s = {
		.end = now,
		.dt = (uint32_t)(((uint64_t)LOOP_TICK_MS * RADIANT_PROFILE_ENERGY_HZ) / 1000u),
		.power_w = LOOP_CPS_POWER_W,
		.cadence_rpm = LOOP_CPS_CADENCE_RPM,
	};
	bool due;

	k_mutex_lock(&pub_lock, K_FOREVER);
	(void)radiant_sensor_power_update(&sp, &s);
	(void)radiant_sensor_power_tick(&sp, now);
	due = radiant_sensor_power_ble_step(&sp, now, radiant_ble_cps_subscribed(), &m);
	k_mutex_unlock(&pub_lock);
	if (!due) {
		return;
	}
	m.wheel_present = true;
	m.wheel_revs = (uint32_t)atomic_get(&cps_wheel);
	m.wheel_time_2048 = LOOP_CPS_WHEEL_TIME;
	if (radiant_ble_cps_notify(&m) > 0) {
		atomic_inc(&pwr_notified);
	}
}

static void produce_wss(struct producer *pr)
{
	const struct radiant_ble_wss_meas m = {
		.weight = radiant_ble_wss_weight_si(LOOP_WSS_KG100),
	};

	if (!pr->wss_sent) {
		/* One stable reading, held: the module indicates it to each
		 * subscribed, encrypted collector. */
		LOOP_CHECK(radiant_ble_wss_measurement(&m) == 0, "wss measurement");
		pr->wss_sent = true;
	}
}

static void produce_ftms(uint32_t now)
{
	static uint32_t next_ms;

	if ((int32_t)(now - next_ms) >= 0) {
		next_ms = now + 1000u;
		radiant_ble_ftms_notify_data();
		atomic_inc(&ftms_ticks);
	}
}

static void producer_init(struct producer *pr, uint32_t drive)
{
	*pr = (struct producer){ .drive = drive };
	pr->beat_due_ms = k_uptime_get_32();
}

/* Run the producer until `done()`; `pr` carries over between calls. */
static void run_producer_until(struct producer *pr, bool (*done)(void))
{
	while (!done()) {
		uint32_t now = k_uptime_get_32();

		if (pr->drive & DRIVE_HR) {
			produce_hr(pr, now);
		}
		if (pr->drive & DRIVE_CSC) {
			produce_csc(pr, now);
		}
		if (pr->drive & DRIVE_RSC) {
			produce_rsc(now);
		}
		if (pr->drive & DRIVE_PWR) {
			produce_power();
		}
		if (pr->drive & DRIVE_WSS) {
			produce_wss(pr);
		}
		if (pr->drive & DRIVE_FTMS) {
			produce_ftms(now);
		}
		radiant_ble_adv_watchdog();
		k_sleep(K_MSEC(LOOP_TICK_MS));
	}
}

static int disc_target;

static bool disc_reached(void)
{
	return atomic_get(&disconnections) >= disc_target;
}

/* Run the producer until the central has disconnected `disc` times. */
static void run_producer(uint32_t drive, int disc)
{
	struct producer pr;

	producer_init(&pr, drive);
	disc_target = disc;
	run_producer_until(&pr, disc_reached);
}

/* ── Tests ──────────────────────────────────────────────────────────────── */

/* Every check passed: give the central a moment to record its own pass (it
 * passes on the same disconnect), then leave, which ends the simulation. */
static void periph_pass(const char *name)
{
	k_sleep(K_MSEC(200));
	TEST_PASS_AND_EXIT("%s", name);
}

static void test_hrs(void)
{
	TEST_START("periph_hrs");
	setup(true);
	run_producer(DRIVE_HR, 1);
	LOOP_CHECK(atomic_get(&hr_notified) >= 3, "HRS notified %ld times",
		   (long)atomic_get(&hr_notified));
	periph_pass("periph_hrs");
}

static void test_cps(void)
{
	TEST_START("periph_cps");
	setup(true);
	run_producer(DRIVE_PWR, 1);
	LOOP_CHECK(atomic_get(&cps_wheel_set) == (atomic_val_t)LOOP_CPS_WHEEL_SET,
		   "CPS Set Cumulative Value not applied (%ld)", (long)atomic_get(&cps_wheel_set));
	LOOP_CHECK(atomic_get(&cps_cal_done) == 1, "CPS offset results %ld",
		   (long)atomic_get(&cps_cal_done));
	LOOP_CHECK(sp.last_offset == LOOP_CPS_OFFSET && sp.cals == 1u,
		   "publisher offset %d after %u calibrations", sp.last_offset, sp.cals);
	periph_pass("periph_cps");
}

static void test_cscs(void)
{
	TEST_START("periph_cscs");
	setup(true);
	run_producer(DRIVE_CSC, 1);
	LOOP_CHECK(atomic_get(&csc_set_value) == (atomic_val_t)LOOP_CSC_WHEEL_SET,
		   "CSCS Set Cumulative Value not applied (%ld)", (long)atomic_get(&csc_set_value));
	periph_pass("periph_cscs");
}

static void test_rscs(void)
{
	TEST_START("periph_rscs");
	setup(true);
	run_producer(DRIVE_RSC, 1);
	LOOP_CHECK(atomic_get(&rsc_set_value) == (atomic_val_t)LOOP_RSC_TOTAL_SET,
		   "RSCS Set Cumulative Value not applied (%ld)", (long)atomic_get(&rsc_set_value));
	periph_pass("periph_rscs");
}

static void test_wss(void)
{
	TEST_START("periph_wss");
	setup(true);
	run_producer(DRIVE_WSS, 1);
	LOOP_CHECK(atomic_get(&encrypted_links) >= 1, "WSS link never encrypted");
	periph_pass("periph_wss");
}

static void test_ftms(void)
{
	TEST_START("periph_ftms");
	setup(true);
	run_producer(DRIVE_FTMS, 1);
	LOOP_CHECK(atomic_get(&ftms_ticks) >= 3, "FTMS data ticks %ld",
		   (long)atomic_get(&ftms_ticks));
	periph_pass("periph_ftms");
}

/*
 * The pairing window. The central connects three times:
 *   1. window closed: its pairing is refused;
 *   2. window opened on the first disconnect: it pairs and bonds;
 *   3. window closed again on the second disconnect: the bonded central
 *      reconnects through its filter accept list and encrypts with the
 *      stored key, no pairing.
 */
static void pairing_disconnect_hook(int n)
{
	if (n == 1) {
		LOOP_CHECK(atomic_get(&pairings_failed) >= 1 && atomic_get(&pairings_ok) == 0,
			   "connection 1: pairing failed %ld, ok %ld",
			   (long)atomic_get(&pairings_failed), (long)atomic_get(&pairings_ok));
		LOOP_CHECK(atomic_get(&encrypted_links) == 0, "connection 1 encrypted");
		(void)radiant_ble_pairing_window_open(60u);
		printk("periph: pairing window opened\n");
	} else if (n == 2) {
		LOOP_CHECK(atomic_get(&pairings_ok) == 1, "connection 2: pairings ok %ld",
			   (long)atomic_get(&pairings_ok));
		radiant_ble_pairing_window_close();
		printk("periph: pairing window closed\n");
	}
}

static void test_pairing(void)
{
	TEST_START("periph_pairing");
	on_disconnect_hook = pairing_disconnect_hook;
	setup(false);
	LOOP_CHECK(!radiant_ble_pairing_window_is_open(), "window open at boot");
	run_producer(0u, 3);
	LOOP_CHECK(atomic_get(&connections) == 3, "connections %ld",
		   (long)atomic_get(&connections));
	LOOP_CHECK(atomic_get(&pairings_ok) == 1, "pairings %ld", (long)atomic_get(&pairings_ok));
	LOOP_CHECK(atomic_get(&encrypted_closed) >= 1,
		   "the bonded reconnect never encrypted with the window closed");
	periph_pass("periph_pairing");
}

/*
 * The radiant_ble_central loop (central_rc). The module's central bonds and
 * subscribes to HRS, CPS and CSCS; once each has notified a few times this
 * side closes its window and drops the link, and the bonded central must
 * come back on its own (accept list), encrypt with the stored key and get
 * notifications again.
 */
static uint32_t rc_hr_base;

static bool rc_flowing(void)
{
	/* The central waits for 3 samples of each; the first CSC record
	 * yields no cadence (no previous event), and the 1 s interval the
	 * central moves to delays the rest, so give it ample. */
	return atomic_get(&hr_notified) >= 10 && atomic_get(&csc_notified) >= 10 &&
	       atomic_get(&pwr_notified) >= 10;
}

static bool rc_dropped(void)
{
	return atomic_get(&disconnections) >= 1;
}

static bool rc_resumed(void)
{
	return atomic_get(&connections) >= 2 && atomic_get(&encrypted_closed) >= 1 &&
	       atomic_get(&hr_notified) >= (atomic_val_t)(rc_hr_base + 3u);
}

static int64_t rc_linger_end;

static bool rc_lingered(void)
{
	return k_uptime_get() >= rc_linger_end;
}

static void test_rc(void)
{
	struct producer pr;
	int err;

	TEST_START("periph_rc");
	setup(true);
	producer_init(&pr, DRIVE_HR | DRIVE_CSC | DRIVE_PWR);
	run_producer_until(&pr, rc_flowing);
	LOOP_CHECK(atomic_get(&encrypted_links) == 1 && atomic_get(&pairings_ok) == 1,
		   "first link: encrypted %ld, pairings %ld", (long)atomic_get(&encrypted_links),
		   (long)atomic_get(&pairings_ok));

	radiant_ble_pairing_window_close();
	LOOP_CHECK(cur_conn != NULL, "no link to drop");
	err = bt_conn_disconnect(cur_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	LOOP_CHECK(err == 0, "bt_conn_disconnect %d", err);
	printk("periph: window closed, link dropped\n");
	run_producer_until(&pr, rc_dropped);
	rc_hr_base = (uint32_t)atomic_get(&hr_notified);
	run_producer_until(&pr, rc_resumed);
	LOOP_CHECK(atomic_get(&pairings_ok) == 1, "re-paired: pairings %ld",
		   (long)atomic_get(&pairings_ok));

	/* The central passes on its own count of resumed samples; keep them
	 * coming until it has, since leaving ends the simulation. */
	rc_linger_end = k_uptime_get() + 4000;
	run_producer_until(&pr, rc_lingered);
	TEST_PASS_AND_EXIT("periph_rc");
}

/*
 * central_rc_forget's two sensors (rc_forget.sh), both this image. The first
 * bonds and streams, then stops advertising (so its bond cannot bring it
 * back) and drops the link, and idles: it never exits, the second ends the
 * simulation. The second starts advertising once the first is gone, bonds,
 * and streams through the central's bond delete of the first.
 */
#define RC_SECOND_START_MS 20000
#define RC_SECOND_NOTIFIES 18

static void test_rc_first(void)
{
	struct producer pr;
	int err;

	TEST_START("periph_rc_first");
	setup(true);
	producer_init(&pr, DRIVE_HR | DRIVE_CSC | DRIVE_PWR);
	run_producer_until(&pr, rc_flowing);
	LOOP_CHECK(atomic_get(&pairings_ok) == 1, "pairings %ld", (long)atomic_get(&pairings_ok));
	LOOP_CHECK(radiant_ble_adv_suspend() == 0, "adv suspend");
	LOOP_CHECK(cur_conn != NULL, "no link to drop");
	err = bt_conn_disconnect(cur_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	LOOP_CHECK(err == 0, "bt_conn_disconnect %d", err);
	printk("periph: first sensor gone\n");
	TEST_PASS("periph_rc_first");
	k_sleep(K_FOREVER);
}

static bool rc_second_done(void)
{
	return atomic_get(&hr_notified) >= RC_SECOND_NOTIFIES;
}

static void test_rc_second(void)
{
	struct producer pr;

	TEST_START("periph_rc_second");
	k_sleep(K_MSEC(RC_SECOND_START_MS));
	setup(true);
	producer_init(&pr, DRIVE_HR | DRIVE_CSC | DRIVE_PWR);
	run_producer_until(&pr, rc_second_done);
	LOOP_CHECK(atomic_get(&pairings_ok) == 1 && atomic_get(&disconnections) == 0,
		   "pairings %ld, disconnections %ld", (long)atomic_get(&pairings_ok),
		   (long)atomic_get(&disconnections));
	periph_pass("periph_rc_second");
}

/*
 * WSS with two collectors (radiant.bsim.peripheral_two_links, two links).
 * One held reading: central A subscribes and takes it; central B subscribes
 * later while A stays subscribed and must get the same reading without a
 * new measurement (610048f3: each link's CCC write wakes delivery).
 */
static void test_wss2(void)
{
	TEST_START("periph_wss2");
	setup(true);
	run_producer(DRIVE_WSS, 2);
	LOOP_CHECK(atomic_get(&connections) == 2, "connections %ld",
		   (long)atomic_get(&connections));
	LOOP_CHECK(atomic_get(&encrypted_links) == 2, "encrypted links %ld",
		   (long)atomic_get(&encrypted_links));
	periph_pass("periph_wss2");
}

static const struct bst_test_instance periph_tests[] = {
	LOOP_TEST("periph_hrs", test_hrs),
	LOOP_TEST("periph_cps", test_cps),
	LOOP_TEST("periph_cscs", test_cscs),
	LOOP_TEST("periph_rscs", test_rscs),
	LOOP_TEST("periph_wss", test_wss),
	LOOP_TEST("periph_ftms", test_ftms),
	LOOP_TEST("periph_pairing", test_pairing),
	LOOP_TEST("periph_rc", test_rc),
	LOOP_TEST("periph_rc_first", test_rc_first),
	LOOP_TEST("periph_rc_second", test_rc_second),
	LOOP_TEST("periph_wss2", test_wss2),
	BSTEST_END_MARKER,
};

struct bst_test_list *periph_tests_install(struct bst_test_list *tests)
{
	return bst_add_tests(tests, periph_tests);
}
