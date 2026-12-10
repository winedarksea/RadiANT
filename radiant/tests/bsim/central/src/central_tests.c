/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The test central of the radiant BabbleSim GATT loop tests. Each test
 * connects to the peripheral image, discovers one service, subscribes, and
 * checks that what it decodes (radiant_ble_decode where a decoder exists) is
 * what the peripheral injected (loop_values.h). The control-point tests
 * write each procedure and check both the indicated response and its effect
 * on the following measurements.
 *
 * Every Bluetooth operation goes through loop_central.h.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/printk.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>

#include <radiant/radiant_ble_decode.h>

#include "loop_bst.h"
#include "loop_central.h"

/* Service and characteristic UUIDs (Assigned Numbers). */
#define UUID_HRS  0x180Du
#define UUID_CPS  0x1818u
#define UUID_CSCS 0x1816u
#define UUID_RSCS 0x1814u
#define UUID_WSS  0x181Du
#define UUID_FTMS 0x1826u

#define UUID_HR_BSL       0x2A38u
#define UUID_CSC_FEATURE  0x2A5Cu
#define UUID_RSC_FEATURE  0x2A54u
#define UUID_SENSOR_LOC   0x2A5Du
#define UUID_SC_CP        0x2A55u
#define UUID_CPS_FEATURE  0x2A65u
#define UUID_CPS_CP       0x2A66u
#define UUID_WSS_MEAS     0x2A9Du
#define UUID_WSS_FEATURE  0x2A9Eu

/* SC Control Point (CSCS/RSCS) and Cycling Power Control Point codes. */
#define SC_OP_SET_CUMULATIVE   0x01u
#define SC_OP_START_CAL        0x02u
#define SC_OP_RESPONSE         0x10u
#define CPS_OP_SET_CUMULATIVE  0x01u
#define CPS_OP_START_OFFSET    0x0Cu
#define CPS_OP_RESPONSE        0x20u
#define RESULT_SUCCESS         0x01u
#define RESULT_OP_NOT_SUPP     0x02u
/* "Client Characteristic Configuration descriptor improperly configured":
 * 0x81 in the SC Control Point (CSCS/RSCS), 0xFD (the CSS common code) in
 * the Cycling Power Control Point. */
#define ATT_SC_CCC_IMPROPER    0x81u
#define ATT_CPS_CCC_IMPROPER   0xFDu

#define VALUE_TIMEOUT K_SECONDS(5)

static void start(void)
{
	loop_central_init();
	(void)loop_central_connect();
}

/* The central ends each test: disconnect, pass, and idle. The peripheral
 * makes its own checks on the disconnect and exits, which ends the
 * simulation (the phy stops when a device leaves); a central that exited
 * first would end it before the peripheral had judged. */
static void finish(const char *name)
{
	loop_central_disconnect();
	TEST_PASS("%s", name);
	k_sleep(K_FOREVER);
}

static void expect_response(uint16_t cp, uint8_t rsp_op, uint8_t req_op, uint8_t result,
			    const uint8_t *params, size_t n)
{
	struct loop_value v;

	loop_central_wait_value(cp, &v, VALUE_TIMEOUT);
	LOOP_CHECK(v.len == 3u + n, "response length %u (op 0x%02x)", v.len, req_op);
	LOOP_CHECK(v.data[0] == rsp_op && v.data[1] == req_op && v.data[2] == result,
		   "response %02x %02x %02x, expected %02x %02x %02x", v.data[0], v.data[1],
		   v.data[2], rsp_op, req_op, result);
	LOOP_CHECK(n == 0u || memcmp(&v.data[3], params, n) == 0, "response parameter");
}

static uint32_t read_le(uint16_t handle, size_t n)
{
	uint8_t buf[4] = { 0 };
	size_t got = loop_central_read(handle, buf, sizeof(buf));

	LOOP_CHECK(got == n, "read 0x%04x: %u bytes, expected %u", handle, got, n);
	return sys_get_le32(buf);
}

