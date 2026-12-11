/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_light.h - ANT+ Bike Lights, device types 0x23 (a light's
 * broadcast channel) and 0x24 (the shared channel a main light opens for its
 * secondary lights).
 *
 * Provenance: ANT+ Device Profile - Bike Lights Rev 2.0 (D00001621,
 * deprecated "as is"): section 6 (channel configuration), 7.4-7.19 (pages 1-6,
 * 16-19, 32-35), 7.22.3 (page 70). Cross-checked on air against three Garmin
 * units (Varia RTL510, RTL515, RearVue 820) and a Garmin Edge as controller:
 * tools/vectors/varia-light-onair.antcap and the 2026-11-25 Edge sessions.
 * Where the spec and the units differ, the decoders accept both and the
 * encoders follow the units (docs/device-profiles.md section 3.21 lists each
 * case). No sdk-ant source was consulted. See docs/decisions.md#adr-0002.
 *
 * ---------------------------------------------------------------------------
 * Two wire formats for one page
 * ---------------------------------------------------------------------------
 * On the broadcast channel (0x23) byte 0 is the page number and byte 1 the
 * light index. On the shared channel (0x24) the two swap: byte 0 is the light
 * index (the shared address, 1 byte) and byte 1 the page number, bytes 2-7
 * unchanged (Tables 7-4, 7-9, ...). Every codec here works on the BROADCAST
 * layout; radiant_profile_light_to_shared() and _from_shared() convert.
 * Page 18 has no light index (byte 1 reserved) and is broadcast-only.
 *
 * ---------------------------------------------------------------------------
 * Reserved bits
 * ---------------------------------------------------------------------------
 * Reserved fields are never interpreted, and an encoder writes their spec
 * value. Where a Garmin unit was HEARD putting something else in one (page 1
 * byte 3 bits 3-7, and for symmetry page 1 byte 2 bit 0, byte 6 bit 0 and
 * the reserved bit 0 of the standard-modes field on pages 2 and 4), the
 * struct carries the raw bits in a `*_reserved` / `*_bit0` member so every
 * frame heard on air re-encodes byte for byte; a fresh struct (zeroed)
 * encodes the spec value. Other reserved bits are dropped on decode: a frame
 * setting them would re-encode with the spec value (none has been heard).
 */

#ifndef RADIANT_PROFILE_LIGHT_H_
#define RADIANT_PROFILE_LIGHT_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_PROFILE_LIGHT_DEVICE_TYPE        0x23u
#define RADIANT_PROFILE_LIGHT_SHARED_DEVICE_TYPE 0x24u
/* 4084/32768 s, about 8.02 Hz (6.3.1); measured 4084 on all three units, the
 * same period as their radar channel. */
#define RADIANT_PROFILE_LIGHT_PERIOD             4084u
#define RADIANT_PROFILE_LIGHT_RF_FREQ            57u
/* Low nibble 5 on the broadcast channel, 6 on the shared channel; the high
 * nibble carries device-number bits 16-19. */
#define RADIANT_PROFILE_LIGHT_TRANS_TYPE         0x05u
#define RADIANT_PROFILE_LIGHT_SHARED_TT_LSN      0x06u

#define RADIANT_PROFILE_LIGHT_PAGE_STATE        0x01u
#define RADIANT_PROFILE_LIGHT_PAGE_CAPS         0x02u
#define RADIANT_PROFILE_LIGHT_PAGE_SUB_STATE    0x03u
#define RADIANT_PROFILE_LIGHT_PAGE_SUB_CAPS     0x04u
#define RADIANT_PROFILE_LIGHT_PAGE_MODE         0x05u
#define RADIANT_PROFILE_LIGHT_PAGE_SUB_MODES    0x06u
#define RADIANT_PROFILE_LIGHT_PAGE_MFR          0x10u /* 16 */
#define RADIANT_PROFILE_LIGHT_PAGE_PRODUCT      0x11u /* 17 */
#define RADIANT_PROFILE_LIGHT_PAGE_MAIN_ID      0x12u /* 18 */
#define RADIANT_PROFILE_LIGHT_PAGE_SUPPLEMENT   0x13u /* 19 */
#define RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT   0x20u /* 32 */
#define RADIANT_PROFILE_LIGHT_PAGE_CONNECT      0x21u /* 33 */
#define RADIANT_PROFILE_LIGHT_PAGE_SETTINGS     0x22u /* 34 */
#define RADIANT_PROFILE_LIGHT_PAGE_DECIMATION   0x23u /* 35 */
#define RADIANT_PROFILE_LIGHT_PAGE_REQUEST      0x46u /* 70 */

