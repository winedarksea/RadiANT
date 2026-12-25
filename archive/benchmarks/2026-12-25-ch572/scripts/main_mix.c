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

static volatile bool other;
extern volatile uint32_t xprop, xlen;

static void __attribute__((section(".highcode.spike")))
on_radio(rfRole_States_t sta, uint8_t id)
{
	(void)id;
	if (!other) ble_link_radio(sta, SysTick->CNT);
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

/* TEST: a 2.4G frame or receive between advertisements, then a recovery. */
static uint32_t mix, recover, rec_us, mixed;
static uint8_t obuf[300] __attribute__((aligned(4)));
static rfRoleConfig_t conf;
static void mixer(void)
{
	static rfipTx_t t; static rfipRx_t r;
	uint32_t c;
	if (mix == 0u || ble_link_busy() || ble_link_interval_us() != 0u) return;
	other = true; mixed++;
	if (mix & 1u) {
		t.accessAddress = 0x12345678u; t.accessAddressEx = 0xA5u; t.frequency = 2470000u;
		t.properties = BB_WHITENING_OFF | PHY_MODE_2G4 | (2u << 20) | (1u << 22) | (PHY_2G4_1M << 25) | (2u << 8);
		t.txDMA = (uint32_t)obuf; t.txLen = 13; t.waitTime = 160; t.txPowerVal = LL_TX_PWR_MINUS_20_DBM;
		(void)RFIP_StartTx(&t);
		ch572_wait_us(600);
	}
	if (mix & 2u) {
		r.accessAddress = 0x12345678u; r.accessAddressEx = 0xA5u; r.frequency = 2470000u;
		r.properties = BB_WHITENING_OFF | PHY_MODE_2G4 | (2u << 20) | (1u << 22) | (PHY_2G4_1M << 25);
		r.rxDMA = (uint32_t)obuf; r.rxMaxLen = 13; r.timeOut = 1000;
		(void)RFIP_SetRx(&r);
		ch572_wait_us(1000);
	}
	c = SysTick->CNT;
	switch (recover) {
	case 1: (void)RFRole_Stop(); break;
	case 2: (void)RFRole_BasicInit(&conf); break;
	case 3: RFIP_WakeUpRegInit(); break;
	case 4: (void)RFRole_Shut(); (void)RFRole_BasicInit(&conf); break;
	default: break;
	}
	rec_us = (SysTick->CNT - c) / 100u;
	other = false;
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
	static char line[40];
	uint8_t len = 0u;
	conf.rfProcessCB = on_radio;
	conf.processMask = RF_STATE_RX | RF_STATE_RX_CRCERR | RF_STATE_TX_FINISH | RF_STATE_TIMEOUT;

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
		{ static uint32_t lm; if (ch572_uptime_ms() - lm >= 30u) { lm = ch572_uptime_ms(); mixer(); } }
		ble_link_poll(1000000u);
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
		case 'm': mix = number(&line[1]); break;
		case 'D': { uint32_t a = 0x4000C000u + (number(&line[1]) & 0x1FFCu); ch572_printf("D %x", (unsigned)a);
			for (int i = 0; i < 16; i++) ch572_printf(" %x", (unsigned)((volatile uint32_t *)a)[i]); ch572_printf("\r\n"); break; }
		case 'W': { char *q = strchr(&line[2], ' '); if (q) *(volatile uint32_t *)(0x4000C000u + (number(&line[1]) & 0x1FFCu)) = number(q); break; }
		case 'p': xprop = number(&line[1]); break;
		case 'l': xlen = number(&line[1]); break;
		case 'r': recover = number(&line[1]); break;
		case 'z':
			memset((void *)&ble_stats, 0, sizeof(ble_stats));
			ble_stats.off_min = INT32_MAX;
			ble_stats.off_max = INT32_MIN;
			break;
		case 's':
			ch572_printf("mixed %u rec %u us  ", (unsigned)mixed, (unsigned)rec_us);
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
