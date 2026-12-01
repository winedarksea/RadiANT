/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec_prov_session.c - device provenance's session layer. See
 * radiant_sec_prov_session.h.
 *
 * Provenance: docs/radiant-security.md section 12 (12.1.7-12.1.11,
 * 12.3.6-12.3.8 and the rulings written into them) and
 * docs/decisions/0026-device-provenance-decision-gate.md; NIST SP 800-38B
 * (AES-CMAC, through radiant_sec_cmac() inside the core's MAC builders).
 * tools/ant_provenance_session.py is the reference model; the comments name
 * its methods where this file follows one. Clean-room: nothing here derives
 * from an ANT+ device profile document, sdk-ant or libant.a
 * (docs/decisions/0002-clean-room-policy.md). Kernel-free: no clock, thread
 * or lock of its own; every instant is an argument or read through the
 * port.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_prov_session.h>
#include <radiant/radiant_sec_provenance.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

#define NSLOT      CONFIG_RADIANT_SEC_PROVENANCE_SESSIONS
#define SLOT_ARRAY ((NSLOT > 0) ? NSLOT : 1)

/* Grants not yet applied (R64): the reached ones whose boundary is not
 * latched yet, and one pending. Two cover every schedule an honest server
 * makes (12.1.10: one set T at a time, none while a grant is ahead of the
 * verifier's tick base); a set T that would need a third is refused, which
 * breaks no announced grant (12.1.10: "granted exactly or refused"). */
#define GRANTS 2u

#define COUNTER_TERMINAL 0xFFFFFFFFu
#define WINDOW           8u   /* 12.1.10 rule 2 */
#define K_C_MASK         7u   /* 12.3.3: counter low 3 bits */

#define SUB_KEEPALIVE 0u
#define SUB_CLOSE     1u
#define SUB_SET_T     2u
#define SUB_SPARE     3u

#define NOTICE_STATE  0u
#define NOTICE_TCH    1u
#define NOTICE_ECHO   2u
#define NOTICE_FINAL  3u

/* Latch-side work for the poll (pend). */
#define PEND_CK 0x01u
#define PEND_NS 0x02u

/* api_lock-side flags. */
#define F_ACCEPTED   0x01u   /* rule 1's "something accepted" */
#define F_START      0x02u   /* the start notice still to post */
#define F_TERM       0x04u   /* the terminal notice (reply[0]) still to post */
#define F_TERM_OUT   0x08u   /* the terminal notice posted; wait for its copies */
#define F_R0         0x10u   /* reply[0] still to post (R132) */
#define F_R1         0x20u   /* reply[1], the close's final page, still to post */
#define F_TP         0x40u   /* tch, a T-change notice replaced as the stored
			      * reply, still to post (R132) */

/*
 * One slot's session. Fields above `flags` are shared with the latch side
 * and written only with the port's lock held; the rest are api_lock's.
 * Fixed size, per slot, no buffer beyond the two stored reply pages (a
 * duplicate close's echo and final page, 12.1.10 rule 3) and one T-change
 * notice that met a full queue and has since stopped being the stored reply
 * (R132: only a keepalive echo may be dropped unsent).
 */
struct sess {
	uint8_t  st;                  /* enum radiant_sec_prov_sess_state */
	uint8_t  t;                   /* T code applied at the latches */
	uint8_t  ng;                  /* grants not yet applied */
	uint8_t  g_code[GRANTS];
	uint8_t  pend;
	uint8_t  ck_t;
	uint16_t epoch_seen;
	uint16_t ck_epoch;
	uint16_t ns_epoch;
	uint32_t g_tick[GRANTS];
	uint32_t first_tick;
	uint32_t ck_tick;
	uint32_t ck_acc;
	uint32_t ns_eff;
	struct radiant_sec_prov_hist h;

	uint8_t  flags;
	uint8_t  fails;
	uint8_t  nreply;
	uint8_t  last_ctl[5];         /* rule 3: the last accepted frame's content */
	uint32_t n_last;
	uint32_t last_at;             /* counts, low 32 bits: the idle timer */
	uint32_t open_at;             /* counts, low 32 bits: the lifetime */
	uint8_t  reply[2][RADIANT_SEC_PROV_PAGE_BYTES];
	uint8_t  tch[RADIANT_SEC_PROV_PAGE_BYTES];
};

static struct sess ss[SLOT_ARRAY];
static const struct radiant_sec_prov_session_port *port;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
static uint8_t ble_ck[SLOT_ARRAY][RADIANT_SEC_PROV_BLE_CHECKPOINT_BYTES];
static bool ble_ck_pending[SLOT_ARRAY];
#endif

#define IDLE_COUNTS RADIANT_SEC_PROV_IDLE_COUNTS
#define LIFE_COUNTS RADIANT_SEC_PROV_LIFETIME_COUNTS

/* ── Small helpers ─────────────────────────────────────────────────────── */

static unsigned int plock(void)
{
	return port->lock(port->user);
}

static void punlock(unsigned int key)
{
	port->unlock(key, port->user);
}

static bool live(const struct sess *s)
{
	return s->st == RADIANT_SEC_PROV_SESS_OPENING || s->st == RADIANT_SEC_PROV_SESS_OPEN;
}

/* (int32_t)(a - b) >= 0: tick a at or after tick b, across the wrap. */
static bool tick_ge(uint32_t a, uint32_t b)
{
	return (int32_t)(a - b) >= 0;
}

/* One session's checkpoint load: 1 / 2^(c+1) pages per second, in
 * sixteenths (12.3.11). */
static uint8_t load16(uint8_t c)
{
	return (uint8_t)(8u >> c);
}

/* The smallest T code in the session's schedule: until every grant has
 * taken effect the session counts at the larger of its loads (R65). Under
 * the port's lock. */
static uint8_t min_code(const struct sess *s)
{
	uint8_t c = s->t;

	for (uint8_t i = 0u; i < s->ng; i++) {
		if (s->g_code[i] < c) {
			c = s->g_code[i];
		}
	}
	return c;
}

static uint8_t latest_code(const struct sess *s)
{
	return (s->ng != 0u) ? s->g_code[s->ng - 1u] : s->t;
}

/* The smallest tick > `after` divisible by 2^c (the model's next_grid_tick). */
static uint32_t next_grid(uint32_t after, uint8_t c)
{
	return ((after >> c) + 1u) << c;
}

/* Latch point 2's input: any session open (a held close is not one).
 * Under the port's lock. */
static void sessions_open_update(void)
{
	bool any = false;

	for (uint8_t i = 0u; i < NSLOT; i++) {
		any = any || live(&ss[i]);
	}
	port->sessions_open(any, port->user);
}

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}
#endif

