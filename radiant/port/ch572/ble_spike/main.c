/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_spike - advertises over BLE and answers scan requests, on the same radio
 * library as RadiANT, to see whether its timing is good enough: the answer
 * must start 150 us, give or take 2, after the end of the request (Bluetooth
 * Core, Vol 6, Part B, 4.1). Not a BLE stack. One command a line, decimal:
 *
 *   a <0|1>   advertise, every 100 ms on all three channels
 *   d <us>    wait this long from the request's interrupt to the start call
 *   w <us>    the synthesiser wait given to that call
 *   s         status      z  counters to zero
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "CH57x_common.h"
#include "CH572rf.h"

#include "ch572_board.h"

#define FAST __attribute__((noinline, section(".highcode.spike")))

#define ADV_AA 0x8E89BED6u
#define ADV_CRC_INIT 0x555555u
#define ADV_CRC_POLY 0x80032Du /* as WCH's examples write BLE's polynomial */
#define ADV_PERIOD_MS 100u
#define T_IFS_LISTEN_US 400u /* after our own frame, for a request to begin */

#define PDU_ADV_IND 0x00u
#define PDU_SCAN_REQ 0x03u
#define PDU_SCAN_RSP 0x04u
#define PDU_CONNECT_IND 0x05u
#define TX_ADD 0x40u

static const uint8_t adv_ch[3] = {37u, 38u, 39u};
static const uint32_t adv_khz[3] = {2402000u, 2426000u, 2480000u};

/* A random static address, lowest byte first. */
#define ADDR 0x72, 0x05, 0x52, 0x44, 0x41, 0xD2
static uint8_t adv_pdu[] __attribute__((aligned(4))) = {
	PDU_ADV_IND | TX_ADD, 6 + 3, ADDR, 2, 0x01, 0x06};
static uint8_t rsp_pdu[] __attribute__((aligned(4))) = {
	PDU_SCAN_RSP | TX_ADD, 6 + 9, ADDR, 8, 0x09, 'C', 'H', '5', '7', '2', 'S', 'P'};
static uint8_t rx_pdu[64] __attribute__((aligned(4)));

static rfipTx_t tx;
static rfipRx_t rx;
static volatile enum { IDLE, ADV, LISTEN, ANSWER } state;
static volatile bool pending; /* the next channel, from the main loop */
static uint8_t chan;

static volatile uint32_t delay_us = 10u, wait_us = 80u;
static volatile struct {
	uint32_t adv, rx, crcerr, timeout, req, req_us, conn, rsp, late;
	uint32_t call_cyc, last_len;
} n;

static FAST void send(const uint8_t *pdu, uint32_t wait)
{
	tx.txDMA = (uint32_t)pdu;
	tx.waitTime = (uint16_t)(wait * 2u);
	(void)RFIP_StartTx(&tx);
}

