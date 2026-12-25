/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_spike - can the CH572's radio library, which RadiANT uses too, keep a
 * BLE link? ble_link.c advertises, answers scans and holds one connection.
 * One command a line, decimal:
 *
 *   a <0|1>   advertise
 *   d <us>    wait this long from a packet's interrupt to our start call
 *   s         status      z  counters to zero
 */

#include <stddef.h>
#include <string.h>

#include "ch572_board.h"

#include "ble_link.h"

static void __attribute__((section(".highcode.spike")))
on_radio(rfRole_States_t sta, uint8_t id)
{
	(void)id;
	ble_link_radio(sta, SysTick->CNT);
}

void BB_IRQHandler(void) __attribute__((interrupt, section(".highcode.spike")));
void BB_IRQHandler(void)
{
	BB_LibIRQHandler();
}

void LLE_IRQHandler(void) __attribute__((interrupt, section(".highcode.spike")));
void LLE_IRQHandler(void)
{
	LLE_LibIRQHandler();
}

static uint32_t always(void)
{
	return UINT32_MAX;
}

static uint32_t number(const char *p)
{
	uint32_t v = 0u;

	while (*p == ' ') {
		p++;
	}
	while (*p >= '0' && *p <= '9') {
		v = v * 10u + (uint32_t)(*p++ - '0');
	}
	return v;
}

int main(void)
{
	static char line[24];
	uint8_t len = 0u;
	rfRoleConfig_t conf = {
		.rfProcessCB = on_radio,
		.processMask = RF_STATE_RX | RF_STATE_RX_CRCERR | RF_STATE_TX_FINISH |
			       RF_STATE_TIMEOUT,
	};

	ch572_board_init();
	sys_safe_access_enable();
	R32_MISC_CTRL = (R32_MISC_CTRL & ~(0x3Fu << 24)) | (0xEu << 24);
	sys_safe_access_disable();
	(void)RFRole_BasicInit(&conf);
	ble_link_init();
	PFIC_EnableIRQ(BLEB_IRQn);
	PFIC_EnableIRQ(BLEL_IRQn);
	ble_on = true;
	for (;;) {
		int c = ch572_getc();

		ch572_board_poll();
		ble_link_poll(always);
		if (c < 0) {
			continue;
		}
		if (c != '\r' && c != '\n') {
			if (len < sizeof(line) - 1u) {
				line[len++] = (char)c;
			}
			continue;
		}
		line[len] = '\0';
		len = 0u;
		switch (line[0]) {
		case 'a':
			ble_on = number(&line[1]) != 0u;
			break;
		case 'd':
			ble_delay_us = number(&line[1]);
			break;
		case 'z':
			memset((void *)&ble_stats, 0, sizeof(ble_stats));
			ble_stats.off_min = INT32_MAX;
			ble_stats.off_max = INT32_MIN;
			break;
		case 's':
			ble_link_print();
			if (ch572_last_fault() != NULL) {
				const struct ch572_fault_record *f = ch572_last_fault();

				ch572_printf("start %u, last fault: cause %x pc %x addr %x ra %x\r\n",
					     ch572_start_cause(), (unsigned int)f->cause,
					     (unsigned int)f->pc, (unsigned int)f->addr,
					     (unsigned int)f->ra);
			} else {
				ch572_printf("start %u, stack %u\r\n", ch572_start_cause(),
					     (unsigned int)ch572_stack_unused());
			}
			break;
		default:
			break;
		}
	}
}