/* A notice page (12.3.7): kind 1, slot, type, a 20-bit value, the tag. */
static void notice_page(uint8_t page[8], uint8_t slot, uint8_t type, uint32_t v,
			const uint8_t tag[RADIANT_SEC_BLOCK_BYTES])
{
	page[0] = RADIANT_SEC_PROV_PAGE_SESSION;
	page[1] = (uint8_t)(0x80u | ((slot & 1u) << 6) | ((type & 3u) << 4) |
			    ((v >> 16) & 0x0Fu));
	put16(page + 2, (uint16_t)v);
	memcpy(page + 4, tag, 4u);
}

/* A T-change notice (also the start and the terminal notice, 12.1.9). */
static int tch_page(uint8_t page[8], uint8_t slot, uint32_t eff, uint8_t code,
		    uint8_t refused, uint8_t end, uint32_t counter)
{
	const struct radiant_sec_key *k = radiant_sec_prov_slot_k_d2v(slot);
	uint8_t tag[RADIANT_SEC_BLOCK_BYTES];
	int rc;

	rc = radiant_sec_prov_mac_t_change(k, slot, eff, code, refused, end, counter, tag);
	if (rc == RADIANT_SEC_OK) {
		notice_page(page, slot, NOTICE_TCH,
			    ((uint32_t)refused << 19) | ((uint32_t)(code & 3u) << 17) |
			    ((uint32_t)(end & 7u) << 14) | (eff & 0x3FFFu), tag);
	}
	radiant_sec_wipe(tag, sizeof(tag));
	return rc;
}

static int echo_page(uint8_t page[8], uint8_t slot, uint32_t counter, uint32_t dt)
{
	const struct radiant_sec_key *k = radiant_sec_prov_slot_k_d2v(slot);
	uint8_t tag[RADIANT_SEC_BLOCK_BYTES];
	int rc;

	rc = radiant_sec_prov_mac_echo(k, slot, counter, dt, tag);
	if (rc == RADIANT_SEC_OK) {
		notice_page(page, slot, NOTICE_ECHO,
			    ((counter & 7u) << 17) | (dt & 0x1FFFFu), tag);
	}
	radiant_sec_wipe(tag, sizeof(tag));
	return rc;
}

static uint64_t now_counts(void)
{
	return port->now(port->user);
}

/* device_time = C64 mod 2^32, C64 = count >> 9 (12.1.8). */
static uint32_t device_time_of(uint64_t now)
{
	return (uint32_t)(now >> 9);
}

static void sess_clear(struct sess *s)
{
	radiant_sec_wipe(s, sizeof(*s));
}

/* ── Attach ────────────────────────────────────────────────────────────── */

void radiant_sec_prov_session_attach(const struct radiant_sec_prov_session_port *p)
{
	unsigned int key = 0u;

	/* The latch side may be running on another thread: the sessions are
	 * dropped under the lock of the port they were attached through. */
	if (port != NULL) {
		key = plock();
	}
	for (uint8_t i = 0u; i < SLOT_ARRAY; i++) {
		sess_clear(&ss[i]);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
		memset(ble_ck[i], 0, sizeof(ble_ck[i]));
		ble_ck_pending[i] = false;
#endif
	}
	if (port != NULL) {
		port->sessions_open(false, port->user);
		punlock(key);
	}
	radiant_sec_prov_session_hint = 0u;
	port = p;
}

/* ── The latch side (the port's lock held) ─────────────────────────────── */

