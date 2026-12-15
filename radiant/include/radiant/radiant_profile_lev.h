/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_lev.h - ANT+ Light Electric Vehicle, device type 0x14.
 *
 * Page codecs for 0x01, 0x02, 0x22, 0x03, 0x04, 0x05, 0x10, the request
 * page 0x46 and RadiANT's provisional, optional e-bike page 0xFB, the travel-mode mapping of Table 6-1, and both ends of the link:
 *
 *  - the LEV (master): the 4-page rotation, the common pair every 20th
 *    channel period, page 2 at least every 120 messages when page 34 stands
 *    in for it, request replies that restart the rotation, and the receive
 *    side - page 16 from the display, page 70, the display's common pages;
 *  - the display (slave): a view of the LEV assembled from every page it
 *    sends, and the display's own transmit side - its first common page on
 *    detecting the LEV, one about every 20th received message after that,
 *    and page 16 and page 70 as acknowledged messages with a bounded retry.
 *
 * Fields are in wire scale; the caller converts. The LEV side never acts on
 * a display command itself: radiant_profile_lev_rx() hands the decoded page
 * 16 back, the application drives the vehicle, and the outcome reaches the
 * air through the next set_page1()/set_page3() - which is how the profile
 * reports a refused command too (the unchanged state, maybe an error code).
 * The wheel circumference in page 16 is no different: it never reaches page
 * 5 on receipt, and only set_page5() changes what page 5 reports.
 */

#ifndef RADIANT_PROFILE_LEV_H_
#define RADIANT_PROFILE_LEV_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_sched.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_PROFILE_LEV_DEVICE_TYPE       0x14u
#define RADIANT_PROFILE_LEV_PERIOD            8192u /* 4 Hz */
#define RADIANT_PROFILE_LEV_RF_FREQ           57u
#define RADIANT_PROFILE_LEV_TRANS_TYPE        0x05u
#define RADIANT_PROFILE_LEV_TRANS_TYPE_SEARCH 0x00u

#define RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_1   0x01u
#define RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE   0x02u
#define RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_2   0x03u
#define RADIANT_PROFILE_LEV_PAGE_BATTERY          0x04u
#define RADIANT_PROFILE_LEV_PAGE_CAPABILITIES     0x05u
#define RADIANT_PROFILE_LEV_PAGE_DISPLAY          0x10u
#define RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE_2 0x22u /* 34: fuel instead of range */
#define RADIANT_PROFILE_LEV_PAGE_REQUEST          0x46u /* common page 70 */
#define RADIANT_PROFILE_LEV_PAGE_EBIKE            0xFBu /* RadiANT, provisional */

/* Wire scales. */
#define RADIANT_PROFILE_LEV_SPEED_PER_KMH    10u  /* 0.1 km/h */
#define RADIANT_PROFILE_LEV_ODOMETER_PER_KM  100u /* 0.01 km */
#define RADIANT_PROFILE_LEV_FUEL_PER_WH_KM   10u  /* 0.1 Wh/km */
#define RADIANT_PROFILE_LEV_VOLTAGE_PER_V    4u   /* 0.25 V */
#define RADIANT_PROFILE_LEV_CHARGE_DIST_PER_KM 10u /* 0.1 km */

/* Field maxima. */
#define RADIANT_PROFILE_LEV_SPEED_MAX       4095u
#define RADIANT_PROFILE_LEV_ODOMETER_MAX    0xFFFFFFu
#define RADIANT_PROFILE_LEV_RANGE_MAX       4095u
#define RADIANT_PROFILE_LEV_FUEL_MAX        4095u
#define RADIANT_PROFILE_LEV_CYCLES_MAX      4095u
#define RADIANT_PROFILE_LEV_WHEEL_MAX       4095u
#define RADIANT_PROFILE_LEV_PERCENT_MAX     100u

/* Sentinels. Zero means "unknown" for every optional numeric field; % assist
 * and the display page's travel mode are the two that use 0xFF instead. */
