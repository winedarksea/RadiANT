/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Flash-timing capture, nRF5340 DK application core.
 *
 * Inputs P1.04 (D2), P1.05 (D3), P1.06 (D4). Each has two GPIOTE event
 * channels, rising and falling, whose events capture TIMER0 (1 MHz, crystal)
 * through DPPI, so a timestamp does not depend on how soon the interrupt
 * runs. The CPU only collects them.
 *
 * A PWM'd LED makes thousands of edges a second, so edges are grouped into
 * bursts: an edge after BURST_GAP_US of quiet starts one, and BURST_GAP_US
 * of quiet ends it. Each burst is two lines, whatever its edge count. A
 * clean on or off is a burst of one edge.
 *
 * Console lines (115200; the host must assert DTR):
 *   S 1 <mode> <gap_us>                       capture (re)started
 *   I <seq> <input> <level>                   level at the start
 *   B <seq> <input> <level> <t>               burst's first edge, level after it
 *   E <seq> <input> <level> <t> <edges>       burst's last edge, level after it
 *   H <seq> <t> <drops> <lost> <maxlat> <n0> <n1> <n2>   once a second
 * t: us, 32 bit, wraps. seq: +1 per line. drops: records lost to a full
 * queue. lost: an input's level did not alternate, so edges were missed.
 * maxlat: the longest from an edge to its handling, us; far below a PWM
 * period, so no capture register was overwritten unseen.
 *
 * Commands (one character): r capture; t self-test, clean 4 Hz square wave on
 * D5 (P1.07), all three inputs watching D5 inside the chip (no wires); p the
 * same, chopped at 2 kHz; T and P the same two, but the inputs watch D2-D4,
 * which you have wired to D5 (remove every other wire from D2-D4 first).
 */

#include <stdio.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/irq.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/drivers/clock_control/nrf_clock_control.h>

#include <hal/nrf_dppi.h>
#include <hal/nrf_egu.h>
#include <hal/nrf_gpio.h>
#include <hal/nrf_gpiote.h>
#include <hal/nrf_timer.h>

#define INPUTS 3
#define EDGE_CHANNELS (2 * INPUTS) /* GPIOTE and DPPI 0..5, TIMER0 CC 0..5 */
#define OUT_GPIOTE 6u
#define DPPI_START 7u
#define DPPI_TOGGLE 8u

#define BURST_GAP_US 5000u
#define SELFTEST_HALF_US 125000u /* t: 4 Hz */
#define SELFTEST_CHOP_US 250u    /* p: 2 kHz chop, gated at 4 Hz */

#define PIN_OUT NRF_GPIO_PIN_MAP(1, 7)

static const uint32_t pins[INPUTS] = {
	NRF_GPIO_PIN_MAP(1, 4), NRF_GPIO_PIN_MAP(1, 5), NRF_GPIO_PIN_MAP(1, 6),
};
/* Pulled to "dark" for the wiring of the runbook: D2 and D3 are active low. */
static const nrf_gpio_pin_pull_t pulls[INPUTS] = {
	NRF_GPIO_PIN_PULLUP, NRF_GPIO_PIN_PULLUP, NRF_GPIO_PIN_PULLDOWN,
};

struct record {
	uint32_t t;
	uint32_t edges;
	char type;
	uint8_t input;
	uint8_t level;
};

#define QUEUE 512u
static struct record queue[QUEUE];
static volatile uint32_t q_head, q_tail;

struct input_state {
	uint32_t t_last;
	uint32_t edges; /* of the open burst */
	uint32_t total;
	uint8_t level;
	bool active;
};

static struct input_state in[INPUTS];
static uint32_t last_capture[EDGE_CHANNELS];
static uint32_t drops, lost, max_latency;
static uint32_t seq;

static const struct device *const console = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));

