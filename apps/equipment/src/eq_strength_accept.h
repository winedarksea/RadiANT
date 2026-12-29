/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_strength_accept.h - the sustained strength run of bench block B6
 * (docs/radiant-strength.md 4.6): 600 attempts at 120 a minute, sets of 10
 * with no rest between them, and a count of the attempt heads (page 2) the
 * radio actually transmitted. Kernel-free (tests/glue).
 *
 * The kind calls eq_sacc_due()/_made() from its tick, under the core's lock,
 * and eq_sacc_sent() from the radio's transmit callback. `run` is set last
 * and cleared before the counts are read.
 */
#ifndef EQ_STRENGTH_ACCEPT_H_
#define EQ_STRENGTH_ACCEPT_H_

#include <stdbool.h>
#include <stdint.h>

#define EQ_SACC_TOTAL     600u
#define EQ_SACC_PERIOD_MS 500
#define EQ_SACC_SET       10u
/* An attempt made this long after it was due is late. The schedule then
 * restarts from it, so that a stalled tick is not caught up in a burst. */
#define EQ_SACC_LATE_MS   150
/* After the last attempt: longer than a head page can wait (64 messages). */
#define EQ_SACC_DRAIN_MS  10000

struct eq_sacc {
	volatile bool run;
	uint16_t first;        /* the run's first attempt ID */
	uint16_t made;         /* attempts so far */
	int64_t first_ms, last_ms, due_ms;
	uint32_t max_gap_ms;   /* the longest time between two attempts */
	uint16_t late;         /* attempts made late */
	uint32_t sends;        /* page 2 transmissions of the run */
	uint32_t unique;       /* attempts with at least one */
	uint8_t seen[(EQ_SACC_TOTAL + 7u) / 8u];
};

void eq_sacc_start(struct eq_sacc *a, uint16_t first_id, int64_t now);
/* An attempt is due now. The times are absolute, so a tick that is a little
 * late does not slow the rate. */
bool eq_sacc_due(const struct eq_sacc *a, int64_t now);
/* The attempt was made. -1: not the next ID (another attempt came between);
 * 1: it ends a set; else 0. */
int eq_sacc_made(struct eq_sacc *a, int32_t id, int64_t now);
/* A page that went on the air. The attempt ID when it is a live head page of
 * this run, else -1. */
int32_t eq_sacc_sent(struct eq_sacc *a, const uint8_t page[8]);
/* All attempts made and the drain over. */
bool eq_sacc_over(const struct eq_sacc *a, int64_t now);
/* Attempt `k` (0 to made - 1) has had its head page transmitted. */
bool eq_sacc_seen(const struct eq_sacc *a, uint16_t k);

#endif /* EQ_STRENGTH_ACCEPT_H_ */
