/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_bsc_adapter.h - ANT+ Bike Speed and Cadence (0x79 combined, 0x7A
 * cadence, 0x7B speed) onto the sample bus.
 *
 * Provenance: radiant_profile_bsc.h (this project's own calculator); field
 * table in docs/radiant-bridge.md section 3.1. No reference-design code.
 *
 * Every sink picks its own fields: Matter maps none of these types and drops
 * them silently, MQTT/rules/liveness take what they want. Cadence uses the
 * existing FREQUENCY vocabulary (Hz, exp -3 = mHz; 90 rpm = 1500 mHz) rather
 * than a new rpm unit.
 *
 * Accumulators are published as running totals, never per-message deltas
 * (radiant_bridge.h's RADIANT_SAMPLE_ACCUMULATING contract), and they only
 * grow by intervals the calculator accepted as plausible: a sensor that
 * resets its counters, or a gap past the 64 s event-time wrap, costs one
 * interval of revolutions instead of adding a wrapped jump to the distance.
 */

#ifndef RADIANT_BSC_ADAPTER_H_
#define RADIANT_BSC_ADAPTER_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_bridge.h>
#include <radiant/radiant_profile_bsc.h>

#ifdef __cplusplus
extern "C" {
#endif

/* field_id assignments within one BSC source (field_id stability: see
 * radiant_common_adapter.h). 0x02 is deliberately unused: radiant_naming.c
 * keys suffixes on (field type, field id), and (DURATION, 0x02) is already
 * "Beat Time" for heart rate. */
#define RADIANT_BSC_FIELD_CADENCE       0x00u /* 0x1F frequency, mHz, instantaneous */
#define RADIANT_BSC_FIELD_CRANK_REVS    0x01u /* 0x35 revolutions, accumulating */
#define RADIANT_BSC_FIELD_SPEED         0x03u /* 0x16 speed, mm/s, instantaneous */
#define RADIANT_BSC_FIELD_WHEEL_REVS    0x04u /* 0x35 revolutions, accumulating */
#define RADIANT_BSC_FIELD_DISTANCE      0x05u /* 0x34 distance, mm, accumulating */
#define RADIANT_BSC_FIELD_SPEED_TIME_MS 0x06u /* 0x37 duration, ms, accumulating */
#define RADIANT_BSC_FIELD_CAD_TIME_MS   0x07u /* 0x37 duration, ms, accumulating */

/* A 700x25c road wheel. Callers with the real circumference pass it. */
#define RADIANT_BSC_WHEEL_MM_DEFAULT 2105u

struct radiant_bsc_half {
	struct radiant_profile_bsc_calc calc;
	bool     seen;      /* at least one frame decoded */
	uint64_t acc_revs;  /* accepted revolutions, running total */
	uint64_t acc_1024;  /* accepted event time, 1/1024 s, running total */
};

struct radiant_bsc_adapter {
	struct radiant_bsc_half cad;
	struct radiant_bsc_half spd;
	uint16_t wheel_mm;
};

/* wheel_mm 0 means RADIANT_BSC_WHEEL_MM_DEFAULT. stale_ms is the
 * calculator's (0 = its default). */
void radiant_bsc_adapter_init(struct radiant_bsc_adapter *a, uint16_t wheel_mm,
			      uint32_t stale_ms);

/*
 * Decode one message and post records via radiant_bridge_post(). Safe from a
 * radio ISR. `body8` is the full 8-byte payload, `t_us` the t_sync it was
 * heard at. Each entry point posts only the fields of the sensor it names;
 * the combined one posts both halves. Instantaneous values are posted on
 * every frame once the calculator has a value (or has gone stale, as 0);
 * accumulators on every frame after a half's first. Returns samples posted.
 */
uint32_t radiant_bsc_adapter_decode_combined(struct radiant_bsc_adapter *a,
					     uint32_t source, const uint8_t body8[8],
					     uint64_t t_us);
uint32_t radiant_bsc_adapter_decode_speed(struct radiant_bsc_adapter *a,
					  uint32_t source, const uint8_t body8[8],
					  uint64_t t_us);
uint32_t radiant_bsc_adapter_decode_cadence(struct radiant_bsc_adapter *a,
					    uint32_t source, const uint8_t body8[8],
					    uint64_t t_us);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BSC_ADAPTER_H_ */
