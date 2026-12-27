/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_config.h - rx_bench's RadiANT configuration (as the light's, plus
 * CRC repair and its payload check, which the light leaves out).
 */

#ifndef RADIANT_RX_BENCH_RADIANT_CONFIG_H_
#define RADIANT_RX_BENCH_RADIANT_CONFIG_H_

#define CONFIG_RADIANT_MAX_CHANNELS 1
#define CONFIG_RADIANT_CRC_REPAIR 1
#define CONFIG_RADIANT_PROFILE_SANITY 1
/* It prints how each CRC failure ended (radiant_api_stats_get()). */
#define RADIANT_COUNTERS 1

/* The PHY62xx is a Cortex-M0: the port's interrupt lock is PRIMASK. */
#define RADIANT_PORT_CORTEX_M 1

#include <radiant/radiant_baremetal_config.h>

#endif /* RADIANT_RX_BENCH_RADIANT_CONFIG_H_ */