/* Interrupts locked, or in the edge interrupt. */
static void push(char type, uint8_t input, uint8_t level, uint32_t t, uint32_t edges)
{
	const uint32_t next = (q_head + 1u) % QUEUE;

	if (next == q_tail) {
		drops++;
		return;
	}
	queue[q_head] = (struct record){
		.t = t, .edges = edges, .type = type, .input = input, .level = level};
	q_head = next;
}

static uint32_t now_us(uint32_t cc)
{
	nrf_timer_task_trigger(NRF_TIMER1, nrf_timer_capture_task_get((uint8_t)cc));
	return nrf_timer_cc_get(NRF_TIMER1, (nrf_timer_cc_channel_t)cc);
}

static void edge(uint8_t i, uint8_t level, uint32_t t)
{
	struct input_state *s = &in[i];

	if (level == s->level) {
		lost++;
	}
	s->total++;
	if (s->active && (int32_t)(t - s->t_last) >= (int32_t)BURST_GAP_US) {
		push('E', i, s->level, s->t_last, s->edges);
		s->active = false;
	}
	if (!s->active) {
		s->active = true;
		s->edges = 0u;
		push('B', i, level, t, 0u);
	}
	s->edges++;
	s->level = level;
	s->t_last = t;
}

static void gpiote_isr(const void *arg)
{
	ARG_UNUSED(arg);

	for (;;) {
		struct {
			uint32_t t;
			uint8_t ch;
		} got[EDGE_CHANNELS];
		int n = 0;

		for (uint8_t ch = 0; ch < EDGE_CHANNELS; ch++) {
			const nrf_gpiote_event_t ev = nrf_gpiote_in_event_get(ch);

			if (!nrf_gpiote_event_check(NRF_GPIOTE, ev)) {
				continue;
			}
			nrf_gpiote_event_clear(NRF_GPIOTE, ev);

			const uint32_t t = nrf_timer_cc_get(NRF_TIMER0, (nrf_timer_cc_channel_t)ch);

			/* Already taken: an edge between the clear and the read
			 * of the pass before. */
			if (t == last_capture[ch]) {
				continue;
			}
			last_capture[ch] = t;

			/* Insert in time order. */
			int k = n++;

			while (k > 0 && (int32_t)(got[k - 1].t - t) > 0) {
				got[k] = got[k - 1];
				k--;
			}
			got[k].t = t;
			got[k].ch = ch;
		}
		if (n == 0) {
			return;
		}

		const uint32_t latency = now_us(0u) - got[0].t;

		if (latency > max_latency) {
			max_latency = latency;
		}
		for (int k = 0; k < n; k++) {
			edge(got[k].ch / 2u, (got[k].ch & 1u) == 0u, got[k].t);
		}
	}
}

static void put_line(const char *s)
{
	while (*s != '\0') {
		uart_poll_out(console, *s++);
	}
	uart_poll_out(console, '\n');
}