#define RADIANT_PROFILE_LEV_TEMPERATURE_UNKNOWN 0x00u
#define RADIANT_PROFILE_LEV_RANGE_UNKNOWN       0u
#define RADIANT_PROFILE_LEV_FUEL_UNKNOWN        0u
#define RADIANT_PROFILE_LEV_CYCLES_UNKNOWN      0u
#define RADIANT_PROFILE_LEV_VOLTAGE_UNKNOWN     0u
#define RADIANT_PROFILE_LEV_CHARGE_DIST_UNKNOWN 0u
#define RADIANT_PROFILE_LEV_WHEEL_UNKNOWN       0u
#define RADIANT_PROFILE_LEV_ASSIST_PCT_UNKNOWN  0xFFu
#define RADIANT_PROFILE_LEV_TRAVEL_MODE_UNSET   0xFFu
/* Page 16's wheel circumference when the display does not set it. The
 * table's special-value cell says 0xFF, the field text says 0xFFF; the field
 * is 12 bits wide, so 0xFFF is the only reading that cannot also be a real
 * circumference (0x0FF would be 255 mm). Page 5 is never given either. */
#define RADIANT_PROFILE_LEV_WHEEL_NOT_SET       0xFFFu

/* Reserved bits that must be zero. An encoder refuses a value that sets one:
 * a caller passing a packed byte it built by hand is the likely culprit, and
 * the wire must not carry it. Decoders pass them through. */
#define RADIANT_PROFILE_LEV_TRAVEL_MODE_RESERVED 0xC0u /* Table 5-4, 5-13 */
#define RADIANT_PROFILE_LEV_SYSTEM_RESERVED      0xE0u /* Table 5-5 */
#define RADIANT_PROFILE_LEV_COMMAND_RESERVED     0xFC00u /* Table 5-15 */
#define RADIANT_PROFILE_LEV_TEMP_LEVEL_RESERVED  6u /* levels 6 and 7 */

/* Error codes, byte [5] of page 1. 5..15 reserved, 16..255 manufacturer. */
#define RADIANT_PROFILE_LEV_ERROR_NONE          0u
#define RADIANT_PROFILE_LEV_ERROR_BATTERY       1u
#define RADIANT_PROFILE_LEV_ERROR_DRIVE_TRAIN   2u
#define RADIANT_PROFILE_LEV_ERROR_BATTERY_EOL   3u
#define RADIANT_PROFILE_LEV_ERROR_OVERHEATING   4u
#define RADIANT_PROFILE_LEV_ERROR_MFG_FIRST     16u

/* Temperature levels, Table 5-3. */
#define RADIANT_PROFILE_LEV_TEMP_UNKNOWN   0u
#define RADIANT_PROFILE_LEV_TEMP_COLD      1u
#define RADIANT_PROFILE_LEV_TEMP_COLD_WARM 2u
#define RADIANT_PROFILE_LEV_TEMP_WARM      3u
#define RADIANT_PROFILE_LEV_TEMP_WARM_HOT  4u
#define RADIANT_PROFILE_LEV_TEMP_HOT       5u

/* Travel-mode and capability levels are 0..7 in both halves. */
#define RADIANT_PROFILE_LEV_LEVEL_MAX 7u

/* Gear state, Table 5-6. */
#define RADIANT_PROFILE_LEV_GEAR_NONE     0u
#define RADIANT_PROFILE_LEV_REAR_GEAR_MAX 15u
#define RADIANT_PROFILE_LEV_FRONT_GEAR_MAX 3u

/* Page 3 byte [1] bit 7. */
#define RADIANT_PROFILE_LEV_SOC_EMPTY_WARNING 0x80u

/* Display command bits, page 16 bytes [4..5] as a little-endian u16. */
#define RADIANT_PROFILE_LEV_CMD_TURN_RIGHT 0x0001u
#define RADIANT_PROFILE_LEV_CMD_TURN_LEFT  0x0002u
#define RADIANT_PROFILE_LEV_CMD_HIGH_BEAM  0x0004u
#define RADIANT_PROFILE_LEV_CMD_LIGHT_ON   0x0008u

/* System state bits, byte [3] of pages 1 and 3. */
#define RADIANT_PROFILE_LEV_SYS_TURN_RIGHT 0x01u
#define RADIANT_PROFILE_LEV_SYS_TURN_LEFT  0x02u
#define RADIANT_PROFILE_LEV_SYS_HIGH_BEAM  0x04u
#define RADIANT_PROFILE_LEV_SYS_LIGHT_ON   0x08u
#define RADIANT_PROFILE_LEV_SYS_THROTTLE   0x10u

