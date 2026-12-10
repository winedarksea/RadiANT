/* SPDX-License-Identifier: Apache-2.0 */
/*
 * loop_bst.h - the bsim test-instance glue both images share: a hard
 * deadline (a device that has not passed by LOOP_WAIT_S of simulated time
 * fails), and a one-line way to declare an instance.
 */

#ifndef RADIANT_BSIM_LOOP_BST_H_
#define RADIANT_BSIM_LOOP_BST_H_

#include "bs_types.h"
#include "bs_tracing.h"
#include "bstests.h"
#include "time_machine.h"

#include "babblekit/testcase.h"
#include "babblekit/flags.h"

#include "loop_values.h"

#define LOOP_WAIT_US ((bs_time_t)LOOP_WAIT_S * 1000000)

static inline void loop_bst_init(void)
{
	bst_ticker_set_next_tick_absolute(LOOP_WAIT_US);
	bst_result = In_progress;
}

static inline void loop_bst_tick(bs_time_t now)
{
	ARG_UNUSED(now);
	if (bst_result != Passed) {
		TEST_FAIL("not passed after %d s of simulated time", LOOP_WAIT_S);
	}
}

#define LOOP_TEST(id, fn)                                                                          \
	{                                                                                          \
		.test_id = id,                                                                     \
		.test_pre_init_f = loop_bst_init,                                                  \
		.test_tick_f = loop_bst_tick,                                                      \
		.test_main_f = fn,                                                                 \
	}

/* Fail with a message when `cond` is false. TEST_FAIL ends the device. */
#define LOOP_CHECK(cond, fmt, ...)                                                                 \
	do {                                                                                       \
		if (!(cond)) {                                                                     \
			TEST_FAIL("%s:%d: " fmt, __FILE__, __LINE__, ##__VA_ARGS__);               \
		}                                                                                  \
	} while (0)

#endif /* RADIANT_BSIM_LOOP_BST_H_ */
