/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_sdm.h - ANT+ Stride Based Speed and Distance Monitor (SDM),
 * device type 0x7C.
 * ---------------------------------------------------------------------------
 * WHY A TREADMILL EMITS THIS AT ALL, BESIDE FE-C
 * ---------------------------------------------------------------------------
 * FE-C is what a control-capable head unit pairs with. SDM is what everything
 * that only knows foot pods pairs with, which includes Zwift Run and most
 * watches. They are different device types with different periods and no
 * shared page space, so this is a second, independent master - two
 * radiant_profile_sched instances, not a new scheduler concept.
 *
 * ---------------------------------------------------------------------------
 * FOUR THINGS ABOUT THIS PROFILE THAT ARE THE OPPOSITE OF EVERY OTHER ONE HERE
 * ---------------------------------------------------------------------------
 * 1. THE PERIOD IS 8134, NOT 8192 AND NOT 8070. It is close enough to both to
 *    look like a typo in a diff and far enough that a receiver told 8070 never
 *    finds the sensor. A wrong channel period does not fail loudly - the
 *    channel simply never opens and nothing anywhere names the period as the
 *    reason. This project has already lost bench sessions to exactly that.
 *
 * 2. THERE IS NO 0xFF INVALID CONVENTION FOR MEASUREMENTS. Every other
 *    profile in this directory marks an absent field with all ones. Here an
 *    unused MEASUREMENT field is ZERO ("Set to 0x00 when unused", Rev 1.6
 *    Tables 5, 6, 8, 9) and validity is out of band, in page 22's capability
 *    bits. So 0xFF in a distance byte is 255 metres, 0xFF in a cadence byte
 *    is 255 strides/min, and a decoder that reached for the familiar
 *    sentinel would delete real readings.
 *
 *    RESERVED BYTES ARE THE OPPOSITE, AND ARE 0xFF: page 2 bytes 1, 2 and 6
 *    (Table 8), page 3 bytes 1 and 2 (Table 9) and page 22 bytes 2-7
 *    (Table 11). Until 2026-12-11 this file wrote 0x00 there too, reading
 *    "unused" and "reserved" as one rule; they are two, and both are the
 *    document's.
 *
 * 3. "PAGE 16" IS 0x10 AND "PAGE 22" IS 0x16, AND THE DIGITS ARE THE SAME
 *    TWO. The document names pages in decimal and the wire carries hex, so the
 *    summary page (16 decimal, 0x10) and the capabilities page (22 decimal,
 *    0x16) swap places for anybody who reads one number in the other base.
 *    Both spellings appear on every constant below for that reason.
 *
 * 4. STRIDES ARE NOT STEPS. One stride is two footfalls, so a runner at 170
 *    steps per minute is at 85 strides per minute here. FE-C page 19 also
 *    counts strides; BLE RSC counts STEPS and every real client expects steps
 *    there. That is one conversion in one direction, and the whole reason
 *    there is a single helper for it with its own unit test - see
 *    radiant_ble_rscs_cadence_from_strides16() in <radiant/radiant_ble_rscs.h>.
 */

#ifndef RADIANT_PROFILE_SDM_H_
#define RADIANT_PROFILE_SDM_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_sched.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_PROFILE_SDM_DEVICE_TYPE 0x7Cu /* 124 decimal */

/* Counts of 1/32768 s. 8134 is ~4.03 Hz - see trap 1 in the header. */
#define RADIANT_PROFILE_SDM_PERIOD 8134u

/* Part of the channel id a receiver matches on, and the same value
 * apps/hrm_ble, apps/sim and tools/ant_sim.py use for their masters. */
#define RADIANT_PROFILE_SDM_TRANS_TYPE 5u

#define RADIANT_PROFILE_SDM_PAGE_DEFAULT      0x01u /* page 1 */
#define RADIANT_PROFILE_SDM_PAGE_BASE         0x02u /* page 2 */
#define RADIANT_PROFILE_SDM_PAGE_CALORIES     0x03u /* page 3 */
#define RADIANT_PROFILE_SDM_PAGE_SUMMARY      0x10u /* page 16 decimal - see trap 3 */
#define RADIANT_PROFILE_SDM_PAGE_CAPABILITIES 0x16u /* page 22 decimal - see trap 3 */

/* ---------------------------------------------------------------------------
 * The status byte, shared by pages 2 and 3 - byte [7]
 * ---------------------------------------------------------------------------
 *   bits 7..6  SDM location
 *   bits 5..4  battery status
 *   bits 3..2  SDM health
 *   bits 1..0  use state
 */
