/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_board.h - the little a bare-metal CH572 image needs: clocks, watchdog,
 * a USB serial console, GPIOs, and a way back into our resident loader that
 * needs no button (README.md, "No button").
 */

#ifndef CH572_BOARD_H_
#define CH572_BOARD_H_

#include <stdbool.h>
#include <stdint.h>

#define CH572_HCLK_MHZ 100u

/* Bench images only (README.md, "No button"): after this long without a USB
 * host the image goes to the loader, so one that cannot be reached does not
 * need the button. 0 for a product, which runs without USB. */
#ifndef CH572_RESCUE_USB_MS
#define CH572_RESCUE_USB_MS 20000u
#endif
/* This many starts in a row that never got healthy: the loader stays. */
#define CH572_RESCUE_STARTS 3u
/* Healthy: ran this long. */
#define CH572_HEALTHY_MS 5000u

/* R8_GLOB_RESET_KEEP, which only a power-on clears, carries the word between
 * an app and the loader: the high half is one of these. With _APP the low half
 * counts starts that did not get healthy, with _LOADER it says why. */
#define CH572_KEEP_APP 0xA0u
#define CH572_KEEP_LOADER 0xB0u
#define CH572_WHY_ASKED 1u
#define CH572_WHY_NO_USB 2u
#define CH572_WHY_BAD_STARTS 3u
#define CH572_WHY_NO_APP 4u

/* The loader's part of the flash, and the word by which it knows an app
 * (ch572_start.S puts it 4 bytes in; it is written last). */
#define CH572_APP_BASE 0x2000u
#define CH572_APP_MAGIC 0x50504152u /* "RAPP" */

/* Clocks, watchdog, timebase, USB. First thing in main(). */
void ch572_board_init(void);

/* Call every time round the main loop: feeds the watchdog (it resets the chip
 * after 0.33 s without), keeps the clock's extension fresh, moves console
 * data, and in an app acts on a 1200 baud touch and the rescue rules, and
 * resets the chip if the stack's lowest 64 bytes were used (CH572_FAULT_STACK). */
void ch572_board_poll(void);

/* CPU cycles since start, and what follows from them. */
uint64_t ch572_cycles(void);
uint32_t ch572_uptime_ms(void);
/* Spins and feeds the watchdog. */
void ch572_wait_us(uint32_t us);

/* Reset the chip, by choice: does not count as a failed start. */
void ch572_reset(void) __attribute__((noreturn));

/* Reset into the resident loader (loader/main.c), CH572_WHY_*. */
void ch572_loader(uint8_t why) __attribute__((noreturn));

/* The reset that the datasheet, under R8_RST_WDOG_CTRL, says leads into the
 * chip's own ROM bootloader. No values that do it are known yet (README.md);
 * the bring-up image tries them. */
struct ch572_isp_entry {
	uint8_t rom_cfg;  /* into R8_GLOB_ROM_CFG */
	uint8_t count;    /* into R8_WDOG_COUNT */
	uint8_t wdog;     /* into R8_RST_WDOG_CTRL, before the reset bit */
};
void ch572_rom_loader(const struct ch572_isp_entry *how) __attribute__((noreturn));

/* Why the chip started: the datasheet's RB_RESET_FLAG (0 software, 1 power,
 * 2 watchdog, 3 pin, 5 off mode), and starts in a row that were not healthy. */
uint8_t ch572_start_cause(void);
uint8_t ch572_bad_starts(void);

/* The fault that ended the last run, if one did. `cause` is the CPU's mcause, or
 * this for a stack that may have run over the variables below it. */
#define CH572_FAULT_STACK 0x100u
struct ch572_fault_record {
	uint32_t magic;
	uint32_t cause, pc, addr, sp, ra;
};
const struct ch572_fault_record *ch572_last_fault(void);

/* Bytes of stack never used since start. */
uint32_t ch572_stack_unused(void);

/* PA`pin` as an output. Not 0 and 1 while USB is used. */
void ch572_gpio_out(uint8_t pin, bool on);

/* The console. Output is buffered and dropped when full, never waited for. */
void ch572_puts(const char *s);
void ch572_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int ch572_getc(void);

#endif /* CH572_BOARD_H_ */
