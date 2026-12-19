/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_dropper.h - the dropper seatpost, Equipment Component kind 1
 * (device type 0x73), on the kind-agnostic core (radiant_act_core.h).
 *
 * Provenance: this project's own specification, docs/radiant-actuator.md
 * section 24 (and its common model); no ANT+ document was read for it. The
 * reference model is tools/ant_component.py class Dropper; this file
 * follows it rule for rule, and tools/ec_kind_parity.py checks it against
 * it.
 *
 * What the kind adds to the core:
 *   - powered and passive posts (declaration 16 type: 1 hydraulic with an
 *     electric valve, 2 mechanical, 3 powered both ways), with or without
 *     position sensing;
 *   - RELEASE (kind opcode 0x10): latched, momentary, timed, targeted and
 *     conditional, or the declared default; HOLD ends a release where the
 *     post is; KEEP_ALIVE keeps a momentary release; SET_POSITION (lowered,
 *     extended) and MOVE_TO (a powered post moves, a passive post with
 *     position sensing does a targeted release); STOP and CANCEL; an input
 *     on the *primary* function is a momentary release;
 *   - event 16, release ended, with its cause (24.4) and duration; the
 *     release count; the safe position after T (extended);
 *   - the post's simulated mechanics (the reference model's): a released
 *     passive post moves at the post's rate under the rider's weight (down)
 *     or its spring (up), radiant_act_dropper_set_force(); a powered post
 *     moves to its target at the same rate;
 *   - pages 1 and 2 (24.2), the Seatpost Data characteristic (0x0110,
 *     24.5), declarations 16 and 17 (24.1), parameters 16-19 (24.4).
 *
 * Kernel-free, no allocation, no libm: the native_sim tests compile it
 * unchanged.
 */
#ifndef RADIANT_ACT_DROPPER_H_
#define RADIANT_ACT_DROPPER_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_ACT_DROPPER_DEVICE_TYPE 0x73u

/* Post types (declaration 16 byte 2). */
#define RADIANT_ACT_DROPPER_OTHER      0u
#define RADIANT_ACT_DROPPER_HYDRAULIC  1u  /* electric valve, release only */
#define RADIANT_ACT_DROPPER_MECHANICAL 2u  /* release only */
#define RADIANT_ACT_DROPPER_POWERED    3u  /* powered both ways */

/* Kind feature bits (24.1). */
#define RADIANT_ACT_DROPPER_FB_LATCHED     (1u << 16)
#define RADIANT_ACT_DROPPER_FB_MOMENTARY   (1u << 17)
#define RADIANT_ACT_DROPPER_FB_TIMED       (1u << 18)
#define RADIANT_ACT_DROPPER_FB_TARGETED    (1u << 19)
#define RADIANT_ACT_DROPPER_FB_CONDITIONAL (1u << 20)
#define RADIANT_ACT_DROPPER_FB_RECORDS     (1u << 21)

/* RELEASE (24.3): the kind opcode and its release kinds. */
#define RADIANT_ACT_DROPPER_OP_RELEASE 0x10u
#define RADIANT_ACT_DROPPER_REL_LATCHED     0u
#define RADIANT_ACT_DROPPER_REL_MOMENTARY   1u
#define RADIANT_ACT_DROPPER_REL_TIMED       2u
#define RADIANT_ACT_DROPPER_REL_TARGETED    3u
#define RADIANT_ACT_DROPPER_REL_CONDITIONAL 4u
#define RADIANT_ACT_DROPPER_REL_DEFAULT     0xFFu
/* Conditions of a conditional release. */
#define RADIANT_ACT_DROPPER_COND_SETTLED  0u
#define RADIANT_ACT_DROPPER_COND_EXTENDED 1u
#define RADIANT_ACT_DROPPER_COND_LOWERED  2u

/* Page 1 byte 4 bits 0-2: 0 holding, 1-5 released (the release kind + 1),
 * 6 pending, 7 unknown. */
#define RADIANT_ACT_DROPPER_HOLDING 0u

/* Event 16, release ended (24.4): its causes. */
#define RADIANT_ACT_DROPPER_EV_RELEASE_ENDED 16u
#define RADIANT_ACT_DROPPER_END_COMMAND       0u
#define RADIANT_ACT_DROPPER_END_RELEASED      1u
#define RADIANT_ACT_DROPPER_END_KEEPALIVE     2u
#define RADIANT_ACT_DROPPER_END_TIMER         3u
#define RADIANT_ACT_DROPPER_END_TARGET        4u
#define RADIANT_ACT_DROPPER_END_CONDITION     5u
#define RADIANT_ACT_DROPPER_END_MAX_TIME      6u
#define RADIANT_ACT_DROPPER_END_LINK_LOST     7u

