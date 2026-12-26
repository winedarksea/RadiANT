/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_fwd.h - the kernel-free half of a primary's forwarding link over
 * RadiANT (docs/radiant-shifting.md 3.6, 5.1; radiant-actuator.md 12.10,
 * 13.1): the gear changer kind's struct radiant_act_shifting_link carried
 * on the air, both ends.
 *
 * Provenance: this project's own specification and the Phase 0B forwarding
 * bench (docs/evidence/bench/2026-12-16-act-forward.md: "the primary
 * beacons at 120 Hz and sends the shift as acknowledged data on its own
 * channel, which the member follows"). No ANT+ document was read for it.
 *
 * The primary holds a *bike coordinator* slot on its member (12.10): a
 * radiant_act_ctl of the member's channel ID and that slot's key. A command
 * the kind forwards becomes a page 32 burst (radiant_act_ctl_command) that
 * the primary sends as a 3-packet burst on its OWN master channel, in place
 * of one slot's broadcast. The member already follows that channel for
 * trim (3.7, its slave channel at 8190 counts and at 273 once it sees a
 * shift), so a second channel on the primary is never opened: the bench
 * found one searching for the member did not sync beside a 120 Hz master.
 *
 * The member runs the burst through its core like any controller's, and
 * sends what the primary needs UPSTREAM, in its reply slot on the
 * primary's channel: the tagged page 33 of each change of a procedure of
 * the primary's slot (16 bytes, a 2-packet burst), its page 48 (the session
 * id, 8 bytes, acknowledged data) when the primary has not had the current
 * one, and its page 1 and page 2 when they change and again every
 * EQ_FWD_REFRESH_MS while they do not (the 0x22 leader's front side,
 * shifting section 9: a steady front gear is not let go stale; review 11).
 * OWNER-PENDING: the specification says the member answers and that a
 * member follows the primary's channel, not on which channel the answer
 * goes. This takes the primary's channel (the member's reply slot), so
 * the primary needs no second channel. The tagged pages for that slot go
 * there only: on the member's own channel nobody listens for them, and each
 * is a burst of three slots.
 *
 * The primary sends a forwarded command again, with its age so far, until
 * the member has answered it (any state) or its maximum age has passed (its
 * own Request Control and Set Role are bounded, EQ_FWD_OWN_SLOTS). A burst
 * the member did not acknowledge goes again at once. One it did acknowledge
 * is with the member, and its answer needs a slot the primary leaves to its
 * broadcast: the primary then waits EQ_FWD_ANSWER_MS before it repeats.
 * Until 2026-12-22 it repeated at every slot, which left the member no slot
 * to answer in. The kind's own rule (ask again once after 1 s, give up after
 * 2 s, 3.6) sits on top through retransmit().
 *
 * Everything here runs under the caller's lock and touches no radio.
 */
#ifndef EQ_FWD_H_
#define EQ_FWD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_act_shifting.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EQ_FWD_OUT        4u     /* forwarded commands in flight */
#define EQ_FWD_TRACK      4u     /* member: procedures of the primary's slot */
#define EQ_FWD_UP         6u     /* member: upstream messages waiting */
#define EQ_FWD_UP_TRIES   4u     /* an upstream message unacknowledged */
/* The primary: how long a burst the member acknowledged waits for its answer
 * before it goes again: a dozen slots, so an answer has its four tries. */
#define EQ_FWD_ANSWER_MS  100
/* A burst nobody acknowledges takes three slots of the 273-count grid (its
 * first packet and five retries), so bursts back to back begin at every third
 * slot, and a member at 8190 counts (one slot in 30) could miss them all. The
 * first EQ_FWD_KEPT_BURSTS leave the slot the standby beacon kept as a first
 * packet's: a member that slept through the wake listens there. After that,
 * and when that slot is not known, EQ_FWD_GAP_SLOTS of broadcasts follow each
 * burst from the EQ_FWD_GAP_AFTERth on: a member that searches must find the
 * primary by a broadcast, since a repeated first packet is not on the grid
 * and its acknowledgement is not heard (docs/radiant-shifting.md 5.1.1).
 * 3 + 4 slots have no factor in common with 30, so the first packets still
 * move over the whole step. */
#define EQ_FWD_KEPT_BURSTS 20u
#define EQ_FWD_GAP_AFTER   3u
#define EQ_FWD_GAP_SLOTS   4u
/* A burst the radio gave up sooner than this was never sent: its first packet
 * and five retries take 19 ms. It counts as no failure, and goes again a slot
 * later (beside the 0x22 beacon the radio refused 14 in a row in 25 ms, and
 * the 20 of EQ_FWD_KEPT_BURSTS were used up before the member listened). */
