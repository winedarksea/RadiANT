/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_hr_adapter.h - ANT+ Heart Rate (device type 0x78) onto the sample
 * bus.
 *
 * See docs/radiant-bridge.md section 3.1 (table) and 3.2 (the 1/1024s trap).
 * Bytes [4..7] (event time, beat count, computed hr) are the same on every
 * page of the heart-rate profile per include/radiant/radiant_profile_hr.h's radiant_profile_hr_encode(), so this
 * decodes any of them, not just page 0x00. The common pages (0x40-0x5D) and
 * RadiANT's own 0x70-0x72 have other data there and are skipped.
 *
 * No radiant header, direct or transitive - one adapter per profile,
 * not one per profile per sink.
 */

#ifndef RADIANT_HR_ADAPTER_H_
#define RADIANT_HR_ADAPTER_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_bridge.h>

#ifdef __cplusplus
extern "C" {
#endif

/* field_id assignments within one HR source (field_id stability: see
 * radiant_common_adapter.h). */
#define RADIANT_HR_FIELD_COMPUTED_BPM 0u /* 0x26 heart rate, instantaneous */
#define RADIANT_HR_FIELD_BEAT_COUNT   1u /* 0x36 event count, accumulating running total, differenced at u8 wire width */
#define RADIANT_HR_FIELD_BEAT_TIME_MS 2u /* 0x37 duration, accumulating, converted from 1/1024 s */

struct radiant_hr_adapter {
	bool     have_prev;
	uint16_t prev_event_time; /* raw ANT 1/1024 s counter, as last seen on the wire */
	uint8_t  prev_beat_count; /* raw ANT beat count, as last seen on the wire */

	/* Exact accumulator in 1/1024 s units (accumulator discipline: see
	 * radiant_common_adapter.h). */
	uint64_t acc_1024;

	/* Exact beat accumulator, same discipline (see the header). uint64_t
	 * rather than uint32_t so the total cannot wrap in any session length:
	 * 2^32 beats is ~136 years at 60 bpm, but a counter that can never
	 * wrap needs no reader to think about whether it can. */
	uint64_t acc_beats;
};

void radiant_hr_adapter_init(struct radiant_hr_adapter *a);

/*
 * Decodes the common tail of one ANT+ heart-rate message (bytes [4..7]:
 * event_time LE, beat_count, computed_hr) and posts up to three records via
 * radiant_bridge_post(). Safe from a radio ISR. `body8` is the full 8-byte
 * payload; the caller need not look at the page. `t_us` is the t_sync the message was heard at.
 *
 * The first call just establishes prev_event_time/prev_beat_count with no
 * delta (first-call baseline: see radiant_common_adapter.h). Returns samples
 * posted: 1 on the first call, 3 thereafter, 0 for a page without a heart rate.
 */
uint32_t radiant_hr_adapter_decode(struct radiant_hr_adapter *a, uint32_t source,
				const uint8_t body8[8], uint64_t t_us);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_HR_ADAPTER_H_ */
