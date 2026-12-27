/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_ble.c - see rm_ble.h.
 *
 * Provenance: this project's own specification (docs/radiant-dual-radio.md
 * 5.4/5.5, docs/radiant-actuator.md 15, 16, 23); no ANT+ or Bluetooth SIG
 * profile document was read for it.
 */
#include <errno.h>
#include <string.h>

#include "rm_ble.h"

#define STEP_RC 0xFFu

static int persist(struct rm_ble *b)
{
	int rc = b->io.persist != NULL ? b->io.persist(b->io.user, &b->r) : 0;

	if (rc == 0) {
		b->store_tries = 0u;
	}
	return rc;
}

size_t rm_ble_input_body(uint8_t seq, const struct rm_control *c, uint8_t action,
			 uint8_t press_id, uint32_t age_ms, uint8_t out[RM_BLE_BODY])
{
	uint32_t age = age_ms / 10u;

	memset(out, 0xFF, RM_BLE_BODY);
	out[0] = RADIANT_ACT_OP_INPUT;
	out[1] = seq;
	out[2] = c->id;
	out[3] = c->function;
	out[4] = action;
	out[5] = press_id;
	out[6] = (uint8_t)(age > 0xFCu ? 0xFCu : age);
	return 7u;
}

/* ── The queue ──────────────────────────────────────────────────────────── */

static struct rm_ble_item *head(struct rm_ble *b)
{
	return b->q_n != 0u ? &b->q[b->q_head] : NULL;
}

static void pop(struct rm_ble *b)
{
	if (b->q_n != 0u) {
		b->q_head = (uint8_t)((b->q_head + 1u) % RM_BLE_QUEUE);
		b->q_n--;
	}
	b->out = false;
}

static struct rm_ble_item *enqueue(struct rm_ble *b, const uint8_t *body, size_t len,
				   int64_t now)
{
	struct rm_ble_item *it;

	if (b->q_n == RM_BLE_QUEUE) {
		b->n.dropped++;
		return NULL;
	}
	it = &b->q[(b->q_head + b->q_n) % RM_BLE_QUEUE];
	memset(it, 0, sizeof(*it));
	it->len = (uint8_t)len;
	memcpy(it->body, body, len);
	it->t0 = now;
	b->q_n++;
	return it;
}

/* The head has a write in flight whose answer is its own (the writes in
 * flight, below: the live ones are always the head's), even when `out` was
 * cleared for a resend the stack refused. */
static bool head_live(const struct rm_ble *b)
{
	for (uint8_t i = 0; i < b->fl_n; i++) {
		if (!b->fl_stale[i]) {
			return true;
		}
	}
	return false;
}

/* Drop the items `drop` says, the outstanding one never. Returns how many
 * went. */
static uint8_t filter(struct rm_ble *b,
		      bool (*drop)(const struct rm_ble *, const struct rm_ble_item *, uint16_t),
		      uint16_t arg)
{
	struct rm_ble_item keep[RM_BLE_QUEUE];
	uint8_t n = 0u;
	uint8_t dropped;
	bool keep_head = b->out || head_live(b);

	for (uint8_t k = 0; k < b->q_n; k++) {
		const struct rm_ble_item *it = &b->q[(b->q_head + k) % RM_BLE_QUEUE];

		if (!(k == 0u && keep_head) && drop(b, it, arg)) {
			continue;
		}
		keep[n++] = *it;
	}
	dropped = (uint8_t)(b->q_n - n);
	memcpy(b->q, keep, sizeof(keep[0]) * n);
	b->q_head = 0u;
	b->q_n = n;
	return dropped;
}

static bool is_held_of(const struct rm_ble *b, const struct rm_ble_item *it,
		       uint16_t control)
{
	(void)b;
	return it->input && it->action == 2u && it->control == control;
}

static bool is_held(const struct rm_ble *b, const struct rm_ble_item *it, uint16_t unused)
{
	(void)b;
	(void)unused;
	return it->input && it->action == 2u;
}

static bool is_join(const struct rm_ble *b, const struct rm_ble_item *it, uint16_t unused)
{
	(void)b;
	(void)unused;
	return !it->input;
}

/* `arg`: the control index | the press id << 8. */
static bool is_press_of(const struct rm_ble *b, const struct rm_ble_item *it, uint16_t arg)
{
	(void)b;
	return it->input && it->control == (uint8_t)arg && it->press == (uint8_t)(arg >> 8);
}

static bool held_queued(const struct rm_ble *b, uint8_t control)
{
	for (uint8_t k = 0; k < b->q_n; k++) {
		if (is_held_of(b, &b->q[(b->q_head + k) % RM_BLE_QUEUE], control)) {
			return true;
		}
	}
	return false;
}

/* A *released* or *held* whose *pressed* is not queued unwritten: that
 * press was written (answered or not) or given up. */