/* Light index: 0 unconnected (or "all" in a command), 1 main, 2-63 secondary. */
#define RADIANT_PROFILE_LIGHT_INDEX_MAIN     1u
#define RADIANT_PROFILE_LIGHT_INDEX_MAX      63u
#define RADIANT_PROFILE_LIGHT_INDEX_NO_CHANGE 0xFFu /* Connect only */

/* Table 7-5 light type (3 bits). */
#define RADIANT_PROFILE_LIGHT_TYPE_HEADLIGHT     0u
#define RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT     2u
#define RADIANT_PROFILE_LIGHT_TYPE_SIGNAL_CONFIG 3u
#define RADIANT_PROFILE_LIGHT_TYPE_SIGNAL_LEFT   4u
#define RADIANT_PROFILE_LIGHT_TYPE_SIGNAL_RIGHT  5u
#define RADIANT_PROFILE_LIGHT_TYPE_OTHER         7u
/* Table 7-41 (page 34's 4-bit field): 3 is "all signal lights", 15 invalid
 * (= every type). */
#define RADIANT_PROFILE_LIGHT_CMD_TYPE_ALL_SIGNALS 3u
#define RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY         15u

/* Table 7-6 battery level (page 1 byte 2 bits 5-7). */
#define RADIANT_PROFILE_LIGHT_BATTERY_NEW      1u
#define RADIANT_PROFILE_LIGHT_BATTERY_GOOD     2u
#define RADIANT_PROFILE_LIGHT_BATTERY_OK       3u
#define RADIANT_PROFILE_LIGHT_BATTERY_LOW      4u
#define RADIANT_PROFILE_LIGHT_BATTERY_CRITICAL 5u
#define RADIANT_PROFILE_LIGHT_BATTERY_CHARGING 6u
#define RADIANT_PROFILE_LIGHT_BATTERY_INVALID  7u

/* Table 7-7 modes (state byte bits 2-7). */
#define RADIANT_PROFILE_LIGHT_MODE_OFF          0u
#define RADIANT_PROFILE_LIGHT_MODE_STEADY_100   1u /* 81-100 % */
#define RADIANT_PROFILE_LIGHT_MODE_STEADY_80    2u
#define RADIANT_PROFILE_LIGHT_MODE_STEADY_60    3u
#define RADIANT_PROFILE_LIGHT_MODE_STEADY_40    4u
#define RADIANT_PROFILE_LIGHT_MODE_STEADY_20    5u /* 0-20 % */
#define RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH   6u
#define RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH   7u
#define RADIANT_PROFILE_LIGHT_MODE_RANDOM_FLASH 8u
#define RADIANT_PROFILE_LIGHT_MODE_AUTO         9u
#define RADIANT_PROFILE_LIGHT_MODE_TURN_L_SELF  10u
#define RADIANT_PROFILE_LIGHT_MODE_TURN_L       11u
#define RADIANT_PROFILE_LIGHT_MODE_TURN_R_SELF  12u
#define RADIANT_PROFILE_LIGHT_MODE_TURN_R       13u
#define RADIANT_PROFILE_LIGHT_MODE_HAZARD       14u
#define RADIANT_PROFILE_LIGHT_MODE_STANDARD_LAST 14u
#define RADIANT_PROFILE_LIGHT_MODE_CUSTOM_FIRST 48u
#define RADIANT_PROFILE_LIGHT_MODE_CUSTOM_LAST  63u

