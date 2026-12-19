/* SPDX-License-Identifier: Apache-2.0 */
/*
 * kind_stub.h - the stub kind's state, for its shell command and the
 * native_sim tests. See kind_stub.c.
 */
#ifndef KIND_STUB_H_
#define KIND_STUB_H_

#include <stdint.h>

#define STUB_KIND          240u  /* the first manufacturer kind (12.1) */
#define STUB_MOVE_MS       100
#define STUB_POSITION_MAX  100

struct stub_state {
	uint8_t position;
	uint32_t moves;   /* motions started (MOVE_TO and input actions) */
};

const struct stub_state *stub_state(void);

#endif /* KIND_STUB_H_ */
