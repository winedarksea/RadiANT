/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_btn.c - see rm_btn.h.
 */
#include <string.h>

#include "rm_btn.h"

void rm_btn_init(struct rm_btn *b, uint8_t n, bool holds, const bool down[],
		 void (*input)(uint8_t index, bool pressed))
{
	memset(b, 0, sizeof(*b));
	b->n = n > RM_BTN_MAX ? RM_BTN_MAX : n;
	b->holds = holds;
	b->input = input;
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

/* How many of the buttons held together are still down. */
static uint8_t together(const struct rm_btn *b)
{
	uint8_t n = 0u;

	for (uint8_t i = 0; i < b->n; i++) {
		n += b->with[i] ? 1u : 0u;
	}
	return n;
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

/* Every press goes at once (owner ruling 123). With another one that went down less than
 * RM_BTN_TOGETHER_MS ago it may be the combination, so both get a time for their
 * *released*: each its own, or with this one when it is past that already. */
static void went_down(struct rm_btn *b, int64_t now, uint8_t i)
{
	bool others = false;

	b->t0[i] = now;
	if (b->dead) {
		return;
	}
	press(b, i);
	for (uint8_t k = 0; k < b->n; k++) {
		if (k == i || !b->level[k] || !b->armed[k] ||
		    now - b->t0[k] >= RM_BTN_TOGETHER_MS) {
			continue;
		}
		others = true;
		if (!b->with[k]) {
			b->with[k] = true;
			b->cut_t[k] = (now - b->t0[k] < RM_BTN_CUT_MS ? b->t0[k] : now) +
				      RM_BTN_CUT_MS;
		}
	}
	if (others) {
		b->with[i] = true;
		b->cut_t[i] = now + RM_BTN_CUT_MS;
	}
}

/* The *released* that are due, while two are held together. */
static void cut(struct rm_btn *b, int64_t now)
{
	bool all = true;

	for (uint8_t i = 0; i < b->n; i++) {
		if (b->with[i] && now >= b->cut_t[i]) {
			release(b, i);
		}
		all = all && !(b->with[i] && b->sent[i]);
	}
	b->dead = b->dead || all;
}

/* True: that was the end of two held together. */
static bool went_up(struct rm_btn *b, uint8_t i)
{
	release(b, i);
	if (!b->with[i]) {
		return false;
	}
	b->with[i] = false;
	if (together(b) >= 2u) {
		return false;
	}
	memset(b->with, 0, sizeof(b->with));
	/* given up before it paired: two presses, and the next one goes too */
	b->dead = b->dead && b->hold.stage != EQ_HOLD_NOTHING;
	return true;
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
	/* two of them, from the moment both are down; when fewer are it ends */
	if (down) {
		went_down(b, now, i);
		return together(b) != 0u ? hold_step(b, now, true) : RM_BTN_NOTHING;
	}
	d = went_up(b, i) ? hold_step(b, now, false) : RM_BTN_NOTHING;
	if (downs(b) == 0u) {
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
	if (together(b) != 0u) {
		cut(b, now);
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
	return false;
}