/* Request page byte [5]: bits 6..0 count, bit 7 acknowledged if possible. */
#define RADIANT_PROFILE_LEV_REQUEST_ACK_BIT    0x80u
#define RADIANT_PROFILE_LEV_REQUEST_COUNT_MAX  4u
#define RADIANT_PROFILE_LEV_REQUEST_CMD_PAGE   0x01u
#define RADIANT_PROFILE_LEV_REQUEST_CMD_ANTFS  0x02u

/*
 * Page 0xFB, RadiANT e-bike status: PROVISIONAL, no e-bike has verified it and
 * the bytes may change (docs/device-profiles.md 3.6). A manufacturer page
 * number is not unique, so the marker and version decide whether it is ours.
 */
#define RADIANT_PROFILE_LEV_EBIKE_MARKER  0x52u
#define RADIANT_PROFILE_LEV_EBIKE_VERSION 1u

#define RADIANT_PROFILE_LEV_CHARGER_UNKNOWN      0u /* or unsupported */
#define RADIANT_PROFILE_LEV_CHARGER_DISCONNECTED 1u
#define RADIANT_PROFILE_LEV_CHARGER_CONNECTED    2u /* not, or not known to be, charging */
#define RADIANT_PROFILE_LEV_CHARGER_CHARGING     3u

#define RADIANT_PROFILE_LEV_WALK_UNKNOWN  0u /* or unsupported */
#define RADIANT_PROFILE_LEV_WALK_INACTIVE 1u
#define RADIANT_PROFILE_LEV_WALK_ACTIVE   2u

#define RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN INT16_MIN /* 0x8000 */
#define RADIANT_PROFILE_LEV_MOTOR_W_MIN     (-32765)  /* 0x8003; 0x8001 and 0x8002 are sentinels */
#define RADIANT_PROFILE_LEV_MOTOR_ENERGY_J  10        /* joules per count */

/* Cadence. A common page every 20th channel period (19 others between two
 * of them, Figure 5-2); page 2 at least once every 120 messages when page 34
 * is used in its place. Both are gaps between two transmissions, counted in
 * channel periods - the off-by-one that once made them 24 and 124. */
#define RADIANT_PROFILE_LEV_COMMON_EVERY   20u
#define RADIANT_PROFILE_LEV_PAGE_2_EVERY   120u
#define RADIANT_PROFILE_LEV_ROTATION_SLOTS 4u

/* The display sends a common page about every 20th channel period too, and
 * counts received messages to do it (footnote 1 of section 5.3: a missed
 * message moves the page to the next one that arrives). */
#define RADIANT_PROFILE_LEV_DISP_COMMON_EVERY 20u

/* How many times the display re-sends an acknowledged page the LEV did not
 * acknowledge, before giving up and reporting it. */
#define RADIANT_PROFILE_LEV_DISP_RETRIES 3u

/* ── Bit-field pack/unpack ──────────────────────────────────────────────── */

uint8_t radiant_profile_lev_pack_temperature(bool motor_alert, uint8_t motor_level,
				     bool battery_alert, uint8_t battery_level);
void radiant_profile_lev_unpack_temperature(uint8_t raw, bool *motor_alert,
				    uint8_t *motor_level, bool *battery_alert,
				    uint8_t *battery_level);

uint8_t radiant_profile_lev_pack_travel_mode(uint8_t assist, uint8_t regen);
void radiant_profile_lev_unpack_travel_mode(uint8_t raw, uint8_t *assist,
				    uint8_t *regen);

uint8_t radiant_profile_lev_pack_gear(bool gears_exist, bool manual, uint8_t rear,
			      uint8_t front);
void radiant_profile_lev_unpack_gear(uint8_t raw, bool *gears_exist, bool *manual,
			     uint8_t *rear, uint8_t *front);

/* Page 5 byte [2] and page 16's gear/light command field. */
uint8_t radiant_profile_lev_pack_modes_supported(uint8_t assist, uint8_t regen);
void radiant_profile_lev_unpack_modes_supported(uint8_t raw, uint8_t *assist,
					uint8_t *regen);

uint16_t radiant_profile_lev_pack_command(uint8_t rear, uint8_t front, uint16_t flags);
void radiant_profile_lev_unpack_command(uint16_t raw, uint8_t *rear, uint8_t *front,
				uint16_t *flags);

/* ── Travel-mode mapping, Table 6-1 ─────────────────────────────────────── */

/* The mode number a device supporting `n_supported` modes should send for its
 * `index`-th setting (0-based, least first). */
int radiant_profile_lev_mode_setting(uint8_t n_supported, uint8_t index, uint8_t *mode);

