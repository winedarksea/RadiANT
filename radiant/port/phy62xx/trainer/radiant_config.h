/* SPDX-License-Identifier: Apache-2.0 */
/* The trainer's RadiANT configuration on a PHY62xx: one master, no search. */

#ifndef PHY62XX_TRAINER_RADIANT_CONFIG_H_
#define PHY62XX_TRAINER_RADIANT_CONFIG_H_

/* The PHY62xx is a Cortex-M0: the port's interrupt lock is PRIMASK. */
#define RADIANT_PORT_CORTEX_M 1

#define CONFIG_RADIANT_MAX_CHANNELS 1
#define RADIANT_EVENT_QUEUE_DEPTH 8u
#define RADIANT_EVENT_TERMINAL_RESERVE 3u
#define RADIANT_SEARCH_MAX_FILTERS 1
#define RADIANT_SEARCH_SEEN_ENTRIES 1
#define RADIANT_SEARCH_RF_CURSORS 1

#include <radiant/radiant_baremetal_config.h>

#endif /* PHY62XX_TRAINER_RADIANT_CONFIG_H_ */
