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
 *   - page 1's fields by tools/ant_component.py's names (the MQTT state)
 *     and its pages as sample bus values (the bridge adapter,
 *     docs/radiant-bridge.md section 3);
 *   - its Control Point commands by tools/ant_component_control.py's step
 *     names, on top of the common ones (act_kind_command()), and its
 *     parameters' value lengths;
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

#define ARRAY_LEN(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))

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

/* A page field (tools/ant_component.py's layout item): `width` bits from
 * bit `bit` of the little-endian word at byte `byte`. */
struct act_field {
	const char *name;
	uint8_t byte;
	uint8_t bit;
	uint8_t width;
	bool sgn;
};

/* A Control Point parameter: its length in bytes (1-7) and these flags. */
#define ACT_P_WIDTH    0x07u
#define ACT_P_REASON   0x08u   /* the command reason (reason=, or the last arg) */
#define ACT_P_SIGNED   0x10u
#define ACT_P_OPTIONAL 0x20u
#define ACT_P_SEQ      0x40u   /* the request sequence: filled in, never an arg */
#define ACT_OP_PREFIXED 0x01u  /* only as "<prefix>_<name>" (gc_toggle) */

/* A Control Point command by its tools/ant_component_control.py step name. */
struct act_op {
	const char *name;
	uint8_t op;
	uint8_t flags;
	uint8_t np;
	uint8_t p[7];
};

