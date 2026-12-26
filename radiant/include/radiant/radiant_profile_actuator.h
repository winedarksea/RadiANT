/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_actuator.h - the Equipment Component Service's common
 * RadiANT pages: the field dictionary (opcodes, lifecycle states, reasons,
 * roles, modes, events, parameters) and the codecs of the common pages, both
 * directions.
 *
 * Provenance: docs/radiant-actuator.md Part 3 (sections 11-22 and 28), this
 * project's own specification. No ANT+ document was read for it; pages 80-82
 * keep only the ANT+ common page numbers and the bytes the reference model
 * (tools/ant_component.py) sends. The byte truth is tests/vectors/ecomp/.
 *
 * Pure codecs: no radio, no clock, no cryptography. The tags are
 * radiant_act_auth.h's; the state machines are radiant_act_core.h's. Every
 * encoder writes whole 8-byte pages, reserved bytes 0xFF and reserved bits 0
 * (the "Frozen bytes v1" rule); every decoder checks the page number and
 * returns -EINVAL otherwise.
 *
 * Every structure is version 1 for the whole beta.
 */
#ifndef RADIANT_PROFILE_ACTUATOR_H_
#define RADIANT_PROFILE_ACTUATOR_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Kinds and the channel (12.1, 13.1) ─────────────────────────────────── */

#define RADIANT_ACT_KIND_COMMON       0u
#define RADIANT_ACT_KIND_DROPPER      1u
#define RADIANT_ACT_KIND_SUSPENSION   2u
#define RADIANT_ACT_KIND_BRAKE        3u
#define RADIANT_ACT_KIND_AERO         4u
#define RADIANT_ACT_KIND_TIRE         5u
#define RADIANT_ACT_KIND_STRENGTH     6u
#define RADIANT_ACT_KIND_GEAR_CHANGER 7u
#define RADIANT_ACT_KIND_FAN          8u

#define RADIANT_ACT_RF_CHANNEL        57u
#define RADIANT_ACT_TRANSMISSION_TYPE 0x05u
#define RADIANT_ACT_PERIOD_AWAKE      273u
#define RADIANT_ACT_PERIOD_STANDBY    8190u
#define RADIANT_ACT_STANDBY_EVERY     30u

/* The device type of a kind (0 for an unknown kind). */
uint8_t radiant_act_device_type(uint8_t kind);

/* ── Pages (13.2) ───────────────────────────────────────────────────────── */

#define RADIANT_ACT_PAGE_STATE        1u
#define RADIANT_ACT_PAGE_COMMAND      32u
#define RADIANT_ACT_PAGE_STATUS       33u
#define RADIANT_ACT_PAGE_EVENT        34u
#define RADIANT_ACT_PAGE_INPUT        35u
#define RADIANT_ACT_PAGE_DISCOVERY    48u
#define RADIANT_ACT_PAGE_DISCOVERY_2  49u
#define RADIANT_ACT_PAGE_DESCRIPTOR   50u
#define RADIANT_ACT_PAGE_VALUE        51u
#define RADIANT_ACT_PAGE_SESSIONS     52u
#define RADIANT_ACT_PAGE_FAULTS       53u
#define RADIANT_ACT_PAGE_USAGE        54u
#define RADIANT_ACT_PAGE_COORDINATION 55u
#define RADIANT_ACT_PAGE_STATISTICS   56u
#define RADIANT_ACT_PAGE_DECLARATION  57u
#define RADIANT_ACT_PAGE_PAIRING      60u
#define RADIANT_ACT_PAGE_PAIRING_REPLY 61u
#define RADIANT_ACT_PAGE_REQUEST      70u
#define RADIANT_ACT_PAGE_MANUFACTURER 80u
#define RADIANT_ACT_PAGE_PRODUCT      81u
#define RADIANT_ACT_PAGE_BATTERY      82u

#define RADIANT_ACT_PAGE_BYTES        8u
#define RADIANT_ACT_BURST_BYTES       24u   /* page 32: 3 packets */
#define RADIANT_ACT_TAGGED_BYTES      16u   /* a tagged page: 2 packets */
#define RADIANT_ACT_BODY_MAX          8u    /* opcode + 7 parameters (11 #2) */

/* ── Lifecycle (7, 15.4), basis (12.8), reasons (15.5) ──────────────────── */

enum radiant_act_state {
	RADIANT_ACT_ACCEPTED = 0,
	RADIANT_ACT_PENDING = 1,
	RADIANT_ACT_EXECUTING = 2,
	RADIANT_ACT_COMPLETED = 3,
	RADIANT_ACT_CANCELLED = 4,
	RADIANT_ACT_SUPERSEDED = 5,
	RADIANT_ACT_EXPIRED = 6,
	RADIANT_ACT_BLOCKED = 7,
	RADIANT_ACT_REJECTED = 8,
	RADIANT_ACT_FAILED = 9,
	RADIANT_ACT_PARTIAL = 10,
	RADIANT_ACT_STATE_NONE = 15,
};

