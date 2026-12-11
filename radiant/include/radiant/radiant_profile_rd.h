/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_rd.h - ANT+ Running Dynamics, device type 0x1E.
 *
 * No cryptography here and no call to radiant_sec, matching radiant_profile_hr.h's
 * claim about itself. Unlike heart rate this profile has no compat client
 * attached: RadiANT's additive pages live in the 0x78 page space
 * (radiant_profile_compat.h) and this device type's page space is a different one -
 * see "The page numbers do not collide" below.
 *
 * Three rules of this profile that are easy to get subtly wrong:
 *   NO PAGE-CHANGE TOGGLE. Byte [0] is the whole page number, all eight bits.
 *   Heart rate 0x78 reserves bit 7 as a toggle; this profile does not, and a
 *   decoder that masked byte [0] with 0x7F out of habit would work by
 *   accident on pages 0x00/0x01/0x10/0x20/0x4A (all below 0x80) until the
 *   reserved range 33-63 is allocated.
 *
 *   EVERY METRIC IS A SPLIT FIXED-POINT FIELD WITH DIFFERENT FRACTION WIDTHS.
 *   Cadence: 5 bits, 1/32 strides/min. Vertical oscillation: 2 bits, 1/4 mm.
 *   Stance time: 2 bits, 1/4%. Ground contact balance and vertical ratio: 5
 *   bits, 1/32%. Ground contact time and step length: none. This module takes
 *   and returns every value already in its wire scale (struct
 *   radiant_profile_rd_metrics), so a caller converting from float does it once,
 *   visibly.
 *
 *   THE SPLIT FIELDS ARE NOT CONTIGUOUS OR ALL LITTLE-ENDIAN-ISH. Ground
 *   contact time: three low bits in byte [4] bits 5..7, eight high bits in
 *   byte [5]. Stance time's two fractional bits split low-bit-first across a
 *   byte boundary (byte [6] bit 7, byte [7] bit 0); ground contact balance's
 *   five do the same (byte [1] bit 7, byte [2] bits 0..3). Each is a place
 *   where a plausible reading is wrong by a factor of two only sometimes.
 *
 * The two channel configurations: a standalone RD pod is one channel, device
 * type 0x1E, RF 57 (2457 MHz), period 4096 (8 Hz), transmission type 5.
 *
 * An HR-RD strap is TWO channels. The heart-rate channel (device type 0x78,
 * period 8070) carries no running dynamics. Running dynamics ride a second
 * channel, device type 0x1E again but period 8070 and transmission type 1, on
 * one of four permitted RF indices rather than ANT+ 57. Two things point at
 * it: the display's page 74 (0x4A), sent as acknowledged data on the HRM
 * channel after pairing, names the RF index/type/period the strap should open
 * the RD channel on; and the strap then advertises where it went in HRM page
 * 0x04's manufacturer-specific byte [1] as an RF enumeration
 * (PROFILE_RD_RF_ENUM_*), so a receiver that didn't become session leader can
 * still find it. 0xFF there (radiant_profile_hr.c writes RADIANT_PROFILE_COMMON_INVALID_U8)
 * means "not an RD strap, do not interpret" - radiant_profile_rd_rf_enum_index()
 * returns 0 for that and for every value outside the enumeration alike.
 *
 * The page numbers do not collide with the RadiANT compat pages:
 * radiant_profile_compat.h allocates 0x70..0x72 in the HEART RATE page space; this
 * profile uses 0x00, 0x01, 0x10, 0x20 and 0x4A in the RUNNING DYNAMICS page
 * space (reserved ranges 2-15, 17-31, 33-63). Disjoint twice over - different
 * device types, no shared number - and the compat layer is not attached here.
 */

#ifndef RADIANT_PROFILE_RD_H_
#define RADIANT_PROFILE_RD_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_sched.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_PROFILE_RD_DEVICE_TYPE 0x1Eu

/*
 * The two channel periods, in counts of 1/32768 s. Unlike a page number, a
 * period has to match or the channel does not open at all.
 *
 *   4096   8 Hz      a standalone RD pod
 *   8070   ~4.06 Hz  the RD channel of an HR-RD strap, matching the rate of
 *                    the heart-rate channel it was opened from
 */
