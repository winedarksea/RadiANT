/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The group sync beacon's codec: see radiant_light_beacon.h.
 */

#include <errno.h>
#include <stddef.h>

#include <radiant/radiant_light_beacon.h>

int radiant_light_beacon_encode(const struct radiant_light_group *g, uint16_t sender,
				uint8_t *body)
{
	if (g == NULL || body == NULL || g->domain == 0u || sender == 0u ||
	    g->age > RADIANT_LIGHT_SYNC_AGE_MAX) {
		return -EINVAL;
	}
	body[0] = RADIANT_LIGHT_BEACON_PAGE;
	body[1] = (uint8_t)(g->pos & 0xFFu);
	body[2] = (uint8_t)(g->pos >> 8);
	body[3] = (uint8_t)(g->domain & 0xFFu);
	body[4] = (uint8_t)(g->domain >> 8);
	body[5] = (uint8_t)(sender & 0xFFu);
	body[6] = (uint8_t)(sender >> 8);
	body[7] = (uint8_t)(g->age | (g->relay ? RADIANT_LIGHT_GROUP_RELAY : 0u));
	return 0;
}

int radiant_light_beacon_decode(const uint8_t *body, struct radiant_light_group *g,
				uint16_t *sender)
{
	uint16_t domain;
	uint16_t from;
	uint8_t age;

	if (body == NULL || g == NULL || sender == NULL || body[0] != RADIANT_LIGHT_BEACON_PAGE) {
		return -EINVAL;
	}
	domain = (uint16_t)(body[3] | ((uint16_t)body[4] << 8));
	from = (uint16_t)(body[5] | ((uint16_t)body[6] << 8));
	age = (uint8_t)(body[7] & (uint8_t)~RADIANT_LIGHT_GROUP_RELAY);
	if (domain == 0u || from == 0u || age > RADIANT_LIGHT_SYNC_AGE_MAX) {
		return -EINVAL;
	}
	g->pos = (uint16_t)(body[1] | ((uint16_t)body[2] << 8));
	g->domain = domain;
	g->age = age;
	g->relay = (body[7] & RADIANT_LIGHT_GROUP_RELAY) != 0u;
	*sender = from;
	return 0;
}
