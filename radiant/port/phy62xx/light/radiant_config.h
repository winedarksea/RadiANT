/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_config.h - the light's RadiANT configuration (Kconfig's job in a
 * bare-metal build: port/baremetal/include/radiant/radiant_baremetal_config.h).
 * Forced into every source with -include by CMakeLists.txt.
 */

#ifndef RADIANT_LIGHT_RADIANT_CONFIG_H_
#define RADIANT_LIGHT_RADIANT_CONFIG_H_

/* The light's own 0x23 channel and the 0x24 shared one; one spare. */
#define CONFIG_RADIANT_MAX_CHANNELS 3

/* The PHY62xx is a Cortex-M0: the port's interrupt lock is PRIMASK. */
#define RADIANT_PORT_CORTEX_M 1

#include <radiant/radiant_baremetal_config.h>

#endif /* RADIANT_LIGHT_RADIANT_CONFIG_H_ */
