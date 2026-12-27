/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_count.h - whether the core keeps its counters.
 *
 * The core counts what it does (struct radiant_transfer_stats,
 * radiant_event_stats, radiant_search_stats, radiant_api_stats) for tests, logs
 * and the diagnostics page. Nothing in it decides anything by a counter. A small
 * image that reads none of them sets RADIANT_COUNTERS 0 in its config header
 * (radiant/port/README.md): the counters, the code that keeps them and the
 * functions that return them are then not built. Every Kconfig build has them.
 */
#ifndef RADIANT_COUNT_H_
#define RADIANT_COUNT_H_

#ifndef RADIANT_COUNTERS
#define RADIANT_COUNTERS 1
#endif

/* RADIANT_COUNT(t->stats.retries++); nothing at all without counters. */
#if RADIANT_COUNTERS
#define RADIANT_COUNT(statement) (statement)
#else
#define RADIANT_COUNT(statement) ((void)0)
#endif

#endif /* RADIANT_COUNT_H_ */
