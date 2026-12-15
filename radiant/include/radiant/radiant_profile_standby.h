/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_standby.h - when an actuator beacons fast and when slowly.
 *
 * Provenance: docs/radiant-shifting.md sections 5.3 and 8, this project's own
 * specification. No ANT+ document was read for it.
 *
 * An actuator is the channel master, and a remote that is closed between
 * presses answers the first beacon it hears, so the beacon rate is the press
 * latency. The actuator sends every slot for a time after the last input it
 * accepted, then one slot in `every`. The next accepted input brings every
 * slot back. Nothing but an accepted input counts: a frame that fails its tag,
 * or a replay, must not keep the radio busy.
 *
 * Pure policy, no radio and no clock: the caller passes a millisecond uptime
 * (it may wrap) and hands the divisors to radiant_ant_master_slot_every_set().
 */
#ifndef RADIANT_PROFILE_STANDBY_H_
#define RADIANT_PROFILE_STANDBY_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The recommended defaults: 120 Hz for 30 minutes after the last input, then
 * 4 Hz. An observer (a head unit, a group member) tracks at OBSERVER_PERIOD,
 * which is every thirtieth slot (docs/radiant-shifting.md section 5.1). */
#define RADIANT_PROFILE_STANDBY_FAST_PERIOD     273u
#define RADIANT_PROFILE_STANDBY_EVERY           30u
#define RADIANT_PROFILE_STANDBY_OBSERVER_PERIOD 8190u
#define RADIANT_PROFILE_STANDBY_AWAKE_S         1800u

/* Declaration 17 (docs/radiant-shifting.md section 5.3). */
#define RADIANT_PROFILE_STANDBY_AWAKE_UNIT_S    10u
#define RADIANT_PROFILE_STANDBY_AWAKE_SAT       0xFCu
#define RADIANT_PROFILE_STANDBY_BEACON_UNIT_MS  5u
#define RADIANT_PROFILE_STANDBY_BEACON_MAX_MS   500u

/* A remote keeps a press alive for this many standby beacons. */
#define RADIANT_PROFILE_STANDBY_PRESS_BEACONS   4u
#define RADIANT_PROFILE_STANDBY_PRESS_MIN_MS    1000u

struct radiant_profile_standby {
	uint32_t awake_ms; /* 0 = never goes to standby */
	uint32_t t_last;
	uint8_t every;
	bool standby;
};

/* Starts awake: a component that has just been powered is being fitted or
 * paired. awake_s 0, or every 0 or 1, never goes to standby. */
void radiant_profile_standby_init(struct radiant_profile_standby *s, uint32_t awake_s,
				  uint8_t every, uint32_t now_ms);

/* An accepted input or command. Returns the slot divisor to set now (1), or 0
 * for no change. */
uint8_t radiant_profile_standby_on_input(struct radiant_profile_standby *s,
					 uint32_t now_ms);

/* Returns the slot divisor to set now (the standby one), or 0 for no change. */
uint8_t radiant_profile_standby_poll(struct radiant_profile_standby *s, uint32_t now_ms);

/* The divisor the policy wants now. When inputs and the poll run in different
 * threads, their radio calls can land in the other order from their policy
 * calls and leave the radio in standby while the policy says awake. So after
 * each radio call compare this with what was set, and set again if it moved. */
uint8_t radiant_profile_standby_divisor(const struct radiant_profile_standby *s);

/* Milliseconds until the next poll is worth making; UINT32_MAX for never. */
uint32_t radiant_profile_standby_due_ms(const struct radiant_profile_standby *s,
					uint32_t now_ms);

/* Declaration 17 byte 3: time awake, 10 s, rounded up, saturating. */
uint8_t radiant_profile_standby_awake_byte(uint32_t awake_s);

/* Declaration 17 byte 6: time between standby beacons, 5 ms, rounded up.
 * 0 for a component that sends none, and for one slower than the specification
 * allows, which a remote cannot count on either. */
uint8_t radiant_profile_standby_beacon_byte(uint32_t interval_ms);

/* The remote's side: how long a press is kept alive (its maximum age) for a
 * component that declared `beacon_byte`. 0, a reserved value or a sentinel
 * gives the default. */
uint32_t radiant_profile_standby_press_ms(uint8_t beacon_byte);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_STANDBY_H_ */
