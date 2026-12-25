/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The heart-rate sensor's board with the BLE link beside it: BLE takes the
 * radio in RadiANT's gaps. Console, besides the sensor's: B status of the
 * link, Z its counters to zero, A <0|1> advertise, D <us>
 * the wait before an answer. With BLE_TRACE, T the last radio events.
 */

#include <string.h>

#include <radiant/radiant_radio_simple.h>

#define app_board_poll app_only_poll
#define app_board_command app_only_command
#include "../../ch572_app_board.c"
#undef app_board_poll
#undef app_board_command

#include "ble_link.h"

bool __attribute__((section(".highcode.guest"))) ch572_guest_event(uint32_t sta, uint32_t systick)
{
	if (!ble_link_busy()) {
		ble_trace('R', sta, systick);
		return false;
	}
	ble_link_radio((rfRole_States_t)sta, systick);
	return true;
}

void __attribute__((section(".highcode.guest"))) ch572_guest_stop(void)
{
	if (ble_link_busy()) {
		ble_link_stop();
	}
}

void app_board_poll(void);
void app_board_poll(void)
{
	static bool ready;

	app_only_poll();
	if (!ready) {
		ready = true;
		ble_link_init();
		ble_on = true;
	}
	ble_link_poll(rs_quiet_us);
}

int app_board_command(const char *line);
int app_board_command(const char *line)
{
	switch (line[0]) {
	case 'A':
		ble_on = line[1] != '\0' && line[2] == '1';
		return 1;
	case 'D':
		ble_delay_us = 0u;
		for (const char *p = &line[1]; *p != '\0'; p++) {
			ble_delay_us = *p == ' ' ? 0u : ble_delay_us * 10u + (uint32_t)(*p - '0');
		}
		return 1;
	case 'B':
		ble_link_print();
		ch572_printf("quiet %u us, wait %u us\r\n", (unsigned int)rs_quiet_us(),
			     (unsigned int)ble_delay_us);
		return 1;
#ifdef BLE_TRACE
	case 'T':
		ble_trace_print();
		return 1;
#endif
	case 'Z':
		memset((void *)&ble_stats, 0, sizeof(ble_stats));
		ble_stats.off_min = INT32_MAX;
		ble_stats.off_max = INT32_MIN;
		return 1;
	default:
		return app_only_command(line);
	}
}
