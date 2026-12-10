/* SPDX-License-Identifier: Apache-2.0 */
/*
 * loop_values.h - what the peripheral image injects and what the central
 * image expects to decode, shared by both images of the radiant BabbleSim
 * GATT loop tests (radiant/tests/bsim). One header, so the two sides cannot
 * drift: the peripheral feeds these numbers into the radiant_sensor_*
 * publishers and the module's service APIs, and the central compares what it
 * decodes off the air with the same numbers.
 *
 * Where the wire value is a unit conversion the module performs (RSC speed,
 * cadence, stride; WSS weight), the expected wire value is written out here
 * as a literal and the peripheral checks at start-up that the module's own
 * helper produces it, so a conversion change fails loudly on the peripheral
 * rather than as a puzzling mismatch on the central.
 */

#ifndef RADIANT_BSIM_LOOP_VALUES_H_
#define RADIANT_BSIM_LOOP_VALUES_H_

#include <stdint.h>

/* ── Test ids (bst -testid=) ─────────────────────────────────────────────── */
/* The peripheral and the central share the suffix: periph_<x> / central_<x>. */

/* ── Timing ─────────────────────────────────────────────────────────────── */

/* Each device fails itself if it has not passed by this simulated time. */
#define LOOP_WAIT_S 60
/* The peripheral's producer tick. Divides every 1 Hz notification period. */
#define LOOP_TICK_MS 100

/* ── HRS through radiant_sensor_hr ──────────────────────────────────────── */

#define LOOP_HR_BPM      142u
/* One beat every 432/1024 s: every RR-Interval the central decodes is this. */
#define LOOP_HR_RR_1024  432u
/* CONFIG_RADIANT_BLE_HRS_BODY_SENSOR_LOCATION's default (Chest). */
#define LOOP_HR_BSL      1u

/* ── CPS through radiant_sensor_power (PERIODIC) + radiant_ble_cps ──────── */

#define LOOP_CPS_POWER_W     250
#define LOOP_CPS_CADENCE_RPM 90u
/* The Feature word served: wheel, crank, energy, offset compensation. */
#define LOOP_CPS_FEATURES    0x0000028Cu /* bits 2, 3, 7, 9 */
/* Wheel revolutions before Set Cumulative Value, and the value set. The wheel
 * count does not move on its own, so the central can compare exactly. */
#define LOOP_CPS_WHEEL_START 1000u
#define LOOP_CPS_WHEEL_SET   123456u
#define LOOP_CPS_WHEEL_TIME  0x0800u
/* The raw offset the simulated driver reports for Start Offset Compensation,
 * answered asynchronously (LOOP_CPS_OFFSET_DELAY_MS after the request). */
#define LOOP_CPS_OFFSET          (-37)
#define LOOP_CPS_OFFSET_DELAY_MS 300

/* ── CSCS through radiant_sensor_csc ────────────────────────────────────── */

/* Per producer tick: two wheel revolutions, the newest at (injected wheel
 * count x 750) 1/1024 s, and one crank revolution at (crank count x 1000).
 * Before any Set Cumulative Value the central checks those identities. */
#define LOOP_CSC_WHEEL_STEP  2u
#define LOOP_CSC_WHEEL_T     750u
#define LOOP_CSC_CRANK_T     1000u
#define LOOP_CSC_WHEEL_SET   500000u
/* CSC Feature: wheel and crank, single location. */
#define LOOP_CSC_FEATURE     0x0003u

/* ── RSCS through radiant_sensor_rsc ────────────────────────────────────── */

#define LOOP_RSC_SPEED_MM_S   3000u
#define LOOP_RSC_STRIDES16    1360u   /* 85 strides/min */
/* Each producer tick: one stride over 300 mm (3 m/s for 100 ms). */
#define LOOP_RSC_STRIDE_MM    300u
/* Wire values: radiant_ble_rscs_speed_from_mm_s(3000), _cadence_from_strides16
 * (1360) (steps, not strides), _stride_cm(3000, 1360). */
#define LOOP_RSC_SPEED_256    768u
#define LOOP_RSC_CADENCE_SPM  170u
#define LOOP_RSC_STRIDE_CM    212u
/* RSC Feature from the Kconfig defaults: stride, total, walking/running. */
#define LOOP_RSC_FEATURE      0x0007u
#define LOOP_RSC_TOTAL_SET    250000u  /* 25 km in 1/10 m */

/* ── WSS ────────────────────────────────────────────────────────────────── */

#define LOOP_WSS_KG100       7250u   /* 72.50 kg */
#define LOOP_WSS_WEIGHT_SI   14500u  /* radiant_ble_wss_weight_si(7250): 0.005 kg */
#define LOOP_WSS_FEATURE     0x00000000u

/* ── FTMS records ───────────────────────────────────────────────────────── */

/* Indoor Bike Data: speed (flag bit 0 clear), cadence, distance, resistance,
 * power, heart rate, elapsed time. */
#define LOOP_IBD_FLAGS       0x0A74u
#define LOOP_IBD_SPEED       2875u    /* 28.75 km/h */
#define LOOP_IBD_CADENCE     180u     /* 90 rpm in 0.5 */
#define LOOP_IBD_DISTANCE_M  12345u
#define LOOP_IBD_RESISTANCE  (-7)     /* sint16: a negative level round-trips */
#define LOOP_IBD_POWER_W     231
#define LOOP_IBD_HR_BPM      151u
#define LOOP_IBD_ELAPSED_S   1800u

/* Treadmill Data: speed, total distance, inclination + ramp angle, heart
 * rate, elapsed time. */
#define LOOP_TMD_FLAGS       0x050Cu
#define LOOP_TMD_SPEED       1050u    /* 10.50 km/h */
#define LOOP_TMD_DISTANCE_M  4321u
#define LOOP_TMD_INCLINE     (-15)    /* -1.5 % */
#define LOOP_TMD_RAMP        (-9)     /* -0.9 degree */
#define LOOP_TMD_HR_BPM      163u
#define LOOP_TMD_ELAPSED_S   1500u

#endif /* RADIANT_BSIM_LOOP_VALUES_H_ */