struct act_kind {
	const char *name;        /* "fan": the log name */
	uint8_t kind;            /* RADIANT_ACT_KIND_* */
	uint8_t device_type;
	uint16_t period;         /* the observer period, counts */
	uint8_t record_page;     /* the measurement record page, 0 none */
	/* Page 1's fields, for the MQTT state document. */
	const struct act_field *page1;
	uint8_t npage1;
	/* The kind's own commands (opcodes 0x10-0x1F), also by
	 * "<prefix>_<name>". NULL: none. */
	const char *prefix;
	const struct act_op *ops;
	uint8_t nops;
	/* The value length of each parameter 16, 17, ... (Set Parameter). */
	const uint8_t *param_w;
	uint8_t nparam_w;
	/* A kind page (1-15, not the record page) as sample bus values: the
	 * count, at most `cap`. */
	uint8_t (*values)(const uint8_t page[8], struct act_value *out, uint8_t cap);
	/* A kind whose headline measurement has its age on another page (the
	 * tire: page 2's measurement age, future-components 5.3 and 5.10):
	 * whether page 1's ACT_FIELD_MAIN may go on the sample bus, given page
	 * 1, that page as last heard (NULL: not heard yet) and the ms since it
	 * came. NULL: always. act_kind_page_values() applies it. */
	bool (*main_fresh)(const uint8_t page1[8], const uint8_t *age_page,
			   uint32_t since_ms);
	/* With main_fresh: the longest a page 1 as last heard may wait for
	 * the age page it joins (act_pages_joined()). */
	uint32_t main_fresh_ms;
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

/* A kind page as sample bus values (k->values()), with page 1's
 * ACT_FIELD_MAIN left out when k->main_fresh() says the measurement is
 * stale: `age_page` the kind's page 2 as last heard (NULL: none),
 * `since_ms` how long ago. The other values, the raw validity among them,
 * still go (review 12). */
uint8_t act_kind_page_values(const struct act_kind *k, const uint8_t page[8],
			     const uint8_t *age_page, uint32_t since_ms,
			     struct act_value *out, uint8_t cap);

/* Pages 1 and 2 of one component as last heard: the bridge adapter's
 * (act_ctrl.c), one per binding, under its lock. */
struct act_pages {
	uint8_t page[2][8];
	bool have[2];
	uint32_t posted[2];     /* when last posted (changed, or a repost) */
	uint32_t heard[2];      /* when last heard, unchanged repeats included */
};

/* Forget both pages: bound to another component, or availability lost
 * (silence), so neither half of an old pair joins a new one. */
void act_pages_reset(struct act_pages *c);

/* Page 1 or 2 heard at `now` (ms): records when; whether its values go on
 * the sample bus (changed, first heard, or unchanged for `repost_ms`). */
bool act_pages_heard(struct act_pages *c, const uint8_t body[8], uint32_t now,
		     uint32_t repost_ms);

/* Page 2 just heard (act_pages_heard()): whether the page 1 held joins it
 * and its ACT_FIELD_MAIN may go on the bus now. Only for a kind with
 * main_fresh, and only while that page 1 was heard within the kind's
 * main_fresh_ms: an old page 1 is not made fresh by a new page 2 of the
 * same SEQ (review d55671e7 finding 09). */
bool act_pages_joined(const struct act_kind *k, const struct act_pages *c, uint32_t now);

/*
 * A master's repeat of its last burst packet, kept off the page path: one per
 * channel (act_ctrl.c), under its lock.
 *
 * After a transfer, a master's next broadcast repeats the last packet it sent
 * until its host writes a broadcast (ANT Rev 5.1 p.109; radiant_ant.c last_tx).
 * The core posts that next slot when the transfer ends, before the host has
 * heard the end, so a component's slot after each tagged answer (actuator
 * 14.3) carries the answer's tag packet as a broadcast: eight bytes of MAC
 * whose first byte reads as a page number. One in 256 reads as page 1 (bench
 * 2026-12-21, B5 s1e: "requested" 116, "speed" 10 on act/state for one
 * second), one in 256 as page 48 with a session id from nowhere. A packet past
 * a burst's first is never a page, so a broadcast equal to the last one heard
 * on the channel is that repeat and is dropped. A burst's first packet is a
 * page; its repeat (a burst that failed there) is that page again, and passes.
 */
struct act_repeat {
	uint8_t pkt[8];
	bool have;
};

/* A burst packet heard on the channel, `seq` its sequence (0: the first). */
void act_repeat_burst(struct act_repeat *r, uint8_t seq, const uint8_t pkt[8]);

/* A broadcast heard on the channel: true when it is the repeat of the last
 * burst packet past a first, to be dropped. Any other broadcast ends the
 * repeat (its host wrote): the packet is forgotten. */
bool act_repeat_drop(struct act_repeat *r, const uint8_t page[8]);

/*
 * "Available" (ACT_FIELD_AVAILABLE, posted RADIANT_SAMPLE_PRESENCE) of one
 * component: the bridge adapter's (act_ctrl.c), one per binding, under its
 * lock.
 *
 * THE KEEPALIVE (owner ruling 68). Pages 1 and 2 go on the bus only when they
 * change or every 10 s, so an idle component - a fan held at one speed - put
 * nothing on the bus for 10 s, and radiant_liveness.c, which hears samples
 * rather than frames, took it for gone after 8 periods (2 s at 4 Hz) and the
 * MQTT status flapped offline/online. So while its pages keep coming, a 1 goes
 * out again every act_keepalive_ms(): the first page heard after that long
 * sends it. Only a page sends one, so when the pages stop the keepalive stops
 * and the source still goes stale on real loss.
 */
struct act_presence {
	bool avail;             /* "available" 1 posted, no silence since */
	uint32_t heard;         /* when a page was last heard, ms */
	uint32_t beat;          /* when "available" 1 last went out, ms */
};

/* The keepalive ceiling, and the share of liveness's stale window
 * (ACT_STALE_PERIODS channel periods) the interval may take at most. */
#define ACT_KEEPALIVE_MS    1000u
#define ACT_STALE_PERIODS   8u  /* radiant_liveness.c's STALE_MULTIPLE */
#define ACT_KEEPALIVE_SHARE 2u  /* the interval is at most half the window */

/*
 * The keepalive interval for a channel period in 32768 Hz counts:
 * min(ACT_KEEPALIVE_MS, the stale window / ACT_KEEPALIVE_SHARE), and at least
 * 1 ms. Half the window, because a keepalive waits for the next page: the
 * longest gap between two is the interval plus one period (plus any pages
 * lost), 4 + 1 periods against the 8 that expire it. Period 0 (unknown):
 * ACT_KEEPALIVE_MS.
 */
uint32_t act_keepalive_ms(uint16_t period);

/* A page heard at `now` (ms): whether "available" 1 goes on the bus now -
 * the first page after a bind or a silence, or `interval_ms` since the last. */
bool act_presence_heard(struct act_presence *p, uint32_t now, uint32_t interval_ms);

/* The silence poll at `now`: whether the component just went silent (no page
 * for more than `silent_ms`) and "available" 0 goes on the bus. */
bool act_presence_silent(struct act_presence *p, uint32_t now, uint32_t silent_ms);

/* ── The command text (MQTT .../act/set) ────────────────────────────────── */

/*
 * One command per payload (tools/example_aero_automation.py's CONTRACT):
 *
 *   <command> [<arg> ...] [reason=<0-255>] [id=<0-65535>]
 *
 * <command> a Control Point command by its tools/ant_component_control.py
 * step name: the common ones (stop, cancel, set_mode, apply_preset,
 * restore_previous, lock, unlock, clear_fault, calibrate, reset_counters,
 * describe, query, keep_alive, input, get_descriptor, get_parameter,
 * set_parameter, remove_controller, set_role, open_window, teach, move_to,
 * set_position, step, toggle, hold, release_control) and the kind's own,
 * short or "<prefix>_<name>". The args are the parameters in order, as
 * decimals; the request sequence is filled in (`seq`); the reason is the
 * last parameter or reason=, and with neither `reason` (0xFF: none, the
 * parameter left out) is used. query takes <page> [<d1> <d2>] (page 70,
 * a data page request); get_parameter <id> [<index>]; set_parameter <id>
 * <value>, its length the parameter's. request_control and add_controller
 * are the link's, not a command here.
 *
 * The body length (opcode first, the rest 0xFF), or -EINVAL. `name` (may
 * be NULL) gets the command word as written, at most ACT_NAME_MAX - 1
 * characters; `id` (may be NULL) the id= token, -1 none.
 */
#define ACT_NAME_MAX 24u

int act_kind_command(const struct act_kind *k, const char *p, size_t len, uint8_t reason,
		     uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX], char name[ACT_NAME_MAX],
		     int32_t *id);

