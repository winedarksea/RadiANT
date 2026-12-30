/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_answer_timer, for an nRF52 DK (nrf52dk/nrf52832): asks boards of ours for
 * their scan response, as any scanner does, and measures the gap between the
 * request's end and the answer's start. Bluetooth wants 150 us, +/- 2.
 *
 * It transmits only to the addresses in board[] below. The radio's own device
 * address match (DAB/DAP, DEVMATCH) recognises them while their advertisement is
 * still arriving, and only then is the transmitter armed: for any other
 * advertiser nothing is ever enabled.
 *
 * The times. The radio's events are captured by a 16 MHz timer through PPI, so
 * the processor's speed is not in the result. From the request's END (CC0) to the
 * answer's ADDRESS (CC1), as Zephyr's controller takes the nRF52832
 * (zephyr/subsys/bluetooth/controller/ll_sw/nordic/):
 * - on receive an event is 9.4 us after its bit on the air
 *   (hal/nrf5/radio/radio_nrf52832.h:117, RX_CHAIN_DELAY_1M), so the answer's
 *   access address ended at CC1 - 9.4, and it began 40 us before that;
 * - on send the END event is 0.6 us after the last bit on the air
 *   (radio_nrf52832.h:113, TX_CHAIN_DELAY, used with that sign in
 *   lll/lll_adv.c:1210-1212: a response's address is awaited at
 *   END + 150 + 40 + 9.4 - 0.6). Nordic's nRF52840 specification says the same
 *   in words: the last bit is on the air just before the END event.
 * So gap = CC1 - CC0 - 40 - (9.4 - 0.6) = CC1 - CC0 - 48.8 us.
 *
 * The check of those two delays: our own request. The radio sends it by its TIFS
 * register, in the one mode that the nRF52832's specification qualifies it for
 * (Ble_1Mbit, default ramp-up; RADIO chapter, "Interframe spacing"), 150 us after
 * the last bit of the advertisement, on the air. Its two events have the same two
 * delays the other way round: request's ADDRESS - advertisement's END =
 * gap + 40 - 8.8. So its row reads 150 if 8.8 is right, and 150 + d if the true
 * figure is 8.8 - d; a board's true gap is then its row + d. The two ways lean on
 * different things: published delays, and the radio's own spacing. How exact that
 * spacing is, the specification does not say, so this is a check and not a
 * calibration. The timer adds 1/16 us at each event.
 *
 * With -DTIMER_LISTEN=ON it sends nothing and needs neither figure: "listen"
 * below.
 *
 * Every 5 s: a row for each board it has asked.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <soc.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#define US 16 /* timer ticks */
/* Preamble and access address, and the two delays' difference, to a tick. */
#define DELAYS ((88 * US + 5) / 10)
#define FIXED ((40 * US) + DELAYS)
#define FIXED_OWN ((40 * US) - DELAYS) /* for our own request */

/* The trainer's address carries its device number (trainer_ble.c). */
#ifndef TIMER_TRAINER_NUMBER
#define TIMER_TRAINER_NUMBER 40278
#endif

/* Lowest byte first, all random addresses. The last one is the board that checks
 * the ruler: -DTIMER_CHECK_ADDR=C0:11:22:33:44:55 (CMakeLists.txt). */
static const uint8_t board[][6] = {
	{0x01, 0x00, 0x52, 0x44, 0x41, 0xD2}, /* ble_bench */
	{TIMER_TRAINER_NUMBER & 0xFF, TIMER_TRAINER_NUMBER >> 8, 0x52, 0x44, 0x41, 0xD2},
#ifdef TIMER_CHECK_BYTES
	{TIMER_CHECK_BYTES},
#endif
};
#define BOARDS ((int)(sizeof(board) / sizeof(board[0])))

/* The distribution: bins of 0.25 us from 147 to 153 us, and what is outside. */
#define BIN (US / 4)
#define BIN_FIRST (147 * US)
#define BINS 24

