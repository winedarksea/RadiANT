/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The group sync beacon (docs/device-profiles.md 3.21): how one light's
 * place in the group phase (radiant_light_sync.h) reaches the lights of other
 * riders.
 *
 * Every light sends it on a master channel with the SAME channel ID, so a
 * receiver that can match only one address at a time (PHY62xx, CH57x) hears
 * every sender with one background scan. The sender's own device number is in
 * the page. A light sends it about once a second, and only while it has a
 * phase to share.
 *
 * Page 0x01: [0] 0x01 (page, and version of the layout), [1..2] pos: the
 * sender's position in the 2 s cycle at this frame's transmission (LE, 1/32768
 * s), [3..4] domain (LE, never 0), [5..6] sender's device number (LE, never
 * 0), [7] bits 0-6 age code, bit 7 relay, as radiant_light_sync.h has them.
 */

#ifndef RADIANT_LIGHT_BEACON_H_
#define RADIANT_LIGHT_BEACON_H_

#include <stdint.h>

#include <radiant/radiant_light_sync.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The channel ID every light shares, on the ANT+ network key and RF 57. */
#define RADIANT_LIGHT_BEACON_DEVICE_TYPE   0x68u
#define RADIANT_LIGHT_BEACON_DEVICE_NUMBER 0x5247u
#define RADIANT_LIGHT_BEACON_TRANS_TYPE    0x05u
#define RADIANT_LIGHT_BEACON_RF_FREQ       57u
/* Eight messages of the light's own 0x23 channel: 997 ms. */
#define RADIANT_LIGHT_BEACON_PERIOD        32672u

#define RADIANT_LIGHT_BEACON_PAGE          0x01u

/* Encode refuses (-EINVAL) domain 0, sender 0 and an age above the maximum;
 * decode the same, and any other page. */
int radiant_light_beacon_encode(const struct radiant_light_group *g, uint16_t sender,
				uint8_t *body);
int radiant_light_beacon_decode(const uint8_t *body, struct radiant_light_group *g,
				uint16_t *sender);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_LIGHT_BEACON_H_ */
