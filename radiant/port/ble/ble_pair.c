/* SPDX-License-Identifier: Apache-2.0 */
/* ble_pair.c - see ble_pair.h. Not apps/common/eq_hold.c: that takes 40 bytes of
 * SRAM, which a CH572 with a trainer does not have to spare. */

#include "ble_pair.h"

static struct {
	uint32_t down_ms;
	uint32_t open_ms;
	enum __attribute__((packed)) { UNSEEN, UP, DOWN, HELD } button;
	bool open;
} s;

void ble_pair_begin(void)
{
	s.button = UNSEEN;
	s.open = false;
}

void ble_pair_button(uint32_t now_ms, bool down)
{
	if (s.open && now_ms - s.open_ms >= BLE_PAIR_WINDOW_MS) {
		s.open = false;
	}
	if (!down) {
		s.button = UP;
	} else if (s.button == UP) {
		s.button = DOWN;
		s.down_ms = now_ms;
	} else if (s.button == DOWN && now_ms - s.down_ms >= BLE_PAIR_HOLD_MS) {
		s.button = HELD; /* once a hold */
		if (!s.open) {
			s.open = true;
			s.open_ms = now_ms;
		}
	}
}

bool ble_pair_open(void)
{
	return s.open;
}

void ble_pair_done(void)
{
	s.open = false;
}
