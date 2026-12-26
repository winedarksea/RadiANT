/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_glue.c - see eq_glue.h.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md);
 * no ANT+ document was read for it.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_auth.h>

#include "eq_glue.h"

uint16_t eq_glue_period(uint32_t observer_period, bool *grid)
{
	bool g = observer_period == RADIANT_ACT_PERIOD_STANDBY;

	if (grid != NULL) {
		*grid = g;
	}
	if (g) {
		return RADIANT_ACT_PERIOD_AWAKE;
	}
	if (observer_period < RADIANT_ACT_PERIOD_AWAKE || observer_period > 65535u) {
		return 8192u; /* the fan's 4 Hz: no kind declares outside the range */
	}
	return (uint16_t)observer_period;
}

void eq_glue_config(const struct eq_kind *k, struct radiant_act_config *cfg)
{
	radiant_act_config_defaults(cfg, k->kind);
	if (k->device_type != 0u) {
		cfg->device_type = k->device_type;
	}
	if (k->configure != NULL) {
		k->configure(cfg);
	}
#if defined(CONFIG_RADIANT_BLE_ECOMP_L4_ALL)
	eq_glue_ble_level(cfg, true);
#endif
}

void eq_glue_ble_level(struct radiant_act_config *cfg, bool l4_all)
{
	if (l4_all) {
		cfg->ble_level4 = true;
	}
}

void eq_glue_ble_down(struct eq_glue *g)
{
	g->core.cfg.has_ble = false;
}

int eq_glue_init(struct eq_glue *g, const struct eq_kind *k,
		 const struct radiant_act_config *cfg,
		 const struct radiant_act_io *io, int64_t now)
{
	int rc;

	memset(g, 0, sizeof(*g));
	g->kind = k;
	rc = radiant_act_core_init(&g->core, cfg, k->ops, k->state, io, now);
	if (rc != 0) {
		return rc;
	}
	g->period = eq_glue_period(radiant_act_observer_period(&g->core), &g->grid);
	g->every = 1u;
	g->thin = EQ_GRID_EVERY;
	g->relayed_slot = 0xFFu;
	return 0;
}

/* A tagged answer the kind carries another way (relayed_slot). */
static bool relayed(const struct eq_glue *g, const struct radiant_act_tx *tx)
{
	return g->relayed_slot != 0xFFu && tx->npackets == 2u &&
	       tx->tagged_to == g->relayed_slot;
}

static void note(struct eq_glue *g, const struct radiant_act_tx *tx)
{
	g->n.messages++;
	if (tx->npackets == 2u) {
		g->n.tagged++;
	}
}

#define SLOT_US ((int64_t)RADIANT_ACT_PERIOD_AWAKE * 1000000 / 32768)

/* A slot went by: which one of the standby cycle, and the divisor after
 * which the cycle's kept slot comes. The slot after this one is staged
 * already, g->every slots on, and a larger divisor counts from there. */
static void count_slot(struct eq_glue *g, int64_t now)
{
	int64_t us = now * 1000;
	int64_t n = 0;

	if (g->slot_us != 0) {
		n = (us - g->slot_us + SLOT_US / 2) / SLOT_US;
		/* an event can be late (a burst's end): follow slowly */
		g->slot_us += n * SLOT_US;
		g->slot_us += (us - g->slot_us) / 8;
	} else {
		g->slot_us = us;
	}
	g->phase = (uint8_t)((g->phase + n) % EQ_GRID_EVERY);
	if (g->refused >= EQ_GLUE_REFUSED) {
		g->phase = 0u; /* thinned() */
	}
	g->refused = 0u;
	g->thin = (uint8_t)(EQ_GRID_EVERY -
			    (g->phase + g->every) % EQ_GRID_EVERY);
	g->slot_t = now;
	g->due_us = g->slot_us + g->every * SLOT_US;
	g->pull_in = false;
}

