/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_shifting.h - controlled shifting: the gear changer,
 * Equipment Component kind 7 (device type 0x67, provisional), on the
 * kind-agnostic core (radiant_act_core.h).
 *
 * Provenance: this project's own specification, docs/radiant-shifting.md
 * (and the common model of docs/radiant-actuator.md); no ANT+ document and
 * no maker's firmware was read for it. The reference model is
 * tools/ant_component.py class GearChanger; this file follows it rule for
 * rule, and tools/ec_kind_parity.py shifting checks it against it.
 *
 * What the kind adds to the core:
 *   - gears 0..count-1 from the easiest (3.2), the gear count parameter 16
 *     (unset: every shift *blocked: not configured*, 3.1);
 *   - SHIFT (0x10), SET_GEAR (0x11), TOGGLE (0x12, two gears), RECOVER
 *     (0x13, feature bit 21), TRIM (0x14, bit 17), STOP and CANCEL, and the
 *     input actions step, go to, toggle, trim, front toggle and stop;
 *   - steps add to the target (3.9): a bounded wait (declaration 17 byte
 *     5), a reverse tap cancels the waiting step, limits against the target,
 *     a waiting step checked again before it starts, SET_GEAR replaces the
 *     target, STOP / a fault / a lost position clear the wait;
 *   - the default map of 3.5 (harder, easier, a side for an unassigned
 *     control, front functions, adjust), event 16 for an input with no
 *     action, the protection guard (event 18), *blocked: busy* (event 17);
 *   - the group (3.6, 3.7): as a primary, the forwarding of front actions
 *     to a member through a member link (struct radiant_act_shifting_link),
 *     the member's result as the result, *failed: member missing* and
 *     *failed: timeout*, and the automatic chord entry of rule 5; as a
 *     front member, the rear gear heard directly and its staleness;
 *   - an impact release, the automatic mode's shifts (event 2), page 1,
 *     page 2, declarations 16-19, parameters 16-26 and Gear Changer Data
 *     (0x0170) with its notification on a change (section 10).
 *
 * Kernel-free, no allocation: the native_sim tests compile it unchanged.
 */
#ifndef RADIANT_ACT_SHIFTING_H_
#define RADIANT_ACT_SHIFTING_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_ACT_SHIFTING_DEVICE_TYPE 0x67u

/* Gear changer types (declaration 16 byte 2). */
#define RADIANT_ACT_SHIFTING_OTHER     0u
#define RADIANT_ACT_SHIFTING_REAR      1u
#define RADIANT_ACT_SHIFTING_FRONT     2u
#define RADIANT_ACT_SHIFTING_HUB       3u
#define RADIANT_ACT_SHIFTING_GEARBOX   4u
#define RADIANT_ACT_SHIFTING_TWO_SPEED 5u
#define RADIANT_ACT_SHIFTING_CVT       6u

/* Input functions of the kind (3.4). */
#define RADIANT_ACT_SHIFTING_FN_HARDER       0x10u
#define RADIANT_ACT_SHIFTING_FN_EASIER       0x11u
#define RADIANT_ACT_SHIFTING_FN_FRONT_HARDER 0x12u
#define RADIANT_ACT_SHIFTING_FN_FRONT_EASIER 0x13u
#define RADIANT_ACT_SHIFTING_FN_FRONT_TOGGLE 0x14u
#define RADIANT_ACT_SHIFTING_FN_ADJUST       0x15u

/* Sides of a lever's description (record 0 byte 2 bits 0-1). */
#define RADIANT_ACT_SHIFTING_SIDE_LEFT  1u
#define RADIANT_ACT_SHIFTING_SIDE_RIGHT 2u

/* Kind opcodes (5.4). */
#define RADIANT_ACT_SHIFTING_OP_SHIFT    0x10u
#define RADIANT_ACT_SHIFTING_OP_SET_GEAR 0x11u
#define RADIANT_ACT_SHIFTING_OP_TOGGLE   0x12u
#define RADIANT_ACT_SHIFTING_OP_RECOVER  0x13u
#define RADIANT_ACT_SHIFTING_OP_TRIM     0x14u

