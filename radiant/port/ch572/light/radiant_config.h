/* SPDX-License-Identifier: Apache-2.0 */
/* The light's RadiANT configuration (port/light/light_radiant_config.h) on a
 * CH572. */

/* A main's network clock message has the right count in one slot only
 * (apps/bike_light/src/light_glue.h), and this chip's main loop is at times later
 * than the 2.4 ms at which that slot is booked: up to 5.1 ms after its frame, with
 * group sync on (bench, 2026-12-30). The PB-03F does without: it was never more than
 * 1.1 ms late there, and the 200 B are stack it needs. */
#define CONFIG_RADIANT_MASTER_LATE_WRITE 1

#include "../../light/light_radiant_config.h"