#define RADIANT_PROFILE_SDM_LOC_LACES   0u
#define RADIANT_PROFILE_SDM_LOC_MIDSOLE 1u
#define RADIANT_PROFILE_SDM_LOC_OTHER   2u /* a treadmill is not on anybody's shoe */
#define RADIANT_PROFILE_SDM_LOC_ANKLE   3u

#define RADIANT_PROFILE_SDM_BATTERY_NEW  0u
#define RADIANT_PROFILE_SDM_BATTERY_GOOD 1u
#define RADIANT_PROFILE_SDM_BATTERY_OK   2u
#define RADIANT_PROFILE_SDM_BATTERY_LOW  3u

#define RADIANT_PROFILE_SDM_HEALTH_OK      0u
#define RADIANT_PROFILE_SDM_HEALTH_ERROR   1u
#define RADIANT_PROFILE_SDM_HEALTH_WARNING 2u

#define RADIANT_PROFILE_SDM_USE_INACTIVE 0u
#define RADIANT_PROFILE_SDM_USE_ACTIVE   1u

/* Pack and unpack byte [7]. Two functions rather than open-coded shifts at
 * five call sites, because the four fields are two bits each and a shift that
 * is two out still produces a legal-looking status. */
uint8_t radiant_profile_sdm_status(uint8_t location, uint8_t battery, uint8_t health,
			   uint8_t use_state);
void radiant_profile_sdm_status_split(uint8_t status, uint8_t *location,
			      uint8_t *battery, uint8_t *health,
			      uint8_t *use_state);

/* ---------------------------------------------------------------------------
 * The split scalars
 * ---------------------------------------------------------------------------
 * Speed is an integer m/s in a NIBBLE plus a 1/256 m/s byte, so the whole
 * field tops out at 15.996 m/s (~57.6 km/h) - far above any treadmill and
 * still a real ceiling worth refusing rather than wrapping.
 *
 * Distance is an integer-metre accumulator plus a 1/16 m nibble; cadence is an
 * integer strides/min plus a 1/16 nibble. Three different fractional
 * denominators on one profile (200, 256, 16), which is why each helper names
 * its own.
 */
#define RADIANT_PROFILE_SDM_SPEED_MAX_MM_S 15996u
#define RADIANT_PROFILE_SDM_SPEED_FRAC_DEN 256u
#define RADIANT_PROFILE_SDM_DIST_FRAC_DEN  16u
#define RADIANT_PROFILE_SDM_CAD_FRAC_DEN   16u
#define RADIANT_PROFILE_SDM_TIME_FRAC_DEN  200u
#define RADIANT_PROFILE_SDM_LATENCY_DEN    32u

/* Returns 0, or -EINVAL above RADIANT_PROFILE_SDM_SPEED_MAX_MM_S. */
int radiant_profile_sdm_speed_split(uint32_t mm_s, uint8_t *int_mps,
			    uint8_t *frac_256);
uint32_t radiant_profile_sdm_speed_mm_s(uint8_t int_mps, uint8_t frac_256);

/* ---------------------------------------------------------------------------
 * Page 1 (0x01) Default Data
 * ---------------------------------------------------------------------------
 *   [0] page number, 0x01
 *   [1] time, fractional, 1/200 s
 *   [2] time, integer seconds - accumulator, wraps at 256 s
 *   [3] distance, integer metres - accumulator, wraps at 256 m
 *   [4] bits 7..4 distance fractional (1/16 m); bits 3..0 speed integer (m/s)
 *   [5] speed fractional, 1/256 m/s
 *   [6] STRIDE COUNT - accumulator, wraps at 256, +1 per TWO footfalls
 *   [7] update latency, 1/32 s
 *
 * The stride count is required rather than optional: it is the field that
 * survives a lost packet, exactly as the beat count is on heart rate, and a
 * receiver differences it rather than integrating the cadence.
 */
struct radiant_profile_sdm_default {
	uint8_t time_frac_200;
	uint8_t time_s;
	uint8_t distance_m;
	uint8_t distance_frac_16; /* 0..15 */
	uint8_t speed_int_mps;    /* 0..15 */
	uint8_t speed_frac_256;
	uint8_t strides;
	uint8_t latency_32;
};

int radiant_profile_sdm_encode_default(const struct radiant_profile_sdm_default *in,
			       uint8_t *out);
int radiant_profile_sdm_decode_default(const uint8_t *body,
			       struct radiant_profile_sdm_default *out);

