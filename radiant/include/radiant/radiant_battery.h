/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_battery.h - one runtime battery state for every radio
 * (CONFIG_RADIANT_BATTERY).
 *
 * WHY. Every profile master copies a static `cfg.battery` at init, and every
 * application set common_82_every = 0, so no node ever told a head unit its
 * battery. A sensor with a cell has ONE state of charge, and three places
 * that report it in their own vocabulary:
 *
 *   - ANT+ common page 82: coarse + fractional volts, a 3-bit descriptive
 *     status (1 New .. 5 Critical, 7 Invalid) and the operating time in 2 s
 *     or 16 s units. radiant_battery_ant82() fills the page's struct and each
 *     master that carries page 82 takes it through its _set_battery() setter
 *     (hr, power, rd, radar, tracker, controls).
 *   - The SDM status byte's 2-bit battery field, which numbers its own way
 *     (0 New, 1 Good, 2 OK, 3 Low: radiant_profile_sdm.h) and has no
 *     "critical" and no "unknown". radiant_battery_sdm(), and
 *     radiant_profile_sdm_set_battery().
 *   - BLE: Zephyr's Battery Service (CONFIG_BT_BAS), not an implementation of
 *     our own. The glue calls bt_bas_set_battery_level() and, with
 *     CONFIG_BT_BAS_BLS, the Battery Level Status power-state setters
 *     (battery present, wired external power, charge state, charge level).
 *     Zephyr itself raises the Battery Critical Status bit (CONFIG_BT_BAS_BCS)
 *     when the charge level is Critical (BAS 1.1 3.4.1.1), so the critical
 *     path is one decision here, not two. Zephyr clears that bit only on a
 *     known non-critical level, so on Critical -> Unknown the glue passes
 *     through Low first (Zephyr's BCS setter is not public API).
 *     BATTERY LEVEL HAS NO "UNKNOWN" VALUE, and Zephyr starts it at 100 %.
 *     The glue never leaves that fabricated full battery up: with no
 *     battery fitted, or no known state of charge, it sets Battery Level to
 *     0 % beside BLS charge level Unknown - once at boot (SYS_INIT, before
 *     any reading) and whenever the state becomes unknown. A client should
 *     read the two together.
 *
 * The mapping is pure (radiant_battery_map.c: no kernel, no Bluetooth host)
 * and radiant/tests/sensor runs it on native_sim: one descriptive level from
 * the state of charge, then each radio's encoding of that level.
 *
 * INPUTS (the glue, radiant_battery.c). One of, by Kconfig choice:
 *   - CONFIG_RADIANT_BATTERY_INPUT_FUEL_GAUGE: the Zephyr fuel_gauge device at
 *     the devicetree chosen node `radiant,battery` (state of charge, voltage,
 *     present, SBS status). A voltage divider with an OCV table is best
 *     expressed as Zephyr's own `zephyr,fuel-gauge-composite` over it, which
 *     makes it a fuel gauge.
 *   - CONFIG_RADIANT_BATTERY_INPUT_VOLTAGE: a Zephyr sensor at `radiant,battery`
 *     (normally `voltage-divider`) read on SENSOR_CHAN_VOLTAGE, mapped through
 *     an 11-point OCV table (radiant_battery_set_ocv_table(); a generic
 *     single-cell Li-ion curve by default).
 *   - CONFIG_RADIANT_BATTERY_INPUT_MANUAL: nothing polled;
 *     radiant_battery_set() only. The setter works with every input.
 *
 * READ ERRORS. A failed read (an I2C NACK, an ADC error, a device not ready
 * yet) keeps the last good value; only RADIANT_BATTERY_READ_FAIL_LIMIT polls
 * in a row that fail turn the failed fields unknown. A device not ready at
 * boot is polled at the normal period until it is.
 *
 * THREADING. radiant_battery_set()/_get()/_get_ant82()/_get_sdm() may be
 * called from any thread. The listener and every BAS call run on the system
 * workqueue. The masters' _set_battery() setters are NOT thread-safe (the
 * profile code is kernel-free and holds no lock): call one only from the
 * context that drives that master's next()/page build - its own thread or
 * timer - e.g. by reading radiant_battery_get_ant82() there each time, or
 * by having the listener post to that thread. Calling a setter from the
 * listener is correct only when the master itself runs on the system
 * workqueue.
 */
#ifndef RADIANT_BATTERY_H_
#define RADIANT_BATTERY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── The state ───────────────────────────────────────────────────────────── */

#define RADIANT_BATTERY_SOC_UNKNOWN 0xFFu /* soc_pct not known */
#define RADIANT_BATTERY_MV_UNKNOWN  0u    /* mv not known */

/* What the cell is doing (BAS Battery Level Status "Battery Charge State"). */
enum radiant_battery_charge {
	RADIANT_BATTERY_CHARGE_UNKNOWN = 0,
	RADIANT_BATTERY_CHARGE_CHARGING = 1,
	RADIANT_BATTERY_CHARGE_DISCHARGING = 2, /* discharging, active */
	RADIANT_BATTERY_CHARGE_IDLE = 3,        /* discharging, inactive */
};

