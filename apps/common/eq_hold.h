/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_hold.h - when a held button pairs, warns and resets, and what the light
 * shows (docs/radiant-dual-radio.md 5.5, owner rulings 114, 118, 119 and 129).
 * Kernel-free, for a component (apps/equipment/src/eq_button.c) and for a lever
 * (apps/remote/src/rm_btn.c), whose times differ. A component's:
 *
 *   short  a press let go within a second
 *   3 s    the pairing action begins
 *   7 s    it is stopped, and the light warns. Letting go from here on changes
 *          nothing: no window, no reset
 *   15 s   every pairing is removed
 *
 * The time counts from the last moment the button was seen up. A button that is
 * down when the component starts, or stuck, does nothing until it was seen up. A
 * gap between two looks longer than EQ_HOLD_GAP_MS starts the time again: a
 * release may have gone unseen in it. The pairing action does not begin a second
 * time for that.
 */
#ifndef EQ_HOLD_H_
#define EQ_HOLD_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EQ_HOLD_PAIR_MS  3000
#define EQ_HOLD_WARN_MS  7000
#define EQ_HOLD_RESET_MS 15000
#define EQ_HOLD_GAP_MS   500
/* A short press: longer than a contact bounces, and no hold that was given up. */
#define EQ_HOLD_PRESS_MIN_MS 40
#define EQ_HOLD_PRESS_MAX_MS 1000

/* When each stage begins, in ms from the press; 0: that stage and those after it
 * never come. */
struct eq_hold_times {
	uint16_t pair;
	uint16_t warn;
	uint16_t reset;
};

#define EQ_HOLD_TIMES_COMPONENT \
	((struct eq_hold_times){EQ_HOLD_PAIR_MS, EQ_HOLD_WARN_MS, EQ_HOLD_RESET_MS})

enum eq_hold_do {
	EQ_HOLD_NOTHING = 0,
	EQ_HOLD_PAIR,           /* start the pairing action */
	EQ_HOLD_WARN,           /* stop it, and warn */
	EQ_HOLD_LET_GO,         /* released while it warned */
	EQ_HOLD_RESET,          /* once; then nothing until it is released */
	EQ_HOLD_PRESS,          /* released: it was a short press */
};

struct eq_hold {
	struct eq_hold_times times; /* may change while the button is up */
	bool armed;             /* seen up since the start */
	bool down;
	bool paired;            /* EQ_HOLD_PAIR was given since it was seen up */
	bool gapped;            /* a gap since then: its end is no short press */
	uint8_t stage;          /* of this press: the last enum reached */
	int64_t t0;
	int64_t seen_t;         /* the last look */
	uint32_t gap_ms;        /* the gap that started the time again, for a log; the
				 * caller sets it back to 0 */
};

void eq_hold_init(struct eq_hold *h, struct eq_hold_times times);
/* A look at the button. At least every EQ_HOLD_GAP_MS while it is down. */
enum eq_hold_do eq_hold_step(struct eq_hold *h, int64_t now, bool down);

/* What the light shows. */
enum eq_light {
	EQ_LIGHT_OFF = 0,
	EQ_LIGHT_REMOTE,        /* pairing open, remote: a slow blink, 1 a second */
	EQ_LIGHT_APP,           /* pairing open, app: a double blink a second */
	EQ_LIGHT_WARN,          /* let go now, or every pairing goes: on, with a
				 * short gap twice a second */
	EQ_LIGHT_CLEARED,       /* every pairing went: two long flashes */
	EQ_LIGHT_FAILED,        /* a fast blink for 3 s */
	EQ_LIGHT_JOINED,        /* on for 10 s */
};

/* Whether the light is on, `t` ms after it began to show `l`; `*over` when a
 * pattern of a fixed length has ended. */
bool eq_light_on(enum eq_light l, int64_t t, bool *over);

#ifdef __cplusplus
}
#endif

#endif /* EQ_HOLD_H_ */
