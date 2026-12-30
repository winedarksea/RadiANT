/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy62xx_board.c - start-up and the few peripherals a bare-metal PHY62xx
 * RadiANT image uses, plus the PHY62xx half of radiant_port.h.
 *
 * Ours (Apache-2.0). Register names come from the maker's PHY62xx SDK
 * headers (PHY62XX_SDK_DIR); the clock set-up calls the SDK's clk_init().
 * The sequence is the bench firmware's of 2026-12-17, which ran the
 * PB-03F's radio tests and the Edge light sessions.
 *
 * The image runs entirely from SRAM (see phy62xx.ld): the boot ROM copies
 * it from flash, or the bench loader copies it over UART. Interrupts reach
 * their handlers through the ROM's jump table at 0x1fff0000, which the
 * radio backend fills for its two.
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_port.h>
#include <radiant/radiant_port_stack.h>
#include <radiant/radiant_radio_hal.h>

#include "phy62xx_board.h"
#include "radiant_phy62xx.h"

#include "bus_dev.h"
#include "clock.h"
#include "jump_function.h"
#include "rf_phy_driver.h"

extern uint32_t _sbss, _ebss, _stack_top;
extern uint32_t _sbss_rom1, _ebss_rom1, _sbss_rom2, _ebss_rom2;
extern uint32_t hclk_per_us, hclk_per_us_shift;
int main(void);
void phy62xx_start(void);
void phy62xx_fault(void);

/* The ROM's jump table, at 0x1fff0000: the ROM dispatches every interrupt
 * through it (entry 224 + IRQn) and calls a few hooks from it. All zero
 * but the hard fault, and written into the image so the boot ROM loads it
 * (an uninitialised table would keep whatever was there): each driver fills
 * its own entries when it starts (JUMP_FUNCTION). */
__attribute__((section(".jt"), used)) const uint32_t *jump_table_base[256] = {
	[HARDFAULT_HANDLER] = (const uint32_t *)&phy62xx_fault,
};

/* The first two words of the image: the stack and the entry point, which
 * the bench loader and the boot ROM both start from. */
__attribute__((section(".vectors"), used)) const uint32_t phy62xx_vectors[2] = {
	(uint32_t)&_stack_top, (uint32_t)&phy62xx_start};

#define STACK_PAINT 0x5354434bu /* "STCK" */

static void fill(uint32_t *p, const uint32_t *end, uint32_t v)
{
	while (p < end) {
		*p++ = v;
	}
}

#if PHY62XX_ROM_RAM_CHECK
/* The two parts of the ROM's data that phy62xx.ld can give an image, in blocks
 * of 64 bytes: a sum of each as the ROM left it at the start. Nothing is
 * written there, so the ROM's functions find the values they set. */
#define ROM_RAM_BLOCK  16u /* words */
#define ROM_RAM_BLOCKS 49u
static const struct {
	uint32_t at;
	uint32_t words;
} rom_ram[] = {{0x1fff0b88u, 0x474u / 4u}, {0x1fff1088u, 0x7b0u / 4u}};
static uint32_t rom_ram_sum[ROM_RAM_BLOCKS];

/* Notes the sums, or counts the blocks that differ from them. */
static uint32_t rom_ram_scan(bool note, uint32_t *first)
{
	uint32_t n = 0u;
	uint32_t b = 0u;

	for (uint32_t i = 0u; i < 2u; i++) {
		const volatile uint32_t *p = (const volatile uint32_t *)rom_ram[i].at;

		for (uint32_t w = 0u; w < rom_ram[i].words; w += ROM_RAM_BLOCK, b++) {
			uint32_t sum = 0u;

			for (uint32_t k = w; k < w + ROM_RAM_BLOCK && k < rom_ram[i].words; k++) {
				sum = ((sum << 5) | (sum >> 27)) + p[k];
			}
			if (note) {
				rom_ram_sum[b] = sum;
			} else if (sum != rom_ram_sum[b] && n++ == 0u) {
				*first = rom_ram[i].at + 4u * w;
			}
		}
	}
	return n;
}