static inline bool radiant_act_state_terminal(uint8_t state)
{
	return state >= RADIANT_ACT_COMPLETED && state <= RADIANT_ACT_PARTIAL;
}

#define RADIANT_ACT_BASIS_MEASURED  0u
#define RADIANT_ACT_BASIS_ESTIMATED 1u
#define RADIANT_ACT_BASIS_ASSUMED   2u
#define RADIANT_ACT_BASIS_ALREADY   3u

#define RADIANT_ACT_R_NONE               0u
#define RADIANT_ACT_R_STALE_SESSION      1u
#define RADIANT_ACT_R_NOT_PERMITTED      2u
#define RADIANT_ACT_R_OUT_OF_RANGE       3u
#define RADIANT_ACT_R_MODE               4u
#define RADIANT_ACT_R_OVERRIDDEN         5u
#define RADIANT_ACT_R_BATTERY            6u
#define RADIANT_ACT_R_FAULT              7u
#define RADIANT_ACT_R_TIMEOUT            8u
#define RADIANT_ACT_R_MEMBER_MISSING     9u
#define RADIANT_ACT_R_RESTART            10u
#define RADIANT_ACT_R_NOT_SUPPORTED      11u
#define RADIANT_ACT_R_DIRECTION          12u
#define RADIANT_ACT_R_NOT_CONFIGURED     13u
#define RADIANT_ACT_R_MEASUREMENT_STALE  14u
#define RADIANT_ACT_R_RESERVOIR_EMPTY    15u
#define RADIANT_ACT_R_LEAK               16u
#define RADIANT_ACT_R_SENSOR             17u
#define RADIANT_ACT_R_TOO_HOT            18u
#define RADIANT_ACT_R_WAIT_WHEEL_SPEED   19u
#define RADIANT_ACT_R_WAIT_MEMBER        20u
#define RADIANT_ACT_R_AT_LIMIT           21u
#define RADIANT_ACT_R_PROTECTION         22u
#define RADIANT_ACT_R_POSITION_UNKNOWN   23u
#define RADIANT_ACT_R_BUSY               24u
#define RADIANT_ACT_R_REVERSED           25u
#define RADIANT_ACT_R_LOCKED             26u
#define RADIANT_ACT_R_NOT_STATIONARY     27u
#define RADIANT_ACT_R_CONTROLLERS_FULL   28u
#define RADIANT_ACT_R_INVALID_PARAMETER  29u
#define RADIANT_ACT_R_CONFIG_HELD        30u
#define RADIANT_ACT_R_WAIT_CONDITION     31u
#define RADIANT_ACT_R_KIND_FIRST         64u

/* Control Point result codes (15.3). */
#define RADIANT_ACT_CP_SUCCESS           0x01u
#define RADIANT_ACT_CP_NOT_SUPPORTED     0x02u
#define RADIANT_ACT_CP_INVALID_PARAMETER 0x03u
#define RADIANT_ACT_CP_FAILED            0x04u
#define RADIANT_ACT_CP_NOT_PERMITTED     0x05u
#define RADIANT_ACT_CP_RESPONSE          0x80u

/* The Control Point result of a first result (15.3). */
uint8_t radiant_act_cp_result(uint8_t state, uint8_t reason,
			      bool opcode_unknown);

/* ── Roles (15.6), modes and reasons (12.7), activity (12.9) ────────────── */

#define RADIANT_ACT_ROLE_RIDER        0u
#define RADIANT_ACT_ROLE_COORDINATOR  1u
#define RADIANT_ACT_ROLE_HEAD_UNIT    2u
#define RADIANT_ACT_ROLE_CONFIG_APP   3u
#define RADIANT_ACT_ROLE_SERVICE      4u
#define RADIANT_ACT_ROLE_OBSERVER     5u
#define RADIANT_ACT_ROLE_NONE         0xFFu

#define RADIANT_ACT_MODE_MANUAL       0u
#define RADIANT_ACT_MODE_AUTOMATIC    1u
#define RADIANT_ACT_MODE_TRANSPORT    2u
#define RADIANT_ACT_MODE_SERVICE      3u
#define RADIANT_ACT_MODE_DEGRADED     4u
#define RADIANT_ACT_MODE_SETUP        5u
#define RADIANT_ACT_MODE_STORAGE      6u
#define RADIANT_ACT_MODE_UNKNOWN      15u

#define RADIANT_ACT_CR_OPERATOR       0u
#define RADIANT_ACT_CR_PRESET         1u
#define RADIANT_ACT_CR_AUTOMATION     2u
#define RADIANT_ACT_CR_SERVICE        3u
#define RADIANT_ACT_CR_FORWARDED      4u
#define RADIANT_ACT_CR_NONE           15u

#define RADIANT_ACT_DR_NONE           0xFFu