/* True for a defined mode number: 0-14 and 48-63. 15-47 are reserved. */
bool radiant_profile_light_mode_defined(uint8_t mode);

/* Page 1 / 3 intensity sentinels. */
#define RADIANT_PROFILE_LIGHT_INTENSITY_BRAKE   0xFDu
#define RADIANT_PROFILE_LIGHT_INTENSITY_AUTO    0xFEu
#define RADIANT_PROFILE_LIGHT_INTENSITY_INVALID 0xFFu
#define RADIANT_PROFILE_LIGHT_SEQ_UNINIT        0xFFu
#define RADIANT_PROFILE_LIGHT_FOCUS_NONE        0xFFu

/* ── Page 1, Light States 1 ──────────────────────────────────────────── */

struct radiant_profile_light_state {
	uint8_t light_index;     /* byte 1, 0-63 */
	bool    radar_supported; /* byte 2 bit 1 */
	uint8_t light_type;      /* byte 2 bits 2-4 */
	uint8_t battery;         /* byte 2 bits 5-7, Table 7-6 */
	uint8_t n_sublights;     /* byte 3 bits 0-2, 0-4 */
	uint8_t seq;             /* byte 4: last command's sequence/controller id */
	uint8_t beam_focus;      /* byte 5, %, 0xFF unsupported */
	bool    high_beam;       /* byte 6 bit 1 */
	uint8_t mode;            /* byte 6 bits 2-7 */
	uint8_t intensity;       /* byte 7, %, 0xFD/0xFE/0xFF */
	/* Carried, never interpreted. byte 3 bits 3-7: spec 0; every Garmin
	 * unit sends 1 (byte 3 = 0x08). byte 2 bit 0 and byte 6 bit 0: spec 0. */
	uint8_t byte3_reserved;
	uint8_t byte2_bit0;
	uint8_t byte6_bit0;
};

int radiant_profile_light_encode_state(const struct radiant_profile_light_state *s,
				       uint8_t *body);
int radiant_profile_light_decode_state(const uint8_t *body,
				       struct radiant_profile_light_state *out);

/* ── Page 2, Light Capabilities ──────────────────────────────────────── */

/* Supported standard modes (bytes 5-6, Table 7-12) as a mask over mode
 * numbers: bit N = mode N supported, N = 1..14. Bit 0 (the reserved byte-5
 * bit 0) is carried in `modes_reserved`. */
#define RADIANT_PROFILE_LIGHT_MODE_BIT(m) ((uint16_t)(1u << (m)))

struct radiant_profile_light_caps {
	uint8_t  light_index;
	bool     auto_intensity;  /* byte 2 bit 0 */
	bool     beam;            /* byte 2 bit 1, high/low */
	uint8_t  n_modes;         /* byte 2 bits 2-7: standard + custom */
	uint8_t  battery_capacity; /* byte 3, 200 mAh units, 0xFF invalid */
	/* Byte 4. Table 7-8 prints "4 Bits" for the count but a range of 4-63,
	 * which needs six; the RearVue 820 sends 0x57, which is a reserved-bit
	 * violation under the 4-bit reading. Decoded as bits 0-5 (finding in
	 * docs/device-profiles.md 3.21). */
	uint8_t  n_secondaries;   /* bits 0-5 */
	bool     focus_incapable; /* bit 6: 0 capable, 1 incapable (sic) */
	bool     intensity_capable; /* bit 7: 1 capable */
	uint16_t std_modes;       /* RADIANT_PROFILE_LIGHT_MODE_BIT(1..14) */
	bool     sync_brake;      /* byte 6 bit 7 */
	uint8_t  light_types;     /* byte 7, Table 7-13: bit = light type */
	uint8_t  modes_reserved;  /* byte 5 bit 0, carried */
};

int radiant_profile_light_encode_caps(const struct radiant_profile_light_caps *c,
				      uint8_t *body);