/* The divisor while thinned. A slot that Bluetooth has the radio for is refused
 * without an event, and the next one is a divisor on: without a slot to count from,
 * the same divisor could meet Bluetooth's events each time. So a divisor that leads
 * to the kept slot (18 slots are 5 x 30 ms) counts once. And when EQ_GLUE_REFUSED kept
 * slots in a row did not go out (30 slots are 5 x 50 ms, less 61 us), the first slot
 * that does is the kept one from then on. Not a beacon beside the kept slot before
 * that: an observer that searches would stay at its place, where no other comes. */
static uint8_t thinned(struct eq_glue *g)
{
	if (g->every == 1u && g->core.now != g->slot_t) {
		return 1u; /* count from a slot that went out just now */
	}
	if (!g->pull_in && g->core.now * 1000 > g->due_us + SLOT_US) {
		g->refused += g->thin == EQ_GRID_EVERY;
		g->pull_in = g->refused >= EQ_GLUE_REFUSED;
		g->due_us += g->thin * SLOT_US;
		g->thin = EQ_GRID_EVERY;
	}
	return g->pull_in ? 1u : g->thin;
}

bool eq_glue_kept(struct eq_glue *g, int64_t now)
{
	count_slot(g, now);
	return g->phase == 0u;
}

bool eq_glue_slot(struct eq_glue *g, int64_t now, struct radiant_act_tx *tx)
{
	bool have = false;

	if (!g->grid) {
		radiant_act_radiant_message(&g->core, now, tx);
		g->n.slots++;
		if (relayed(g, tx)) {
			return false;
		}
		note(g, tx);
		return true;
	}
	if (g->coordinator_elsewhere) {
		count_slot(g, now);
	}
	/* A thinned radio slot stands for EQ_GRID_EVERY core slots: run them
	 * all, so the core's own count of the grid stays whole, and send the
	 * newest payload (in standby exactly one of them has one). */
	for (uint8_t i = 0; i < g->every; i++) {
		struct radiant_act_tx one;

		radiant_act_radiant_slot(&g->core, now, &one);
		g->n.slots++;
		if (one.npackets == 0u) {
			g->n.left_out++;
			continue;
		}
		if (relayed(g, &one)) {
			continue;
		}
		*tx = one;
		have = true;
	}
	if (have) {
		note(g, tx);
	}
	return have;
}

void eq_glue_loaded(struct eq_glue *g, int64_t now, const uint8_t page[8])
{
	g->late_have = page != NULL;
	g->late_t = now;
	if (page != NULL) {
		memcpy(g->late, page, sizeof(g->late));
	}
}

bool eq_glue_late(struct eq_glue *g, int64_t now, uint8_t page[8])
{
	if (!g->late_have || g->every > 1u || now - g->late_t < EQ_GLUE_LATE_MS) {
		return false;
	}
	g->late_t = now;
	memcpy(page, g->late, sizeof(g->late));
	return true;
}

bool eq_glue_tagged_failed(struct eq_glue *g, const struct radiant_act_tx *tx)
{
	if (!radiant_act_tagged_failed(&g->core, tx)) {
		return false;
	}
	g->n.resent++;
	return true;
}

/* A coordinator talks to this component on the coordinator's channel, and
 * nothing needs this one now. */
static bool own_beacon_idle(const struct eq_glue *g)
{
	if (!g->coordinator_elsewhere || g->core.now < g->own_until ||
	    (radiant_act_pairing_busy(&g->core) &&
	     g->core.now - g->room_t < EQ_GLUE_SILENT_MS)) {
		return false;
	}
	if (g->followed_lent) {
		return true;
	}
	for (uint8_t i = 0; i < g->core.cfg.table_size; i++) {
		const struct radiant_act_slot *s = &g->core.slots[i];

		if (s->used && s->transport == RADIANT_ACT_TRANSPORT_RADIANT &&
		    s->role == RADIANT_ACT_ROLE_COORDINATOR) {
			return true;
		}
	}
	return false;
}