void radiant_sec_prov_session_latched(uint32_t tick, uint32_t energy, uint16_t epoch,
				      uint32_t first_affected)
{
	bool work = false;

	for (uint8_t i = 0u; i < NSLOT; i++) {
		struct sess *s = &ss[i];
		uint8_t c;

		if (!live(s)) {
			continue;
		}
		if (epoch != s->epoch_seen) {
			/* Raised at the latch where a new epoch is first seen,
			 * from the opening statement's signature on (R67); the
			 * newest replaces one not yet MACed (R76). */
			s->epoch_seen = epoch;
			s->ns_eff = first_affected;
			s->ns_epoch = epoch;
			s->pend |= PEND_NS;
			work = true;
		}
		if (s->st != RADIANT_SEC_PROV_SESS_OPEN) {
			continue;
		}
		/* R64: every grant whose effective tick this boundary reaches
		 * applies, in order, as announced. */
		while (s->ng != 0u && tick_ge(tick, s->g_tick[0])) {
			s->t = s->g_code[0];
			s->g_tick[0] = s->g_tick[1];
			s->g_code[0] = s->g_code[1];
			s->ng--;
		}
		c = s->t;
		if (!tick_ge(tick, s->first_tick) || (tick & ((1u << c) - 1u)) != 0u) {
			continue;
		}
		/* The checkpoint at a grid tick of the session's T (12.1.9);
		 * a newer one replaces one not yet MACed, as the core's
		 * checkpoint slot replaces one not yet sent (12.3.7). */
		s->ck_tick = tick;
		s->ck_acc = energy;
		s->ck_epoch = epoch;
		s->ck_t = c;
		s->pend |= PEND_CK;
		work = true;
	}
	if (work) {
		/* Lock-free: the next slot claim takes api_lock, and its
		 * housekeeping MACs and posts the pages. */
		radiant_sec_prov_session_hint = 1u;
		radiant_sec_prov_tx_hint = 1u;
	}
}

static void fold(struct radiant_sec_prov_hist *h, uint8_t vouch, int8_t dn)
{
	h->vouch |= vouch;
	if (dn == -128) {
		h->dn_unavailable = true;
		return;
	}
	if (h->dn_low == -128 || dn < h->dn_low) {
		h->dn_low = dn;
	}
	if (h->dn_high == -128 || dn > h->dn_high) {
		h->dn_high = dn;
	}
}

void radiant_sec_prov_session_state_changed(uint8_t vouch, int8_t dev_norm)
{
	for (uint8_t i = 0u; i < NSLOT; i++) {
		if (live(&ss[i])) {
			fold(&ss[i].h, vouch, dev_norm);
		}
	}
}

/* ── Pages from the latch work (api_lock) ──────────────────────────────── */

static void drain(uint8_t i)
{
	struct sess *s = &ss[i];
	const struct radiant_sec_key *k;
	uint8_t tag[RADIANT_SEC_BLOCK_BYTES];
	uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES];
	unsigned int key;
	uint8_t pend, ck_t, code;
	uint16_t ck_epoch, ns_epoch;
	uint32_t ck_tick, ck_acc, ns_eff;

	key = plock();
	pend = live(s) ? s->pend : 0u;
	s->pend = 0u;
	ck_tick = s->ck_tick;
	ck_acc = s->ck_acc;
	ck_epoch = s->ck_epoch;
	ck_t = s->ck_t;
	ns_eff = s->ns_eff;
	ns_epoch = s->ns_epoch;
	code = live(s) ? min_code(s) : 0u;
	punlock(key);

	if (s->st == RADIANT_SEC_PROV_SESS_OPEN) {
		/* Admission counts the session at its largest load until every
		 * grant has taken effect (R65); a grant applied at a latch
		 * lowers it here. */
		(void)radiant_sec_prov_slot_set_t(i, code);
	}
	if (pend == 0u) {
		return;
	}
	k = radiant_sec_prov_slot_k_d2v(i);
	if ((pend & PEND_NS) != 0u &&
	    radiant_sec_prov_mac_state(k, i, ns_eff, ns_epoch, tag) == RADIANT_SEC_OK) {
		notice_page(page, i, NOTICE_STATE,
			    ((uint32_t)(ns_epoch & 0x3Fu) << 14) | (ns_eff & 0x3FFFu), tag);
		if (radiant_sec_prov_state_notice_post(i, page, RADIANT_SEC_PROV_NOTICE_COPIES) ==
		    RADIANT_SEC_EAGAIN) {
			/* R132: the queue is full; the notice stays pending for
			 * the next poll (a newer epoch latched meanwhile
			 * replaces it, R76). */
			key = plock();
			if (live(s)) {
				s->pend |= PEND_NS;
			}
			punlock(key);
			radiant_sec_prov_session_hint = 1u;
		}
	}
	if ((pend & PEND_CK) != 0u &&
	    radiant_sec_prov_mac_checkpoint(k, i, ck_tick, ck_t, ck_acc, ck_epoch, tag) ==
		    RADIANT_SEC_OK) {
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
		/* Preserve the semantic inputs and a 64-bit verifier tag for BLE.
		 * The ANT copy below remains byte-for-byte unchanged and truncated. */
		ble_ck[i][0] = 1u;
		ble_ck[i][1] = i;
		ble_ck[i][2] = ck_t;
		put32(ble_ck[i] + 3, ck_tick);
		put16(ble_ck[i] + 7, ck_epoch);
		put32(ble_ck[i] + 9, ck_acc);
		memcpy(ble_ck[i] + 13, tag, 8u);
		ble_ck_pending[i] = true;
#endif
		page[0] = RADIANT_SEC_PROV_PAGE_SESSION;
		page[1] = (uint8_t)(((i & 1u) << 6) | ((ck_epoch & 1u) << 5) |
				    ((ck_tick >> ck_t) & 0x1Fu));
		put16(page + 2, (uint16_t)ck_acc);
		memcpy(page + 4, tag, 4u);
		(void)radiant_sec_prov_checkpoint_post(i, page);
	}
	radiant_sec_wipe(tag, sizeof(tag));
}