int radiant_profile_light_decode_caps(const uint8_t *body,
				      struct radiant_profile_light_caps *out);

/* ── Page 3, Sub-light State ─────────────────────────────────────────── */

struct radiant_profile_light_sub {
	uint8_t index;       /* 1-4; 0 in the second slot = "no sub-light A+1" */
	uint8_t light_type;
	bool    toggle;      /* change toggle bit */
	bool    high_beam;
	uint8_t mode;
	uint8_t intensity;   /* 7 bits: 0x7E auto, 0x7F invalid */
	bool    battery_low;
};

struct radiant_profile_light_sub_state {
	uint8_t light_index;
	/* [0] is sub-light A (bytes 2-4), [1] is A+1 (bytes 5-7; its index is
	 * implied: A+1, or 0 when bytes 5-7 are all zero). */
	struct radiant_profile_light_sub sub[2];
};

int radiant_profile_light_encode_sub_state(const struct radiant_profile_light_sub_state *s,
					   uint8_t *body);
int radiant_profile_light_decode_sub_state(const uint8_t *body,
					   struct radiant_profile_light_sub_state *out);

/* ── Page 4, Sub-light Capabilities ──────────────────────────────────── */

struct radiant_profile_light_sub_caps {
	uint8_t  light_index;
	bool     auto_intensity;    /* byte 2, Table 7-10 as page 2 */
	bool     beam;
	uint8_t  n_modes;
	uint8_t  sub_index;         /* byte 3 bits 0-2, 1-4 */
	bool     part_of_principal; /* byte 3 bit 3 */
	uint8_t  battery_capacity;  /* byte 4 */
	uint16_t std_modes;         /* bytes 5-6, as page 2 */
	bool     sync_brake;
	uint8_t  light_types;       /* byte 7 */
	uint8_t  modes_reserved;    /* byte 5 bit 0, carried */
};

int radiant_profile_light_encode_sub_caps(const struct radiant_profile_light_sub_caps *c,
					  uint8_t *body);
int radiant_profile_light_decode_sub_caps(const uint8_t *body,
					  struct radiant_profile_light_sub_caps *out);

/* ── Page 5, Mode Description ────────────────────────────────────────── */

#define RADIANT_PROFILE_LIGHT_PATTERN_STEADY  0u
#define RADIANT_PROFILE_LIGHT_PATTERN_RANDOM  1u
#define RADIANT_PROFILE_LIGHT_PATTERN_DEFINED 2u

#define RADIANT_PROFILE_LIGHT_LEVEL_OFF  0u
#define RADIANT_PROFILE_LIGHT_LEVEL_LOW  1u
#define RADIANT_PROFILE_LIGHT_LEVEL_MED  2u
#define RADIANT_PROFILE_LIGHT_LEVEL_HIGH 3u

#define RADIANT_PROFILE_LIGHT_SEGMENTS 12u

struct radiant_profile_light_mode_desc {
	uint8_t light_index;
	uint8_t mode;         /* byte 2 bits 0-5 */
	uint8_t pattern;      /* byte 2 bits 6-7 */
	uint8_t segment_10ms; /* byte 3, 0 invalid */
	uint8_t duration_s;   /* byte 4 bits 0-4, 0 continuous */
	uint8_t colour;       /* byte 4 bits 5-7 */
	uint8_t seg[RADIANT_PROFILE_LIGHT_SEGMENTS]; /* levels, 2 bits each */
};

/*
 * -EINVAL for a reserved pattern (3), or a defined pattern with segment time 0
 * or no lit segment. 7.8.6.1: unused trailing segments are 0, so a pattern
 * whose last segment is "off" cannot be told from a shorter one; the caller
 * rotates it to end on a lit segment ("H,off" becomes "off,H"), and
 * radiant_profile_light_mode_segments() then gives its true length.
 */
int radiant_profile_light_encode_mode(const struct radiant_profile_light_mode_desc *m,
				      uint8_t *body);
