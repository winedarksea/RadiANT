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

/* Eighth-octave steps: 1024 * 2^(j/8), rounded. */
static const uint16_t age_step[8] = {1024u, 1117u, 1218u, 1328u, 1448u, 1579u, 1722u, 1878u};

uint8_t radiant_light_sync_age_code(uint32_t age_ms)
{
	uint32_t min = age_ms / MIN_MS;
	uint8_t k = 0u;
	uint8_t j = 0u;
	uint32_t q;

	if (min == 0u) {
		return 0u;
	}
	while ((min >> (k + 1u)) != 0u) {
		k++;
	}
	if (k > (RADIANT_LIGHT_SYNC_AGE_MAX - 1u) / 8u) {
		return RADIANT_LIGHT_SYNC_AGE_MAX;
	}
	q = (uint32_t)(((uint64_t)age_ms * 1024u) / ((uint64_t)MIN_MS << k));
	while (j < 7u && q >= age_step[j + 1u]) {
		j++;
	}
	return (uint8_t)(1u + 8u * k + j); /* k <= 8: at most 72 */
}

uint32_t radiant_light_sync_age_floor_ms(uint8_t code)
{
	uint64_t base;

	if (code == 0u) {
		return 0u;
	}
	if (code > RADIANT_LIGHT_SYNC_AGE_MAX) {
		code = RADIANT_LIGHT_SYNC_AGE_MAX;
	}
	base = (uint64_t)MIN_MS << ((code - 1u) / 8u);
	return (uint32_t)((base * age_step[(code - 1u) % 8u] + 1023u) / 1024u);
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

/* Domain a before domain b, to rank candidates: older, then the lower ID. */
static bool better(uint8_t code_a, uint16_t a, uint8_t code_b, uint16_t b)
{
	return code_a > code_b || (code_a == code_b && a < b);
}

/* Worth leaving this light's domain (ID b, code_b) for domain a. An
 * established domain (a minute or more) beats a new one. Otherwise a domain
 * wins on age only if it is at least twice as old (RADIANT_LIGHT_SYNC_AGE_OCTAVE
 * codes higher) as the oldest domain this light held in the last 10 min,
 * aged to now (`held`, at least code_b); it loses if this light's is twice
 * as old as it; in between the lower ID wins.
 *
 * Why not plain (code, ID): each light's view of a domain's age rolls over
 * at its own moment, so two domains of about one age would swap back and
 * forth. Why `held` and not code_b: a band in which the ID decides is not
 * transitive, so steps down by ID (each up to 7 codes) followed by one step
 * up by age would close a cycle (B -> A by ID, A -> C by age, C -> B by ID).
 * Measured against `held`, a step by age goes above anything held in the
 * last 10 min, which closes the short cycles. Not all: a step by age can
 * go to a higher ID and later steps by ID come back down past the start,
 * once the young domain has aged to within an octave; each such return is
 * a flip-back, minutes apart, and the breaker bounds the cost. Also
 * requiring a step by ID to stay within an octave of `held` closes more of
 * them but splits a group for up to 10 min (members of an old domain stop
 * halfway), so it is not done. */
static bool worth_switching(uint8_t code_a, uint16_t a, uint8_t code_b, uint16_t b,
			    uint8_t held)
{
	if (code_b == 0u || code_a == 0u) {
		return code_a > code_b || (code_a == code_b && a < b);
	}
	if (code_a >= held + RADIANT_LIGHT_SYNC_AGE_OCTAVE) {
		return true;
	}
	if (code_b >= code_a + RADIANT_LIGHT_SYNC_AGE_OCTAVE) {
		return false;
	}
	return a < b;
}

/* The age code now of the oldest domain held in the last 10 min, this
 * light's own (code `own`) included. Domains left by founding (the lease)
 * are not remembered: no group is there to come back to. */
static uint8_t held_code(const struct radiant_light_sync *s, uint8_t own)
{
	uint8_t held = own;

	for (uint8_t i = 0u; i < RADIANT_LIGHT_SYNC_LEFT; i++) {
		if (s->left[i] != 0u && within(s->now_ms, s->left_ms[i], RADIANT_LIGHT_SYNC_MEMORY_MS)) {
			uint8_t c = radiant_light_sync_age_code(s->now_ms - s->left_born_ms[i]);

			held = c > held ? c : held;
		}
	}
	return held;
}

static int16_t wrap16(int32_t v)
{
	return (int16_t)(uint16_t)(uint32_t)v;
}

/* Offsets lie on the 2 s cycle: each is unwrapped around the first, so two
 * either side of +-1 s are neighbours, not 2 s apart (a mean of ~0 would
 * leave the light half a cycle out). The result is wrapped back. */
static int32_t median(int32_t *v, uint8_t n)
{
	int32_t sum = n > 0u ? v[0] : 0;

	for (uint8_t i = 1u; i < n; i++) {
		v[i] = v[0] + wrap16(v[i] - v[0]);
		sum += v[i];
	}
	/* Centred back into one turn, so which member came first does not
	 * pick the frame (and with it which of two middles is "farther"). */
	if (n > 0u && sum / (int32_t)n > INT16_MAX) {
		for (uint8_t i = 0u; i < n; i++) {
			v[i] -= 65536;
		}
	} else if (n > 0u && sum / (int32_t)n < INT16_MIN) {
		for (uint8_t i = 0u; i < n; i++) {
			v[i] += 65536;
		}
	}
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
		return wrap16(v[n / 2u]);
	}
	{
		int32_t mean = (v[n / 2u - 1u] + v[n / 2u]) / 2;

		/* Two middles far apart (a subgroup rejoining: a member in step
		 * and one 300 ms behind): the mean would move the light half
		 * way, and a second large move trip the breaker. The one
		 * farther out moves it once. */
		if (mean > RADIANT_LIGHT_SYNC_SMALL) {
			return wrap16(v[n / 2u]);
		}
		if (mean < -RADIANT_LIGHT_SYNC_SMALL) {
			return wrap16(v[n / 2u - 1u]);
		}
		return wrap16(mean);
	}
}

