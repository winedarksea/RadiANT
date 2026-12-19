/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_aero.h - the active aero element, Equipment Component kind 4
 * (device type 0x64), on the kind-agnostic core (radiant_act_core.h).
 *
 * Provenance: this project's own specification,
 * docs/radiant-future-components.md section 4 (and the common model of
 * docs/radiant-actuator.md); no ANT+ document was read for it. The
 * reference model is tools/ant_component.py class Aero; this file follows
 * it rule for rule (its float position included, so the parity transcripts
 * of tools/ec_kind_parity.py aero match byte for byte).
 *
 * What the kind adds to the core:
 *   - a position 0-100 % (0 % the declared home end), continuous at a
 *     resolution or a list of up to 16 discrete positions with semantic ids
 *     (declarations 16-19); MOVE_TO (0x28) takes the nearest resolution
 *     step (or only a listed position), SET_POSITION (0x29) a semantic id,
 *     both refused *out of range* otherwise, never clamped (4.9);
 *   - the motion model: the position moves at 100 % per declared motion
 *     time, the two directions apart (declaration 18), and a procedure
 *     completes on arrival with its basis (measured, estimated, assumed);
 *   - the lock (4.5): an inhibit flag apart from the mode, with its states
 *     (requested, moving to the lock position, verified, not verified,
 *     failed), persisted by the core, and re-locked at restart (power loss
 *     is mechanical);
 *   - input records (2.5, 2.13: the element's own sensors and sensors it
 *     hears directly) with their timeouts (common parameter 7), page 2, and
 *     the four guards of 4.6: a stale input sends the element to its
 *     fallback (reason *input lost*), the rider wins (an override), a
 *     minimum dwell and a moves-per-minute limit (parameters 16 and 17),
 *     and no automatic move after power-up until the inputs are fresh;
 *   - the fallback position on communication loss (*safe after T*) and on
 *     low battery, unless locked; a jam fails the motion (and a lock in
 *     progress) and raises a fault;
 *   - page 1 (4.8), the Aero Element Data characteristic (0x0140) and a
 *     sample of a maker's automation (radiant_act_aero_sample_*): deploy
 *     and stow thresholds on wheel speed with hysteresis.
 *
 * Kernel-free, no allocation, no libm: the native_sim tests compile it
 * unchanged.
 */
#ifndef RADIANT_ACT_AERO_H_
#define RADIANT_ACT_AERO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_ACT_AERO_DEVICE_TYPE  0x64u
#define RADIANT_ACT_AERO_PERIOD       4096u     /* 8 Hz */

/* Feature bit 16: the input records page (4.10). */
#define RADIANT_ACT_AERO_FB_INPUT_RECORDS (1u << 16)

/* Parameters (4.11): 16 minimum dwell (0.1 s), 17 maximum moves per minute.
 * The input timeout is common parameter 7 (10 ms). */
#define RADIANT_ACT_AERO_P_MIN_DWELL    16u
#define RADIANT_ACT_AERO_P_MAX_MOVES    17u
#define RADIANT_ACT_AERO_MIN_DWELL_DEFAULT 50u   /* 5 s */
#define RADIANT_ACT_AERO_MAX_MOVES_DEFAULT 30u
#define RADIANT_ACT_AERO_INPUT_TIMEOUT_DEFAULT 200u  /* 2 s, the common default */

/* Declarations (4.3). */
#define RADIANT_ACT_AERO_DECL_ELEMENT   16u
#define RADIANT_ACT_AERO_DECL_EFFECTS   17u
#define RADIANT_ACT_AERO_DECL_TIMES     18u
#define RADIANT_ACT_AERO_DECL_POSITION  19u
#define RADIANT_ACT_AERO_DECL_TRIGGERS  20u

/* Declaration 16 byte 2: element types. */
#define RADIANT_ACT_AERO_TYPE_OTHER     0u
#define RADIANT_ACT_AERO_TYPE_VENT      1u
#define RADIANT_ACT_AERO_TYPE_FAIRING   2u
#define RADIANT_ACT_AERO_TYPE_SPOILER   3u
#define RADIANT_ACT_AERO_TYPE_AIRBRAKE  4u
#define RADIANT_ACT_AERO_TYPE_COCKPIT   5u

/* Declaration 16 byte 3 bits 0-1: feedback. */
#define RADIANT_ACT_AERO_FEEDBACK_NONE      0u   /* open loop */
#define RADIANT_ACT_AERO_FEEDBACK_ESTIMATED 1u
#define RADIANT_ACT_AERO_FEEDBACK_MEASURED  2u

