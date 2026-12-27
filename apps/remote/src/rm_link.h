/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_link.h - the kernel-free half of apps/remote: one remote (a lever, a
 * button pod) as the RadiANT controller of one Equipment Component.
 *
 * Provenance: this project's own specification, docs/radiant-actuator.md
 * sections 14.4 (page 35, `ri`), 16 (the Input class, the control
 * description), 22 (page 70) and 28.1 (pairing on RadiANT); the controller
 * side is radiant_act_controller.h. Ported in spirit from the Phase 0B
 * spike remote (archive/spikes/act_latency/src/remote.c): its `ri` link
 * (open on a press, the frame queued before sync, close after) is kept; its
 * spike opcodes, fixed key and bench counters are not.
 *
 * What it does:
 *   - Pairing (CONFIG_RADIANT_SEC_X25519): a window found by search
 *     (radiant_act_pairer), then the join: Request Control naming the
 *     description revision; *rejected: not configured* sends the control
 *     description (records 0, 1.., 7) and asks again. The first tagged
 *     answer confirms the slot (28.1.6). A step that was delivered and gets no
 *     answer in 400 ms (or two messages) goes again as the same command, which
 *     the component answers from its kept result and does not run again
 *     (14.1 check 6); after its 2.52 s, as a new one.
 *   - Inputs: a press, a hold and a release of a control are page 35
 *     frames (radiant_act_ctl_ri), one per reply slot, *held* at the
 *     keep-alive interval while the control is down. Each input's age is
 *     checked before every hand-over to the radio: past RM_INPUT_MAX_AGE_MS
 *     it is dropped, never sent late; inside it, the frame carries its age
 *     so far (the same counter, the age code and tag again). A frame not
 *     acknowledged goes again that way until its maximum age. A press
 *     dropped before it ever went takes its keep-alives and release with
 *     it; one that went keeps its release.
 *   - Two levers of one component: both may answer one beacon, and then neither
 *     frame is heard, or one of them (capture), whose acknowledgement both take
 *     for their own. So a page 35 frame that was not acknowledged goes again only
 *     after a number of beacons that depends on the lever's slot, which puts the two
 *     on different beacons; slot 0 does not wait. The rule is above retry_slow[] in
 *     rm_link.c. A command of a paired lever waits the same way: after a restart of the
 *     component both levers ask for control again. And every press is followed to its own
 *     answer, by its counter: one the radio delivered and nobody answered in time
 *     is *unconfirmed*, and so is one whose *released* alone was answered, *already*,
 *     four presses or more after the last one known to be accepted (own_answer()). It
 *     is not sent again (owner, 2026-12-25), only counted and shown
 *     (rm_link_take_failed()). So is a press the component answered and did not
 *     run (*busy*, *protection*, *rejected*, ...), as *refused*; not one with no gear
 *     left that way.
 *   - The session: page 48 sets it (radiant_act_ctl_hear). Without one, the
 *     remote asks for page 48 with page 70 before it sends an input. An
 *     input the radio delivered that no verified answer follows in time
 *     (400 ms, or two messages) asks for it too: a page 35 frame made for
 *     an old session is dropped in silence (14.4). That input itself is
 *     not sent again. A new
 *     session drops the old session's unsent page 35 frames. A *pressed*
 *     the radio never took is made again under the new id (it cannot have
 *     run), with its *released*; one the radio took is not sent again, nor
 *     is its *released*: it may have run before the restart (owner ruling
 *     23, 2026-12-19: a lost tap over a double shift; the rider presses
 *     again). A control still held stays held, its keep-alives going under
 *     the new id. A release clears its hold even while the link is not
 *     ready.
 *   - Persistence through io.persist: the pairing, the counter block end
 *     (advance before use), the last session id and the root.
 *
 * One transmit slot: one frame or burst outstanding; what comes next waits
 * in a short queue. The caller sends what io.send_frame / io.send_burst
 * hand it in the next reply slot, and reports the outcome with
 * rm_link_sent().
 */