/* A controller over RadiANT that is paired and not done: its slot is not
 * confirmed, or has no role of its own yet. */
static bool joins(const struct eq_glue *g)
{
	for (uint8_t i = 0; i < g->core.cfg.table_size; i++) {
		const struct radiant_act_slot *s = &g->core.slots[i];

		if (s->used && s->transport == RADIANT_ACT_TRANSPORT_RADIANT &&
		    (s->pending || s->role == RADIANT_ACT_ROLE_CONFIG_APP)) {
			return true;
		}
	}
	return false;
}

/* Nobody is there that joins: the own channel has nothing to wait for. */
static void join_over(struct eq_glue *g, int64_t now)
{
	g->own_until = now;
	g->joining = false;
}

bool eq_glue_silent_window(struct eq_glue *g, int64_t now)
{
	struct radiant_act_core *c = &g->core;
	const struct radiant_act_s28 *s = &c->s28;
	int64_t last;

	/* last_t: a part of a key set that was new. It may be of a window before */
	last = s->last_t > g->group_t ? s->last_t : g->group_t;
	if (!g->coordinator_elsewhere || c->window != RADIANT_ACT_WINDOW_APP ||
	    s->win != RADIANT_ACT_WIN_TAKING || s->complete ||
	    last <= c->window_until - RADIANT_ACT_WINDOW_MS ||
	    now - last < EQ_GLUE_SILENT_MS) {
		return false;
	}
	c->window_until = now;
	radiant_act_advance(c, now);
	join_over(g, now);
	return true;
}

/* The window has no room for who it is open for, and has had none for a while. */
static bool full_window(struct eq_glue *g)
{
	const struct radiant_act_core *c = &g->core;

	if (!g->coordinator_elsewhere || c->window != RADIANT_ACT_WINDOW_APP ||
	    c->s28.win != RADIANT_ACT_WIN_TAKING || c->s28.held_mask != 0u ||
	    c->s28.complete ||
	    radiant_act_room_for(c, RADIANT_ACT_ROLE_CONFIG_APP) != 0u) {
		g->room_t = c->now;
	}
	return c->now - g->room_t >= EQ_GLUE_SILENT_MS;
}

/* `t`, or as long as a controller that is no coordinator needs this channel. */
static int64_t or_other(struct eq_glue *g, int64_t t)
{
	const struct radiant_act_slot *s = radiant_act_slot_of(&g->core, g->other_slot);

	return s != NULL && s->role != RADIANT_ACT_ROLE_COORDINATOR && g->other_until > t
		       ? g->other_until : t;
}

void eq_glue_tagged_done(struct eq_glue *g, int64_t now, const struct radiant_act_tx *tx)
{
	const struct radiant_act_slot *s = radiant_act_slot_of(&g->core, tx->tagged_to);

	if (!g->coordinator_elsewhere || tx->npackets != 2u ||
	    (s != NULL && s->role != RADIANT_ACT_ROLE_COORDINATOR) ||
	    (s == NULL && g->joining && joins(g))) {        /* another one joins */
		return;
	}
	if (g->own_until > now + EQ_GLUE_STEP_MS) {
		g->own_until = or_other(g, now + EQ_GLUE_STEP_MS);
	}
	g->joining = false;
}

uint8_t eq_glue_every(struct eq_glue *g)
{
	if (full_window(g)) {
		if (g->joining) {
			join_over(g, g->core.now);
		}
	} else if (radiant_act_pairing_busy(&g->core)) {
		/* the controller just paired goes on here: it confirms its
		 * slot and sets its role */
		g->own_until = g->core.now + EQ_GLUE_JOIN_MS;
		g->joining = true;
		g->join_t = g->core.now;
	} else if (g->joining && !joins(g)) {
		eq_glue_joined(g, g->core.now);
	} else if (g->joining && g->core.now - g->join_t >= EQ_GLUE_SILENT_MS) {
		join_over(g, g->core.now);
	}
	if (!g->grid ||
	    (!radiant_act_standby(&g->core) && !own_beacon_idle(g))) {
		return 1u;
	}
	if (g->core.now < g->fast_until) {
		return 1u;
	}
	if (!g->coordinator_elsewhere && !g->keeps_slot) {
		return EQ_GRID_EVERY;
	}
	return thinned(g);
}

