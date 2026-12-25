/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_port.c - RadiANT's port hooks on the CH572 (radiant_port.h).
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_port.h>
#include <radiant/radiant_radio_hal.h>

#include "CH57x_common.h"

#include "ch572_board.h"

/* Set by the radio's interrupts, the only ones that call RadiANT. */
volatile uint8_t ch572_in_isr;

#if defined(CH572_PROFILE)
/* The sampling timer must get through a lock: by priority, then, not by the
 * global switch (ch572_profile.c). */
__attribute__((section(".highcode.ch572"))) unsigned int radiant_port_irq_lock(void)
{
	unsigned int key = PFIC->ITHRESDR;

	PFIC->ITHRESDR = 0x80u;
	__asm volatile("fence.i");
	return key;
}

__attribute__((section(".highcode.ch572"))) void radiant_port_irq_unlock(unsigned int key)
{
	__asm volatile("" : : : "memory");
	PFIC->ITHRESDR = key;
}
#else
__attribute__((section(".highcode.ch572"))) unsigned int radiant_port_irq_lock(void)
{
	return __risc_v_disable_irq();
}

__attribute__((section(".highcode.ch572"))) void radiant_port_irq_unlock(unsigned int key)
{
	(void)__risc_v_enable_irq(key);
}
#endif

bool radiant_port_in_isr(void)
{
	return ch572_in_isr != 0u;
}

uint32_t radiant_port_uptime_ms(void)
{
	return ch572_uptime_ms();
}

void radiant_port_busy_wait_us(uint32_t us)
{
	ch572_wait_us(us);
}