/* ---------------------------------------------------------------------------
 * Pages 2 (0x02) Base and 3 (0x03) Calories - ONE template, two page numbers
 * ---------------------------------------------------------------------------
 *   [0] page number
 *   [1] reserved, 0xFF (Tables 8 and 9 - reserved, unlike unused, is all
 *       ones; see trap 2)
 *   [2] reserved, 0xFF
 *   [3] cadence, integer strides/min (0x00 when unused)
 *   [4] bits 7..4 cadence fractional (1/16); bits 3..0 speed integer (m/s)
 *   [5] speed fractional, 1/256 m/s
 *   [6] page 3: accumulated calories (kcal, accumulator). Page 2: reserved 0xFF
 *   [7] status byte
 *
 * One struct and one encoder taking the page number, rather than two of each,
 * because the only difference is byte [6] - and two copies of a shared layout
 * is how a fractional denominator ends up different on one of them.
 */
struct radiant_profile_sdm_supplementary {
	uint8_t cadence_strides_min;
	uint8_t cadence_frac_16; /* 0..15 */
	uint8_t speed_int_mps;   /* 0..15 */
	uint8_t speed_frac_256;
	uint8_t calories;        /* page 3 only; ignored when encoding page 2 */
	uint8_t status;          /* radiant_profile_sdm_status() */
};

int radiant_profile_sdm_encode_supplementary(uint8_t page,
				     const struct radiant_profile_sdm_supplementary *in,
				     uint8_t *out);
int radiant_profile_sdm_decode_supplementary(const uint8_t *body,
				     struct radiant_profile_sdm_supplementary *out);

/* ---------------------------------------------------------------------------
 * Page 16 decimal (0x10) Distance and Strides Summary - request-only
 * ---------------------------------------------------------------------------
 *   [0]    page number, 0x10
 *   [1..3] cumulative strides, 24-bit LE
 *   [4..7] cumulative distance, 32-bit LE, 1/256 m
 *
 * Wider than the accumulators on page 1 and answering a different question:
 * page 1's roll every 256 units and are for differencing, this one is the
 * session total and is for displaying. A receiver that differenced this would
 * be right and slow; one that displayed page 1's would be wrong every 256 m.
 */
struct radiant_profile_sdm_summary {
	uint32_t strides;      /* 24-bit */
	uint32_t distance_256; /* 1/256 m */
};

int radiant_profile_sdm_encode_summary(const struct radiant_profile_sdm_summary *in,
			       uint8_t *out);
int radiant_profile_sdm_decode_summary(const uint8_t *body,
			       struct radiant_profile_sdm_summary *out);

/* ---------------------------------------------------------------------------
 * Page 22 decimal (0x16) Capabilities - REQUIRED on request in Rev 1.6
 * ---------------------------------------------------------------------------
 *   [0]    page number, 0x16
 *   [1]    capability flags
 *   [2..7] reserved, 0xFF (Table 11, "Set all bytes to 0xFF")
 *
 * This page IS the validity convention this profile has instead of sentinels
 * (trap 2). A sensor that never answers page 22 is a sensor whose zeros a
 * receiver cannot distinguish from readings - and Rev 1.6 6.7.1 tells such a
 * receiver to assume time, distance, speed, latency, cadence AND calories are
 * all valid. So a node must route page 70 to
 * radiant_profile_sdm_handle_request(), or this page never goes out.
 */
#define RADIANT_PROFILE_SDM_CAP_TIME     (1u << 0)
#define RADIANT_PROFILE_SDM_CAP_DISTANCE (1u << 1)
#define RADIANT_PROFILE_SDM_CAP_SPEED    (1u << 2)
#define RADIANT_PROFILE_SDM_CAP_LATENCY  (1u << 3)
#define RADIANT_PROFILE_SDM_CAP_CADENCE  (1u << 4)
#define RADIANT_PROFILE_SDM_CAP_CALORIES (1u << 5)

struct radiant_profile_sdm_capabilities {
	uint8_t flags;
};

int radiant_profile_sdm_encode_capabilities(const struct radiant_profile_sdm_capabilities *in,
				    uint8_t *out);
int radiant_profile_sdm_decode_capabilities(const uint8_t *body,
				    struct radiant_profile_sdm_capabilities *out);