uint32_t phy62xx_rom_ram_touched(uint32_t *first)
{
	*first = 0u;
	return rom_ram_scan(false, first);
}
#endif

__attribute__((used)) static void c_start(void)
{
	uint32_t *sp;

	fill(&_sbss, &_ebss, 0u);
	fill(&_sbss_rom1, &_ebss_rom1, 0u);
	fill(&_sbss_rom2, &_ebss_rom2, 0u);
#if PHY62XX_ROM_RAM_CHECK
	(void)rom_ram_scan(true, NULL);
#endif
	/* Paint the stack below this frame, for phy62xx_stack_unused(). */
	__asm volatile("mov %0, sp" : "=r"(sp));
	fill(&_ebss, sp - 16, STACK_PAINT);
	(void)main();
	phy62xx_reset();
}

__attribute__((naked, used)) void phy62xx_start(void)
{
	__asm volatile("cpsid i\n"
		       "ldr r0, =_stack_top\n"
		       "msr msp, r0\n"
		       "ldr r1, =c_start\n"
		       "bx r1\n"
		       ".ltorg");
}

static __attribute__((noinline)) uint32_t stack_painted(uint32_t words)
{
	return radiant_port_stack_painted(&_ebss, words, STACK_PAINT);
}

uint32_t phy62xx_stack_unused(void)
{
	return 4u * stack_painted(((uintptr_t)&_stack_top - (uintptr_t)&_ebss) / 4u);
}

/* SLEEP_R[2] keeps its value over a reset. Other firmware may use it (THB2 keeps
 * the time of day there), so only this value counts: phy62xx_board_init() makes
 * it PHY62XX_START_STACK, and anything else 0. */
#define STACK_MAGIC 0x4B415453u
/* An image that fails at every start must still answer ramload.py. In wraps of
 * TIM3, 4.2 s each. Two: the first may come at once, because an image loaded
 * into RAM finds the timer running. */
#define STACK_GRACE 2u


/* phy62xx.ld keeps the loader's window above these words: PHY62XX_STACK_MIN is
 * more than the window's distance from the top. */
void phy62xx_stack_check(void)
{
	if (radiant_port_stack_spent(stack_painted(RADIANT_PORT_STACK_GUARD),
				     (uint32_t)(phy62xx_ticks() >> 24), STACK_GRACE)) {
		AP_AON->SLEEP_R[2] = STACK_MAGIC;
		phy62xx_reset();
	}
}

/* ── Watchdog and reset ─────────────────────────────────────────────────── */

void phy62xx_wdt_feed(void)
{
	AP_WDT->CRR = 0x76u;
}

__attribute__((weak)) void phy62xx_reset_wait(void)
{
}

void phy62xx_reset(void)
{
	phy62xx_reset_wait();
	AP_AON->SLEEP_R[0] = 4u;
	AP_AON->SLEEP_R[1] = 0u;
	AP_PCR->SW_RESET1 = 0u;
	for (;;) {
	}
}

static void settle(void)
{
	for (volatile int d = 20; d > 0; d--) {
	}
}

/* Reset mode, the 32 kHz RC clock, about 2 s: TORR is a code, 2 s doubled that
 * many times (the SDK's watchdog.h). */
static void wdt_init(void)
{
	AP_PCRM->CLKSEL &= ~(1UL << 16);
	AP_PCR->SW_CLK1 |= BIT(5);
	if ((AP_PCR->SW_RESET0 & 4u) == 0u) {
		AP_PCR->SW_RESET0 |= 4u;
		settle();
	}
	if ((AP_PCR->SW_RESET2 & 4u) == 0u) {
		AP_PCR->SW_RESET2 |= 4u;
		settle();
	}
	AP_PCR->SW_RESET2 &= ~0x20u;
	settle();
	AP_PCR->SW_RESET2 |= 0x20u;
	settle();
	(void)AP_WDT->EOI;
	AP_WDT->TORR = 0u;
	AP_WDT->CR = 0x1Du;
	phy62xx_wdt_feed();
}

/* ── UART ───────────────────────────────────────────────────────────────── */

/* The console's longest burst (`c`, `k` and `s` at once) is about 450 bytes;
 * 512 leaves the stack the RAM the loader's window needs (phy62xx.ld). */
