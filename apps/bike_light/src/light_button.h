/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_button.h - a bike light's one button: a press is the next mode, a 2 s
 * hold is off. Kernel-free and radiant-free: <stdbool.h> and <stdint.h> only,
 * so a light on another part includes it unchanged. 12 bytes of state.
 *
 * The caller looks at the pin at least every few ms and passes what it reads
 * and its millisecond clock (which may wrap):
 *   - a level counts once it was read the same for LIGHT_BUTTON_DEBOUNCE_MS;
 *   - PRESS comes on the release, so a hold is not first a mode change;
 *   - HOLD comes while the button is still down, once. Its release is nothing;
 *   - a button that is down at the start (the press that woke the light) does
 *     nothing until it was released.
 */
#ifndef LIGHT_BUTTON_H_
#define LIGHT_BUTTON_H_

#include <stdbool.h>
#include <stdint.h>

#define LIGHT_BUTTON_DEBOUNCE_MS 30u
#define LIGHT_BUTTON_HOLD_MS     2000u

enum light_button_event {
	LIGHT_BUTTON_NOTHING = 0,
	LIGHT_BUTTON_PRESS,
	LIGHT_BUTTON_HOLD,
};

enum light_button_state {
	LIGHT_BUTTON_IGNORED = 0, /* until it is up: the start, or after a hold */
	LIGHT_BUTTON_UP,
	LIGHT_BUTTON_DOWN,
};

struct light_button {
	uint32_t since;           /* `raw` as it is now since */
	uint32_t down_at;         /* the press began */
	uint8_t state;            /* enum light_button_state */
	bool raw;                 /* the last look: down */
};

static inline void light_button_init(struct light_button *b, uint32_t now_ms)
{
	b->since = now_ms;
	b->down_at = now_ms;
	b->state = LIGHT_BUTTON_IGNORED;
	b->raw = true;
}

static inline enum light_button_event light_button_look(struct light_button *b,
							uint32_t now_ms, bool down)
{
	if (down != b->raw) {
		b->raw = down;
		b->since = now_ms;
		if (down && b->state == LIGHT_BUTTON_UP) {
			b->down_at = now_ms;
		}
	}
	if ((uint32_t)(now_ms - b->since) < LIGHT_BUTTON_DEBOUNCE_MS) {
		return LIGHT_BUTTON_NOTHING;
	}
	if (!down) {
		uint8_t was = b->state;

		b->state = LIGHT_BUTTON_UP;
		return was == LIGHT_BUTTON_DOWN ? LIGHT_BUTTON_PRESS : LIGHT_BUTTON_NOTHING;
	}
	if (b->state == LIGHT_BUTTON_UP) {
		b->state = LIGHT_BUTTON_DOWN;
	}
	if (b->state == LIGHT_BUTTON_DOWN &&
	    (uint32_t)(now_ms - b->down_at) >= LIGHT_BUTTON_HOLD_MS) {
		b->state = LIGHT_BUTTON_IGNORED;
		return LIGHT_BUTTON_HOLD;
	}
	return LIGHT_BUTTON_NOTHING;
}

/* Seen up: safe to arm a wake on the pin's down level. */
static inline bool light_button_is_up(const struct light_button *b)
{
	return b->state == LIGHT_BUTTON_UP && !b->raw;
}

/* The mode a press picks. Showing `mode`: the one after it in `list` (`n` of
 * them, n > 0), or the first if it is not there (a controller's choice). A
 * light a controller switched off comes back in `last` (its last lit mode,
 * 0 if there is none). */
static inline uint8_t light_button_next(const uint8_t *list, uint8_t n, uint8_t mode,
					uint8_t last)
{
	if (mode == 0u && last != 0u) {
		return last;
	}
	for (uint8_t i = 0u; i + 1u < n; i++) {
		if (list[i] == mode) {
			return list[i + 1u];
		}
	}
	return list[0];
}

#endif /* LIGHT_BUTTON_H_ */