/* Kind parameters (5.5). */
#define RADIANT_ACT_SHIFTING_P_GEAR_COUNT   16u
#define RADIANT_ACT_SHIFTING_P_GEAR_TABLE   17u
#define RADIANT_ACT_SHIFTING_P_TRIM         18u
#define RADIANT_ACT_SHIFTING_P_HOLD_DELAY   19u
#define RADIANT_ACT_SHIFTING_P_REPEAT       20u
#define RADIANT_ACT_SHIFTING_P_MAX_PER_HOLD 21u
#define RADIANT_ACT_SHIFTING_P_CHORD_WINDOW 22u
#define RADIANT_ACT_SHIFTING_P_AUTO_CHORD   23u
#define RADIANT_ACT_SHIFTING_P_LONG_PRESS   24u
#define RADIANT_ACT_SHIFTING_P_DOUBLE       25u
#define RADIANT_ACT_SHIFTING_P_LOW_BATTERY  26u

/* Kind feature bits (5.3). */
#define RADIANT_ACT_SHIFTING_FB_GEAR_TABLE (1u << 16)
#define RADIANT_ACT_SHIFTING_FB_TRIM       (1u << 17)
#define RADIANT_ACT_SHIFTING_FB_RECORDS    (1u << 18)
#define RADIANT_ACT_SHIFTING_FB_PRIMARY    (1u << 19)
#define RADIANT_ACT_SHIFTING_FB_LOCAL      (1u << 20)
#define RADIANT_ACT_SHIFTING_FB_RECOVER    (1u << 21)
#define RADIANT_ACT_SHIFTING_FB_CHORD      (1u << 22)
#define RADIANT_ACT_SHIFTING_FB_MAP        (1u << 23)
#define RADIANT_ACT_SHIFTING_FB_TEACH      (1u << 24)

/* Events (5.4). */
#define RADIANT_ACT_SHIFTING_EV_NO_ACTION  16u
#define RADIANT_ACT_SHIFTING_EV_BUSY       17u
#define RADIANT_ACT_SHIFTING_EV_PROTECTION 18u

/* The impact release's fault (SH 6 rule 4; page 53: severity, part,
 * failure), as radiant_act_shifting_impact() raises it: not working,
 * mechanism, disconnected (the motor let go of the linkage; future
 * components 2.14, owner ruling 22). RECOVER clears this one alone; any
 * other fault stays, with its motion gate. */
#define RADIANT_ACT_SHIFTING_FAULT_IMPACT_SEV  2u
#define RADIANT_ACT_SHIFTING_FAULT_IMPACT_PART 5u
#define RADIANT_ACT_SHIFTING_FAULT_IMPACT_FAIL 3u

/* Page 2 byte 7, the source of the current gear (5.2). */
#define RADIANT_ACT_SHIFTING_GS_NONE       0u
#define RADIANT_ACT_SHIFTING_GS_LEVER      1u
#define RADIANT_ACT_SHIFTING_GS_COMMAND    2u
#define RADIANT_ACT_SHIFTING_GS_PRIMARY    3u
#define RADIANT_ACT_SHIFTING_GS_AUTOMATION 4u
#define RADIANT_ACT_SHIFTING_GS_LOCAL      5u
#define RADIANT_ACT_SHIFTING_GS_UNKNOWN    15u

/* Measurement record quantities (5.2, page 3). */
#define RADIANT_ACT_SHIFTING_Q_GROUP_GEAR 26u
#define RADIANT_ACT_SHIFTING_Q_CADENCE    27u

/* Gear Changer Data (BLE, section 10). */
#define RADIANT_ACT_SHIFTING_DATA_ALIAS      0x0170u
#define RADIANT_ACT_SHIFTING_DATA_F_COUNTERS 0x0002u
#define RADIANT_ACT_SHIFTING_DATA_F_RECORDS  0x0004u
#define RADIANT_ACT_SHIFTING_DATA_FIXED      8u
#define RADIANT_ACT_SHIFTING_DATA_COUNTERS   7u
#define RADIANT_ACT_SHIFTING_DATA_RECORDS    2u   /* records in one value */
#define RADIANT_ACT_SHIFTING_DATA_MAX                                     \
	(RADIANT_ACT_SHIFTING_DATA_FIXED + RADIANT_ACT_SHIFTING_DATA_COUNTERS + \
	 1u + 6u * RADIANT_ACT_SHIFTING_DATA_RECORDS)

/* A primary's forwarding (3.6): an unanswered member is asked again after
 * this, and given up after twice this (the model's FORWARD_TIMEOUT_MS). */
#define RADIANT_ACT_SHIFTING_FORWARD_TIMEOUT_MS 1000