#define RADIANT_PROFILE_RD_PERIOD       4096u
#define RADIANT_PROFILE_RD_PERIOD_HR_RD 8070u

/* Transmission type. The spec fixes the LOW nibble and leaves the high nibble
 * to the optional 20-bit device-number extension, so these are the values a
 * sensor that does not extend its device number transmits. */
#define RADIANT_PROFILE_RD_TRANS_TYPE       0x05u
/* The document's value. Deployed straps (a Garmin HRM-Pro) and watches use
 * the heart-rate channel's type instead; apps/hrm_ble does the same
 * (docs/device-profiles.md 3.13). */
#define RADIANT_PROFILE_RD_TRANS_TYPE_HR_RD 0x01u

/* RF index for a standalone pod: 57, the ANT+ public frequency, spelled as an
 * offset from 2400 MHz exactly as ANT_PLUS_RF_FREQ is in tools/ant_pages.py. */
#define RADIANT_PROFILE_RD_RF_FREQ 57u

/*
 * The four RF indices an HR-RD strap's RD channel may use, and the enumeration
 * that names them on the wire.
 *
 * The enumeration is NOT sorted, and that is not a transcription error: code 3
 * is 2475 MHz, code 4 is 2461 MHz (table 5-4 and page 0x04 agree on the
 * ordering). Code 0 means the RD channel is not open.
 */
#define RADIANT_PROFILE_RD_RF_ENUM_INVALID 0u
#define RADIANT_PROFILE_RD_RF_ENUM_2403    1u
#define RADIANT_PROFILE_RD_RF_ENUM_2439    2u
#define RADIANT_PROFILE_RD_RF_ENUM_2475    3u
#define RADIANT_PROFILE_RD_RF_ENUM_2461    4u

#define RADIANT_PROFILE_RD_RF_2403 3u
#define RADIANT_PROFILE_RD_RF_2439 39u
#define RADIANT_PROFILE_RD_RF_2461 61u
#define RADIANT_PROFILE_RD_RF_2475 75u

/* The page numbers. 0x00 and 0x01 are the main pages; 0x10 and 0x20 come from
 * the display on the back channel; 0x4A rides the HRM channel, not this one. */
#define RADIANT_PROFILE_RD_PAGE_A              0x00u
#define RADIANT_PROFILE_RD_PAGE_B              0x01u
#define RADIANT_PROFILE_RD_PAGE_SPEED          0x10u
#define RADIANT_PROFILE_RD_PAGE_LEADER_REQUEST 0x20u
#define RADIANT_PROFILE_RD_PAGE_OPEN_CHANNEL   0x4Au

/*
 * Page 75 (0x4B), Close Session. Table 6-6 lists it ("transmitted from the
 * display to the sensor as an acknowledge message") but the document prints
 * no byte layout for it. A sensor here acts on byte [0] alone and reads
 * nothing else; RadiANT's own displays never send it - they end a session by
 * no longer pinging, which the sensor's 10 s timeout turns into the same
 * close.
 */
#define RADIANT_PROFILE_RD_PAGE_CLOSE_SESSION  0x4Bu

/*
 * Session timers, in milliseconds.
 *
 *   LEADER_TIMEOUT  standalone pod: drop a session leader not heard from for
 *                   this long (4.4.1.1: manufacturer's choice, "greater than
 *                   5 seconds"). The cfg default; init refuses <= 5000.
 *   FIRST_PING      HR-RD strap: after opening the RD channel, wait this long
 *                   for the leader's first page 0x10 (Fig 4-5: 30 s).
 *   PING            HR-RD strap: then close if no page 0x10 for this long
 *                   (Fig 4-5 and 4.2: 10 s).
 *   PING_INTERVAL   HR-RD display: the leader pings at 1 Hz (Fig 4-6).
 *   OPEN_WAIT       HR-RD display: after an acknowledged page 0x4A, how long
 *                   to wait for page 4 byte [1] to name a frequency before
 *                   sending it again. Ours, not the document's.
 *   OPEN_ROUND      HR-RD display: after a round of OPEN_CMD_TRIES failed
 *                   attempts, the pause before the next round. Ours.
 */
