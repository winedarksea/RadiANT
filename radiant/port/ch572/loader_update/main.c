/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Replaces the CH572's resident loader from an app, so a new loader does not
 * need the DOWNLOAD button either (port/ch572/README.md, "No button").
 *
 * It first writes and checks a trial copy near the end of the flash, below the
 * Bluetooth bonds, and touches the loader only if that came out right.
 *
 * For about a tenth of a second the chip has no loader. A power cut just then
 * is the one case that needs the button again. If the write does not verify,
 * the app keeps running and says so, and does not reset by itself.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "CH57x_common.h"

#include "ch572_board.h"
#include "ch572_bond.h"
#include "ch572_flash.h"

/* Below what outlives an app: ch572_bond.c's sectors, then ch572_store.c's. */
#define TRIAL_BASE (CH572_BOND_ADDR - CH572_APP_BASE)

extern const uint8_t new_loader[], new_loader_end[];

static uint32_t size(void)
{
	return (uint32_t)(new_loader_end - new_loader);
}

static const uint8_t *flash_at(uint32_t addr)
{
	__asm volatile("" : "+r"(addr)); /* 0 is an address here, not NULL */
	return (const uint8_t *)addr;
}

static bool same(uint32_t base)
{
	const uint8_t *now = flash_at(base);

	for (uint32_t i = 0u; i < size(); i++) {
		if (now[i] != new_loader[i]) {
			return false;
		}
	}
	return true;
}

/* An app, by its mark (ch572_start.S), given in place of a loader. */
static bool is_app(void)
{
	uint32_t mark;

	if (size() < 8u) {
		return false;
	}
	memcpy(&mark, new_loader + 4u, sizeof(mark));
	return mark == CH572_APP_MAGIC;
}

static bool page(uint32_t base, uint32_t at)
{
	uint32_t buf[CH572_FLASH_PAGE / 4u];
	uint32_t n = size() - at < CH572_FLASH_PAGE ? size() - at : CH572_FLASH_PAGE;

	memcpy(buf, new_loader + at, n);
	return ch572_flash_write(base + at, buf, n);
}

static bool put(uint32_t base)
{
	bool ok = true;

	for (uint32_t at = 0u; at < CH572_APP_BASE; at += CH572_FLASH_SECTOR) {
		ok = ch572_flash_erase(base + at) && ok;
	}
	for (uint32_t at = 0u; at < size(); at += CH572_FLASH_PAGE) {
		ok = page(base, at) && ok;
	}
	return ok && same(base);
}

int main(void)
{
	const char *what = "already there";

	ch572_board_init();
	/* Not in the middle of a plug being pushed in. */
	ch572_wait_us(500000u);
	if (size() == 0u || size() > CH572_APP_BASE) {
		what = "WRONG SIZE";
	} else if (is_app()) {
		what = "THAT IS AN APP, the old loader is untouched";
	} else if (!same(0u) && !put(TRIAL_BASE)) {
		what = "trial copy failed, the old loader is untouched";
	} else if (!same(0u)) {
		what = "FAILED, do not reset";
		for (uint8_t i = 0u; i < 5u; i++) {
			if (put(0u)) {
				what = "replaced";
				break;
			}
		}
	}
	for (;;) {
		ch572_board_poll();
		if (ch572_getc() == 's') {
			ch572_printf("ch572 loader update: %s\r\n", what);
		}
	}
}
