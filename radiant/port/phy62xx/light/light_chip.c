/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_chip.c - the bike light's console on a PHY62xx: the radio's counters,
 * and the RAM loader's `L` and `J` (loader/README.md).
 */

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_light.h>
#include <radiant/radiant_radio_hal.h>

#include "light_config.h"
#include "light_board.h"
#include "radiant_phy62xx.h"

/* No battery sense: unknown (port/README.md, "A light's battery level"). */
uint8_t lb_battery(void)
{
	return RADIANT_PROFILE_LIGHT_BATTERY_INVALID;
}

#if LIGHT_CONSOLE
void lb_print_radio(void)
{
	const struct radiant_phy62xx_stats *st = radiant_phy62xx_stats_get();

	phy62xx_uart_printf("radio tx %u/%u rx %u crc %u other %u drop %u late %u lost %u\r\n"
			    "irqs radio %u alarm %u, aborts %u spurious %u busy %u toolate %u "
			    "empty %u, ",
			    (unsigned int)st->tx_ok, (unsigned int)st->tx_failed,
			    (unsigned int)st->rx_ok, (unsigned int)st->rx_crc_fail,
			    (unsigned int)st->rx_other, (unsigned int)st->window_drops,
			    (unsigned int)st->late, (unsigned int)st->engine_lost,
			    (unsigned int)st->radio_irqs, (unsigned int)st->alarm_irqs,
			    (unsigned int)st->aborts, (unsigned int)st->spurious,
			    (unsigned int)st->arm_busy, (unsigned int)st->arm_late,
			    (unsigned int)st->rx_empty);
#if PHY62XX_ROM_RAM_CHECK
	{
		uint32_t first;
		uint32_t n = phy62xx_rom_ram_touched(&first);

		phy62xx_uart_printf("ROM RAM changed in %u blocks, first 0x%08x, ", (unsigned int)n,
				    (unsigned int)first);
	}
#endif
}

/* `L <len> <sum>` (hex, as the bench's s2load.py sends them) and `J`. */
static void console_loader(char c, const uint32_t *a, int n, bool quiet)
{
	int rc;

	if (!quiet) {
		phy62xx_uart_puts("L/J: refused unless quiet (q first)\r\n");
		return;
	}
	if (c == 'L') {
		if (n != 2) {
			phy62xx_uart_puts("L <len> <sum>, hex\r\n");
			return;
		}
		rc = phy62xx_loader_take(a[0], a[1]);
		phy62xx_uart_printf("%s %d\r\n", rc == 0 ? "ok" : "bad", rc);
		return;
	}
	(void)radiant_radio_disable();
	phy62xx_uart_puts("jump\r\n");
	rc = phy62xx_loader_jump();
	/* Refused: the radio stays off; `R` brings the light back. */
	phy62xx_uart_printf("bad %d\r\n", rc);
}

/* Up to `max` numbers in `base` from p. */
static int parse_nums(const char *p, uint32_t *out, int max, uint32_t base)
{
	int n = 0;

	while (*p != '\0' && n < max) {
		uint32_t v = 0u;
		bool any = false;

		while (*p == ' ') {
			p++;
		}
		for (;; p++) {
			uint32_t d;

			if (*p >= '0' && *p <= '9') {
				d = (uint32_t)(*p - '0');
			} else if (base == 16u && *p >= 'a' && *p <= 'f') {
				d = (uint32_t)(*p - 'a' + 10);
			} else if (base == 16u && *p >= 'A' && *p <= 'F') {
				d = (uint32_t)(*p - 'A' + 10);
			} else {
				break;
			}
			v = v * base + d;
			any = true;
		}
		if (!any) {
			break;
		}
		out[n++] = v;
	}
	return n;
}

bool lb_console(const char *line, bool quiet)
{
	uint32_t a[2];

	if (line[0] != 'L' && line[0] != 'J') {
		return false;
	}
	console_loader(line[0], a, parse_nums(line + 1, a, 2, 16u), quiet);
	return true;
}
#endif