#ifndef RADIANT_ACT_SHIFTING_WAITING_MAX
#define RADIANT_ACT_SHIFTING_WAITING_MAX 4u   /* the steps kept waiting */
#endif
#ifndef RADIANT_ACT_SHIFTING_MEMBERS
#define RADIANT_ACT_SHIFTING_MEMBERS 2u
#endif
#ifndef RADIANT_ACT_SHIFTING_FORWARDS
#define RADIANT_ACT_SHIFTING_FORWARDS 4u
#endif

/* One gear table entry (declaration 18, parameter 17). */
struct radiant_act_shifting_gear {
	uint8_t value_kind;     /* 0 teeth, 1 ratio in 0.001 */
	uint16_t value;
};

/* A gear changer as built. */
struct radiant_act_shifting_config {
	uint8_t type;            /* RADIANT_ACT_SHIFTING_REAR, ... */
	uint8_t max_gears;       /* declaration 16 byte 4 */
	uint8_t max_per_command; /* declaration 16 byte 5 */
	uint16_t shift_time_ms;  /* one gear */
	uint8_t max_waiting;     /* declaration 17 byte 5, 1-WAITING_MAX */
	uint8_t trim_steps;      /* 0: no trim (feature bit 17 clear) */
	bool primary;            /* bit 19: forwards to its group */
	bool accepts_routed;     /* declaration 16 byte 3 bit 5 */
	bool local_control;      /* bit 20 */
	bool recover;            /* bit 21: an impact release and RECOVER */
	bool measured;           /* completion basis measured, else assumed */
	bool stationary_shift;   /* declaration 16 byte 3 bit 0 */
	uint8_t gear_count;      /* parameter 16 at the start; 0xFF not set */
	uint8_t gear;            /* the gear at the start */
	const struct radiant_act_shifting_gear *table;  /* NULL: none */
	uint8_t table_n;
};

/* A primary's link to one member of its group (3.6): the controller that
 * holds the member's *bike coordinator* slot, on BLE or RadiANT (owner
 * ruling 2026-12-16: BLE when both have it). The body is the Control Point
 * body (opcode first, the command reason last). */
struct radiant_act_shifting_link {
	/* Send a command: true and its handle, false when the member cannot be
	 * reached (*failed: member missing*). */
	bool (*send)(void *user, const uint8_t *body, size_t len,
		     int64_t max_age_ms, uint32_t *handle);
	/* The member's newest result for `handle`: true and (state, reason). */
	bool (*result)(void *user, uint32_t handle, uint8_t *state,
		       uint8_t *reason);
	/* The same command again with its age so far: false when it cannot go
	 * (unreachable, or past 2.52 s). */
	bool (*retransmit)(void *user, uint32_t handle);
};

struct radiant_act_shifting_member {
	bool used;
	uint8_t index;           /* the group's member number, 1-15 */
	uint8_t type;            /* its gear changer type */
	bool accepts_routed;
	const struct radiant_act_shifting_link *link;
	void *user;
};

struct radiant_act_shifting_forward {
	bool used;
	uint8_t proc;            /* pool index of the input or command */
	uint32_t serial;         /* that procedure's serial */
	uint8_t member;          /* index into members[] */
	uint32_t handle;
	radiant_act_ms_t t0;
	bool asked_again;        /* retransmit() asked, once, after 1 s */
	bool resent;             /* and it went */
};

/* The kind's state (radiant_act_core.kind_state). */
struct radiant_act_shifting {
	struct radiant_act_shifting_config cfg;
	uint8_t gear;
	int16_t target;          /* the requested gear, -1 none */
	/* steps waiting behind the move in progress (3.9), oldest first */
	uint8_t wq[RADIANT_ACT_SHIFTING_WAITING_MAX];
	uint32_t wq_serial[RADIANT_ACT_SHIFTING_WAITING_MAX];
	uint8_t wq_n;
	bool has_step_t;
	radiant_act_ms_t step_t;
	bool stop_at_next;
	int8_t trim;             /* always the same as parameter 18 */
	bool trim_unsaved;       /* TRIM changed it at trim_t, not stored yet */
	radiant_act_ms_t trim_t;
	uint8_t shift_count;     /* 4 bits on page 1 */
	uint8_t refused_easier;
	uint8_t refused_harder;
	uint8_t failed;
	bool position_lost;
	bool low_battery_set;    /* parameter 26 has had the maker's value */
	uint8_t gear_source;
	/* the group */
	struct radiant_act_shifting_member members[RADIANT_ACT_SHIFTING_MEMBERS];
	struct radiant_act_shifting_forward fwd[RADIANT_ACT_SHIFTING_FORWARDS];
	uint8_t nfwd;
	bool chord_done;
	bool has_heard;
	uint8_t heard_gear;
	uint8_t heard_count;
	radiant_act_ms_t heard_t;
	/* protection (5.4): true refuses a move to `gear`. NULL: none. */
	bool (*protection)(void *user, uint8_t gear);
	void *protection_user;
	/* Gear Changer Data notifications (section 10); NULL: none. */
	void (*notify)(void *user, const uint8_t *value, size_t len);
	void *notify_user;
	bool has_notified;
	uint8_t notified[5];     /* Data bytes 2-6 last notified */
	uint16_t dropped;        /* waiting steps a full pool reclaimed */
};