#define RADIANT_ACT_STATIONARY        0u
#define RADIANT_ACT_ACTIVE            1u
#define RADIANT_ACT_UNKNOWN           2u

#define RADIANT_ACT_COMM_HOLD         0u
#define RADIANT_ACT_COMM_SAFE_AFTER_T 1u
#define RADIANT_ACT_COMM_END_MOMENTARY 2u
#define RADIANT_ACT_COMM_NOT_APPLICABLE 14u

#define RADIANT_ACT_POLICY_WINDOWED   0u
#define RADIANT_ACT_POLICY_OPEN       1u
#define RADIANT_ACT_POLICY_APP_ONLY   2u
#define RADIANT_ACT_WINDOW_CLOSED     0u
#define RADIANT_ACT_WINDOW_REMOTE     1u
#define RADIANT_ACT_WINDOW_APP        2u
#define RADIANT_ACT_ROUTE_WINDOW      0u
#define RADIANT_ACT_ROUTE_OPEN        1u
#define RADIANT_ACT_ROUTE_APP         2u
#define RADIANT_ACT_TRANSPORT_RADIANT 0u
#define RADIANT_ACT_TRANSPORT_BLE     1u

#define RADIANT_ACT_LATENCY_A         0u
#define RADIANT_ACT_LATENCY_B         1u
#define RADIANT_ACT_LATENCY_C         2u
#define RADIANT_ACT_LATENCY_D         3u
#define RADIANT_ACT_LATENCY_NO_COMMAND 14u
#define RADIANT_ACT_LATENCY_ABSENT    15u

/* Common feature bits (section 4). */
#define RADIANT_ACT_FB_POSITION_SENSING (1u << 0)
#define RADIANT_ACT_FB_AUTOMATIC        (1u << 1)
#define RADIANT_ACT_FB_PARAMETERS       (1u << 2)
#define RADIANT_ACT_FB_POWERED          (1u << 3)
#define RADIANT_ACT_FB_PRESETS          (1u << 4)
#define RADIANT_ACT_FB_GROUP            (1u << 5)
#define RADIANT_ACT_FB_HISTORY          (1u << 6)
#define RADIANT_ACT_FB_STATISTICS       (1u << 7)

/* ── Opcodes (15.1) and classes (8, 15.2) ───────────────────────────────── */

#define RADIANT_ACT_OP_REQUEST_CONTROL   0x00u
#define RADIANT_ACT_OP_RELEASE_CONTROL   0x01u
#define RADIANT_ACT_OP_DESCRIBE          0x02u
#define RADIANT_ACT_OP_QUERY             0x03u
#define RADIANT_ACT_OP_KEEP_ALIVE        0x04u
#define RADIANT_ACT_OP_STOP              0x05u
#define RADIANT_ACT_OP_CANCEL            0x06u
#define RADIANT_ACT_OP_SET_MODE          0x07u
#define RADIANT_ACT_OP_INPUT             0x08u
#define RADIANT_ACT_OP_APPLY_PRESET      0x09u
#define RADIANT_ACT_OP_RESTORE_PREVIOUS  0x0Au
#define RADIANT_ACT_OP_LOCK              0x0Bu
#define RADIANT_ACT_OP_UNLOCK            0x0Cu
#define RADIANT_ACT_OP_CLEAR_FAULT       0x0Du
#define RADIANT_ACT_OP_CALIBRATE         0x0Eu
#define RADIANT_ACT_OP_RESET_COUNTERS    0x0Fu
#define RADIANT_ACT_OP_KIND_FIRST        0x10u
#define RADIANT_ACT_OP_KIND_LAST         0x1Fu
#define RADIANT_ACT_OP_GET_DESCRIPTOR    0x20u
#define RADIANT_ACT_OP_GET_PARAMETER     0x21u
#define RADIANT_ACT_OP_SET_PARAMETER     0x22u
#define RADIANT_ACT_OP_ADD_CONTROLLER    0x23u
#define RADIANT_ACT_OP_REMOVE_CONTROLLER 0x24u
#define RADIANT_ACT_OP_SET_ROLE          0x25u
#define RADIANT_ACT_OP_OPEN_WINDOW       0x26u
#define RADIANT_ACT_OP_TEACH             0x27u
#define RADIANT_ACT_OP_MOVE_TO           0x28u
#define RADIANT_ACT_OP_SET_POSITION      0x29u
#define RADIANT_ACT_OP_STEP              0x2Au
#define RADIANT_ACT_OP_TOGGLE            0x2Bu
#define RADIANT_ACT_OP_HOLD              0x2Cu

enum radiant_act_class {
	RADIANT_ACT_CLS_SESSION = 0,
	RADIANT_ACT_CLS_MOTION,
	RADIANT_ACT_CLS_MODE,
	RADIANT_ACT_CLS_CONFIG,
	RADIANT_ACT_CLS_SERVICE,
	RADIANT_ACT_CLS_CONTROLLERS,
	RADIANT_ACT_CLS_QUERY,
	RADIANT_ACT_CLS_INPUT,
};

