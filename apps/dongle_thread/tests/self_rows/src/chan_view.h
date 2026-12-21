/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Where one image's self channels land (apps/common/ant_serial_bridge.h),
 * seen from main.c. Each chan_*.c compiles the header with the
 * CONFIG_ANT_DONGLE_SELF_CHANNELS its configuration fragment sets, and the RD
 * link when that image has it; CMakeLists.txt reads both off the fragment.
 */

#ifndef CHAN_VIEW_H_
#define CHAN_VIEW_H_

#include "ant_serial_bridge.h"

struct chan_view {
	unsigned int self_n;  /* CONFIG_ANT_DONGLE_SELF_CHANNELS */
	unsigned int top;     /* the first self channel */
	unsigned int lowest;  /* the lowest channel the bridge drives */
	unsigned int rd_link; /* 1 when the RD link takes a channel */
};

#define CHAN_VIEW_DEFINE(view)                                                     \
	const struct chan_view view = {                                            \
		.self_n = CONFIG_ANT_DONGLE_SELF_CHANNELS,                          \
		.top = ANT_BRIDGE_SELF_CHANNEL_TOP,                                \
		.lowest = ANT_BRIDGE_SELF_CHANNEL_LOWEST,                          \
		.rd_link = ANT_BRIDGE_RD_LINK_CHANNELS,                            \
	}

extern const struct chan_view chan_bridge;
extern const struct chan_view chan_matter;

#endif /* CHAN_VIEW_H_ */
