/* SPDX-License-Identifier: Apache-2.0 */
/* hrm_bench.h - the bench console (CONFIG_HRM_BENCH_SHELL), src/hrm_bench.c. */
#ifndef HRM_BENCH_H_
#define HRM_BENCH_H_

#include <stdint.h>

/* The heart-rate channel is open with this number. */
void hrm_bench_set_device(uint16_t devnum);

#endif /* HRM_BENCH_H_ */
