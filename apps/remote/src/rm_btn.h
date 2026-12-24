/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_btn.h - a lever's buttons: which edges are inputs, and which holds pair or
 * forget (docs/radiant-dual-radio.md 5.5, owner rulings 119, 123 and 124,
 * 2026-12-23). Kernel-free; the board half is rm_buttons.c.
 *
 * Provenance: this project's own specification.
 *
 * A lever with two or more buttons. Two that went down less than RM_BTN_TOGETHER_MS
 * apart, held together:
 *   3 s    pairing; the new pairing replaces the old one
 *   12 s   that pairing ends, and the light warns. Letting go forgets nothing
 *   20 s   the lever forgets its pairing
 * A lever with one button, held:
 *   3 s    unpaired: pairing
 *   15 s   paired: pairing, which replaces the old one. There is no forgetting
 *
 * What the rider's inputs become:
 *   - Every press goes out at once, also one that overlaps another (ruling 123). How
 *     the gear changer queues the two is its own.
 *   - Of two held together each is *released* RM_BTN_CUT_MS after its press, though
 *     the rider holds on, so a hold that pairs does not run through the gears. One
 *     that was past that when the second went down goes with the second. Then no
 *     further press goes while both are held, nor after the 3 s until all are up.
 *   - A button that has been down for RM_BTN_TOGETHER_MS or longer is no part of
 *     that: a later press of another one does not end its hold.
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
#define RM_BTN_TOGETHER_MS  1000
/* Before a gear changer repeats a held shift: its hold delay is 500 ms as it is made
 * (shifting parameter 19). 100 ms less for a look (25 ms) and for a *released* that is
 * later on the air than its *pressed* was: some 28 ms at most on a busy link, and a few
 * slots of 8.3 ms when it is lost. A gear changer set to a shorter delay than this may
 * repeat first; the lever does not know the setting. */
#define RM_BTN_CUT_MS       400
#define RM_BTN_RELEASE_MS   2900    /* one button: *released*, a look before 3 s */

#define RM_BTN_PAIR_MS      3000
#define RM_BTN_WARN_MS      12000
#define RM_BTN_FORGET_MS    20000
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
	void (*input)(uint8_t index, bool pressed);

	bool armed[RM_BTN_MAX]; /* seen up */
	bool level[RM_BTN_MAX];
	bool sent[RM_BTN_MAX];  /* its *pressed* went and its *released* did not */
	int64_t t0[RM_BTN_MAX];
	bool with[RM_BTN_MAX];  /* held together with another: two or more, or none */
	int64_t cut_t[RM_BTN_MAX]; /* and when its *released* goes at the latest */
	bool dead;              /* no press goes */
	struct eq_hold hold;
};

/* `n` buttons. `down`: their levels now. */
void rm_btn_init(struct rm_btn *b, uint8_t n, bool holds, const bool down[],
		 void (*input)(uint8_t index, bool pressed));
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
