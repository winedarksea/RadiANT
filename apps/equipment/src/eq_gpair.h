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
 *   2. when it is replacing a grouping with the SAME front: Request
 *      Control on its old slot under the old key (only the holder of that
 *      key is answered, so a slot index the front has since given to
 *      another controller is never touched), then Remove Controller of the
 *      old slot from the new one (a configuration app may remove any slot,
 *      section 8);
 *   3. Set Controller Role of its own slot to *bike coordinator*, the role
 *      a primary holds on its members (12.10). From then on it is the
 *      coordinator slot of eq_fwd.h, and the configuration room is free
 *      again for an app. Page 60 byte 6 counts the room for the window's
 *      role (*configuration app*), and frame 0 cannot say whether an app
 *      already holds a slot: so any room from 1 is taken, and the front
 *      checks the room it keeps (12.20) here (decided 2026-12-19). Set
 *      Role refused *controllers full* removes the slot again (Remove
 *      Controller of itself) and ends with EQ_GPAIR_TABLE_FULL.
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
#define EQ_GPAIR_STEP_RETRY_MS 1000
#define EQ_GPAIR_STEP_TRIES    4u
/* A step's maximum age covers all its tries: a retransmission carries the
 * age so far, and one past the maximum is refused *expired*. */
#define EQ_GPAIR_STEP_MAX_AGE_MS 5000
/* The whole action. It only ends what no other timer does (a front that goes
 * quiet while page 61 is going), so it is longer than all of them together:
 * 30 s to find a window, 20 s for the keys, 5 s for the result, 9.5 s for
 * the first answer and 4 s for each of the four other steps, 80.5 s. */
#define EQ_GPAIR_ACTION_MS     90000
/* No page 48 yet when the join starts: page 70 asks for it this often. */
#define EQ_GPAIR_ASK_MS        1000

enum eq_gpair_state {
	EQ_GPAIR_IDLE = 0,
	EQ_GPAIR_SEARCHING,     /* looking for an open app window (30 s) */
	EQ_GPAIR_EXCHANGING,    /* frame 0, the keys, page 61, the result */
	EQ_GPAIR_JOINING,       /* Request Control, the old slot, Set Role */
	EQ_GPAIR_GROUPED,       /* done: eq_gpair_result() */
	EQ_GPAIR_FAILED,        /* two senders, a bad key, no answer */
	EQ_GPAIR_TABLE_FULL,    /* the front has no room for a coordinator */
	EQ_GPAIR_NO_WINDOW,     /* no app window found within 30 s */
	EQ_GPAIR_RIDING,        /* refused: the rear is not stationary */
	/* Set Role went unanswered after the old slot may have been removed
	 * (review finding 04): neither record is known to work, so the new
	 * one is kept, eq_gpair_result() gives it, and the forwarding link
	 * confirms it when the front is back (eq_fwd_primary_verify_role) */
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

struct eq_gpair {
	enum eq_gpair_state state;
	struct radiant_act_pairer pairer;
	bool pairing;           /* the pairer runs (until the join starts) */
	bool have_session;      /* page 48 of the candidate, heard */
	uint32_t session_id;
	struct radiant_act_ctl ctl;     /* the new slot */
	bool ctl_on;
	struct radiant_act_ctl old;     /* the old slot, same front only */
	bool old_on;
	bool have_old;
	struct eq_gpair_old old_rec;
	int (*persist_old)(void *user, uint32_t end);
	void *persist_user;
	bool old_removed;       /* GROUPED: the old slot is gone */
	bool old_gone;          /* the old slot was or may have been removed */
	uint8_t step;
	bool step_out;
	uint32_t step_counter;
	int64_t step_t;         /* the last try */
	int64_t step_t0;        /* the first try */
	int64_t t0;             /* the action started */
	uint8_t step_tries;
	int64_t asked_t;
	bool resend;            /* the ctl rebuilt a step (stale session) */
	uint8_t resend_burst[24];
	bool out;               /* a frame or burst is with the radio */
	bool out_pair;          /* it is a page 61 frame */
	uint32_t ignored;       /* frames from other masters, dropped */
};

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
/* Run the timers; returns the state. */
enum eq_gpair_state eq_gpair_tick(struct eq_gpair *g, int64_t now);
/* True while the search channel is needed. */
bool eq_gpair_active(const struct eq_gpair *g);
/* GROUPED or UNCONFIRMED: the new grouping. */
bool eq_gpair_result(const struct eq_gpair *g, struct eq_gpair_old *out);
/* The old slot was removed, or may have been: after a failure the old
 * grouping no longer works either, and the pairing must be repeated. */
bool eq_gpair_old_gone(const struct eq_gpair *g);
/* Stop where it is (FAILED) and wipe every key. */
void eq_gpair_cancel(struct eq_gpair *g);
/* Wipe every key after the result was taken (the state stays). */
void eq_gpair_wipe(struct eq_gpair *g);
const char *eq_gpair_state_name(enum eq_gpair_state s);

/* The member's side: the coordinator slot its primary holds. `seen` keeps
 * the coordinator slots known at the last call (a bit per slot, 0 at
 * start); a coordinator slot new since then (a grouping just made) is
 * followed, else `current` while it is still one, else the lowest, else
 * 0xFF. */
uint8_t eq_gpair_follow(uint16_t *seen, const struct radiant_act_core *c,
			uint8_t current);

#ifdef __cplusplus
}
#endif

#endif /* EQ_GPAIR_H_ */
