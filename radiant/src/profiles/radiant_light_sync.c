/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Bike Lights group sync: see radiant_light_sync.h.
 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_light_sync.h>

#define MIN_MS 60000u

/* ── Codecs ─────────────────────────────────────────────────────────────── */

int radiant_light_group_encode(const struct radiant_light_group *g, uint8_t *body)
{
	if (g == NULL || body == NULL || g->domain == 0u || g->age > RADIANT_LIGHT_SYNC_AGE_MAX) {
		return -EINVAL;
	}
	body[0] = RADIANT_LIGHT_PAGE_GROUP;
	body[1] = RADIANT_LIGHT_GROUP_SIGNATURE;
	body[2] = RADIANT_LIGHT_GROUP_VERSION;
	body[3] = (uint8_t)(g->pos & 0xFFu);
	body[4] = (uint8_t)(g->pos >> 8);
	body[5] = (uint8_t)(g->domain & 0xFFu);
	body[6] = (uint8_t)(g->domain >> 8);
	body[7] = (uint8_t)(g->age | (g->relay ? RADIANT_LIGHT_GROUP_RELAY : 0u));
	return 0;
}

int radiant_light_group_decode(const uint8_t *body, struct radiant_light_group *g)
{
	uint16_t domain;
	uint8_t age;

	if (body == NULL || g == NULL || body[0] != RADIANT_LIGHT_PAGE_GROUP ||
	    body[1] != RADIANT_LIGHT_GROUP_SIGNATURE || body[2] != RADIANT_LIGHT_GROUP_VERSION) {
		return -EINVAL;
	}
	domain = (uint16_t)(body[5] | ((uint16_t)body[6] << 8));
	age = (uint8_t)(body[7] & (uint8_t)~RADIANT_LIGHT_GROUP_RELAY);
	if (domain == 0u || age > RADIANT_LIGHT_SYNC_AGE_MAX) {
		return -EINVAL;
	}
	g->pos = (uint16_t)(body[3] | ((uint16_t)body[4] << 8));
	g->domain = domain;
	g->age = age;
	g->relay = (body[7] & RADIANT_LIGHT_GROUP_RELAY) != 0u;
	return 0;
}

int radiant_light_group_cmd_encode(const struct radiant_light_group_cmd *c, uint8_t *body)
{
	if (c == NULL || body == NULL || c->index > 63u) {
		return -EINVAL;
	}
	body[0] = RADIANT_LIGHT_PAGE_GROUP_CMD;
	body[1] = c->index;
	body[2] = RADIANT_LIGHT_GROUP_SIGNATURE;
	body[3] = RADIANT_LIGHT_GROUP_VERSION;
	body[4] = c->seq;
	body[5] = c->on ? RADIANT_LIGHT_GROUP_CMD_ON : 0u;
	body[6] = 0xFFu;
	body[7] = 0xFFu;
	return 0;
}

int radiant_light_group_cmd_decode(const uint8_t *body, struct radiant_light_group_cmd *c)
{
	if (body == NULL || c == NULL || body[0] != RADIANT_LIGHT_PAGE_GROUP_CMD ||
	    body[1] > 63u || body[2] != RADIANT_LIGHT_GROUP_SIGNATURE ||
	    body[3] != RADIANT_LIGHT_GROUP_VERSION ||
	    (body[5] & (uint8_t)~RADIANT_LIGHT_GROUP_CMD_ON) != 0u) {
		return -EINVAL;
	}
	c->index = body[1];
	c->seq = body[4];
	c->on = (body[5] & RADIANT_LIGHT_GROUP_CMD_ON) != 0u;
	return 0;
}

/* ── Helpers ────────────────────────────────────────────────────────────── */

uint8_t radiant_light_sync_age_code(uint32_t age_ms)
{
	uint32_t min = age_ms / MIN_MS;
	uint8_t code = 0u;

	while (min != 0u && code < RADIANT_LIGHT_SYNC_AGE_MAX) {
		code++;
		min >>= 1;
	}
	return code;
}

/* The shortest age a code stands for, in ms. */
static uint32_t code_floor_ms(uint8_t code)
{
	return code == 0u ? 0u : (1u << (code - 1u)) * MIN_MS;
}

static bool within(uint32_t now, uint32_t t, uint32_t span)
{
	return (uint32_t)(now - t) < span;
}

static bool reached(uint32_t now, uint32_t t)
{
	return (int32_t)(now - t) >= 0;
}

