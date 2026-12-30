/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy62xx_board.h - the little a bare-metal PHY62xx image needs around
 * RadiANT: start-up, clock, watchdog, a UART for a console and logs, GPIOs
 * and the off mode with a pin to wake from. Written for the Ai-Thinker PB-03F kit; another board changes
 * the pins in its build (PHY62XX_UART_TX_PIN and friends below).
 */

#ifndef PHY62XX_BOARD_H_
#define PHY62XX_BOARD_H_

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pins are GPIO numbers, the SDK's numbering, which is NOT the pin name:
 * on the PB-03F kit P7 (red LED) is GPIO 4, P9 is 5, P10 is 6, P11 (green)
 * is 7, P18 (blue) is 12, P0 is 0, P34 is 22 (bench, 2026-12-17).
 *
 * UART0: P9 TX, P10 RX, the kit's USB serial.
 */
#ifndef PHY62XX_UART_TX_GPIO
#define PHY62XX_UART_TX_GPIO 5
#endif
#ifndef PHY62XX_UART_RX_GPIO
#define PHY62XX_UART_RX_GPIO 6
#endif
#ifndef PHY62XX_UART_BAUD
#define PHY62XX_UART_BAUD 115200u
#endif

/*
 * The CPU clock: the SDK's sysclk_t value and its MHz. 48 MHz from the DLL by
 * default. At the crystal's 16 MHz the API layer takes about 1.2 ms to
 * handle one frame, too slow to acknowledge acknowledged data inside ANT's
 * 1.56 ms turnaround (bench, 2026-12-17). The radio's own clock and the
 * 4 MHz timers do not change with it.
 */
#ifndef PHY62XX_SYS_CLK
#define PHY62XX_SYS_CLK SYS_CLK_DLL_48M
#define PHY62XX_HCLK_MHZ 48u
#endif

/* Clocks, watchdog (resets after about 2 s without a feed), the radio's
 * timebase, UART0. Call first thing in main(). */
void phy62xx_board_init(void);

/* Feed the watchdog. The main loop calls it every time round. */
void phy62xx_wdt_feed(void);

/* Reset the chip, after phy62xx_reset_wait(): nothing, but in an image with
 * phy62xx_store.c it waits for a flash write under way. */
void phy62xx_reset(void);
void phy62xx_reset_wait(void);

/* Bytes of stack never used since start: the stack is all SRAM the image
 * leaves (phy62xx.ld), and interrupts share it. */
uint32_t phy62xx_stack_unused(void);
/* Once a main loop: resets the chip if the stack's lowest 64 bytes were used,
 * so if it may have run over the variables below it. Not in the first
 * 4 to 8.5 s or so after the start. */
void phy62xx_stack_check(void);
#if PHY62XX_ROM_RAM_CHECK
/* A check build (phy62xx.cmake): the 64-byte blocks of the ROM's data the light
 * would use whose contents changed since the start, and the first one's
 * address. README.md (RAM) says what that does not show. */
uint32_t phy62xx_rom_ram_touched(uint32_t *first);
#endif

/* GPIO number `gpio` as an output, driven high when on. */
void phy62xx_gpio_out_init(uint8_t gpio);
void phy62xx_gpio_set(uint8_t gpio, bool on);

/* GPIO number `gpio` as a button's input: pulled up (strong) and pressed when
 * low, or pulled down and pressed when high. Not 2 and 3 (P2, P3: the debug
 * port). phy62xx_button_down() reads it. */
void phy62xx_button_init(uint8_t gpio, bool active_low);
bool phy62xx_button_down(uint8_t gpio, bool active_low);

/*
 * The chip off until that button is pressed: every GPIO can wake it, by level
 * (Phyplus's PHY6202 specification, 3.6.1.4 and 3.10: "All PortA and PortB pins
 * support wake-up"; the PHY6222 SDK's hal_pwrmgr_poweroff() takes any pin).
 * SRAM is lost and the boot ROM starts the image in FLASH, also after a RAM-loaded one. Call it
 * with the button up: held, it wakes the chip at once. Does not return; if the
 * chip stays on, the watchdog resets it.
 */
void phy62xx_power_off(uint8_t wake_gpio, bool active_low) __attribute__((noreturn));

/* What the software left for the boot ROM before this start: 2 the off mode,
 * 4 a reset (phy62xx_reset()), else 0. PHY62XX_START_STACK is
 * added after phy62xx_stack_check()'s reset, so that is meant to be 12.
 * A watchdog reset and the RAM loader keep the last one, without that.
 * On a PB-03F it read 1 both after a wake from off and after the reset button
 * (bench, 2026-12-30), presumably written by the boot ROM; what it reads after
 * power-up or phy62xx_reset() has not been checked. */
#define PHY62XX_START_STACK 8u
uint32_t phy62xx_start_cause(void);

/* UART: output is buffered (phy62xx_uart_drain() sends it whenever the loop
 * comes round), so printing never moves the radio's timing. */
void phy62xx_uart_puts(const char *s);
void phy62xx_uart_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void phy62xx_uart_vprintf(const char *fmt, va_list ap);
void phy62xx_uart_drain(void);
/* One received character, or -1. */
int phy62xx_uart_getc(void);
/* Send everything buffered and wait until the last bit is out. Blocks. */
void phy62xx_uart_flush(void);

/*
 * RAM loader (loader/README.md). Both block and are for a console that has
 * first made the image quiet (no radio work, no channel open):
 *
 * phy62xx_loader_take() says "ready", then reads `len` bytes from UART0 into
 * the loader window (a multiple of 4, at most its 640 bytes) and checks their
 * byte sum. phy62xx_loader_jump() starts what was taken, with interrupts off,
 * if it is still intact and starts [stack, entry] as stage2.c does; it
 * returns only if it refuses. Nothing is written to flash.
 */
#define PHY62XX_LOADER_ERANGE   (-1)
#define PHY62XX_LOADER_EDEEP    (-2)
#define PHY62XX_LOADER_ETIMEOUT (-3)
#define PHY62XX_LOADER_ESUM     (-4)
#define PHY62XX_LOADER_EVECTOR  (-5)
int phy62xx_loader_take(uint32_t len, uint32_t sum);
int phy62xx_loader_jump(void);

#ifdef __cplusplus
}
#endif

#endif /* PHY62XX_BOARD_H_ */
