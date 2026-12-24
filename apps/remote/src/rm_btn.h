/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_btn.h - a lever's buttons: which edges are inputs, and which holds pair or
 * forget (docs/radiant-dual-radio.md 5.5, owner ruling 119, 2026-12-23).
 * Kernel-free; the board half is rm_buttons.c.
 *
 * Provenance: this project's own specification.
 *
 * A lever with two or more buttons. Two held together:
 *   3 s    pairing; the new pairing replaces the old one
 *   12 s   that pairing ends, and the light warns. Letting go forgets nothing
 *   15 s   the lever forgets its pairing
 * A lever with one button, held:
 *   3 s    unpaired: pairing
 *   15 s   paired: pairing, which replaces the old one. There is no forgetting
 *
 * What the rider's inputs become:
 *   - A press goes out at once, always, when no other button is down.
 *   - A press that starts less than RM_BTN_TOGETHER_MS after another button went
 *     down, with that one still down, is held back. It goes as soon as one of the
 *     two is let go. When both have been down RM_BTN_COMBO_MS they are the
 *     combination: the press held back never goes, the first one's *released*
 *     does, and nothing goes until every button is up.
 *   - So a button that has been down longer (a hold that repeats, or one that
 *     sticks) never holds another one's press back.
 *   - A lever with one *harder* and one *easier* and no front function can give a
 *     gear changer's chord by itself (docs/radiant-shifting.md 3.5). Its second
 *     press inside RM_BTN_COMBO_MS goes at once, or there would be no chord. So
 *     pairing with these two gives a chord, or a shift each way, first.
 *   - One button: *released* goes before 3 s, so a hold does not repeat on.
 *   - A button that is down at power-on does nothing until it was seen up.
 */
#ifndef RM_BTN_H_
#define RM_BTN_H_

#include <stdbool.h>
#include <stdint.h>

#include "eq_hold.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RM_BTN_MAX          4u
#define RM_BTN_NONE         0xFFu
#define RM_BTN_TOGETHER_MS  1000
#define RM_BTN_COMBO_MS     200     /* the longest chord window (shifting 3.5) */
#define RM_BTN_RELEASE_MS   2900    /* one button: *released*, a look before 3 s */

#define RM_BTN_PAIR_MS      3000
#define RM_BTN_WARN_MS      12000
#define RM_BTN_FORGET_MS    15000
#define RM_BTN_ONE_PAIR_MS  15000   /* one button, paired */

enum rm_btn_do {
	RM_BTN_NOTHING = 0,
	RM_BTN_PAIR,            /* start pairing */
	RM_BTN_WARN,            /* stop what this hold started, and warn */
	RM_BTN_LET_GO,          /* let go while it warned */
	RM_BTN_FORGET,
};

struct rm_btn {
	uint8_t n;              /* buttons there are */
	bool holds;             /* holds pair and forget; else every edge goes */
	uint8_t chord[2];       /* the buttons of a chord of its own, or NONE */
	void (*input)(uint8_t index, bool pressed);

	bool armed[RM_BTN_MAX]; /* seen up */
	bool level[RM_BTN_MAX];
	bool sent[RM_BTN_MAX];  /* its *pressed* went and its *released* did not */
	bool back[RM_BTN_MAX];  /* held back */
	int64_t t0[RM_BTN_MAX];
	bool two;               /* two are down together ... */
	bool dead;              /* ... and are the combination; until all are up */
	int64_t two_t;
	struct eq_hold hold;
};

/* `n` buttons with their `functions` (actuator 16.1). `down`: their levels now. */
void rm_btn_init(struct rm_btn *b, uint8_t n, bool holds, const uint8_t functions[],
		 const bool down[], void (*input)(uint8_t index, bool pressed));
/* A button's level, debounced. `paired`: the lever has a pairing now. */
enum rm_btn_do rm_btn_edge(struct rm_btn *b, int64_t now, uint8_t index, bool down,
			   bool paired);
/* A look, at least every EQ_HOLD_GAP_MS while rm_btn_looks(). */
enum rm_btn_do rm_btn_look(struct rm_btn *b, int64_t now);
/* Something may still come from the buttons as they are now. */
bool rm_btn_looks(const struct rm_btn *b);

#ifdef __cplusplus
}
#endif

#endif /* RM_BTN_H_ */