#define EQ_FWD_SENT_MS     10
#define EQ_FWD_SLOT_MS     8
/* A forwarded command is refused by the member this long before its limit: the
 * time between building a burst and the member's last packet of it, which its
 * age does not hold. A burst takes up to 27 ms with its repeats. Before it the
 * radio stack can hold it, beside Bluetooth, for as long as it sends nothing: 133
 * ms is the longest seen (in simulation; 95 ms before a burst). The stack sets no
 * bound, and a loaded burst cannot be taken back. */
#define EQ_FWD_FLIGHT_MS   160
/* A press is forwarded for this long at most, whatever maximum age its
 * controller gave it: a shift later than that surprises the rider. */
#define EQ_FWD_LIFE_MAX_MS 1000
#define EQ_FWD_STATE_MS   250    /* member: page 1 / 2 sent again at most */
/* Member: page 1 and 2 sent again, unchanged, after this: well inside a
 * reader's staleness limit (the 0x22 leader's 3 s), so two lost refreshes
 * still leave the front gear known (review 11). */
#define EQ_FWD_REFRESH_MS 1000
/* Member: page 48 again while no command of the primary has come since it went
 * up. The radio's acknowledgement does not say that the primary kept it: one
 * that was grouping dropped it, had no session, and asked nothing for as
 * long as the link held (bench 2026-12-23). The wait doubles each time. */
#define EQ_FWD_TELL_MS     2000
#define EQ_FWD_TELL_MAX_MS 32000
#define EQ_FWD_RC_MS      1000   /* Request Control's maximum age */
#define EQ_FWD_RC_RETRY_MS 1500  /* a Request Control unanswered: again */
/* The link's own commands (Request Control, Set Role) go out in at most this
 * many slots a try: two steps of 30, so a member that listens at 8190 counts
 * has two chances whichever slot it hears. Then the channel is the page
 * rotation's again, and the next try comes EQ_FWD_RC_RETRY_MS after this one
 * began, twice that after the second, and so on up to EQ_FWD_RC_HEARD_MAX_MS
 * for a member that is heard and does not answer, EQ_FWD_RC_MAX_MS for one
 * that is silent. An answer, a new session or the member's page 48 (it goes
 * up when the member finds this channel) starts from the first wait again,
 * and a member heard after EQ_FWD_SILENT_MS of silence is asked at once: it
 * sends its pages every EQ_FWD_REFRESH_MS while it follows this channel, so
 * a member that wakes is picked up without the primary looking for it. */
#define EQ_FWD_OWN_SLOTS       60u
#define EQ_FWD_RC_HEARD_MAX_MS 6000
#define EQ_FWD_RC_MAX_MS       30000
#define EQ_FWD_SILENT_MS       3000
/* An unconfirmed grouping: Request Control and Set Role tried this often,
 * each while the member is heard, before it is given up (group again). */
#define EQ_FWD_VERIFY_TRIES 8u
/* An unconfirmed grouping is also given up (owner ruling 41, 2026-12-19)
 * when the front shows no work for EQ_FWD_VERIFY_QUIET_MS of the rear's
 * running time, or after EQ_FWD_VERIFY_CAP_MS of it in all: a front that
 * did not run Set Role holds no coordinator slot and says nothing upstream,
 * so nothing else would end the wait. Running time is the time between two
 * of the rear's slots (eq_fwd_primary_take()), each gap counted up to
 * EQ_FWD_VERIFY_GAP_MS: a rear that stops does not count the stop, and a
 * record restored at boot starts again at its first slot. The front shows
 * work, and the EQ_FWD_VERIFY_QUIET_MS start again, when it answers Request
 * Control or Set Role *busy* (reason 24, tried again without counting a
 * try: owner ruling 19, "retry, then busy") or relays a page 1 that is
 * moving or has a request present (a trim, a reference run, a shift), or a
 * page 2 whose trim changed (its alignment trim). The cap still ends it. */
#define EQ_FWD_VERIFY_QUIET_MS 60000
#define EQ_FWD_VERIFY_CAP_MS   300000
#define EQ_FWD_VERIFY_GAP_MS   1000

