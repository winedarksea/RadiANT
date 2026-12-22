/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The self channels' discovery rows and the order the pairing window takes
 * them in, the single-profile window's filter and the text that names a
 * profile, plus the one test the window's "nothing can pair" log line rests
 * on. Pure: no kernel, no radio, no radiant_ant_* call, so tests/self_rows/
 * runs it on native_sim with the Kconfig symbols defined on the command line.
 * Included by src/self_channels.c and src/mqtt_sink.c (the table is static,
 * one copy per includer; mqtt_sink.c reads only the keys).
 */

#ifndef SELF_ROWS_H_
#define SELF_ROWS_H_

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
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
 * `key` is how a single-profile window names the profile (the MQTT
 * pairing/set command, self_row_lookup()): one word per DEVICE TYPE, so the
 * two Environment rows share "environment" and a window for it searches both
 * rates. The component keys are the kinds' names in act_kind_*.c.
 */
struct self_profile {
	uint8_t     device_type;
	uint16_t    period_counts;
	uint8_t     search_ticks;
	const char *name;
	const char *key;
};

/*
 * THE ROWS, IN GROUPS BY WHAT THEY ARE FOR. Each group is empty in a build
 * without its Kconfig symbols, and the table below is the groups in the
 * order this build's ROLE puts them (SELF_ROWS_BY_ROLE).
 */

/* RADIANT_PROFILE_HR_PERIOD, radiant/include/radiant/radiant_profile_hr.h: 8070
 * counts is ~4.06 Hz, the ANT+ heart rate profile's standard rate. (The
 * profile also defines 16140 and 32280 half/quarter rates; no strap on this
 * bench transmits at either, and every extra row costs the whole table a
 * search timeout per sweep, so they are deliberately absent.)
 *
 * With CONFIG_ANT_DONGLE_PROFILES_EXTRA off this is the only sensor row,
 * because rx_tap.c then has only the heart-rate adapter: acquiring anything
 * else would spend a channel and a binding on a device whose broadcasts are
 * dropped. */
#define SELF_ROWS_HEART_RATE \
	{ 0x78u, 8070u, SELF_SEARCH_TICKS_25_S, "heart rate", "heart_rate" },

#ifdef CONFIG_ANT_DONGLE_PROFILES_EXTRA
/*
 * RADIANT_PROFILE_POWER_PERIOD, radiant/include/radiant/radiant_profile_power.h:
 * 8182 counts, ~4.005 Hz. Note it is NOT 8192 - the Bicycle Power profile is
 * one of the few that is not exactly 4 Hz, and a reader "tidying" this to
 * match its neighbours would silently delete power-meter support.
 *
 * RADIANT_PROFILE_FEC_PERIOD, radiant/include/radiant/radiant_profile_fec.h:
 * 8192 counts, exactly 4 Hz, the one rate the Fitness Equipment profile
 * defines. This is the indoor-trainer path - the device type Zwift's own
 * trainer control speaks - and therefore the one that feeds "bike in use".
 *
 * Environment, device type 0x19. TWO ROWS, NOT ONE, AND THAT IS THE WHOLE
 * POINT. RADIANT_PROFILE_ENV_PERIOD_4_HZ (8192) and
 * RADIANT_PROFILE_ENV_PERIOD_0P5_HZ (65535),
 * radiant/include/radiant/radiant_profile_env.h. The profile's section 5.1
 * permits BOTH, and page 0's transmission-info field is where a sensor
 * declares which one it defaults to. The Garmin tempe - the ANT+ thermometer
 * anyone actually owns - is the 0.5 Hz one. Reading page 0 to learn the rate
 * and then retuning is the obvious design and it does not work: page 0
 * arrives on the channel, and there is no channel until the period already
 * matches. A slave fixed at 8192 never hears a tempe say it is a tempe. The
 * only way to acquire an unknown-rate Environment sensor is to try both
 * rates, which is exactly what a rotation over a table already does - so the
 * 0.5 Hz variant is a row, and costs one more step of the sweep rather than
 * any new mechanism. Both 0x19 rows get 45 s of search
 * (RADIANT_PROFILE_ENV_SEARCH_TIMEOUT_S), not the ANT default 25 s; section
 * 5.1 recommends that figure because at one transmission every two seconds a
 * 25 s window is a thin sample of a slow master, and states it for the
 * profile rather than one rate.
 *
 * RADIANT_PROFILE_RD_PERIOD, radiant/include/radiant/radiant_profile_rd.h:
 * 4096 counts, 8 Hz - a STANDALONE running dynamics pod (RF 57). An HR-RD
 * strap's RD channel is not found here: it is at 8070 on one of four other
 * frequencies, and src/rd_link.c follows it from the heart-rate binding.
 * Receive only: the bridge never sends a pod page 0x20 (it is not a display
 * that needs to lead).
 */