/* The class of a common opcode (0x00-0x0F, 0x20-0x2C); Query for any other
 * (a kind opcode's class is the kind's; Set Parameter's is its descriptor's). */
uint8_t radiant_act_common_class(uint8_t opcode);

/* ── Events (17) ────────────────────────────────────────────────────────── */

#define RADIANT_ACT_EV_RECORD_END         0u
#define RADIANT_ACT_EV_PROCEDURE_ENDED    1u
#define RADIANT_ACT_EV_AUTOMATIC_CHANGE   2u
#define RADIANT_ACT_EV_FAULT_RAISED       3u
#define RADIANT_ACT_EV_FAULT_CLEARED      4u
#define RADIANT_ACT_EV_MODE_CHANGED       5u
#define RADIANT_ACT_EV_CONTROLLER_ADDED   6u
#define RADIANT_ACT_EV_CONTROLLER_REMOVED 7u
#define RADIANT_ACT_EV_PAIRING_REFUSED    8u
#define RADIANT_ACT_EV_CALIBRATION        9u
#define RADIANT_ACT_EV_LOCK_CHANGED       10u
#define RADIANT_ACT_EV_FALLBACK           11u
#define RADIANT_ACT_EV_OVERRIDE_STARTED   12u
#define RADIANT_ACT_EV_OVERRIDE_ENDED     13u
#define RADIANT_ACT_EV_INPUT_MAP_CHANGED  14u
#define RADIANT_ACT_EV_SESSION_STARTED    15u
#define RADIANT_ACT_EVENT_RING            16u

/* ── Parameters (19) ────────────────────────────────────────────────────── */

#define RADIANT_ACT_P_OVERRIDE_TIMEOUT    1u
#define RADIANT_ACT_P_COMM_LOSS_T         2u
#define RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR 3u
#define RADIANT_ACT_P_PAIRING_POLICY      4u
#define RADIANT_ACT_P_STATIONARY_HOLD     5u
#define RADIANT_ACT_P_DEFAULT_MAX_AGE     6u
#define RADIANT_ACT_P_LISTEN_TIMEOUT      7u
#define RADIANT_ACT_P_GROUP_ID            8u
#define RADIANT_ACT_P_INPUT_MAP           9u
#define RADIANT_ACT_P_RESOLVED            10u

#define RADIANT_ACT_T_U8    0u
#define RADIANT_ACT_T_S8    1u
#define RADIANT_ACT_T_U16   2u
#define RADIANT_ACT_T_S16   3u
#define RADIANT_ACT_T_U24   4u
#define RADIANT_ACT_T_U32   5u
#define RADIANT_ACT_T_ENUM  6u
#define RADIANT_ACT_T_BOOL  7u
#define RADIANT_ACT_T_BYTES 8u

#define RADIANT_ACT_SETCLS_CONFIG  0u
#define RADIANT_ACT_SETCLS_MODE    1u
#define RADIANT_ACT_SETCLS_SERVICE 2u
#define RADIANT_ACT_SETCLS_MOTION  3u

#define RADIANT_ACT_U_NONE   0u
#define RADIANT_ACT_U_PCT    1u
#define RADIANT_ACT_U_S      2u
#define RADIANT_ACT_U_100MS  3u
#define RADIANT_ACT_U_10MS   4u
#define RADIANT_ACT_U_MS     5u

/* The value length of a parameter type (5 for bytes, which declares its own). */
uint8_t radiant_act_type_length(uint8_t type);

/* ── The Input class (16) ───────────────────────────────────────────────── */

#define RADIANT_ACT_ACTION_RELEASED 0u
#define RADIANT_ACT_ACTION_PRESSED  1u
#define RADIANT_ACT_ACTION_HELD     2u

#define RADIANT_ACT_FN_UNASSIGNED   0x00u
#define RADIANT_ACT_FN_PRIMARY      0x09u
#define RADIANT_ACT_FN_INCREASE     0x0Au
#define RADIANT_ACT_FN_DECREASE     0x0Bu
#define RADIANT_ACT_FN_MODE         0x0Cu

#define RADIANT_ACT_PAT_PRESS  0u
#define RADIANT_ACT_PAT_LONG   1u
#define RADIANT_ACT_PAT_DOUBLE 2u
#define RADIANT_ACT_PAT_CHORD  3u
#define RADIANT_ACT_SEL_CONTROL  0u
#define RADIANT_ACT_SEL_FUNCTION 1u

#define RADIANT_ACT_A_NOTHING      0u
#define RADIANT_ACT_A_STEP         1u
#define RADIANT_ACT_A_GOTO         2u
#define RADIANT_ACT_A_TOGGLE       3u
#define RADIANT_ACT_A_TRIM         4u
#define RADIANT_ACT_A_MODE         5u
#define RADIANT_ACT_A_PRESET       6u
#define RADIANT_ACT_A_STOP         7u
#define RADIANT_ACT_A_MOMENTARY    8u
#define RADIANT_ACT_A_FRONT_TOGGLE 9u
#define RADIANT_ACT_SLOT_ANY       15u
#define RADIANT_ACT_MAP_ENTRY_BYTES 5u