static bool is_orphan(const struct rm_ble *b, const struct rm_ble_item *it, uint16_t unused)
{
	(void)unused;
	if (!it->input || it->action == 1u) {
		return false;
	}
	for (uint8_t k = 0; k < b->q_n; k++) {
		const struct rm_ble_item *p = &b->q[(b->q_head + k) % RM_BLE_QUEUE];

		if (p->input && p->action == 1u && !p->sent && p->control == it->control &&
		    p->press == it->press) {
			return false;
		}
	}
	return true;
}

/* ── Writes in flight ───────────────────────────────────────────────────── *
 *
 * The Control Point response names the opcode, not the request sequence,
 * and the responses come in the order of the writes. Each write accepted is
 * kept here with its opcode until its response; the head's own are live,
 * those of an item retired, missed or given up are stale. A response goes
 * to the oldest write of its opcode (older ones of another opcode lost
 * theirs); a stale one is drained, never taken for the head's. The next
 * write does not wait for a stale one (owner ruling 28: one miss does not
 * stop the lever): a late answer still comes first, in order, and is
 * drained. An answer that never comes leaves the next write's own answer
 * drained in its place; that write then misses too, and two misses in a
 * row reset the link (rm_ble_tick), which ends the skew. So a drained
 * answer clears the miss count only when no live write of its opcode is in
 * flight behind it: then it can be nothing else. Only a full list makes
 * the head wait; not freed in RM_RETRY_MS, the link is reset. */

static void flight_drop_front(struct rm_ble *b)
{
	memmove(&b->fl_op[0], &b->fl_op[1], (size_t)(b->fl_n - 1u));
	memmove(&b->fl_stale[0], &b->fl_stale[1], (size_t)(b->fl_n - 1u) * sizeof(bool));
	b->fl_n--;
}

/* The head is retired or given up: its writes still in flight are stale. */
static void flight_retire_head(struct rm_ble *b)
{
	for (uint8_t i = 0; i < b->fl_n; i++) {
		b->fl_stale[i] = true;
	}
}

static bool flight_full(const struct rm_ble *b)
{
	return b->fl_n == RM_BLE_FLIGHT;
}

/* A live write of `opcode` is in flight (it may be the one answered). */
static bool flight_live_of(const struct rm_ble *b, uint8_t opcode)
{
	for (uint8_t i = 0; i < b->fl_n; i++) {
		if (!b->fl_stale[i] && b->fl_op[i] == opcode) {
			return true;
		}
	}
	return false;
}

static void reserve(struct rm_ble *b, const struct rm_ble_item *it);

static void flight_clear(struct rm_ble *b)
{
	b->fl_n = 0u;
	b->gated = false;
}

/* ── A press that failed ────────────────────────────────────────────────── */

enum press_end {
	PRESS_OPEN = 0,
	PRESS_TAKEN,            /* answered, and not refused */
	PRESS_SHOWN,
};

/* Press `press` of `control` did not run, or nobody knows. Shown once. */
static void press_fails(struct rm_ble *b, uint8_t control, uint8_t press)
{
	if (b->press_id[control] == press) {
		if (b->press_state[control] == PRESS_SHOWN) {
			return;
		}
		b->press_state[control] = PRESS_SHOWN;
	}
	b->press_failed = true;
}

static void item_fails(struct rm_ble *b, const struct rm_ble_item *it)
{
	if (it->input && it->action == RADIANT_ACT_ACTION_PRESSED) {
		press_fails(b, it->control, it->press);
	}
}

/* An input was refused. Its *released* counts if the *pressed* was not taken, and
 * *expired* always: the component took the press, waited, and ran nothing (shifting 3.4
 * rule 5). */
static void refused(struct rm_ble *b, uint8_t control, uint8_t action, uint8_t press,
		    bool expired)
{
	bool taken = b->press_id[control] == press && b->press_state[control] == PRESS_TAKEN;

	if (action == RADIANT_ACT_ACTION_PRESSED ||
	    (action == RADIANT_ACT_ACTION_RELEASED && (expired || !taken))) {
		press_fails(b, control, press);
	}
}

static void input_answered(struct rm_ble *b, const struct rm_ble_item *it, uint8_t result)
{
	b->why = false;
	if (result == RADIANT_ACT_CP_FAILED) {
		b->why = true;
		b->why_control = it->control;
		b->why_action = it->action;
		b->why_press = it->press;
	} else if (result != RADIANT_ACT_CP_SUCCESS) {
		refused(b, it->control, it->action, it->press, false);
	} else if (it->action == RADIANT_ACT_ACTION_PRESSED &&
		   it->press == b->press_id[it->control]) {
		b->press_state[it->control] = PRESS_TAKEN;
	}
}

void rm_ble_status(struct rm_ble *b, const uint8_t *v, size_t len)
{
	uint8_t state;

	/* a procedure record: 1, slot, id (2), opcode, state, reason, ... */
	if (v == NULL || len < 7u || v[0] != 1u || v[4] != RADIANT_ACT_OP_INPUT || !b->why) {
		return;
	}
	state = v[5];
	if (state <= RADIANT_ACT_COMPLETED) {
		return;
	}
	b->why = false;
	if (state == RADIANT_ACT_BLOCKED && v[6] == RADIANT_ACT_R_AT_LIMIT) {
		return;
	}
	refused(b, b->why_control, b->why_action, b->why_press, state == RADIANT_ACT_EXPIRED);
}

