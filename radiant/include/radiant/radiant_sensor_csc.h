/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sensor_csc.h - one speed/cadence snapshot drives both radios: the
 * ANT+ Bike Speed and Cadence master (radiant_profile_bsc_tx.h) and the SIG
 * Cycling Speed and Cadence Service (radiant_ble_cscs.h).
 * CONFIG_RADIANT_SENSOR_CSC. The pattern is radiant_sensor_hr's.
 *
 * WHAT IT IS. A kernel-free state machine fed by the driver's two reports -
 * `n` wheel revolutions, the newest at event time t; `n` crank revolutions,
 * the newest at t (1/1024 s, wrapping u16) - and read by both radios:
 *
 *   - ANT+: radiant_sensor_csc_bsc_wheel() / _bsc_crank() give the events to
 *     hand to radiant_profile_bsc_tx_set_wheel() / _set_crank().
 *   - BLE: radiant_sensor_csc_ble_step() is the tick's whole BLE decision: a
 *     CSC Measurement is due once a second while a collector is subscribed
 *     (the first one at once).
 *
 * THE RULES (radiant/tests/sensor states each):
 *   - The wheel count has TWO accumulators. The BLE one is the LIFETIME
 *     count, u32, wrapping at 2^32, and Set Cumulative Value replaces it
 *     (radiant_sensor_csc_set_cumulative(), also used to restore a stored
 *     count at boot). The ANT+ one is u16 and only ever advances by the
 *     revolutions reported: setting the lifetime count must not put a
 *     jump into an ANT+ receiver's revolution delta (it would read as one
 *     implausible interval).
 *   - The crank count is u16 on both radios and the same number.
 *   - Event times are the driver's, passed through unchanged; a report of 0
 *     revolutions changes nothing.
 *   - No staleness: both radios carry cumulative counts and event times, and
 *     a stopped wheel is a repeated event time, from which every receiver
 *     derives zero itself. A driver that stops reporting leaves both radios
 *     repeating the last event, which reads the same way.
 *
 * ONE CONTEXT. Every function is called from one context: the system
 * workqueue (with CONFIG_RADIANT_BLE_CSCS its Set Cumulative Value callback
 * runs there); nothing is locked. A driver that reports from an ISR or
 * another thread hops to the workqueue first (a k_work item, or a message
 * queue the workqueue drains) - never call these from the ISR. The ANT+
 * master's next() on the event thread is locked against the setters as
 * radiant_profile_bsc_tx.h describes.
 */

#ifndef RADIANT_SENSOR_CSC_H_
#define RADIANT_SENSOR_CSC_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_ble_cscs.h>
#include <radiant/radiant_profile_bsc.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The BLE notification period (CSCS: about once a second). */
#define RADIANT_SENSOR_CSC_NOTIFY_MS 1000u

struct radiant_sensor_csc {
	bool has_wheel; /* fixed at init */
	bool has_crank; /* fixed at init */

	uint32_t wheel_total; /* BLE lifetime count, settable */
	uint16_t wheel_ant;   /* ANT+ accumulator, revolutions only */
	uint16_t wheel_time;  /* 1/1024 s */
	uint16_t crank_revs;
	uint16_t crank_time;  /* 1/1024 s */

	bool notifying;
	uint32_t next_notify_ms;
};

void radiant_sensor_csc_init(struct radiant_sensor_csc *p, bool has_wheel, bool has_crank);

/* `revs` revolutions, the newest at `event_time_1024`. 0, -EINVAL (NULL),
 * -ENOTSUP (the sensor has no wheel / no crank). */
int radiant_sensor_csc_wheel(struct radiant_sensor_csc *p, uint16_t revs, uint16_t event_time_1024);
int radiant_sensor_csc_crank(struct radiant_sensor_csc *p, uint16_t revs, uint16_t event_time_1024);

/* Set Cumulative Value: the lifetime wheel count becomes `wheel_revs`; the
 * ANT+ accumulator is untouched. 0, -EINVAL, -ENOTSUP (no wheel). The shape
 * of radiant_ble_cscs_sensor.set_cumulative with `ctx` the publisher:
 * radiant_sensor_csc_set_cumulative_cb. */
int radiant_sensor_csc_set_cumulative(struct radiant_sensor_csc *p, uint32_t wheel_revs);
int radiant_sensor_csc_set_cumulative_cb(uint32_t wheel_revs, void *ctx);

uint32_t radiant_sensor_csc_wheel_total(const struct radiant_sensor_csc *p);

/* The ANT+ events (for radiant_profile_bsc_tx_set_wheel/_set_crank). */
void radiant_sensor_csc_bsc_wheel(const struct radiant_sensor_csc *p,
				  struct radiant_profile_bsc_event *ev);
void radiant_sensor_csc_bsc_crank(const struct radiant_sensor_csc *p,
				  struct radiant_profile_bsc_event *ev);

/* The CSC Measurement as it stands: wheel and crank present per the
 * sensor's capabilities. */
void radiant_sensor_csc_meas(const struct radiant_sensor_csc *p, struct radiant_ble_cscs_meas *m);

/* The tick's BLE decision. `subscribed`: a collector has notifications on
 * (without one the cadence restarts, so the next subscriber is notified at
 * once). Returns true with *m filled when a measurement is due; the caller
 * passes it to radiant_ble_cscs_notify(). */
bool radiant_sensor_csc_ble_step(struct radiant_sensor_csc *p, uint32_t now_ms, bool subscribed,
				 struct radiant_ble_cscs_meas *m);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_SENSOR_CSC_H_ */
