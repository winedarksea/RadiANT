/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_bench - two advertisers on channel 37, for timer/ to ask and to time:
 *
 *   D2:41:44:52:00:01  answers a scan request as ble_link.c does: the interrupt
 *                      checks it, and triggers the radio at a set time
 *   D2:41:44:52:00:02  the radio answers by itself (its RTX mode), whatever it
 *                      hears: for a bench only
 *
 * Console: s status; I <n> moves the first one's answers by n/4 us; H <n> sets
 * the second one's interval register, us; R, q, L, J as in every image.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "app_board.h"
#include "ble_radio.h"
#include "phy62xx_app_board.h"

#define PERIOD_US 20000u /* they take turns */
#define LISTEN_US 400u
#define LOST_US 5000u

/* Type and TxAdd, length, address (lowest first), data. */
static uint8_t adv[2][16] __attribute__((aligned(4))) = {
	{0x40, 6 + 3, 1, 0, 0x52, 0x44, 0x41, 0xD2, 2, 0x01, 0x06},
	{0x40, 6 + 3, 2, 0, 0x52, 0x44, 0x41, 0xD2, 2, 0x01, 0x06},
};
static uint8_t rsp[2][16] __attribute__((aligned(4))) = {
	{0x44, 6 + 4, 1, 0, 0x52, 0x44, 0x41, 0xD2, 3, 0x09, 'P', '1'},
	{0x44, 6 + 4, 2, 0, 0x52, 0x44, 0x41, 0xD2, 3, 0x09, 'P', '2'},
};

static volatile enum { IDLE, ADV, LISTEN, ANSWER } state;
static uint8_t who;
static uint32_t started, due;
static uint32_t interval_us = 62u - BLE_EXTRA_US; /* the vendor's (patch.c) */
static volatile struct {
	uint32_t adv, req, broken, silent, lost;
	uint32_t anchor; /* cycles: the radio's own time of the last packet */
} stats[2];

void ble_link_sent(void)
{
	if (state != ADV) {
		state = IDLE;
		return;
	}
	state = LISTEN;
	stats[who].adv++;
	if (who == 0u) {
		ble_radio_listen(LISTEN_US);
	} else {
		ble_radio_listen_auto(LISTEN_US, rsp[1], interval_us);
	}
}

void ble_link_silent(void)
{
	stats[who].silent++;
	state = IDLE;
}

void ble_link_heard(const uint8_t *pdu, bool good, uint32_t start)
{
	(void)start;
	stats[who].anchor = ble_radio_anchor();
	state = IDLE;
	if (!good) {
		stats[who].broken++;
	} else if (who == 1u) {
		stats[who].req++; /* its answer has gone */
	} else if ((pdu[0] & 15u) == 3u && memcmp(&pdu[8], &adv[0][2], 6u) == 0) {
		stats[who].req++;
		if (ble_radio_answer(rsp[0])) {
			state = ANSWER;
		}
	}
}

void phy62xx_app_radio_off(void)
{
	ble_radio_stop();
}

int phy62xx_app_command(const char *line)
{
	(void)line;
	return 0;
}

static void status(void)
{
	for (uint32_t i = 0u; i < 2u; i++) {
		app_board_printf("%s: adv %u requests %u broken %u silent %u lost %u anchor %u cyc\r\n",
				 i == 0u ? "interrupt" : "radio", (unsigned int)stats[i].adv,
				 (unsigned int)stats[i].req, (unsigned int)stats[i].broken,
				 (unsigned int)stats[i].silent, (unsigned int)stats[i].lost,
				 (unsigned int)stats[i].anchor);
	}
	app_board_printf("late %u think %u/4 us unasked %u empty %u, I %d/4 us H %u us\r\n",
			 (unsigned int)ble_radio_stats.late, (unsigned int)ble_radio_stats.think_max,
			 (unsigned int)ble_radio_stats.unasked, (unsigned int)ble_radio_stats.empty,
			 (int)ble_radio_trim, (unsigned int)interval_us);
	app_board_status();
}

static void console(void)
{
	const char *line = app_console_line();

	if (line == NULL) {
		return;
	}
	if (line[0] == 'I') {
		ble_radio_trim = app_console_number(&line[1]);
	} else if (line[0] == 'H') {
		interval_us = (uint32_t)app_console_number(&line[1]);
	}
	status();
}

int main(void)
{
	app_board_init();
	ble_radio_start();
	app_board_printf("ble_bench\r\n");
	due = ble_radio_ticks();
	for (;;) {
		uint32_t now = ble_radio_ticks();

		if (state != IDLE) {
			if (now - started > BLE_T(LOST_US)) {
				ble_radio_stop();
				stats[who].lost++;
				state = IDLE;
			}
		} else if ((int32_t)(now - due) >= 0) {
			who ^= 1u;
			due = now + BLE_T(PERIOD_US);
			started = now;
			state = ADV;
			ble_radio_tune(37u, 0x8E89BED6u, 0x555555u);
			ble_radio_send(adv[who]);
		}
		console();
		app_board_poll();
	}
}