bool rm_ble_take_failed(struct rm_ble *b)
{
	bool failed = b->press_failed;

	b->press_failed = false;
	return failed;
}

/* The head input gives up past its age. A press never written cannot have
 * been seen, so nothing of it may follow (a lone *released* would run as a
 * short press, late); a press that was written keeps its release. */
static void expire_head(struct rm_ble *b)
{
	struct rm_ble_item *it = head(b);
	uint8_t control = it->control;
	uint8_t press = it->press;
	bool unseen_press = !it->sent && it->action == 1u;

	item_fails(b, it);
	b->n.expired++;
	flight_retire_head(b);
	pop(b);
	if (unseen_press) {
		b->n.expired += filter(b, is_press_of, (uint16_t)(control | (press << 8)));
		if (b->press_id[control] == press) {
			b->down[control] = false;
			/* never written, nothing of it left: its id is unused, and
			 * the next press takes it (offline taps do not run the ids
			 * ahead of the component's newest) */
			b->press_id[control] = (uint8_t)(press - 1u);
		}
	}
}

/* How long an input may wait for its write. A *released* that reaches the head has
 * waited for its *pressed*, which was written (one that was not takes it along,
 * expire_head()): the component may hold that press open, so its end goes even late,
 * and its press age says how late (send_head()). The time is what a full queue can
 * take, so that a write the stack keeps refusing has an end. */
static int64_t max_wait(const struct rm_ble_item *it)
{
	return RM_INPUT_MAX_AGE_MS +
	       (it->action == RADIANT_ACT_ACTION_RELEASED ? (int64_t)RM_BLE_QUEUE * RM_RETRY_MS
							  : 0);
}

/* Every input at the head past its age. */
static void expire_old(struct rm_ble *b, int64_t now)
{
	struct rm_ble_item *it;

	while ((it = head(b)) != NULL && it->input && now - it->t0 >= max_wait(it)) {
		expire_head(b);
	}
}

/* The head INPUT was written and never answered: it may have run with its
 * answer lost, so it is never written again (owner ruling 23); the rider
 * taps again. A *pressed*: no *held* follows it (shifting 3.4 rule 3, a
 * held only after an answered pressed), held_t parked until the next press
 * of the control; its *released* still goes on this link. */
static void drop_unknown(struct rm_ble *b)
{
	struct rm_ble_item *it = head(b);
	uint8_t control = it->control;
	uint8_t press = it->press;
	bool pressed = it->action == 1u;

	item_fails(b, it);
	b->n.unknown++;
	flight_retire_head(b);
	pop(b);
	if (pressed && b->press_id[control] == press) {
		(void)filter(b, is_held_of, control);
		b->held_t[control] = INT64_MAX;
	}
}

static void reset_link(struct rm_ble *b, int64_t now)
{
	b->n.resets++;
	b->out = false;
	b->resetting = true;
	b->reset_t = now;
	b->io.disconnect(b->io.user);
}

static bool down_any(const struct rm_ble *b)
{
	for (uint8_t i = 0; i < b->ncontrols; i++) {
		if (b->down[i]) {
			return true;
		}
	}
	return false;
}

/* The common write boundary: an input past its age is given up here, never
 * written, whatever asked for the write (an input, the tick, a response
 * that ended the join or the item before). */
static void send_head(struct rm_ble *b, int64_t now)
{
	struct rm_ble_item *it;
	uint8_t body[RM_BLE_BODY];

	expire_old(b, now);
	it = head(b);
	if (it == NULL || b->resetting || flight_full(b)) {
		return;
	}
	memcpy(body, it->body, sizeof(body));
	if (it->input) {
		reserve(b, it);
		if (it->action == RADIANT_ACT_ACTION_RELEASED) {
			/* the time since the press began, the wait here included. From
			 * the maximum age on it reads past it: the press may have been
			 * shown as failed, so its *released* must not run as the tap
			 * (shifting 3.4 rule 5) */
			int64_t age = 10 * (int64_t)it->body[6] + (now - it->t0);

			if (age >= RM_INPUT_MAX_AGE_MS) {
				age += 10;
			}
			body[6] = (uint8_t)(age / 10 > 0xFC ? 0xFC : age / 10);
		}
	}
	if (b->io.write_cp(b->io.user, body, it->len) == 0) {
		b->out = true;
		b->out_t = now;
		b->n.writes++;
		it->sent = true;
		b->fl_op[b->fl_n] = it->body[0];
		b->fl_stale[b->fl_n] = false;
		b->fl_n++;
	}
}

/* Join items go only while joining, inputs only when ready; the join's
 * items sit at the queue's head (queued with it empty of writes). */