#ifndef RM_LINK_H_
#define RM_LINK_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_profile_actuator.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RM_CONTROLS_MAX   16u
#define RM_QUEUE          6u
#define RM_AWAIT          8u      /* presses delivered whose answers are still out.
				   * Each stays 0.4 s after its release: 10 taps a
				   * second with no answer at all need 5. With more
				   * the oldest is shown as unconfirmed early */
#define RM_KNOWN_FAR      64u     /* press ids: any 4 to 127 would do */
#define RM_INPUT_MAX_AGE_MS 1000  /* 1 s, or 4 standby beacons where that is longer: it is not
				   * at 4 Hz or faster, as every component of ours is. For a
				   * slower one this must follow its declaration 17 */
#define RM_RETRY_MS       300     /* a command with no answer goes again */
#define RM_JOIN_STEPS     10u
#define RM_LEAVE_MS       3000    /* rm_link_leave(): then without an answer */
#define RM_BLANK_TRIES    10u     /* a forgotten record that could not be blanked: so */
#define RM_BLANK_RETRY_MS 1000    /* many times more, and this far apart */
#define RM_JOIN_MS        30000   /* a new pairing's join: then it failed */
/* Request Control again after a new session, and the description if the component wants
 * it: then the component is away, and the lever leaves it until the next press. It keeps
 * the radio on meanwhile. As long as RM_BLE_JOIN_MS. */
#define RM_REJOIN_MS      10000

/* A control: its id (0-15) and the function its maker gives it (16.1). */
struct rm_control {
	uint8_t id;
	uint8_t function;
};

#define RM_PAIRING_VERSION 1u

/* What survives a power cycle. Records stored before 2026-12-23 end at `seq`; read
 * them with zeros after that (RM_PAIRING_BASE_LEN). */
struct rm_pairing {
	uint8_t version;
	uint8_t valid;
	uint8_t device_type;
	uint8_t slot;
	uint16_t devnum;
	uint16_t period;          /* the channel period to open at */
	uint8_t k_slot[16];
	uint32_t counter_end;     /* the counter block's end (controller.h) */
	uint8_t have_session;
	uint32_t session_id;      /* the last page 48 heard */
	uint8_t has_root;
	uint8_t w;
	uint32_t generation;
	uint8_t k_bcast[16];
	/* Of rm_multi.h, set as the pairing is made: */
	uint32_t seq;             /* counts pairings: the lowest is the oldest */
	uint8_t place;            /* 1 + its place; 0: the record's own number */
};

#define RM_PAIRING_BASE_LEN offsetof(struct rm_pairing, seq)

struct rm_io {
	void *user;
	/* An 8-byte frame (page 35, 61 or 70) as acknowledged data in the next
	 * reply slot. 0, or the queue keeps it and offers it again. */
	int (*send_frame)(void *user, const uint8_t frame[8]);
	/* A 24-byte page 32 command as a 3-packet burst. */
	int (*send_burst)(void *user, const uint8_t burst[24]);
	/* Store the pairing record (called with every change): all of it or none, also
	 * across a power loss. 0, or a negative errno. May be NULL. */
	int (*persist)(void *user, const struct rm_pairing *p);
	/* A new pairing is complete and about to be stored for the first time: set its
	 * `seq` and `place`. It counts only if it could be stored, else it fails. May be
	 * NULL. */
	void (*claim)(void *user, struct rm_pairing *p);
};

enum rm_state {
	RM_UNPAIRED = 0,
	RM_PAIRING,     /* a window: search, keys, result */
	RM_JOINING,     /* Request Control and the description */
	RM_READY,
	RM_FAILED,      /* the last pairing failed; rm_link_pair() again */
	RM_LEAVING,     /* forgotten; the component is asked to free the slot */
};