/* Declaration 16 byte 3 bits 2-3: what the mechanism does unpowered. */
#define RADIANT_ACT_AERO_PL_HOLDS       0u
#define RADIANT_ACT_AERO_PL_HOME        1u
#define RADIANT_ACT_AERO_PL_FULL        2u
#define RADIANT_ACT_AERO_PL_UNKNOWN     3u

/* Declaration 17: effect bits. */
#define RADIANT_ACT_AERO_FX_DRAG        (1u << 0)
#define RADIANT_ACT_AERO_FX_COOLING     (1u << 1)
#define RADIANT_ACT_AERO_FX_SIDE_FORCE  (1u << 2)
#define RADIANT_ACT_AERO_FX_STABILITY   (1u << 3)
#define RADIANT_ACT_AERO_FX_DOWNFORCE   (1u << 4)
#define RADIANT_ACT_AERO_FX_NOISE       (1u << 5)
#define RADIANT_ACT_AERO_FX_OTHER       (1u << 6)

/* Declaration 19 byte 5: semantic ids (16-31 custom 1-16). */
#define RADIANT_ACT_AERO_SEM_HOME         0u
#define RADIANT_ACT_AERO_SEM_DEPLOYED     1u
#define RADIANT_ACT_AERO_SEM_INTERMEDIATE 2u
#define RADIANT_ACT_AERO_SEM_OPEN         3u
#define RADIANT_ACT_AERO_SEM_CLOSED       4u
#define RADIANT_ACT_AERO_SEM_CUSTOM1      16u

/* Declaration 20 byte 2: the automation's triggers (display only). */
#define RADIANT_ACT_AERO_TRIG_SPEED       (1u << 0)
#define RADIANT_ACT_AERO_TRIG_BRAKING     (1u << 1)
#define RADIANT_ACT_AERO_TRIG_CORNERING   (1u << 2)
#define RADIANT_ACT_AERO_TRIG_CROSSWIND   (1u << 3)
#define RADIANT_ACT_AERO_TRIG_GRADIENT    (1u << 4)
#define RADIANT_ACT_AERO_TRIG_TEMPERATURE (1u << 5)
#define RADIANT_ACT_AERO_TRIG_OTHER       (1u << 6)

/* Page 1 byte 5 bits 0-2: the lock state (4.5). */
#define RADIANT_ACT_AERO_LOCK_UNLOCKED     0u
#define RADIANT_ACT_AERO_LOCK_REQUESTED    1u
#define RADIANT_ACT_AERO_LOCK_MOVING       2u
#define RADIANT_ACT_AERO_LOCK_VERIFIED     3u
#define RADIANT_ACT_AERO_LOCK_NOT_VERIFIED 4u
#define RADIANT_ACT_AERO_LOCK_FAILED       5u
#define RADIANT_ACT_AERO_LOCK_UNKNOWN      7u

/* Page 1 byte 3. */
#define RADIANT_ACT_AERO_POS_UNKNOWN 0xFFu
#define RADIANT_ACT_AERO_POS_NA      0xFEu

/* The common decision reasons an aero element gives (actuator 12.7). */
#define RADIANT_ACT_AERO_DR_SPEED      5u
#define RADIANT_ACT_AERO_DR_BRAKING    7u
#define RADIANT_ACT_AERO_DR_CORNERING  8u
#define RADIANT_ACT_AERO_DR_CROSSWIND  9u
#define RADIANT_ACT_AERO_DR_TEMPERATURE 10u
#define RADIANT_ACT_AERO_DR_INPUT_LOST 12u
#define RADIANT_ACT_AERO_DR_BATTERY    13u

/* Measurement record quantities (2.5) an element is likely to hear. */
#define RADIANT_ACT_AERO_Q_WHEEL_SPEED 1u    /* uint16, 0.01 m/s */
#define RADIANT_ACT_AERO_Q_BRAKE       2u
#define RADIANT_ACT_AERO_Q_LEAN        3u
#define RADIANT_ACT_AERO_Q_YAW         4u
#define RADIANT_ACT_AERO_Q_AIR_TEMP    7u

/* Record sources (2.5 byte 4 bits 2-3). */
#define RADIANT_ACT_AERO_SRC_OWN       0u
#define RADIANT_ACT_AERO_SRC_HEARD     1u    /* another sensor, heard directly */
#define RADIANT_ACT_AERO_SRC_MODEL     3u

