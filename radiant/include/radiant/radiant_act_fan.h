/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_fan.h - the fan, Equipment Component kind 8 (device type
 * 0x62), on the kind-agnostic core (radiant_act_core.h).
 *
 * Provenance: this project's own specification,
 * docs/radiant-future-components.md section 12 (and the common model of
 * docs/radiant-actuator.md); no ANT+ document was read for it. The
 * reference model is tools/ant_component.py class Fan; this file follows
 * it rule for rule, and tools/ec_kind_parity.py checks it against it.
 *
 * What the kind adds to the core:
 *   - speed 0-100 % as requested and current speed, rounded up on a stepped
 *     or floored fan (12.3): step = ceil(N x % / 100), read back as
 *     floor(step x 100 / N); a continuous fan takes 1 % up to its lowest
 *     running speed as that speed;
 *   - SET_SPEED (MOVE_TO 0x28), STEP (0x2A), STOP, CANCEL, SET_OSCILLATION
 *     (kind opcode 0x10, feature bit 16), and the input actions step, go to,
 *     toggle and stop;
 *   - the spin model: the speed moves at 100 % per declared spin time and
 *     a procedure completes when it arrives, with its basis (measured with a
 *     tachometer, estimated, else assumed);
 *   - the fan's own controls (rank of the rider remote: an override, 12.3),
 *     its automatic mode's changes, and *stop after T* on communication
 *     loss (the core's fallback);
 *   - page 1 (12.8), the Fan Data characteristic (0x0180), declarations 16
 *     and 17, kind parameter 16 (step size).
 *
 * Kernel-free, no allocation, no libm: the native_sim tests compile it
 * unchanged.
 */
#ifndef RADIANT_ACT_FAN_H_
#define RADIANT_ACT_FAN_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_ACT_FAN_DEVICE_TYPE      0x62u
#define RADIANT_ACT_FAN_PERIOD           8192u
#define RADIANT_ACT_FAN_OVERRIDE_S       600u   /* 12.3, owner 2026-12-18 */

/* Feature bits (12.9). */
#define RADIANT_ACT_FAN_FB_OSCILLATION   (1u << 16)
#define RADIANT_ACT_FAN_FB_INPUT_RECORDS (1u << 17)
#define RADIANT_ACT_FAN_FB_STEPS         (1u << 18)

/* Kind opcode (12.15) and parameter. */
#define RADIANT_ACT_FAN_OP_SET_OSCILLATION 0x10u
#define RADIANT_ACT_FAN_P_STEP_SIZE        16u
#define RADIANT_ACT_FAN_STEP_SIZE_DEFAULT  10u

/* Declarations (12.4). */
#define RADIANT_ACT_FAN_DECL_FAN   16u
#define RADIANT_ACT_FAN_DECL_SPIN  17u
#define RADIANT_ACT_FAN_FEEDBACK_NONE      0u  /* open loop */
#define RADIANT_ACT_FAN_FEEDBACK_ESTIMATED 1u
#define RADIANT_ACT_FAN_FEEDBACK_MEASURED  2u
#define RADIANT_ACT_FAN_LOWEST_STEPPED     0xFDu

/* Fan Data (BLE, 12.8 and 12.15). */
#define RADIANT_ACT_FAN_DATA_ALIAS        0x0180u
#define RADIANT_ACT_FAN_DATA_F_REASON     0x0001u
#define RADIANT_ACT_FAN_DATA_F_RECORDS    0x0002u
#define RADIANT_ACT_FAN_DATA_LEN          8u   /* with the decision reason */

/* A fan as built. */
struct radiant_act_fan_config {
	uint8_t steps;          /* running speeds of a stepped fan; 0 continuous */
	uint8_t lowest;         /* continuous: lowest running speed, % */
	uint16_t spin_up_ms;    /* stopped to 100 % */
	uint16_t spin_down_ms;  /* 100 % to stopped (coasting) */
	uint8_t feedback;       /* RADIANT_ACT_FAN_FEEDBACK_* */
	bool oscillation;       /* O, bit 16 */
};

/* The kind's state (radiant_act_core.kind_state). */
struct radiant_act_fan {
	struct radiant_act_fan_config cfg;
	double speed;           /* the model's float speed, % */
	uint8_t requested;      /* after rounding */
	bool oscillating;
	uint8_t last_on;        /* the last nonzero request: TOGGLE's target */
	bool has_last_tick;
	radiant_act_ms_t last_tick;
	bool tacho_failed;      /* 12.6: the basis falls to assumed */
};

extern const struct radiant_act_kind_ops radiant_act_fan_ops;

/* The reference model's defaults: continuous, lowest 20 %, 3 s up, 5 s
 * down, open loop, oscillation. */
void radiant_act_fan_config_defaults(struct radiant_act_fan_config *fc);
/* The fan's state before radiant_act_core_init(). */
void radiant_act_fan_init(struct radiant_act_fan *f,
			  const struct radiant_act_fan_config *fc);
/* The fan's part of the core's configuration, after
 * radiant_act_config_defaults(cfg, RADIANT_ACT_KIND_FAN): modes, opcodes,
 * features, latency, no activity gating (12.6), no battery (a mains fan;
 * set has_battery for a battery fan). */
void radiant_act_fan_configure(const struct radiant_act_fan_config *fc,
			       struct radiant_act_config *cfg);

/* 12.3: the value a fan accepts for a target (0-100). */
uint8_t radiant_act_fan_round_up(uint8_t target, uint8_t steps, uint8_t lowest);
uint8_t radiant_act_fan_percent_to_step(uint8_t target, uint8_t steps);
uint8_t radiant_act_fan_accepted(const struct radiant_act_fan *f,
				 uint8_t target);
/* The highest value the fan accepts at or below `speed` (what CANCEL
 * keeps): a step's read-back, a whole percent from the lowest running
 * speed up, else 0. */
uint8_t radiant_act_fan_accepted_below(const struct radiant_act_fan *f,
				       double speed);

/* The fan's own controls (12.3: the rider remote's rank): go to `target`,
 * an override when it overrides automation or a head unit. The procedure
 * (slot RADIANT_ACT_LOCAL). */
struct radiant_act_proc *radiant_act_fan_local_speed(struct radiant_act_core *c,
						     radiant_act_ms_t now,
						     uint8_t target);
/* An automatic change of the fan's own automation (mode automatic, no
 * override): false when refused (the motion guards, an increase on low
 * battery). `reason` is the decision reason (page 1 byte 6). */
bool radiant_act_fan_automatic(struct radiant_act_core *c, radiant_act_ms_t now,
			       uint8_t target, uint8_t reason);
/* A tachometer failed or came back (12.6): degraded, sensor, disconnected,
 * and the basis falls to assumed. */
void radiant_act_fan_tacho(struct radiant_act_core *c, bool failed);

/* ── Codecs ─────────────────────────────────────────────────────────────── */

struct radiant_act_fan_page1 {
	uint8_t seq;
	uint8_t mode;
	uint8_t requested;
	uint8_t speed;
	uint8_t basis;
	bool changing;
	bool fault;
	bool override;
	bool at_fallback;
	bool request_present;
	bool oscillating;
	uint8_t last_state;
	uint8_t decision_reason;
};

/* Page 1 bytes 0-6; byte 7 0xFF (the core's X_AUTH slot). */
void radiant_act_fan_page1_encode(const struct radiant_act_fan_page1 *p,
				  uint8_t out[8]);
int radiant_act_fan_page1_decode(const uint8_t in[8],
				 struct radiant_act_fan_page1 *p);
/* Page 1's fields now (with the core's override, fault and last state). */
void radiant_act_fan_page1_now(struct radiant_act_core *c,
			       struct radiant_act_fan_page1 *p);

struct radiant_act_fan_data {
	uint16_t flags;
	uint8_t mode;
	uint8_t requested;
	uint8_t speed;
	uint8_t status;         /* page 1 byte 4 */
	uint8_t last_state;
	uint8_t decision_reason; /* flags bit 0 */
	/* flags bit 1, input records: not sent (no direct listening) */
};

/* The Fan Data value: its length, or -EINVAL when `cap` is short or a
 * flag this encoder does not carry is set. */
int radiant_act_fan_data_encode(const struct radiant_act_fan_data *d,
				uint8_t *out, size_t cap);
/* Decodes the fields it knows; an unknown flag's field ends the read (the
 * characteristic grows at its end). */
int radiant_act_fan_data_decode(const uint8_t *in, size_t len,
				struct radiant_act_fan_data *d);
/* The value now (the Data hook of radiant_ble_ecomp_kind). */
int radiant_act_fan_data(struct radiant_act_core *c, uint8_t *out, size_t cap);

/* Declarations 16 and 17 (page 57). */
void radiant_act_fan_decl16_encode(uint8_t feedback, bool stepped, uint8_t steps,
				   uint8_t lowest, uint8_t out[8]);
int radiant_act_fan_decl16_decode(const uint8_t in[8], uint8_t *feedback,
				  bool *stepped, uint8_t *steps, uint8_t *lowest);
void radiant_act_fan_decl17_encode(uint16_t spin_up_ms, uint16_t spin_down_ms,
				   uint8_t out[8]);

/* Control Point bodies a controller sends a fan (12.15): SET_SPEED is the
 * common MOVE_TO, SET_OSCILLATION the kind's 0x10. `reason` 0xFF: none.
 * The length written. */
size_t radiant_act_fan_set_speed_body(uint8_t percent, uint8_t reason,
				      uint8_t out[3]);
size_t radiant_act_fan_set_oscillation_body(bool on, uint8_t reason,
					    uint8_t out[3]);
/* The body layout of the kind's opcode 0x10 (for radiant_act_body_decode). */
extern const struct radiant_act_layout radiant_act_fan_osc_layout;

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_FAN_H_ */