#define RADIANT_PROFILE_RD_LEADER_TIMEOUT_DEFAULT_MS 10000u
#define RADIANT_PROFILE_RD_LEADER_TIMEOUT_MIN_MS     5000u /* exclusive */
#define RADIANT_PROFILE_RD_SESSION_FIRST_PING_MS     30000u
#define RADIANT_PROFILE_RD_SESSION_PING_MS           10000u
#define RADIANT_PROFILE_RD_PING_INTERVAL_MS          1000u
#define RADIANT_PROFILE_RD_OPEN_WAIT_MS              5000u
#define RADIANT_PROFILE_RD_OPEN_ROUND_MS             30000u

/* Display attempts: page 0x4A (Fig 4-6 "retry if necessary", bounded here),
 * the page 70 request for page 0x4A (Fig 4-6 "number of requests > 3"), and
 * page 0x20 on a standalone pod. */
#define RADIANT_PROFILE_RD_OPEN_CMD_TRIES   3u
#define RADIANT_PROFILE_RD_REQUEST_4A_TRIES 3u
#define RADIANT_PROFILE_RD_LEADER_REQ_TRIES 3u

/* Page 70 copies sent for a request whose byte [5] is 0x80 ("until
 * acknowledged"). Replies on this profile are broadcast (6.10.1.2 tells
 * displays to ask for broadcast only), so "until acknowledged" cannot end on
 * an acknowledgement and is bounded instead. */
#define RADIANT_PROFILE_RD_REQUEST_UNTIL_ACK_COPIES 4u

/*
 * The invalid-value sentinels are ZERO for every measurement here, not the
 * 0xFF/0xFFFF the common pages use. A decoder reaching for the common
 * sentinel would read "no motion detected" as a real measurement.
 *
 * Step length and step count have NO invalid value: 0 mm is legitimate, and
 * step count is a rollover accumulator where 0 is one of its 128 values.
 */
#define RADIANT_PROFILE_RD_INVALID_CADENCE      0u
#define RADIANT_PROFILE_RD_INVALID_VERTICAL_OSC 0u
#define RADIANT_PROFILE_RD_INVALID_GCT          0u
#define RADIANT_PROFILE_RD_INVALID_STANCE       0u
#define RADIANT_PROFILE_RD_INVALID_BALANCE      0u

/* Percentage fields reserve 101..127, so a sensor clamping a computed
 * percentage must clamp to 100, not the field maximum. */
#define RADIANT_PROFILE_RD_PERCENT_RESERVED_MIN 101u

/* Session leader. 0 means "no leader assigned"; an HR-RD strap always reports
 * 0xFFFF, since session leadership is negotiated on its HRM channel with page
 * 74 instead. */
#define RADIANT_PROFILE_RD_LEADER_NONE  0x0000u
#define RADIANT_PROFILE_RD_LEADER_HR_RD 0xFFFFu

/* Page 16's two sentinels, which are NOT the same width: the integer part is a
 * 4-bit field whose invalid value is 0x0F, and the fraction is an 8-bit field
 * whose invalid value is 0xFF. */
#define RADIANT_PROFILE_RD_SPEED_INVALID_INT  0x0Fu
#define RADIANT_PROFILE_RD_SPEED_INVALID_FRAC 0xFFu

/* The wire scales, one per fractional field, so a caller converting from
 * physical units names the multiplier from here. */
#define RADIANT_PROFILE_RD_CADENCE_PER_STRIDE_MIN 32u /* 1/32 strides/min */
#define RADIANT_PROFILE_RD_VERT_OSC_PER_MM        4u  /* 1/4 mm */
#define RADIANT_PROFILE_RD_STANCE_PER_PERCENT     4u  /* 1/4 % */
#define RADIANT_PROFILE_RD_BALANCE_PER_PERCENT    32u /* 1/32 % */
#define RADIANT_PROFILE_RD_VERT_RATIO_PER_PERCENT 32u /* 1/32 % */
#define RADIANT_PROFILE_RD_SPEED_PER_MPS          256u /* 1/256 m/s */

/* Field maxima, in the wire scale above. Each is the width of the packed field
 * and not a physical limit: 13 bits of quarter-millimetres is 2047.75 mm. */