/* ── HRS ────────────────────────────────────────────────────────────────── */

static void test_hrs(void)
{
	struct loop_svc svc;
	struct loop_value v;
	uint16_t meas;
	size_t rr_total = 0u;

	TEST_START("central_hrs");
	start();
	loop_central_discover(UUID_HRS, &svc);
	meas = loop_central_chrc(&svc, RADIANT_BLE_UUID16_HEART_RATE_MEAS);
	LOOP_CHECK(read_le(loop_central_chrc(&svc, UUID_HR_BSL), 1u) == LOOP_HR_BSL,
		   "Body Sensor Location");
	LOOP_CHECK(loop_central_subscribe(&svc, meas, BT_GATT_CCC_NOTIFY) == 0u, "subscribe");

	for (int i = 0; i < 4; i++) {
		struct radiant_ble_dec_hrs d;

		loop_central_wait_value(meas, &v, VALUE_TIMEOUT);
		LOOP_CHECK(radiant_ble_decode_hrs(v.data, v.len, &d) > 0, "decode");
		printk("central: HR %u bpm, %u RR\n", d.bpm, d.rr_count);
		LOOP_CHECK(d.bpm == LOOP_HR_BPM, "bpm %u", d.bpm);
		LOOP_CHECK(!d.bpm_uint16, "a rate under 256 is sent as UINT8");
		LOOP_CHECK(d.contact_supported && d.contact_detected, "contact status");
		LOOP_CHECK(!d.has_energy, "energy expended is never sent");
		for (size_t k = 0; k < d.rr_count; k++) {
			LOOP_CHECK(radiant_ble_dec_hrs_rr(&d, k) == LOOP_HR_RR_1024, "RR %u",
				   radiant_ble_dec_hrs_rr(&d, k));
		}
		rr_total += d.rr_count;
	}
	/* ~2.4 beats a second. The first notification carries none (the list is
	 * cleared while nobody is subscribed); the next three carry about seven. */
	LOOP_CHECK(rr_total >= 6u, "only %u RR-Intervals in four notifications", rr_total);
	finish("central_hrs");
}

/* ── CPS ────────────────────────────────────────────────────────────────── */

static void cps_meas(uint16_t meas, struct radiant_ble_dec_cps *d)
{
	struct loop_value v;

	loop_central_wait_value(meas, &v, VALUE_TIMEOUT);
	LOOP_CHECK(radiant_ble_decode_cps(v.data, v.len, d) > 0, "decode");
	printk("central: CPS %d W, wheel %u, crank %u @%u, %u kJ\n", d->power_w, d->wheel_revs,
	       d->crank_revs, d->crank_event_1024ths, d->acc_energy_kj);
	LOOP_CHECK(d->power_w == LOOP_CPS_POWER_W, "power %d", d->power_w);
	LOOP_CHECK(d->has_crank && d->has_wheel && d->has_acc_energy, "fields (flags 0x%04x)",
		   d->flags);
	LOOP_CHECK(!d->has_balance && !d->has_acc_torque, "unclaimed fields sent");
	LOOP_CHECK(d->wheel_event_2048ths == LOOP_CPS_WHEEL_TIME, "wheel time");
}