static uint8_t own_code(const struct radiant_light_sync *s)
{
	return radiant_light_sync_age_code(s->now_ms - s->born_ms);
}

/* Domain a better than domain b: older, then the lower ID. */
static bool better(uint8_t code_a, uint16_t a, uint8_t code_b, uint16_t b)
{
	return code_a > code_b || (code_a == code_b && a < b);
}

static int16_t wrap16(int32_t v)
{
	return (int16_t)(uint16_t)(uint32_t)v;
}

static int32_t median(int32_t *v, uint8_t n)
{
	for (uint8_t i = 1u; i < n; i++) {
		int32_t x = v[i];
		uint8_t j = i;

		while (j > 0u && v[j - 1u] > x) {
			v[j] = v[j - 1u];
			j--;
		}
		v[j] = x;
	}
	if ((n & 1u) != 0u) {
		return v[n / 2u];
	}
	return (v[n / 2u - 1u] + v[n / 2u]) / 2;
}

/* Median offset of the members of `domain` heard this window, members proper
 * if any were heard, else relays. False when none. */
static bool domain_median(const struct radiant_light_sync *s, uint16_t domain, int32_t *med,
			  uint8_t *n_out)
{
	int32_t v[RADIANT_LIGHT_SYNC_MEMBERS];
	int32_t r[RADIANT_LIGHT_SYNC_MEMBERS];
	uint8_t n = 0u;
	uint8_t nr = 0u;

	for (uint8_t i = 0u; i < s->n_heard; i++) {
		if (s->heard[i].domain != domain) {
			continue;
		}
		if (s->heard[i].relay) {
			r[nr++] = s->heard[i].off;
		} else {
			v[n++] = s->heard[i].off;
		}
	}
	if (n > 0u) {
		*med = median(v, n);
	} else if (nr > 0u) {
		*med = median(r, nr);
		n = nr;
	} else {
		return false;
	}
	*n_out = n;
	return true;
}

static void found(struct radiant_light_sync *s)
{
	s->domain = s->self;
	s->born_ms = s->now_ms;
	s->last_member_ms = s->now_ms;
	s->cand_domain = 0u;
}

static void restart(struct radiant_light_sync *s)
{
	found(s);
	s->start_ms = s->now_ms;
	s->next_window_ms = s->now_ms;
	s->in_window = false;
	s->n_heard = 0u;
	s->pending_set = false;
	s->follow_known = false;
}

static void breaker_event(struct radiant_light_sync *s)
{
	if (s->n_ev == 2u) {
		s->ev_ms[0] = s->ev_ms[1];
		s->n_ev = 1u;
	}
	s->ev_ms[s->n_ev++] = s->now_ms;
	if (s->n_ev == 2u && within(s->now_ms, s->ev_ms[0], RADIANT_LIGHT_SYNC_MEMORY_MS)) {
		/* Something is wrong (a spoofer, a buggy peer, a partition
		 * flapping): group sync off for 30 min, as if 0xFA said so. */
		s->tripped = true;
		s->trip_until_ms = s->now_ms + RADIANT_LIGHT_SYNC_TRIP_MS;
		s->in_window = false;
		s->pending_set = false;
		s->n_ev = 0u;
		s->stats.trips++;
	}
}

static void set_pending(struct radiant_light_sync *s, int32_t c)
{
	s->pending = c;
	s->pending_set = c != 0;
}

