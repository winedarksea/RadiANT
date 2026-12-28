/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_core.c - the kind-agnostic control core of an Equipment
 * Component. See radiant_act_core.h.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md).
 * The structure follows the reference model tools/ant_component.py (class
 * Component and _Moving) and tools/ant_section28.py (ComponentSection28)
 * function for function, so tools/ec_core_parity.py can hold one against
 * the other; the model's name is given where a function ports one.
 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_core.h>

#include "radiant_act_sec_lock.h"

#define ST(x)  RADIANT_ACT_##x
#define R(x)   RADIANT_ACT_R_##x
#define OP(x)  RADIANT_ACT_OP_##x
#define CLS(x) RADIANT_ACT_CLS_##x
#define EV(x)  RADIANT_ACT_EV_##x

#define NO_PROC RADIANT_ACT_NO_PROC
#define NEVER   INT64_MAX

/* ── The common parameters (19.3) ───────────────────────────────────────── */

static const char *const comm_names[] = { "hold", "safe after T",
					  "end momentary", NULL };
static const char *const policy_names[] = { "windowed", "open", "app only",
					    NULL };

#define PD_SCALAR (RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | \
		   RADIANT_ACT_PD_HAS_MIN | RADIANT_ACT_PD_HAS_MAX | \
		   RADIANT_ACT_PD_HAS_DEF)
#define PD_S (PD_SCALAR | RADIANT_ACT_PD_STATIONARY)

static const struct radiant_act_param_def common_params[10] = {
	{ 1, RADIANT_ACT_T_U16, RADIANT_ACT_U_S, PD_SCALAR,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 0xFFFC, 0, 0,
	  "override timeout", NULL },
	{ 2, RADIANT_ACT_T_U16, RADIANT_ACT_U_S, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 0xFFFC, 0, 30, "comm loss T",
	  NULL },
	{ 3, RADIANT_ACT_T_ENUM, RADIANT_ACT_U_NONE, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 0, 2, 0, 0, "comm loss",
	  comm_names },
	{ 4, RADIANT_ACT_T_ENUM, RADIANT_ACT_U_NONE, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 0, 2, 0, 0, "pairing policy",
	  policy_names },
	{ 5, RADIANT_ACT_T_U16, RADIANT_ACT_U_S, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 3600, 0, 60, "stationary hold",
	  NULL },
	{ 6, RADIANT_ACT_T_U16, RADIANT_ACT_U_10MS, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 0xFFFC, 0, 100,
	  "default max age", NULL },
	{ 7, RADIANT_ACT_T_U16, RADIANT_ACT_U_10MS, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 0xFFFC, 0, 200, "input timeout",
	  NULL },
	{ 8, RADIANT_ACT_T_U8, RADIANT_ACT_U_NONE, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 0, 0xFF, 0, 0xFF, "group id", NULL },
	{ 9, RADIANT_ACT_T_BYTES, RADIANT_ACT_U_NONE,
	  RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_LIST |
		  RADIANT_ACT_PD_STATIONARY | RADIANT_ACT_PD_PERSISTS,
	  RADIANT_ACT_SETCLS_CONFIG, 16, 5, 0, 0, 0, 0, "input map", NULL },
	{ 10, RADIANT_ACT_T_BYTES, RADIANT_ACT_U_NONE,
	  RADIANT_ACT_PD_LIST | RADIANT_ACT_PD_STATIONARY |
		  RADIANT_ACT_PD_PERSISTS,
	  RADIANT_ACT_SETCLS_CONFIG, 240, 4, 0, 0, 0, 0, "resolved", NULL },
};

const struct radiant_act_param_def *radiant_act_common_params(size_t *count)
{
	if (count != NULL) {
		*count = sizeof(common_params) / sizeof(common_params[0]);
	}
	return common_params;
}

/* ── Small helpers ──────────────────────────────────────────────────────── */

static uint32_t rnd(struct radiant_act_core *c, uint8_t bits)
{
	return c->io.random(c->io.user, bits);
}

static void rnd_bytes(struct radiant_act_core *c, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		out[i] = (uint8_t)rnd(c, 8);
	}
}

static void nvm(struct radiant_act_core *c, uint8_t record, uint8_t index)
{
	if (c->io.nvm_write != NULL) {
		(void)c->io.nvm_write(c->io.user, record, index);
	}
}

static bool is_all(const uint8_t *p, size_t n, uint8_t v)
{
	for (size_t i = 0; i < n; i++) {
		if (p[i] != v) {
			return false;
		}
	}
	return true;
}

static uint8_t sat_byte(int64_t v)
{
	return v < 0 ? 0u : (v > 0xFF ? 0xFFu : (uint8_t)v);
}

/* Queues: rings of radiant_act_queued, the oldest dropped when full. */
/* A full queue counts the overflow. The answer queues (tagged, public) keep
 * what they hold and drop the new page, so one long answer (Get Parameter of
 * a 240-entry list) cannot evict other controllers' answers; the repeat
 * queues (status, events) drop their oldest, the newest state mattering
 * most. The dropped page is written to a scratch entry. */
static struct radiant_act_queued *q_push(struct radiant_act_core *c,
					 struct radiant_act_queued *arr,
					 struct radiant_act_queue *q,
					 uint16_t cap, bool keep_oldest)
{
	struct radiant_act_queued *e;

	if (q->n == cap) {
		c->dropped++;
		if (keep_oldest) {
			memset(&c->sink, 0, sizeof(c->sink));
			return &c->sink;
		}
		q->head = (uint16_t)((q->head + 1u) % cap);
		q->n--;
	}
	e = &arr[(q->head + q->n) % cap];
	q->n++;
	memset(e, 0, sizeof(*e));
	return e;
}

static struct radiant_act_queued *q_at(struct radiant_act_queued *arr,
				       const struct radiant_act_queue *q,
				       uint16_t cap, uint16_t i)
{
	return &arr[(q->head + i) % cap];
}

static void q_pop(struct radiant_act_queue *q, uint16_t cap)
{
	if (q->n != 0u) {
		q->head = (uint16_t)((q->head + 1u) % cap);
		q->n--;
	}
}

#define TAGGED_PUSH(c) \
	q_push((c), (c)->tagged, &(c)->tagged_q, RADIANT_ACT_TAGGED_Q, true)
#define PUBLIC_PUSH(c) \
	q_push((c), (c)->public_, &(c)->public_q, RADIANT_ACT_PUBLIC_Q, true)
#define STATUS_PUSH(c) \
	q_push((c), (c)->status, &(c)->status_q, RADIANT_ACT_REPEAT_Q, false)
#define EVENT_PUSH(c) \
	q_push((c), (c)->events, &(c)->event_q, RADIANT_ACT_REPEAT_Q, false)

static void tag_push(struct radiant_act_core *c, uint8_t slot, uint32_t counter,
		     const uint8_t page[8])
{
	struct radiant_act_queued *e = TAGGED_PUSH(c);

	memcpy(e->page, page, 8);
	e->slot = slot;
	e->counter = counter;
}

/* The answers that wait for `slot` go: they are the last holder's, and would go out
 * under the key of the next. */
static void tag_drop(struct radiant_act_core *c, uint8_t slot)
{
	uint16_t n = c->tagged_q.n;
	uint16_t kept = 0;

	for (uint16_t i = 0; i < n; i++) {
		const struct radiant_act_queued *e =
			q_at(c->tagged, &c->tagged_q, RADIANT_ACT_TAGGED_Q, i);

		if (e->slot != slot) {
			*q_at(c->tagged, &c->tagged_q, RADIANT_ACT_TAGGED_Q, kept) = *e;
			kept++;
		}
	}
	c->tagged_q.n = kept;
}

static void status_push(struct radiant_act_core *c, const uint8_t page[8])
{
	struct radiant_act_queued *e = STATUS_PUSH(c);

	memcpy(e->page, page, 8);
	e->count = 2u;
}

/* ── Parameters ─────────────────────────────────────────────────────────── */

const struct radiant_act_param_def *radiant_act_param_def(
	const struct radiant_act_core *c, uint8_t pid)
{
	if (pid < 16u) {
		return pid >= 1u && pid <= 10u ? &common_params[pid - 1u] : NULL;
	}
	if (c->kind != NULL && c->kind->params != NULL) {
		for (uint8_t i = 0; i < c->kind->nparams; i++) {
			if (c->kind->params[i].pid == pid) {
				return &c->kind->params[i];
			}
		}
	}
	return NULL;
}

/* The storage index of a scalar parameter, or -1. */
static int param_slot(const struct radiant_act_core *c, uint8_t pid)
{
	if (pid >= 1u && pid <= 10u) {
		return pid - 1;
	}
	if (pid >= 16u && c->kind != NULL && c->kind->params != NULL) {
		for (uint8_t i = 0; i < c->kind->nparams &&
				    i < RADIANT_ACT_KIND_PARAMS_MAX; i++) {
			if (c->kind->params[i].pid == pid) {
				return 10 + i;
			}
		}
	}
	return -1;
}

bool radiant_act_param(const struct radiant_act_core *c, uint8_t pid,
		       int64_t *value)
{
	int i = param_slot(c, pid);

	if (i < 0 || (c->params_set & (1u << i)) == 0u) {
		return false;
	}
	if (value != NULL) {
		*value = c->params[i];
	}
	return true;
}

static int64_t param_or(const struct radiant_act_core *c, uint8_t pid,
			int64_t dflt)
{
	int64_t v;

	return radiant_act_param(c, pid, &v) ? v : dflt;
}

static void param_put(struct radiant_act_core *c, uint8_t pid, int64_t v)
{
	int i = param_slot(c, pid);

	if (i >= 0) {
		c->params[i] = v;
		c->params_set |= 1u << i;
	}
}

static bool param_lookup(void *user, uint8_t pid, uint8_t *type,
			 uint8_t *value_len, bool *is_list)
{
	const struct radiant_act_param_def *pd =
		radiant_act_param_def((const struct radiant_act_core *)user, pid);

	if (pd == NULL) {
		return false;
	}
	*type = pd->type;
	*value_len = pd->value_length;
	*is_list = (pd->flags & RADIANT_ACT_PD_LIST) != 0u;
	return true;
}

/* _load_param_defaults (non-list parameters with a default), or only those
 * that do not persist (power_loss). */
static void param_defaults(struct radiant_act_core *c, bool volatile_only)
{
	for (uint8_t pid = 1; pid <= 10; pid++) {
		const struct radiant_act_param_def *pd = &common_params[pid - 1u];

		if ((pd->flags & RADIANT_ACT_PD_LIST) ||
		    (volatile_only && (pd->flags & RADIANT_ACT_PD_PERSISTS))) {
			continue;
		}
		param_put(c, pid, pd->def);
	}
	if (c->kind != NULL && c->kind->params != NULL) {
		for (uint8_t i = 0; i < c->kind->nparams &&
				    i < RADIANT_ACT_KIND_PARAMS_MAX; i++) {
			const struct radiant_act_param_def *pd = &c->kind->params[i];

			if ((pd->flags & RADIANT_ACT_PD_LIST) ||
			    (volatile_only &&
			     (pd->flags & RADIANT_ACT_PD_PERSISTS))) {
				continue;
			}
			if (pd->flags & RADIANT_ACT_PD_HAS_DEF) {
				param_put(c, pd->pid, pd->def);
			} else {
				c->params_set &= ~(1u << (10 + i));
			}
		}
	}
}

static int64_t signed_value(uint8_t type, uint64_t raw, uint8_t len)
{
	if ((type == RADIANT_ACT_T_S8 || type == RADIANT_ACT_T_S16) && len != 0u &&
	    len < 8u && (raw >> (8u * len - 1u)) & 1u) {
		return (int64_t)raw - ((int64_t)1 << (8u * len));
	}
	return (int64_t)raw;
}

/* ── Procedures ─────────────────────────────────────────────────────────── */

struct radiant_act_proc *radiant_act_proc_at(struct radiant_act_core *c,
					     uint8_t index)
{
	return index < RADIANT_ACT_PROCS ? &c->procs[index] : NULL;
}

uint8_t radiant_act_proc_index(const struct radiant_act_core *c,
			       const struct radiant_act_proc *p)
{
	return p == NULL ? NO_PROC : (uint8_t)(p - c->procs);
}

bool radiant_act_proc_referenced(const struct radiant_act_core *c, uint8_t i)
{
	if (i >= RADIANT_ACT_PROCS) {
		return false;
	}
	if (c->motion == i || c->last_proc == i) {
		return true;
	}
	for (uint8_t s = 0; s < RADIANT_ACT_SLOTS; s++) {
		const struct radiant_act_slot *sl = &c->slots[s];

		if (!sl->used) {
			continue;
		}
		for (uint8_t r = 0; r < sl->nresults; r++) {
			if (sl->results[r].proc == i) {
				return true;
			}
		}
	}
	for (uint8_t g = 0; g < RADIANT_ACT_GESTURES; g++) {
		if (c->gestures[g].used && (c->gestures[g].proc == i ||
					    c->gestures[g].momentary == i)) {
			return true;
		}
	}
	/* the kind's own (the dropper's release in progress) */
	return c->kind != NULL && c->kind->proc_referenced != NULL &&
	       c->kind->proc_referenced(c, i);
}

/* A free procedure: an unused one, else the oldest finished one nothing
 * refers to, else the oldest nothing refers to, else the oldest. */
static struct radiant_act_proc *proc_new(struct radiant_act_core *c)
{
	int pick = -1;

	for (uint8_t i = 0; i < RADIANT_ACT_PROCS; i++) {
		if (!c->procs[i].used) {
			pick = i;
			break;
		}
	}
	for (int pass = 0; pick < 0 && pass < 3; pass++) {
		for (uint8_t i = 0; i < RADIANT_ACT_PROCS; i++) {
			const struct radiant_act_proc *p = &c->procs[i];

			if (pass == 0 && !radiant_act_proc_terminal(p)) {
				continue;
			}
			if (pass < 2 && radiant_act_proc_referenced(c, i)) {
				continue;
			}
			if (pick < 0 || p->serial < c->procs[pick].serial) {
				pick = i;
			}
		}
	}
	struct radiant_act_proc *p = &c->procs[pick];

	if (c->motion == pick) {
		c->motion = NO_PROC;
	}
	if (c->last_proc == pick) {
		c->last_proc = NO_PROC;
	}
	memset(p, 0, sizeof(*p));
	p->used = true;
	p->serial = ++c->proc_serial;
	p->state = ST(ACCEPTED);
	p->reason = R(NONE);
	p->progress = 0xFFu;
	p->remaining = 0xFFu;
	p->reason_class = ST(CR_NONE);
	p->rank = RADIANT_ACT_RANK_CONTROLLER;
	p->max_age_ms = 1000;
	return p;
}

/* ── Slots ──────────────────────────────────────────────────────────────── */

struct radiant_act_slot *radiant_act_slot_of(struct radiant_act_core *c,
					     uint8_t index)
{
	if (index < c->cfg.table_size && c->slots[index].used) {
		return &c->slots[index];
	}
	return NULL;
}

uint8_t radiant_act_used_slots(const struct radiant_act_core *c)
{
	uint8_t n = 0;

	for (uint8_t i = 0; i < c->cfg.table_size; i++) {
		n += c->slots[i].used ? 1u : 0u;
	}
	return n;
}

static void slot_reset_session(struct radiant_act_slot *s)
{
	s->session_active = false;
	s->has_last_counter = false;
	s->last_counter = 0;
	s->nresults = 0;
	s->failed_tags = 0;
	s->newest_n = 0;
	s->undecided = 0;
}

static void slot_remember(struct radiant_act_core *c,
			  struct radiant_act_slot *s, uint32_t key,
			  uint8_t proc)
{
	if (s->nresults == RADIANT_ACT_RESULTS_KEPT) {
		memmove(&s->results[0], &s->results[1],
			sizeof(s->results[0]) * (RADIANT_ACT_RESULTS_KEPT - 1u));
		s->nresults--;
	}
	s->results[s->nresults].key = key;
	s->results[s->nresults].proc = proc;
	s->results[s->nresults].resent = false;
	s->results[s->nresults].serial = c->procs[proc].serial;
	s->nresults++;
}

/* A remembered result's procedure, or NULL when the pool entry has since
 * been reused (an exhausted pool takes a referenced entry last). */
static struct radiant_act_proc *result_proc(struct radiant_act_core *c,
					    const struct radiant_act_result_ref *r)
{
	struct radiant_act_proc *p = &c->procs[r->proc];

	return p->used && p->serial == r->serial ? p : NULL;
}

static struct radiant_act_proc *slot_result(struct radiant_act_core *c,
					    const struct radiant_act_slot *s,
					    uint32_t key)
{
	for (uint8_t r = 0; r < s->nresults; r++) {
		if (s->results[r].key == key) {
			return result_proc(c, &s->results[r]);
		}
	}
	return NULL;
}

static bool newest_get(const struct radiant_act_slot *s, uint8_t control,
		       uint8_t *p)
{
	if (s == NULL) {
		return false;
	}
	for (uint8_t i = 0; i < s->newest_n; i++) {
		if (s->newest_ctl[i] == control) {
			*p = s->newest_p[i];
			return true;
		}
	}
	return false;
}

/* The bit of `control` in a slot's `undecided`; ids are 0-15 (16.1). */
static uint16_t control_bit(uint8_t control)
{
	return control < RADIANT_ACT_CONTROLS ? (uint16_t)(1u << control) : 0u;
}

/* _void_undecided: a stop, a lock, a fault, a mode or an override came, or a
 * battery level that ends motion: no press that is still undecided, or ended
 * so, runs at its late *released*. (The other rules are unchanged: an open
 * gesture still acts by its own release or timer.) */
void radiant_act_void_undecided(struct radiant_act_core *c)
{
	for (uint8_t g = 0; g < RADIANT_ACT_GESTURES; g++) {
		c->gestures[g].void_late = true;
	}
	for (uint8_t i = 0; i < RADIANT_ACT_SLOTS; i++) {
		c->slots[i].undecided = 0;
	}
}

/* _own_press_kept: the press `p` starts a rider override itself, or is what
 * notices that one has run out: its own command does not void it. */
static void own_press_kept(struct radiant_act_core *c,
			   const struct radiant_act_proc *p)
{
	for (uint8_t i = 0; i < RADIANT_ACT_GESTURES; i++) {
		struct radiant_act_gesture *g = &c->gestures[i];

		if (g->used && g->proc == radiant_act_proc_index(c, p)) {
			g->void_late = false;
		}
	}
}

static void newest_put(struct radiant_act_slot *s, uint8_t control, uint8_t q)
{
	if (s == NULL) {
		return;
	}
	s->undecided &= (uint16_t)~control_bit(control);
	for (uint8_t i = 0; i < s->newest_n; i++) {
		if (s->newest_ctl[i] == control) {
			s->newest_p[i] = q;
			return;
		}
	}
	if (s->newest_n == RADIANT_ACT_CONTROLS) {
		memmove(&s->newest_ctl[0], &s->newest_ctl[1], RADIANT_ACT_CONTROLS - 1u);
		memmove(&s->newest_p[0], &s->newest_p[1], RADIANT_ACT_CONTROLS - 1u);
		s->newest_n--;
	}
	s->newest_ctl[s->newest_n] = control;
	s->newest_p[s->newest_n] = q;
	s->newest_n++;
}

/* Slot.control_function: the function the description gave (16.4). */
static uint8_t control_function(const struct radiant_act_slot *s,
				uint8_t control)
{
	if (s == NULL) {
		return RADIANT_ACT_FN_UNASSIGNED;
	}
	for (uint8_t rec = 1; rec <= 6; rec++) {
		const uint8_t *d = s->desc[rec];

		if ((s->desc_have & (1u << rec)) == 0u) {
			continue;
		}
		for (uint8_t i = 1; i <= 5; i += 2) {
			if (d[i] == control && d[i] != 0xFFu) {
				return d[i + 1];
			}
		}
	}
	return RADIANT_ACT_FN_UNASSIGNED;
}

static uint16_t slot_row_id(const struct radiant_act_slot *s)
{
	if (s->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
		return (uint16_t)(s->key_id & 0xFFFFu);
	}
	return (uint16_t)(s->address[0] | (s->address[1] << 8));
}

static uint8_t id_len(uint8_t type)
{
	switch (type) {
	case RADIANT_ACT_ID_ADDRESS:
		return 6u;
	case RADIANT_ACT_ID_KEY:
		return 16u;
	case RADIANT_ACT_ID_RECORD7:
		return 4u;
	default:
		return 0u;
	}
}

static bool id_equal(const struct radiant_act_slot *s, uint8_t type,
		     const uint8_t *id)
{
	return type != RADIANT_ACT_ID_NONE && s->id_type == type &&
	       memcmp(s->id, id, id_len(type)) == 0;
}

/* ── Events, faults, status (12.17, 17) ─────────────────────────────────── */

void radiant_act_status_record(struct radiant_act_core *c, uint8_t code)
{
	if (c->io.status != NULL) {
		c->io.status(c->io.user, code);
	}
}

uint16_t radiant_act_log_event(struct radiant_act_core *c, uint8_t code,
			       const uint8_t *data, size_t len)
{
	struct radiant_act_p34 ev;
	struct radiant_act_queued *q;
	uint8_t page[8];
	uint16_t number = c->event_number;

	ev.event = number;
	ev.code = code;
	memset(ev.data, 0xFF, sizeof(ev.data));
	if (data != NULL) {
		memcpy(ev.data, data, len > 4u ? 4u : len);
	}
	radiant_act_p34_encode(&ev, page);
	c->event_number = (uint16_t)(c->event_number + 1u);
	if (c->ring_n == RADIANT_ACT_EVENT_RING) {
		c->ring_head = (uint8_t)((c->ring_head + 1u) % RADIANT_ACT_EVENT_RING);
		c->ring_n--;
	}
	memcpy(c->ring[(c->ring_head + c->ring_n) % RADIANT_ACT_EVENT_RING], page, 8);
	c->ring_n++;
	q = EVENT_PUSH(c);
	memcpy(q->page, page, 8);
	q->count = 2u;
	c->events_total++;
	if (c->io.event != NULL) {
		c->io.event(c->io.user, page);
	}
	return number;
}

static void log4(struct radiant_act_core *c, uint8_t code, uint8_t a, uint8_t b,
		 uint8_t d, uint8_t e, size_t n)
{
	uint8_t data[4] = { a, b, d, e };

	(void)radiant_act_log_event(c, code, data, n);
}

void radiant_act_state_page_changed(struct radiant_act_core *c)
{
	c->seq = (uint8_t)((c->seq + 1u) & 0x0Fu);
}

static bool role_rides(uint8_t role);

/* There is a controller to lose: one that is paired, may command motion while
 * riding, and has been heard since it was paired (owner rulings 115 and 121). */
static bool can_lose_one(const struct radiant_act_core *c)
{
	for (uint8_t i = 0; i < c->cfg.table_size; i++) {
		const struct radiant_act_slot *s = &c->slots[i];

		if (s->used && s->heard && role_rides(s->role)) {
			return true;
		}
	}
	return false;
}

/* *Safe position after T* is declared, and T has passed with no controller
 * whose role may command motion heard (9). With none to lose nothing moves,
 * except for a kind with comm_loss_once_heard: what a remote started there
 * must stop when that remote is removed. */
static bool comm_loss_due(const struct radiant_act_core *c)
{
	int64_t t;

	return param_or(c, RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR, 0) ==
		       ST(COMM_SAFE_AFTER_T) &&
	       radiant_act_param(c, RADIANT_ACT_P_COMM_LOSS_T, &t) &&
	       t != 0xFFFF && c->now - c->last_rider_heard >= 1000 * t &&
	       ((c->kind != NULL && c->kind->comm_loss_once_heard) ||
		can_lose_one(c));
}

/* The communication-loss fallback is due and has not run (9). */
static bool comm_loss_ready(const struct radiant_act_core *c)
{
	return !c->at_fallback && !c->comm_loss_acted && !c->locked &&
	       comm_loss_due(c);
}

/* Power-up, or a reset of the pairings: nothing to act on, or for a kind with
 * comm_loss_once_heard nothing to act on until a controller is heard (owner
 * ruling 91). */
static void comm_loss_power_up(struct radiant_act_core *c)
{
	c->comm_loss_acted = c->kind != NULL && c->kind->comm_loss_once_heard;
}

bool radiant_act_fallback_finishes(const struct radiant_act_core *c)
{
	return c->at_fallback && radiant_act_battery_critical(c);
}

bool radiant_act_left_fallback(struct radiant_act_core *c)
{
	if (!c->at_fallback || radiant_act_battery_critical(c)) {
		return false;
	}
	c->at_fallback = false; /* comm_loss_acted stays: no second fallback */
	if (comm_loss_due(c)) {
		/* T ran out while the battery held it at its fallback: there
		 * was nothing left to do, and there is not now */
		c->comm_loss_acted = true;
	}
	return true;
}

bool radiant_act_set_mode(struct radiant_act_core *c, uint8_t mode,
			  uint8_t slot, uint8_t rclass)
{
	uint8_t before = c->mode;

	if (mode == before) {
		return false;
	}
	radiant_act_void_undecided(c);
	c->mode = mode;
	log4(c, EV(MODE_CHANGED), before, mode, slot, rclass, 4);
	radiant_act_status_record(c, RADIANT_ACT_ST_MODE);
	radiant_act_state_page_changed(c);
	return true;
}

bool radiant_act_fault_bit(const struct radiant_act_core *c)
{
	for (uint8_t i = 0; i < c->nfaults; i++) {
		if (c->faults[i].severity != 0u) {
			return true;
		}
	}
	return false;
}

static bool fault_eq(const struct radiant_act_fault *a,
		     const struct radiant_act_fault *b)
{
	return a->severity == b->severity && a->part == b->part &&
	       a->failure == b->failure && a->maker_code == b->maker_code;
}

void radiant_act_raise_fault(struct radiant_act_core *c,
			     const struct radiant_act_fault *f, bool degraded)
{
	uint8_t at;

	for (uint8_t i = 0; i < c->nfaults; i++) {
		if (fault_eq(&c->faults[i], f)) {
			return;
		}
	}
	radiant_act_void_undecided(c);
	if (c->nfaults == RADIANT_ACT_FAULTS_MAX) {
		c->dropped++;
		return;
	}
	/* Sorted by severity, highest first, stable (the model's sort). */
	for (at = 0; at < c->nfaults && c->faults[at].severity >= f->severity;
	     at++) {
	}
	memmove(&c->faults[at + 1], &c->faults[at],
		sizeof(c->faults[0]) * (c->nfaults - at));
	c->faults[at] = *f;
	c->nfaults++;
	log4(c, EV(FAULT_RAISED), f->severity, f->part, f->failure,
	     f->maker_code, 4);
	if (f->severity != 0u && degraded && c->mode != ST(MODE_DEGRADED)) {
		(void)radiant_act_set_mode(c, ST(MODE_DEGRADED),
					   RADIANT_ACT_COMPONENT, ST(CR_NONE));
	}
	radiant_act_status_record(c, RADIANT_ACT_ST_FAULTS);
	if (c->kind != NULL && c->kind->on_fault != NULL) {
		c->kind->on_fault(c, f);
	}
	if (f->severity != 0u && degraded) {
		radiant_act_end_motion_for(c, R(FAULT));
	}
}

void radiant_act_clear_faults(struct radiant_act_core *c)
{
	for (uint8_t i = 0; i < c->nfaults; i++) {
		const struct radiant_act_fault *f = &c->faults[i];

		log4(c, EV(FAULT_CLEARED), f->severity, f->part, f->failure,
		     f->maker_code, 4);
	}
	c->nfaults = 0;
	if (c->mode == ST(MODE_DEGRADED)) {
		(void)radiant_act_set_mode(c, ST(MODE_MANUAL),
					   RADIANT_ACT_COMPONENT, ST(CR_NONE));
	}
	radiant_act_status_record(c, RADIANT_ACT_ST_FAULTS);
}

bool radiant_act_clear_fault(struct radiant_act_core *c,
			     const struct radiant_act_fault *f)
{
	for (uint8_t i = 0; i < c->nfaults; i++) {
		if (!fault_eq(&c->faults[i], f)) {
			continue;
		}
		struct radiant_act_fault gone = c->faults[i];

		memmove(&c->faults[i], &c->faults[i + 1],
			sizeof(c->faults[0]) * (c->nfaults - i - 1u));
		c->nfaults--;
		log4(c, EV(FAULT_CLEARED), gone.severity, gone.part,
		     gone.failure, gone.maker_code, 4);
		if (c->mode == ST(MODE_DEGRADED) && !radiant_act_fault_bit(c)) {
			(void)radiant_act_set_mode(c, ST(MODE_MANUAL),
						   RADIANT_ACT_COMPONENT,
						   ST(CR_NONE));
		}
		radiant_act_status_record(c, RADIANT_ACT_ST_FAULTS);
		return true;
	}
	return false;
}

/* ── Activity, battery, awake ───────────────────────────────────────────── */

uint8_t radiant_act_activity(const struct radiant_act_core *c)
{
	if (!c->cfg.activity_gated) {
		return ST(STATIONARY);
	}
	if (c->activity_source == 1) {
		return ST(ACTIVE);
	}
	if (c->has_stationary_until && c->now < c->stationary_until) {
		return ST(STATIONARY);
	}
	if (c->activity_source == 0) {
		return ST(STATIONARY);
	}
	return ST(UNKNOWN);
}

