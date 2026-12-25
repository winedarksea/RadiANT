/* SPDX-License-Identifier: Apache-2.0 */
/*
 * app_board.h - what a chip supplies to the small bare-metal devices (port/hr,
 * port/trainer), besides RadiANT's own port (port/README.md). And what they
 * share, app_console.c.
 */

#ifndef APP_BOARD_H_
#define APP_BOARD_H_

#include <stdint.h>

/* Clocks, watchdog, console. First thing in main(). */
void app_board_init(void);
/* Every time round the main loop: the watchdog and the console's data. */
void app_board_poll(void);

/* The console: buffered, never waited for. A key, or -1. */
void app_board_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int app_board_getc(void);

/* The chip's own part of the status, and its own commands: 0 if not one. */
void app_board_status(void);
int app_board_command(const char *line);

/* app_console.c. Reads the console: a whole line that the board did not take,
 * or NULL. Good until the next call. */
const char *app_console_line(void);
/* The decimal number at p, after spaces; negative with a '-'. */
int32_t app_console_number(const char *p);
/* The radio engine's counters (rs_stats_get()), and the board's status. */
void app_console_radio(void);

#endif /* APP_BOARD_H_ */