/* Join `domain` (age code `code`), `off` = own minus its median. */
static void switch_to(struct radiant_light_sync *s, uint16_t domain, uint8_t code, int32_t off)
{
	uint8_t n = 0u;
	uint8_t slot = 0u;

	/* Flip-back: rejoining a domain left within 10 min. */
	for (uint8_t i = 0u; i < RADIANT_LIGHT_SYNC_LEFT; i++) {
		if (s->left[i] == domain && within(s->now_ms, s->left_ms[i], RADIANT_LIGHT_SYNC_MEMORY_MS)) {
			s->stats.flip_backs++;
			breaker_event(s);
			if (s->tripped) {
				return;
			}
			break;
		}
	}
	/* Remember the domain left: a free entry, else the oldest. */
	for (uint8_t i = 0u; i < RADIANT_LIGHT_SYNC_LEFT; i++) {
		if (s->left[i] == 0u) {
			slot = i;
			break;
		}
		if ((uint32_t)(s->now_ms - s->left_ms[i]) >
		    (uint32_t)(s->now_ms - s->left_ms[slot])) {
			slot = i;
		}
	}
	s->left[slot] = s->domain;
	s->left_ms[slot] = s->now_ms;
	/* More than 6 switches in 10 min. */
	for (uint8_t i = 0u; i < s->n_sw; i++) {
		if (within(s->now_ms, s->sw_ms[i], RADIANT_LIGHT_SYNC_MEMORY_MS)) {
			s->sw_ms[n++] = s->sw_ms[i];
		}
	}
	if (n == RADIANT_LIGHT_SYNC_MAX_SWITCHES + 1u) {
		memmove(&s->sw_ms[0], &s->sw_ms[1], sizeof(s->sw_ms[0]) * (n - 1u));
		n--;
	}
	s->sw_ms[n++] = s->now_ms;
	s->n_sw = n;
	s->stats.switches++;
	s->domain = domain;
	s->born_ms = s->now_ms - code_floor_ms(code);
	s->last_member_ms = s->now_ms;
	s->cand_domain = 0u;
	if (n > RADIANT_LIGHT_SYNC_MAX_SWITCHES) {
		breaker_event(s);
		if (s->tripped) {
			return;
		}
	}
	/* The newcomer moves, by lengthening only: back by the offset, or,
	 * when behind, back by the rest of the cycle. */
	if (off >= -RADIANT_LIGHT_SYNC_SMALL && off <= RADIANT_LIGHT_SYNC_SMALL) {
		set_pending(s, -off);
	} else {
		set_pending(s, off > 0 ? -off : -(off + (int32_t)RADIANT_LIGHT_SYNC_CYCLE));
	}
}

static void evaluate_lead(struct radiant_light_sync *s, bool busy)
{
	uint16_t best = 0u;
	uint8_t best_code = 0u;
	uint8_t code = own_code(s);
	int32_t med;
	uint8_t n;

	for (uint8_t i = 0u; i < s->n_heard; i++) {
		const struct radiant_light_sync_heard *h = &s->heard[i];

		if (h->domain == s->domain) {
			s->last_member_ms = s->now_ms;
			if (h->age > code) {
				/* One domain, one age: take the eldest heard. */
				s->born_ms = s->now_ms - code_floor_ms(h->age);
				code = h->age;
			}
		} else if (best == 0u || better(h->age, h->domain, best_code, best)) {
			best = h->domain;
			best_code = h->age;
		}
	}
	if (best != 0u) {
		for (uint8_t i = 0u; i < s->n_heard; i++) {
			if (s->heard[i].domain == best && s->heard[i].age > best_code) {
				best_code = s->heard[i].age;
			}
		}
	}
	if (best != 0u && better(best_code, best, code, s->domain) &&
	    domain_median(s, best, &med, &n)) {
		if (s->cand_domain == best && s->cand_window + 1u == s->window_no &&
		    wrap16(med - s->cand_off) <= RADIANT_LIGHT_SYNC_CONSISTENT &&
		    wrap16(med - s->cand_off) >= -RADIANT_LIGHT_SYNC_CONSISTENT) {
			switch_to(s, best, best_code, med);
			return;
		}
		s->cand_domain = best;
		s->cand_off = med;
		s->cand_window = s->window_no;
	} else {
		s->cand_domain = 0u;
	}
	if (busy || !domain_median(s, s->domain, &med, &n)) {
		return;
	}
	s->stats.last_median = (int16_t)med;
	s->stats.last_members = n;
	if (med >= -RADIANT_LIGHT_SYNC_SMALL && med <= RADIANT_LIGHT_SYNC_SMALL) {
		set_pending(s, -med / 2);
		if (s->pending_set) {
			s->stats.corrections++;
		}
	} else if (med > 0) {
		/* Ahead by over 20 ms (a split and a rejoin): this light moves,
		 * the one behind holds. Not a switch, so it counts against the
		 * breaker. */
		s->stats.large++;
		breaker_event(s);
		if (!s->tripped) {
			set_pending(s, -med);
		}
	}
}

static void evaluate_follow(struct radiant_light_sync *s, uint16_t main_dev)
{
	for (uint8_t i = 0u; i < s->n_heard; i++) {
		if (s->heard[i].dev == main_dev) {
			s->domain = s->heard[i].domain;
			s->born_ms = s->now_ms - code_floor_ms(s->heard[i].age);
			s->follow_known = true;
			s->last_member_ms = s->now_ms;
		}
	}
}

/* ── API ────────────────────────────────────────────────────────────────── */

