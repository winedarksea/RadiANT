/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_hold.c - see eq_hold.h.
 */
#include <string.h>

#include "eq_hold.h"

void eq_hold_init(struct eq_hold *h, struct eq_hold_times times)
{
	memset(h, 0, sizeof(*h));
	h->times = times;
}

/* The next stage of a hold of `held` ms, or NOTHING. */
static uint8_t next_stage(const struct eq_hold *h, int64_t held)
{
	uint16_t at = h->stage == EQ_HOLD_NOTHING ? h->times.pair
		      : h->stage == EQ_HOLD_PAIR  ? h->times.warn
		      : h->stage == EQ_HOLD_WARN  ? h->times.reset
						  : 0u;

	if (at == 0u || held < at) {
		return EQ_HOLD_NOTHING;
	}
	return h->stage == EQ_HOLD_NOTHING ? EQ_HOLD_PAIR
	       : h->stage == EQ_HOLD_PAIR  ? EQ_HOLD_WARN
					   : EQ_HOLD_RESET;
}

enum eq_hold_do eq_hold_step(struct eq_hold *h, int64_t now, bool down)
{
	int64_t since = now - h->seen_t;
	bool gap = since > EQ_HOLD_GAP_MS;
	uint8_t was = h->stage;
	int64_t held = now - h->t0;
	bool pressed;
	uint8_t stage;

	h->seen_t = now;
	if (!down) {
		pressed = h->down && was == EQ_HOLD_NOTHING && !h->gapped && !gap &&
			  held >= EQ_HOLD_PRESS_MIN_MS && held < EQ_HOLD_PRESS_MAX_MS;
		h->armed = true;
		h->down = false;
		h->paired = false;
		h->gapped = false;
		h->stage = EQ_HOLD_NOTHING;
		if (pressed) {
			return EQ_HOLD_PRESS;
		}
		return was == EQ_HOLD_WARN ? EQ_HOLD_LET_GO : EQ_HOLD_NOTHING;
	}
	if (!h->armed) {
		return EQ_HOLD_NOTHING;
	}
	if (!h->down) {
		h->down = true;
		h->t0 = now;
		return EQ_HOLD_NOTHING;
	}
	if (was == EQ_HOLD_RESET) {
		return EQ_HOLD_NOTHING;
	}
	if (gap) {
		h->gap_ms = (uint32_t)since;
		h->gapped = true;
		h->t0 = now;
		h->stage = EQ_HOLD_NOTHING;
		return was == EQ_HOLD_WARN ? EQ_HOLD_LET_GO : EQ_HOLD_NOTHING;
	}
	/* one stage a look, so each has its effect before the next */
	stage = next_stage(h, held);
	if (stage == EQ_HOLD_NOTHING) {
		return EQ_HOLD_NOTHING;
	}
	h->stage = stage;
	if (stage == EQ_HOLD_PAIR) {
		if (h->paired) {        /* before a gap: once a hold */
			return EQ_HOLD_NOTHING;
		}
		h->paired = true;
	}
	return (enum eq_hold_do)stage;
}

bool eq_light_on(enum eq_light l, int64_t t, bool *over)
{
	int64_t s = t % 1000;

	*over = false;
	switch (l) {
	case EQ_LIGHT_REMOTE:
		return s < 500;
	case EQ_LIGHT_APP:
		return s < 100 || (s >= 250 && s < 350);
	case EQ_LIGHT_WARN:
		return t % 500 < 400;
	case EQ_LIGHT_CLEARED:
		*over = t >= 3500;
		return t < 1500 || (t >= 2000 && t < 3500);
	case EQ_LIGHT_FAILED:
		*over = t >= 3000;
		return t < 3000 && t % 200 < 100;
	case EQ_LIGHT_JOINED:
		*over = t >= 10000;
		return t < 10000;
	case EQ_LIGHT_OFF:
	default:
		return false;
	}
}
