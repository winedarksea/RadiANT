/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_text.h - the MQTT side of the dongle's Equipment Component control
 * (CONFIG_ANT_DONGLE_ECOMP_CONTROL): topics, command payloads, the
 * component's state document and the result documents. Pure, so that
 * tests/act_ctrl covers it on native_sim; the sockets are mqtt_sink.c's.
 *
 * The topics and payloads are tools/example_aero_automation.py's CONTRACT
 * (<bridge> is CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, <uuid> the binding's 16
 * lower-case hex digits):
 *
 *   radiant/<bridge>/<uuid>/act/set     in:  "<command> [<arg> ...]
 *                                            [reason=<0-255>] [id=<n>]"
 *                                            (act_kind_command()); and the
 *                                            dongle's own "pair [head_unit|
 *                                            coordinator] [id=<n>]" and
 *                                            "forget [id=<n>]"
 *   radiant/<bridge>/<uuid>/act/result  out: "<command> <state> <reason or
 *                                            basis> [id=<n>]", one per state
 *                                            the procedure reports; <state>
 *                                            accepted ... partial; unknown
 *                                            when it went out and nothing
 *                                            came back (it may have run);
 *                                            or lost, busy, no_component,
 *                                            refused when it never reached
 *                                            the component (reason 0). The
 *                                            dongle's "pair" reports
 *                                            accepted, then completed or
 *                                            failed; "forget" completed
 *   radiant/<bridge>/<uuid>/act/state   out, retained: {"kind":n,"devnum":n,
 *                                            "page1":{...},"age_ms":n, and
 *                                            the dongle's "link", "role",
 *                                            "session", "records"}
 *                                            (act_view_json()); an empty
 *                                            retained message clears it when
 *                                            the component is released
 *
 * Retained messages on the set topics are not commands: they are dropped.
 *
 * The groups are the dongle's own (not in the CONTRACT):
 *
 *   radiant/<bridge>/act/group/<g>/set    in:  "members <uuid> <uuid>...",
 *                                              "preset <p> <uuid>=<command>;...",
 *                                              "apply <p>", "do <command>"
 *   radiant/<bridge>/act/group/<g>/result out: act_coord_outcome_json(),
 *                                              or act_text_group_refused()
 *
 * A command with no reason (reason= or its last argument) carries none; in
 * a group preset it carries *preset* (actuator 12.7, class 1).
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

#define ACT_REASON_NONE   0xFFu
#define ACT_REASON_PRESET 0x10u   /* actuator 12.7: class 1 preset */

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
	char name[ACT_NAME_MAX];   /* the command word, for the result */
	int32_t id;                /* the id= token, -1 none */
	uint8_t n;
	uint64_t uuids[ACT_COORD_MEMBERS];
	struct act_coord_body bodies[ACT_COORD_MEMBERS];
};

/* The binding uuid of "radiant/<bridge>/<16 hex>/act/set": 0, or
 * -EINVAL for any other topic. */
int act_text_topic_component(const char *t, size_t len, const char *bridge, uint64_t *uuid);
/* The group of "radiant/<bridge>/act/group/<0-9>/set". */
int act_text_topic_group(const char *t, size_t len, const char *bridge, uint8_t *group);

/* A payload on a component's topic, for a component of kind `k` (NULL:
 * the common commands only). 0, or -EINVAL; r->name and r->id are set
 * either way (a refusal's result names them). */
int act_text_component(const char *p, size_t len, const struct act_kind *k, uint8_t seq,
		       struct act_text_req *r);

/* What a group payload needs of the components: the kind of a member. */
typedef const struct act_kind *(*act_text_kind_of_fn)(void *user, uint64_t uuid);

/* A payload on a group's topic. `g` the group as configured (a preset
 * names members of it); `kind_of` the kind of a member (NULL: not bound,
 * the common words only). For "do", bodies[i] holds each member's own
 * parse; a member whose kind has no such word takes part and fails at once
 * (bodies[i].fail *not supported*, or *member missing* when it is not
 * bound), and -EINVAL only when no member takes the word. 0, -EINVAL. */