/* The reply pages still to post (R132): an older T-change notice (tch),
 * then reply[0] - a T-change notice, a keepalive echo or a close's echo -
 * then reply[1], the close's final page, in that order. A page that meets a
 * full queue stays pending, and the next poll posts it. A slot holds one
 * queued T-change notice (R144). */
static void replies_post(uint8_t i)
{
	struct sess *s = &ss[i];
	int rc;

	if ((s->flags & F_TP) != 0u) {
		if (radiant_sec_prov_tchange_post(i, s->tch, RADIANT_SEC_PROV_NOTICE_COPIES) ==
		    RADIANT_SEC_EAGAIN) {
			radiant_sec_prov_session_hint = 1u;
			return;
		}
		s->flags &= (uint8_t)~F_TP;
	}
	if ((s->flags & F_R0) != 0u) {
		if (((s->reply[0][1] >> 4) & 3u) == NOTICE_TCH) {
			rc = radiant_sec_prov_tchange_post(i, s->reply[0],
							   RADIANT_SEC_PROV_NOTICE_COPIES);
		} else if (s->st == RADIANT_SEC_PROV_SESS_HELD) {
			rc = radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_ECHO_FINAL,
							s->reply[0], RADIANT_SEC_PROV_ECHO_COPIES);
		} else {
			/* One queued keepalive echo per slot, the newest (R131). */
			rc = radiant_sec_prov_echo_post(i, s->reply[0], RADIANT_SEC_PROV_ECHO_COPIES);
		}
		if (rc == RADIANT_SEC_EAGAIN) {
			radiant_sec_prov_session_hint = 1u;
			return;
		}
		s->flags &= (uint8_t)~F_R0;
	}
	if ((s->flags & F_R1) != 0u) {
		if (radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_ECHO_FINAL, s->reply[1],
					       RADIANT_SEC_PROV_FINAL_COPIES) == RADIANT_SEC_EAGAIN) {
			radiant_sec_prov_session_hint = 1u;
			return;
		}
		s->flags &= (uint8_t)~F_R1;
	}
}

/* A new reply replaces the stored one: what of the old one still waits for
 * room goes first, if there is room now. Only a keepalive echo may be
 * dropped unsent (R132): a T-change notice still waiting moves to tch. (A
 * close's echo and final page are never replaced: no reply follows a
 * close.) */
static void reply_new(uint8_t i)
{
	struct sess *s = &ss[i];

	replies_post(i);
	if ((s->flags & F_R0) != 0u && ((s->reply[0][1] >> 4) & 3u) == NOTICE_TCH) {
		memcpy(s->tch, s->reply[0], sizeof(s->tch));
		s->flags |= F_TP;
	}
	s->flags &= (uint8_t)~(F_R0 | F_R1);
}

/* ── Ends ──────────────────────────────────────────────────────────────── */

/* A session ends other than by a close (12.1.9, 12.1.10): the terminal
 * notice (counter 0xFFFFFFFF, refused 0, the session's T code, effective
 * tick the last tick latched) is its last message. The slot's other queued
 * pages go first (R73), then the keys; the slot stays TERMINAL until the
 * notice's last copy is out. (The model's _terminal.) */
static void terminal(uint8_t i, uint8_t reason)
{
	struct sess *s = &ss[i];
	uint32_t next = 0u, first = 0u;
	uint16_t ep = 0u;
	unsigned int key;
	uint8_t code;
	int rc;

	key = plock();
	port->last_latch(&next, &ep, &first, port->user);
	code = s->t;
	s->st = RADIANT_SEC_PROV_SESS_TERMINAL;
	s->pend = 0u;
	s->ng = 0u;
	sessions_open_update();
	punlock(key);

	rc = tch_page(s->reply[0], i, next - 1u, code, 0u, reason, COUNTER_TERMINAL);
	(void)radiant_sec_prov_slot_end(i);
	radiant_sec_prov_page_purge(i);
	s->nreply = 0u;
	s->flags = 0u;
	if (rc == RADIANT_SEC_OK) {
		/* Queued now; a full queue is retried by the poll. */
		s->flags = (radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, s->reply[0],
							RADIANT_SEC_PROV_NOTICE_COPIES) ==
			    RADIANT_SEC_OK) ? F_TERM_OUT : F_TERM;
	} else {
		/* No key to MAC with (cannot happen for a live session): the
		 * slot frees with nothing sent, as at a reboot. */
		radiant_sec_prov_slot_terminal_sent(i);
		key = plock();
		sess_clear(s);
		punlock(key);
	}
}

/* The core freed the slot behind the session's back (a close whose two
 * signatures both failed, a reset): forget it. */