int radiant_profile_light_decode_mode(const uint8_t *body,
				      struct radiant_profile_light_mode_desc *out);
/* Number of segments in a defined pattern: the index of the last non-off
 * segment plus one (0 for an all-off pattern). */
uint8_t radiant_profile_light_mode_segments(const struct radiant_profile_light_mode_desc *m);

/* ── Page 6, Sub-light Mode Support ──────────────────────────────────── */

/* custom_modes: bit N = custom mode 48 + N (Table 7-24). */
int radiant_profile_light_encode_sub_modes(uint8_t light_index, uint8_t sub_index,
					   uint16_t custom_modes, uint8_t *body);
int radiant_profile_light_decode_sub_modes(const uint8_t *body, uint8_t *light_index,
					   uint8_t *sub_index, uint16_t *custom_modes);

/* ── Pages 16, 17: connected lights' manufacturer / product info ─────── */

struct radiant_profile_light_ident {
	uint8_t  light_index;
	uint8_t  hw_revision;      /* 16 */
	uint16_t manufacturer_id;  /* 16 */
	uint16_t model_number;     /* 16 */
	uint8_t  sw_supplemental;  /* 17, 0xFF unused */
	uint8_t  sw_main;          /* 17 */
	uint32_t serial_number;    /* 17 */
};

int radiant_profile_light_encode_mfr(const struct radiant_profile_light_ident *i,
				     uint8_t *body);
int radiant_profile_light_encode_product(const struct radiant_profile_light_ident *i,
					 uint8_t *body);
/* Fill the fields the page carries. */
int radiant_profile_light_decode_ident(const uint8_t *body,
				       struct radiant_profile_light_ident *out);

/* ── Page 18, Main Light's Channel ID ────────────────────────────────── */

int radiant_profile_light_encode_main_id(uint16_t device_number, uint8_t trans_type,
					 uint8_t *body);
int radiant_profile_light_decode_main_id(const uint8_t *body, uint16_t *device_number,
					 uint8_t *trans_type);

/* ── Page 19, Supplementary Info ─────────────────────────────────────── */

int radiant_profile_light_encode_supplement(uint8_t light_index, uint8_t sub_index,
					    uint8_t battery_pct, uint8_t *body);
int radiant_profile_light_decode_supplement(const uint8_t *body, uint8_t *light_index,
					    uint8_t *sub_index, uint8_t *battery_pct);

/* ── Commands ────────────────────────────────────────────────────────── */

/* Page 32, Disconnect. light_index 0 = every light. */
int radiant_profile_light_encode_disconnect(uint8_t light_index, uint8_t controller_id,
					    uint8_t *body);
int radiant_profile_light_decode_disconnect(const uint8_t *body, uint8_t *light_index,
					    uint8_t *controller_id);

/* Table 7-36 Connect light state setting. */
#define RADIANT_PROFILE_LIGHT_CONNECT_STATE_KEEP     0u
#define RADIANT_PROFILE_LIGHT_CONNECT_STATE_OFF      1u
#define RADIANT_PROFILE_LIGHT_CONNECT_STATE_FLASHING 2u
#define RADIANT_PROFILE_LIGHT_CONNECT_STATE_STEADY   3u

/* Page 33, Connect. */
struct radiant_profile_light_connect {
	uint8_t  light_index;   /* 1 main, 2-63 secondary, 0xFF no change */
	uint8_t  n_secondaries; /* 1-62, 0xFF invalid */
	uint8_t  controller_id;
	uint8_t  sub_index;     /* bits 0-2 */
	uint8_t  state;         /* bits 3-4, RADIANT_PROFILE_LIGHT_CONNECT_STATE_* */
	uint8_t  light_type;    /* bits 5-7 */
	uint16_t main_device;   /* bytes 5-6, 0 invalid */
	/* Byte 7. The Edge sends the SHARED channel's transmission type here
	 * (0x76 for a 0x75 light: low nibble 6), which is what a secondary
	 * needs to open its shared slave (Table 7-38). */
	uint8_t  main_trans;
};