/* 16.2: q is new against the newest accepted P when (q - P) mod 256 is
 * 1-127; anything is new when there is no P (`have_p` false). */
bool radiant_act_press_is_new(uint8_t q, bool have_p, uint8_t p);

/* 14.4: the 8-bit press id of a page 35 frame from its 2 bits, against P, the
 * newest accepted (`have_p`), and the press open on that control (`have_open`).
 * *Pressed*: the first id 1-4 ahead of P. *Released* and *held*: the open
 * press when its bits match, else P itself when P's match, else the id 1-3
 * ahead of P. So a *released* that comes after its gesture ended is not taken
 * for a new press, which would act twice; a tap whose *pressed* was lost right
 * after exactly 3 wholly unheard presses (or 7, 11, ...) is lost instead. With
 * no P (a new session) the id is the 2 bits themselves. */
uint8_t radiant_act_ri_press_id(uint8_t low2, uint8_t action, bool have_p,
				uint8_t p, bool have_open, uint8_t open_press);

/* 14.4: the smallest counter above `last` (or above -1 with none) whose low
 * 12 bits are `low12`: 1 to 4096 above it; 0 when that would pass
 * 2^32 - 1 (the counter space is used up). */
uint32_t radiant_act_ri_full_counter(uint16_t low12, bool have_last,
				     uint32_t last);

/* ── Ages (14.1, 14.4) ──────────────────────────────────────────────────── */

#define RADIANT_ACT_MAX_AGE_SO_FAR 0xFCu  /* 2.52 s */

/* The maximum age a 4-bit code stands for, ms; 0 is `default_ms`. */
uint32_t radiant_act_max_age_ms(uint8_t code, uint32_t default_ms);
/* The smallest code whose age is at least `ms`. */
uint8_t radiant_act_max_age_code(uint32_t ms);
/* Byte 7 of page 32: 10 ms units, rounded up, saturating at 0xFC. */
uint8_t radiant_act_age_so_far_byte(uint32_t ms);
/* The page 35 age code: 100 ms units, rounded up, 15 = 1.5 s or more. */
uint8_t radiant_act_ri_age_code(uint32_t ms);

/* ── Page 32, the command burst (14.1) ──────────────────────────────────── */

struct radiant_act_cmd_head {
	uint8_t slot;          /* 0-14 */
	uint8_t max_age_code;  /* 0-15 */
	uint8_t session_check; /* the session id's low byte */
	uint32_t counter;
	uint8_t age;           /* age so far, 10 ms */
};

/* Bytes 0-15 of a burst: the head, then the body padded with 0xFF. The tag
 * (bytes 16-23) is radiant_act_auth's. -EINVAL for a body of 0 or more than 8
 * bytes. */
int radiant_act_cmd_encode(const struct radiant_act_cmd_head *h,
			   const uint8_t *body, size_t body_len,
			   uint8_t out[16]);
int radiant_act_cmd_decode(const uint8_t *burst, size_t len,
			   struct radiant_act_cmd_head *h);

/* ── Control Point bodies (15.1) ────────────────────────────────────────── */

/* One parameter of a body layout: width in bytes, flags. */
#define RADIANT_ACT_PF_SIGNED   0x01u
#define RADIANT_ACT_PF_OPTIONAL 0x02u
#define RADIANT_ACT_PF_REASON   0x04u  /* the optional command reason (12.7) */
#define RADIANT_ACT_PF_RAW      0x08u  /* kept as bytes (Query's 7) */

struct radiant_act_param_spec {
	uint8_t width;
	uint8_t flags;
};

struct radiant_act_layout {
	uint8_t count;
	struct radiant_act_param_spec p[7];
};

/* The common layout of an opcode, or NULL (Set Parameter, Get Parameter and
 * Add Controller have their own rules; kind opcodes are the kind's). */
const struct radiant_act_layout *radiant_act_common_layout(uint8_t opcode);

#define RADIANT_ACT_FIELDS_MAX 7u

/* A decoded body. p[i] holds parameter i by the layout; `present` bit i says
 * it was there (a trailing optional 0xFF on RadiANT is absent, 15.1). */
struct radiant_act_fields {
	uint8_t opcode;
	uint8_t count;
	uint8_t present;
	bool incomplete;     /* a required parameter is missing (Set Parameter:
			      * or the value is not its type's length) */
	bool no_layout;      /* an opcode this decoder has no layout for */
	int32_t p[RADIANT_ACT_FIELDS_MAX];
	uint8_t raw[7];      /* Query: bytes 1-7 of a page 70 */
	/* Set Parameter / Get Parameter */
	uint8_t param;
	bool has_index;
	uint8_t index;
	uint8_t value_len;
	uint64_t value;      /* little-endian, at most 5 bytes */
	/* Add Controller (BLE only) */
	uint8_t role;
	uint8_t transport;
	uint8_t key[16];
	uint8_t address_type;
	uint8_t address[6];
	/* the optional command reason, 0xFF absent */
	uint8_t reason;
};

