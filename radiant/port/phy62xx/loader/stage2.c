/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The RAM loader's stage 2 (loader/README.md).
 *
 * Provenance: clean-room. The owner's PB-03F bench loader
 * (archive/benchmarks/2026-12-17-phy62xx-light/scripts/stage2.c), moved to
 * run in place from the window in phy62xx_loader.ld. Register names from
 * the SDK's bus_dev.h only.
 *
 * An image's console `L` takes this into the window and `J` starts it with
 * interrupts off. It takes any number of segments over UART0 (115200,
 * polled) straight to their addresses, then starts the image at 0x1fff1838
 * ([sp, entry]). Nothing is written to flash: a reset brings back the image
 * in flash.
 *
 * Protocol, host to board, little-endian: 'S' addr32 len32 <len bytes>
 * sum32, any number of times, then 'G'. The board says "s2 ready", then
 * "ok", "bad ..." or "timeout" per segment, "go" before it jumps ("bad G"
 * if no segment at 0x1fff1838 was taken whole).
 */
#include <stdbool.h>
#include <stdint.h>
#include "bus_dev.h"

#define IMAGE_START 0x1fff1838u
#define RAM_LOW     0x1fff0000u

extern uint8_t phy62xx_loader_window[];
void s2_entry(void);

/* [stack, entry]: the image's `J` starts from these. The stack is the top of
 * SRAM, above the window, which no segment may reach. */
__attribute__((section(".vec"), used)) const uint32_t s2_vec[2] = {0x20000000u,
								  (uint32_t)s2_entry};

#define WDT_FEED() (AP_WDT->CRR = 0x76u)

static void putc_(char c)
{
	while ((AP_UART0->LSR & 0x20u) == 0u) {
		WDT_FEED();
	}
	AP_UART0->THR = (uint8_t)c;
}

static void puts_(const char *s)
{
	while (*s != '\0') {
		putc_(*s++);
	}
}

/* A byte, or -1 after about half a second without one. */
static int getb(void)
{
	for (uint32_t n = 0; n < 4000000u; n++) {
		WDT_FEED();
		if ((AP_UART0->LSR & 1u) != 0u) {
			return (int)(AP_UART0->RBR & 0xFFu);
		}
	}
	return -1;
}

static int get32(uint32_t *v)
{
	uint32_t x = 0u;

	for (int i = 0; i < 4; i++) {
		int c = getb();

		if (c < 0) {
			return -1;
		}
		x |= (uint32_t)c << (8 * i);
	}
	*v = x;
	return 0;
}

__attribute__((noreturn, used)) void s2_entry(void)
{
	const uint32_t top = (uint32_t)phy62xx_loader_window;
	bool image = false;   /* a segment at IMAGE_START taken whole */

	__asm volatile("cpsid i");
	puts_("\r\ns2 ready\r\n");
	for (;;) {
		int c = getb();

		if (c == 'S') {
			uint32_t a, n, s = 0u, want, i;
			volatile uint8_t *d;

			if (get32(&a) != 0 || get32(&n) != 0) {
				puts_("timeout\r\n");
				continue;
			}
			/* Never over this code or its stack: everything below the
			 * window, nothing below SRAM. */
			if (a < RAM_LOW || a > top || n > top - a) {
				/* Swallow its bytes and sum, so none is read as a
				 * command (a 0x47 would start whatever is there). */
				for (i = 0u; i < n + 4u && getb() >= 0; i++) {
				}
				puts_("bad range\r\n");
				continue;
			}
			d = (volatile uint8_t *)a;
			for (i = 0u; i < n; i++) {
				int b = getb();

				if (b < 0) {
					break;
				}
				d[i] = (uint8_t)b;
				s += (uint32_t)b;
			}
			if (i < n || get32(&want) != 0) {
				puts_("timeout\r\n");
				continue;
			}
			if (a == IMAGE_START) {
				image = s == want;
			}
			puts_(s == want ? "ok\r\n" : "bad sum\r\n");
		} else if (c == 'G') {
			const volatile uint32_t *v = (const volatile uint32_t *)IMAGE_START;

			if (!image) {
				puts_("bad G\r\n");
				continue;
			}
			puts_("go\r\n");
			while ((AP_UART0->LSR & 0x40u) == 0u) {
				WDT_FEED();
			}
			__asm volatile("msr msp, %0\n bx %1" : : "r"(v[0]), "r"(v[1] | 1u));
		}
	}
}