/* The inverse: which of `n_supported` settings a received mode 1..7 falls in. */
int radiant_profile_lev_mode_group(uint8_t n_supported, uint8_t mode, uint8_t *index);

/* ── Pages ──────────────────────────────────────────────────────────────── */

struct radiant_profile_lev_page1 {
	uint8_t  temperature; /* packed, 0 = unknown */
	uint8_t  travel_mode; /* packed */
	uint8_t  system;      /* PROFILE_LEV_SYS_* */
	uint8_t  gear;        /* packed */
	uint8_t  error;
	uint16_t speed;       /* 0.1 km/h, 12 bits */
};

struct radiant_profile_lev_page2 {
	uint32_t odometer;    /* 0.01 km, u24 accumulator */
	uint16_t range_km;    /* 12 bits; 0 = unknown */
	uint16_t speed;
};

/* Page 34: page 2 with fuel consumption where the range is. */
struct radiant_profile_lev_page34 {
	uint32_t odometer;
	uint16_t fuel;        /* 0.1 Wh/km, 12 bits; 0 = unknown */
	uint16_t speed;
};

struct radiant_profile_lev_page3 {
	uint8_t  soc_pct;       /* 0..100 */
	bool     battery_empty; /* the byte's bit 7 */
	uint8_t  travel_mode;
	uint8_t  system;
	uint8_t  gear;
	uint8_t  assist_pct;    /* 0..100, or 0xFF */
	uint16_t speed;
};

struct radiant_profile_lev_page4 {
	uint16_t charge_cycles;   /* 12 bits; 0 = unknown */
	uint16_t fuel;            /* 0.1 Wh/km, 12 bits; 0 = unknown */
	uint8_t  voltage_quarter; /* 0.25 V; 0 = unknown */
	uint16_t charge_distance; /* 0.1 km; 0 = unknown */
};

struct radiant_profile_lev_page5 {
	uint8_t  modes_supported; /* packed */
	uint16_t wheel_mm;        /* 12 bits; 0 = unknown */
};

/* Page 0xFB. motor_w is mechanical, negative while regenerating. The energy
 * accumulator is its running sum, so it can count down. It means nothing
 * while motor_w is MOTOR_W_UNKNOWN. */
struct radiant_profile_lev_ebike {
	uint8_t  charger;      /* RADIANT_PROFILE_LEV_CHARGER_* */
	uint8_t  walk_assist;  /* RADIANT_PROFILE_LEV_WALK_* */
	int16_t  motor_w;      /* 1 W, or RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN */
	uint16_t motor_energy; /* 10 J, wraps */
};

struct radiant_profile_lev_display {
	uint16_t wheel_mm;        /* 12 bits; 0xFFF = not set */
	uint8_t  travel_mode;     /* packed, or 0xFF */
	uint16_t command;         /* packed */
	uint16_t manufacturer_id; /* the display's */
};

struct radiant_profile_lev_request {
	uint8_t transmit_response; /* count in bits 6..0, ack in bit 7 */
	uint8_t page;
	uint8_t command_type;
};

/* Each encoder writes eight bytes and returns 0, or -EINVAL for a null
 * argument, a field wider than its wire field, a reserved bit set (the
 * *_RESERVED masks above) or a reserved temperature level. Each decoder
 * returns -EINVAL if byte [0] is not its own page number. The request
 * encoder is the generic page 70; radiant_profile_lev_disp_request() adds
 * the LEV's own limits on top. */
int radiant_profile_lev_encode_page1(const struct radiant_profile_lev_page1 *p, uint8_t *out);
int radiant_profile_lev_decode_page1(const uint8_t *body, struct radiant_profile_lev_page1 *p);

int radiant_profile_lev_encode_page2(const struct radiant_profile_lev_page2 *p, uint8_t *out);
int radiant_profile_lev_decode_page2(const uint8_t *body, struct radiant_profile_lev_page2 *p);

int radiant_profile_lev_encode_page34(const struct radiant_profile_lev_page34 *p, uint8_t *out);
int radiant_profile_lev_decode_page34(const uint8_t *body, struct radiant_profile_lev_page34 *p);

int radiant_profile_lev_encode_page3(const struct radiant_profile_lev_page3 *p, uint8_t *out);
int radiant_profile_lev_decode_page3(const uint8_t *body, struct radiant_profile_lev_page3 *p);

