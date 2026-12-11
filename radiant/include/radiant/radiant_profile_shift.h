/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_shift.h - ANT+ Shifting, device type 0x22.
 *
 * Provenance: ANT+ Device Profile - Shifting Rev 2 (May 2024, API level 1):
 * section 6 (channel configuration), 8.4-8.8 (pages 1-5), 8.10-8.13 (common
 * pages 70, 78, 79, 82), 8.14 (component identifiers) and 9.3 (multi-component
 * cadence); plus the two Shifting 2 certification test instructions (Leader
 * Rev 4, Follower Rev 3), whose wire-level steps are named test cases in
 * radiant/tests/src/test_profile_shift.c. No sdk-ant source was consulted.
 * See docs/decisions.md#adr-0002 and docs/device-profiles.md section 3.20.
 *
 * Roles. The shifting system is the LEADER (ANT master, bi-directional) and
 * the display the FOLLOWER (slave). The leader sends broadcast only (section
 * 7); a follower sends page 70 requests and, optionally, page 5 with its own
 * API level.
 *
 * API levels. Level 0 (Rev 1.0, 2016) has page 1 and the common pages only.
 * Level 1 adds pages 2 (Events), 3 (Function Set Configuration), 4 (Trim
 * Index), 5 (API Level) and the trim sequence nibble of page 1. A leader
 * configured at level 0 neither sends nor answers requests for pages 2-5, and
 * sets page 1's trim nibble to 0xF ("undefined"), which is exactly what a
 * level-0 follower expects: one that asks for page 5 and gets no answer must
 * assume level 0 (8.8.1).
 *
 * Reserved fields are encoded at their spec value and never interpreted on
 * decode. Reserved VALUES are never encoded: the encoders return -EINVAL.
 * The decoders keep reserved event combinations as they arrived and
 * radiant_profile_shift_event_valid() says whether a follower may act on one.
 *
 * No bridge adapter and no dongle search row, by owner decision: there is no
 * Matter or MQTT use for gear state (docs/device-profiles.md 3.20).
 */

#ifndef RADIANT_PROFILE_SHIFT_H_
#define RADIANT_PROFILE_SHIFT_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_sched.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_PROFILE_SHIFT_DEVICE_TYPE 0x22u
/* 8192/32768 s, 4 Hz (Table 2). */
#define RADIANT_PROFILE_SHIFT_PERIOD      8192u
#define RADIANT_PROFILE_SHIFT_RF_FREQ     57u
/* Low nibble 5; the high nibble may carry the extended device number. */
#define RADIANT_PROFILE_SHIFT_TRANS_TYPE  0x05u

#define RADIANT_PROFILE_SHIFT_PAGE_STATUS    0x01u
#define RADIANT_PROFILE_SHIFT_PAGE_EVENTS    0x02u
#define RADIANT_PROFILE_SHIFT_PAGE_FUNCTIONS 0x03u
#define RADIANT_PROFILE_SHIFT_PAGE_TRIM      0x04u
#define RADIANT_PROFILE_SHIFT_PAGE_API       0x05u
#define RADIANT_PROFILE_SHIFT_PAGE_REQUEST   0x46u /* common page 70 */

/* The API level this code implements. */
#define RADIANT_PROFILE_SHIFT_API_LEVEL 1u

/* ── Page 1, Shift System Status ─────────────────────────────────────── */

#define RADIANT_PROFILE_SHIFT_GEAR_REAR_UNKNOWN  31u /* 5-bit field */
#define RADIANT_PROFILE_SHIFT_GEAR_FRONT_UNKNOWN 7u  /* 3-bit field */
/* Page 1 byte 2 bits 0-3 when page 4 is not requestable. */
#define RADIANT_PROFILE_SHIFT_TRIM_SEQ_UNDEFINED 0x0Fu