static void pump(struct rm_ble *b, int64_t now)
{
	struct rm_ble_item *it = head(b);

	if (b->out || it == NULL) {
		return;
	}
	if ((b->state == RM_BLE_READY && it->input) ||
	    (b->state == RM_BLE_JOINING && !it->input)) {
		send_head(b, now);
	}
}

/* ── The join ───────────────────────────────────────────────────────────── */

static size_t description(const struct rm_ble *b, uint8_t record, uint8_t body[8])
{
	memset(body, 0xFF, 8);
	body[0] = RADIANT_ACT_OP_DESCRIBE;
	body[1] = record;
	if (record == 0u) {
		body[2] = b->revision;
		body[3] = (uint8_t)((b->ncontrols << 2) | (b->side & 3u));
		body[4] = (uint8_t)b->manufacturer;
		body[5] = (uint8_t)(b->manufacturer >> 8);
		body[6] = (uint8_t)b->model;
		body[7] = (uint8_t)(b->model >> 8);
	} else if (record == 7u) {
		body[2] = (uint8_t)b->identity;
		body[3] = (uint8_t)(b->identity >> 8);
		body[4] = (uint8_t)(b->identity >> 16);
		body[5] = (uint8_t)(b->identity >> 24);
	} else {
		for (uint8_t k = 0; k < 3u; k++) {
			uint8_t c = (uint8_t)(3u * (record - 1u) + k);

			if (c < b->ncontrols) {
				body[2u + 2u * k] = b->controls[c].id;
				body[3u + 2u * k] = b->controls[c].function;
			}
		}
	}
	return 8u;
}

static void plan(struct rm_ble *b, bool describe)
{
	uint8_t records = (uint8_t)((b->ncontrols + 2u) / 3u);

	b->plan_n = 0u;
	if (describe) {
		b->plan[b->plan_n++] = 0u;
		for (uint8_t r = 1; r <= records && b->plan_n < RM_JOIN_STEPS - 2u; r++) {
			b->plan[b->plan_n++] = r;
		}
		b->plan[b->plan_n++] = 7u;
	}
	b->plan[b->plan_n++] = STEP_RC;
	b->plan_i = 0u;
}

/* The join's next step, ahead of any input waiting. */
static void join_next(struct rm_ble *b, int64_t now)
{
	uint8_t body[8];
	size_t len;
	uint8_t step;
	struct rm_ble_item save[RM_BLE_QUEUE];
	uint8_t n;

	if (b->out || b->plan_i >= b->plan_n) {
		return;
	}
	step = b->plan[b->plan_i];
	if (step == STEP_RC) {
		body[0] = RADIANT_ACT_OP_REQUEST_CONTROL;
		body[1] = b->revision;
		body[2] = 0xFFu; /* battery unknown */
		body[3] = 0xFFu;
		len = 4u;
	} else {
		len = description(b, step, body);
	}
	/* full: the oldest input goes, a *pressed* with its *released* (alone it would
	 * run as the tap), so a newest release is kept */
	if (b->q_n == RM_BLE_QUEUE) {
		expire_head(b);
	}
	/* put it at the head: the inputs queued wait for the join */
	n = b->q_n;
	for (uint8_t k = 0; k < n; k++) {
		save[k] = b->q[(b->q_head + k) % RM_BLE_QUEUE];
	}
	b->q_head = 0u;
	b->q_n = 0u;
	(void)enqueue(b, body, len, now);
	for (uint8_t k = 0; k < n; k++) {
		b->q[b->q_n++] = save[k];
	}
	send_head(b, now);
}

static void call_ended(struct rm_ble *b, enum rm_ble_pair_end end)
{
	if (b->pairing) {
		b->pairing = false;
		b->pair_end = end;
	}
}

/* The record names this link's component. False: a new pairing that could not be
 * stored. After a reboot it would be gone, so the old one stays. */
static bool join_stored(struct rm_ble *b)
{
	const struct rm_ble_record was = b->r;

	b->r.version = RM_BLE_RECORD_VERSION;
	b->r.joined = 1u;
	b->r.have_peer = 1u;
	memcpy(b->r.peer, b->peer, sizeof(b->r.peer));
	if (persist(b) != 0 && b->pairing) {
		b->r = was;
		return false;
	}
	return true;
}

static void join_answer(struct rm_ble *b, int64_t now, uint8_t opcode, uint8_t result)
{
	if (opcode == RADIANT_ACT_OP_REQUEST_CONTROL) {
		if (result == RADIANT_ACT_CP_SUCCESS) {
			if (join_stored(b)) {
				/* from here the new one, and only it */
				b->state = RM_BLE_READY;
				call_ended(b, RM_BLE_PAIR_JOINED);
				return;
			}
		} else if (!b->retried_described) {
			/* maybe *not configured*: describe, and ask once more */
			b->retried_described = true;
			plan(b, true);
			join_next(b, now);
			return;
		}
	} else if (result == RADIANT_ACT_CP_SUCCESS) {
		if (b->plan[b->plan_i] == 0u) {
			b->r.described = b->revision;
		}
		b->plan_i++;
		join_next(b, now);
		return;
	}
	/* refused, or not stored: end the link; a new pairing is the rider's remedy */
	call_ended(b, RM_BLE_PAIR_FAILED);
	b->state = RM_BLE_FAILED;
	filter(b, is_join, 0u);
	b->io.disconnect(b->io.user);
}

