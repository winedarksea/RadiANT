/* SPDX-License-Identifier: Apache-2.0 */
/* phy62xx_app_board.h for an image whose radio is RadiANT's. */

#include <stdint.h>

#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_radio_simple.h>

#include "app_board.h"
#include "phy62xx_app_board.h"
#include "radiant_phy62xx.h"

void phy62xx_app_radio_off(void)
{
	(void)radiant_radio_disable();
}

int phy62xx_app_command(const char *line)
{
	(void)line;
	return 0;
}

/* radiant_radio_simple.h's, for port/trainer: this backend is not on the shared
 * one. */
uint32_t rs_quiet_us(void)
{
	return radiant_phy62xx_quiet_us();
}

void app_console_radio(void)
{
	const struct radiant_phy62xx_stats *st = radiant_phy62xx_stats_get();

	app_board_printf("radio: tx %u failed %u rx %u crc %u other %u outside %u late %u/%u busy "
			 "%u lost %u spurious %u aborts %u empty %u\r\n",
			 (unsigned int)st->tx_ok, (unsigned int)st->tx_failed,
			 (unsigned int)st->rx_ok, (unsigned int)st->rx_crc_fail,
			 (unsigned int)st->rx_other, (unsigned int)st->window_drops,
			 (unsigned int)st->late, (unsigned int)st->arm_late,
			 (unsigned int)st->arm_busy, (unsigned int)st->engine_lost,
			 (unsigned int)st->spurious, (unsigned int)st->aborts,
			 (unsigned int)st->rx_empty);
	app_board_status();
}
