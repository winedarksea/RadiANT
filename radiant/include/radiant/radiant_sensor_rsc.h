/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_sensor_rsc.h - one running snapshot drives both radios: the ANT+
 * Stride Based Speed and Distance Monitor master (radiant_profile_sdm.h, 0x7C)
 * and the SIG Running Speed and Cadence Service (radiant_ble_rscs.h).
 * CONFIG_RADIANT_SENSOR_RSC. Modelled on radiant_sensor_hr.
 *
 * WHAT IT IS. A kernel-free state machine fed by the sensor's two reports
 * and read by both radios:
 *
 *   - radiant_sensor_rsc_motion(): the instantaneous speed (mm/s) and
 *     cadence (strides/min in 1/16 - SDM's unit);
 *   - radiant_sensor_rsc_strides(): strides and the distance they covered
 *     since the last report (increments, so a lost report costs nothing
 *     already counted).
 *
 *   - ANT+: radiant_sensor_rsc_to_sdm() sets the SDM master's motion (speed,
 *     cadence, use state) and accumulators (active time, distance, strides,
 *     update latency) from the same snapshot.
 *   - BLE: radiant_sensor_rsc_ble_step() is the tick's whole BLE decision:
 *     a measurement is due once a second while a collector is subscribed;
 *     radiant_sensor_rsc_meas() is the measurement as it stands.
 *
 * THE RULES, each stated by a test in radiant/tests/sensor:
 *   - Every report refreshes the deadline (`stale_ms`) of EVERY field, not
 *     just the fields it carries: a stride-only report keeps the last
 *     motion report's speed and cadence alive for another `stale_ms`. A
 *     sensor whose two reports can fail independently must keep sending
 *     motion (0 when it has nothing) or accept that. When the deadline
 *     passes, speed and cadence are 0 on both radios and the SDM use state
 *     is INACTIVE. The accumulators never go back.
 *   - Active time (SDM page 1's time) runs only while the sensor is fresh
 *     and moving (speed > 0), charged in delivery time between calls.
 *     A DELIBERATE DEVIATION THE RECEIVER CAN SEE: the SDM profile says
 *     page 1's time starts when the SDM is powered on; this reports moving
 *     time instead, so a watch's elapsed time from this pod stops while the
 *     runner stands still, and does not match its own clock.
 *   - CADENCE IS STRIDES IN, STEPS OUT ON BLE: SDM gets the strides/min
 *     integer and 1/16 nibble, RSC gets twice that, rounded
 *     (radiant_ble_rscs_cadence_from_strides16()).
 *   - Stride length on BLE is the instantaneous one: speed / stride rate.
 *   - Total Distance (BLE, 1/10 m, 32-bit wrap) is the stride distance plus
 *     an offset that Set Cumulative Value moves (radiant_sensor_rsc_set_total()).
 *     The ANT+ SDM accumulators are NOT moved by it: a receiver differences
 *     them, and a jump would read as a sprint. Persisting the total is the
 *     GATT glue's (CONFIG_RADIANT_BLE_RSCS_PERSIST_TOTAL); seed it at boot
 *     from radiant_ble_rscs_stored_total().
 *   - Walking/running: running at or above `running_mm_s` (0 selects
 *     RADIANT_BLE_RSCS_RUNNING_MM_S).
 *
 * ONE CONTEXT. Every function here is called from one context only; nothing
 * is locked. The RSCS Control Point's set_cumulative action runs on the
 * Bluetooth RX thread: it must hand Set Cumulative Value to the publisher's
 * context (a work item, a message queue) and call
 * radiant_sensor_rsc_set_total() there, never directly.
 */

#ifndef RADIANT_SENSOR_RSC_H_
#define RADIANT_SENSOR_RSC_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_ble_rscs.h>

#ifdef __cplusplus
extern "C" {
#endif

struct radiant_profile_sdm;

/* The BLE notification period: once a second, as collectors expect. */
#define RADIANT_SENSOR_RSC_NOTIFY_MS 1000u

/* SDM update latency ceiling, 1/32 s (one byte). */
#define RADIANT_SENSOR_RSC_LATENCY_MAX 255u

struct radiant_sensor_rsc {
	uint32_t stale_ms;
	uint32_t running_mm_s;

	uint32_t speed_mm_s;       /* last reported */
	uint32_t cadence_16;       /* strides/min, 1/16 */
	bool fresh;                /* reported since the last gap */
	uint32_t deadline_ms;
	uint32_t last_report_ms;
	bool reported;             /* any report since init */

	uint32_t strides;          /* accumulated, wraps at 32 bits */
	uint64_t distance_mm;      /* accumulated */
	uint32_t total_offset_dm;  /* Set Cumulative Value's shift */

	uint32_t active_ms;        /* moving time */
	uint32_t clock_ms;         /* last time active_ms was charged */
	bool clock_valid;

	bool notifying;
	uint32_t next_notify_ms;
};

/*
 * stale_ms: a report older than this is a gap. running_mm_s: the
 * walking/running split, 0 for RADIANT_BLE_RSCS_RUNNING_MM_S.
 *
 * Returns 0, or -EINVAL (and *p untouched) for a NULL p, stale_ms == 0 (every
 * reading would be stale on arrival) or stale_ms >= 2^31 (the deadline is
 * compared across the 32-bit millisecond wrap, so it must lie within half
 * the clock's range). Nothing is clamped silently.
 */
int radiant_sensor_rsc_init(struct radiant_sensor_rsc *p, uint32_t stale_ms,
			    uint32_t running_mm_s);

/* Instantaneous speed (mm/s) and cadence (strides/min in 1/16). */
void radiant_sensor_rsc_motion(struct radiant_sensor_rsc *p, uint32_t speed_mm_s,
			       uint32_t cadence_strides_min_16, uint32_t now_ms);

/* Strides and the distance (mm) they covered since the last call. */
void radiant_sensor_rsc_strides(struct radiant_sensor_rsc *p, uint32_t strides,
				uint32_t distance_mm, uint32_t now_ms);

/* Housekeeping from the tick: charges active time and expires a stale
 * reading. Returns true when the reading went stale on this call. */
bool radiant_sensor_rsc_tick(struct radiant_sensor_rsc *p, uint32_t now_ms);

/* The values as both radios see them (0 when stale). */
uint32_t radiant_sensor_rsc_speed_mm_s(const struct radiant_sensor_rsc *p, uint32_t now_ms);
uint32_t radiant_sensor_rsc_cadence_16(const struct radiant_sensor_rsc *p, uint32_t now_ms);
/* Fresh and moving: the SDM use state. */
bool radiant_sensor_rsc_active(const struct radiant_sensor_rsc *p, uint32_t now_ms);

/* BLE Total Distance, 1/10 m, and Set Cumulative Value's setter. */
uint32_t radiant_sensor_rsc_total_dm(const struct radiant_sensor_rsc *p);
void radiant_sensor_rsc_set_total(struct radiant_sensor_rsc *p, uint32_t total_dm);

/* Moving time, ms (charged up to the last call that saw `now`). */
uint32_t radiant_sensor_rsc_active_ms(const struct radiant_sensor_rsc *p);

/* SDM update latency, 1/32 s, from the last report to now. */
uint8_t radiant_sensor_rsc_latency_32(const struct radiant_sensor_rsc *p, uint32_t now_ms);

/* Apply the snapshot to the SDM master: radiant_profile_sdm_set_motion() and
 * radiant_profile_sdm_set_accumulators(). Charges active time first. Call
 * from the context that drives the master. */
void radiant_sensor_rsc_to_sdm(struct radiant_sensor_rsc *p, uint32_t now_ms,
			       struct radiant_profile_sdm *sdm);

/* The RSC Measurement as it stands (every optional field present; the
 * encoder masks them by the Feature). */
void radiant_sensor_rsc_meas(const struct radiant_sensor_rsc *p, uint32_t now_ms,
			     struct radiant_ble_rscs_meas *m);

/*
 * The tick's BLE decision. `subscribed`: a collector has notifications on
 * (without one the cadence restarts, so the next subscriber is notified at
 * once). Returns true when a measurement is due, with *m filled.
 */
bool radiant_sensor_rsc_ble_step(struct radiant_sensor_rsc *p, uint32_t now_ms, bool subscribed,
				 struct radiant_ble_rscs_meas *m);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_SENSOR_RSC_H_ */