static void reconcile(uint8_t i)
{
	struct sess *s = &ss[i];
	enum radiant_sec_prov_slot_state cs = radiant_sec_prov_slot_state(i);
	bool stale;
	unsigned int key;

	switch (s->st) {
	case RADIANT_SEC_PROV_SESS_OPENING:
		stale = cs != RADIANT_SEC_PROV_SLOT_OPENING && cs != RADIANT_SEC_PROV_SLOT_OPEN;
		break;
	case RADIANT_SEC_PROV_SESS_OPEN:
		stale = cs != RADIANT_SEC_PROV_SLOT_OPEN;
		break;
	case RADIANT_SEC_PROV_SESS_HELD:
		stale = cs != RADIANT_SEC_PROV_SLOT_HELD && cs != RADIANT_SEC_PROV_SLOT_CLOSING;
		break;
	case RADIANT_SEC_PROV_SESS_TERMINAL:
		stale = cs != RADIANT_SEC_PROV_SLOT_TERMINAL;
		break;
	default:
		/* No session, but the core holds a signed slot (the session
		 * layer re-attached without the core reset beside it): end it as
		 * at a reboot, with nothing sent, so no slot outlives its
		 * session. */
		if (cs == RADIANT_SEC_PROV_SLOT_OPEN ||
		    (cs == RADIANT_SEC_PROV_SLOT_OPENING && radiant_sec_prov_slot_k_d2v(i) != NULL)) {
			(void)radiant_sec_prov_slot_end(i);
			radiant_sec_prov_page_purge(i);
			radiant_sec_prov_slot_terminal_sent(i);
		}
		stale = false;
		break;
	}
	if (stale) {
		key = plock();
		sess_clear(s);
		sessions_open_update();
		punlock(key);
	}
}

void radiant_sec_prov_session_poll(uint32_t now_ms)
{
	(void)now_ms;
	if (port == NULL) {
		return;
	}
	radiant_sec_prov_session_hint = 0u;
	for (uint8_t i = 0u; i < NSLOT; i++) {
		struct sess *s = &ss[i];

		reconcile(i);
		drain(i);
		if (live(s)) {
			/* 12.1.10: 300 s idle (since the last accepted control
			 * frame or the open), 8 h from the open; whichever
			 * deadline comes first names the reason (the model's
			 * _deadline). */
			uint32_t now = (uint32_t)now_counts();
			int64_t rem_idle = (int64_t)IDLE_COUNTS - (uint32_t)(now - s->last_at);
			int64_t rem_life = (int64_t)LIFE_COUNTS - (uint32_t)(now - s->open_at);

			if (rem_life <= rem_idle) {
				if (rem_life <= 0) {
					terminal(i, RADIANT_SEC_PROV_END_LIFETIME);
				}
			} else if (rem_idle <= 0) {
				terminal(i, RADIANT_SEC_PROV_END_IDLE);
			}
		}
		if (s->st == RADIANT_SEC_PROV_SESS_OPEN || s->st == RADIANT_SEC_PROV_SESS_HELD) {
			replies_post(i);
		}
		if (s->st == RADIANT_SEC_PROV_SESS_OPEN && (s->flags & F_START) != 0u) {
			/* The start notice found the queue full: again, since the
			 * slot's checkpoints wait for it (R58). */
			if (radiant_sec_prov_start_notice_post(i, s->reply[1],
							       RADIANT_SEC_PROV_NOTICE_COPIES) !=
			    RADIANT_SEC_EAGAIN) {
				s->flags &= (uint8_t)~F_START;
			}
		}
		if (s->st == RADIANT_SEC_PROV_SESS_TERMINAL) {
			if ((s->flags & F_TERM) != 0u &&
			    radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, s->reply[0],
						       RADIANT_SEC_PROV_NOTICE_COPIES) ==
				    RADIANT_SEC_OK) {
				s->flags = F_TERM_OUT;
			}
			if ((s->flags & F_TERM_OUT) != 0u && radiant_sec_prov_page_queued(i) == 0u) {
				/* Its last copy is out: the slot is free (12.1.10). The
				 * core call stays outside the glue's spinlock. */
				unsigned int key;

				radiant_sec_prov_slot_terminal_sent(i);
				key = plock();
				sess_clear(s);
				punlock(key);
			}
		}
	}
}

/* ── The opening statement and its first pass ──────────────────────────── */

void radiant_sec_prov_session_signed(uint32_t now_ms, uint8_t slot,
				     const uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES],
				     uint8_t t_code)
{
	struct sess *s;
	uint32_t next = 0u, first = 0u;
	uint16_t ep = 0u;
	uint32_t now;
	unsigned int key;

	(void)now_ms;
	if (port == NULL || slot >= NSLOT || man == NULL) {
		return;
	}
	s = &ss[slot];
	now = (uint32_t)now_counts();
	key = plock();
	sess_clear(s);
	s->st = RADIANT_SEC_PROV_SESS_OPENING;
	s->t = t_code;
	s->epoch_seen = (uint16_t)(man[RADIANT_SEC_PROV_MAN_EPOCH] |
				   (man[RADIANT_SEC_PROV_MAN_EPOCH + 1u] << 8));
	/* The idle timer and the lifetime run from the signing (R70). */
	s->last_at = now;
	s->open_at = now;
	/* R72: vouch since open and the dev_norm range start from the fold of
	 * this manifest's tick on, read in this api_lock hold. */
	if (!port->statement_hist(&s->h, port->user)) {
		/* No fold from the port: the opening manifest's own state. */
		s->h.vouch = 0u;
		s->h.dn_low = -128;
		s->h.dn_high = -128;
		s->h.dn_unavailable = false;
		fold(&s->h, man[RADIANT_SEC_PROV_MAN_VOUCH], (int8_t)man[RADIANT_SEC_PROV_MAN_DEV_NORM]);
	}
	/* A boundary latched while the statement was being signed, with an
	 * epoch the manifest does not carry: the session exists from the
	 * signing, so it sees that epoch as new (R67). */
	port->last_latch(&next, &ep, &first, port->user);
	if (ep != s->epoch_seen) {
		s->epoch_seen = ep;
		s->ns_eff = first;
		s->ns_epoch = ep;
		s->pend = PEND_NS;
		radiant_sec_prov_session_hint = 1u;
		radiant_sec_prov_tx_hint = 1u;
	}
	sessions_open_update();
	punlock(key);
}