/* eq_fwd_primary_verified() */
enum {
	EQ_FWD_VERIFY_NONE = 0, /* a confirmed grouping: nothing to verify */
	EQ_FWD_VERIFY_PENDING,  /* waiting for the member */
	EQ_FWD_VERIFY_OK,       /* the slot is the member's coordinator slot */
	EQ_FWD_VERIFY_FAILED,   /* it is not: the pairing must be repeated */
};

struct eq_fwd_counts {
	uint32_t sent;          /* bursts handed to the radio */
	uint32_t commands;      /* commands forwarded */
	uint32_t refused;       /* send() refused: no session, no room */
	uint32_t heard;         /* upstream messages heard */
	uint32_t results;       /* verified results */
	uint32_t received;      /* member: commands its core ran or answered */
	uint32_t relayed;       /* member: upstream messages sent */
	uint32_t up_failed;     /* member: upstream given up */
	uint32_t up_dropped;    /* member: upstream queue full */
	uint32_t foreign;       /* member: commands of a slot not followed */
};

/* ── The primary ────────────────────────────────────────────────────────── */

struct eq_fwd_item {
	bool used;
	uint32_t counter;
	int64_t t0;
	int64_t max_age_ms;
	bool due;               /* send at the next slot */
	bool terminal_only;     /* asked again: kept until a terminal answer */
	bool own;               /* the link's: at most `left` slots more */
	uint8_t left;
	uint8_t failed;         /* bursts in a row nobody acknowledged */
	uint8_t gap;            /* slots still left to broadcasts */
	int64_t hold;           /* acknowledged: not again before this */
	uint8_t burst[24];
	/* the copy of it that goes out in parts */
	uint8_t copy_no;
	int64_t copy_t;         /* when it was made */
};

/* The 24 bytes of a command as EQ_FWD_PARTS broadcasts (EQUIPMENT_SHIFTING_RELAY):
 *   byte 0    page 62
 *   byte 1    bits 0-2 the part (0-4), bit 3 0, bits 4-7 the copy
 *   bytes 2-7 parts 0-3: bytes 6 x part to 6 x part + 5 of the command;
 *             part 4: the exclusive or of parts 0-3
 * Any four parts give the command. They repeat until it is answered, and parts
 * of one copy may come from any passes. Beside Bluetooth both radios can be
 * down to one slot in four, so a member may hear every second, third or fourth
 * slot: with five parts in turn, and seven slots from pass to pass later, no such
 * step meets the same parts again and again, as it did with four.
 * A new copy (the next number) is made at a pass of the command: the first, the
 * first after the command was built again (a new session), and one that begins
 * EQ_FWD_COPY_MS or more after that command's last copy. The age in it is the
 * one it has EQ_FWD_COPY_MS later, so the command is never older than it says,
 * but for EQ_FWD_FLIGHT_MS on the way. No part goes out later than
 * EQ_FWD_FLIGHT_MS before the end of the press's life. */
#define EQ_FWD_PAGE        62u
#define EQ_FWD_DATA_PARTS  4u
#define EQ_FWD_PARTS       5u
#define EQ_FWD_COPY_MS     250
/* A pass at one slot in four takes 5 x 34 ms, so the last one of a copy can end
 * this long after its first part. */
#define EQ_FWD_COPY_HELD_MS (EQ_FWD_COPY_MS + 200)
/* Passes back to back until a member at 8190 counts (one slot in 30) has had a
 * part, which sends it to 273 counts; then EQ_FWD_PASS_GAP slots of the
 * channel's own pages follow each, but the slot the standby beacon keeps has a
 * part: such a member may hear no other. */
#define EQ_FWD_PASSES      6u
#define EQ_FWD_PASS_GAP    2u
/* A command built elsewhere (eq_fwd_primary_lend()): at most this many passes,
 * and no longer than EQ_FWD_FLIGHT_MS, since its age stands still meanwhile. */
#define EQ_FWD_LENT_PASSES 4u