int radiant_profile_lev_encode_page4(const struct radiant_profile_lev_page4 *p, uint8_t *out);
int radiant_profile_lev_decode_page4(const uint8_t *body, struct radiant_profile_lev_page4 *p);

int radiant_profile_lev_encode_page5(const struct radiant_profile_lev_page5 *p, uint8_t *out);
int radiant_profile_lev_decode_page5(const uint8_t *body, struct radiant_profile_lev_page5 *p);

/* Page 0xFB. The encoder also refuses a motor_w below MOTOR_W_MIN other than
 * MOTOR_W_UNKNOWN. The decoder returns -ENOTSUP, *p untouched, for a 0xFB that
 * is not this page (another manufacturer's, or another version), reads 0x8001
 * and 0x8002 as MOTOR_W_UNKNOWN and walk assist 3 as unknown, and ignores the
 * reserved bits. */
int radiant_profile_lev_encode_ebike(const struct radiant_profile_lev_ebike *p, uint8_t *out);
int radiant_profile_lev_decode_ebike(const uint8_t *body, struct radiant_profile_lev_ebike *p);

/*
 * Joules between two motor_energy readings, negative for net regeneration.
 * Divide by the time between them for the average motor power. Neither reading
 * may come from a page whose motor_w is MOTOR_W_UNKNOWN: the decoder hands
 * over whatever the bytes held. docs/device-profiles.md 3.6 says when a
 * receiver must drop its baseline - a restarted LEV is the case that matters.
 */
int32_t radiant_profile_lev_motor_energy_delta_j(uint16_t now, uint16_t before);

int radiant_profile_lev_encode_display(const struct radiant_profile_lev_display *d,
			       uint8_t *out);
int radiant_profile_lev_decode_display(const uint8_t *body,
			       struct radiant_profile_lev_display *d);

int radiant_profile_lev_encode_request(const struct radiant_profile_lev_request *r,
			       uint8_t *out);
int radiant_profile_lev_decode_request(const uint8_t *body,
			       struct radiant_profile_lev_request *r);

/* ── The master ─────────────────────────────────────────────────────────── */

struct radiant_profile_lev_cfg {
	struct radiant_profile_common_id id;

	/* Send page 34 in the second rotation slot, dropping to page 2 once
	 * every RADIANT_PROFILE_LEV_PAGE_2_EVERY messages. */
	bool use_page_34;

	/* Include page 4 in the fourth slot, alternating with page 5. */
	bool send_page_4;

	/* Include page 0xFB (provisional) in every second fourth slot that no
	 * common page takes; page 5, or 4 and 5, keep the others. Off by
	 * default: the rotation is then the ANT+ one alone. */
	bool send_ebike;
};

struct radiant_profile_lev {
	struct radiant_profile_lev_cfg cfg;
	struct radiant_profile_sched   sched;

	struct radiant_profile_lev_page1  page1;
	struct radiant_profile_lev_page2  page2;
	struct radiant_profile_lev_page34 page34;
	struct radiant_profile_lev_page3  page3;
	struct radiant_profile_lev_page4  page4;
	struct radiant_profile_lev_page5  page5;
	struct radiant_profile_lev_ebike  ebike;

	uint32_t messages;
	uint8_t  slot;          /* 0..3 within the rotation */
	uint16_t since_common;
	uint16_t since_page_2;
	bool     common_81_next;
	bool     page_5_next;
	bool     ebike_next;

	uint8_t request_page;
	uint8_t request_left;

	uint8_t rotation[1];
};

int radiant_profile_lev_init(struct radiant_profile_lev *lev,
		     const struct radiant_profile_lev_cfg *cfg);

void radiant_profile_lev_set_page1(struct radiant_profile_lev *lev,
			   const struct radiant_profile_lev_page1 *p);
void radiant_profile_lev_set_page2(struct radiant_profile_lev *lev,
			   const struct radiant_profile_lev_page2 *p);
void radiant_profile_lev_set_page34(struct radiant_profile_lev *lev,
			    const struct radiant_profile_lev_page34 *p);
void radiant_profile_lev_set_page3(struct radiant_profile_lev *lev,
			   const struct radiant_profile_lev_page3 *p);
void radiant_profile_lev_set_page4(struct radiant_profile_lev *lev,
			   const struct radiant_profile_lev_page4 *p);
void radiant_profile_lev_set_page5(struct radiant_profile_lev *lev,
			   const struct radiant_profile_lev_page5 *p);