void radiant_sec_prov_session_slot_open(uint32_t now_ms, uint8_t slot)
{
	struct sess *s;
	uint32_t next = 0u, first = 0u, ft;
	uint16_t ep = 0u;
	uint8_t step;
	unsigned int key;

	(void)now_ms;
	if (port == NULL || slot >= NSLOT || ss[slot].st != RADIANT_SEC_PROV_SESS_OPENING) {
		return;
	}
	s = &ss[slot];
	/* The start notice's effective tick is the first checkpoint's: the
	 * first boundary of the session's T not yet latched (the model's
	 * first_pass_done). */
	key = plock();
	port->last_latch(&next, &ep, &first, port->user);
	step = (uint8_t)(1u << s->t);
	ft = (next + step - 1u) & ~(uint32_t)(step - 1u);
	s->first_tick = ft;
	s->st = RADIANT_SEC_PROV_SESS_OPEN;
	punlock(key);

	if (tch_page(s->reply[1], slot, ft, s->t, 0u, RADIANT_SEC_PROV_END_NONE, 0u) !=
	    RADIANT_SEC_OK) {
		return;
	}
	/* Through its own entry point, never page_post (R58); the slot's
	 * checkpoints wait for its first copy. */
	if (radiant_sec_prov_start_notice_post(slot, s->reply[1],
					       RADIANT_SEC_PROV_NOTICE_COPIES) ==
	    RADIANT_SEC_EAGAIN) {
		s->flags |= F_START;
	}
}

void radiant_sec_prov_session_close_expired(uint8_t slot, uint32_t expiry_ms)
{
	unsigned int key;

	(void)expiry_ms;
	if (port == NULL || slot >= NSLOT || ss[slot].st != RADIANT_SEC_PROV_SESS_HELD) {
		return;
	}
	/* The core freed the slot and dropped its queued pages (R73). */
	key = plock();
	sess_clear(&ss[slot]);
	punlock(key);
}

/* ── Session control (12.1.10) ─────────────────────────────────────────── */

bool radiant_sec_prov_session_is_duplicate(uint8_t slot,
					   const uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES])
{
	/* Rule 3, keyless: the carried content - slot, sub-op, T code, counter
	 * bits and tag, the five payload bytes - equals the last accepted
	 * frame's; the transfer id is not content (R63). */
	return port != NULL && slot < NSLOT && frame != NULL &&
	       (ss[slot].flags & F_ACCEPTED) != 0u &&
	       memcmp(frame + 3, ss[slot].last_ctl, sizeof(ss[slot].last_ctl)) == 0;
}

/* One CMAC for the one candidate (rule 2); T_code is in the MAC for every
 * sub-op. */
static bool verify(const struct radiant_sec_key *k, const uint8_t *f, uint8_t slot,
		   uint8_t sub_op, uint8_t t_code, uint32_t n)
{
	uint8_t tag[RADIANT_SEC_BLOCK_BYTES];
	bool ok;

	ok = k != NULL &&
	     radiant_sec_prov_mac_control(k, sub_op, slot, t_code, n, tag) == RADIANT_SEC_OK &&
	     radiant_sec_ct_equal(tag, f + 4, 4u);
	radiant_sec_wipe(tag, sizeof(tag));
	return ok;
}

/* Rule 3: no MAC, no counter change, no charge, no idle reset; the stored
 * reply again, one charge to the slot's re-sent reply limit (12.3.10). */
static void duplicate(uint32_t now_ms, uint8_t i)
{
	struct sess *s = &ss[i];

	if (s->nreply != 0u) {
		(void)radiant_sec_prov_dup_reply_post(now_ms, i,
						      (const uint8_t (*)[RADIANT_SEC_PROV_PAGE_BYTES])
							      s->reply,
						      s->nreply, 1u);
	}
}

/* Rule 4: a failed verification counts against F_dev; at the cap the slot
 * ends with a terminal notice, end_reason 1. */
static void fail(uint8_t i)
{
	struct sess *s = &ss[i];

	if (s->fails < 0xFFu) {
		s->fails++;
	}
	if (s->fails >= CONFIG_RADIANT_SEC_PROVENANCE_F_DEV) {
		terminal(i, RADIANT_SEC_PROV_END_F_DEV);
	}
}

static void keepalive(uint8_t i, uint32_t n, uint64_t now)
{
	struct sess *s = &ss[i];

	reply_new(i);
	if (echo_page(s->reply[0], i, n, device_time_of(now)) == RADIANT_SEC_OK) {
		s->nreply = 1u;
		s->flags |= F_R0;
		replies_post(i);
	}
}

/* Set T (12.1.10; R61, R64, R65; the model's _set_t). Granted exactly - r
 * at or above the floor, and the other sessions' load plus this one at r
 * within the budget - or refused. A grant takes effect at the first
 * boundary of code r after the request and replaces only the grants whose
 * effective tick has not been reached. A refusal names the latest grant's
 * code, with that grant's own effective tick while it is pending, else the
 * first boundary of that code after the request. */