/* ---------------------------------------------------------------------------
 * The master
 * ---------------------------------------------------------------------------
 * The interleave: 1, 1, X, X repeating for 64 messages, then ONE common page
 * sent twice consecutively - a 66-message cycle. The common page alternates
 * cycle by cycle: 80, 80 in one cycle, 81, 81 in the next.
 *
 * TWICE CONSECUTIVELY MEANS THE SAME PAGE TWICE (Rev 1.6 6.3.1, Figure 4),
 * so that a receiver listening at the 2 Hz minimum (every other message)
 * still hears it. Until 2026-12-11 this master sent 80 then 81 instead. The
 * cycle is even, so a half-rate receiver locked to one phase heard only one
 * of the two pages, the same one every cycle, forever. Each page now goes out
 * twice every 132 messages, inside the "at least twice every 260 messages"
 * the same section asks for.
 *
 * X alternates between page 2 and page 3 group by group, so each appears in
 * eight of the sixteen groups - WHEN cfg.caps declares calories. Without
 * RADIANT_PROFILE_SDM_CAP_CALORIES every X is page 2: Table 9 says page 3's
 * calorie byte "must be set" whenever the page is used, so a node with no
 * calorie figure must not send the page at all.
 *
 * 66 IS NOT 121, so - exactly as in radiant_profile_fec_tx.c, and for exactly the same
 * reason - the common pair cannot come out of radiant_profile_sched.c's built-in
 * 119/120-of-121 placement and rides the client seam instead.
 * radiant_profile_sdm_next() reports it back as RADIANT_PROFILE_SLOT_COMMON_80/81.
 */
#define RADIANT_PROFILE_SDM_GROUP_SLOTS     4u
#define RADIANT_PROFILE_SDM_DATA_MESSAGES   64u
#define RADIANT_PROFILE_SDM_CYCLE           (RADIANT_PROFILE_SDM_DATA_MESSAGES + 2u)

struct radiant_profile_sdm_cfg {
	struct radiant_profile_common_id id;

	/* The status byte's three standing fields. A treadmill is
	 * RADIANT_PROFILE_SDM_LOC_OTHER and RADIANT_PROFILE_SDM_BATTERY_NEW: it is not on a
	 * shoe and it is not on a cell. */
	uint8_t location;
	uint8_t battery;
	uint8_t health;

	/* Page 22's answer. Set the bits whose fields this machine really
	 * produces; on this profile that IS the validity signal. The calories
	 * bit also decides whether page 3 is in the rotation at all. */
	struct radiant_profile_sdm_capabilities caps;
};

struct radiant_profile_sdm {
	struct radiant_profile_sdm_cfg cfg;
	struct radiant_profile_sched   sched;

	struct radiant_profile_sdm_default       page1;
	struct radiant_profile_sdm_supplementary supp;
	struct radiant_profile_sdm_summary       summary;

	uint32_t messages;
	uint32_t group;
	uint8_t  group_slot;

	/* Which page the X slots of this group carry: page 2 or page 3. */
	bool group_is_calories;

	uint8_t on_request_page;
	uint8_t on_request_left;
	/* This group's X pair belongs to the request (latched at slot 2). */
	bool    on_request_in_group;
	/* Page 70 byte 5 bit 7: answer with acknowledged messages. */
	bool    on_request_acked;
	/* Byte 5 = 0x80: stop at the first acknowledged copy. */
	bool    on_request_until_ack;
	/* The page the last radiant_profile_sdm_next() returned is an
	 * acknowledged reply, and its outcome has not been reported yet. */
	bool    reply_acked;

	uint8_t rotation[1];
};

int radiant_profile_sdm_init(struct radiant_profile_sdm *sdm, const struct radiant_profile_sdm_cfg *cfg);

/*
 * What the node reports. `use_state` is folded into the status byte here so a
 * caller never has to pack it: a treadmill is ACTIVE while the belt moves and
 * INACTIVE otherwise, and that is the whole of the state machine.
 */
void radiant_profile_sdm_set_motion(struct radiant_profile_sdm *sdm, uint32_t speed_mm_s,
			    uint8_t cadence_strides_min,
			    uint8_t cadence_frac_16, bool active);

/* Page 1's time, distance and stride accumulators, and the update latency. */
void radiant_profile_sdm_set_accumulators(struct radiant_profile_sdm *sdm, uint32_t elapsed_ms,
				  uint64_t distance_mm, uint32_t strides,
				  uint8_t latency_32);

/* Page 3's accumulated calories. */
void radiant_profile_sdm_set_calories(struct radiant_profile_sdm *sdm, uint8_t kcal);

/* A request arrived, to be answered with `count` BROADCAST copies (0 is taken
 * as 1). 0, or -ENOTSUP for a page this master cannot produce on request
 * (supported: 16 decimal, 22 decimal, 80, 81). */
