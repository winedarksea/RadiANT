/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Cases written against the full 32-slot channel table (fixed channel numbers
 * above a sensor's count, or every slot at once) skip themselves in a
 * sized-down scenario such as radiant.unit.ch4 (CONFIG_RADIANT_MAX_CHANNELS=4).
 * Every 32-channel scenario still runs them; the sized-down one proves the
 * arrays shrink and every count-agnostic case still passes.
 */
#ifndef RADIANT_TESTS_FULL_TABLE_H_
#define RADIANT_TESTS_FULL_TABLE_H_

#include <zephyr/ztest.h>
#include <radiant/radiant_channel.h>

#define RADIANT_TEST_FULL_TABLE()                                              \
	do {                                                                   \
		if (RADIANT_CHANNEL_COUNT < 32u) {                             \
			ztest_test_skip();                                     \
		}                                                              \
	} while (0)

#endif /* RADIANT_TESTS_FULL_TABLE_H_ */
