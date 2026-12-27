/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_baremetal_config.h - Kconfig's job in a bare-metal build.
 *
 * A Zephyr build gets every CONFIG_ value from Kconfig. A bare-metal build
 * has no Kconfig, so the product writes a small config header that defines
 * what it changes, then includes this file for the rest, and passes it to
 * the compiler with `-include` (see radiant/port/README.md):
 *
 *     #define CONFIG_RADIANT_MAX_CHANNELS 3
 *     #include <radiant/radiant_baremetal_config.h>
 *
 * The defaults are radiant/Kconfig's for a build with no Bluetooth, no
 * security and no diagnostics: the smallest link layer that still runs
 * every ANT channel type. A bool that Kconfig defaults to n is left
 * undefined here, because the sources test it with defined().
 */

#ifndef RADIANT_BAREMETAL_CONFIG_H_
#define RADIANT_BAREMETAL_CONFIG_H_

#define CONFIG_RADIANT 1
#define CONFIG_RADIANT_ANT_API 1
#define CONFIG_RADIANT_PORT_BAREMETAL 1

/* Channels the stack holds. 32 answers a host's capabilities request (a
 * dongle); a product sets what it opens. */
#ifndef CONFIG_RADIANT_MAX_CHANNELS
#define CONFIG_RADIANT_MAX_CHANNELS 32
#endif

/* How long the API layer sleeps with nothing to do (radiant_ant_poll()). */
#ifndef CONFIG_RADIANT_API_IDLE_WAKE_MS
#define CONFIG_RADIANT_API_IDLE_WAKE_MS 60000
#endif

/* A master's reply window, either side of the expected reply. */
#ifndef CONFIG_RADIANT_MASTER_REPLY_EARLY_US
#define CONFIG_RADIANT_MASTER_REPLY_EARLY_US 250
#endif
#ifndef CONFIG_RADIANT_MASTER_REPLY_LATE_US
#define CONFIG_RADIANT_MASTER_REPLY_LATE_US 250
#endif

/* Acknowledgements sent again for a repeated inbound acknowledged frame. */
#ifndef CONFIG_RADIANT_INBOUND_ACK_REPEATS
#define CONFIG_RADIANT_INBOUND_ACK_REPEATS 5
#endif

#ifndef CONFIG_RADIANT_SEARCH_MULTI_ADDR_MAX
#define CONFIG_RADIANT_SEARCH_MULTI_ADDR_MAX 2
#endif

/* Logging through radiant_port_vlog(): 0 none, 1 errors ... 4 debug. */
#ifndef CONFIG_RADIANT_LOG_LEVEL
#define CONFIG_RADIANT_LOG_LEVEL 0
#endif

/* The core's counters (radiant_count.h): off, for no console here prints them.
 * An image that reads them sets 1. */
#ifndef RADIANT_COUNTERS
#define RADIANT_COUNTERS 0
#endif

/* CONFIG_HWINFO is left undefined: radiant_ant_serial_number_get() then
 * answers INVALID_MESSAGE, as it does when there is no id to give. An image
 * that calls it, on a port with a radiant_port_device_id(), defines
 * CONFIG_HWINFO in its radiant_config.h. The PHY62xx port has none: the
 * PB-03F's chip-id words in flash (0x11000800) are blank. */

#endif /* RADIANT_BAREMETAL_CONFIG_H_ */