#define RADIANT_PROFILE_RD_CADENCE_MAX   8191u /* 13 bits: 8 integer + 5 fractional */
#define RADIANT_PROFILE_RD_VERT_OSC_MAX  8191u /* 13 bits: 11 integer + 2 fractional */
#define RADIANT_PROFILE_RD_GCT_MAX       2047u /* 11 bits, whole milliseconds */
#define RADIANT_PROFILE_RD_STANCE_MAX    511u  /* 9 bits: 7 integer + 2 fractional */
#define RADIANT_PROFILE_RD_BALANCE_MAX   4095u /* 12 bits: 7 integer + 5 fractional */
#define RADIANT_PROFILE_RD_STEP_LEN_MAX  8191u /* 13 bits, whole millimetres */
#define RADIANT_PROFILE_RD_STEP_COUNT_MAX 127u /* 7 bits, and it is MEANT to roll over */
#define RADIANT_PROFILE_RD_SPEED_MAX     4095u /* 12 bits: 4 integer + 8 fractional */

/*
 * One sensor's running dynamics, every value in its wire scale rather than SI
 * or float: four fractional widths in one profile is four chances to apply
 * the wrong multiplier, so the conversion is the caller's to do once.
 */
struct radiant_profile_rd_metrics {
	uint16_t cadence_32;      /* strides/min * 32; 0 = invalid/no motion */
	uint16_t vert_osc_quarter_mm; /* mm * 4; 0 = invalid/no motion */
	uint16_t gct_ms;          /* whole ms; 0 = invalid/no motion */
	uint16_t stance_quarter;  /* % * 4; 0 = invalid/no motion */
	uint8_t  step_count;      /* rollover accumulator, 7 bits */

	uint16_t balance_32;      /* % * 32, left foot's share; 0 = invalid */
	uint16_t vert_ratio_32;   /* % * 32 */
	uint16_t step_length_mm;  /* whole mm */

	bool walking;             /* false = running */
	bool upside_down;         /* module orientation; triggers a display warning */
};

/* Everything about the node that does not change per step. */
struct radiant_profile_rd_cfg {
	/* Common pages 80 and 81, and page 82 when the node has a battery. */
	struct radiant_profile_common_id id;

	/* True for the RD channel of an HR-RD strap, false for a standalone
	 * pod. Follows: session-leader reports 0xFFFF rather than a negotiated
	 * id, the bidirectional-support bit is unused, and page 0x20 is not
	 * part of this channel's conversation. Period and transmission type
	 * are the caller's to set - nothing here opens a channel. */
	bool hr_rd;

	/* Page 0x00 byte [2] bit 6, the bidirectional-support flag (MD_RD_002):
	 * this pod takes page 0x20 and page 0x10. Forced false when hr_rd -
	 * the field is "only used for Running Dynamics". */
	bool bidirectional;

	/* Standalone pod: drop a session leader not heard from for this long.
	 * 0 = RADIANT_PROFILE_RD_LEADER_TIMEOUT_DEFAULT_MS; 1..5000 is refused
	 * by init (4.4.1.1 requires more than 5 s). Unused when hr_rd. */
	uint32_t leader_timeout_ms;

	/* Common page 88's FIT body_location, served on request only and only
	 * when have_location is set. A flag rather than a sentinel: a
	 * zero-initialised cfg must not claim location 0 (FIT left_leg). */
	bool    have_location;
	uint8_t location;

	/* Page 82 every N data slots; 0 means never. */
	uint16_t common_82_every;
	struct radiant_profile_common_battery battery;
};

struct radiant_profile_rd {
	struct radiant_profile_rd_cfg cfg;
	struct radiant_profile_sched  sched;

	struct radiant_profile_rd_metrics m;

	/* 0 until a display claims leadership with page 0x20, and forced to
	 * RADIANT_PROFILE_RD_LEADER_HR_RD for an HR-RD strap. */
	uint16_t session_leader;

	/* The display's speed, as page 0x10 last reported it, in 1/256 m/s.
	 * RADIANT_PROFILE_RD_SPEED_INVALID means nothing has been heard. */
	uint16_t leader_speed_256;
	bool     have_leader_speed;

	/* When the leader was last heard (page 0x20 or 0x10), for the
	 * standalone leader timeout. Compared by unsigned difference, so a
	 * wrapping millisecond clock is fine. */
	uint32_t leader_seen_ms;

	/* One pending page 70 request: the page and the copies still owed.
	 * A new request replaces it whole. */
	uint8_t on_request_page;
	uint8_t on_request_left;

