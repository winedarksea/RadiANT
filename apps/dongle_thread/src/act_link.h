/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_link.h - the kernel-free half of the dongle's controller of one
 * Equipment Component (CONFIG_ANT_DONGLE_ECOMP_CONTROL): the dongle as a
 * RadiANT controller in a head unit or bike coordinator slot.
 *
 * Provenance: this project's own specification, docs/radiant-actuator.md
 * sections 6-10, 14, 22 and 28.1; the controller is
 * radiant_act_controller.h. The shape is apps/remote's rm_link.c (one
 * transmit slot, a short queue, the join after the pairing), for commands
 * rather than inputs.
 *
 * What it does:
 *   - Pairing (CONFIG_RADIANT_SEC_X25519): a window found on the
 *     component's channel (radiant_act_pairer), the configuration window
 *     (it grants *configuration app*), then the join: Request Control with
 *     no control description (revision 0xFF), and Set Controller Role on its
 *     own slot to the role asked for (head unit or bike coordinator, section
 *     8). The first tagged answer confirms the slot (28.1.6).
 *   - Pairing again (28.1.6, "Re-pairing the same controller"): the pairing
 *     in use is set aside, not forgotten. The new slot is confirmed and
 *     stored first; then the old one is removed with Remove Controller on
 *     that slot under its own key, then Set Controller Role. A removal with no
 *     answer in ACT_LINK_OLD_MS leaves the old slot and keeps the new link.
 *     A pairing that fails or times out goes back to the old one, ready. Only
 *     a window that shows a full table (room 0) removes the old slot first;
 *     after that removal a failed pairing leaves none.
 *   - Commands: one body (opcode first, 1-8 bytes) per call, under a caller's
 *     tag. Each state heard for it goes to io.result; the terminal one ends
 *     it. Two ends carry RADIANT_ACT_STATE_NONE, no state heard:
 *     ACT_LINK_UNANSWERED (a burst of it went on the air and no tagged
 *     answer came within ACT_LINK_ANSWER_MS of its last send: it may have
 *     run unheard, MQTT "unknown"), and ACT_LINK_NOT_SENT (no burst of it
 *     went on the air: no session or control, a radio busy, no slot reached
 *     while the channel searched, the counter block not stored, the pairing forgotten first: MQTT "lost").
 *   - A command's age runs from act_link_command() - through a rejoin's
 *     resend too - and every page 32 burst is built again with its age so
 *     far just before it goes to the radio. One that a burst can no longer
 *     carry (2.52 s, RADIANT_ACT_MAX_AGE_SO_FAR) is not handed over: a
 *     queued copy is dropped, and a command not yet taken by the radio, or
 *     waiting for a rejoin, ends then. A command that ends drops its queued
 *     copies first, so nothing of it reaches the radio after its result.
 *   - A command the controller holds (refused *stale session* under a page
 *     48 id not yet confirmed: radiant_act_ctl_hear()) is kept, not timed
 *     out, for up to ACT_LINK_HOLD_MS; what the controller then sends for it
 *     through its io.send (the same counter asked again, or a resend under
 *     the confirmed id) goes out on this link. Only a command the refusal
 *     says never ran is resent under a new counter (owner ruling 23,
 *     2026-12-19); one asked again under its own counter that the
 *     component no longer takes ends unanswered (unknown), never resent.
 *   - A tagged *rejected: stale session* (the component has no control
 *     session for this slot, as after a restored pairing) asks for control
 *     again and sends the command once more after it, with its original
 *     age (above): a rejoin slower than that ends it, unknown.
 *   - A lost tagged answer is asked for again: a command whose broadcast
 *     page 33 shows it ended while its own tagged answer never came goes
 *     again under its own counter, and the component answers it from its
 *     result (radiant_act_ctl_ask(): at most 3 asks, 1 s apart). Without
 *     it a lost *completed* left the command at *executing* until
 *     ACT_LINK_RUN_MS, then "unknown": the component sends that answer once
 *     (once more only after a failed burst: actuator 14.3).
 *   - No tagged answer at all, but the broadcast page 33 names the command's
 *     own counter (radiant_act_ctl_seen()): the component took it. Shown in
 *     progress, it waits as an accepted command (ACT_LINK_RUN_MS); shown
 *     ended, ACT_LINK_ANSWER_MS runs from that page while it is asked for.
 *     Without it, both answers of a move longer than ACT_LINK_ANSWER_MS lost
 *     ended it "unknown" mid-move (bench 2026-12-21). Untagged, so never a
 *     result: a forged page can hold a command for ACT_LINK_RUN_MS at most.
 *   - The session: page 48 sets it. A new id makes radiant_act_ctl_hear()
 *     fail what was outstanding with *restart* (section 9); this link reports
 *     each such command once, failed: restart, and does NOT send it again (a
 *     relative command must not run twice: the caller decides). It then asks
 *     for control again before any other command. With no session it asks
 *     for page 48 with page 70.
 *   - Persistence through io.persist: the pairing, the counter block end
 *     (advance before use), the last session id and the root. While pairing
 *     again the stored pairing stays the old one until the new slot is
 *     confirmed; the old one is then kept through io.persist_old until its
 *     slot is dealt with, so a restart resumes the removal.
 */
