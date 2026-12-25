/* SPDX-License-Identifier: Apache-2.0 */
/*
 * hr_board.h - what a chip supplies to the bare-metal heart-rate sensor
 * (hr_sensor.c), besides RadiANT's own port (port/README.md).
 */

#ifndef HR_BOARD_H_
#define HR_BOARD_H_

/* Clocks, watchdog, console. First thing in main(). */
void hr_board_init(void);
/* Every time round the main loop: the watchdog and the console's data. */
void hr_board_poll(void);

/* The console: buffered, never waited for. A key, or -1. */
void hr_board_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int hr_board_getc(void);

/* The chip's own part of the status, and its own commands: 0 if not one. */
void hr_board_status(void);
int hr_board_command(const char *line);

#endif /* HR_BOARD_H_ */