/* Aero Element Data (BLE, 4.11). */
#define RADIANT_ACT_AERO_DATA_ALIAS      0x0140u
#define RADIANT_ACT_AERO_DATA_F_REASON   0x0001u
#define RADIANT_ACT_AERO_DATA_F_RECORDS  0x0002u

#define RADIANT_ACT_AERO_POSITIONS_MAX 16u
#ifndef RADIANT_ACT_AERO_INPUTS
#define RADIANT_ACT_AERO_INPUTS 4u           /* inputs heard at once */
#endif
/* The moves-per-minute guard remembers this many automatic moves: the
 * parameter's maximum, so the limit is exact. */
#ifndef RADIANT_ACT_AERO_MOVES
#define RADIANT_ACT_AERO_MOVES 250u
#endif
#define RADIANT_ACT_AERO_DATA_MAX (9u + 6u * RADIANT_ACT_AERO_INPUTS)

/* OWNER-PENDING: UNLOCK while the lock motion is in progress. One switch:
 * CANCEL (recommended, the model's): UNLOCK cancels the lock motion and the
 * state becomes Unlocked; REFUSE: UNLOCK is *blocked: busy* until the motion
 * ends; CONTINUE: the motion goes on as a plain move and sets no lock state.
 * tools/ant_component.py Aero.UNLOCK_DURING_LOCK_MOTION is the model's. */
#define RADIANT_ACT_AERO_UNLOCK_CANCEL   0
#define RADIANT_ACT_AERO_UNLOCK_REFUSE   1
#define RADIANT_ACT_AERO_UNLOCK_CONTINUE 2
#ifndef RADIANT_ACT_AERO_UNLOCK_DURING_LOCK_MOTION
#define RADIANT_ACT_AERO_UNLOCK_DURING_LOCK_MOTION RADIANT_ACT_AERO_UNLOCK_CANCEL
#endif

struct radiant_act_aero_position {
	uint8_t semantic;       /* RADIANT_ACT_AERO_SEM_* */
	uint8_t position;       /* % */
};

/* An element as built (declarations 16-20 and the simulated mechanism). */
struct radiant_act_aero_config {
	uint8_t element_type;   /* RADIANT_ACT_AERO_TYPE_* */
	uint8_t feedback;       /* RADIANT_ACT_AERO_FEEDBACK_* */
	uint8_t power_loss;     /* declared, RADIANT_ACT_AERO_PL_* */
	/* the simulated mechanism with no power: where it ends up (0xFF it
	 * stays) */
	uint8_t power_loss_moves_to;
	uint8_t npositions;     /* 0: continuous */
	struct radiant_act_aero_position positions[RADIANT_ACT_AERO_POSITIONS_MAX];
	uint8_t resolution;     /* continuous: %, 0 any whole % */
	uint8_t fallback_position;
	bool fallback_hold;     /* the fallback is *hold* (no move) */
	uint8_t lock_position;
	bool lock_where_it_is;  /* the lock holds where the element is */
	bool home_lowest;       /* home is the lowest-profile end */
	uint8_t rises;          /* declaration 17 */
	uint8_t falls;
	uint16_t home_to_full_ms;   /* declaration 18, 1-65535 */
	uint16_t full_to_home_ms;
	bool input_records;     /* page 2 and feature bit 16 */
	uint8_t triggers;       /* declaration 20; 0: not declared */
};

/* One input the automation uses (2.5, 4.6). */
struct radiant_act_aero_input {
	uint8_t quantity;
	uint8_t source;         /* RADIANT_ACT_AERO_SRC_* */
	bool used;
	uint16_t value;         /* raw, the dictionary's type */
	radiant_act_ms_t t;     /* when it was measured */
};

/* The kind's state (radiant_act_core.kind_state). */
struct radiant_act_aero {
	struct radiant_act_aero_config cfg;
	double rate_up;         /* %/ms towards 100 % */
	double rate_home;       /* %/ms towards home */
	double position;        /* the model's float position, % */
	bool has_target;
	uint8_t target;         /* the requested position while moving */
	uint8_t lock;           /* RADIANT_ACT_AERO_LOCK_* */
	uint8_t lock_proc;      /* pool index of the lock motion, NO_PROC none */
	uint32_t lock_serial;
	bool no_reference;      /* after a restart without a reference run */
	bool jam;
	bool has_fresh;         /* inputs fresh since fresh_t (4.6 rule 4) */
	radiant_act_ms_t fresh_t;
	bool has_last_auto;
	radiant_act_ms_t last_auto;
	uint32_t moves[RADIANT_ACT_AERO_MOVES];   /* automatic moves, ms */
	uint16_t moves_head;
	uint16_t moves_n;
	bool has_trigger;
	uint8_t trigger;        /* the quantity that triggered the last change */
	uint8_t ninputs;
	struct radiant_act_aero_input inputs[RADIANT_ACT_AERO_INPUTS];
	uint32_t record_n;      /* page 2 rotation */
	bool has_last_tick;
	radiant_act_ms_t last_tick;
};