	uint8_t rotation[2];
};

/*
 * The page encoders. Pure and public: tools/test_ant_pages.py compares per
 * page, so a failure names the page and field, not a stream offset. Each
 * writes eight bytes and returns 0, or -EINVAL.
 */

/* Page 0x00. Values above their field width are REJECTED with -EINVAL rather
 * than masked: a masked cadence is a plausible number no receiver can tell
 * was truncated. */
int radiant_profile_rd_encode_a(const struct radiant_profile_rd_metrics *m, bool bidirectional,
			uint8_t *out);

/* Page 0x01. `session_leader` is the id to report; RADIANT_PROFILE_RD_LEADER_HR_RD on
 * an HR-RD strap and RADIANT_PROFILE_RD_LEADER_NONE when no display has claimed it. */
int radiant_profile_rd_encode_b(const struct radiant_profile_rd_metrics *m,
			uint16_t session_leader, uint8_t *out);

/* Page 0x10, built by the DISPLAY and sent on the back channel. `speed_256` is
 * 1/256 m/s; pass RADIANT_PROFILE_RD_SPEED_INVALID to report no speed. */
#define RADIANT_PROFILE_RD_SPEED_INVALID 0xFFFFu
int radiant_profile_rd_encode_speed(uint16_t speed_256, uint8_t *out);

/* Page 0x20, built by the DISPLAY, sent as an acknowledged message to claim
 * session leadership. -EINVAL on RADIANT_PROFILE_RD_LEADER_NONE, which the document
 * requires a manufacturer to verify is never transmitted. */
int radiant_profile_rd_encode_leader_request(uint16_t leader_id, uint8_t *out);

/*
 * Page 0x4A, built by the DISPLAY and sent on the HEART-RATE channel, not this
 * one. `rf_freq` is the RF index itself (3, 39, 61 or 75 - not the enumeration
 * that HRM page 0x04 carries), and `period` must be RADIANT_PROFILE_RD_PERIOD_HR_RD.
 * -EINVAL for any other frequency or period, because a strap that opened its RD
 * channel somewhere the display is not listening is indistinguishable from a
 * strap with no running dynamics at all.
 */
int radiant_profile_rd_encode_open_channel(uint32_t leader_id_24, uint8_t rf_freq,
				   uint16_t period, uint8_t *out);

/*
 * The page decoders. One decoder used by both the bridge adapter and the
 * tests is one implementation of each split; two would be two.
 */

/* Fills `m` from a page 0x00 body and, if `bidirectional` is non-NULL, reports
 * the bidirectional-support bit. -EINVAL if byte [0] is not 0x00. Fields the
 * sensor marked invalid arrive as 0, the same sentinel the encoder takes, so
 * a decode/encode round trip of an all-invalid page is exact. */
int radiant_profile_rd_decode_a(const uint8_t *body, struct radiant_profile_rd_metrics *m,
			bool *bidirectional);

/* Fills the page 0x01 half of `m` and, if non-NULL, `session_leader`. The
 * struct's page 0x00 members are left alone rather than zeroed, so a caller
 * may decode pages 0x00 and 0x01 into one struct in either order. -EINVAL if
 * byte [0] is not 0x01. */
int radiant_profile_rd_decode_b(const uint8_t *body, struct radiant_profile_rd_metrics *m,
			uint16_t *session_leader);

/* *speed_256 is RADIANT_PROFILE_RD_SPEED_INVALID when either half of the field carries
 * its own sentinel - the two halves have different ones and either alone
 * invalidates the value. */
int radiant_profile_rd_decode_speed(const uint8_t *body, uint16_t *speed_256);

int radiant_profile_rd_decode_leader_request(const uint8_t *body, uint16_t *leader_id);

int radiant_profile_rd_decode_open_channel(const uint8_t *body, uint32_t *leader_id_24,
				   uint8_t *rf_freq, uint16_t *period);

/* The HR-RD linkage. */

/*
 * The RF index an HRM page 0x04 byte [1] enumeration names, or 0 for "this is
 * not an RD strap". Returned for RADIANT_PROFILE_RD_RF_ENUM_INVALID and for every
 * value outside the enumeration alike, so "do not interpret" is the default
 * rather than something a caller has to remember.
 */
