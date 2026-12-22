/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * One build of src/self_rows.h's table, seen from main.c. Each rows_*.c
 * compiles the header with its own Kconfig symbols (CMakeLists.txt) and
 * hands out its table and its functions, which use that build's
 * SELF_PROFILE_N (ROWS_VIEW_DEFINE()).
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
	void (*window_opened)(struct self_row_cursor *c, uint32_t now);
	int (*window_opened_only)(struct self_row_cursor *c, uint8_t type, uint32_t now);
	void (*window_stopped)(struct self_row_cursor *c, uint32_t now,
			       const uint8_t *in_flight, size_t n);
	void (*expire)(struct self_row_cursor *c, uint32_t now);
	bool (*allowed)(const struct self_row_cursor *c, uint8_t row);
	int (*lookup)(const char *s, size_t len, uint8_t *type);
	int (*parse)(const char *s, size_t len, enum self_pairing_cmd *cmd, uint8_t *type);
};

#define ROWS_VIEW_DEFINE(view)                                                     \
	static uint8_t view##_take(struct self_row_cursor *c)                      \
	{                                                                          \
		return self_row_take(c);                                           \
	}                                                                          \
	static void view##_opened(struct self_row_cursor *c, uint32_t now)         \
	{                                                                          \
		self_row_window_opened(c, now);                                    \
	}                                                                          \
	static int view##_opened_only(struct self_row_cursor *c, uint8_t type,     \
				      uint32_t now)                                \
	{                                                                          \
		return self_row_window_opened_only(c, type, now);                  \
	}                                                                          \
	static void view##_stopped(struct self_row_cursor *c, uint32_t now,        \
				   const uint8_t *in_flight, size_t n)             \
	{                                                                          \
		self_row_window_stopped(c, now, in_flight, n);                     \
	}                                                                          \
	static void view##_expire(struct self_row_cursor *c, uint32_t now)         \
	{                                                                          \
		self_row_expire(c, now);                                           \
	}                                                                          \
	static bool view##_allowed(const struct self_row_cursor *c, uint8_t row)   \
	{                                                                          \
		return self_row_allowed(c, row);                                   \
	}                                                                          \
	static int view##_lookup(const char *s, size_t len, uint8_t *type)         \
	{                                                                          \
		return self_row_lookup(s, len, type);                              \
	}                                                                          \
	static int view##_parse(const char *s, size_t len, enum self_pairing_cmd *cmd, \
				uint8_t *type)                                     \
	{                                                                          \
		return self_pairing_cmd_parse(s, len, cmd, type);                  \
	}                                                                          \
	const struct rows_view view = {                                            \
		.rows = self_profiles,                                             \
		.n = SELF_PROFILE_N,                                               \
		.take = view##_take,                                               \
		.window_opened = view##_opened,                                    \
		.window_opened_only = view##_opened_only,                          \
		.window_stopped = view##_stopped,                                  \
		.expire = view##_expire,                                           \
		.allowed = view##_allowed,                                         \
		.lookup = view##_lookup,                                           \
		.parse = view##_parse,                                             \
	}

extern const struct rows_view rows_ecomp;
extern const struct rows_view rows_sensors;
extern const struct rows_view rows_bench;

#endif /* ROWS_VIEW_H_ */