/* How the last rm_link_leave() ended. */
enum rm_left {
	RM_LEFT_NOTHING = 0,    /* there was no pairing */
	RM_LEFT_FREED,          /* the component removed the slot */
	RM_LEFT_UNHEARD,        /* no answer in RM_LEAVE_MS: it may still have the slot */
	RM_LEFT_REFUSED,        /* it said no (last_state, last_reason) */
};

enum rm_item_kind {
	RM_ITEM_FRAME = 0,  /* page 70 */
	RM_ITEM_PAIR,       /* a pairer reply (page 61): acked() reports it */
	RM_ITEM_RI,         /* an input frame, resent until its age runs out */
	RM_ITEM_COMMAND,    /* a page 32 burst, retransmitted with its age */
};

struct rm_item {
	uint8_t kind;
	uint8_t len;        /* 8 or 24 */
	uint8_t control;    /* RM_ITEM_RI: the control index and the action */
	uint8_t action;
	uint8_t press;      /* RM_ITEM_RI: the full press id */
	bool tried;         /* handed to the radio at least once */
	bool waiting;       /* not acknowledged, and lets beacons pass */
	uint8_t passed;     /* ... so many so far */
	uint8_t tries;      /* not acknowledged so often */
	bool settled;       /* RM_ITEM_RI: answered, or its press is counted already */
	uint8_t data[24];
	uint32_t counter;
	uint32_t age_ms;    /* RM_ITEM_RI: its age when queued */
	uint32_t session;   /* RM_ITEM_RI: the session it is sealed under */
	int64_t t0;
};

/* A press the radio delivered. The answer to its *released* does as well: a gear
 * changer that missed the press takes a *released* for it as the tap (shifting 3.4
 * rule 5). */
struct rm_await {
	uint32_t counter;
	uint32_t t;         /* the last of the two was delivered: the low bits of `now` */
	uint16_t released;  /* that *released* has the counter `counter` + this, or 0 */
	uint8_t control;
	uint8_t press;
};

/* Every press ends as one of `confirmed`, `unconfirmed`, `given_up` and `not_run`. */
struct rm_counts {
	uint32_t presses;
	uint32_t confirmed;     /* answered under its own counter */
	uint32_t unconfirmed;   /* delivered, and not answered in time */
	uint32_t given_up;      /* never delivered: too old, dropped, or no link */
	uint32_t not_run;       /* answered: it did not run, and will not */
	uint32_t frames;        /* sent and acknowledged */
	uint32_t failed;        /* not acknowledged, or given back by the radio unsent */
	uint32_t expired;       /* inputs given up past their age */
	uint32_t commands;      /* each new one */
	uint32_t repeats;       /* of a step of the join, under its own counter */
	uint32_t results;       /* tagged results heard */
	uint32_t refused;       /* results other than completed */
	uint32_t session_asks;  /* page 70 asks for page 48 */
	uint32_t unheard;       /* inputs delivered and not answered in time:
				 * each such time asked for page 48 */
	uint32_t dropped;       /* queue full */
};

struct rm_link {
	enum rm_state state;
	struct rm_pairing p;
	uint8_t stored_have;     /* have_session and session_id, as last stored */
	uint32_t stored_session;
	struct radiant_act_ctl ctl;
	bool ctl_ready;
#if defined(CONFIG_RADIANT_SEC_X25519)
	struct radiant_act_pairer pairer;
	bool pairer_on;
	bool pairer_reply_out;
	uint16_t dropped;        /* rm_link_take_dropped() */
#endif
	struct rm_io io;
	const struct rm_control *controls;
	uint8_t ncontrols;
	uint8_t revision;        /* our description's revision */
	uint16_t manufacturer;
	uint16_t model;
	uint32_t identity;       /* record 7 */
	uint8_t side;            /* record 0 byte 3 bits 0-1: 0 none, 1 left,
				  * 2 right (a one-button gear lever) */
	uint32_t keepalive_ms;
	uint32_t hold_max_ms;    /* a control held longer is stuck (rm_link_tick()) */

