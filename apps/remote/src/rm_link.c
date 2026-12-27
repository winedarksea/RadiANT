/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_link.c - see rm_link.h.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md);
 * no ANT+ document was read for it.
 */
#include <errno.h>
#include <string.h>

#include "rm_link.h"

#define ARRAY_LEN(a)   (sizeof(a) / sizeof((a)[0]))

#define STEP_RC        0xFFu
#define STEP_REMOVE    0xFEu   /* Remove Controller of the own slot */
#define LEAVE_STEP_MS  700     /* a step of rm_link_leave() with no answer:
				* past the answer's second time (14.3) */
#define STEP_GIVE_UP_MS 2600   /* past radiant_act_ctl_retransmit's 2.52 s: Request
				* Control again in the background, where an input
				* must not wait behind a repeat */
#define SESSION_ASK_MS 2000
#define COMMAND_MAX_MS 2520    /* radiant_act_ctl_retransmit()'s */

/* An input, or a step of the join, that the radio delivered and no verified answer
 * followed. */
#define UNHEARD_WAIT_MS  400   /* past the answer sent a second time, a step of
				* 30 slots (250 ms) after the first (actuator
				* 14.3), and 30 ms of the component's Bluetooth
				* scan. Under 250 ms a repeat would move that
				* second answer away each time */
#define UNHEARD_GAP_MS   1000  /* between two asks */
#define UNHEARD_RETRY_MS 250   /* after one the radio could not deliver */
#define UNHEARD_ASKS     3u
#define UNHEARD_MAX_MS   3500  /* then it is let go: the channel may close */

uint16_t rm_period_for(uint8_t device_type, uint16_t fallback)
{
	switch (device_type) {
	case 0x73: /* dropper */
	case 0x74: /* suspension */
	case 0x67: /* gear changer */
		return RADIANT_ACT_PERIOD_STANDBY;
	case 0x63: /* brake */
	case 0x64: /* aero */
	case 0x65: /* tire */
	case 0x66: /* strength */
		return 4096u;
	case 0x62: /* fan */
		return 8192u;
	default:
		return fallback;
	}
}

uint16_t rm_channel_period(const struct rm_pairing *p, uint16_t fallback)
{
	if (p->period == RADIANT_ACT_PERIOD_STANDBY) {
		return RADIANT_ACT_PERIOD_AWAKE;
	}
	return p->period != 0u ? p->period : fallback;
}

static int write_record(struct rm_link *l, const struct rm_pairing *p)
{
	int rc = l->io.persist != NULL ? l->io.persist(l->io.user, p) : 0;

	if (rc == 0) {
		l->blank_tries = 0u;    /* the old record is gone */
		l->stored_have = p->have_session;
		l->stored_session = p->session_id;
	}
	return rc;
}

static int persist(struct rm_link *l)
{
	if (l->state == RM_LEAVING) {
		return 0; /* the stored record is blank already, and stays so: with
			   * its key gone no counter can come twice */
	}
	return write_record(l, &l->p);
}

/* The record becomes blank. One that cannot be written is tried again by the tick: a
 * valid record left in flash would be a pairing again at the next start. */
static void blank(struct rm_link *l)
{
	const struct rm_pairing none = { .version = RM_PAIRING_VERSION };

	if (write_record(l, &none) != 0) {
		l->blank_tries = RM_BLANK_TRIES;
		l->blank_t = 0;
	}
}

static void blank_again(struct rm_link *l, int64_t now)
{
	const struct rm_pairing none = { .version = RM_PAIRING_VERSION };

	if (l->blank_tries == 0u || l->p.valid != 0u || now < l->blank_t) {
		return;
	}
	l->blank_tries--;
	l->blank_t = now + RM_BLANK_RETRY_MS;
	(void)write_record(l, &none);
}

/* ── The transmit queue ─────────────────────────────────────────────────── */

static struct rm_item *head(struct rm_link *l)
{
	return l->q_n != 0u ? &l->q[l->q_head] : NULL;
}

static void pop(struct rm_link *l)
{
	if (l->q_n != 0u) {
		l->q_head = (uint8_t)((l->q_head + 1u) % RM_QUEUE);
		l->q_n--;
	}
}

static int enqueue(struct rm_link *l, uint8_t kind, const uint8_t *data, uint8_t len,
		   uint32_t counter, int64_t now)
{
	struct rm_item *it;

	if (l->q_n == RM_QUEUE) {
		l->n.dropped++;
		return -ENOMEM;
	}
	it = &l->q[(l->q_head + l->q_n) % RM_QUEUE];
	it->kind = kind;
	it->len = len;
	memcpy(it->data, data, len);
	it->counter = counter;
	it->t0 = now;
	it->tried = false;
	it->waiting = false;
	it->tries = 0u;
	it->settled = false;
	l->q_n++;
	return 0;
}

/* ── Every press to its end ─────────────────────────────────────────────── */

/* A queued press will not be delivered, or nobody will know. */
static void give_up(struct rm_link *l, struct rm_item *it, bool tell)
{
	if (it->kind == RM_ITEM_RI && it->action == RADIANT_ACT_ACTION_PRESSED && !it->settled) {
		it->settled = true;
		l->n.given_up++;
		l->press_failed = l->press_failed || tell;
	}
}

enum press_end {
	PRESS_CONFIRMED,
	PRESS_UNCONFIRMED,
	PRESS_REFUSED,
};

static void press_ends(struct rm_link *l, enum press_end end, bool tell)
{
	if (end == PRESS_CONFIRMED) {
		l->n.confirmed++;
		return;
	}
	if (end == PRESS_REFUSED) {
		l->n.not_run++;
	} else {
		l->n.unconfirmed++;
	}
	l->press_failed = l->press_failed || tell;
}

/* What an answer says of the press. Refused: it did not run and will not. No gear left
 * that way (*at limit*) and *already* are no failure: nothing to press again for. One that
 * was accepted counts as confirmed, also if something cancels it later. */
static enum press_end end_of(uint8_t state, uint8_t reason)
{
	switch (state) {
	case RADIANT_ACT_BLOCKED:
		return reason == RADIANT_ACT_R_AT_LIMIT ? PRESS_CONFIRMED : PRESS_REFUSED;
	case RADIANT_ACT_REJECTED:
	case RADIANT_ACT_FAILED:
	case RADIANT_ACT_CANCELLED:
	case RADIANT_ACT_EXPIRED:
		return PRESS_REFUSED;
	default:
		return PRESS_CONFIRMED;
	}
}

static void await_end(struct rm_link *l, uint8_t k, enum press_end end, bool tell)
{
	press_ends(l, end, tell);
	l->await_n--;
	memmove(&l->await[k], &l->await[k + 1u], sizeof(l->await[0]) * (l->await_n - k));
}

static void await_all_end(struct rm_link *l, bool tell)
{
	while (l->await_n != 0u) {
		await_end(l, 0u, PRESS_UNCONFIRMED, tell);
	}
}

static struct rm_await *await_of(struct rm_link *l, const struct rm_item *it)
{
	for (uint8_t k = l->await_n; k > 0u; k--) {
		if (l->await[k - 1u].control == it->control && l->await[k - 1u].press == it->press) {
			return &l->await[k - 1u];
		}
	}
	return NULL;
}

/* Whether an answer to this *released* tells that its press ran: inside the maximum
 * age the component has taken it for the tap if it had missed the press. Not a
 * dropper's, whose *primary* moves only while it is held (actuator 16.1). */
static bool stands_for_press(const struct rm_link *l, const struct rm_item *it)
{
	return it->action == RADIANT_ACT_ACTION_RELEASED && l->p.device_type != 0x73u &&
	       (it->data[3] >> 4) <= RM_INPUT_MAX_AGE_MS / 100;
}

/* The radio delivered it: some component's radio acknowledged a frame. With two levers
 * that may have been the other one's. */
