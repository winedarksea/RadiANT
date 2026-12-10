/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_bsc.h - ANT+ Bike Speed and Cadence, receive side: the
 * combined sensor (device type 0x79), the cadence-only sensor (0x7A) and the
 * speed-only sensor (0x7B).
 *
 * Provenance: docs/device-profiles.md section 3.3. Facts (byte layouts,
 * periods, the page-validity rule, the background-page rotation) were read
 * from Dynastream's public ANT+ Embedded Reference Design
 * antplus_bike_speed_and_cadence v1.3.0 (ANT+ Shared Source License),
 * permitted under docs/decisions.md#adr-0002 as a profile-grade source. No
 * code, identifier or comment was copied from it; the calculator and its
 * bounds are this project's own. No sdk-ant source was consulted and nothing
 * here derives from libant.a.
 *
 * Pure: no Zephyr header, no float, no 64-bit divide. Every function here is
 * safe from a radio ISR. A watch, or any firmware built on the module, gets
 * rpm and speed from radiant_profile_bsc_calc_update() and nothing else.
 *
 * ---------------------------------------------------------------------------
 * THREE TRAPS
 * ---------------------------------------------------------------------------
 * 1. 0x79 HAS NO PAGE BYTE. Byte 0 is the low half of the cadence event time,
 *    so about 12 % of its frames put a value in 0x40..0x5D there and look like
 *    a common page. A receiver must dispatch on the DEVICE TYPE before it
 *    looks at byte 0 (apps/dongle_thread/src/rx_tap.c's guard).
 *
 * 2. 0x7A/0x7B's PAGE BYTE IS MEANINGLESS UNTIL IT HAS CHANGED ONCE. Legacy
 *    sensors send garbage (or a constant) in bytes 0..3 and only bytes 4..7
 *    are defined on every frame. radiant_profile_bsc_page() returns -1 until
 *    byte 0 has been seen to differ from its previous value; only then is
 *    bits 0..6 a page number. Bit 7 is a toggle that flips every 4 messages.
 *
 * 3. 0x79, 0x7A AND 0x7B ARE THREE DIFFERENT SENSORS with three different
 *    periods, not three pages of one. The combined sensor's speed half (bytes
 *    4..7) is laid out exactly like a 0x7B frame's tail, which is why a
 *    receiver reading only those bytes silently drops cadence.
 */

#ifndef RADIANT_PROFILE_BSC_H_
#define RADIANT_PROFILE_BSC_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_PROFILE_BSC_DEVICE_TYPE_COMBINED 0x79u
#define RADIANT_PROFILE_BSC_DEVICE_TYPE_CADENCE  0x7Au
#define RADIANT_PROFILE_BSC_DEVICE_TYPE_SPEED    0x7Bu

/* Counts of 1/32768 s. Three periods 16 counts apart: a receiver told the
 * neighbouring one never opens the channel and nothing names the period. */
#define RADIANT_PROFILE_BSC_PERIOD_COMBINED 8086u /* ~4.05 Hz */
#define RADIANT_PROFILE_BSC_PERIOD_CADENCE  8102u /* ~4.04 Hz */
#define RADIANT_PROFILE_BSC_PERIOD_SPEED    8118u /* ~4.04 Hz */

/* 0x7A/0x7B pages (byte 0, bits 0..6). Page 4 (battery status) is from a
 * later profile revision than the source the rest was built from, and only
 * radiant_profile_bsc_encode_page4()/_decode_page4() know it; page 5 exists
 * there too and is not implemented. The bridge adapter still treats both as
 * unknown pages, never as one of 0..3. */
#define RADIANT_PROFILE_BSC_PAGE_DEFAULT   0x00u
#define RADIANT_PROFILE_BSC_PAGE_OPER_TIME 0x01u
#define RADIANT_PROFILE_BSC_PAGE_MFR       0x02u
#define RADIANT_PROFILE_BSC_PAGE_PRODUCT   0x03u
#define RADIANT_PROFILE_BSC_PAGE_BATTERY   0x04u
#define RADIANT_PROFILE_BSC_PAGE_MASK      0x7Fu
#define RADIANT_PROFILE_BSC_TOGGLE_MASK    0x80u

/* Page 1's operating time counts units of 2 s in 24 bits. */
#define RADIANT_PROFILE_BSC_OPER_TIME_UNIT_S 2u
#define RADIANT_PROFILE_BSC_OPER_TIME_MAX    0xFFFFFFu

/* One event: the time of the most recent revolution (1/1024 s) and the
 * cumulative revolution count. Both u16 on the wire and both wrap. */
struct radiant_profile_bsc_event {
	uint16_t time_1024;
	uint16_t revs;
};

/* ---------------------------------------------------------------------------
 * Decoders. `body8` is the full 8-byte payload. -EINVAL on NULL; the page
 * decoders also return -EINVAL when byte 0 (toggle masked) is not their page.
 * ---------------------------------------------------------------------------
 */

