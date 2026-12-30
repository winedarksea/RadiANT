/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The small devices' board (port/app/app_board.h) on a PHY62xx. Its console
 * commands: R reset, C this chip's status, q the quiet that the RAM loader needs
 * (loader/README.md). q stops everything; then only L, J and R are taken.
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_port.h>
#include <radiant/radiant_radio_simple.h>

#include "app_board.h"
#include "phy62xx_app_board.h"
#include "phy62xx_board.h"
#include "radiant_phy62xx.h"

void app_board_init(void)
{
	phy62xx_board_init();
}

void app_board_poll(void)
{
	phy62xx_wdt_feed();
	phy62xx_stack_check();
	phy62xx_uart_drain();
}

int app_board_getc(void)
{
	return phy62xx_uart_getc();
}

void app_board_printf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	phy62xx_uart_vprintf(fmt, ap);
	va_end(ap);
}

void app_board_status(void)
{
	app_board_printf("phy62xx: up %u ms, start %u, stack never used %u B\r\n",
			 (unsigned int)radiant_port_uptime_ms(),
			 (unsigned int)phy62xx_start_cause(),
			 (unsigned int)phy62xx_stack_unused());
}

/* A hexadecimal number at *p, after spaces; *p moves behind it. */
static uint32_t hex(const char **p)
{
	uint32_t v = 0u;

	while (**p == ' ') {
		(*p)++;
	}
	for (;; (*p)++) {
		uint32_t c = (uint8_t)**p;
		uint32_t d = c - '0';

		if (d > 9u) {
			d = (c | 0x20u) - 'a';
			if (d > 5u) {
				return v;
			}
			d += 10u;
		}
		v = (v << 4) | d;
	}
}

/* Does not return: the image cannot go on from here, and L writes over its
 * stack's unused part. */
static void quiet(void)
{
	phy62xx_app_radio_off();
	/* The console is polled, and the clock is not needed any more. */
	(void)radiant_port_irq_lock();
	phy62xx_uart_puts("quiet, channels closed\r\n");
	for (;;) {
		static char line[24];
		static uint8_t n;
		const char *p = &line[1];
		int c = phy62xx_uart_getc();
		int rc;

		app_board_poll();
		if (c < 0) {
			continue;
		}
		if (c != '\r' && c != '\n') {
			if (n < sizeof(line) - 1u) {
				line[n++] = (char)c;
			}
			continue;
		}
		line[n] = '\0';
		n = 0u;
		switch (line[0]) {
		case 'L': {
			uint32_t len = hex(&p);

			rc = phy62xx_loader_take(len, hex(&p));
			phy62xx_uart_puts(rc == 0 ? "ok 0\r\n" : "bad\r\n");
			break;
		}
		case 'J':
			phy62xx_uart_puts("jump\r\n");
			(void)phy62xx_loader_jump(); /* returns only if it refuses */
			phy62xx_uart_puts("bad\r\n");
			(void)radiant_port_irq_lock();
			break;
		case 'q':
			phy62xx_uart_puts("quiet, channels closed\r\n");
			break;
		case 'R':
			phy62xx_reset();
			break;
		default:
			break;
		}
		line[0] = '\0';
	}
}

int app_board_command(const char *line)
{
	switch (line[0]) {
	case 'R':
		phy62xx_reset();
		return 1;
	case 'C':
		app_board_status();
		return 1;
	case 'q':
		quiet();
		return 1;
	default:
		return phy62xx_app_command(line);
	}
}