static void delivered(struct rm_link *l, struct rm_item *it, int64_t now)
{
	struct rm_await *a;

	if (it->settled) {
		return;
	}
	if (it->action == RADIANT_ACT_ACTION_RELEASED) {
		a = await_of(l, it);
		if (a != NULL && stands_for_press(l, it)) {
			a->released = (uint16_t)(it->counter - a->counter);
			a->t = (uint32_t)now;
		}
		return;
	}
	if (it->action != RADIANT_ACT_ACTION_PRESSED) {
		return;
	}
	if (l->await_n == RM_AWAIT) {
		await_end(l, 0u, PRESS_UNCONFIRMED, true);
	}
	l->await[l->await_n++] = (struct rm_await){
		.counter = it->counter,
		.t = (uint32_t)now,
		.control = it->control,
		.press = it->press,
	};
	if (!l->ctl.have_session || it->session != l->ctl.session_id) {
		/* no answer can come */
		await_end(l, (uint8_t)(l->await_n - 1u), PRESS_UNCONFIRMED, true);
	}
}

/* An input made again under a new session: drop_old_session(). */
struct rm_remake {
	uint8_t control;
	uint8_t action;
	uint8_t press;
	bool skip;
	uint32_t age_ms;
	int64_t t0;
};

/* Whether an answer to a *released*, whose *pressed* was not answered, is about its own
 * press. Page 35 carries 2 bits of the press id. When the component did not accept the
 * press, nor the three before it, those are the bits of the newest press it did accept:
 * it takes the *released* for that one's, answers *already*, and runs nothing (actuator
 * 14.4). So *already* proves something only within three presses of the newest one known
 * to be accepted. Every other answer is a refusal or names an action, which only the
 * *released* of a press that has not run gets. */
static bool own_answer(const struct rm_link *l, uint8_t control, uint8_t press, uint8_t state,
		       uint8_t reason)
{
	return state != RADIANT_ACT_COMPLETED || reason != RADIANT_ACT_BASIS_ALREADY ||
	       (uint8_t)(press - l->known[control]) <= 3u;
}

/* The component answered press `press`. Refused, it may not have taken the id: the check
 * that refused it may come first. */
static void press_known(struct rm_link *l, uint8_t control, uint8_t press, enum press_end end)
{
	if (end == PRESS_CONFIRMED) {
		l->known[control] = press;
		l->confirmed[control] = press == l->press_id[control];
	}
}

/* *Expired* to the *released* of a confirmed press: the component took the press, waited
 * for a long or a double one, lost its keep-alives, and runs nothing (shifting 3.4 rule 5).
 * So the press is refused after all. */
static void released_expired(struct rm_link *l, uint32_t counter)
{
	for (uint8_t i = 0; i < l->ncontrols; i++) {
		if (l->release_n[i] == counter && l->confirmed[i]) {
			l->confirmed[i] = false;
			l->n.confirmed--;
			press_ends(l, PRESS_REFUSED, true);
		}
	}
}

/* A new session: the component has accepted nothing. The first press that goes to it is as
 * good as a known one: none before it can be meant. */
static void known_from_here(struct rm_link *l, const struct rm_remake *remake, uint8_t n)
{
	for (uint8_t i = 0; i < l->ncontrols; i++) {
		l->known[i] = (uint8_t)(l->press_id[i] + 1u);
	}
	while (n-- > 0u) {
		if (remake[n].action == RADIANT_ACT_ACTION_PRESSED) {
			l->known[remake[n].control] = remake[n].press;
		}
	}
}

/* A verified answer to `counter`. The answer to a *released* stands for its press. When
 * the press was refused and that answer was lost, its *released* is answered *already*, as
 * it is when the press ran: the lever cannot tell the two apart, and counts the press as
 * confirmed. */
static void answer(struct rm_link *l, uint32_t counter, uint8_t state, uint8_t reason)
{
	enum press_end end = end_of(state, reason);
	struct rm_item *it = NULL;

	if (state == RADIANT_ACT_EXPIRED) {
		released_expired(l, counter);
	}
	for (uint8_t k = 0; k < l->await_n; k++) {
		const struct rm_await *a = &l->await[k];

		if (a->counter == counter) {
			press_known(l, a->control, a->press, end);
			await_end(l, k, end, true);
			return;
		}
		if (a->released != 0u && a->counter + a->released == counter) {
			/* a *released* that came too late says nothing of the press, nor
			 * does one that may be another's: the press ends unconfirmed */
			if (state != RADIANT_ACT_EXPIRED &&
			    own_answer(l, a->control, a->press, state, reason)) {
				press_known(l, a->control, a->press, end);
				await_end(l, k, end, true);
			}
			return;
		}
	}
	/* Before its acknowledgement, which was lost. */
	for (uint8_t k = 0; k < l->q_n; k++) {
		struct rm_item *q = &l->q[(l->q_head + k) % RM_QUEUE];

		if (q->kind == RM_ITEM_RI && q->tried && q->counter == counter) {
			it = q;
		}
	}
	if (it == NULL || it->settled) {
		return;
	}
	if (it->action == RADIANT_ACT_ACTION_PRESSED) {
		press_known(l, it->control, it->press, end);
		press_ends(l, end, true);
	} else if (stands_for_press(l, it) && state != RADIANT_ACT_EXPIRED &&
		   own_answer(l, it->control, it->press, state, reason)) {
		struct rm_await *a = await_of(l, it);

		if (a != NULL) {
			press_known(l, it->control, it->press, end);
			await_end(l, (uint8_t)(a - l->await), end, true);
		}
	}
	it->settled = true;
	if (it->waiting) {
		pop(l);         /* the head: nothing is left to repeat */
	}
}

/* Drop the queue but for the item the radio holds, whose end is still to come. */
static void drop_queue(struct rm_link *l)
{
	for (uint8_t k = 0; k < l->q_n; k++) {
		give_up(l, &l->q[(l->q_head + k) % RM_QUEUE], false);
	}
	if (l->q_n != 0u) {
		l->q_n = l->busy ? 1u : 0u;
	}
	await_all_end(l, false);
}

/* ── The retry, when two levers may have spoilt each other's frame ──────── */

/*
 * THE RULE, in full (docs/radiant-actuator.md 14.4.1 has it for other makers). It holds for every frame of a lever that is paired: an input (page
 * 35), a command (page 32) and the question for page 48 (page 70). Pairing, the join of a
 * new pairing and the leave do not wait.
 *
 *   1. The first try goes in the reply slot of the next beacon.
 *   2. After try n was not acknowledged (n = 1, 2, ...) the lever lets W beacons pass, and
 *      tries again on the one after them.
 *   3. W is the controller slot number, but for the first three tries of an input while
 *      beacons are slow: then it is retry_slow[slot % 8][n - 1]. Slow is 60 ms or more
 *      between the last two messages heard (standby, and every kind with slow beacons).
 *      The lever looks at that again on every beacon: once a press has woken the
 *      component, the other lever goes on with its slot number.
 *   4. When a *pressed* got through out of standby and not at the first try, the frame
 *      queued behind it, its *released*, lets one beacon pass: the other lever's press is
 *      due there.
 *   5. An input does not wait behind a command or a question that the radio gave back:
 *      that one is dropped, and made again after the input.
 *   6. An input or a question that the radio gives back with no beacon heard since the
 *      hand-over never went: the radio sends a frame only behind a beacon. That was no try,
 *      and it is handed over again at once, for the same beacon. It is the rule in standby:
 *      70 ms after a beacon at 4 Hz the radio has lost the component and gives back what it
 *      holds, and while it searches it takes the frame again. (Not for a command: the radio
 *      sends a burst into slots without a beacon too.)
 *
 * Why the table. A press may be handed over until it is 1 s old, and at 4 Hz that leaves
 * the beacons 2, 3, 4 and, handed over just in time, 5 after the first try on beacon 1.
 * Two levers are apart when one of them replies alone on beacon 2, 3 or 4; the other then
 * still has its own try. Eight slots need eight different choices out of three beacons, so
 * all are used, the empty one too:
 *
 *   slot      0      1    2    3    4    5    6    7
 *   beacons   2 3 4  3    4    3 4  2 4  2    2 3  (5)
 *
 * and each that does not have beacon 4 has beacon 5. So every two of the slots 0-7 are
 * apart, at 4 Hz and faster. Slot 7 pays for it: alone, and its first frame lost, it tries
 * again only after 1 s. A gear changer has a slot 7 only while seven others are taken, an
 * app's among them. No table can keep every three levers apart in three beacons: 18 of the
 * 56 triples of slots stay, among the slots 0-3 only 1 2 3. Slots 8-14
 * (CONFIG_RADIANT_ACT_SLOTS over 8) share a row with 0-6.
 *
 * Why the others do not use it. They have 2.5 s, and the first try of one lever may be any
 * number of beacons after the other's: only two different, constant waits are apart then.
 */