int eq_glue_forget(struct eq_glue *g, int64_t now, bool resume)
{
	int rc;

	if (!resume && radiant_act_forget_refused(&g->core, now)) {
		return -EBUSY;
	}
	rc = radiant_act_forget_all(&g->core, now, resume);
	if (rc != 0 && !resume) {
		return rc;
	}
	g->burst_n = 0u;
	g->relayed_slot = 0xFFu;
	g->followed_lent = false;
	g->own_until = 0;
	g->fast_until = 0;
	g->joining = false;
	g->other_until = 0;
	g->group_t = 0;
	return rc;
}

void eq_glue_joined(struct eq_glue *g, int64_t now)
{
	if (g->joining) {
		/* its last answer may have to go out again */
		g->own_until = now + EQ_GLUE_OWN_MS;
	}
	g->joining = false;
}

void eq_glue_pull_in(struct eq_glue *g)
{
	g->pull_in = g->coordinator_elsewhere;
}

void eq_glue_step_away(struct eq_glue *g)
{
	g->phase = (uint8_t)((g->phase + EQ_GLUE_ASIDE_SLOTS) % EQ_GRID_EVERY);
}

void eq_glue_step_aside(struct eq_glue *g, int64_t now)
{
	const int64_t cycle = EQ_GRID_EVERY * SLOT_US;
	int64_t since; /* a kept slot, 0 to a cycle */

	if (!g->coordinator_elsewhere || g->slot_us == 0) {
		return;
	}
	since = (now * 1000 - g->slot_us + g->phase * SLOT_US) % cycle;
	if (since < 0) {
		since += cycle;
	}
	if (since < EQ_GLUE_ASIDE_MS * 1000 ||
	    since > cycle - EQ_GLUE_ASIDE_MS * 1000) {
		eq_glue_step_away(g);
	}
}

void eq_glue_set_every(struct eq_glue *g, uint8_t every)
{
	g->every = every == 0u ? 1u : every;
}

#if defined(CONFIG_EQUIPMENT_BATTERY)
bool eq_glue_battery(struct eq_glue *g, int percent)
{
	if (percent == -ENOTSUP) {
		return false; /* no battery source: the core keeps its own */
	}
	if (percent < 0 || percent > 100) {
		/* the reading is lost while the component runs (owner ruling
		 * 2026-12-19, actuator 12.13): it keeps working, and reports a
		 * low battery with the reason on page 53 */
		radiant_act_battery_unavailable(&g->core);
		return false;
	}
	radiant_act_set_battery(&g->core, (uint8_t)percent);
	return true;
}
#endif

/* A command came on this component's own channel and ran. */
static void own_command(struct eq_glue *g, const struct radiant_act_proc *p,
			int64_t now)
{
	const struct radiant_act_slot *s;

	if (g->own_until < now + EQ_GLUE_OWN_MS) {
		g->own_until = now + EQ_GLUE_OWN_MS;
	}
	g->join_t = now;
	s = radiant_act_slot_of(&g->core, p->slot);
	if (s == NULL || s->role == RADIANT_ACT_ROLE_COORDINATOR) {
		g->group_t = now;
	}
	if (s != NULL && s->role != RADIANT_ACT_ROLE_COORDINATOR) {
		g->other_slot = p->slot;        /* while it has that role */
		g->other_until = now + EQ_GLUE_OWN_MS;
	}
	if (s == NULL && g->coordinator_elsewhere && !g->joining) {
		g->own_until = or_other(g, now + EQ_GLUE_GONE_MS);
	}
	g->n.rx_ran++;
	if (p->slot == g->relayed_slot) {
		/* its controller listens here now, for this answer too */
		g->relayed_slot = 0xFFu;
	}
}