#ifndef ACT_LINK_H_
#define ACT_LINK_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_profile_actuator.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ACT_LINK_QUEUE      4u
#define ACT_LINK_CMDS       4u     /* commands outstanding at once */
#define ACT_LINK_ANSWER_MS  3000   /* past the controller's 2.52 s retransmit age */
#define ACT_LINK_RUN_MS     300000 /* accepted, then no state for this long */
#define ACT_LINK_STEP_MS    2600   /* a join step with no answer goes again */
#define ACT_LINK_SESSION_ASK_MS 2000
/* Removing the old slot after pairing again: its Request Control and Remove
 * Controller, all tries together. */
#define ACT_LINK_OLD_MS     (4 * ACT_LINK_STEP_MS)
#define ACT_LINK_MAX_AGE_CODE 0u   /* a command's maximum age: the default */
/* A command the controller holds for a session confirmation is kept this
 * long past its own timeout (two Request Control attempts and an answer):
 * OWNER-PENDING, the bound is this project's choice. */
#define ACT_LINK_HOLD_MS    (2 * ACT_LINK_STEP_MS + ACT_LINK_ANSWER_MS)

/* io.result's reasons for RADIANT_ACT_STATE_NONE (no state heard). */
#define ACT_LINK_UNANSWERED RADIANT_ACT_R_TIMEOUT  /* sent: it may have run */
#define ACT_LINK_NOT_SENT   RADIANT_ACT_R_NONE     /* never went out */

#define ACT_PAIRING_VERSION 1u

/* What survives a power cycle. */
struct act_pairing {
	uint8_t version;
	uint8_t valid;
	uint8_t kind;
	uint8_t device_type;
	uint8_t slot;
	uint8_t role;             /* the role this side asked for */
	uint8_t role_set;         /* Set Controller Role answered completed */
	uint8_t have_session;
	uint16_t devnum;
	uint16_t period;
	uint8_t k_slot[16];
	uint32_t counter_end;     /* the counter block's end (controller.h) */
	uint32_t session_id;      /* the last page 48 heard */
	uint8_t has_root;
	uint8_t w;
	uint32_t generation;
	uint8_t k_bcast[16];
};

struct act_link_io {
	void *user;
	/* An 8-byte frame (page 61 or 70) as acknowledged data in the next
	 * reply slot. 0, or the queue keeps it and offers it again. */
	int (*send_frame)(void *user, const uint8_t frame[8]);
	/* A 24-byte page 32 command as a 3-packet burst. */
	int (*send_burst)(void *user, const uint8_t burst[24]);
	/* Store the pairing record (called with every change): 0, or the
	 * error. A failure to store a new counter block end refuses the
	 * command that needed it (no counter is used before its block is
	 * stored). May be NULL. */
	int (*persist)(void *user, const struct act_pairing *p);
	/* The same for the pairing whose old slot is still to be removed, in a
	 * record of its own (`valid` 0: delete it). May be NULL. */
	int (*persist_old)(void *user, const struct act_pairing *p);
	/* A command's state: each one heard, the terminal one last.
	 * RADIANT_ACT_STATE_NONE with ACT_LINK_UNANSWERED or ACT_LINK_NOT_SENT:
	 * no state heard (above). May be NULL. */
	void (*result)(void *user, uint32_t tag, uint8_t state, uint8_t reason);
	/* radiant_act_ctl_hear() in its place, when another owner shares the
	 * controller (the bridge's fan sink: radiant_fan_sink_heard()). Its
	 * return value and counter are that call's. May be NULL. */
	int (*hear_ctl)(void *user, int64_t now, const uint8_t *data, size_t len,
			uint32_t *counter);
};