static void test_cps(void)
{
	static const uint8_t scv[] = { CPS_OP_SET_CUMULATIVE,
				       (uint8_t)LOOP_CPS_WHEEL_SET,
				       (uint8_t)(LOOP_CPS_WHEEL_SET >> 8),
				       (uint8_t)(LOOP_CPS_WHEEL_SET >> 16),
				       (uint8_t)(LOOP_CPS_WHEEL_SET >> 24) };
	static const uint8_t offset_op[] = { CPS_OP_START_OFFSET };
	const uint8_t offset_le[2] = { (uint8_t)((int16_t)LOOP_CPS_OFFSET & 0xFF),
				       (uint8_t)(((uint16_t)(int16_t)LOOP_CPS_OFFSET) >> 8) };
	struct radiant_ble_dec_cps d;
	struct loop_svc svc;
	uint16_t meas;
	uint16_t cp;
	uint16_t crank0;
	uint8_t err;

	TEST_START("central_cps");
	start();
	loop_central_discover(UUID_CPS, &svc);
	meas = loop_central_chrc(&svc, RADIANT_BLE_UUID16_CYCLING_POWER_MEAS);
	cp = loop_central_chrc(&svc, UUID_CPS_CP);
	LOOP_CHECK(read_le(loop_central_chrc(&svc, UUID_CPS_FEATURE), 4u) == LOOP_CPS_FEATURES,
		   "Cycling Power Feature");

	/* A Control Point write before its indications are on. */
	err = loop_central_write(cp, scv, sizeof(scv));
	LOOP_CHECK(err == ATT_CPS_CCC_IMPROPER, "CP write without CCC: ATT 0x%02x", err);

	LOOP_CHECK(loop_central_subscribe(&svc, meas, BT_GATT_CCC_NOTIFY) == 0u, "subscribe");
	cps_meas(meas, &d);
	LOOP_CHECK(d.wheel_revs == LOOP_CPS_WHEEL_START, "wheel before Set Cumulative %u",
		   d.wheel_revs);
	crank0 = d.crank_revs;
	cps_meas(meas, &d);
	/* 90 rpm: one and a half revolutions a second. */
	LOOP_CHECK((uint16_t)(d.crank_revs - crank0) >= 1u &&
			   (uint16_t)(d.crank_revs - crank0) <= 2u,
		   "crank revolutions %u -> %u in one second", crank0, d.crank_revs);

	LOOP_CHECK(loop_central_subscribe(&svc, cp, BT_GATT_CCC_INDICATE) == 0u, "CP subscribe");

	/* Set Cumulative Value: the response, then the measurement. */
	LOOP_CHECK(loop_central_write(cp, scv, sizeof(scv)) == 0u, "Set Cumulative write");
	expect_response(cp, CPS_OP_RESPONSE, CPS_OP_SET_CUMULATIVE, RESULT_SUCCESS, NULL, 0u);
	cps_meas(meas, &d);
	LOOP_CHECK(d.wheel_revs == LOOP_CPS_WHEEL_SET, "wheel after Set Cumulative %u",
		   d.wheel_revs);

	/* Start Offset Compensation: answered when the driver finishes,
	 * through the publisher's calibration seam, with the raw offset. */
	LOOP_CHECK(loop_central_write(cp, offset_op, sizeof(offset_op)) == 0u, "offset write");
	expect_response(cp, CPS_OP_RESPONSE, CPS_OP_START_OFFSET, RESULT_SUCCESS, offset_le, 2u);
	finish("central_cps");
}

/* ── CSCS ───────────────────────────────────────────────────────────────── */

static void csc_meas(uint16_t meas, struct radiant_ble_dec_csc *d)
{
	struct loop_value v;

	loop_central_wait_value(meas, &v, VALUE_TIMEOUT);
	LOOP_CHECK(radiant_ble_decode_csc(v.data, v.len, d) > 0, "decode");
	printk("central: CSC wheel %u @%u, crank %u @%u\n", d->wheel_revs, d->wheel_event_1024ths,
	       d->crank_revs, d->crank_event_1024ths);
	LOOP_CHECK(d->has_wheel && d->has_crank, "fields (flags 0x%02x)", d->flags);
	/* The crank count is never set: its event time stays tied to it. */
	LOOP_CHECK(d->crank_event_1024ths == (uint16_t)(d->crank_revs * LOOP_CSC_CRANK_T),
		   "crank time %u for %u revolutions", d->crank_event_1024ths, d->crank_revs);
}