struct radiant_act_proc *eq_glue_burst(struct eq_glue *g, int64_t now,
				       uint8_t seq, bool last,
				       const uint8_t data[8])
{
	struct radiant_act_proc *p = NULL;

	/* The packet's place comes from its sequence number: 0 the start, then
	 * 1, 2, 3, 1, 2, 3, ... (the ANT burst sequence wraps 3 -> 1). A
	 * packet whose number is not the one after the last is out of order or
	 * a lost one in between: the burst is broken and dropped here, before
	 * the core spends a tag check on bytes in the wrong order. */
	if (seq == 0u) {
		if (g->burst_n != 0u && g->burst_n != 0xFFu) {
			g->n.rx_broken++; /* a new burst before the last ended */
		}
		g->burst_n = 0u;
	} else if (g->burst_n == 0u || g->burst_n >= 3u || seq != g->burst_n) {
		/* A continuation with no start, out of order, or past three
		 * packets: drop until the next start. */
		if (g->burst_n != 0xFFu) {
			g->n.rx_broken++;
		}
		g->burst_n = 0xFFu;
	}
	if (g->burst_n == 0xFFu) {
		if (last) {
			g->burst_n = 0u;
		}
		return NULL;
	}
	memcpy(&g->burst[g->burst_n * 8u], data, 8u);
	g->burst_n++;
	if (!last) {
		return NULL;
	}
	if (g->burst_n == 3u) {
		g->n.rx_bursts++;
		p = radiant_act_radiant_receive(&g->core, now, g->burst, 24u);
		if (p != NULL) {
			own_command(g, p, now);
		}
	} else {
		g->n.rx_broken++;
	}
	g->burst_n = 0u;
	return p;
}

struct radiant_act_proc *eq_glue_frame(struct eq_glue *g, int64_t now,
				       const uint8_t data[8])
{
	struct radiant_act_proc *p;

	g->n.rx_frames++;
	p = radiant_act_radiant_receive(&g->core, now, data, 8u);
	if (p != NULL) {
		own_command(g, p, now);
	}
	return p;
}

bool eq_glue_resume(struct eq_glue *g, const struct radiant_act_retained *block)
{
	/* the core resumes the control sessions with the session id */
	return radiant_act_resume(&g->core, block);
}

bool eq_glue_restart(struct eq_glue *g, struct radiant_act_retained *block, bool fault)
{
	if (!fault) {
		return eq_glue_resume(g, block);
	}
	radiant_act_retained_clear(block);
	radiant_act_new_session(&g->core, 2u);
	return false;
}

/* ── Stored records ─────────────────────────────────────────────────────── */

void eq_nvm_slot_pack(const struct radiant_act_slot *s, struct eq_nvm_slot *r)
{
	memset(r, 0, sizeof(*r));
	r->version = EQ_NVM_VERSION;
	r->used = s->used;
	if (!s->used) {
		return; /* a freed slot stores as empty */
	}
	r->role = s->role;
	r->transport = s->transport;
	r->route = s->route;
	r->pending = s->pending;
	r->has_key = s->has_key;
	r->id_type = s->id_type;
	memcpy(r->k_slot, s->k_slot, sizeof(r->k_slot));
	r->key_id = s->key_id;
	memcpy(r->address, s->address, sizeof(r->address));
	memcpy(r->id, s->id, sizeof(r->id));
	memcpy(r->desc, s->desc, sizeof(r->desc));
	r->desc_have = s->desc_have;
	r->has_desc_rev = s->has_desc_rev;
	r->desc_rev = s->desc_rev;
	r->battery = s->battery;
	r->battery_status = s->battery_status;
	r->unheard = s->heard ? 0u : 1u;
}