static uint8_t heard[64] __aligned(4), answer[64] __aligned(4);
/* 64 as well: the listening image receives into it, and that may be any packet. */
static uint8_t request[64] __aligned(4) = {
	0x43, 12, 0x99, 0, 0x52, 0x44, 0x41, 0xD2, /* type, length, our address */
};

static struct row {
	uint32_t asked, answers, broken, none, outside;
	int32_t min, max;
	int64_t sum;
	uint32_t low, high, bin[BINS];
} rows[BOARDS];

/* Our own requests' gap, by the same two delays; when listening, the length of
 * the requests heard. */
static struct {
	uint32_t n;
	int32_t min, max;
	int64_t sum;
} own;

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
	(void)wait(&NRF_RADIO->EVENTS_DISABLED, 200);
}

static void clear(void)
{
	NRF_RADIO->EVENTS_ADDRESS = 0;
	NRF_RADIO->EVENTS_END = 0;
	NRF_RADIO->EVENTS_DISABLED = 0;
	NRF_RADIO->EVENTS_DEVMATCH = 0;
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
	/* Our boards, and no others: enable and TxAdd (random) for each. */
	for (int i = 0; i < BOARDS; i++) {
		const uint8_t *a = board[i];

		NRF_RADIO->DAB[i] = (uint32_t)a[0] | (uint32_t)a[1] << 8 |
				    (uint32_t)a[2] << 16 | (uint32_t)a[3] << 24;
		NRF_RADIO->DAP[i] = (uint32_t)a[4] | (uint32_t)a[5] << 8;
		NRF_RADIO->DACNF |= (1u << i) | (1u << (8 + i));
	}
}

static void count(struct row *r, int32_t gap)
{
	r->min = r->answers == 0u ? gap : MIN(r->min, gap);
	r->max = r->answers == 0u ? gap : MAX(r->max, gap);
	r->answers++;
	r->sum += gap;
	r->outside += (gap < 148 * US || gap > 152 * US) ? 1u : 0u;
	if (gap < BIN_FIRST) {
		r->low++;
	} else if (gap >= BIN_FIRST + BINS * BIN) {
		r->high++;
	} else {
		r->bin[(gap - BIN_FIRST) / BIN]++;
	}
}

#ifdef TIMER_LISTEN
/*
 * listen: another scanner asks, and we hear both the request and the answer. Both
 * events of the gap come from this one receiver, so its delay cancels out, and no
 * transmitter of ours is in it: gap = answer's ADDRESS - request's END - 40 us.
 * What is left is a possible difference between how late ADDRESS and END come. The
 * request itself shows it: from its ADDRESS to its END there must be 136 us (the
 * header, two addresses and the CRC: 17 bytes).
 */