struct eq_fwd_primary {
	struct radiant_act_ctl ctl;
	bool ready;             /* a member is configured */
	struct eq_fwd_item out[EQ_FWD_OUT];
	int64_t now;            /* the clock, for the link's callbacks */
	uint8_t flight;         /* out[] index + 1 of the burst on the air */
	int64_t flight_t;       /* when it was taken */
	/* the copy going out in parts */
	uint8_t copy_at;        /* out[] index + 1, 0 none */
	uint8_t copy_no;        /* the last number given */
	uint8_t copy_part;      /* the next part */
	uint8_t copy_gap;       /* slots left to the channel's own pages */
	uint8_t lent[24];       /* eq_fwd_primary_lend(): its parts left, its number */
	uint8_t lent_left;
	uint8_t lent_no;
	int64_t lent_t;
	bool has_kept;
	int64_t kept_t;         /* the last slot sent on the standby beacon */
	bool has_p1;
	bool has_p2;
	uint8_t p1[8];          /* the member's page 1 and 2, as relayed */
	uint8_t p2[8];
	int64_t p1_t;           /* when each last came: one page never */
	int64_t p2_t;           /* refreshes the other's age (review 11) */
	int (*persist)(void *user, uint32_t end);
	void *persist_user;
	/* The clock the link's callbacks read when set (the app: the core's
	 * clock); NULL: the time the last eq_fwd_primary_*() call gave. */
	int64_t (*clock)(void);
	/* The slot's control session on the member (14.1: a command of a slot
	 * without one is *rejected: stale session*): Request Control once
	 * per member session, before anything is forwarded. */
	bool rc_out;
	bool rc_done;
	uint32_t rc_counter;
	uint32_t rc_first;      /* the first try in a row (own_result()) */
	uint32_t rc_session;
	int64_t rc_t;
	/* The member refused this slot, under its key, *not permitted*: it
	 * follows another primary's slot (owner ruling 105). Nothing is sent
	 * until its page 48 comes again. */
	bool taken;
	/* Page 48 carries no tag, and another front may still follow this
	 * channel: the one this primary was grouped with before. So the session
	 * known to work is kept beside a new id until a tagged answer comes
	 * under one of the two, Request Control asked for under each in turn.
	 * An id that lost to the old one is a stranger's. */
	bool trial;
	uint32_t trial_old;
	uint32_t trial_new;
	bool has_stranger;
	uint32_t stranger;
	bool stranger_seen;     /* one was found: for the caller to clear */
	int64_t cmd_t;          /* the last command forwarded */
	uint8_t misses;         /* the link's own commands in a row unanswered */
	int64_t heard_t;        /* the member's last upstream message */
	/* An unconfirmed grouping being verified (eq_fwd_primary_verify_role) */
	uint8_t verify;         /* EQ_FWD_VERIFY_* */
	bool vr_out;
	uint32_t vr_counter;
	uint32_t vr_first;
	int64_t vr_t;
	uint8_t vr_tries;
	uint32_t vr_heard;      /* n.heard at the last try */
	bool vr_wait;           /* answered busy: the next try after a wait */
	bool vr_room;           /* set after eq_fwd_primary_verify_role(): the
				 * slot of a failed grouping may still be going,
				 * so *controllers full* is asked again */
	bool vr_clock;          /* the give-up clock runs (vr_last is set) */
	bool vr_timed_out;      /* FAILED by EQ_FWD_VERIFY_QUIET_MS or _CAP_MS */
	bool vr_has_trim;
	int8_t vr_trim;         /* page 2's trim, as last relayed */
	int64_t vr_last;        /* the last slot counted */
	int64_t vr_quiet;       /* running time since the front last worked */
	int64_t vr_total;       /* running time since the wait began */
	struct eq_fwd_counts n;
};

/* The member `devnum` (device type 0x67) and the coordinator slot `slot`
 * it gave this primary under `k_slot`; `restored_end` and `persist` (NULL:
 * nothing stored) as radiant_act_ctl_init() and its io. A command the
 * member refused as *stale session* goes again through the out queue. */
void eq_fwd_primary_init(struct eq_fwd_primary *p, const uint8_t k_slot[16],
			 uint8_t slot, uint16_t devnum, uint32_t restored_end,
			 int (*persist)(void *user, uint32_t end),
			 void *persist_user);
/* The member's session as the caller knows it, from a grouping just made or from
 * the link before it was set up again: commands go out at once, and the
 * member's page 48 is not waited for. `controlled`: Request Control has
 * completed on this slot in that session, so an unconfirmed grouping goes on
 * with Set Role, which is all that a member without a coordinator slot, and
 * so silent upstream, needs. */
void eq_fwd_primary_session(struct eq_fwd_primary *p, uint32_t session_id,
			    bool controlled);
/* The kind's member link (radiant_act_shifting_attach_member, user = p). */
extern const struct radiant_act_shifting_link eq_fwd_link;
/* Move the clock (before the kind runs, so send() stamps the right time). */
void eq_fwd_primary_time(struct eq_fwd_primary *p, int64_t now);
/* A slot of the primary's channel: true and the 24-byte burst to send in
 * it instead of the broadcast. */