/* ── Listening ──────────────────────────────────────────────────────────── */

/* Whether an answer is awaited (rm_ble.h). Called at the end of the tick, which the
 * glue runs after every event. */
static void listen_update(struct rm_ble *b, int64_t now)
{
	bool on = b->state == RM_BLE_CONNECTED || b->state == RM_BLE_JOINING ||
		  (b->state == RM_BLE_READY && (b->q_n != 0u || now < b->listen_until));

	if (on == b->listening) {
		return;
	}
	b->listening = on;
	if (b->io.listen != NULL) {
		b->io.listen(b->io.user, on);
	}
}

/* ── Events ─────────────────────────────────────────────────────────────── */

void rm_ble_init(struct rm_ble *b, const struct rm_ble_io *io,
		 const struct rm_control *controls, uint8_t ncontrols, uint8_t revision,
		 uint32_t identity, uint32_t idle_ms, const struct rm_ble_record *record)
{
	memset(b, 0, sizeof(*b));
	b->io = *io;
	b->controls = controls;
	b->ncontrols = ncontrols > RM_CONTROLS_MAX ? RM_CONTROLS_MAX : ncontrols;
	b->revision = revision;
	b->identity = identity;
	b->manufacturer = 255u;
	b->keepalive_ms = 100u;
	b->hold_max_ms = 60000u;
	b->idle_ms = idle_ms;
	b->r.version = RM_BLE_RECORD_VERSION;
	if (record != NULL && record->version == RM_BLE_RECORD_VERSION) {
		b->r = *record;
	}
	/* A restart begins at the reserved ends: nothing below them is known
	 * unused (a sequence the component may still answer as a repeat, a
	 * press id it holds as its newest). */
	b->seq = b->r.seq;
	for (uint8_t i = 0; i < RM_CONTROLS_MAX; i++) {
		b->press_id[i] = (uint8_t)(b->r.press_end[i] - 1u);
	}
}

/* The next request sequence and a control's next press id. Their blocks
 * are reserved in the record at the write (reserve()), not here: an input
 * that never reaches the component (made offline, given up at its age)
 * reserves nothing, so restarts that only ever make such inputs do not
 * move the ends on (review d55671e7 finding 05: two of them, each with one
 * tap that expired, put the next press id 128 past the component's newest,
 * outside its forward window of 1..127, and every press after was
 * ignored). */
static uint8_t next_seq(struct rm_ble *b)
{
	return b->seq++;
}

static void next_press(struct rm_ble *b, uint8_t index)
{
	b->press_id[index] = (uint8_t)(b->press_id[index] + 1u);
}

/* `v` lies in the block below `end`. */
static bool reserved(uint8_t end, uint8_t v, uint8_t block)
{
	uint8_t d = (uint8_t)(end - v);

	return d != 0u && d <= block;
}

/* Before an INPUT is written: its request sequence and press id inside the
 * blocks the record reserves, else a new block from them, stored first. So
 * every value written lies below the stored ends, and a restart, which
 * begins at them, never reuses one; the next press id after any number of
 * restarts is at most RM_BLE_PRESS_BLOCK past the component's newest. One
 * record write per block, as before. A block that cannot be stored is tried
 * again at the next input; this one goes all the same, as the link is
 * encrypted and a rider would else have no lever. */
static void reserve(struct rm_ble *b, const struct rm_ble_item *it)
{
	struct rm_ble_record was = b->r;
	bool dirty = false;

	if (!reserved(b->r.seq, it->body[1], RM_BLE_SEQ_BLOCK)) {
		b->r.seq = (uint8_t)(it->body[1] + RM_BLE_SEQ_BLOCK);
		dirty = true;
	}
	if (it->control < RM_CONTROLS_MAX &&
	    !reserved(b->r.press_end[it->control], it->press, RM_BLE_PRESS_BLOCK)) {
		b->r.press_end[it->control] = (uint8_t)(it->press + RM_BLE_PRESS_BLOCK);
		dirty = true;
	}
	if (dirty && persist(b) != 0) {
		b->r = was;
	}
}

/* The link ends here. The INPUT written on it and unanswered is dropped,
 * never written again (owner ruling 23: it may have run, and the next
 * link's component may not know its request sequence, after a restart).
 * So is every *released* or *held* whose *pressed* is not still queued
 * unwritten: after the next link's Request Control a release of a press
 * written on this one would count as a press of its own (shifting 3.4
 * rule 5). A press never written stays and goes on the next link inside
 * its age. The join's own items go; the next link joins afresh. A held
 * control's keep-alives end with the link. Nothing written on it can be
 * answered any more. After a failed join nothing is kept. */