static void ask(void)
{
	uint32_t i, from, begin, end;
	int32_t length;

	NRF_RADIO->MODECNF0 = RADIO_MODECNF0_RU_Fast << RADIO_MODECNF0_RU_Pos;
	NRF_RADIO->TIFS = 0;
	NRF_RADIO->PACKETPTR = (uint32_t)heard;
	NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk;
	clear();
	NRF_RADIO->TASKS_RXEN = 1;
	from = now();
	while (NRF_RADIO->EVENTS_DEVMATCH == 0u) {
		if (NRF_RADIO->EVENTS_DISABLED != 0u || now() - from > 50000u * US) {
			off();
			return;
		}
	}
	if (!wait(&NRF_RADIO->EVENTS_DISABLED, 1000)) {
		off();
		return;
	}
	i = NRF_RADIO->DAI;
	if (NRF_RADIO->CRCSTATUS == 0u || i >= (uint32_t)BOARDS || heard[1] < 6u ||
	    ((heard[0] & 15u) != 0u && (heard[0] & 15u) != 6u) ||
	    memcmp(&heard[2], board[i], 6) != 0) {
		return;
	}
	NRF_RADIO->PACKETPTR = (uint32_t)request;
	clear();
	NRF_RADIO->TASKS_RXEN = 1;
	if (!wait(&NRF_RADIO->EVENTS_ADDRESS, 300) || !wait(&NRF_RADIO->EVENTS_DISABLED, 1000)) {
		off(); /* nobody asked */
		return;
	}
	begin = NRF_TIMER0->CC[1];
	end = NRF_TIMER0->CC[0];
	if (NRF_RADIO->CRCSTATUS == 0u || (request[0] & 15u) != 3u || request[1] != 12u ||
	    memcmp(&request[8], board[i], 6) != 0) {
		return;
	}
	NRF_RADIO->PACKETPTR = (uint32_t)answer;
	clear();
	NRF_RADIO->TASKS_RXEN = 1;
	length = (int32_t)(end - begin);
	own.min = own.n == 0u ? length : MIN(own.min, length);
	own.max = own.n == 0u ? length : MAX(own.max, length);
	own.sum += length;
	own.n++;
	rows[i].asked++;
	if (!wait(&NRF_RADIO->EVENTS_ADDRESS, 1500)) {
		off();
		rows[i].none++;
		return;
	}
	from = NRF_TIMER0->CC[1];
	if (!wait(&NRF_RADIO->EVENTS_DISABLED, 1000)) {
		off();
		rows[i].broken++;
		return;
	}
	if (NRF_RADIO->CRCSTATUS == 0u || (answer[0] & 15u) != 4u ||
	    memcmp(&answer[2], board[i], 6) != 0) {
		rows[i].broken++;
		return;
	}
	count(&rows[i], (int32_t)(from - end) - 40 * US);
}
#else
/* One advertisement of ours, one question, one answer. */
static void ask(void)
{
	struct row *r;
	uint32_t end, from, i, heard_end;
	int32_t gap;

	/* Ramp-up as usual, for the request: the radio then keeps TIFS by itself.
	 * No DISABLED_TXEN yet: nothing may be sent. */
	NRF_RADIO->MODECNF0 = RADIO_MODECNF0_RU_Default << RADIO_MODECNF0_RU_Pos;
	NRF_RADIO->TIFS = 150;
	NRF_RADIO->PACKETPTR = (uint32_t)heard;
	NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk;
	clear();
	NRF_RADIO->TASKS_RXEN = 1;
	from = now();
	while (NRF_RADIO->EVENTS_DEVMATCH == 0u) {
		if (NRF_RADIO->EVENTS_DISABLED != 0u || now() - from > 50000u * US) {
			off(); /* not ours, or nothing */
			return;
		}
	}
	/* Ours, and the rest of it is still coming: the request follows 150 us
	 * after its end. */
	NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk |
			    RADIO_SHORTS_DISABLED_TXEN_Msk;
	if (!wait(&NRF_RADIO->EVENTS_DISABLED, 1000)) {
		off();
		return;
	}
	/* The transmitter is not on the air for 150 us: off() still stops it.
	 * Only what can be asked: ADV_IND and ADV_SCAN_IND. */
	i = NRF_RADIO->DAI;
	if (NRF_RADIO->CRCSTATUS == 0u || i >= (uint32_t)BOARDS || heard[1] < 6u ||
	    ((heard[0] & 15u) != 0u && (heard[0] & 15u) != 6u) ||
	    memcmp(&heard[2], board[i], 6) != 0) {
		off();
		return;
	}
	r = &rows[i];
	heard_end = NRF_TIMER0->CC[0]; /* the request's END comes 0.3 ms later */
	request[0] = 0x43u | 0x80u; /* both addresses random */
	memcpy(&request[8], board[i], 6);
	NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk;
	NRF_RADIO->PACKETPTR = (uint32_t)request;
	clear();
	if (!wait(&NRF_RADIO->EVENTS_DISABLED, 1000)) {
		off();
		return;
	}
	end = NRF_TIMER0->CC[0];
	r->asked++;
	gap = (int32_t)(NRF_TIMER0->CC[1] - heard_end) - FIXED_OWN;
	own.min = own.n == 0u ? gap : MIN(own.min, gap);
	own.max = own.n == 0u ? gap : MAX(own.max, gap);
	own.sum += gap;
	own.n++;

	/* Listening again must be quick: the fast ramp-up, 40 us. */
	NRF_RADIO->MODECNF0 = RADIO_MODECNF0_RU_Fast << RADIO_MODECNF0_RU_Pos;
	NRF_RADIO->TIFS = 0;
	NRF_RADIO->PACKETPTR = (uint32_t)answer;
	clear();
	NRF_RADIO->TASKS_RXEN = 1;
	/* A late answer must be seen as late, not as none: gaps up to 1.4 ms. */
	if (!wait(&NRF_RADIO->EVENTS_ADDRESS, 1500)) {
		off();
		r->none++;
		return;
	}
	from = NRF_TIMER0->CC[1];
	if (!wait(&NRF_RADIO->EVENTS_DISABLED, 1000)) {
		off();
		r->broken++;
		return;
	}
	if (NRF_RADIO->CRCSTATUS == 0u || (answer[0] & 15u) != 4u ||
	    memcmp(&answer[2], board[i], 6) != 0) {
		r->broken++;
		return;
	}
	count(r, (int32_t)(from - end) - FIXED);
}
#endif

