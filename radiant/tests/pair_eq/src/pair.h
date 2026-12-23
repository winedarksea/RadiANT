/* SPDX-License-Identifier: Apache-2.0 */
#ifndef PAIR_H_
#define PAIR_H_
#include <stdbool.h>
#include <stdint.h>

extern bool pair_rear;
uint64_t pair_now(void);         /* us on the common clock */
uint64_t pair_env(const char *n, uint64_t d);
void pair_provision(void);      /* before the app's main(): the grouping */
void pair_run(void);            /* after it: presses, a line a second */
void pair_report(const char *why);
#endif