static void link_ended(struct rm_ble *b)
{
	struct rm_ble_item *it = head(b);

	if (it != NULL && it->input && (b->out || head_live(b))) {
		drop_unknown(b);
	}
	b->out = false;
	flight_clear(b);
	b->misses = 0u;
	b->resetting = false;
	filter(b, is_join, 0u);
	filter(b, is_held, 0u);
	(void)filter(b, is_orphan, 0u);
	memset(b->down, 0, sizeof(b->down));
	b->why = false;
	if (b->state == RM_BLE_FAILED) {
		for (uint8_t k = 0; k < b->q_n; k++) {
			item_fails(b, &b->q[(b->q_head + k) % RM_BLE_QUEUE]);
		}
		b->q_n = 0u;
	}
}

int rm_ble_pair(struct rm_ble *b, int64_t now)
{
	if (b->state == RM_BLE_CONNECTED || b->state == RM_BLE_JOINING ||
	    b->state == RM_BLE_READY) {
		b->io.disconnect(b->io.user);
	}
	if (b->state != RM_BLE_IDLE && b->state != RM_BLE_ADVERTISING) {
		/* the link ends now, as rm_ble_disconnected() ends it: its
		 * disconnection comes while advertising, which only advertises
		 * (a join half done would otherwise stay queued, out of order,
		 * for the next link) */
		link_ended(b);
	}
	b->q_n = 0u;            /* nothing waits for a component that may change */
	memset(b->down, 0, sizeof(b->down));
	b->pairing = true;
	b->pair_end = RM_BLE_PAIR_RUNS;
	b->pair_until = now + RM_BLE_PAIR_MS;
	b->state = RM_BLE_ADVERTISING;
	return b->io.advertise(b->io.user, true);
}

void rm_ble_pair_stop(struct rm_ble *b)
{
	if (!b->pairing) {
		return;
	}
	call_ended(b, RM_BLE_PAIR_NONE);
	if (b->state == RM_BLE_ADVERTISING) {
		b->io.stop_advertising(b->io.user);
		b->state = RM_BLE_IDLE;
	} else {
		b->io.disconnect(b->io.user); /* it ends as a lost link does */
	}
}

void rm_ble_forget(struct rm_ble *b)
{
	if (b->state == RM_BLE_ADVERTISING) {
		b->io.stop_advertising(b->io.user);
	} else if (b->state != RM_BLE_IDLE && b->state != RM_BLE_FAILED) {
		b->io.disconnect(b->io.user);
	}
	b->state = RM_BLE_IDLE;
	call_ended(b, RM_BLE_PAIR_NONE);
	b->q_n = 0u;
	b->out = false;
	memset(b->down, 0, sizeof(b->down));
	b->r.joined = 0u;
	b->r.described = 0u;
	b->r.have_peer = 0u;
	memset(b->r.peer, 0, sizeof(b->r.peer));
	if (persist(b) != 0) {
		b->store_tries = RM_BLANK_TRIES; /* else it is back after a reboot */
		b->store_t = 0;
	}
}

void rm_ble_connected(struct rm_ble *b, int64_t now)
{
	b->state = RM_BLE_CONNECTED;
	b->link_t = now;
	b->n.connects++;
	/* the idle time counts from the link too: a new pairing is not ended
	 * at once for want of an input before it */
	if (b->last_input < now) {
		b->last_input = now;
	}
	b->out = false;
	flight_clear(b); /* a new link: nothing of the old one can answer */
	b->listening = false; /* and it starts with its latency, whatever the old one had */
	b->listen_until = 0;
	b->misses = 0u;
	b->resetting = false;
}

void rm_ble_ready(struct rm_ble *b, int64_t now, bool bonded_now,
		  const uint8_t peer[RM_BLE_PEER_LEN])
{
	if (b->state != RM_BLE_CONNECTED) {
		return;
	}
	memcpy(b->peer, peer, sizeof(b->peer));
	if (b->pairing && !bonded_now) {
		/* a component of an old bond, which connects to this lever
		 * whenever it advertises: the call goes on without it */
		b->io.disconnect(b->io.user);
		return;
	}
	if (!bonded_now && !b->r.joined && !b->pairing) {
		/* a known bond that never joined, outside a pairing: nothing to do */
		b->state = RM_BLE_FAILED;
		b->io.disconnect(b->io.user);
		return;
	}
	b->state = RM_BLE_JOINING;
	/* a new bond, or a description the component may not hold: describe
	 * first, and do not again; else Request Control, describing once if
	 * it fails */
	b->retried_described = bonded_now || b->r.described != b->revision;
	plan(b, b->retried_described);
	join_next(b, now);
}

void rm_ble_written(struct rm_ble *b, int64_t now, bool ok)
{
	if (ok) {
		return; /* the answer is the Control Point response */
	}
	/* refused at the ATT layer, so not run: no response will come for it
	 * (the newest in flight), whether or not its item is still the head
	 * (it may have expired); the item may go again (ruling 23 allows a
	 * press known not to have run) */
	if (b->fl_n != 0u) {
		b->fl_n--;
	}
	if (!b->out) {
		return;
	}
	/* pump() writes it again at the next tick */
	b->out_t = now - RM_RETRY_MS;
	b->out = false;
}