/* The wire fields, one member each. Totals of 0 mean "unknown". */
struct radiant_profile_shift_status {
	uint8_t event_count;       /* byte 1 */
	uint8_t trim_seq;          /* byte 2 bits 0-3 */
	uint8_t gear_rear;         /* byte 3 bits 0-4, 0 = innermost, 31 unknown */
	uint8_t gear_front;        /* byte 3 bits 5-7, 7 unknown */
	uint8_t total_rear;        /* byte 4 bits 0-4, 0 unknown */
	uint8_t total_front;       /* byte 4 bits 5-7, 0 unknown */
	uint8_t invalid_in_rear;   /* byte 5 bits 0-3, rolls over at 16 */
	uint8_t invalid_out_rear;  /* byte 5 bits 4-7 */
	uint8_t invalid_in_front;  /* byte 6 bits 0-3 */
	uint8_t invalid_out_front; /* byte 6 bits 4-7 */
	uint8_t fail_rear;         /* byte 7 bits 0-3 */
	uint8_t fail_front;        /* byte 7 bits 4-7 */
};

/*
 * -EINVAL for a null argument, a field wider than its bits, or the gear rule
 * of Table 7: a known current gear must be below a known total. Byte 2 bits
 * 4-7 are reserved and go out as 0xF.
 */
int radiant_profile_shift_encode_status(const struct radiant_profile_shift_status *s,
					uint8_t *body);
int radiant_profile_shift_decode_status(const uint8_t *body,
					struct radiant_profile_shift_status *out);

/* ── Page 2, Events ──────────────────────────────────────────────────── */

#define RADIANT_PROFILE_SHIFT_EVENT_SINGLE 0u
#define RADIANT_PROFILE_SHIFT_EVENT_DOUBLE 1u
#define RADIANT_PROFILE_SHIFT_EVENT_LONG   2u
#define RADIANT_PROFILE_SHIFT_EVENT_SYSTEM 3u

#define RADIANT_PROFILE_SHIFT_EVENT_ID_NONE           0u
#define RADIANT_PROFILE_SHIFT_EVENT_ID_FS_FIRST       1u
#define RADIANT_PROFILE_SHIFT_EVENT_ID_FS_LAST        8u
#define RADIANT_PROFILE_SHIFT_EVENT_ID_CONFIG_CHANGED 15u /* System type only */

#define RADIANT_PROFILE_SHIFT_EVENTS 5u

struct radiant_profile_shift_event {
	uint8_t type; /* 2 bits */
	uint8_t id;   /* 4 bits */
};

struct radiant_profile_shift_events {
	uint8_t event_count;
	/* [0] is the most recent. */
	struct radiant_profile_shift_event ev[RADIANT_PROFILE_SHIFT_EVENTS];
};

/* Table 11: id 0 is "no event" for every type; 1-8 are function sets for
 * press types 0-2; 15 is "configuration changed" for System; everything
 * else is a reserved value a follower must ignore. */
bool radiant_profile_shift_event_valid(uint8_t type, uint8_t id);

/* -EINVAL for a null argument or any reserved combination (a leader shall
 * transmit only unreserved ones). Reserved bits 6-7 and byte 7 go out 0. */
int radiant_profile_shift_encode_events(const struct radiant_profile_shift_events *e,
					uint8_t *body);
int radiant_profile_shift_decode_events(const uint8_t *body,
					struct radiant_profile_shift_events *out);

/* ── Page 3, Function Set Configuration ──────────────────────────────── */

#define RADIANT_PROFILE_SHIFT_FUNCTION_SETS 8u
/* Table 13. Bit 0 is "unused - ignore": encoded 0, masked on decode. */
#define RADIANT_PROFILE_SHIFT_FS_SINGLE 0x02u
#define RADIANT_PROFILE_SHIFT_FS_DOUBLE 0x04u
#define RADIANT_PROFILE_SHIFT_FS_LONG   0x08u
#define RADIANT_PROFILE_SHIFT_FS_MASK   0x0Eu

struct radiant_profile_shift_functions {
	/* [0] is function set 1: byte 1 low nibble; [7] is set 8: byte 4 high. */
	uint8_t flags[RADIANT_PROFILE_SHIFT_FUNCTION_SETS];
};

int radiant_profile_shift_encode_functions(const struct radiant_profile_shift_functions *f,
					   uint8_t *body);
int radiant_profile_shift_decode_functions(const uint8_t *body,
					   struct radiant_profile_shift_functions *out);

/* ── Page 4, Trim Index ──────────────────────────────────────────────── */

