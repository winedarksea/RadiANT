/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * One build of src/self_rows.h's table, seen from main.c. Each rows_*.c
 * compiles the header with its own Kconfig symbols (CMakeLists.txt) and
 * hands out its table and its cursor functions, which use that build's
 * SELF_PROFILE_N.
 */

#ifndef ROWS_VIEW_H_
#define ROWS_VIEW_H_

#include <stddef.h>
#include <stdint.h>

#include "self_rows.h"

struct rows_view {
	const struct self_profile *rows;
	size_t n;
	uint8_t (*take)(struct self_row_cursor *c);
	void (*window_opened)(struct self_row_cursor *c);
};

extern const struct rows_view rows_ecomp;
extern const struct rows_view rows_sensors;

#endif /* ROWS_VIEW_H_ */