static void set_t(uint8_t i, uint8_t r, uint32_t n, uint64_t now)
{
	struct sess *s = &ss[i];
	uint32_t now_tick = (uint32_t)(now >> (port->one_second_ticks ? 15u : 16u));
	uint8_t floor_t = 0u, budget = 0u;
	uint32_t load = 0u, eff;
	uint8_t code, refused, keep;
	unsigned int key;

	radiant_sec_prov_serve_params(&floor_t, &budget);
	key = plock();
	for (uint8_t j = 0u; j < NSLOT; j++) {
		if (j != i && live(&ss[j])) {
			load += load16(min_code(&ss[j]));
		}
	}
	/* The reached grants stay; the pending one is replaced. */
	keep = 0u;
	while (keep < s->ng && tick_ge(now_tick, s->g_tick[keep])) {
		keep++;
	}
	if (r >= floor_t && load + load16(r) <= budget && keep < GRANTS) {
		code = r;
		refused = 0u;
		eff = next_grid(now_tick, r);
		s->ng = keep;
		s->g_tick[s->ng] = eff;
		s->g_code[s->ng] = r;
		s->ng++;
	} else {
		code = latest_code(s);
		refused = 1u;
		if (s->ng != 0u && !tick_ge(now_tick, s->g_tick[s->ng - 1u])) {
			eff = s->g_tick[s->ng - 1u];
		} else {
			eff = next_grid(now_tick, code);
		}
	}
	keep = min_code(s);
	punlock(key);

	(void)radiant_sec_prov_slot_set_t(i, keep);
	reply_new(i);
	if (tch_page(s->reply[0], i, eff, code, refused, RADIANT_SEC_PROV_END_NONE, n) ==
	    RADIANT_SEC_OK) {
		s->nreply = 1u;
		/* The newest T-change notice replaces one still waiting (R144). */
		s->flags = (uint8_t)((s->flags & ~F_TP) | F_R0);
		replies_post(i);
	}
}

/* Rule 5 and 12.1.8 "Close" (the model's _close): latch every crossed
 * boundary with no wait, take device time and E(X) at acceptance, end the
 * session, answer with the echo and the final page, sign the close over
 * the state in effect at acceptance, and hold it. The close's own latch
 * raises no checkpoint and no state notice for this session (R71): it
 * stops being live before the latch. Only K_v2d, n_last, the stored
 * replies and the failure count stay (rule 7). */
static void close_session(uint8_t i, uint32_t n, uint32_t now_ms)
{
	struct sess *s = &ss[i];
	uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES];
	uint8_t tail[RADIANT_SEC_PROV_CLOSE_TAIL_BYTES];
	const struct radiant_sec_key *k = radiant_sec_prov_slot_k_d2v(i);
	uint8_t tag[RADIANT_SEC_BLOCK_BYTES];
	uint32_t dt = 0u, acc = 0u;
	uint16_t epoch = 0u;
	unsigned int key;
	int rc;

	/* A boundary latched before acceptance keeps its pages: the latch work
	 * still pending is finished first (the model queues it at the latch). */
	drain(i);
	reply_new(i);
	key = plock();
	s->st = RADIANT_SEC_PROV_SESS_HELD;
	s->pend = 0u;
	s->ng = 0u;   /* grants not yet applied are cancelled (R80) */
	rc = port->close_latch(man, &dt, &acc, port->user);
	tail[0] = (uint8_t)(i & 1u);
	tail[1] = (uint8_t)dt;
	tail[2] = (uint8_t)(dt >> 8);
	tail[3] = (uint8_t)(dt >> 16);
	tail[4] = (uint8_t)(dt >> 24);
	tail[5] = (uint8_t)s->h.dn_low;
	tail[6] = (uint8_t)s->h.dn_high;
	tail[7] = s->h.dn_unavailable ? 1u : 0u;
	tail[8] = s->h.vouch;
	sessions_open_update();
	punlock(key);

	if (rc == 0) {
		/* The manifest is written only by a close latch that succeeded. */
		epoch = (uint16_t)(man[RADIANT_SEC_PROV_MAN_EPOCH] |
				   (man[RADIANT_SEC_PROV_MAN_EPOCH + 1u] << 8));
		rc = echo_page(s->reply[0], i, n, dt);
	}
	if (rc == RADIANT_SEC_OK) {
		rc = radiant_sec_prov_mac_final(k, i, n, dt, acc, epoch, tag);
	}
	if (rc == RADIANT_SEC_OK) {
		notice_page(s->reply[1], i, NOTICE_FINAL,
			    ((uint32_t)(epoch & 0x0Fu) << 16) | (acc & 0xFFFFu), tag);
		/* Refused (EINVAL) for a manifest failing the class or sibling
		 * check, a device fault: nothing is signed and K_d2v is kept,
		 * so the slot ends below with a terminal notice. */
		rc = radiant_sec_prov_close_accept(now_ms, i, man, tail);
	}
	radiant_sec_wipe(tag, sizeof(tag));
	radiant_sec_wipe(man, sizeof(man));
	if (rc != RADIANT_SEC_OK) {
		/* Fail closed: a session whose close cannot be signed ends with
		 * a terminal notice, end_reason 1 ("verification denied"),
		 * never left open (the core's close_accept contract). */
		key = plock();
		s->st = RADIANT_SEC_PROV_SESS_OPEN;
		punlock(key);
		terminal(i, RADIANT_SEC_PROV_END_F_DEV);
		return;
	}
	s->nreply = 2u;
	s->flags |= F_R0 | F_R1;
	replies_post(i);
}

