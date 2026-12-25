/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The CH572's resident loader: the first 8 KB of flash. It starts the app that
 * follows it, or stays and takes a new one over the USB console, so a board
 * needs its DOWNLOAD button once, for this (port/ch572/README.md, "No button").
 *
 * It stays when an app asked for it, when three starts in a row did not get
 * healthy, or when there is no app. It never writes its own 8 KB.
 *
 * One command per line, numbers in hex, one answer line that starts with "ok"
 * or "no":
 *   s                     what is running, and why
 *   E <addr>              erase the 4 KB sector at addr
 *   W <addr> <len> <crc>  then len raw bytes, 256 at most, in one page; whole
 *                         words
 *   C <addr> <len>        CRC-32 of the flash
 *   G                     start the app
 * The first page of an app holds the word that makes it one, so flash.py
 * writes that page last: a transfer that stops half way leaves no app.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "CH57x_common.h"

#include "ch572_board.h"
#include "ch572_flash.h"
#include "ch572_usb.h"

/* With an app to go to and nothing said to the loader for this long, it goes:
 * a stray 1200 baud touch must not take a board out of service. */
#define IDLE_MS 30000u
#define DATA_MS 1000u

static uint8_t why; /* CH572_WHY_* */

static bool app_there(void)
{
	return *(const volatile uint32_t *)(CH572_APP_BASE + 4u) == CH572_APP_MAGIC;
}

/*
 * From the first instruction of _start, with SRAM still as the app left it: no
 * static data here, and not the SDK's macros: they use a CSR that _start has
 * not switched on yet. Returns to stay; R8_GLOB_RESET_KEEP then says why.
 */
void ch572_loader_decide(void);
void ch572_loader_decide(void)
{
	uint8_t keep = R8_GLOB_RESET_KEEP;
	uint8_t n = (keep & 0xF0u) == CH572_KEEP_APP ? keep & 0x0Fu : 0u;

	if ((keep & 0xF0u) == CH572_KEEP_LOADER) {
		return;
	}
	if (!app_there()) {
		R8_GLOB_RESET_KEEP = CH572_KEEP_LOADER | CH572_WHY_NO_APP;
		return;
	}
	if (n >= CH572_RESCUE_STARTS) {
		R8_GLOB_RESET_KEEP = CH572_KEEP_LOADER | CH572_WHY_BAD_STARTS;
		return;
	}
	R8_GLOB_RESET_KEEP = (uint8_t)(CH572_KEEP_APP | (n + 1u));
	/* An app that hangs before its own start of the watchdog comes back too:
	 * 5 s at the reset clock. */
	R8_WDOG_COUNT = 0u;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG1;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG2;
	SAFEOPERATE;
	R8_RST_WDOG_CTRL = RB_WDOG_RST_EN;
	R8_SAFE_ACCESS_SIG = SAFE_ACCESS_SIG0;
	__asm volatile("fence.i\n\tjr %0" : : "r"(CH572_APP_BASE));
	__builtin_unreachable();
}

static uint32_t crc32(uint32_t crc, const uint8_t *p, uint32_t len)
{
	crc = ~crc;
	while (len-- != 0u) {
		crc ^= *p++;
		for (uint8_t i = 0u; i < 8u; i++) {
			crc = (crc >> 1) ^ ((crc & 1u) != 0u ? 0xEDB88320u : 0u);
		}
	}
	return ~crc;
}

/* The app's part of the flash only. */
static bool in_app(uint32_t addr, uint32_t len)
{
	return addr >= CH572_APP_BASE && addr < CH572_FLASH_SIZE && len <= CH572_FLASH_SIZE - addr;
}

static bool number(const char **p, uint32_t *out)
{
	const char *s = *p;
	uint32_t v = 0u;

	while (*s == ' ') {
		s++;
	}
	*p = s;
	for (;; s++) {
		uint8_t d = (uint8_t)(*s | 0x20);

		if (d >= '0' && d <= '9') {
			d = (uint8_t)(d - '0');
		} else if (d >= 'a' && d <= 'f') {
			d = (uint8_t)(d - 'a' + 10u);
		} else {
			break;
		}
		v = v << 4 | d;
	}
	if (s == *p) {
		return false;
	}
	*p = s;
	*out = v;
	return true;
}

