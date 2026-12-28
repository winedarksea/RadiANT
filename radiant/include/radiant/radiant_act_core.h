/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_core.h - the kind-agnostic control core of an Equipment
 * Component (docs/radiant-actuator.md Parts 2 and 3; radiant-dual-radio.md
 * is the guideline).
 *
 * Provenance: this project's own specification. The reference model is
 * tools/ant_component.py (class Component, _Moving's common motion rules)
 * and tools/ant_section28.py (ComponentSection28); this file follows them
 * rule for rule, and tools/ec_core_parity.py checks it against them.
 *
 * What the core holds, for every kind:
 *   - procedures (6) and their lifecycle (7), the last 4 results per slot,
 *     repeats answered and never re-executed;
 *   - authority and roles (8): the permission table, precedence and the
 *     rider override, exclusive configuration;
 *   - the controller table (10.3), room kept by role (12.20), open-pairing
 *     floors, pending slots (28.1.6);
 *   - the session id, retained through sleep with the last counters (6);
 *   - the event ring (17), the fault list (12.17), parameters (19),
 *     declarations (21), SEQ (12.5), the activity state (12.9), the lock
 *     (12.12), communication loss (9), the battery floor (12.13), command
 *     reasons and the completion basis (12.7, 12.8);
 *   - the Input class (16): the input map, gestures (press, long, double,
 *     chord, hold-repeat), keep-alives, teach;
 *   - RadiANT receive (14.1 check order, 14.4 `ri`, page 61, page 70) and
 *     transmit (13.3 rotation, tagged answers, the standby grid);
 *   - section 28 at the component: the pairing window, page 60 and the root
 *     set, page 1 X_AUTH (message index, key epoch, window tags).
 *
 * What a kind adds (struct radiant_act_kind_ops, every hook optional): its
 * page 1 and extended pages, its validation and motion, its declarations and
 * parameters. A Phase 4 kind adds files, not edits to this one.
 *
 * Kernel-free, on the pattern of radiant_ble_ftms_core.c: no kernel call,
 * no allocation, no clock read. Every entry point takes the time as
 * milliseconds (radiant_act_ms_t); randomness, persistence and the BLE
 * outputs are hooks (struct radiant_act_io). Not re-entrant: one caller
 * context, holding the port's radiant_sec lock.
 */
#ifndef RADIANT_ACT_CORE_H_
#define RADIANT_ACT_CORE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_profile_actuator.h>
#include <radiant/radiant_sec.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int64_t radiant_act_ms_t;

#define RADIANT_ACT_SLOTS          CONFIG_RADIANT_ACT_SLOTS
#define RADIANT_ACT_RESULTS_KEPT   4u
#define RADIANT_ACT_MAP_ENTRIES    16u
#define RADIANT_ACT_DESC_RECORDS   8u
#define RADIANT_ACT_CONTROLS       16u
#define RADIANT_ACT_CADENCE_Q      16u
#define RADIANT_ACT_HELDS          8u

/* Sizes a host build (the parity driver) may raise; the reference model's
 * queues are unbounded; here an overflow is counted (`dropped`): the
 * answer queues drop the new page, the repeat queues their oldest. */
#ifndef RADIANT_ACT_GESTURES
#define RADIANT_ACT_GESTURES 8u
#endif
/* Every procedure something refers to (the last results of every slot, a
 * gesture's press and its momentary action, the motion, the last one) and
 * room past them: the pool never has to reclaim a referenced entry, so a
 * repeat is always answered from its result. */
#ifndef RADIANT_ACT_PROCS
#define RADIANT_ACT_PROCS (RADIANT_ACT_SLOTS * RADIANT_ACT_RESULTS_KEPT + \
			   2u * RADIANT_ACT_GESTURES + 2u + 12u)
#endif
#ifndef RADIANT_ACT_FAULTS_MAX
#define RADIANT_ACT_FAULTS_MAX 8u
#endif
#ifndef RADIANT_ACT_TAGGED_Q
#define RADIANT_ACT_TAGGED_Q 32u
#endif
#ifndef RADIANT_ACT_PUBLIC_Q
#define RADIANT_ACT_PUBLIC_Q 16u
#endif
#ifndef RADIANT_ACT_REPEAT_Q
#define RADIANT_ACT_REPEAT_Q 16u
#endif

#define RADIANT_ACT_LOCAL      0xFEu  /* the component's own controls */
#define RADIANT_ACT_COMPONENT  0xFFu  /* the component itself */
#define RADIANT_ACT_NO_PROC    0xFFu

/* Precedence ranks (section 8). */
#define RADIANT_ACT_RANK_AUTOMATION 0u
#define RADIANT_ACT_RANK_CONTROLLER 1u
#define RADIANT_ACT_RANK_RIDER      2u

/* Status record codes (23.4), for the BLE glue's notifications. */
#define RADIANT_ACT_ST_PROCEDURE 1u
#define RADIANT_ACT_ST_FAULTS    2u
#define RADIANT_ACT_ST_SESSIONS  3u
#define RADIANT_ACT_ST_MODE      4u
#define RADIANT_ACT_ST_REVISIONS 5u

/* Timers (sections 8, 16.6, 28.1). */
#define RADIANT_ACT_CONFIG_QUIET_MS   30000
#define RADIANT_ACT_TEACH_TIMEOUT_MS  30000
#define RADIANT_ACT_WINDOW_MS         60000
#define RADIANT_ACT_GESTURE_INTERVALS 3
#define RADIANT_ACT_PAIR_PARTIAL_MS   2000
#define RADIANT_ACT_PAIR_PENDING_MS   10000
#define RADIANT_ACT_PAIR_COLLECT_MS   1000
#define RADIANT_ACT_PAIR_RESULT_MS    3000
#define RADIANT_ACT_PAIR_ROOT_PASSES  3u
#define RADIANT_ACT_LATE_MS           1000 /* a late tagged answer, the grid */
#define RADIANT_ACT_STALE_MESSAGES    4u  /* a stale-session window, no X_AUTH */

/* Slot identities (10.3): what a later pairing of the same controller
 * matches. */
#define RADIANT_ACT_ID_NONE    0u
#define RADIANT_ACT_ID_ADDRESS 1u  /* the BLE address (6 bytes) */
#define RADIANT_ACT_ID_KEY     2u  /* Add Controller's K_slot (16 bytes) */
#define RADIANT_ACT_ID_RECORD7 3u  /* Describe Controller record 7 (4 bytes) */

struct radiant_act_core;

/* ── Procedures ─────────────────────────────────────────────────────────── */

struct radiant_act_proc {
	bool used;
	uint8_t slot;          /* 0-14, or RADIANT_ACT_LOCAL */
	uint8_t opcode;
	uint8_t cls;           /* enum radiant_act_class */
	uint8_t transport;
	uint8_t state;
	uint8_t reason;        /* reason, or the completion basis */
	uint8_t progress;
	uint8_t remaining;
	uint8_t reason_class;
	uint8_t rank;
	bool has_counter;
	bool opcode_unknown;
	bool reported;
	bool executed;
	bool internal;         /* no link: a hold-repeat step */
	bool ended_nothing;    /* a STOP, CANCEL or mapped stop that did not:
				* no target_rank, no new override (8) */
	uint8_t response_len;
	uint8_t response[2];   /* Add Controller's slot, a kind's response */
	uint16_t number;       /* page 33 bytes 2-3 */
	uint32_t counter;      /* RadiANT: the full counter */
	uint32_t serial;       /* allocation order */
	radiant_act_ms_t arrived;
	int64_t age0_ms;
	int64_t max_age_ms;
	struct radiant_act_fields f;
	int32_t data[4];       /* the kind's own scratch */
};