static void test_cscs(void)
{
	static const uint8_t scv[] = { SC_OP_SET_CUMULATIVE,
				       (uint8_t)LOOP_CSC_WHEEL_SET,
				       (uint8_t)(LOOP_CSC_WHEEL_SET >> 8),
				       (uint8_t)(LOOP_CSC_WHEEL_SET >> 16),
				       (uint8_t)(LOOP_CSC_WHEEL_SET >> 24) };
	static const uint8_t cal[] = { SC_OP_START_CAL };
	struct radiant_ble_dec_csc d;
	struct loop_svc svc;
	uint16_t meas;
	uint16_t cp;
	uint32_t w0;
	uint8_t err;

	TEST_START("central_cscs");
	start();
	loop_central_discover(UUID_CSCS, &svc);
	meas = loop_central_chrc(&svc, RADIANT_BLE_UUID16_CSC_MEAS);
	cp = loop_central_chrc(&svc, UUID_SC_CP);
	LOOP_CHECK(read_le(loop_central_chrc(&svc, UUID_CSC_FEATURE), 2u) == LOOP_CSC_FEATURE,
		   "CSC Feature");
	LOOP_CHECK(read_le(loop_central_chrc(&svc, UUID_SENSOR_LOC), 1u) == 12u,
		   "Sensor Location (rear wheel)");

	err = loop_central_write(cp, scv, sizeof(scv));
	LOOP_CHECK(err == ATT_SC_CCC_IMPROPER, "CP write without CCC: ATT 0x%02x", err);

	LOOP_CHECK(loop_central_subscribe(&svc, meas, BT_GATT_CCC_NOTIFY) == 0u, "subscribe");
	csc_meas(meas, &d);
	w0 = d.wheel_revs;
	LOOP_CHECK(d.wheel_revs % LOOP_CSC_WHEEL_STEP == 0u &&
			   d.wheel_event_1024ths == (uint16_t)(d.wheel_revs * LOOP_CSC_WHEEL_T),
		   "wheel time %u for %u revolutions", d.wheel_event_1024ths, d.wheel_revs);
	csc_meas(meas, &d);
	/* Ten producer ticks a second, two revolutions each. */
	LOOP_CHECK(d.wheel_revs - w0 >= 18u && d.wheel_revs - w0 <= 22u,
		   "wheel %u -> %u in one second", w0, d.wheel_revs);

	LOOP_CHECK(loop_central_subscribe(&svc, cp, BT_GATT_CCC_INDICATE) == 0u, "CP subscribe");

	/* Calibration is RSCS-only: Op Code Not Supported. */
	LOOP_CHECK(loop_central_write(cp, cal, sizeof(cal)) == 0u, "calibration write");
	expect_response(cp, SC_OP_RESPONSE, SC_OP_START_CAL, RESULT_OP_NOT_SUPP, NULL, 0u);

	LOOP_CHECK(loop_central_write(cp, scv, sizeof(scv)) == 0u, "Set Cumulative write");
	expect_response(cp, SC_OP_RESPONSE, SC_OP_SET_CUMULATIVE, RESULT_SUCCESS, NULL, 0u);
	/* A measurement snapshotted just before the procedure ran can still be
	 * in flight; the one after it carries the new count. */
	for (int i = 0; i < 3; i++) {
		csc_meas(meas, &d);
		if (d.wheel_revs >= LOOP_CSC_WHEEL_SET) {
			break;
		}
	}
	LOOP_CHECK(d.wheel_revs >= LOOP_CSC_WHEEL_SET &&
			   d.wheel_revs - LOOP_CSC_WHEEL_SET <= 40u &&
			   (d.wheel_revs - LOOP_CSC_WHEEL_SET) % LOOP_CSC_WHEEL_STEP == 0u,
		   "wheel after Set Cumulative %u", d.wheel_revs);
	finish("central_cscs");
}

/* ── RSCS ───────────────────────────────────────────────────────────────── */