static void keep_awake(struct radiant_act_core *c)
{
	c->awake_until = c->now + (c->cfg.awake_ms != 0u ? (int64_t)c->cfg.awake_ms
							  : 30 * 60 * 1000);
	c->quiet_from = c->now + RADIANT_ACT_QUIET_FAST_MS;
}

/* From power-on: a component that is never given a command, in its box or
 * unpaired on a parked bike, must not beacon at the fast rate for ever. */
static void awake_from_power_on(struct radiant_act_core *c)
{
	c->awake_until = c->now + (c->cfg.power_on_awake_ms != 0u
					   ? (int64_t)c->cfg.power_on_awake_ms
					   : RADIANT_ACT_POWER_ON_AWAKE_MS);
}

void radiant_act_set_quiet(struct radiant_act_core *c, radiant_act_ms_t now,
			   bool quiet)
{
	c->now = now;
	if (quiet && !c->quiet) {
		c->quiet_from = now; /* the action's own wake is not a need */
	}
	c->quiet = quiet;
}

void radiant_act_set_sensor(struct radiant_act_core *c, radiant_act_ms_t now,
			    int8_t active)
{
	c->now = now;
	c->activity_source = active;
	if (active == 1) {
		c->has_stationary_until = false;
		keep_awake(c);
	}
}

void radiant_act_confirm_stationary(struct radiant_act_core *c,
				    radiant_act_ms_t now)
{
	c->now = now;
	c->has_stationary_until = true;
	c->stationary_until = now + 1000 * param_or(c, RADIANT_ACT_P_STATIONARY_HOLD, 60);
	keep_awake(c);
}

bool radiant_act_battery_low(const struct radiant_act_core *c)
{
	return c->has_battery && c->battery < c->cfg.low_battery;
}

/* Owner ruling 45: the manufacturer sets the critical threshold; unset, it
 * is half of low (rounded down, at least 1 when low is). An explicit one
 * stays below low: clamped, not refused, because low can change at run time
 * (parameter 26) and a threshold the rider lowers must not turn the
 * maker's critical level into a second low one. */
uint8_t radiant_act_critical_threshold(const struct radiant_act_core *c)
{
	uint8_t low = c->cfg.low_battery;
	uint8_t top;

	if (c->cfg.critical_battery == RADIANT_ACT_CRITICAL_DERIVED) {
		return (low == 1u) ? 1u : (uint8_t)(low / 2u);
	}
	top = low > 1u ? (uint8_t)(low - 1u) : low;
	return c->cfg.critical_battery < top ? c->cfg.critical_battery : top;
}

bool radiant_act_battery_critical(const struct radiant_act_core *c)
{
	return radiant_act_battery_low(c) &&
	       c->battery < radiant_act_critical_threshold(c);
}

bool radiant_act_battery_warns(const struct radiant_act_core *c)
{
	return radiant_act_battery_low(c) && !radiant_act_battery_critical(c);
}

/* Page 53's notice for a lost battery reading (Component.battery_unavailable,
 * BATTERY_FAULT_NO_READING): notice, battery, no signal. */
static const struct radiant_act_fault battery_no_reading = {
	.severity = 0, .part = 1, .failure = 3, .maker_code = 0xFF,
};

void radiant_act_battery_unavailable(struct radiant_act_core *c)
{
	/* again while unknown: the notice back if a CLEAR_FAULT took it (the
	 * reading is still lost), else nothing (raise_fault keeps one) */
	c->has_battery = true;  /* a sensor dead at boot: still a battery */
	c->battery_unknown = true;
	c->battery = 0xFF;   /* unknown: not low, so nothing is refused for it */
	c->battery_acted = 0u;  /* neither low nor critical (ruling 43) */
	radiant_act_raise_fault(c, &battery_no_reading, false);
}

void radiant_act_set_battery(struct radiant_act_core *c, uint8_t percent)
{
	uint8_t level;
	uint8_t acted = c->battery_acted;

	if (c->battery_unknown) {
		c->battery_unknown = false;
		(void)radiant_act_clear_fault(c, &battery_no_reading);
	}
	c->has_battery = true;
	c->battery = percent;
	/* owner ruling 43: act when the battery becomes low and again when it
	 * becomes critical, not at every reading, so a rider who overrode a
	 * low-battery fallback is not overruled by the next reading of the
	 * same level */
	level = radiant_act_battery_critical(c) ? 2u
		: radiant_act_battery_low(c) ? 1u : 0u;
	c->battery_acted = level;
	if (level <= acted) {
		return;
	}
	radiant_act_end_motion_for(c, R(BATTERY));
	if (c->kind != NULL && c->kind->on_low_battery != NULL) {
		c->kind->on_low_battery(c);
	}
}

/* ── Results: page 33 and the BLE report (7, 14.3, 15.3) ────────────────── */

static void page33(const struct radiant_act_core *c,
		   const struct radiant_act_proc *p, uint8_t out[8])
{
	struct radiant_act_p33 s = {
		.state = p->state,
		.slot = p->slot & 0x0Fu,
		.procedure = p->number,
		.reason = p->reason,
		.progress = p->progress,
		.remaining = p->remaining,
		.seq = c->seq,
		.reason_class = p->reason_class,
	};

	radiant_act_p33_encode(&s, out);
}

static void report(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	uint8_t page[8];

	page33(c, p, page);
	if (p->transport == RADIANT_ACT_TRANSPORT_RADIANT && p->has_counter) {
		tag_push(c, p->slot, p->counter, page);
	}
	if (p->transport == RADIANT_ACT_TRANSPORT_BLE && !p->internal &&
	    c->io.report != NULL) {
		c->io.report(c->io.user, p, !p->reported);
	}
	p->reported = true;
	status_push(c, page);
}

static bool last_counts(const struct radiant_act_proc *p)
{
	return p->cls != CLS(QUERY) && p->cls != CLS(SESSION);
}

void radiant_act_set(struct radiant_act_core *c, struct radiant_act_proc *p,
		     uint8_t state, int reason, int progress, int remaining)
{
	uint8_t i = radiant_act_proc_index(c, p);

	if (radiant_act_proc_terminal(p)) {
		return;
	}
	p->state = state;
	if (state == ST(CANCELLED)) {
		c->stop_ended = true;
	}
	if (reason >= 0) {
		p->reason = (uint8_t)reason;
	}
	if (state == ST(COMPLETED)) {
		p->progress = progress < 0 ? 100u : (uint8_t)progress;
		p->remaining = remaining < 0 ? 0u : (uint8_t)remaining;
	} else {
		if (progress >= 0) {
			p->progress = (uint8_t)progress;
		}
		if (remaining >= 0) {
			p->remaining = (uint8_t)remaining;
		}
	}
	if (last_counts(p)) {
		c->last_proc = i;
		radiant_act_state_page_changed(c);
	}
	report(c, p);
	if (radiant_act_proc_terminal(p)) {
		if (c->motion == i) {
			c->motion = NO_PROC;
		}
		if (p->executed) {
			log4(c, EV(PROCEDURE_ENDED), p->slot, p->state, p->reason,
			     p->opcode, 4);
		}
	}
	if (c->kind != NULL && c->kind->on_set != NULL) {
		c->kind->on_set(c, p, false);
	}
}

static struct radiant_act_proc *refuse(struct radiant_act_core *c,
				       struct radiant_act_proc *p,
				       uint8_t state, uint8_t reason)
{
	p->state = state;
	p->reason = reason;
	if (last_counts(p)) {
		c->last_proc = radiant_act_proc_index(c, p);
		radiant_act_state_page_changed(c);
	}
	report(c, p);
	return p;
}

void radiant_act_done(struct radiant_act_core *c, struct radiant_act_proc *p,
		      uint8_t basis)
{
	p->executed = p->cls == CLS(MOTION) || p->cls == CLS(MODE);
	radiant_act_set(c, p, ST(COMPLETED), basis, -1, -1);
}

static void set_rs(struct radiant_act_core *c, struct radiant_act_proc *p,
		   uint8_t state, uint8_t reason)
{
	radiant_act_set(c, p, state, reason, -1, -1);
}

void radiant_act_last(const struct radiant_act_core *c, uint8_t *state,
		      uint8_t *slot)
{
	if (c->last_proc == NO_PROC) {
		*state = ST(STATE_NONE);
		*slot = 15u;
		return;
	}
	const struct radiant_act_proc *p = &c->procs[c->last_proc];

	*state = p->state;
	*slot = p->slot < 15u ? (p->slot & 0x0Fu) : 15u;
}

void radiant_act_tag_page(struct radiant_act_core *c,
			  const struct radiant_act_proc *p,
			  const uint8_t page[8])
{
	if (p->has_counter) {
		tag_push(c, p->slot, p->counter, page);
	}
}

/* ── Authority (section 8) ──────────────────────────────────────────────── */

enum verdict { V_YES, V_NO, V_NOT_RIDING, V_IN_SERVICE, V_PUBLIC };

static enum verdict permission(uint8_t role, uint8_t cls)
{
	if (cls == CLS(INPUT)) {
		cls = CLS(MOTION);
	}
	switch (role) {
	case RADIANT_ACT_ROLE_RIDER:
	case RADIANT_ACT_ROLE_COORDINATOR:
	case RADIANT_ACT_ROLE_HEAD_UNIT:
		switch (cls) {
		case CLS(MOTION):
		case CLS(MODE):
		case CLS(QUERY):
			return V_YES;
		case CLS(CONFIG):
			return role == RADIANT_ACT_ROLE_HEAD_UNIT ? V_NOT_RIDING
								  : V_NO;
		default:
			return V_NO;
		}
	case RADIANT_ACT_ROLE_CONFIG_APP:
		switch (cls) {
		case CLS(MOTION):
		case CLS(CONFIG):
			return V_NOT_RIDING;
		case CLS(MODE):
		case CLS(CONTROLLERS):
		case CLS(QUERY):
			return V_YES;
		default:
			return V_NO;
		}
	case RADIANT_ACT_ROLE_SERVICE:
		switch (cls) {
		case CLS(MOTION):
			return V_IN_SERVICE;
		case CLS(MODE):
		case CLS(CONFIG):
		case CLS(SERVICE):
		case CLS(CONTROLLERS):
		case CLS(QUERY):
			return V_YES;
		default:
			return V_NO;
		}
	default: /* observer, and any unknown role */
		return cls == CLS(QUERY) ? V_PUBLIC : V_NO;
	}
}

/* 9: this role may command motion while riding, so its loss counts. */
static bool role_rides(uint8_t role)
{
	return permission(role, CLS(MOTION)) == V_YES;
}

static uint8_t rank_of(struct radiant_act_core *c, uint8_t slot,
		       const struct radiant_act_proc *p)
{
	const struct radiant_act_slot *s;

	if (slot == RADIANT_ACT_LOCAL) {
		return RADIANT_ACT_RANK_RIDER;
	}
	s = radiant_act_slot_of(c, slot);
	if (s == NULL) {
		return RADIANT_ACT_RANK_CONTROLLER;
	}
	if (s->role == RADIANT_ACT_ROLE_RIDER) {
		return RADIANT_ACT_RANK_RIDER;
	}
	if (p->reason_class == ST(CR_FORWARDED) && slot == c->primary_slot &&
	    c->kind != NULL && c->kind->forwardable != NULL &&
	    c->kind->forwardable(c, p->opcode)) {
		return RADIANT_ACT_RANK_RIDER;
	}
	return RADIANT_ACT_RANK_CONTROLLER;
}

static void end_override(struct radiant_act_core *c, uint8_t cause)
{
	bool auto_before;

	if (!c->override) {
		return;
	}
	radiant_act_void_undecided(c);
	auto_before = c->override_auto_before;
	c->override = false;
	log4(c, EV(OVERRIDE_ENDED), cause, 0, 0, 0, 1);
	if (auto_before && c->cfg.resume_after_override && cause != 2u) {
		c->mode = ST(MODE_AUTOMATIC);
	}
	radiant_act_state_page_changed(c);
}

bool radiant_act_override_active(struct radiant_act_core *c)
{
	int64_t timeout;

	if (!c->override) {
		return false;
	}
	timeout = param_or(c, RADIANT_ACT_P_OVERRIDE_TIMEOUT, 0);
	if (timeout != 0 && c->now - c->override_since >= timeout * 1000) {
		end_override(c, 0);
		return false;
	}
	return true;
}

/* STOP, CANCEL, and what the kind obeys as those (a tire's HOLD). */
static bool op_ends(struct radiant_act_core *c, uint8_t op)
{
	return op == OP(STOP) || op == OP(CANCEL) ||
	       (c->kind != NULL && c->kind->override_exempt != NULL &&
		c->kind->override_exempt(c, op));
}

static void override_note(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	bool mv = p->cls == CLS(MOTION) || p->cls == CLS(MODE);
	/* teach has put the mode aside: a STOP is obeyed there too (16.6) */
	uint8_t *mode = c->teach && c->mode == ST(MODE_SETUP)
				? &c->mode_before_setup
				: &c->mode;
	bool automatic = *mode == ST(MODE_AUTOMATIC) &&
			 !(c->kind != NULL && c->kind->auto_keeps_setpoint);

	if (p->rank != RADIANT_ACT_RANK_RIDER || !(mv || p->cls == CLS(INPUT))) {
		if (mv && !p->ended_nothing) {
			c->has_target_rank = true;
			c->target_rank = p->rank;
		}
		return;
	}
	if (p->opcode == OP(APPLY_PRESET) && radiant_act_override_active(c)) {
		end_override(c, 2);
		return;
	}
	if (p->opcode == OP(SET_MODE)) {
		if (radiant_act_override_active(c)) {
			end_override(c, 1);
		}
		return;
	}
	if (radiant_act_override_active(c)) {
		c->override_since = c->now;
	} else if (p->ended_nothing) {
		return;
	} else if (automatic ||
		   (c->has_target_rank &&
		    c->target_rank < RADIANT_ACT_RANK_RIDER)) {
		int64_t timeout = param_or(c, RADIANT_ACT_P_OVERRIDE_TIMEOUT, 0);

		radiant_act_void_undecided(c);
		c->override = true;
		c->override_slot = p->slot;
		c->override_since = c->now;
		c->override_auto_before = automatic;
		log4(c, EV(OVERRIDE_STARTED), p->slot, (uint8_t)(timeout & 0xFF),
		     (uint8_t)((timeout >> 8) & 0xFF), 0, 3);
		if (automatic) {
			*mode = ST(MODE_MANUAL);
		}
		radiant_act_state_page_changed(c);
	}
	if (!p->ended_nothing) {
		c->has_target_rank = true;
		c->target_rank = RADIANT_ACT_RANK_RIDER;
	}
}

uint8_t radiant_act_authority_slot(const struct radiant_act_core *c)
{
	if (c->override) {
		return c->override_slot;
	}
	if (c->motion != NO_PROC) {
		return c->procs[c->motion].slot;
	}
	return 0xFFu;
}

/* ── The command set and classes ────────────────────────────────────────── */

static uint16_t modes_count(uint16_t modes)
{
	uint16_t n = 0;

	for (; modes != 0u; modes &= (uint16_t)(modes - 1u)) {
		n++;
	}
	return n;
}

bool radiant_act_takes(const struct radiant_act_core *c, uint8_t op)
{
	const struct radiant_act_config *k = &c->cfg;
	bool motion = k->motion_ops_00 != 0u || k->motion_ops_20 != 0u;

	switch (op) {
	case OP(REQUEST_CONTROL):
	case OP(RELEASE_CONTROL):
	case OP(DESCRIBE):
	case OP(QUERY):
	case OP(GET_DESCRIPTOR):
	case OP(GET_PARAMETER):
	case OP(SET_PARAMETER):
	case OP(REMOVE_CONTROLLER):
	case OP(SET_ROLE):
	case OP(OPEN_WINDOW):
	case OP(CLEAR_FAULT):
		return true;
	case OP(ADD_CONTROLLER):
		if (k->has_ble) {
			return true;
		}
		break;
	case OP(STOP):
	case OP(CANCEL):
	case OP(INPUT):
	case OP(TEACH):
		if (motion) {
			return true;
		}
		break;
	case OP(SET_MODE):
		if (modes_count(k->modes) > 1u) {
			return true;
		}
		break;
	case OP(LOCK):
	case OP(UNLOCK):
		if (k->has_lock) {
			return true;
		}
		break;
	default:
		break;
	}
	if (op < 0x10u) {
		return ((k->motion_ops_00 | k->extra_ops_00) >> op) & 1u;
	}
	if (op < 0x20u) {
		return (k->kind_ops >> (op - 0x10u)) & 1u;
	}
	if (op < 0x30u) {
		return (k->motion_ops_20 >> (op - 0x20u)) & 1u;
	}
	return false;
}

void radiant_act_command_bitmaps(const struct radiant_act_core *c,
				 uint16_t sets[3])
{
	for (int b = 0; b < 3; b++) {
		sets[b] = 0;
		for (uint8_t i = 0; i < 16u; i++) {
			if (radiant_act_takes(c, (uint8_t)(b * 16 + i))) {
				sets[b] |= (uint16_t)(1u << i);
			}
		}
	}
}

static uint8_t op_class(const struct radiant_act_core *c,
			const struct radiant_act_fields *f)
{
	uint8_t op = f->opcode;

	if (op == OP(SET_PARAMETER)) {
		const struct radiant_act_param_def *pd =
			radiant_act_param_def(c, f->param);
		static const uint8_t setcls[4] = { CLS(CONFIG), CLS(MODE),
						   CLS(SERVICE), CLS(MOTION) };

		return pd != NULL && pd->set_class < 4u ? setcls[pd->set_class]
							: CLS(CONFIG);
	}
	if (op >= 0x10u && op <= 0x1Fu) {
		uint8_t k = c->kind != NULL ? c->kind->kind_op_class[op - 0x10u] : 0u;

		return k != 0u ? k : CLS(MOTION);
	}
	return radiant_act_common_class(op);
}

/* ── Validation (15.2) ──────────────────────────────────────────────────── */

#define PRESENT(f, i) (((f)->present >> (i)) & 1u)

static int32_t fp(const struct radiant_act_fields *f, uint8_t i, int32_t dflt)
{
	return PRESENT(f, i) ? f->p[i] : dflt;
}

static bool validate_map_entry(const uint8_t e[5])
{
	if (is_all(e, 5, 0xFF)) {
		return true;
	}
	uint8_t sel = (e[0] >> 4) & 3u;
	uint8_t a = e[3] & 0x0Fu;

	return !(sel > RADIANT_ACT_SEL_FUNCTION || a == 10u || a == 11u ||
		 a == 12u || a == 13u || a == 15u || (e[3] >> 4) == 15u);
}