static inline bool radiant_act_proc_terminal(const struct radiant_act_proc *p)
{
	return radiant_act_state_terminal(p->state);
}

/* ── The controller table ───────────────────────────────────────────────── */

struct radiant_act_result_ref {
	uint32_t key;          /* RadiANT counter, or BLE (opcode << 8 | seq) */
	uint8_t proc;          /* index in the pool */
	bool resent;           /* its terminal tagged answer was sent again
				* after a failed burst (radiant_act_tagged_failed) */
	uint32_t serial;       /* that procedure's serial: a reused entry is
				* not this result */
};

struct radiant_act_slot {
	bool used;
	uint8_t index;
	uint8_t role;
	uint8_t transport;
	uint8_t route;
	bool pending;              /* 28.1.6: Request Control only */
	/* heard since it was paired, in a role that may command motion while
	 * riding: its loss counts (9, owner rulings 115 and 121). Persists */
	bool heard;
	bool has_key;
	uint8_t k_slot[16];
	uint32_t key_id;
	struct radiant_sec_key k_sess;
	uint8_t address[6];        /* BLE identity address */
	uint8_t id_type;           /* RADIANT_ACT_ID_* */
	uint8_t id[16];
	radiant_act_ms_t last_used;
	/* the control description (16.4) */
	uint8_t desc[RADIANT_ACT_DESC_RECORDS][7];
	uint8_t desc_have;         /* bit r: record r held */
	bool has_desc_rev;
	uint8_t desc_rev;
	bool desc_held;
	uint8_t battery;
	uint8_t battery_status;
	/* session state (RAM) */
	bool session_active;
	bool has_last_counter;
	uint32_t last_counter;
	/* the standby grid: when the beacon its last frame answered went out,
	 * and the terminal answer to last_counter still owed to it one or more
	 * whole steps after that (radiant_act_tagged_failed()) */
	radiant_act_ms_t heard_ms;
	bool late;
	radiant_act_ms_t late_until;
	/* the last results: RadiANT by counter, BLE by (opcode, sequence) */
	struct radiant_act_result_ref results[RADIANT_ACT_RESULTS_KEPT];
	uint8_t nresults;
	uint32_t failed_tags;
	/* the newest press id per control (16.2), the oldest dropped */
	uint8_t newest_n;
	uint8_t newest_ctl[RADIANT_ACT_CONTROLS];
	uint8_t newest_p[RADIANT_ACT_CONTROLS];
	/* bit n: control n's newest press ended while it still waited for a
	 * pattern, so nothing ran: its *released* is its one short press
	 * (shifting 3.4 rule 5) */
	uint16_t undecided;
};

/* ── Gestures (shifting 3.4, actuator 16.2) ─────────────────────────────── */

struct radiant_act_entry {
	bool set;
	uint8_t action;            /* byte 3 of a map entry (low 4 bits act) */
	uint8_t value;
	uint8_t target;            /* member, 0 this component */
};

struct radiant_act_gesture {
	bool used;
	uint32_t order;            /* insertion order (the model's dict order) */
	uint8_t slot;
	uint8_t control;
	uint8_t press_id;
	uint8_t function;
	radiant_act_ms_t pressed;
	radiant_act_ms_t last_msg;
	bool has_released;
	radiant_act_ms_t released;
	uint8_t steps;
	bool has_last_step;
	radiant_act_ms_t last_step;
	uint8_t nhelds;            /* the newest RADIANT_ACT_HELDS kept */
	radiant_act_ms_t helds[RADIANT_ACT_HELDS];
	uint8_t proc;              /* pool index */
	struct radiant_act_entry entry;
	bool waiting;
	bool w_long;
	bool w_double;
	uint8_t w_long_e[5];       /* the long and double entries waited on */
	uint8_t w_double_e[5];
	bool w_has_chord;
	uint8_t w_chord[5];        /* the chord entry waited on */
	bool w_released;
	radiant_act_ms_t w_released_at;
	bool chord_used;
	bool void_late;            /* a stop or a gate came: never run it late */
	bool held_fresh;           /* `last_msg` is a *held* of age 0 */
	uint8_t momentary;         /* pool index, RADIANT_ACT_NO_PROC none */
	bool modifier;
};

/* ── Parameters (19) ────────────────────────────────────────────────────── */

#define RADIANT_ACT_PD_WRITABLE   0x01u
#define RADIANT_ACT_PD_LIST       0x02u
#define RADIANT_ACT_PD_STATIONARY 0x04u
#define RADIANT_ACT_PD_PERSISTS   0x08u
#define RADIANT_ACT_PD_HAS_MIN    0x10u
#define RADIANT_ACT_PD_HAS_MAX    0x20u
#define RADIANT_ACT_PD_HAS_STEP   0x40u
#define RADIANT_ACT_PD_HAS_DEF    0x80u

struct radiant_act_param_def {
	uint8_t pid;
	uint8_t type;
	uint8_t unit;
	uint8_t flags;
	uint8_t set_class;
	uint8_t list_length;
	uint8_t value_length;
	int64_t minimum;
	int64_t maximum;
	int64_t step;
	int64_t def;
	const char *name;
	const char *const *enum_names;  /* indexed by value, NULL ends */
};

/* The common parameters (19.3), ids 1-10. */
const struct radiant_act_param_def *radiant_act_common_params(size_t *count);

#define RADIANT_ACT_KIND_PARAMS_MAX 16u
#define RADIANT_ACT_PARAM_VALUES    (10u + RADIANT_ACT_KIND_PARAMS_MAX)

/* ── Section 28 at the component ────────────────────────────────────────── */

enum radiant_act_win_state {
	RADIANT_ACT_WIN_NONE = 0,
	RADIANT_ACT_WIN_TAKING,
	RADIANT_ACT_WIN_RESULT,
};

#define RADIANT_ACT_XAUTH_KEEP 17u   /* 2W + 1 message periods, W <= 8 */

struct radiant_act_s28 {
	/* page 1 X_AUTH (28.2) */
	bool x_auth;
	uint8_t w;
	bool has_root;
	uint8_t k_bcast[16];
	uint32_t generation;
	int32_t epoch;             /* -1: advanced before first use */
	radiant_act_ms_t epoch_t0;
	bool flash_ok;             /* false: fail closed (28.2.4) */
	uint32_t msg;
	/* page 1 as sent, by message index (the last 2W+1 periods) */
	uint32_t page_m[RADIANT_ACT_XAUTH_KEEP];
	uint8_t page_b[RADIANT_ACT_XAUTH_KEEP][8];
	uint8_t page_n;
	uint32_t holes[RADIANT_ACT_XAUTH_KEEP];
	uint8_t holes_n;
	bool has_last_stale;
	int32_t last_stale;        /* <= 0 when carried into a new epoch */
	/* the window (28.1) */
	uint8_t win;               /* enum radiant_act_win_state */
	uint8_t scalar[32];
	uint8_t pub_set[36];       /* the public key and its check */
	uint8_t held_mask;
	uint8_t held[RADIANT_ACT_PAIR_KEY_FRAMES][6];
	radiant_act_ms_t last_t;
	bool complete;
	radiant_act_ms_t complete_t;
	uint8_t peer[32];
	uint8_t result[8];
	uint8_t status;
	radiant_act_ms_t until;
	bool has_slot;
	uint8_t slot;
	bool confirmed;
	uint32_t frame;
	bool freeing;
	bool closing;
	/* root sets queued and on the air (28.2.4) */
	struct {
		uint8_t slot;
		uint32_t session_id;
		uint32_t counter;
	} rootq[RADIANT_ACT_SLOTS];
	uint8_t rootq_n;
	uint8_t root_frames[RADIANT_ACT_PAIR_ROOT_FRAMES *
			    RADIANT_ACT_PAIR_ROOT_PASSES][8];
	uint8_t root_n;
	uint8_t root_i;
	/* counts (28.1.6) */
	uint16_t opened, completed, failed_two, pending_freed, ignored,
		rotations;
};