static void rsc_meas(uint16_t meas, struct radiant_ble_dec_rsc *d)
{
	struct loop_value v;

	loop_central_wait_value(meas, &v, VALUE_TIMEOUT);
	LOOP_CHECK(radiant_ble_decode_rsc(v.data, v.len, d) > 0, "decode");
	printk("central: RSC %u/256 m/s, %u spm, stride %u cm, total %u dm, %s\n",
	       d->speed_256ths_mps, d->cadence_spm, d->stride_cm, d->distance_dm,
	       d->running ? "running" : "walking");
	LOOP_CHECK(d->speed_256ths_mps == LOOP_RSC_SPEED_256, "speed %u", d->speed_256ths_mps);
	LOOP_CHECK(d->cadence_spm == LOOP_RSC_CADENCE_SPM, "cadence %u", d->cadence_spm);
	LOOP_CHECK(d->has_stride && d->stride_cm == LOOP_RSC_STRIDE_CM, "stride %u", d->stride_cm);
	LOOP_CHECK(d->has_distance, "no Total Distance");
	LOOP_CHECK(d->running, "3 m/s is running");
}

static void test_rscs(void)
{
	static const uint8_t scv[] = { SC_OP_SET_CUMULATIVE,
				       (uint8_t)LOOP_RSC_TOTAL_SET,
				       (uint8_t)(LOOP_RSC_TOTAL_SET >> 8),
				       (uint8_t)(LOOP_RSC_TOTAL_SET >> 16),
				       (uint8_t)(LOOP_RSC_TOTAL_SET >> 24) };
	struct radiant_ble_dec_rsc d;
	struct loop_svc svc;
	uint16_t meas;
	uint16_t cp;
	uint32_t t0;
	uint8_t err;

	TEST_START("central_rscs");
	start();
	loop_central_discover(UUID_RSCS, &svc);
	meas = loop_central_chrc(&svc, RADIANT_BLE_UUID16_RSC_MEAS);
	cp = loop_central_chrc(&svc, UUID_SC_CP);
	LOOP_CHECK(read_le(loop_central_chrc(&svc, UUID_RSC_FEATURE), 2u) == LOOP_RSC_FEATURE,
		   "RSC Feature");

	err = loop_central_write(cp, scv, sizeof(scv));
	LOOP_CHECK(err == ATT_SC_CCC_IMPROPER, "CP write without CCC: ATT 0x%02x", err);

	LOOP_CHECK(loop_central_subscribe(&svc, meas, BT_GATT_CCC_NOTIFY) == 0u, "subscribe");
	rsc_meas(meas, &d);
	t0 = d.distance_dm;
	rsc_meas(meas, &d);
	/* 3 m/s: 30 dm a second (the publisher counts 300 mm a tick). */
	LOOP_CHECK(d.distance_dm - t0 >= 27u && d.distance_dm - t0 <= 33u,
		   "total %u -> %u dm in one second", t0, d.distance_dm);

	LOOP_CHECK(loop_central_subscribe(&svc, cp, BT_GATT_CCC_INDICATE) == 0u, "CP subscribe");
	LOOP_CHECK(loop_central_write(cp, scv, sizeof(scv)) == 0u, "Set Cumulative write");
	expect_response(cp, SC_OP_RESPONSE, SC_OP_SET_CUMULATIVE, RESULT_SUCCESS, NULL, 0u);
	for (int i = 0; i < 3; i++) {
		rsc_meas(meas, &d);
		if (d.distance_dm >= LOOP_RSC_TOTAL_SET) {
			break;
		}
	}
	LOOP_CHECK(d.distance_dm >= LOOP_RSC_TOTAL_SET &&
			   d.distance_dm - LOOP_RSC_TOTAL_SET <= 70u,
		   "total after Set Cumulative %u", d.distance_dm);
	finish("central_rscs");
}