extern const struct radiant_act_kind_ops radiant_act_shifting_ops;

/* The reference model's defaults: a 12-speed rear derailleur, three gears a
 * command, 60 ms a gear, two waiting steps, no trim, RECOVER, not
 * configured, gear 0, shifts while stationary. */
void radiant_act_shifting_config_defaults(struct radiant_act_shifting_config *gc);
/* The kind's state before radiant_act_core_init(). -EINVAL for a
 * configuration out of its declared bounds. */
int radiant_act_shifting_init(struct radiant_act_shifting *s,
			      const struct radiant_act_shifting_config *gc);
/* The kind's part of the core's configuration, after
 * radiant_act_config_defaults(cfg, RADIANT_ACT_KIND_GEAR_CHANGER): opcodes,
 * features, modes, latency (A on RadiANT, B on BLE), room for two rider
 * remotes and a configuration app (4). */
void radiant_act_shifting_configure(const struct radiant_act_shifting_config *gc,
				    struct radiant_act_config *cfg);
/* The time without a TRIM after which the trim is stored (5.5). */
#define RADIANT_ACT_SHIFTING_TRIM_SAVE_MS 5000

/* After radiant_act_core_init() and the app's stored parameters: the
 * starting gear count (parameter 16) unless one was restored, the trim from
 * parameter 18 (0 when a stored one is beyond the trim steps), and the
 * low-battery threshold in use from parameter 26 (the maker's
 * cfg.low_battery, or the restored one). */
void radiant_act_shifting_start(struct radiant_act_core *c);

/* The gear count, or -1 when not configured. */
int radiant_act_shifting_count(const struct radiant_act_core *c);

/* An impact release (6.4): a fault, basis unknown, the move in progress
 * and every waiting step end *failed: position unknown*. */
void radiant_act_shifting_impact(struct radiant_act_core *c, radiant_act_ms_t now);
/* An automatic shift of the gear changer's own automation (3.8): taken
 * only in automatic mode, with no override and a configured gear in range;
 * event 2 with `reason`. */
bool radiant_act_shifting_automatic(struct radiant_act_core *c,
				    radiant_act_ms_t now, uint8_t gear,
				    uint8_t reason);

/* The group (3.6, 3.7). The member `index` of a primary's group, reached by
 * `link`; replaces one with the same index. -ENOMEM: no room. */
int radiant_act_shifting_attach_member(struct radiant_act_core *c,
				       uint8_t index, uint8_t type,
				       bool accepts_routed,
				       const struct radiant_act_shifting_link *link,
				       void *user);
void radiant_act_shifting_detach_member(struct radiant_act_core *c,
					uint8_t index);
/* As a member: the slot its primary holds (a forwarded rider input from it
 * keeps the rider's rank, 3.6). 0xFF: none. */
void radiant_act_shifting_set_primary_slot(struct radiant_act_core *c,
					   uint8_t slot);
/* Direct listening (3.7): another member's page 1 heard `age_ms` ago. */
void radiant_act_shifting_hear_member(struct radiant_act_core *c,
				      radiant_act_ms_t now,
				      const uint8_t page1[8], int64_t age_ms);
/* The heard gear a front trims by: its gear, or -1 (neutral trim) when
 * none was heard or it is older than the listening timeout (parameter 7). */
int radiant_act_shifting_front_trim(struct radiant_act_core *c,
				    radiant_act_ms_t now);
/* Rule 5 of 3.5, run when a member joins and when a lever describes
 * itself: true when it wrote the chord entry. */
bool radiant_act_shifting_auto_chord(struct radiant_act_core *c);

/* ── Codecs ─────────────────────────────────────────────────────────────── */

