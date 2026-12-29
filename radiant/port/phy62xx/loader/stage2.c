/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The RAM loader's stage 2 (loader/README.md): the chip's side of
 * stage2_core.h, which has the protocol.
 *
 * Provenance: clean-room. The owner's PB-03F bench loader
 * (archive/benchmarks/2026-12-17-phy62xx-light/scripts/stage2.c), moved to
 * run in place from the window in phy62xx_loader.ld. Register names from
 * the SDK's bus_dev.h only.
 *
 * An image's console `L` takes this into the window and `J` starts it with
 * interrupts off. It takes an image over UART0 (115200, polled) into RAM and
 * starts it at 0x1fff1838 ([sp, entry]). Nothing is written to flash: a reset
 * brings back the image in flash.
 *
 * The image that started it left the watchdog and TIM3 running, both from
 * phy62xx_board_init(). If TIM3 stood still, the watchdog alone would end this.
 */
#include <stdbool.h>
#include <stdint.h>
#include "bus_dev.h"

#include "stage2_core.h"

extern uint8_t phy62xx_loader_window[];
void s2_entry(void);

/* [stack, entry]: the image's `J` starts from these. The stack is the top of
 * SRAM, above the window, which no frame may reach. */
__attribute__((section(".vec"), used)) const uint32_t s2_vec[2] = {0x20000000u,
								  (uint32_t)s2_entry};

static int s2_getc(void)
{
	return (AP_UART0->LSR & 1u) != 0u ? (int)(AP_UART0->RBR & 0xFFu) : -1;
}

static void s2_puts(const char *s)
{
	while (*s != '\0') {
		while ((AP_UART0->LSR & 0x20u) == 0u) {
		}
		AP_UART0->THR = (uint8_t)*s++;
	}
	/* The last bit too: a reset or a start may follow. */
	while ((AP_UART0->LSR & 0x40u) == 0u) {
	}
}

static uint32_t s2_ticks(void)
{
	return 0u - AP_TIM3->CurrentCount;
}

static void s2_feed(void)
{
	AP_WDT->CRR = 0x76u;
}

static uint8_t *s2_ram(uint32_t addr)
{
	return (uint8_t *)addr;
}

static uint32_t s2_window(void)
{
	return (uint32_t)phy62xx_loader_window;
}

/* As phy62xx_reset(), without its wait for an erase: this comes S2_LIFE after
 * the start or later, and an erase is over by then. */
static void s2_reset(void)
{
	AP_AON->SLEEP_R[0] = 4u;
	AP_AON->SLEEP_R[1] = 0u;
	AP_PCR->SW_RESET1 = 0u;
	for (;;) {
	}
}

static void s2_start(void)
{
	const volatile uint32_t *v = (const volatile uint32_t *)S2_IMAGE_START;

	__asm volatile("msr msp, %0\n bx %1" : : "r"(v[0]), "r"(v[1] | 1u));
	__builtin_unreachable();
}

__attribute__((noreturn, used)) void s2_entry(void)
{
	__asm volatile("cpsid i");
	s2_run();
}