#define SELF_ROWS_EXTRA \
	{ 0x0Bu, 8182u,  SELF_SEARCH_TICKS_25_S, "bicycle power", "power" }, \
	{ 0x11u, 8192u,  SELF_SEARCH_TICKS_25_S, "fitness equipment", "fitness_equipment" }, \
	{ 0x19u, 8192u,  SELF_SEARCH_TICKS_45_S, "environment (4 Hz)", "environment" }, \
	{ 0x19u, 65535u, SELF_SEARCH_TICKS_45_S, "environment (0.5 Hz)", "environment" }, \
	{ 0x1Eu, 4096u,  SELF_SEARCH_TICKS_25_S, "running dynamics", "running_dynamics" },
#else
#define SELF_ROWS_EXTRA
#endif

#ifdef CONFIG_ANT_DONGLE_RADAR
/* RADIANT_PROFILE_RADAR_PERIOD: 4084 counts, ~8.02 Hz (measured 4084.0 on
 * three Garmin units). A combined radar + tail light also opens 0x23 on the
 * same device number; only 0x28 is discovered here. */
#define SELF_ROWS_RADAR \
	{ 0x28u, 4084u, SELF_SEARCH_TICKS_25_S, "bike radar", "radar" },
#else
#define SELF_ROWS_RADAR
#endif

#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHTS
/* RADIANT_PROFILE_LIGHT_PERIOD: 4084 counts, the same as the radar's (a
 * combined unit runs both on one device number and ttype 0x05; the two bind
 * as separate sources - bindings key on the device type). */
#define SELF_ROWS_BIKE_LIGHT \
	{ 0x23u, 4084u, SELF_SEARCH_TICKS_25_S, "bike light", "bike_light" },
#else
#define SELF_ROWS_BIKE_LIGHT
#endif

#ifdef CONFIG_ANT_DONGLE_BIKE_SPEED
/* RADIANT_PROFILE_BSC_PERIOD_SPEED, radiant/include/radiant/
 * radiant_profile_bsc.h: 8118 counts. The combined (0x79, 8086) and the
 * cadence (0x7A, 8102) sensor are other device types 16 counts apart, and a
 * speed row finds neither. */
#define SELF_ROWS_BIKE_SPEED \
	{ 0x7Bu, 8118u, SELF_SEARCH_TICKS_25_S, "bike speed", "bike_speed" },
#else
#define SELF_ROWS_BIKE_SPEED
#endif

#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
/* RadiANT Equipment Components (docs/radiant-actuator.md 13.1, the observer
 * periods; act_link_period_for()): the fan at 8192, brake, aero, tire and
 * strength at 4096, the dropper, the suspension element and the gear changer
 * on the standby grid, opened at 8190 (every 30th 273-count slot). RF 57 and
 * the public network, as every row here. */
#define SELF_ROWS_ECOMP \
	{ 0x62u, 8192u, SELF_SEARCH_TICKS_25_S, "fan", "fan" }, \
	{ 0x63u, 4096u, SELF_SEARCH_TICKS_25_S, "brake", "brake" }, \
	{ 0x64u, 4096u, SELF_SEARCH_TICKS_25_S, "aero element", "aero" }, \
	{ 0x65u, 4096u, SELF_SEARCH_TICKS_25_S, "tire", "tire" }, \
	{ 0x66u, 4096u, SELF_SEARCH_TICKS_25_S, "strength", "strength" }, \
	{ 0x73u, 8190u, SELF_SEARCH_TICKS_25_S, "dropper", "dropper" }, \
	{ 0x74u, 8190u, SELF_SEARCH_TICKS_25_S, "suspension", "suspension" }, \
	{ 0x67u, 8190u, SELF_SEARCH_TICKS_25_S, "gear changer", "gear_changer" },
#else
#define SELF_ROWS_ECOMP
#endif

/* What the bridge receives from: the sensors it collects. */
#define SELF_ROWS_SENSORS \
	SELF_ROWS_HEART_RATE SELF_ROWS_EXTRA SELF_ROWS_RADAR SELF_ROWS_BIKE_LIGHT \
	SELF_ROWS_BIKE_SPEED