uint8_t radiant_profile_rd_rf_enum_index(uint8_t rf_enum);

/* The inverse, for a strap filling in its own page 0x04: the enumeration code
 * for an RF index, or RADIANT_PROFILE_RD_RF_ENUM_INVALID if the index is not one of the
 * four permitted ones. */
uint8_t radiant_profile_rd_rf_index_enum(uint8_t rf_freq);

/* The master. */

int radiant_profile_rd_init(struct radiant_profile_rd *rd, const struct radiant_profile_rd_cfg *cfg);

/* Replace the metrics the next page will report. Copied, not referenced: a body
 * is built at the instant it goes out. */
void radiant_profile_rd_set_metrics(struct radiant_profile_rd *rd,
			    const struct radiant_profile_rd_metrics *m);

/* Advance the step-count accumulator by `steps`, wrapping at 128 - which is
 * what the 7-bit field does and what a display differencing two readings
 * expects. */
void radiant_profile_rd_add_steps(struct radiant_profile_rd *rd, uint8_t steps);

/*
 * A display claimed session leadership with page 0x20, heard at `now_ms`.
 *
 * Returns 0 if accepted, -EBUSY if a different display already holds it (a
 * sensor with a leader does not change leader on request), -EINVAL on an id
 * of 0 or an HR-RD strap (leader negotiated via page 74 instead). The same
 * leader asking again is accepted and refreshes its timer.
 */
int radiant_profile_rd_claim_leader(struct radiant_profile_rd *rd, uint16_t leader_id,
				    uint32_t now_ms);

/* The display's speed from a page 0x10 on the back channel, heard at
 * `now_ms`. On a standalone pod with a leader it also refreshes the
 * leader's timer: page 0x10 is how a leader stays one. */
int radiant_profile_rd_apply_speed(struct radiant_profile_rd *rd, const uint8_t *body,
				   uint32_t now_ms);

/*
 * The standalone pod's session-leader timeout (MD_RD_003/004). Call at least
 * once a second. When the leader has not been heard from for
 * cfg.leader_timeout_ms, the leader goes back to NONE and the leader's speed
 * is forgotten. Returns true on the call that released a leader. Does nothing
 * on an HR-RD strap, whose session lives in struct radiant_profile_rd_session.
 */
bool radiant_profile_rd_tick(struct radiant_profile_rd *rd, uint32_t now_ms);

/*
 * Page 70 for this master: queue `count` broadcast copies of `page` (0 is
 * taken as 1). Served: 0x50, 0x51, 0x52 when cfg.common_82_every is set, and
 * 0x58 when cfg.have_location is set. -ENOTSUP for anything else, -EINVAL for a
 * null rd. The copies replace main pages one for one, so the rotation's
 * two-page alternation skips a page per copy.
 */
int radiant_profile_rd_request(struct radiant_profile_rd *rd, uint8_t page, uint8_t count);

/* The same from a page 70 body as heard on the channel. Bit 7 (acknowledged
 * reply) is not honoured - see RADIANT_PROFILE_RD_REQUEST_UNTIL_ACK_COPIES.
 * Errors are radiant_profile_common_decode_70()'s and _request()'s. */
int radiant_profile_rd_handle_request(struct radiant_profile_rd *rd, const uint8_t *body);

/*
 * Fill `body` with the next message and say what it was.
 *
 * The rotation is pages 0x00 and 0x01 alternating - the document's "~2 Hz
 * each" at 8 Hz. Common pages 80/81 arrive on radiant_profile_sched.c's own
 * 119/120-of-121 cadence, inside this profile's "at least once every 260
 * messages".
 */
enum radiant_profile_slot_kind radiant_profile_rd_next(struct radiant_profile_rd *rd, uint8_t *body);

/*
 * Page 82 from now on carries `b` (copied). The runtime path for a battery
 * that changes: radiant_battery_ant82() fills `b` from <radiant/radiant_battery.h>.
 * cfg.battery is only the value at init. Call from the context that drives
 * radiant_profile_rd_next(). Page 82 is on the air only when the master has it
 * in its schedule (common_82_every, or the profile's own rotation).
 */
void radiant_profile_rd_set_battery(struct radiant_profile_rd *rd,
				  const struct radiant_profile_common_battery *b);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_RD_H_ */
