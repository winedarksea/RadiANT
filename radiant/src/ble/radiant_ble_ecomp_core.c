/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_ecomp_core.c - the kernel-free half of the Equipment
 * Component Service on BLE: see <radiant/radiant_ble_ecomp.h>.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md
 * sections 10.2 and 23). Rule for rule it follows the reference model,
 * tools/ant_component.py: ble_write (the gate and the Control Point),
 * _racp, _report and _answer_pages (what a procedure sends on BLE),
 * _status_record, feature_value and advertising. Where the model has no
 * rule this file adds the specification's: LE Secure Connections only,
 * level 4 checked here and not by the attribute permission (10.2), and
 * the requester-only stored records of 23.6, in turns with the queue
 * (the model's queue is unbounded: it sends them all at the request).
 *
 * No kernel call, no allocation, no clock read.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_ble_ecomp.h>

#define CHR(x) RADIANT_BLE_ECOMP_CHR_##x
#define ATT(x) RADIANT_BLE_ECOMP_ATT_##x
#define DEAD   0xFEu   /* a queued message whose link went away */

static const uint8_t uuid_tail[12] = {
	/* 249D5C55801B, then 9D18, 4955, D02F, little-endian */
	0x1B, 0x80, 0x55, 0x5C, 0x9D, 0x24, 0x18, 0x9D, 0x55, 0x49, 0x2F, 0xD0,
};

void radiant_ble_ecomp_uuid128(uint16_t alias, uint8_t out[16])
{
	memcpy(out, uuid_tail, sizeof(uuid_tail));
	out[12] = (uint8_t)(alias & 0xFFu);
	out[13] = (uint8_t)(alias >> 8);
	out[14] = 0xA4;
	out[15] = 0xCC;
}

uint16_t radiant_ble_ecomp_chr_alias(uint8_t chr, uint8_t kind)
{
	switch (chr) {
	case CHR(CP):
		return RADIANT_BLE_ECOMP_ALIAS_CP;
	case CHR(STATUS):
		return RADIANT_BLE_ECOMP_ALIAS_STATUS;
	case CHR(EVENT):
		return RADIANT_BLE_ECOMP_ALIAS_EVENT;
	case CHR(RACP):
		return RADIANT_BLE_ECOMP_UUID16_RACP;
	default:
		if (chr >= CHR(DATA) && chr < CHR(COUNT)) {
			return (uint16_t)(RADIANT_BLE_ECOMP_ALIAS_DATA(kind) +
					  (chr - CHR(DATA)));
		}
		return 0;
	}
}

/* ── The queue ──────────────────────────────────────────────────────────── */

static void wake(struct radiant_ble_ecomp *e)
{
	if (e->wake != NULL) {
		e->wake(e->wake_user);
	}
}

static void push(struct radiant_ble_ecomp *e, uint8_t link, uint8_t chr,
		 const uint8_t *a, size_t na, const uint8_t *b, size_t nb)
{
	struct radiant_ble_ecomp_msg *m;

	if (na + nb > RADIANT_BLE_ECOMP_VALUE_MAX) {
		e->dropped++;
		return;
	}
	/* during a transfer live values leave room for its next record */
	if (e->q_n + (e->racp_active && link == RADIANT_BLE_ECOMP_ALL
			      ? RADIANT_BLE_ECOMP_RECORD_ROOM : 0u) >=
	    RADIANT_BLE_ECOMP_QUEUE) {
		e->dropped++;
		wake(e);
		return;
	}
	m = &e->q[(e->q_head + e->q_n) % RADIANT_BLE_ECOMP_QUEUE];
	e->q_n++;
	m->link = link;
	m->chr = chr;
	m->len = (uint8_t)(na + nb);
	if (na > 0u) {
		memcpy(m->data, a, na);
	}
	if (nb > 0u) {
		memcpy(&m->data[na], b, nb);
	}
	wake(e);
}

static bool link_live(const struct radiant_ble_ecomp *e, uint8_t link)
{
	return link < RADIANT_BLE_ECOMP_LINKS && e->links[link].used;
}

/* Stored records go to a bonded, encrypted requester with a slot only
 * (23.6). */
static bool link_trusted(const struct radiant_ble_ecomp *e, uint8_t link)
{
	return radiant_ble_ecomp_link_slot(e, link) >= 0 &&
	       e->links[link].level >= 2u;
}

/* What is queued of a stored record to `link` is not sent. */
static void drop_stored(struct radiant_ble_ecomp *e, uint8_t link)
{
	for (uint16_t i = 0; i < e->q_n; i++) {
		struct radiant_ble_ecomp_msg *m =
			&e->q[(e->q_head + i) % RADIANT_BLE_ECOMP_QUEUE];

		if (m->link == link && radiant_ble_ecomp_is_stored(m)) {
			m->link = DEAD;
		}
	}
}

/* The link went, or is no longer trusted: its transfer ends with no
 * response. */
static void racp_end(struct radiant_ble_ecomp *e, uint8_t link)
{
	drop_stored(e, link);
	if (e->racp_link == link) {
		e->racp_active = false;
	}
}

static void racp_answer(struct radiant_ble_ecomp *e, uint8_t link,
			uint8_t opcode, uint8_t code)
{
	uint8_t v[4] = { RADIANT_BLE_ECOMP_RACP_RESPONSE, 0, opcode, code };

	push(e, link, CHR(RACP), v, sizeof(v), NULL, 0);
}

bool radiant_ble_ecomp_fits(const struct radiant_ble_ecomp *e, uint8_t link,
			    size_t len)
{
	return link_live(e, link) && len + 3u <= e->links[link].mtu;
}

static void drop_head(struct radiant_ble_ecomp *e)
{
	e->q_head = (uint16_t)((e->q_head + 1u) % RADIANT_BLE_ECOMP_QUEUE);
	e->q_n--;
	if (e->racp_wait > 0u) {
		e->racp_wait--;
	}
}

/* The last `n` messages queued go first, in their order. */
static void to_front(struct radiant_ble_ecomp *e, uint16_t n)
{
	while (n-- > 0u) {
		struct radiant_ble_ecomp_msg m =
			e->q[(e->q_head + e->q_n - 1u) % RADIANT_BLE_ECOMP_QUEUE];

		e->q_head = (uint16_t)((e->q_head + RADIANT_BLE_ECOMP_QUEUE - 1u) %
				       RADIANT_BLE_ECOMP_QUEUE);
		e->q[e->q_head] = m;
	}
}

bool radiant_ble_ecomp_is_stored(const struct radiant_ble_ecomp_msg *m)
{
	/* a longer value to one link is a fanned-out live one */
	return m->chr >= CHR(DATA) && m->chr < CHR(COUNT) &&
	       m->link < RADIANT_BLE_ECOMP_LINKS &&
	       m->len <= RADIANT_BLE_ECOMP_VALUE_MIN;
}

/* The next queued message; during a transfer only of the racp_wait first. */
static bool pop_queued(struct radiant_ble_ecomp *e,
		       struct radiant_ble_ecomp_msg *out)
{
	while (e->q_n > 0u && (!e->racp_active || e->racp_wait > 0u)) {
		const struct radiant_ble_ecomp_msg *m = &e->q[e->q_head];

		if (m->link == RADIANT_BLE_ECOMP_ALL &&
		    m->len > RADIANT_BLE_ECOMP_VALUE_MIN) {
			/* longer than the default ATT_MTU holds (the tire's
			 * Data, 23.2): link by link, to every link whose
			 * ATT_MTU takes it; the others read it */
			while (e->fan_link < RADIANT_BLE_ECOMP_LINKS) {
				uint8_t l = e->fan_link++;

				if (radiant_ble_ecomp_fits(e, l, m->len)) {
					*out = *m;
					out->link = l;
					return true;
				}
			}
			e->fan_link = 0;
			drop_head(e);
			continue;
		}
		*out = *m;
		drop_head(e);
		if (out->link == RADIANT_BLE_ECOMP_ALL) {
			return true;
		}
		/* stored records (the kind's Data to one link): still the
		 * requester's bonded, encrypted link when sent (23.6) */
		if (!(out->chr >= CHR(DATA) ? link_trusted(e, out->link)
					    : link_live(e, out->link))) {
			continue;
		}
		/* one notification never splits: a value the link's ATT_MTU
		 * cannot hold is not sent (the host would refuse it for good) */
		if (!radiant_ble_ecomp_fits(e, out->link, out->len)) {
			e->too_long++;
			continue;
		}
		return true;
	}
	return false;
}

bool radiant_ble_ecomp_pop(struct radiant_ble_ecomp *e,
			   struct radiant_ble_ecomp_msg *out)
{
	uint16_t n;
	uint8_t code;

	for (;;) {
		if (pop_queued(e, out)) {
			return true;
		}
		if (!e->racp_active) {
			return false;
		}
		if (!link_trusted(e, e->racp_link)) {
			e->racp_active = false;
			continue;
		}
		/* Turns: what is queued now, then one record ahead of what
		 * came meanwhile. The messages of one value are queued in one
		 * hold of the lock, so neither turn cuts into a record
		 * (strength 6.2, Reassembly). A revocation waits for what is
		 * queued, not for a history. */
		if (!e->racp_turn ||
		    (e->racp_stream && e->q_n > 0u &&
		     (e->unpair_n > 0u || e->sweep ||
		      e->q_n + RADIANT_BLE_ECOMP_RECORD_ROOM >
			      RADIANT_BLE_ECOMP_QUEUE))) {
			e->racp_turn = true;
			e->racp_wait = e->q_n;
			continue;
		}
		if (e->racp_stream && (e->unpair_n > 0u || e->sweep)) {
			return false;
		}
		e->racp_turn = false;
		if (!e->racp_stream) {
			break;
		}
		n = e->q_n;
		code = e->kind->racp_next(e->kind->user, e, e->racp_link);
		if (code == 0u && e->q_n > n) {
			n = (uint16_t)(e->q_n - n);
			to_front(e, n);
			e->racp_wait = n;
			continue;
		}
		goto response;
	}
	if (e->racp_i < e->racp_n) {
		out->link = e->racp_link;
		out->chr = CHR(EVENT);
		out->len = 7;
		memcpy(out->data, &e->racp_pages[e->racp_i++][1], 7);
		return true;
	}
	code = e->racp_n > 0u ? RADIANT_ACT_RACP_SUCCESS
			      : RADIANT_ACT_RACP_NO_RECORDS;
response:
	/* handed over, not queued: a full queue cannot lose it */
	e->racp_active = false;
	out->link = e->racp_link;
	out->chr = CHR(RACP);
	out->len = 4;
	out->data[0] = RADIANT_BLE_ECOMP_RACP_RESPONSE;
	out->data[1] = 0;
	out->data[2] = e->racp_opcode;
	out->data[3] = code != 0u ? code : RADIANT_BLE_ECOMP_RACP_NOT_COMPLETED;
	return true;
}

void radiant_ble_ecomp_not_sent(struct radiant_ble_ecomp *e,
				const struct radiant_ble_ecomp_msg *m)
{
	if (!radiant_ble_ecomp_is_stored(m) || !e->racp_active ||
	    !e->racp_stream || e->racp_link != m->link) {
		return;
	}
	racp_end(e, m->link);
	racp_answer(e, m->link, e->racp_opcode,
		    RADIANT_BLE_ECOMP_RACP_NOT_COMPLETED);
}

/* ── Bonds behind slots (10.2: revocation) ──────────────────────────────── */

static bool held_by_slot(const struct radiant_ble_ecomp *e,
			 const uint8_t address[6])
{
	return e->core != NULL && radiant_act_ble_slot(e->core, address) >= 0;
}

static void queue_unpair(struct radiant_ble_ecomp *e, const uint8_t address[6])
{
	for (uint8_t i = 0; i < e->unpair_n; i++) {
		if (memcmp(e->unpair[i], address, 6) == 0) {
			return;
		}
	}
	if (e->unpair_n < RADIANT_ACT_SLOTS) {
		memcpy(e->unpair[e->unpair_n++], address, 6);
	} else {
		e->sweep = true; /* never a bond left silently */
	}
	wake(e);
}

bool radiant_ble_ecomp_pop_unpair(struct radiant_ble_ecomp *e,
				  uint8_t address[6])
{
	while (e->unpair_n > 0u) {
		e->unpair_n--;
		memcpy(address, e->unpair[0], 6);
		memmove(e->unpair[0], e->unpair[1], (size_t)e->unpair_n * 6u);
		/* re-paired in the meantime (a slot replaced by the same
		 * identity, cause 2): the new bond stays */
		if (!held_by_slot(e, address)) {
			return true;
		}
	}
	return false;
}

static void reconcile(struct radiant_ble_ecomp *e, uint8_t i)
{
	const struct radiant_act_slot *s = &e->core->slots[i];
	bool ble = s->used && s->transport == RADIANT_ACT_TRANSPORT_BLE;

	if (e->bond_valid[i] && (!ble || memcmp(s->address, e->bond[i], 6) != 0)) {
		e->bond_valid[i] = false;
		queue_unpair(e, e->bond[i]);
	}
	if (ble) {
		e->bond_valid[i] = true;
		memcpy(e->bond[i], s->address, 6);
	}
}

/* ── The core's io, wrapped ─────────────────────────────────────────────── */

static uint32_t io_random(void *user, uint8_t bits)
{
	struct radiant_ble_ecomp *e = user;

	return e->app.random(e->app.user, bits);
}

/* The app's pairing-scalar rule, passed through untouched (28.1.4). */
static int io_pair_scalar(void *user, uint8_t out[32])
{
	struct radiant_ble_ecomp *e = user;

	return e->app.pair_scalar(e->app.user, out);
}

static int io_nvm(void *user, uint8_t record, uint8_t index)
{
	struct radiant_ble_ecomp *e = user;
	int rc = 0;

	if (e->app.nvm_write != NULL) {
		rc = e->app.nvm_write(e->app.user, record, index);
	}
	if (record == RADIANT_ACT_NVM_SLOT && e->core != NULL &&
	    index < RADIANT_ACT_SLOTS) {
		reconcile(e, index);
	}
	return rc;
}

static int link_of_slot(const struct radiant_ble_ecomp *e, uint8_t slot)
{
	const struct radiant_act_slot *s;

	if (e->core == NULL || slot >= RADIANT_ACT_SLOTS) {
		return -1;
	}
	s = &e->core->slots[slot];
	if (s->used && s->transport == RADIANT_ACT_TRANSPORT_BLE) {
		for (uint8_t i = 0; i < RADIANT_BLE_ECOMP_LINKS; i++) {
			const struct radiant_ble_ecomp_link *l = &e->links[i];

			if (l->used && l->bonded &&
			    memcmp(l->address, s->address, 6) == 0) {
				return i;
			}
		}
	}
	/* the slot went during the write that names it (a Remove Controller
	 * of the requester's own slot, 28.1.6): the response and the Status
	 * still go to the requester, as the model's go to proc.conn */
	if (e->req_active && slot == e->req_slot && link_live(e, e->req_link)) {
		return e->req_link;
	}
	return -1;
}

static void status_proc(struct radiant_ble_ecomp *e, uint8_t link,
			const struct radiant_act_proc *p)
{
	struct radiant_act_status_proc s = {
		.slot = p->slot,
		.procedure = p->number,
		.request_opcode = p->opcode,
		.state = p->state,
		.reason = p->reason,
		.progress = p->progress,
		.remaining = p->remaining,
	};
	uint8_t v[9];

	radiant_act_status_proc_encode(&s, v);
	push(e, link, CHR(STATUS), v, sizeof(v), NULL, 0);
}

static bool carries_response(uint8_t state)
{
	return state == RADIANT_ACT_ACCEPTED || state == RADIANT_ACT_PENDING ||
	       state == RADIANT_ACT_EXECUTING || state == RADIANT_ACT_COMPLETED;
}

/* _report: the Control Point response for the first report (15.3), and a
 * Status procedure record for every one. */
static void io_report(void *user, const struct radiant_act_proc *p, bool first)
{
	struct radiant_ble_ecomp *e = user;
	int link;

	if (e->app.report != NULL) {
		e->app.report(e->app.user, p, first);
	}
	link = link_of_slot(e, p->slot);
	if (link < 0) {
		return;
	}
	if (first) {
		uint8_t head[3] = {
			RADIANT_ACT_CP_RESPONSE, p->opcode,
			radiant_act_cp_result(p->state, p->reason,
					      p->opcode_unknown),
		};
		size_t n = carries_response(p->state) ? p->response_len : 0u;

		push(e, (uint8_t)link, CHR(CP), head, 3, p->response,
		     n > sizeof(p->response) ? sizeof(p->response) : n);
	}
	status_proc(e, (uint8_t)link, p);
}

/* _answer_pages: one indication per page, Success then the page's bytes
 * 1-7 (`whole`: 0-7). The core's report(first false) sends the Status. */
static void io_answer(void *user, const struct radiant_act_proc *p,
		      const uint8_t page[8], bool whole)
{
	struct radiant_ble_ecomp *e = user;
	uint8_t head[3] = { RADIANT_ACT_CP_RESPONSE, p->opcode,
			    RADIANT_ACT_CP_SUCCESS };
	int link;

	if (e->app.answer != NULL) {
		e->app.answer(e->app.user, p, page, whole);
	}
	link = link_of_slot(e, p->slot);
	if (link >= 0) {
		push(e, (uint8_t)link, CHR(CP), head, 3, whole ? page : &page[1],
		     whole ? 8u : 7u);
	}
}

/* 23.5: page 34 bytes 1-7, to every subscriber. */
static void io_event(void *user, const uint8_t page[8])
{
	struct radiant_ble_ecomp *e = user;

	if (e->app.event != NULL) {
		e->app.event(e->app.user, page);
	}
	push(e, RADIANT_BLE_ECOMP_ALL, CHR(EVENT), &page[1], 7, NULL, 0);
}

static void io_status(void *user, uint8_t code)
{
	struct radiant_ble_ecomp *e = user;
	uint8_t v[8];
	int n;

	if (e->app.status != NULL) {
		e->app.status(e->app.user, code);
	}
	n = radiant_ble_ecomp_status_encode(e, code, v, sizeof(v));
	if (n > 0) {
		push(e, RADIANT_BLE_ECOMP_ALL, CHR(STATUS), v, (size_t)n, NULL, 0);
	}
}

void radiant_ble_ecomp_init(struct radiant_ble_ecomp *e,
			    const struct radiant_act_io *app,
			    const struct radiant_ble_ecomp_kind *kind,
			    struct radiant_act_io *core_io)
{
	memset(e, 0, sizeof(*e));
	e->app = *app;
	e->kind = kind;
	memset(core_io, 0, sizeof(*core_io));
	core_io->user = e;
	core_io->random = io_random;
	core_io->nvm_write = io_nvm;
	core_io->pair_scalar = app->pair_scalar != NULL ? io_pair_scalar : NULL;
	core_io->report = io_report;
	core_io->answer = io_answer;
	core_io->event = io_event;
	core_io->status = io_status;
}

void radiant_ble_ecomp_attach(struct radiant_ble_ecomp *e,
			      struct radiant_act_core *core)
{
	e->core = core;
	for (uint8_t i = 0; i < RADIANT_ACT_SLOTS; i++) {
		e->bond_valid[i] = false;
		if (i < core->cfg.table_size) {
			reconcile(e, i);
		}
	}
}

uint32_t radiant_ble_ecomp_tidy(struct radiant_ble_ecomp *e, radiant_act_ms_t now,
				uint32_t bonds)
{
	struct radiant_act_core *c = e->core;
	uint32_t gone = 0u;

	for (uint8_t i = 0; i < c->cfg.table_size; i++) {
		const struct radiant_act_slot *s = &c->slots[i];

		/* commands go to the lowest slot of an address: that one stays */
		if (s->used && s->transport == RADIANT_ACT_TRANSPORT_BLE &&
		    ((bonds & (1u << i)) == 0u ||
		     radiant_act_ble_slot(c, s->address) != i) &&
		    radiant_act_ble_slot_gone(c, now, i)) {
			gone |= 1u << i;
		}
	}
	return gone;
}

/* ── Status (23.4) ──────────────────────────────────────────────────────── */

static uint8_t lock_state(struct radiant_act_core *c)
{
	if (c->kind != NULL && c->kind->lock_state != NULL) {
		return c->kind->lock_state(c);
	}
	return c->locked ? 1u : 0u;
}

int radiant_ble_ecomp_status_encode(struct radiant_ble_ecomp *e, uint8_t code,
				    uint8_t *out, size_t cap)
{
	struct radiant_act_core *c = e->core;

	if (c == NULL || cap < 7u) {
		return -EINVAL;
	}
	out[0] = code;
	switch (code) {
	case RADIANT_ACT_ST_FAULTS:
		if (c->nfaults > 0u) {
			out[1] = (uint8_t)(c->nfaults << 4);
			out[2] = c->faults[0].severity;
			out[3] = c->faults[0].part;
			out[4] = c->faults[0].failure;
			out[5] = c->faults[0].maker_code;
		} else {
			out[1] = 0;
			memset(&out[2], 0xFF, 4);
		}
		return 6;
	case RADIANT_ACT_ST_SESSIONS:
		out[1] = radiant_act_activity(c);
		out[2] = radiant_act_used_slots(c);
		out[3] = c->cfg.table_size;
		out[4] = radiant_act_authority_slot(c);
		out[5] = c->window;
		return 6;
	case RADIANT_ACT_ST_MODE:
		out[1] = c->mode;
		out[2] = lock_state(c);
		out[3] = radiant_act_authority_slot(c);
		return 4;
	case RADIANT_ACT_ST_REVISIONS:
		radiant_act_put_le(&out[1], c->session_id, 4);
		out[5] = c->config_rev;
		out[6] = c->state_rev;
		return 7;
	default:
		return -EINVAL;
	}
}

/* ── Links ──────────────────────────────────────────────────────────────── */

void radiant_ble_ecomp_connected(struct radiant_ble_ecomp *e, uint8_t link,
				 const uint8_t address[6], bool bonded)
{
	struct radiant_ble_ecomp_link *l;

	if (link >= RADIANT_BLE_ECOMP_LINKS) {
		return;
	}
	l = &e->links[link];
	memset(l, 0, sizeof(*l));
	l->used = true;
	l->bonded = bonded;
	l->level = 1;
	l->mtu = RADIANT_BLE_ECOMP_MTU_MIN;
	memcpy(l->address, address, 6);
}

void radiant_ble_ecomp_mtu(struct radiant_ble_ecomp *e, uint8_t link,
			   uint16_t mtu)
{
	if (link_live(e, link)) {
		e->links[link].mtu = mtu > RADIANT_BLE_ECOMP_MTU_MIN
					     ? mtu : RADIANT_BLE_ECOMP_MTU_MIN;
	}
}

void radiant_ble_ecomp_interval(struct radiant_ble_ecomp *e, uint8_t link,
				uint16_t interval)
{
	struct radiant_ble_ecomp_link *l;

	/* unchanged: a refused request, not made again at once */
	if (!link_live(e, link) || e->links[link].interval == interval) {
		return;
	}
	l = &e->links[link];
	l->interval = interval;
	l->ask_next = 0;
	if (interval > RADIANT_BLE_ECOMP_FAST_MAX &&
	    l->asked == RADIANT_BLE_ECOMP_ASK_IDLE) {
		l->asked = RADIANT_BLE_ECOMP_ASK_NONE;
	}
}

uint8_t radiant_ble_ecomp_conn_ask(struct radiant_ble_ecomp *e,
				   radiant_act_ms_t now, bool sending,
				   uint8_t *link, uint32_t *wait_ms)
{
	*wait_ms = 0;
	if (e->idle_interval <= RADIANT_BLE_ECOMP_FAST_MAX) {
		return RADIANT_BLE_ECOMP_ASK_NONE;
	}
	for (uint8_t i = 0; i < RADIANT_BLE_ECOMP_LINKS; i++) {
		struct radiant_ble_ecomp_link *l = &e->links[i];
		radiant_act_ms_t at;
		bool fast;

		if (!l->used) {
			continue;
		}
		if ((e->racp_active && e->racp_link == i) ||
		    (sending && now < l->fast_until)) {
			l->fast_until = now + RADIANT_BLE_ECOMP_FAST_HOLD_MS;
		}
		fast = now < l->fast_until;
		/* back to idle only from a short interval this service asked
		 * for, one granted after the transfer ended included */
		if (fast ? l->interval > RADIANT_BLE_ECOMP_FAST_MAX
			 : l->asked != RADIANT_BLE_ECOMP_ASK_NONE &&
				   l->interval <= RADIANT_BLE_ECOMP_FAST_MAX) {
			if (now >= l->ask_next) {
				l->asked = fast ? RADIANT_BLE_ECOMP_ASK_FAST
						: RADIANT_BLE_ECOMP_ASK_IDLE;
				l->ask_next = now + RADIANT_BLE_ECOMP_ASK_AGAIN_MS;
				*link = i;
				*wait_ms = 1;   /* the other links */
				return l->asked;
			}
			at = l->ask_next;
		} else if (fast) {
			at = l->fast_until;
		} else {
			continue;
		}
		if (*wait_ms == 0u || at - now < (int64_t)*wait_ms) {
			*wait_ms = (uint32_t)(at - now);
		}
	}
	return RADIANT_BLE_ECOMP_ASK_NONE;
}

uint32_t radiant_ble_ecomp_send_wait_ms(const struct radiant_ble_ecomp *e)
{
	uint32_t longest = 0;

	for (uint8_t i = 0; i < RADIANT_BLE_ECOMP_LINKS; i++) {
		if (e->links[i].used && e->links[i].interval > longest) {
			longest = e->links[i].interval;
		}
	}
	return 1000u + 5u * longest;   /* 4 x 1.25 ms */
}

void radiant_ble_ecomp_security(struct radiant_ble_ecomp *e, uint8_t link,
				uint8_t level, bool sc, bool bonded)
{
	if (!link_live(e, link)) {
		return;
	}
	e->links[link].level = level;
	e->links[link].sc = sc;
	e->links[link].bonded = bonded;
	if (!link_trusted(e, link)) {
		racp_end(e, link);
	}
}

void radiant_ble_ecomp_subscribe(struct radiant_ble_ecomp *e, uint8_t link,
				 uint8_t chr, bool on)
{
	if (!link_live(e, link) || chr >= CHR(COUNT)) {
		return;
	}
	if (on) {
		e->links[link].subscribed |= (uint8_t)(1u << chr);
	} else {
		e->links[link].subscribed &= (uint8_t)~(1u << chr);
	}
}

int radiant_ble_ecomp_link_slot(const struct radiant_ble_ecomp *e, uint8_t link)
{
	if (!link_live(e, link) || !e->links[link].bonded || e->core == NULL) {
		return -1;
	}
	return radiant_act_ble_slot(e->core, e->links[link].address);
}

void radiant_ble_ecomp_disconnected(struct radiant_ble_ecomp *e,
				    radiant_act_ms_t now, uint8_t link)
{
	int slot;

	if (!link_live(e, link)) {
		return;
	}
	slot = radiant_ble_ecomp_link_slot(e, link);
	e->links[link].used = false;
	racp_end(e, link);
	for (uint16_t i = 0; i < e->q_n; i++) {
		struct radiant_ble_ecomp_msg *m =
			&e->q[(e->q_head + i) % RADIANT_BLE_ECOMP_QUEUE];

		if (m->link == link) {
			m->link = DEAD;
		}
	}
	if (slot >= 0) {
		radiant_act_ble_link_lost(e->core, now, (uint8_t)slot);
	}
}

/* ── RACP (23.6) ────────────────────────────────────────────────────────── */

int radiant_ble_ecomp_racp_decode(const uint8_t *v, size_t len,
				  struct radiant_ble_ecomp_racp *out)
{
	memset(out, 0, sizeof(*out));
	if (v == NULL || len == 0u) {
		return -EINVAL;
	}
	out->opcode = v[0];
	out->op = len > 1u ? v[1] : 0u;
	if (len > 2u) {
		out->has_filter = true;
		out->filter_type = v[2];
	}
	if (len >= 5u) {
		out->has_operand = true;
		out->operand = (uint16_t)(v[3] | (v[4] << 8));
	}
	if (len >= 7u) {
		out->has_operand_2 = true;
		out->operand_2 = (uint16_t)(v[5] | (v[6] << 8));
	}
	return 0;
}

struct snap {
	struct radiant_ble_ecomp *e;
	uint8_t n;
};

static void snap_one(void *ctx, const uint8_t page[8])
{
	struct snap *s = ctx;

	if (s->n < RADIANT_ACT_EVENT_RING) {
		memcpy(s->e->racp_pages[s->n++], page, 8);
	}
}

/* The SIG RACP's operator rule: Abort takes Null; a report takes one of
 * all, less or equal, greater or equal, within range, first and last
 * (1-6). Anything else is Invalid Operator (0x03), RFU values included. */
static bool racp_operator_valid(uint8_t opcode, uint8_t op)
{
	if (opcode == RADIANT_ACT_RACP_ABORT) {
		return op == RADIANT_BLE_ECOMP_RACP_OP_NULL;
	}
	return op >= RADIANT_ACT_RACP_OP_ALL && op <= RADIANT_ACT_RACP_OP_LAST;
}

/* The operators the event store selects by (radiant_act_select_events):
 * a valid one it has no case for, *within range*, is Operator Not
 * Supported (0x04), not an empty answer (2026-12-19). */
static bool events_op_supported(uint8_t op)
{
	return op == RADIANT_ACT_RACP_OP_ALL || op == RADIANT_ACT_RACP_OP_LE ||
	       op == RADIANT_ACT_RACP_OP_GE || op == RADIANT_ACT_RACP_OP_FIRST ||
	       op == RADIANT_ACT_RACP_OP_LAST;
}

static uint8_t racp(struct radiant_ble_ecomp *e, uint8_t link, int slot,
		    const uint8_t *v, size_t len)
{
	struct radiant_ble_ecomp_racp req;
	uint8_t filter;
	uint8_t code;

	if (radiant_ble_ecomp_racp_decode(v, len, &req) != 0) {
		return ATT(INVALID_LENGTH);
	}
	if (slot < 0 || !e->links[link].bonded) {
		racp_answer(e, link, req.opcode,
			    RADIANT_BLE_ECOMP_RACP_OPCODE_UNSUPPORTED);
		return ATT(OK);
	}
	if (e->racp_active && req.opcode != RADIANT_ACT_RACP_ABORT) {
		return ATT(IN_PROGRESS);
	}
	filter = req.has_filter ? req.filter_type : RADIANT_ACT_FILTER_EVENT;
	if (req.opcode != RADIANT_ACT_RACP_REPORT &&
	    req.opcode != RADIANT_ACT_RACP_ABORT &&
	    req.opcode != RADIANT_ACT_RACP_REPORT_NUMBER) {
		code = RADIANT_BLE_ECOMP_RACP_OPCODE_UNSUPPORTED; /* Delete too */
	} else if (!racp_operator_valid(req.opcode, req.op)) {
		code = RADIANT_BLE_ECOMP_RACP_INVALID_OPERATOR;
	} else if (req.opcode == RADIANT_ACT_RACP_ABORT) {
		/* the requester's own transfer: a record already queued goes
		 * out whole, then this response */
		if (e->racp_link == link) {
			e->racp_active = false;
		}
		code = RADIANT_ACT_RACP_SUCCESS;
	} else if (filter == RADIANT_ACT_FILTER_EVENT &&
		   !events_op_supported(req.op)) {
		code = RADIANT_BLE_ECOMP_RACP_OPERATOR_UNSUPPORTED;
	} else if (filter == RADIANT_ACT_FILTER_EVENT) {
		struct snap s = { e, 0 };

		(void)radiant_act_select_events(e->core, req.op, req.operand,
						snap_one, &s);
		if (req.opcode == RADIANT_ACT_RACP_REPORT_NUMBER) {
			uint8_t r[4] = { RADIANT_BLE_ECOMP_RACP_NUMBER_RESPONSE, 0,
					 s.n, 0 };

			push(e, link, CHR(RACP), r, sizeof(r), NULL, 0);
			return ATT(OK);
		}
		/* the records, then the response, as the queue drains */
		e->racp_active = true;
		e->racp_turn = false;
		e->racp_wait = 0;
		e->racp_stream = false;
		e->racp_link = link;
		e->racp_opcode = req.opcode;
		e->racp_n = s.n;
		e->racp_i = 0;
		wake(e);
		return ATT(OK);
	} else if (e->kind != NULL && e->kind->racp != NULL) {
		code = e->kind->racp(e->kind->user, e, link, &req);
		if (code == 0u) {
			return ATT(OK); /* a Report Number, or a transfer */
		}
	} else {
		code = RADIANT_BLE_ECOMP_RACP_OPERAND_UNSUPPORTED;
	}
	racp_answer(e, link, req.opcode, code);
	return ATT(OK);
}

/* ── Levels per operation (10.2) ───────────────────────────────────────── */

uint8_t radiant_ble_ecomp_level_needed(const struct radiant_ble_ecomp *e,
				       uint8_t chr, uint8_t op, uint8_t opcode)
{
	if (e->l4_all) {
		return 4u;
	}
	if (op == RADIANT_BLE_ECOMP_OP_WRITE) {
		/* a key goes over the link: level 4 always */
		if (chr == CHR(CP) && opcode == RADIANT_ACT_OP_ADD_CONTROLLER) {
			return 4u;
		}
		return e->core != NULL && e->core->cfg.ble_level4 ? 4u : 2u;
	}
	/* Feature only is open: discovery reads it before pairing (23.7).
	 * Every other read and every subscription needs level 2 (23.3; owner
	 * ruling 2026-12-19: a display-only head unit holds a level-2 link). */
	return chr == RADIANT_BLE_ECOMP_CHR_FEATURE ? 1u : 2u;
}

uint8_t radiant_ble_ecomp_access(const struct radiant_ble_ecomp *e,
				 uint8_t link, uint8_t chr, uint8_t op)
{
	uint8_t need = radiant_ble_ecomp_level_needed(e, chr, op, 0xFFu);
	uint8_t level = link_live(e, link) ? e->links[link].level : 1u;

	if (need <= 1u) {
		return ATT(OK);
	}
	if (level < 2u) {
		return ATT(ENCRYPTION);
	}
	return level < need ? ATT(AUTHENTICATION) : ATT(OK);
}

/* ── Writes (10.2, 23.3) ────────────────────────────────────────────────── */

uint8_t radiant_ble_ecomp_write(struct radiant_ble_ecomp *e,
				radiant_act_ms_t now, uint8_t link,
				uint8_t chr, const uint8_t *data, size_t len)
{
	const struct radiant_ble_ecomp_link *l;
	struct radiant_act_proc *p;
	uint8_t cp = 0;
	int slot;

	if (!link_live(e, link) || e->core == NULL || !e->core->cfg.has_ble) {
		return ATT(ENCRYPTION);
	}
	l = &e->links[link];
	if (l->level < 2u) {
		return ATT(ENCRYPTION);
	}
	/* LE Secure Connections only (10.2): legacy keys never write */
	if (!l->sc) {
		return ATT(AUTHENTICATION);
	}
	/* level 4 here, not by BT_GATT_PERM_WRITE_LESC: that passes a Just
	 * Works SC bond (10.2). Add Controller carries a key: level 4 always. */
	if (l->level < radiant_ble_ecomp_level_needed(
			       e, chr, RADIANT_BLE_ECOMP_OP_WRITE,
			       data != NULL && len > 0u ? data[0] : 0xFFu)) {
		return ATT(AUTHENTICATION);
	}
	if (chr != CHR(CP) && chr != CHR(RACP)) {
		return ATT(ENCRYPTION);
	}
	if ((l->subscribed & (1u << chr)) == 0u) {
		return ATT(CCC_IMPROPER);
	}
	slot = radiant_ble_ecomp_link_slot(e, link);
	if (chr == CHR(RACP)) {
		return racp(e, link, slot, data, len);
	}
	if (data == NULL || len == 0u) {
		return ATT(INVALID_LENGTH);
	}
	e->req_active = slot >= 0;
	e->req_link = link;
	e->req_slot = slot < 0 ? 0xFFu : (uint8_t)slot;
	p = radiant_act_ble_command(e->core, now, slot < 0 ? 0xFFu : (uint8_t)slot,
				    data, len, &cp);
	e->req_active = false;
	if (p == NULL && cp != 0u) {
		uint8_t v[3] = { RADIANT_ACT_CP_RESPONSE, data[0], cp };

		push(e, link, CHR(CP), v, sizeof(v), NULL, 0);
	}
	return ATT(OK);
}

/* ── Pairing (10.2) ─────────────────────────────────────────────────────── */

static bool window_open(const struct radiant_act_core *c, radiant_act_ms_t now)
{
	return c->window != RADIANT_ACT_WINDOW_CLOSED && now < c->window_until;
}

int radiant_ble_ecomp_may_pair(struct radiant_ble_ecomp *e,
			       radiant_act_ms_t now, const uint8_t address[6])
{
	struct radiant_act_core *c = e->core;
	int64_t policy;
	uint8_t role;

	if (c == NULL || !c->cfg.has_ble) {
		return -(int)RADIANT_ACT_R_NOT_PERMITTED;
	}
	if (window_open(c, now)) {
		role = c->window == RADIANT_ACT_WINDOW_REMOTE
			       ? RADIANT_ACT_ROLE_RIDER
			       : RADIANT_ACT_ROLE_CONFIG_APP;
	} else {
		if (!radiant_act_param(c, RADIANT_ACT_P_PAIRING_POLICY, &policy) ||
		    policy != RADIANT_ACT_POLICY_OPEN ||
		    c->cfg.open_role == RADIANT_ACT_ROLE_NONE) {
			return -(int)RADIANT_ACT_R_NOT_PERMITTED;
		}
		/* open slots evict among themselves (10.2) */
		for (uint8_t i = 0; i < c->cfg.table_size; i++) {
			if (c->slots[i].used &&
			    c->slots[i].route == RADIANT_ACT_ROUTE_OPEN) {
				return 0;
			}
		}
		role = c->cfg.open_role;
	}
	/* the same identity takes its own slot back (cause 2) */
	if (address != NULL && radiant_act_ble_slot(c, address) >= 0) {
		return 0;
	}
	if (radiant_act_room_for(c, role) == 0u) {
		return -(int)RADIANT_ACT_R_CONTROLLERS_FULL;
	}
	return 0;
}

uint32_t radiant_ble_ecomp_stale_links(struct radiant_ble_ecomp *e,
				       radiant_act_ms_t now)
{
	uint32_t stale = 0u;

	for (uint8_t i = 0; i < RADIANT_BLE_ECOMP_LINKS; i++) {
		struct radiant_ble_ecomp_link *l = &e->links[i];

		if (!l->used || l->level >= 2u) {
			l->open_seen = false;
		} else if (!l->open_seen ||
			   radiant_ble_ecomp_may_pair(e, now, l->address) == 0) {
			l->open_seen = true;
			l->open_since = now;
		} else if (now - l->open_since >= RADIANT_BLE_ECOMP_OPEN_MS) {
			stale |= 1u << i;
		}
	}
	return stale;
}

static void refused(struct radiant_ble_ecomp *e)
{
	uint8_t d[3] = { 0xFF, RADIANT_ACT_R_NOT_PERMITTED,
			 RADIANT_ACT_TRANSPORT_BLE };

	(void)radiant_act_log_event(e->core, RADIANT_ACT_EV_PAIRING_REFUSED, d,
				    sizeof(d));
}

int radiant_ble_ecomp_bonded(struct radiant_ble_ecomp *e, radiant_act_ms_t now,
			     uint8_t link, const uint8_t address[6], bool sc,
			     uint8_t level)
{
	int got;

	if (e->core == NULL) {
		return -(int)RADIANT_ACT_R_NOT_PERMITTED;
	}
	e->core->now = now;
	if (link_live(e, link)) {
		memcpy(e->links[link].address, address, 6);
	}
	if (!sc) {
		e->refused_legacy++;
		refused(e);
		return -(int)RADIANT_ACT_R_NOT_PERMITTED;
	}
	/* level 4 for everything: a lower bond is refused (and deleted) */
	if (e->l4_all && level < 4u) {
		e->refused_level++;
		refused(e);
		return -(int)RADIANT_ACT_R_NOT_PERMITTED;
	}
	/* a bond below level 4 on a component that declares level 4 is kept
	 * (the model's ble_pair); its writes are refused at the gate */
	got = radiant_act_ble_pair(e->core, now, address);
	if (got < 0) {
		e->refused_full++;
		return got;
	}
	if (e->renewing && memcmp(e->renew, address, 6) == 0) {
		e->renewing = false;
	}
	if (link_live(e, link)) {
		e->links[link].bonded = true;
		e->links[link].sc = true;
		if (e->links[link].level < level) {
			e->links[link].level = level;
		}
	}
	return got;
}

static void links_unbonded(struct radiant_ble_ecomp *e, const uint8_t address[6])
{
	for (uint8_t i = 0; i < RADIANT_BLE_ECOMP_LINKS; i++) {
		struct radiant_ble_ecomp_link *l = &e->links[i];

		if (l->used && memcmp(l->address, address, 6) == 0) {
			l->bonded = false;
			racp_end(e, i);
		}
	}
}

static void renew_failed(struct radiant_ble_ecomp *e, radiant_act_ms_t now)
{
	e->renewing = false;
	(void)radiant_act_ble_unpaired(e->core, now, e->renew);
}

void radiant_ble_ecomp_bond_renewed(struct radiant_ble_ecomp *e,
				    radiant_act_ms_t now,
				    const uint8_t address[6])
{
	if (e->core == NULL) {
		return;
	}
	links_unbonded(e, address);
	if (e->renewing && memcmp(e->renew, address, 6) != 0) {
		renew_failed(e, now); /* another one's turn */
	}
	e->renewing = true;
	memcpy(e->renew, address, 6);
}

void radiant_ble_ecomp_renew_check(struct radiant_ble_ecomp *e,
				   radiant_act_ms_t now)
{
	if (e->renewing && e->core != NULL && !window_open(e->core, now)) {
		renew_failed(e, now);
	}
}

void radiant_ble_ecomp_bond_deleted(struct radiant_ble_ecomp *e,
				    radiant_act_ms_t now,
				    const uint8_t address[6])
{
	if (e->core == NULL) {
		return;
	}
	links_unbonded(e, address);
	(void)radiant_act_ble_unpaired(e->core, now, address);
}

bool radiant_ble_ecomp_protected(const struct radiant_ble_ecomp *e,
				 const uint8_t address[6])
{
	return held_by_slot(e, address);
}

/* ── Feature (23.7) and advertising (23.8) ──────────────────────────────── */

int radiant_ble_ecomp_feature(struct radiant_ble_ecomp *e, uint8_t *out,
			      size_t cap)
{
	struct radiant_act_core *c = e->core;
	struct radiant_act_p49_policy pol;
	uint16_t sets[3];
	size_t n = RADIANT_BLE_ECOMP_FEATURE_FIXED;
	uint8_t rec[8];

	if (c == NULL || cap < RADIANT_BLE_ECOMP_FEATURE_FIXED) {
		return -EINVAL;
	}
	radiant_act_policy(c, &pol);
	radiant_act_command_bitmaps(c, sets);
	out[0] = c->cfg.kind;
	out[1] = 1; /* profile version */
	radiant_act_put_le(&out[2], c->cfg.features, 4);
	radiant_act_put_le(&out[6], c->session_id, 4);
	out[10] = c->config_rev;
	out[11] = c->state_rev;
	out[12] = radiant_act_policy_byte(&pol);
	out[13] = pol.open_role;
	out[14] = (uint8_t)((pol.latency_radiant & 0x0Fu) |
			    (uint8_t)(pol.latency_ble << 4));
	out[15] = pol.comm_loss;
	radiant_act_put_le(&out[16], pol.t_s, 2);
	radiant_act_put_le(&out[18], sets[0], 2);
	radiant_act_put_le(&out[20], sets[1], 2);
	radiant_act_put_le(&out[22], sets[2], 2);
	out[24] = c->cfg.table_size;
	for (uint8_t i = 0; radiant_act_declaration(c, i, rec); i++) {
		if (n + 7u > cap) {
			return -ENOSPC;
		}
		memcpy(&out[n], &rec[1], 7);
		n += 7u;
	}
	return (int)n;
}

uint8_t radiant_ble_ecomp_adv_flags(const struct radiant_ble_ecomp *e)
{
	const struct radiant_act_core *c = e->core;
	uint8_t f = 0;

	if (c == NULL) {
		return 0;
	}
	if (c->window == RADIANT_ACT_WINDOW_REMOTE) {
		f |= RADIANT_BLE_ECOMP_ADV_REMOTE_WINDOW;
	}
	if (c->cfg.has_radiant) {
		f |= RADIANT_BLE_ECOMP_ADV_HAS_RADIANT;
	}
	if (c->window == RADIANT_ACT_WINDOW_APP) {
		f |= RADIANT_BLE_ECOMP_ADV_APP_WINDOW;
	}
	return f;
}

void radiant_ble_ecomp_adv_data(const struct radiant_ble_ecomp *e,
				uint8_t out[RADIANT_BLE_ECOMP_ADV_LEN])
{
	const struct radiant_act_core *c = e->core;

	radiant_ble_ecomp_uuid128(RADIANT_BLE_ECOMP_ALIAS_SERVICE, out);
	out[16] = c != NULL ? c->cfg.kind : 0u;
	out[17] = radiant_ble_ecomp_adv_flags(e);
	out[18] = c != NULL ? (uint8_t)(c->cfg.position & 0xFFu) : 0u;
	out[19] = c != NULL ? (uint8_t)(c->cfg.position >> 8) : 0u;
}

/* ── The kind's Data ────────────────────────────────────────────────────── */

int radiant_ble_ecomp_notify_data(struct radiant_ble_ecomp *e, uint8_t which,
				  const uint8_t *v, size_t len)
{
	if (which > 3u || len > RADIANT_BLE_ECOMP_VALUE_MAX) {
		return -EINVAL;
	}
	push(e, RADIANT_BLE_ECOMP_ALL, (uint8_t)(CHR(DATA) + which), v, len,
	     NULL, 0);
	return 0;
}

void radiant_ble_ecomp_racp_number(struct radiant_ble_ecomp *e, uint8_t link,
				  uint16_t count)
{
	uint8_t r[4] = { RADIANT_BLE_ECOMP_RACP_NUMBER_RESPONSE, 0,
			 (uint8_t)count, (uint8_t)(count >> 8) };

	push(e, link, CHR(RACP), r, sizeof(r), NULL, 0);
}

void radiant_ble_ecomp_racp_stream(struct radiant_ble_ecomp *e, uint8_t link)
{
	if (e->kind == NULL || e->kind->racp_next == NULL) {
		racp_answer(e, link, RADIANT_ACT_RACP_REPORT,
			    RADIANT_BLE_ECOMP_RACP_NOT_COMPLETED);
		return;
	}
	e->racp_active = true;
	e->racp_turn = false;
	e->racp_wait = 0;
	e->racp_stream = true;
	e->racp_link = link;
	e->racp_opcode = RADIANT_ACT_RACP_REPORT;
	wake(e);
}

int radiant_ble_ecomp_stored(struct radiant_ble_ecomp *e, uint8_t link,
			     uint8_t which, const uint8_t *v, size_t len)
{
	if (which > 3u || len > RADIANT_BLE_ECOMP_VALUE_MAX ||
	    !link_trusted(e, link)) {
		return -EINVAL;
	}
	push(e, link, (uint8_t)(CHR(DATA) + which), v, len, NULL, 0);
	return 0;
}
