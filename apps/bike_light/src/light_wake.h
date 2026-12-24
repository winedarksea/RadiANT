/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_wake.h - on or off, at the two moments the button alone does not say:
 * a start that a USB cable caused, and a press while the light goes off.
 * Kernel-free: light_button.h, <stdbool.h> and <stdint.h> only.
 */
#ifndef LIGHT_WAKE_H_
#define LIGHT_WAKE_H_

#include <stdbool.h>
#include <stdint.h>

#include "light_button.h"

/* The chip also leaves System OFF when a USB cable is plugged in. True when
 * that alone started it, so a light that was off goes off again: `causes` is
 * the reset cause register, cleared before every System OFF, `vbus` its bit
 * for the cable (0: the part has none). Any other cause beside it (the
 * button, RESET, a restart) is a start, as is a button that is down now. */
static inline bool light_wake_stay_off(uint32_t causes, uint32_t vbus, bool down)
{
	return vbus != 0u && causes == vbus && !down;
}

/* While the light goes off, on what light_button_look() returned: true once
 * the button was pressed again after the hold, which itself never counts.
 * Not true again after the look that saw the release: the caller keeps it. */
static inline bool light_wake_pressed(const struct light_button *b, enum light_button_event e)
{
	return e == LIGHT_BUTTON_PRESS || b->state == LIGHT_BUTTON_DOWN;
}

#endif /* LIGHT_WAKE_H_ */