static void print_us(const char *name, int32_t ticks)
{
	int32_t hundredths = ticks * 100 / US;

	printk(" %s %s%d.%02d", name, hundredths < 0 ? "-" : "",
	       (hundredths < 0 ? -hundredths : hundredths) / 100,
	       (hundredths < 0 ? -hundredths : hundredths) % 100);
}

static void print_row(int i)
{
	const struct row *r = &rows[i];
	const uint8_t *a = board[i];
	/* At least 1000 answers, 99 % of the asked, none outside 148 to 152. */
	bool pass = r->answers >= 1000u && (uint64_t)r->answers * 100u >= (uint64_t)r->asked * 99u &&
		    r->outside == 0u;

	printk("%02X:%02X:%02X:%02X:%02X:%02X asked %u answered %u (%u.%u %%) none %u broken %u\n",
	       a[5], a[4], a[3], a[2], a[1], a[0], r->asked, r->answers,
	       (uint32_t)((uint64_t)r->answers * 100u / r->asked),
	       (uint32_t)((uint64_t)r->answers * 1000u / r->asked % 10u), r->none, r->broken);
	if (r->answers == 0u) {
		printk(" FAIL\n");
		return;
	}
	print_us("min", r->min);
	print_us("mean", (int32_t)(r->sum / (int64_t)r->answers));
	print_us("max", r->max);
	printk(" outside %u %s\n", r->outside, pass ? "PASS" : "FAIL (or not yet 1000)");
	printk(" below 147: %u;", r->low);
	for (int b = 0; b < BINS; b++) {
		if (r->bin[b] != 0u) {
			print_us("", BIN_FIRST + b * BIN);
			printk(": %u;", r->bin[b]);
		}
	}
	printk(" 153 and above: %u\n", r->high);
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
		printk("gap, us (150 +/- 2 wanted); bins of 0.25 us by their lower edge\n");
		if (own.n != 0u) {
#ifdef TIMER_LISTEN
			printk("listening: requests of 136 us, heard %u", own.n);
#else
			printk("own requests %u", own.n);
#endif
			print_us("min", own.min);
			print_us("mean", (int32_t)(own.sum / (int64_t)own.n));
			print_us("max", own.max);
			printk("\n");
		}
		for (int i = 0; i < BOARDS; i++) {
			if (rows[i].asked != 0u) {
				print_row(i);
			}
		}
	}
}