static FAST void on_radio(rfRole_States_t sta, uint8_t id)
{
	uint32_t t = SysTick->CNT;

	(void)id;
	if ((sta & RF_STATE_TX_FINISH) != 0u) {
		if (state == ADV) {
			state = LISTEN;
			(void)RFIP_SetRx(&rx);
			n.adv++;
		} else if (state == ANSWER) {
			n.rsp++;
			state = IDLE;
			pending = true;
		}
		return;
	}
	if (state != LISTEN) {
		return;
	}
	if ((sta & RF_STATE_RX) != 0u) {
		uint8_t type = rx_pdu[0] & 0x0Fu;

		n.rx++;
		n.last_len = rx_pdu[1];
		if (type == PDU_SCAN_REQ && rx_pdu[1] == 12u) {
			n.req++;
			if (*(uint32_t *)&rx_pdu[8] == *(uint32_t *)&adv_pdu[2] &&
			    *(uint16_t *)&rx_pdu[12] == *(uint16_t *)&adv_pdu[6]) {
				uint32_t d = delay_us * CH572_HCLK_MHZ;

				n.req_us++;
				state = ANSWER;
				if (SysTick->CNT - t > d) {
					n.late++;
				}
				while (SysTick->CNT - t < d) {
				}
				send(rsp_pdu, wait_us);
				n.call_cyc = SysTick->CNT - t - d;
				return;
			}
		} else if (type == PDU_CONNECT_IND) {
			n.conn++;
		}
	} else if ((sta & RF_STATE_RX_CRCERR) != 0u) {
		n.crcerr++;
	} else {
		n.timeout++;
	}
	state = IDLE;
	pending = true;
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

static void radio_init(void)
{
	rfRoleConfig_t conf = {
		.rfProcessCB = on_radio,
		.processMask = RF_STATE_RX | RF_STATE_RX_CRCERR | RF_STATE_TX_FINISH |
			       RF_STATE_TIMEOUT,
	};

	sys_safe_access_enable();
	R32_MISC_CTRL = (R32_MISC_CTRL & ~(0x3Fu << 24)) | (0xEu << 24);
	sys_safe_access_disable();
	(void)RFRole_BasicInit(&conf);
	tx.accessAddress = ADV_AA;
	tx.crcInit = ADV_CRC_INIT;
	tx.crcPoly = ADV_CRC_POLY;
	tx.properties = PHY_MODE_PHY_1M | BB_WHITENING_CH;
	tx.txPowerVal = LL_TX_PWR_0_DBM;
	rx.accessAddress = ADV_AA;
	rx.crcInit = ADV_CRC_INIT;
	rx.crcPoly = ADV_CRC_POLY;
	rx.properties = PHY_MODE_PHY_1M | BB_WHITENING_CH;
	rx.rxDMA = (uint32_t)rx_pdu;
	rx.rxMaxLen = 40u;
	rx.timeOut = T_IFS_LISTEN_US * 2u;
	PFIC_EnableIRQ(BLEB_IRQn);
	PFIC_EnableIRQ(BLEL_IRQn);
}

static void advertise(uint8_t i)
{
	tx.whiteChannel = adv_ch[i];
	tx.frequency = adv_khz[i];
	rx.whiteChannel = adv_ch[i];
	rx.frequency = adv_khz[i];
	state = ADV;
	send(adv_pdu, 80u);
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
	bool on = false;
	uint32_t due = 0u;
	uint32_t started = 0u;

	ch572_board_init();
	radio_init();
	for (;;) {
		uint32_t ms = ch572_uptime_ms();
		int c = ch572_getc();

		ch572_board_poll();
		if (state != IDLE && (uint32_t)(ms - started) > 5u) {
			(void)RFRole_Stop(); /* an end that never came */
			state = IDLE;
			n.timeout += 1000000u;
		}
		if (state == IDLE && pending && chan < 2u) {
			pending = false;
			started = ms;
			advertise(++chan);
		} else if (state == IDLE && on && (int32_t)(ms - due) >= 0) {
			/* Not in step with a scanner: 0 to 15 ms more. */
			due = ms + ADV_PERIOD_MS + ((SysTick->CNT >> 4) & 15u);
			pending = false;
			started = ms;
			chan = 0u;
			advertise(0u);
		}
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
			on = number(&line[1]) != 0u;
			break;
		case 'd':
			delay_us = number(&line[1]);
			break;
		case 'w':
			wait_us = number(&line[1]);
			break;
		case 'z':
			memset((void *)&n, 0, sizeof(n));
			break;
		case 's':
			ch572_printf("ch572 ble_spike: on %u d %u w %u | adv %u rx %u crcerr %u "
				     "timeout %u req %u for us %u connect %u answered %u late %u, "
				     "call %u cycles, len %u\r\n",
				     on, (unsigned int)delay_us, (unsigned int)wait_us,
				     (unsigned int)n.adv, (unsigned int)n.rx,
				     (unsigned int)n.crcerr, (unsigned int)n.timeout,
				     (unsigned int)n.req, (unsigned int)n.req_us,
				     (unsigned int)n.conn, (unsigned int)n.rsp,
				     (unsigned int)n.late, (unsigned int)n.call_cyc,
				     (unsigned int)n.last_len);
			break;
		default:
			break;
		}
	}
}