int radiant_profile_sdm_request(struct radiant_profile_sdm *sdm, uint8_t page, uint8_t count);

/* Common page 70 (0x46), Request Data Page. */
#define RADIANT_PROFILE_SDM_PAGE_REQUEST 0x46u
#define RADIANT_PROFILE_SDM_REQUEST_CMD_DATA_PAGE 0x01u

/*
 * Page 70 byte 5 = 0x80 asks for acknowledged copies "until a successful
 * acknowledgement" (Common Pages Rev 3.1 6.2.3.1). The document sets no
 * limit; this is the one this master sets, so that a display that asks and
 * then walks away does not own the X slots - and with them page 2's cadence
 * and status - for the rest of the session. Sixteen copies is eight groups,
 * about 8 s: at this project's 5-8 % bench loss floor a present display
 * misses sixteen in a row with a probability below 1e-17.
 */
#define RADIANT_PROFILE_SDM_REQUEST_UNTIL_ACK_MAX 16u

/*
 * A whole received page 70, decoded and scheduled: the entry point a node
 * uses. Call it with the eight-byte body of an acknowledged message received
 * on the SDM master's channel (Rev 1.6 6.8.1: a display sends page 70
 * acknowledged), from the context that drives radiant_profile_sdm_next().
 *
 *   - command type 1 (request data page) only; anything else -ENOTSUP;
 *   - bits 0-6 of byte 5 are the copy count; 0x00 is invalid (-EINVAL);
 *   - bit 7 asks for ACKNOWLEDGED copies; 0x80 alone asks for them until one
 *     is acknowledged (at most RADIANT_PROFILE_SDM_REQUEST_UNTIL_ACK_MAX).
 *
 * WHY ACKNOWLEDGED REPLIES EXIST HERE AT ALL. Rev 1.6 tells a display to
 * request broadcast (8, 6.8.2) and a sensor to send broadcast only (8,
 * MD_0006) - and then, in 6.6 and 6.8.2, that a sensor which supports
 * request pages "shall [MD_0013]" support every requested transmission
 * response type anyway, which Common Pages 6.2.3 repeats for every device.
 * The specific rule is the one followed: broadcast unless a display sets bit
 * 7, and a display that does is required to decode acknowledged data from the
 * sensor (8, SD_0010). FE-C is different and forbids it outright, which is
 * why radiant_profile_fec_tx.c answers bit 7 with broadcast.
 *
 * A node sends a page for which radiant_profile_sdm_reply_acked() is true
 * with the acknowledged-data call instead of broadcast, and reports its end
 * with radiant_profile_sdm_reply_result(). That slot ends with
 * EVENT_TRANSFER_TX_COMPLETED or _FAILED and NO EVENT_TX, so the node's page
 * pacing must load the next page on those two events as well.
 *
 * Returns 0; -ENOTSUP for a page this master does not serve (see
 * radiant_profile_sdm_request()) or another command type; -EINVAL for a body
 * that is not page 70 or has count 0x00.
 */
int radiant_profile_sdm_handle_request(struct radiant_profile_sdm *sdm, const uint8_t *body);

enum radiant_profile_slot_kind radiant_profile_sdm_next(struct radiant_profile_sdm *sdm, uint8_t *body);

/* True when the page the last radiant_profile_sdm_next() returned is an
 * acknowledged reply to page 70 (see radiant_profile_sdm_handle_request()). */
bool radiant_profile_sdm_reply_acked(const struct radiant_profile_sdm *sdm);

/*
 * The end of an acknowledged reply: true on EVENT_TRANSFER_TX_COMPLETED, false
 * on _FAILED or when the radio refused the acknowledged send (the node then
 * broadcasts the same page instead). A success ends a 0x80 request; every
 * other outcome changes nothing, the copy was already counted. Ignored when no
 * acknowledged reply is outstanding, so a request that arrived while one was in
 * flight is not cancelled by the old one's outcome. Same context as
 * radiant_profile_sdm_next().
 */
void radiant_profile_sdm_reply_result(struct radiant_profile_sdm *sdm, bool acknowledged);

uint32_t radiant_profile_sdm_messages(const struct radiant_profile_sdm *sdm);

/*
 * The status byte's battery field from now on: a RADIANT_PROFILE_SDM_BATTERY_*
 * code (radiant_battery_sdm() maps a runtime battery onto it). The use state
 * and the other standing fields are kept. Call from the context that drives
 * radiant_profile_sdm_next().
 */
void radiant_profile_sdm_set_battery(struct radiant_profile_sdm *sdm, uint8_t battery);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_SDM_H_ */
