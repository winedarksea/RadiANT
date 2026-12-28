/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_tire.h - the Tire Pressure Actuator kind (kind 5, device type
 * 0x65) of the Equipment Component Service, on radiant_act_core:
 * docs/radiant-future-components.md section 5 (and 2, the common rules;
 * 6, reference devices 5-7), docs/radiant-actuator.md Part 3 (the common
 * model), docs/radiant-dual-radio.md.
 *
 * Provenance: this project's own specification. The reference model is
 * tools/ant_component.py, class Tire; this file follows it rule for rule
 * (tools/ec_kind_parity.py tire replays the model's random runs against it,
 * byte for byte, on both radios).
 *
 * What it adds to the core:
 *   - pages 1 (tire state, byte 7 the core's X_AUTH slot), 2 (verification
 *     and procedure), 3 (effective limits) and 4 (reservoir, a reservoir
 *     source only); declarations 16-19; the Tire Data characteristic (BLE);
 *   - SET_PRESSURE (0x10), HOLD, CANCEL and STOP (all three: close the
 *     valves, the target becomes the last valid pressure), STEP, presets
 *     (parameter 29, APPLY_PRESET and the Input class's preset action),
 *     Manual and Maintain modes, parameters 16-29;
 *   - the order of checks of 5.6 and the eight guards of 5.8, a change's
 *     progress and time remaining (page 33), the execution limit, the
 *     Maintain top-up (an internal procedure of the component).
 *
 * Pressures are uint16 hPa, gauge, on both radios (owner ruling
 * 2026-12-14). Inside, the pressure is a double, as the model's is a
 * Python float, so the two agree to the last rounding; no libm.
 *
 * Kernel-free: the sensor, the wheel speed, the pump's heat and the
 * reservoir are inputs (radiant_act_tire_measure() and the setters below),
 * given by the board (apps/equipment/src/kind_tire.c simulates them).
 * Every call holds the core's lock, as every call into the core does.
 */
#ifndef RADIANT_ACT_TIRE_H_
#define RADIANT_ACT_TIRE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_ACT_TIRE_DEVICE_TYPE   0x65u
#define RADIANT_ACT_OP_TIRE_SET_PRESSURE 0x10u

/* Declaration 16 byte 2, the inflation source (5.5). */
#define RADIANT_ACT_TIRE_SRC_OTHER          0u
#define RADIANT_ACT_TIRE_SRC_WHEEL_PUMP     1u
#define RADIANT_ACT_TIRE_SRC_ELECTRIC_PUMP  2u
#define RADIANT_ACT_TIRE_SRC_RESERVOIR      3u
#define RADIANT_ACT_TIRE_SRC_CARTRIDGE      4u

/* The kind's mode Maintain has the value of the common automatic mode, but a
 * rider's command does not end it (5.7). */
#define RADIANT_ACT_TIRE_MAINTAIN RADIANT_ACT_MODE_AUTOMATIC

/* Page 1 byte 1 bits 4-7, the activity (5.10). */
#define RADIANT_ACT_TIRE_IDLE       0u
#define RADIANT_ACT_TIRE_INFLATING  1u
#define RADIANT_ACT_TIRE_DEFLATING  2u
#define RADIANT_ACT_TIRE_MEASURING  3u
#define RADIANT_ACT_TIRE_PENDING    4u

/* Page 1 byte 6 bits 0-1, the measurement validity (FC 5.3's table,
 * triage 2026-12-19): valid; provisional (the pump or a valve working, or
 * settling); unavailable (no valid reading); faulted (the sensor fault
 * raised). How old a reading is goes in page 2's measurement age. */
#define RADIANT_ACT_TIRE_V_VALID       0u
#define RADIANT_ACT_TIRE_V_PROVISIONAL 1u
#define RADIANT_ACT_TIRE_V_UNAVAILABLE 2u
#define RADIANT_ACT_TIRE_V_FAULTED     3u

/* Feature bits 16-31 (5.12). */
#define RADIANT_ACT_TIRE_FB_INFLATE      (1u << 16)
#define RADIANT_ACT_TIRE_FB_DEFLATE      (1u << 17)
#define RADIANT_ACT_TIRE_FB_MAINTAIN     (1u << 18)
#define RADIANT_ACT_TIRE_FB_RESERVOIR    (1u << 19)
#define RADIANT_ACT_TIRE_FB_THERMAL      (1u << 20)
#define RADIANT_ACT_TIRE_FB_LOCK         (1u << 21)
#define RADIANT_ACT_TIRE_FB_RECORDS      (1u << 22)
#define RADIANT_ACT_TIRE_FB_STEPS        (1u << 23)
#define RADIANT_ACT_TIRE_FB_MAINTAIN_2W  (1u << 24)

/* Parameters (5.14). */
#define RADIANT_ACT_TIRE_P_INST_FLOOR    16u
#define RADIANT_ACT_TIRE_P_INST_CEILING  17u
#define RADIANT_ACT_TIRE_P_OP_FLOOR      18u
#define RADIANT_ACT_TIRE_P_OP_CEILING    19u
#define RADIANT_ACT_TIRE_P_STEP_UP       20u
#define RADIANT_ACT_TIRE_P_STEP_DOWN     21u
#define RADIANT_ACT_TIRE_P_TOLERANCE     22u
#define RADIANT_ACT_TIRE_P_STEP_AGE      23u
#define RADIANT_ACT_TIRE_P_MAX_CHANGE    24u
#define RADIANT_ACT_TIRE_P_EXEC_LIMIT    25u
#define RADIANT_ACT_TIRE_P_MAINTAIN_BAND 26u
#define RADIANT_ACT_TIRE_P_LEAK          27u
#define RADIANT_ACT_TIRE_P_DEFLATE_CEIL  28u
#define RADIANT_ACT_TIRE_P_PRESETS       29u
#define RADIANT_ACT_TIRE_PRESETS         15u

/* Parameter units the common header does not name (the model's U_*). */
#define RADIANT_ACT_TIRE_U_HPA     9u
#define RADIANT_ACT_TIRE_U_01HPA_S 10u

/* Events (5.14). */
#define RADIANT_ACT_TIRE_EV_COMPLETED 16u
#define RADIANT_ACT_TIRE_EV_LEAK      17u
/* a leak the pump cannot outrun, after its leak effort (5.8 rule 6):
 * pressure (uint16 hPa), net inflation rate (sint16 0.1 hPa/s) */
#define RADIANT_ACT_TIRE_EV_PUNCTURE  18u
#define RADIANT_ACT_TIRE_EV_REFUSED_BY_LIMIT 21u
#define RADIANT_ACT_TIRE_EV_LIMITS_CHANGED   22u

/* Page 53 records (2.14) this kind raises: (severity, part, failure). */
#define RADIANT_ACT_TIRE_FAULT_SENSOR_SEV  2u  /* not working */
#define RADIANT_ACT_TIRE_FAULT_SENSOR_PART 4u  /* sensor */
#define RADIANT_ACT_TIRE_FAULT_SENSOR_FAIL 3u  /* disconnected, no signal */
#define RADIANT_ACT_TIRE_FAULT_LEAK_SEV    1u  /* degraded */
#define RADIANT_ACT_TIRE_FAULT_LEAK_PART   0u  /* other */
#define RADIANT_ACT_TIRE_FAULT_LEAK_FAIL   8u  /* leaking */

/* Tire Data (0x0150): flags, then the fixed fields (5.14). */
#define RADIANT_ACT_TIRE_DATA_LEN 21u

/* Without a simulated sensor, the ages before the first reading: both
 * page 2 ages saturate (0xFC). */
#define RADIANT_ACT_TIRE_NO_READING_MS 252000

/* How long the air settles after a change before a reading is one at rest, on
 * a device that declares no settle time (a continuous sensor). */
#define RADIANT_ACT_TIRE_SETTLE_MS 3000

/* A device (the model's constructor arguments). Rates in 0.1 hPa/s. */
struct radiant_act_tire_config {
	bool inflate;
	bool deflate;
	uint8_t source;            /* RADIANT_ACT_TIRE_SRC_* */
	uint16_t hw_floor;         /* hPa */
	uint16_t hw_ceiling;
	uint16_t resolution;       /* targets are taken at this step, hPa */
	uint16_t inflate_rate;     /* 0.1 hPa/s */
	uint16_t deflate_rate;
	uint8_t min_wheel_speed;   /* 0.1 m/s; 0xFD not supported */
	bool static_only;
	uint16_t settle_ms;        /* 0xFFFD when continuous */
	uint16_t pressure;         /* at start, hPa */
	bool has_lock;
	/* declaration 18: accuracy (hPa, 0.1 %), resolution, min tolerance */
	uint16_t accuracy_fixed;
	uint8_t accuracy_pct;
	uint8_t quality_resolution; /* init sets it to `resolution`: one value */
	uint16_t min_tolerance;
	uint16_t inflate_per_km;   /* hPa/km, a wheel-driven pump */
	uint16_t position;         /* declaration 1: scheme (bits 7-0),
				    * position in it (bits 15-8) */
	/* The library simulates the pump, the valves and the sensor: its own
	 * dead reckoning is the reading, and init takes `pressure` as a first,
	 * valid one (the reference devices, the model). False (the default):
	 * the pressure is known only from radiant_act_tire_measure(), a change
	 * completes on a reading, and a change with no reading for the step
	 * basis age (parameter 23) ends *failed: sensor* (5.6, 5.8 rule 7). */
	bool simulated_sensor;
	/* 5.8 rule 6 (owner ruling 2026-12-19): how long the pump keeps
	 * inflating against a leak it cannot outrun, s, before the change
	 * ends *failed: leak* with event 18 and the tire rests where it is
	 * (the maker's bound, for its battery and heat; 0 stops at once).
	 * Defaults 120. */
	uint16_t leak_effort_s;
};

/* The model's defaults (Tire.__init__). */
void radiant_act_tire_defaults(struct radiant_act_tire_config *tc);
/* The reference devices of FC section 6: 5 reservoir adjuster, 6 wheel-
 * driven inflate-only adjuster, 7 deflate-only vent (tools/ec_reference.py
 * "tire-reservoir", "tire-wheel-pump", "tire-deflate-vent"). -EINVAL for
 * another number. Their installation limits are the two values below,
 * given with radiant_act_tire_set_param() once the core is up. */
int radiant_act_tire_reference(struct radiant_act_tire_config *tc,
			       uint8_t device);
#define RADIANT_ACT_TIRE_REF_FLOOR   1500u
#define RADIANT_ACT_TIRE_REF_CEILING 6000u

/* The kind's state (the core's kind_state). Read-only outside this file
 * except through the functions below. */
struct radiant_act_tire {
	struct radiant_act_tire_config cfg;
	double pressure;           /* hPa */
	radiant_act_ms_t measured_t;
	bool valid;
	uint16_t wheel_speed;      /* 0.1 m/s */
	bool too_hot;
	bool reservoir_empty;
	bool has_target;
	int32_t target;            /* hPa */
	bool target_set;
	double leak_rate;          /* hPa/s, positive a loss */
	double last_valid;         /* the last valid reading (HOLD's target) */
	bool has_last_valid;
	radiant_act_ms_t rest_t;   /* a reading from here on is one at rest */
	bool settling;             /* the target was taken from an earlier one:
				    * it follows the readings until rest_t,
				    * and Maintain waits */
	double verified;           /* the last static, settled reading */
	radiant_act_ms_t verified_t;
	bool has_last_tick;
	radiant_act_ms_t last_tick;
	/* page 4 */
	uint8_t level;
	uint16_t reservoir_pressure; /* 10 hPa */
	uint8_t cartridges;
	uint16_t capacity;
	/* parameter 29 */
	uint16_t preset[RADIANT_ACT_TIRE_PRESETS];
	uint16_t preset_set;       /* bit i: preset i written */
	/* the change in progress: the motion procedure's data (the model's
	 * proc.data), tied to it by pool index and serial */
	uint8_t ch_proc;
	uint32_t ch_serial;
	bool ch_has_prev;          /* "prev_target" in data */
	bool ch_prev_has_target;
	int32_t ch_prev_target;
	bool ch_prev_set;
	double ch_start;
	bool ch_has_t_run;
	radiant_act_ms_t ch_t_run;
	bool ch_has_settled;
	radiant_act_ms_t ch_settled;
	bool ch_has_leak_t;        /* "leak_t": the leak effort began */
	radiant_act_ms_t ch_leak_t;
	/* counts, for the shell */
	uint32_t changes;          /* changes started */
	uint32_t top_ups;          /* Maintain top-ups started */
};

extern const struct radiant_act_kind_ops radiant_act_tire_ops;

/* Before radiant_act_core_init(): the state from `tc`, at `now`. */
void radiant_act_tire_init(struct radiant_act_tire *t,
			   const struct radiant_act_tire_config *tc,
			   radiant_act_ms_t now);
/* The core's configuration for this device (after
 * radiant_act_config_defaults(cfg, RADIANT_ACT_KIND_TIRE)): features,
 * modes, lock, latency, the opcodes it takes. */
void radiant_act_tire_configure(const struct radiant_act_tire_config *tc,
				struct radiant_act_config *cfg);
/* Set (or with `present` false, clear) a parameter directly, without a
 * command: a product's provisioning, the reference devices' installation
 * limits, the tests. -EINVAL for a pid the kind does not have. */
int radiant_act_tire_set_param(struct radiant_act_core *c, uint8_t pid,
			       int64_t value, bool present);

/* The board's inputs. A reading of the component's own sensor
 * (`pressure` < 0 keeps the value, `valid` false: the sensor failed). */
void radiant_act_tire_measure(struct radiant_act_core *c, radiant_act_ms_t now,
			      int32_t pressure, bool valid);
void radiant_act_tire_set_wheel_speed(struct radiant_act_core *c,
				      uint16_t speed);
void radiant_act_tire_set_too_hot(struct radiant_act_core *c, bool hot);
void radiant_act_tire_set_reservoir_empty(struct radiant_act_core *c,
					  bool empty);
/* The loss, in 0.1 hPa/s (positive: losing). */
void radiant_act_tire_set_leak(struct radiant_act_core *c, int32_t rate_x10);
void radiant_act_tire_set_reservoir(struct radiant_act_core *c, uint8_t level,
				    uint16_t pressure_10hpa,
				    uint8_t cartridges, uint16_t capacity);

/* What the pages say now. */
uint16_t radiant_act_tire_pressure(const struct radiant_act_core *c);
uint8_t radiant_act_tire_activity(const struct radiant_act_core *c);
uint8_t radiant_act_tire_validity(const struct radiant_act_core *c);
/* The effective limits (5.4): false until the installation limits are
 * set. */
bool radiant_act_tire_limits(const struct radiant_act_core *c, int64_t *lo,
			     int64_t *hi);

/* Tire Data (BLE): its length. The radiant_ble_ecomp_kind data hook (user
 * the core) wraps it. */
int radiant_act_tire_data(struct radiant_act_core *c, uint8_t *out,
			  size_t cap);
/* The same as struct radiant_ble_ecomp_kind's data hook: `user` the core,
 * `which` 0 (Tire Data has no extra characteristic). */
int radiant_act_tire_ble_data(void *user, uint8_t which, uint8_t *out,
			      size_t cap);

/* ── The byte layouts (5.10, 5.5, 5.14), for encoders and decoders alike ── */

struct radiant_act_tire_p1 {
	uint8_t seq;
	uint8_t activity;
	uint16_t pressure;
	uint16_t target;
	uint8_t validity;
	bool target_set;
	bool fault;
	bool locked;
	uint8_t mode;              /* 3 bits */
};

struct radiant_act_tire_p2 {
	uint8_t seq;
	uint8_t source;
	uint16_t verified;
	uint8_t verified_age;      /* 1 s */
	uint8_t last_state;
	uint8_t last_slot;
	bool limits_set;
	uint8_t measurement_age;   /* 0.25 s */
};

struct radiant_act_tire_p3 {
	uint8_t seq;
	uint16_t floor;
	uint16_t ceiling;
	uint16_t tolerance;
};

struct radiant_act_tire_p4 {
	uint8_t seq;
	uint8_t level;
	uint16_t reservoir_pressure;
	uint8_t cartridges;
	uint16_t capacity;
};

/* Byte 7 of page 1 is left 0xFF (the core's X_AUTH slot). */
void radiant_act_tire_p1_encode(const struct radiant_act_tire_p1 *p,
				uint8_t out[8]);
int radiant_act_tire_p1_decode(const uint8_t in[8],
			       struct radiant_act_tire_p1 *p);
void radiant_act_tire_p2_encode(const struct radiant_act_tire_p2 *p,
				uint8_t out[8]);
int radiant_act_tire_p2_decode(const uint8_t in[8],
			       struct radiant_act_tire_p2 *p);
void radiant_act_tire_p3_encode(const struct radiant_act_tire_p3 *p,
				uint8_t out[8]);
int radiant_act_tire_p3_decode(const uint8_t in[8],
			       struct radiant_act_tire_p3 *p);
void radiant_act_tire_p4_encode(const struct radiant_act_tire_p4 *p,
				uint8_t out[8]);
int radiant_act_tire_p4_decode(const uint8_t in[8],
			       struct radiant_act_tire_p4 *p);

/* Tire Data: page 1 bytes 1 bits 4-7 and 2-6, page 2 bytes 1 bits 4-7 and
 * 2-7, page 3 bytes 2-7, after flags 0 (no optional group). */
struct radiant_act_tire_data {
	uint16_t flags;
	uint8_t activity;
	uint16_t pressure;
	uint16_t target;
	uint8_t status;            /* page 1 byte 6 */
	uint8_t source;
	uint16_t verified;
	uint8_t verified_age;
	uint8_t last_procedure;    /* page 2 byte 5 */
	uint8_t limits;            /* page 2 byte 6 */
	uint8_t measurement_age;
	uint16_t floor;
	uint16_t ceiling;
	uint16_t tolerance;
};

int radiant_act_tire_data_encode(const struct radiant_act_tire_data *d,
				 uint8_t *out, size_t cap);
/* The fixed fields; a value with a flag bit set is read up to the fixed
 * part (the optional groups are not decoded): its length, or -EINVAL. */
int radiant_act_tire_data_decode(const uint8_t *in, size_t len,
				 struct radiant_act_tire_data *d);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_TIRE_H_ */