bool eq_fwd_primary_take(struct eq_fwd_primary *p, int64_t now,
			 uint8_t burst[24]);
/* The same with broadcasts: true and the page for this slot. */
bool eq_fwd_primary_part(struct eq_fwd_primary *p, int64_t now, uint8_t page[8]);
/* A 24-byte command to the member that this link did not build (the removal of an
 * old slot, under that slot's key): it goes out in parts too, in slots the link's
 * own commands do not need. One at a time; false while the last is going out. */
bool eq_fwd_primary_lend(struct eq_fwd_primary *p, int64_t now, const uint8_t cmd[24]);
bool eq_fwd_primary_lent(const struct eq_fwd_primary *p, int64_t now);
/* The end of the burst eq_fwd_primary_take() gave last: `ok` when the member
 * acknowledged every packet of it. */
void eq_fwd_primary_sent(struct eq_fwd_primary *p, int64_t now, bool ok);
/* After a take that gave nothing: the ms after which to take again, though no
 * slot went by, or -1. The slots before the standby beacon's are left to
 * broadcasts (EQ_FWD_KEPT_BURSTS), and the burst for that slot is taken when the
 * last of them has gone out. A slot that Bluetooth has the radio for sends
 * nothing and reports nothing. Without this the burst then missed the kept slot,
 * and with a connection interval that divides 250 ms it did so at every step
 * until the press had expired. */
#define EQ_FWD_KEPT_LEAD_MS 7
int32_t eq_fwd_primary_wait(const struct eq_fwd_primary *p, int64_t now);
/* A slot of the standby beacon went by (one slot in 30 of the awake grid): a
 * member that follows it listens at that place of the grid. */
void eq_fwd_primary_standby(struct eq_fwd_primary *p, int64_t now);
/* The primary's other master channel (the 0x22 leader, 8192 counts) sent at
 * `t`. On a radio shared with Bluetooth its slot must not lie beside the
 * standby beacon's: from 16 ms before it to 4 ms after it neither goes out
 * while the primary is awake, so a member that sleeps cannot be woken, and up
 * to 6 ms after it the member's answers are lost (simulation,
 * docs/radiant-shifting.md 5.1.1). -1: it is clear of it. Else the ms from
 * `t` after which the channel is to be opened again: its slots then lie
 * EQ_FWD_OTHER_AT_MS after the standby beacon's, and drift away from there
 * for 14 minutes. */
#define EQ_FWD_OTHER_BEFORE_MS 20
#define EQ_FWD_OTHER_AFTER_MS  10
#define EQ_FWD_OTHER_AT_MS     30
int32_t eq_fwd_primary_other(const struct eq_fwd_primary *p, int64_t t);
/* An upstream message from the member (8 or 16 bytes). */
void eq_fwd_primary_hear(struct eq_fwd_primary *p, int64_t now,
			 const uint8_t *data, size_t len);
/* The member's page 1 and page 2, each if it was heard within `max_age_ms`
 * (NULL otherwise; page 2 only with page 1): the 0x22 leader's other side.
 * Each page has its own age. */
void eq_fwd_primary_member_pages(const struct eq_fwd_primary *p, int64_t now,
				 int64_t max_age_ms, const uint8_t **p1,
				 const uint8_t **p2);
/* True when the member's slot has its control session for the session the
 * primary knows (and an unconfirmed grouping was confirmed): forwarding can
 * start. */
bool eq_fwd_primary_ready(const struct eq_fwd_primary *p);
/* The grouping was made by buttons but its Set Controller Role went
 * unanswered after the old slot may have gone (EQ_GPAIR_UNCONFIRMED): when
 * the member is back, Request Control and Set Role on the slot again
 * confirm it before anything is forwarded (review finding 04). The wait
 * for the member is given up after EQ_FWD_VERIFY_QUIET_MS without work
 * from it, counted from its first slot (owner ruling 41). */
void eq_fwd_primary_verify_role(struct eq_fwd_primary *p);
/* EQ_FWD_VERIFY_* */
uint8_t eq_fwd_primary_verified(const struct eq_fwd_primary *p);
/* EQ_FWD_VERIFY_FAILED because the front did not confirm in time (owner
 * ruling 41): the caller clears the record; the pairing must be repeated. */
bool eq_fwd_primary_verify_timed_out(const struct eq_fwd_primary *p);
/* A burst of the caller's own may go in the next slot: the link has none, and
 * the slot kept for a broadcast stays free. */
