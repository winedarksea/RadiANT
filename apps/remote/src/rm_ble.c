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

static void persist(struct rm_ble *b)
{
	if (b->io.persist != NULL) {
		b->io.persist(b->io.user, &b->r);
	}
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

/* Keep the items `keep` says, the outstanding one always. */
static void filter(struct rm_ble *b, bool (*drop)(const struct rm_ble_item *, uint8_t),
		   uint8_t arg)
{
	struct rm_ble_item keep[RM_BLE_QUEUE];
	uint8_t n = 0u;

	for (uint8_t k = 0; k < b->q_n; k++) {
		const struct rm_ble_item *it = &b->q[(b->q_head + k) % RM_BLE_QUEUE];

		if (!(k == 0u && b->out) && drop(it, arg)) {
			continue;
		}
		keep[n++] = *it;
	}
	memcpy(b->q, keep, sizeof(keep[0]) * n);
	b->q_head = 0u;
	b->q_n = n;
}

static bool is_held_of(const struct rm_ble_item *it, uint8_t control)
{
	return it->input && it->action == 2u && it->control == control;
}

static bool is_held(const struct rm_ble_item *it, uint8_t unused)
{
	(void)unused;
	return it->input && it->action == 2u;
}

static bool is_join(const struct rm_ble_item *it, uint8_t unused)
{
	(void)unused;
	return !it->input;
}

static bool held_queued(const struct rm_ble *b, uint8_t control)
{
	for (uint8_t k = 0; k < b->q_n; k++) {
		if (is_held_of(&b->q[(b->q_head + k) % RM_BLE_QUEUE], control)) {
			return true;
		}
	}
	return false;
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

static void send_head(struct rm_ble *b, int64_t now)
{
	struct rm_ble_item *it = head(b);

	if (it == NULL) {
		return;
	}
	if (b->io.write_cp(b->io.user, it->body, it->len) == 0) {
		b->out = true;
		b->out_t = now;
		b->n.writes++;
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
	uint8_t n = b->q_n;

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
	/* put it at the head: the inputs queued wait for the join */
	for (uint8_t k = 0; k < n; k++) {
		save[k] = b->q[(b->q_head + k) % RM_BLE_QUEUE];
	}
	b->q_head = 0u;
	b->q_n = 0u;
	(void)enqueue(b, body, len, now);
	/* full: the oldest input goes, so a newest release is kept */
	for (uint8_t k = n > (uint8_t)(RM_BLE_QUEUE - 1u)
				 ? (uint8_t)(n - (RM_BLE_QUEUE - 1u)) : 0u;
	     k < n && b->q_n < RM_BLE_QUEUE; k++) {
		b->q[b->q_n++] = save[k];
	}
	send_head(b, now);
}

static void join_answer(struct rm_ble *b, int64_t now, uint8_t opcode, uint8_t result)
{
	if (opcode == RADIANT_ACT_OP_REQUEST_CONTROL) {
		if (result == RADIANT_ACT_CP_SUCCESS) {
			b->state = RM_BLE_READY;
			b->pairing = false;
			b->new_bond = false;
			b->r.version = RM_BLE_RECORD_VERSION;
			b->r.joined = 1u;
			persist(b);
			return;
		}
		if (!b->retried_described) {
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
	/* refused: end the link; a new pairing is the rider's remedy */
	b->state = RM_BLE_FAILED;
	filter(b, is_join, 0u);
	b->io.disconnect(b->io.user);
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
	b->idle_ms = idle_ms;
	b->r.version = RM_BLE_RECORD_VERSION;
	if (record != NULL && record->version == RM_BLE_RECORD_VERSION) {
		b->r = *record;
	}
}

int rm_ble_pair(struct rm_ble *b, int64_t now)
{
	if (b->state == RM_BLE_CONNECTED || b->state == RM_BLE_JOINING ||
	    b->state == RM_BLE_READY) {
		b->io.disconnect(b->io.user);
	}
	b->r.joined = 0u;
	b->r.described = 0u;
	persist(b);
	b->pairing = true;
	b->pair_until = now + RM_BLE_PAIR_MS;
	b->state = RM_BLE_ADVERTISING;
	return b->io.advertise(b->io.user, true);
}

void rm_ble_forget(struct rm_ble *b)
{
	if (b->state == RM_BLE_ADVERTISING) {
		b->io.stop_advertising(b->io.user);
	} else if (b->state != RM_BLE_IDLE && b->state != RM_BLE_FAILED) {
		b->io.disconnect(b->io.user);
	}
	b->state = RM_BLE_IDLE;
	b->pairing = false;
	b->q_n = 0u;
	b->out = false;
	memset(b->down, 0, sizeof(b->down));
	b->r.joined = 0u;
	b->r.described = 0u;
	persist(b);
}

void rm_ble_connected(struct rm_ble *b, int64_t now)
{
	b->state = RM_BLE_CONNECTED;
	b->n.connects++;
	/* the idle time counts from the link too: a new pairing is not ended
	 * at once for want of an input before it */
	if (b->last_input < now) {
		b->last_input = now;
	}
	b->out = false;
}

void rm_ble_ready(struct rm_ble *b, int64_t now, bool bonded_now)
{
	if (b->state != RM_BLE_CONNECTED) {
		return;
	}
	if (!bonded_now && !b->r.joined && !b->pairing) {
		/* a known bond that never joined, outside a pairing: nothing to do */
		b->state = RM_BLE_FAILED;
		b->io.disconnect(b->io.user);
		return;
	}
	b->new_bond = bonded_now;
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
	(void)now;
	if (!b->out || ok) {
		return; /* the answer is the Control Point response */
	}
	/* not written: the tick resends it at RM_RETRY_MS */
	b->out_t = now - RM_RETRY_MS;
	b->out = false;
}

void rm_ble_cp_response(struct rm_ble *b, int64_t now, const uint8_t *v, size_t len)
{
	struct rm_ble_item *it = head(b);
	uint8_t opcode;
	uint8_t result;

	if (v == NULL || len < 3u || v[0] != RADIANT_ACT_CP_RESPONSE || !b->out || it == NULL ||
	    v[1] != it->body[0]) {
		return;
	}
	opcode = v[1];
	result = v[2];
	b->n.results++;
	b->last_result = result;
	if (result != RADIANT_ACT_CP_SUCCESS) {
		b->n.refused++;
	}
	pop(b);
	if (b->state == RM_BLE_JOINING && opcode != RADIANT_ACT_OP_INPUT) {
		join_answer(b, now, opcode, result);
	}
	pump(b, now);
}

void rm_ble_disconnected(struct rm_ble *b, int64_t now)
{
	bool joining = b->state == RM_BLE_JOINING || b->state == RM_BLE_CONNECTED;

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
	/* The outstanding INPUT stays at the head and goes again on the next
	 * link, unchanged: its request sequence makes a repeat answered, not
	 * run again. The join's own items go; the next link joins afresh. A
	 * held control's keep-alives end with the link. */
	b->out = false;
	filter(b, is_join, 0u);
	filter(b, is_held, 0u);
	memset(b->down, 0, sizeof(b->down));
	if (b->state == RM_BLE_FAILED) {
		b->q_n = 0u;
	}
	b->state = RM_BLE_IDLE;
	if (joining && b->pairing && now < b->pair_until && !b->r.joined) {
		/* the pairing did not get through: the call goes on */
		b->state = RM_BLE_ADVERTISING;
		(void)b->io.advertise(b->io.user, true);
	} else if (b->q_n != 0u && b->r.joined) {
		b->adv_until = now + RM_BLE_RECONNECT_MS;
		b->state = RM_BLE_ADVERTISING;
		(void)b->io.advertise(b->io.user, false);
	}
}

int rm_ble_input(struct rm_ble *b, int64_t now, uint8_t index, bool pressed)
{
	uint8_t body[RM_BLE_BODY];
	struct rm_ble_item *it;
	size_t len;

	if (index >= b->ncontrols) {
		return -EINVAL;
	}
	if (!b->r.joined || b->pairing) {
		return -ENOTCONN;
	}
	if (pressed) {
		b->press_id[index]++;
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
	len = rm_ble_input_body(b->r.seq++, &b->controls[index], pressed ? 1u : 0u,
				b->press_id[index],
				pressed ? 0u : (uint32_t)(now - b->press_t0[index]), body);
	it = enqueue(b, body, len, now);
	if (it == NULL) {
		if (pressed) {
			b->down[index] = false; /* not sent: no held or release follows */
		}
		return -ENOMEM;
	}
	it->input = true;
	it->control = index;
	it->action = pressed ? 1u : 0u;
	if (b->state == RM_BLE_IDLE || b->state == RM_BLE_FAILED) {
		b->adv_until = now + RM_BLE_RECONNECT_MS;
		b->state = RM_BLE_ADVERTISING;
		(void)b->io.advertise(b->io.user, false);
	} else if (b->state == RM_BLE_ADVERTISING) {
		b->adv_until = now + RM_BLE_RECONNECT_MS;
	}
	pump(b, now);
	return 0;
}

void rm_ble_tick(struct rm_ble *b, int64_t now)
{
	struct rm_ble_item *it;

	/* the call, and the advertising for a press, end */
	if (b->state == RM_BLE_ADVERTISING) {
		if (b->pairing ? now >= b->pair_until : now >= b->adv_until) {
			b->io.stop_advertising(b->io.user);
			b->state = RM_BLE_IDLE;
			b->pairing = false;
		}
	}
	/* inputs past their age are worth nothing */
	while ((it = head(b)) != NULL && it->input && now - it->t0 >= RM_INPUT_MAX_AGE_MS) {
		/* OWNER-PENDING: the Control Point response names the opcode, not
		 * the request sequence, so a late answer to an input given up here
		 * reads as the next input's. Harmless for the counts; a response
		 * carrying the sequence would settle it. */
		b->n.expired++;
		pop(b);
	}
	if (b->state == RM_BLE_READY) {
		for (uint8_t i = 0; i < b->ncontrols; i++) {
			if (b->down[i] && now - b->held_t[i] >= (int64_t)b->keepalive_ms) {
				uint8_t body[RM_BLE_BODY];
				size_t len;

				b->held_t[i] = now;
				if (held_queued(b, i)) {
					continue;
				}
				len = rm_ble_input_body(b->r.seq++, &b->controls[i], 2u,
							b->press_id[i], 0u, body);
				it = enqueue(b, body, len, now);
				if (it != NULL) {
					it->input = true;
					it->control = i;
					it->action = 2u;
				}
			}
		}
	}
	/* an answer that did not come: the same write again */
	if ((b->state == RM_BLE_READY || b->state == RM_BLE_JOINING) && head(b) != NULL &&
	    now - b->out_t >= RM_RETRY_MS) {
		if (b->out) {
			b->n.resends++;
		}
		b->out = false;
		if (b->state == RM_BLE_JOINING ? !head(b)->input : head(b)->input) {
			send_head(b, now);
		}
	}
	pump(b, now);
	/* the end: no input for idle_ms */
	if (b->state == RM_BLE_READY && b->q_n == 0u && !b->out && !down_any(b) &&
	    now - b->last_input >= (int64_t)b->idle_ms) {
		b->n.idle_ends++;
		b->state = RM_BLE_IDLE;
		b->io.disconnect(b->io.user);
	}
}