int eq_nvm_slot_apply(struct radiant_act_core *c, uint8_t index,
		      const struct eq_nvm_slot *r)
{
	struct radiant_act_slot *s;

	if (r->version != EQ_NVM_VERSION || index >= c->cfg.table_size) {
		return -EINVAL;
	}
	s = &c->slots[index];
	memset(s, 0, sizeof(*s));
	s->index = index;
	if (!r->used || r->pending != 0u) {
		/* a pending slot's 10 s and its window went with the RAM: freed
		 * unconfirmed, which is no removal and rotates no root (28.1.6,
		 * 28.2.5) */
		return 0;
	}
	s->used = true;
	s->role = r->role;
	s->transport = r->transport;
	s->route = r->route;
	s->has_key = r->has_key != 0u;
	s->id_type = r->id_type;
	memcpy(s->k_slot, r->k_slot, sizeof(s->k_slot));
	s->key_id = r->key_id;
	memcpy(s->address, r->address, sizeof(s->address));
	memcpy(s->id, r->id, sizeof(s->id));
	memcpy(s->desc, r->desc, sizeof(s->desc));
	s->desc_have = r->desc_have;
	s->has_desc_rev = r->has_desc_rev != 0u;
	s->desc_rev = r->desc_rev;
	s->desc_held = s->has_desc_rev; /* page 53's bit 6 */
	s->battery = r->battery;
	s->battery_status = r->battery_status;
	s->heard = r->unheard == 0u;
	s->last_used = c->now;
	if (s->has_key &&
	    radiant_act_k_sess(s->k_slot, c->session_id, c->cfg.devnum, &s->k_sess) != 0) {
		s->has_key = false; /* unusable: commands from it fail their tag */
		return -EIO;
	}
	return 0;
}

/* Whether a params or map record is this component's kind's own. */
static bool kind_is_ours(const struct radiant_act_core *c, uint8_t kind)
{
	return kind != RADIANT_ACT_KIND_COMMON && kind == c->cfg.kind;
}

void eq_nvm_params_pack(const struct radiant_act_core *c, struct eq_nvm_params *r)
{
	memset(r, 0, sizeof(*r));
	r->version = EQ_NVM_VERSION;
	r->kind = c->cfg.kind;
	r->set = c->params_set;
	memcpy(r->values, c->params, sizeof(r->values));
}

int eq_nvm_params_apply(struct radiant_act_core *c, const struct eq_nvm_params *r)
{
	if (r->version != EQ_NVM_VERSION) {
		return -EINVAL;
	}
	if (!kind_is_ours(c, r->kind)) {
		return -ESTALE;
	}
	c->params_set = r->set;
	memcpy(c->params, r->values, sizeof(c->params));
	return 0;
}

void eq_nvm_map_pack(const struct radiant_act_core *c, struct eq_nvm_map *r)
{
	memset(r, 0, sizeof(*r));
	r->version = EQ_NVM_VERSION;
	r->kind = c->cfg.kind;
	r->used = c->map_used;
	memcpy(r->entries, c->input_map, sizeof(r->entries));
}

int eq_nvm_map_apply(struct radiant_act_core *c, const struct eq_nvm_map *r)
{
	if (r->version != EQ_NVM_VERSION) {
		return -EINVAL;
	}
	if (!kind_is_ours(c, r->kind)) {
		return -ESTALE;
	}
	c->map_used = r->used;
	memcpy(c->input_map, r->entries, sizeof(c->input_map));
	return 0;
}

void eq_nvm_lock_pack(const struct radiant_act_core *c, struct eq_nvm_lock *r)
{
	memset(r, 0, sizeof(*r));
	r->version = EQ_NVM_VERSION;
	if (c->locked) {
		/* 255 is no kind (12.1); it would wrap to unlocked */
		r->locked = c->cfg.kind == 0xFFu ? 1u : (uint8_t)(c->cfg.kind + 1u);
	}
}