void rm_ble_cp_response(struct rm_ble *b, int64_t now, const uint8_t *v, size_t len)
{
	struct rm_ble_item *it = head(b);
	uint8_t opcode;
	uint8_t result;
	bool stale;

	if (v == NULL || len < 3u || v[0] != RADIANT_ACT_CP_RESPONSE) {
		return;
	}
	opcode = v[1];
	result = v[2];
	/* in the order of the writes: older writes of another opcode lost
	 * their responses */
	while (b->fl_n != 0u && b->fl_op[0] != opcode) {
		flight_drop_front(b);
	}
	if (b->fl_n == 0u) {
		return; /* answers nothing written on this link */
	}
	stale = b->fl_stale[0];
	flight_drop_front(b);
	if (stale) {
		/* the late answer of an item retired, missed or given up:
		 * drained, never the head's (it comes before the head's own) */
		b->n.drained++;
		if (!flight_live_of(b, opcode)) {
			b->misses = 0u; /* the stale write's own: the link answers */
		}
		b->gated = false; /* progress: the wait for the rest starts again */
		pump(b, now);
		return;
	}
	if (it == NULL || opcode != it->body[0]) {
		return;
	}
	b->misses = 0u;
	b->n.results++;
	b->last_result = result;
	if (result != RADIANT_ACT_CP_SUCCESS) {
		b->n.refused++;
	}
	if (it->input) {
		input_answered(b, it, result);
	}
	flight_retire_head(b); /* its other copies' answers are still to come */
	pop(b);
	if (b->state == RM_BLE_JOINING && opcode != RADIANT_ACT_OP_INPUT) {
		join_answer(b, now, opcode, result);
	}
	pump(b, now);
}

void rm_ble_disconnected(struct rm_ble *b, int64_t now)
{
	bool insecure = b->state == RM_BLE_CONNECTED;
	bool joining = b->state == RM_BLE_JOINING || insecure;

	b->listening = false;   /* it was the link's: nothing left to tell */
	if (b->state == RM_BLE_IDLE) {
		return;
	}
	if (b->state == RM_BLE_ADVERTISING) {
		/* rm_ble_pair() ended a link to call: advertising may start only
		 * now the link is down */
		(void)b->io.advertise(b->io.user, b->pairing);
		return;
	}
	if (b->state != RM_BLE_FAILED) {
		b->n.lost++;
	}
	link_ended(b);
	expire_old(b, now);     /* one that waited behind the join: no call for it */
	b->state = RM_BLE_IDLE;
	if (joining && b->pairing && now < b->pair_until) {
		/* the pairing did not get through: the call goes on */
		b->state = RM_BLE_ADVERTISING;
		(void)b->io.advertise(b->io.user, true);
		return;
	}
	call_ended(b, RM_BLE_PAIR_FAILED);
	if (b->r.joined && (b->q_n != 0u || (insecure && now < b->adv_until))) {
		if (b->q_n != 0u) {
			b->adv_until = now + RM_BLE_RECONNECT_MS;
		} /* else what is left of the last press's time: this may have been a stranger */
		b->state = RM_BLE_ADVERTISING;
		(void)b->io.advertise(b->io.user, false);
	}
}

int rm_ble_input(struct rm_ble *b, int64_t now, uint8_t index, bool pressed)
{
	uint8_t body[RM_BLE_BODY];
	struct rm_ble_item *it;
	size_t len;
	uint8_t seq;

	if (index >= b->ncontrols) {
		return -EINVAL;
	}
	if (!b->r.joined || b->pairing) {
		b->press_failed = b->press_failed || (pressed && b->r.joined);
		return -ENOTCONN;
	}
	if (pressed) {
		next_press(b, index);
		b->press_state[index] = PRESS_OPEN;
		b->down[index] = true;
		b->press_t0[index] = now;
		b->held_t[index] = now;
		b->n.presses++;
	} else if (!b->down[index]) {
		return 0;
	} else {
		b->down[index] = false;
		filter(b, is_held_of, index);
	}
	b->last_input = now;
	seq = next_seq(b);
	len = rm_ble_input_body(seq, &b->controls[index], pressed ? 1u : 0u,
				b->press_id[index],
				pressed ? 0u : (uint32_t)(now - b->press_t0[index]), body);
	it = enqueue(b, body, len, now);
	if (it == NULL) {
		if (pressed) {
			b->down[index] = false; /* not sent: no held or release follows */
			press_fails(b, index, b->press_id[index]);
		}
		return -ENOMEM;
	}
	it->input = true;
	it->control = index;
	it->action = pressed ? 1u : 0u;
	it->press = b->press_id[index];
	if (b->state == RM_BLE_IDLE || b->state == RM_BLE_FAILED) {
		b->adv_until = now + RM_BLE_RECONNECT_MS;
		b->state = RM_BLE_ADVERTISING;
		(void)b->io.advertise(b->io.user, false);
	} else if (b->state == RM_BLE_ADVERTISING || b->state == RM_BLE_CONNECTED) {
		b->adv_until = now + RM_BLE_RECONNECT_MS;
	}
	pump(b, now);
	return 0;
}