/* 0x79: cadence half from bytes 0..3, speed half from bytes 4..7. */
int radiant_profile_bsc_decode_combined(const uint8_t *body8,
					struct radiant_profile_bsc_event *cad,
					struct radiant_profile_bsc_event *spd);

/* 0x7A/0x7B: bytes 4..7, defined on every page and on legacy sensors. */
int radiant_profile_bsc_decode_event(const uint8_t *body8,
				     struct radiant_profile_bsc_event *ev);

/* Page 1: cumulative operating time, in seconds (u24 * 2 s). */
int radiant_profile_bsc_decode_page1(const uint8_t *body8, uint32_t *oper_time_s);

/* Page 2: manufacturer ID (byte 1) and the serial number's upper 16 bits
 * (bytes 2..3 LE). The lower 16 bits are the channel's device number; see
 * radiant_profile_bsc_serial(). */
int radiant_profile_bsc_decode_page2(const uint8_t *body8, uint8_t *mfr_id,
				     uint16_t *serial_hi);

/* Page 3: hardware version, software version, model number (bytes 1..3). */
int radiant_profile_bsc_decode_page3(const uint8_t *body8, uint8_t *hw_version,
				     uint8_t *sw_version, uint8_t *model);

/* Page 4, battery status [recalled from the Bike Speed and Cadence profile
 * Rev 2.x; no local copy of that revision]: byte 1 reserved (0xFF), byte 2
 * fractional battery voltage (1/256 V), byte 3 bits 0..3 coarse battery
 * voltage (V, 0x0F invalid), bits 4..6 battery status (common page 82's
 * numbering), bit 7 reserved (0). The same two bytes as common page 82's
 * bytes 6..7, less page 82's resolution bit. */
int radiant_profile_bsc_decode_page4(const uint8_t *body8, uint8_t *fractional_voltage,
				     uint8_t *coarse_voltage, uint8_t *status);

/* The full 32-bit serial number: page 2's upper half over the device number. */
static inline uint32_t radiant_profile_bsc_serial(uint16_t serial_hi,
						  uint16_t device_number)
{
	return ((uint32_t)serial_hi << 16) | device_number;
}

/* ---------------------------------------------------------------------------
 * Page validity (trap 2). Zero-initialise, then feed every 0x7A/0x7B byte 0.
 * ---------------------------------------------------------------------------
 */
struct radiant_profile_bsc_pages {
	uint8_t last;  /* byte 0 as last seen, toggle included */
	uint8_t state; /* 0 nothing seen, 1 one byte seen, 2 page byte valid */
};

/* Returns the page number (bits 0..6) once byte 0 has changed at least once,
 * including on the frame that changes it; -1 before that. A toggle flip
 * counts as a change. The caller treats any page above 3 as unknown. */
int radiant_profile_bsc_page(struct radiant_profile_bsc_pages *tr, uint8_t byte0);

/* ---------------------------------------------------------------------------
 * Encoders - tests, the simulator parity check, and anyone building a sensor.
 * `toggle` sets bit 7 of byte 0. Page 0's bytes 1..3 are reserved and written
 * 0xFF [inferred: the reference design leaves them unset].
 * ---------------------------------------------------------------------------
 */
int radiant_profile_bsc_encode_combined(const struct radiant_profile_bsc_event *cad,
					const struct radiant_profile_bsc_event *spd,
					uint8_t *out8);
int radiant_profile_bsc_encode_page0(bool toggle,
				     const struct radiant_profile_bsc_event *ev,
				     uint8_t *out8);
/* -EINVAL if oper_time_s / 2 exceeds 24 bits. Odd seconds round down. */
int radiant_profile_bsc_encode_page1(bool toggle, uint32_t oper_time_s,
				     const struct radiant_profile_bsc_event *ev,
				     uint8_t *out8);
int radiant_profile_bsc_encode_page2(bool toggle, uint8_t mfr_id, uint16_t serial_hi,
				     const struct radiant_profile_bsc_event *ev,
				     uint8_t *out8);
int radiant_profile_bsc_encode_page3(bool toggle, uint8_t hw_version,
				     uint8_t sw_version, uint8_t model,
				     const struct radiant_profile_bsc_event *ev,
				     uint8_t *out8);
/* Page 4 (see radiant_profile_bsc_decode_page4()). coarse_voltage is masked
 * to 4 bits and status to 3. */
int radiant_profile_bsc_encode_page4(bool toggle, uint8_t fractional_voltage,
				     uint8_t coarse_voltage, uint8_t status,
				     const struct radiant_profile_bsc_event *ev,
				     uint8_t *out8);