#define RETRY_SLOW_MS 60

static const uint8_t retry_slow[8][3] = {
	{ 0, 0, 0 }, { 1, 1, 1 }, { 2, 2, 2 }, { 1, 0, 3 },
	{ 0, 1, 3 }, { 0, 2, 3 }, { 0, 0, 1 }, { 3, 3, 3 },
};

/* W for an item that is not acknowledged, or that gives way (rule 4: no try yet). */
static uint8_t retry_beacons(const struct rm_link *l, const struct rm_item *it)
{
	uint8_t slot = l->ctl.slot;

	if (it->tries == 0u) {
		return 1u;
	}
	if (it->kind != RM_ITEM_RI || !l->slow || it->tries > ARRAY_LEN(retry_slow[0])) {
		return slot;
	}
	return retry_slow[slot % ARRAY_LEN(retry_slow)][it->tries - 1u];
}

/* The head was not acknowledged and stays. */
static void retry_later(struct rm_link *l, struct rm_item *it)
{
	it->tries = it->tries < UINT8_MAX ? it->tries + 1u : UINT8_MAX;
	it->passed = 0u;
	it->waiting = retry_beacons(l, it) != 0u;
}

/* Rule 4, for what is now the head. */
static void give_way(struct rm_link *l)
{
	struct rm_item *it = head(l);

	if (it != NULL && it->kind == RM_ITEM_RI) {
		it->passed = 0u;
		it->waiting = true;
	}
}

/* A beacon with a reply slot. What is handed over now goes with the next one. */
static void beacon(struct rm_link *l)
{
	struct rm_item *it = head(l);

	l->no_slot = false;
	if (it != NULL && it->waiting && ++it->passed >= retry_beacons(l, it)) {
		it->waiting = false;
	}
}

enum drop_what {
	DROP_HELD,   /* the *held* keep-alives of `control` */
	DROP_PRESS,  /* every frame of press `press` of `control` */
	DROP_ALL,    /* every page 35 frame */
};

/* Drop queued page 35 frames; the one outstanding, if any, stays. Returns
 * how many went. */
static uint8_t drop_ri(struct rm_link *l, enum drop_what what, uint8_t control, uint8_t press)
{
	struct rm_item keep[RM_QUEUE];
	uint8_t n = 0u;
	uint8_t dropped;

	for (uint8_t k = 0; k < l->q_n; k++) {
		const struct rm_item *it = &l->q[(l->q_head + k) % RM_QUEUE];
		bool drop = !(k == 0u && l->busy) && it->kind == RM_ITEM_RI;

		if (drop && what == DROP_HELD) {
			drop = it->action == 2u && it->control == control;
		} else if (drop && what == DROP_PRESS) {
			drop = it->control == control && it->press == press;
		}
		if (!drop) {
			keep[n++] = *it;
		}
	}
	dropped = (uint8_t)(l->q_n - n);
	memcpy(l->q, keep, sizeof(keep[0]) * n);
	l->q_head = 0u;
	l->q_n = n;
	return dropped;
}

/* A *held* keep-alive not yet on the air is worth nothing once the control
 * is released, and only delays the release: at a 4 Hz beacon a queued held
 * can push a short press past the component's hold delay, where it repeats
 * (16.2). Drop those; the one outstanding, if any, stays. */
static void drop_held(struct rm_link *l, uint8_t control)
{
	(void)drop_ri(l, DROP_HELD, control, 0u);
}

/* A session change: the old session's unsent page 35 frames (sealed under
 * its key) can never be answered, and its keep-alives are worth nothing.
 * They go. A *pressed* the radio never took cannot have run, so it is made
 * again under the new id once the controller has it (remake_after()), with
 * its *released* if that was waiting too: a new input, inside its age. One
 * the radio took may have run before the restart: it is not sent again
 * (owner ruling 23, 2026-12-19: a lost tap over a double shift), and
 * neither is its *released* (press_sid). A control still down stays down:
 * the rider still holds it, and its keep-alives go on under the new id.
 * Every such gesture is kept, in queue order, each with its own press id:
 * a *released* goes with the *pressed* of its control and press id, however
 * other controls' inputs fall between them (A down, B down, A up), and two
 * quick taps of one control stay two (review d55671e7 finding 06). */
static void remake_after(struct rm_link *l, struct rm_remake *remake, uint8_t n);

static uint8_t drop_old_session(struct rm_link *l, struct rm_remake remake[RM_QUEUE])
{
	uint8_t n = 0u;

	await_all_end(l, true); /* their answers would come under the old id */
	for (uint8_t k = 0; k < l->q_n; k++) {
		struct rm_item *it = &l->q[(l->q_head + k) % RM_QUEUE];
		bool own_press = false;

		for (uint8_t j = 0; j < n; j++) {
			if (remake[j].control == it->control && remake[j].press == it->press &&
			    remake[j].action == RADIANT_ACT_ACTION_PRESSED) {
				own_press = true;
			}
		}
		if (it->kind == RM_ITEM_RI && !it->tried && it->control < l->ncontrols &&
		    (it->action == RADIANT_ACT_ACTION_PRESSED ||
		     (it->action == RADIANT_ACT_ACTION_RELEASED && own_press))) {
			remake[n].control = it->control;
			remake[n].action = it->action;
			remake[n].press = it->press;
			remake[n].skip = false;
			remake[n].age_ms = it->age_ms;
			remake[n].t0 = it->t0;
			n++;
		} else if (!(k == 0u && l->busy)) {
			give_up(l, it, true); /* it went: whether it ran is unknown */
		}
	}
	(void)drop_ri(l, DROP_ALL, 0u, 0u);
	return n;
}

static bool held_queued(const struct rm_link *l, uint8_t control)
{
	for (uint8_t k = 0; k < l->q_n; k++) {
		const struct rm_item *it = &l->q[(l->q_head + k) % RM_QUEUE];

		if (it->kind == RM_ITEM_RI && it->action == 2u && it->control == control) {
			return true;
		}
	}
	return false;
}

/* The answer to command `counter` is here: a copy of it that still waits is worth
 * nothing, and would only delay what comes after it. The one outstanding stays. */
static void drop_command(struct rm_link *l, uint32_t counter)
{
	uint8_t n = 0u;

	for (uint8_t k = 0; k < l->q_n; k++) {
		const struct rm_item it = l->q[(l->q_head + k) % RM_QUEUE];

		if ((k == 0u && l->busy) || it.kind != RM_ITEM_COMMAND ||
		    it.counter != counter) {
			l->q[(l->q_head + n) % RM_QUEUE] = it;
			n++;
		}
	}
	l->q_n = n;
}

static bool command_queued(const struct rm_link *l, uint32_t counter)
{
	for (uint8_t k = 0; k < l->q_n; k++) {
		const struct rm_item *it = &l->q[(l->q_head + k) % RM_QUEUE];

		if (it->kind == RM_ITEM_COMMAND && it->counter == counter) {
			return true;
		}
	}
	return false;
}

/* The head input gives up: past its maximum age, or sealed under a session
 * that is no longer the controller's. A press never handed to the radio
 * cannot have been seen, so nothing of it may follow (a lone *released*
 * would run as a short press, late). A press that went may have run, its
 * acknowledgement lost, and its control stays down, so its release still ends
 * what the component may hold. But the rider has been told that it failed: its
 * release must not run as the tap. It goes with a press age past the maximum, with
 * which the component only takes it as an end (16.2 rule 5). A release that
 * comes later has such an age by itself (rm_link_input()). */