/* Parameters (24.4). */
#define RADIANT_ACT_DROPPER_P_DEFAULT_RELEASE 16u
#define RADIANT_ACT_DROPPER_P_TIMED           17u  /* 0.1 s */
#define RADIANT_ACT_DROPPER_P_MAX_RELEASE     18u  /* 0.1 s, 0 none */
#define RADIANT_ACT_DROPPER_P_SETTLE          19u  /* 10 ms */

/* Declarations (24.1). */
#define RADIANT_ACT_DROPPER_DECL_POST 16u
#define RADIANT_ACT_DROPPER_DECL_WAKE 17u

/* Seatpost Data (BLE, 24.5). */
#define RADIANT_ACT_DROPPER_DATA_ALIAS     0x0110u
#define RADIANT_ACT_DROPPER_DATA_F_RECORDS 0x0001u
#define RADIANT_ACT_DROPPER_DATA_LEN       14u

/* A post as built. */
struct radiant_act_dropper_config {
	uint8_t post_type;        /* RADIANT_ACT_DROPPER_HYDRAULIC, ... */
	bool position_sensing;    /* common feature bit 0 */
	uint16_t travel;          /* 0.1 mm */
	uint16_t max_release;     /* parameter 18's value at the start, 0.1 s */
	uint8_t default_release;  /* parameter 16's value at the start */
	double rate_pct_ms;       /* the post's speed, % per ms */
	/* The library simulates the post: its dead reckoning is the position
	 * and it starts extended (the model, the reference devices). False
	 * on a post with position sensing: the position is known only from
	 * radiant_act_dropper_measure(), unknown (0xFF, basis 3) until the
	 * first reading (24.2), and what needs it waits for it. */
	bool simulated;
};

/* The kind's state (radiant_act_core.kind_state). */
struct radiant_act_dropper {
	struct radiant_act_dropper_config cfg;
	double position;          /* the model's float position, % */
	bool has_target;
	uint8_t target;           /* the requested position, % */
	int8_t force;             /* -1 the rider's weight, +1 the spring, 0 */
	uint8_t release;          /* page 1 byte 4 bits 0-2 */
	uint8_t release_count;
	/* the release in progress: its procedure (pool index and serial) and
	 * what it waits for */
	uint8_t rp;               /* RADIANT_ACT_NO_PROC none */
	uint32_t rp_serial;
	uint8_t r_kind;
	double r_until;           /* timed: when it ends, ms */
	uint8_t r_target;         /* targeted */
	bool r_above;             /* targeted: started above the target */
	uint8_t r_condition;      /* conditional */
	radiant_act_ms_t r_keepalive;
	radiant_act_ms_t r_start;
	bool has_settled;
	radiant_act_ms_t settled_since;
	bool has_last_tick;
	radiant_act_ms_t last_tick;
	bool defaults_applied;    /* parameters 16 and 18 from the config */
	bool known;               /* the position is known (24.2) */
};

extern const struct radiant_act_kind_ops radiant_act_dropper_ops;

/* The reference model's defaults: hydraulic, position sensing, 150.0 mm,
 * no maximum release time, latched by default, 0.2 % per ms. */
void radiant_act_dropper_config_defaults(struct radiant_act_dropper_config *dc);
/* The post's state before radiant_act_core_init(): extended, holding. */
void radiant_act_dropper_init(struct radiant_act_dropper *d,
			      const struct radiant_act_dropper_config *dc);
/* The post's part of the core's configuration, after
 * radiant_act_config_defaults(cfg, RADIANT_ACT_KIND_DROPPER): modes
 * (manual, transport, service), the lock, opcodes, features, latency (B on
 * RadiANT, C on BLE). The standby grid is the core's default for kind 1. */
void radiant_act_dropper_configure(const struct radiant_act_dropper_config *dc,
				   struct radiant_act_config *cfg);

/* The position sensor's reading, %, 0-100 (a post with position sensing
 * that is not simulated). */
void radiant_act_dropper_measure(struct radiant_act_core *c,
				 radiant_act_ms_t now, uint8_t pct);
/* What moves a released passive post (set_force): -1 the rider's weight,
 * +1 the spring, 0 nothing. */
void radiant_act_dropper_set_force(struct radiant_act_core *c,
				   radiant_act_ms_t now, int8_t force);
/* The release in progress, or NULL. */
struct radiant_act_proc *radiant_act_dropper_release_proc(
	struct radiant_act_core *c);

