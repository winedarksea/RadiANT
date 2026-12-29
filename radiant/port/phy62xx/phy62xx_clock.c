/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy62xx_clock.c - the chip's one clock, for whichever radio the image runs:
 * TIM3 free at 4 MHz (24 bits, wraps every 4.19 s), extended to 64 bits here.
 * Every read extends it, so one must come at least that often: the RadiANT
 * backend's keep-alive alarm or a main loop that never waits.
 */

#include <stdint.h>

#include <radiant/radiant_port.h>
#include <radiant/radiant_radio_hal.h>

#include "radiant_phy62xx.h"

#include "bus_dev.h"
#include "clock.h"

static uint32_t t3_last;
static uint64_t t3_high;

uint64_t phy62xx_ticks(void)
{
	unsigned int key = radiant_port_irq_lock();
	uint32_t t = (0u - AP_TIM3->CurrentCount) & 0xFFFFFFu;
	uint64_t v;

	if (t < t3_last) {
		t3_high += 0x1000000u;
	}
	t3_last = t;
	v = t3_high | t;
	radiant_port_irq_unlock(key);
	return v;
}

radiant_time_t radiant_radio_now(void)
{
	return (radiant_time_t)(phy62xx_ticks() / PHY62XX_TICKS_PER_US);
}

void radiant_phy62xx_timebase_start(void)
{
	/* TIM3 free-running from 0xFFFFFF at 4 MHz, its interrupt masked. Left
	 * alone if already running, so time never goes backwards. */
	AP_PCR->SW_CLK1 |= BIT(MOD_TIMER3 - MOD_CP_CPU);
	if (AP_TIM3->ControlReg != 7u) {
		AP_TIM3->ControlReg = 0u;
		AP_TIM3->ControlReg = 2u;
		AP_TIM3->LoadCount = 0xFFFFFFu;
		AP_TIM3->ControlReg = 7u;
	}
}