/* What the decoder needs to know of a parameter for Set/Get Parameter:
 * returns true and the type, value length and list flag of `pid`. */
typedef bool (*radiant_act_param_lookup_fn)(void *user, uint8_t pid,
					    uint8_t *type, uint8_t *value_len,
					    bool *is_list);

/* Decode a body. `kind_layout` is the layout of a kind opcode (0x10-0x1F) or
 * NULL; `radiant` reads a page 32 body (trailing optional 0xFF absent; a
 * Get Parameter index of 0xFF absent). Returns 0 or -EINVAL (empty body). */
int radiant_act_body_decode(const uint8_t *body, size_t len, bool radiant,
			    const struct radiant_act_layout *kind_layout,
			    radiant_act_param_lookup_fn lookup, void *user,
			    struct radiant_act_fields *out);

/* The Control Point response: 0x80, opcode, result, response bytes. Returns
 * the length written (3 + resp_len), or -EINVAL when `cap` is short. */
int radiant_act_cp_response_encode(uint8_t opcode, uint8_t result,
				   const uint8_t *resp, size_t resp_len,
				   uint8_t *out, size_t cap);

/* The Status notification's procedure record (23.4, code 1): 9 bytes. */
struct radiant_act_status_proc {
	uint8_t slot;
	uint16_t procedure;
	uint8_t request_opcode;
	uint8_t state;
	uint8_t reason;
	uint8_t progress;
	uint8_t remaining;
};
void radiant_act_status_proc_encode(const struct radiant_act_status_proc *s,
				    uint8_t out[9]);

/* ── Page 33 (14.3), page 34 (17), page 35 (14.4) ───────────────────────── */

struct radiant_act_p33 {
	uint8_t state;
	uint8_t slot;
	uint16_t procedure;
	uint8_t reason;
	uint8_t progress;
	uint8_t remaining;
	uint8_t seq;
	uint8_t reason_class;
};
void radiant_act_p33_encode(const struct radiant_act_p33 *p, uint8_t out[8]);
int radiant_act_p33_decode(const uint8_t page[8], struct radiant_act_p33 *p);

struct radiant_act_p34 {
	uint16_t event;
	uint8_t code;
	uint8_t data[4];
};
void radiant_act_p34_encode(const struct radiant_act_p34 *p, uint8_t out[8]);
int radiant_act_p34_decode(const uint8_t page[8], struct radiant_act_p34 *p);

struct radiant_act_p35 {
	uint8_t control;
	uint8_t action;     /* 0-3; 3 is refused by the component */
	uint8_t press_lo;   /* bits 0-1 of the press id */
	uint16_t counter_lo;/* bits 0-11 of the counter */
	uint8_t age_code;
};
/* Bytes 0-3 (the tag, bytes 4-7, is radiant_act_auth's). */
void radiant_act_p35_head(const struct radiant_act_p35 *p, uint8_t out[4]);
int radiant_act_p35_decode(const uint8_t page[8], struct radiant_act_p35 *p);

/* ── Discovery: pages 48 and 49 (18), page 49 subpage 3 (28.2.3) ────────── */

struct radiant_act_p48 {
	uint8_t kind;
	uint32_t session_id;
	uint8_t config_rev;
	uint8_t state_rev;
};
void radiant_act_p48_encode(const struct radiant_act_p48 *p, uint8_t out[8]);
int radiant_act_p48_decode(const uint8_t page[8], struct radiant_act_p48 *p);

struct radiant_act_p49_policy {
	uint8_t pairing_policy; /* bits 0-1 */
	bool button_window;
	bool app_route;
	bool ble_level4;
	bool has_ble;
	bool has_radiant;
	bool x_auth;
	uint8_t open_role;
	uint8_t latency_radiant;
	uint8_t latency_ble;
	uint8_t comm_loss;
	uint16_t t_s;
};

struct radiant_act_p49 {
	uint8_t subpage;
	union {
		struct {
			uint32_t features;
			uint8_t profile_version;
			uint8_t table_size;
		} features;
		struct radiant_act_p49_policy policy;
		struct {
			uint16_t set_00;
			uint16_t set_10;
			uint16_t set_20;
		} commands;
		struct {
			uint8_t generation;  /* low 8 bits of G */
			uint16_t key_epoch;
			uint32_t message_index; /* uint24 */
		} anchor;
	};
};
/* -EINVAL for a subpage other than 0-3. */
int radiant_act_p49_encode(const struct radiant_act_p49 *p, uint8_t out[8]);
int radiant_act_p49_decode(const uint8_t page[8], struct radiant_act_p49 *p);