static void expire_head(struct rm_link *l)
{
	struct rm_item *it = head(l);
	uint8_t control = it->control;
	uint8_t press = it->press;
	bool unseen_press = !it->tried && it->action == 1u;
	bool failed_press = it->tried && it->action == 1u && !it->settled;

	give_up(l, it, true);
	l->n.expired++;
	pop(l);
	for (uint8_t k = 0; failed_press && k < l->q_n; k++) {
		it = &l->q[(l->q_head + k) % RM_QUEUE];
		if (it->kind == RM_ITEM_RI && it->action == RADIANT_ACT_ACTION_RELEASED &&
		    it->control == control && it->press == press) {
			it->age_ms = RM_INPUT_MAX_AGE_MS + 1u;
		}
	}
	if (unseen_press) {
		l->n.expired += drop_ri(l, DROP_PRESS, control, press);
		if (control < l->ncontrols && l->press_id[control] == press) {
			l->down[control] = false;
		}
	}
}

/* Whether the head input may be handed over now: inside its maximum age
 * and its session, its frame carrying its age so far (age code and tag
 * again under its own counter when the code has moved). */
static bool ri_ready(struct rm_link *l, struct rm_item *it, int64_t now)
{
	struct radiant_act_peer peer;
	uint8_t code;

	if (now - it->t0 >= RM_INPUT_MAX_AGE_MS || !l->ctl.have_session ||
	    it->session != l->ctl.session_id) {
		return false;
	}
	code = radiant_act_ri_age_code(it->age_ms + (uint32_t)(now > it->t0 ? now - it->t0 : 0));
	if (code == (it->data[3] >> 4)) {
		return true;
	}
	it->data[3] = (uint8_t)((it->data[3] & 0x0Fu) | (code << 4));
	peer.device_type = l->ctl.device_type;
	peer.devnum = l->ctl.devnum;
	peer.session_id = l->ctl.session_id;
	peer.slot = l->ctl.slot;
	return radiant_act_ri_seal(&l->ctl.k_sess, &peer, it->counter, it->data) == 0;
}

/* Rule 5: the head came back from the radio, and an input is behind it. A verified input
 * opens the control session as well as Request Control does (owner ruling 2026-12-19). */
static bool yields(const struct rm_link *l, const struct rm_item *it)
{
	return it->tried && l->state == RM_READY && l->q_n > 1u &&
	       l->q[(l->q_head + 1u) % RM_QUEUE].kind == RM_ITEM_RI;
}

/* Whether a command may go, or go again: then its age so far goes into its burst. Past
 * its 2.52 s it is not sent any more, and does not wait for beacons that may never come,
 * nor for a radio that takes no burst while it searches. */
static bool command_ready(struct rm_link *l, struct rm_item *it, int64_t now)
{
	if (it->waiting || !it->tried) {
		return now - it->t0 < COMMAND_MAX_MS;
	}
	return radiant_act_ctl_retransmit(&l->ctl, now, it->counter, it->data) == 0;
}

/* Whether a question for page 48 that was not acknowledged is still worth asking. */
static bool question_ready(const struct rm_link *l, const struct rm_item *it, int64_t now)
{
	return !it->tried ||
	       ((l->unheard || !l->ctl.have_session) && now - it->t0 < COMMAND_MAX_MS);
}

/* Hand the head to the radio. An input's age is checked here, before every
 * submission: the first, one after a refused start, and the next after a
 * transfer completes; so is a command's before it goes again. An input that waits
 * for its beacons keeps its place: a later one has a higher counter, after which the
 * component would refuse this one. */
static void pump(struct rm_link *l, int64_t now)
{
	struct rm_item *it;
	int rc;

	if (l->busy) {
		return;
	}
	while ((it = head(l)) != NULL) {
		if (it->kind == RM_ITEM_RI && !ri_ready(l, it, now)) {
			expire_head(l);
		} else if (it->kind == RM_ITEM_COMMAND && yields(l, it)) {
			if (l->rejoin && it->counter == l->step_counter) {
				l->step_out = false; /* join_step() makes a new one */
			}
			pop(l);
		} else if (it->kind == RM_ITEM_FRAME &&
			   (yields(l, it) || !question_ready(l, it, now))) {
			l->asked_session_t = now - (UNHEARD_GAP_MS - UNHEARD_RETRY_MS);
			pop(l);
		} else if (it->kind == RM_ITEM_COMMAND && !command_ready(l, it, now)) {
			pop(l);
		} else {
			break;
		}
	}
	if (it == NULL || it->waiting) {
		return;
	}
	rc = it->len == 24u ? l->io.send_burst(l->io.user, it->data)
			    : l->io.send_frame(l->io.user, it->data);
	if (rc == 0) {
		l->busy = true;
		l->no_slot = true;
		it->tried = true;
	}
}

/* ── The controller's hooks ─────────────────────────────────────────────── */

/* No counter goes out before the block that holds it is stored: a failed write refuses
 * the command (-EIO), and the record keeps the end that is stored. Else the counters
 * would come again after a restart. */
static int ctl_persist(void *user, uint32_t end)
{
	struct rm_link *l = user;
	uint32_t was = l->p.counter_end;
	int rc;

	l->p.counter_end = end;
	rc = persist(l);
	if (rc != 0) {
		l->p.counter_end = was;
	}
	return rc;
}

static void ctl_send(void *user, const uint8_t burst[24], uint32_t counter)
{
	struct rm_link *l = user;

	if (l->state == RM_JOINING) {
		return; /* join_step() makes and repeats every command of the join */
	}
	/* A resend after *rejected: stale session*, under the new id. */
	(void)enqueue(l, RM_ITEM_COMMAND, burst, 24u, counter, l->hear_t);
}

static void ctl_start(struct rm_link *l)
{
	const struct radiant_act_ctl_io io = {
		.user = l, .persist = ctl_persist, .send = ctl_send,
	};

	radiant_act_ctl_init(&l->ctl, l->p.k_slot, l->p.slot, l->p.device_type, l->p.devnum,
			     l->p.counter_end, &io);
	if (l->p.have_session) {
		(void)radiant_act_ctl_set_session(&l->ctl, l->p.session_id);
	}
	l->ctl_ready = true;
}

void rm_link_init(struct rm_link *l, const struct rm_io *io,
		  const struct rm_control *controls, uint8_t ncontrols,
		  uint8_t revision, uint32_t identity,
		  const struct rm_pairing *restored)
{
	memset(l, 0, sizeof(*l));
	l->io = *io;
	l->controls = controls;
	l->ncontrols = ncontrols > RM_CONTROLS_MAX ? RM_CONTROLS_MAX : ncontrols;
	l->revision = revision;
	l->identity = identity;
	l->manufacturer = 255u; /* the development id, as page 80's */
	l->model = 0u;
	l->keepalive_ms = 100u;
	l->hold_max_ms = 60000u;
	memset(l->known, (uint8_t)-RM_KNOWN_FAR, sizeof(l->known)); /* nothing, yet */
	if (restored != NULL && restored->version == RM_PAIRING_VERSION && restored->valid) {
		l->p = *restored;
		l->stored_have = l->p.have_session;
		l->stored_session = l->p.session_id;
		ctl_start(l);
		l->state = RM_READY;
		l->described = true;
	}
}

/* The pairing goes from RAM. */
static void clear(struct rm_link *l)
{
	memset(&l->p, 0, sizeof(l->p));
	l->p.version = RM_PAIRING_VERSION;
	if (l->ctl_ready) {
		radiant_act_ctl_destroy(&l->ctl);
	}
	l->ctl_ready = false;
	l->rejoin = false;
	l->rejoin_rests = false;
	l->state = RM_UNPAIRED;
	l->busy = false;
	drop_queue(l);
	l->unheard = false;
#if defined(CONFIG_RADIANT_SEC_X25519)
	radiant_sec_wipe(&l->pairer, sizeof(l->pairer)); /* its private key, unused yet */
	l->pairer_on = false;
	l->pairer_reply_out = false;
	l->dropped = 0u;
#endif
	memset(l->down, 0, sizeof(l->down));
}