static bool validate(struct radiant_act_core *c, struct radiant_act_proc *p,
		     uint8_t *state, uint8_t *reason)
{
	const struct radiant_act_fields *f = &p->f;
	const struct radiant_act_param_def *pd;
	uint8_t op = p->opcode;

	*state = ST(REJECTED);
	switch (op) {
	case OP(STEP):
		if (fp(f, 1, 1) == 0) {
			*reason = R(OUT_OF_RANGE);
			return true;
		}
		break;
	case OP(INPUT):
		if (fp(f, 3, 0) > (int32_t)RADIANT_ACT_ACTION_HELD) {
			*reason = R(INVALID_PARAMETER);
			return true;
		}
		break;
	case OP(SET_MODE): {
		int32_t m = fp(f, 0, -1);

		if (m < 0 || m > 15 || ((c->cfg.modes >> m) & 1u) == 0u) {
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		break;
	}
	case OP(OPEN_WINDOW): {
		int32_t w = fp(f, 0, -1);

		if (w != RADIANT_ACT_WINDOW_REMOTE && w != RADIANT_ACT_WINDOW_APP) {
			*reason = R(INVALID_PARAMETER);
			return true;
		}
		break;
	}
	case OP(SET_ROLE):
		if (fp(f, 1, 0xFF) > (int32_t)RADIANT_ACT_ROLE_OBSERVER ||
		    radiant_act_slot_of(c, (uint8_t)fp(f, 0, 0xFF)) == NULL) {
			*reason = R(OUT_OF_RANGE);
			return true;
		}
		break;
	case OP(REMOVE_CONTROLLER):
		if (radiant_act_slot_of(c, (uint8_t)fp(f, 0, 0xFF)) == NULL) {
			*reason = R(OUT_OF_RANGE);
			return true;
		}
		break;
	case OP(ADD_CONTROLLER):
		if (f->role > RADIANT_ACT_ROLE_OBSERVER) {
			*reason = R(OUT_OF_RANGE);
			return true;
		}
		break;
	case OP(SET_PARAMETER):
		pd = radiant_act_param_def(c, f->param);
		if (pd == NULL || !(pd->flags & RADIANT_ACT_PD_WRITABLE)) {
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		if (f->incomplete) {
			/* the value is not the length its type fixes (15.1) */
			*reason = R(INVALID_PARAMETER);
			return true;
		}
		if (pd->flags & RADIANT_ACT_PD_LIST) {
			if ((f->has_index ? f->index : 0xFFu) >= pd->list_length) {
				*reason = R(OUT_OF_RANGE);
				return true;
			}
			if (pd->pid == RADIANT_ACT_P_INPUT_MAP) {
				uint8_t e[5];

				radiant_act_put_le(e, f->value, 5);
				if (!validate_map_entry(e)) {
					*reason = R(INVALID_PARAMETER);
					return true;
				}
			}
			return false;
		} else {
			int64_t v = signed_value(pd->type, f->value, f->value_len);

			if (((pd->flags & RADIANT_ACT_PD_HAS_MIN) && v < pd->minimum) ||
			    ((pd->flags & RADIANT_ACT_PD_HAS_MAX) && v > pd->maximum)) {
				*reason = R(OUT_OF_RANGE);
				return true;
			}
			if (c->kind != NULL && c->kind->validate_parameter != NULL) {
				return c->kind->validate_parameter(c, pd->pid, v,
								   state, reason);
			}
			return false;
		}
	case OP(GET_PARAMETER):
		if (radiant_act_param_def(c, f->param) == NULL) {
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		break;
	case OP(GET_DESCRIPTOR):
		if (radiant_act_param_def(c, (uint8_t)fp(f, 0, 0)) == NULL) {
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		break;
	case OP(TEACH):
		if (fp(f, 0, 0xFF) > 3) {
			*reason = R(INVALID_PARAMETER);
			return true;
		}
		break;
	default:
		break;
	}
	if (c->kind != NULL && c->kind->validate != NULL) {
		return c->kind->validate(c, p, state, reason);
	}
	return false;
}

/* ── Forward declarations ───────────────────────────────────────────────── */

static void s28_confirm(struct radiant_act_core *c, struct radiant_act_slot *s);
static void s28_request_control_accepted(struct radiant_act_core *c,
					 struct radiant_act_slot *s,
					 const struct radiant_act_proc *p);
static void s28_window_opened(struct radiant_act_core *c);
static void s28_window_closed(struct radiant_act_core *c);
static void s28_power_lost(struct radiant_act_core *c);
static bool remove_slot(struct radiant_act_core *c, uint8_t index,
			uint8_t cause);
static bool s28_may_remove(struct radiant_act_core *c,
			   const struct radiant_act_slot *s);
static void s28_slot_removed(struct radiant_act_core *c,
			     const struct radiant_act_slot *s);
static void s28_session_started(struct radiant_act_core *c);
static bool s28_subpage3(struct radiant_act_core *c,
			 struct radiant_act_p49 *out);
static bool s28_keyed(const struct radiant_act_core *c);
static void s28_page60_over(struct radiant_act_core *c);
static void gesture_end(struct radiant_act_core *c, struct radiant_act_gesture *g,
			uint8_t cause);
static bool teach_capture(struct radiant_act_core *c, struct radiant_act_proc *p);
static void teach_end(struct radiant_act_core *c);
static void op_input(struct radiant_act_core *c, struct radiant_act_proc *p);
static void op_query(struct radiant_act_core *c, struct radiant_act_proc *p);
static void op_teach(struct radiant_act_core *c, struct radiant_act_proc *p);
static void op_get_descriptor(struct radiant_act_core *c,
			      struct radiant_act_proc *p);
static void op_get_parameter(struct radiant_act_core *c,
			     struct radiant_act_proc *p);
static void op_set_parameter(struct radiant_act_core *c,
			     struct radiant_act_proc *p);
static void send_resolved(struct radiant_act_core *c,
			  const struct radiant_act_slot *s,
			  const struct radiant_act_proc *p);
static bool private_query(struct radiant_act_core *c,
			  const struct radiant_act_proc *p);
static void stop_motion_cmd(struct radiant_act_core *c,
			    struct radiant_act_proc *p);

/* ── The window and the table (10.2, 10.3, 12.20) ───────────────────────── */

static void close_window(struct radiant_act_core *c)
{
	c->window = RADIANT_ACT_WINDOW_CLOSED;
	c->window_until = NEVER;
	if (c->cfg.has_radiant) {
		s28_window_closed(c);
	}
	radiant_act_status_record(c, RADIANT_ACT_ST_SESSIONS);
}

int radiant_act_open_window(struct radiant_act_core *c, radiant_act_ms_t now,
			    uint8_t window, uint8_t slot)
{
	c->now = now;
	if (window != RADIANT_ACT_WINDOW_REMOTE && window != RADIANT_ACT_WINDOW_APP) {
		return -EINVAL;
	}
	if (c->windows_held) {
		return -EIO;
	}
	c->window = window;
	c->window_until = now + RADIANT_ACT_WINDOW_MS;
	if (c->cfg.has_radiant) {
		s28_window_opened(c);
	}
	if (slot == RADIANT_ACT_LOCAL) {
		radiant_act_confirm_stationary(c, now);
	}
	radiant_act_status_record(c, RADIANT_ACT_ST_SESSIONS);
	return 0;
}

void radiant_act_close_window(struct radiant_act_core *c, radiant_act_ms_t now)
{
	c->now = now;
	if (c->window != RADIANT_ACT_WINDOW_CLOSED) {
		close_window(c);
	}
}

/* The RadiANT slot that has this K_slot. By the key itself: record 7 of the description
 * replaces the slot's `id`. Not an open one, since all of those have the same key. */
static struct radiant_act_slot *key_slot(struct radiant_act_core *c, const uint8_t key[16])
{
	for (uint8_t i = 0; i < c->cfg.table_size; i++) {
		struct radiant_act_slot *s = &c->slots[i];

		if (s->used && s->has_key && s->route != RADIANT_ACT_ROUTE_OPEN &&
		    memcmp(s->k_slot, key, sizeof(s->k_slot)) == 0) {
			return s;
		}
	}
	return NULL;
}

static uint8_t free_slots(const struct radiant_act_core *c)
{
	return (uint8_t)(c->cfg.table_size - radiant_act_used_slots(c));
}

static int room_needed(const struct radiant_act_core *c, uint8_t role)
{
	int needed = 0;

	for (uint8_t keep = 0; keep < 6u; keep++) {
		int have = 0;

		if (keep == role || c->cfg.room[keep] == 0u) {
			continue;
		}
		for (uint8_t i = 0; i < c->cfg.table_size; i++) {
			have += c->slots[i].used && c->slots[i].role == keep ? 1 : 0;
		}
		if (c->cfg.room[keep] > have) {
			needed += c->cfg.room[keep] - have;
		}
	}
	return needed;
}

uint8_t radiant_act_room_for(const struct radiant_act_core *c, uint8_t role)
{
	int left = (int)free_slots(c) - room_needed(c, role);

	return left < 0 ? 0u : (uint8_t)left;
}

static bool remove_slot(struct radiant_act_core *c, uint8_t index, uint8_t cause)
{
	struct radiant_act_slot gone;
	bool map_changed = false;

	if (index >= c->cfg.table_size || !c->slots[index].used) {
		return false;
	}
	if (!s28_may_remove(c, &c->slots[index])) {
		return false;
	}
	gone = c->slots[index];
	/* the freed entry keeps no key (C6): K_slot and K_sess are wiped */
	radiant_sec_wipe(c->slots[index].k_slot, sizeof(c->slots[index].k_slot));
	radiant_sec_key_destroy(&c->slots[index].k_sess);
	c->slots[index].has_key = false;
	c->slots[index].used = false;
	if (c->removed_key_valid) {
		radiant_sec_key_destroy(&c->removed_k_sess);
	}
	c->removed_key_valid = gone.has_key;
	c->removed_answered = false;
	c->removed_late = false;        /* it was the slot before this one's */
	c->removed_slot = index;
	if (gone.has_key) {
		c->removed_k_sess = gone.k_sess; /* its own removal's answer */
	}
	for (uint8_t g = 0; g < RADIANT_ACT_GESTURES; g++) {
		if (c->gestures[g].used && c->gestures[g].slot == index) {
			c->gestures[g].used = false;
		}
	}
	for (uint8_t e = 0; e < RADIANT_ACT_MAP_ENTRIES; e++) {
		if ((c->map_used >> e) & 1u &&
		    (c->input_map[e][0] & 0x0Fu) == index) {
			c->map_used &= (uint16_t)~(1u << e);
			memset(c->input_map[e], 0xFF, 5);
			map_changed = true;
		}
	}
	c->state_rev++;
	log4(c, EV(CONTROLLER_REMOVED), index, gone.role, cause, 0, 3);
	radiant_act_status_record(c, RADIANT_ACT_ST_SESSIONS);
	nvm(c, RADIANT_ACT_NVM_SLOT, index);
	if (map_changed) {
		/* else a restart gives its entries to the next one in this slot */
		nvm(c, RADIANT_ACT_NVM_INPUT_MAP, 0);
	}
	s28_slot_removed(c, &gone);
	radiant_sec_wipe(&gone, sizeof(gone));
	return true;
}

/* _add_slot: the slot index, or a negative refusal reason. */
static int add_slot(struct radiant_act_core *c, uint8_t role, uint8_t transport,
		    uint8_t route, const uint8_t *k_slot, const uint8_t *address,
		    uint8_t id_type, const uint8_t *id)
{
	struct radiant_act_slot *same = NULL;
	struct radiant_act_slot *s;
	uint8_t index = 0xFF;

	if (transport == RADIANT_ACT_TRANSPORT_BLE && address != NULL) {
		/* by its address: once it has sent record 7 its `id` is that */
		int held = radiant_act_ble_slot(c, address);

		same = held >= 0 ? &c->slots[held] : NULL;
	}

	if (route == RADIANT_ACT_ROUTE_OPEN && same == NULL) {
		int open = 0;
		int victim = -1;
		int limit = (int)c->cfg.table_size - 2;

		for (uint8_t i = 0; i < c->cfg.table_size; i++) {
			const struct radiant_act_slot *o = &c->slots[i];

			if (!o->used || o->route != RADIANT_ACT_ROUTE_OPEN) {
				continue;
			}
			open++;
			if (victim < 0 || o->last_used < c->slots[victim].last_used) {
				victim = i;
			}
		}
		if (open >= limit && victim >= 0) {
			(void)remove_slot(c, (uint8_t)victim, 0);
		}
	}
	if (same == NULL && (free_slots(c) == 0u ||
			     (int)free_slots(c) - 1 < room_needed(c, role))) {
		log4(c, EV(PAIRING_REFUSED), role, R(CONTROLLERS_FULL), transport,
		     0, 3);
		return -(int)R(CONTROLLERS_FULL);
	}
	if (same != NULL) {
		index = same->index;
		(void)remove_slot(c, index, 2);
	} else {
		for (uint8_t i = 0; i < c->cfg.table_size; i++) {
			if (!c->slots[i].used) {
				index = i;
				break;
			}
		}
	}
	tag_drop(c, index);
	s = &c->slots[index];
	memset(s, 0, sizeof(*s));
	s->used = true;
	s->index = index;
	s->role = role;
	s->transport = transport;
	s->route = route;
	s->battery = 0xFF;
	s->battery_status = 0xFF;
	if (k_slot != NULL) {
		s->has_key = true;
		memcpy(s->k_slot, k_slot, 16);
		(void)radiant_act_key_id(k_slot, &s->key_id);
		(void)radiant_act_k_sess(k_slot, c->session_id, c->cfg.devnum,
					 &s->k_sess);
	}
	if (address != NULL) {
		memcpy(s->address, address, 6);
	}
	s->id_type = id_type;
	if (id_type != RADIANT_ACT_ID_NONE) {
		memcpy(s->id, id, id_len(id_type));
	}
	s->last_used = c->now;
	slot_reset_session(s);
	c->state_rev++;
	log4(c, EV(CONTROLLER_ADDED), index, role, transport, route, 4);
	radiant_act_status_record(c, RADIANT_ACT_ST_SESSIONS);
	nvm(c, RADIANT_ACT_NVM_SLOT, index);
	return index;
}

/* _pairing_role: the role a route gives, or 0xFF (refused). */
static uint8_t pairing_role(const struct radiant_act_core *c, uint8_t route,
			    uint8_t role)
{
	if (route == RADIANT_ACT_ROUTE_WINDOW) {
		if (c->window == RADIANT_ACT_WINDOW_CLOSED ||
		    c->now >= c->window_until) {
			return 0xFF;
		}
		return c->window == RADIANT_ACT_WINDOW_REMOTE
			       ? RADIANT_ACT_ROLE_RIDER
			       : RADIANT_ACT_ROLE_CONFIG_APP;
	}
	if (route == RADIANT_ACT_ROUTE_OPEN) {
		if (param_or(c, RADIANT_ACT_P_PAIRING_POLICY, 0) !=
			    RADIANT_ACT_POLICY_OPEN ||
		    c->cfg.open_role == RADIANT_ACT_ROLE_NONE) {
			return 0xFF;
		}
		return c->cfg.open_role;
	}
	return role;
}

int radiant_act_pair_radiant(struct radiant_act_core *c, radiant_act_ms_t now,
			     const uint8_t k_slot[16], uint8_t route,
			     uint8_t role, bool pending)
{
	int got;

	c->now = now;
	role = pairing_role(c, route, role);
	if (role == 0xFFu) {
		log4(c, EV(PAIRING_REFUSED), 0xFF, R(NOT_PERMITTED),
		     RADIANT_ACT_TRANSPORT_RADIANT, 0, 3);
		return -(int)R(NOT_PERMITTED);
	}
	got = add_slot(c, role, RADIANT_ACT_TRANSPORT_RADIANT, route, k_slot, NULL,
		       RADIANT_ACT_ID_NONE, NULL);
	if (got < 0) {
		return got;
	}
	c->slots[got].pending = pending;
	if (route == RADIANT_ACT_ROUTE_WINDOW) {
		close_window(c);
	}
	return got;
}

/* ── The session class (10.3, 16.4) ─────────────────────────────────────── */

static void end_slot_activity(struct radiant_act_core *c, uint8_t index,
			      uint8_t cause_override);

static bool desc_complete(const struct radiant_act_slot *s)
{
	uint8_t count, need;

	if ((s->desc_have & 1u) == 0u) {
		return false;
	}
	count = (s->desc[0][2] >> 2) & 0x1Fu;
	need = (uint8_t)((count + 2u) / 3u);
	for (uint8_t r = 1; r <= need; r++) {
		if (r >= RADIANT_ACT_DESC_RECORDS || !((s->desc_have >> r) & 1u)) {
			return false;
		}
	}
	return true;
}

static struct radiant_act_proc *session_command(struct radiant_act_core *c,
						struct radiant_act_slot *s,
						struct radiant_act_proc *p)
{
	const struct radiant_act_fields *f = &p->f;

	if (p->opcode == OP(REQUEST_CONTROL)) {
		uint8_t rev = (uint8_t)fp(f, 0, 0xFF);

		if (s->pending && s->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
			s28_confirm(c, s);
		}
		if (rev != 0xFFu && !(s->has_desc_rev && s->desc_rev == rev)) {
			return refuse(c, p, ST(REJECTED), R(NOT_CONFIGURED));
		}
		s->session_active = true;
		s->battery = (uint8_t)fp(f, 1, 0xFF);
		s->battery_status = (uint8_t)fp(f, 2, 0xFF);
		radiant_act_status_record(c, RADIANT_ACT_ST_SESSIONS);
		radiant_act_done(c, p, ST(BASIS_MEASURED));
		if (s->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
			s28_request_control_accepted(c, s, p);
		}
	} else if (p->opcode == OP(RELEASE_CONTROL)) {
		s->session_active = false;
		end_slot_activity(c, s->index, 1);
		radiant_act_done(c, p, ST(BASIS_MEASURED));
	} else { /* Describe Controller */
		int32_t rec = fp(f, 0, 0xFF);
		uint8_t data[7];

		for (uint8_t i = 0; i < 7u; i++) {
			data[i] = (uint8_t)fp(f, i, 0xFF);
		}
		if (rec < 0 || rec > 7) {
			return refuse(c, p, ST(REJECTED), R(INVALID_PARAMETER));
		}
		if (rec == 0) {
			s->desc_have = 0;
			s->desc_held = false;
		}
		memcpy(s->desc[rec], data, 7);
		s->desc_have |= (uint8_t)(1u << rec);
		if (rec == 7 && s->transport != RADIANT_ACT_TRANSPORT_RADIANT) {
			/* self-declared: it may free its own old slot, not another role's */
			for (uint8_t i = 0; i < c->cfg.table_size; i++) {
				struct radiant_act_slot *o = &c->slots[i];

				if (o->used && o != s && o->transport == s->transport &&
				    o->role == s->role &&
				    id_equal(o, RADIANT_ACT_ID_RECORD7, &data[1])) {
					(void)remove_slot(c, i, 2);
				}
			}
		}
		if (rec == 7) {
			s->id_type = RADIANT_ACT_ID_RECORD7;
			memcpy(s->id, &data[1], 4);
		}
		if ((rec == 7 || (s->transport == RADIANT_ACT_TRANSPORT_BLE &&
				  desc_complete(s))) &&
		    (s->desc_have & 1u)) {
			s->has_desc_rev = true;
			s->desc_rev = s->desc[0][1];
			s->desc_held = true;
			nvm(c, RADIANT_ACT_NVM_SLOT, s->index);
			c->state_rev++;
			if (c->kind != NULL && c->kind->on_description != NULL) {
				c->kind->on_description(c, s);
			}
			radiant_act_done(c, p, ST(BASIS_MEASURED));
			send_resolved(c, s, p);
			return p;
		}
		radiant_act_done(c, p, ST(BASIS_MEASURED));
	}
	return p;
}

/* ── The common handlers ────────────────────────────────────────────────── */

void radiant_act_lock_now(struct radiant_act_core *c, uint8_t slot)
{
	c->locked = true;
	log4(c, EV(LOCK_CHANGED),
	     c->kind != NULL && c->kind->lock_state != NULL ? c->kind->lock_state(c)
							     : 1u,
	     slot, 0, 0, 2);
	radiant_act_status_record(c, RADIANT_ACT_ST_MODE);
	radiant_act_state_page_changed(c);
	nvm(c, RADIANT_ACT_NVM_LOCK, 0);
	radiant_act_end_motion_for(c, R(LOCKED));
}

static void op_set_mode(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	uint8_t mode = (uint8_t)fp(&p->f, 0, 0);

	if (c->mode == mode) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	if (c->mode == ST(MODE_DEGRADED) && radiant_act_fault_bit(c)) {
		set_rs(c, p, ST(BLOCKED), R(FAULT));
		return;
	}
	(void)radiant_act_set_mode(c, mode, p->slot, p->reason_class);
	if (c->kind != NULL && c->kind->on_mode_changed != NULL) {
		c->kind->on_mode_changed(c);
	}
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

static void op_unlock(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	if (!c->locked) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	if (radiant_act_activity(c) != ST(STATIONARY)) {
		set_rs(c, p, ST(BLOCKED), R(NOT_STATIONARY));
		return;
	}
	c->locked = false;
	log4(c, EV(LOCK_CHANGED),
	     c->kind != NULL && c->kind->lock_state != NULL ? c->kind->lock_state(c)
							     : 0u,
	     p->slot, 0, 0, 2);
	radiant_act_status_record(c, RADIANT_ACT_ST_MODE);
	radiant_act_state_page_changed(c);
	nvm(c, RADIANT_ACT_NVM_LOCK, 0);
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

/* False: the role would take room kept for others, and stays as it was. */
static bool set_role(struct radiant_act_core *c, struct radiant_act_slot *s, uint8_t role)
{
	uint8_t was = s->role;

	/* the room kept by role (12.20) holds here too: a new role may
	 * not leave less free than the other roles keep (follow-up
	 * accepted 2026-12-19; the slot counts as the new role) */
	s->role = role;
	if (role != was && (int)free_slots(c) < room_needed(c, role)) {
		s->role = was;
		return false;
	}
	if (!role_rides(was)) {
		s->heard = false; /* not yet as one that may move it */
	}
	c->state_rev++;
	nvm(c, RADIANT_ACT_NVM_SLOT, s->index);
	return true;
}

static void op_add_controller(struct radiant_act_core *c,
			      struct radiant_act_proc *p)
{
	const struct radiant_act_fields *f = &p->f;
	int got;

	if (c->windows_held) {
		/* the next start would remove it with the rest */
		set_rs(c, p, ST(REJECTED), R(NOT_PERMITTED));
		return;
	}
	if (f->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
		struct radiant_act_slot *s = key_slot(c, f->key);

		if (s != NULL) {
			/* Added before: the app may not have had the answer. The slot
			 * stays with its counters, or a frame recorded earlier in
			 * this session would count as new under the same key. */
			got = set_role(c, s, f->role) ? (int)s->index
						      : -(int)R(CONTROLLERS_FULL);
		} else {
			got = add_slot(c, f->role, RADIANT_ACT_TRANSPORT_RADIANT,
				       RADIANT_ACT_ROUTE_APP, f->key, NULL,
				       RADIANT_ACT_ID_KEY, f->key);
		}
	} else {
		got = add_slot(c, f->role, RADIANT_ACT_TRANSPORT_BLE,
			       RADIANT_ACT_ROUTE_APP, NULL, f->address,
			       RADIANT_ACT_ID_ADDRESS, f->address);
	}
	if (got < 0) {
		set_rs(c, p, ST(REJECTED), (uint8_t)-got);
		return;
	}
	p->response[0] = (uint8_t)got;
	p->response_len = 1;
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

/* The core's handler of an opcode: false when it has none. */
static bool core_handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	const struct radiant_act_fields *f = &p->f;

	switch (p->opcode) {
	case OP(QUERY):
		op_query(c, p);
		return true;
	case OP(STOP):
	case OP(CANCEL):
		if (!c->cfg.moving) {
			return false;
		}
		stop_motion_cmd(c, p);
		return true;
	case OP(SET_MODE):
		op_set_mode(c, p);
		return true;
	case OP(INPUT):
		op_input(c, p);
		return true;
	case OP(APPLY_PRESET):
	case OP(RESTORE_PREVIOUS):
		set_rs(c, p, ST(REJECTED), R(NOT_SUPPORTED));
		return true;
	case OP(LOCK):
		if (c->locked) {
			radiant_act_done(c, p, ST(BASIS_ALREADY));
		} else {
			radiant_act_lock_now(c, p->slot);
			radiant_act_done(c, p, ST(BASIS_MEASURED));
		}
		return true;
	case OP(UNLOCK):
		op_unlock(c, p);
		return true;
	case OP(CLEAR_FAULT):
		if (c->nfaults == 0u) {
			radiant_act_done(c, p, ST(BASIS_ALREADY));
		} else {
			radiant_act_clear_faults(c);
			radiant_act_done(c, p, ST(BASIS_MEASURED));
		}
		return true;
	case OP(CALIBRATE):
		c->config_rev++;
		log4(c, EV(CALIBRATION), (uint8_t)fp(f, 0, 0), 0, 0, 0, 2);
		radiant_act_done(c, p, ST(BASIS_MEASURED));
		return true;
	case OP(RESET_COUNTERS):
		if (c->kind != NULL && c->kind->reset_counters != NULL) {
			c->kind->reset_counters(c, (uint8_t)fp(f, 0, 0xFF));
		}
		radiant_act_done(c, p, ST(BASIS_MEASURED));
		return true;
	case OP(GET_DESCRIPTOR):
		op_get_descriptor(c, p);
		return true;
	case OP(GET_PARAMETER):
		op_get_parameter(c, p);
		return true;
	case OP(SET_PARAMETER):
		op_set_parameter(c, p);
		return true;
	case OP(ADD_CONTROLLER):
		op_add_controller(c, p);
		return true;
	case OP(REMOVE_CONTROLLER):
		if (!remove_slot(c, (uint8_t)fp(f, 0, 0xFF), 0)) {
			set_rs(c, p, ST(FAILED), R(FAULT));
		} else {
			radiant_act_done(c, p, ST(BASIS_MEASURED));
		}
		return true;
	case OP(SET_ROLE):
		if (!set_role(c, radiant_act_slot_of(c, (uint8_t)fp(f, 0, 0xFF)),
			      (uint8_t)fp(f, 1, 0))) {
			set_rs(c, p, ST(REJECTED), R(CONTROLLERS_FULL));
			return true;
		}
		radiant_act_done(c, p, ST(BASIS_MEASURED));
		return true;
	case OP(OPEN_WINDOW):
		if (radiant_act_open_window(c, c->now, (uint8_t)fp(f, 0, 0),
					    p->slot) != 0) {
			set_rs(c, p, ST(REJECTED), R(NOT_PERMITTED));
			return true;
		}
		radiant_act_done(c, p, ST(BASIS_MEASURED));
		return true;
	case OP(TEACH):
		op_teach(c, p);
		return true;
	default:
		return false;
	}
}

/* ── The common command pipeline (6, 8, 14.1, 15) ───────────────────────── */

static int64_t proc_age(const struct radiant_act_core *c,
			const struct radiant_act_proc *p)
{
	return p->age0_ms + (c->now - p->arrived);
}

static int64_t default_max_age(const struct radiant_act_core *c)
{
	return 10 * param_or(c, RADIANT_ACT_P_DEFAULT_MAX_AGE, 100);
}

/* _command: run one command through the common checks, then the handler.
 * Returns the procedure (already reported). */
static struct radiant_act_proc *command(struct radiant_act_core *c,
					uint8_t slot_index, uint8_t transport,
					const struct radiant_act_fields *f,
					bool has_counter, uint32_t counter,
					int64_t age0, int64_t max_age,
					uint16_t number)
{
	struct radiant_act_proc *p = proc_new(c);
	struct radiant_act_slot *s;
	enum verdict verdict;
	uint8_t st, rs;
	uint8_t op = f->opcode;
	bool ends = op_ends(c, op);

	p->slot = slot_index;
	p->number = number;
	p->opcode = op;
	p->f = *f;
	p->cls = op_class(c, f);
	p->transport = transport;
	p->has_counter = has_counter;
	p->counter = counter;
	p->arrived = c->now;
	p->age0_ms = age0;
	p->reason_class = f->reason == 0xFFu ? ST(CR_NONE) : (uint8_t)(f->reason >> 4);
	p->max_age_ms = max_age;
	s = radiant_act_slot_of(c, slot_index);
	p->rank = rank_of(c, slot_index, p);
	if (s != NULL) {
		s->last_used = c->now;
		/* 9: any controller whose role may command motion while riding
		 * (rider remote, bike coordinator, head unit) keeps the
		 * communication-loss timer alive, not the rider rank alone
		 * (owner ruling 2026-12-19): a bridge driving a fan from a
		 * head-unit slot holds it as a rider remote would. */
		if (p->rank == RADIANT_ACT_RANK_RIDER ||
		    role_rides(s->role)) {
			c->last_rider_heard = c->now;
			if (!s->heard) {
				s->heard = true;
				if (!s->pending) { /* else stored confirmed */
					nvm(c, RADIANT_ACT_NVM_SLOT, slot_index);
				}
			}
			/* 9: *at fallback* is a current state, and the timer
			 * that set it runs again from here; a critical battery
			 * keeps it (owner ruling 43: no command, STOP
			 * included, overrides it) */
			if (!c->at_fallback) {
				c->comm_loss_acted = false;
			} else if (!radiant_act_battery_critical(c)) {
				c->at_fallback = false;
				c->comm_loss_acted = false;
				radiant_act_state_page_changed(c);
			}
		}
	}
	keep_awake(c);
	if (!radiant_act_takes(c, op) ||
	    (op == OP(ADD_CONTROLLER) && transport != RADIANT_ACT_TRANSPORT_BLE)) {
		p->opcode_unknown = true;
		return refuse(c, p, ST(REJECTED), R(NOT_SUPPORTED));
	}
	if (s == NULL) {
		return refuse(c, p, ST(REJECTED), R(NOT_PERMITTED));
	}
	if (s->pending && op != OP(REQUEST_CONTROL)) {
		return refuse(c, p, ST(REJECTED), R(NOT_PERMITTED));
	}
	/* 14.1 check 7, the age: the last of the frame's checks, ahead of the
	 * role, the parameters and the state the opcode's own checks read */
	if (proc_age(c, p) > p->max_age_ms) {
		if (op == OP(REQUEST_CONTROL) && s->pending &&
		    s->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
			s28_confirm(c, s); /* whatever its result (28.1.6) */
		}
		return refuse(c, p, ST(EXPIRED), R(NONE));
	}
	if (p->cls == CLS(SESSION)) {
		return session_command(c, s, p);
	}
	if (!s->session_active) {
		if (p->cls != CLS(INPUT)) {
			return refuse(c, p, ST(REJECTED), R(STALE_SESSION));
		}
		/* The first press after a restart is delivered with no added
		 * latency (owner ruling 2026-12-19): an input verified under
		 * this session opens the slot's control session, as Request
		 * Control would, instead of waiting behind it. */
		s->session_active = true;
		radiant_act_status_record(c, RADIANT_ACT_ST_SESSIONS);
	}
	verdict = permission(s->role, p->cls);
	if (op == OP(REMOVE_CONTROLLER) && PRESENT(f, 0) && f->p[0] == slot_index) {
		verdict = V_YES; /* its own slot (28.1.6) */
	}
	if (ends && verdict != V_NO) {
		verdict = V_YES; /* 8, 9: obeyed in every activity state and mode */
	}
	if (verdict == V_NO) {
		return refuse(c, p, ST(REJECTED), R(NOT_PERMITTED));
	}
	if (verdict == V_PUBLIC && private_query(c, p)) {
		return refuse(c, p, ST(REJECTED), R(NOT_PERMITTED));
	}
	if (validate(c, p, &st, &rs)) {
		return refuse(c, p, st, rs);
	}
	if (verdict == V_NOT_RIDING && radiant_act_activity(c) != ST(STATIONARY)) {
		return refuse(c, p, ST(BLOCKED), R(NOT_STATIONARY));
	}
	if (verdict == V_IN_SERVICE && c->mode != ST(MODE_SERVICE)) {
		return refuse(c, p, ST(BLOCKED), R(MODE));
	}
	if (p->cls == CLS(CONFIG)) {
		if (c->has_config_holder && c->config_holder != slot_index &&
		    c->now - c->config_holder_t < RADIANT_ACT_CONFIG_QUIET_MS) {
			const struct radiant_act_slot *h =
				radiant_act_slot_of(c, c->config_holder);

			if (h != NULL && h->session_active) {
				return refuse(c, p, ST(REJECTED), R(CONFIG_HELD));
			}
		}
		c->has_config_holder = true;
		c->config_holder = slot_index;
		c->config_holder_t = c->now;
	}
	if (c->teach && !ends && (p->cls == CLS(MOTION) || p->cls == CLS(INPUT)) &&
	    !(p->cls == CLS(INPUT) && teach_capture(c, p))) {
		if (radiant_act_proc_terminal(p)) {
			return p;
		}
		return refuse(c, p, ST(BLOCKED), R(MODE));
	}
	if (radiant_act_proc_terminal(p)) {
		return p;
	}
	if ((p->cls == CLS(MOTION) || p->cls == CLS(MODE)) && !ends &&
	    op != OP(KEEP_ALIVE) && p->rank < RADIANT_ACT_RANK_RIDER &&
	    radiant_act_override_active(c)) {
		return refuse(c, p, ST(BLOCKED), R(OVERRIDDEN));
	}
	if (ends) {
		radiant_act_void_undecided(c);
	}
	c->stop_ended = false;
	if (!(c->kind != NULL && c->kind->handle != NULL && c->kind->handle(c, p)) &&
	    !core_handle(c, p)) {
		p->opcode_unknown = true;
		(void)refuse(c, p, ST(REJECTED), R(NOT_SUPPORTED));
	}
	if (ends) {
		p->ended_nothing = !c->stop_ended;
	}
	if (((p->cls == CLS(MOTION) || p->cls == CLS(MODE) || p->cls == CLS(INPUT)) &&
	     !radiant_act_proc_terminal(p)) ||
	    (p->state == ST(COMPLETED) &&
	     (p->cls == CLS(MOTION) || p->cls == CLS(MODE)))) {
		override_note(c, p);
	}
	if (p->cls == CLS(INPUT)) {
		own_press_kept(c, p);
	}
	if (!p->reported) {
		report(c, p);
	}
	return p;
}

/* ── Motion (_Moving) ───────────────────────────────────────────────────── */

struct radiant_act_proc *radiant_act_motion(struct radiant_act_core *c)
{
	return c->motion == NO_PROC ? NULL : &c->procs[c->motion];
}

void radiant_act_supersede_motion(struct radiant_act_core *c,
				  struct radiant_act_proc *p)
{
	struct radiant_act_proc *old = radiant_act_motion(c);

	if (old != NULL && old != p && !radiant_act_proc_terminal(old)) {
		set_rs(c, old, ST(SUPERSEDED), R(NONE));
	}
	c->motion = radiant_act_proc_index(c, p);
	p->executed = true;
}

bool radiant_act_motion_gate(struct radiant_act_core *c,
			     struct radiant_act_proc *p, bool powered,
			     bool to_safe, bool lock_motion)
{
	uint8_t reason = 0xFF;
	const struct radiant_act_slot *s = radiant_act_slot_of(c, p->slot);
	uint8_t role = s != NULL ? s->role : RADIANT_ACT_ROLE_RIDER;

	if (c->locked && !lock_motion) {
		reason = R(LOCKED);
	} else if (c->mode == ST(MODE_TRANSPORT) || c->mode == ST(MODE_STORAGE) ||
		   c->mode == ST(MODE_SETUP) || c->teach) {
		reason = R(MODE);       /* 16.6: also when the mode has moved on */
	} else if (c->mode == ST(MODE_SERVICE) && role != RADIANT_ACT_ROLE_SERVICE) {
		reason = R(MODE);
	} else if (radiant_act_fault_bit(c) && !to_safe) {
		reason = R(FAULT);
	} else if (powered && !to_safe && radiant_act_battery_critical(c)) {
		/* owner ruling 44: a low battery is a warning, a critical one
		 * refuses; the maker's automation checks low itself */
		reason = R(BATTERY);
	}
	if (reason == 0xFFu) {
		return false;
	}
	set_rs(c, p, ST(BLOCKED), reason);
	return true;
}

/* Component._end_motion_for: the lock, a fault that degrades the component
 * and a low battery end the motion in flight (12.12, 9), *failed* with the
 * gate's reason, unless the kind lets it go on (the motion to the lock
 * position, a move to the safe state). A command checked the gate when it
 * started; this is the same gate for the one already running.
 *
 * Whether the motion goes on is "whatever is least likely to cause damage"
 * (owner ruling 2026-12-19): the kind's choice (kind ops motion_survives,
 * each kind's default and its reason in docs/radiant-actuator.md section 9),
 * and in the end the manufacturer's, through radiant_act_motion_policy(). */
__attribute__((weak)) bool radiant_act_motion_policy(
	struct radiant_act_core *c, const struct radiant_act_proc *p,
	uint8_t reason, bool kind_default)
{
	(void)c;
	(void)p;
	(void)reason;
	return kind_default;
}

void radiant_act_end_motion_for(struct radiant_act_core *c, uint8_t reason)
{
	struct radiant_act_proc *m = radiant_act_motion(c);
	bool keep;

	radiant_act_void_undecided(c);
	if (!c->cfg.moving || m == NULL || radiant_act_proc_terminal(m)) {
		return;
	}
	if (c->kind != NULL && c->kind->motion_survives != NULL) {
		keep = c->kind->motion_survives(c, m, reason);
	} else {
		/* Component.motion_survives: a low battery is a warning (owner
		 * ruling 44), so a rider's motion goes on until critical */
		keep = reason == R(BATTERY) && m->slot != RADIANT_ACT_COMPONENT &&
		       radiant_act_battery_warns(c);
	}
	if (radiant_act_motion_policy(c, m, reason, keep)) {
		return;
	}
	if (c->kind != NULL && c->kind->stop_motion != NULL) {
		c->kind->stop_motion(c);
	}
	m = radiant_act_motion(c);
	if (m != NULL && !radiant_act_proc_terminal(m)) {
		set_rs(c, m, ST(FAILED), reason);
	}
	/* while *at fallback* is set, a motion is on its way there (a move
	 * elsewhere clears it): this one did not arrive (9) */
	if (radiant_act_left_fallback(c)) {
		radiant_act_state_page_changed(c);
	}
}

/* What STOP and CANCEL do to the motion in flight (owner ruling 2026-12-19:
 * never left part way by default): the kind's default (kind ops
 * stop_default, each kind's and its reason in docs/radiant-actuator.md
 * section 9), and in the end the manufacturer's. */
__attribute__((weak)) uint8_t radiant_act_stop_policy(
	struct radiant_act_core *c, const struct radiant_act_proc *p,
	uint8_t kind_default)
{
	(void)c;
	(void)p;
	return kind_default;
}

/* _Moving.op_stop: always obeyed after authentication and role. */
static void stop_motion_cmd(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_proc *m = radiant_act_motion(c);

	if (m != NULL && !radiant_act_proc_terminal(m)) {
		uint8_t policy = c->kind != NULL && c->kind->stop_default != NULL
					 ? c->kind->stop_default(c, m)
					 : RADIANT_ACT_STOP_KEEP;

		if (radiant_act_fallback_finishes(c)) {
			/* 9: nothing ends *at fallback* now */
			policy = RADIANT_ACT_STOP_FINISH;
		}
		policy = radiant_act_stop_policy(c, m, policy);
		c->stop_ended = false;
		if (c->kind == NULL || c->kind->stop_as == NULL ||
		    !c->kind->stop_as(c, m, policy)) {
			if (c->kind != NULL && c->kind->stop_motion != NULL) {
				c->kind->stop_motion(c);
			}
			m = radiant_act_motion(c);
			if (m != NULL) {
				set_rs(c, m, ST(CANCELLED), R(NONE));
			}
		}
		/* a fallback, or a command's move there, ended part way: not
		 * *at fallback* (9) */
		if (c->stop_ended && radiant_act_left_fallback(c)) {
			radiant_act_state_page_changed(c);
		}
	}
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

/* ── Parameters: pages 50 and 51 (19) ───────────────────────────────────── */

typedef void (*page_fn)(void *ctx, const uint8_t page[8]);

struct emitter {
	page_fn fn;
	void *ctx;
	int n;
	int limit;      /* > 0: at most this many pages, then `full` */
	bool full;
};

/* True once the emitter has taken its limit: a long list stops building
 * pages no one will take (an unauthenticated page 70, 22). */
static bool emitter_full(struct emitter *e)
{
	if (e->limit > 0 && e->n >= e->limit) {
		e->full = true;
	}
	return e->full;
}

static void emit(struct emitter *e, const uint8_t page[8])
{
	if (emitter_full(e)) {
		return;
	}
	e->n++;
	if (e->fn != NULL) {
		e->fn(e->ctx, page);
	}
}

static void resolve(struct radiant_act_core *c, uint8_t slot, uint8_t control,
		    uint8_t function, uint8_t out[4]);

static void param_value_bytes(struct radiant_act_core *c,
			      const struct radiant_act_param_def *pd,
			      uint8_t index, uint8_t *out)
{
	int64_t v;

	memset(out, 0xFF, pd->value_length);
	if (pd->pid == RADIANT_ACT_P_INPUT_MAP) {
		if (index < RADIANT_ACT_MAP_ENTRIES && ((c->map_used >> index) & 1u)) {
			memcpy(out, c->input_map[index], 5);
		}
		return;
	}
	if (pd->pid == RADIANT_ACT_P_RESOLVED) {
		const struct radiant_act_slot *s =
			radiant_act_slot_of(c, (uint8_t)(index / 16u));

		resolve(c, (uint8_t)(index / 16u), (uint8_t)(index % 16u),
			control_function(s, (uint8_t)(index % 16u)), out);
		return;
	}
	if (pd->flags & RADIANT_ACT_PD_LIST) {
		if (c->kind != NULL && c->kind->list_param != NULL) {
			c->kind->list_param(c, pd->pid, index, out, pd->value_length);
		}
		return;
	}
	if (radiant_act_param(c, pd->pid, &v)) {
		radiant_act_put_le(out, (uint64_t)v, pd->value_length);
	}
}

static void page51(struct radiant_act_core *c,
		   const struct radiant_act_param_def *pd, uint8_t index,
		   uint8_t out[8])
{
	uint8_t data[8];
	bool list = (pd->flags & RADIANT_ACT_PD_LIST) != 0u;
	uint8_t len = pd->value_length > 5u ? 5u : pd->value_length;

	param_value_bytes(c, pd, index, data);
	radiant_act_p51_encode(pd->pid, list ? index : 0xFFu, data, len, out);
}

static const char *param_name(const struct radiant_act_param_def *pd,
			      uint8_t entry)
{
	if (entry == 0xFFu) {
		return pd->name != NULL ? pd->name : "";
	}
	if (pd->enum_names != NULL) {
		for (uint8_t i = 0; pd->enum_names[i] != NULL; i++) {
			if (i == entry) {
				return pd->enum_names[i];
			}
		}
	}
	return "";
}

static void page50(struct radiant_act_core *c,
		   const struct radiant_act_param_def *pd, uint8_t sub,
		   uint8_t entry, uint8_t out[8])
{
	if (sub == 0u) {
		struct radiant_act_p50_form form = {
			.parameter = pd->pid,
			.type = pd->type,
			.writable = (pd->flags & RADIANT_ACT_PD_WRITABLE) != 0u,
			.list = (pd->flags & RADIANT_ACT_PD_LIST) != 0u,
			.stationary = (pd->flags & RADIANT_ACT_PD_STATIONARY) != 0u,
			.persists = (pd->flags & RADIANT_ACT_PD_PERSISTS) != 0u,
			.set_class = pd->set_class,
			.unit = pd->unit,
			.list_length = pd->list_length,
			.value_length = pd->value_length,
		};

		radiant_act_p50_form_encode(&form, out);
		return;
	}
	if (sub >= 1u && sub <= 4u) {
		static const uint8_t has[4] = {
			RADIANT_ACT_PD_HAS_MIN, RADIANT_ACT_PD_HAS_MAX,
			RADIANT_ACT_PD_HAS_STEP, RADIANT_ACT_PD_HAS_DEF };
		int64_t vals[4] = { pd->minimum, pd->maximum, pd->step, pd->def };
		bool present = (pd->flags & has[sub - 1u]) != 0u;
		int64_t v = vals[sub - 1u];
		uint8_t data[8];
		size_t len = 0;

		if (pd->pid == RADIANT_ACT_P_OVERRIDE_TIMEOUT && sub == 4u) {
			present = radiant_act_param(c, pd->pid, &v);
		}
		if (present && pd->type != RADIANT_ACT_T_BYTES) {
			len = pd->value_length > 5u ? 5u : pd->value_length;
			radiant_act_put_le(data, (uint64_t)v, (unsigned)len);
		}
		radiant_act_p50_value_encode(pd->pid, sub, data, len, out);
		return;
	}
	{
		const char *name = param_name(pd, entry);
		size_t L = strlen(name) > 16u ? 16u : strlen(name);
		int n = (int)sub - 0x10;
		uint8_t chunk[4] = { 0, 0, 0, 0 };

		if (n >= 0 && n < 4) {
			for (int i = 0; i < 4 && (size_t)(4 * n + i) < L; i++) {
				chunk[i] = (uint8_t)name[4 * n + i];
			}
		}
		radiant_act_p50_name_encode(pd->pid, sub, entry, chunk, out);
	}
}

static void page50_all(struct radiant_act_core *c,
		       const struct radiant_act_param_def *pd, struct emitter *e)
{
	uint8_t page[8];
	size_t L = pd->name != NULL ? strlen(pd->name) : 0u;

	if (L > 16u) {
		L = 16u;
	}
	for (uint8_t sub = 0; sub < 5u; sub++) {
		page50(c, pd, sub, 0xFF, page);
		emit(e, page);
	}
	for (uint8_t n = 0; n < (L + 3u) / 4u; n++) {
		page50(c, pd, (uint8_t)(0x10u + n), 0xFF, page);
		emit(e, page);
	}
}

/* ── The pages the core builds ──────────────────────────────────────────── */

void radiant_act_page48(const struct radiant_act_core *c, uint8_t out[8])
{
	struct radiant_act_p48 p = {
		.kind = c->cfg.kind,
		.session_id = c->session_id,
		.config_rev = c->config_rev,
		.state_rev = c->state_rev,
	};

	radiant_act_p48_encode(&p, out);
}

void radiant_act_policy(struct radiant_act_core *c,
			struct radiant_act_p49_policy *p)
{
	int64_t behaviour = param_or(c, RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR, 0);

	memset(p, 0, sizeof(*p));
	p->pairing_policy = (uint8_t)param_or(c, RADIANT_ACT_P_PAIRING_POLICY, 0);
	p->button_window = true;
	p->app_route = c->cfg.has_ble;
	p->ble_level4 = c->cfg.ble_level4;
	p->has_ble = c->cfg.has_ble;
	p->has_radiant = c->cfg.has_radiant;
	p->x_auth = c->s28.x_auth;
	p->open_role = c->cfg.open_role;
	p->latency_radiant = c->cfg.has_radiant ? c->cfg.latency_radiant
						: ST(LATENCY_ABSENT);
	p->latency_ble = c->cfg.has_ble ? c->cfg.latency_ble : ST(LATENCY_ABSENT);
	p->comm_loss = c->cfg.comm_loss_na ? ST(COMM_NOT_APPLICABLE)
					   : (uint8_t)behaviour;
	p->t_s = behaviour == ST(COMM_SAFE_AFTER_T)
			 ? (uint16_t)param_or(c, RADIANT_ACT_P_COMM_LOSS_T, 0)
			 : 0xFFFFu;
}

void radiant_act_page49(struct radiant_act_core *c, uint8_t sub, uint8_t out[8])
{
	struct radiant_act_p49 p;
	uint16_t sets[3];

	memset(&p, 0, sizeof(p));
	p.subpage = sub;
	switch (sub) {
	case 0:
		p.features.features = c->cfg.features;
		p.features.profile_version = 1;
		p.features.table_size = c->cfg.table_size;
		break;
	case 1:
		radiant_act_policy(c, &p.policy);
		break;
	case 3:
		(void)s28_subpage3(c, &p);
		break;
	default:
		radiant_act_command_bitmaps(c, sets);
		p.subpage = 2;
		p.commands.set_00 = sets[0];
		p.commands.set_10 = sets[1];
		p.commands.set_20 = sets[2];
		break;
	}
	(void)radiant_act_p49_encode(&p, out);
}

void radiant_act_page52(const struct radiant_act_core *c, uint8_t row,
			uint8_t out[8])
{
	if (row == 0xFFu) {
		struct radiant_act_p52_summary s = {
			.activity = radiant_act_activity(c),
			.used = radiant_act_used_slots(c),
			.total = c->cfg.table_size,
			.authority = radiant_act_authority_slot(c),
			.window = c->window,
		};

		radiant_act_p52_summary_encode(&s, out);
		return;
	}
	const struct radiant_act_slot *s = &c->slots[row];
	struct radiant_act_p52_row r = {
		.row = row,
		.role = s->role,
		.transport = s->transport,
		.session_active = s->session_active,
		.description_held = s->desc_held,
		.key_id_lo = slot_row_id(s),
		.battery = s->battery,
		.battery_status = s->battery_status,
		.description_rev = s->has_desc_rev ? s->desc_rev : 0xFFu,
	};

	radiant_act_p52_row_encode(&r, out);
}

static void page53_faults(const struct radiant_act_core *c, struct emitter *e)
{
	uint8_t page[8];

	for (uint8_t i = 0; i < c->nfaults && i < 15u; i++) {
		radiant_act_p53_fault_encode(i, c->nfaults, &c->faults[i], page);
		emit(e, page);
	}
}

static void page53_empty(uint8_t out[8])
{
	const struct radiant_act_fault none = { 0xFF, 0xFF, 0xFF, 0xFF };

	radiant_act_p53_fault_encode(0, 0, &none, out);
}

static void page53_failed(const struct radiant_act_core *c, struct emitter *e)
{
	uint8_t page[8];

	radiant_act_p53_failed_encode(0xFF, c->failed_total, c->rate.capped, page);
	emit(e, page);
	for (uint8_t i = 0; i < c->cfg.table_size; i++) {
		const struct radiant_act_slot *s = &c->slots[i];

		if (s->used && s->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
			/* byte 6 is the total row's only: 0xFF here (20.2) */
			radiant_act_p53_failed_encode(i, s->failed_tags, 0xFFu,
						      page);
			emit(e, page);
		}
	}
}

bool radiant_act_declaration(struct radiant_act_core *c, uint8_t i,
			     uint8_t out[8])
{
	uint8_t v[6];

	if (i == 0u) {
		/* bytes 2-3: the scheme, then the position in it (FC 2.12);
		 * cfg.position holds them as the beacon and the service data
		 * carry them, little-endian */
		v[0] = (uint8_t)(c->cfg.position & 0xFFu);
		v[1] = (uint8_t)(c->cfg.position >> 8);
		radiant_act_p57_encode(1, v, 2, out);
		return true;
	}
	if (i == 1u) {
		/* 12.13, 21 declaration 4: a component with no battery is
		 * mains-powered (2), not unknown */
		v[0] = c->has_battery ? 1u : 2u;
		v[1] = c->has_battery ? 1u : 0u;
		radiant_act_p57_encode(4, v, 2, out);
		return true;
	}
	i = (uint8_t)(i - 2u);
	if (c->cfg.activity_gated) {
		if (i == 0u) {
			uint16_t hold = (uint16_t)param_or(
				c, RADIANT_ACT_P_STATIONARY_HOLD, 60);

			v[0] = 1u << 3; /* confirm action */
			v[1] = (uint8_t)(hold & 0xFFu);
			v[2] = (uint8_t)(hold >> 8);
			radiant_act_p57_encode(2, v, 3, out);
			return true;
		}
		i--;
	}
	return c->kind != NULL && c->kind->declaration != NULL &&
	       c->kind->declaration(c, i, out);
}

void radiant_act_page1(struct radiant_act_core *c, uint8_t out[8]);

static void raw_page1(struct radiant_act_core *c, uint8_t out[8])
{
	memset(out, 0xFF, 8);
	out[0] = RADIANT_ACT_PAGE_STATE;
	if (c->kind != NULL && c->kind->page1 != NULL) {
		c->kind->page1(c, out);
	}
	out[0] = RADIANT_ACT_PAGE_STATE;
}

static bool kind_page(struct radiant_act_core *c, uint8_t page, uint8_t out[8])
{
	return c->kind != NULL && c->kind->kind_page != NULL &&
	       c->kind->kind_page(c, page, out);
}

static void common_page(const struct radiant_act_core *c, uint8_t page,
			uint8_t out[8])
{
	if (page == RADIANT_ACT_PAGE_MANUFACTURER) {
		radiant_act_p80_encode(out);
	} else if (page == RADIANT_ACT_PAGE_PRODUCT) {
		radiant_act_p81_encode(c->cfg.devnum, out);
	} else {
		radiant_act_p82_encode(c->has_battery ? c->battery : 0xFFu, out);
		if (c->battery_unknown) {
			/* a lost reading: the status *low* (byte 7 bits 4-6,
			 * common page 82's 4), so a display says "check
			 * battery" */
			out[7] = 0xCFu;
		}
	}
}

/* ── Query (22) ─────────────────────────────────────────────────────────── */

/* requested_pages: the pages a page 70 data request asks for through `e`,
 * or -1 (None). */
static int requested_pages(struct radiant_act_core *c,
			   const struct radiant_act_p70 *req, bool priv,
			   struct emitter *e)
{
	uint8_t page[8];
	uint8_t d1 = req->descriptor_1;
	uint8_t d2 = req->descriptor_2;
	const struct radiant_act_param_def *pd;

	if (req->command_type != RADIANT_ACT_REQ_DATA_PAGE) {
		return -1;
	}
	switch (req->page) {
	case RADIANT_ACT_PAGE_DISCOVERY:
		radiant_act_page48(c, page);
		emit(e, page);
		return e->n;
	case RADIANT_ACT_PAGE_DISCOVERY_2:
		if (d1 == 3u) {
			struct radiant_act_p49 sub;

			if (!priv || !s28_subpage3(c, &sub)) {
				return -1;
			}
			radiant_act_page49(c, 3, page);
			emit(e, page);
			return e->n;
		}
		if (d1 > 2u) {
			return -1;
		}
		radiant_act_page49(c, d1, page);
		emit(e, page);
		return e->n;
	case RADIANT_ACT_PAGE_DESCRIPTOR:
		pd = radiant_act_param_def(c, d1);
		if (pd == NULL) {
			return -1;
		}
		if (d2 == 0xFFu) {
			page50_all(c, pd, e);
		} else {
			page50(c, pd, d2, 0xFF, page);
			emit(e, page);
		}
		return e->n;
	case RADIANT_ACT_PAGE_VALUE:
		pd = radiant_act_param_def(c, d1);
		if (pd == NULL) {
			return -1;
		}
		if (pd->flags & RADIANT_ACT_PD_LIST) {
			if (d2 != 0xFFu && d2 >= pd->list_length) {
				return -1;
			}
			for (unsigned i = d2 == 0xFFu ? 0u : d2;
			     i < (d2 == 0xFFu ? pd->list_length : d2 + 1u) &&
			     !emitter_full(e); i++) {
				page51(c, pd, (uint8_t)i, page);
				emit(e, page);
			}
		} else {
			page51(c, pd, 0xFF, page);
			emit(e, page);
		}
		return e->n;
	case RADIANT_ACT_PAGE_SESSIONS:
		if (d1 == 0xFFu) {
			radiant_act_page52(c, 0xFF, page);
			emit(e, page);
			return e->n;
		}
		if (!priv || radiant_act_slot_of(c, d1) == NULL) {
			return -1;
		}
		radiant_act_page52(c, d1, page);
		emit(e, page);
		return e->n;
	case RADIANT_ACT_PAGE_FAULTS:
		if (d1 == 1u) {
			if (!priv) {
				return -1;
			}
			page53_failed(c, e);
			return e->n;
		}
		if (c->nfaults != 0u) {
			page53_faults(c, e);
		} else {
			page53_empty(page);
			emit(e, page);
		}
		return e->n;
	case RADIANT_ACT_PAGE_DECLARATION: {
		/* d1 names one declaration; d2 one entry of a list declaration
		 * (more than one record; byte 2 is the entry index). */
		int matching = 0;

		for (uint8_t i = 0; radiant_act_declaration(c, i, page); i++) {
			matching += d1 == 0xFFu || page[1] == d1;
		}
		for (uint8_t i = 0; radiant_act_declaration(c, i, page); i++) {
			if (d1 != 0xFFu && page[1] != d1) {
				continue;
			}
			if (d1 != 0xFFu && d2 != 0xFFu && matching > 1 &&
			    page[2] != d2) {
				continue;
			}
			emit(e, page);
		}
		return e->n != 0 ? e->n : -1;
	}
	case RADIANT_ACT_PAGE_BATTERY:
		if (!c->has_battery) {
			return -1; /* mains: no page 82 */
		}
		common_page(c, req->page, page);
		emit(e, page);
		return e->n;
	case RADIANT_ACT_PAGE_MANUFACTURER:
	case RADIANT_ACT_PAGE_PRODUCT:
		common_page(c, req->page, page);
		emit(e, page);
		return e->n;
	default:
		if (req->page < 32u) {
			if (req->page == RADIANT_ACT_PAGE_STATE) {
				/* the kind's page as it builds it: the model
				 * answers with kind_page(1), byte 7 untouched */
				raw_page1(c, page);
				emit(e, page);
				return e->n;
			}
			if (!kind_page(c, req->page, page)) {
				return -1;
			}
			emit(e, page);
			return e->n;
		}
		return -1;
	}
}

static void query_request(const struct radiant_act_fields *f,
			  struct radiant_act_p70 *req)
{
	uint8_t data[8];

	data[0] = RADIANT_ACT_PAGE_REQUEST;
	memcpy(&data[1], f->raw, 7);
	memset(req, 0, sizeof(*req));
	(void)radiant_act_p70_decode(data, req);
}

static bool private_query(struct radiant_act_core *c,
			  const struct radiant_act_proc *p)
{
	struct radiant_act_p70 req;

	(void)c;
	if (p->opcode != OP(QUERY)) {
		return false;
	}
	query_request(&p->f, &req);
	if (req.command_type == RADIANT_ACT_REQ_RECORDS) {
		return true;
	}
	if (req.command_type != RADIANT_ACT_REQ_DATA_PAGE) {
		return false;
	}
	return (req.page == RADIANT_ACT_PAGE_SESSIONS && req.descriptor_1 != 0xFFu) ||
	       (req.page == RADIANT_ACT_PAGE_FAULTS && req.descriptor_1 == 1u);
}

struct answer_ctx {
	struct radiant_act_core *c;
	struct radiant_act_proc *p;
	bool whole;
};

static void answer_one(void *ctx, const uint8_t page[8])
{
	struct answer_ctx *a = ctx;

	if (a->p->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
		if (a->p->has_counter) {
			tag_push(a->c, a->p->slot, a->p->counter, page);
		}
	} else if (!a->p->internal && a->c->io.answer != NULL) {
		a->c->io.answer(a->c->io.user, a->p, page, a->whole);
	}
}

/* _answer_pages, after the pages went out through answer_one. */
static void answer_end(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	if (p->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
		p->state = ST(COMPLETED);
		p->reason = ST(BASIS_MEASURED);
		p->reported = true;
		return;
	}
	if (p->internal) {
		return;
	}
	p->reported = true;
	p->state = ST(COMPLETED);
	p->reason = 0;
	p->progress = 100;
	p->remaining = 0;
	if (c->io.report != NULL) {
		c->io.report(c->io.user, p, false);
	}
}

static void select_events_emit(const struct radiant_act_core *c, uint8_t op,
				uint16_t operand, struct emitter *e)
{
	uint8_t n = c->ring_n;

	for (uint8_t i = 0; i < n; i++) {
		const uint8_t *page = c->ring[(c->ring_head + i) % RADIANT_ACT_EVENT_RING];
		uint16_t num = (uint16_t)(page[1] | (page[2] << 8));
		bool take;

		switch (op) {
		case RADIANT_ACT_RACP_OP_ALL:
			take = true;
			break;
		case RADIANT_ACT_RACP_OP_FIRST:
			take = i == 0u;
			break;
		case RADIANT_ACT_RACP_OP_LAST:
			take = i == n - 1u;
			break;
		case RADIANT_ACT_RACP_OP_GE:
			take = num >= operand;
			break;
		case RADIANT_ACT_RACP_OP_LE:
			take = num <= operand;
			break;
		default:
			take = false;
			break;
		}
		if (take) {
			emit(e, page);
		}
	}
}

int radiant_act_select_events(const struct radiant_act_core *c,
			      uint8_t op, uint16_t operand,
			      void (*fn)(void *ctx, const uint8_t page[8]),
			      void *ctx)
{
	struct emitter e = { fn, ctx, 0 };

	select_events_emit(c, op, operand, &e);
	return e.n;
}

static void records_request(struct radiant_act_core *c,
			    struct radiant_act_proc *p,
			    const struct radiant_act_p70 *req)
{
	struct answer_ctx a = { c, p, true };
	struct emitter count = { NULL, NULL, 0 };
	struct emitter out = { answer_one, &a, 0 };
	struct radiant_act_p34 end;
	uint8_t page[8];
	uint8_t code;

	if (req->racp_opcode == RADIANT_ACT_RACP_ABORT) {
		radiant_act_done(c, p, ST(BASIS_MEASURED));
		return;
	}
	if (req->filter_type != RADIANT_ACT_FILTER_EVENT) {
		if (!(c->kind != NULL && c->kind->records_request != NULL &&
		      c->kind->records_request(c, p, req))) {
			set_rs(c, p, ST(REJECTED), R(NOT_SUPPORTED));
		}
		return;
	}
	select_events_emit(c, req->op, req->operand, &count);
	code = count.n != 0 || req->racp_opcode == RADIANT_ACT_RACP_REPORT_NUMBER
		       ? RADIANT_ACT_RACP_SUCCESS
		       : RADIANT_ACT_RACP_NO_RECORDS;
	/* the end of the transfer: event 0, not kept in the ring */
	end.event = c->event_number;
	end.code = EV(RECORD_END);
	end.data[0] = req->racp_opcode;
	end.data[1] = code;
	end.data[2] = (uint8_t)(count.n & 0xFF);
	end.data[3] = (uint8_t)((count.n >> 8) & 0xFF);
	c->event_number = (uint16_t)(c->event_number + 1u);
	radiant_act_p34_encode(&end, page);
	if (req->racp_opcode != RADIANT_ACT_RACP_REPORT_NUMBER) {
		select_events_emit(c, req->op, req->operand, &out);
	}
	answer_one(&a, page);
	answer_end(c, p);
}

static void op_query(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_p70 req;
	struct answer_ctx a = { c, p, true };
	struct emitter dry = { NULL, NULL, 0 };
	unsigned times;

	query_request(&p->f, &req);
	if (req.command_type == RADIANT_ACT_REQ_RECORDS) {
		records_request(c, p, &req);
		return;
	}
	if (requested_pages(c, &req, true, &dry) < 0) {
		set_rs(c, p, ST(REJECTED), R(NOT_SUPPORTED));
		return;
	}
	times = p->transport == RADIANT_ACT_TRANSPORT_RADIANT
			? (req.times > 1u ? req.times : 1u)
			: 1u;
	for (unsigned t = 0; t < times; t++) {
		struct emitter out = { answer_one, &a, 0 };

		(void)requested_pages(c, &req, true, &out);
	}
	answer_end(c, p);
}

static void answer_pages_begin(struct answer_ctx *a, struct emitter *e,
			       struct radiant_act_core *c,
			       struct radiant_act_proc *p, bool whole)
{
	a->c = c;
	a->p = p;
	a->whole = whole;
	e->fn = answer_one;
	e->ctx = a;
	e->n = 0;
	e->limit = 0;
	e->full = false;
}

static void op_get_descriptor(struct radiant_act_core *c,
			      struct radiant_act_proc *p)
{
	const struct radiant_act_param_def *pd =
		radiant_act_param_def(c, (uint8_t)fp(&p->f, 0, 0));
	uint8_t sub = (uint8_t)fp(&p->f, 1, 0xFF);
	struct answer_ctx a;
	struct emitter e;
	uint8_t page[8];

	answer_pages_begin(&a, &e, c, p, false);
	if (sub == 0xFFu) {
		page50_all(c, pd, &e);
	} else {
		page50(c, pd, sub, (uint8_t)fp(&p->f, 2, 0xFF), page);
		emit(&e, page);
	}
	answer_end(c, p);
}

static void op_get_parameter(struct radiant_act_core *c,
			     struct radiant_act_proc *p)
{
	const struct radiant_act_param_def *pd = radiant_act_param_def(c, p->f.param);
	struct answer_ctx a;
	struct emitter e;
	uint8_t page[8];

	if (pd->flags & RADIANT_ACT_PD_LIST) {
		if (p->f.has_index && p->f.index >= pd->list_length) {
			set_rs(c, p, ST(REJECTED), R(OUT_OF_RANGE));
			return;
		}
		answer_pages_begin(&a, &e, c, p, false);
		if (!p->f.has_index) {
			for (unsigned i = 0; i < pd->list_length; i++) {
				page51(c, pd, (uint8_t)i, page);
				emit(&e, page);
			}
		} else {
			page51(c, pd, p->f.index, page);
			emit(&e, page);
		}
	} else {
		answer_pages_begin(&a, &e, c, p, false);
		page51(c, pd, 0xFF, page);
		emit(&e, page);
	}
	answer_end(c, p);
}

static void op_set_parameter(struct radiant_act_core *c,
			     struct radiant_act_proc *p)
{
	const struct radiant_act_fields *f = &p->f;
	const struct radiant_act_param_def *pd = radiant_act_param_def(c, f->param);

	if ((pd->flags & RADIANT_ACT_PD_STATIONARY) &&
	    radiant_act_activity(c) != ST(STATIONARY)) {
		set_rs(c, p, ST(BLOCKED), R(NOT_STATIONARY));
		return;
	}
	if (pd->pid == RADIANT_ACT_P_INPUT_MAP) {
		uint8_t e[5];

		radiant_act_put_le(e, f->value, 5);
		memcpy(c->input_map[f->index], e, 5);
		if (is_all(e, 5, 0xFF)) {
			c->map_used &= (uint16_t)~(1u << f->index);
		} else {
			c->map_used |= (uint16_t)(1u << f->index);
		}
		c->state_rev++;
		log4(c, EV(INPUT_MAP_CHANGED), f->index, 0, p->slot, 0, 3);
		nvm(c, RADIANT_ACT_NVM_INPUT_MAP, f->index);
		radiant_act_done(c, p, ST(BASIS_MEASURED));
		return;
	}
	if (pd->flags & RADIANT_ACT_PD_LIST) {
		if (c->kind != NULL && c->kind->set_list_param != NULL) {
			c->kind->set_list_param(c, pd->pid, f->index, f->value);
			/* a kind's list that persists (the tire's presets, 19) */
			if (pd->flags & RADIANT_ACT_PD_PERSISTS) {
				nvm(c, RADIANT_ACT_NVM_KIND_LIST, pd->pid);
			}
		}
	} else {
		param_put(c, pd->pid, signed_value(pd->type, f->value, f->value_len));
		if (pd->flags & RADIANT_ACT_PD_PERSISTS) {
			nvm(c, RADIANT_ACT_NVM_PARAMS, pd->pid);
		}
	}
	c->config_rev++;
	if (c->kind != NULL && c->kind->on_parameter != NULL) {
		c->kind->on_parameter(c, pd->pid);
	}
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

/* ── Teach (16.6) ───────────────────────────────────────────────────────── */

/* A step restarts the 30 s. One that came over the air does not while a
 * fallback waits for teach to end: no controller can hold it off (16.6). */
static void teach_stepped(struct radiant_act_core *c, uint8_t slot)
{
	if (slot == RADIANT_ACT_LOCAL ||
	    (c->fallback_waits == 0u && !comm_loss_ready(c))) {
		c->teach_t = c->now;
	}
}

static void teach_open(struct radiant_act_core *c, uint8_t slot)
{
	c->teach = true;
	c->teach_index = -1;
	c->teach_has_choice = false;
	c->teach_has_heard = false;
	teach_stepped(c, slot);
	if (c->mode != ST(MODE_SETUP)) {
		c->mode_before_setup = c->mode;
		c->has_mode_before_setup = true;
		(void)radiant_act_set_mode(c, ST(MODE_SETUP), slot, ST(CR_NONE));
	}
}

static void teach_end(struct radiant_act_core *c)
{
	c->teach = false;
	if (c->mode == ST(MODE_SETUP)) {
		(void)radiant_act_set_mode(c,
					   c->has_mode_before_setup ? c->mode_before_setup
								    : ST(MODE_MANUAL),
					   RADIANT_ACT_COMPONENT, ST(CR_NONE));
	}
}

static bool teach_capture(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	if (fp(&p->f, 3, -1) != RADIANT_ACT_ACTION_PRESSED) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return true;
	}
	if (c->teach_has_heard && c->teach_heard_slot != p->slot) {
		return false;
	}
	c->teach_has_heard = true;
	c->teach_heard_slot = p->slot;
	c->teach_heard_control = (uint8_t)fp(&p->f, 1, 0);
	teach_stepped(c, p->slot);
	radiant_act_done(c, p, ST(BASIS_ALREADY));
	return true;
}

static bool teach_confirm(struct radiant_act_core *c, uint8_t slot)
{
	uint8_t entry[5];
	int index = -1;

	if (!c->teach || !c->teach_has_heard || !c->teach_has_choice) {
		return false;
	}
	entry[0] = (uint8_t)((c->teach_heard_slot & 0x0Fu) |
			     (RADIANT_ACT_SEL_CONTROL << 4) |
			     (RADIANT_ACT_PAT_PRESS << 6));
	entry[1] = c->teach_heard_control;
	entry[2] = 0xFF;
	entry[3] = c->teach_action;
	entry[4] = c->teach_value;
	for (uint8_t i = 0; i < RADIANT_ACT_MAP_ENTRIES; i++) {
		if (((c->map_used >> i) & 1u) && c->input_map[i][0] == entry[0] &&
		    c->input_map[i][1] == entry[1]) {
			index = i;
			break;
		}
	}
	if (index < 0) {
		for (uint8_t i = 0; i < RADIANT_ACT_MAP_ENTRIES; i++) {
			if (!((c->map_used >> i) & 1u)) {
				index = i;
				break;
			}
		}
	}
	if (index < 0) {
		return false;
	}
	memcpy(c->input_map[index], entry, 5);
	c->map_used |= (uint16_t)(1u << index);
	c->state_rev++;
	log4(c, EV(INPUT_MAP_CHANGED), (uint8_t)index, 1, slot, 0, 3);
	nvm(c, RADIANT_ACT_NVM_INPUT_MAP, (uint8_t)index);
	teach_end(c);
	return true;
}

static void teach_choose_next(struct radiant_act_core *c, uint8_t slot)
{
	if (c->kind == NULL || c->kind->nteach == 0u) {
		return;
	}
	c->teach_index = (int16_t)((c->teach_index + 1) % c->kind->nteach);
	c->teach_has_choice = true;
	c->teach_action = c->kind->teach_list[c->teach_index][0];
	c->teach_value = c->kind->teach_list[c->teach_index][1];
	teach_stepped(c, slot);
}

void radiant_act_local_teach(struct radiant_act_core *c, radiant_act_ms_t now,
			     uint8_t step)
{
	c->now = now;
	if (step == 0u) {
		teach_open(c, RADIANT_ACT_LOCAL);
	} else if (!c->teach) {
		return;
	} else if (step == 1u) {
		teach_choose_next(c, RADIANT_ACT_LOCAL);
	} else if (step == 2u) {
		(void)teach_confirm(c, RADIANT_ACT_LOCAL);
	} else {
		teach_end(c);
	}
}

static void op_teach(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	const struct radiant_act_fields *f = &p->f;
	int32_t step = fp(f, 0, 0xFF);

	if (step == 0) {
		teach_open(c, p->slot);
	} else if (!c->teach) {
		set_rs(c, p, ST(BLOCKED), R(MODE));
		return;
	} else if (step == 1) {
		if (PRESENT(f, 1)) {
			c->teach_has_choice = true;
			c->teach_action = (uint8_t)f->p[1];
			c->teach_value = (uint8_t)fp(f, 2, 0xFF);
			teach_stepped(c, p->slot);
		} else {
			teach_choose_next(c, p->slot);
		}
	} else if (step == 2) {
		if (!teach_confirm(c, p->slot)) {
			set_rs(c, p, ST(BLOCKED), R(NOT_CONFIGURED));
			return;
		}
	} else {
		teach_end(c);
	}
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

/* ── The input map (16.1-16.5) ──────────────────────────────────────────── */

struct map_hit {
	uint8_t index;
	uint8_t pattern;
	uint8_t e[5];
};

/* map_entries: the entries for an input, most exact rank only. */
static uint8_t map_entries(const struct radiant_act_core *c, uint8_t slot,
			   uint8_t control, uint8_t function,
			   struct map_hit out[RADIANT_ACT_MAP_ENTRIES])
{
	for (int rank = 0; rank < 3; rank++) {
		uint8_t n = 0;

		for (uint8_t i = 0; i < RADIANT_ACT_MAP_ENTRIES; i++) {
			const uint8_t *e = c->input_map[i];
			uint8_t eslot, sel;
			bool hit = false;

			if (!((c->map_used >> i) & 1u)) {
				continue;
			}
			eslot = e[0] & 0x0Fu;
			sel = (e[0] >> 4) & 3u;
			if (sel == RADIANT_ACT_SEL_CONTROL) {
				hit = rank == 0 && e[1] == control && eslot == slot;
			} else if (sel == RADIANT_ACT_SEL_FUNCTION && e[1] == function &&
				   function != RADIANT_ACT_FN_UNASSIGNED) {
				hit = (rank == 1 && eslot == slot) ||
				      (rank == 2 && eslot == RADIANT_ACT_SLOT_ANY &&
				       eslot != slot);
			}
			if (hit) {
				out[n].index = i;
				out[n].pattern = e[0] >> 6;
				memcpy(out[n].e, e, 5);
				n++;
			}
		}
		if (n != 0u) {
			return n;
		}
	}
	return 0;
}

static bool default_action(struct radiant_act_core *c, uint8_t slot,
			   uint8_t control, uint8_t function, uint8_t *action,
			   uint8_t *value)
{
	if (c->kind != NULL && c->kind->default_action != NULL) {
		return c->kind->default_action(c, slot, control, function, action,
					       value);
	}
	if (function == RADIANT_ACT_FN_INCREASE) {
		*action = RADIANT_ACT_A_STEP;
		*value = 1;
		return true;
	}
	if (function == RADIANT_ACT_FN_DECREASE) {
		*action = RADIANT_ACT_A_STEP;
		*value = 0xFF;
		return true;
	}
	return false;
}

/* resolve / resolved (16.5): press action, value, patterns, source. */
static void resolve(struct radiant_act_core *c, uint8_t slot, uint8_t control,
		    uint8_t function, uint8_t out[4])
{
	struct map_hit hits[RADIANT_ACT_MAP_ENTRIES];
	uint8_t n = map_entries(c, slot, control, function, hits);
	uint8_t patterns = 0;
	bool press = false;
	uint8_t a, v;

	out[0] = 0xFF;
	out[1] = 0xFF;
	for (uint8_t i = 0; i < n; i++) {
		patterns |= (uint8_t)(1u << hits[i].pattern);
		if (hits[i].pattern == RADIANT_ACT_PAT_PRESS && !press) {
			press = true;
			out[0] = hits[i].e[3];
			out[1] = hits[i].e[4];
		}
	}
	if (n != 0u) {
		out[2] = patterns;
		out[3] = 1;
		return;
	}
	if (default_action(c, slot, control, function, &a, &v)) {
		out[0] = a;
		out[1] = v;
		out[2] = 1;
		out[3] = 0;
		return;
	}
	out[2] = 0;
	out[3] = 2;
}

static void send_resolved(struct radiant_act_core *c,
			  const struct radiant_act_slot *s,
			  const struct radiant_act_proc *p)
{
	const struct radiant_act_param_def *pd = &common_params[RADIANT_ACT_P_RESOLVED - 1u];
	uint8_t controls[18];
	uint8_t n = 0;
	uint8_t count;
	uint8_t page[8];

	if (s->transport != RADIANT_ACT_TRANSPORT_RADIANT || !p->has_counter) {
		return;
	}
	for (uint8_t rec = 1; rec <= 6; rec++) {
		if (!((s->desc_have >> rec) & 1u)) {
			continue;
		}
		for (uint8_t i = 1; i <= 5; i += 2) {
			if (s->desc[rec][i] != 0xFFu) {
				controls[n++] = s->desc[rec][i];
			}
		}
	}
	count = (s->desc_have & 1u) ? ((s->desc[0][2] >> 2) & 0x1Fu) : 0u;
	for (uint8_t i = 0; i < n && i < count; i++) {
		page51(c, pd, (uint8_t)(s->index * 16u + controls[i]), page);
		tag_push(c, s->index, p->counter, page);
	}
}

/* ── Gestures (16.2, shifting 3.4-3.5) ──────────────────────────────────── */

static void input_timing(struct radiant_act_core *c, uint32_t t[6])
{
	if (c->kind != NULL && c->kind->input_timing != NULL) {
		c->kind->input_timing(c, t);
		return;
	}
	t[0] = 500;
	t[1] = 200;
	t[2] = 3;
	t[3] = 60;
	t[4] = 500;
	t[5] = 300;
}

static uint32_t keepalive_ms(const struct radiant_act_core *c)
{
	return c->kind != NULL && c->kind->keepalive_ms != 0u ? c->kind->keepalive_ms
							      : 100u;
}

static struct radiant_act_gesture *gesture_find(struct radiant_act_core *c,
						uint8_t slot, uint8_t control)
{
	for (uint8_t i = 0; i < RADIANT_ACT_GESTURES; i++) {
		struct radiant_act_gesture *g = &c->gestures[i];

		if (g->used && g->slot == slot && g->control == control) {
			return g;
		}
	}
	return NULL;
}

/* The gestures in the model's dict order (oldest insertion first). */
static uint8_t gesture_snapshot(struct radiant_act_core *c,
				struct radiant_act_gesture *out[RADIANT_ACT_GESTURES])
{
	uint8_t n = 0;

	for (uint8_t i = 0; i < RADIANT_ACT_GESTURES; i++) {
		if (c->gestures[i].used) {
			out[n++] = &c->gestures[i];
		}
	}
	for (uint8_t i = 1; i < n; i++) {
		struct radiant_act_gesture *g = out[i];
		uint8_t j = i;

		while (j > 0u && out[j - 1u]->order > g->order) {
			out[j] = out[j - 1u];
			j--;
		}
		out[j] = g;
	}
	return n;
}

static void gesture_end(struct radiant_act_core *c, struct radiant_act_gesture *g,
			uint8_t cause)
{
	g->used = false;
	if (g->momentary != NO_PROC) {
		uint8_t m = g->momentary;

		g->momentary = NO_PROC;
		if (c->kind != NULL && c->kind->end_momentary != NULL) {
			c->kind->end_momentary(c, &c->procs[m], cause);
		}
	}
}

static struct radiant_act_gesture *gesture_new(struct radiant_act_core *c,
					       uint8_t slot, uint8_t control,
					       uint8_t q, uint8_t function,
					       struct radiant_act_proc *p)
{
	struct radiant_act_gesture *g = NULL;

	for (uint8_t i = 0; i < RADIANT_ACT_GESTURES; i++) {
		if (!c->gestures[i].used) {
			g = &c->gestures[i];
			break;
		}
	}
	if (g == NULL) {
		struct radiant_act_gesture *all[RADIANT_ACT_GESTURES];

		(void)gesture_snapshot(c, all);
		g = all[0];
		gesture_end(c, g, 0);
		c->dropped++;
	}
	memset(g, 0, sizeof(*g));
	g->used = true;
	g->order = ++c->gesture_order;
	g->slot = slot;
	g->control = control;
	g->press_id = q;
	g->function = function;
	g->pressed = c->now;
	g->last_msg = c->now;
	g->proc = radiant_act_proc_index(c, p);
	g->momentary = NO_PROC;
	return g;
}

static void entry_from(struct radiant_act_entry *out, const uint8_t e[5])
{
	out->set = true;
	out->action = e[3];
	out->value = e[4];
	out->target = e[3] >> 4;
}

static bool input_overridden(struct radiant_act_core *c,
			     const struct radiant_act_proc *p, uint8_t action)
{
	return action != RADIANT_ACT_A_NOTHING && action != RADIANT_ACT_A_STOP &&
	       p->rank < RADIANT_ACT_RANK_RIDER && radiant_act_override_active(c);
}

static void input_without_action(struct radiant_act_core *c,
				 const struct radiant_act_gesture *g,
				 struct radiant_act_proc *p)
{
	if (c->kind != NULL && c->kind->input_without_action != NULL &&
	    c->kind->input_without_action(c, p, g)) {
		return;
	}
	radiant_act_done(c, p, ST(BASIS_ALREADY));
}

static void run_action(struct radiant_act_core *c, struct radiant_act_proc *p,
		       uint8_t action, uint8_t value)
{
	int32_t sval = value >= 128u ? (int32_t)value - 256 : (int32_t)value;

	switch (action) {
	case RADIANT_ACT_A_STEP:
	case RADIANT_ACT_A_TRIM:
	case RADIANT_ACT_A_GOTO:
	case RADIANT_ACT_A_TOGGLE:
	case RADIANT_ACT_A_PRESET:
	case RADIANT_ACT_A_FRONT_TOGGLE: {
		int32_t v = action == RADIANT_ACT_A_STEP || action == RADIANT_ACT_A_TRIM
				    ? sval
				    : (int32_t)value;

		if (!(c->kind != NULL && c->kind->action != NULL &&
		      c->kind->action(c, p, action, v))) {
			set_rs(c, p, ST(REJECTED), R(NOT_SUPPORTED));
		}
		return;
	}
	case RADIANT_ACT_A_MODE:
		if (value > 15u || ((c->cfg.modes >> value) & 1u) == 0u) {
			set_rs(c, p, ST(REJECTED), R(NOT_SUPPORTED));
			return;
		}
		if (radiant_act_set_mode(c, value, p->slot, p->reason_class) &&
		    c->kind != NULL && c->kind->on_mode_changed != NULL) {
			c->kind->on_mode_changed(c);
		}
		radiant_act_done(c, p, ST(BASIS_MEASURED));
		return;
	case RADIANT_ACT_A_STOP:
		radiant_act_void_undecided(c);
		c->stop_ended = false;
		if (!(c->kind != NULL && c->kind->action != NULL &&
		      c->kind->action(c, p, action, 0))) {
			if (!c->cfg.moving) {
				set_rs(c, p, ST(REJECTED), R(NOT_SUPPORTED));
				return;
			}
			stop_motion_cmd(c, p);
		}
		/* as the command: it is done at once, so noted here */
		p->ended_nothing = !c->stop_ended;
		override_note(c, p);
		return;
	default:
		set_rs(c, p, ST(REJECTED), R(NOT_SUPPORTED));
		return;
	}
}

/* _act: run an entry's action on a procedure (16.3 byte 3). */
static void act(struct radiant_act_core *c, struct radiant_act_gesture *g,
		struct radiant_act_proc *p, const struct radiant_act_entry *entry,
		bool short_press)
{
	struct radiant_act_entry e;
	uint8_t action;

	if (entry == NULL || !entry->set) {
		input_without_action(c, g, p);
		return;
	}
	e = *entry;
	if (c->kind != NULL && c->kind->act_entry != NULL) {
		c->kind->act_entry(c, &e);
	}
	action = e.action & 0x0Fu;
	if (input_overridden(c, p, action)) {
		set_rs(c, p, ST(BLOCKED), R(OVERRIDDEN));
		return;
	}
	if (e.target != 0u) {
		if (!(c->kind != NULL && c->kind->forward_action != NULL &&
		      c->kind->forward_action(c, p, action, e.value, e.target))) {
			set_rs(c, p, ST(FAILED), R(MEMBER_MISSING));
		}
		return;
	}
	if (action == RADIANT_ACT_A_NOTHING) {
		input_without_action(c, g, p);
		return;
	}
	if (action == RADIANT_ACT_A_MOMENTARY) {
		if (short_press) {
			radiant_act_done(c, p, ST(BASIS_ALREADY));
			return;
		}
		g->momentary = radiant_act_proc_index(c, p);
		if (!(c->kind != NULL && c->kind->start_momentary != NULL &&
		      c->kind->start_momentary(c, p))) {
			set_rs(c, p, ST(REJECTED), R(NOT_SUPPORTED));
		}
		return;
	}
	if (action == RADIANT_ACT_A_STEP) {
		for (uint8_t i = 0; i < RADIANT_ACT_GESTURES; i++) {
			const struct radiant_act_gesture *o = &c->gestures[i];

			if (o->used && o->modifier && o->slot == g->slot &&
			    !o->has_released) {
				action = RADIANT_ACT_A_TRIM;
				break;
			}
		}
	}
	run_action(c, p, action, e.value);
	if (action == RADIANT_ACT_A_STEP && !short_press) {
		g->steps = 1;
		g->has_last_step = true;
		g->last_step = c->now;
	}
}

static bool entry_of(const uint8_t e[5], struct radiant_act_entry *out)
{
	entry_from(out, e);
	return true;
}

/* _chord_partner: 1 the chord fired; 0 and `wait` the first chord entry
 * (the press waits for its partner); -1 none. */
static int chord_partner(struct radiant_act_core *c, struct radiant_act_gesture *g,
			 const struct map_hit *hits, uint8_t n, uint8_t wait[5])
{
	uint32_t t[6];
	struct radiant_act_gesture *all[RADIANT_ACT_GESTURES];
	uint8_t m;

	input_timing(c, t);
	for (uint8_t i = 0; i < n; i++) {
		const uint8_t *e = hits[i].e;
		uint8_t ps, pc;
		struct radiant_act_gesture *o;

		if (hits[i].pattern != RADIANT_ACT_PAT_CHORD) {
			continue;
		}
		ps = (e[2] >> 4) == 15u ? g->slot : (uint8_t)(e[2] >> 4);
		pc = e[2] & 0x0Fu;
		o = gesture_find(c, ps, pc);
		if (o != NULL && !o->has_released && !o->chord_used &&
		    c->now - o->pressed <= (int64_t)t[3]) {
			struct radiant_act_entry en;

			g->chord_used = true;
			o->chord_used = true;
			if (o->waiting) {
				o->waiting = false;
				radiant_act_done(c, &c->procs[o->proc], ST(BASIS_ALREADY));
			}
			(void)entry_of(e, &en);
			act(c, g, &c->procs[g->proc], &en, false);
			return 1;
		}
		memcpy(wait, e, 5);
		return 0;
	}
	m = gesture_snapshot(c, all);
	for (uint8_t i = 0; i < m; i++) {
		struct radiant_act_gesture *o = all[i];
		uint8_t ps;

		if (o == g || !o->waiting || !o->w_has_chord) {
			continue;
		}
		ps = (o->w_chord[2] >> 4) == 15u ? o->slot : (uint8_t)(o->w_chord[2] >> 4);
		if (ps == g->slot && (o->w_chord[2] & 0x0Fu) == g->control &&
		    !o->has_released && c->now - o->pressed <= (int64_t)t[3]) {
			struct radiant_act_entry en;

			g->chord_used = true;
			o->chord_used = true;
			o->waiting = false;
			(void)entry_of(o->w_chord, &en);
			act(c, o, &c->procs[o->proc], &en, false);
			radiant_act_done(c, &c->procs[g->proc], ST(BASIS_ALREADY));
			return 1;
		}
	}
	return -1;
}

/* _chord_naming: a chord entry naming this control as its second control. */
static bool chord_naming(const struct radiant_act_core *c,
			 const struct radiant_act_gesture *g, uint8_t out[5])
{
	for (uint8_t i = 0; i < RADIANT_ACT_MAP_ENTRIES; i++) {
		const uint8_t *e = c->input_map[i];
		uint8_t ps;

		if (!((c->map_used >> i) & 1u) || (e[0] >> 6) != RADIANT_ACT_PAT_CHORD ||
		    ((e[0] >> 4) & 3u) != RADIANT_ACT_SEL_CONTROL) {
			continue;
		}
		ps = (e[2] >> 4) == 15u ? (e[0] & 0x0Fu) : (uint8_t)(e[2] >> 4);
		if (ps == g->slot && (e[2] & 0x0Fu) == g->control) {
			memcpy(out, e, 5);
			return true;
		}
	}
	return false;
}

static void gesture_start(struct radiant_act_core *c, struct radiant_act_gesture *g,
			  struct radiant_act_proc *p)
{
	struct map_hit hits[RADIANT_ACT_MAP_ENTRIES];
	uint8_t n = map_entries(c, g->slot, g->control, g->function, hits);
	uint8_t patterns = 0;
	const uint8_t *press = NULL;
	uint8_t chord[5];
	int got;

	for (uint8_t i = 0; i < n; i++) {
		patterns |= (uint8_t)(1u << hits[i].pattern);
		if (hits[i].pattern == RADIANT_ACT_PAT_PRESS && press == NULL) {
			press = hits[i].e;
		}
	}
	memset(&g->entry, 0, sizeof(g->entry));
	if (press != NULL) {
		entry_from(&g->entry, press);
	} else {
		uint8_t a, v;

		if (default_action(c, g->slot, g->control, g->function, &a, &v)) {
			g->entry.set = true;
			g->entry.action = a;
			g->entry.value = v;
			g->entry.target = 0;
		}
	}
	if (g->entry.set && (g->entry.action & 0x0Fu) == RADIANT_ACT_A_TRIM &&
	    g->entry.value == 0u) {
		g->modifier = true; /* the adjust modifier */
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	got = chord_partner(c, g, hits, n, chord);
	if (got == 1) {
		return;
	}
	if (got < 0) {
		got = chord_naming(c, g, chord) ? 0 : -1;
	}
	if ((patterns & (uint8_t)~(1u << RADIANT_ACT_PAT_PRESS)) != 0u || got == 0) {
		g->waiting = true;
		g->w_long = (patterns >> RADIANT_ACT_PAT_LONG) & 1u;
		g->w_double = (patterns >> RADIANT_ACT_PAT_DOUBLE) & 1u;
		g->w_has_chord = got == 0;
		if (got == 0) {
			memcpy(g->w_chord, chord, 5);
		}
		for (uint8_t i = n; i > 0u; i--) {
			/* the first entry of each pattern */
			if (hits[i - 1u].pattern == RADIANT_ACT_PAT_LONG) {
				memcpy(g->w_long_e, hits[i - 1u].e, 5);
			}
			if (hits[i - 1u].pattern == RADIANT_ACT_PAT_DOUBLE) {
				memcpy(g->w_double_e, hits[i - 1u].e, 5);
			}
		}
		set_rs(c, p, ST(PENDING), R(WAIT_CONDITION));
		return;
	}
	act(c, g, p, &g->entry, false);
}

/* _double_second: a press inside the double window of a released first. */
static bool double_second(struct radiant_act_core *c,
			  struct radiant_act_gesture *g,
			  struct radiant_act_proc *p)
{
	uint32_t t[6];
	struct radiant_act_entry en;

	input_timing(c, t);
	if (!g->waiting || !g->w_double || !g->w_released ||
	    c->now - g->w_released_at >= (int64_t)t[5]) {
		return false;
	}
	g->waiting = false;
	gesture_end(c, g, 1);
	(void)entry_of(g->w_double_e, &en);
	act(c, g, &c->procs[g->proc], &en, false);
	radiant_act_done(c, p, ST(BASIS_ALREADY));
	return true;
}

/* _was_long: the *released* of an open press that still waits for its long
 * press says that the press was one. The time since its *pressed* came can be
 * too short: that one may have waited for a standby beacon. Its press age is
 * not enough either: the *released* of a tap can come late too. So the control
 * must have been heard down just before (3.5). */
static bool was_long(struct radiant_act_core *c,
		     const struct radiant_act_gesture *g,
		     const struct radiant_act_proc *p)
{
	int64_t least = 10 * (int64_t)fp(&p->f, 5, 0);
	uint32_t keep = keepalive_ms(c);
	uint32_t t[6];

	if (!g->waiting || !g->w_long || g->has_released || !g->held_fresh ||
	    c->now - g->last_msg > (int64_t)(keep + keep / 2u)) {
		return false;
	}
	if (p->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
		least -= 100; /* page 35 rounds the age up to the next 100 ms */
	}
	input_timing(c, t);
	return least >= (int64_t)t[4];
}

static void gesture_released(struct radiant_act_core *c,
			     struct radiant_act_gesture *g,
			     struct radiant_act_proc *p, bool long_press)
{
	if (g->chord_used) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		gesture_end(c, g, 1);
		return;
	}
	if (long_press) {
		struct radiant_act_entry en;

		g->waiting = false;
		(void)entry_of(g->w_long_e, &en);
		act(c, g, &c->procs[g->proc], &en, true); /* it is over already */
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		gesture_end(c, g, 1);
		return;
	}
	if (g->waiting) {
		if (g->w_double) {
			g->w_released = true;
			g->w_released_at = c->now;
			radiant_act_done(c, p, ST(BASIS_ALREADY));
			return; /* decided in tick */
		}
		g->waiting = false;
		act(c, g, &c->procs[g->proc], &g->entry, false);
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		gesture_end(c, g, 1);
		return;
	}
	radiant_act_done(c, p, ST(BASIS_ALREADY));
	gesture_end(c, g, 1);
}

/* _gesture_newer: a *released* whose *pressed* was lost names a press newer
 * than the one open on its control, which is over (3.4 rule 4). A first tap
 * that waits for its double is whole: it acts now, before the newer one. */
static void gesture_newer(struct radiant_act_core *c,
			  struct radiant_act_gesture *g)
{
	bool tap = g->waiting && g->w_released;

	if (tap) {
		g->waiting = false;
		act(c, g, &c->procs[g->proc], &g->entry, false);
	}
	gesture_end(c, g, tap ? 1 : 0);
}

/* _short_entry: what one short press of a control does: the press entry's
 * action, or the default one with no such entry, as gesture_start() resolves a
 * press that was heard. */
static struct radiant_act_entry short_entry(struct radiant_act_core *c, uint8_t slot,
					    uint8_t control, uint8_t function)
{
	struct map_hit hits[RADIANT_ACT_MAP_ENTRIES];
	uint8_t n = map_entries(c, slot, control, function, hits);
	struct radiant_act_entry en = { 0 };

	for (uint8_t i = 0; i < n; i++) {
		if (hits[i].pattern == RADIANT_ACT_PAT_PRESS && !en.set) {
			entry_from(&en, hits[i].e);
		}
	}
	if (!en.set) {
		uint8_t a, v;

		if (default_action(c, slot, control, function, &a, &v)) {
			en.set = true;
			en.action = a;
			en.value = v;
		}
	}
	return en;
}

/* _short_press: a *released* for a press never seen is one short press. */
static void short_press(struct radiant_act_core *c, struct radiant_act_gesture *g,
			struct radiant_act_proc *p)
{
	struct radiant_act_entry en = short_entry(c, g->slot, g->control, g->function);

	if (en.set && (en.action & 0x0Fu) == RADIANT_ACT_A_MOMENTARY) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	act(c, g, p, &en, true);
}

/* _long_or_short: a *released* with no gesture to end, on a control with a
 * long press entry, whose press age has reached the long press time: a long
 * press and a short one can no longer be told apart (3.4 rule 5). */
static bool long_or_short(struct radiant_act_core *c, uint8_t slot,
			  uint8_t control, uint8_t function, int64_t press_age)
{
	struct map_hit hits[RADIANT_ACT_MAP_ENTRIES];
	uint8_t n = map_entries(c, slot, control, function, hits);
	uint32_t t[6];

	input_timing(c, t);
	if (press_age < (int64_t)t[4]) {
		return false;
	}
	for (uint8_t i = 0; i < n; i++) {
		if (hits[i].pattern == RADIANT_ACT_PAT_LONG) {
			return true;
		}
	}
	return false;
}

/* _late_stop: the short press stops the motion. That one runs all the same: a
 * stop that comes late does less harm than one that does not come. */
static bool late_stop(struct radiant_act_core *c, uint8_t slot, uint8_t control,
		      uint8_t function)
{
	struct radiant_act_entry en = short_entry(c, slot, control, function);

	return en.set && (en.action & 0x0Fu) == RADIANT_ACT_A_STOP;
}

static void op_input(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	const struct radiant_act_fields *f = &p->f;
	struct radiant_act_slot *s = radiant_act_slot_of(c, p->slot);
	uint8_t control = (uint8_t)fp(f, 1, 0);
	uint8_t action = (uint8_t)fp(f, 3, 0);
	uint8_t q = (uint8_t)fp(f, 4, 0);
	uint8_t function = PRESENT(f, 2) ? (uint8_t)f->p[2]
					 : control_function(s, control);
	uint8_t newest = 0;
	bool have = newest_get(s, control, &newest);
	struct radiant_act_gesture *g = gesture_find(c, p->slot, control);

	if (action == RADIANT_ACT_ACTION_PRESSED) {
		if (!radiant_act_press_is_new(q, have, newest)) {
			radiant_act_done(c, p, ST(BASIS_ALREADY)); /* rule 3 */
			return;
		}
		newest_put(s, control, q);
		if (g != NULL && double_second(c, g, p)) {
			return;
		}
		if (g != NULL) {
			gesture_end(c, g, 0); /* rule 4 */
		}
		g = gesture_new(c, p->slot, control, q, function, p);
		gesture_start(c, g, p);
		return;
	}
	if (action == RADIANT_ACT_ACTION_HELD) {
		if (g == NULL || g->press_id != q || g->has_released) {
			radiant_act_done(c, p, ST(BASIS_ALREADY));
			return;
		}
		g->last_msg = c->now;
		g->held_fresh = proc_age(c, p) == 0;
		if (g->nhelds == RADIANT_ACT_HELDS) {
			memmove(&g->helds[0], &g->helds[1],
				sizeof(g->helds[0]) * (RADIANT_ACT_HELDS - 1u));
			g->nhelds--;
		}
		g->helds[g->nhelds++] = c->now;
		if (g->momentary != NO_PROC && c->kind != NULL &&
		    c->kind->keep_momentary != NULL) {
			c->kind->keep_momentary(c, &c->procs[g->momentary]);
		}
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	/* released */
	if (g != NULL && g->press_id == q) {
		bool long_press = was_long(c, g, p);

		g->last_msg = c->now;
		g->has_released = true;
		g->released = c->now;
		gesture_released(c, g, p, long_press);
		return;
	}
	{
		int64_t press_age = 10 * (int64_t)fp(f, 5, 0);
		/* P, when its gesture ended undecided (tick_gestures()), is as
		 * good as never seen, once: this is its last word, run or too
		 * old */
		bool unacted = have && q == newest &&
			       (s->undecided & control_bit(control)) != 0u;

		bool fresh = radiant_act_press_is_new(q, have, newest);

		if (unacted) {
			s->undecided &= (uint16_t)~control_bit(control);
		}
		if (fresh && g != NULL) {
			gesture_newer(c, g);
		}
		if ((fresh || unacted) &&
		    long_or_short(c, p->slot, control, function, press_age) &&
		    !(press_age <= p->max_age_ms &&
		      late_stop(c, p->slot, control, function))) {
			/* nothing runs, now or later: the id is used */
			newest_put(s, control, q);
			set_rs(c, p, ST(EXPIRED), R(NONE));
			return;
		}
		if ((fresh || unacted) && press_age <= p->max_age_ms) {
			struct radiant_act_gesture tmp;

			newest_put(s, control, q); /* rule 5 */
			memset(&tmp, 0, sizeof(tmp));
			tmp.slot = p->slot;
			tmp.control = control;
			tmp.press_id = q;
			tmp.function = function;
			tmp.pressed = c->now - press_age;
			tmp.last_msg = c->now;
			tmp.has_released = true;
			tmp.released = c->now;
			tmp.proc = radiant_act_proc_index(c, p);
			tmp.momentary = NO_PROC;
			short_press(c, &tmp, p);
			return;
		}
	}
	radiant_act_done(c, p, ST(BASIS_ALREADY));
}

static bool can_repeat(struct radiant_act_core *c)
{
	if (c->kind != NULL && c->kind->can_repeat != NULL) {
		return c->kind->can_repeat(c);
	}
	return c->motion == NO_PROC;
}

/* repeat_step: a hold-repeat step, an internal procedure of the press's
 * slot. */
static void repeat_step(struct radiant_act_core *c, struct radiant_act_gesture *g,
			int32_t n)
{
	/* a copy: proc_new() may not take the press's own procedure (it is
	 * referenced, and the pool is sized past every reference), but the
	 * step reads nothing it could reclaim either way */
	const struct radiant_act_proc src = c->procs[g->proc];
	struct radiant_act_proc *p;

	if (src.rank < RADIANT_ACT_RANK_RIDER && radiant_act_override_active(c)) {
		return; /* _input_overridden(proc, A_STEP) */
	}
	p = proc_new(c);
	p->slot = g->slot;
	p->number = src.number;
	p->opcode = OP(INPUT);
	p->cls = CLS(INPUT);
	p->transport = src.transport;
	p->f = src.f;
	p->arrived = c->now;
	p->max_age_ms = src.max_age_ms;
	p->rank = src.rank;
	p->reported = true;
	p->internal = true;
	if (!(c->kind != NULL && c->kind->action != NULL &&
	      c->kind->action(c, p, RADIANT_ACT_A_STEP, n))) {
		set_rs(c, p, ST(REJECTED), R(NOT_SUPPORTED));
	}
}

static void tick_gestures(struct radiant_act_core *c)
{
	uint32_t t[6];
	struct radiant_act_gesture *all[RADIANT_ACT_GESTURES];
	uint8_t n = gesture_snapshot(c, all);
	int64_t gone = RADIANT_ACT_GESTURE_INTERVALS * (int64_t)keepalive_ms(c);

	input_timing(c, t);
	for (uint8_t i = 0; i < n; i++) {
		struct radiant_act_gesture *g = all[i];

		if (g->waiting) {
			if (g->w_released) {
				if (c->now - g->w_released_at >= (int64_t)t[5]) {
					g->waiting = false;
					act(c, g, &c->procs[g->proc], &g->entry, false);
					gesture_end(c, g, 1);
				}
				continue;
			}
			if (g->w_long && !g->has_released &&
			    c->now - g->pressed >= (int64_t)t[4]) {
				struct radiant_act_entry en;

				g->waiting = false;
				(void)entry_of(g->w_long_e, &en);
				act(c, g, &c->procs[g->proc], &en, false);
				memset(&g->entry, 0, sizeof(g->entry));
				continue;
			}
			if (g->w_has_chord && !g->w_long && !g->w_double &&
			    c->now - g->pressed >= (int64_t)t[3]) {
				g->waiting = false;
				act(c, g, &c->procs[g->proc], &g->entry, false);
				continue;
			}
		}
		if (!g->has_released && c->now - g->last_msg >= gone) {
			struct radiant_act_slot *s = radiant_act_slot_of(c, g->slot);
			uint8_t newest;

			/* still waiting for a long or a double press: it did
			 * nothing. A chord can no longer take it: the longest
			 * chord window (200 ms) is shorter than `gone`. The
			 * bit is read against P, so only P may set it. */
			if (g->waiting && !g->void_late &&
			    newest_get(s, g->control, &newest) &&
			    newest == g->press_id) {
				s->undecided |= control_bit(g->control);
			}
			gesture_end(c, g, 2);
			continue;
		}
		/* hold-repeat (shifting 3.5 rule 2): a press entry's step */
		if (g->entry.set && (g->entry.action & 0x0Fu) == RADIANT_ACT_A_STEP &&
		    !g->waiting && !g->has_released && g->steps != 0u &&
		    g->steps < t[2] && c->now - g->pressed >= (int64_t)t[0] &&
		    c->now - g->last_step >= (int64_t)t[1] && can_repeat(c)) {
			int fresh = -1;

			for (uint8_t h = 0; h < g->nhelds; h++) {
				if (g->helds[h] > g->last_step) {
					fresh = h;
					break;
				}
			}
			if (fresh >= 0) {
				radiant_act_ms_t first = g->helds[fresh];
				uint8_t k = 0;
				uint8_t value = g->entry.value;

				for (uint8_t h = 0; h < g->nhelds; h++) {
					if (g->helds[h] > first) {
						g->helds[k++] = g->helds[h];
					}
				}
				g->nhelds = k;
				g->steps++;
				g->last_step = c->now;
				repeat_step(c, g,
					    value >= 128u ? (int32_t)value - 256
							  : (int32_t)value);
			}
		}
	}
}

static void end_slot_activity(struct radiant_act_core *c, uint8_t index,
			      uint8_t cause_override)
{
	struct radiant_act_gesture *all[RADIANT_ACT_GESTURES];
	uint8_t n;

	if (c->override && c->override_slot == index) {
		end_override(c, cause_override);
	}
	n = gesture_snapshot(c, all);
	for (uint8_t i = 0; i < n; i++) {
		if (all[i]->slot == index) {
			gesture_end(c, all[i], 0);
		}
	}
	c->slots[index].undecided = 0;
}

/* ── Time (tick) ────────────────────────────────────────────────────────── */

static void tick_comm_loss(struct radiant_act_core *c)
{
	if (c->teach || !comm_loss_ready(c)) {
		return;                 /* 16.6: in teach it waits */
	}
	c->at_fallback = true;
	c->comm_loss_acted = true;
	log4(c, EV(FALLBACK), 0, ST(COMM_SAFE_AFTER_T), 0, 0, 2);
	if (c->kind != NULL && c->kind->fallback != NULL) {
		c->kind->fallback(c);
	}
	radiant_act_state_page_changed(c);
}

static void expire_waiting(struct radiant_act_core *c)
{
	uint8_t list[RADIANT_ACT_GESTURES + 1];
	uint8_t n = 0;
	struct radiant_act_gesture *all[RADIANT_ACT_GESTURES];
	uint8_t m = gesture_snapshot(c, all);

	for (uint8_t i = 0; i < m; i++) {
		if (all[i]->waiting && !radiant_act_proc_terminal(&c->procs[all[i]->proc])) {
			list[n++] = all[i]->proc;
		}
	}
	if (c->cfg.moving && c->motion != NO_PROC &&
	    c->procs[c->motion].state == ST(PENDING)) {
		list[n++] = c->motion;
	}
	for (uint8_t i = 0; i < n; i++) {
		struct radiant_act_proc *p = &c->procs[list[i]];

		if (p->state == ST(PENDING) && proc_age(c, p) > p->max_age_ms) {
			for (uint8_t g = 0; g < RADIANT_ACT_GESTURES; g++) {
				if (c->gestures[g].used && c->gestures[g].proc == list[i]) {
					c->gestures[g].waiting = false;
				}
			}
			if (c->kind != NULL && c->kind->on_expire != NULL) {
				c->kind->on_expire(c, p);
			}
			set_rs(c, p, ST(EXPIRED), R(NONE));
		}
	}
}

static void s28_tick(struct radiant_act_core *c);

static void tick(struct radiant_act_core *c)
{
	if (c->window != RADIANT_ACT_WINDOW_CLOSED && c->now >= c->window_until) {
		close_window(c);
	}
	if (c->teach && c->now - c->teach_t >= RADIANT_ACT_TEACH_TIMEOUT_MS) {
		teach_end(c);
	}
	(void)radiant_act_override_active(c);
	tick_gestures(c);
	tick_comm_loss(c);
	s28_tick(c);
	/* 14.1: a command past its maximum age expires before the kind's tick
	 * could start it */
	expire_waiting(c);
	if (c->kind != NULL && c->kind->tick != NULL) {
		c->kind->tick(c);
	}
}

void radiant_act_advance(struct radiant_act_core *c, radiant_act_ms_t now)
{
	c->now = now;
	tick(c);
}

/* ── Section 28 at the component (tools/ant_section28.py) ───────────────── */

#define INDEX_LIMIT    (1u << 24)
#define EPOCH_LIMIT    (1 << 16)
#define ROUTINE_EVERY  8u
#define SUBPAGE3_EVERY 256u

static const uint8_t pair_frame_order[8] = { 0, 1, 2, 3, 0, 4, 5, 6 };

uint32_t radiant_act_observer_period(const struct radiant_act_core *c)
{
	return c->cfg.observer_period != 0u ? c->cfg.observer_period : 8192u;
}

static bool s28_keyed(const struct radiant_act_core *c)
{
	return c->s28.x_auth && c->s28.flash_ok && c->s28.has_root;
}

/* What page 60 carries has changed (the window ended, its result is out, the
 * root was replaced): the frame held over the step is stale and does not go
 * again. Every other page 60 frame repeats over its step, the result and the
 * root frames as the window's own (28.1.1). */
static void s28_page60_over(struct radiant_act_core *c)
{
	if (c->held_page == RADIANT_ACT_PAGE_PAIRING) {
		c->held_page = 0;
		c->held_left = 0;
	}
}

static void s28_clear_pages(struct radiant_act_s28 *s)
{
	s->page_n = 0;
	s->holes_n = 0;
}

/* Whole message periods since the key epoch began (28.2.2), unclamped to
 * the index range: m = floor((d * 32768000 + counts) / (counts * 10^6)). */
static int64_t s28_periods(const struct radiant_act_core *c)
{
	int64_t counts = radiant_act_observer_period(c);
	int64_t d = c->now - c->s28.epoch_t0;

	if (d < 0) {
		d = 0;
	}
	if (d > (int64_t)1 << 37) {
		d = (int64_t)1 << 37;  /* past any index */
	}
	return (d * 32768000 + counts) / (counts * 1000000);
}

/* A new key epoch restarts the index at 0, and one stale-session window
 * in any 4W messages (28.2.6) counts message periods: the last answer
 * keeps its distance as an index at or below 0, and one 4W or more back
 * is forgotten. As the model's _carry_stale. */
static void s28_carry_stale(struct radiant_act_core *c)
{
	struct radiant_act_s28 *s = &c->s28;
	int64_t gap;

	if (!s->has_last_stale) {
		return;
	}
	gap = s28_periods(c) - (int64_t)s->last_stale;
	if (gap < (int64_t)(4u * s->w)) {
		s->last_stale = (int32_t)-gap;
	} else {
		s->has_last_stale = false;
	}
}

/* Root, G and E as one record, written before they are used on the air
 * (28.2.4, 28.2.5): a failed write fails closed until one succeeds. */
static void s28_persist(struct radiant_act_core *c)
{
	if (c->io.nvm_write != NULL) {
		c->s28.flash_ok =
			c->io.nvm_write(c->io.user, RADIANT_ACT_NVM_XAUTH, 0) == 0;
	}
}

static void s28_rotate(struct radiant_act_core *c)
{
	struct radiant_act_s28 *s = &c->s28;

	rnd_bytes(c, s->k_bcast, 16);
	s->has_root = true;
	s->generation++;
	s->epoch = 0;
	s28_carry_stale(c);
	s->epoch_t0 = c->now;
	s28_clear_pages(s);
	s->rootq_n = 0;
	if (s->win == RADIANT_ACT_WIN_NONE) {
		s28_page60_over(c); /* a frame of the old root's set */
	}
	s->root_n = 0;
	s->root_i = 0;
	c->wake493 = true;
	s->rotations++;
	s28_persist(c);
}

static void s28_new_epoch(struct radiant_act_core *c)
{
	struct radiant_act_s28 *s = &c->s28;

	s->epoch++;
	if (s->epoch >= EPOCH_LIMIT) {
		s28_rotate(c);
		return;
	}
	s28_carry_stale(c);
	s->epoch_t0 = c->now;
	s28_clear_pages(s);
	c->wake493 = true;
	s28_persist(c); /* E is kept in flash, advanced before first use */
}

/* message_index: message periods since the key epoch began (28.2.2). The
 * model's int((now - t0) / period + 1e-6) in integers: period = counts
 * / 32.768 ms, so m = floor((d * 32768000 + counts) / (counts * 10^6)). */
static uint32_t s28_message_index(struct radiant_act_core *c)
{
	int64_t m = s28_periods(c);

	if (m >= (int64_t)INDEX_LIMIT) {
		s28_new_epoch(c);
		m = 0;
	}
	return (uint32_t)m;
}

static void s28_session_started(struct radiant_act_core *c)
{
	if (c->s28.x_auth) {
		if (!c->s28.has_root) {
			rnd_bytes(c, c->s28.k_bcast, 16);
			c->s28.has_root = true;
		}
		s28_new_epoch(c);
	}
}

static bool s28_rotates(const struct radiant_act_core *c,
			const struct radiant_act_slot *s)
{
	return c->s28.x_auth && s->transport == RADIANT_ACT_TRANSPORT_RADIANT &&
	       s->route != RADIANT_ACT_ROUTE_OPEN && !c->s28.freeing;
}

static bool s28_may_remove(struct radiant_act_core *c,
			   const struct radiant_act_slot *s)
{
	return c->s28.flash_ok || !s28_rotates(c, s);
}

static void s28_rootq_drop(struct radiant_act_s28 *s, uint8_t slot)
{
	uint8_t k = 0;

	for (uint8_t i = 0; i < s->rootq_n; i++) {
		if (s->rootq[i].slot != slot) {
			s->rootq[k++] = s->rootq[i];
		}
	}
	s->rootq_n = k;
}

static void s28_slot_removed(struct radiant_act_core *c,
			     const struct radiant_act_slot *s)
{
	s28_rootq_drop(&c->s28, s->index);
	if (c->s28.win != RADIANT_ACT_WIN_NONE && c->s28.has_slot &&
	    c->s28.slot == s->index) {
		c->s28.has_slot = false;
	}
	if (s28_rotates(c, s)) {
		s28_rotate(c);
	}
}

static void s28_confirm(struct radiant_act_core *c, struct radiant_act_slot *s)
{
	s->pending = false;
	nvm(c, RADIANT_ACT_NVM_SLOT, s->index); /* once per pairing */
	c->s28.completed++;
	if (c->s28.win != RADIANT_ACT_WIN_NONE && c->s28.has_slot &&
	    c->s28.slot == s->index) {
		c->s28.confirmed = true;
	}
}

static void s28_request_control_accepted(struct radiant_act_core *c,
					 struct radiant_act_slot *s,
					 const struct radiant_act_proc *p)
{
	struct radiant_act_s28 *x = &c->s28;

	if (!s28_keyed(c) || s->pending || s->route == RADIANT_ACT_ROUTE_OPEN ||
	    !s->has_key || !p->has_counter) {
		return;
	}
	s28_rootq_drop(x, s->index);
	if (x->rootq_n < RADIANT_ACT_SLOTS) {
		x->rootq[x->rootq_n].slot = s->index;
		x->rootq[x->rootq_n].session_id = c->session_id;
		x->rootq[x->rootq_n].counter = p->counter;
		x->rootq_n++;
	}
}

static void s28_window_opened(struct radiant_act_core *c)
{
	struct radiant_act_s28 *s = &c->s28;
	uint8_t pub[32];

	/* 28.1.4: a fresh key pair per window under the scalar rule: the
	 * port's hook advances and writes its counter before the key goes on
	 * the air; without one, io.random (the reference model's draw). */
	if (c->io.pair_scalar != NULL) {
		if (c->io.pair_scalar(c->io.user, s->scalar) != 0) {
			radiant_sec_wipe(s->scalar, sizeof(s->scalar));
			return; /* no scalar: the window has no RadiANT side */
		}
	} else {
		rnd_bytes(c, s->scalar, 32);
	}
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (radiant_act_public_key(s->scalar, pub) != 0 ||
	    radiant_act_key_set(pub, s->pub_set) != 0) {
		radiant_sec_wipe(s->scalar, sizeof(s->scalar));
		return;
	}
#else
	/* No X25519: the window has no RadiANT side (28.1 off). */
	(void)pub;
	return;
#endif
	s28_page60_over(c); /* a result of the window before */
	s->win = RADIANT_ACT_WIN_TAKING;
	s->held_mask = 0;
	s->complete = false;
	s->has_slot = false;
	s->confirmed = false;
	s->frame = 0;
	s->opened++;
	c->wake48 = true;
	keep_awake(c);
}

static void s28_result(struct radiant_act_core *c, uint8_t status, uint8_t slot,
		       uint32_t kid)
{
	struct radiant_act_s28 *s = &c->s28;

	s->win = RADIANT_ACT_WIN_RESULT;
	s28_page60_over(c); /* the result goes next, not the window's frame */
	/* the exchange is over: the window's private key and the peer's set
	 * are not needed again (C6) */
	radiant_sec_wipe(s->scalar, sizeof(s->scalar));
	radiant_sec_wipe(s->peer, sizeof(s->peer));
	s->held_mask = 0;
	radiant_act_p60_result_encode(status, slot, kid, s->result);
	s->status = status;
	s->until = c->now + (status == RADIANT_ACT_PAIR_ACCEPTED
				     ? RADIANT_ACT_PAIR_PENDING_MS
				     : RADIANT_ACT_PAIR_RESULT_MS);
	if (c->window != RADIANT_ACT_WINDOW_CLOSED) {
		s->closing = true;
		close_window(c);
		s->closing = false;
	}
}

static void s28_window_closed(struct radiant_act_core *c)
{
	struct radiant_act_s28 *s = &c->s28;

	if (s->closing || s->win != RADIANT_ACT_WIN_TAKING) {
		return;
	}
	if (s->held_mask != 0u) {
		s28_result(c, RADIANT_ACT_PAIR_INCOMPLETE, 0xFF, 0xFFFFFFFFu);
	} else {
		s->win = RADIANT_ACT_WIN_NONE;
		s28_page60_over(c);
		radiant_sec_wipe(s->scalar, sizeof(s->scalar));
	}
}

/* RAM is gone (a power loss): an open window ends unseen, no result frame,
 * its key pair with it; a pending slot it made is freed, not removed
 * (28.2.5); the root sets queued are dropped. As the model's power_lost. */
static void s28_power_lost(struct radiant_act_core *c)
{
	struct radiant_act_s28 *s = &c->s28;

	if (s->win != RADIANT_ACT_WIN_NONE && s->has_slot) {
		struct radiant_act_slot *sl = radiant_act_slot_of(c, s->slot);

		if (sl != NULL && sl->pending) {
			s->freeing = true;
			(void)remove_slot(c, s->slot, 0);
			s->freeing = false;
			s->pending_freed++;
		}
	}
	s->win = RADIANT_ACT_WIN_NONE;
	s28_page60_over(c);
	s->has_slot = false;
	radiant_sec_wipe(s->scalar, sizeof(s->scalar));
	radiant_sec_wipe(s->peer, sizeof(s->peer));
	s->held_mask = 0;
	s->rootq_n = 0;
	s->root_n = 0;
	s->root_i = 0;
}

static void s28_receive(struct radiant_act_core *c, const uint8_t data[8])
{
	struct radiant_act_s28 *s = &c->s28;
	struct radiant_act_pair_decoded fr;
	uint8_t set[36];

	radiant_act_pair_decode(data, &fr);
	if (s->win != RADIANT_ACT_WIN_TAKING || fr.frame != RADIANT_ACT_PF_KEY ||
	    fr.page != RADIANT_ACT_PAGE_PAIRING_REPLY) {
		s->ignored++;
		return;
	}
	if ((s->held_mask >> fr.index) & 1u) {
		if (memcmp(s->held[fr.index], fr.chunk, 6) != 0) {
			s->failed_two++; /* a second sender */
			s28_result(c, RADIANT_ACT_PAIR_FAILED, 0xFF, 0xFFFFFFFFu);
		}
		return; /* a repeat */
	}
	memcpy(s->held[fr.index], fr.chunk, 6);
	s->held_mask |= (uint8_t)(1u << fr.index);
	s->last_t = c->now;
	if (s->held_mask == (1u << RADIANT_ACT_PAIR_KEY_FRAMES) - 1u) {
		for (uint8_t i = 0; i < RADIANT_ACT_PAIR_KEY_FRAMES; i++) {
			memcpy(&set[6 * i], s->held[i], 6);
		}
		if (!radiant_act_key_set_ok(set)) {
			s28_result(c, RADIANT_ACT_PAIR_FAILED, 0xFF, 0xFFFFFFFFu);
		} else {
			s->complete = true;
			s->complete_t = c->now;
			memcpy(s->peer, set, 32);
		}
	}
}

static void s28_tick(struct radiant_act_core *c)
{
	struct radiant_act_s28 *s = &c->s28;

	if (s->win == RADIANT_ACT_WIN_NONE) {
		return;
	}
	if (s->win == RADIANT_ACT_WIN_TAKING && !s->complete && s->held_mask != 0u &&
	    c->now - s->last_t >= RADIANT_ACT_PAIR_PARTIAL_MS) {
		s->held_mask = 0; /* a partial set dropped */
	}
	if (s->win == RADIANT_ACT_WIN_TAKING && s->complete &&
	    c->now - s->complete_t >= RADIANT_ACT_PAIR_COLLECT_MS) {
#if defined(CONFIG_RADIANT_SEC_X25519)
		uint8_t key[16];
		uint32_t kid = 0;
		int index;

		if (radiant_act_k_slot_exchange(s->scalar, NULL, s->peer, key) != 0) {
			s28_result(c, RADIANT_ACT_PAIR_FAILED, 0xFF, 0xFFFFFFFFu);
			return; /* a refused key */
		}
		s->closing = true;
		index = radiant_act_pair_radiant(c, c->now, key,
						 RADIANT_ACT_ROUTE_WINDOW, 0xFF, true);
		s->closing = false;
		if (index < 0) {
			radiant_sec_wipe(key, sizeof(key));
			s28_result(c, RADIANT_ACT_PAIR_TABLE_FULL, 0xFF, 0xFFFFFFFFu);
			return;
		}
		s->has_slot = true;
		s->slot = (uint8_t)index;
		(void)radiant_act_key_id(key, &kid);
		radiant_sec_wipe(key, sizeof(key));
		s28_result(c, RADIANT_ACT_PAIR_ACCEPTED, (uint8_t)index, kid);
		return;
#endif
	}
	if (s->win == RADIANT_ACT_WIN_RESULT) {
		if (s->status == RADIANT_ACT_PAIR_ACCEPTED && s->confirmed) {
			s->win = RADIANT_ACT_WIN_NONE;
			s28_page60_over(c); /* it is on the air until confirmed */
		} else if (c->now >= s->until) {
			if (s->status == RADIANT_ACT_PAIR_ACCEPTED && s->has_slot) {
				struct radiant_act_slot *sl = radiant_act_slot_of(c, s->slot);

				if (sl != NULL && sl->pending) {
					s->freeing = true; /* not a removal (28.2.5) */
					(void)remove_slot(c, s->slot, 0);
					s->freeing = false;
					s->pending_freed++;
				}
			}
			s->win = RADIANT_ACT_WIN_NONE;
			s28_page60_over(c);
		}
	}
}

static bool s28_keeps_awake(const struct radiant_act_core *c)
{
	return c->s28.win != RADIANT_ACT_WIN_NONE || c->s28.root_i < c->s28.root_n ||
	       c->s28.rootq_n != 0u;
}

static bool s28_subpage3(struct radiant_act_core *c, struct radiant_act_p49 *out)
{
	if (!s28_keyed(c)) {
		return false; /* fail closed */
	}
	/* the model's order: G and E read, then the index (which may start
	 * a new epoch at 2^24) */
	out->subpage = 3;
	out->anchor.generation = (uint8_t)(c->s28.generation & 0xFFu);
	out->anchor.key_epoch = (uint16_t)c->s28.epoch;
	out->anchor.message_index = s28_message_index(c);
	return true;
}

static void s28_root_frames_for(struct radiant_act_core *c, uint8_t index,
				uint32_t session_id, uint32_t counter)
{
	struct radiant_act_s28 *s = &c->s28;
	const struct radiant_act_slot *sl = radiant_act_slot_of(c, index);
	struct radiant_act_root_bind bind = { session_id, counter, index };
	uint8_t set[30];

	s->root_n = 0;
	s->root_i = 0;
	if (sl == NULL || !sl->has_key || !s28_keyed(c)) {
		return;
	}
	if (radiant_act_root_wrap(sl->k_slot, s->generation, c->cfg.devnum,
				  s->k_bcast, s->w, &bind, set) != 0) {
		return;
	}
	for (uint8_t pass = 0; pass < RADIANT_ACT_PAIR_ROOT_PASSES; pass++) {
		for (uint8_t i = 0; i < RADIANT_ACT_PAIR_ROOT_FRAMES; i++) {
			(void)radiant_act_root_frame_encode(i, set,
							    s->root_frames[s->root_n++]);
		}
	}
}

/* pick: page 60 in the even messages while it is on the air (28.1.1). */
static bool s28_pick(struct radiant_act_core *c, uint8_t out[8])
{
	struct radiant_act_s28 *s = &c->s28;
	struct radiant_act_p49 sub;

	if (s->win == RADIANT_ACT_WIN_NONE && s->root_i >= s->root_n &&
	    s->rootq_n == 0u) {
		return false;
	}
	s->msg++;
	if (s->msg % 2u) {
		if (s->msg % 32u == 1u && s->msg > 1u) {
			radiant_act_page48(c, out);
			return true;
		}
		if (s->msg % SUBPAGE3_EVERY == 3u && s28_subpage3(c, &sub)) {
			radiant_act_page49(c, 3, out);
			return true;
		}
		return false; /* odd: page 1 or what must go */
	}
	if (s->win == RADIANT_ACT_WIN_TAKING) {
		uint8_t frame = pair_frame_order[s->frame % 8u];

		s->frame++;
		if (frame == 0u) {
			radiant_act_pairing_beacon(c, out);
		} else {
			(void)radiant_act_key_frame_encode(RADIANT_ACT_PAGE_PAIRING, frame,
							   s->pub_set, out);
		}
		return true;
	}
	if (s->win == RADIANT_ACT_WIN_RESULT &&
	    !(s->status == RADIANT_ACT_PAIR_ACCEPTED && s->confirmed)) {
		memcpy(out, s->result, 8);
		return true;
	}
	if (s->root_i >= s->root_n && s->rootq_n != 0u) {
		uint8_t index = s->rootq[0].slot;
		uint32_t sid = s->rootq[0].session_id;
		uint32_t counter = s->rootq[0].counter;

		for (uint16_t i = 0; i < c->tagged_q.n; i++) {
			const struct radiant_act_queued *q =
				q_at(c->tagged, &c->tagged_q, RADIANT_ACT_TAGGED_Q, i);

			if (q->slot == index && q->counter == counter) {
				return false; /* the tagged answer goes first */
			}
		}
		memmove(&s->rootq[0], &s->rootq[1],
			sizeof(s->rootq[0]) * (s->rootq_n - 1u));
		s->rootq_n--;
		s28_root_frames_for(c, index, sid, counter);
	}
	if (s->root_i < s->root_n) {
		memcpy(out, s->root_frames[s->root_i++], 8);
		if (s->root_i >= s->root_n) {
			s->root_i = 0;
			s->root_n = 0;
		}
		return true;
	}
	return false;
}

static bool s28_routine_allowed(struct radiant_act_core *c)
{
	if (c->s28.win != RADIANT_ACT_WIN_NONE || c->s28.root_i < c->s28.root_n ||
	    c->s28.rootq_n != 0u) {
		return false; /* routine pages pause (28.1.1) */
	}
	if (s28_keyed(c)) {
		uint32_t m = s28_message_index(c);

		return (m / c->s28.w) % ROUTINE_EVERY == ROUTINE_EVERY - 1u;
	}
	return true;
}

static bool s28_stale_answer_allowed(struct radiant_act_core *c)
{
	if (!s28_keyed(c)) {
		uint32_t m = c->msg_index;

		if (c->has_last_stale_msg && m - c->last_stale_msg < 4u * 4u) {
			return false;
		}
		c->has_last_stale_msg = true;
		c->last_stale_msg = m;
		return true;
	}
	{
		uint32_t m = s28_message_index(c);

		/* Signed: a new key epoch carries the last answer over as an
		 * index at or below 0 (s28_carry_stale). */
		if (c->s28.has_last_stale &&
		    (int64_t)m - (int64_t)c->s28.last_stale <
		    (int64_t)(4u * c->s28.w)) {
			return false;
		}
		c->s28.has_last_stale = true;
		c->s28.last_stale = (int32_t)m;
		return true;
	}
}

static int s28_page_find(const struct radiant_act_s28 *s, uint32_t m)
{
	for (uint8_t i = 0; i < s->page_n; i++) {
		if (s->page_m[i] == m) {
			return i;
		}
	}
	return -1;
}

static bool s28_hole(const struct radiant_act_s28 *s, uint32_t m)
{
	for (uint8_t i = 0; i < s->holes_n; i++) {
		if (s->holes[i] == m) {
			return true;
		}
	}
	return false;
}

/* page1_byte7: byte m mod W of the previous window's tag; 0x00 in the first
 * window of a key epoch or after a window with a hole. */
static uint8_t s28_page1_byte7(struct radiant_act_core *c)
{
	struct radiant_act_s28 *s = &c->s28;
	uint32_t m, start;
	int64_t prev;
	uint8_t pages[8][8];
	uint8_t tag[8];
	struct radiant_sec_key k;
	int at;

	if (!s28_keyed(c)) {
		return 0xFF;
	}
	m = s28_message_index(c);
	at = s28_page_find(s, m);
	if (at >= 0) {
		return s->page_b[at][7];
	}
	start = m - m % s->w;
	prev = (int64_t)start - s->w;
	if (prev < 0) {
		return 0x00;
	}
	for (uint8_t i = 0; i < s->w; i++) {
		int j = s28_page_find(s, (uint32_t)prev + i);

		if (j < 0 || s28_hole(s, (uint32_t)prev + i)) {
			return 0x00;
		}
		memcpy(pages[i], s->page_b[j], 8);
	}
	if (radiant_act_k_p1(s->k_bcast, (uint16_t)s->epoch, c->cfg.devnum, &k) != 0 ||
	    radiant_act_xauth_tag(&k, c->cfg.devnum, (uint32_t)prev,
				  (const uint8_t (*)[8])pages, s->w, tag) != 0) {
		return 0x00;
	}
	return tag[m - start];
}

/* frozen_page1: every copy of page 1 in one period is the first (28.2.2). */
static void s28_frozen_page1(struct radiant_act_core *c, uint8_t page[8])
{
	struct radiant_act_s28 *s = &c->s28;
	uint32_t m;
	int at;
	uint8_t k = 0;

	if (!s28_keyed(c)) {
		return;
	}
	m = s28_message_index(c);
	at = s28_page_find(s, m);
	if (at >= 0) {
		memcpy(page, s->page_b[at], 8);
		return;
	}
	for (uint8_t i = 0; i < s->page_n; i++) {
		if ((int64_t)s->page_m[i] >= (int64_t)m - 2 * (int64_t)s->w) {
			s->page_m[k] = s->page_m[i];
			memcpy(s->page_b[k], s->page_b[i], 8);
			k++;
		}
	}
	s->page_n = k;
	if (s->page_n < RADIANT_ACT_XAUTH_KEEP) {
		s->page_m[s->page_n] = m;
		memcpy(s->page_b[s->page_n], page, 8);
		s->page_n++;
	}
}

static void s28_note_sent(struct radiant_act_core *c, const uint8_t page[8])
{
	struct radiant_act_s28 *s = &c->s28;
	uint32_t m;
	uint8_t k = 0;

	if (!s28_keyed(c) || page[0] == RADIANT_ACT_PAGE_STATE) {
		return;
	}
	m = s28_message_index(c);
	if (s28_hole(s, m)) {
		return;
	}
	for (uint8_t i = 0; i < s->holes_n; i++) {
		if ((int64_t)s->holes[i] >= (int64_t)m - 2 * (int64_t)s->w) {
			s->holes[k++] = s->holes[i];
		}
	}
	s->holes_n = k;
	if (s->holes_n < RADIANT_ACT_XAUTH_KEEP) {
		s->holes[s->holes_n++] = m;
	}
}

void radiant_act_set_flash_ok(struct radiant_act_core *c, bool ok)
{
	c->s28.flash_ok = ok;
}

static uint8_t pairing_role_now(const struct radiant_act_core *c)
{
	return c->window == RADIANT_ACT_WINDOW_REMOTE ? RADIANT_ACT_ROLE_RIDER
						      : RADIANT_ACT_ROLE_CONFIG_APP;
}

void radiant_act_pairing_beacon(struct radiant_act_core *c, uint8_t out[8])
{
	int64_t left = 0;
	struct radiant_act_p60_beacon b;

	if (c->window_until != NEVER) {
		left = (c->window_until - c->now);
		left = left < 0 ? 0 : left / 1000;
	}
	b.kind = c->cfg.kind;
	b.window = c->window;
	b.has_ble = c->cfg.has_ble;
	b.x_auth = c->s28.x_auth;
	b.position = c->cfg.position;
	b.room = radiant_act_room_for(c, pairing_role_now(c));
	b.remaining_s = sat_byte(left);
	radiant_act_p60_beacon_encode(&b, out);
}

/* ── RadiANT receive (14) ───────────────────────────────────────────────── */

static uint32_t sat24(uint32_t v)
{
	return v >= 0xFFFFFCu ? 0xFFFFFCu : v + 1u;
}

static struct radiant_act_peer peer_of(const struct radiant_act_core *c,
				       uint8_t slot)
{
	struct radiant_act_peer peer = {
		.device_type = c->device_type,
		.devnum = c->cfg.devnum,
		.session_id = c->session_id,
		.slot = slot,
	};

	return peer;
}

/* When the beacon that a verified frame answered went out, from when the
 * frame arrived: a one-frame reply ends about 3 ms after its beacon, a
 * 3-packet burst about 9 ms (2190 us, then 3100 us a packet). A controller at
 * 8190 counts hears the component again whole steps after that beacon. */
#define REPLY_FRAME_MS 3
#define REPLY_BURST_MS 9

static struct radiant_act_result_ref *result_ref(struct radiant_act_slot *s,
						 uint32_t key)
{
	for (uint8_t i = 0; i < s->nresults; i++) {
		if (s->results[i].key == key) {
			return &s->results[i];
		}
	}
	return NULL;
}

/* The terminal answer to the slot's last command goes in the slot the
 * controller listens to, within the next RADIANT_ACT_LATE_MS. */
static void answer_late(struct radiant_act_core *c, struct radiant_act_slot *s)
{
	s->late = true;
	s->late_until = c->now + RADIANT_ACT_LATE_MS;
}

/* A repeat: answered with its result (14.1 check 6). When its answer has had
 * to go again before, the controller listens one slot in a step, and the
 * answer goes straight to that slot. */
static void answer_repeat(struct radiant_act_core *c, struct radiant_act_slot *s,
			  uint32_t counter, struct radiant_act_proc *p)
{
	struct radiant_act_result_ref *r = result_ref(s, counter);
	uint8_t page[8];

	if (c->slot_index != 0u && r != NULL && r->resent &&
	    counter == s->last_counter && radiant_act_proc_terminal(p)) {
		answer_late(c, s);
		return;
	}
	page33(c, p, page);
	tag_push(c, s->index, counter, page);
}

/* The key of the slot that has just removed itself still answers for it, and for
 * nothing else: `p` is that removal, done. */
static void removed_answer(struct radiant_act_core *c, const struct radiant_act_slot *s,
			   uint32_t counter, const struct radiant_act_proc *p)
{
	page33(c, p, c->removed_answer);
	c->removed_counter = counter;
	c->removed_heard_ms = s->heard_ms;
	c->removed_answered = true;
	c->removed_resent = false;
	c->removed_late = false;
}

/* The same answer once more, byte for byte: now, or on the grid (as
 * answer_repeat()) in the slot the controller listens to. */
static void removed_again(struct radiant_act_core *c, bool late)
{
	if (late && c->slot_index != 0u) {
		c->removed_late = true;
		c->removed_late_until = c->now + RADIANT_ACT_LATE_MS;
	} else if (c->tagged_q.n < RADIANT_ACT_TAGGED_Q) {
		tag_push(c, c->removed_slot, c->removed_counter, c->removed_answer);
	}
}

/* A command on a slot that is not there: answered when it is the removal of
 * itself again, whose answer went lost. Any other one says nothing. */
static bool removed_repeat(struct radiant_act_core *c, uint8_t index, uint32_t counter,
			   const uint8_t data[24])
{
	struct radiant_act_peer peer;

	if (!c->removed_key_valid || !c->removed_answered || index != c->removed_slot ||
	    counter != c->removed_counter || data[2] != (uint8_t)(c->session_id & 0xFFu) ||
	    !radiant_act_rate_ok(&c->rate, (uint32_t)c->now)) {
		return false;
	}
	peer = peer_of(c, index);
	if (!radiant_act_burst_verify(&c->removed_k_sess, &peer, data)) {
		return false;
	}
	c->removed_heard_ms = c->now - REPLY_BURST_MS;
	removed_again(c, c->removed_resent);
	return true;
}

static struct radiant_act_proc *rx_command(struct radiant_act_core *c,
					   const uint8_t data[24])
{
	uint8_t index = data[1] & 0x0Fu;
	struct radiant_act_slot *s = radiant_act_slot_of(c, index);
	uint32_t counter = (uint32_t)radiant_act_get_le(&data[3], 4);
	struct radiant_act_peer peer;
	struct radiant_act_proc *p;
	struct radiant_act_fields f;
	int64_t age0;

	if (s == NULL && removed_repeat(c, index, counter, data)) {
		return NULL;
	}
	if (s == NULL || s->transport != RADIANT_ACT_TRANSPORT_RADIANT) {
		c->failed_total = sat24(c->failed_total);
		return NULL;
	}
	if (data[2] != (uint8_t)(c->session_id & 0xFFu)) {
		struct radiant_act_p33 st = {
			.state = ST(REJECTED), .slot = index,
			.procedure = (uint16_t)(counter & 0xFFFFu),
			.reason = R(STALE_SESSION), .progress = 0xFF,
			.remaining = 0xFF, .seq = c->seq,
			.reason_class = ST(CR_NONE),
		};

		if (!s28_stale_answer_allowed(c)) {
			return NULL; /* 28.2.6: one window in 4W */
		}
		/* one whole clear window of page 48 and this answer (14.1
		 * check 3, 28.2.6): stale_pick() */
		radiant_act_p33_encode(&st, c->stale_page);
		c->stale = true;
		c->stale_on = false;
		c->stale_left = RADIANT_ACT_STALE_MESSAGES;
		c->stale_end = 0;
		c->stale_i = 0;
		return NULL;
	}
	if (!radiant_act_rate_ok(&c->rate, (uint32_t)c->now)) {
		return NULL;
	}
	peer = peer_of(c, index);
	if (!s->has_key || !radiant_act_burst_verify(&s->k_sess, &peer, data)) {
		s->failed_tags = sat24(s->failed_tags);
		c->failed_total = sat24(c->failed_total);
		return NULL;
	}
	s->heard_ms = c->now - REPLY_BURST_MS;
	p = slot_result(c, s, counter);
	if (p != NULL) {
		answer_repeat(c, s, counter, p);
		return p;
	}
	if (s->has_last_counter && counter <= s->last_counter) {
		return NULL;
	}
	s->has_last_counter = true;
	s->last_counter = counter;
	s->late = false; /* a newer command: its answer supersedes */
	age0 = data[7] >= RADIANT_ACT_MAX_AGE_SO_FAR ? 2520 : 10 * (int64_t)data[7];
	(void)radiant_act_body_decode(&data[8], 8, true,
				      c->kind != NULL && data[8] >= 0x10u &&
						      data[8] <= 0x1Fu
					      ? c->kind->kind_layouts[data[8] - 0x10u]
					      : NULL,
				      param_lookup, c, &f);
	p = command(c, index, RADIANT_ACT_TRANSPORT_RADIANT, &f, true, counter, age0,
		    radiant_act_max_age_ms(data[1] >> 4,
					   (uint32_t)default_max_age(c)),
		    (uint16_t)(counter & 0xFFFFu));
	slot_remember(c, s, counter, radiant_act_proc_index(c, p));
	if (!s->used && c->removed_key_valid && c->removed_slot == index) {
		removed_answer(c, s, counter, p);
	}
	return p;
}

static int64_t standby_interval_ms(const struct radiant_act_core *c)
{
	return c->kind != NULL && c->kind->standby_interval_ms != 0u
		       ? c->kind->standby_interval_ms
		       : 250;
}

static struct radiant_act_proc *ri_accepted(struct radiant_act_core *c,
					    struct radiant_act_slot *s,
					    const struct radiant_act_p35 *h,
					    uint32_t counter)
{
	struct radiant_act_fields f;
	struct radiant_act_gesture *g = gesture_find(c, s->index, h->control);
	uint8_t newest = 0;
	bool have = newest_get(s, h->control, &newest);
	int64_t age = 100 * (int64_t)h->age_code;
	int64_t ri_max = 4 * standby_interval_ms(c);
	struct radiant_act_proc *p;

	s->has_last_counter = true;
	s->last_counter = counter;
	s->heard_ms = c->now - REPLY_FRAME_MS;
	s->late = false; /* a newer command: its answer supersedes */
	memset(&f, 0, sizeof(f));
	f.opcode = OP(INPUT);
	f.reason = 0xFF;
	f.count = 6;
	f.present = 0x3F;
	f.p[0] = (int32_t)(counter & 0xFFu);
	f.p[1] = h->control;
	f.p[2] = control_function(s, h->control);
	f.p[3] = h->action;
	f.p[4] = radiant_act_ri_press_id(h->press_lo, h->action, have, newest,
					 g != NULL, g != NULL ? g->press_id : 0);
	f.p[5] = h->action == RADIANT_ACT_ACTION_RELEASED
			 ? (int32_t)(age / 10 > 0xFC ? 0xFC : age / 10)
			 : 0;
	p = command(c, s->index, RADIANT_ACT_TRANSPORT_RADIANT, &f, true, counter,
		    h->action == RADIANT_ACT_ACTION_RELEASED ? 0 : age,
		    ri_max > 1000 ? ri_max : 1000, (uint16_t)(counter & 0xFFFFu));
	slot_remember(c, s, counter, radiant_act_proc_index(c, p));
	return p;
}

static struct radiant_act_proc *rx_ri(struct radiant_act_core *c,
				      const uint8_t data[8])
{
	struct radiant_act_p35 h;

	if (!radiant_act_rate_ok(&c->rate, (uint32_t)c->now)) {
		return NULL;
	}
	(void)radiant_act_p35_decode(data, &h);
	for (uint8_t i = 0; i < c->cfg.table_size; i++) {
		struct radiant_act_slot *s = &c->slots[i];
		struct radiant_act_peer peer;
		uint32_t counter;

		if (!s->used || s->transport != RADIANT_ACT_TRANSPORT_RADIANT ||
		    !s->has_key || permission(s->role, CLS(INPUT)) == V_NO) {
			continue;
		}
		peer = peer_of(c, s->index);
		for (uint8_t r = 0; r < s->nresults; r++) {
			uint32_t k = s->results[r].key;

			if ((k & 0xFFFu) == h.counter_lo &&
			    radiant_act_ri_verify(&s->k_sess, &peer, k, data)) {
				struct radiant_act_proc *p =
					result_proc(c, &s->results[r]);

				if (p == NULL) {
					continue;
				}
				s->heard_ms = c->now - REPLY_FRAME_MS;
				answer_repeat(c, s, k, p);
				return p;
			}
		}
		counter = radiant_act_ri_full_counter(h.counter_lo, s->has_last_counter,
						      s->last_counter);
		if (counter == 0u ||
		    !radiant_act_ri_verify(&s->k_sess, &peer, counter, data)) {
			continue;
		}
		return ri_accepted(c, s, &h, counter);
	}
	c->failed_total = sat24(c->failed_total);
	return NULL;
}

struct public_ctx {
	struct radiant_act_core *c;
};

static void public_one(void *ctx, const uint8_t page[8])
{
	struct radiant_act_core *c = ((struct public_ctx *)ctx)->c;
	struct radiant_act_queued *q = PUBLIC_PUSH(c);

	memcpy(q->page, page, 8);
}

struct radiant_act_proc *radiant_act_radiant_receive(struct radiant_act_core *c,
						     radiant_act_ms_t now,
						     const uint8_t *data,
						     size_t len)
{
	c->now = now;
	if (!c->cfg.has_radiant || data == NULL || len == 0u) {
		return NULL;
	}
	if (len == 24u && data[0] == RADIANT_ACT_PAGE_COMMAND) {
		return rx_command(c, data);
	}
	if (len == 8u && data[0] == RADIANT_ACT_PAGE_INPUT) {
		return rx_ri(c, data);
	}
	if (len == 8u && data[0] == RADIANT_ACT_PAGE_PAIRING_REPLY) {
		s28_receive(c, data);
		return NULL;
	}
	if (len == 8u && data[0] == RADIANT_ACT_PAGE_REQUEST) {
		struct radiant_act_p70 req;
		/* validity only: one page is enough to know */
		struct emitter dry = { NULL, NULL, 0, 1, false };
		struct public_ctx pc = { c };
		unsigned times;

		memset(&req, 0, sizeof(req));
		(void)radiant_act_p70_decode(data, &req);
		if (req.command_type != RADIANT_ACT_REQ_DATA_PAGE) {
			return NULL; /* a bare record request is ignored */
		}
		if (requested_pages(c, &req, false, &dry) < 0) {
			return NULL;
		}
		/* Anyone may send this frame, unauthenticated and uncapped: the
		 * work it buys is bounded by the room in the public queue. A
		 * request that does not fit is cut where the queue fills (and
		 * counted once), and its remaining repeats are never built:
		 * `times` x a 240-entry list is at most the queue's length in
		 * pages, not 30 000 resolutions per frame. */
		times = req.times > 1u ? req.times : 1u;
		for (unsigned t = 0; t < times; t++) {
			int room = (int)RADIANT_ACT_PUBLIC_Q - (int)c->public_q.n;
			struct emitter out = { public_one, &pc, 0, room, false };

			if (room <= 0) {
				c->dropped++;
				break;
			}
			(void)requested_pages(c, &req, false, &out);
			if (out.full) {
				c->dropped++;
				break;
			}
		}
	}
	return NULL;
}

/* ── RadiANT transmit (13.3) ────────────────────────────────────────────── */

void radiant_act_page1(struct radiant_act_core *c, uint8_t out[8])
{
	raw_page1(c, out);
	radiant_act_page1_xauth_set(out, s28_page1_byte7(c));
	s28_frozen_page1(c, out);
}

static void discovery_page(struct radiant_act_core *c, uint8_t out[8])
{
	uint32_t k = c->discovery_count++;
	struct radiant_act_p49 sub;
	uint8_t ndecl = 0;
	uint8_t tmp[8];
	uint32_t i;

	if (k % 2u == 0u) {
		radiant_act_page48(c, out);
		return;
	}
	if (k % 4u == 3u && s28_subpage3(c, &sub)) {
		radiant_act_page49(c, 3, out); /* one message in 256 (28.2.3) */
		return;
	}
	while (radiant_act_declaration(c, ndecl, tmp)) {
		ndecl++;
	}
	i = c->discovery_cycle % (3u + ndecl);
	c->discovery_cycle++;
	if (i < 3u) {
		radiant_act_page49(c, (uint8_t)i, out);
	} else {
		(void)radiant_act_declaration(c, (uint8_t)(i - 3u), out);
	}
}

static uint8_t cadence_page(uint32_t n)
{
	switch (n % 121u) {
	case 20:
	case 80:
		return RADIANT_ACT_PAGE_MANUFACTURER;
	case 40:
	case 100:
		return RADIANT_ACT_PAGE_PRODUCT;
	case 60:
	case 110:
		return RADIANT_ACT_PAGE_BATTERY;
	default:
		return 0;
	}
}

void radiant_act_pick_due(struct radiant_act_core *c, uint32_t n)
{
	uint8_t cad;

	if (n % 64u == 63u) {
		c->discovery_due++;
	}
	cad = cadence_page(n);
	if (cad != 0u) {
		uint8_t owed = 0;

		/* two of each a cycle (13.3): behind a long run of queued pages
		 * no more than one cycle's worth is owed. Three pages, so the
		 * queue holds at most six. */
		for (uint16_t i = 0; i < c->cadence_q.n; i++) {
			owed += c->cadence[(c->cadence_q.head + i) %
					   RADIANT_ACT_CADENCE_Q] == cad;
		}
		if (owed >= 2u) {
			return;
		}
		c->cadence[(c->cadence_q.head + c->cadence_q.n) % RADIANT_ACT_CADENCE_Q] = cad;
		c->cadence_q.n++;
	}
}

void radiant_act_pick_default(struct radiant_act_core *c, uint32_t n,
			      struct radiant_act_pick *out)
{
	struct radiant_act_p49 sub;

	out->slot = 0xFF;
	out->counter = 0;
	if (c->wake48) {
		c->wake48 = false;
		radiant_act_page48(c, out->page);
		return;
	}
	if (c->wake493) {
		c->wake493 = false;
		if (s28_subpage3(c, &sub)) {
			radiant_act_page49(c, 3, out->page);
			return;
		}
	}
	if (s28_pick(c, out->page)) {
		return;
	}
	/* Before the queues: a discovery or cadence page that this message makes
	 * due goes later when a queued page takes the message, and is not lost
	 * (13.3). */
	radiant_act_pick_due(c, n);
	if (c->tagged_q.n != 0u) {
		const struct radiant_act_queued *q =
			q_at(c->tagged, &c->tagged_q, RADIANT_ACT_TAGGED_Q, 0);

		memcpy(out->page, q->page, 8);
		out->slot = q->slot;
		out->counter = q->counter;
		q_pop(&c->tagged_q, RADIANT_ACT_TAGGED_Q);
		return;
	}
	if (c->public_q.n != 0u) {
		memcpy(out->page,
		       q_at(c->public_, &c->public_q, RADIANT_ACT_PUBLIC_Q, 0)->page, 8);
		q_pop(&c->public_q, RADIANT_ACT_PUBLIC_Q);
		return;
	}
	if (c->status_q.n != 0u || c->event_q.n != 0u) {
		struct radiant_act_queued *arr = c->status_q.n != 0u ? c->status : c->events;
		struct radiant_act_queue *q = c->status_q.n != 0u ? &c->status_q
								  : &c->event_q;
		struct radiant_act_queued *item = q_at(arr, q, RADIANT_ACT_REPEAT_Q, 0);

		memcpy(out->page, item->page, 8);
		item->count--;
		if (item->count == 0u) {
			q_pop(q, RADIANT_ACT_REPEAT_Q);
		}
		return;
	}
	if (!s28_routine_allowed(c)) {
		radiant_act_page1(c, out->page); /* due pages wait (28.2.6) */
		return;
	}
	if (c->discovery_due != 0u) {
		c->discovery_due--;
		discovery_page(c, out->page);
		return;
	}
	if (c->cadence_q.n != 0u) {
		uint8_t page = c->cadence[c->cadence_q.head];

		c->cadence_q.head = (uint16_t)((c->cadence_q.head + 1u) %
					       RADIANT_ACT_CADENCE_Q);
		c->cadence_q.n--;
		if (page != RADIANT_ACT_PAGE_BATTERY || c->has_battery) {
			common_page(c, page, out->page);
			return;
		}
	}
	if (c->nfaults != 0u && n % 32u == 15u) {
		uint8_t i = (uint8_t)((n / 32u) % c->nfaults);

		radiant_act_p53_fault_encode(i, c->nfaults, &c->faults[i], out->page);
		return;
	}
	{
		uint8_t page = c->kind != NULL && c->kind->rotation != NULL
				       ? c->kind->rotation(c, n)
				       : 1u;

		if (page == RADIANT_ACT_PAGE_STATE || !kind_page(c, page, out->page)) {
			radiant_act_page1(c, out->page);
		}
	}
}

/* A stale-session answer's whole clear window (14.1 check 3, 28.2.6): page
 * 48 and the answer alternate, nothing else, for W message periods from a
 * window boundary when page 1 carries X_AUTH, else for 4 consecutive
 * messages. Ahead of every kind's own schedule. As the model's _stale_pick. */
static bool stale_pick(struct radiant_act_core *c, uint8_t out[8])
{
	if (!c->stale) {
		return false;
	}
	if (s28_keyed(c)) {
		uint32_t m = s28_message_index(c);
		uint32_t w = c->s28.w;

		if (!c->stale_on) {
			if (m % w != 0u) {
				return false;
			}
			c->stale_on = true;
			c->stale_end = m + w;
		} else if (m >= c->stale_end || m + w < c->stale_end) {
			c->stale = false;
			return false;
		}
	} else {
		if (c->stale_left == 0u) {
			c->stale = false;
			return false;
		}
		c->stale_on = true;
		c->stale_left--;
	}
	if (c->stale_i % 2u == 0u) {
		radiant_act_page48(c, out);
	} else {
		memcpy(out, c->stale_page, 8);
	}
	c->stale_i++;
	return true;
}

/* `page` and its tag to `slot` under `counter`, as one 2-packet burst. False:
 * no key left to tag it with. */
static bool tagged_tx(struct radiant_act_core *c, uint8_t slot,
		      uint32_t counter, const uint8_t page[8],
		      struct radiant_act_tx *tx)
{
	const struct radiant_act_slot *s = radiant_act_slot_of(c, slot);
	const struct radiant_sec_key *k = NULL;
	struct radiant_act_peer peer;
	uint8_t both[16];

	if (s != NULL) {
		k = s->has_key ? &s->k_sess : NULL;
	} else if (c->removed_key_valid && c->removed_slot == slot) {
		k = &c->removed_k_sess; /* its own removal's answer */
	}
	if (k == NULL) {
		return false;
	}
	peer = peer_of(c, slot);
	(void)radiant_act_tagged_page(k, &peer, counter, page, both);
	memcpy(tx->packets[0], both, 8);
	memcpy(tx->packets[1], both + 8, 8);
	tx->npackets = 2;
	tx->page = page[0];
	tx->tagged_to = slot;
	tx->counter = counter;
	s28_note_sent(c, page);
	return true;
}

void radiant_act_radiant_message(struct radiant_act_core *c,
				 radiant_act_ms_t now,
				 struct radiant_act_tx *tx)
{
	struct radiant_act_pick pk;

	c->now = now;
	for (;;) {
		uint32_t n;

		tick(c);
		n = c->msg_index++;
		if (stale_pick(c, pk.page)) {
			pk.slot = 0xFF;
			pk.counter = 0;
		} else if (!(c->kind != NULL && c->kind->pick != NULL &&
			     c->kind->pick(c, n, &pk))) {
			radiant_act_pick_default(c, n, &pk);
		}
		if (pk.slot != 0xFFu) {
			if (!tagged_tx(c, pk.slot, pk.counter, pk.page, tx)) {
				continue;
			}
			return;
		}
		memcpy(tx->packets[0], pk.page, 8);
		tx->npackets = 1;
		tx->page = pk.page[0];
		tx->tagged_to = 0xFF;
		tx->counter = 0;
		s28_note_sent(c, pk.page);
		return;
	}
}

/* A failed tagged burst (section 14.3, owner ruling 66, 2026-12-21): a
 * terminal page 33 goes again once. See radiant_act_core.h. */
bool radiant_act_tagged_failed(struct radiant_act_core *c,
			       const struct radiant_act_tx *tx)
{
	struct radiant_act_slot *s;
	struct radiant_act_result_ref *r = NULL;
	struct radiant_act_proc *p;
	uint8_t page[8];

	if (c == NULL || tx == NULL || tx->npackets != 2u || tx->tagged_to == 0xFFu ||
	    tx->page != RADIANT_ACT_PAGE_STATUS ||
	    !radiant_act_state_terminal(tx->packets[0][1] & 0x0Fu)) {
		return false;   /* only a terminal answer: a later one follows */
	}
	s = radiant_act_slot_of(c, tx->tagged_to);
	if (s == NULL && c->removed_key_valid && c->removed_answered &&
	    c->removed_slot == tx->tagged_to && c->removed_counter == tx->counter) {
		if (c->removed_resent) {
			return false;
		}
		c->removed_resent = true;
		c->tagged_resent++;
		removed_again(c, true);
		return true;
	}
	if (s == NULL || s->transport != RADIANT_ACT_TRANSPORT_RADIANT || !s->has_key ||
	    !s->has_last_counter || s->last_counter != tx->counter) {
		return false;   /* gone, or a newer command from the slot */
	}
	for (uint8_t i = 0; i < s->nresults; i++) {
		if (s->results[i].key == tx->counter) {
			r = &s->results[i];
		}
	}
	p = r != NULL ? result_proc(c, r) : NULL;
	if (p == NULL || r->resent || !radiant_act_proc_terminal(p)) {
		return false;   /* no longer kept, or sent again once already */
	}
	if (c->slot_index != 0u) {
		/* the standby grid: nobody heard the slot after the change, so
		 * the controller listens at 8190 counts, one slot in 30. The
		 * answer goes again in that slot (late_answer()), whatever else is
		 * queued for it: those bursts go at once and are over. */
		r->resent = true;
		c->tagged_resent++;
		answer_late(c, s);
		return true;
	}
	for (uint16_t i = 0; i < c->tagged_q.n; i++) {
		if (q_at(c->tagged, &c->tagged_q, RADIANT_ACT_TAGGED_Q, i)->slot ==
		    tx->tagged_to) {
			return false; /* an answer to the slot is queued already */
		}
	}
	if (c->tagged_q.n == RADIANT_ACT_TAGGED_Q) {
		return false;   /* full: the queue's cap stands */
	}
	/* from the result, as a repeat is answered (14.1 check 6): the SEQ
	 * current when it goes */
	r->resent = true;
	c->tagged_resent++;
	page33(c, p, page);
	tag_push(c, tx->tagged_to, tx->counter, page);
	return true;
}

/* A tagged message taken and not given to the radio. See radiant_act_core.h. */
bool radiant_act_tagged_back(struct radiant_act_core *c, const struct radiant_act_tx *tx)
{
	struct radiant_act_queued *e;
	struct radiant_act_slot *s;

	if (c == NULL || tx == NULL || tx->npackets != 2u || tx->tagged_to == 0xFFu) {
		return false;
	}
	s = radiant_act_slot_of(c, tx->tagged_to);
	if (c->slot_index != 0u && s != NULL) {
		const struct radiant_act_result_ref *r = result_ref(s, tx->counter);

		if (r != NULL && r->resent && s->last_counter == tx->counter &&
		    tx->page == RADIANT_ACT_PAGE_STATUS) {
			s->late = true; /* until late_until, as before */
			return true;
		}
	} else if (c->slot_index != 0u && c->removed_resent &&
		   c->removed_counter == tx->counter) {
		c->removed_late = true;
		return true;
	}
	if (c->tagged_q.n == RADIANT_ACT_TAGGED_Q) {
		c->dropped++;
		return false;   /* full: the queue's cap stands */
	}
	c->tagged_q.head = (uint16_t)((c->tagged_q.head + RADIANT_ACT_TAGGED_Q - 1u) %
				      RADIANT_ACT_TAGGED_Q);
	c->tagged_q.n++;
	e = q_at(c->tagged, &c->tagged_q, RADIANT_ACT_TAGGED_Q, 0);
	memset(e, 0, sizeof(*e));
	memcpy(e->page, tx->packets[0], 8);
	e->slot = tx->tagged_to;
	e->counter = tx->counter;
	return true;
}

/* A tagged message that never went on the air. See radiant_act_core.h. */
bool radiant_act_tagged_unsent(struct radiant_act_core *c,
			       const struct radiant_act_tx *tx)
{
	const struct radiant_act_slot *s;

	if (c == NULL || tx == NULL) {
		return false;
	}
	s = radiant_act_slot_of(c, tx->tagged_to);
	if (s != NULL ? !s->has_last_counter || s->last_counter != tx->counter
		      : !c->removed_key_valid || c->removed_slot != tx->tagged_to ||
				c->removed_counter != tx->counter) {
		return false;   /* another holder, or a newer command */
	}
	return radiant_act_tagged_back(c, tx);
}

bool radiant_act_pairing_busy(const struct radiant_act_core *c)
{
	return s28_keeps_awake(c);
}

bool radiant_act_standby(struct radiant_act_core *c)
{
	if (s28_keeps_awake(c)) {
		return false;
	}
	if (c->quiet && c->now >= c->quiet_from && c->motion == NO_PROC) {
		return true;
	}
	return c->now >= c->awake_until;
}

/* What ends the step of the page held before its 30 slots are over. */
static bool step_over(struct radiant_act_core *c)
{
	uint8_t page1[8];

	if (c->wake48) {
		return true;
	}
	if (c->held_page == RADIANT_ACT_PAGE_PAIRING) {
		return false;   /* a key set needs each of its frames whole */
	}
	if (c->held_page < 32u) {
		/* a page of the state gives way to anything queued */
		return c->public_q.n != 0u || c->status_q.n != 0u ||
		       c->event_q.n != 0u || (c->stale && c->stale_on);
	}
	if (s28_keyed(c)) {
		uint32_t m = s28_message_index(c);

		/* 28.2.2: a message is one period of the index. A page that
		 * ran on into the next one would spoil a second window (and
		 * subpage 3 names its index). New state waits for the period
		 * when this one has its page 1 (frozen_page1). */
		if (m != c->held_m) {
			return true;
		}
		if (s28_page_find(&c->s28, m) >= 0) {
			return false;
		}
	}
	if (c->stale && c->stale_on) {
		return false;   /* a clear window: nothing else goes in it */
	}
	/* new state goes out in the next slot (radiant-shifting.md 5.1) */
	raw_page1(c, page1);
	return memcmp(page1, c->sent_page1, sizeof(page1)) != 0;
}

/* The step of `page` begins, or goes on with the frame in tx. */
static void hold(struct radiant_act_core *c, const struct radiant_act_tx *tx)
{
	c->held_page = tx->page;
	c->held_left = RADIANT_ACT_STANDBY_EVERY - 1u;
	c->held_m = s28_keyed(c) ? s28_message_index(c) : 0u;
	memcpy(c->held_frame, tx->packets[0], 8);
}

static void one_page(struct radiant_act_tx *tx, const uint8_t page[8])
{
	memcpy(tx->packets[0], page, 8);
	tx->npackets = 1;
	tx->page = page[0];
}

/* True when the slot being filled now, the next on the air, is one that a
 * controller at 8190 counts hears: whole steps after the beacon its command
 * answered. By the clock and not by counting slots: a burst covers slots that
 * are never asked for here. */
#define STEP_US     249939   /* 8190 counts */
#define SLOT_US     8331     /* 273 counts */

static bool in_step_with(const struct radiant_act_core *c, radiant_act_ms_t heard_ms)
{
	int64_t d = (c->now - heard_ms) * 1000 + SLOT_US;
	int64_t off;

	if (d < STEP_US / 2) {
		return false;   /* not the slot it has just used */
	}
	off = d % STEP_US;
	return off <= SLOT_US / 2 || off >= STEP_US - SLOT_US / 2;
}

/* A terminal answer whose burst nobody took, in the slot its controller
 * listens to (14.3). True: tx is that burst; the step held goes on after it. */
static bool late_answer(struct radiant_act_core *c, struct radiant_act_tx *tx)
{
	for (uint8_t i = 0; i < c->cfg.table_size; i++) {
		struct radiant_act_slot *s = &c->slots[i];
		struct radiant_act_result_ref *r;
		struct radiant_act_proc *p;
		uint8_t page[8];

		if (!s->late) {
			continue;
		}
		r = s->used && s->has_key ? result_ref(s, s->last_counter) : NULL;
		p = r != NULL ? result_proc(c, r) : NULL;
		if (p == NULL || !radiant_act_proc_terminal(p) ||
		    c->now >= s->late_until) {
			s->late = false;
			continue;
		}
		/* in standby every slot sent is a step's own */
		if (!radiant_act_standby(c) && !in_step_with(c, s->heard_ms)) {
			continue;
		}
		s->late = false;
		page33(c, p, page);
		if (tagged_tx(c, s->index, r->key, page, tx)) {
			return true;
		}
	}
	if (c->removed_late) {
		if (!c->removed_key_valid || radiant_act_slot_of(c, c->removed_slot) != NULL ||
		    c->now >= c->removed_late_until) {
			c->removed_late = false;
		} else if (radiant_act_standby(c) || in_step_with(c, c->removed_heard_ms)) {
			c->removed_late = false;
			return tagged_tx(c, c->removed_slot, c->removed_counter,
					 c->removed_answer, tx);
		}
	}
	return false;
}

/*
 * One slot of the standby grid (13.3, radiant-shifting.md 5.1). A message is
 * a step of 30 slots: its page goes out in every one of them, so a receiver
 * at 8190 counts, which hears one slot in 30, meets it whichever slot it
 * listens to. That holds for every single-frame page. A tagged answer is a
 * burst to one controller and takes one slot out of the step; the page goes
 * on after it. New state never waits for a step to end (step_over()).
 */
void radiant_act_radiant_slot(struct radiant_act_core *c, radiant_act_ms_t now,
			      struct radiant_act_tx *tx)
{
	bool over;
	uint32_t i;

	c->now = now;
	tick(c);
	i = c->slot_index++;
	tx->npackets = 0;
	tx->tagged_to = 0xFF;
	tx->page = 0;
	tx->counter = 0;
	if (radiant_act_standby(c) && (i % RADIANT_ACT_STANDBY_EVERY) != 0u) {
		if (c->held_left > 0u) {
			c->held_left--; /* one message per 30-slot step */
		}
		return;
	}
	if (late_answer(c, tx)) {
		return;
	}
	while (c->tagged_q.n != 0u) {
		struct radiant_act_queued q =
			*q_at(c->tagged, &c->tagged_q, RADIANT_ACT_TAGGED_Q, 0);

		/* one slot out of the step under way, which goes on after it */
		q_pop(&c->tagged_q, RADIANT_ACT_TAGGED_Q);
		if (tagged_tx(c, q.slot, q.counter, q.page, tx)) {
			return;
		}
	}
	over = c->held_page == 0u || c->held_left == 0u || step_over(c);
	if (over && c->held_page >= 32u && c->held_left != 0u && !c->wake48 &&
	    !(c->stale && c->stale_on)) {
		uint8_t page1[8];

		raw_page1(c, page1);
		if (memcmp(page1, c->sent_page1, sizeof(page1)) != 0) {
			/* cut short by new state: that goes now, for a step */
			memcpy(c->sent_page1, page1, sizeof(page1));
			radiant_act_page1(c, page1);
			one_page(tx, page1);
			hold(c, tx);
			return;
		}
	}
	if (!over) {
		uint8_t page[8];

		c->held_left--;
		if (c->held_page >= 32u) {
			memcpy(page, c->held_frame, 8); /* the same frame */
			s28_note_sent(c, page);
		} else if (c->held_page == RADIANT_ACT_PAGE_STATE ||
			   !kind_page(c, c->held_page, page)) {
			raw_page1(c, c->sent_page1);
			radiant_act_page1(c, page);
		}
		one_page(tx, page);
		return;
	}
	radiant_act_radiant_message(c, now, tx);
	if (tx->tagged_to != 0xFFu) {
		return;         /* a kind's own tagged page */
	}
	if (tx->page == RADIANT_ACT_PAGE_STATE) {
		raw_page1(c, c->sent_page1);
	}
	hold(c, tx);
}

/* ── BLE (10.2, 23) ─────────────────────────────────────────────────────── */

static bool relative_op(const struct radiant_act_core *c, uint8_t op)
{
	if (op == OP(STEP) || op == OP(TOGGLE) || op == OP(INPUT)) {
		return true;
	}
	return op >= 0x10u && op <= 0x1Fu &&
	       ((c->cfg.relative_kind_ops >> (op - 0x10u)) & 1u);
}

struct radiant_act_proc *radiant_act_ble_command(struct radiant_act_core *c,
						 radiant_act_ms_t now,
						 uint8_t slot,
						 const uint8_t *body,
						 size_t len,
						 uint8_t *cp_result)
{
	struct radiant_act_fields f;
	struct radiant_act_slot *s;
	struct radiant_act_proc *p;
	bool has_seq;
	uint32_t key = 0;

	c->now = now;
	if (cp_result != NULL) {
		*cp_result = 0;
	}
	if (body == NULL || len == 0u || !c->cfg.has_ble) {
		return NULL;
	}
	(void)radiant_act_body_decode(body, len, false,
				      c->kind != NULL && body[0] >= 0x10u &&
						      body[0] <= 0x1Fu
					      ? c->kind->kind_layouts[body[0] - 0x10u]
					      : NULL,
				      param_lookup, c, &f);
	s = slot == 0xFFu ? NULL : radiant_act_slot_of(c, slot);
	if (s == NULL || s->transport != RADIANT_ACT_TRANSPORT_BLE) {
		if (cp_result != NULL) {
			*cp_result = RADIANT_ACT_CP_NOT_PERMITTED;
		}
		return NULL;
	}
	if (f.incomplete) {
		if (cp_result != NULL) {
			*cp_result = RADIANT_ACT_CP_INVALID_PARAMETER;
		}
		return NULL;
	}
	has_seq = relative_op(c, f.opcode) && PRESENT(&f, 0);
	if (has_seq) {
		key = ((uint32_t)f.opcode << 8) | (uint8_t)f.p[0];
		p = slot_result(c, s, key);
		if (p != NULL) {
			p->reported = false;
			report(c, p); /* a repeat is answered */
			return p;
		}
	}
	c->ble_proc_id = (uint16_t)(c->ble_proc_id + 1u);
	p = command(c, slot, RADIANT_ACT_TRANSPORT_BLE, &f, false, 0, 0,
		    default_max_age(c), c->ble_proc_id);
	if (has_seq) {
		slot_remember(c, s, key, radiant_act_proc_index(c, p));
	}
	return p;
}

int radiant_act_ble_slot(const struct radiant_act_core *c,
			 const uint8_t address[6])
{
	for (uint8_t i = 0; i < c->cfg.table_size; i++) {
		const struct radiant_act_slot *s = &c->slots[i];

		if (s->used && s->transport == RADIANT_ACT_TRANSPORT_BLE &&
		    memcmp(s->address, address, 6) == 0) {
			return i;
		}
	}
	return -1;
}

int radiant_act_ble_pair(struct radiant_act_core *c, radiant_act_ms_t now,
			 const uint8_t address[6])
{
	uint8_t route = c->window != RADIANT_ACT_WINDOW_CLOSED ? RADIANT_ACT_ROUTE_WINDOW
							       : RADIANT_ACT_ROUTE_OPEN;
	uint8_t role;
	int got;

	c->now = now;
	role = pairing_role(c, route, 0xFF);
	if (role == 0xFFu) {
		log4(c, EV(PAIRING_REFUSED), 0xFF, R(NOT_PERMITTED),
		     RADIANT_ACT_TRANSPORT_BLE, 0, 3);
		return -(int)R(NOT_PERMITTED);
	}
	got = add_slot(c, role, RADIANT_ACT_TRANSPORT_BLE, route, NULL, address,
		       RADIANT_ACT_ID_ADDRESS, address);
	if (got < 0) {
		return got;
	}
	if (route == RADIANT_ACT_ROUTE_WINDOW) {
		close_window(c);
	}
	return got;
}

void radiant_act_ble_link_lost(struct radiant_act_core *c,
			       radiant_act_ms_t now, uint8_t slot)
{
	struct radiant_act_gesture *all[RADIANT_ACT_GESTURES];
	uint8_t n;

	c->now = now;
	n = gesture_snapshot(c, all);
	for (uint8_t i = 0; i < n; i++) {
		struct radiant_act_gesture *g = all[i];

		if (g->slot == slot && g->momentary != NO_PROC) {
			uint8_t m = g->momentary;

			g->momentary = NO_PROC;
			if (c->kind != NULL && c->kind->end_momentary != NULL) {
				c->kind->end_momentary(c, &c->procs[m], 7);
			}
		}
	}
	if (c->kind != NULL && c->kind->on_link_lost != NULL) {
		c->kind->on_link_lost(c, slot);
	}
}

#if defined(CONFIG_RADIANT_BLE_ECOMP)
/* Only the BLE binding calls it: off, the core's object is unchanged. */
bool radiant_act_ble_unpaired(struct radiant_act_core *c, radiant_act_ms_t now,
			      const uint8_t address[6])
{
	int slot = radiant_act_ble_slot(c, address);

	c->now = now;
	return slot >= 0 && remove_slot(c, (uint8_t)slot, 1);
}

bool radiant_act_ble_slot_gone(struct radiant_act_core *c, radiant_act_ms_t now,
			       uint8_t slot)
{
	c->now = now;
	return remove_slot(c, slot, 1);
}
#endif

/* ── A reset at the component (guideline 5.5) ───────────────────────────── */

bool radiant_act_forget_refused(struct radiant_act_core *c, radiant_act_ms_t now)
{
	radiant_act_confirm_stationary(c, now);
	return radiant_act_activity(c) != ST(STATIONARY) || c->motion != NO_PROC;
}

int radiant_act_forget_all(struct radiant_act_core *c, radiant_act_ms_t now, bool force)
{
	int rc = 0;

	c->now = now;
	if (c->s28.x_auth) {
		/* once for all of them, and first: when it cannot be written
		 * nothing has gone yet */
		s28_rotate(c);
		if (!c->s28.flash_ok) {
			if (!force) {
				return -EIO;
			}
			rc = -EIO;
		}
	}
	c->window = RADIANT_ACT_WINDOW_CLOSED;
	c->window_until = NEVER;
	s28_power_lost(c);
	if (c->teach) {
		teach_end(c);
	}
	c->s28.freeing = true;  /* the root is a new one already */
	for (uint8_t i = 0; i < c->cfg.table_size; i++) {
		if (c->slots[i].used) {
			end_slot_activity(c, i, 1);
			(void)remove_slot(c, i, 1);
		}
	}
	c->s28.freeing = false;
	if (c->map_used != 0u) {
		/* of a slot whose removal was stored and the map's was not */
		c->map_used = 0u;
		memset(c->input_map, 0xFF, sizeof(c->input_map));
		nvm(c, RADIANT_ACT_NVM_INPUT_MAP, 0);
	}
	memset(&c->tagged_q, 0, sizeof(c->tagged_q)); /* nobody has the keys */
	if (c->removed_key_valid) {
		radiant_sec_key_destroy(&c->removed_k_sess);
		c->removed_key_valid = false;
	}
	c->has_config_holder = false;
	/* as at power-up: no controller is late that is not there */
	c->last_rider_heard = c->now;
	comm_loss_power_up(c);
	radiant_act_status_record(c, RADIANT_ACT_ST_SESSIONS);
	return rc;
}

/* ── Sessions, sleep and power (6) ──────────────────────────────────────── */

static void drop_procedures(struct radiant_act_core *c)
{
	c->motion = NO_PROC;
	c->last_proc = NO_PROC;
	if (c->kind != NULL && c->kind->on_drop_procedures != NULL) {
		c->kind->on_drop_procedures(c);
	}
}

static void new_session(struct radiant_act_core *c, uint8_t cause)
{
	c->session_id = rnd(c, 32);
	c->session_t0 = c->now;
	c->wake493 = true;
	c->event_number = 0;
	c->ring_n = 0;
	c->ring_head = 0;
	memset(&c->tagged_q, 0, sizeof(c->tagged_q));
	memset(&c->public_q, 0, sizeof(c->public_q));
	memset(&c->status_q, 0, sizeof(c->status_q));
	memset(&c->event_q, 0, sizeof(c->event_q));
	c->stale = false;
	c->wake48 = true;
	c->failed_total = 0;
	if (c->removed_key_valid) {
		/* its removal's answer went with the old session's queues */
		radiant_sec_key_destroy(&c->removed_k_sess);
		c->removed_key_valid = false;
	}
	c->rate.capped = 0;
	for (uint8_t i = 0; i < RADIANT_ACT_SLOTS; i++) {
		struct radiant_act_slot *s = &c->slots[i];

		if (!s->used) {
			continue;
		}
		slot_reset_session(s);
		if (s->has_key) {
			(void)radiant_act_k_sess(s->k_slot, c->session_id,
						 c->cfg.devnum, &s->k_sess);
		}
	}
	for (uint8_t g = 0; g < RADIANT_ACT_GESTURES; g++) {
		c->gestures[g].used = false;
	}
	if (c->teach) {
		teach_end(c);
	}
	c->has_config_holder = false;
	if (c->kind != NULL && c->kind->on_new_session != NULL) {
		c->kind->on_new_session(c);
	}
	s28_session_started(c);
	log4(c, EV(SESSION_STARTED), cause, 0, 0, 0, 1);
}

void radiant_act_sleep(struct radiant_act_core *c, radiant_act_ms_t now)
{
	c->now = now;
	c->asleep = true;
}

void radiant_act_wake(struct radiant_act_core *c, radiant_act_ms_t now,
		      bool retained)
{
	c->now = now;
	c->asleep = false;
	c->wake493 = true;
	if (!retained) {
		drop_procedures(c);
		new_session(c, 3);
	}
	c->wake48 = true;
	keep_awake(c);
}

void radiant_act_retain(const struct radiant_act_core *c,
			struct radiant_act_retained *out)
{
	memset(out, 0, sizeof(*out));
	out->session_id = c->session_id;
	for (uint8_t i = 0; i < RADIANT_ACT_SLOTS; i++) {
		const struct radiant_act_slot *s = &c->slots[i];

		if (s->used && s->has_last_counter) {
			out->have |= (uint16_t)(1u << i);
			out->last[i] = s->last_counter;
		}
		if (s->used && s->session_active) {
			out->active |= (uint16_t)(1u << i);
		}
	}
	radiant_act_retained_seal(out);
}

bool radiant_act_resume(struct radiant_act_core *c,
			const struct radiant_act_retained *block)
{
	if (block == NULL || !radiant_act_retained_ok(block)) {
		return false;
	}
	c->session_id = block->session_id;
	for (uint8_t i = 0; i < RADIANT_ACT_SLOTS; i++) {
		struct radiant_act_slot *s = &c->slots[i];

		if (!s->used) {
			continue;
		}
		s->has_last_counter = (block->have >> i) & 1u;
		s->last_counter = block->last[i];
		/* the control session resumes with the session id (6): Request
		 * Control is not asked again after a warm restart */
		s->session_active = (block->active >> i) & 1u;
		if (s->has_key) {
			(void)radiant_act_k_sess(s->k_slot, c->session_id,
						 c->cfg.devnum, &s->k_sess);
		}
	}
	c->wake48 = true;
	c->wake493 = true;
	return true;
}

void radiant_act_power_loss(struct radiant_act_core *c, radiant_act_ms_t now,
			    uint8_t cause)
{
	c->now = now;
	drop_procedures(c);
	if (c->window != RADIANT_ACT_WINDOW_CLOSED) {
		c->window = RADIANT_ACT_WINDOW_CLOSED; /* RAM: it ends unseen */
		c->window_until = NEVER;
	}
	s28_power_lost(c);
	awake_from_power_on(c);
	c->mode = ST(MODE_MANUAL);
	c->override = false;
	c->at_fallback = false;
	c->fallback_waits = 0u;
	comm_loss_power_up(c);
	c->battery_acted = 0u;  /* RAM: a low level read again acts again */
	param_defaults(c, true);
	if (c->kind != NULL && c->kind->on_power_loss != NULL) {
		c->kind->on_power_loss(c);
	}
	new_session(c, cause);
}

void radiant_act_config_defaults(struct radiant_act_config *cfg, uint8_t kind)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->kind = kind;
	cfg->devnum = 0x1234;
	cfg->table_size = RADIANT_ACT_SLOTS < 8 ? RADIANT_ACT_SLOTS : 8;
	cfg->policy = RADIANT_ACT_POLICY_WINDOWED;
	cfg->open_role = RADIANT_ACT_ROLE_NONE;
	cfg->has_ble = true;
	cfg->has_radiant = true;
	cfg->comm_loss = ST(COMM_HOLD);
	cfg->comm_loss_t_s = 30;
	cfg->features = RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY;
	cfg->activity_gated = true;
	cfg->retains_ram = true;
	cfg->has_battery = true;
	cfg->battery = 80;
	cfg->low_battery = 10;
	/* half of low, 5 % here (owner ruling 45) */
	cfg->critical_battery = RADIANT_ACT_CRITICAL_DERIVED;
	cfg->latency_radiant = ST(LATENCY_C);
	cfg->latency_ble = ST(LATENCY_C);
	cfg->modes = 1u << ST(MODE_MANUAL);
	switch (kind) {
	case RADIANT_ACT_KIND_DROPPER:
	case RADIANT_ACT_KIND_SUSPENSION:
	case RADIANT_ACT_KIND_GEAR_CHANGER:
		cfg->observer_period = RADIANT_ACT_PERIOD_STANDBY;
		break;
	case RADIANT_ACT_KIND_BRAKE:
	case RADIANT_ACT_KIND_AERO:
	case RADIANT_ACT_KIND_TIRE:
	case RADIANT_ACT_KIND_STRENGTH:
		cfg->observer_period = 4096;
		break;
	default:
		cfg->observer_period = 8192;
		break;
	}
	if (kind == RADIANT_ACT_KIND_FAN) {
		cfg->override_timeout_s = 600;
	}
	cfg->w = 4;
}

int radiant_act_core_init(struct radiant_act_core *c,
			  const struct radiant_act_config *cfg,
			  const struct radiant_act_kind_ops *kind,
			  void *kind_state, const struct radiant_act_io *io,
			  radiant_act_ms_t now)
{
	if (c == NULL || cfg == NULL || io == NULL || io->random == NULL ||
	    cfg->table_size == 0u || cfg->table_size > RADIANT_ACT_SLOTS ||
	    cfg->table_size > 15u ||
	    (cfg->x_auth && cfg->w != 2u && cfg->w != 4u && cfg->w != 8u) ||
	    (kind != NULL && kind->nparams > RADIANT_ACT_KIND_PARAMS_MAX)) {
		return -EINVAL;
	}
	memset(c, 0, sizeof(*c));
	c->cfg = *cfg;
	c->kind = kind;
	c->kind_state = kind_state;
	c->io = *io;
	c->now = now;
	c->device_type = cfg->device_type != 0u ? cfg->device_type
						: radiant_act_device_type(cfg->kind);
	for (uint8_t e = 0; e < RADIANT_ACT_MAP_ENTRIES; e++) {
		memset(c->input_map[e], 0xFF, 5);
	}
	param_defaults(c, false);
	if (cfg->override_timeout_s != 0u) {
		param_put(c, RADIANT_ACT_P_OVERRIDE_TIMEOUT, cfg->override_timeout_s);
	}
	param_put(c, RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR, cfg->comm_loss);
	param_put(c, RADIANT_ACT_P_COMM_LOSS_T, cfg->comm_loss_t_s);
	param_put(c, RADIANT_ACT_P_PAIRING_POLICY, cfg->policy);
	c->has_battery = cfg->has_battery;
	c->battery = cfg->battery;
	c->motion = NO_PROC;
	c->last_proc = NO_PROC;
	c->mode = ST(MODE_MANUAL);
	c->decision_reason = ST(DR_NONE);
	c->activity_source = -1;
	c->primary_slot = 0xFF;
	c->window = RADIANT_ACT_WINDOW_CLOSED;
	c->window_until = NEVER;
	awake_from_power_on(c);
	c->last_rider_heard = now;
	comm_loss_power_up(c);
	radiant_act_rate_reset(&c->rate);
	c->s28.x_auth = cfg->x_auth;
	c->s28.w = cfg->w != 0u ? cfg->w : 4u;
	c->s28.has_root = cfg->has_root;
	memcpy(c->s28.k_bcast, cfg->k_bcast, 16);
	c->s28.generation = cfg->generation;
	/* the restored epoch, advanced before first use by the first session
	 * (28.2.4); none without the root it belongs to */
	c->s28.epoch = cfg->has_root && cfg->has_epoch ? (int32_t)cfg->epoch : -1;
	c->s28.flash_ok = true;
	new_session(c, 0);
	return 0;
}

/* ── For the kinds: procedures of the component's own ───────────────────── */

struct radiant_act_proc *radiant_act_proc_new(struct radiant_act_core *c)
{
	return proc_new(c);
}

void radiant_act_override_note(struct radiant_act_core *c,
			       struct radiant_act_proc *p)
{
	override_note(c, p);
}

void radiant_act_stop_cmd(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	stop_motion_cmd(c, p);
}

/* ── For a kind's own schedule (strength 4.6) ───────────────────────────── */

bool radiant_act_pick_s28(struct radiant_act_core *c, uint8_t out[8])
{
	return s28_pick(c, out);
}

void radiant_act_discovery_page(struct radiant_act_core *c, uint8_t out[8])
{
	discovery_page(c, out);
}

void radiant_act_new_session(struct radiant_act_core *c, uint8_t cause)
{
	new_session(c, cause);
}