/* The policy byte as page 49 subpage 1 byte 2 and the Feature characteristic
 * carry it. */
uint8_t radiant_act_policy_byte(const struct radiant_act_p49_policy *p);

/* ── Parameters: pages 50 and 51 (19) ───────────────────────────────────── */

struct radiant_act_p50_form {
	uint8_t parameter;
	uint8_t type;
	bool writable;
	bool list;
	bool stationary;
	bool persists;
	uint8_t set_class;
	uint8_t unit;
	uint8_t list_length;
	uint8_t value_length;
};
void radiant_act_p50_form_encode(const struct radiant_act_p50_form *p,
				 uint8_t out[8]);
int radiant_act_p50_form_decode(const uint8_t page[8],
				struct radiant_act_p50_form *p);
/* Subpages 1-4: the value bytes (at most 5), 0xFF padding. */
void radiant_act_p50_value_encode(uint8_t parameter, uint8_t subpage,
				  const uint8_t *data, size_t len,
				  uint8_t out[8]);
/* Subpages 0x10-0x13: the name chunk of `entry`. */
void radiant_act_p50_name_encode(uint8_t parameter, uint8_t subpage,
				 uint8_t entry, const uint8_t chunk[4],
				 uint8_t out[8]);

/* Page 51: index 0xFF for a scalar; the value's bytes, 0xFF padding. */
void radiant_act_p51_encode(uint8_t parameter, uint8_t index,
			    const uint8_t *data, size_t len, uint8_t out[8]);

/* ── Page 52 (20.1), page 53 (20.2), page 57 (21) ───────────────────────── */

struct radiant_act_p52_summary {
	uint8_t activity;
	uint8_t used;
	uint8_t total;
	uint8_t authority;
	uint8_t window;
};
void radiant_act_p52_summary_encode(const struct radiant_act_p52_summary *p,
				    uint8_t out[8]);

struct radiant_act_p52_row {
	uint8_t row;
	uint8_t role;
	uint8_t transport;
	bool session_active;
	bool description_held;
	uint16_t key_id_lo;
	uint8_t battery;
	uint8_t battery_status;
	uint8_t description_rev;
};
void radiant_act_p52_row_encode(const struct radiant_act_p52_row *p,
				uint8_t out[8]);

struct radiant_act_fault {
	uint8_t severity;
	uint8_t part;
	uint8_t failure;
	uint8_t maker_code;
};
void radiant_act_p53_fault_encode(uint8_t index, uint8_t count,
				  const struct radiant_act_fault *f,
				  uint8_t out[8]);
void radiant_act_p53_failed_encode(uint8_t slot, uint32_t failed,
				   uint8_t rate_capped, uint8_t out[8]);

/* Page 57: a declaration record, `id` then up to 6 value bytes (0xFF pad). */
void radiant_act_p57_encode(uint8_t id, const uint8_t *value, size_t len,
			    uint8_t out[8]);

/* ── Page 60 and 61, pairing on RadiANT (28.1) ──────────────────────────── */

#define RADIANT_ACT_PAIR_KEY_FRAMES   6u
#define RADIANT_ACT_PAIR_BEACON_COUNT 7u
#define RADIANT_ACT_PAIR_ROOT_FRAMES  5u
#define RADIANT_ACT_PAIR_ROOT_SET     30u
#define RADIANT_ACT_PAIR_SET_BYTES    36u

#define RADIANT_ACT_PAIR_ACCEPTED   0u
#define RADIANT_ACT_PAIR_FAILED     1u
#define RADIANT_ACT_PAIR_TABLE_FULL 2u
#define RADIANT_ACT_PAIR_INCOMPLETE 3u

struct radiant_act_p60_beacon {
	uint8_t kind;
	uint8_t window;
	bool has_ble;
	bool x_auth;
	uint16_t position;
	uint8_t room;
	uint8_t remaining_s;
};
void radiant_act_p60_beacon_encode(const struct radiant_act_p60_beacon *p,
				   uint8_t out[8]);
void radiant_act_p60_result_encode(uint8_t status, uint8_t slot,
				   uint32_t key_id, uint8_t out[8]);
/* A key frame from a 36-byte set: page 60 index 1-6, page 61 index 0-5.
 * -EINVAL otherwise. */
int radiant_act_key_frame_encode(uint8_t page, uint8_t index,
				 const uint8_t set[36], uint8_t out[8]);
/* A root frame, index 0-4, of a 30-byte root set. */
int radiant_act_root_frame_encode(uint8_t index, const uint8_t set[30],
				  uint8_t out[8]);