enum act_link_state {
	ACT_UNPAIRED = 0,
	ACT_PAIRING,     /* a window: search, keys, result */
	ACT_JOINING,     /* Request Control, Set Controller Role */
	ACT_READY,
	ACT_FAILED,      /* the last pairing failed */
};

enum act_item_kind {
	ACT_ITEM_FRAME = 0,  /* page 70 */
	ACT_ITEM_PAIR,       /* a pairer reply (page 61) */
	ACT_ITEM_COMMAND,    /* a page 32 burst, retransmitted with its age */
	ACT_ITEM_RAW,        /* a page 32 burst made on the shared controller
			      * (act_link_send_raw()): rebuilt with its age at
			      * the hand-off, never resent here */
	ACT_ITEM_ASK,        /* a page 32 burst asking again under its own
			      * counter for a lost tagged answer
			      * (radiant_act_ctl_ask()): built at the hand-off */
};

struct act_item {
	uint8_t kind;
	uint8_t len;        /* 8 or 24 */
	uint8_t data[24];
	uint32_t counter;
};

struct act_cmd {
	bool used;
	bool sent;          /* handed to the controller (it has a counter) */
	bool ever_sent;     /* a burst of it went on the air, or may have: set at
			     * the hand-over, cleared again when the transfer
			     * ended with nothing sent (act_link_unsent()) */
	bool rejoined;      /* control asked for again for it once */
	uint8_t len;
	uint8_t body[RADIANT_ACT_BODY_MAX];
	uint8_t last_state; /* reported so far, RADIANT_ACT_STATE_NONE none */
	uint32_t tag;
	uint32_t counter;
	int64_t t_sent;     /* the last send, or the last state heard */
	int64_t t_enq;      /* act_link_command(): its age runs from here */
	int64_t t_held;     /* held by the controller since, 0 not held */
};

struct act_link_counts {
	uint32_t commands;      /* bodies handed to the controller */
	uint32_t results;       /* tagged results heard */
	uint32_t refused;       /* terminal results other than completed */
	uint32_t no_answer;     /* commands given up unanswered */
	uint32_t not_sent;      /* commands given up never sent */
	uint32_t rejoins;       /* control asked for again on a stale refusal */
	uint32_t held;          /* commands the controller held */
	uint32_t restarts;      /* commands failed by a new session */
	uint32_t session_asks;  /* page 70 asks for page 48 */
	uint32_t frames;        /* sent and acknowledged */
	uint32_t failed;        /* sent and not acknowledged */
	uint32_t dropped;       /* queue full */
	uint32_t resends;       /* the controller's io.send: resends and re-asks */
	uint32_t unqueued;      /* queued bursts dropped: too old, or retired */
	uint32_t asks;          /* lost tagged answers asked for again */
	uint32_t old_removed;   /* old slots removed after pairing again */
	uint32_t old_left;      /* old slots left: refused, or no answer */
};

/* The join's steps. */
#define ACT_STEP_RC   0u
#define ACT_STEP_ROLE 1u
#define ACT_STEP_DONE 2u
/* On the old slot, under its key (`ctl` is the old slot's meanwhile): */
#define ACT_STEP_OLD_RC     3u
#define ACT_STEP_OLD_REMOVE 4u

struct act_link {
	enum act_link_state state;
	struct act_pairing p;
	/* pairing again: the pairing before it, `valid` while a failure goes
	 * back to it or its slot is still to be removed */
	struct act_pairing old;
	/* the main record's session, and `p` changed in more than that */
	uint8_t stored_have;
	bool unsaved;
	uint32_t stored_session;
	int64_t old_t;           /* its removal began */
	bool old_tried;          /* removal tried ahead of the pairing (room 0) */
	bool pair_failed;        /* the last act_link_pair() failed (the state is
				  * ACT_READY again when it went back) */
	uint8_t pair_reason;     /* RADIANT_ACT_R_CONTROLLERS_FULL, or none */
	struct radiant_act_ctl ctl;
	bool ctl_ready;
#if defined(CONFIG_RADIANT_SEC_X25519)
	struct radiant_act_pairer pairer;
	bool pairer_on;
	bool pairer_reply_out;
#endif
	struct act_link_io io;