/* What it controls: the Equipment Components it binds as their controller. */
#define SELF_ROWS_EQUIPMENT SELF_ROWS_ECOMP

/*
 * THE ORDER FOLLOWS THE ROLE OF THE DEVICE THAT IS SEARCHING (owner rulings
 * 2026-12-21; they replace 2026-12-20's "components first"). A device
 * searches first for what its job is, and does not search at all for what it
 * has no use for: a gear changer's remote window looks for its controller, a
 * shifting group's search for its members, and neither looks for a sensor
 * (apps/equipment/src/eq_ble_remote.c); a heart rate sensor searches for no
 * controller. This bridge is a HUB WHOSE JOB IS COLLECTING SENSORS, so its
 * window searches the sensor rows first, in their own order, then the
 * Equipment Components it controls (with CONFIG_ANT_DONGLE_ECOMP_CONTROL).
 *
 * The groups carry the role, not a list of device types: a group is empty in
 * a build that has no use for it, so a build with no sensor rows would search
 * equipment alone, and one without the controller searches sensors alone,
 * each with no rule written for it. Only discovery reads the order: outside a
 * window an unpaired channel does not search, and a pinned channel uses its
 * binding.
 */
#define SELF_ROWS_BY_ROLE SELF_ROWS_SENSORS SELF_ROWS_EQUIPMENT

/* THE ORDER IS THE ORDER A PAIRING WINDOW SEARCHES IN (self_row_take()). A
 * window starts at row 0, or carries on where the last one stopped when it
 * opens within SELF_ROW_CARRY_MS of it (self_row_window_opened()). */
static const struct self_profile self_profiles[] = { SELF_ROWS_BY_ROLE };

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
 *
 * `only` is a single-profile window's device type (self_row_window_opened_only()),
 * 0 for a window that searches every row. 0 is ANT's wildcard device type and
 * never a row's, so it cannot name one. A single-profile window takes its
 * rows from `only_next`, so it never moves `next`: the every-row rotation a
 * later window may carry on from (owner ruling 62, 2026-12-21).
 *
 * `all_open` is true while a window over every row is open; `stopped_ms` is
 * the k_uptime_get_32() at which the last one stopped (closed, or gave way to
 * a single-profile window), valid while `stopped_valid`. A zeroed cursor is a
 * boot: no window has stopped, so the first one starts at row 0.
 */
struct self_row_cursor {
	uint8_t next;
	uint8_t only;
	uint8_t only_next;
	bool all_open;
	bool stopped_valid;
	uint32_t stopped_ms;
};

/*
 * OWNER RULING 62 (2026-12-21): a window over every row opened within this
 * long of the last one stopping carries on from the row where that one
 * stopped; one opened later starts again at row 0, the first sensor row
 * (rulings 58/59). A press because the sensor was not found in time goes on
 * to the rows the last window did not reach, instead of searching heart rate
 * and power again; a press much later, for a new sensor, searches in the
 * role's order. Inclusive: exactly 60 s still carries on.
 */
#define SELF_ROW_CARRY_MS 60000u

/* Whether a window with cursor `c` searches row `row`. */
static inline bool self_row_allowed(const struct self_row_cursor *c, uint8_t row)
{
	if (row >= SELF_PROFILE_N) {
		return false;
	}
	return c->only == 0u || self_profiles[row].device_type == c->only;
}

/* Whether this build has a row of `device_type` (never true for 0). */
static inline bool self_row_has_type(uint8_t device_type)
{
	for (size_t k = 0u; k < SELF_PROFILE_N; k++) {
		if (device_type != 0u && self_profiles[k].device_type == device_type) {
			return true;
		}
	}
	return false;
}

static inline uint8_t self_row_take(struct self_row_cursor *c)
{
	uint8_t start;

	/* A single-profile window: the next row of its type, in table order
	 * from its own cursor, so its rows (both Environment rates) still
	 * take turns and the every-row cursor stays where it is. A type with
	 * no row cannot be set through self_row_window_opened_only(); were it
	 * set, every row is searched rather than none. */
	if (c->only != 0u) {
		start = (c->only_next < SELF_PROFILE_N) ? c->only_next : 0u;
		for (size_t k = 0u; k < SELF_PROFILE_N; k++) {
			uint8_t row = (uint8_t)((start + k) % SELF_PROFILE_N);

			if (self_profiles[row].device_type == c->only) {
				c->only_next = (uint8_t)((row + 1u) % SELF_PROFILE_N);
				return row;
			}
		}
	}
	start = (c->next < SELF_PROFILE_N) ? c->next : 0u;
	c->next = (uint8_t)((start + 1u) % SELF_PROFILE_N);
	return start;
}