/* Unlike the setters above, refuses what the encoder would (-EINVAL, the old
 * value stays): a page that cannot be encoded stops the rotation, and an
 * optional page must never take the ANT+ ones down with it. Call it right
 * before radiant_profile_lev_next(), so the energy is current when it goes. */
int radiant_profile_lev_set_ebike(struct radiant_profile_lev *lev,
			  const struct radiant_profile_lev_ebike *p);

/* Arm an on-request reply: the page goes out on the next slot, `count` times
 * (clamped to RADIANT_PROFILE_LEV_REQUEST_COUNT_MAX), and the rotation then restarts
 * at page 1. -ENOTSUP for a page this master does not send. */
int radiant_profile_lev_request(struct radiant_profile_lev *lev, uint8_t page, uint8_t count);

/* The same, from a received common page 70 body. */
int radiant_profile_lev_apply_request(struct radiant_profile_lev *lev, const uint8_t *body);

/* Fill `body` with the next message and say what it was. */
enum radiant_profile_slot_kind radiant_profile_lev_next(struct radiant_profile_lev *lev, uint8_t *body);

/* What radiant_profile_lev_rx() found in a message from the display. */
enum radiant_profile_lev_rx_kind {
	RADIANT_PROFILE_LEV_RX_DISPLAY = 0, /* page 16, decoded into *display */
	RADIANT_PROFILE_LEV_RX_REQUEST,     /* page 70, reply armed */
	RADIANT_PROFILE_LEV_RX_COMMON,      /* the display's 80/81: it is alive */
};

/*
 * Page 16 from the display. Decodes it into *display (may be NULL) and
 * changes nothing in the LEV: page 5 keeps its wheel circumference, because
 * any display in range can send page 16. Travel mode, the command field and
 * the wheel circumference are all the application's to accept or refuse. It
 * reports the first two through set_page1()/set_page3(). To accept the
 * circumference it calls set_page5() with it; WHEEL_NOT_SET (0xFFF) means
 * the display set none and 0 is not a circumference, so neither is one to
 * apply. -EINVAL for a null lev or body, or a page other than 16.
 */
int radiant_profile_lev_apply_display(struct radiant_profile_lev *lev, const uint8_t *body,
				      struct radiant_profile_lev_display *display);

/*
 * Everything the display can send the LEV, in one call: page 16 (as above,
 * including that the wheel circumference is the application's to apply),
 * page 70 (as radiant_profile_lev_apply_request()) or a common page 80/81.
 * Returns the enum value, -ENOTSUP for a request this LEV will not answer
 * (section 5.11.2 allows silence) or any other page, -EINVAL for a malformed
 * one.
 */
int radiant_profile_lev_rx(struct radiant_profile_lev *lev, const uint8_t *body,
			   struct radiant_profile_lev_display *display);

/* ── The display ────────────────────────────────────────────────────────── */

/* Which LEV pages a view has seen, radiant_profile_lev_view.seen. */
#define RADIANT_PROFILE_LEV_SEEN_PAGE1  0x0001u
#define RADIANT_PROFILE_LEV_SEEN_PAGE2  0x0002u
#define RADIANT_PROFILE_LEV_SEEN_PAGE3  0x0004u
#define RADIANT_PROFILE_LEV_SEEN_PAGE4  0x0008u
#define RADIANT_PROFILE_LEV_SEEN_PAGE5  0x0010u
#define RADIANT_PROFILE_LEV_SEEN_PAGE34 0x0020u
#define RADIANT_PROFILE_LEV_SEEN_80     0x0040u
#define RADIANT_PROFILE_LEV_SEEN_81     0x0080u
#define RADIANT_PROFILE_LEV_SEEN_EBIKE  0x0100u

/*
 * What a display knows of the LEV: the latest copy of every page, plus the
 * fields several pages share, kept from whichever page carried them last
 * (speed is on 1, 2, 34 and 3; travel mode, system and gear on 1 and 3).
 */
struct radiant_profile_lev_view {
	uint16_t seen; /* RADIANT_PROFILE_LEV_SEEN_* */

	struct radiant_profile_lev_page1  page1;
	struct radiant_profile_lev_page2  page2;
	struct radiant_profile_lev_page34 page34;
	struct radiant_profile_lev_page3  page3;
	struct radiant_profile_lev_page4  page4;
	struct radiant_profile_lev_page5  page5;
	struct radiant_profile_lev_ebike  ebike; /* page 0xFB */
	struct radiant_profile_common_id  id; /* from 80 and 81 */

