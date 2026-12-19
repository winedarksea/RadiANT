/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind.h - what the dongle knows of each Equipment Component kind
 * (CONFIG_ANT_DONGLE_ECOMP_CONTROL): one file per kind, act_kind_<name>.c,
 * and nothing else to change but its line in act_kind_table[]
 * (act_kind.c) and in CMakeLists.txt.
 *
 * Provenance: this project's own specifications (docs/radiant-actuator.md,
 * docs/radiant-future-components.md, docs/radiant-strength.md); the byte
 * layouts are the kinds' codecs in radiant/include/radiant/radiant_act_*.h.
 *
 * A kind gives:
 *   - its identity: kind, device type, observer period (actuator 13.1) and
 *     the page its measurement records ride (future-components 2.5);
 *   - its pages as MQTT state (JSON members) and as sample bus values (the
 *     bridge adapter, docs/radiant-bridge.md section 3);
 *   - its command words, on top of the common ones (act_kind_command());
 *   - for a brake, whether page 1 reports it applied (the relay of
 *     future-components 3.8).
 *
 * Kernel-free and allocation-free: tests/act_ctrl compiles every kind on
 * native_sim.
 */
#ifndef ACT_KIND_H_
#define ACT_KIND_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_profile_actuator.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A value for the sample bus (struct radiant_sample without the source and
 * the time). */
struct act_value {
	uint8_t field_id;
	uint8_t field_type;
	int8_t exp;
	int64_t raw;
};

/* Field ids on a component's source (radiant_bridge.h: 0x00-0x1F is the
 * profile block; the common-page adapter posts 0x20-0x3F, pages 80-82).
 * 0x00-0x0F the kind's page fields (the kinds share the first eight);
 * 0x10 AVAILABLE, as the light and the radar; 0x11-0x1F a measurement
 * record of quantity 1-15 (id 0x10 + quantity), when the quantity has a
 * decimal unit in the vocabulary. */
#define ACT_FIELD_MAIN       0x00u  /* the kind's headline: speed, position, ... */
#define ACT_FIELD_REQUESTED  0x01u
#define ACT_FIELD_MODE       0x02u  /* enum, actuator 12.7 */
#define ACT_FIELD_MOVING     0x03u  /* boolean */
#define ACT_FIELD_FAULT      0x04u  /* boolean */
#define ACT_FIELD_LAST_STATE 0x05u  /* enum, actuator 7 */
#define ACT_FIELD_OVERRIDE   0x06u  /* boolean */
#define ACT_FIELD_LOCKED     0x07u  /* boolean */
#define ACT_FIELD_KIND_0     0x08u  /* 0x08-0x0F: the kind's own */
#define ACT_FIELD_AVAILABLE  0x10u
#define ACT_FIELD_RECORD_0   0x10u  /* + quantity 1-15 */

#define ACT_VALUES_MAX 12u

static inline void act_value_put(struct act_value *out, uint8_t *n, uint8_t cap,
				 uint8_t field_id, uint8_t field_type, int8_t exp, int64_t raw)
{
	if (*n < cap) {
		out[*n].field_id = field_id;
		out[*n].field_type = field_type;
		out[*n].exp = exp;
		out[*n].raw = raw;
		(*n)++;
	}
}

struct act_kind {
	const char *name;        /* "fan": the MQTT and log name */
	uint8_t kind;            /* RADIANT_ACT_KIND_* */
	uint8_t device_type;
	uint16_t period;         /* the observer period, counts */
	uint8_t record_page;     /* the measurement record page, 0 none */
	/* A kind page (1-15, not the record page) as JSON members, no braces:
	 * the length written, 0 for a page it does not show, -1 when `cap`
	 * is short. */
	int (*state_json)(const uint8_t page[8], char *out, size_t cap);
	/* The same page as sample bus values: the count, at most `cap`. */
	uint8_t (*values)(const uint8_t page[8], struct act_value *out, uint8_t cap);
	/* A word of the kind (`word`, then its arguments, `args` up to the
	 * end, may be empty): the body length; -ENOENT not the kind's word
	 * (the common words are tried next); -EINVAL a bad argument.
	 * `reason` the command reason byte (0xFF none), `seq` a request
	 * sequence for the commands that take one. May be NULL. */
	int (*command)(const char *word, size_t wlen, const char *args, size_t alen,
		       uint8_t reason, uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX]);
	/* A brake's page 1: 1 applied, 0 released, -1 not a page 1 or the
	 * application signal not available. NULL for every other kind. */
	int (*applied)(const uint8_t page[8]);
};

