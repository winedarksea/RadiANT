/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_config.h - spectrum_tx's RadiANT configuration, forced into every
 * source with -include by CMakeLists.txt. It drives the radio backend itself
 * and opens no channel, so everything else is the default
 * (port/baremetal/include/radiant/radiant_baremetal_config.h).
 */

#ifndef RADIANT_SPECTRUM_TX_RADIANT_CONFIG_H_
#define RADIANT_SPECTRUM_TX_RADIANT_CONFIG_H_

#define CONFIG_RADIANT_MAX_CHANNELS 2

/* The PHY62xx is a Cortex-M0: the port's interrupt lock is PRIMASK. */
#define RADIANT_PORT_CORTEX_M 1

#include <radiant/radiant_baremetal_config.h>

#endif /* RADIANT_SPECTRUM_TX_RADIANT_CONFIG_H_ */