extern const struct radiant_act_kind_ops radiant_act_aero_ops;

/* The reference model's defaults: continuous at 5 %, estimated, lock and
 * fallback at 0 %, 1 s each way, holds when unpowered, effects drag and
 * cooling rise. */
void radiant_act_aero_config_defaults(struct radiant_act_aero_config *ac);
/* The element's state before radiant_act_core_init(). */
void radiant_act_aero_init(struct radiant_act_aero *a,
			   const struct radiant_act_aero_config *ac);
/* The element's part of the core's configuration, after
 * radiant_act_config_defaults(cfg, RADIANT_ACT_KIND_AERO): modes (manual,
 * automatic, service), the lock, MOVE_TO and SET_POSITION, features,
 * latency C on both radios, the 8 Hz period. */
void radiant_act_aero_configure(const struct radiant_act_aero_config *ac,
				struct radiant_act_config *cfg);

/* 4.9: the position an element takes for a MOVE_TO target (0-100): the
 * nearest resolution step of a continuous element. */
uint8_t radiant_act_aero_accepted(const struct radiant_act_aero *a,
				  uint8_t target);
/* The lock state now (page 1 byte 5 bits 0-2). */
uint8_t radiant_act_aero_lock_state(const struct radiant_act_aero *a);

/* The element's own control (a button on a helmet vent): the rank of the
 * rider (actuator section 8, rule 1), an override when it overrides
 * automation. NULL when the motion guards refuse it. */
struct radiant_act_proc *radiant_act_aero_local_move(struct radiant_act_core *c,
						     radiant_act_ms_t now,
						     uint8_t target);
/* The element's own lock control: the lock motion LOCK runs (4.5). */
void radiant_act_aero_lock_local(struct radiant_act_core *c,
				 radiant_act_ms_t now);
/* A port's boot, after radiant_act_core_init and the restore of the lock
 * record: a locked element starts its re-lock motion (4.5), as at the
 * restart of radiant_act_power_loss, the mechanism left where it is. */
void radiant_act_aero_restart(struct radiant_act_core *c, radiant_act_ms_t now);
/* An input heard (2.5, 2.13): its own sensor (source 0) or a sensor heard
 * directly (1). `age_ms` counts from the original measurement. When every
 * input in use is fresh the automation may move again (4.6 rule 4). False
 * when the table is full. */
bool radiant_act_aero_hear_input(struct radiant_act_core *c,
				 radiant_act_ms_t now, uint8_t quantity,
				 uint16_t value, uint8_t source,
				 uint32_t age_ms, bool used);
/* The automation's inputs went fresh (true) or stale (false: in automatic
 * mode and unlocked, the fallback, reason *input lost*). */
void radiant_act_aero_inputs(struct radiant_act_core *c, radiant_act_ms_t now,
			     bool fresh);
/* An automatic change of the maker's automation: false when refused (not
 * automatic, locked, overridden, inputs not fresh, inside the minimum
 * dwell, over the moves-per-minute limit). `trigger` the input quantity
 * that triggered it, < 0 none. */
bool radiant_act_aero_automatic(struct radiant_act_core *c, radiant_act_ms_t now,
				uint8_t target, uint8_t reason, int trigger);
/* The mechanism jams: the motion fails, a lock in progress fails, and a
 * fault (critical, actuator, jammed) is raised. CLEAR_FAULT or a restart
 * ends the jam, and the element moves again (2.14). */
void radiant_act_aero_jam(struct radiant_act_core *c, radiant_act_ms_t now);
/* The element's own reference run finished (4.4): an estimated position is
 * known again. Until then, after a restart (radiant_act_power_loss; a first
 * boot through radiant_act_core_init counts the element referenced), an
 * element with estimated feedback reports its position basis *unknown*
 * (3). */
void radiant_act_aero_reference_done(struct radiant_act_core *c,
				    radiant_act_ms_t now);

/* ── A maker's automation, the sample (4.6 recommended defaults) ────────── */

/* Deploy and stow thresholds as a pair with hysteresis, on the wheel speed
 * input (quantity 1, 0.01 m/s): at or above `deploy_cms` the element goes to
 * `deployed`, at or below `stow_cms` to `stowed`; between them it stays. The
 * guards of radiant_act_aero_automatic() apply. */
