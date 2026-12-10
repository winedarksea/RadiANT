/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * treadmill_rsc.h - the treadmill state as an RSC Measurement
 * (<radiant/radiant_ble_rscs.h>). Pure, so apps/treadmill/tests/pages checks
 * it byte for byte against what NCS's bt_rscs sent before the switch to
 * radiant_ble_rscs.
 */
#ifndef TREADMILL_RSC_H_
#define TREADMILL_RSC_H_

#include <radiant/radiant_ble_rscs.h>

#include "treadmill_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Fill *m from the state:
 *   - speed: the belt, in 1/256 m/s;
 *   - cadence: STEPS per minute, twice the strides (FE-C page 19 and ANT+
 *     SDM count strides) - the factor-of-two trap, in one module helper;
 *   - stride length: distance over strides in cm, FE-C page 17's cycle
 *     length (treadmill_stride_length_cm(), so one byte's range);
 *   - total distance: 0.1 m;
 *   - running at or above RADIANT_BLE_RSCS_RUNNING_MM_S (2.2 m/s), a display
 *     hint.
 */
void treadmill_rsc_meas(const struct treadmill_state *s, struct radiant_ble_rscs_meas *m);

#ifdef __cplusplus
}
#endif

#endif /* TREADMILL_RSC_H_ */