/* Stops every source, then starts afresh in `mode`. */
static void start(char mode)
{
	const bool internal = mode == 't' || mode == 'p';
	const bool selftest = mode != 'r';
	const bool chopped = mode == 'p' || mode == 'P';
	char line[48];

	irq_disable(GPIOTE0_IRQn);
	nrf_timer_task_trigger(NRF_TIMER2, NRF_TIMER_TASK_STOP);
	nrf_timer_task_trigger(NRF_TIMER2, NRF_TIMER_TASK_CLEAR);
	for (uint8_t ch = 0; ch <= OUT_GPIOTE; ch++) {
		nrf_gpiote_te_default(NRF_GPIOTE, ch);
	}

	q_head = q_tail = 0u;
	drops = lost = max_latency = 0u;
	seq = 0u;
	/* 'p' may have left it off. */
	nrf_dppi_channels_enable(NRF_DPPIC, BIT(DPPI_TOGGLE));

	nrf_gpio_cfg_default(PIN_OUT);
	if (selftest) {
		nrf_gpio_pin_clear(PIN_OUT);
		nrf_gpio_cfg(PIN_OUT, NRF_GPIO_PIN_DIR_OUTPUT, NRF_GPIO_PIN_INPUT_CONNECT,
			     NRF_GPIO_PIN_NOPULL, NRF_GPIO_PIN_S0S1, NRF_GPIO_PIN_NOSENSE);
		nrf_gpiote_task_configure(NRF_GPIOTE, OUT_GPIOTE, PIN_OUT,
					  NRF_GPIOTE_POLARITY_TOGGLE, NRF_GPIOTE_INITIAL_VALUE_LOW);
		nrf_gpiote_task_enable(NRF_GPIOTE, OUT_GPIOTE);
		nrf_timer_cc_set(NRF_TIMER2, NRF_TIMER_CC_CHANNEL0,
				 chopped ? SELFTEST_CHOP_US : SELFTEST_HALF_US);
	}
	for (uint8_t i = 0; i < INPUTS; i++) {
		nrf_gpio_cfg_input(pins[i], pulls[i]);
	}
	k_busy_wait(100);
	for (uint8_t i = 0; i < INPUTS; i++) {
		const uint32_t pin = internal ? PIN_OUT : pins[i];

		in[i] = (struct input_state){.level = (uint8_t)nrf_gpio_pin_read(pin)};
		for (uint8_t dir = 0; dir < 2u; dir++) {
			const uint8_t ch = (uint8_t)(2u * i + dir);

			nrf_gpiote_event_configure(NRF_GPIOTE, ch, pin,
						   dir == 0u ? NRF_GPIOTE_POLARITY_LOTOHI
							     : NRF_GPIOTE_POLARITY_HITOLO);
			nrf_gpiote_event_enable(NRF_GPIOTE, ch);
		}
	}
	for (uint8_t ch = 0; ch < EDGE_CHANNELS; ch++) {
		nrf_gpiote_event_clear(NRF_GPIOTE, nrf_gpiote_in_event_get(ch));
		last_capture[ch] = nrf_timer_cc_get(NRF_TIMER0, (nrf_timer_cc_channel_t)ch);
	}

	/* Edges are collected while these print; their lines come after. */
	irq_enable(GPIOTE0_IRQn);
	snprintf(line, sizeof(line), "S 1 %c %u", mode, BURST_GAP_US);
	put_line(line);
	for (uint8_t i = 0; i < INPUTS; i++) {
		snprintf(line, sizeof(line), "I %u %u %u", seq++, i, in[i].level);
		put_line(line);
	}
	if (selftest) {
		nrf_timer_task_trigger(NRF_TIMER2, NRF_TIMER_TASK_START);
	}
}

static void timer_init(NRF_TIMER_Type *timer)
{
	nrf_timer_mode_set(timer, NRF_TIMER_MODE_TIMER);
	nrf_timer_bit_width_set(timer, NRF_TIMER_BIT_WIDTH_32);
	nrf_timer_prescaler_set(timer, 4u); /* 16 MHz / 16 */
}