int eq_nvm_lock_apply(struct radiant_act_core *c, const struct eq_nvm_lock *r)
{
	if (r->version != EQ_NVM_VERSION) {
		return -EINVAL;
	}
	if (r->locked > 1u && r->locked != (uint8_t)(c->cfg.kind + 1u)) {
		return -ESTALE;
	}
	if (r->locked != 0u && !radiant_act_takes(c, RADIANT_ACT_OP_UNLOCK)) {
		return -ESTALE; /* no lock here: nothing could unlock it */
	}
	c->locked = r->locked != 0u;
	return 0;
}

/* The kind's list parameter `pid`, if it persists and fits the record. */
static const struct radiant_act_param_def *klist_def(const struct radiant_act_core *c,
						     uint8_t pid)
{
	const struct radiant_act_param_def *pd = radiant_act_param_def(c, pid);

	if (pd == NULL || (pd->flags & RADIANT_ACT_PD_LIST) == 0u ||
	    (pd->flags & RADIANT_ACT_PD_PERSISTS) == 0u || c->kind == NULL ||
	    c->kind->list_param == NULL || c->kind->set_list_param == NULL ||
	    pd->list_length > EQ_KLIST_ENTRIES || pd->value_length > EQ_KLIST_LEN ||
	    pd->value_length == 0u) {
		return NULL;
	}
	return pd;
}

int eq_nvm_klist_pack(struct radiant_act_core *c, uint8_t pid, struct eq_nvm_klist *r)
{
	const struct radiant_act_param_def *pd = klist_def(c, pid);

	memset(r, 0, sizeof(*r));
	if (pd == NULL) {
		return -ENOTSUP;
	}
	r->version = EQ_NVM_VERSION;
	r->pid = pid;
	r->n = pd->list_length;
	r->len = pd->value_length;
	for (uint8_t i = 0; i < r->n; i++) {
		memset(r->entries[i], 0xFF, sizeof(r->entries[i]));
		c->kind->list_param(c, pid, i, r->entries[i], r->len);
	}
	return 0;
}

int eq_nvm_klist_apply(struct radiant_act_core *c, const struct eq_nvm_klist *r)
{
	const struct radiant_act_param_def *pd;

	if (r->version != EQ_NVM_VERSION) {
		return -EINVAL;
	}
	pd = klist_def(c, r->pid);
	if (pd == NULL || r->n != pd->list_length || r->len != pd->value_length) {
		return -EINVAL; /* another kind's list, or another layout */
	}
	for (uint8_t i = 0; i < r->n; i++) {
		uint64_t v = 0;
		bool unset = true;

		for (uint8_t b = 0; b < r->len; b++) {
			v |= (uint64_t)r->entries[i][b] << (8u * b);
			unset = unset && r->entries[i][b] == 0xFFu;
		}
		if (!unset) { /* an entry never written reads back all 0xFF */
			c->kind->set_list_param(c, r->pid, i, v);
		}
	}
	return 0;
}

void eq_nvm_xauth_pack(const struct radiant_act_core *c, struct eq_nvm_xauth *r)
{
	memset(r, 0, sizeof(*r));
	r->version = EQ_NVM_VERSION;
	r->has_root = c->s28.has_root;
	memcpy(r->k_bcast, c->s28.k_bcast, sizeof(r->k_bcast));
	r->generation = c->s28.generation;
	r->epoch = c->s28.epoch;
}

int eq_nvm_xauth_config(struct radiant_act_config *cfg, const struct eq_nvm_xauth *r)
{
	if (r->version != EQ_NVM_VERSION) {
		return -EINVAL;
	}
	cfg->has_root = r->has_root != 0u;
	memcpy(cfg->k_bcast, r->k_bcast, sizeof(cfg->k_bcast));
	cfg->generation = r->generation;
	/* E under this root: the first session advances it before first use
	 * (28.2.4), so no (E, index) repeats after a restart */
	cfg->has_epoch = r->has_root != 0u && r->epoch >= 0 && r->epoch <= 0xFFFF;
	cfg->epoch = cfg->has_epoch ? (uint16_t)r->epoch : 0u;
	return 0;
}
