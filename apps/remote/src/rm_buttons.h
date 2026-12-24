/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_buttons.h - the board half of rm_btn.h: the buttons sw0-sw3 and the light led0,
 * the same for a lever on RadiANT (main.c) and on BLE (main_ble.c).
 *
 * Contexts: the buttons and the light are on the system work queue. It takes no
 * lock of the application, so a press never waits for a write to flash; the
 * application tells it what to show with the calls below, from any thread.
 */
#ifndef RM_BUTTONS_H_
#define RM_BUTTONS_H_

#include <stdbool.h>
#include <stdint.h>

#include "rm_btn.h"

#define RM_BUTTONS_MAX RM_BTN_MAX

/* What the application gives; both only post, and never block. */
void rm_post_input(uint8_t index, bool pressed);
void rm_button_do(enum rm_btn_do what);

/* The buttons the board has, the first CONFIG_REMOTE_BUTTONS of them, with their
 * functions (actuator 16.1). */
void rm_buttons_start(const uint8_t functions[RM_BUTTONS_MAX]);

#if defined(CONFIG_REMOTE_BUTTON_PAIR)
/* The lever has a pairing; it is ready to pair (the slow blink). */
void rm_buttons_state(bool paired, bool pairing);
/* EQ_LIGHT_JOINED, _FAILED or _CLEARED, from its start. */
void rm_buttons_show(enum eq_light l);
#else
static inline void rm_buttons_state(bool paired, bool pairing)
{
	(void)paired;
	(void)pairing;
}
static inline void rm_buttons_show(enum eq_light l)
{
	(void)l;
}
#endif

#endif /* RM_BUTTONS_H_ */
