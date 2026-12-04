/* SPDX-License-Identifier: Apache-2.0 */
/*
 * factory_reset_hold.h - when a held sw0 becomes a factory reset.
 *
 * Pure arithmetic, no Zephyr, so apps/dongle_thread/tests/factory_reset_hold
 * runs it on native_sim. src/self_channels.c owns the button and calls
 * factory_reset_hold_step() from its work item; src/factory_reset.c does the
 * wipe.
 *
 * THE RULE. The reset fires only when sw0 has been held, without a release
 * the code could see, for press_ms counted from the LATEST press edge. Three
 * things make that true:
 *
 *   1. Every press edge restarts the count. The ISR stamps the edge time and
 *      reschedules the work, so press-release-press inside press_ms starts
 *      over from the second press. A release bounce produces press edges
 *      too; they only move the count later.
 *   2. The pin is sampled at every checkpoint, not only at expiry: 3 s, each
 *      10 s mark below press_ms, then press_ms. A released pin at any of them
 *      ends the chain, and only a new press edge starts another. This is a
 *      backstop for rule 1, not a replacement: it catches a re-press whose
 *      edge the interrupt missed whenever the release spanned a sample,
 *      and samples are at most 10 s apart.
 *   3. The elapsed time is always recomputed from the stamped edge, never
 *      carried in the work item. A run that races a new edge therefore
 *      reads the new stamp and waits, whatever delay it was scheduled with.
 *
 * The checkpoints are also when the countdown is logged ("factory reset in
 * N s"), so a long hold can be followed over RTT.
 */

#ifndef FACTORY_RESET_HOLD_H_
#define FACTORY_RESET_HOLD_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The first checkpoint and countdown line. */
#define FACTORY_RESET_HOLD_FIRST_MS 3000u
/* Later checkpoints fall on multiples of this. */
#define FACTORY_RESET_HOLD_STEP_MS  10000u

enum factory_reset_hold_action {
	FACTORY_RESET_HOLD_STOP,  /* released: end the chain, do nothing */
	FACTORY_RESET_HOLD_WAIT,  /* held, not long enough: run again in next_ms */
	FACTORY_RESET_HOLD_RESET, /* held for press_ms: wipe and reboot */
};

struct factory_reset_hold_step {
	enum factory_reset_hold_action action;
	/* WAIT only: log the countdown on this run. */
	bool warn;
	/* WAIT only: whole seconds left, rounded up. */
	uint32_t remaining_s;
	/* WAIT only: delay to the next checkpoint, > 0. */
	uint32_t next_ms;
};

/*
 * elapsed_ms: now minus the latest press edge, read in that order so it can
 * never be negative. held: the pin, read before the edge stamp (an edge that
 * lands after the pin read is then the one the stamp shows, or it has
 * already rescheduled the work). press_ms: the hold that resets, > 0.
 */
static inline struct factory_reset_hold_step
factory_reset_hold_step(uint32_t elapsed_ms, bool held, uint32_t press_ms)
{
	struct factory_reset_hold_step s = {
		.action = FACTORY_RESET_HOLD_STOP,
		.warn = false,
		.remaining_s = 0u,
		.next_ms = 0u,
	};
	uint32_t next;

	if (!held) {
		return s;
	}
	if (elapsed_ms >= press_ms) {
		s.action = FACTORY_RESET_HOLD_RESET;
		return s;
	}

	s.action = FACTORY_RESET_HOLD_WAIT;
	s.warn = elapsed_ms >= FACTORY_RESET_HOLD_FIRST_MS;
	s.remaining_s = (press_ms - elapsed_ms + 999u) / 1000u;

	/* The first checkpoint after elapsed_ms: 3 s, then the next 10 s mark,
	 * capped at press_ms. A work item never fires early, so a run lands on
	 * or just after its checkpoint and moves on to the next one. */
	if (elapsed_ms < FACTORY_RESET_HOLD_FIRST_MS) {
		next = FACTORY_RESET_HOLD_FIRST_MS;
	} else {
		next = (elapsed_ms / FACTORY_RESET_HOLD_STEP_MS + 1u) *
		       FACTORY_RESET_HOLD_STEP_MS;
	}
	if (next > press_ms) {
		next = press_ms;
	}
	s.next_ms = next - elapsed_ms;
	return s;
}

#ifdef __cplusplus
}
#endif

#endif /* FACTORY_RESET_HOLD_H_ */