/* ── The kind's hooks ───────────────────────────────────────────────────── */

/* One message's choice: a page, and the slot and counter of a tagged one. */
struct radiant_act_pick {
	uint8_t page[8];
	uint8_t slot;              /* 0xFF untagged */
	uint32_t counter;
};

struct radiant_act_kind_ops {
	/* The kind's opcodes 0x10-0x1F: class (enum radiant_act_class) and
	 * body layout. A missing layout reads the parameters raw. */
	uint8_t kind_op_class[16];
	const struct radiant_act_layout *kind_layouts[16];
	/* The kind's parameters, 16 and up. */
	const struct radiant_act_param_def *params;
	uint8_t nparams;
	/* The teach list (16.6): (action, value) pairs. */
	const uint8_t (*teach_list)[2];
	uint8_t nteach;
	/* Timing: the keep-alive interval and the standby beacon interval;
	 * 0 means the core's default (100 ms, 250 ms). */
	uint32_t keepalive_ms;
	uint32_t standby_interval_ms;

	/* Every hook is optional (NULL: the reference model's base rule). */

	/* Parameter checks beyond the common ones: true and (state, reason)
	 * to refuse. */
	bool (*validate)(struct radiant_act_core *c, struct radiant_act_proc *p,
			 uint8_t *state, uint8_t *reason);
	bool (*validate_parameter)(struct radiant_act_core *c, uint8_t pid,
				   int64_t value, uint8_t *state,
				   uint8_t *reason);
	/* Run an opcode the kind handles (its own 0x10-0x1F, the motion verbs,
	 * Keep Alive, presets, or an override of a common one). False: not
	 * handled; the core's own handler runs, or the opcode is refused
	 * *not supported*. */
	bool (*handle)(struct radiant_act_core *c, struct radiant_act_proc *p);
	/* An input's action on this component (16.3 byte 3): A_STEP, A_GOTO,
	 * A_TOGGLE, A_TRIM, A_PRESET, A_FRONT_TOGGLE, `value` signed for step
	 * and trim. False: refused *not supported*. */
	bool (*action)(struct radiant_act_core *c, struct radiant_act_proc *p,
		       uint8_t action, int32_t value);
	/* A momentary action starts (false: refused not supported), is kept
	 * alive by *held*, and ends (cause 0 command, 1 released, 2 keep-alive
	 * lost, 7 link lost). */
	bool (*start_momentary)(struct radiant_act_core *c,
				struct radiant_act_proc *p);
	void (*keep_momentary)(struct radiant_act_core *c,
			       struct radiant_act_proc *p);
	void (*end_momentary)(struct radiant_act_core *c,
			      struct radiant_act_proc *p, uint8_t cause);
	/* A map entry with a target member (false: failed member missing). */
	bool (*forward_action)(struct radiant_act_core *c,
			       struct radiant_act_proc *p, uint8_t action,
			       uint8_t value, uint8_t target);
	/* An input that resolves to no action (false: completed, already). */
	bool (*input_without_action)(struct radiant_act_core *c,
				     struct radiant_act_proc *p,
				     const struct radiant_act_gesture *g);
	/* Adjust an entry before it acts (a front action naming its member). */
	void (*act_entry)(struct radiant_act_core *c, struct radiant_act_entry *e);
	/* The kind's default map (16.1): true and (action, value). NULL:
	 * Increase steps +1, Decrease steps -1. */
	bool (*default_action)(struct radiant_act_core *c, uint8_t slot,
			       uint8_t control, uint8_t function,
			       uint8_t *action, uint8_t *value);
	/* The input timing in ms (hold delay, repeat interval, chord window,
	 * long press, double window) and the max per hold at t[2]. NULL: 500,
	 * 200, 3, 60, 500, 300. */
	void (*input_timing)(struct radiant_act_core *c, uint32_t t[6]);
	bool (*can_repeat)(struct radiant_act_core *c);
	/* A forwarded command of the group primary that ranks as the rider. */
	bool (*forwardable)(struct radiant_act_core *c, uint8_t opcode);
	/* An opcode obeyed as STOP and CANCEL are: in every activity state
	 * and mode, in teach and through a rider override (tire Hold). */
	bool (*override_exempt)(struct radiant_act_core *c, uint8_t opcode);
	void (*stop_motion)(struct radiant_act_core *c);
	/* The lock (reason R_LOCKED), a fault that puts the component in
	 * degraded mode (R_FAULT) and a low battery (R_BATTERY) end the motion
	 * in flight (12.12, 9): stop_motion, then *failed* with the reason.
	 * True lets this one go on: the motion to the lock position, a move to
	 * the safe state. NULL: every motion ends. The choice is the kind's,
	 * for the least damage (owner ruling 2026-12-19; the shifting kind
	 * finishes a shift, the tire stops), and radiant_act_motion_policy()
	 * lets a manufacturer override it. */
	bool (*motion_survives)(struct radiant_act_core *c,
				const struct radiant_act_proc *p, uint8_t reason);
	/* STOP and CANCEL meet the motion `p` in flight (owner ruling
	 * 2026-12-19, actuator section 9): the kind's default policy,
	 * RADIANT_ACT_STOP_* (NULL: KEEP), which radiant_act_stop_policy()
	 * lets a manufacturer override; and stop_as carries a policy out:
	 * true when it did (the motion goes on, or ends *cancelled* with a
	 * motion of the component's own after it), false for the core's
	 * KEEP (stop_motion where it is, then *cancelled*). */
	uint8_t (*stop_default)(struct radiant_act_core *c,
				const struct radiant_act_proc *p);
	bool (*stop_as)(struct radiant_act_core *c, struct radiant_act_proc *p,
			uint8_t policy);
	void (*fallback)(struct radiant_act_core *c);
	/* true: the communication-loss rule waits for the first controller
	 * heard since power-up (the fan, owner ruling 91), and then runs also
	 * when the last one is removed. false: T runs from power-up, while a
	 * controller is paired that was heard before (owner ruling 121). */
	bool comm_loss_once_heard;
	/* true: mode 1 is no automation. It serves the setpoint that commands
	 * set (a tire's Maintain), so a rider's command does not end it (owner
	 * ruling 2026-12-27). */
	bool auto_keeps_setpoint;
	void (*on_low_battery)(struct radiant_act_core *c);
	void (*on_mode_changed)(struct radiant_act_core *c);
	void (*on_parameter)(struct radiant_act_core *c, uint8_t pid);
	void (*on_new_session)(struct radiant_act_core *c);
	void (*on_power_loss)(struct radiant_act_core *c);
	void (*on_drop_procedures)(struct radiant_act_core *c);
	void (*on_link_lost)(struct radiant_act_core *c, uint8_t slot);
	void (*on_fault)(struct radiant_act_core *c,
			 const struct radiant_act_fault *f);
	void (*on_description)(struct radiant_act_core *c,
			       struct radiant_act_slot *s);
	/* After every state change of a procedure. */
	void (*on_set)(struct radiant_act_core *c, struct radiant_act_proc *p,
		       bool was_terminal);
	/* Before a waiting procedure expires. */
	void (*on_expire)(struct radiant_act_core *c, struct radiant_act_proc *p);
	void (*reset_counters)(struct radiant_act_core *c, uint8_t group);
	void (*tick)(struct radiant_act_core *c);
	uint8_t (*lock_state)(struct radiant_act_core *c);
	/* A record request with a filter other than events (false: refused
	 * not supported). */
	bool (*records_request)(struct radiant_act_core *c,
				struct radiant_act_proc *p,
				const struct radiant_act_p70 *req);
	/* A list parameter of the kind's: its value bytes; and a write. */
	void (*list_param)(struct radiant_act_core *c, uint8_t pid,
			   uint8_t index, uint8_t *out, uint8_t len);
	void (*set_list_param)(struct radiant_act_core *c, uint8_t pid,
			       uint8_t index, uint64_t value);
	/* Pages: page 1 (byte 7 is the core's, 12.5), an extended page (false:
	 * none), and the page for message n (1 most messages). */
	void (*page1)(struct radiant_act_core *c, uint8_t out[8]);
	bool (*kind_page)(struct radiant_act_core *c, uint8_t page,
			  uint8_t out[8]);
	uint8_t (*rotation)(struct radiant_act_core *c, uint32_t n);
	/* The whole message schedule of a kind with its own (strength 4.6, the
	 * brake's edges): fill `out` and return true, or false for the core's
	 * radiant_act_pick_default(). */
	bool (*pick)(struct radiant_act_core *c, uint32_t n,
		     struct radiant_act_pick *out);
	/* The kind's declaration records, i = 0, 1, ...: false ends. */
	bool (*declaration)(struct radiant_act_core *c, uint8_t i,
			    uint8_t out[8]);
	/* True while the kind still refers to procedure `index` (the
	 * dropper's release in progress): the pool then reclaims it only when
	 * nothing else is left, as it does the core's own references (the
	 * model's kind_proc_referenced). */
	bool (*proc_referenced)(const struct radiant_act_core *c, uint8_t index);
};

