/* SPDX-License-Identifier: Apache-2.0 */
/*
 * hr_sensor.c - an ANT+ heart-rate sensor with no operating system, for any
 * chip with a RadiANT port (port/README.md). One main loop.
 *
 * The beats are simulated, at a rate the console sets: a real sensor calls
 * beat() from its detector. The pages are the whole profile's
 * (radiant_profile_hr.h): the toggle, page 4 with the previous beat, the
 * background pages, and page 70 requests.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_profile_hr.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_radio_simple.h>

#include "hr_board.h"

#ifndef HR_DEVICE_NUMBER
#define HR_DEVICE_NUMBER 40277u
#endif
#ifndef HR_TRANS_TYPE
#define HR_TRANS_TYPE 1u
#endif
#ifndef HR_BPM
#define HR_BPM 72u
#endif
/* radiant_ant_channel_radio_tx_power_set()'s level: 3 is 0 dBm. */
#ifndef HR_TX_POWER_LEVEL
#define HR_TX_POWER_LEVEL 3u
#endif

#define HR_CHANNEL 0u
#define HR_NETWORK 0u
#define HR_DEVICE_TYPE 0x78u
#define HR_PERIOD 8070u /* 4.06 messages a second */
#define HR_RF_FREQ 57u

/* The ANT+ network key, as published by thisisant.com for ANT+ products. */
static const uint8_t ant_plus_key[8] = {0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45};

static struct radiant_profile_hr hr;
static uint32_t bpm = HR_BPM;
static radiant_time_t beat_due;
static uint32_t operating_s;
static radiant_time_t second_due;

static struct {
	uint32_t tx, rx_acked, rx_other, requests, collisions;
	uint32_t poll_max_us; /* the longest radiant_ant_poll() */
	uint32_t loop_max_us; /* the longest time between two of them */
} counts;

/* ── The heart ────────────────────────────────────────────────────────── */

static void beat(radiant_time_t at)
{
	/* 1/1024 s, wrapping at 64 s. */
	radiant_profile_hr_beat(&hr, (uint16_t)((at * 128u) / 125000u));
	radiant_profile_hr_set_computed(&hr, (uint8_t)bpm);
}

static void heart(radiant_time_t now)
{
	if (now >= second_due) {
		second_due += 1000000u;
		radiant_profile_hr_set_operating_time(&hr, ++operating_s);
	}
	if (bpm != 0u && now >= beat_due) {
		beat(beat_due);
		beat_due += 60000000u / bpm;
	}
}

/* ── The radio ────────────────────────────────────────────────────────── */

static void next_page(void)
{
	uint8_t body[8];

	if (radiant_profile_hr_next(&hr, radiant_radio_now(), body) != RADIANT_PROFILE_SLOT_IDLE) {
		(void)radiant_ant_broadcast_message_tx(HR_CHANNEL, sizeof(body), body);
	}
}

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID && msg->len >= 9u) {
		counts.rx_acked++;
		if (msg->data[1] == RADIANT_PROFILE_COMMON_PAGE_70 &&
		    radiant_profile_hr_handle_request(&hr, &msg->data[1]) == 0) {
			counts.requests++;
		}
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE && msg->data[0] == HR_CHANNEL) {
		if (msg->data[2] == RADIANT_WIRE_EVENT_TX) {
			counts.tx++;
			next_page();
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_COLLISION) {
			counts.collisions++;
		}
		return;
	}
	counts.rx_other++;
}

static bool radio_open(void)
{
	return radiant_ant_init() == RADIANT_WIRE_RESPONSE_NO_ERROR &&
	       radiant_ant_network_address_set(HR_NETWORK, ant_plus_key) == 0u &&
	       radiant_ant_channel_assign(HR_CHANNEL, RADIANT_WIRE_CHANNEL_TYPE_MASTER, HR_NETWORK,
					  0u) == 0u &&
	       radiant_ant_channel_id_set(HR_CHANNEL, HR_DEVICE_NUMBER, HR_DEVICE_TYPE,
					  HR_TRANS_TYPE) == 0u &&
	       radiant_ant_channel_period_set(HR_CHANNEL, HR_PERIOD) == 0u &&
	       radiant_ant_channel_radio_freq_set(HR_CHANNEL, HR_RF_FREQ) == 0u &&
	       radiant_ant_channel_radio_tx_power_set(HR_CHANNEL, HR_TX_POWER_LEVEL, 0u) == 0u &&
	       radiant_ant_channel_open(HR_CHANNEL) == 0u;
}