/* Wired external power (BLS "Wired External Power Source Connected"). */
enum radiant_battery_wired {
	RADIANT_BATTERY_WIRED_NO = 0,
	RADIANT_BATTERY_WIRED_YES = 1,
	RADIANT_BATTERY_WIRED_UNKNOWN = 2,
};

struct radiant_battery_state {
	uint8_t  soc_pct;          /* 0..100, or RADIANT_BATTERY_SOC_UNKNOWN */
	uint16_t mv;               /* terminal voltage, or RADIANT_BATTERY_MV_UNKNOWN */
	bool     present;          /* a battery is fitted (false: mains only) */
	uint8_t  charge;           /* enum radiant_battery_charge */
	uint8_t  wired;            /* enum radiant_battery_wired */
	uint32_t operating_time_s; /* since the battery went in (page 82), or
				    * RADIANT_BATTERY_OPTIME_UNKNOWN */
};

#define RADIANT_BATTERY_OPTIME_UNKNOWN 0xFFFFFFFFu

/* A state with nothing known: present, everything else unknown. Start every
 * state given to radiant_battery_set() from this, so a field the caller does
 * not know (operating time in particular) says so. */
void radiant_battery_state_init(struct radiant_battery_state *s);

/*
 * The operating time to report: `given_s` when the caller supplied one;
 * otherwise the uptime when `uptime_fallback` (Kconfig
 * RADIANT_BATTERY_OPERATING_TIME_UPTIME), else unknown. The uptime restarts
 * on EVERY reboot, while page 82 means "since the battery went in": a node
 * that reboots on its battery should keep its own count, persisted with
 * radiant_sensor_settings, and pass it in.
 */
uint32_t radiant_battery_operating_time(uint32_t given_s, uint32_t uptime_s, bool uptime_fallback);

/* One poll of the input. `want` is what this input reads, `ok` what came
 * back; RADIANT_BATTERY_READ_* bits. */
#define RADIANT_BATTERY_READ_SOC     0x01u
#define RADIANT_BATTERY_READ_MV      0x02u
#define RADIANT_BATTERY_READ_PRESENT 0x04u
#define RADIANT_BATTERY_READ_FAIL_LIMIT 3u /* polls in a row before unknown */

struct radiant_battery_read {
	uint8_t  want;
	uint8_t  ok;
	uint8_t  soc_pct;
	uint16_t mv;
	bool     present;
};

/*
 * Merge a poll into the state: each field that came back overwrites; one
 * that failed keeps its last good value until `fail_limit` polls in a row
 * have had a failure (`*fails` counts them, reset by a complete poll), then
 * the failed state-of-charge and voltage become unknown. Presence is never
 * changed by a failure.
 */
void radiant_battery_merge_read(struct radiant_battery_state *s,
				const struct radiant_battery_read *r, uint8_t *fails,
				uint8_t fail_limit);

/* ── The one decision every radio reads ─────────────────────────────────── */

enum radiant_battery_level {
	RADIANT_BATTERY_LEVEL_UNKNOWN = 0,
	RADIANT_BATTERY_LEVEL_NEW,
	RADIANT_BATTERY_LEVEL_GOOD,
	RADIANT_BATTERY_LEVEL_OK,
	RADIANT_BATTERY_LEVEL_LOW,
	RADIANT_BATTERY_LEVEL_CRITICAL,
};

/* Percent thresholds, from Kconfig in the glue (RADIANT_BATTERY_*_PCT). */
struct radiant_battery_thresholds {
	uint8_t new_pct;      /* soc >= this is New; 0 = never New */
	uint8_t ok_pct;       /* soc below this is OK (not Good) */
	uint8_t low_pct;      /* soc at or below this is Low */
	uint8_t critical_pct; /* soc at or below this is Critical */
};

/*
 * The level: UNKNOWN when no battery is fitted or the state of charge is
 * unknown (or above 100); otherwise, checked in this order,
 * soc <= critical_pct CRITICAL, soc <= low_pct LOW, new_pct != 0 and
 * soc >= new_pct NEW, soc < ok_pct OK, else GOOD.
 */
enum radiant_battery_level radiant_battery_level(const struct radiant_battery_state *s,
						 const struct radiant_battery_thresholds *t);

/* ── Each radio's encoding ──────────────────────────────────────────────── */

/*
 * ANT+ page 82. Voltage: whole volts in the coarse nibble (1..14; 15 =
 * invalid, also for an unknown or >= 15 V reading, with fractional 0xFF) and
 * the remainder in 1/256 V. Status: the level as page 82 numbers it (1 New ..
 * 5 Critical, 7 Invalid for UNKNOWN). Operating time in 2 s units while it
 * fits 24 bits (388 days), then 16 s units, saturating; an unknown time is
 * 0. Byte 2: `battery_count` batteries (0 = field not used, sent as 0xFF:
 * the usual single-battery node) and this one's `battery_index`, packed by
 * radiant_profile_common_82(); either above 15 is treated as 0.
 */
