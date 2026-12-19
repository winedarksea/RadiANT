/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_text.h - the MQTT side of the dongle's Equipment Component control
 * (CONFIG_ANT_DONGLE_ECOMP_CONTROL): topics, command payloads, the
 * component's state document and the result documents. Pure, so that
 * tests/act_ctrl covers it on native_sim; the sockets are mqtt_sink.c's.
 *
 * Topics (<bridge> is CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, <uuid> the binding's
 * 16 lower-case hex digits):
 *
 *   radiant/<bridge>/<uuid>/ecomp/set      in:  a command, or
 *                                               "pair [head_unit|coordinator]",
 *                                               "forget"
 *   radiant/<bridge>/<uuid>/ecomp/result   out: {"id":n,"cmd":"move",
 *                                               "state":"completed",
 *                                               "reason":"measured"}
 *   radiant/<bridge>/<uuid>/ecomp/state    out, retained: the component
 *                                               (act_view_json())
 *   radiant/<bridge>/ecomp/group/<g>/set   in:  "members <uuid> <uuid>...",
 *                                               "preset <p> <uuid>=<command>;...",
 *                                               "apply <p>", "do <command>"
 *   radiant/<bridge>/ecomp/group/<g>/result out: act_coord_outcome_json()
 *
 * A command is act_kind_command()'s text. One sent on .../ecomp/set carries
 * the command reason *operator*; one in a group preset *preset*.
 */
#ifndef ACT_TEXT_H_
#define ACT_TEXT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_profile_actuator.h>

#include "act_coord.h"
#include "act_kind.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ACT_REASON_OPERATOR 0x00u   /* actuator 12.7: class 0 operator */
#define ACT_REASON_PRESET   0x10u   /* class 1 preset */

enum act_text_op {
	ACT_TEXT_NONE = 0,
	ACT_TEXT_PAIR,       /* role */
	ACT_TEXT_FORGET,
	ACT_TEXT_COMMAND,    /* body, len */
	ACT_TEXT_MEMBERS,    /* uuids, n */
	ACT_TEXT_PRESET,     /* preset, bodies (indexed as the group's members) */
	ACT_TEXT_APPLY,      /* preset */
	ACT_TEXT_DO,         /* body, len: parsed for every member's kind */
};

struct act_text_req {
	uint8_t op;
	uint8_t role;
	uint8_t preset;
	uint8_t len;
	uint8_t body[RADIANT_ACT_BODY_MAX];
	uint8_t n;
	uint64_t uuids[ACT_COORD_MEMBERS];
	struct act_coord_body bodies[ACT_COORD_MEMBERS];
};

/* The binding uuid of "radiant/<bridge>/<16 hex>/ecomp/set": 0, or
 * -EINVAL for any other topic. */
int act_text_topic_component(const char *t, size_t len, const char *bridge, uint64_t *uuid);
/* The group of "radiant/<bridge>/ecomp/group/<0-9>/set". */
int act_text_topic_group(const char *t, size_t len, const char *bridge, uint8_t *group);

/* A payload on a component's topic, for a component of kind `k` (NULL:
 * the common words only). 0, or -EINVAL. */
int act_text_component(const char *p, size_t len, const struct act_kind *k, uint8_t seq,
		       struct act_text_req *r);

/* What a group payload needs of the components: the kind of a member. */
typedef const struct act_kind *(*act_text_kind_of_fn)(void *user, uint64_t uuid);

/* A payload on a group's topic. `g` the group as configured (a preset
 * names members of it); `kind_of` the kind of a member (NULL: not bound,
 * the common words only). For "do", the command is parsed with the first
 * member's kind and bodies[i] holds each member's own parse. 0, -EINVAL. */
int act_text_group(const char *p, size_t len, const struct act_coord_group *g,
		   act_text_kind_of_fn kind_of, void *user, uint8_t seq,
		   struct act_text_req *r);

/* A command's result document: `id` the request number, `opcode` the
 * body's first byte. State RADIANT_ACT_STATE_NONE is "no_answer"; a
 * refusal before the radio (not paired, busy) is `refused` with no state. */
int act_text_result_json(uint32_t id, uint8_t opcode, uint8_t state, uint8_t reason,
			 const char *refused, char *out, size_t cap);

/* 16 lower-case hex digits and a NUL. */
void act_text_uuid(uint64_t uuid, char out[17]);

/* ── The component's view, for its state document ───────────────────────── */

#define ACT_VIEW_RECORDS 4u
#define ACT_VIEW_STALE_MS 10000   /* a record not heard again for this long */

struct act_view_record {
	bool used;
	struct radiant_act_record r;
	int64_t heard;
};

struct act_view {
	const struct act_kind *kind;
	bool have[2];
	uint8_t page[2][8];        /* page 1, and the newest other kind page */
	struct act_view_record rec[ACT_VIEW_RECORDS];
	bool have48;
	uint32_t session_id;
	uint8_t config_rev;
	uint8_t state_rev;
	int64_t last_heard;
	bool changed;              /* since the last act_view_json() */
};

void act_view_init(struct act_view *v, const struct act_kind *k);
/* A broadcast page of the component (8 bytes). */
void act_view_hear(struct act_view *v, int64_t now, const uint8_t page[8]);
/* The state document: {"kind":"fan","link":"ready","role":..,
 * "session":..,"heard_ms":..,<the kind's page members>,"records":[{"q":1,
 * "value":..,"validity":"valid","source":0,"age_ms":..},..]}. A record's
 * age is the age it carried plus the time since it was heard (2.5: age
 * counts from the original measurement); one not heard again for
 * ACT_VIEW_STALE_MS reads "stale". The length, or -1. */
int act_view_json(struct act_view *v, int64_t now, const char *link, uint8_t role,
		  char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* ACT_TEXT_H_ */
