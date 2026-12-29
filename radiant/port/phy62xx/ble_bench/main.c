/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_bench - an advertiser on channel 37, for timer/ to ask and to time:
 * D2:41:44:52:00:01 answers a scan request for its address, and nothing else, as
 * ble_link.c does. The interrupt checks the request, and triggers the radio at a
 * set time.
 *
 * Console: s status; I <n> moves the answers by n/4 us (at most 160 either way);
 * U <0|1> the load; R, C, q, L, J as in every image.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "app_board.h"
#include "ble_radio.h"
#include "phy62xx_app_board.h"
#include "trainer_sim_model.h"

#define PERIOD_US 20000u
#define LISTEN_US 400u
#define LOST_US 5000u

/* Type and TxAdd, length, address (lowest first), data. */
static uint8_t adv[16] __attribute__((aligned(4))) = {
	0x40, 6 + 3, 1, 0, 0x52, 0x44, 0x41, 0xD2, 2, 0x01, 0x06,
};
static uint8_t rsp[16] __attribute__((aligned(4))) = {
	0x44, 6 + 4, 1, 0, 0x52, 0x44, 0x41, 0xD2, 3, 0x09, 'P', '1',
};
/* timer/'s own address (its ScanA): its requests are counted apart from those
 * of other scanners nearby. */
static const uint8_t timer_addr[6] = {0x99, 0x00, 0x52, 0x44, 0x41, 0xD2};

static volatile enum { IDLE, ADV, LISTEN, ANSWER } state;
static uint32_t started, due;

static volatile struct {
	uint32_t adv, req, other, broken, silent, lost;
	uint32_t anchor; /* cycles: the radio's own time of the last packet */
} stats;

/*
 * The load, console U 1: what the trainer's processor does, without its pauses.
 * - The trainer's own model runs back to back (in the trainer 4 times a second):
 *   long divisions, and the clock's short interrupt lock between two ticks.
 * - A line on the console every 20 ms, about a tenth of what the UART can send.
 * - The interrupt works LOAD_THINK_US longer before its answer is ready, for what
 *   ble_conn.c does with a connection's packet.
 */
#define LOAD_THINK_US 20u
static volatile bool loaded;
static struct trainer_sim_model model;
static uint32_t ticks_run;

static void load(void)
{
	static uint32_t next;
	struct trainer_report r;

	trainer_sim_model_tick(&model, 250u, &r);
	ticks_run++;
	if ((int32_t)(ble_radio_ticks() - next) >= 0) {
		next = ble_radio_ticks() + BLE_T(20000u);
		app_board_printf("load %u %u W\r\n", (unsigned int)ticks_run, r.power_w);
	}
}

void ble_link_sent(void)
{
	if (state != ADV) {
		state = IDLE;
		return;
	}
	state = LISTEN;
	stats.adv++;
	ble_radio_listen(LISTEN_US);
}

void ble_link_silent(void)
{
	stats.silent++;
	state = IDLE;
}

void ble_link_heard(const uint8_t *pdu, bool good, uint32_t start)
{
	(void)start;
	stats.anchor = ble_radio_anchor();
	state = IDLE;
	if (!good) {
		stats.broken++;
		return;
	}
	if ((pdu[0] & 15u) != 3u || pdu[1] != 12u || memcmp(&pdu[8], &adv[2], 6u) != 0) {
		return;
	}
	if (memcmp(&pdu[2], timer_addr, 6u) == 0) {
		stats.req++;
	} else {
		stats.other++;
	}
	if (loaded) {
		uint32_t from = ble_radio_ticks();

		while (ble_radio_ticks() - from < BLE_T(LOAD_THINK_US)) {
		}
	}
	if (ble_radio_answer(rsp)) {
		state = ANSWER;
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
	app_board_printf("adv %u timer's %u others' %u broken %u silent %u lost %u anchor %u cyc\r\n",
			 (unsigned int)stats.adv, (unsigned int)stats.req,
			 (unsigned int)stats.other, (unsigned int)stats.broken,
			 (unsigned int)stats.silent, (unsigned int)stats.lost,
			 (unsigned int)stats.anchor);
	app_board_printf("late %u think %u/4 us unasked %u empty %u, I %d/4 us, load %s %u\r\n",
			 (unsigned int)ble_radio_stats.late, (unsigned int)ble_radio_stats.think_max,
			 (unsigned int)ble_radio_stats.unasked, (unsigned int)ble_radio_stats.empty,
			 (int)ble_radio_trim, loaded ? "on" : "off", (unsigned int)ticks_run);
	app_board_printf("handler %d..%d/4 us after the anchor, %u times\r\n",
			 (int)ble_radio_stats.irq_min, (int)ble_radio_stats.irq_max,
			 (unsigned int)ble_radio_stats.irq_n);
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
	} else if (line[0] == 'U') {
		loaded = app_console_number(&line[1]) != 0;
	}
	status();
}

int main(void)
{
	app_board_init();
	trainer_sim_model_init(&model);
	ble_radio_start();
	app_board_printf("ble_bench\r\n");
	due = ble_radio_ticks();
	for (;;) {
		uint32_t now = ble_radio_ticks();

		if (state != IDLE) {
			if (now - started > BLE_T(LOST_US)) {
				ble_radio_stop();
				stats.lost++;
				state = IDLE;
			}
		} else if ((int32_t)(now - due) >= 0) {
			due = now + BLE_T(PERIOD_US);
			started = now;
			state = ADV;
			ble_radio_tune(37u, 0x8E89BED6u, 0x555555u);
			ble_radio_send(adv);
		}
		if (loaded) {
			load();
		}
		console();
		app_board_poll();
	}
}