/* ── Configuration and hooks ────────────────────────────────────────────── */

/* cfg.critical_battery not set by the manufacturer: half of low (owner
 * ruling 45) */
#define RADIANT_ACT_CRITICAL_DERIVED 0xFFu

struct radiant_act_config {
	uint8_t kind;
	uint8_t device_type;       /* 0: from the kind */
	uint16_t devnum;
	uint8_t table_size;        /* 1-RADIANT_ACT_SLOTS */
	uint8_t policy;
	uint8_t open_role;
	bool has_ble;
	bool has_radiant;
	bool ble_level4;
	uint8_t comm_loss;
	uint16_t comm_loss_t_s;
	uint32_t features;
	bool activity_gated;
	bool retains_ram;
	uint8_t room[6];           /* slots kept per role (12.20) */
	bool resume_after_override;
	bool has_battery;          /* false: mains */
	uint8_t battery;
	uint8_t low_battery;
	/* below it the battery is critical, likely to fail the action (owner
	 * ruling 43; always low too). The manufacturer's (owner ruling 45):
	 * RADIANT_ACT_CRITICAL_DERIVED, radiant_act_config_defaults()'s, is
	 * half the low threshold, following it when it changes (the gear
	 * changer's parameter 26); an explicit value is clamped below low
	 * (radiant_act_critical_threshold) */
	uint8_t critical_battery;
	uint16_t position;         /* the position declaration's value */
	uint8_t latency_radiant;
	uint8_t latency_ble;
	uint16_t modes;            /* bit m: mode m taken */
	bool has_lock;
	bool moving;               /* one motion at a time (section 6) */
	bool comm_loss_na;         /* page 49 declares *not applicable* */
	/* opcodes this component takes besides the common base set: with any
	 * motion opcode, Stop, Cancel, Input and Teach join (the model) */
	uint16_t motion_ops_00;    /* bit n: opcode n (Keep Alive, ...) */
	uint16_t motion_ops_20;    /* bit n: opcode 0x20 + n */
	uint16_t kind_ops;         /* bit n: opcode 0x10 + n */
	uint16_t extra_ops_00;     /* bit n: opcode n, no motion implied */
	uint16_t relative_kind_ops;/* bit n: 0x10 + n repeats by sequence */
	uint32_t observer_period;  /* counts; 0 from the kind */
	uint32_t awake_ms;         /* 0: 30 min */
	uint32_t power_on_awake_ms;/* 0: RADIANT_ACT_POWER_ON_AWAKE_MS */
	uint16_t override_timeout_s;
	/* section 28 */
	bool x_auth;
	uint8_t w;
	bool has_root;
	uint8_t k_bcast[16];
	uint32_t generation;
	/* The key epoch last written with that root (28.2.4: kept in flash and
	 * advanced before first use). The first session advances it again, so
	 * no (E, index) repeats across a restart. false: none yet. */
	bool has_epoch;
	uint16_t epoch;
};

/* NVM records the core asks the port to write. */
enum radiant_act_nvm {
	RADIANT_ACT_NVM_LOCK = 1,
	RADIANT_ACT_NVM_SLOT,      /* + slot index in `index` */
	RADIANT_ACT_NVM_PARAMS,
	RADIANT_ACT_NVM_INPUT_MAP,
	RADIANT_ACT_NVM_XAUTH,     /* root, G and E as one record (28.2.5) */
	/* a kind's list parameter that persists (the tire's presets): the
	 * parameter id in `index`; its entries are read back through the
	 * kind's list_param and restored through its set_list_param */
	RADIANT_ACT_NVM_KIND_LIST,
};

struct radiant_act_io {
	void *user;
	/* `bits` random bits (1-32). Required. */
	uint32_t (*random)(void *user, uint8_t bits);
	/* Persist a record: 0 or an error (a failed write, 28.2.4 and 28.2.5:
	 * X_AUTH fails closed). NULL: nothing persists. RADIANT_ACT_NVM_XAUTH
	 * comes before the new key epoch or root is used on the air, so a port
	 * writes it before it returns (a deferred write would let a restart
	 * reuse the epoch); its result sets the fail-closed state. */
	int (*nvm_write)(void *user, uint8_t record, uint8_t index);
	/* The pairing window's private key under the port's scalar rule
	 * (28.1.4, radiant_node_ident's pairing scalar): the port advances its
	 * pairing counter and writes it before it returns the 32 bytes, so a
	 * key never goes on the air under an unwritten counter. 0, or an
	 * error: the window then has no RadiANT side. NULL: 32 bytes of
	 * `random` (the reference model's draw). */
	int (*pair_scalar)(void *user, uint8_t out[32]);
	/* BLE outputs (the GATT glue). `report`: every change of a procedure,
	 * `first` true for the one that owes the Control Point response;
	 * `answer`: one page of a Query or Get answer on BLE (`whole`: bytes
	 * 0-7, else 1-7); `event`: every event page; `status`: a Status
	 * record code changed. */
	void (*report)(void *user, const struct radiant_act_proc *p, bool first);
	void (*answer)(void *user, const struct radiant_act_proc *p,
		       const uint8_t page[8], bool whole);
	void (*event)(void *user, const uint8_t page[8]);
	void (*status)(void *user, uint8_t code);
};