/* ---------------------------------------------------------------------------
 * The calculator: one event series (cadence OR speed) to an integer value.
 * ---------------------------------------------------------------------------
 *
 *   cadence, 0.01 rpm = d_revs * 60 * 1024 * 100 / d_time
 *   speed, mm/s       = d_revs * circumference_mm * 1024 / d_time
 *
 * Both deltas are taken at u16 width, so wrap needs no special case. One
 * 32-bit divide per NEW event, none otherwise. The numerators are bounded so
 * they never leave 32 bits (rounding term included):
 *
 *   cadence: d_revs <= RADIANT_PROFILE_BSC_CAD_DREVS_MAX (699).
 *            699 * 6 144 000 + 32 767 < 2^32.
 *   speed:   d_revs * circumference_mm <= RADIANT_PROFILE_BSC_SPD_DIST_MAX_MM
 *            (4 190 000 mm, ~4.19 km in one event interval).
 *            4 190 000 * 1024 + 32 767 < 2^32.
 *
 * A delta past either bound, or a result past u16, is IMPLAUSIBLE: the
 * series re-baselines (keeps the new event as its reference and reports no
 * value) rather than publishing a wrapped or saturated number. A frame whose
 * event time did not move is "no new event" even if its revolution count
 * did; it is held and the reference is left alone.
 *
 * Host time `t_ms` is any free-running millisecond-ish u32 clock; only
 * differences are used, so it may wrap. Two rules use it:
 *
 *   STALE  no new event for stale_ms (default 3000 [inferred]): the wheel
 *          or crank has stopped, report 0. The sensor repeats its last event
 *          time while stopped, so d_time == 0 alone cannot tell "stopped"
 *          from "between two revolutions at low speed".
 *   WRAP   no new event for more than RADIANT_PROFILE_BSC_REBASE_MS (60 s):
 *          the event time is u16 at 1/1024 s and wraps at 64 s, so d_time
 *          may have aliased. The next new event re-baselines. This covers a
 *          receive gap and a long stop alike; both are "no new event".
 *
 * Both rules are evaluated when a frame arrives; there is no timer. A sensor
 * that stops TRANSMITTING (out of range, powered off) leaves the last value
 * in place, and the caller owns that case from its channel state (search
 * timeout, RX-fail events) - the same split as every other profile here.
 */
#define RADIANT_PROFILE_BSC_CAD_DREVS_MAX     699u
#define RADIANT_PROFILE_BSC_SPD_DIST_MAX_MM   4190000u
#define RADIANT_PROFILE_BSC_REBASE_MS         60000u
#define RADIANT_PROFILE_BSC_STALE_MS_DEFAULT  3000u /* [inferred] */
#define RADIANT_PROFILE_BSC_STALE_MS_MAX      25500u

enum radiant_profile_bsc_kind {
	RADIANT_PROFILE_BSC_KIND_CADENCE = 0, /* value in 0.01 rpm */
	RADIANT_PROFILE_BSC_KIND_SPEED = 1,   /* value in mm/s */
};

/* Return values of radiant_profile_bsc_calc_update() (negative = errno). */
#define RADIANT_PROFILE_BSC_BASELINE 0 /* no value: first sample, re-baseline, or implausible */
#define RADIANT_PROFILE_BSC_NEW      1 /* a new event produced a new value */
#define RADIANT_PROFILE_BSC_HELD     2 /* no new event; previous value held */
#define RADIANT_PROFILE_BSC_STALE    3 /* no new event for stale_ms; value 0 */

struct radiant_profile_bsc_calc {
	uint32_t last_event_ms; /* host time of the last NEW event (or baseline) */
	uint16_t prev_time;     /* event time 1/1024 s, as last seen */
	uint16_t prev_revs;     /* revolutions, as last seen */
	uint16_t value;         /* last value; 0.01 rpm or mm/s */
	uint8_t  flags;         /* private */
	uint8_t  stale_ds;      /* stale limit, 1/10 s */
};

struct radiant_profile_bsc_result {
	uint16_t value;       /* 0.01 rpm or mm/s; 0 on BASELINE and STALE */
	uint16_t d_revs;      /* on NEW only: revolutions since the last event */
	uint16_t d_time_1024; /* on NEW only: event time since the last event */
};

/* stale_ms 0 means RADIANT_PROFILE_BSC_STALE_MS_DEFAULT; values are rounded to
 * 1/10 s and clamped to RADIANT_PROFILE_BSC_STALE_MS_MAX. */
void radiant_profile_bsc_calc_init(struct radiant_profile_bsc_calc *calc,
				   uint32_t stale_ms);

/* Feed one event. circ_mm is used for KIND_SPEED only and must be non-zero
 * there. Returns one of the four codes above, or -EINVAL (NULL, bad kind, or
 * speed with circ_mm 0). `out` is always written on success. */
int radiant_profile_bsc_calc_update(struct radiant_profile_bsc_calc *calc,
				    const struct radiant_profile_bsc_event *ev,
				    uint32_t t_ms, enum radiant_profile_bsc_kind kind,
				    uint16_t circ_mm,
				    struct radiant_profile_bsc_result *out);

/* Convenience for the bridge's FREQUENCY vocabulary: 0.01 rpm to mHz,
 * rounded (90 rpm = 9000 -> 1500 mHz). */
static inline uint32_t radiant_profile_bsc_centi_rpm_to_mhz(uint16_t centi_rpm)
{
	return ((uint32_t)centi_rpm + 3u) / 6u;
}

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_BSC_H_ */