/* ── The console ──────────────────────────────────────────────────────── */

static void status(void)
{
	const struct rs_stats *r = rs_stats_get();

	hr_board_printf("hr #%u type %u: bpm %u beats %u tx %u acked %u requests %u other %u "
			"collisions %u poll %u us loop %u us\r\n",
			HR_DEVICE_NUMBER, HR_TRANS_TYPE, (unsigned int)bpm, hr.beats,
			(unsigned int)counts.tx, (unsigned int)counts.rx_acked,
			(unsigned int)counts.requests, (unsigned int)counts.rx_other,
			(unsigned int)counts.collisions, (unsigned int)counts.poll_max_us,
			(unsigned int)counts.loop_max_us);
	hr_board_printf("radio: tx %u failed %u rx %u crc %u outside %u late %u/%u us arm late %u "
			"busy %u lost %u spurious %u aborts %u replies %u time left min %d mean %d us\r\n",
			(unsigned int)r->tx_ok, (unsigned int)r->tx_failed, (unsigned int)r->rx_ok,
			(unsigned int)r->rx_crc_fail, (unsigned int)r->window_drops,
			(unsigned int)r->late, (unsigned int)r->late_max_us,
			(unsigned int)r->arm_late, (unsigned int)r->arm_busy,
			(unsigned int)r->engine_lost, (unsigned int)r->spurious,
			(unsigned int)r->aborts, (unsigned int)r->replies,
			(int)r->reply_left_min_us,
			r->replies != 0u ? (int)r->reply_left_sum_us / (int)r->replies : 0);
	hr_board_printf("windows %u of %u us, frames at min %u mean %u max %u us\r\n",
			(unsigned int)r->windows, (unsigned int)r->window_us,
			(unsigned int)r->at_min_us,
			r->rx_ok != 0u ? (unsigned int)(r->at_sum_us / r->rx_ok) : 0u,
			(unsigned int)r->at_max_us);
	hr_board_status();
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

static void console(void)
{
	static char line[32];
	static uint8_t n;
	int c = hr_board_getc();

	if (c < 0) {
		return;
	}
	if (c != '\r' && c != '\n') {
		if (n < sizeof(line) - 1u) {
			line[n++] = (char)c;
		}
		return;
	}
	line[n] = '\0';
	if (n != 0u && hr_board_command(line) == 0) {
		switch (line[0]) {
		case 's':
			status();
			break;
		case 'z': /* the maxima again */
			counts.poll_max_us = 0u;
			counts.loop_max_us = 0u;
			break;
		case 'b':
			bpm = number(&line[1]) % 256u;
			beat_due = radiant_radio_now();
			break;
		default:
			hr_board_printf("s status, z clear the maxima, b <bpm>\r\n");
			break;
		}
	}
	n = 0u;
}

int main(void)
{
	struct radiant_profile_hr_cfg cfg;
	radiant_time_t last;

	hr_board_init();
	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 255u; /* development */
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 1u;
	cfg.id.sw_revision_supplemental = 0xFFu;
	cfg.id.serial_number = HR_DEVICE_NUMBER;
	cfg.manufacturer_id_8 = 255u;
	cfg.model_number_8 = 1u;
	cfg.hw_version = 1u;
	cfg.sw_version = 1u;
	cfg.beats_computed = true; /* from `bpm`: there is no real heart here */
	if (radiant_profile_hr_init(&hr, &cfg) != 0 || !radio_open()) {
		hr_board_printf("heart-rate sensor: start refused\r\n");
		for (;;) {
			hr_board_poll();
		}
	}
	last = radiant_radio_now();
	beat_due = last;
	second_due = last + 1000000u;
	heart(last);
	/* The first page; EVENT_TX asks for each one after it. */
	next_page();
	status();
	for (;;) {
		radiant_time_t t = radiant_radio_now();
		radiant_time_t after;

		if (t - last > counts.loop_max_us) {
			counts.loop_max_us = (uint32_t)(t - last);
		}
		last = t;
		(void)radiant_ant_poll();
		after = radiant_radio_now();
		if (after - t > counts.poll_max_us) {
			counts.poll_max_us = (uint32_t)(after - t);
		}
		heart(after);
		console();
		hr_board_poll();
	}
}