int act_text_group(const char *p, size_t len, const struct act_coord_group *g,
		   act_text_kind_of_fn kind_of, void *user, uint8_t seq,
		   struct act_text_req *r);

/* A result: "<name> <state> <reason> [id=<id>]". `transport` (lost, busy,
 * no_component, refused) when the command never reached the component,
 * reason 0; else the procedure's state. RADIANT_ACT_STATE_NONE (no state
 * heard) is "unknown" with RADIANT_ACT_R_TIMEOUT (sent, never answered: it
 * may have run, so a relative command is not sent again blindly) and
 * "lost" otherwise (never sent), reason 0. `id` -1 none. The length, or -1
 * when `cap` is short. */
int act_text_result(const char *name, uint8_t state, uint8_t reason, const char *transport,
		    int32_t id, char *out, size_t cap);

/* A group command refused before any member was sent to, on the group's
 * result topic: {"group":g,"op":"<its first word>","state":"refused",
 * "reason":"invalid"|"busy"|"undefined"|"error","final":true,"members":[]}
 * for -EINVAL, -EBUSY (an operation runs), -ENOENT (no such preset, or no
 * members) and anything else. The length, or -1. */
int act_text_group_refused(uint8_t group, const char *op, int err, char *out, size_t cap);

/* 16 lower-case hex digits and a NUL. */
void act_text_uuid(uint64_t uuid, char out[17]);

/* ── The component's view, for its state document ───────────────────────── */

#define ACT_VIEW_RECORDS 4u
#define ACT_VIEW_STALE_MS 10000   /* a record not heard again for this long */
/* The longest a state document waits, after a terminal result, for a page 1
 * heard after it (act_view_held()). */
#define ACT_VIEW_HOLD_MS 2000

struct act_view_record {
	bool used;
	struct radiant_act_record r;
	int64_t heard;
};

struct act_view {
	const struct act_kind *kind;
	bool have1;
	uint8_t page1[8];
	int64_t heard1;            /* when page 1 was last heard */
	uint32_t n1;               /* page 1s heard */
	bool result_hold;          /* a terminal result since page 1 n1 */
	uint32_t result_n1;        /* n1 when it was heard */
	int64_t result_t;
	struct act_view_record rec[ACT_VIEW_RECORDS];
	bool have48;
	uint32_t session_id;
	uint8_t config_rev;
	uint8_t state_rev;
	int64_t last_heard;
	bool changed;              /* page 1, the session or a record, since
				    * the last act_view_json() */
};

void act_view_init(struct act_view *v, const struct act_kind *k);
/* A broadcast page of the component (8 bytes). */
void act_view_hear(struct act_view *v, int64_t now, const uint8_t page[8]);
/* A terminal result of the component's was heard at `now`: the page 1 held
 * is from before it (bench 2026-12-21: "move_to 0 completed", then a
 * document still "changing" from the page 1 of the move). */
void act_view_result(struct act_view *v, int64_t now);
/* True while the next state document waits: a terminal result came after
 * the newest page 1, and less than ACT_VIEW_HOLD_MS ago. A document never
 * goes out older than a result published before it while page 1 still
 * comes; once it stops coming, its "age_ms" says how old the page is. */
bool act_view_held(const struct act_view *v, int64_t now);
/* The state document: {"kind":8,"devnum":n,"page1":{<page 1 by the kind's
 * field names>},"age_ms":<since page 1 was heard>,"link":"ready","role":n,
 * "session":n,"records":[{"q":1,"value":..,"validity":"valid","source":0,
 * "age_ms":..},..]}; "page1" and "age_ms" only once page 1 is heard. A
 * record's age is the age it carried plus the time since it was heard
 * (2.5: age counts from the original measurement); one not heard again for
 * ACT_VIEW_STALE_MS reads "stale". The length, or -1. */
int act_view_json(struct act_view *v, int64_t now, uint16_t devnum, const char *link,
		  uint8_t role, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* ACT_TEXT_H_ */