bool eq_fwd_primary_room(const struct eq_fwd_primary *p, int64_t now);
/* The member follows another primary's slot (`taken`). */
bool eq_fwd_primary_taken(const struct eq_fwd_primary *p);
/* True when the channel should run at its fast rate for the link (a
 * forwarded command not yet answered). */
bool eq_fwd_primary_busy(const struct eq_fwd_primary *p);

/* ── The member ─────────────────────────────────────────────────────────── */

struct eq_fwd_up {
	uint8_t len;            /* 8 or 16 */
	uint8_t tries;
	uint32_t counter;       /* 16: the command it answers */
	uint8_t data[16];
};

struct eq_fwd_track {
	bool used;
	uint8_t proc;           /* pool index */
	uint32_t serial;
	uint8_t state;          /* last relayed, 0xFF none */
	uint8_t reason;
	uint8_t progress;
};

struct eq_fwd_member {
	uint8_t slot;           /* the primary's coordinator slot, 0xFF none */
	/* Set by the caller before each call that matters: the channel follows
	 * a rear that is not known to be the primary (no lock on it).
	 * `strange`: this one is not. It may not make itself the primary
	 * (Set Controller Role is for the front's own channel, or for the
	 * primary's second try). `unlocked`: none is known yet, and only page
	 * 48 goes up, so that no old rear shows this front as its own. */
	bool strange;
	bool unlocked;
	/* `slot` is a guess among several (eq_gpair.h): the commands of any
	 * coordinator slot run, and the caller follows the first one's. */
	bool guess;
	uint8_t burst[24];
	uint8_t burst_n;        /* packets held */
	/* Commands in parts: two copies side by side. */
	struct eq_fwd_copy {
		uint8_t part[EQ_FWD_PARTS][6];
		uint8_t no;
		uint8_t have;   /* a bit for each part held */
		int64_t t;      /* the first of them */
	} copy[2];
	struct eq_fwd_track track[EQ_FWD_TRACK];
	/* What waits to go up, oldest first; at most one of each page and one
	 * answer to each command, beside the message with the radio. */
	struct eq_fwd_up up[EQ_FWD_UP];
	uint8_t up_n;
	bool up_out;            /* [up_at] is with the radio */
	uint8_t up_at;
	bool told;              /* the primary has had page 48 of `told_id` */
	uint32_t told_id;
	int64_t told_t;         /* when it was last queued */
	uint32_t told_rx;       /* n.received then */
	uint32_t tell_ms;       /* the wait before it goes again */
	uint8_t last_p1[8];     /* page 1 / 2 last relayed (bytes 2-6) */
	uint8_t last_p2[8];
	bool has_last;
	int64_t state_t;
	struct eq_fwd_counts n;
};

void eq_fwd_member_init(struct eq_fwd_member *m, uint8_t slot);
/* Is the burst of the primary's channel that begins with `first` this member's
 * to acknowledge: a command (page 32) to the slot the primary holds here? The
 * rest, its tagged answers, is a lever's or an app's, which follow the same
 * channel (CONFIG_EQUIPMENT_SHIFTING_ANSWER_OWN). Any context. */
bool eq_fwd_member_wants(const struct eq_fwd_member *m, const uint8_t first[8]);
/* The channel to the primary was (re)acquired: page 48 goes up again. */
void eq_fwd_member_synced(struct eq_fwd_member *m);
/* One packet of a burst from the primary (`seq` 0 the first). A complete
 * 3-packet page 32 burst goes to the core; returns the procedure it ran or
 * answered, or NULL.
 *
 * Only the coordinator slot followed commands this member (owner ruling 105).
 * The table may hold others: a rear it was grouped with before. Their commands
 * are verified and refused, *not permitted*, Request Control too, so that
 * rear learns it and stops. Such a slot can still remove itself. */
struct radiant_act_proc *eq_fwd_member_burst(struct eq_fwd_member *m,
					     struct radiant_act_core *c,
					     int64_t now, uint8_t seq,
					     bool last, const uint8_t data[8]);
/* A part of a command (page EQ_FWD_PAGE), the same way. */
struct radiant_act_proc *eq_fwd_member_part(struct eq_fwd_member *m,
					    struct radiant_act_core *c,
					    int64_t now, const uint8_t page[8]);
/* After the core ran (a tick, a receive): queue what changed. */
void eq_fwd_member_poll(struct eq_fwd_member *m, struct radiant_act_core *c,
			int64_t now);
