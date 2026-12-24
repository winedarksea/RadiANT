/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_btn.c - see rm_btn.h.
 */
#include <string.h>

#include "rm_btn.h"

#define FN_HARDER       0x10u
#define FN_EASIER       0x11u
#define FN_FRONT_FIRST  0x12u
#define FN_FRONT_LAST   0x14u

/* The gear changer's rule (shifting 3.5 rule 5), for this lever alone. */
static void find_chord(struct rm_btn *b, const uint8_t functions[])
{
	uint8_t harder = 0u, easier = 0u, front = 0u;

	b->chord[0] = RM_BTN_NONE;
	b->chord[1] = RM_BTN_NONE;
	for (uint8_t i = 0; i < b->n; i++) {
		if (functions[i] == FN_HARDER) {
			b->chord[0] = i;
			harder++;
		} else if (functions[i] == FN_EASIER) {
			b->chord[1] = i;
			easier++;
		} else if (functions[i] >= FN_FRONT_FIRST && functions[i] <= FN_FRONT_LAST) {
			front++;
		}
	}
	if (harder != 1u || easier != 1u || front != 0u) {
		b->chord[0] = RM_BTN_NONE;
		b->chord[1] = RM_BTN_NONE;
	}
}

void rm_btn_init(struct rm_btn *b, uint8_t n, bool holds, const uint8_t functions[],
		 const bool down[], void (*input)(uint8_t index, bool pressed))
{
	memset(b, 0, sizeof(*b));
	b->n = n > RM_BTN_MAX ? RM_BTN_MAX : n;
	b->holds = holds;
	b->input = input;
	find_chord(b, functions);
	for (uint8_t i = 0; i < b->n; i++) {
		b->level[i] = down[i];
		b->armed[i] = !down[i];
	}
	eq_hold_init(&b->hold, (struct eq_hold_times){RM_BTN_PAIR_MS, RM_BTN_WARN_MS,
						      RM_BTN_FORGET_MS});
	(void)eq_hold_step(&b->hold, 0, false); /* rm_btn has its own `armed` */
}

static void press(struct rm_btn *b, uint8_t i)
{
	b->back[i] = false;
	b->sent[i] = true;
	b->input(i, true);
}

static void release(struct rm_btn *b, uint8_t i)
{
	if (b->sent[i]) {
		b->sent[i] = false;
		b->input(i, false);
	}
}

static uint8_t downs(const struct rm_btn *b)
{
	uint8_t n = 0u;

	for (uint8_t i = 0; i < b->n; i++) {
		n += b->level[i] && b->armed[i] ? 1u : 0u;
	}
	return n;
}

/* Another button that went down so lately that `i` may be meant with it. */
static uint8_t together_with(const struct rm_btn *b, int64_t now, uint8_t i)
{
	for (uint8_t k = 0; k < b->n; k++) {
		if (k != i && b->level[k] && b->armed[k] &&
		    now - b->t0[k] < RM_BTN_TOGETHER_MS) {
			return k;
		}
	}
	return RM_BTN_NONE;
}

static bool chord(const struct rm_btn *b, int64_t now, uint8_t i, uint8_t k)
{
	return ((b->chord[0] == i && b->chord[1] == k) ||
		(b->chord[0] == k && b->chord[1] == i)) &&
	       now - b->t0[k] < RM_BTN_COMBO_MS;
}

static enum rm_btn_do hold_step(struct rm_btn *b, int64_t now, bool down)
{
	switch (eq_hold_step(&b->hold, now, down)) {
	case EQ_HOLD_PAIR:
		return RM_BTN_PAIR;
	case EQ_HOLD_WARN:
		return RM_BTN_WARN;
	case EQ_HOLD_LET_GO:
		return RM_BTN_LET_GO;
	case EQ_HOLD_RESET:
		return RM_BTN_FORGET;
	default:
		return RM_BTN_NOTHING;
	}
}

static void went_down(struct rm_btn *b, int64_t now, uint8_t i)
{
	uint8_t k = together_with(b, now, i);

	b->t0[i] = now;
	if (b->dead) {
		return;
	}
	if (k == RM_BTN_NONE) {
		press(b, i);
		return;
	}
	if (!b->two) {
		b->two = true;
		b->two_t = now;
	}
	if (chord(b, now, i, k)) {
		press(b, i);
	} else {
		b->back[i] = true;
	}
}

/* The end of two together before they were the combination: they were two presses. */
static void went_up(struct rm_btn *b, uint8_t i)
{
	if (b->back[i]) {
		press(b, i);
	}
	release(b, i);
	if (b->two && !b->dead && downs(b) < 2u) {
		b->two = false;
		for (uint8_t k = 0; k < b->n; k++) {
			if (b->back[k]) {
				press(b, k);
			}
		}
	}
}

enum rm_btn_do rm_btn_edge(struct rm_btn *b, int64_t now, uint8_t i, bool down, bool paired)
{
	bool was;
	enum rm_btn_do d;

	if (i >= b->n || b->level[i] == down) {
		return RM_BTN_NOTHING;
	}
	was = b->armed[i];
	b->level[i] = down;
	b->armed[i] = true;
	if (!was) {
		return RM_BTN_NOTHING;  /* the end of a press nobody saw begin */
	}
	if (!b->holds) {
		if (down) {
			press(b, i);
		} else {
			release(b, i);
		}
		return RM_BTN_NOTHING;
	}
	if (b->n == 1u) {
		if (down) {
			b->hold.times = (struct eq_hold_times){
				paired ? RM_BTN_ONE_PAIR_MS : RM_BTN_PAIR_MS, 0u, 0u};
			b->t0[i] = now;
			press(b, i);
		} else {
			release(b, i);
		}
		return hold_step(b, now, down);
	}
	/* two of them, from the moment both are down; one let go ends it */
	if (down) {
		went_down(b, now, i);
		return b->two && !b->dead ? hold_step(b, now, true) : RM_BTN_NOTHING;
	}
	went_up(b, i);
	d = hold_step(b, now, false);
	if (downs(b) == 0u) {
		b->two = false;
		b->dead = false;
	}
	return d;
}

enum rm_btn_do rm_btn_look(struct rm_btn *b, int64_t now)
{
	if (!b->holds) {
		return RM_BTN_NOTHING;
	}
	if (b->n == 1u) {
		if (b->sent[0] && now - b->t0[0] >= RM_BTN_RELEASE_MS) {
			release(b, 0u);
		}
		return b->hold.down ? hold_step(b, now, true) : RM_BTN_NOTHING;
	}
	if (b->two && !b->dead && now - b->two_t >= RM_BTN_COMBO_MS) {
		b->dead = true;
		for (uint8_t i = 0; i < b->n; i++) {
			b->back[i] = false;
			release(b, i);
		}
	}
	return b->hold.down ? hold_step(b, now, true) : RM_BTN_NOTHING;
}

bool rm_btn_looks(const struct rm_btn *b)
{
	if (b->hold.down) {
		/* until its last stage */
		return b->n == 1u ? b->hold.stage == EQ_HOLD_NOTHING
				  : b->hold.stage != EQ_HOLD_RESET;
	}
	return b->two && !b->dead;
}