	/* the join: steps of 0xFF Request Control, or a record number */
	uint8_t plan[RM_JOIN_STEPS];
	uint8_t plan_n;
	uint8_t plan_i;
	bool step_out;
	uint32_t step_counter;
	int64_t step_t;
	int64_t leave_t;         /* RM_LEAVING: since */
	int64_t join_t;          /* RM_JOINING of a new pairing: since */
	enum rm_left left;
	uint8_t blank_tries;     /* the stored record is to be blank and is not */
	int64_t blank_t;
	bool first_rc_answered;
	bool described;
	/* READY, and Request Control again in the background after the
	 * component's new session: inputs go on meanwhile (owner ruling
	 * 2026-12-19: the first press made after a component restart goes
	 * with no added latency; the core opens the slot's control session on
	 * a verified input) */
	bool rejoin;
	int64_t rejoin_t;        /* since; the description that it may take too */
	bool rejoin_rests;       /* it took RM_REJOIN_MS: the next press begins it again */

	/* the transmit queue; [head] is outstanding when `busy` */
	struct rm_item q[RM_QUEUE];
	uint8_t q_head;
	uint8_t q_n;
	bool busy;
	bool no_slot;            /* no beacon since the hand-over: it cannot have gone */
	int64_t asked_session_t;
	/* an input went at `unheard_t`, acknowledged by the radio, and neither a
	 * verified answer nor page 48 has come since */
	bool unheard;
	uint8_t unheard_asks;
	int64_t unheard_t;
	struct rm_await await[RM_AWAIT];
	uint8_t await_n;
	bool slow;               /* the last two messages were RETRY_SLOW_MS apart or more */
	bool press_failed;       /* rm_link_take_failed() */
	int64_t hear_t;          /* `now` of the hear the controller's resends
				  * come from (their queue age starts there) */

	/* inputs */
	uint8_t press_id[RM_CONTROLS_MAX];
	/* the newest press the component is known to have accepted, at most
	 * RM_KNOWN_FAR behind press_id: so far back, it says nothing (own_answer()) */
	uint8_t known[RM_CONTROLS_MAX];
	bool confirmed[RM_CONTROLS_MAX];     /* the newest press is */
	uint32_t release_n[RM_CONTROLS_MAX]; /* the counter of its *released*, or 0 */
	bool down[RM_CONTROLS_MAX];
	int64_t press_t0[RM_CONTROLS_MAX];
	int64_t held_t[RM_CONTROLS_MAX];
	/* the id a *pressed* went under: its *released* goes only under the
	 * same id (owner ruling 23, 2026-12-19) */
	uint32_t press_sid[RM_CONTROLS_MAX];

	uint8_t last_state;      /* the newest result heard */
	uint8_t last_reason;
	struct rm_counts n;
};

/* The channel period for a component's device type (section 13.1): the
 * observer period, 8190 for the standby-grid kinds. `fallback` otherwise. */
uint16_t rm_period_for(uint8_t device_type, uint16_t fallback);

/* The period to open the pairing's channel with. Every open is for a press,
 * a join or a pairing, so on the standby grid (one message = one step of
 * 8190 counts) it is the component's awake rate, 273 counts: a reply slot
 * and a chance of the answer every 8.3 ms. `p->period` stays the message
 * period, which the waits are counted in. */
uint16_t rm_channel_period(const struct rm_pairing *p, uint16_t fallback);

/* `restored`: the stored pairing, or NULL. `controls`: this remote's
 * controls, in the order of its description. */
void rm_link_init(struct rm_link *l, const struct rm_io *io,
		  const struct rm_control *controls, uint8_t ncontrols,
		  uint8_t revision, uint32_t identity,
		  const struct rm_pairing *restored);

#if defined(CONFIG_RADIANT_SEC_X25519)
/* Open a pairing on this side: `window` RADIANT_ACT_WINDOW_REMOTE or _APP,
 * `kind` 0 for any, `scalar` a fresh X25519 private key, `device_type` and
 * `period` the channel the caller searches on. Forgets the old pairing. */