/* ── WSS ────────────────────────────────────────────────────────────────── */

static void test_wss(void)
{
	struct loop_svc svc;
	struct loop_value v;
	uint16_t meas;

	TEST_START("central_wss");
	start();
	/* The scale asks for security at connect; the CCC and the Feature
	 * need an encrypted link. */
	loop_central_wait_security(BT_SECURITY_L2);
	loop_central_discover(UUID_WSS, &svc);
	meas = loop_central_chrc(&svc, UUID_WSS_MEAS);
	LOOP_CHECK(read_le(loop_central_chrc(&svc, UUID_WSS_FEATURE), 4u) == LOOP_WSS_FEATURE,
		   "Weight Scale Feature");
	LOOP_CHECK(loop_central_subscribe(&svc, meas, BT_GATT_CCC_INDICATE) == 0u, "subscribe");

	/* No WSS decoder in radiant_ble_decode: flags (uint8), weight (uint16,
	 * 0.005 kg), nothing else for flags 0 (WSS 1.0 3.1). */
	loop_central_wait_value(meas, &v, VALUE_TIMEOUT);
	printk("central: WSS flags 0x%02x weight %u (len %u)\n", v.data[0],
	       sys_get_le16(&v.data[1]), v.len);
	LOOP_CHECK(v.len == 3u && v.data[0] == 0u, "Weight Measurement shape");
	LOOP_CHECK(sys_get_le16(&v.data[1]) == LOOP_WSS_WEIGHT_SI, "weight %u",
		   sys_get_le16(&v.data[1]));
	finish("central_wss");
}

/*
 * WSS with two collectors (wss_two.sh): A at device 0, B at device 2, both
 * this image, against the two-link peripheral. The scale holds one reading.
 * A subscribes and takes it, then stays connected and subscribed while B
 * connects, encrypts and subscribes; B must get the held reading within
 * WSS2_B_DEADLINE_MS of its CCC write, with no new measurement taken.
 */
#define WSS2_B_DELAY_MS    5000
#define WSS2_A_HOLD_MS     12000
#define WSS2_B_DEADLINE_MS 1000

static uint16_t wss2_discover(struct loop_svc *svc)
{
	loop_central_wait_security(BT_SECURITY_L2);
	loop_central_discover(UUID_WSS, svc);
	return loop_central_chrc(svc, UUID_WSS_MEAS);
}

static void wss2_check(const struct loop_value *v, const char *who)
{
	printk("central %s: WSS weight %u (len %u)\n", who, sys_get_le16(&v->data[1]), v->len);
	LOOP_CHECK(v->len == 3u && sys_get_le16(&v->data[1]) == LOOP_WSS_WEIGHT_SI,
		   "%s: Weight Measurement", who);
}

static void test_wss2_a(void)
{
	struct loop_svc svc;
	struct loop_value v;
	uint16_t meas;
	int repeats = 0;
	int64_t end;

	TEST_START("central_wss2_a");
	start();
	meas = wss2_discover(&svc);
	LOOP_CHECK(loop_central_subscribe(&svc, meas, BT_GATT_CCC_INDICATE) == 0u, "subscribe");
	loop_central_wait_value(meas, &v, VALUE_TIMEOUT);
	wss2_check(&v, "A");

	/* Stay connected and subscribed while B arrives. Repeats on this link
	 * are counted for the log only. */
	end = k_uptime_get() + WSS2_A_HOLD_MS;
	while (k_uptime_get() < end) {
		if (loop_central_try_value(&v, K_MSEC(LOOP_TICK_MS)) && v.handle == meas) {
			repeats++;
		}
	}
	printk("central A: %d repeat indications while B subscribed\n", repeats);
	finish("central_wss2_a");
}