#ifndef PHY62XX_UART_TX_RING
#define PHY62XX_UART_TX_RING 512u /* a power of two */
#endif
#define RING PHY62XX_UART_TX_RING
static char ring[RING];
static volatile uint32_t ring_head;
static uint32_t ring_tail;

void phy62xx_uart_drain(void)
{
	if (ring_head != ring_tail && (AP_UART0->LSR & 0x20u) != 0u) {
		for (int i = 0; i < 16 && ring_head != ring_tail; i++) {
			AP_UART0->THR = (uint8_t)ring[ring_tail++ % RING];
		}
	}
}

static void uart_putc(char c)
{
	/* Full: drop rather than wait, so a log can never stall the loop. */
	if (ring_head - ring_tail < RING - 1u) {
		ring[ring_head++ % RING] = c;
	}
}

void phy62xx_uart_puts(const char *s)
{
	while (*s != '\0') {
		uart_putc(*s++);
	}
}

int phy62xx_uart_getc(void)
{
	return (AP_UART0->LSR & 1u) != 0u ? (int)(AP_UART0->RBR & 0xFFu) : -1;
}

void phy62xx_uart_flush(void)
{
	while (ring_head != ring_tail) {
		phy62xx_wdt_feed();
		phy62xx_uart_drain();
	}
	while ((AP_UART0->LSR & 0x40u) == 0u) {
		phy62xx_wdt_feed();
	}
}

/* ── RAM loader (loader/README.md) ──────────────────────────────────────── */

/* loader/phy62xx_loader.ld, through phy62xx.ld. */
extern uint8_t phy62xx_loader_window[];
extern uint8_t PHY62XX_LOADER_SIZE[];
#define LOADER_SIZE ((uint32_t)(uintptr_t)PHY62XX_LOADER_SIZE)
/* Frames the loader itself may still need below the caller's. */
#define LOADER_SP_MARGIN 256u

static uint32_t loader_len;
static uint32_t loader_sum;

static uint32_t byte_sum(const uint8_t *p, uint32_t n)
{
	uint32_t s = 0u;

	while (n-- != 0u) {
		s += *p++;
	}
	return s;
}

/* A byte, or -1 after a time without one: a third to half a second, by the loop's
 * instructions. Well under the second between two of ramload.py's questions, or
 * these would keep it alive. */
static int getc_wait(void)
{
	for (uint32_t n = 0u; n < 1000000u; n++) {
		int c;

		phy62xx_wdt_feed();
		c = phy62xx_uart_getc();
		if (c >= 0) {
			return c;
		}
	}
	return -1;
}

int phy62xx_loader_take(uint32_t len, uint32_t sum)
{
	uint8_t *w = phy62xx_loader_window;
	uintptr_t sp;
	uint32_t s = 0u;

	loader_len = 0u;
	if (len < 8u || len > LOADER_SIZE || (len & 3u) != 0u) {
		return PHY62XX_LOADER_ERANGE;
	}
	/* The window is stack: refuse if the frames live now reach it. */
	__asm volatile("mov %0, sp" : "=r"(sp));
	if (sp < (uintptr_t)w + LOADER_SIZE + LOADER_SP_MARGIN) {
		return PHY62XX_LOADER_EDEEP;
	}
	phy62xx_uart_puts("ready\r\n");
	phy62xx_uart_flush();
	for (uint32_t i = 0u; i < len; i++) {
		int c = getc_wait();

		if (c < 0) {
			return PHY62XX_LOADER_ETIMEOUT;
		}
		w[i] = (uint8_t)c;
		s += (uint32_t)c;
	}
	if (s != sum) {
		return PHY62XX_LOADER_ESUM;
	}
	loader_len = len;
	loader_sum = sum;
	return 0;
}