/* ── Codecs ─────────────────────────────────────────────────────────────── */

struct radiant_act_dropper_page1 {
	uint8_t seq;
	uint8_t mode;
	uint8_t position;         /* %, 0xFF unknown, 0xFE not available */
	uint8_t requested;
	uint8_t release;          /* bits 0-2 */
	bool moving;
	bool fault;
	bool override;
	bool request_present;
	bool locked;
	uint8_t last_state;
	uint8_t last_slot;
	uint8_t basis;            /* position basis */
	bool at_fallback;
};

/* Page 1 bytes 0-6; byte 7 0xFF (the core's X_AUTH slot). */
void radiant_act_dropper_page1_encode(const struct radiant_act_dropper_page1 *p,
				      uint8_t out[8]);
int radiant_act_dropper_page1_decode(const uint8_t in[8],
				     struct radiant_act_dropper_page1 *p);
/* Page 1's fields now. */
void radiant_act_dropper_page1_now(struct radiant_act_core *c,
				   struct radiant_act_dropper_page1 *p);

struct radiant_act_dropper_page2 {
	uint8_t seq;
	uint16_t height;          /* 0.1 mm, 0xFFFF unknown, 0xFFFD n/s */
	uint16_t travel;          /* 0.1 mm, 0xFFFF unknown */
	uint8_t release_count;
	uint8_t decision_reason;
};

void radiant_act_dropper_page2_encode(const struct radiant_act_dropper_page2 *p,
				      uint8_t out[8]);
int radiant_act_dropper_page2_decode(const uint8_t in[8],
				     struct radiant_act_dropper_page2 *p);
void radiant_act_dropper_page2_now(struct radiant_act_core *c,
				   struct radiant_act_dropper_page2 *p);

struct radiant_act_dropper_data {
	uint16_t flags;
	uint8_t mode;
	uint8_t position;
	uint8_t requested;
	uint8_t status;           /* page 1 byte 4 */
	uint8_t last_procedure;   /* page 1 byte 5 */
	uint8_t basis;            /* page 1 byte 6 */
	uint16_t height;
	uint16_t travel;
	uint8_t release_count;
	uint8_t decision_reason;
	/* flags bit 0, measurement records: not sent (bit 21 not declared) */
};

/* The Seatpost Data value: its length, or -EINVAL when `cap` is short or a
 * flag this encoder does not carry is set. */
int radiant_act_dropper_data_encode(const struct radiant_act_dropper_data *d,
				    uint8_t *out, size_t cap);
/* Decodes the fixed fields; an optional group is left unread (the
 * characteristic grows at its end). */
int radiant_act_dropper_data_decode(const uint8_t *in, size_t len,
				    struct radiant_act_dropper_data *d);
/* The value now (the Data hook of radiant_ble_ecomp_kind). */
int radiant_act_dropper_data(struct radiant_act_core *c, uint8_t *out,
			     size_t cap);

/* Declarations 16 and 17 (page 57). */
void radiant_act_dropper_decl16_encode(uint8_t type, uint8_t default_release,
				       uint16_t travel, uint16_t max_release,
				       uint8_t out[8]);
int radiant_act_dropper_decl16_decode(const uint8_t in[8], uint8_t *type,
				      uint8_t *default_release,
				      uint16_t *travel, uint16_t *max_release);
/* Wake and hold, the gear changer's layout (21): wake sources, time awake
 * (10 s), keep-alive interval (10 ms), maximum waiting, standby beacon
 * interval (5 ms). */
void radiant_act_dropper_decl17_encode(uint8_t wake_sources, uint8_t awake_10s,
				       uint8_t keepalive_10ms,
				       uint8_t max_waiting, uint8_t standby_5ms,
				       uint8_t out[8]);

/* Control Point bodies a controller sends a post (24.3). `argument`: the
 * duration (timed, 0.1 s), the target % or condition in its low byte with
 * 0xFF above it (targeted, conditional), 0xFFFF otherwise. `reason` 0xFF:
 * none. The length written. */
size_t radiant_act_dropper_release_body(uint8_t release_kind, uint16_t argument,
					uint8_t reason, uint8_t out[5]);
size_t radiant_act_dropper_set_position_body(uint8_t semantic, uint8_t reason,
					     uint8_t out[3]);
size_t radiant_act_dropper_hold_body(uint8_t reason, uint8_t out[2]);
/* The body layout of the kind's opcode 0x10 (for radiant_act_body_decode). */
extern const struct radiant_act_layout radiant_act_dropper_release_layout;

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_DROPPER_H_ */