void rm_link_forget(struct rm_link *l)
{
	bool stored = l->state != RM_LEAVING; /* else it is blank already */

	clear(l);
	if (stored) {
		blank(l);
	}
}

void rm_link_leave(struct rm_link *l, int64_t now)
{
	if (l->state == RM_LEAVING) {
		return;
	}
	if (!l->ctl_ready) {
		l->left = RM_LEFT_NOTHING;
		rm_link_forget(l);
		return;
	}
	drop_queue(l);
	memset(l->down, 0, sizeof(l->down));
	l->unheard = false;
	l->rejoin = false;
	l->rejoin_rests = false;
#if defined(CONFIG_RADIANT_SEC_X25519)
	radiant_sec_wipe(&l->pairer, sizeof(l->pairer)); /* its private key, unused yet */
	l->pairer_on = false;
	l->pairer_reply_out = false;
	l->dropped = 0u;
#endif
	l->plan[0] = STEP_RC;
	l->plan[1] = STEP_REMOVE;
	l->plan_n = 2u;
	l->plan_i = 0u;
	l->step_out = false;
	l->asked_session_t = 0;
	l->leave_t = now;
	blank(l);
	l->p.valid = 0u;
	l->state = RM_LEAVING;
}

static void leave_end(struct rm_link *l, enum rm_left left)
{
	l->left = left;
	clear(l);
}

/* ── The join ───────────────────────────────────────────────────────────── */

static uint8_t description(const struct rm_link *l, uint8_t record, uint8_t body[8])
{
	memset(body, 0xFF, 8);
	body[0] = RADIANT_ACT_OP_DESCRIBE;
	body[1] = record;
	if (record == 0u) {
		body[2] = l->revision;
		body[3] = (uint8_t)((l->ncontrols << 2) | (l->side & 3u));
		body[4] = (uint8_t)l->manufacturer;
		body[5] = (uint8_t)(l->manufacturer >> 8);
		body[6] = (uint8_t)l->model;
		body[7] = (uint8_t)(l->model >> 8);
	} else if (record == 7u) {
		body[2] = (uint8_t)l->identity;
		body[3] = (uint8_t)(l->identity >> 8);
		body[4] = (uint8_t)(l->identity >> 16);
		body[5] = (uint8_t)(l->identity >> 24);
	} else {
		for (uint8_t k = 0; k < 3u; k++) {
			uint8_t c = (uint8_t)(3u * (record - 1u) + k);

			if (c < l->ncontrols) {
				body[2u + 2u * k] = l->controls[c].id;
				body[3u + 2u * k] = l->controls[c].function;
			}
		}
	}
	return 8u;
}

static void plan_description(struct rm_link *l)
{
	uint8_t records = (uint8_t)((l->ncontrols + 2u) / 3u);

	l->plan_n = 0u;
	l->plan[l->plan_n++] = 0u;
	for (uint8_t r = 1; r <= records && l->plan_n < RM_JOIN_STEPS - 2u; r++) {
		l->plan[l->plan_n++] = r;
	}
	l->plan[l->plan_n++] = 7u;
	l->plan[l->plan_n++] = STEP_RC;
	l->plan_i = 0u;
	l->described = true;
}

static int send_command(struct rm_link *l, int64_t now, const uint8_t *body, size_t len,
			uint32_t *counter)
{
	uint8_t burst[24];
	int rc = radiant_act_ctl_command(&l->ctl, now, body, len, 0u, burst, counter);

	if (rc == 0) {
		l->n.commands++;
		rc = enqueue(l, RM_ITEM_COMMAND, burst, 24u, *counter, now);
	}
	return rc;
}

/* The same command under its own counter. The component runs it once and answers
 * each time (actuator 14.1 check 6). Past its 2.52 s it is not sent any more. When it
 * was the removal of this slot, a new command would find no slot and get no answer. */
static bool repeat_command(struct rm_link *l, int64_t now, uint32_t counter)
{
	uint8_t burst[24];

	return radiant_act_ctl_retransmit(&l->ctl, now, counter, burst) == 0 &&
	       enqueue(l, RM_ITEM_COMMAND, burst, 24u, counter, now) == 0;
}

/* Page 70 for page 48, at most once in `gap_ms`. True: it is queued. */
static bool ask_session(struct rm_link *l, int64_t now, int32_t gap_ms)
{
	struct radiant_act_p70 r = {
		.command_type = 1u,
		.serial = 0xFFFFu,
		.descriptor_1 = 0xFFu,
		.descriptor_2 = 0xFFu,
		.page = RADIANT_ACT_PAGE_DISCOVERY,
		.times = 2u,
	};
	uint8_t frame[8];

	if (l->asked_session_t != 0 && now - l->asked_session_t < gap_ms) {
		return false;
	}
	for (uint8_t k = 0; k < l->q_n; k++) {
		if (l->q[(l->q_head + k) % RM_QUEUE].kind == RM_ITEM_FRAME) {
			return false; /* it still tries */
		}
	}
	if (radiant_act_p70_encode(&r, frame) != 0 ||
	    enqueue(l, RM_ITEM_FRAME, frame, 8u, 0u, now) != 0) {
		return false;
	}
	l->asked_session_t = now;
	l->n.session_asks++;
	return true;
}

/* How long an answer may take: the component answers an input in its next
 * message, and an answer nobody took once more. */
static int32_t unheard_wait_ms(const struct rm_link *l)
{
	int32_t two;

	if (l->p.period == RADIANT_ACT_PERIOD_STANDBY) {
		return UNHEARD_WAIT_MS; /* 120 slots a second while it is awake */
	}
	two = (int32_t)(2u * l->p.period * 1000u / 32768u) + 100;
	return two > UNHEARD_WAIT_MS ? two : UNHEARD_WAIT_MS;
}

/* A page 35 frame has no session byte: a component that restarted cannot
 * verify it and says nothing (actuator 14.4), while its radio acknowledges
 * it. So an input delivered and not answered in time asks for page 48. It
 * only asks: the input is not sent again, whatever page 48 says (owner
 * ruling 23), and page 48 is taken as any other is. */
static void ask_unheard(struct rm_link *l, int64_t now)
{
	if (l->state != RM_READY) {
		l->unheard = false; /* a join refused: the channel may close */
		return;
	}
	if (!l->unheard || now - l->unheard_t < unheard_wait_ms(l)) {
		return;
	}
	if (!l->ctl.have_session || now - l->unheard_t >= UNHEARD_MAX_MS ||
	    (l->unheard_asks >= UNHEARD_ASKS &&
	     now - l->asked_session_t >= UNHEARD_GAP_MS)) {
		l->unheard = false; /* the next input tries again */
		return;
	}
	if (l->unheard_asks < UNHEARD_ASKS && ask_session(l, now, UNHEARD_GAP_MS)) {
		if (l->unheard_asks++ == 0u) {
			l->n.unheard++;
		}
	}
}

static bool release_queued(const struct rm_link *l, const struct rm_await *a)
{
	for (uint8_t k = 0; k < l->q_n; k++) {
		const struct rm_item *it = &l->q[(l->q_head + k) % RM_QUEUE];

		if (it->kind == RM_ITEM_RI && it->action == RADIANT_ACT_ACTION_RELEASED &&
		    it->control == a->control && it->press == a->press) {
			return true;
		}
	}
	return false;
}

/* Presses the radio delivered and nobody answered in time. An answer to another input
 * does not help them: the acknowledgement may have been another lever's. */
static void await_tick(struct rm_link *l, int64_t now)
{
	for (uint8_t k = 0; k < l->await_n;) {
		const struct rm_await *a = &l->await[k];

		if ((uint32_t)now - a->t < (uint32_t)unheard_wait_ms(l) || release_queued(l, a)) {
			k++;
		} else {
			await_end(l, k, PRESS_UNCONFIRMED, true);
		}
	}
}

bool rm_link_take_failed(struct rm_link *l)
{
	bool failed = l->press_failed;

	l->press_failed = false;
	return failed;
}

