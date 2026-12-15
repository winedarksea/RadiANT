/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_standby.c - see radiant/include/radiant/radiant_profile_standby.h.
 *
 * Provenance: docs/radiant-shifting.md sections 5.3 and 8.
 */
#include <radiant/radiant_profile_standby.h>

void radiant_profile_standby_init(struct radiant_profile_standby *s, uint32_t awake_s,
				  uint8_t every, uint32_t now_ms)
{
	s->awake_ms = (awake_s > UINT32_MAX / 1000u) ? UINT32_MAX : awake_s * 1000u;
	s->t_last = now_ms;
	s->every = every;
	s->standby = false;
}

uint8_t radiant_profile_standby_on_input(struct radiant_profile_standby *s,
					 uint32_t now_ms)
{
	s->t_last = now_ms;
	if (!s->standby) {
		return 0u;
	}
	s->standby = false;
	return 1u;
}

uint8_t radiant_profile_standby_divisor(const struct radiant_profile_standby *s)
{
	return s->standby ? s->every : 1u;
}

uint32_t radiant_profile_standby_due_ms(const struct radiant_profile_standby *s,
					uint32_t now_ms)
{
	uint32_t idle = now_ms - s->t_last;

	if (s->standby || s->awake_ms == 0u || s->every <= 1u) {
		return UINT32_MAX;
	}
	return (idle >= s->awake_ms) ? 0u : s->awake_ms - idle;
}

uint8_t radiant_profile_standby_poll(struct radiant_profile_standby *s, uint32_t now_ms)
{
	if (radiant_profile_standby_due_ms(s, now_ms) != 0u) {
		return 0u;
	}
	s->standby = true;
	return s->every;
}

uint8_t radiant_profile_standby_awake_byte(uint32_t awake_s)
{
	uint32_t v = awake_s / RADIANT_PROFILE_STANDBY_AWAKE_UNIT_S +
		     ((awake_s % RADIANT_PROFILE_STANDBY_AWAKE_UNIT_S) != 0u ? 1u : 0u);

	return (uint8_t)((v > RADIANT_PROFILE_STANDBY_AWAKE_SAT) ?
				 RADIANT_PROFILE_STANDBY_AWAKE_SAT : v);
}

uint8_t radiant_profile_standby_beacon_byte(uint32_t interval_ms)
{
	if (interval_ms > RADIANT_PROFILE_STANDBY_BEACON_MAX_MS) {
		return 0u;
	}
	return (uint8_t)((interval_ms + RADIANT_PROFILE_STANDBY_BEACON_UNIT_MS - 1u) /
			 RADIANT_PROFILE_STANDBY_BEACON_UNIT_MS);
}

uint32_t radiant_profile_standby_press_ms(uint8_t beacon_byte)
{
	uint32_t ms = (uint32_t)beacon_byte * RADIANT_PROFILE_STANDBY_BEACON_UNIT_MS;

	if (ms > RADIANT_PROFILE_STANDBY_BEACON_MAX_MS) {
		return RADIANT_PROFILE_STANDBY_PRESS_MIN_MS;
	}
	ms *= RADIANT_PROFILE_STANDBY_PRESS_BEACONS;
	return (ms < RADIANT_PROFILE_STANDBY_PRESS_MIN_MS) ?
		       RADIANT_PROFILE_STANDBY_PRESS_MIN_MS : ms;
}