void radiant_battery_ant82(const struct radiant_battery_state *s,
			   enum radiant_battery_level level, uint8_t battery_count,
			   uint8_t battery_index, struct radiant_profile_common_battery *out);

/* Page 82's descriptive status value for a level (7 for UNKNOWN). */
uint8_t radiant_battery_ant82_status(enum radiant_battery_level level);

/*
 * The SDM status byte's 2-bit battery code: NEW 0, GOOD 1, OK 2, LOW and
 * CRITICAL 3. UNKNOWN is NEW for a node with no battery (mains: a treadmill
 * is "not on a cell", radiant_profile_sdm.h) and OK otherwise.
 */
uint8_t radiant_battery_sdm(const struct radiant_battery_state *s,
			    enum radiant_battery_level level);

/* What Zephyr's BAS is told. The enum values are BAS 1.1's, so they equal
 * Zephyr's bt_bas_bls_* enumerations numerically. */
#define RADIANT_BATTERY_BAS_LEVEL_UNKNOWN  0u
#define RADIANT_BATTERY_BAS_LEVEL_GOOD     1u
#define RADIANT_BATTERY_BAS_LEVEL_LOW      2u
#define RADIANT_BATTERY_BAS_LEVEL_CRITICAL 3u

struct radiant_battery_bas {
	bool    level_valid;  /* false: level_pct is the 0 % stand-in (none known) */
	uint8_t level_pct;    /* Battery Level 0..100; 0 when !level_valid */
	uint8_t present;      /* 0 not present, 1 present */
	uint8_t wired;        /* enum radiant_battery_wired (BLS numbering) */
	uint8_t charge_state; /* enum radiant_battery_charge (BLS numbering) */
	uint8_t charge_level; /* RADIANT_BATTERY_BAS_LEVEL_* */
};

/* NEW, GOOD and OK are BLS "Good"; LOW "Low"; CRITICAL "Critical". */
void radiant_battery_bas(const struct radiant_battery_state *s,
			 enum radiant_battery_level level,
			 struct radiant_battery_bas *out);

/*
 * State of charge from an open-circuit voltage: `ocv_uv` holds the voltages
 * at 0, 10, .. 100 % (11 points, microvolts, ascending - the shape of
 * Zephyr's battery binding's ocv-capacity-table-0), interpolated by Zephyr's
 * battery_soc_lookup(). Clamped to 0..100. Returns RADIANT_BATTERY_SOC_UNKNOWN
 * for a NULL table.
 */
#define RADIANT_BATTERY_OCV_POINTS 11u
uint8_t radiant_battery_soc_from_ocv(const int32_t ocv_uv[RADIANT_BATTERY_OCV_POINTS],
				     uint32_t uv);

/* A generic single-cell Li-ion/LiPo rest curve, the VOLTAGE input's default.
 * A product measures its own cell and calls radiant_battery_set_ocv_table(). */
extern const int32_t radiant_battery_ocv_li_ion[RADIANT_BATTERY_OCV_POINTS];

/* ── Zephyr glue (CONFIG_RADIANT_BATTERY) ────────────────────────────────── */

/*
 * Replace the state (a manual input, or a driver of the application's own).
 * The level is recomputed, the listener and BAS are updated on the system
 * workqueue when anything changed. Returns 0, or -EINVAL for NULL or a
 * soc_pct above 100 that is not RADIANT_BATTERY_SOC_UNKNOWN.
 */
int radiant_battery_set(const struct radiant_battery_state *s);

/* The current state. The operating time is what radiant_battery_set() last
 * gave; when that is RADIANT_BATTERY_OPTIME_UNKNOWN and
 * CONFIG_RADIANT_BATTERY_OPERATING_TIME_UPTIME is on, the uptime in seconds
 * instead (see radiant_battery_operating_time() for why that resets). */
void radiant_battery_get(struct radiant_battery_state *out);

/* The current level, from the Kconfig thresholds. */
enum radiant_battery_level radiant_battery_get_level(void);

/* Page 82 for a master's _set_battery() from the current state (byte 2 as
 * radiant_battery_ant82()). */
void radiant_battery_get_ant82(uint8_t battery_count, uint8_t battery_index,
			       struct radiant_profile_common_battery *out);

/* The SDM 2-bit code from the current state. */
uint8_t radiant_battery_get_sdm(void);

/*
 * Called on the system workqueue after each change of state or level (and
 * once for the first reading). One listener; NULL removes it.
 */
typedef void (*radiant_battery_listener_t)(const struct radiant_battery_state *s,
					   enum radiant_battery_level level, void *user);
void radiant_battery_set_listener(radiant_battery_listener_t cb, void *user);

/* The VOLTAGE input's OCV table (copied). NULL restores the default. */
void radiant_battery_set_ocv_table(const int32_t ocv_uv[RADIANT_BATTERY_OCV_POINTS]);

/* Read the input now rather than at the next poll (no-op for MANUAL). */
void radiant_battery_poll_now(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BATTERY_H_ */
