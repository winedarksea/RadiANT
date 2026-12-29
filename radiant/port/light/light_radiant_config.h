/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_radiant_config.h - the light's RadiANT configuration (Kconfig's job in
 * a bare-metal build: port/baremetal/include/radiant/radiant_baremetal_config.h).
 * A chip's radiant_config.h adds what is its own and includes this one;
 * CMakeLists.txt forces that into every source with -include.
 */

#ifndef LIGHT_RADIANT_CONFIG_H_
#define LIGHT_RADIANT_CONFIG_H_

/* The light's own 0x23 channel and the 0x24 shared one; with LIGHT_GROUP_SYNC
 * (light_config.h) its beacon and the scan too. */
#if defined(LIGHT_GROUP_SYNC) && LIGHT_GROUP_SYNC
#define CONFIG_RADIANT_MAX_CHANNELS 4
#else
#define CONFIG_RADIANT_MAX_CHANNELS 2
#endif
/* The light places the two itself (light_main.c, shared_step() and light_reopen()), and
 * on the PHY62xx code is SRAM. */
#define RADIANT_CHANNEL_PLACE_MASTERS 0

/* The event queue (radiant_event.h), for two channels at 8 Hz that the main
 * loop empties every time round: 10 messages, and 6 kept for the three each
 * channel's transfers and close may owe. The default 32 costs 768 B more. The
 * beacon and the scan make no transfers and owe their close only, and add at
 * most about 20 messages a second. */
#define RADIANT_EVENT_QUEUE_DEPTH 16u
#define RADIANT_EVENT_TERMINAL_RESERVE (CONFIG_RADIANT_MAX_CHANNELS + 4u)
/* What it owes a full queue, for the channels there are. */
#define RADIANT_EVENT_CHANNEL_MAX (CONFIG_RADIANT_MAX_CHANNELS - 1u)
/* These radios match one address at a time (caps.max_filters and
 * caps.max_addr_groups are 1): a window never has a second. With the default 8 the
 * scheduler clamps to those same caps, and no caller here asks for more than one
 * address, so this only makes its arrays smaller. */
#define RADIANT_SCHED_MAX_FILTERS 1u

/* The search (radiant_search.h) is only ever for one light, by its full
 * channel id on one frequency: no crowd to remember. These radios match one
 * address at a time. */
#define RADIANT_SEARCH_MAX_FILTERS 1
#define RADIANT_SEARCH_SEEN_ENTRIES 4
#define RADIANT_SEARCH_RF_CURSORS 1

#include <radiant/radiant_baremetal_config.h>

#endif /* LIGHT_RADIANT_CONFIG_H_ */