/* The reply slot of a message from the primary: true and the upstream
 * message to send in it (`*len` 8: acknowledged data; 16: a 2-packet
 * burst): page 48, then the answers, then the state pages. The caller reports the outcome with eq_fwd_member_sent(). */
bool eq_fwd_member_take(struct eq_fwd_member *m, uint8_t out[16],
			uint8_t *len);
void eq_fwd_member_sent(struct eq_fwd_member *m, bool ok);

/* ── The member's listening period (5.1) ────────────────────────────────── */

/* The listening channel at 273 counts hears every slot of an awake primary;
 * at 8190 it hears one in 30, enough for a primary in standby. The member
 * cannot tell which it found, so it tries: a primary found at 8190 is
 * followed at 273, and one lost there within EQ_FWD_FAST_HELD_MS was in
 * standby. Then the member stays at 8190 until a command (not the link's own),
 * a command status page or a shift of the primary shows it awake, or tries
 * again after
 * EQ_FWD_SLOW_MS, and after twice as long each time that fails: the loss
 * may have had another reason. A member that is in standby itself does not
 * try: the primary most likely is too, and each try costs a search. */
#define EQ_FWD_FAST_HELD_MS 2000
#define EQ_FWD_SLOW_MS      5000
#define EQ_FWD_SLOW_MAX_MS  80000

struct eq_fwd_pace {
	bool found;
	int64_t since;          /* found at 273 */
	int64_t slow_until;     /* 273 did not hold */
	bool awake;             /* the primary showed that it is */
	bool cut;               /* a burst began and has not ended */
	bool on_grid;           /* a broadcast or a whole burst was heard */
	uint32_t slow_ms;       /* the last wait; 0: none */
};

/* The channel, open at 273 (`fast`) or 8190 counts, heard its primary: true
 * when it should go to 273 now. `standby`: the member is in standby. */
bool eq_fwd_pace_heard(struct eq_fwd_pace *p, int64_t now, bool fast, bool standby);
/* The channel at 273 counts found the primary by a packet of a burst that then
 * broke off, and has heard neither a broadcast nor a whole burst since it
 * opened: most likely that was a repeated first packet, which is not on the
 * primary's grid, so nothing else will be heard there. True: search again. Asked
 * EQ_FWD_REPEAT_MS after the packet: a next one comes 3.7 ms after it. */
#define EQ_FWD_REPEAT_MS    8
bool eq_fwd_pace_off_grid(const struct eq_fwd_pace *p);
/* A broadcast of the primary: the channel is on its grid. */
void eq_fwd_pace_broadcast(struct eq_fwd_pace *p);
/* The channel lost its primary (it goes on at 8190 counts). */
void eq_fwd_pace_lost(struct eq_fwd_pace *p, int64_t now, bool fast);
/* The channel closed for a change of period. */
void eq_fwd_pace_closed(struct eq_fwd_pace *p);
/* A page 33 or a shift: the primary is awake. A burst: eq_fwd_pace_burst(). */
void eq_fwd_pace_awake(struct eq_fwd_pace *p);
/* A packet of a burst from the primary, by its sequence number. A command
 * shows that the primary is awake, except the link's own (Request Control,
 * Set Controller Role): those also go out on the standby grid, and a member
 * that changed to 273 for them would lose the primary and the answer's reply
 * slots each time. The second packet begins with the opcode. A burst that
 * broke off (no last packet by the next eq_fwd_pace_heard()) counts, whatever
 * it was: a member that found the primary by a repeated first packet gets
 * nothing else from it, and the change of period makes it search again
 * (docs/radiant-shifting.md 5.1.1). */
void eq_fwd_pace_burst(struct eq_fwd_pace *p, uint8_t seq, bool last,
		       const uint8_t data[8]);

/* ── The member's listening lock (3.7) ──────────────────────────────────── */

/* The rear the member's listening channel follows once it is grouped: the
 * device number of the primary that holds coordinator slot `slot`, learnt
 * from the first page 32 burst that slot's key verified on that channel.
 * Until then (devnum 0) the channel takes the first rear it finds, which
 * on a shared rack need not be its own. The front stores it beside its
 * grouping (settings "eq/glst", the record as it is here); it holds for
 * that slot only, so a regrouping or an ungrouping lets it go. */
struct eq_fwd_lock {
	uint16_t devnum;        /* 0: not locked */
	uint8_t slot;           /* the coordinator slot it was learnt under */
	uint8_t reserved;       /* 0 */
};

/* The device number the listening channel searches for while the member's
 * slot is `slot`: the lock's, or `unlocked` (the configured one, 0 the
 * first found). */
uint16_t eq_fwd_lock_devnum(const struct eq_fwd_lock *k, uint8_t slot,
			    uint16_t unlocked);
/* A burst heard on the listening channel while it tracked master `devnum`
 * (0: not known) ran or was answered as `p` (eq_fwd_member_burst()): `p`
 * of the member's slot `slot` was verified under that slot's key, so it
 * came from the member's primary. True when the lock changed (store it). */
bool eq_fwd_lock_learn(struct eq_fwd_lock *k, uint8_t slot,
		       const struct radiant_act_proc *p, uint16_t devnum);
/* The member's slot is now `slot` (a grouping made, replaced or removed,
 * or the slot a stored lock is loaded against): true when a lock of
 * another slot was let go (delete the record; search for any rear). */
bool eq_fwd_lock_follow(struct eq_fwd_lock *k, uint8_t slot);

/* ── Skipping a rear that is not the member's own (owner ruling 31) ─────── */

/* A member that is grouped but still not locked EQ_FWD_SKIP_MS after its
 * listening channel opened, found a rear, lost it, or after it was grouped,
 * is most likely following a nearby rear of another bike: its own primary
 * asks for its control session (Request Control, sent again every
 * EQ_FWD_RC_RETRY_MS while unanswered) as soon as the member's page 48
 * reaches it, and that burst would have locked the channel. The channel is
 * reopened on the wildcard with the rear it tracked on its exclusion list
 * (radiant_ant_id_list_config(), which holds 4 on either backend). The set
 * is kept in RAM only: a lock, a regrouping or an ungrouping empties it,
 * and so does a reboot. It never locks the member out of its own rear: a
 * fifth rear to skip starts the set again, and a search that finds nothing
 * for EQ_FWD_SKIP_MS while the set holds any rear empties it. */
#define EQ_FWD_SKIP_MS  10000
/* The same for the rear the member followed before the grouping: it is likely
 * near, and is its own rear only when the same two were grouped again, which
 * then asks within this time. */
#define EQ_FWD_SKIP_OLD_MS 5000
#define EQ_FWD_SKIP_MAX 4u

struct eq_fwd_skip {
	uint16_t dn[EQ_FWD_SKIP_MAX]; /* the rears skipped, [0, n) */
	uint8_t n;
	uint8_t slot;           /* the member's slot they were skipped under */
	uint16_t old;           /* the rear before it (EQ_FWD_SKIP_OLD_MS) */
	int64_t since;          /* the channel opened, found or lost a rear,
				 * or the member was grouped */
};

enum eq_fwd_skip_do {
	EQ_FWD_SKIP_NONE,       /* nothing to do */
	EQ_FWD_SKIP_NEXT,       /* reopen with the rear tracked now skipped */
	EQ_FWD_SKIP_AGAIN,      /* reopen, the set emptied: every rear again */
};

/* No rear skipped, for no slot (as at boot). */
void eq_fwd_skip_init(struct eq_fwd_skip *s, int64_t now);
/* The listening channel opened, found a rear or lost one: the
 * EQ_FWD_SKIP_MS start again. */
void eq_fwd_skip_start(struct eq_fwd_skip *s, int64_t now);
/* The member's slot is now `slot` (a grouping made, replaced or removed):
 * for another slot the set is emptied and the EQ_FWD_SKIP_MS start again.
 * True when rears were skipped (the channel's exclusion list must go). */
bool eq_fwd_skip_follow(struct eq_fwd_skip *s, uint8_t slot, int64_t now);
/* The lock was learnt: nothing is skipped any more. */
void eq_fwd_skip_clear(struct eq_fwd_skip *s);
/* Whether to reopen the listening channel, the member's slot `slot` and
 * lock `k`, the channel tracking master `tracked` (0: searching). `*wait_ms`
 * is when to ask again (-1: not until the channel or the grouping changes:
 * not grouped, or locked, which also empties the set). After NEXT or AGAIN
 * the set is what the reopened channel excludes. */
enum eq_fwd_skip_do eq_fwd_skip_check(struct eq_fwd_skip *s,
				      const struct eq_fwd_lock *k,
				      uint8_t slot, int64_t now,
				      uint16_t tracked, int64_t *wait_ms);

#ifdef __cplusplus
}
#endif

#endif /* EQ_FWD_H_ */
