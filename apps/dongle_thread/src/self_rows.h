/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The self channels' discovery rows and the order the pairing window takes
 * them in, plus the one test the window's "nothing can pair" log line rests
 * on. Pure: no kernel, no radio, no radiant_ant_* call, so
 * tests/self_rows/ runs it on native_sim with the Kconfig symbols defined on
 * the command line. Included by src/self_channels.c only (the table is
 * static, one copy per includer).
 */

#ifndef SELF_ROWS_H_
#define SELF_ROWS_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_self_policy.h>

/*
 * ANT's high-priority search timeout is expressed in 2.5 s ticks, and its
 * default is 10 ticks = 25 s (radiant/include/radiant/radiant_channel.h's
 * RADIANT_CHANNEL_SEARCH_TIMEOUT_DEFAULT, and the same figure radiant_ant.h
 * documents for the radiant_ant_* contract). 255 is ANT's own "never" on sdk-ant and
 * radiant alike (radiant_channel.c treats either byte at 255 as infinite),
 * and it is what Zwift sets on every paired channel.
 */
#define SELF_SEARCH_TICKS_25_S    10u
#define SELF_SEARCH_TICKS_45_S    18u
#define SELF_SEARCH_TICKS_FOREVER 255u

/*
 * One row per {device type, channel period} pair a DISCOVERING channel can
 * acquire. A pinned channel takes neither from here: it searches for exactly
 * the bound device, at the period read off the channel when it bound.
 *
 * A PERIOD IS NOT A CHOICE AND MUST NOT BE ROUNDED. It is the profile's own
 * number, in counts of 1/32768 s, and a slave told anything else does not
 * merely acquire more slowly - it never acquires at all. Each row's period is
 * transcribed from the named constant in the comment beside it, which is the
 * primary-source-derived definition in radiant/src/profiles/. Those headers
 * were not on its include path when the table was written (they are now, via
 * the module), so the numbers are written out, each naming the
 * constant it must agree with, and the agreement is a review obligation rather
 * than a compiler-enforced one.
 *
 * `name` exists so the search log line can be read by a human: "searching for
 * bicycle power" then "searching for fitness equipment" is the only thing that
 * separates "no sensors in range" from "searching for the wrong thing".
 *
 * THE ORDER IS THE ORDER A PAIRING WINDOW SEARCHES IN (self_row_take()), and
 * each window starts again at row 0 (self_row_window_opened()). The
 * Equipment Component rows come FIRST (owner ruling 2026-12-20): a component
 * is paired by pressing its button and the dongle's together, so it should be
 * found while both windows are still open, and a sensor is still there for
 * the rows after them. Only discovery reads the order: outside a window an
 * unpaired channel does not search, and a pinned channel uses its binding.
 */
struct self_profile {
	uint8_t     device_type;
	uint16_t    period_counts;
	uint8_t     search_ticks;
	const char *name;
};