	uint8_t step;
	bool step_out;
	uint32_t step_counter;
	int64_t step_t;
	bool first_rc_answered;

	/* the transmit queue; [head] is outstanding when `busy` */
	struct act_item q[ACT_LINK_QUEUE];
	uint8_t q_head;
	uint8_t q_n;
	bool busy;
	bool head_retired;       /* the busy head's command ended: not resent */
	bool head_first;         /* the busy head set its command's ever_sent */
	bool heard;              /* a message came since the last hand-over */
	int64_t t_handed;        /* the last hand-over to the radio */
	int64_t retry_at;        /* no command goes before this, 0 none */
	int64_t asked_session_t;

	struct act_cmd cmds[ACT_LINK_CMDS];
	/* The controller's io is another owner's (act_link_ctl_shared()): its
	 * stale-session resends go out there, under new counters. */
	bool ctl_shared;
	uint8_t last_state;      /* the newest result heard */
	uint8_t last_reason;
	int64_t now;             /* the time of the call in progress */
	struct act_link_counts n;
};

/* The observer period of a component's device type (section 13.1),
 * `fallback` for another. */
uint16_t act_link_period_for(uint8_t device_type, uint16_t fallback);

/* `restored`: the stored pairing, or NULL; `old`: the stored pairing whose
 * slot was still to be removed, or NULL. */
void act_link_init(struct act_link *l, const struct act_link_io *io,
		   const struct act_pairing *restored, const struct act_pairing *old);

#if defined(CONFIG_RADIANT_SEC_X25519)
/* Open a pairing on this side: the configuration window of a component of
 * `kind` (0 any), heard on `device_type`/`period`; `scalar` a fresh X25519
 * private key; `role` the role to take once joined
 * (RADIANT_ACT_ROLE_HEAD_UNIT or _COORDINATOR). Ends what was outstanding
 * with no answer; a pairing in use is set aside (above), and in use again
 * should this one fail, here included. */
int act_link_pair(struct act_link *l, int64_t now, uint8_t kind,
		  const uint8_t scalar[32], uint8_t device_type, uint16_t period,
		  uint8_t role);
/* The channel tracks master `devnum`: true when it is the one to pair with.
 * act_link_hear() names it itself on the page 60 frame 0 that offers the
 * window wanted (the pairer then matches it on that frame); this names it
 * before any frame, and the pairer gives it 2.5 s to show one. */
bool act_link_candidate(struct act_link *l, int64_t now, uint16_t devnum);
#endif

/* A message of the master tracked (8 bytes, or 16 for a tagged page). */
void act_link_hear(struct act_link *l, int64_t now, uint16_t devnum,
		   const uint8_t *data, size_t len);
/* The outstanding frame or burst ended: acknowledged (`ok`) or not. */
void act_link_sent(struct act_link *l, int64_t now, bool ok);
/* It ended not acknowledged, and none of it went on the air: as
 * act_link_sent(l, now, false), and a command that was never on the air ends
 * ACT_LINK_NOT_SENT. */
void act_link_unsent(struct act_link *l, int64_t now);
/* A command for the component. 0; -ENOTCONN not paired; -EBUSY
 * ACT_LINK_CMDS already outstanding; -EINVAL a body of 0 or more than 8
 * bytes. Without a session (or while asking for control again) it waits,
 * and its age runs from now. */
int act_link_command(struct act_link *l, int64_t now, const uint8_t *body,
		     size_t len, uint32_t tag);
/* Run what is due: the pairer, the join, waiting commands, timeouts. */
void act_link_tick(struct act_link *l, int64_t now);
/* True while something is in flight (a window, the join, a command). */
bool act_link_busy(const struct act_link *l);
/* A 24-byte page 32 burst made elsewhere on this link's controller (the
 * fan sink's), queued. Like the link's own commands it is built again with
 * its age so far just before the radio takes it, and dropped instead once
 * its command has a final result or is past the age a burst can say (or
 * the controller no longer knows its counter). 0, or -ENOMEM. */
int act_link_send_raw(struct act_link *l, const uint8_t burst[24]);
/* The controller's io is (true) or is no longer (false) another owner's. */
void act_link_ctl_shared(struct act_link *l, bool shared);
/* Forget the pairing; what was outstanding ends with no answer. */
void act_link_forget(struct act_link *l);

#ifdef __cplusplus
}
#endif

#endif /* ACT_LINK_H_ */
