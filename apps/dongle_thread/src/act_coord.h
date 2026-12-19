/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_coord.h - the dongle's coordinator (CONFIG_ANT_DONGLE_ECOMP_CONTROL):
 * groups of Equipment Components of any kinds, presets over them, and the
 * outcome of a group operation per member.
 *
 * Provenance: this project's own specification, docs/radiant-actuator.md
 * section 12.10 and docs/radiant-future-components.md section 2.11; the
 * outcome rule is the reference runner's group_outcome()
 * (tools/ec_trace_runner.py).
 *
 * A group is up to ACT_COORD_MEMBERS configured members, named by binding
 * uuid. A preset gives each member one command body (or none: that member
 * takes no part). An operation, a preset or one command to every member,
 * is a group procedure here and one procedure per member at the members:
 *
 *   - while any member is non-terminal the group shows the least advanced
 *     member state (and that member's reason);
 *   - when all are terminal it is *completed* if all completed, *partially
 *     completed* if at least one did, else the state they share (with the
 *     reason they share), else *failed*;
 *   - the members are the configured ones, not the ones heard: a member
 *     that is not there to send to (not bound, not paired, never heard)
 *     ends *failed: member missing*; one whose command went out and never
 *     answered counts as *failed: member missing* for the group's state but
 *     is reported *unknown* itself (it may have run unheard: future-
 *     components 2.11), so a group never reads *completed* over a silent
 *     member;
 *   - a member whose send finds the dongle's command queue full (-EBUSY) is
 *     sent again at the next act_coord_tick(); still full, it ends *failed:
 *     busy* (owner ruling 19);
 *   - a member that takes part but cannot take the command (its kind has
 *     no such word: act_coord_body.fail) ends *failed* with that reason at
 *     once, never left out silently.
 *
 * Kernel-free: the caller sends through io.send and feeds each member's
 * states back with act_coord_member_result().
 */
#ifndef ACT_COORD_H_
#define ACT_COORD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_profile_actuator.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ACT_COORD_GROUPS
#define ACT_COORD_GROUPS  2u
#endif
#define ACT_COORD_MEMBERS 4u
#define ACT_COORD_PRESETS 4u

/* The tags of a group's member commands: bit 31 set, then the operation's
 * number, the group and the member. Other tags are the caller's own. */
#define ACT_COORD_TAG_BIT 0x80000000u
static inline bool act_coord_is_tag(uint32_t tag)
{
	return (tag & ACT_COORD_TAG_BIT) != 0u;
}

#define ACT_COORD_OP_DO 0xFFu   /* the same command to every member */

struct act_coord_body {
	uint8_t len;               /* 0: no part in it, unless `fail` */
	/* Nonzero: the member takes part but cannot take the command, and
	 * ends *failed* with this reason at once (len 0). */
	uint8_t fail;
	uint8_t body[RADIANT_ACT_BODY_MAX];
};

struct act_coord_member {
	uint64_t uuid;
	bool involved;             /* part of the operation in flight */
	bool done;
	bool unknown;              /* sent, never answered (failed for the group) */
	uint8_t state;
	uint8_t reason;
	struct act_coord_body retry; /* len != 0: send again at the next tick */
};

struct act_coord_group {
	bool used;
	uint8_t n;                 /* members configured */
	struct act_coord_member m[ACT_COORD_MEMBERS];
	bool preset_defined[ACT_COORD_PRESETS];
	struct act_coord_body preset[ACT_COORD_PRESETS][ACT_COORD_MEMBERS];
	/* the operation in flight, or the last one */
	bool running;
	uint8_t op;                /* preset index, or ACT_COORD_OP_DO */
	uint16_t op_seq;
	bool starting;             /* start() is sending: outcomes wait for it */
	uint8_t state;             /* the group's */
	uint8_t reason;
};

struct act_coord_io {
	void *user;
	/* Send `body` to member `uuid` under `tag`: 0 sent (its states come
	 * back through act_coord_member_result(), possibly inside this call);
	 * -EBUSY the command queue is full (sent again at the next tick);
	 * anything else, the member is not there (*failed: member missing*). */
	int (*send)(void *user, uint64_t uuid, const uint8_t *body, size_t len, uint32_t tag);
	/* The operation's outcome changed; `final` once every member is
	 * terminal. May be NULL. */
	void (*outcome)(void *user, uint8_t group, const struct act_coord_group *g, bool final);
};

struct act_coord {
	struct act_coord_group g[ACT_COORD_GROUPS];
	uint16_t seq;
	struct act_coord_io io;
};

void act_coord_init(struct act_coord *c, const struct act_coord_io *io);

/* Configure group `group`'s members (1-ACT_COORD_MEMBERS uuids, none 0,
 * none twice); forgets its presets. -EINVAL, -EBUSY while it runs. */
int act_coord_set_members(struct act_coord *c, uint8_t group, const uint64_t *uuids,
			  uint8_t n);
/* The member index of `uuid` in `group`, or -1. */
int act_coord_member_index(const struct act_coord *c, uint8_t group, uint64_t uuid);
/* Preset `preset` of `group`: member `member`'s body (len 0: no part). */
int act_coord_set_preset(struct act_coord *c, uint8_t group, uint8_t preset,
			 uint8_t member, const uint8_t *body, size_t len);
/* Run a preset (its defined members), or `body` to every member
 * (act_coord_do). 0, -EINVAL, -ENOENT an undefined preset or empty group,
 * -EBUSY while an operation runs. Members that are not there end at once. */
int act_coord_apply(struct act_coord *c, uint8_t group, uint8_t preset);
int act_coord_do(struct act_coord *c, uint8_t group, const uint8_t *body, size_t len);
/* The same with each member's own body (one command parsed for each
 * member's kind; len 0: no part). */
int act_coord_do_each(struct act_coord *c, uint8_t group,
		      const struct act_coord_body bodies[ACT_COORD_MEMBERS]);
/* A member command's state (the link's result): true when the tag was one
 * of this coordinator's operations in flight. RADIANT_ACT_STATE_NONE with
 * RADIANT_ACT_R_TIMEOUT (sent, no answer) is *unknown* for the member and
 * *failed: member missing* for the group; with any other reason (never
 * sent) *failed: member missing*. */
bool act_coord_member_result(struct act_coord *c, uint32_t tag, uint8_t state,
			     uint8_t reason);
/* Send again what found the queue full (-EBUSY) at the last try. Call at
 * every poll; cheap when nothing waits. */
void act_coord_tick(struct act_coord *c);

/* Section 12.10's rule over `n` member (state, reason) pairs. */
void act_coord_aggregate(const uint8_t *states, const uint8_t *reasons, uint8_t n,
			 uint8_t *state, uint8_t *reason);

/* The outcome as JSON: {"group":g,"op":"preset 1","state":..,"reason":..,
 * "final":b,"members":[{"uuid":"..","state":..,"reason":..},..]}. A member
 * that never answered shows "state":"unknown","reason":"timeout". The
 * length, or -1 when `cap` is short. */
int act_coord_outcome_json(uint8_t group, const struct act_coord_group *g, bool final,
			   char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* ACT_COORD_H_ */