/* ── The core ───────────────────────────────────────────────────────────── */

struct radiant_act_queued {
	uint8_t page[8];
	uint8_t count;      /* repeats left (status and event queues) */
	uint8_t slot;       /* tagged queue: the slot */
	uint32_t counter;   /* tagged queue: the procedure's counter */
};

struct radiant_act_queue {
	uint16_t head;
	uint16_t n;
};

struct radiant_act_core {
	struct radiant_act_config cfg;
	const struct radiant_act_kind_ops *kind;
	struct radiant_act_io io;
	void *kind_state;
	radiant_act_ms_t now;
	uint8_t device_type;

	/* NVM */
	struct radiant_act_slot slots[RADIANT_ACT_SLOTS];
	int64_t params[RADIANT_ACT_PARAM_VALUES];
	uint32_t params_set;       /* bit i: params[i] has a value */
	uint8_t input_map[RADIANT_ACT_MAP_ENTRIES][5];
	uint16_t map_used;         /* bit i: entry i not empty */
	bool locked;
	uint8_t config_rev;
	uint8_t state_rev;

	/* session */
	uint32_t session_id;
	radiant_act_ms_t session_t0;
	uint16_t event_number;
	uint8_t ring[RADIANT_ACT_EVENT_RING][8];
	uint8_t ring_n;
	uint8_t ring_head;
	uint32_t events_total;
	uint32_t failed_total;
	struct radiant_act_rate rate;

	/* procedures */
	struct radiant_act_proc procs[RADIANT_ACT_PROCS];
	uint32_t proc_serial;
	uint8_t motion;            /* pool index, NO_PROC none */
	uint8_t last_proc;         /* pool index, NO_PROC none */
	uint16_t ble_proc_id;
	uint8_t seq;

	/* state */
	uint8_t mode;
	uint8_t mode_before_setup;
	bool has_mode_before_setup;
	uint8_t decision_reason;
	struct radiant_act_fault faults[RADIANT_ACT_FAULTS_MAX];
	uint8_t nfaults;
	bool at_fallback;          /* page 1's bit: at the fallback by rule */
	/* the communication-loss rule has run: it does not run again until a
	 * controller whose role may command motion is heard, also once a move
	 * of the component's own has ended *at fallback* (ruling 83). Set from
	 * power-up for a kind with comm_loss_once_heard (ruling 91) */
	bool comm_loss_acted;
	/* fallbacks that wait for teach to end (16.6), bits of the kind's,
	 * which sets them and runs them; communication loss is not among them */
	uint8_t fallback_waits;
	int8_t activity_source;    /* -1 none, 0 stationary, 1 active */
	bool has_stationary_until;
	radiant_act_ms_t stationary_until;
	bool has_config_holder;
	uint8_t config_holder;
	radiant_act_ms_t config_holder_t;
	bool override;
	uint8_t override_slot;
	radiant_act_ms_t override_since;
	bool override_auto_before;
	bool has_target_rank;
	uint8_t target_rank;
	/* the STOP or CANCEL in hand ended a procedure or changed where the
	 * component is bound for (the procedure's ended_nothing) */
	bool stop_ended;
	/* the last command of a rider-rank or motion-capable controller: the
	 * communication-loss timer (9) */
	radiant_act_ms_t last_rider_heard;
	uint8_t primary_slot;      /* 0xFF none (a group's primary, 12.10) */
	bool has_battery;
	uint8_t battery;
	/* the battery's reading is lost (radiant_act_battery_unavailable) */
	bool battery_unknown;
	/* the level last acted on (owner ruling 43): 0 neither, 1 low, 2
	 * critical */
	uint8_t battery_acted;

	/* the Input class */
	struct radiant_act_gesture gestures[RADIANT_ACT_GESTURES];
	uint32_t gesture_order;
	bool teach;
	int16_t teach_index;
	bool teach_has_choice;
	uint8_t teach_action;
	uint8_t teach_value;
	bool teach_has_heard;
	uint8_t teach_heard_slot;
	uint8_t teach_heard_control;
	radiant_act_ms_t teach_t;

	/* the window and the radios */
	uint8_t window;
	radiant_act_ms_t window_until;
	bool asleep;
	radiant_act_ms_t awake_until;
	bool quiet;                /* radiant_act_set_quiet() */
	radiant_act_ms_t quiet_from; /* the fast rate until then */
	bool wake48;
	bool wake493;
	uint32_t msg_index;
	uint32_t slot_index;
	uint8_t held_page;         /* 0 none */
	uint8_t held_left;
	uint8_t held_frame[8];     /* pages from 32: the frame held over a step */
	uint32_t held_m;           /* the message index the step began in */
	uint8_t sent_page1[8];     /* page 1 as last sent, byte 7 as the kind's */
	uint32_t discovery_count;
	uint32_t discovery_cycle;
	uint32_t discovery_due;
	uint8_t cadence[RADIANT_ACT_CADENCE_Q];
	struct radiant_act_queue cadence_q;
	bool has_last_stale_msg;
	uint32_t last_stale_msg;
	bool windows_held;         /* no window opens: a reset is not all written,
				    * and what is paired now would go with the rest */
	bool removed_key_valid;
	uint8_t removed_slot;
	struct radiant_sec_key removed_k_sess;
	/* a slot's removal of itself, answered: the answer as it went, for a burst
	 * nobody took and a repeat of the command (14.1 check 6, 14.3) */
	bool removed_answered;
	bool removed_resent;
	bool removed_late;
	uint32_t removed_counter;
	uint8_t removed_answer[8];
	radiant_act_ms_t removed_heard_ms;
	radiant_act_ms_t removed_late_until;
	/* a stale-session answer's clear window (14.1 check 3, 28.2.6) */
	bool stale;
	bool stale_on;
	uint8_t stale_left;
	uint8_t stale_i;
	uint32_t stale_end;
	uint8_t stale_page[8];

	/* outbound queues (13.3) */
	struct radiant_act_queued tagged[RADIANT_ACT_TAGGED_Q];
	struct radiant_act_queue tagged_q;
	struct radiant_act_queued public_[RADIANT_ACT_PUBLIC_Q];
	struct radiant_act_queue public_q;
	struct radiant_act_queued status[RADIANT_ACT_REPEAT_Q];
	struct radiant_act_queue status_q;
	struct radiant_act_queued events[RADIANT_ACT_REPEAT_Q];
	struct radiant_act_queue event_q;
	uint16_t dropped;          /* queue overflows */
	struct radiant_act_queued sink; /* where a dropped page is written */
	uint16_t tagged_resent;    /* terminal answers sent again after a
				    * failed burst (radiant_act_tagged_failed) */

	struct radiant_act_s28 s28;
};

/* One message of the broadcast: one page, or a page and its tag packet. */
struct radiant_act_tx {
	uint8_t packets[2][8];
	uint8_t npackets;          /* 0: a slot standby leaves out */
	uint8_t page;
	uint8_t tagged_to;         /* slot, 0xFF untagged */
	uint32_t counter;          /* tagged: the procedure's counter, else 0 */
};