static void test_wss2_b(void)
{
	struct loop_svc svc;
	struct loop_value v;
	uint16_t meas;
	int64_t t0;
	int64_t took;

	TEST_START("central_wss2_b");
	k_sleep(K_MSEC(WSS2_B_DELAY_MS));
	start();
	meas = wss2_discover(&svc);
	t0 = k_uptime_get();
	LOOP_CHECK(loop_central_subscribe(&svc, meas, BT_GATT_CCC_INDICATE) == 0u, "subscribe");
	loop_central_wait_value(meas, &v, K_MSEC(WSS2_B_DEADLINE_MS));
	took = k_uptime_get() - t0;
	printk("central B: held reading %lld ms after the CCC write\n", (long long)took);
	wss2_check(&v, "B");
	LOOP_CHECK(took <= WSS2_B_DEADLINE_MS, "B waited %lld ms", (long long)took);
	finish("central_wss2_b");
}

/* ── FTMS ───────────────────────────────────────────────────────────────── */

static void test_ftms_bike(void)
{
	struct loop_svc svc;
	struct loop_value v;
	uint16_t data;

	TEST_START("central_ftms_bike");
	start();
	loop_central_discover(UUID_FTMS, &svc);
	data = loop_central_chrc(&svc, RADIANT_BLE_UUID16_INDOOR_BIKE_DATA);
	LOOP_CHECK(loop_central_subscribe(&svc, data, BT_GATT_CCC_NOTIFY) == 0u, "subscribe");
	for (int i = 0; i < 3; i++) {
		struct radiant_ble_dec_ftms_bike d;

		loop_central_wait_value(data, &v, VALUE_TIMEOUT);
		LOOP_CHECK(radiant_ble_decode_ftms_bike(v.data, v.len, &d) > 0, "decode");
		printk("central: IBD flags 0x%04x %u cKph %u hrpm %u m res %d %d W\n", d.flags,
		       d.speed_centi_kph, d.cadence_half_rpm, d.distance_m, d.resistance,
		       d.power_w);
		LOOP_CHECK(d.flags == LOOP_IBD_FLAGS, "flags 0x%04x", d.flags);
		LOOP_CHECK(d.has_speed && d.speed_centi_kph == LOOP_IBD_SPEED, "speed");
		LOOP_CHECK(d.has_cadence && d.cadence_half_rpm == LOOP_IBD_CADENCE, "cadence");
		LOOP_CHECK(d.has_distance && d.distance_m == LOOP_IBD_DISTANCE_M, "distance");
		LOOP_CHECK(d.has_resistance && d.resistance == LOOP_IBD_RESISTANCE, "resistance %d",
			   d.resistance);
		LOOP_CHECK(d.has_power && d.power_w == LOOP_IBD_POWER_W, "power");
		LOOP_CHECK(d.has_heart_rate && d.heart_rate_bpm == LOOP_IBD_HR_BPM, "heart rate");
		LOOP_CHECK(d.has_elapsed && d.elapsed_s == LOOP_IBD_ELAPSED_S, "elapsed");
		LOOP_CHECK(!d.has_avg_speed && !d.has_avg_cadence && !d.has_avg_power &&
				   !d.has_energy && !d.has_met && !d.has_remaining,
			   "unflagged fields decoded");
	}
	finish("central_ftms_bike");
}