/* Whether a window opened at `now` carries on the every-row rotation. */
static inline bool self_row_carries(const struct self_row_cursor *c, uint32_t now)
{
	if (c->all_open) {
		/* A press inside an open window (or the long press's restart):
		 * it never stopped. */
		return true;
	}
	return c->stopped_valid && (uint32_t)(now - c->stopped_ms) <= SELF_ROW_CARRY_MS;
}

/*
 * Forget a stop older than SELF_ROW_CARRY_MS. The poll calls it every pass,
 * so a 32-bit stamp cannot wrap round ~49.7 days later to look recent again.
 */
static inline void self_row_expire(struct self_row_cursor *c, uint32_t now)
{
	if (c->stopped_valid && !c->all_open &&
	    (uint32_t)(now - c->stopped_ms) > SELF_ROW_CARRY_MS) {
		c->stopped_valid = false;
	}
}

/*
 * The window over every row stopped at `now`: it closed (expiry, MQTT
 * "close", the Matter switch turned off) or a single-profile window took
 * over. A no-op when no such window is open.
 *
 * `in_flight` holds the rows the discovering channels were still searching
 * (n of them; a value past the table is ignored). They were cut short, so
 * the cursor steps back to the earliest of them, in rotation order: "carries
 * on from the row where it stopped" means the next window searches those
 * rows again rather than skipping them. A row finished before the stop is
 * not stepped back over unless it lies after an unfinished one.
 */
static inline void self_row_window_stopped(struct self_row_cursor *c, uint32_t now,
					   const uint8_t *in_flight, size_t n)
{
	uint8_t next = (c->next < SELF_PROFILE_N) ? c->next : 0u;
	size_t back = 0u;

	if (!c->all_open) {
		return;
	}
	for (size_t k = 0u; in_flight != NULL && k < n; k++) {
		size_t d;

		if (in_flight[k] >= SELF_PROFILE_N) {
			continue;
		}
		d = (next + SELF_PROFILE_N - in_flight[k]) % SELF_PROFILE_N;
		if (d > back) {
			back = d;
		}
	}
	c->next = (uint8_t)((next + SELF_PROFILE_N - back) % SELF_PROFILE_N);
	c->all_open = false;
	c->stopped_valid = true;
	c->stopped_ms = now;
}

/*
 * A window over every row opened at `now` (a press, the long press's
 * restart, the boot or bench opening, MQTT "open"). Owner ruling 62: within
 * SELF_ROW_CARRY_MS of the last such window stopping, or while one is still
 * open, the rotation carries on from the row where it stopped; otherwise the
 * next row taken is row 0, the first row of the build's role (the first
 * sensor row on this bridge). The caller also forgets the row of every
 * channel that is not searching, so it takes a fresh one from here.
 */
static inline void self_row_window_opened(struct self_row_cursor *c, uint32_t now)
{
	if (!self_row_carries(c, now)) {
		c->next = 0u;
	}
	c->only = 0u;
	c->all_open = true;
}

/*
 * A single-profile window opened at `now` (MQTT "open <profile>"): every
 * channel searches only `device_type`'s rows for the whole window, as a
 * watch's "search one sensor type" does, from that type's first row.
 * -ENOENT, and the cursor untouched, when this build has no row of that
 * type; 0 opens every row, as self_row_window_opened().
 *
 * It does not disturb the every-row rotation (ruling 62): `next` and the
 * last stop stay as they were, so a window over every row opened soon after
 * carries on as if this one had not happened. An every-row window still open
 * stops here (the caller passes its in-flight rows to
 * self_row_window_stopped() first; without that, it stops with none).
 */
static inline int self_row_window_opened_only(struct self_row_cursor *c,
					      uint8_t device_type, uint32_t now)
{
	if (device_type == 0u) {
		self_row_window_opened(c, now);
		return 0;
	}
	if (!self_row_has_type(device_type)) {
		return -ENOENT;
	}
	self_row_window_stopped(c, now, NULL, 0u);
	c->only = device_type;
	c->only_next = 0u;
	return 0;
}

/* The key of `device_type`'s first row, or NULL when the build has none. */
static inline const char *self_row_key(uint8_t device_type)
{
	for (size_t k = 0u; k < SELF_PROFILE_N; k++) {
		if (device_type != 0u && self_profiles[k].device_type == device_type) {
			return self_profiles[k].key;
		}
	}
	return NULL;
}

