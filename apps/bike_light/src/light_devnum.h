/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_devnum.h - a light's ANT+ device number from its chip's id, so that
 * one build serves a whole batch. The same chip always gets the same number:
 * nothing is stored.
 *
 * The id's 16-bit words XORed, as apps/equipment does. Never 0, which is a
 * receiver's "any light", and never a number that nRF receivers lose frames
 * of (radiant_channel_id_alt_run(), about 15 % of them for a light).
 *
 * 65536 ids fall on 55442 numbers: two lights share one with a chance of 1 in
 * 49000, some two of 50 lights with 2.5 %, of 100 with 10 %, if the ids are
 * random.
 *
 * DO NOT CHANGE what comes out: every light in use would be a new one to the
 * bike computer it is paired with.
 */
#ifndef LIGHT_DEVNUM_H_
#define LIGHT_DEVNUM_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_frame.h>
#include <radiant/radiant_profile_light.h>

/* Odd, so the steps reach every number, and it changes both bytes: the numbers
 * to avoid lie in blocks of 256, and steps of 1 would put a whole block of
 * lights on the number after it. */
#define LIGHT_DEVNUM_STEP 0x9E37u

static inline bool light_devnum_good(uint16_t v)
{
	return v != 0u &&
	       radiant_channel_id_alt_run(radiant_net_addr_ant_plus, v,
					  RADIANT_PROFILE_LIGHT_DEVICE_TYPE) <
		       RADIANT_ADDR_ALT_RUN_AVOID &&
	       radiant_channel_id_alt_run(radiant_net_addr_ant_plus, v,
					  RADIANT_PROFILE_LIGHT_SHARED_DEVICE_TYPE) <
		       RADIANT_ADDR_ALT_RUN_AVOID;
}

/* `len`: the id's bytes, as hwinfo_get_device_id() returns it. Without an id
 * (0 or an error) every light gets the same number. */
static inline uint16_t light_devnum(const uint8_t *id, int len)
{
	uint16_t v = 0u;

	for (int i = 0; i + 1 < len; i += 2) {
		v ^= (uint16_t)(id[i] | ((uint16_t)id[i + 1] << 8));
	}
	while (!light_devnum_good(v)) {
		v = (uint16_t)(v + LIGHT_DEVNUM_STEP);
	}
	return v;
}

#endif /* LIGHT_DEVNUM_H_ */