/* A configuration with the reference model's defaults for `kind`. */
void radiant_act_config_defaults(struct radiant_act_config *cfg, uint8_t kind);

/* Start: the first session (cause 0). -EINVAL for a bad configuration. */
int radiant_act_core_init(struct radiant_act_core *c,
			  const struct radiant_act_config *cfg,
			  const struct radiant_act_kind_ops *kind,
			  void *kind_state, const struct radiant_act_io *io,
			  radiant_act_ms_t now);

/* Move the clock and run everything due (the model's tick()). */
void radiant_act_advance(struct radiant_act_core *c, radiant_act_ms_t now);

/* Sessions, sleep and power (6). `retained` false (or a component that
 * cannot retain RAM) draws a new session id, cause 3. */
void radiant_act_sleep(struct radiant_act_core *c, radiant_act_ms_t now);
void radiant_act_wake(struct radiant_act_core *c, radiant_act_ms_t now,
		      bool retained);
/* The retained-RAM block: written before a sleep that loses the core's RAM,
 * and adopted after the restart (true: the session id and the last counters
 * resume; false: the new session stands). */
void radiant_act_retain(const struct radiant_act_core *c,
			struct radiant_act_retained *out);
bool radiant_act_resume(struct radiant_act_core *c,
			const struct radiant_act_retained *block);
/* Power loss (0), a battery swap (1) or a fault reset (2). */
void radiant_act_power_loss(struct radiant_act_core *c, radiant_act_ms_t now,
			    uint8_t cause);

/* RadiANT receive: a 24-byte page 32 burst, an 8-byte page 35, 61 or 70.
 * Returns the procedure it ran or answered, or NULL. */
struct radiant_act_proc *radiant_act_radiant_receive(struct radiant_act_core *c,
						     radiant_act_ms_t now,
						     const uint8_t *data,
						     size_t len);

/* RadiANT transmit: the next message (one per channel period); on the
 * standby grid the next slot (npackets 0 in a slot standby leaves out). */
void radiant_act_radiant_message(struct radiant_act_core *c,
				 radiant_act_ms_t now,
				 struct radiant_act_tx *tx);
void radiant_act_radiant_slot(struct radiant_act_core *c, radiant_act_ms_t now,
			      struct radiant_act_tx *tx);
bool radiant_act_standby(struct radiant_act_core *c);
/* An open pairing window, or key frames still to go (section 28): every slot
 * is needed, whatever the app would leave out. */
bool radiant_act_pairing_busy(const struct radiant_act_core *c);
/*
 * Quiet: a component on the standby grid that needs its radio for something
 * else (a gear changer that groups with another one, radiant-shifting.md
 * 3.6.1) beacons at the standby rate although it is awake. The awake time
 * runs on, so with `quiet` false the rate is at once what it would have
 * been. What needs the fast rate still gets it: an open window and a root
 * set (as in standby), a motion under way, and RADIANT_ACT_QUIET_FAST_MS
 * from every accepted command or input, which covers a held control's
 * keep-alives and a tagged answer asked for again. The app calls it with
 * the state it wants as often as it likes.
 */
#define RADIANT_ACT_QUIET_FAST_MS 2000
/* The standby grid: how long a component is awake from power-on when nothing
 * wakes it (owner decision 2026-12-26, radiant-shifting.md 5.1). An accepted
 * command or a wake source gives it awake_ms from then on. */
#define RADIANT_ACT_POWER_ON_AWAKE_MS (5 * 60 * 1000)
void radiant_act_set_quiet(struct radiant_act_core *c, radiant_act_ms_t now,
			   bool quiet);
/*
 * A tagged burst failed on the radio (no transfer-complete event: EVENT_
 * TRANSFER_TX_FAILED), `tx` the message radiant_act_radiant_message() or
 * radiant_act_radiant_slot() made for it. A *terminal* page 33 (section
 * 14.3: the component sends a change's tagged answer once) goes again,
 * once: queued as a tagged answer, the same page under the same counter.
 * Nothing else goes again: a non-terminal state (the terminal one follows),
 * any other tagged page, a second failure of the same result (one resend
 * per result, so a resend that fails cannot loop), and an answer superseded
 * since: the slot gone, or a newer counter accepted from it, or the result
 * no longer kept, or an answer to that slot already queued. It takes a
 * message like any tagged answer, through the tagged queue and its cap, so
 * the rotation and section 28's windows rule it as before. True when it
 * was queued again.
 * On the standby grid the resend waits for the slot the controller listens
 * to when it hears one slot in 30 (8190 counts): whole steps after the
 * beacon its command answered. A repeat of a command whose answer had to go
 * again is answered in that slot too.
 */
bool radiant_act_tagged_failed(struct radiant_act_core *c,
			       const struct radiant_act_tx *tx);
/*
 * The tagged message of `tx`, the last one taken, was not given to the radio: it goes
 * back to where it was, whatever came since. An answer to an earlier command can wait
 * behind a newer one's, and nobody has tried to send it yet. Before
 * radiant_act_tagged_unsent(), when both go back.
 */
bool radiant_act_tagged_back(struct radiant_act_core *c, const struct radiant_act_tx *tx);
/*
 * The tagged message of `tx` never went on the air: the radio was refused the slot
 * (Bluetooth had it), or had none. That is no failed burst, so it does not count as the
 * one resend. Any tagged page goes in a later message, ahead of the answers that wait;
 * one that had to go again before keeps waiting for the slot its controller listens to,
 * up to RADIANT_ACT_LATE_MS after it failed. Not one superseded since: the slot gone, or
 * a newer counter accepted from it. A full queue drops it. True when it is queued. Call
 * it after the next message is filled: the radio may be asked for the same slot again
 * at once, and refuse that too.
 */
bool radiant_act_tagged_unsent(struct radiant_act_core *c,
			       const struct radiant_act_tx *tx);
/* The core's schedule (13.3), for a kind's own pick hook to fall back on. */
void radiant_act_pick_default(struct radiant_act_core *c, uint32_t n,
			      struct radiant_act_pick *out);
/* What message n makes due in that schedule (a discovery page each 64
 * messages, the cadence pages), queued as radiant_act_pick_default() does,
 * for a kind's pick that sends its own page in n's place and keeps the
 * core's pages for later (the brake's page 1 while applied). */
void radiant_act_pick_due(struct radiant_act_core *c, uint32_t n);
/* Pieces of that schedule for a kind's own pick (strength 4.6): section
 * 28's page 60 on the even messages (true: `out` is the page), the next
 * discovery page (48, 49 or 57), and a new session (a kind's IDs ran out). */
bool radiant_act_pick_s28(struct radiant_act_core *c, uint8_t out[8]);
void radiant_act_discovery_page(struct radiant_act_core *c, uint8_t out[8]);
void radiant_act_new_session(struct radiant_act_core *c, uint8_t cause);

/* BLE: a Control Point write from the link of `slot` (0xFF: an unbonded
 * peer). The glue checks security first (10.2). NULL and `cp_result` the
 * immediate response when no procedure starts; repeats by request
 * sequence are answered. */
struct radiant_act_proc *radiant_act_ble_command(struct radiant_act_core *c,
						 radiant_act_ms_t now,
						 uint8_t slot,
						 const uint8_t *body,
						 size_t len,
						 uint8_t *cp_result);
