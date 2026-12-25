/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_port_fmt.h - the console's printf for a bare-metal port, without a
 * libc: %d %u %x %X %s %c %%, with l, a width and 0.
 */

#ifndef RADIANT_PORT_FMT_H_
#define RADIANT_PORT_FMT_H_

#include <stdarg.h>

/* Formats through `put`, one character at a time. */
void radiant_port_vfmt(void (*put)(char c), const char *fmt, va_list ap);

#endif /* RADIANT_PORT_FMT_H_ */
