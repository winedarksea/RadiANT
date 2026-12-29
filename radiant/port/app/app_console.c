/* SPDX-License-Identifier: Apache-2.0 */
/* app_console.c - the small devices' console (app_board.h). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_radio_simple.h>

#include "app_board.h"

const char *app_console_line(void)
{
	static char line[32];
	static uint8_t n;
	int c = app_board_getc();

	if (c < 0) {
		return NULL;
	}
	if (c != '\r' && c != '\n') {
		if (n < sizeof(line) - 1u) {
			line[n++] = (char)c;
		}
		return NULL;
	}
	line[n] = '\0';
	c = n;
	n = 0u;
	return c != 0 && app_board_command(line) == 0 ? line : NULL;
}

int32_t app_console_number(const char *p)
{
	uint32_t v = 0u;
	bool minus;

	while (*p == ' ') {
		p++;
	}
	minus = *p == '-';
	p += minus ? 1 : 0;
	while (*p >= '0' && *p <= '9') {
		v = v * 10u + (uint32_t)(*p++ - '0');
	}
	return minus ? -(int32_t)v : (int32_t)v;
}

#ifndef APP_CONSOLE_OWN_RADIO /* a radio with its own counters prints them itself */
void app_console_radio(void)
{
	const struct rs_stats *r = rs_stats_get();

	app_board_printf("radio: tx %u failed %u rx %u crc %u outside %u late %u/%u us arm late %u "
			"busy %u lost %u spurious %u aborts %u replies %u time left min %d mean %d us\r\n",
			(unsigned int)r->tx_ok, (unsigned int)r->tx_failed, (unsigned int)r->rx_ok,
			(unsigned int)r->rx_crc_fail, (unsigned int)r->window_drops,
			(unsigned int)r->late, (unsigned int)r->late_max_us,
			(unsigned int)r->arm_late, (unsigned int)r->arm_busy,
			(unsigned int)r->engine_lost, (unsigned int)r->spurious,
			(unsigned int)r->aborts, (unsigned int)r->replies,
			(int)r->reply_left_min_us,
			r->replies != 0u ? (int)r->reply_left_sum_us / (int)r->replies : 0);
	app_board_printf("windows %u of %u us, frames at min %u mean %u max %u us\r\n",
			(unsigned int)r->windows, (unsigned int)r->window_us,
			(unsigned int)r->at_min_us,
			r->rx_ok != 0u ? (unsigned int)(r->at_sum_us / r->rx_ok) : 0u,
			(unsigned int)r->at_max_us);
	app_board_status();
}
#endif