static void answer(bool ok)
{
	ch572_puts(ok ? "ok\r\n" : "no\r\n");
}

static void write_page(uint32_t addr, uint32_t len, uint32_t crc)
{
	static uint32_t page[CH572_FLASH_PAGE / 4u];
	uint32_t t0 = ch572_uptime_ms();
	uint32_t n = 0u;

	if (len == 0u || len > sizeof(page)) {
		answer(false);
		return;
	}
	while (n < len) {
		int c = ch572_getc();

		if (c >= 0) {
			((uint8_t *)page)[n++] = (uint8_t)c;
			continue;
		}
		ch572_board_poll();
		if (ch572_uptime_ms() - t0 > DATA_MS) {
			answer(false);
			return;
		}
	}
	answer(in_app(addr, len) && crc32(0u, (const uint8_t *)page, len) == crc &&
	       ch572_flash_write(addr, page, len) &&
	       crc32(0u, (const uint8_t *)addr, len) == crc);
}

static void status(void)
{
	const struct ch572_fault_record *f = ch572_last_fault();

	ch572_printf("ok ch572 loader 3, chip 0x%02x, cfg 0x%02x, start %u, why %u, app %u, "
		     "up %u ms\r\n",
		     R8_CHIP_ID, R8_GLOB_CFG_INFO, ch572_start_cause(), why, app_there(),
		     (unsigned int)ch572_uptime_ms());
	if (f != NULL) {
		ch572_printf("last fault: cause 0x%x pc 0x%x addr 0x%x sp 0x%x ra 0x%x\r\n",
			     (unsigned int)f->cause, (unsigned int)f->pc, (unsigned int)f->addr,
			     (unsigned int)f->sp, (unsigned int)f->ra);
	}
}

static void line(const char *l)
{
	const char *p = l + 1;
	uint32_t a[3];
	uint8_t n = 0u;

	while (n < 3u && number(&p, &a[n])) {
		n++;
	}
	if (l[0] == 's') {
		status();
	} else if (l[0] == 'E' && n == 1u) {
		answer(in_app(a[0], 1u) && ch572_flash_erase(a[0]));
	} else if (l[0] == 'W' && n == 3u) {
		write_page(a[0], a[1], a[2]);
	} else if (l[0] == 'C' && n == 2u && a[0] < CH572_FLASH_SIZE &&
		   a[1] <= CH572_FLASH_SIZE - a[0]) {
		uint32_t crc = 0u;

		while (a[1] != 0u) {
			uint32_t part = a[1] < 4096u ? a[1] : 4096u;

			crc = crc32(crc, (const uint8_t *)a[0], part);
			a[0] += part;
			a[1] -= part;
			ch572_board_poll();
		}
		ch572_printf("ok %08x\r\n", (unsigned int)crc);
	} else if (l[0] == 'G' && app_there()) {
		answer(true);
		ch572_board_poll();
		ch572_wait_us(20000u);
		ch572_reset();
	} else {
		answer(false);
	}
}

int main(void)
{
	static char buf[40];
	uint8_t n = 0u;
	uint32_t last = 0u;

	why = R8_GLOB_RESET_KEEP & 0x0Fu;
	/* Whatever ends this run, the next start tries the app. */
	R8_GLOB_RESET_KEEP = CH572_KEEP_APP;
	ch572_board_init();
	for (;;) {
		int c;

		ch572_board_poll();
		if (app_there() && ch572_uptime_ms() - last > IDLE_MS &&
		    !(why == CH572_WHY_BAD_STARTS && ch572_usb_configured())) {
			ch572_reset();
		}
		c = ch572_getc();
		if (c < 0) {
			continue;
		}
		last = ch572_uptime_ms();
		if (c == '\r') {
			buf[n] = '\0';
			if (n != 0u) {
				line(buf);
			}
			n = 0u;
		} else if (c != '\n' && n < sizeof(buf) - 1u) {
			buf[n++] = (char)c;
		}
	}
}
