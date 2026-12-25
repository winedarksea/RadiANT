/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The heart-rate sensor's RadiANT configuration (Kconfig's job in a bare-metal
 * build: radiant_baremetal_config.h). One master, no search.
 */

#ifndef CH572_HR_RADIANT_CONFIG_H_
#define CH572_HR_RADIANT_CONFIG_H_

#define CONFIG_RADIANT_MAX_CHANNELS 1
#define RADIANT_EVENT_QUEUE_DEPTH 8u
#define RADIANT_EVENT_TERMINAL_RESERVE 3u
#define RADIANT_SEARCH_MAX_FILTERS 1
#define RADIANT_SEARCH_SEEN_ENTRIES 1
#define RADIANT_SEARCH_RF_CURSORS 1

#include <radiant/radiant_baremetal_config.h>

#endif /* CH572_HR_RADIANT_CONFIG_H_ */
