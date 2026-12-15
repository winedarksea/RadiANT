/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provenance: clean-room. Written from the nRF52840 product specification
 * (RADIO, TIMER, PPI) and the public nrfx HAL.
 *
 * Radio on-time of the whole board, whichever stack owns the RADIO: PPI starts
 * one TIMER on TXREADY and another on RXREADY, and DISABLED stops both. A
 * third counts the starts. The CPU and the stacks take no part, so BLE
 * and RadiANT are measured the same way. Ramp-up (40 us, or 140 us in the
 * legacy mode) comes before READY and is not in the time: add it per start.
 */
#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/shell/shell.h>

#if defined(CONFIG_SOC_NRF52840)
#include <hal/nrf_radio.h>
#include <hal/nrf_timer.h>
#include <helpers/nrfx_gppi.h>

/* TIMER0 is MPSL's and TIMER4 the RadiANT backend's. The third counts every
 * start, TX or RX. */
#define M_TX  NRF_TIMER1
#define M_RX  NRF_TIMER2
#define M_N   NRF_TIMER3

static int m_rc = -1;
static uint32_t tx0, rx0, n0;
static uint64_t tx_sum, rx_sum, t0;
static uint32_t n_sum;
static K_MUTEX_DEFINE(m_lock);

static uint32_t cap(NRF_TIMER_Type *t)
{
	nrf_timer_task_trigger(t, NRF_TIMER_TASK_CAPTURE0);
	return nrf_timer_cc_get(t, NRF_TIMER_CC_CHANNEL0);
}

/* The 1 MHz counters wrap at 71 min of radio time: fold them in regularly. */
static void fold(void)
{
	uint32_t a = cap(M_TX), b = cap(M_RX), c = cap(M_N);

	tx_sum += (uint32_t)(a - tx0);
	rx_sum += (uint32_t)(b - rx0);
	n_sum += (uint32_t)(c - n0);
	tx0 = a;
	rx0 = b;
	n0 = c;
}

static void fold_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(fold_work, fold_fn);
static void fold_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	k_mutex_lock(&m_lock, K_FOREVER);
	fold();
	k_mutex_unlock(&m_lock);
	k_work_schedule(&fold_work, K_SECONDS(600));
}

static void timer_setup(NRF_TIMER_Type *t, nrf_timer_mode_t mode)
{
	nrf_timer_task_trigger(t, NRF_TIMER_TASK_STOP);
	nrf_timer_mode_set(t, mode);
	nrf_timer_bit_width_set(t, NRF_TIMER_BIT_WIDTH_32);
	nrf_timer_prescaler_set(t, 4u);   /* 1 MHz */
	nrf_timer_task_trigger(t, NRF_TIMER_TASK_CLEAR);
}

static int link_ep(uint32_t ev, NRF_TIMER_Type *t, nrf_timer_task_t task)
{
	nrfx_gppi_handle_t h;
	int rc = nrfx_gppi_conn_alloc(nrf_radio_event_address_get(NRF_RADIO, ev),
				      nrf_timer_task_address_get(t, task), &h);

	if (rc == 0) {
		nrfx_gppi_conn_enable(h);
	}
	return rc;
}

static int meter_init(void)
{
	timer_setup(M_TX, NRF_TIMER_MODE_TIMER);
	timer_setup(M_RX, NRF_TIMER_MODE_TIMER);
	timer_setup(M_N, NRF_TIMER_MODE_COUNTER);
	nrf_timer_task_trigger(M_N, NRF_TIMER_TASK_START);
	m_rc = link_ep(NRF_RADIO_EVENT_TXREADY, M_TX, NRF_TIMER_TASK_START);
	m_rc = m_rc ? m_rc : link_ep(NRF_RADIO_EVENT_RXREADY, M_RX, NRF_TIMER_TASK_START);
	m_rc = m_rc ? m_rc : link_ep(NRF_RADIO_EVENT_DISABLED, M_TX, NRF_TIMER_TASK_STOP);
	m_rc = m_rc ? m_rc : link_ep(NRF_RADIO_EVENT_DISABLED, M_RX, NRF_TIMER_TASK_STOP);
	m_rc = m_rc ? m_rc : link_ep(NRF_RADIO_EVENT_READY, M_N, NRF_TIMER_TASK_COUNT);
	k_work_schedule(&fold_work, K_SECONDS(600));
	return 0;
}
SYS_INIT(meter_init, APPLICATION, 99);

static int cmd_meter(const struct shell *sh, size_t argc, char **argv)
{
	uint64_t now;

	ARG_UNUSED(argv);
	k_mutex_lock(&m_lock, K_FOREVER);
	fold();
	now = k_uptime_get();
	shell_print(sh, "METER ms=%u tx_us=%u rx_us=%u starts=%u rc=%d", (uint32_t)(now - t0),
		    (uint32_t)tx_sum, (uint32_t)rx_sum, n_sum, m_rc);
	if (argc > 1) {
		tx_sum = rx_sum = 0u;
		n_sum = 0u;
		t0 = now;
	}
	k_mutex_unlock(&m_lock);
	return 0;
}
SHELL_SUBCMD_ADD((act), meter, NULL, "[reset]: radio on-time of the board, either stack",
		 cmd_meter, 1, 1);
#endif