static const struct self_profile self_profiles[] = {
#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
	/* RadiANT Equipment Components (docs/radiant-actuator.md 13.1, the
	 * observer periods; act_link_period_for()): the fan at 8192, brake,
	 * aero, tire and strength at 4096, the dropper, the suspension
	 * element and the gear changer on the standby grid, opened at 8190 (every 30th 273-count
	 * slot). RF 57 and the public network, as every row here. */
	{ 0x62u, 8192u, SELF_SEARCH_TICKS_25_S, "fan" },
	{ 0x63u, 4096u, SELF_SEARCH_TICKS_25_S, "brake" },
	{ 0x64u, 4096u, SELF_SEARCH_TICKS_25_S, "aero element" },
	{ 0x65u, 4096u, SELF_SEARCH_TICKS_25_S, "tire" },
	{ 0x66u, 4096u, SELF_SEARCH_TICKS_25_S, "strength" },
	{ 0x73u, 8190u, SELF_SEARCH_TICKS_25_S, "dropper" },
	{ 0x74u, 8190u, SELF_SEARCH_TICKS_25_S, "suspension" },
	{ 0x67u, 8190u, SELF_SEARCH_TICKS_25_S, "gear changer" },
#endif

	/* RADIANT_PROFILE_HR_PERIOD, radiant/include/radiant/radiant_profile_hr.h: 8070 counts is
	 * ~4.06 Hz, the ANT+ heart rate profile's standard rate. (The profile
	 * also defines 16140 and 32280 half/quarter rates; no strap on this
	 * bench transmits at either, and every extra row costs the whole table
	 * a search timeout per sweep, so they are deliberately absent.)
	 *
	 * With CONFIG_ANT_DONGLE_PROFILES_EXTRA off this is the only sensor
	 * row, because rx_tap.c then has only the heart-rate adapter: acquiring
	 * anything else would spend a channel and a binding on a device whose
	 * broadcasts are dropped. */
	{ 0x78u, 8070u, SELF_SEARCH_TICKS_25_S, "heart rate" },

#ifdef CONFIG_ANT_DONGLE_PROFILES_EXTRA
	/* RADIANT_PROFILE_POWER_PERIOD, radiant/include/radiant/radiant_profile_power.h: 8182
	 * counts, ~4.005 Hz. Note it is NOT 8192 - the Bicycle Power profile is
	 * one of the few that is not exactly 4 Hz, and a reader "tidying" this
	 * to match its neighbours would silently delete power-meter support. */
	{ 0x0Bu, 8182u, SELF_SEARCH_TICKS_25_S, "bicycle power" },

	/* RADIANT_PROFILE_FEC_PERIOD, radiant/include/radiant/radiant_profile_fec.h: 8192 counts,
	 * exactly 4 Hz, the one rate the Fitness Equipment profile defines.
	 * This is the indoor-trainer path - the device type Zwift's own trainer
	 * control speaks - and therefore the one that feeds "bike in use". */
	{ 0x11u, 8192u, SELF_SEARCH_TICKS_25_S, "fitness equipment" },

	/*
	 * Environment, device type 0x19. TWO ROWS, NOT ONE, AND THAT IS THE
	 * WHOLE POINT.
	 *
	 * RADIANT_PROFILE_ENV_PERIOD_4_HZ (8192) and RADIANT_PROFILE_ENV_PERIOD_0P5_HZ (65535),
	 * radiant/include/radiant/radiant_profile_env.h. The profile's section 5.1 permits
	 * BOTH, and page 0's transmission-info field is where a sensor declares
	 * which one it defaults to. The Garmin tempe - the ANT+ thermometer
	 * anyone actually owns - is the 0.5 Hz one.
	 *
	 * Reading page 0 to learn the rate and then retuning is the obvious
	 * design and it does not work: page 0 arrives on the channel, and there
	 * is no channel until the period already matches. A slave fixed at 8192
	 * never hears a tempe say it is a tempe. The only way to acquire an
	 * unknown-rate Environment sensor is to try both rates, which is
	 * exactly what a rotation over a table already does - so the 0.5 Hz
	 * variant is a row, and costs one more step of the sweep rather than
	 * any new mechanism.
	 *
	 * Both 0x19 rows get 45 s of search (RADIANT_PROFILE_ENV_SEARCH_TIMEOUT_S), not
	 * the ANT default 25 s; section 5.1 recommends that figure because at
	 * one transmission every two seconds a 25 s window is a thin sample of
	 * a slow master, and states it for the profile rather than one rate.
	 */
	{ 0x19u, 8192u,  SELF_SEARCH_TICKS_45_S, "environment (4 Hz)" },
	{ 0x19u, 65535u, SELF_SEARCH_TICKS_45_S, "environment (0.5 Hz)" },

	/* RADIANT_PROFILE_RD_PERIOD, radiant/include/radiant/radiant_profile_rd.h:
	 * 4096 counts, 8 Hz - a STANDALONE running dynamics pod (RF 57). An
	 * HR-RD strap's RD channel is not found here: it is at 8070 on one of
	 * four other frequencies, and src/rd_link.c follows it from the
	 * heart-rate binding. Receive only: the bridge never sends a pod page
	 * 0x20 (it is not a display that needs to lead). */
	{ 0x1Eu, 4096u, SELF_SEARCH_TICKS_25_S, "running dynamics" },
#endif
#ifdef CONFIG_ANT_DONGLE_RADAR
	/* RADIANT_PROFILE_RADAR_PERIOD: 4084 counts, ~8.02 Hz (measured 4084.0 on
	 * three Garmin units). A combined radar + tail light also opens 0x23
	 * on the same device number; only 0x28 is discovered here. */
	{ 0x28u, 4084u, SELF_SEARCH_TICKS_25_S, "bike radar" },
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHTS
	/* RADIANT_PROFILE_LIGHT_PERIOD: 4084 counts, the same as the radar's (a
	 * combined unit runs both on one device number and ttype 0x05; the two
	 * bind as separate sources - bindings key on the device type). */
	{ 0x23u, 4084u, SELF_SEARCH_TICKS_25_S, "bike light" },
#endif
};

#define SELF_PROFILE_N (sizeof(self_profiles) / sizeof(self_profiles[0]))

/*
 * The row the next channel to search takes: ONE cursor for all the channels,
 * not a row each channel steps by one. Stepping by one kept N searching
 * channels on N adjacent rows, and each step moved that run of rows along by
 * one: after the first search timeout every channel searched the row its
 * neighbour had just searched, so the table advanced one row per timeout
 * whatever N was, and a 60 s window never reached the rows past the first
 * N + 2. Taking rows in turn moves it N rows per timeout, every channel on a
 * row no other one searches (while the table has rows to spare).
 */
struct self_row_cursor {
	uint8_t next;
};

static inline uint8_t self_row_take(struct self_row_cursor *c)
{
	uint8_t row = (c->next < SELF_PROFILE_N) ? c->next : 0u;

	c->next = (uint8_t)((row + 1u) % SELF_PROFILE_N);
	return row;
}

/*
 * A window opened (a press, the long press's restart, the boot or bench
 * opening): the next row taken is row 0, the first Equipment Component row.
 * Carrying on from where the last window stopped would start a press
 * somewhere in the sensor rows, and a component pressed with it would wait
 * most of the window. The caller also forgets the row of every channel that
 * is not searching, so it takes a fresh one from here.
 */
static inline void self_row_window_opened(struct self_row_cursor *c)
{
	c->next = 0u;
}

/*
 * True only when every self channel is ours and holds a paired sensor - the
 * case where a window's press can free nothing (radiant_self_pick_evict()
 * found no absent one to evict) and nothing new can pair. A channel not
 * owned is presented to the pick as bound and tracking, so `bound` alone said
 * "every channel is tracking a paired sensor" at boot, before the first poll
 * had assigned any channel, and for a channel the host had taken.
 */
static inline bool self_window_all_paired(const struct radiant_self_evict_in *chans,
					  uint8_t n)
{
	for (uint8_t i = 0u; i < n; i++) {
		if (!chans[i].owned || !chans[i].bound) {
			return false;
		}
	}
	return n > 0u;
}

#endif /* SELF_ROWS_H_ */
