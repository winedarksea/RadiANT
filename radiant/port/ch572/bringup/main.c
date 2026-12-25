/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The CH572's bring-up image: it proves that the board can be flashed,
 * watched and recovered over its one USB cable, with no button
 * (port/ch572/README.md, "No button"). One command per line, numbers in hex.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "CH57x_common.h"

#include "ch572_board.h"
#include "ch572_usb.h"

/* Which build answers: the flash test changes it and looks for it. */
#ifndef BRINGUP_TAG
#define BRINGUP_TAG "dev"
#endif

/* Broken on purpose, for recovery.py: 1 faults at once, 2 hangs before
 * anything is set up, 3 runs without USB. */
#ifndef BRINGUP_BREAK
#define BRINGUP_BREAK 0
#endif

/* Filler, for a large image. */
#ifdef BRINGUP_PAD_WORDS
#define STR_(x) #x
#define STR(x) STR_(x)
__asm(".section .init.pad, \"a\"\n.set i, 0\n.rept " STR(BRINGUP_PAD_WORDS)
      "\n.word (i * 2654435761) & 0xffffffff\n.set i, i + 1\n.endr\n.previous");
#endif

static void status(void)
{
	const struct ch572_fault_record *f = ch572_last_fault();

	ch572_printf("ch572 bringup tag %s, chip 0x%02x, cfg 0x%02x, wdog 0x%02x, start %u, "
		     "bad starts %u, up %u ms, clock cfg 0x%02x, stack never used %u B\r\n",
		     BRINGUP_TAG, R8_CHIP_ID, R8_GLOB_CFG_INFO, R8_RST_WDOG_CTRL,
		     ch572_start_cause(), ch572_bad_starts(), (unsigned int)ch572_uptime_ms(),
		     R8_CLK_SYS_CFG, (unsigned int)ch572_stack_unused());
	if (f != NULL) {
		ch572_printf("last fault: cause 0x%x pc 0x%x addr 0x%x sp 0x%x ra 0x%x\r\n",
			     (unsigned int)f->cause, (unsigned int)f->pc, (unsigned int)f->addr,
			     (unsigned int)f->sp, (unsigned int)f->ra);
	}
}

/* 1000 turns of a small loop, from flash and from SRAM: what running in place
 * costs on this chip. */
#define LOOP_BODY(n)                                                                               \
	uint32_t t = SysTick->CNT;                                                                 \
	uint32_t x = (n);                                                                          \
                                                                                                   \
	__asm volatile("1: addi %0, %0, -1\n\txor a5, a5, %0\n\tslli a4, a5, 1\n\tbnez %0, 1b"     \
		       : "+r"(x) : : "a4", "a5");                                                  \
	return SysTick->CNT - t

static __attribute__((noinline)) uint32_t loop_flash(uint32_t n)
{
	LOOP_BODY(n);
}

static __attribute__((noinline, section(".highcode"))) uint32_t loop_sram(uint32_t n)
{
	LOOP_BODY(n);
}

/* The same instructions in a straight line. */
static __attribute__((noinline)) uint32_t line_flash(void)
{
	uint32_t t = SysTick->CNT;

	__asm volatile(".rept 1000\n\txor a5, a5, a4\n\t.endr" : : : "a4", "a5");
	return SysTick->CNT - t;
}

static int parse(const char *p, uint32_t *out, int max)
{
	int n = 0;

	while (n < max) {
		uint32_t v = 0u;
		bool any = false;

		while (*p == ' ') {
			p++;
		}
		for (;; p++) {
			uint8_t d = (uint8_t)(*p | 0x20);

			if (d >= '0' && d <= '9') {
				d = (uint8_t)(d - '0');
			} else if (d >= 'a' && d <= 'f') {
				d = (uint8_t)(d - 'a' + 10u);
			} else {
				break;
			}
			v = v << 4 | d;
			any = true;
		}
		if (!any) {
			break;
		}
		out[n++] = v;
	}
	return n;
}

static void line(const char *l)
{
	uint32_t a[3] = {0u, 0u, 0u};
	int n = parse(l + 1, a, 3);

	switch (l[0]) {
	case 's':
		status();
		break;
	case 'B':
		if (n == 3) {
			struct ch572_isp_entry how = {(uint8_t)a[0], (uint8_t)a[1],
						      (uint8_t)a[2]};

			ch572_rom_loader(&how);
		}
		ch572_loader(CH572_WHY_ASKED);
	case 'R':
		ch572_reset();
	case 'F': /* a fault */
		__asm volatile(".word 0");
		break;
	case 'H': /* a hang, for the watchdog */
		for (;;) {
		}
	case 'U': /* off USB for good, for the rescue rule */
		ch572_usb_stop();
		break;
	case 'm': /* loop cost; with a number, at another CORECFGR (0xBC0) */
		if (n == 1) {
			__asm volatile("csrw 0xBC0, %0\n\tfence.i" : : "r"(a[0]));
		}
		__asm volatile("csrr %0, 0xBC0" : "=r"(a[0]));
		ch572_printf("core cfg 0x%02x: cycles for 1000 loops of 4: flash %u, "
			     "sram %u; 1000 in a line: flash %u\r\n",
			     (unsigned int)a[0], (unsigned int)loop_flash(1000u),
			     (unsigned int)loop_sram(1000u), (unsigned int)line_flash());
		break;
	case 'g': /* pin, level */
		if (n == 2 && a[0] >= 2u && a[0] <= 11u) {
			ch572_gpio_out((uint8_t)a[0], a[1] != 0u);
			ch572_puts("ok\r\n");
			break;
		}
		__attribute__((fallthrough));
	default:
		ch572_puts("s status, R reset, B loader, B <romcfg count wdog> ROM, F fault, "
			   "H hang, U usb off, m loop cost, g <pin> <0|1>\r\n");
		break;
	}
}

int main(void)
{
	static char buf[40];
	uint8_t n = 0u;

	if (BRINGUP_BREAK == 1) {
		__asm volatile(".word 0");
	}
	while (BRINGUP_BREAK == 2) {
	}
	ch572_board_init();
	if (BRINGUP_BREAK == 3) {
		ch572_usb_stop();
	}
	status();
	for (;;) {
		int c;

		ch572_board_poll();
		c = ch572_getc();
		if (c < 0) {
			continue;
		}
		if (c == '\r' || c == '\n') {
			buf[n] = '\0';
			if (n != 0u) {
				line(buf);
			}
			n = 0u;
		} else if (n < sizeof(buf) - 1u) {
			buf[n++] = (char)c;
		}
	}
}