int phy62xx_loader_jump(void)
{
	const uint32_t *v = (const uint32_t *)(void *)phy62xx_loader_window;
	const uint32_t lo = (uint32_t)(uintptr_t)phy62xx_loader_window;
	uint32_t sp, entry;

	/* Interrupts off first: an interrupt between the checks and the jump
	 * could otherwise write the window after it was checked. */
	phy62xx_uart_flush();
	__asm volatile("cpsid i" : : : "memory");
	/* Taken whole, and still as taken (nothing since has run that deep). */
	if (loader_len == 0u || byte_sum(phy62xx_loader_window, loader_len) != loader_sum) {
		__asm volatile("cpsie i" : : : "memory");
		return PHY62XX_LOADER_ESUM;
	}
	sp = v[0];
	entry = v[1];
	/* [stack, entry] as stage2.c lays them out: a stack above the code,
	 * at most the top of SRAM, and a Thumb entry inside what was taken. */
	if ((sp & 3u) != 0u || sp < lo + loader_len || sp > 0x20000000u ||
	    (entry & 1u) == 0u || (entry & ~1u) < lo + 8u || (entry & ~1u) >= lo + loader_len) {
		__asm volatile("cpsie i" : : : "memory");
		return PHY62XX_LOADER_EVECTOR;
	}
	NVIC->ICER[0] = 0xFFFFFFFFu;
	NVIC->ICPR[0] = 0xFFFFFFFFu;
	__asm volatile("msr msp, %0\n"
		       "bx %1\n"
		       :
		       : "r"(sp), "r"(entry)
		       : "memory");
	return PHY62XX_LOADER_EVECTOR; /* not reached */
}

static void uart_init(void)
{
	uint32_t pclk = clk_get_pclk();
	uint32_t div = ((pclk >> 4) + PHY62XX_UART_BAUD / 2u) / PHY62XX_UART_BAUD;
	const uint32_t tx = PHY62XX_UART_TX_GPIO;
	const uint32_t rx = PHY62XX_UART_RX_GPIO;

	AP_PCR->SW_CLK |= BIT(MOD_UART0) | BIT(MOD_IOMUX);
	AP_PCR->SW_RESET0 &= ~BIT(MOD_UART0);
	AP_PCR->SW_RESET0 |= BIT(MOD_UART0);
	/* The kit's pull-ups on the two pins, then the UART function on them. */
	subWriteReg(&AP_AON->IOCTL[0], 29, 28, 2);
	subWriteReg(&AP_AON->IOCTL[1], 2, 1, 2);
	subWriteReg(&AP_IOMUX->gpio_sel[tx >> 2], 8u * (tx & 3u) + 5u, 8u * (tx & 3u), 4);
	subWriteReg(&AP_IOMUX->gpio_sel[rx >> 2], 8u * (rx & 3u) + 5u, 8u * (rx & 3u), 5);
	AP_IOMUX->full_mux0_en |= BIT(tx) | BIT(rx);
	AP_UART0->LCR = 0u;
	AP_UART0->MCR = 0u;
	AP_UART0->IER = 0u;
	AP_UART0->LCR = 0x80u;
	AP_UART0->DLM = div >> 8;
	AP_UART0->DLL = div & 0xFFu;
	AP_UART0->LCR = 3u;
	AP_UART0->FCR = 7u;
}

/* A small printf: %d %u %x %X %s %c, with l, a width and 0. Enough for
 * logs and the console, without pulling a libc printf into SRAM. */
static void put_num(uint32_t v, bool neg, unsigned int base, bool upper, int width, char pad)
{
	char b[12];
	int n = 0;
	const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";

	do {
		b[n++] = dig[v % base];
		v /= base;
	} while (v != 0u && n < (int)sizeof(b));
	if (neg) {
		if (pad == '0') {
			uart_putc('-');
		} else {
			b[n++] = '-';
		}
		width--;
	}
	while (width-- > n) {
		uart_putc(pad);
	}
	while (n > 0) {
		uart_putc(b[--n]);
	}
}