void radiant_light_sync_init(struct radiant_light_sync *s, uint16_t self, uint32_t now_ms)
{
	if (s == NULL) {
		return;
	}
	memset(s, 0, sizeof(*s));
	s->self = self;
	s->now_ms = now_ms;
	restart(s);
}

bool radiant_light_sync_step(struct radiant_light_sync *s, uint32_t now_ms,
			     enum radiant_light_sync_role role, uint16_t main_dev, bool busy)
{
	if (s == NULL) {
		return false;
	}
	s->now_ms = now_ms;
	s->role = (uint8_t)role;
	if (role == RADIANT_LIGHT_SYNC_OFF) {
		/* Mode 0, a rider's "sync off", a main's: no scan, no 0xF9.
		 * Back on, it starts with the boot burst again. */
		s->active = false;
		s->in_window = false;
		s->pending_set = false;
		return false;
	}
	if (!s->active) {
		s->active = true;
		s->start_ms = now_ms;
		s->next_window_ms = now_ms;
		s->in_window = false;
	}
	if (s->tripped) {
		if (!reached(now_ms, s->trip_until_ms)) {
			return false;
		}
		s->tripped = false;
		restart(s);
	}
	if (role == RADIANT_LIGHT_SYNC_LEAD &&
	    !within(now_ms, s->last_member_ms, RADIANT_LIGHT_SYNC_LEASE_MS)) {
		/* Alone for 5 min: a new domain, same phase, nothing visible. */
		found(s);
	}
	if (s->in_window) {
		if (!reached(now_ms, s->window_start_ms + RADIANT_LIGHT_SYNC_WINDOW_MS)) {
			return true;
		}
		s->in_window = false;
		s->stats.windows++;
		if (role == RADIANT_LIGHT_SYNC_LEAD) {
			evaluate_lead(s, busy);
		} else {
			s->cand_domain = 0u;
			evaluate_follow(s, main_dev);
		}
		s->next_window_ms = s->window_start_ms +
				    (within(s->window_start_ms, s->start_ms,
					    RADIANT_LIGHT_SYNC_BURST_MS)
					     ? RADIANT_LIGHT_SYNC_BURST_PERIOD_MS
					     : RADIANT_LIGHT_SYNC_PERIOD_MS);
		return false;
	}
	if (reached(now_ms, s->next_window_ms)) {
		s->in_window = true;
		s->window_start_ms = now_ms;
		s->window_no++;
		s->n_heard = 0u;
		return true;
	}
	return false;
}

void radiant_light_sync_heard(struct radiant_light_sync *s, uint16_t dev,
			      const struct radiant_light_group *g, int16_t off)
{
	uint8_t i;

	if (s == NULL || g == NULL || !s->in_window || dev == s->self || dev == 0u) {
		return;
	}
	for (i = 0u; i < s->n_heard; i++) {
		if (s->heard[i].dev == dev) {
			break;
		}
	}
	if (i == s->n_heard) {
		if (s->n_heard == RADIANT_LIGHT_SYNC_MEMBERS) {
			return;
		}
		s->n_heard++;
	}
	s->heard[i].dev = dev;
	s->heard[i].domain = g->domain;
	s->heard[i].age = g->age > RADIANT_LIGHT_SYNC_AGE_MAX ? RADIANT_LIGHT_SYNC_AGE_MAX : g->age;
	s->heard[i].relay = g->relay;
	s->heard[i].off = off;
	s->stats.heard++;
}

bool radiant_light_sync_take(struct radiant_light_sync *s, int32_t *counts)
{
	if (s == NULL || counts == NULL || !s->pending_set) {
		return false;
	}
	*counts = s->pending;
	s->pending_set = false;
	/* A candidate's offset was measured against the phase before this. */
	s->cand_off = wrap16(s->cand_off + s->pending);
	return true;
}

bool radiant_light_sync_advert(const struct radiant_light_sync *s, uint16_t *domain,
			       uint8_t *age_byte)
{
	if (s == NULL || domain == NULL || age_byte == NULL || !s->active || s->tripped) {
		return false;
	}
	*domain = s->domain;
	*age_byte = own_code(s);
	if (s->role == (uint8_t)RADIANT_LIGHT_SYNC_FOLLOW) {
		/* Its main's domain and phase, once heard. */
		*age_byte = (uint8_t)(*age_byte | RADIANT_LIGHT_GROUP_RELAY);
		return s->follow_known;
	}
	return s->domain != 0u;
}
