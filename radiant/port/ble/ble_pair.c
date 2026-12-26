/* SPDX-License-Identifier: Apache-2.0 */
/* ble_pair.c - see ble_pair.h. The light's patterns are apps/common/eq_hold.c's. Its
 * button is not used: that takes 40 bytes of SRAM, which a CH572 with a trainer does
 * not have to spare. It also starts a hold again after 0.5 s without a look. Here the
 * main loop looks each time round, and the watchdog ends a longer gap than 0.33 s. */

#include "ble_pair.h"
#include "eq_hold.h"

_Static_assert(BLE_PAIR_HOLD_MS == EQ_HOLD_PAIR_MS && BLE_PAIR_WARN_MS == EQ_HOLD_WARN_MS &&
		       BLE_PAIR_ERASE_MS == EQ_HOLD_RESET_MS,
	       "the times of every component");

static struct {
	uint32_t down_ms;
	uint32_t shown_ms; /* since when: a window, or how an erase went */
	enum __attribute__((packed)) {
		UNSEEN,
		UP,
		DOWN,
		OPENED, /* 3 s: this hold opened the window, */
		HELD,   /* or it was open */
		WARNED,
		ERASED,
	} button;
	uint8_t shown; /* enum eq_light. EQ_LIGHT_APP: the window is open */
} s;

static void show(enum eq_light l, uint32_t now_ms)
{
	s.shown = (uint8_t)l;
	s.shown_ms = now_ms;
}

void ble_pair_begin(void)
{
	s.button = UNSEEN;
	s.shown = EQ_LIGHT_OFF;
}

bool ble_pair_button(uint32_t now_ms, bool down)
{
	uint32_t held = now_ms - s.down_ms;

	if (ble_pair_open() && now_ms - s.shown_ms >= BLE_PAIR_WINDOW_MS) {
		s.shown = EQ_LIGHT_OFF;
	}
	if (!down) {
		s.button = UP;
	} else if (s.button == UP) {
		s.button = DOWN;
		s.down_ms = now_ms;
	} else if (s.button == DOWN && held >= BLE_PAIR_HOLD_MS) {
		s.button = HELD;
		if (!ble_pair_open()) {
			s.button = OPENED;
			show(EQ_LIGHT_APP, now_ms);
		}
	} else if ((s.button == OPENED || s.button == HELD) && held >= BLE_PAIR_WARN_MS) {
		if (s.button == OPENED) {
			ble_pair_done();
		}
		s.button = WARNED;
	} else if (s.button == WARNED && held >= BLE_PAIR_ERASE_MS) {
		s.button = ERASED; /* once a hold */
		s.shown = EQ_LIGHT_OFF;
		return true;
	}
	return false;
}

void ble_pair_erased(uint32_t now_ms, bool ok)
{
	show(ok ? EQ_LIGHT_CLEARED : EQ_LIGHT_FAILED, now_ms);
}

bool ble_pair_light(uint32_t now_ms)
{
	bool over;
	bool on;

	if (s.button == WARNED) {
		return eq_light_on(EQ_LIGHT_WARN, now_ms - s.down_ms - BLE_PAIR_WARN_MS, &over);
	}
	if (s.shown == EQ_LIGHT_OFF) {
		return false;
	}
	on = eq_light_on((enum eq_light)s.shown, now_ms - s.shown_ms, &over);
	if (over) {
		s.shown = EQ_LIGHT_OFF;
	}
	return on;
}

bool ble_pair_open(void)
{
	return s.shown == EQ_LIGHT_APP;
}

void ble_pair_done(void)
{
	if (ble_pair_open()) {
		s.shown = EQ_LIGHT_OFF;
	}
}