struct radiant_profile_shift_trim {
	uint8_t trim_seq;      /* byte 1 bits 0-3, in step with page 1 */
	uint8_t max_rear;      /* byte 2: outboard-most index, rear */
	uint8_t max_front;     /* byte 3 */
	uint8_t trim_rear;     /* byte 4: current index, 0 = inboard-most */
	uint8_t trim_front;    /* byte 5 */
};

/* -EINVAL for a null argument, trim_seq above 15, or a current index above
 * its outboard-most index (Table 14). */
int radiant_profile_shift_encode_trim(const struct radiant_profile_shift_trim *t,
				      uint8_t *body);
int radiant_profile_shift_decode_trim(const uint8_t *body,
				      struct radiant_profile_shift_trim *out);

/* ── Page 5, API Level ───────────────────────────────────────────────── */

#define RADIANT_PROFILE_SHIFT_API_TYPE_LEADER   0u
#define RADIANT_PROFILE_SHIFT_API_TYPE_FOLLOWER 1u

/* Level is bytes 2-5, little endian; bytes 6-7 reserved 0xFF. -EINVAL for a
 * reserved type (2-255). The decoder returns every type and the caller reads
 * `level` only for the type it expects (8.8: a follower only for type 0, a
 * leader only for type 1). */
int radiant_profile_shift_encode_api(uint8_t type, uint32_t level, uint8_t *body);
int radiant_profile_shift_decode_api(const uint8_t *body, uint8_t *type, uint32_t *level);

/* ── Component identifiers (8.14, Table 21), for pages 78, 79 and 82 ── */

#define RADIANT_PROFILE_SHIFT_COMP_SYSTEM          0u
#define RADIANT_PROFILE_SHIFT_COMP_FRONT_DERAILLEUR 1u
#define RADIANT_PROFILE_SHIFT_COMP_REAR_DERAILLEUR 2u
#define RADIANT_PROFILE_SHIFT_COMP_LEFT_SHIFTER    3u
#define RADIANT_PROFILE_SHIFT_COMP_RIGHT_SHIFTER   4u
#define RADIANT_PROFILE_SHIFT_COMP_SHIFTER         5u
#define RADIANT_PROFILE_SHIFT_COMP_UNKNOWN         15u

/* ── The leader (shifting system) ────────────────────────────────────── */

#define RADIANT_PROFILE_SHIFT_MAX_COMPONENTS 8u

/* Copies sent after a change. Page 1 and page 2 also repeat periodically, so
 * two copies cover an isolated loss until the next periodic one; pages 3 and
 * 4 are never periodic, so they get four (the 5-8 % bench loss floor makes a
 * four-in-a-row miss about 1e-5). */
#define RADIANT_PROFILE_SHIFT_EVENT_COPIES  2u
#define RADIANT_PROFILE_SHIFT_CHANGE_COPIES 4u

/* Data-slot cadence: every 4th data slot carries page 2 (about 1 Hz) and
 * one in 60 carries page 5 (every 15 s). Both only at API level 1. */
#define RADIANT_PROFILE_SHIFT_EVENTS_EVERY 4u
#define RADIANT_PROFILE_SHIFT_API_EVERY    60u
/* Page 82 once in 240 data slots (about a minute): 9.3 asks for each
 * multi-component page "approximately once per 65 seconds". Pages 78 and 79
 * ride the sched engine's 119/120-of-121 slots (every 30 s), one component
 * per cycle in turn - "may be increased" with multiple components (8.11.1). */
#define RADIANT_PROFILE_SHIFT_BATTERY_EVERY 240u

struct radiant_profile_shift_component {
	uint8_t component_id; /* Table 21 */
	struct radiant_profile_common_id id;
	bool has_battery;
	struct radiant_profile_common_battery battery;
};

struct radiant_profile_shift_cfg {
	uint8_t api_level;       /* 0 or 1 */
	bool    events;          /* page 2 supported (needs level 1) */
	/* Page 3 supported (needs level 1). Without `events` too, a change of
	 * function sets cannot be announced (no System "configuration changed"
	 * event), so a follower only sees it when it next requests page 3 - on
	 * connection, per Table 6. Legal (every page is optional) but rarely what
	 * a groupset wants. */
	bool    functions;
	bool    trim;            /* page 4 supported (needs level 1) */
	uint8_t n_components;    /* 1..RADIANT_PROFILE_SHIFT_MAX_COMPONENTS */
	struct radiant_profile_shift_component comp[RADIANT_PROFILE_SHIFT_MAX_COMPONENTS];
};

