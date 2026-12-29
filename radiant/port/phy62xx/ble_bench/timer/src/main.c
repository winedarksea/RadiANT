/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_answer_timer, for an nRF52 DK (nrf52dk/nrf52832): asks every Bluetooth
 * advertiser it hears on channel 37 for its scan response, as any scanner does,
 * and measures the gap between the request's end and the answer's start.
 * Bluetooth wants 150 us, +/- 2.
 *
 * The radio's own events are captured by a 16 MHz timer through PPI, so the
 * processor's speed is not in the result. The two constants are the chip's
 * delays between the air and those events, as Zephyr's controller has them
 * (radio_nrf52832.h): 0.6 us on send, 9.4 us on receive.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <soc.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#define US 16                         /* timer ticks */
#define FIXED ((40 * US) + (10 * US)) /* preamble and address; the two delays */
#define ROWS 12

static uint8_t heard[64] __aligned(4), answer[64] __aligned(4);
static uint8_t request[16] __aligned(4) = {
	0x43, 12, 0x99, 0, 0x52, 0x44, 0x41, 0xD2, /* type, length, our address */
};

static struct row {
	uint8_t addr[6];
	uint32_t asked, answers, broken, outside;
	int32_t min, max;
	int64_t sum;
} rows[ROWS];

static struct row *find(const uint8_t *addr)
{
	for (int i = 0; i < ROWS; i++) {
		if (rows[i].asked == 0u) {
			memcpy(rows[i].addr, addr, 6);
			rows[i].min = INT32_MAX;
			rows[i].max = INT32_MIN;
			return &rows[i];
		}
		if (memcmp(rows[i].addr, addr, 6) == 0) {
			return &rows[i];
		}
	}
	return NULL;
}

static uint32_t now(void)
{
	NRF_TIMER0->TASKS_CAPTURE[2] = 1;
	return NRF_TIMER0->CC[2];
}

static bool wait(volatile uint32_t *event, uint32_t us)
{
	uint32_t from = now();

	while (*event == 0u) {
		if (now() - from > us * US) {
			return false;
		}
	}
	return true;
}

static void off(void)
{
	NRF_RADIO->SHORTS = 0;
	NRF_RADIO->EVENTS_DISABLED = 0;
	NRF_RADIO->TASKS_DISABLE = 1;
	(void)wait(&NRF_RADIO->EVENTS_DISABLED, 100);
}

static void clear(void)
{
	NRF_RADIO->EVENTS_ADDRESS = 0;
	NRF_RADIO->EVENTS_END = 0;
	NRF_RADIO->EVENTS_DISABLED = 0;
}

static void setup(void)
{
	NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
	NRF_CLOCK->TASKS_HFCLKSTART = 1; /* the crystal: the timer's and the radio's clock */
	while (NRF_CLOCK->EVENTS_HFCLKSTARTED == 0u) {
	}

	NRF_TIMER0->MODE = TIMER_MODE_MODE_Timer;
	NRF_TIMER0->BITMODE = TIMER_BITMODE_BITMODE_32Bit;
	NRF_TIMER0->PRESCALER = 0;
	NRF_TIMER0->TASKS_START = 1;
	NRF_PPI->CH[0].EEP = (uint32_t)&NRF_RADIO->EVENTS_END;
	NRF_PPI->CH[0].TEP = (uint32_t)&NRF_TIMER0->TASKS_CAPTURE[0];
	NRF_PPI->CH[1].EEP = (uint32_t)&NRF_RADIO->EVENTS_ADDRESS;
	NRF_PPI->CH[1].TEP = (uint32_t)&NRF_TIMER0->TASKS_CAPTURE[1];
	NRF_PPI->CHENSET = 3;

	NRF_RADIO->MODE = RADIO_MODE_MODE_Ble_1Mbit;
	NRF_RADIO->MODECNF0 = RADIO_MODECNF0_RU_Fast << RADIO_MODECNF0_RU_Pos;
	NRF_RADIO->FREQUENCY = 2; /* channel 37 */
	NRF_RADIO->DATAWHITEIV = 37;
	NRF_RADIO->PCNF0 = (8u << RADIO_PCNF0_LFLEN_Pos) | (1u << RADIO_PCNF0_S0LEN_Pos);
	NRF_RADIO->PCNF1 = (37u << RADIO_PCNF1_MAXLEN_Pos) | (3u << RADIO_PCNF1_BALEN_Pos) |
			   (1u << RADIO_PCNF1_WHITEEN_Pos);
	NRF_RADIO->BASE0 = 0x89BED600u;
	NRF_RADIO->PREFIX0 = 0x8Eu;
	NRF_RADIO->TXADDRESS = 0;
	NRF_RADIO->RXADDRESSES = 1;
	NRF_RADIO->CRCCNF = 3u | (1u << RADIO_CRCCNF_SKIPADDR_Pos);
	NRF_RADIO->CRCPOLY = 0x65Bu;
	NRF_RADIO->CRCINIT = 0x555555u;
	NRF_RADIO->TXPOWER = 0;
}