/* Median offset of the members of `domain` heard this window, members proper
 * if any were heard, else relays. False when none. */
/* A domain ID is its founder's device number, so a founder that restarts
 * founds a new domain under the ID its old group still carries. Only the
 * founder can, so the two are told apart by who and by age: to a light in
 * the established domain, the founder itself heard at age 0; to the
 * founder, still under a minute into a domain of its own, its ID heard at
 * an established age. Either is another domain, not a member. (A joiner's
 * view of the age lags, so other members at age 0 are still members.) */
static bool refounded(const struct radiant_light_sync *s, const struct radiant_light_sync_heard *h,
		      uint8_t code)
{
	if (h->domain != s->domain) {
		return false;
	}
	if (code != 0u) {
		return h->age == 0u && h->dev == h->domain;
	}
	return h->age != 0u && s->domain == s->self;
}

enum which { MEMBERS, REFOUNDED, ANY };

/* Median offset to `domain`: its members, or only what refounded() picks
 * out, or anything heard under the ID. */
static bool domain_median(const struct radiant_light_sync *s, uint16_t domain, enum which w,
			  uint8_t code, int32_t *med, uint8_t *n_out)
{
	int32_t v[RADIANT_LIGHT_SYNC_MEMBERS];
	int32_t r[RADIANT_LIGHT_SYNC_MEMBERS];
	uint8_t n = 0u;
	uint8_t nr = 0u;

	for (uint8_t i = 0u; i < s->n_heard; i++) {
		if (s->heard[i].domain != domain ||
		    (w == MEMBERS && refounded(s, &s->heard[i], code)) ||
		    (w == REFOUNDED && !refounded(s, &s->heard[i], code))) {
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

/* A new reference: the rate is against the old one. */
static void rate_reset(struct radiant_light_sync *s)
{
	s->rate = 0;
	s->rate_acc = 0;
	s->rate_ref = false;
}

static void found(struct radiant_light_sync *s)
{
	s->domain = s->self;
	s->born_ms = s->now_ms;
	s->last_member_ms = s->now_ms;
	s->n_cand = 0u;
	rate_reset(s);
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
	s->drift = 0;
	s->step_ms = s->now_ms;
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
	s->left_born_ms[slot] = s->born_ms;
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
	rate_reset(s);
	s->domain = domain;
	s->born_ms = s->now_ms - radiant_light_sync_age_floor_ms(code);
	s->last_member_ms = s->now_ms;
	s->n_cand = 0u;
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
	struct {
		uint16_t domain;
		uint8_t  code;
		int32_t  med;
	} c[RADIANT_LIGHT_SYNC_MEMBERS];
	uint8_t n_c = 0u;
	uint8_t code = own_code(s);
	bool prev = s->cand_window + 1u == s->window_no;
	int32_t med;
	uint8_t n;

	if (busy) {
		/* Mid-hold: offsets measured now are against a phase still
		 * moving. Members heard still keep the lease. */
		for (uint8_t i = 0u; i < s->n_heard; i++) {
			if (s->heard[i].domain == s->domain) {
				s->last_member_ms = s->now_ms;
			}
		}
		s->n_cand = 0u;
		return;
	}
	/* The domains heard, each with the eldest age claimed for it. */
	for (uint8_t i = 0u; i < s->n_heard; i++) {
		const struct radiant_light_sync_heard *h = &s->heard[i];
		uint8_t k = 0u;

		if (h->domain == s->domain && !refounded(s, h, code)) {
			s->last_member_ms = s->now_ms;
			if (h->age > code) {
				/* One domain, one age: take the eldest heard. */
				s->born_ms = s->now_ms - radiant_light_sync_age_floor_ms(h->age);
				code = h->age;
			}
			continue;
		}
		if (h->domain == s->domain && code != 0u) {
			/* Its founder, restarted: not a member, and it is the one
			 * to move. */
			continue;
		}
		/* Here a domain of another ID, or the group this light founded
		 * before it restarted, to join as any other. */
		while (k < n_c && c[k].domain != h->domain) {
			k++;
		}
		if (k == n_c) {
			c[n_c].domain = h->domain;
			c[n_c].code = h->age;
			n_c++;
		} else if (h->age > c[k].code) {
			c[k].code = h->age;
		}
	}
	/* Keep the better ones, best first. */
	{
		uint8_t held = held_code(s, code);
		uint8_t m = 0u;

		for (uint8_t k = 0u; k < n_c; k++) {
			uint8_t j;

			if (!worth_switching(c[k].code, c[k].domain, code, s->domain, held) ||
			    !domain_median(s, c[k].domain, c[k].domain == s->domain ? REFOUNDED : ANY,
					   code, &c[k].med, &n)) {
				continue;
			}
			j = m++;
			c[j] = c[k];
			while (j > 0u && better(c[j].code, c[j].domain, c[j - 1u].code,
						c[j - 1u].domain)) {
				uint16_t d = c[j].domain;
				uint8_t cd = c[j].code;
				int32_t md = c[j].med;

				c[j] = c[j - 1u];
				c[j - 1u].domain = d;
				c[j - 1u].code = cd;
				c[j - 1u].med = md;
				j--;
			}
		}
		n_c = m;
	}
	/* Switch to the best heard in two windows in a row, consistently. */
	for (uint8_t k = 0u; prev && k < n_c; k++) {
		for (uint8_t j = 0u; j < s->n_cand; j++) {
			int16_t d = wrap16(c[k].med - s->cand[j].off);

			if (s->cand[j].domain == c[k].domain &&
			    d <= (int16_t)RADIANT_LIGHT_SYNC_CONSISTENT &&
			    d >= -(int16_t)RADIANT_LIGHT_SYNC_CONSISTENT) {
				switch_to(s, c[k].domain, c[k].code, c[k].med);
				return;
			}
		}
	}
	s->n_cand = n_c < RADIANT_LIGHT_SYNC_CANDS ? n_c : (uint8_t)RADIANT_LIGHT_SYNC_CANDS;
	for (uint8_t k = 0u; k < s->n_cand; k++) {
		s->cand[k].domain = c[k].domain;
		s->cand[k].off = wrap16(c[k].med);
	}
	s->cand_window = s->window_no;
	if (!domain_median(s, s->domain, MEMBERS, code, &med, &n)) {
		return;
	}
	s->stats.last_median = (int16_t)med;
	s->stats.last_members = n;
	if (med >= -RADIANT_LIGHT_SYNC_SMALL && med <= RADIANT_LIGHT_SYNC_SMALL) {
		uint32_t dt = s->now_ms - s->rate_ms;

		set_pending(s, -med / 2);
		if (s->pending_set) {
			s->stats.corrections++;
		}
		/* What is left after the last window's correction is drift:
		 * a quarter of it into the rate (each side of a pair takes a
		 * quarter, so half of their relative drift a window). Only an
		 * offset two crystals could drift to (100 ppm, plus 1 ms of
		 * jitter): a larger one is a step (a rejoin), not a rate. */
		if (s->rate_ref && dt >= 1000u &&
		    (uint32_t)(med < 0 ? -med : med) <=
			    (uint32_t)(((uint64_t)dt * 3277u) / 1000000u) + 33u) {
			/* With a leak of 1/8 toward 0: a bias every light shares
			 * (its 0xF9 stamped a little late, say) reads as drift to
			 * all of them alike and would walk every rate to the
			 * limit; the leak holds that to ~20 ppm, and leaves ~1/5
			 * of a real drift to the phase steps. */
			/* 32-bit: |med| <= RADIANT_LIGHT_SYNC_SMALL here, so
			 * -med * 1e6 fits, and dt (ms) is under 2^31. */
			int32_t r = s->rate - s->rate / 8 + (-med * 1000000) / (int32_t)dt / 4;

			s->rate = r > RADIANT_LIGHT_SYNC_RATE_MAX    ? RADIANT_LIGHT_SYNC_RATE_MAX
				  : r < -RADIANT_LIGHT_SYNC_RATE_MAX ? -RADIANT_LIGHT_SYNC_RATE_MAX
								     : r;
		}
		s->rate_ms = s->now_ms;
		s->rate_ref = true;
	} else if (med > 0) {
		/* Ahead by over 20 ms (a split and a rejoin): this light moves,
		 * the one behind holds. Not a switch, so it counts against the
		 * breaker. */
		s->stats.large++;
		s->rate_ref = false; /* not drift */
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
			s->born_ms = s->now_ms - radiant_light_sync_age_floor_ms(s->heard[i].age);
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
	uint32_t dt;

	if (s == NULL) {
		return false;
	}
	dt = now_ms - s->step_ms;
	s->step_ms = now_ms;
	s->now_ms = now_ms;
	s->role = (uint8_t)role;
	s->busy = busy;
	/* Busy at any step of a window spoils all of it: offsets heard while
	 * the phase was still moving. */
	s->win_busy = s->win_busy || (s->in_window && busy);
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
	if (role == RADIANT_LIGHT_SYNC_LEAD && !busy && s->rate != 0 && dt <= 10000u) {
		int32_t c;

		s->rate_acc += s->rate * (int32_t)dt;
		c = s->rate_acc / 1000000;
		if (c != 0) {
			s->rate_acc -= c * 1000000;
			s->drift += c;
		}
	}
	if (s->in_window) {
		if (!reached(now_ms, s->window_start_ms + RADIANT_LIGHT_SYNC_WINDOW_MS)) {
			return true;
		}
		s->in_window = false;
		s->stats.windows++;
		if (role == RADIANT_LIGHT_SYNC_LEAD) {
			evaluate_lead(s, busy || s->win_busy);
		} else {
			s->n_cand = 0u;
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
		s->win_busy = busy;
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
	for (uint8_t k = 0u; k < s->n_cand; k++) {
		s->cand[k].off = wrap16(s->cand[k].off + s->pending);
	}
	return true;
}

bool radiant_light_sync_take_drift(struct radiant_light_sync *s, int32_t *counts)
{
	if (s == NULL || counts == NULL || s->drift == 0) {
		return false;
	}
	*counts = s->drift;
	s->drift = 0;
	for (uint8_t k = 0u; k < s->n_cand; k++) {
		s->cand[k].off = wrap16(s->cand[k].off + *counts);
	}
	return true;
}

bool radiant_light_sync_advert(const struct radiant_light_sync *s, uint16_t *domain,
			       uint8_t *age_byte)
{
	if (s == NULL || domain == NULL || age_byte == NULL || !s->active || s->tripped ||
	    s->busy) {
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