struct radiant_profile_shift {
	struct radiant_profile_shift_cfg cfg;
	struct radiant_profile_sched     sched;

	struct radiant_profile_shift_status    status;
	struct radiant_profile_shift_events    events;
	struct radiant_profile_shift_functions functions;
	struct radiant_profile_shift_trim      trim;

	uint32_t data_slots; /* data slots handed out, the cadence counter */
	uint8_t  comp_rr;    /* next component for 78/79 */

	uint8_t status_left;    /* forced page 1 copies after a change */
	uint8_t events_left;
	uint8_t functions_left;
	uint8_t trim_left;

	uint8_t req_page;
	uint8_t req_desc1;
	uint8_t req_left;

	bool    follower_api_known;
	uint32_t follower_api;

	uint8_t rotation[1];
};

/*
 * -EINVAL for a null argument, an API level other than 0/1, pages 2-4
 * enabled at level 0, a component count of 0 or above the maximum, or a
 * component id above 15. Gears start unknown (31/7, totals 0), the trim
 * nibble 0 (0xF without page 4), every flag clear.
 */
int radiant_profile_shift_init(struct radiant_profile_shift *sh,
			       const struct radiant_profile_shift_cfg *cfg);

/*
 * Set the system state. `event_count` and `trim_seq` in *s are ignored: the
 * leader owns them. The event count advances by one when any other page 1
 * field differs (8.4: the trim nibble never advances it) and the next
 * RADIANT_PROFILE_SHIFT_EVENT_COPIES data slots carry page 1. Returns 1 if
 * the state changed, 0 if not, -EINVAL if it would not encode.
 */
int radiant_profile_shift_set_status(struct radiant_profile_shift *sh,
				     const struct radiant_profile_shift_status *s);

/* Record an event: it becomes ev[0], the rest shift down, the event count
 * advances and page 2 goes out in the next slots. -ENOTSUP without page 2,
 * -EINVAL for a reserved combination or id 0. */
int radiant_profile_shift_add_event(struct radiant_profile_shift *sh,
				    uint8_t type, uint8_t id);

/* New function set flags. On a change, page 3 is sent and a System
 * "configuration changed" event recorded, which is what tells a follower to
 * request page 3 again (Table 6). Returns 1/0/-ENOTSUP/-EINVAL. */
int radiant_profile_shift_set_functions(struct radiant_profile_shift *sh,
					const struct radiant_profile_shift_functions *f);

/* New trim positions (trim_seq ignored). On a change the sequence number
 * advances in pages 1 and 4 together, page 4 is sent, and page 1's event
 * count does NOT advance. Returns 1/0/-ENOTSUP/-EINVAL. */
int radiant_profile_shift_set_trim(struct radiant_profile_shift *sh,
				   const struct radiant_profile_shift_trim *t);

/*
 * A page received from the follower. Page 70 with command 1 schedules the
 * requested page, count = byte 5 bits 0-6, as broadcast whatever bit 7 says
 * (8.10: "shifting systems should ignore the Reply with ACK field"). Count 0
 * is not a permitted value (1-127) and is ignored. A request replaces one in
 * progress. Page 5 type 1 records the follower's API level.
 *
 * Served: 1; 2/3/4 when supported; 5 at level 1 with descriptor 1 == 0 only
 * (8.8.1); 78/79 for the component named by descriptor 1, or the next one in
 * turn for 0xFF; 82 likewise, 0xFF meaning the lowest battery.
 *
 * Returns 0 when something was scheduled or recorded, -ENOTSUP for a page
 * this leader does not serve, -EINVAL for a malformed or unknown body.
 */
int radiant_profile_shift_rx(struct radiant_profile_shift *sh, const uint8_t *body);

/* Fill the next transmit slot; never IDLE. */
enum radiant_profile_slot_kind radiant_profile_shift_next(struct radiant_profile_shift *sh,
							  uint8_t *body);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_SHIFT_H_ */