static void test_ftms_treadmill(void)
{
	struct loop_svc svc;
	struct loop_value v;
	uint16_t data;

	TEST_START("central_ftms_treadmill");
	start();
	loop_central_discover(UUID_FTMS, &svc);
	data = loop_central_chrc(&svc, RADIANT_BLE_UUID16_TREADMILL_DATA);
	LOOP_CHECK(loop_central_subscribe(&svc, data, BT_GATT_CCC_NOTIFY) == 0u, "subscribe");
	for (int i = 0; i < 3; i++) {
		struct radiant_ble_dec_ftms_treadmill d;

		loop_central_wait_value(data, &v, VALUE_TIMEOUT);
		LOOP_CHECK(radiant_ble_decode_ftms_treadmill(v.data, v.len, &d) > 0, "decode");
		printk("central: TMD flags 0x%04x %u cKph %u m incl %d ramp %d\n", d.flags,
		       d.speed_centi_kph, d.distance_m, d.inclination_tenth_pct,
		       d.ramp_angle_tenth_deg);
		LOOP_CHECK(d.flags == LOOP_TMD_FLAGS, "flags 0x%04x", d.flags);
		LOOP_CHECK(d.has_speed && d.speed_centi_kph == LOOP_TMD_SPEED, "speed");
		LOOP_CHECK(d.has_distance && d.distance_m == LOOP_TMD_DISTANCE_M, "distance");
		LOOP_CHECK(d.has_inclination && d.inclination_tenth_pct == LOOP_TMD_INCLINE &&
				   d.ramp_angle_tenth_deg == LOOP_TMD_RAMP,
			   "inclination");
		LOOP_CHECK(d.has_heart_rate && d.heart_rate_bpm == LOOP_TMD_HR_BPM, "heart rate");
		LOOP_CHECK(d.has_elapsed && d.elapsed_s == LOOP_TMD_ELAPSED_S, "elapsed");
		LOOP_CHECK(!d.has_avg_speed && !d.has_elevation && !d.has_pace &&
				   !d.has_avg_pace && !d.has_energy && !d.has_met &&
				   !d.has_remaining && !d.has_force_power,
			   "unflagged fields decoded");
	}
	finish("central_ftms_treadmill");
}

/* ── Pairing window and bonded reconnect ────────────────────────────────── */

static void test_pairing(void)
{
	enum bt_security_err err;
	bt_addr_le_t peer;

	TEST_START("central_pairing");
	loop_central_init();

	/* 1. The window is closed: a new bond is refused. */
	peer = loop_central_connect();
	/* The peripheral's pairing_accept answers PAIR_NOT_ALLOWED, which SMP
	 * carries as Pairing Failed 0x08 Unspecified Reason (Zephyr
	 * smp_err_get()); the central sees UNSPECIFIED. The peripheral checks
	 * the refusal was its window's. */
	err = loop_central_secure(BT_SECURITY_L2);
	LOOP_CHECK(err == BT_SECURITY_ERR_UNSPECIFIED,
		   "pairing with the window closed: err %d, expected UNSPECIFIED", err);
	loop_central_disconnect();

	/* 2. The peripheral opened its window on that disconnect: bond. */
	(void)loop_central_connect();
	err = loop_central_secure(BT_SECURITY_L2);
	LOOP_CHECK(err == BT_SECURITY_ERR_SUCCESS, "pairing with the window open: err %d", err);
	loop_central_disconnect();

	/* 3. Window closed again. The bonded peer comes back through the
	 * controller's filter accept list and encrypts with the stored key. */
	loop_central_connect_auto(&peer);
	err = loop_central_secure(BT_SECURITY_L2);
	LOOP_CHECK(err == BT_SECURITY_ERR_SUCCESS, "bonded reconnect: err %d", err);
	finish("central_pairing");
}

static const struct bst_test_instance central_tests[] = {
	LOOP_TEST("central_hrs", test_hrs),
	LOOP_TEST("central_cps", test_cps),
	LOOP_TEST("central_cscs", test_cscs),
	LOOP_TEST("central_rscs", test_rscs),
	LOOP_TEST("central_wss", test_wss),
	LOOP_TEST("central_ftms_bike", test_ftms_bike),
	LOOP_TEST("central_ftms_treadmill", test_ftms_treadmill),
	LOOP_TEST("central_pairing", test_pairing),
	LOOP_TEST("central_wss2_a", test_wss2_a),
	LOOP_TEST("central_wss2_b", test_wss2_b),
	BSTEST_END_MARKER,
};

struct bst_test_list *central_tests_install(struct bst_test_list *tests)
{
	return bst_add_tests(tests, central_tests);
}