/* Rules 6 and 7 for a slot whose close is held (R62, R68): only the exact
 * duplicate of the close and a close frame carrying the release's counter
 * bits - the close's counter plus one, no window - are evaluated; every
 * other frame is dropped before any MAC, with no reply and no charge. */
static void held(uint32_t now_ms, uint8_t i, const uint8_t *f, uint8_t sub_op, uint8_t t_code)
{
	struct sess *s = &ss[i];
	const struct radiant_sec_key *k = radiant_sec_prov_slot_k_v2d(i);
	uint32_t n = s->n_last + 1u;
	unsigned int key;

	if (radiant_sec_prov_session_is_duplicate(i, f)) {
		duplicate(now_ms, i);
		return;
	}
	if (k == NULL || sub_op != SUB_CLOSE || (f[3] & K_C_MASK) != (n & K_C_MASK) ||
	    n >= COUNTER_TERMINAL) {
		return;
	}
	if (!verify(k, f, i, sub_op, t_code, n)) {
		if (s->fails < 0xFFu) {
			s->fails++;
		}
		if (s->fails >= CONFIG_RADIANT_SEC_PROVENANCE_F_DEV) {
			/* R68: the close stays held, K_v2d goes; duplicates of
			 * the close are still answered from the stored replies. */
			(void)radiant_sec_prov_slot_drop_v2d(i);
		}
		return;
	}
	/* The release: the held close and the slot's queued pages go (R73). */
	(void)radiant_sec_prov_slot_release(i);
	key = plock();
	sess_clear(s);
	punlock(key);
}

bool radiant_sec_prov_session_ctl(uint32_t now_ms, uint8_t slot,
				  enum radiant_sec_prov_slot_state st,
				  const uint8_t f[RADIANT_SEC_PROV_PAGE_BYTES])
{
	struct sess *s;
	uint8_t sub_op, t_code;
	uint32_t n;
	uint64_t now;

	if (port == NULL || slot >= NSLOT || f == NULL) {
		return false;
	}
	s = &ss[slot];
	sub_op = (f[3] >> 5) & 0x03u;
	t_code = (f[3] >> 3) & 0x03u;
	if (sub_op == SUB_SPARE) {
		/* The spare sub-op: dropped before any MAC, with no reply and no
		 * charge (12.1.10), here as well as in the core. */
		return false;
	}
	if (st == RADIANT_SEC_PROV_SLOT_HELD && s->st == RADIANT_SEC_PROV_SESS_HELD) {
		held(now_ms, slot, f, sub_op, t_code);
		return true;
	}
	if (st != RADIANT_SEC_PROV_SLOT_OPEN || s->st != RADIANT_SEC_PROV_SESS_OPEN) {
		return false;                                  /* rule 6 */
	}
	if (radiant_sec_prov_session_is_duplicate(slot, f)) {
		duplicate(now_ms, slot);
		return true;
	}
	/* Rule 2: the smallest n > n_last with n mod 8 == the carried bits,
	 * always within n_last + 8 for three bits; a candidate of 0xFFFFFFFF
	 * or above is never evaluated (R69). */
	n = s->n_last + 1u + ((uint32_t)((f[3] & K_C_MASK) - (s->n_last + 1u)) & K_C_MASK);
	if (n < s->n_last || n - s->n_last > WINDOW || n >= COUNTER_TERMINAL) {
		return true;
	}
	if (!verify(radiant_sec_prov_slot_k_v2d(slot), f, slot, sub_op, t_code, n)) {
		fail(slot);
		return true;
	}
	now = now_counts();
	s->n_last = n;
	s->flags |= F_ACCEPTED;
	memcpy(s->last_ctl, f + 3, sizeof(s->last_ctl));
	s->last_at = (uint32_t)now;
	switch (sub_op) {
	case SUB_KEEPALIVE:
		keepalive(slot, n, now);
		break;
	case SUB_SET_T:
		set_t(slot, t_code, n, now);
		break;
	default:
		close_session(slot, n, now_ms);
		break;
	}
	return true;
}

/* ── Introspection ─────────────────────────────────────────────────────── */

bool radiant_sec_prov_session_info(uint8_t slot, struct radiant_sec_prov_session_info *out)
{
	const struct sess *s;
	unsigned int key;

	if (slot >= NSLOT || out == NULL || port == NULL) {
		return false;
	}
	s = &ss[slot];
	key = plock();
	out->state = (enum radiant_sec_prov_sess_state)s->st;
	out->n_last = s->n_last;
	out->fails = s->fails;
	out->t_code = s->t;
	out->latest_t = latest_code(s);
	out->grants = s->ng;
	out->first_tick = s->first_tick;
	out->hist = s->h;
	punlock(key);
	return true;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
bool radiant_sec_prov_session_ble_checkpoint_pop(
	uint8_t out[RADIANT_SEC_PROV_BLE_CHECKPOINT_BYTES])
{
	if (out == NULL) {
		return false;
	}
	for (uint8_t i = 0u; i < NSLOT; i++) {
		if (ble_ck_pending[i]) {
			memcpy(out, ble_ck[i], RADIANT_SEC_PROV_BLE_CHECKPOINT_BYTES);
			memset(ble_ck[i], 0, sizeof(ble_ck[i]));
			ble_ck_pending[i] = false;
			return true;
		}
	}
	return false;
}
#endif

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */
