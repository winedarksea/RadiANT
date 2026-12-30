/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_board.c - clocks, watchdog, console and the way back into the
 * resident loader, for a bare-metal CH572 image (ch572_board.h).
 *
 * Provenance: the CH572 datasheet V1.1 (register descriptions) and WCH's
 * CH572SFR.h for the register names. The flash and power settings for 100 MHz
 * are not in the datasheet: they are the values WCH's published SetSysClock()
 * uses.
 */

#include <stdarg.h>
#include <stddef.h>

#include <radiant/radiant_port_fmt.h>
#include <radiant/radiant_port_stack.h>

#include "CH57x_common.h"

#include "ch572_board.h"
#include "ch572_usb.h"

#define FAULT_MAGIC 0xFA017ED5u
#define PAINT 0x5AA55AA5u

extern uint32_t _stack_low[], _stack_top[];

/* At the very top of SRAM in every image (ch572.ld), so the loader can show the
 * fault of an app that will not run. */
extern struct ch572_fault_record _fault_record;
#define fault _fault_record

static struct ch572_fault_record last_fault;
static uint8_t start_cause;
static uint8_t start_keep;

/* ── Clock: the 32 MHz crystal, times 18.75, over 6 ───────────────────── */

#define CLK_PLL_OVER_6 (0x40u | 6u) /* R8_CLK_SYS_CFG */
#define FLASH_CFG_PLL 0x01u
#define FLASH_SCK_50M 0x10u
#define SLP_POWER_PLL 0x40u
#define MISC_PLL ((5u << 3) | (5u << 6) | (3u << 25))

/* The crystal and the PLL are both on after any reset (R8_HFCK_PWR_CTRL is
 * 0x14). Runs from SRAM, because the flash's own timing changes on the way: from
 * the stack, where clock_start() copies it, since it runs once. It therefore
 * calls nothing and reads no table. */
static void __attribute__((noinline, used, section(".ramonce"))) clock_100mhz(void)
{
	sys_safe_access_enable();
	R8_HFCK_PWR_CTRL |= RB_CLK_PLL_PON | RB_CLK_XT32M_PON;
	R8_FLASH_CFG = FLASH_CFG_PLL;
	R8_FLASH_SCK |= FLASH_SCK_50M;
	sys_safe_access_disable();
	sys_safe_access_enable();
	R8_SLP_POWER_CTRL |= SLP_POWER_PLL;
	R8_CLK_SYS_CFG = CLK_PLL_OVER_6;
	R32_MISC_CTRL |= MISC_PLL;
	sys_safe_access_disable();
}

extern const uint32_t _ramonce_start[], _ramonce_end[];

static void __attribute__((noinline)) clock_start(void)
{
	uint32_t code[64]; /* ch572.ld checks the size */
	uint32_t at = (uint32_t)code + ((uint32_t)clock_100mhz - (uint32_t)_ramonce_start);

	for (uint32_t i = 0u; &_ramonce_start[i] < _ramonce_end; i++) {
		((volatile uint32_t *)code)[i] = _ramonce_start[i];
	}
	__asm volatile("fence.i" : : : "memory");
	((void (*)(void))at)();
}

/* ── Time: SysTick free-running at HCLK, 32 bits, extended here ───────── */

static uint32_t cyc_last;
static uint32_t cyc_high;

uint64_t ch572_cycles(void)
{
	uint32_t key = __risc_v_disable_irq();
	uint32_t t = SysTick->CNT;
	uint64_t v;

	if (t < cyc_last) {
		cyc_high++;
	}
	cyc_last = t;
	v = ((uint64_t)cyc_high << 32) | t;
	__risc_v_enable_irq(key);
	return v;
}

uint32_t ch572_uptime_ms(void)
{
	return (uint32_t)(ch572_cycles() / (CH572_HCLK_MHZ * 1000u));
}

static void timebase_start(void)
{
	SysTick->CTLR = 0u;
	SysTick->SR = 0u;
	SysTick->CNT = 0u;
	SysTick->CMP = 0xFFFFFFFFu;
	SysTick->CTLR = 0x5u; /* on, HCLK, counting up, no reload, no interrupt */
}

/* ── Watchdog: 8 bits of HCLK / 131072, so 0.335 s ────────────────────── */

static void wdt_feed(void)
{
	R8_WDOG_COUNT = 0u;
}

static void wdt_start(void)
{
	wdt_feed();
	sys_safe_access_enable();
	R8_RST_WDOG_CTRL |= RB_WDOG_RST_EN;
	sys_safe_access_disable();
}

void ch572_wait_us(uint32_t us)
{
	uint64_t end = ch572_cycles() + (uint64_t)us * CH572_HCLK_MHZ;

	while (ch572_cycles() < end) {
		wdt_feed();
	}
}

/* ── Resets ───────────────────────────────────────────────────────────── */

static void __attribute__((noreturn)) reset_now(void)
{
	(void)__risc_v_disable_irq();
	sys_safe_access_enable();
	R8_RST_WDOG_CTRL |= RB_SOFTWARE_RESET;
	sys_safe_access_disable();
	for (;;) {
	}
}

void ch572_reset(void)
{
	ch572_usb_stop();
	R8_GLOB_RESET_KEEP = CH572_KEEP_APP;
	reset_now();
}

void ch572_loader(uint8_t why)
{
	ch572_usb_stop();
	R8_GLOB_RESET_KEEP = (uint8_t)(CH572_KEEP_LOADER | (why & 0x0Fu));
	reset_now();
}

/*
 * The datasheet, R8_RST_WDOG_CTRL, RB_SOFTWARE_RESET: the chip starts from
 * BOOT after a software reset made with RB_WDOG_INT_EN and RB_ROM_CODE_WE set,
 * RB_ROM_DATA_WE clear and 128 < R8_WDOG_COUNT < 192. In SRAM: enabling flash
 * writes must not meet an instruction fetch.
 */
static void __attribute__((noreturn, noinline, section(".highcode.isp")))
isp_reset(uint8_t rom_cfg, uint8_t count, uint8_t wdog)
{
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG1;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG2;
	SAFEOPERATE;
	R8_RST_WDOG_CTRL = wdog;
	R8_GLOB_ROM_CFG = rom_cfg;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG0;
	R8_WDOG_COUNT = count;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG1;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG2;
	SAFEOPERATE;
	R8_RST_WDOG_CTRL = wdog | RB_SOFTWARE_RESET;
	for (;;) {
	}
}

void ch572_rom_loader(const struct ch572_isp_entry *how)
{
	/* Off the bus long enough for the host to notice. */
	ch572_usb_stop();
	ch572_wait_us(100000u);
	R8_GLOB_RESET_KEEP = CH572_KEEP_APP;
	(void)__risc_v_disable_irq();
	isp_reset(how->rom_cfg, how->count, how->wdog);
}

/* From ch572_trap: an exception or an interrupt nobody handles. */
void ch572_fault(uint32_t cause, uint32_t pc, uint32_t addr, uint32_t sp, uint32_t ra);
void ch572_fault(uint32_t cause, uint32_t pc, uint32_t addr, uint32_t sp, uint32_t ra)
{
	fault.magic = FAULT_MAGIC;
	fault.cause = cause;
	fault.pc = pc;
	fault.addr = addr;
	fault.sp = sp;
	fault.ra = ra;
	reset_now();
}

const struct ch572_fault_record *ch572_last_fault(void)
{
	return last_fault.magic == FAULT_MAGIC ? &last_fault : NULL;
}

uint8_t ch572_start_cause(void)
{
	return start_cause;
}

uint8_t ch572_bad_starts(void)
{
	uint8_t n = start_keep & 0x0Fu;

	/* The loader counted this start already. */
	return (start_keep & 0xF0u) == CH572_KEEP_APP && n != 0u ? (uint8_t)(n - 1u) : 0u;
}

/* ── Start and loop ───────────────────────────────────────────────────── */

void ch572_board_init(void)
{
	wdt_feed(); /* the loader has it running */
	start_keep = R8_GLOB_RESET_KEEP;
	start_cause = R8_RESET_STATUS & RB_RESET_FLAG;
	/* The debug port shares its pins with USB and is on after a reset. */
	R16_PIN_ALTERNATE &= (uint16_t)~RB_PIN_DEBUG_EN;
	clock_start();
	timebase_start();
	if (fault.magic == FAULT_MAGIC) {
		last_fault = fault;
		fault.magic = 0u;
	}
	wdt_start();
	ch572_usb_start(100u);
}

void ch572_board_poll(void)
{
#ifndef CH572_IS_LOADER
	static bool healthy;
	uint32_t ms = ch572_uptime_ms();

	/* As a fault, not ch572_reset(): one at every start counts as a failed
	 * start, and the third leaves the chip in the loader. */
	if (radiant_port_stack_spent(
		    radiant_port_stack_painted(_stack_low, RADIANT_PORT_STACK_GUARD, PAINT), 0u,
		    0u)) {
		ch572_fault(CH572_FAULT_STACK, 0u, (uint32_t)_stack_low, 0u, 0u);
	}
	if (ch572_usb_touched()) {
		ch572_loader(CH572_WHY_ASKED);
	}
	if (!healthy && ms >= CH572_HEALTHY_MS) {
		healthy = true;
		R8_GLOB_RESET_KEEP = CH572_KEEP_APP;
	}
	if (CH572_RESCUE_USB_MS != 0u && ms >= CH572_RESCUE_USB_MS && !ch572_usb_configured()) {
		ch572_loader(CH572_WHY_NO_USB);
	}
#endif
	(void)ch572_cycles(); /* the extension must see every wrap */
	wdt_feed();
	ch572_usb_poll();
}

uint32_t ch572_stack_unused(void)
{
	return 4u * radiant_port_stack_painted(_stack_low, (uint32_t)(_stack_top - _stack_low),
					       PAINT);
}

void ch572_gpio_out(uint8_t pin, bool on)
{
	if (on) {
		R32_PA_OUT |= 1u << pin;
	} else {
		R32_PA_OUT &= ~(1u << pin);
	}
	R32_PA_DIR |= 1u << pin;
}

/* ── Console ──────────────────────────────────────────────────────────── */

void ch572_puts(const char *s)
{
	while (*s != '\0') {
		ch572_usb_putc(*s++);
	}
}

void ch572_printf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	radiant_port_vfmt(ch572_usb_putc, fmt, ap);
	va_end(ap);
}

int ch572_getc(void)
{
	return ch572_usb_getc();
}