struct radiant_act_shifting_p1 {
	uint8_t seq;
	uint8_t mode;
	uint8_t gear;
	uint8_t requested_gear;
	uint8_t gear_count;
	uint8_t basis;
	bool moving;
	bool fault;
	bool rider_override;
	bool request_present;
	bool hold_active;
	uint8_t shift_count;
	uint8_t last_procedure;
};

void radiant_act_shifting_p1_encode(const struct radiant_act_shifting_p1 *p,
				    uint8_t out[8]);
int radiant_act_shifting_p1_decode(const uint8_t in[8],
				   struct radiant_act_shifting_p1 *p);

struct radiant_act_shifting_p2 {
	uint8_t seq;
	bool automatic_seen;
	int8_t trim;            /* -126 (0x82): not supported */
	uint8_t refused_easier;
	uint8_t refused_harder;
	uint8_t failed;
	uint8_t decision_reason;
	uint8_t source;
};

void radiant_act_shifting_p2_encode(const struct radiant_act_shifting_p2 *p,
				    uint8_t out[8]);
int radiant_act_shifting_p2_decode(const uint8_t in[8],
				   struct radiant_act_shifting_p2 *p);

/* A measurement record (page 3, future-components 2.5). */
struct radiant_act_shifting_record {
	uint8_t quantity;
	uint16_t value;
	uint8_t validity;
	uint8_t source;
	uint8_t calibration;
	bool used_now;
	bool triggered_last;
	uint16_t age;
	uint8_t seq;
};

void radiant_act_shifting_p3_encode(const struct radiant_act_shifting_record *r,
				    uint8_t out[8]);
int radiant_act_shifting_p3_decode(const uint8_t in[8],
				   struct radiant_act_shifting_record *r);

/* Declarations 16-19 (page 57). */
struct radiant_act_shifting_decl16 {
	uint8_t type;
	uint8_t capabilities;   /* byte 3 bits 0-5 */
	uint8_t max_gears;
	uint8_t max_per_command;
	uint16_t shift_time_ms;
};

struct radiant_act_shifting_decl17 {
	uint8_t wake_sources;
	uint8_t awake_10s;
	uint8_t keepalive_10ms;
	uint8_t max_waiting;
	uint8_t standby_5ms;
};

void radiant_act_shifting_decl16_encode(const struct radiant_act_shifting_decl16 *d,
					uint8_t out[8]);
int radiant_act_shifting_decl16_decode(const uint8_t in[8],
				       struct radiant_act_shifting_decl16 *d);
void radiant_act_shifting_decl17_encode(const struct radiant_act_shifting_decl17 *d,
					uint8_t out[8]);
int radiant_act_shifting_decl17_decode(const uint8_t in[8],
				       struct radiant_act_shifting_decl17 *d);
void radiant_act_shifting_decl18_encode(uint8_t gear, uint8_t entries,
					uint8_t value_kind, uint16_t value,
					uint8_t out[8]);
int radiant_act_shifting_decl18_decode(const uint8_t in[8], uint8_t *gear,
				       uint8_t *entries, uint8_t *value_kind,
				       uint16_t *value);
void radiant_act_shifting_decl19_encode(uint8_t steps, uint16_t step_size,
					uint8_t out[8]);
int radiant_act_shifting_decl19_decode(const uint8_t in[8], uint8_t *steps,
				       uint16_t *step_size);

/* Gear Changer Data (section 10). */
struct radiant_act_shifting_data {
	uint16_t flags;
	uint8_t mode;
	uint8_t gear;
	uint8_t requested_gear;
	uint8_t gear_count;
	uint8_t state;           /* page 1 byte 5, bits 0-6 */
	uint8_t shift_count;
	uint8_t last_procedure;
	/* flags bit 1 */
	struct radiant_act_shifting_p2 counters;
	/* flags bit 2 */
	uint8_t nrecords;
	struct radiant_act_shifting_record records[RADIANT_ACT_SHIFTING_DATA_RECORDS];
	int unknown_flag;        /* decode: the first flag it could not read */
};

int radiant_act_shifting_data_encode(const struct radiant_act_shifting_data *d,
				     uint8_t *out, size_t cap);
int radiant_act_shifting_data_decode(const uint8_t *in, size_t len,
				     struct radiant_act_shifting_data *d);
/* The value now: page 1's fields and the counters group. */
int radiant_act_shifting_data(struct radiant_act_core *c, uint8_t *out,
			      size_t cap);

