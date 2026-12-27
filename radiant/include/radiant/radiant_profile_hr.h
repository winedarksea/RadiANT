/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_hr.h - ANT+ Heart Rate, device type 0x78.
 *
 * Provenance: the ANT+ Heart Rate Monitor device profile, as published in the
 * HRM sample documentation on thisisant.com - publicly retrievable, added to
 * this project on 2026-08-11 as the source for this device type. The layout facts it
 * fixes are: byte [0] bits 6..0 are the page number and bit 7 is the
 * page-change toggle; bytes [4..7] are the same heartbeat event time, beat
 * count and computed heart rate on EVERY page; pages 0x00 default, 0x01
 * cumulative operating time, 0x02 manufacturer information, 0x03 product
 * information and 0x04 previous heartbeat time; and the main-page /
 * background-page split.
 *
 * Those facts are already written down in this repository twice, and this file
 * was derived from those rather than re-derived from the document:
 * docs/device-profiles.md section "Heart Rate, device type 0x78" (formerly
 * docs/ant-plus-profiles.md, which that document absorbed; cited by section
 * rather than by line number so the reference cannot silently drift), and
 * tools/ant_pages.py's encode_hr_default(),
 * encode_hr_cumulative_time(), encode_hr_manufacturer(), encode_hr_product()
 * and encode_hr_previous_beat(), which are the byte-for-byte reference this
 * file's output is cross-checked against by tools/test_compat_capture.py.
 *
 * ANT+ device profiles are open spec and may be implemented anywhere in this
 * library (fact 5 of docs/decisions.md#adr-0008, amending
 * docs/decisions.md#adr-0002).
 * No sdk-ant source was consulted and nothing here derives from libant.a.
 *
 * THIS FILE CONTAINS NO CRYPTOGRAPHY AND CALLS radiant_sec NOWHERE, expressed
 * as a file boundary: everything a legacy receiver sees is built here;
 * everything RadiANT adds is built in radiant_profile_compat.c and arrives through
 * radiant_profile_sched.c's client seam. A node turns the second one on by handing
 * this module a `struct radiant_profile_compat *`, off by not doing so - and off is
 * a stock ANT+ heart-rate strap, the configuration most straps should ship
 * in. The include list is the check: nothing here reaches a radiant
 * header, even transitively.
 *
 * TWO RULES EASY TO GET SUBTLY WRONG:
 *   THE TOGGLE COUNTS TRANSMITTED MESSAGES, NOT DATA PAGES. It flips every
 *   four messages, and common/compat pages are messages too - a toggle
 *   driven off the data-page count would drift out of step with the
 *   sensor's own message sequence whenever a common page went out.
 *
 *   PAGE 0x04 IS THE MAIN PAGE AND 0x00 IS NOT. Two event times on one page
 *   let a receiver compute an R-R interval from a single packet instead of
 *   differencing two, so a modern strap sends 0x04 every message and
 *   rotates 0x00..0x03 through the background slot.
 */

#ifndef RADIANT_PROFILE_HR_H_
#define RADIANT_PROFILE_HR_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_compat.h>
#include <radiant/radiant_profile_sched.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_PROFILE_HR_DEVICE_TYPE 0x78u

/*
 * The three permitted channel periods, in counts of 1/32768 s. Unlike a page
 * number, a period isn't something a receiver can skip: it must match or the
 * channel doesn't open, and neither side reports why.
 *
 *   8070   ~4.06 Hz  standard, and the default
 *   16140  ~2.03 Hz  half rate
 *   32280  ~1.02 Hz  quarter rate
 *
 * Tier I's interval T is in SECONDS, so a slower rate spends proportionally
 * LESS of its slots on RadiANT, not more.
 */
#define RADIANT_PROFILE_HR_PERIOD         8070u
#define RADIANT_PROFILE_HR_PERIOD_HALF    16140u
#define RADIANT_PROFILE_HR_PERIOD_QUARTER 32280u

#define RADIANT_PROFILE_HR_PAGE_DEFAULT        0x00u
#define RADIANT_PROFILE_HR_PAGE_CUMULATIVE     0x01u
#define RADIANT_PROFILE_HR_PAGE_MANUFACTURER   0x02u
#define RADIANT_PROFILE_HR_PAGE_PRODUCT        0x03u
#define RADIANT_PROFILE_HR_PAGE_PREVIOUS_BEAT  0x04u
#define RADIANT_PROFILE_HR_PAGE_CAPABILITIES   0x06u
#define RADIANT_PROFILE_HR_PAGE_BATTERY        0x07u
#define RADIANT_PROFILE_HR_PAGE_DEVICE_INFO    0x09u

#define RADIANT_PROFILE_HR_PAGE_TOGGLE 0x80u
#define RADIANT_PROFILE_HR_PAGE_MASK   0x7Fu

/* Event times are 1/1024 s here - not the 1/2048 s of the power torque pages
 * and not the 1/2000 s of power page 0x20. Three profiles, three time bases. */
#define RADIANT_PROFILE_HR_EVENT_TIME_HZ 1024u

/* Cumulative operating time counts two-second units, so page 0x01's 24-bit
 * field covers about 388 days. */
#define RADIANT_PROFILE_HR_OPERATING_UNIT_S 2u

/* "No reading" is 0 here, NOT 0xFF - the one place in this profile where the
 * common invalid-value sentinel doesn't apply: 0xFF is a real 255 bpm. */
#define RADIANT_PROFILE_HR_INVALID_BPM 0u

/* The toggle flips every four messages, and every 65th data page is a
 * background page. 65 and the number of background pages in turn (5, or 7 with
 * page 7) are odd on purpose: a receiver at a half or a quarter of the rate then
 * hears every one of them, where an even number hides some for good. The toggle
 * and the 65 are the cadence of tools/ant_sim.py's HeartRateSensor too, so a
 * capture from this module and one from the simulator are the same stream. */
#define RADIANT_PROFILE_HR_TOGGLE_INTERVAL     4u
#define RADIANT_PROFILE_HR_BACKGROUND_INTERVAL 65u
#define RADIANT_PROFILE_HR_BACKGROUND_PAGES    7u /* the last two only once page 7 is known */

struct radiant_profile_hr_cfg {
	/* Common pages 80 and 81, and page 82 when the node has a battery. */
	struct radiant_profile_common_id id;

	/* Page 0x02's manufacturer id and page 0x03's model number are both
	 * EIGHT bits, where common page 80's are sixteen - different fields,
	 * kept in separate struct members so truncation can't be silent. */
	uint8_t  manufacturer_id_8;
	/* Page 0x02, bytes [2..3]. Per the primary spec's section 5.3.4.3 this is
	 * the UPPER 16 bits of the 32-bit serial number; the ANT device number
	 * supplies the lower 16. `serial_number = (serial_upper16 << 16) |
	 * device_number`, not the other way round - the spec's own byte table
	 * calls the two wire bytes "Serial Number LSB/MSB" because THEY are
	 * little-endian, which is a different axis from which half of the 32-bit
	 * serial this field is. */
	uint16_t serial_upper16;
	uint8_t  model_number_8;
	uint8_t  hw_version;
	uint8_t  sw_version;

	/* Page 0x09: the beat times are computed from a heart rate (an optical
	 * sensor) rather than measured per beat. */
	bool     beats_computed;

	/* Page 82 every N data slots; 0 means never, and never is a perfectly
	 * good answer for a strap with a coin cell it cannot measure. */
	uint16_t common_82_every;
	struct radiant_profile_common_battery battery;

	/*
	 * Page 70: pages beyond this profile's own and 80/81/82 that this
	 * strap can send on request, built by the node. NULL serves only
	 * those.
	 * Called with the page asked for; writes eight bytes WITHOUT the toggle
	 * (the master adds it) and returns 0, or -ENOTSUP for a page it does
	 * not serve. Called from the context that drives _next(), once when
	 * the request arrives (to refuse an unservable page) and once per copy.
	 * An HR-RD strap serves page 0x4A through this
	 * (radiant_profile_rd_session_open_cmd_body()).
	 */
	int (*request_page)(uint8_t page, uint8_t *body, void *user);
	void *request_user;
};

/* Page 70 copies sent for a request whose byte [5] is 0x80 ("until
 * acknowledged"): replies here are broadcast, so it is bounded instead. */
#define RADIANT_PROFILE_HR_REQUEST_UNTIL_ACK_COPIES 4u

struct radiant_profile_hr {
	struct radiant_profile_hr_cfg cfg;
	struct radiant_profile_sched  sched;

	/* NULL is a plain ANT+ strap, and that is the default. */
	struct radiant_profile_compat *compat;

	/* Transmitted messages, which is what the toggle counts. */
	uint32_t messages;

	/* Data pages, counted separately from messages since the background
	 * rotation and the toggle count different things. */
	uint32_t data_pages;
	uint8_t  background_next;

	/* The physiology, as the node reports it. */
	uint16_t event_time;
	uint16_t previous_event_time;
	uint8_t  beats;
	uint8_t  computed_hr;
	uint32_t operating_time_2s;

	/* Page 0x04 byte [1]. 0xFF ("not used") by default; an HR-RD strap
	 * writes its RD frequency enum here, 0 while the RD channel is closed. */
	uint8_t  page4_byte1;

	/* Page 0x07. The level is 0xFF while unknown; `battery_known` says
	 * cfg.battery holds a real voltage and status. The page is sent, in the
	 * rotation and on request, once either is known. */
	uint8_t  battery_level;
	bool     battery_known;

	/* One pending page 70 request; a new one replaces it whole. */
	uint8_t  on_request_page;
	uint8_t  on_request_left;

	uint8_t  rotation[1];
};

/* ---------------------------------------------------------------------------
 * The page encoders. Pure and public, so tools/test_ant_pages.py's C-side
 * mirror can do a per-page comparison instead of a whole-stream one. Each
 * writes eight bytes and returns 0, or -EINVAL.
 * ---------------------------------------------------------------------------
 */

/* Bytes [0] and [4..7]: the page number with its toggle, and the tail every
 * page of this device type carries unchanged. */
int radiant_profile_hr_encode(uint8_t page, const uint8_t body3[3], uint16_t event_time,
		      uint8_t beats, uint8_t computed_hr, bool toggle,
		      uint8_t *out);

int radiant_profile_hr_encode_default(const struct radiant_profile_hr *hr, bool toggle,
			      uint8_t *out);
int radiant_profile_hr_encode_cumulative(const struct radiant_profile_hr *hr, bool toggle,
				 uint8_t *out);
int radiant_profile_hr_encode_manufacturer(const struct radiant_profile_hr *hr, bool toggle,
				   uint8_t *out);
int radiant_profile_hr_encode_product(const struct radiant_profile_hr *hr, bool toggle,
			      uint8_t *out);
int radiant_profile_hr_encode_previous_beat(const struct radiant_profile_hr *hr, bool toggle,
				    uint8_t *out);

/* Page 0x06: no extended sport mode and no gym mode, so both fields are 0. */
int radiant_profile_hr_encode_capabilities(const struct radiant_profile_hr *hr, bool toggle,
				   uint8_t *out);
/* Page 0x07. -ENOTSUP while nothing about the battery is known. */
int radiant_profile_hr_encode_battery(const struct radiant_profile_hr *hr, bool toggle,
			      uint8_t *out);
/* Page 0x09, on request only: where the beat times come from. */
int radiant_profile_hr_encode_device_info(const struct radiant_profile_hr *hr, bool toggle,
				  uint8_t *out);

/* ---------------------------------------------------------------------------
 * The master
 * ---------------------------------------------------------------------------
 */

int radiant_profile_hr_init(struct radiant_profile_hr *hr, const struct radiant_profile_hr_cfg *cfg);

/*
 * Turn the RadiANT compat layer on. NULL turns it off, and off is the
 * default. The instance is the node's, not this module's - it holds a key,
 * which has no business in a file claiming to hold none. Registers it as the
 * scheduler's client and lends it this profile's toggle.
 */
int radiant_profile_hr_set_compat(struct radiant_profile_hr *hr, struct radiant_profile_compat *compat);

/* The toggle for the message about to go out. Exposed because the compat layer
 * needs it and because a test can then assert the sequence directly. */
bool radiant_profile_hr_toggle(const struct radiant_profile_hr *hr);

/* One beat. `event_time` is the beat's absolute time in 1/1024 s, wrapping at
 * 65536 - the node's clock, not this module's. */
void radiant_profile_hr_beat(struct radiant_profile_hr *hr, uint16_t event_time);

/*
 * `n` beats accounted for at once, the newest at `event_time` - what a node does
 * when beats were coalesced and only the newest instant survives. The count
 * advances by n (mod 256), the event time becomes `event_time`, and the
 * previous event time (page 4) becomes the last REALLY delivered beat's time,
 * never `event_time` again: replaying radiant_profile_hr_beat() n times would
 * set prev == cur and page 4 would claim a 0 ms interval.
 *
 * So a receiver may treat page 4's (cur - prev) as one R-R interval only when
 * the event count advanced by exactly 1 since its previous page; with a jump
 * of more than 1 the difference spans several beats. n == 1 is
 * radiant_profile_hr_beat(); n == 0 does nothing.
 */
void radiant_profile_hr_beats(struct radiant_profile_hr *hr, uint16_t n, uint16_t event_time);

/* The sensor's own bpm answer, a convenience beside the accumulator pair that
 * is what actually survives a lost packet. 0 means no reading. */
void radiant_profile_hr_set_computed(struct radiant_profile_hr *hr, uint8_t bpm);

/* Seconds since the battery went in, for page 0x01. Converted to the page's
 * two-second units here so the caller need not track the unit. */
void radiant_profile_hr_set_operating_time(struct radiant_profile_hr *hr, uint32_t seconds);

/*
 * Fill `body` with the next message and say what it was.
 *
 * `now_us` is the instant this message goes on the air, and it reaches the
 * attestation layer unchanged - this module never reads a clock.
 */
enum radiant_profile_slot_kind radiant_profile_hr_next(struct radiant_profile_hr *hr, uint64_t now_us,
				       uint8_t *body);

/*
 * Pages 82 and 0x07 from now on carry `b` (copied). The runtime path for a battery
 * that changes: radiant_battery_ant82() fills `b` from <radiant/radiant_battery.h>.
 * cfg.battery is only the value at init. Call from the context that drives
 * radiant_profile_hr_next(). Page 82 is on the air only when the master has it
 * in its schedule (common_82_every, or the profile's own rotation).
 */
void radiant_profile_hr_set_battery(struct radiant_profile_hr *hr,
				  const struct radiant_profile_common_battery *b);

/* Page 0x07's battery level from now on, 0..100 %; anything above is
 * "unknown" (0xFF). Same calling context as radiant_profile_hr_set_battery(). */
void radiant_profile_hr_set_battery_level(struct radiant_profile_hr *hr, uint8_t percent);

/*
 * Page 0x04 byte [1] from now on. Init leaves it 0xFF, the HR profile's "not
 * used". An RD-capable strap writes radiant_profile_rd_session_rf_enum():
 * 0 while its RD channel is closed, 1-4 while open (D00001679 6.9.2).
 */
void radiant_profile_hr_set_page4_byte1(struct radiant_profile_hr *hr, uint8_t v);

/*
 * Page 70 for this master: queue `count` broadcast copies of `page` (0 is
 * taken as 1). Served: 0x00-0x04, 0x06, 0x09, 0x07 when the battery is known,
 * 0x50, 0x51, 0x52 when common_82_every is set, and
 * whatever cfg.request_page builds. -ENOTSUP otherwise, -EINVAL for a null
 * hr. Each copy takes one data slot in place of a page 0x04 (or the
 * background page due there, which then goes out in the next data slot's
 * place), and carries the toggle like every page on this device type.
 */
int radiant_profile_hr_request(struct radiant_profile_hr *hr, uint8_t page, uint8_t count);

/* The same from a page 70 body heard on the channel. Bit 7 is not honoured;
 * 0x80 sends RADIANT_PROFILE_HR_REQUEST_UNTIL_ACK_COPIES copies. */
int radiant_profile_hr_handle_request(struct radiant_profile_hr *hr, const uint8_t *body);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_HR_H_ */
