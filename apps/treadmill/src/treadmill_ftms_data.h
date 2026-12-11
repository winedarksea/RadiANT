/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * treadmill_ftms_data.h - the FTMS Treadmill Data record (0x2ACD), and the
 * baseline that lets FTMS Reset zero what FTMS reports without touching ANT+.
 *
 * §4.16.2 RESET, BOTH WAYS. FTMS Reset sets the time fields (and, here, every
 * accumulated field of the record: distance, elevation gains, elapsed time)
 * to 0. The ANT+ side's accumulators must NOT move - a head unit tracking the
 * same run would see its distance go backwards. So Reset captures a baseline
 * (the accumulators' values at that instant) and this encoder reports
 * `value - baseline`. One baseline, not one per client: Reset is a machine
 * procedure whose status goes to every client, and with CONFIG_BT_MAX_CONN=1
 * there is one client anyway. If an accumulator falls below its baseline (the
 * session itself restarted underneath), that field re-bases to zero.
 *
 * The bytes come from the module's pure encoder
 * (radiant_ble_ftms_treadmill_data_encode(), <radiant/radiant_ble_ftms_data.h>);
 * this file chooses the fields and converts the treadmill's state into them.
 *
 * Record layout and traps (Table 4.5): bit 0 "More Data" is INVERTED (clear
 * means Instantaneous Speed present); bit 3 covers Inclination AND Ramp Angle;
 * bit 4 covers the positive/negative elevation PAIR; bit 7 covers Total
 * Energy, Energy Per Hour AND Energy Per Minute. Without a heart-rate receiver
 * the HR field and flag are absent, and without CONFIG_TREADMILL_FEC_METABOLIC
 * the energy fields are, matching the derived feature bits.
 *
 *   flags 2, speed 2, total distance 3, inclination 2, ramp angle 2,
 *   +elevation 2, -elevation 2, [energy 5], [heart rate 1], elapsed time 2
 *                                                    = 17, 18, 22 or 23
 *
 * SPLITTING (FTMS §4.19). 22 and 23 exceed the 20-byte payload of a default
 * 23-byte ATT_MTU. treadmill_ftms_data_part() then cuts the record into
 * notifications by WHOLE FIELDS: every part but the last has More Data SET and
 * no Instantaneous Speed; the last has More Data clear and carries the speed.
 * The parts' flags together select exactly the full record's fields, once
 * each. A client whose MTU holds the whole record gets one notification.
 *
 * Kernel-free.
 */

#ifndef TREADMILL_FTMS_DATA_H_
#define TREADMILL_FTMS_DATA_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "treadmill_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The whole record, unsplit, with every field this machine can send. */
#define TREADMILL_FTMS_DATA_MAX 23u
/* The most any one part is when split for a 20-byte payload: flags, speed and
 * the largest field group (energy, 5 bytes) are well inside it. */
#define TREADMILL_FTMS_PART_MIN_CAP 9u

struct treadmill_ftms_baseline {
	uint64_t distance_mm;
	uint64_t energy_mkcal;
	uint32_t elapsed_ms;
	uint32_t pos_vertical_mm;
	uint32_t neg_vertical_mm;
};

/* Zero the FTMS view: the baseline becomes the accumulators now. */
void treadmill_ftms_baseline_capture(struct treadmill_ftms_baseline *b,
				     const struct treadmill_state *s);

struct radiant_ble_ftms_treadmill_data;

/* The full record's values from the state, in the record's units. `b` may be
 * re-based (see the header). */
void treadmill_ftms_data_fill(const struct treadmill_state *s, struct treadmill_ftms_baseline *b,
			      bool heart_rate, bool energy,
			      struct radiant_ble_ftms_treadmill_data *d);

/* Part `part` (0, 1, ...) of the record `d` split for notifications of at
 * most `cap` bytes. Returns its length, 0 when there is no such part (the
 * previous one was the last), or -ENOMEM when cap is below
 * TREADMILL_FTMS_PART_MIN_CAP. Pure: the same d and cap give the same parts. */
int treadmill_ftms_data_part(const struct radiant_ble_ftms_treadmill_data *d, unsigned int part,
			     uint8_t *buf, size_t cap);

/* Encode the whole record in one buffer (fill + encode, no split). Returns
 * the length, or -ENOMEM when cap cannot hold it. */
int treadmill_ftms_data_encode(const struct treadmill_state *s,
			       struct treadmill_ftms_baseline *b, bool heart_rate, bool energy,
			       uint8_t *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* TREADMILL_FTMS_DATA_H_ */
