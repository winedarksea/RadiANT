/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_hold.c - see eq_hold.h.
 */
#include <string.h>

#include "eq_hold.h"

void eq_hold_init(struct eq_hold *h)
{
	memset(h, 0, sizeof(*h));
}

enum eq_hold_do eq_hold_step(struct eq_hold *h, int64_t now, bool down)
{
	bool gap = now - h->seen_t > EQ_HOLD_GAP_MS;
	uint8_t was = h->stage;
	int64_t held;

	h->seen_t = now;
	if (!down) {
		h->armed = true;
		h->down = false;
		h->paired = false;
		h->stage = EQ_HOLD_NOTHING;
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
		h->t0 = now;
		h->stage = EQ_HOLD_NOTHING;
		return was == EQ_HOLD_WARN ? EQ_HOLD_LET_GO : EQ_HOLD_NOTHING;
	}
	held = now - h->t0;
	/* one stage a look, so each has its effect before the next */
	if (was == EQ_HOLD_NOTHING && held >= EQ_HOLD_PAIR_MS) {
		h->stage = EQ_HOLD_PAIR;
		if (h->paired) {        /* before a gap: once a hold */
			return EQ_HOLD_NOTHING;
		}
		h->paired = true;
	} else if (was == EQ_HOLD_PAIR && held >= EQ_HOLD_WARN_MS) {
		h->stage = EQ_HOLD_WARN;
	} else if (was == EQ_HOLD_WARN && held >= EQ_HOLD_RESET_MS) {
		h->stage = EQ_HOLD_RESET;
	} else {
		return EQ_HOLD_NOTHING;
	}
	return (enum eq_hold_do)h->stage;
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
	case EQ_LIGHT_OFF:
	default:
		return false;
	}
}