/* Page 1 and page 2 of the gear changer now (byte 7 0xFF on page 1). */
void radiant_act_shifting_page1_raw(struct radiant_act_core *c, uint8_t out[8]);
void radiant_act_shifting_page2_raw(struct radiant_act_core *c, uint8_t out[8]);

/* ── The stock 0x22 leader beside the kind (section 9) ──────────────────── */

/* The 0x22 fields a primary, or a lone gear changer, fills from the gear
 * state of each gear changer of its drivetrain (radiant_profile_shift.h
 * page 1 and page 4). Gears keep the kind's numbering: 0 is the easiest
 * gear, which is the innermost for both derailleurs (3.2), as 0x22 counts.
 * A gear count past the 0x22 field (31 rear, 7 front) reads unknown. */
struct radiant_act_shifting_leader {
	uint8_t gear_rear;          /* 31 unknown */
	uint8_t gear_front;         /* 7 unknown */
	uint8_t total_rear;         /* 0 unknown */
	uint8_t total_front;
	uint8_t invalid_in_rear;    /* page 2 refused at the easier limit */
	uint8_t invalid_out_rear;   /* page 2 refused at the harder limit */
	uint8_t invalid_in_front;
	uint8_t invalid_out_front;
	uint8_t fail_rear;          /* page 2 failed shifts */
	uint8_t fail_front;
	bool trim;                  /* page 4 has values (the leader's own trim) */
	uint8_t max_rear;           /* outboard-most trim index */
	uint8_t max_front;
	uint8_t trim_rear;          /* current trim index, 0 the inboard-most */
	uint8_t trim_front;
};

#define RADIANT_ACT_SHIFTING_LEADER_BYTES 15u

/* The fill, from page bytes alone: the leader's own type, its trim steps
 * (declaration 19, 0 none), its page 1 and page 2, and the other gear
 * changer's page 1 and page 2 as last heard (NULL: none, or stale). The
 * other gear changer is the other side: the rear when the leader is a
 * front derailleur, otherwise the front.
 * OWNER-PENDING: page 4 carries only the leader's own trim; the member's
 * side reads 0/0 (no trim range), since its step count is not heard. */
void radiant_act_shifting_leader_fill(uint8_t own_type, uint8_t trim_steps,
				      const uint8_t own_p1[8],
				      const uint8_t own_p2[8],
				      const uint8_t *member_p1,
				      const uint8_t *member_p2,
				      struct radiant_act_shifting_leader *out);
/* The same from the gear changer now. */
void radiant_act_shifting_leader(struct radiant_act_core *c,
				 const uint8_t *member_p1,
				 const uint8_t *member_p2,
				 struct radiant_act_shifting_leader *out);
/* The leader's fields as 15 bytes in struct order (trim as 0/1), for the
 * parity transcripts. */
void radiant_act_shifting_leader_pack(const struct radiant_act_shifting_leader *l,
				      uint8_t out[RADIANT_ACT_SHIFTING_LEADER_BYTES]);
/* An event page 34 of the kind's code 16 (an input with no action) whose
 * function is *auxiliary 1-8*: true, and the 0x22 page 2 event: `type` 0
 * single, 1 double, 2 long press (the pattern as the gear changer timed
 * it), `id` the function set 1-8. False for anything else. */
bool radiant_act_shifting_leader_event(const uint8_t page34[8], uint8_t *type,
				       uint8_t *id);

/* Control Point bodies (5.4): the length written. `reason` 0xFF: none. */
size_t radiant_act_shifting_shift_body(uint8_t seq, int8_t n, uint8_t reason,
				       uint8_t out[4]);
size_t radiant_act_shifting_set_gear_body(uint8_t gear, uint8_t reason,
					  uint8_t out[3]);
size_t radiant_act_shifting_toggle_body(uint8_t seq, uint8_t reason,
					uint8_t out[3]);
size_t radiant_act_shifting_trim_body(uint8_t seq, int8_t n, uint8_t reason,
				      uint8_t out[4]);
/* INPUT, the common 0x08 (5.4): 7 bytes. */
size_t radiant_act_shifting_input_body(uint8_t seq, uint8_t control,
				       uint8_t function, uint8_t action,
				       uint8_t press_id, uint8_t press_age_10ms,
				       uint8_t out[7]);
/* The layouts of the kind's opcodes 0x10-0x14 (radiant_act_body_decode). */
extern const struct radiant_act_layout *const radiant_act_shifting_layouts[5];

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_SHIFTING_H_ */
