/* SPDX-License-Identifier: Apache-2.0 */
/* The small devices' board (port/app/app_board.h) on a CH572. */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_port_fmt.h>

#include "app_board.h"
#include "ch572_board.h"
#include "ch572_usb.h"
#include "radiant_ch572.h"

void app_board_init(void)
{
	ch572_board_init();
}

void app_board_poll(void)
{
	ch572_board_poll();
}

int app_board_getc(void)
{
	return ch572_getc();
}

void app_board_printf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	radiant_port_vfmt(ch572_usb_putc, fmt, ap);
	va_end(ap);
}

void app_board_status(void)
{
	const struct ch572_radio_seen *r = &ch572_radio_seen;
	const struct ch572_fault_record *f = ch572_last_fault();

	/* "ch572 " first: flash.py looks for it. */
	ch572_printf("ch572 app: up %u ms, start %u, bad starts %u, stack never used %u B, rf tx %u "
		     "rx %u crcerr %u timeout %u other %u unasked %u (0x%x), tx took %u us, call %u us\r\n",
		     (unsigned int)ch572_uptime_ms(), ch572_start_cause(), ch572_bad_starts(),
		     (unsigned int)ch572_stack_unused(), (unsigned int)r->tx_done,
		     (unsigned int)r->rx, (unsigned int)r->rx_crcerr, (unsigned int)r->timeout,
		     (unsigned int)r->other, (unsigned int)r->unasked, (unsigned int)r->unasked_sta,
		     (unsigned int)r->tx_us,
		     (unsigned int)r->start_us);
	if (f != NULL) {
		ch572_printf("last fault: cause 0x%x pc 0x%x addr 0x%x sp 0x%x ra 0x%x\r\n",
			     (unsigned int)f->cause, (unsigned int)f->pc, (unsigned int)f->addr,
			     (unsigned int)f->sp, (unsigned int)f->ra);
	}
}

int app_board_command(const char *line)
{
	if (line[0] == 'R' && line[1] == '\0') {
		ch572_reset();
	}
	if (line[0] == 'C') { /* by itself: after a long status it does not fit */
		app_board_status();
		return 1;
	}
#if defined(CH572_PROFILE)
	if (line[0] == 'P') {
		ch572_profile_print();
		return 1;
	}
#endif
#if defined(CH572_RADIO_GUEST)
	return ch572_ble_command(line);
#else
	return 0;
#endif
}