static void join_step(struct rm_link *l, int64_t now)
{
	uint8_t body[8];
	size_t len;
	uint8_t step;

	if (l->step_out && l->state == RM_JOINING) {
		/* step_t: since the radio delivered it */
		if (command_queued(l, l->step_counter) || now - l->step_t < unheard_wait_ms(l)) {
			return;
		}
		if (repeat_command(l, now, l->step_counter)) {
			l->n.repeats++;
			l->step_t = now;
			return;
		}
		l->step_out = false; /* no answer in its whole age: a new command */
	} else if (l->step_out) {
		if (now - l->step_t <
		    (l->state == RM_LEAVING ? LEAVE_STEP_MS : STEP_GIVE_UP_MS)) {
			return;
		}
		if (l->state == RM_LEAVING && l->plan[l->plan_i] == STEP_REMOVE &&
		    repeat_command(l, now, l->step_counter)) {
			l->step_t = now;
			(void)ask_session(l, now, UNHEARD_GAP_MS);
			return;
		}
		l->step_out = false; /* no answer in its whole age: ask again */
		if (l->state == RM_LEAVING) {
			/* it may have started again: its new session */
			(void)ask_session(l, now, UNHEARD_GAP_MS);
		}
	}
	if (l->plan_i >= l->plan_n) {
		return;
	}
	if (!l->ctl.have_session) {
		(void)ask_session(l, now, SESSION_ASK_MS);
		return;
	}
	step = l->plan[l->plan_i];
	if (step == STEP_RC) {
		body[0] = RADIANT_ACT_OP_REQUEST_CONTROL;
		/* leaving: no description is worth asking for */
		body[1] = l->state == RM_LEAVING ? 0xFFu : l->revision;
		body[2] = 0xFFu; /* battery unknown */
		body[3] = 0xFFu;
		len = 4u;
#if defined(CONFIG_RADIANT_SEC_X25519)
		if (l->pairer_on) {
			radiant_act_pairer_request_sent(&l->pairer, now, l->ctl.session_id,
							l->ctl.counter);
		}
#endif
	} else if (step == STEP_REMOVE) {
		body[0] = RADIANT_ACT_OP_REMOVE_CONTROLLER;
		body[1] = l->p.slot;
		len = 2u;
	} else {
		len = description(l, step, body);
	}
	if (send_command(l, now, body, len, &l->step_counter) == 0) {
		l->step_out = true;
		l->step_t = now;
	}
}

/* Request Control again, in the background: the component has a new session, or it did
 * not answer the last time and the rider pressed again. Inputs are not held back for it
 * (owner ruling 2026-12-19): the core takes a verified input as opening the slot's
 * control session. */
static void rejoin(struct rm_link *l, int64_t now)
{
	if (l->step_out) {
		drop_command(l, l->step_counter); /* of the session before */
	}
	l->plan[0] = STEP_RC;
	l->plan_n = 1u;
	l->plan_i = 0u;
	l->step_out = false;
	/* a component without this description answers *not configured*: it goes
	 * again, once (16.4) */
	l->described = false;
	if (!l->rejoin) {
		l->rejoin_t = now; /* one more page 48, which anybody can send, is no more time */
	}
	l->rejoin = true;
	l->rejoin_rests = false;
}

/* The component does not answer it. The pairing stays, the channel may close. */
static void rejoin_rests(struct rm_link *l)
{
	if (l->step_out) {
		drop_command(l, l->step_counter);
	}
	l->step_out = false;
	l->rejoin = false;
	l->rejoin_rests = true;
	l->state = RM_READY;    /* from RM_JOINING: the description */
}

static void joined(struct rm_link *l)
{
	bool first = l->p.valid == 0u;

	if (first && l->io.claim != NULL) {
		l->io.claim(l->io.user, &l->p);
	}
	l->state = RM_READY;
	l->p.version = RM_PAIRING_VERSION;
	l->p.valid = 1u;
	if (first && persist(l) != 0) {
		/* it would be gone after a reboot, and the one it replaces, if any,
		 * back: that one stays, and this one goes */
		l->p.valid = 0u;
		l->state = RM_FAILED;
	}
}

static void join_result(struct rm_link *l, uint8_t state, uint8_t reason)
{
	uint8_t step = l->plan[l->plan_i];

	l->step_out = false;
	drop_command(l, l->step_counter);
	if (l->state == RM_LEAVING) {
		if (step == STEP_REMOVE) {
			leave_end(l, state == RADIANT_ACT_COMPLETED ? RM_LEFT_FREED
								    : RM_LEFT_REFUSED);
		} else if (state == RADIANT_ACT_COMPLETED) {
			l->plan_i++;
		} else {
			leave_end(l, RM_LEFT_REFUSED);
		}
		return;
	}
	if (step == STEP_RC) {
#if defined(CONFIG_RADIANT_SEC_X25519)
		if (!l->first_rc_answered && l->pairer_on) {
			/* Any verified answer confirms the slot (28.1.6). */
			radiant_act_pairer_answered(&l->pairer, true);
		}
#endif
		l->first_rc_answered = true;
	}
	if (state == RADIANT_ACT_EXPIRED) {
		return; /* it came too late and did not run: the step again */
	}
	if (step == STEP_RC) {
		if (state == RADIANT_ACT_COMPLETED) {
			l->rejoin = false;
			joined(l);
		} else if (reason == RADIANT_ACT_R_NOT_CONFIGURED && !l->described) {
			plan_description(l);
			if (l->rejoin) {
				l->rejoin = false;
				l->state = RM_JOINING; /* the description first */
			}
		} else {
			l->rejoin = false;
			l->state = RM_FAILED;
		}
		return;
	}
	if (state == RADIANT_ACT_COMPLETED) {
		l->plan_i++;
	} else {
		l->state = RM_FAILED;
	}
}

/* ── Pairing ────────────────────────────────────────────────────────────── */

#if defined(CONFIG_RADIANT_SEC_X25519)

static void keep_root(void *user, const struct radiant_act_root *root)
{
	struct rm_link *l = user;

	l->p.has_root = root->have;
	l->p.w = root->w;
	l->p.generation = root->generation;
	memcpy(l->p.k_bcast, root->k_bcast, sizeof(l->p.k_bcast));
	if (l->p.valid) {
		(void)persist(l);
	}
}

int rm_link_pair(struct rm_link *l, int64_t now, uint8_t window, uint8_t kind,
		 const uint8_t scalar[32], uint8_t device_type, uint16_t period)
{
	const struct radiant_act_pairer_io pio = { .user = l, .persist_root = keep_root };
	int rc;

	rm_link_forget(l);
	rc = radiant_act_pairer_init(&l->pairer, now, window, kind, scalar, NULL, &pio);
	if (rc != 0) {
		return rc;
	}
	l->p.device_type = device_type;
	l->p.period = period;
	l->pairer_on = true;
	l->pairer_reply_out = false;
	l->first_rc_answered = false;
	l->described = false;
	l->state = RM_PAIRING;
	return 0;
}

bool rm_link_candidate(struct rm_link *l, int64_t now, uint16_t devnum)
{
	if (!l->pairer_on || l->state != RM_PAIRING) {
		return false;
	}
	if (!radiant_act_pairer_candidate(&l->pairer, now, devnum)) {
		return false;
	}
	l->p.devnum = devnum;
	l->p.have_session = 0u;
	return true;
}

uint16_t rm_link_take_dropped(struct rm_link *l)
{
	uint16_t devnum = l->dropped;

	l->dropped = 0u;
	return devnum;
}

static void pairer_state(struct rm_link *l, int64_t now, enum radiant_act_pair_state st)
{
	if (st == RADIANT_ACT_PAIRER_SEARCHING && l->state == RM_PAIRING &&
	    l->p.devnum != 0u) {
		/* the pairer left its candidate: any device number again, or
		 * the next open would look for this one by its number */
		l->dropped = l->p.devnum;
		l->p.devnum = 0u;
		l->p.have_session = 0u;
		return;
	}
	if (st == RADIANT_ACT_PAIRER_FAILED || st == RADIANT_ACT_PAIRER_TABLE_FULL) {
		if (l->state == RM_PAIRING || l->state == RM_JOINING) {
			l->state = RM_FAILED;
		}
		l->pairer_on = false;
		return;
	}
	if (st == RADIANT_ACT_PAIRER_CONFIRMING && l->state == RM_PAIRING) {
		memcpy(l->p.k_slot, l->pairer.k_slot, sizeof(l->p.k_slot));
		l->p.slot = l->pairer.slot;
		l->p.counter_end = 0u;
		ctl_start(l);
		l->plan[0] = STEP_RC;
		l->plan_n = 1u;
		l->plan_i = 0u;
		l->step_out = false;
		l->join_t = now;
		l->state = RM_JOINING;
	}
}