/*
 * The device type a profile is named by: a row's key ("heart_rate",
 * "environment", "fan"), or its device type as a number, decimal or 0x hex
 * ("120", "0x78"). 0 and *type set when this build has a row of it; -ENOENT
 * for a well-formed name with no row here (a component kind on a build
 * without the controller, an ANT+ type the bridge does not decode), and
 * -EINVAL for anything else. Exact: no case folding, no spaces.
 */
static inline int self_row_lookup(const char *s, size_t len, uint8_t *type)
{
	unsigned int v = 0u;
	size_t k = 0u;
	unsigned int base = 10u;

	if (s == NULL || len == 0u) {
		return -EINVAL;
	}
	for (size_t r = 0u; r < SELF_PROFILE_N; r++) {
		const char *key = self_profiles[r].key;
		size_t n = 0u;

		while (key[n] != '\0') {
			n++;
		}
		if (n == len) {
			size_t m = 0u;

			while (m < n && key[m] == s[m]) {
				m++;
			}
			if (m == n) {
				*type = self_profiles[r].device_type;
				return 0;
			}
		}
	}
	if ((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z')) {
		/* A word, but not a key here: unknown if it could be one
		 * (letters, digits, '_'), not a name at all otherwise. */
		for (k = 0u; k < len; k++) {
			char ch = s[k];

			if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
			      (ch >= '0' && ch <= '9') || ch == '_')) {
				return -EINVAL;
			}
		}
		return -ENOENT;
	}
	if (len > 2u && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		base = 16u;
		k = 2u;
	}
	if (k == len || len - k > 3u) {
		/* "0x" alone, or more digits than a byte needs. */
		return -EINVAL;
	}
	for (; k < len; k++) {
		char ch = s[k];
		unsigned int d;

		if (ch >= '0' && ch <= '9') {
			d = (unsigned int)(ch - '0');
		} else if (base == 16u && ch >= 'a' && ch <= 'f') {
			d = (unsigned int)(ch - 'a') + 10u;
		} else if (base == 16u && ch >= 'A' && ch <= 'F') {
			d = (unsigned int)(ch - 'A') + 10u;
		} else {
			return -EINVAL;
		}
		v = v * base + d;
	}
	if (v == 0u || v > 0xFFu) {
		return -EINVAL;
	}
	if (!self_row_has_type((uint8_t)v)) {
		return -ENOENT;
	}
	*type = (uint8_t)v;
	return 0;
}

/*
 * The MQTT pairing/set command (docs/radiant-bridge.md 9.1):
 *
 *   open             a window over every row, as a press of sw0
 *   open <profile>   a single-profile window (self_row_lookup())
 *   close            close the window, as the Matter switch turned off
 *
 * One trailing CR/LF pair is ignored (a hand-typed payload). Returns 0 with
 * *cmd and, for a single-profile open, *type set (0 for every row); -ENOENT
 * when <profile> is well formed but this build has no row of it (the
 * "unknown_profile" result), -EINVAL for anything else ("refused").
 */
enum self_pairing_cmd {
	SELF_PAIRING_OPEN,
	SELF_PAIRING_CLOSE,
};

static inline int self_pairing_cmd_parse(const char *s, size_t len,
					 enum self_pairing_cmd *cmd, uint8_t *type)
{
	if (s == NULL) {
		return -EINVAL;
	}
	while (len > 0u && (s[len - 1u] == '\n' || s[len - 1u] == '\r')) {
		len--;
	}
	if (len == 5u && s[0] == 'c' && s[1] == 'l' && s[2] == 'o' && s[3] == 's' &&
	    s[4] == 'e') {
		*cmd = SELF_PAIRING_CLOSE;
		*type = 0u;
		return 0;
	}
	if (len < 4u || s[0] != 'o' || s[1] != 'p' || s[2] != 'e' || s[3] != 'n') {
		return -EINVAL;
	}
	if (len == 4u) {
		*cmd = SELF_PAIRING_OPEN;
		*type = 0u;
		return 0;
	}
	if (s[4] != ' ') {
		return -EINVAL;
	}
	{
		uint8_t t = 0u;
		int rc = self_row_lookup(&s[5], len - 5u, &t);

		if (rc != 0) {
			return rc;
		}
		*cmd = SELF_PAIRING_OPEN;
		*type = t;
	}
	return 0;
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