void phy62xx_uart_vprintf(const char *fmt, va_list ap)
{
	for (; *fmt != '\0'; fmt++) {
		int width = 0;
		char pad = ' ';

		if (*fmt != '%') {
			uart_putc(*fmt);
			continue;
		}
		fmt++;
		if (*fmt == '0') {
			pad = '0';
			fmt++;
		}
		while (*fmt >= '0' && *fmt <= '9') {
			width = width * 10 + (*fmt++ - '0');
		}
		while (*fmt == 'l' || *fmt == 'z' || *fmt == 'h') {
			fmt++;
		}
		switch (*fmt) {
		case 'd': {
			int32_t v = va_arg(ap, int32_t);

			put_num(v < 0 ? (uint32_t)(-v) : (uint32_t)v, v < 0, 10u, false, width, pad);
			break;
		}
		case 'u':
			put_num(va_arg(ap, uint32_t), false, 10u, false, width, pad);
			break;
		case 'x':
		case 'X':
			put_num(va_arg(ap, uint32_t), false, 16u, *fmt == 'X', width, pad);
			break;
		case 's': {
			const char *s = va_arg(ap, const char *);

			phy62xx_uart_puts(s != NULL ? s : "(null)");
			break;
		}
		case 'c':
			uart_putc((char)va_arg(ap, int));
			break;
		case '%':
			uart_putc('%');
			break;
		default:
			uart_putc('?');
			break;
		}
		if (*fmt == '\0') {
			break;
		}
	}
}

void phy62xx_uart_printf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	phy62xx_uart_vprintf(fmt, ap);
	va_end(ap);
}

/* ── GPIO ───────────────────────────────────────────────────────────────── */

void phy62xx_gpio_out_init(uint8_t gpio)
{
	AP_IOMUX->full_mux0_en &= ~BIT(gpio);
	AP_GPIO->swporta_dr &= ~BIT(gpio);
	AP_GPIO->swporta_ddr |= BIT(gpio);
}

void phy62xx_gpio_set(uint8_t gpio, bool on)
{
	if (on) {
		AP_GPIO->swporta_dr |= BIT(gpio);
	} else {
		AP_GPIO->swporta_dr &= ~BIT(gpio);
	}
}

/* ── Button and off ─────────────────────────────────────────────────────── */

/* A GPIO's pad: its number (P<n>) and the always-on block's word and bits for
 * its pull, two of them, with the wake polarity just below. From the SDK's
 * gpio.h and gpio.c; IOCTL[3] is PMCTL0. */
struct pad {
	uint8_t p;
	uint8_t word : 2;
	uint8_t pull : 6;
};

static const struct pad pads[] = {
	{0, 0, 1},   {1, 0, 4},   {2, 0, 7},   {3, 0, 10},  {7, 0, 22},  {9, 0, 28},
	{10, 1, 1},  {11, 1, 4},  {14, 1, 13}, {15, 1, 16}, {16, 1, 19}, {17, 1, 22},
	{18, 1, 25}, {20, 2, 1},  {23, 2, 10}, {24, 2, 13}, {25, 2, 16}, {26, 2, 19},
	{27, 2, 22}, {31, 3, 4},  {32, 3, 7},  {33, 3, 10}, {34, 3, 13},
};

static volatile uint32_t *pad_word(const struct pad *d)
{
	return d->word < 3u ? &AP_AON->IOCTL[d->word] : &AP_AON->PMCTL0;
}

void phy62xx_button_init(uint8_t gpio, bool active_low)
{
	const struct pad *d = &pads[gpio];
	volatile uint32_t *w = pad_word(d);

	AP_IOMUX->full_mux0_en &= ~BIT(gpio);
	if (gpio >= 7u && gpio <= 16u) {
		AP_IOMUX->Analog_IO_en &= ~BIT(gpio - 7u); /* P11 to P25 */
	}
	AP_GPIO->swporta_ddr &= ~BIT(gpio);
	/* 1 a strong pull-up, 3 a pull-down. */
	*w = (*w & ~(3u << d->pull)) | ((active_low ? 1u : 3u) << d->pull);
}

bool phy62xx_button_down(uint8_t gpio, bool active_low)
{
	return ((AP_GPIO->ext_porta & BIT(gpio)) != 0u) != active_low;
}