extern const struct act_kind act_kind_fan;
extern const struct act_kind act_kind_brake;
extern const struct act_kind act_kind_tire;
extern const struct act_kind act_kind_strength;
extern const struct act_kind act_kind_aero;
extern const struct act_kind act_kind_dropper;
extern const struct act_kind act_kind_suspension;
extern const struct act_kind act_kind_shifting;

/* Every kind this image knows, and the one for a device type (NULL). */
extern const struct act_kind *const act_kind_table[];
extern const size_t act_kind_count;
const struct act_kind *act_kind_for_device_type(uint8_t device_type);
const struct act_kind *act_kind_by_name(const char *name, size_t len);

/* ── The command text (MQTT .../ecomp/set) ──────────────────────────────── */

/*
 * One command per payload: a word and its arguments, separated by spaces;
 * trailing spaces, CR and LF ignored. The kind's words first, then these:
 *
 *   stop | cancel | hold | toggle | lock | unlock | restore
 *   clear_fault | release_control
 *   mode <0-15>            SET_MODE (actuator 12.7)
 *   preset <0-14>          APPLY_PRESET (the component's own, page 55)
 *   move <0-100>           MOVE_TO, the kind's main percentage
 *   position <0-255>       SET_POSITION, the kind's semantic id
 *   step <-128..127, !0>   STEP
 *   calibrate [routine]    CALIBRATE
 *   raw <2-16 hex digits>  any body, opcode first (service, parameters)
 *
 * The body length, or -EINVAL. `reason`: the command reason byte the
 * Motion and Mode commands carry (0x00 operator, 0x10 preset; 0xFF none).
 */
int act_kind_command(const struct act_kind *k, const char *p, size_t len, uint8_t reason,
		     uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX]);

/* The opcode's name for a result ("move", "speed" is "move"), or "op_XX"
 * written into `buf`. */
const char *act_kind_op_name(uint8_t opcode, char buf[8]);

/* Parsing helpers the kinds share. */
bool act_word_is(const char *p, size_t len, const char *w);
/* A decimal in [lo, hi] (optional leading '-'): 0, or -EINVAL. */
int act_parse_int(const char *p, size_t len, int32_t lo, int32_t hi, int32_t *out);
/* The next space-separated token of p[0..len): its start and length, and
 * where the rest starts. False at the end. */
bool act_token(const char **p, size_t *len, const char **tok, size_t *tlen);

/* ── Names for the result and state text ────────────────────────────────── */

/* "accepted" ... "partially_completed", "none" for 15 and "no_answer" never
 * comes from here (the caller says it). */
const char *act_state_name(uint8_t state);
/* The reason code's name (actuator 15.5), or NULL for a kind or unknown
 * code. For *completed* the byte is the completion basis: act_basis_name. */
const char *act_reason_name(uint8_t reason);
const char *act_basis_name(uint8_t basis);
const char *act_validity_name(uint8_t validity);

/* ── Measurement records (future-components 2.5) ─────────────────────────── */

/* A record as a bus value: false for a quantity with no decimal unit in
 * the vocabulary, or one past 15, or a record that is not valid or
 * provisional (stale and invalid post nothing: the last value is never
 * repeated as fresh). */
bool act_record_value(const struct radiant_act_record *r, struct act_value *out);

/* ── JSON helpers (no allocation; the result is cut at `cap`) ────────────── */

struct act_json {
	char *buf;
	size_t cap;
	size_t len;
	bool overflow;
};

void act_json_init(struct act_json *j, char *buf, size_t cap);
void act_json_raw(struct act_json *j, const char *s);
/* `"key":value,` - the trailing comma is removed by act_json_end(). */
void act_json_int(struct act_json *j, const char *key, int64_t v);
void act_json_str(struct act_json *j, const char *key, const char *v);
void act_json_bool(struct act_json *j, const char *key, bool v);
/* Drop a trailing comma; the length, or -1 on overflow. */
int act_json_end(struct act_json *j);

#ifdef __cplusplus
}
#endif

#endif /* ACT_KIND_H_ */