enum radiant_act_pair_frame {
	RADIANT_ACT_PF_NONE = 0,
	RADIANT_ACT_PF_BEACON,
	RADIANT_ACT_PF_RESULT,
	RADIANT_ACT_PF_KEY,
	RADIANT_ACT_PF_ROOT,
};
struct radiant_act_pair_decoded {
	uint8_t page;
	enum radiant_act_pair_frame frame;
	uint8_t index;
	uint8_t chunk[6];
	struct radiant_act_p60_beacon beacon;
	uint8_t status;
	uint8_t slot;
	uint32_t key_id;
};
void radiant_act_pair_decode(const uint8_t page[8],
			     struct radiant_act_pair_decoded *out);

/* ── Page 70, requests (22) ─────────────────────────────────────────────── */

#define RADIANT_ACT_REQ_DATA_PAGE 1u
#define RADIANT_ACT_REQ_RECORDS   0x40u

#define RADIANT_ACT_RACP_REPORT        1u
#define RADIANT_ACT_RACP_ABORT         3u
#define RADIANT_ACT_RACP_REPORT_NUMBER 4u
#define RADIANT_ACT_RACP_OP_ALL        1u
#define RADIANT_ACT_RACP_OP_LE         2u
#define RADIANT_ACT_RACP_OP_GE         3u
#define RADIANT_ACT_RACP_OP_FIRST      5u
#define RADIANT_ACT_RACP_OP_LAST       6u
#define RADIANT_ACT_RACP_SUCCESS       1u
#define RADIANT_ACT_RACP_NO_RECORDS    6u
#define RADIANT_ACT_FILTER_EVENT       0x01u

struct radiant_act_p70 {
	uint8_t command_type;   /* 1 data page, 0x40 records */
	/* data page */
	uint16_t serial;
	uint8_t descriptor_1;
	uint8_t descriptor_2;
	uint8_t page;
	/* records */
	uint16_t operand;
	uint8_t racp_opcode;
	uint8_t op;
	uint8_t filter_type;
	/* both */
	uint8_t times;
	bool acknowledged;
};
int radiant_act_p70_encode(const struct radiant_act_p70 *p, uint8_t out[8]);
/* Decodes either command type; any other type sets command_type and returns
 * 0 with nothing else filled in. */
int radiant_act_p70_decode(const uint8_t page[8], struct radiant_act_p70 *p);

/* ── Pages 80-82, as the reference model sends them ─────────────────────── */

void radiant_act_p80_encode(uint8_t out[8]);
void radiant_act_p81_encode(uint16_t devnum, uint8_t out[8]);
/* `level` 0xFF unknown. */
void radiant_act_p82_encode(uint8_t level, uint8_t out[8]);

/* ── Measurement record (12.6) and page 1 byte 7 (12.5) ─────────────────── */

struct radiant_act_record {
	uint8_t quantity;
	uint16_t value;      /* raw 16 bits; the dictionary says the sign */
	uint8_t validity;
	uint8_t source;
	uint8_t calibration;
	bool used;
	bool triggered;
	uint16_t age_ms;
	uint8_t seq;
};
void radiant_act_record_encode(uint8_t page, const struct radiant_act_record *r,
			       uint8_t out[8]);
int radiant_act_record_decode(const uint8_t data[8],
			      struct radiant_act_record *r);

/* Page 1 byte 7 is the X_AUTH slot: 0xFF without X_AUTH (12.5, 28.2.1). */
#define RADIANT_ACT_PAGE1_XAUTH_BYTE 7u
static inline void radiant_act_page1_xauth_set(uint8_t page[8], uint8_t b)
{
	page[RADIANT_ACT_PAGE1_XAUTH_BYTE] = b;
}

/* ── The burst carriage (14.1, 14.3) ────────────────────────────────────── */

/* ANT burst sequence numbers: 0 for the first packet, then 1, 2, 3, 1, ... */
static inline uint8_t radiant_act_burst_seq(uint8_t i)
{
	return i == 0u ? 0u : (uint8_t)(1u + (i - 1u) % 3u);
}

/* Joins the 8-byte packets of one burst of at most 3. A packet out of
 * sequence drops what was held. */
struct radiant_act_burst_asm {
	uint8_t buf[RADIANT_ACT_BURST_BYTES];
	uint8_t n;
	uint8_t expect;
};
void radiant_act_burst_asm_reset(struct radiant_act_burst_asm *a);
/* Returns the burst length when `last` completes one (the bytes in a->buf),
 * 0 while incomplete or after a drop. */
size_t radiant_act_burst_asm_feed(struct radiant_act_burst_asm *a,
				  uint8_t seq, bool last,
				  const uint8_t payload[8]);

/* ── Little-endian helpers ──────────────────────────────────────────────── */

static inline void radiant_act_put_le(uint8_t *p, uint64_t v, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		p[i] = (uint8_t)(v >> (8u * i));
	}
}

static inline uint64_t radiant_act_get_le(const uint8_t *p, unsigned n)
{
	uint64_t v = 0;

	for (unsigned i = 0; i < n; i++) {
		v |= (uint64_t)p[i] << (8u * i);
	}
	return v;
}

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_ACTUATOR_H_ */
