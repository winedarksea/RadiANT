/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Bare-metal stand-in for <zephyr/logging/log.h>: LOG_ERR/WRN/INF/DBG go to
 * radiant_port_vlog() (radiant_port.h), filtered at compile time by
 * CONFIG_RADIANT_LOG_LEVEL. A build that sets it 0 carries no log strings.
 */

#ifndef RADIANT_PORT_ZEPHYR_LOGGING_LOG_H_
#define RADIANT_PORT_ZEPHYR_LOGGING_LOG_H_

#include <radiant/radiant_port.h>
#include <zephyr/sys/util.h>

#define LOG_LEVEL_NONE 0
#define LOG_LEVEL_ERR  1
#define LOG_LEVEL_WRN  2
#define LOG_LEVEL_INF  3
#define LOG_LEVEL_DBG  4

#ifndef CONFIG_RADIANT_LOG_LEVEL
#define CONFIG_RADIANT_LOG_LEVEL 0
#endif

void radiant_port_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#define LOG_MODULE_REGISTER(...)
#define LOG_MODULE_DECLARE(...)
#define LOG_PANIC() do { } while (0)

/* The arguments are still type-checked when the level is compiled out, and
 * then optimised away. */
#define RADIANT_PORT_LOG(lvl, ...)                                                         \
	do {                                                                               \
		if ((lvl) <= CONFIG_RADIANT_LOG_LEVEL) {                                   \
			radiant_port_log((lvl), __VA_ARGS__);                              \
		} else if (0) {                                                            \
			radiant_port_log((lvl), __VA_ARGS__);                              \
		}                                                                          \
	} while (0)

#define LOG_ERR(...) RADIANT_PORT_LOG(LOG_LEVEL_ERR, __VA_ARGS__)
#define LOG_WRN(...) RADIANT_PORT_LOG(LOG_LEVEL_WRN, __VA_ARGS__)
#define LOG_INF(...) RADIANT_PORT_LOG(LOG_LEVEL_INF, __VA_ARGS__)
#define LOG_DBG(...) RADIANT_PORT_LOG(LOG_LEVEL_DBG, __VA_ARGS__)

#endif /* RADIANT_PORT_ZEPHYR_LOGGING_LOG_H_ */
