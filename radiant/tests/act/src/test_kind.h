/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The test kind of radiant/tests/act: kind 0 with one motion verb (MOVE_TO,
 * done 100 ms after it starts), a lock and a page 1 that shows the core's
 * state. tools/ec_core_parity.py's ParityKind is the same kind on the
 * reference model, so the parity corpus replays against it.
 *
 * Page 1: 01, position, mode, locked, last state | last slot << 4, FF, FF,
 * and byte 7 the core's.
 */
#ifndef TEST_KIND_H_
#define TEST_KIND_H_

#include <radiant/radiant_act_core.h>

#define TEST_KIND_MOVE_MS 100

struct test_kind {
	uint8_t position;
	int handled;          /* MOVE_TO procedures run (not refused) */
};

extern const struct radiant_act_kind_ops test_kind_ops;

/* The configuration both sides share: radiant_act_config_defaults(0) with
 * the kind's lock and MOVE_TO. */
void test_kind_config(struct radiant_act_config *cfg);

#endif /* TEST_KIND_H_ */
