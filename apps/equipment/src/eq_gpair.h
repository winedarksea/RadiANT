/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_gpair.h - the kernel-free half of grouping a rear and a front gear
 * changer by their buttons (CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR; owner
 * ruling 20, docs/radiant-shifting.md 3.6.1).
 *
 * Provenance: this project's own specification (docs/radiant-shifting.md
 * 3.6 and 4; docs/radiant-actuator.md 8, 12.9, 15.1 and 28.1). The pairing
 * itself is radiant_act_pairer (radiant_act_controller.h), the reference
 * RadiantPairer in tools/ant_section28.py. No ANT+ document was read for it.
 *
 * The front opens its configuration (app) window as any component does.
 * The rear is the pairer, as a controller is (28.1.2): it searches with
 * proximity for a gear changer's app window, exchanges keys, and gets a
 * *configuration app* slot. With that slot it then:
 *
 *   1. sends Request Control, which confirms the slot (28.1.6);
 *   2. Set Controller Role of its own slot to *bike coordinator*, the role
 *      a primary holds on its members (12.10). From then on it is the
 *      coordinator slot of eq_fwd.h, and the configuration room is free
 *      again for an app. Page 60 byte 6 counts the room for the window's
 *      role (*configuration app*), and frame 0 cannot say whether an app
 *      already holds a slot: so any room from 1 is taken, and the front
 *      checks the room it keeps (12.20) here (decided 2026-12-19);
 *   3. only now, with the new grouping made and stored, removes the old
 *      one's slot (owner ruling 105, 2026-12-23: confirm the new one first).
 *      The state is GROUPED already. At the same front the caller starts this at
 *      once (eq_gpair_after()), and what that does not reach when its link works
 *      (eq_gpair_release()): Request Control on the old slot under the old key
 *      (only the holder of that key is answered, so a slot index the front
 *      has since given to another controller is never touched), then Remove
 *      Controller of itself. The front of the new grouping is reached over
 *      that link (eq_gpair_linked()), another one is searched for.
 *
 * Until Set Role is answered the old grouping is not touched, so a grouping
 * that fails leaves it as it was. When Set Role goes unanswered at the same
 * front it may have run: EQ_GPAIR_UNCONFIRMED, and the caller's link finds out
 * and goes back to the old grouping when the new one is not there
 * (eq_gpair_prev_slot()).
 *
 * Set Role refused *controllers full* (room 1, and no app there): the rear's
 * own slots are what is in the way, if anything is. It removes its older
 * leftovers there and asks again. When that is not enough, the old grouping's
 * slot takes the app's place, if it answers its key: the new slot sets its role
 * to *configuration app*, and Set Role is asked a last time. So it is never
 * removed before the new one is made, and no other controller can take the
 * place. If the table is still full: EQ_GPAIR_TABLE_FULL. No other controller's
 * slot is ever removed.
 *
 * The old slot is *lent* then (eq_gpair_old_lent()): its rear cannot shift the front
 * until the new grouping is made, or the old slot has its role back. The caller
 * stores that before it is so (`lend`), and after any end but GROUPED its link sets
 * the role again, from the old slot itself (eq_fwd_primary_verify_role()), also
 * after a restart. The front goes on following a lent slot, so it is reached.
 *
 * A failed grouping cleans up after itself (owner ruling 100, 2026-12-22).
 * From the first Request Control on, the front may have confirmed the new
 * slot, and it never frees a confirmed one. So the slot is stored as a
 * *leftover* before that command goes (persist_left). A store that fails does
 * not stop the grouping: only the record is missing, so a power loss, or a
 * clean-up that does not reach the front, then leaves the slot there. And:
 *
 *   - when the grouping fails, the state says so at once and the rear goes
 *     on for at most EQ_GPAIR_CLEAN_MS (`cleaning`): Remove Controller of
 *     the new slot on that slot, under its own key (any role may remove its
 *     own slot, section 8), then the same for older leftovers there;
 *   - what could not be removed stays stored, and the next grouping with the
 *     same front removes it after step 2: Request Control on it under its
 *     key, then Remove Controller of itself (before Set Role only when that
 *     needs the room);
 *   - EQ_GPAIR_UNCONFIRMED is not a failure: its slot is the grouping. When
 *     the link gives it up (ruling 41) the caller makes it a leftover
 *     (eq_gpair_left_put());
 *   - the grouping replaced is a leftover too, from the moment the new one is
 *     made (owner ruling 102). Step 3 removes it; what that does not reach
 *     goes at the next grouping with that front, or when that front is heard
 *     again (eq_gpair_release()).
 *
 * The clean-up may never get its turn: a rider groups again and again because the
 * shifts do not start. So when the window has no room, or the list of leftovers is
 * full, the ones at that front go before the keys, each under its own key, and the
 * same action goes on in the same window (2026-12-23). Such a table fills with
 * other controllers only.
 *
 * A front does not answer a slot it does not hold, or one that has another
 * key. So a slot is gone when its removal is answered *completed*, when it is
 * answered *not permitted* (still pending: the front frees it itself within
 * 10 s), and when it stays silent while the front's radio acknowledged
 * EQ_GPAIR_GONE_ACKS tries of the removal (removed with the answer lost, or a front wiped
 * or given another pairing in that slot since). Not over the caller's link: page 62
 * is not acknowledged, and a burst may be by another follower of the channel. Only
 * an answer counts there; without one the record stays for the next grouping. *Out
 * of range* is never an answer: a slot removes only itself, and a front does not
 * answer a slot it does not hold.
 *
 * The result (device number, slot, K_slot and the counter block's end) is
 * what `eq gear member` stores by hand ("eq/gfwd"). Refused before any
 * key is exchanged: while the rear is not *stationary* (12.9), and a
 * window whose room (page 60 byte 6) is 0.
 *
 * Everything here runs under the caller's lock and touches no radio: the
 * caller opens the search, feeds what it hears, sends what take() returns
 * in the next reply slot and reports the outcome with sent().
 */
#ifndef EQ_GPAIR_H_
#define EQ_GPAIR_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A step of the join with no verified answer is sent again after this, at
 * most EQ_GPAIR_STEP_TRIES times in all. */
#define EQ_GPAIR_STEP_RETRY_MS 500
#define EQ_GPAIR_STEP_TRIES    8u
/* A command of the join that the front's radio did not acknowledge goes again after
 * this. It is no try of the 8: the step's 4 s end it. */
#define EQ_GPAIR_UNACKED_MS    50
/* A step's maximum age covers all its tries: a retransmission carries the
 * age so far, and one past the maximum is refused *expired*. */
#define EQ_GPAIR_STEP_MAX_AGE_MS 5000
/* The whole action. It only ends what no other timer does (a front that goes
 * quiet while page 61 is going), so it is longer than all of them together:
 * 30 s to find a window, 20 s for the keys, 5 s for the result, 9.5 s for
 * the first answer and 4 s for each of the eleven other steps (Set Role
 * three times, two for each of three older leftovers, two for the old slot),
 * 108.5 s, and two steps, 8 s, for each of three leftovers that make room
 * before it: 132.5 s. */
#define EQ_GPAIR_ACTION_MS     135000
/* No page 48 yet when the join starts: page 70 asks for it this often. */
#define EQ_GPAIR_ASK_MS        1000

/* The clean-up after a failure: at most this long in all, and no longer than
 * CLEAN_SILENT_MS after the front was last heard. The failure is shown
 * before it starts. */
#define EQ_GPAIR_CLEAN_MS        5000
#define EQ_GPAIR_CLEAN_SILENT_MS 2000
/* The same for eq_gpair_release(), which nobody waits for: time for one slot
 * whose key the front no longer has, 4 s for each of its two steps. */
#define EQ_GPAIR_AFTER_MS        9000
/* eq_gpair_after(): the link waits for it. */
#define EQ_GPAIR_AT_ONCE_MS        3000
#define EQ_GPAIR_AT_ONCE_SILENT_MS 1000
/* A step of it goes again after this: the front sends every own slot for a second
 * only (EQ_GLUE_GONE_MS), and one whose answer was lost is not answered again. */
#define EQ_GPAIR_AT_ONCE_RETRY_MS  125
/* Room was made: *no room* in the window's frame 0 is not believed for this long. */
#define EQ_GPAIR_ROOM_STALE_MS     1000
/* A front the rear is no longer grouped with has to be found first: this long,
 * and then EQ_GPAIR_AFTER_MS. */
#define EQ_GPAIR_OTHER_MS        6000
/* Tries of a removal the front's radio acknowledged, with no answer: the
 * front does not hold that slot under that key (any more). */
#define EQ_GPAIR_GONE_ACKS       3u
/* Leftovers stored, the slot of the grouping under way included. One more
 * drops the oldest. */
#define EQ_GPAIR_LEFT_MAX        3u
/* In RAM while it groups: those, the new slot and the one it replaces. The
 * newest EQ_GPAIR_LEFT_MAX are stored each time, so an older one is dropped
 * only when this action could not make the room for it. */
#define EQ_GPAIR_LEFT_RAM        (EQ_GPAIR_LEFT_MAX + 2u)

enum eq_gpair_state {
	EQ_GPAIR_IDLE = 0,
	EQ_GPAIR_SEARCHING,     /* looking for an open app window (30 s) */
	EQ_GPAIR_EXCHANGING,    /* frame 0, the keys, page 61, the result */
	EQ_GPAIR_JOINING,       /* Request Control, Set Role */
	EQ_GPAIR_GROUPED,       /* done: eq_gpair_result() */
	EQ_GPAIR_FAILED,        /* two senders, a bad key, no answer */
	EQ_GPAIR_TABLE_FULL,    /* the front has no room for a coordinator */
	EQ_GPAIR_NO_WINDOW,     /* no app window found within 30 s */
	EQ_GPAIR_RIDING,        /* refused: the rear is not stationary */
	/* Set Role went unanswered at the front of the old grouping (review
	 * finding 04): the front may follow either slot. The new one is kept,
	 * eq_gpair_result() gives it, and the forwarding link confirms it when
	 * the front is back (eq_fwd_primary_verify_role), or the caller goes
	 * back to the old one (eq_gpair_prev_slot()) */
	EQ_GPAIR_UNCONFIRMED,
};

/* The most device numbers a search channel's exclusion list holds, on
 * either backend (radiant_ant_id_list_config(): the radiant backend's
 * API_ID_LIST_MAX, sdk-ant's list size 0-4). Review finding 11. */
#define EQ_ID_LIST_MAX 4u

/* The grouping being replaced: the record "eq/gfwd" holds, with `end` the
 * first counter its controller has not reserved. */
struct eq_gpair_old {
	uint16_t devnum;
	uint8_t slot;
	uint8_t key[16];
	uint32_t end;
};

/* Store the leftovers: `n` records, the oldest first (0: none left). The keys
 * are the caller's to protect as it does the grouping's. 0 when stored: an
 * older leftover's counters are not used before their block's end is. The
 * new slot's are, whatever this returns. */
typedef int (*eq_gpair_persist_left_t)(void *user,
				       const struct eq_gpair_old *left,
				       uint8_t n);

struct eq_gpair {
	enum eq_gpair_state state;
	struct radiant_act_pairer pairer;
	bool pairing;           /* the pairer runs (until the join starts) */
	bool have_session;      /* page 48 of the candidate, heard */
	uint32_t session_id;
	struct radiant_act_ctl ctl;     /* the new slot */
	bool ctl_on;
	bool rc_done;           /* its Request Control completed in rc_session */
	uint32_t rc_session;
	/* the old slot, or the leftover being removed (same front only) */
	struct radiant_act_ctl old;
	bool old_on;
	bool have_old;
	struct eq_gpair_old old_rec;
	int (*persist_old)(void *user, uint32_t end);
	void *persist_user;
	int (*lend)(void *user); /* set after eq_gpair_start(), or NULL: store
				 * that the old slot is lent; `user` is
				 * persist_old's. Not 0: it is not */
	bool old_lent;          /* the old slot has, or may have, the app's role */
	uint8_t fit;            /* Set Role refused for want of room: 1 the
				 * leftovers go, 2 the old slot is lent */
	uint8_t fit_n;          /* n_removed when that began */
	bool rooming;           /* leftovers go before the exchange: no room */
	bool room_tried;
	int64_t room_t;
	uint8_t keep;           /* eq_gpair_keep(): the leftover, and its front */
	uint16_t keep_dn;       /* (0: none) */
	bool at_once;           /* the clean-up is eq_gpair_after()'s */
	bool away;              /* the clean-up is eq_gpair_release()'s */
	bool away_heard;
	bool linked;            /* over the caller's link: silence says nothing */
	bool old_kept;          /* the old slot is a leftover now (ruling 102) */
	uint8_t step;
	bool step_out;
	bool step_now;          /* refused by the radio: at the next page */
	bool unacked;           /* not acknowledged: soon again (EQ_GPAIR_UNACKED_MS) */
	uint32_t step_counter;
	int64_t step_t;         /* the last try */
	int64_t step_t0;        /* the first try */
	int64_t t0;             /* the action started */
	uint8_t step_tries;
	uint8_t step_procs;     /* the tries under a counter of their own */
	int64_t asked_t;
	bool resend;            /* the ctl rebuilt a step (stale session) */
	uint8_t resend_burst[24];
	bool out;               /* a frame or burst is with the radio */
	bool out_pair;          /* it is a page 61 frame */
	uint32_t ignored;       /* frames from other masters, dropped */
	/* the leftovers (ruling 100), the oldest first */
	struct eq_gpair_old left[EQ_GPAIR_LEFT_RAM];
	uint8_t n_left;
	uint8_t left_i;         /* the one being removed, or the next */
	bool left_new;          /* the last one is this action's own slot */
	eq_gpair_persist_left_t persist_left;
	void *left_user;
	bool cleaning;          /* after a failure: the slots are removed */
	bool clean_timed;       /* clean_t0 and heard_t are set */
	bool self_asked;        /* Request Control went again (a new session) */
	int64_t clean_t0;
	int64_t heard_t;        /* the front, while cleaning */
	uint8_t step_acks;      /* tries of this step the radio saw acked */
	bool out_step;          /* what is out is a try of this step */
	uint8_t n_removed;      /* leftovers gone in this action */
	uint8_t n_kept;         /* stored when the clean-up ended */
#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
	uint8_t test;           /* EQ_GPAIR_TEST_*: a failure on purpose */
#endif
};

#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
/* Bench only: fail when Request Control is answered; hear no answer to Set
 * Role; send nothing while cleaning (the slot is left for the next time);
 * group, and remove no slot after it (the old one is left for the next time). */
#define EQ_GPAIR_TEST_FAIL   0x01u
#define EQ_GPAIR_TEST_ROLE   0x02u
#define EQ_GPAIR_TEST_SILENT 0x04u
#define EQ_GPAIR_TEST_OLD    0x08u
#endif

/* Start a pairing action at `now`. `scalar` a fresh X25519 private key
 * (one per action); `activity` radiant_act_activity() of the rear after
 * its button confirmed *stationary*; `old` the grouping it replaces or
 * NULL, with `persist_old` storing that grouping's counter block end
 * (NULL: not stored). -EBUSY while riding (state EQ_GPAIR_RIDING), or
 * the pairer's error. */
int eq_gpair_start(struct eq_gpair *g, int64_t now, const uint8_t scalar[32],
		   uint8_t activity, const struct eq_gpair_old *old,
		   int (*persist_old)(void *user, uint32_t end),
		   void *persist_user);
/* After eq_gpair_start() returned 0: the leftovers stored, and what stores
 * them (NULL: not stored). One that is the grouping being replaced is no
 * leftover (a power loss between the two records) and is dropped. */
void eq_gpair_leftovers(struct eq_gpair *g, const struct eq_gpair_old *left,
			uint8_t n, eq_gpair_persist_left_t persist, void *user);
/* With an old grouping that is not confirmed: the front may follow the leftover
 * `slot` there instead (0xFF: none). It is not removed before the new grouping is
 * made: not to make room, and not after a failure. */
void eq_gpair_keep(struct eq_gpair *g, uint8_t slot);
/* GROUPED, and the caller has stored and taken the result: the slots left at
 * this front go now, the replaced one too, on the front's own channel, which is
 * still fast and answers in a slot or two. For EQ_GPAIR_AT_ONCE_MS at most; what
 * is left then goes over the link. Wipes all else. False: nothing to do. */
bool eq_gpair_after(struct eq_gpair *g);
/* With no action active: remove the leftovers at front `devnum`, which was
 * heard. `cur` (NULL: none) is the grouping, never removed. False: busy, or
 * none there. The state stays. */
bool eq_gpair_release(struct eq_gpair *g, uint16_t devnum,
		      const struct eq_gpair_old *cur,
		      const struct eq_gpair_old *left, uint8_t n,
		      eq_gpair_persist_left_t persist, void *user);
/* The same without a search: the front is on a channel of the caller's, which
 * carries what eq_gpair_take() gives and brings its answers to
 * eq_gpair_hear(). Its session id is known. */
void eq_gpair_linked(struct eq_gpair *g, int64_t now, uint32_t session_id);
/* The front the search channel is to look for: 0 any with a window. */
uint16_t eq_gpair_target(const struct eq_gpair *g);
/* UNCONFIRMED, before eq_gpair_wipe(): the slot of the old grouping at the
 * same front, which is among the leftovers and is the grouping again when the
 * new one is not confirmed. 0xFF: none. */
uint8_t eq_gpair_prev_slot(const struct eq_gpair *g);
/* GROUPED or UNCONFIRMED, and the caller has stored the result: its slot is
 * the grouping's, no leftover. The grouping it replaced was stored as one
 * before the state said so, when it is one: a power loss on either side of
 * the caller's store loses neither slot. */
void eq_gpair_kept(struct eq_gpair *g);
/* Put `rec` in a list of `n` (EQ_GPAIR_LEFT_MAX long) as the newest; it
 * replaces the one with its front and slot, and a full list drops the
 * oldest. Returns the new count. */
uint8_t eq_gpair_left_put(struct eq_gpair_old *left, uint8_t n,
			  const struct eq_gpair_old *rec);
/* Take the record of `devnum` and `slot` (0xFF: the newest of `devnum`) out of
 * the list. False: none. */
bool eq_gpair_left_take(struct eq_gpair_old *left, uint8_t *n, uint16_t devnum,
			uint8_t slot, struct eq_gpair_old *out);
/* The search acquired the master `devnum`: true when it is the candidate
 * to try (or the candidate found again after a loss); false: search again
 * without it. */
bool eq_gpair_candidate(struct eq_gpair *g, int64_t now, uint16_t devnum);
/* The pairer dropped its candidate (no window, or another one): the search must
 * go on without it (eq_gpair_excluded() lists what to leave out). */
bool eq_gpair_searching(const struct eq_gpair *g);
/* The device numbers to leave out of the next search: all of them (the
 * pairer refuses each as a candidate). */
uint8_t eq_gpair_excluded(const struct eq_gpair *g, const uint16_t **list);
/* The ones the search channel's exclusion list takes: the EQ_ID_LIST_MAX
 * most recent (review finding 11). An older one the radio still finds is
 * refused by eq_gpair_candidate() and the search goes on without it. */
uint8_t eq_gpair_excluded_radio(const struct eq_gpair *g,
				const uint16_t **list);
/* A message of the master tracked: 8 bytes, or 16 for a tagged page. */
void eq_gpair_hear(struct eq_gpair *g, int64_t now, uint16_t devnum,
		   const uint8_t *data, size_t len);
/* What goes in the next reply slot: 8 (an acknowledged frame: page 61 or
 * 70), 24 (a page 32 burst) or 0 (nothing). */
uint8_t eq_gpair_take(struct eq_gpair *g, int64_t now, uint8_t out[24]);
/* The outcome of what take() gave. */
void eq_gpair_sent(struct eq_gpair *g, int64_t now, bool ok);
/* The radio did not take it: it still acknowledges the answer the step before
 * got, for some milliseconds. It goes at the next page heard. */
void eq_gpair_refused(struct eq_gpair *g, int64_t now);
/* Run the timers; returns the state. */
enum eq_gpair_state eq_gpair_tick(struct eq_gpair *g, int64_t now);
/* True while the search channel is needed: the action, and the clean-up after
 * one that failed. */
bool eq_gpair_active(const struct eq_gpair *g);
/* True while the action runs; false from its end, the clean-up included. */
bool eq_gpair_running(const struct eq_gpair *g);
/* GROUPED or UNCONFIRMED, and the result not taken yet (eq_gpair_wipe()):
 * the front follows the new slot, so nothing may discard it. */
bool eq_gpair_finished(const struct eq_gpair *g);
/* GROUPED or UNCONFIRMED: the new grouping. */
bool eq_gpair_result(const struct eq_gpair *g, struct eq_gpair_old *out);
/* With it: the front's session as the join knew it (false: none), and whether
 * the new slot's Request Control completed in it. For the forwarding link
 * (eq_fwd_primary_session()). */
bool eq_gpair_session(const struct eq_gpair *g, uint32_t *session_id,
		      bool *controlled);
/* The old slot has the app's role, or may have: after anything but GROUPED the
 * link must give it its own back before it shifts. */
bool eq_gpair_old_lent(const struct eq_gpair *g);
/* Stop where it is: FAILED, with the clean-up of any failure. A second one
 * ends the clean-up too, and wipes every key. Nothing when the grouping is
 * finished and its result not taken yet. */
void eq_gpair_cancel(struct eq_gpair *g);
/* Wipe every key after the result was taken (the state stays). */
void eq_gpair_wipe(struct eq_gpair *g);
const char *eq_gpair_state_name(enum eq_gpair_state s);

/* The member's side: which coordinator slot is its primary's. The newest one
 * is: a rider made that grouping last. The one before it is only gone back to
 * when the new slot is removed before its primary was ever heard on it, which
 * is a grouping that failed (owner ruling 105). Once the new primary was
 * heard, no older slot is followed again, whatever becomes of the new one.
 *
 * Stored as it is (settings "eq/gfol"), so a restart changes nothing: without
 * it the lowest slot was followed after one, which could be an old rear's.
 *
 * A front updated from such a version may hold several of those slots, and nothing
 * says which one its rear uses. `guess`: it follows one, and the first command that is
 * verified under any of them decides (eq_gpair_follow_use()). */
#define EQ_GPAIR_GUESS_CUR  1u
#define EQ_GPAIR_GUESS_PREV 2u
struct eq_gpair_follow {
	uint16_t seen;          /* the coordinator slots known, a bit each */
	uint8_t cur;            /* followed, 0xFF none */
	uint8_t prev;           /* before it, while !proven; 0xFF none */
	uint32_t cur_id;        /* their key ids: an index is given out again */
	uint32_t prev_id;
	uint8_t proven;         /* the primary was heard under `cur` */
	uint8_t guess;          /* EQ_GPAIR_GUESS_*; 0 in a record without it */
	uint8_t reserved[2];
};
enum eq_gpair_followed {
	EQ_GPAIR_F_SAME = 0,
	EQ_GPAIR_F_JOINED,      /* a new slot: a grouping was made */
	EQ_GPAIR_F_BACK,        /* it is gone again: the old one goes on */
	EQ_GPAIR_F_NONE,        /* the slot followed is gone */
};
void eq_gpair_follow_init(struct eq_gpair_follow *f);
/* The slot followed is lent (above): its rear is to be heard, to set its role
 * again. */
bool eq_gpair_follow_lent(const struct eq_gpair_follow *f,
			  const struct radiant_act_core *c);
/* The slot followed before is lent to the new one's rear: a command under the new one
 * proves nothing yet, as that rear gives it up with commands too (its removal). */
bool eq_gpair_follow_prev_lent(const struct eq_gpair_follow *f,
			       const struct radiant_act_core *c);
/* After the table may have changed. */
enum eq_gpair_followed eq_gpair_follow(struct eq_gpair_follow *f,
				       const struct radiant_act_core *c);
/* A command under slot `cur` was verified on the primary's own channel: true
 * when that is new (store it). */
bool eq_gpair_follow_proven(struct eq_gpair_follow *f);
/* While `cur` is a guess: slot `slot` is a primary's too, and the likelier one. True
 * when it is followed now, still as a guess (eq_gpair_follow_proven()). */
bool eq_gpair_follow_use(struct eq_gpair_follow *f, const struct radiant_act_core *c,
			 uint8_t slot);

#ifdef __cplusplus
}
#endif

#endif /* EQ_GPAIR_H_ */