#endif /* CONFIG_RADIANT_SEC_X25519 */

/* ── Hearing the component ──────────────────────────────────────────────── */

void rm_link_hear(struct rm_link *l, int64_t now, uint16_t devnum,
		  const uint8_t *data, size_t len)
{
	struct rm_remake remake[RM_QUEUE];
	uint8_t n_remake = 0u;
	uint32_t counter;

	if (len < 8u || (l->p.devnum != 0u && devnum != l->p.devnum)) {
		return;
	}
	if (data[0] == RADIANT_ACT_PAGE_DISCOVERY && len == 8u) {
		struct radiant_act_p48 p48;
		bool ok = radiant_act_p48_decode(data, &p48) == 0;

		if (ok) {
			l->unheard = false; /* what was asked for is here */
		}
		if (ok &&
		    (!l->p.have_session || p48.session_id != l->p.session_id)) {
			l->p.have_session = 1u;
			l->p.session_id = p48.session_id;
			n_remake = drop_old_session(l, remake);
			known_from_here(l, remake, n_remake);
			if (l->state == RM_JOINING) {
				/* It started again, or this is its first page 48:
				 * from the beginning, the description too. */
				if (l->step_out) {
					drop_command(l, l->step_counter);
				}
				l->plan[0] = STEP_RC;
				l->plan_n = 1u;
				l->plan_i = 0u;
				l->step_out = false;
				l->described = false;
			} else if (l->state == RM_READY) {
				rejoin(l, now); /* it has no control session for this slot */
			} else if (l->state == RM_LEAVING) {
				l->plan_i = 0u; /* Request Control again */
				l->step_out = false;
			}
		}
	}
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (l->pairer_on && len == 8u) {
		pairer_state(l, now, radiant_act_pairer_hear(&l->pairer, now, devnum, data));
	}
#endif
	l->slow = now - l->hear_t >= RETRY_SLOW_MS;
	l->hear_t = now;
	if (l->ctl_ready && radiant_act_ctl_hear(&l->ctl, now, data, len, &counter) == 1) {
		uint8_t state = RADIANT_ACT_STATE_NONE;
		uint8_t reason = 0u;

		(void)radiant_act_ctl_result(&l->ctl, counter, &state, &reason);
		l->n.results++;
		l->unheard = false; /* it verifies what this session seals */
		/* Stored now, not at page 48: anybody can send one of those, and each
		 * would cost a flash write. */
		if (l->p.valid && (l->stored_have != l->p.have_session ||
				   l->stored_session != l->p.session_id)) {
			(void)persist(l);
		}
		answer(l, counter, state, reason);
		l->last_state = state;
		l->last_reason = reason;
		if (state != RADIANT_ACT_COMPLETED) {
			l->n.refused++;
		}
		if ((l->state == RM_JOINING || l->state == RM_LEAVING || l->rejoin) &&
		    l->step_out &&
		    counter == l->step_counter) {
			join_result(l, state, reason);
		}
	}
	if (n_remake != 0u) {
		remake_after(l, remake, n_remake); /* under the new id, or expired */
	}
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (l->pairer_on && !l->pairer_reply_out) {
		uint8_t frame[8];

		/* The pairer's next page 61 frame, for the reply slot of the
		 * message just heard. */
		if (radiant_act_pairer_next_reply(&l->pairer, frame) &&
		    enqueue(l, RM_ITEM_PAIR, frame, 8u, 0u, now) == 0) {
			l->pairer_reply_out = true;
		}
	}
#endif
	if (len == 8u) {
		beacon(l); /* a tagged answer is a burst: no reply slot */
	}
	pump(l, now);
}

/* The end of command `counter` is known: its acknowledgement alone was lost. */
static bool answered(const struct rm_link *l, uint32_t counter)
{
	uint8_t state;

	return radiant_act_ctl_result(&l->ctl, counter, &state, NULL) &&
	       radiant_act_state_terminal(state);
}

void rm_link_sent(struct rm_link *l, int64_t now, bool ok)
{
	struct rm_item *it = head(l);
	bool way;

	if (!l->busy || it == NULL) {
		return;
	}
	l->busy = false;
	if (ok) {
		l->n.frames++;
	} else {
		l->n.failed++;
	}
	switch (it->kind) {
	case RM_ITEM_PAIR:
#if defined(CONFIG_RADIANT_SEC_X25519)
		radiant_act_pairer_acked(&l->pairer, now, ok);
		l->pairer_reply_out = false;
#endif
		pop(l);
		break;
	case RM_ITEM_RI:
		if (ok) {
			delivered(l, it, now);
			if (!l->unheard && l->ctl.have_session &&
			    it->session == l->ctl.session_id) {
				l->unheard = true;
				l->unheard_t = now;
				l->unheard_asks = 0u;
			}
			way = it->action == RADIANT_ACT_ACTION_PRESSED && it->tries != 0u &&
			      l->slow && l->p.period == RADIANT_ACT_PERIOD_STANDBY;
			pop(l);
			if (way) {
				give_way(l);
			}
		} else if (l->state == RM_LEAVING) {
			pop(l); /* an input of a pairing that goes */
		} else if (it->settled) {
			pop(l); /* answered: its acknowledgement alone was lost */
		} else if (!l->no_slot) {
			retry_later(l, it);
		}
		/* The same counter goes again with its age so far, or
		 * expires, as pump() decides: a repeat by counter is answered,
		 * never run twice */
		break;
	case RM_ITEM_COMMAND:
		if (ok && l->step_out && it->counter == l->step_counter &&
		    l->state == RM_JOINING) {
			l->step_t = now;
		}
		if (ok || answered(l, it->counter)) {
			pop(l);
		} else if (l->p.valid != 0u) {
			/* After a restart of the component every lever asks for its
			 * control session again, and two of them at the same beacon. */
			retry_later(l, it);
		}
		break;
	case RM_ITEM_FRAME:
	default:
		if (!ok && l->p.valid != 0u) {
			if (!l->no_slot) {
				retry_later(l, it);
			}
			break;
		}
		if (!ok && (l->state == RM_PAIRING || l->state == RM_JOINING)) {
			l->asked_session_t = now - (SESSION_ASK_MS - UNHEARD_RETRY_MS);
		}
		pop(l);
		break;
	}
	pump(l, now);
}

/* ── Inputs ─────────────────────────────────────────────────────────────── */

/* `press`: the press id, the control's newest but for a remade gesture. */
static int send_ri(struct rm_link *l, int64_t now, uint8_t i, uint8_t action, uint8_t press,
		   uint32_t age_ms)
{
	uint8_t frame[8];
	uint32_t counter;
	int rc = radiant_act_ctl_ri(&l->ctl, now, l->controls[i].id, action, press,
				    age_ms, frame, &counter);

	if (rc == 0) {
		rc = enqueue(l, RM_ITEM_RI, frame, 8u, counter, now);
	}
	if (rc == 0 && action == RADIANT_ACT_ACTION_PRESSED && press == l->press_id[i]) {
		l->press_sid[i] = l->ctl.session_id;
	}
	if (rc == 0) {
		struct rm_item *it = &l->q[(l->q_head + l->q_n - 1u) % RM_QUEUE];

		it->control = i;
		it->action = action;
		it->press = press;
		it->age_ms = age_ms;
		it->session = l->ctl.session_id;
		if (action == RADIANT_ACT_ACTION_RELEASED && press == l->press_id[i]) {
			l->release_n[i] = counter;
		}
	}
	return rc;
}