void rm_ble_tick(struct rm_ble *b, int64_t now)
{
	struct rm_ble_item *it;

	if (b->store_tries != 0u && now >= b->store_t) {
		b->store_tries--;
		b->store_t = now + RM_BLANK_RETRY_MS;
		(void)persist(b);
	}
	/* the call, and the advertising for a press, end */
	if (b->state == RM_BLE_ADVERTISING) {
		if (b->pairing ? now >= b->pair_until : now >= b->adv_until) {
			b->io.stop_advertising(b->io.user);
			b->state = RM_BLE_IDLE;
			call_ended(b, RM_BLE_PAIR_FAILED);
		}
	} else if (b->pairing && now >= b->pair_until + RM_BLE_PAIR_JOIN_MS) {
		b->pair_until = now;    /* once in that time */
		b->io.disconnect(b->io.user);
	}
	/* inputs past their age are worth nothing. One written inside it may have
	 * run: it waits for its answer as any other does, RM_RETRY_MS (below). A
	 * press refused at the ATT layer and given up keeps its release (expire_head) */
	if (!b->out) {
		expire_old(b, now);
	}
	/* a stuck button, as rm_link.c's end_stuck(): no *held*, and no *released* */
	for (uint8_t i = 0; i < b->ncontrols; i++) {
		if (b->down[i] && now - b->press_t0[i] >= (int64_t)b->hold_max_ms) {
			b->down[i] = false;
			(void)filter(b, is_held_of, i);
		}
	}
	if (b->state == RM_BLE_READY) {
		for (uint8_t i = 0; i < b->ncontrols; i++) {
			if (b->down[i] && now - b->held_t[i] >= (int64_t)b->keepalive_ms) {
				uint8_t body[RM_BLE_BODY];
				size_t len;
				uint8_t seq;

				b->held_t[i] = now;
				if (held_queued(b, i)) {
					continue;
				}
				seq = next_seq(b);
				len = rm_ble_input_body(seq, &b->controls[i], 2u, b->press_id[i], 0u,
							body);
				it = enqueue(b, body, len, now);
				if (it != NULL) {
					it->input = true;
					it->control = i;
					it->action = 2u;
					it->press = b->press_id[i];
				}
			}
		}
	}
	/* connected and never encrypted, or never joined (the call has its own end, above) */
	if (!b->pairing && !b->resetting &&
	    ((b->state == RM_BLE_CONNECTED && now - b->link_t >= RM_BLE_SECURE_MS) ||
	     (b->state == RM_BLE_JOINING && now - b->link_t >= RM_BLE_JOIN_MS))) {
		reset_link(b, now);
	}
	/* a reset asked for and the link not yet down: ask again */
	if (b->resetting && now - b->reset_t >= RM_RETRY_MS) {
		b->reset_t = now;
		b->io.disconnect(b->io.user);
	}
	/* an answer that did not come in RM_RETRY_MS: a miss (owner ruling
	 * 28). An INPUT is dropped, never written again; a join item goes
	 * again unchanged. The second miss in a row resets the link. */
	if ((b->state == RM_BLE_READY || b->state == RM_BLE_JOINING) && !b->resetting &&
	    b->out && (it = head(b)) != NULL && now - b->out_t >= RM_RETRY_MS) {
		bool input = it->input;

		b->n.missed++;
		b->misses++;
		if (input) {
			drop_unknown(b);
		} else {
			b->out = false;
		}
		if (b->misses >= RM_BLE_MISSES_RESET) {
			reset_link(b, now);
		} else if (!input) {
			b->n.resends++;
			send_head(b, now);
		}
	}
	pump(b, now);
	/* the writes in flight are full: the head waits for an answer to free
	 * one; none in RM_RETRY_MS, reset the link (the head stays queued for
	 * the next one, inside its age) */
	if ((b->state == RM_BLE_READY || b->state == RM_BLE_JOINING) && !b->resetting &&
	    head(b) != NULL && !b->out && flight_full(b)) {
		if (!b->gated) {
			b->gated = true;
			b->gated_t = now;
		} else if (now - b->gated_t >= RM_RETRY_MS) {
			b->gated = false;
			reset_link(b, now);
		}
	} else {
		b->gated = false;
	}
	/* the end: no input for idle_ms */
	if (b->state == RM_BLE_READY && b->q_n == 0u && !b->out && !down_any(b) &&
	    now - b->last_input >= (int64_t)b->idle_ms) {
		b->n.idle_ends++;
		b->state = RM_BLE_IDLE;
		b->io.disconnect(b->io.user);
	}
	listen_update(b, now);
}

bool rm_ble_idle(const struct rm_ble *b)
{
	return (b->state == RM_BLE_IDLE || b->state == RM_BLE_FAILED) && !b->pairing &&
	       b->q_n == 0u && b->store_tries == 0u && !down_any(b);
}