/* A bond made on BLE: the slot index, or a negative refusal reason. */
int radiant_act_ble_pair(struct radiant_act_core *c, radiant_act_ms_t now,
			 const uint8_t address[6]);
/* The slot of a bonded address, or -1. */
int radiant_act_ble_slot(const struct radiant_act_core *c,
			 const uint8_t address[6]);
void radiant_act_ble_link_lost(struct radiant_act_core *c,
			       radiant_act_ms_t now, uint8_t slot);
/* The bond of a BLE slot was deleted outside a command (a reset of the
 * bonds at the component): the slot goes, cause 1. True when one went. */
bool radiant_act_ble_unpaired(struct radiant_act_core *c, radiant_act_ms_t now,
			      const uint8_t address[6]);
/* The same for one slot by its index. */
bool radiant_act_ble_slot_gone(struct radiant_act_core *c, radiant_act_ms_t now,
			       uint8_t slot);
/* The event ring for RACP (23.6): the pages an operator selects, oldest
 * first, through `emit`; returns the count. */
int radiant_act_select_events(const struct radiant_act_core *c,
			      uint8_t op, uint16_t operand,
			      void (*emit)(void *ctx, const uint8_t page[8]),
			      void *ctx);

/* Local actions at the component. */

/* A reset at the component (the 15 s hold, docs/radiant-dual-radio.md 5.5):
 * every controller goes, pending ones too, each as Remove Controller removes
 * it (event 7, cause 1) and with its keys wiped. An open window ends unseen.
 * All else stays: the parameters, the lock, the session, the event ring, G.
 * No kind moves for communication loss until a controller is paired and heard
 * again (owner ruling 115), as with no controller at all (ruling 121).
 * The broadcast root is replaced once, before the first slot goes (28.2.5).
 * 0, or -EIO when that could not be written: then every slot stays, or with
 * `force` goes all the same (the rest of a reset that has begun). X_AUTH fails
 * closed meanwhile (28.2.4). The caller decides first whether the component is
 * still (radiant_act_forget_refused()). */
int radiant_act_forget_all(struct radiant_act_core *c, radiant_act_ms_t now, bool force);
/* The rule of every pairing action at the component: it confirms
 * *stationary* (12.9). True when that is not enough: a source says *active*,
 * or a motion is still running. */
bool radiant_act_forget_refused(struct radiant_act_core *c, radiant_act_ms_t now);
int radiant_act_open_window(struct radiant_act_core *c, radiant_act_ms_t now,
			    uint8_t window, uint8_t slot);
/* The window ends now, as at its time. Nothing when none is open. */
void radiant_act_close_window(struct radiant_act_core *c, radiant_act_ms_t now);
void radiant_act_confirm_stationary(struct radiant_act_core *c,
				    radiant_act_ms_t now);
/* An activity source: 1 active, 0 stationary, -1 no fresh source. */
void radiant_act_set_sensor(struct radiant_act_core *c, radiant_act_ms_t now,
			    int8_t active);
/* The battery's level, %. The component acts when it becomes low and again
 * when it becomes critical (owner ruling 43), not at every reading: the
 * motion in flight ends (unless the kind lets it go on) and the kind's
 * on_low_battery runs. A level that recovers acts again when it falls. */
void radiant_act_set_battery(struct radiant_act_core *c, uint8_t percent);
/* The battery's reading is lost while the component runs (its sensor
 * failed; owner ruling 2026-12-19, actuator 12.13). The component keeps
 * working and refuses nothing for it: the low-battery rule does not fire
 * on an unknown level. It reports a LOW battery so a head unit prompts
 * "check battery": page 82 with the level unknown (0xFF) and the battery
 * status *low* (byte 7 0xCF), and a page 53 notice (severity 0, part 1
 * battery, failure 3 no signal) that says why. The next
 * radiant_act_set_battery() ends it. Only a battery-powered component calls
 * it; one that never heard a level (its sensor dead at boot) becomes
 * battery-powered. */
void radiant_act_battery_unavailable(struct radiant_act_core *c);
void radiant_act_lock_now(struct radiant_act_core *c, uint8_t slot);
/* Teach at the component: 0 open, 1 choose, 2 confirm, 3 abandon. */
void radiant_act_local_teach(struct radiant_act_core *c, radiant_act_ms_t now,
			     uint8_t step);
/* A RadiANT slot given directly (tests, simulators, the app route): the
 * slot index or a negative refusal reason. `role` 0xFF: the route's. */
int radiant_act_pair_radiant(struct radiant_act_core *c, radiant_act_ms_t now,
			     const uint8_t k_slot[16], uint8_t route,
			     uint8_t role, bool pending);
/* Section 28's flash state (false models a failed write: fail closed). */
void radiant_act_set_flash_ok(struct radiant_act_core *c, bool ok);

/* Faults (12.17). */
void radiant_act_raise_fault(struct radiant_act_core *c,
			     const struct radiant_act_fault *f, bool degraded);
void radiant_act_clear_faults(struct radiant_act_core *c);
bool radiant_act_clear_fault(struct radiant_act_core *c,
			     const struct radiant_act_fault *f);
bool radiant_act_fault_bit(const struct radiant_act_core *c);

/* State. */
uint8_t radiant_act_activity(const struct radiant_act_core *c);
bool radiant_act_override_active(struct radiant_act_core *c);
uint8_t radiant_act_authority_slot(const struct radiant_act_core *c);
bool radiant_act_param(const struct radiant_act_core *c, uint8_t pid,
		       int64_t *value);
const struct radiant_act_param_def *radiant_act_param_def(
	const struct radiant_act_core *c, uint8_t pid);
/* Page 1's last-procedure fields (12.8): the state and the slot (15 none). */
void radiant_act_last(const struct radiant_act_core *c, uint8_t *state,
		      uint8_t *slot);
bool radiant_act_battery_low(const struct radiant_act_core *c);
/* Owner ruling 43: a battery so low it is likely to fail the action (common
 * page 82's *critical*): below radiant_act_critical_threshold(), and always
 * low too. A lost reading is neither (ruling 4). A low battery is a warning:
 * every kind takes the rider's moves (owner ruling 44); a critical one
 * refuses them (*blocked: battery*) but for a move to the safe state, and
 * keeps an element with a battery fallback at it and *at fallback* set
 * through any command. */
bool radiant_act_battery_critical(const struct radiant_act_core *c);
/* Low but not critical (owner ruling 44): the warning level, where a
 * rider's move is taken and the maker's automation is still refused. */
bool radiant_act_battery_warns(const struct radiant_act_core *c);
/* The critical threshold in force, % (owner ruling 45): the manufacturer's
 * cfg.critical_battery, clamped below cfg.low_battery (to low - 1, and to 1
 * when low is 1); or, for RADIANT_ACT_CRITICAL_DERIVED, low / 2 rounded
 * down and at least 1 when low is at least 1. Read at each use, so a low
 * threshold changed at run time (parameter 26) carries it along. */
uint8_t radiant_act_critical_threshold(const struct radiant_act_core *c);
struct radiant_act_slot *radiant_act_slot_of(struct radiant_act_core *c,
					     uint8_t index);
struct radiant_act_proc *radiant_act_proc_at(struct radiant_act_core *c,
					     uint8_t index);
uint8_t radiant_act_proc_index(const struct radiant_act_core *c,
			       const struct radiant_act_proc *p);
/* True while something refers to procedure `index` (the motion, the last
 * procedure, a slot's remembered results, a press, or the kind's
 * proc_referenced hook): the pool takes it only when nothing else is left. */
bool radiant_act_proc_referenced(const struct radiant_act_core *c,
				 uint8_t index);
uint8_t radiant_act_used_slots(const struct radiant_act_core *c);
uint8_t radiant_act_room_for(const struct radiant_act_core *c, uint8_t role);
uint32_t radiant_act_observer_period(const struct radiant_act_core *c);

/* The pages the core builds. */
void radiant_act_page48(const struct radiant_act_core *c, uint8_t out[8]);
void radiant_act_page49(struct radiant_act_core *c, uint8_t sub, uint8_t out[8]);
void radiant_act_page52(const struct radiant_act_core *c, uint8_t row,
			uint8_t out[8]);
void radiant_act_page1(struct radiant_act_core *c, uint8_t out[8]);
void radiant_act_pairing_beacon(struct radiant_act_core *c, uint8_t out[8]);
void radiant_act_command_bitmaps(const struct radiant_act_core *c,
				 uint16_t sets[3]);
bool radiant_act_takes(const struct radiant_act_core *c, uint8_t opcode);
void radiant_act_policy(struct radiant_act_core *c,
			struct radiant_act_p49_policy *p);
/* Declaration record i (common, then the kind's): false past the end. */
bool radiant_act_declaration(struct radiant_act_core *c, uint8_t i,
			     uint8_t out[8]);

/* ── For the kinds: the procedure lifecycle ─────────────────────────────── */

/* Move a procedure to a state and report it (every change, section 7).
 * `reason`, `progress`, `remaining` < 0 keep the current value (completed:
 * 100 and 0). */
void radiant_act_set(struct radiant_act_core *c, struct radiant_act_proc *p,
		     uint8_t state, int reason, int progress, int remaining);
/* Completed, with its basis. */
void radiant_act_done(struct radiant_act_core *c, struct radiant_act_proc *p,
		      uint8_t basis);
/* A motion procedure supersedes the one in progress (section 6). */
void radiant_act_supersede_motion(struct radiant_act_core *c,
				  struct radiant_act_proc *p);
struct radiant_act_proc *radiant_act_motion(struct radiant_act_core *c);
/* The lock, a degrading fault and a low battery end the motion in flight
 * (12.12, 9): *failed* with `reason` (R_LOCKED, R_FAULT, R_BATTERY) unless
 * the kind's motion_survives keeps it. The core calls it itself; a kind
 * may call it for a cause of its own. */
void radiant_act_end_motion_for(struct radiant_act_core *c, uint8_t reason);
/* The manufacturer's say over that motion (owner ruling 2026-12-19: fail it
 * only if that is the safer outcome; the kind's default and its reason are in
 * docs/radiant-actuator.md section 9). `kind_default` is the kind's choice
 * (its motion_survives); return true to let the motion go on, false to stop
 * it and end it *failed* with `reason` (R_LOCKED, R_FAULT, R_BATTERY). The
 * core's definition is weak and returns `kind_default`: a product defines
 * its own to override it, per kind (c->cfg.kind) or per motion. A kind's own
 * rule that runs after it (the tire's low battery, a HOLD) still applies. */
bool radiant_act_motion_policy(struct radiant_act_core *c,
			       const struct radiant_act_proc *p, uint8_t reason,
			       bool kind_default);
/* STOP and CANCEL meet a motion in flight (owner ruling 2026-12-19: never
 * left part way by default; each kind's default and its reason in
 * docs/radiant-actuator.md section 9). */
#define RADIANT_ACT_STOP_KEEP          0u /* stays where it got to */
#define RADIANT_ACT_STOP_RETURN        1u /* goes back where it began, at once */
#define RADIANT_ACT_STOP_FINISH        2u /* finishes the motion */
#define RADIANT_ACT_STOP_FINISH_RETURN 3u /* finishes it, then goes back */
/* The manufacturer's say over what STOP or CANCEL does to the motion `p`:
 * `kind_default` is the kind's (its stop_default); return one of
 * RADIANT_ACT_STOP_*. The core's definition is weak and returns
 * `kind_default`: a product defines its own, per kind (c->cfg.kind) or per
 * motion. A kind that cannot carry a policy out takes KEEP's place for it
 * (docs/radiant-actuator.md section 9 lists what each kind takes). */
uint8_t radiant_act_stop_policy(struct radiant_act_core *c,
				const struct radiant_act_proc *p,
				uint8_t kind_default);
/* The common refusals of a motion (_Moving.motion_gate): true and the
 * procedure refused. */
bool radiant_act_motion_gate(struct radiant_act_core *c,
			     struct radiant_act_proc *p, bool powered,
			     bool to_safe, bool lock_motion);
/* Change the mode (event 5, Status) and SEQ: false when unchanged. */
bool radiant_act_set_mode(struct radiant_act_core *c, uint8_t mode,
			  uint8_t slot, uint8_t rclass);
uint16_t radiant_act_log_event(struct radiant_act_core *c, uint8_t code,
			       const uint8_t *data, size_t len);
void radiant_act_state_page_changed(struct radiant_act_core *c);
/* A kind that sets a state of its own that stops or refuses motion (a lock)
 * without radiant_act_lock_now(), radiant_act_set_mode() or
 * radiant_act_raise_fault(), which call this themselves: no press that is
 * still undecided, or ended so, runs at its late *released* (16.2). */
void radiant_act_void_undecided(struct radiant_act_core *c);
/* A kind calls this when its own automation, or the rider's control at the
 * component, moves it away from its fallback: it is no longer *at fallback*
 * (owner rulings 83, 88 and 89, 2026-12-22). A critical battery keeps the
 * bit (ruling 43). The communication-loss rule does not run a second time
 * for the same silence. True when the bit cleared: the caller's page 1 has
 * changed. */
bool radiant_act_left_fallback(struct radiant_act_core *c);
/* At its fallback, or on the way there, under a critical battery: the bit
 * stays, so no command ends the move part way, not STOP, HOLD or LOCK (section 9,
 * owner rulings 2026-12-27). */
bool radiant_act_fallback_finishes(const struct radiant_act_core *c);
/* The core's STOP, for a kind's command that does the same. */
void radiant_act_stop_cmd(struct radiant_act_core *c,
			  struct radiant_act_proc *p);
/* Queue a tagged answer page for a RadiANT procedure. */
void radiant_act_tag_page(struct radiant_act_core *c,
			  const struct radiant_act_proc *p,
			  const uint8_t page[8]);
void radiant_act_status_record(struct radiant_act_core *c, uint8_t code);
/* A procedure of the component's own, outside the command pipeline (its
 * controls, its automation, its fallback: slot RADIANT_ACT_LOCAL or
 * RADIANT_ACT_COMPONENT): a fresh pool entry, ACCEPTED, that the kind fills
 * (opcode, class, rank, transport, ...). */
struct radiant_act_proc *radiant_act_proc_new(struct radiant_act_core *c);
/* The override rule of section 8 for such a procedure once it ran (a
 * rider-rank control at the component starts or renews an override). */
void radiant_act_override_note(struct radiant_act_core *c,
			       struct radiant_act_proc *p);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_CORE_H_ */