void phy62xx_power_off(uint8_t wake_gpio, bool active_low)
{
	const struct pad *d = &pads[wake_gpio];
	volatile uint32_t *w = pad_word(d);

	__asm volatile("cpsid i" ::: "memory");
	AP_AON->PMCTL2_0 &= ~BIT(6); /* the 32 kHz clock back to the hardware */
	if (active_low) {
		*w |= BIT(d->pull - 1u);
	} else {
		*w &= ~BIT(d->pull - 1u);
	}
	if (d->p < 32u) {
		AP_AON->REG_S9 |= BIT(d->p);
	} else {
		AP_AON->REG_S10 |= BIT(d->p - 32u);
	}
	AP_AON->SLEEP_R[1] = 0u;
	AP_AON->SLEEP_R[0] = 2u;
	AP_AON->PWROFF = 0x5A5AA5A5u;
	for (;;) {
	}
}

uint32_t phy62xx_start_cause(void)
{
	return AP_AON->SLEEP_R[0] | AP_AON->SLEEP_R[2];
}

/* ── Fault ──────────────────────────────────────────────────────────────── */

void phy62xx_fault(void)
{
	const char *m = "\r\nHARDFAULT: reset\r\n";

	while (*m != '\0') {
		while ((AP_UART0->LSR & 0x20u) == 0u) {
		}
		AP_UART0->THR = (uint8_t)*m++;
	}
	while ((AP_UART0->LSR & 0x40u) == 0u) {
	}
	phy62xx_reset();
}

/* ── Start ──────────────────────────────────────────────────────────────── */

void phy62xx_board_init(void)
{
	/* The ROM's configuration table, then the hard-fault entry of its jump
	 * table (an image loaded over UART moves phy62xx_fault()). */
	memset((void *)0x1fff0400, 0, 0x400);
	JUMP_FUNCTION(HARDFAULT_HANDLER) = (uint32_t)&phy62xx_fault;

	/* The CPU clock (phy62xx_board.h). hclk_per_us is the ROM's, and the
	 * radio's anchor counts in it (radiant_radio_phy62xx.c). */
	g_system_clk = PHY62XX_SYS_CLK;
	clk_init(PHY62XX_SYS_CLK);
	hclk_per_us = PHY62XX_HCLK_MHZ;
	hclk_per_us_shift = (PHY62XX_HCLK_MHZ == 16u) ? 4u
			    : (PHY62XX_HCLK_MHZ == 32u) ? 5u
			    : (PHY62XX_HCLK_MHZ == 64u) ? 6u : 0u;
	DCDC_CONFIG_SETTING(0x0a);
	DCDC_REF_CLK_SETTING(1);
	DIG_LDO_CURRENT_SETTING(1);

	AP_AON->SLEEP_R[2] = (AP_AON->SLEEP_R[2] == STACK_MAGIC) ? PHY62XX_START_STACK : 0u;

	radiant_phy62xx_timebase_start();
	wdt_init();
	uart_init();

	/* Start-up ran with interrupts off. Every line masked and nothing
	 * pending (whatever ran before may have left some on, and an empty
	 * jump-table entry would fault), then on: each driver enables its own. */
	NVIC->ICER[0] = 0xFFFFFFFFu;
	NVIC->ICPR[0] = 0xFFFFFFFFu;
	__asm volatile("cpsie i" ::: "memory");
}

/* ── radiant_port.h ─────────────────────────────────────────────────────── */

uint32_t radiant_port_uptime_ms(void)
{
	return (uint32_t)(radiant_radio_now() / 1000u);
}

void radiant_port_busy_wait_us(uint32_t us)
{
	radiant_time_t end = radiant_radio_now() + us;

	while (radiant_radio_now() < end) {
	}
}

void radiant_port_vlog(int level, const char *fmt, va_list ap)
{
	static const char lv[] = "?EWID";

	uart_putc(lv[(level >= 0 && level <= 4) ? level : 0]);
	uart_putc(' ');
	phy62xx_uart_vprintf(fmt, ap);
	phy62xx_uart_puts("\r\n");
}

void radiant_port_fatal(const char *what)
{
	(void)radiant_port_irq_lock();
	phy62xx_uart_puts("\r\nFATAL ");
	phy62xx_uart_puts(what);
	for (int i = 0; i < 64; i++) {
		phy62xx_uart_drain();
		for (volatile int d = 2000; d > 0; d--) {
		}
	}
	phy62xx_reset();
}