static void hardware_init(void)
{
	/* The crystal: the RC oscillator is off by up to a few percent. */
	const struct device *const clock = DEVICE_DT_GET_ONE(nordic_nrf_clock);

	(void)clock_control_on(clock, CLOCK_CONTROL_NRF_SUBSYS_HF);
	while (clock_control_get_status(clock, CLOCK_CONTROL_NRF_SUBSYS_HF) !=
	       CLOCK_CONTROL_STATUS_ON) {
		k_msleep(1);
	}

	timer_init(NRF_TIMER0);
	timer_init(NRF_TIMER1);
	timer_init(NRF_TIMER2);
	nrf_timer_shorts_enable(NRF_TIMER2, NRF_TIMER_SHORT_COMPARE0_CLEAR_MASK);

	for (uint8_t ch = 0; ch < EDGE_CHANNELS; ch++) {
		nrf_gpiote_publish_set(NRF_GPIOTE, nrf_gpiote_in_event_get(ch), ch);
		nrf_timer_subscribe_set(NRF_TIMER0, nrf_timer_capture_task_get(ch), ch);
	}
	/* TIMER0 and TIMER1 start on one event, so they read alike. */
	nrf_egu_publish_set(NRF_EGU0, NRF_EGU_EVENT_TRIGGERED0, DPPI_START);
	nrf_timer_subscribe_set(NRF_TIMER0, NRF_TIMER_TASK_START, DPPI_START);
	nrf_timer_subscribe_set(NRF_TIMER1, NRF_TIMER_TASK_START, DPPI_START);
	nrf_timer_publish_set(NRF_TIMER2, NRF_TIMER_EVENT_COMPARE0, DPPI_TOGGLE);
	nrf_gpiote_subscribe_set(NRF_GPIOTE, nrf_gpiote_out_task_get(OUT_GPIOTE), DPPI_TOGGLE);
	nrf_dppi_channels_enable(NRF_DPPIC, BIT_MASK(EDGE_CHANNELS) | BIT(DPPI_START) |
						    BIT(DPPI_TOGGLE));
	nrf_egu_task_trigger(NRF_EGU0, NRF_EGU_TASK_TRIGGER0);

	IRQ_CONNECT(GPIOTE0_IRQn, 0, gpiote_isr, NULL, 0);
	nrf_gpiote_int_enable(NRF_GPIOTE, BIT_MASK(EDGE_CHANNELS));
}

int main(void)
{
	char mode = 'r';
	char line[96];
	uint32_t heartbeat = 0u;
	uint32_t gate = 0u;

	hardware_init();
	start(mode);
	for (;;) {
		unsigned char c;

		if (uart_poll_in(console, &c) == 0 &&
		    (c == 'r' || c == 't' || c == 'p' || c == 'T' || c == 'P')) {
			mode = (char)c;
			start(mode);
			heartbeat = gate = now_us(2u);
		}

		/* End the bursts that have gone quiet. */
		for (uint8_t i = 0; i < INPUTS; i++) {
			const unsigned int key = irq_lock();
			const uint32_t now = now_us(1u);

			if (in[i].active && (int32_t)(now - in[i].t_last) >= (int32_t)BURST_GAP_US) {
				push('E', i, in[i].level, in[i].t_last, in[i].edges);
				in[i].active = false;
			}
			irq_unlock(key);
		}

		const uint32_t now = now_us(2u);

		/* The chopped self-test: 125 ms of 2 kHz, then 125 ms quiet. */
		if ((mode == 'p' || mode == 'P') && now - gate >= SELFTEST_HALF_US) {
			gate += SELFTEST_HALF_US;
			if (nrf_dppi_channel_check(NRF_DPPIC, DPPI_TOGGLE)) {
				nrf_dppi_channels_disable(NRF_DPPIC, BIT(DPPI_TOGGLE));
				/* End dark, wherever the toggling stopped. */
				nrf_gpiote_task_trigger(NRF_GPIOTE,
							nrf_gpiote_clr_task_get(OUT_GPIOTE));
			} else {
				nrf_dppi_channels_enable(NRF_DPPIC, BIT(DPPI_TOGGLE));
			}
		}

		if (q_tail != q_head) {
			const struct record r = queue[q_tail];

			q_tail = (q_tail + 1u) % QUEUE;
			if (r.type == 'B') {
				snprintf(line, sizeof(line), "B %u %u %u %u", seq++, r.input,
					 r.level, r.t);
			} else {
				snprintf(line, sizeof(line), "E %u %u %u %u %u", seq++, r.input,
					 r.level, r.t, r.edges);
			}
			put_line(line);
		} else if (now - heartbeat >= 1000000u) {
			heartbeat = now;
			snprintf(line, sizeof(line), "H %u %u %u %u %u %u %u %u", seq++, now,
				 drops, lost, max_latency, in[0].total, in[1].total, in[2].total);
			put_line(line);
		}
		if (mode == 'p' || mode == 'P') {
			continue;
		}
		if (q_tail == q_head) {
			k_busy_wait(200);
		}
	}
	return 0;
}
