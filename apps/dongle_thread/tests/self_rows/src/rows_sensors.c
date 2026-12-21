/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * src/self_rows.h built as the bridge with every sensor row and no controller (CMakeLists.txt).
 */

#include "rows_view.h"

static uint8_t take(struct self_row_cursor *c)
{
	return self_row_take(c);
}

static void window_opened(struct self_row_cursor *c)
{
	self_row_window_opened(c);
}

const struct rows_view rows_sensors = {
	.rows = self_profiles,
	.n = SELF_PROFILE_N,
	.take = take,
	.window_opened = window_opened,
};