/* What drop_old_session() kept, made again under the new id in its order,
 * each with its own press id, age and queue time: a new input that never
 * went, so pump() still expires it at its maximum age. */
static void remake_after(struct rm_link *l, struct rm_remake *remake, uint8_t n)
{
	for (uint8_t k = 0; k < n; k++) {
		uint8_t i = remake[k].control;

		if (remake[k].skip) {
			continue; /* its *pressed* did not go: nor does this */
		}
		if (!l->ctl_ready || !l->ctl.have_session ||
		    send_ri(l, l->hear_t, i, remake[k].action, remake[k].press,
			    remake[k].age_ms) != 0) {
			if (remake[k].action == RADIANT_ACT_ACTION_PRESSED) {
				l->n.given_up++;
				l->press_failed = true;
				for (uint8_t j = (uint8_t)(k + 1u); j < n; j++) {
					if (remake[j].control == i &&
					    remake[j].press == remake[k].press) {
						remake[j].skip = true;
					}
				}
				if (l->press_id[i] == remake[k].press) {
					l->down[i] = false; /* no *held* may follow it */
				}
			}
			l->n.expired++;
			continue;
		}
		l->q[(l->q_head + l->q_n - 1u) % RM_QUEUE].t0 = remake[k].t0;
	}
}

int rm_link_input(struct rm_link *l, int64_t now, uint8_t index, bool pressed)
{
	uint32_t age_ms;
	int rc;

	if (index >= l->ncontrols) {
		return -EINVAL;
	}
	if (!pressed) {
		if (!l->down[index]) {
			return 0;
		}
		/* The control is up whatever the link can do: no keep-alive
		 * may go for it once the link is back. */
		l->down[index] = false;
		drop_held(l, index);
	}
	if (l->state != RM_READY || !l->ctl_ready) {
		/* Paired, and the component wants the description again or refused it:
		 * the rider is told. Without a pairing (none, a new one under way or
		 * failed, one that leaves) there is no component to press for. */
		if (pressed && l->p.valid != 0u) {
			l->n.presses++;
			l->n.given_up++;
			l->press_failed = true;
		}
		return -ENOTCONN;
	}
	if (pressed) {
		l->press_id[index]++;
		l->confirmed[index] = false;
		l->release_n[index] = 0u;
		if ((uint8_t)(l->press_id[index] - l->known[index]) > RM_KNOWN_FAR) {
			l->known[index] = (uint8_t)(l->press_id[index] - RM_KNOWN_FAR);
		}
		l->down[index] = true;
		l->press_t0[index] = now;
		l->held_t[index] = now;
		l->n.presses++;
		if (l->rejoin_rests) {
			rejoin(l, now);
		}
	}
	if (!l->ctl.have_session) {
		/* Not sent: no *held* or *released* may follow it. */
		l->down[index] = false;
		if (pressed) {
			l->n.given_up++;
			l->press_failed = true;
		}
		(void)ask_session(l, now, SESSION_ASK_MS);
		pump(l, now);
		return -EAGAIN;
	}
	if (!pressed && l->press_sid[index] != l->ctl.session_id) {
		/* Its *pressed* went under a session that has since changed:
		 * it may have run before the restart. A lone *released* would
		 * run in the new session as a short press (16.2), so nothing
		 * goes (owner ruling 23, 2026-12-19). */
		pump(l, now);
		return 0;
	}
	age_ms = (uint32_t)(now - l->press_t0[index]); /* 0 for the press itself */
	if (age_ms == RM_INPUT_MAX_AGE_MS) {
		age_ms++; /* the press may just have been given up: no tap (expire_head()) */
	}
	rc = send_ri(l, now, index, pressed ? 1u : 0u, l->press_id[index], age_ms);
	if (rc != 0 && pressed) {
		/* not queued: no *held* may follow it (rm_multi routes no
		 * release to a refused press) */
		l->down[index] = false;
		l->n.given_up++;
		l->press_failed = true;
	}
	pump(l, now);
	return rc;
}

/* A control held for hold_max_ms: something presses it in a bag, and the *held* would keep
 * both radios on. It counts as up from here, so nothing goes for it until its next press.
 * The component ends the gesture three intervals after the last *held* (16.2). It gets no
 * *released*: that would run the short press of a control that waits for a double press. */
static void end_stuck(struct rm_link *l, int64_t now)
{
	for (uint8_t i = 0; i < l->ncontrols; i++) {
		if (l->down[i] && now - l->press_t0[i] >= (int64_t)l->hold_max_ms) {
			l->down[i] = false;
			drop_held(l, i);
		}
	}
}

void rm_link_tick(struct rm_link *l, int64_t now)
{
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (l->pairer_on) {
		uint32_t period_ms = (uint32_t)l->p.period * 1000u / 32768u;

		pairer_state(l, now, radiant_act_pairer_tick(&l->pairer, now));
		if (l->pairer_on && l->pairer.state == RADIANT_ACT_PAIRER_RESULT &&
		    !l->p.have_session) {
			/* the join needs page 48, and the component collects for
			 * 1 s now (28.1.6): it is here when the slot is */
			(void)ask_session(l, now, SESSION_ASK_MS);
		}
		if (l->pairer_on && l->ctl_ready &&
		    radiant_act_pairer_needs_root(&l->pairer, now, period_ms ? period_ms : 250u)) {
			static const uint8_t rc_body[4] = {
				RADIANT_ACT_OP_REQUEST_CONTROL, 0xFFu, 0xFFu, 0xFFu,
			};
			uint32_t counter;

			radiant_act_pairer_request_sent(&l->pairer, now, l->ctl.session_id,
							l->ctl.counter);
			(void)send_command(l, now, rc_body, sizeof(rc_body), &counter);
		}
		/* Done once joined with the root, or joined without X_AUTH. */
		if (l->pairer.state == RADIANT_ACT_PAIRER_JOINED && l->state == RM_READY &&
		    (!l->pairer.x_auth || l->pairer.root.have)) {
			l->pairer_on = false;
		}
	}
#endif
	blank_again(l, now);
	end_stuck(l, now);
	if (l->state == RM_LEAVING && now - l->leave_t >= RM_LEAVE_MS) {
		leave_end(l, RM_LEFT_UNHEARD);
	}
	if (l->state == RM_JOINING && l->p.valid == 0u && now - l->join_t >= RM_JOIN_MS) {
		l->state = RM_FAILED; /* confirmed, and then no answer any more */
	}
	if ((l->rejoin || (l->state == RM_JOINING && l->p.valid != 0u)) &&
	    now - l->rejoin_t >= RM_REJOIN_MS) {
		rejoin_rests(l);
	}
	if (l->state == RM_JOINING || l->state == RM_LEAVING ||
	    (l->state == RM_READY && l->rejoin)) {
		join_step(l, now);
	}
	if (l->state == RM_READY) {
		for (uint8_t i = 0; i < l->ncontrols; i++) {
			if (l->down[i] && now - l->held_t[i] >= (int64_t)l->keepalive_ms) {
				l->held_t[i] = now;
				if (l->ctl.have_session && !held_queued(l, i)) {
					(void)send_ri(l, now, i, 2u, l->press_id[i], 0u);
				}
			}
		}
		if (!l->ctl.have_session && (l->q_n != 0u || rm_link_busy(l))) {
			(void)ask_session(l, now, SESSION_ASK_MS);
		}
	}
	ask_unheard(l, now);
	await_tick(l, now);
	pump(l, now);
}

bool rm_link_busy(const struct rm_link *l)
{
	if (l->state == RM_PAIRING || l->state == RM_JOINING || l->state == RM_LEAVING ||
	    l->rejoin || l->q_n != 0u || l->busy || l->unheard || l->await_n != 0u) {
		return true;
	}
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (l->pairer_on) {
		return true; /* joined, still collecting the root */
	}
#endif
	for (uint8_t i = 0; i < l->ncontrols; i++) {
		if (l->down[i]) {
			return true;
		}
	}
	return false;
}

bool rm_link_idle(const struct rm_link *l)
{
	return !rm_link_busy(l) && (l->blank_tries == 0u || l->p.valid != 0u);
}
