/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provenance: clean-room.
 *
 * `act rate`: a master whose beacons are 1 us closer together or further apart
 * than the period says, for tools/offset_bench.py. CMakeLists.txt puts this
 * file before radiant/src/radiant_channel.c in this spike's build, and in no
 * other: the library itself is not changed.
 */
#ifndef ACT_RATE_SHIM_H_
#define ACT_RATE_SHIM_H_

#include <radiant/radiant_channel.h>

extern int act_rate_us;

static inline radiant_time_t act_counts_to_us(uint32_t counts)
{
	radiant_time_t us = radiant_channel_counts_to_us(counts);

	return (counts == 273u) ? us + (radiant_time_t)(int64_t)act_rate_us : us;
}

/* From here on: the calls in radiant_channel.c. */
#define radiant_channel_counts_to_us(counts) act_counts_to_us(counts)

#endif /* ACT_RATE_SHIM_H_ */
