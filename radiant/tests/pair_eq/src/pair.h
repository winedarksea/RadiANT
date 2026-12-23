/* SPDX-License-Identifier: Apache-2.0 */
#ifndef PAIR_H_
#define PAIR_H_
#include <stdbool.h>
#include <stdint.h>

extern bool pair_rear;
uint64_t pair_now(void);         /* us on the common clock */
uint64_t pair_env(const char *n, uint64_t d);
/* The lever's slot at the rear, given to both (PAIR_LEVER=1). */
#define PAIR_LEVER_KEY { 9, 8, 7, 6, 5, 4, 3, 2, 1, 16, 15, 14, 13, 12, 11, 10 }
#define PAIR_LEVER_SLOT 0u
void pair_provision(void);      /* before the app's main(): the grouping */
void pair_run(void);            /* after it: presses, a line a second */
void pair_report(const char *why);
#endif