	uint16_t speed;       /* 0.1 km/h, latest of 1/2/34/3 */
	uint8_t  travel_mode; /* latest of 1/3 */
	uint8_t  system;
	uint8_t  gear;
};

void radiant_profile_lev_view_init(struct radiant_profile_lev_view *v);

/* Fold one received LEV page into the view. -ENOTSUP for a page the view
 * does not hold (other manufacturer pages, including a 0xFB that is not
 * RadiANT's, and other common pages), -EINVAL for a null
 * argument. */
int radiant_profile_lev_view_rx(struct radiant_profile_lev_view *v, const uint8_t *body);

/* What radiant_profile_lev_disp_on_rx() wants transmitted in reply. */
enum radiant_profile_lev_disp_tx {
	RADIANT_PROFILE_LEV_DISP_TX_NONE = 0,
	RADIANT_PROFILE_LEV_DISP_TX_BROADCAST, /* a common page */
	RADIANT_PROFILE_LEV_DISP_TX_ACKED,     /* page 16 or page 70 */
};

struct radiant_profile_lev_disp_cfg {
	/* The display's own pages 80/81, and page 16's manufacturer id. */
	struct radiant_profile_common_id id;
};

struct radiant_profile_lev_disp {
	struct radiant_profile_lev_disp_cfg cfg;

	bool     detected;       /* a message has arrived since init/lost */
	bool     common_81_next;
	uint16_t since_common;   /* received messages since our last common */

	/* Queued acked pages: page 16 has priority (it is a user action). */
	bool    display_pending;
	uint8_t display_body[8];
	bool    request_pending;
	uint8_t request_body[8];

	/* The acked page on the air, awaiting radiant_profile_lev_disp_tx_done(),
	 * or (resend) waiting for its next attempt after a failure. */
	bool    in_flight;
	bool    resend;
	uint8_t in_flight_body[8];
	uint8_t retries_left;
};

int radiant_profile_lev_disp_init(struct radiant_profile_lev_disp *d,
				  const struct radiant_profile_lev_disp_cfg *cfg);

/*
 * Queue page 16. The manufacturer id comes from cfg.id, whatever *p holds. A
 * newer page replaces a queued one that has not gone out yet (the user's
 * last action wins); it does not cancel one in flight. -EINVAL as the
 * encoder.
 */
int radiant_profile_lev_disp_send_display(struct radiant_profile_lev_disp *d,
					  const struct radiant_profile_lev_display *p);

/*
 * Queue a page 70 request with the limits of section 5.11.2: broadcast
 * replies only (no ack bit), 1..RADIANT_PROFILE_LEV_REQUEST_COUNT_MAX of them,
 * command type 1. -EINVAL for a count outside that range.
 */
int radiant_profile_lev_disp_request(struct radiant_profile_lev_disp *d, uint8_t page,
				     uint8_t count);

/*
 * Call once per message received from the LEV, and transmit whatever it
 * fills `body` with as the reply, broadcast or acked as returned. The first
 * call after init or radiant_profile_lev_disp_lost() is a common page (the
 * first one goes out immediately on detection); after that a common page
 * every RADIANT_PROFILE_LEV_DISP_COMMON_EVERY received messages, alternating
 * 80 and 81, unless an acked page is waiting - those go first, and a common
 * page that was due goes on the next free message.
 *
 * An acked page stays in flight until radiant_profile_lev_disp_tx_done();
 * nothing else acked is handed out meanwhile, but common pages still are.
 */
enum radiant_profile_lev_disp_tx radiant_profile_lev_disp_on_rx(struct radiant_profile_lev_disp *d,
								 uint8_t *body);

/*
 * The outcome of the acked page in flight. A failure re-sends it on a later
 * message, up to RADIANT_PROFILE_LEV_DISP_RETRIES times; returns -ETIMEDOUT
 * when it gives up, 0 otherwise (also with nothing in flight).
 */
int radiant_profile_lev_disp_tx_done(struct radiant_profile_lev_disp *d, bool acked);

/* The channel lost the LEV: the next message it hears is a new detection,
 * and gets a common page at once. Queued pages are kept. */
void radiant_profile_lev_disp_lost(struct radiant_profile_lev_disp *d);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_LEV_H_ */