struct radiant_act_aero_sample {
	uint16_t deploy_cms;
	uint16_t stow_cms;
	uint8_t deployed;       /* % */
	uint8_t stowed;         /* % */
	bool wants_deployed;    /* the side of the hysteresis it is on */
	bool known;
};
void radiant_act_aero_sample_init(struct radiant_act_aero_sample *s,
				  uint16_t deploy_cms, uint16_t stow_cms,
				  uint8_t deployed, uint8_t stowed);
/* Run it once (the app every ~100 ms): true when it made a change. */
bool radiant_act_aero_sample_run(struct radiant_act_aero_sample *s,
				 struct radiant_act_core *c,
				 radiant_act_ms_t now);

/* ── Codecs ─────────────────────────────────────────────────────────────── */

struct radiant_act_aero_page1 {
	uint8_t seq;
	uint8_t mode;
	uint8_t requested;
	uint8_t position;
	uint8_t basis;
	bool moving;
	bool fault;
	bool override;
	bool at_fallback;
	bool request_present;
	uint8_t lock;
	uint8_t last_state;
	uint8_t decision_reason;
};

/* Page 1 bytes 0-6; byte 7 0xFF (the core's X_AUTH slot). */
void radiant_act_aero_page1_encode(const struct radiant_act_aero_page1 *p,
				   uint8_t out[8]);
int radiant_act_aero_page1_decode(const uint8_t in[8],
				  struct radiant_act_aero_page1 *p);
/* Page 1's fields now. */
void radiant_act_aero_page1_now(struct radiant_act_core *c,
				struct radiant_act_aero_page1 *p);

/* Page 2: one input record (the common record, radiant_act_record_*). */
void radiant_act_aero_record_now(struct radiant_act_core *c, uint8_t i,
				 struct radiant_act_record *r);

struct radiant_act_aero_data {
	uint16_t flags;
	uint8_t mode;
	uint8_t requested;
	uint8_t position;
	uint8_t status;         /* page 1 byte 4 */
	uint8_t lock_and_last;  /* page 1 byte 5 */
	uint8_t decision_reason; /* flags bit 0 */
	uint8_t nrecords;       /* flags bit 1 */
	struct radiant_act_record records[RADIANT_ACT_AERO_INPUTS];
	uint8_t unknown_flag;   /* decode: the first flag bit not known, 0xFF */
};

/* The Aero Element Data value: its length, or -EINVAL. */
int radiant_act_aero_data_encode(const struct radiant_act_aero_data *d,
				 uint8_t *out, size_t cap);
/* Decodes the fields it knows; an unknown flag's field ends the read. */
int radiant_act_aero_data_decode(const uint8_t *in, size_t len,
				 struct radiant_act_aero_data *d);
/* The value now (the Data hook of radiant_ble_ecomp_kind). */
int radiant_act_aero_data(struct radiant_act_core *c, uint8_t *out, size_t cap);

/* Declarations 16-20 (page 57). */
struct radiant_act_aero_decl16 {
	uint8_t type;
	uint8_t feedback;
	uint8_t power_loss;
	bool discrete;
	bool fallback_hold;
	bool lock_where_it_is;
	bool home_lowest;
	uint8_t resolution;     /* or the number of discrete positions */
	uint8_t fallback_position;
	uint8_t lock_position;
};
void radiant_act_aero_decl16_encode(const struct radiant_act_aero_decl16 *d,
				    uint8_t out[8]);
int radiant_act_aero_decl16_decode(const uint8_t in[8],
				   struct radiant_act_aero_decl16 *d);
void radiant_act_aero_decl17_encode(uint8_t rises, uint8_t falls,
				    uint8_t out[8]);
void radiant_act_aero_decl18_encode(uint16_t home_to_full_ms,
				    uint16_t full_to_home_ms, uint8_t out[8]);
void radiant_act_aero_decl19_encode(uint8_t index, uint8_t count,
				    uint8_t position, uint8_t semantic,
				    uint8_t out[8]);
void radiant_act_aero_decl20_encode(uint8_t triggers, uint8_t out[8]);

/* Control Point bodies (4.11: common opcodes only). `reason` 0xFF none.
 * The length written. */
size_t radiant_act_aero_move_to_body(uint8_t percent, uint8_t reason,
				     uint8_t out[3]);
size_t radiant_act_aero_set_position_body(uint8_t semantic, uint8_t reason,
					  uint8_t out[3]);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_AERO_H_ */