/* One advertisement, one question, one answer. */
static void ask(void)
{
	struct row *row;
	uint32_t end;
	int32_t gap;

	/* The radio itself starts the request 150 us after the advertisement. */
	NRF_RADIO->TIFS = 150;
	NRF_RADIO->PACKETPTR = (uint32_t)heard;
	NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk |
			    RADIO_SHORTS_DISABLED_TXEN_Msk;
	clear();
	NRF_RADIO->TASKS_RXEN = 1;
	if (!wait(&NRF_RADIO->EVENTS_DISABLED, 50000)) {
		off();
		return;
	}
	NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk;
	/* Only what can be asked: ADV_IND and ADV_SCAN_IND, with an address. */
	if (NRF_RADIO->CRCSTATUS == 0u || heard[1] < 6u ||
	    ((heard[0] & 15u) != 0u && (heard[0] & 15u) != 6u)) {
		off();
		return;
	}
	row = find(&heard[2]);
	if (row == NULL) {
		off();
		return;
	}
	request[0] = 0x43u | ((heard[0] & 0x40u) << 1);
	memcpy(&request[8], &heard[2], 6);
	NRF_RADIO->PACKETPTR = (uint32_t)request;
	clear();
	if (!wait(&NRF_RADIO->EVENTS_DISABLED, 1000)) {
		off();
		return;
	}
	end = NRF_TIMER0->CC[0];
	row->asked++;

	NRF_RADIO->TIFS = 0;
	NRF_RADIO->PACKETPTR = (uint32_t)answer;
	clear();
	NRF_RADIO->TASKS_RXEN = 1;
	if (!wait(&NRF_RADIO->EVENTS_ADDRESS, 500)) {
		off();
		return;
	}
	gap = (int32_t)(NRF_TIMER0->CC[1] - end) - FIXED;
	if (!wait(&NRF_RADIO->EVENTS_DISABLED, 1000)) {
		off();
		return;
	}
	if (NRF_RADIO->CRCSTATUS == 0u || (answer[0] & 15u) != 4u ||
	    memcmp(&answer[2], row->addr, 6) != 0) {
		row->broken++;
		return;
	}
	row->answers++;
	row->sum += gap;
	row->min = MIN(row->min, gap);
	row->max = MAX(row->max, gap);
	row->outside += (gap < 148 * US || gap > 152 * US) ? 1u : 0u;
}

static void print_us(const char *name, int32_t ticks)
{
	int32_t hundredths = ticks * 100 / US;

	printk(" %s %d.%02d", name, hundredths / 100, (hundredths < 0 ? -hundredths : hundredths) % 100);
}

int main(void)
{
	setup();
	for (;;) {
		int64_t until = k_uptime_get() + 5000;

		while (k_uptime_get() < until) {
			unsigned int key = irq_lock();

			ask();
			irq_unlock(key);
		}
		printk("gap, us (150 +/- 2 wanted)\n");
		for (int i = 0; i < ROWS && rows[i].asked != 0u; i++) {
			const struct row *r = &rows[i];

			printk("%02X:%02X:%02X:%02X:%02X:%02X asked %u answers %u broken %u",
			       r->addr[5], r->addr[4], r->addr[3], r->addr[2], r->addr[1],
			       r->addr[0], r->asked, r->answers, r->broken);
			if (r->answers != 0u) {
				print_us("min", r->min);
				print_us("mean", (int32_t)(r->sum / r->answers));
				print_us("max", r->max);
				printk(" outside %u", r->outside);
			}
			printk("\n");
		}
	}
}