int rm_link_pair(struct rm_link *l, int64_t now, uint8_t window, uint8_t kind,
		 const uint8_t scalar[32], uint8_t device_type, uint16_t period);
/* The search acquired a master: true when it is the one to pair with. */
bool rm_link_candidate(struct rm_link *l, int64_t now, uint16_t devnum);
/* The candidate the pairer has left since the last call (no window, or not
 * the one wanted: 28.1.2), or 0. The caller puts it on the radio's exclusion
 * list, closes the channel and opens it again: until then the channel stays
 * on that master and no other can be found. Ask after every tick. */
uint16_t rm_link_take_dropped(struct rm_link *l);
#endif

/* A message of the master tracked (8 bytes, or 16 for a tagged page). */
void rm_link_hear(struct rm_link *l, int64_t now, uint16_t devnum,
		  const uint8_t *data, size_t len);
/* The outstanding frame or burst ended: acknowledged (`ok`) or not. */
void rm_link_sent(struct rm_link *l, int64_t now, bool ok);
/* Control `index` (into `controls`): 1 pressed, 0 released. -ENOTCONN
 * unpaired or not ready (a release still clears the control's hold),
 * -EAGAIN no session yet (it still asks for the session). Sent at once
 * also while Request Control runs again after a new session at the
 * component. A press the radio took just before that restart is not sent
 * again, and its release sends nothing (owner ruling 23, 2026-12-19). */
int rm_link_input(struct rm_link *l, int64_t now, uint8_t index, bool pressed);
/* Run what is due: the pairer, the join, keep-alives, resends, the queue. */
void rm_link_tick(struct rm_link *l, int64_t now);

/* Once for each time presses ended unconfirmed, given up or refused: the rider is to see it.
 * Those that go with their pairing (rm_link_forget(), rm_link_leave()) are counted
 * and not told: the light has the end of the pairing to show. */
bool rm_link_take_failed(struct rm_link *l);

/* CONFIG_REMOTE_QUIET_LEVER: whether a lever acknowledges a message of its component.
 * `payload` is the first packet, `slots` the lever's own controller slots there, a bit
 * each; 0: not known, and then it acknowledges everything. Only a page 33 that names the
 * slot of another controller is not for it: the other tagged pages name none. Called
 * from the radio's interrupt. */
static inline bool rm_link_answers(uint16_t slots, const uint8_t payload[8])
{
	uint8_t slot = payload[1] >> 4;

	return slots == 0u || payload[0] != RADIANT_ACT_PAGE_STATUS || slot == 15u ||
	       (slots & (1u << slot)) != 0u;
}

/* True while the channel should stay open: a window, the join, a queued
 * frame, a control held, or an input whose answer is still out (at most
 * 3.5 s). */
bool rm_link_busy(const struct rm_link *l);
/* True when rm_link_tick() has nothing to do, however late it comes, until another call:
 * not busy, and no forgotten record that is still to be blanked. */
bool rm_link_idle(const struct rm_link *l);
/* Forget the pairing, here only. */
void rm_link_forget(struct rm_link *l);
/* Forget it, and ask the component to free the slot (actuator 28.1.6: every
 * role may remove its own). The stored record goes at once, so a power loss
 * leaves this side unpaired; the key stays in RAM for the Remove Controller,
 * at most RM_LEAVE_MS (the channel stays open: rm_link_busy()). Then the state
 * is RM_UNPAIRED and `left` says how it went. A pairing that has its slot's key and
 * did not get done is given up the same way: it may have a slot. Without either it
 * is rm_link_forget(). From the call `p.valid` is 0; `p.devnum` and the rest of `p`
 * stay for the channel until the state leaves RM_LEAVING. Then they are gone, and
 * the caller closes the channel. */
void rm_link_leave(struct rm_link *l, int64_t now);

#ifdef __cplusplus
}
#endif

#endif /* RM_LINK_H_ */
