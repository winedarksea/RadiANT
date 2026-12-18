/* Stage-2 RAM loader for the PB-03F bench (not in the repo).
 * v3z's `L` loads this (<16 KB) to 0x1fff1838 and jumps to it. It moves its
 * body to the top of SRAM, then takes any number of segments over UART0
 * (115200, polled) straight to their addresses, and jumps to the image at
 * 0x1fff1838 ([sp, entry]). Nothing is written to flash.
 * Protocol (host -> board): 'S' addr32 len32 bytes sum32 (LE), repeated;
 * 'G' jumps. Board answers "s2 ready", then per segment "ok"/"bad".     */
#include <stdint.h>
#include "bus_dev.h"

extern uint32_t _hi_lma, _hi_vma, _hi_end;
void s2_entry(void);
void s2_main(void);

__attribute__((section(".vec"), used)) const uint32_t vec[2] = {0x20000000u, (uint32_t)s2_entry};

__attribute__((naked, section(".boot"))) void s2_entry(void)
{
	__asm volatile(".syntax unified\n cpsid i\n"
		       "ldr r0, =0x20000000\n msr msp, r0\n"
		       "ldr r0, =_hi_lma\n ldr r1, =_hi_vma\n ldr r2, =_hi_end\n"
		       "1: cmp r1, r2\n bhs 2f\n ldr r3, [r0]\n str r3, [r1]\n adds r0, #4\n adds r1, #4\n b 1b\n"
		       "2: ldr r0, =s2_main\n bx r0\n .ltorg");
}

#define WDT_FEED() (AP_WDT->CRR = 0x76)
static void putc_(char c) { while (!(AP_UART0->LSR & 0x20)) WDT_FEED(); AP_UART0->THR = (uint8_t)c; }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void hex_(uint32_t v) { for (int i = 28; i >= 0; i -= 4) putc_("0123456789abcdef"[(v >> i) & 15]); }
static int getb(void)
{
	for (uint32_t n = 0; n < 4000000u; n++) { WDT_FEED(); if (AP_UART0->LSR & 1) return (int)(AP_UART0->RBR & 0xff); }
	return -1;
}
static int get32(uint32_t *v)
{
	uint32_t x = 0;
	for (int i = 0; i < 4; i++) { int c = getb(); if (c < 0) return -1; x |= (uint32_t)c << (8 * i); }
	*v = x; return 0;
}

void s2_main(void)
{
	puts_("\r\ns2 ready\r\n");
	for (;;) {
		int c = getb();
		if (c == 'S') {
			uint32_t a, n, s = 0, want;
			if (get32(&a) || get32(&n)) { puts_("timeout\r\n"); continue; }
			/* Never over ourselves: the body runs at 0x1fffe800 and up. */
			if (a < 0x1fff0000u || a + n > 0x1fffe800u) { puts_("bad range\r\n"); continue; }
			volatile uint8_t *d = (volatile uint8_t *)a;
			uint32_t i;
			for (i = 0; i < n; i++) { int b = getb(); if (b < 0) break; d[i] = (uint8_t)b; s += (uint32_t)b; }
			if (i < n || get32(&want)) { puts_("timeout\r\n"); continue; }
			puts_(s == want ? "ok " : "bad "); hex_(a); putc_(' '); hex_(n); puts_("\r\n");
		} else if (c == 'G') {
			const volatile uint32_t *v = (const volatile uint32_t *)0x1fff1838u;
			puts_("go\r\n");
			while (!(AP_UART0->LSR & 0x40)) {}
			__asm volatile("msr msp, %0\n bx %1" :: "r"(v[0]), "r"(v[1] | 1u));
		}
	}
}