/* Page 1 as JSON members, no braces, by the kind's field names: the
 * length written, or -1 when `cap` is short. */
int act_kind_page1_json(const struct act_kind *k, const uint8_t page[8], char *out, size_t cap);

/* Parsing helpers the kinds share. */
bool act_word_is(const char *p, size_t len, const char *w);
/* A decimal in [lo, hi] (optional leading '-'): 0, or -EINVAL. */
int act_parse_int(const char *p, size_t len, int32_t lo, int32_t hi, int32_t *out);
/* The next space-separated token of p[0..len): its start and length, and
 * where the rest starts. False at the end. */
bool act_token(const char **p, size_t *len, const char **tok, size_t *tlen);

/* ── Names for the result and state text ────────────────────────────────── */

/* "accepted" ... "failed", "partial" (tools/example_aero_automation.py's
 * result states), "none" for 15. */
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
/* The whole uint32_t range: act_json_int() prints a long, 32 bits here. */
void act_json_uint(struct act_json *j, const char *key, uint32_t v);
void act_json_str(struct act_json *j, const char *key, const char *v);
void act_json_bool(struct act_json *j, const char *key, bool v);
/* Drop a trailing comma; the length, or -1 on overflow. */
int act_json_end(struct act_json *j);

#ifdef __cplusplus
}
#endif

#endif /* ACT_KIND_H_ */