int radiant_profile_light_encode_connect(const struct radiant_profile_light_connect *c,
					 uint8_t *body);
int radiant_profile_light_decode_connect(const uint8_t *body,
					 struct radiant_profile_light_connect *out);

/* Table 7-43 beam setting (set light state bits 0-1). */
#define RADIANT_PROFILE_LIGHT_BEAM_KEEP 0u
#define RADIANT_PROFILE_LIGHT_BEAM_OFF  1u
#define RADIANT_PROFILE_LIGHT_BEAM_LOW  2u
#define RADIANT_PROFILE_LIGHT_BEAM_HIGH 3u

/* Table 7-42 / brake override settings: 0 = do not change. */
#define RADIANT_PROFILE_LIGHT_AUTO_KEEP    0u
#define RADIANT_PROFILE_LIGHT_AUTO_OFF     1u
#define RADIANT_PROFILE_LIGHT_AUTO_ON      2u
#define RADIANT_PROFILE_LIGHT_BRAKE_KEEP   0u
#define RADIANT_PROFILE_LIGHT_BRAKE_FORCE  1u
#define RADIANT_PROFILE_LIGHT_BRAKE_CANCEL 2u

/* Page 34, Light Settings. */
struct radiant_profile_light_settings {
	uint8_t light_index;   /* 0 all */
	uint8_t sub_index;     /* byte 2 bits 0-2 */
	bool    all_sublights; /* byte 2 bit 3 */
	uint8_t light_type;    /* byte 2 bits 4-7, Table 7-41, 15 = any */
	uint8_t seq;           /* byte 3 */
	uint8_t controller_id; /* byte 4 */
	uint8_t auto_setting;  /* byte 5 bits 0-1 */
	uint8_t brake_setting; /* byte 5 bits 2-3 */
	bool    keep_focus;    /* byte 5 bit 4: 1 = do NOT adjust beam focus */
	bool    adjust_intensity; /* byte 5 bit 5 */
	uint8_t beam;          /* byte 6 bits 0-1, RADIANT_PROFILE_LIGHT_BEAM_* */
	uint8_t mode;          /* byte 6 bits 2-7, 0 = do not change */
	uint8_t adjustment;    /* byte 7, 0xFF none */
};

int radiant_profile_light_encode_settings(const struct radiant_profile_light_settings *s,
					  uint8_t *body);
int radiant_profile_light_decode_settings(const uint8_t *body,
					  struct radiant_profile_light_settings *out);

/* Page 35, Channel Period Decimation. rate 0 = ~2 Hz, 1 = ~4 Hz. */
int radiant_profile_light_encode_decimation(uint16_t timeout_ms, uint8_t rate,
					    uint8_t *body);
int radiant_profile_light_decode_decimation(const uint8_t *body, uint16_t *timeout_ms,
					    uint8_t *rate);

/* Page 70 as this profile uses it: byte 1 is the light index (0xFF when the
 * requested page has none), descriptor 1 the sub-light or mode number. */
int radiant_profile_light_encode_request(uint8_t light_index, uint8_t page,
					 uint8_t descriptor1, uint8_t response,
					 uint8_t *body);
/* Fill the light index, requested page, descriptor 1 and response byte.
 * -EINVAL for another page, command type != 1 or response 0. */
int radiant_profile_light_decode_request(const uint8_t *body, uint8_t *light_index,
					 uint8_t *page, uint8_t *descriptor1,
					 uint8_t *response);

/* ── Shared-channel layout ───────────────────────────────────────────── */

/* Broadcast layout -> shared layout (swap bytes 0 and 1), in place. -EINVAL
 * for page 18, which has no light index. */
int radiant_profile_light_to_shared(uint8_t *body);
/* Shared layout -> broadcast layout, in place. */
void radiant_profile_light_from_shared(uint8_t *body);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_LIGHT_H_ */
