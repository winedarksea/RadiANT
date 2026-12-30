/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_glue.h,
 * light_beacon.h, light_clock.h, radiant_light_master, radiant_light_sync and
 * radiant_light_beacon.
 *
 * Covers group sync across riders (radiant_light_sync.h) through the app's
 * own glue, in model time. Every light has its own crystal (+-50 ppm), its
 * own clock offset, its own 0x23 channel, its own scan windows
 * (light_group_step() every 100-130 ms) and its own beacon channel: opened and
 * closed by light_beacon_step() after it, its page copied as it opens, as
 * radiant does. Events come 0-400 us late. A beacon in 20 is refused its slot:
 * if the channel were still open a period later, the old page would go out
 * then, and the check below would fail. No light is told what became of its
 * beacons.
 *
 * A beacon reaches a scanning light in range, with its RX timestamp on the
 * receiver's clock, unless it is lost at random, another light's frame
 * overlaps it (both are lost: no capture), or the receiver's own 0x23 and
 * 0x24 slots (the arm lead before, the reply window after), its own beacon or
 * the end of the last frame it heard cover it. A rider's network is a main and
 * secondaries on the 0x24 shared channel, as in net.c; a secondary under a
 * foreign main gets polls and never a marker.
 *
 * Checked throughout, on every light: no dark interval longer than its
 * mode's (+2 ms of sampling), no flash longer than its mode's + 250 ms,
 * none cut by more than 20 ms, and no beacon sent twice. And per scenario:
 * when the lights come into step (within 4 ms of cycle position), and which of
 * them moved.
 */

#include <zephyr/ztest.h>

#include <string.h>

#include "light_beacon.h"
#include "light_glue.h"

#define NL        24
#define NR        24
#define NONE      UINT64_MAX
#define MS        1000000ull
#define SEC       1000000000ull
#define MSG_NS(k) (((uint64_t)(k) * 4084000000000ull) / 32768u)
/* In step: within 4 ms. Two +-50 ppm crystals part by up to 2 ms between
 * 20 s windows, plus event jitter and the half-median step. */
#define TOL_CNT   131
#define QCAP      8192

enum kind { K_SOLO, K_MAIN, K_SEC, K_FSEC };

struct gl {
	struct radiant_light_master lm;
	struct light_clock clk;
	struct radiant_light_sync sy;
	uint8_t  kind;
	uint8_t  rider;
	uint8_t  main;      /* K_SEC: index of its main in G[] */
	uint8_t  index;     /* light index in its network */
	uint8_t  mode;
	uint16_t dev;
	int32_t  ppm;
	uint64_t off_us;
	uint64_t period_ns;
	bool     on;
	uint32_t gen;       /* bumped at power off: its events go stale */
	uint32_t tgen;      /* the secondary timer's */
	bool     scan;
	uint8_t  f23[8];
	uint8_t  f24[8];
	/* The beacon channel. */
	struct light_beacon bcn;
	uint32_t bgen;      /* bumped at a close: the booked slot is gone */
	uint8_t  fb[8];     /* the page */
	uint32_t n_bcn;     /* beacons sent; when, and the position then */
	uint64_t t_bcn;
	uint16_t pos_sent;
	uint32_t n_again;   /* a page sent a second time */
	bool     mute23;    /* its 0x23 channel has stopped */
	uint32_t ngen;      /* bumped when its network ends: its 0x24 events go stale */
	uint64_t deaf;      /* a secondary in search hears its main from here on */
	uint64_t heard24;   /* and heard it last then */
	uint64_t last23, next23, last24, next24, next_b; /* its slots */
	uint64_t last_rx;
	/* Level runs. */
	bool     lit;
	uint64_t run_ns;
	bool     run_ok;    /* the current run started inside the check */
	uint32_t dark_nom_ms;
	uint32_t lit_nom_ms;
	bool     started;
	bool     was_locked;
	int32_t  over_dark_ms;  /* worst dark run past the mode's */
	int32_t  over_lit_ms;   /* worst flash past the mode's */
	int32_t  cut_ms;        /* worst run short of the mode's */
};

enum ek { E_TX23, E_EVT23, E_TX24, E_EVT24, E_RX24, E_RX23, E_TIMER, E_STEP, E_SAMPLE,
	  E_FOREIGN, E_BCN };

struct qe {
	uint64_t t;
	uint8_t  k;
	uint8_t  who;
	uint8_t  from;
	uint64_t air;       /* E_RX23: when the frame was on the air; 0: spoofed */
	uint16_t aux;
	uint32_t gen;
	uint8_t  body[8];
};

static struct gl G[NL];
static uint8_t n_g;
static bool range[NR][NR];
static uint32_t loss_pct;
static uint64_t rng;
static uint64_t now_ns;
static struct qe q[QCAP];
static uint32_t nq;
/* A spoofer on rider `spoof_rider`: a beacon from device 0xBAD each message
 * with a new domain (or none) and a jumping phase. */
static bool spoof_on;
static uint8_t spoof_rider;
static bool spoof_flip_domain;
/* A buggy member instead: in light spoof_target's domain, always claiming
 * that light is 91 ms ahead (-1: none). */
static int spoof_target;

/* Frames on the air, for overlaps, and what became of the beacons. */
#define AIRN 1024u
static struct { uint64_t t; uint8_t rider; uint8_t who; } air[AIRN];
static uint32_t airw;
/* Other ANT frames on the channel, a second (other riders' sensors). */
static uint32_t other_fps;
static struct { uint32_t offered, got, overlap, own_slot, dead, random; } bs;

static void air_note(uint64_t t, uint8_t rider, uint8_t who)
{
	air[airw % AIRN].t = t;
	air[airw % AIRN].rider = rider;
	air[airw++ % AIRN].who = who;
}

static uint32_t rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return (uint32_t)(rng >> 16);
}

static uint32_t rnd_range(uint32_t lo, uint32_t hi)
{
	return lo + rnd() % (hi - lo + 1u);
}

static bool lost(void)
{
	return rnd() % 100u < loss_pct;
}

/* ── Queue (a binary heap on t) ─────────────────────────────────────────── */

static void push(const struct qe *e)
{
	uint32_t i = nq++;

	zassert_true(nq <= QCAP, "event queue full");
	while (i > 0u && q[(i - 1u) / 2u].t > e->t) {
		q[i] = q[(i - 1u) / 2u];
		i = (i - 1u) / 2u;
	}
	q[i] = *e;
}

static struct qe pop(void)
{
	struct qe top = q[0];
	struct qe last = q[--nq];
	uint32_t i = 0u;

	for (;;) {
		uint32_t c = 2u * i + 1u;

		if (c >= nq) {
			break;
		}
		if (c + 1u < nq && q[c + 1u].t < q[c].t) {
			c++;
		}
		if (q[c].t >= last.t) {
			break;
		}
		q[i] = q[c];
		i = c;
	}
	if (nq > 0u) {
		q[i] = last;
	}
	return top;
}

static void ev(uint64_t t, uint8_t k, uint8_t who)
{
	struct qe e = {.t = t, .k = k, .who = who, .gen = G[who].gen};

	push(&e);
}

/* ── Clocks ─────────────────────────────────────────────────────────────── */

static uint64_t local64(const struct gl *l, uint64_t t)
{
	int64_t us = (int64_t)(t / 1000u);

	return l->off_us + (uint64_t)us + (uint64_t)(us * l->ppm / 1000000);
}

static uint32_t local_us(const struct gl *l, uint64_t t)
{
	return (uint32_t)local64(l, t);
}

/* `us` of the light's clock, in model time. */
static uint64_t local_ns(const struct gl *l, uint32_t us)
{
	return (uint64_t)us * 1000000000ull / (uint64_t)(1000000 + l->ppm);
}

/* radiant_event_rx_ticks() of that clock. */
static uint16_t ticks16(uint64_t us)
{
	return (uint16_t)(((us % 2000000u) * 512u) / 15625u);
}

static uint16_t pos_at(const struct gl *l, uint64_t t)
{
	return radiant_light_master_cycle_pos(&l->lm,
					      light_clock_since(&l->clk, local_us(l, t)));
}

/* ── Lights ─────────────────────────────────────────────────────────────── */

static void nominal(struct gl *l)
{
	struct radiant_profile_light_mode_desc d;

	l->dark_nom_ms = 0u;
	l->lit_nom_ms = 0u;
	zassert_equal(radiant_light_master_mode_desc(&l->lm, l->mode, &d), 0);
	for (uint8_t s = 0u; s < radiant_profile_light_mode_segments(&d); s++) {
		if (d.seg[s] == RADIANT_PROFILE_LIGHT_LEVEL_OFF) {
			l->dark_nom_ms += d.segment_10ms * 10u;
		} else {
			l->lit_nom_ms += d.segment_10ms * 10u;
		}
	}
	l->run_ok = false;
}

static void set_mode(struct gl *l, uint8_t mode)
{
	struct radiant_profile_light_settings s;
	uint8_t b[8];

	memset(&s, 0, sizeof(s));
	s.light_index = 0u;
	s.light_type = RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY;
	s.seq = (uint8_t)(l->lm.seq + 1u) % RADIANT_PROFILE_LIGHT_SEQ_UNINIT;
	s.controller_id = 4u;
	s.beam = mode == 0u ? RADIANT_PROFILE_LIGHT_BEAM_OFF : RADIANT_PROFILE_LIGHT_BEAM_KEEP;
	s.mode = mode;
	s.adjustment = 0xFFu;
	zassert_equal(radiant_profile_light_encode_settings(&s, b), 0);
	/* As the light's own controller would, on its 0x23 (a main forwards a
	 * mode for every light; the scenarios set each light on its own). */
	b[1] = l->kind == K_MAIN ? 1u : 0u;
	(void)radiant_light_master_rx(&l->lm, b);
	l->mode = mode;
	if (mode != 0u) {
		nominal(l);
	}
}

static uint8_t add(uint8_t kind, uint8_t rider, uint16_t dev, uint8_t mode)
{
	struct gl *l = &G[n_g];

	zassert_true(n_g < NL);
	memset(l, 0, sizeof(*l));
	l->kind = kind;
	l->rider = rider;
	l->dev = dev;
	l->mode = mode;
	l->ppm = (int32_t)rnd_range(0u, 100u) - 50;
	l->off_us = ((uint64_t)rnd() << 16) ^ rnd();
	l->period_ns = MSG_NS(1) * 1000000u / (uint64_t)(1000000 + l->ppm);
	return n_g++;
}

static void connect(struct gl *l, uint8_t index, uint8_t n_sec, uint16_t main_dev)
{
	struct radiant_light_action_args a;
	uint8_t c[8] = {0x21u, index, n_sec, 4u, 0x00u, (uint8_t)(main_dev & 0xFFu),
			(uint8_t)(main_dev >> 8), 0x76u};

	zassert_equal(radiant_light_master_rx(&l->lm, c), 0);
	(void)radiant_light_master_action(&l->lm, &a);
}

/* Switch light i on now: a fresh start (nothing is stored). */
static void power_on(uint8_t i)
{
	struct gl *l = &G[i];
	struct radiant_light_master_cfg c;
	bool acked;

	memset(&c, 0, sizeof(c));
	c.light_type = i % 2u == 0u ? RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT
				   : RADIANT_PROFILE_LIGHT_TYPE_HEADLIGHT;
	c.std_modes = RADIANT_PROFILE_LIGHT_MODE_BIT(1) | RADIANT_PROFILE_LIGHT_MODE_BIT(6) |
		      RADIANT_PROFILE_LIGHT_MODE_BIT(7);
	c.beacon_modes = true;
	c.battery_capacity = 0xFFu;
	c.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	c.id.manufacturer_id = (uint16_t)(1u + i * 31u);
	c.id.sw_revision_supplemental = 0xFFu;
	c.device_number = l->dev;
	c.trans_type = 0x75u;
	c.group_sync = true;
	/* A rider's controller stays: no 5.2.5 timeout within a scenario. */
	c.controller_timeout_msgs = UINT16_MAX;
	l->gen++;
	l->tgen++;
	memset(&l->clk, 0, sizeof(l->clk));
	zassert_equal(radiant_light_master_init(&l->lm, &c), 0);
	radiant_light_sync_init(&l->sy, l->dev, (uint32_t)(local64(l, now_ns) / 1000u));
	memset(&l->bcn, 0, sizeof(l->bcn));
	l->bgen++;
	l->on = true;
	l->scan = false;
	if (l->kind == K_MAIN) {
		uint8_t n = 0u;

		for (uint8_t k = 0u; k < n_g; k++) {
			n += G[k].kind == K_SEC && G[k].main == i;
		}
		connect(l, 1u, n, 0u);
		zassert_equal(radiant_light_master_next_shared(&l->lm, l->f24, &acked), 0);
		ev(now_ns + rnd_range(10u, 100u) * MS, E_TX24, i);
	} else if (l->kind == K_SEC) {
		connect(l, l->index, 0xFFu, G[l->main].dev);
	} else if (l->kind == K_FSEC) {
		connect(l, 2u, 0xFFu, 60000u);
	}
	set_mode(l, l->mode);
	radiant_light_master_next(&l->lm, l->f23);
	ev(now_ns + rnd_range(1u, 120u) * MS, E_TX23, i);
	ev(now_ns + rnd_range(0u, 99u) * MS, E_STEP, i);
}

static void power_off(uint8_t i)
{
	G[i].on = false;
	G[i].gen++;
	G[i].tgen++;
	G[i].bgen++;
	G[i].scan = false;
}

/* ── A network formed and ended while the lights run ────────────────────── */

static void run_until(uint64_t t_end);

static void ev24(uint64_t t, uint8_t k, uint8_t who)
{
	struct qe e = {.t = t, .k = k, .who = who, .gen = G[who].gen, .aux = (uint16_t)G[who].ngen};

	push(&e);
}

/* Lights ids[0] (the main) and the others, all on their own until now. */
static void net_form(const uint8_t *ids, uint8_t n)
{
	for (uint8_t k = 0u; k < n; k++) {
		struct gl *l = &G[ids[k]];
		bool acked;

		zassert_equal(l->kind, K_SOLO);
		zassert_equal(l->lm.role, RADIANT_LIGHT_UNCONNECTED);
		l->ngen++;
		light_clock_new_grid(&l->clk); /* set_open_kind() */
		if (k == 0u) {
			uint64_t t = l->last23 + l->period_ns / 2u;

			connect(l, 1u, (uint8_t)(n - 1u), 0u);
			l->kind = K_MAIN;
			(void)radiant_light_master_next_shared(&l->lm, l->f24, &acked);
			while (t < now_ns) {
				t += l->period_ns;
			}
			ev24(t + l->period_ns, E_TX24, ids[0]);
		} else {
			connect(l, (uint8_t)(k + 1u), 0xFFu, G[ids[0]].dev);
			l->kind = K_SEC;
			l->index = (uint8_t)(k + 1u);
			l->main = ids[0];
			l->deaf = now_ns + rnd_range(0u, 3000u) * MS;
			l->heard24 = now_ns;
		}
	}
}

/* A main that was switched off and on gets its Connect again; its secondaries are
 * still in search for it. */
static void net_again(uint8_t main_id, uint8_t n_sec)
{
	struct gl *l = &G[main_id];

	l->kind = K_SOLO;
	power_on(main_id);
	run_until(now_ns + rnd_range(3000u, 15000u) * MS);
	net_form(&main_id, 1u);
	connect(l, 1u, n_sec, 0u);
	(void)radiant_light_master_next_shared(&l->lm, l->f24, &(bool){false});
}

/* The light has left its network: its 0x23 frames are the reference again. */
static void go_solo(struct gl *l)
{
	l->kind = K_SOLO;
	l->ngen++;
	l->tgen++;
	l->last24 = 0u;
	l->next24 = 0u;
	light_clock_new_grid(&l->clk);
}

/* The controller ends the network: the main tells the others (or not all hear it). */
static void net_end(uint8_t main_id)
{
	uint8_t b[8];

	zassert_ok(radiant_profile_light_encode_disconnect(0u, 4u, b));
	zassert_ok(radiant_light_master_rx(&G[main_id].lm, b));
}

static bool in_range(uint8_t a, uint8_t b)
{
	return a == b || range[a][b];
}

static void set_range(uint8_t a, uint8_t b, bool on)
{
	range[a][b] = on;
	range[b][a] = on;
}

/* ── Events ─────────────────────────────────────────────────────────────── */

static void deliver_beacon(uint8_t from, uint64_t t, const uint8_t *body)
{
	for (uint8_t r = 0u; r < n_g; r++) {
		struct gl *l = &G[r];
		struct qe e;

		if (r == from || !l->on || !l->scan || !in_range(G[from].rider, l->rider)) {
			continue;
		}
		e = (struct qe){.t = t + rnd_range(160u, 400u) * 1000u, .k = E_RX23, .who = r,
				.from = from, .gen = l->gen, .air = t,
				.aux = ticks16(local64(l, t))};
		memcpy(e.body, body, 8u);
		push(&e);
	}
}

/* Did light l, scanning, receive the frame light `from` sent at `t`? */
static bool received(struct gl *l, uint8_t from, uint64_t t)
{
	bool overlap = other_fps != 0u &&
		       rnd() % 1000000u < other_fps * 300u / (1u + other_fps * 300u / 1000000u);

	bs.offered++;
	for (uint32_t k = 0u; k < AIRN && k < airw && !overlap; k++) {
		uint32_t i = (airw - 1u - k) % AIRN;
		int64_t d = (int64_t)(air[i].t - t);

		if (d < -2000000) {
			break;
		}
		overlap = d > -150000 && d < 150000 && air[i].who != from &&
			  in_range(air[i].rider, l->rider);
	}
	if (overlap) {
		bs.overlap++;
		return false;
	}
	/* 1.3 ms of arm lead before a slot, 3.7 ms with the reply window. */
#define OWN(last, next) (((last) != 0u && t - (last) < 3700000u) ||                               \
			 ((next) > t && (next) - t < 1300000u))
	/* Its own beacon has no reply window. */
	if (OWN(l->last23, l->next23) || OWN(l->last24, l->next24) ||
	    (l->n_bcn != 0u && t - l->t_bcn < 400000u) ||
	    (l->bcn.open && l->next_b > t && l->next_b - t < 1300000u)) {
		bs.own_slot++;
		return false;
	}
	if (t - l->last_rx < 500000u) {
		bs.dead++;
		return false;
	}
	l->last_rx = t;
	if (lost()) {
		bs.random++;
		return false;
	}
	bs.got++;
	return true;
}

static void ev_beacon(uint64_t t, uint8_t k, uint8_t who)
{
	struct qe e = {.t = t, .k = k, .who = who, .gen = G[who].gen,
		       .aux = (uint16_t)G[who].bgen};

	push(&e);
}

/* main.c's beacon_step(). */
static void beacon_step(struct gl *l, uint8_t i, uint64_t t)
{
	uint32_t now = local_us(l, t);

	switch (light_beacon_step(&l->bcn, &l->lm, now)) {
	case LIGHT_BEACON_OPEN: {
		uint32_t wait;

		light_beacon_plan(&l->bcn, now);
		wait = l->bcn.slot_us - LIGHT_BEACON_PERIOD_US - now;
		zassert_true(wait >= LIGHT_BEACON_LEAD_US &&
				     wait < LIGHT_BEACON_LEAD_US + LIGHT_CLOCK_PERIOD_US,
			     "%u us", wait); /* light_beacon_send()'s range */
		zassert_true(light_beacon_body(&l->bcn, &l->lm, &l->clk, now, l->fb));
		l->bcn.open = true;
		l->bgen++;
		l->next_b = t + local_ns(l, l->bcn.slot_us - now);
		ev_beacon(l->next_b, E_BCN, i);
		break;
	}
	case LIGHT_BEACON_CLOSE:
		l->bcn.open = false;
		l->bgen++;
		break;
	default:
		break;
	}
}

static void sec_timer_restart(struct gl *l, uint8_t i, uint64_t t)
{
	struct qe e;

	l->tgen++;
	e = (struct qe){.t = t + l->period_ns + rnd_range(0u, 400u) * 1000u, .k = E_TIMER,
			.who = i, .gen = l->gen, .aux = (uint16_t)l->tgen};
	push(&e);
}

static void handle(const struct qe *e)
{
	struct gl *l = &G[e->who];
	uint64_t t = e->t;
	bool acked;

	if (e->k == E_SAMPLE || e->k == E_FOREIGN) {
		/* not a light's own */
	} else if (!l->on || e->gen != l->gen) {
		return;
	}
	switch (e->k) {
	case E_TX23:
		if (l->mute23) {
			ev(t + l->period_ns, E_TX23, e->who);
			break;
		}
		air_note(t, l->rider, e->who);
		l->last23 = t;
		l->next23 = t + l->period_ns;
		ev(t + 150000u + rnd_range(0u, 400u) * 1000u, E_EVT23, e->who);
		ev(t + l->period_ns, E_TX23, e->who);
		break;
	case E_EVT23: {
		uint32_t now = local_us(l, t);

		if (l->kind == K_SOLO) {
			light_event_ticks(&l->lm, &l->clk, now);
		}
		radiant_light_master_next(&l->lm, l->f23);
		l->bcn.light_us = now;
		break;
	}
	case E_BCN:
		if (e->aux != (uint16_t)l->bgen) {
			return;
		}
		/* It would go out again if nobody closed the channel. */
		l->next_b = t + local_ns(l, LIGHT_BEACON_PERIOD_US);
		ev_beacon(l->next_b, E_BCN, e->who);
		l->n_again += (uint32_t)(local_us(l, t) - l->bcn.slot_us) > 1000u &&
			      (int32_t)(local_us(l, t) - l->bcn.slot_us) > 0;
		if (rnd() % 20u == 0u) {
			break;
		}
		air_note(t, l->rider, e->who);
		l->n_bcn++;
		l->t_bcn = t;
		l->pos_sent = pos_at(l, t);
		deliver_beacon(e->who, t, l->fb);
		break;
	case E_TX24:
		if (e->aux != (uint16_t)l->ngen) {
			return;
		}
		air_note(t, l->rider, e->who);
		l->last24 = t;
		l->next24 = t + l->period_ns;
		for (uint8_t r = 0u; r < n_g; r++) {
			struct gl *s = &G[r];
			struct qe x;

			if (s->kind != K_SEC || s->main != e->who || !s->on || t < s->deaf ||
			    (l->f24[0] != 0u && l->f24[0] != s->index) || lost()) {
				continue;
			}
			x = (struct qe){.t = t + rnd_range(100u, 400u) * 1000u, .k = E_RX24,
					.who = r, .gen = s->gen};
			memcpy(x.body, l->f24, 8u);
			push(&x);
		}
		ev24(t + 150000u + rnd_range(0u, 400u) * 1000u, E_EVT24, e->who);
		ev24(t + l->period_ns, E_TX24, e->who);
		break;
	case E_EVT24:
		if (e->aux != (uint16_t)l->ngen) {
			return;
		}
		if (light_main_shared_tx(&l->lm, &l->clk, local_us(l, t), l->f24, &acked) != 0 &&
		    l->lm.role == RADIANT_LIGHT_UNCONNECTED) {
			go_solo(l); /* the last Disconnect has gone out */
			break;
		}
		l->bcn.shared_us = local_us(l, t);
		break;
	case E_RX24: {
		uint8_t reply[8];

		if (l->kind == K_SOLO) {
			break;
		}
		(void)light_secondary_rx(&l->lm, &l->clk, local_us(l, t), e->body);
		l->bcn.shared_us = local_us(l, t);
		l->last24 = t;
		l->next24 = t + l->period_ns;
		l->heard24 = t;
		if (l->kind == K_SEC && l->lm.role == RADIANT_LIGHT_UNCONNECTED) {
			go_solo(l); /* told to disconnect */
			break;
		}
		(void)radiant_light_master_next_shared(&l->lm, reply, &acked);
		sec_timer_restart(l, e->who, t);
		break;
	}
	case E_TIMER:
		if (e->aux != (uint16_t)l->tgen) {
			return;
		}
		if (light_clock_timer(&l->clk, local_us(l, t))) {
			radiant_light_master_tick(&l->lm);
		}
		{
			struct qe x = {.t = t + l->period_ns, .k = E_TIMER, .who = e->who,
				       .gen = l->gen, .aux = (uint16_t)l->tgen};
			push(&x);
		}
		break;
	case E_RX23: {
		uint64_t lt = local64(l, t);

		if (e->air != 0u && !received(l, e->from, e->air)) {
			break;
		}
		light_group_rx(&l->lm, &l->sy, &l->clk, (uint32_t)lt, ticks16(lt), e->body,
			       e->aux);
		break;
	}
	case E_STEP:
		if (l->kind == K_SEC && l->heard24 != 0u && t - l->heard24 > 32u * SEC) {
			/* The search has ended (5.2.5). */
			radiant_light_master_shared_lost(&l->lm);
			go_solo(l);
		}
		l->scan = light_group_step(&l->lm, &l->sy, (uint32_t)(local64(l, t) / 1000u));
		beacon_step(l, e->who, t);
		ev(t + rnd_range(100u, 130u) * MS, E_STEP, e->who);
		break;
	default:
		break;
	}
}

/* The foreign main's poll to every K_FSEC light, each message, and the
 * spoofer, on one schedule. */
static uint64_t foreign_next;

static void foreign(uint64_t t)
{
	static const uint8_t poll[8] = {0x02, 0x46, 0xFF, 0xFF, 0xFF, 0x01, 0x01, 0x01};

	for (uint8_t r = 0u; r < n_g; r++) {
		struct qe x;

		if (G[r].kind != K_FSEC || !G[r].on || lost()) {
			continue;
		}
		x = (struct qe){.t = t + rnd_range(100u, 400u) * 1000u, .k = E_RX24, .who = r,
				.gen = G[r].gen};
		memcpy(x.body, poll, 8u);
		push(&x);
	}
	if (spoof_on) {
		static uint16_t dom = 1u;
		struct radiant_light_group g = {.pos = (uint16_t)rnd(), .age = RADIANT_LIGHT_SYNC_AGE_MAX};
		uint8_t b[8];

		if (spoof_flip_domain) {
			dom = (uint16_t)(1u + rnd() % 60000u);
		}
		g.domain = dom;
		if (spoof_target >= 0) {
			g.domain = G[spoof_target].sy.domain;
			g.age = radiant_light_sync_age_code(G[spoof_target].sy.now_ms -
							    G[spoof_target].sy.born_ms);
			g.pos = (uint16_t)(pos_at(&G[spoof_target], t) - 3000u);
		}
		(void)radiant_light_beacon_encode(&g, 0xBADu, b);
		for (uint8_t r = 0u; r < n_g; r++) {
			struct qe x;

			if (!G[r].on || !G[r].scan || !in_range(spoof_rider, G[r].rider) || lost()) {
				continue;
			}
			x = (struct qe){.t = t + 200000u, .k = E_RX23, .who = r, .from = 0xFFu,
					.gen = G[r].gen, .aux = ticks16(local64(&G[r], t))};
			memcpy(x.body, b, 8u);
			push(&x);
		}
	}
}


/* The level checks, every ms: runs measured whole, from a light's first
 * change after it was switched on, set a mode, or (a secondary) first took
 * its main's phase. */
static void sample(uint64_t t)
{
	for (uint8_t i = 0u; i < n_g; i++) {
		struct gl *l = &G[i];
		bool lit;
		int32_t len;

		if (!l->on || l->mode == 0u) {
			l->started = false;
			continue;
		}
		if (l->lm.locked != l->was_locked) {
			/* The first marker's jump: the runs either side are
			 * partial. Measuring starts again at the next edge. */
			l->was_locked = l->lm.locked;
			l->started = false;
		}
		lit = radiant_light_master_level(&l->lm, light_clock_since(&l->clk, local_us(l, t)),
						 NULL) != RADIANT_PROFILE_LIGHT_LEVEL_OFF;
		if (!l->started) {
			l->started = true;
			l->lit = lit;
			l->run_ns = t;
			l->run_ok = false;
			continue;
		}
		if (lit == l->lit) {
			continue;
		}
		len = (int32_t)((t - l->run_ns) / MS);
		if (l->run_ok) {
			int32_t nom = (int32_t)(l->lit ? l->lit_nom_ms : l->dark_nom_ms);

			if (l->lit) {
				l->over_lit_ms = MAX(l->over_lit_ms, len - nom);
			} else {
				l->over_dark_ms = MAX(l->over_dark_ms, len - nom);
			}
			l->cut_ms = MAX(l->cut_ms, nom - len);
		}
		l->lit = lit;
		l->run_ns = t;
		l->run_ok = true;
	}
}

static uint64_t next_sample;

static void run_until(uint64_t t_end)
{
	for (;;) {
		uint64_t t = t_end;
		int what = -1;

		if (nq > 0u && q[0].t < t) {
			t = q[0].t;
			what = 0;
		}
		if (next_sample < t) {
			t = next_sample;
			what = 1;
		}
		if (foreign_next < t) {
			t = foreign_next;
			what = 2;
		}
		now_ns = t;
		if (what < 0) {
			return;
		}
		if (what == 0) {
			struct qe e = pop();

			handle(&e);
		} else if (what == 1) {
			sample(t);
			next_sample += MS;
		} else {
			foreign(t);
			foreign_next += MSG_NS(1);
		}
	}
}

static void sim_reset(uint32_t loss, uint64_t seed)
{
	memset(G, 0, sizeof(G));
	memset(range, 0, sizeof(range));
	n_g = 0u;
	nq = 0u;
	now_ns = SEC;
	next_sample = SEC;
	foreign_next = SEC;
	loss_pct = loss;
	rng = seed | 1u;
	spoof_on = false;
	spoof_flip_domain = false;
	spoof_target = -1;
	airw = 0u;
	other_fps = 0u;
	memset(&bs, 0, sizeof(bs));
}

static void all_in_range(void)
{
	for (uint8_t a = 0u; a < NR; a++) {
		for (uint8_t b = 0u; b < NR; b++) {
			range[a][b] = true;
		}
	}
}

/* Widest cycle-position spread among lights `ids` now, in counts. */
static int32_t spread(const uint8_t *ids, uint8_t n)
{
	uint16_t p0 = pos_at(&G[ids[0]], now_ns);
	int32_t lo = 0;
	int32_t hi = 0;

	for (uint8_t i = 1u; i < n; i++) {
		int32_t d = (int16_t)(uint16_t)(pos_at(&G[ids[i]], now_ns) - p0);

		lo = MIN(lo, d);
		hi = MAX(hi, d);
	}
	return hi - lo;
}

/* Runs to `t_end` in 100 ms steps; the time from which `ids` stayed within
 * 4 ms of each other to the end (NONE: not at the end). */

static uint64_t in_step_from(const uint8_t *ids, uint8_t n, uint64_t t_end)
{
	uint64_t from = NONE;

	while (now_ns < t_end) {
		run_until(MIN(now_ns + 100u * MS, t_end));
		if (spread(ids, n) <= TOL_CNT) {
			if (from == NONE) {
				from = now_ns;
			}
		} else {
			from = NONE;
		}
	}
	return from;
}

static void check_levels(const char *what)
{
	for (uint8_t i = 0u; i < n_g; i++) {
		struct gl *l = &G[i];

		zassert_true(l->over_dark_ms <= 2, "%s: light %u dark %d ms past its mode", what,
			     i, l->over_dark_ms);
		zassert_true(l->over_lit_ms <= 250 + 2, "%s: light %u flash held %d ms", what, i,
			     l->over_lit_ms);
		zassert_true(l->cut_ms <= 20 + 2, "%s: light %u run cut %d ms", what, i,
			     l->cut_ms);
		zassert_equal(l->n_again, 0u, "%s: light %u sent a beacon twice", what, i);
	}
}

static uint32_t switches(uint8_t i)
{
	return G[i].sy.stats.switches;
}

static void report(const char *what, uint64_t from)
{
	TC_PRINT("%s: in step %s %llu ms\n", what, from == NONE ? "never," : "from",
		 from == NONE ? 0ull : (unsigned long long)((from - SEC) / MS));
	for (uint8_t i = 0u; i < n_g; i++) {
		struct gl *l = &G[i];

		TC_PRINT("  light %u kind %u rider %u dev %u: domain %u switches %u large %u "
			 "trips %u windows %u heard %u; dark +%d lit +%d cut %d ms\n",
			 i, l->kind, l->rider, l->dev, l->sy.domain, l->sy.stats.switches,
			 l->sy.stats.large, l->sy.stats.trips, l->sy.stats.windows,
			 l->sy.stats.heard, l->over_dark_ms, l->over_lit_ms, l->cut_ms);
	}
}

/* ── Scenarios ──────────────────────────────────────────────────────────── */

/* Two riders' networks and two lights on their own, each crystal its own,
 * switched on a few seconds apart, in different modes: they come into step,
 * within 60 s of the last at 30 % loss. */
ZTEST(light_group, test_two_networks_and_two_solos)
{
	static const uint32_t loss[] = {0u, 30u, 60u, 90u};

	for (size_t k = 0u; k < ARRAY_SIZE(loss); k++) {
		uint8_t ids[7];
		uint64_t from;
		uint64_t last_on;

		sim_reset(loss[k], 0xA5A5u + k);
		all_in_range();
		ids[0] = add(K_MAIN, 0u, 5001u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
		ids[1] = add(K_SEC, 0u, 5002u, RADIANT_LIGHT_MODE_BEACON);
		G[ids[1]].main = ids[0];
		G[ids[1]].index = 2u;
		ids[2] = add(K_MAIN, 1u, 4001u, RADIANT_LIGHT_MODE_BEACON);
		ids[3] = add(K_SEC, 1u, 4002u, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH);
		G[ids[3]].main = ids[2];
		G[ids[3]].index = 2u;
		ids[4] = add(K_SEC, 1u, 4003u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
		G[ids[4]].main = ids[2];
		G[ids[4]].index = 3u;
		ids[5] = add(K_SOLO, 2u, 3001u, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH);
		ids[6] = add(K_SOLO, 3u, 2001u, RADIANT_LIGHT_MODE_BEACON);
		for (uint8_t i = 0u; i < 7u; i++) {
			run_until(now_ns + rnd_range(500u, 2500u) * MS);
			power_on(ids[i]);
		}
		last_on = now_ns;
		from = in_step_from(ids, 7u, now_ns + 300u * SEC);
		report("two networks + two solos", from);
		if (loss[k] <= 60u) {
			/* At 90 % a secondary can miss 40 markers in a row, go its own
			 * way and jump at the next one: so in half of 200 seeds. */
			check_levels("two networks + two solos");
		}
		if (loss[k] <= 30u) {
			zassert_true(from != NONE && from <= last_on + 60u * SEC,
				     "loss %u%%: not in step within 60 s", loss[k]);
		} else if (loss[k] <= 60u) {
			zassert_true(from != NONE && from <= last_on + 180u * SEC,
				     "loss %u%%: not in step within 3 min", loss[k]);
		}
		for (uint8_t i = 0u; i < 7u; i++) {
			zassert_equal(G[ids[i]].sy.stats.trips, 0u, "loss %u%%: light %u tripped",
				      loss[k], i);
		}
	}
}

/* Three riders in step for 3 min; a fourth switches on and joins, and the
 * group does not move; it leaves, and nothing changes. */
ZTEST(light_group, test_rider_joins_and_leaves)
{
	uint8_t ids[4];
	uint32_t sw[3];
	uint64_t from;

	sim_reset(30u, 0x51u);
	all_in_range();
	ids[0] = add(K_SOLO, 0u, 7001u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	ids[1] = add(K_SOLO, 1u, 7002u, RADIANT_LIGHT_MODE_BEACON);
	ids[2] = add(K_SOLO, 2u, 7003u, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH);
	ids[3] = add(K_SOLO, 3u, 100u, RADIANT_LIGHT_MODE_BEACON); /* the lowest ID */
	for (uint8_t i = 0u; i < 3u; i++) {
		power_on(ids[i]);
		run_until(now_ns + 2u * SEC);
	}
	from = in_step_from(ids, 3u, now_ns + 180u * SEC);
	report("three riders", from);
	zassert_true(from != NONE, "the three never came into step");
	for (uint8_t i = 0u; i < 3u; i++) {
		sw[i] = switches(ids[i]);
	}
	power_on(ids[3]);
	{
		uint64_t on = now_ns;

		from = in_step_from(ids, 4u, now_ns + 60u * SEC);
		report("rider joins", from);
		zassert_true(from != NONE && from - on <= 30u * SEC, "the newcomer is not in step");
		zassert_equal(switches(ids[3]), 1u, "the newcomer switched once");
		zassert_equal(G[ids[3]].sy.domain, G[ids[0]].sy.domain);
		for (uint8_t i = 0u; i < 3u; i++) {
			zassert_equal(switches(ids[i]), sw[i], "light %u moved to the newcomer", i);
			zassert_equal(G[ids[i]].sy.stats.large, 0u);
		}
	}
	power_off(ids[3]);
	from = in_step_from(ids, 3u, now_ns + 60u * SEC);
	zassert_true(from != NONE);
	check_levels("rider joins and leaves");
}

/* Two groups formed apart meet: the younger moves, once each, by holding. */
ZTEST(light_group, test_two_groups_merge_younger_moves_once)
{
	uint8_t ids[4];
	uint64_t from;

	sim_reset(30u, 0x52u);
	set_range(0u, 1u, true);
	set_range(2u, 3u, true);
	ids[0] = add(K_SOLO, 0u, 9001u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	ids[1] = add(K_SOLO, 1u, 9002u, RADIANT_LIGHT_MODE_BEACON);
	ids[2] = add(K_SOLO, 2u, 10u, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH); /* lower IDs */
	ids[3] = add(K_SOLO, 3u, 11u, RADIANT_LIGHT_MODE_BEACON);
	power_on(ids[0]);
	power_on(ids[1]);
	run_until(now_ns + 180u * SEC);
	power_on(ids[2]);
	power_on(ids[3]);
	run_until(now_ns + 120u * SEC);
	zassert_true(spread(&ids[0], 2u) <= TOL_CNT && spread(&ids[2], 2u) <= TOL_CNT);
	all_in_range();
	{
		uint32_t s0 = switches(ids[0]);
		uint32_t s1 = switches(ids[1]);
		uint32_t s2 = switches(ids[2]);
		uint32_t s3 = switches(ids[3]);

		from = in_step_from(ids, 4u, now_ns + 120u * SEC);
		report("two groups merge", from);
		zassert_true(from != NONE, "not merged");
		zassert_equal(switches(ids[0]), s0, "the older group moved");
		zassert_equal(switches(ids[1]), s1, "the older group moved");
		zassert_equal(switches(ids[2]), s2 + 1u, "the younger did not switch once");
		zassert_equal(switches(ids[3]), s3 + 1u, "the younger did not switch once");
	}
	check_levels("two groups merge");
}

/* The founder leaves: the domain lives on in its members. */
ZTEST(light_group, test_founder_leaves)
{
	uint8_t ids[3];
	uint16_t dom;
	uint64_t from;

	sim_reset(30u, 0x53u);
	all_in_range();
	ids[0] = add(K_SOLO, 0u, 20u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH); /* founder */
	ids[1] = add(K_SOLO, 1u, 21u, RADIANT_LIGHT_MODE_BEACON);
	ids[2] = add(K_SOLO, 2u, 22u, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH);
	for (uint8_t i = 0u; i < 3u; i++) {
		power_on(ids[i]);
	}
	(void)in_step_from(ids, 3u, now_ns + 120u * SEC);
	dom = G[ids[1]].sy.domain;
	zassert_equal(dom, 20u);
	power_off(ids[0]);
	from = in_step_from(&ids[1], 2u, now_ns + 600u * SEC);
	report("founder leaves", from);
	zassert_true(from != NONE);
	zassert_equal(G[ids[1]].sy.domain, dom, "the domain survives its founder");
	zassert_equal(G[ids[2]].sy.domain, dom);
	check_levels("founder leaves");
}

/* A spoofer with the oldest age, a new domain each message and a random
 * phase: never adopted. */
ZTEST(light_group, test_spoofer_flipping_domains)
{
	uint8_t ids[3];
	uint64_t from;

	sim_reset(30u, 0x54u);
	all_in_range();
	for (uint8_t i = 0u; i < 3u; i++) {
		ids[i] = add(K_SOLO, i, (uint16_t)(300u + i), RADIANT_LIGHT_MODE_BEACON);
		power_on(ids[i]);
	}
	spoof_on = true;
	spoof_rider = 3u;
	spoof_flip_domain = true;
	from = in_step_from(ids, 3u, now_ns + 300u * SEC);
	report("spoofer flipping domains", from);
	zassert_true(from != NONE);
	for (uint8_t i = 0u; i < 3u; i++) {
		zassert_true(switches(ids[i]) <= 2u, "light %u followed the spoofer", i);
		zassert_true(G[ids[i]].sy.domain >= 300u && G[ids[i]].sy.domain <= 302u);
	}
	/* The same domain, a jumping phase: never consistent, never adopted. */
	spoof_flip_domain = false;
	from = in_step_from(ids, 3u, now_ns + 300u * SEC);
	zassert_true(from != NONE);
	for (uint8_t i = 0u; i < 3u; i++) {
		zassert_true(G[ids[i]].sy.domain >= 300u && G[ids[i]].sy.domain <= 302u);
	}
	check_levels("spoofer");
}

/* What a stranger's beacons can do: move the flash timing within the rules, or
 * turn sync off for a while. An hour of three kinds: a new domain each frame;
 * one domain with a jumping phase; the light's own domain, 92 ms out. A light's
 * mode, role and network stay, and a brake shows at once. */
ZTEST(light_group, test_a_stranger_moves_only_the_timing)
{
	uint8_t ids[3];
	uint8_t n_sec[3];

	sim_reset(10u, 0x64u);
	all_in_range();
	ids[0] = add(K_MAIN, 0u, 5001u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	ids[1] = add(K_SEC, 0u, 5002u, RADIANT_LIGHT_MODE_BEACON);
	G[ids[1]].main = ids[0];
	G[ids[1]].index = 2u;
	ids[2] = add(K_SOLO, 1u, 3001u, RADIANT_LIGHT_MODE_BEACON);
	for (uint8_t i = 0u; i < 3u; i++) {
		power_on(ids[i]);
		n_sec[i] = G[ids[i]].lm.n_secondaries;
	}
	zassert_equal(n_sec[0], 1u);
	spoof_on = true;
	spoof_rider = 2u;
	for (uint32_t s = 0u; s < 3600u; s++) {
		spoof_flip_domain = s < 1200u;
		spoof_target = s < 2400u ? -1 : ids[2];
		run_until(now_ns + 1u * SEC + rnd_range(0u, 100u) * MS);
		for (uint8_t i = 0u; i < 3u; i++) {
			struct gl *l = &G[ids[i]];
			uint32_t us = light_clock_since(&l->clk, local_us(l, now_ns));

			zassert_equal(l->lm.mode, l->mode);
			zassert_equal(l->lm.role, i == 0u   ? RADIANT_LIGHT_MAIN
						  : i == 1u ? RADIANT_LIGHT_SECONDARY
							    : RADIANT_LIGHT_UNCONNECTED);
			zassert_equal(l->lm.n_secondaries, n_sec[i], "light %u", i);
			zassert_equal(radiant_light_master_overrides(&l->lm), 0u);
			zassert_ok(radiant_light_master_override(&l->lm,
								 RADIANT_LIGHT_OVR_BRAKE_LOCAL,
								 RADIANT_PROFILE_LIGHT_LEVEL_HIGH,
								 RADIANT_LIGHT_OVR_UNTIL_CLEARED));
			zassert_equal(radiant_light_master_output(&l->lm, us),
				      RADIANT_PROFILE_LIGHT_LEVEL_HIGH, "no brake");
			zassert_ok(radiant_light_master_override(
				&l->lm, RADIANT_LIGHT_OVR_BRAKE_LOCAL,
				RADIANT_PROFILE_LIGHT_LEVEL_OFF, 0u));
		}
	}
	zassert_true(G[ids[2]].sy.stats.trips > 0u, "the last kind ends in the breaker");
	check_levels("stranger");
}

/* Two riders in step split, then meet again: after 3 min (one domain, up to
 * 18 ms apart) they average back; after 60 min (each a new domain, up to
 * ~360 ms apart) the younger moves once, by holding. */
ZTEST(light_group, test_separation_and_rejoin)
{
	static const uint32_t split_s[] = {180u, 3600u};

	for (size_t k = 0u; k < ARRAY_SIZE(split_s); k++) {
		uint8_t ids[2];
		uint64_t from;
		uint32_t sw;

		sim_reset(30u, 0x55u + k);
		all_in_range();
		ids[0] = add(K_SOLO, 0u, 401u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
		ids[1] = add(K_SOLO, 1u, 402u, RADIANT_LIGHT_MODE_BEACON);
		G[ids[0]].ppm = 50;
		G[ids[0]].period_ns = MSG_NS(1) * 1000000u / 1000050u;
		G[ids[1]].ppm = -50;
		G[ids[1]].period_ns = MSG_NS(1) * 1000000u / 999950u;
		power_on(ids[0]);
		power_on(ids[1]);
		zassert_true(in_step_from(ids, 2u, now_ns + 120u * SEC) != NONE);
		sw = switches(ids[0]) + switches(ids[1]);
		set_range(0u, 1u, false);
		run_until(now_ns + (uint64_t)split_s[k] * SEC);
		TC_PRINT("split %u s: %d counts apart\n", split_s[k], spread(ids, 2u));
		set_range(0u, 1u, true);
		from = in_step_from(ids, 2u, now_ns + 90u * SEC);
		report(k == 0u ? "split 3 min" : "split 60 min", from);
		zassert_true(from != NONE, "split %u s: not back in step", split_s[k]);
		if (k == 0u) {
			zassert_equal(switches(ids[0]) + switches(ids[1]), sw, "one domain");
		} else {
			zassert_equal(switches(ids[0]) + switches(ids[1]), sw + 1u,
				      "the younger moved, once");
		}
		check_levels("separation");
	}
}

/* A group splits in two for 60 min: each half keeps the domain (its members
 * hear each other), and on meeting again the lights ahead hold once. */
ZTEST(light_group, test_subgroups_split_and_rejoin)
{
	uint8_t ids[4];
	uint64_t from;

	sim_reset(30u, 0x57u);
	all_in_range();
	for (uint8_t i = 0u; i < 4u; i++) {
		ids[i] = add(K_SOLO, i, (uint16_t)(500u + i), RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
		G[ids[i]].ppm = i < 2u ? 50 : -50;
		G[ids[i]].period_ns = MSG_NS(1) * 1000000u / (uint64_t)(1000000 + G[ids[i]].ppm);
		power_on(ids[i]);
	}
	zassert_true(in_step_from(ids, 4u, now_ns + 120u * SEC) != NONE);
	memset(range, 0, sizeof(range));
	set_range(0u, 1u, true);
	set_range(2u, 3u, true);
	run_until(now_ns + 3600u * SEC);
	zassert_equal(G[ids[0]].sy.domain, G[ids[2]].sy.domain, "each half kept the domain");
	TC_PRINT("subgroups: %d counts apart\n", spread(ids, 4u));
	all_in_range();
	from = in_step_from(ids, 4u, now_ns + 120u * SEC);
	report("subgroups rejoin", from);
	zassert_true(from != NONE);
	for (uint8_t i = 0u; i < 4u; i++) {
		zassert_equal(G[ids[i]].sy.stats.trips, 0u);
	}
	check_levels("subgroups");
}

/* A lone rider from a long ride (10 min alone) meets a group formed 20 min
 * ago: the rider joins, the group does not move. An oncoming rider heard
 * for 5 s changes nothing on either side. */
ZTEST(light_group, test_lone_rider_and_oncoming_rider)
{
	uint8_t ids[3];
	uint64_t from;

	sim_reset(30u, 0x58u);
	set_range(1u, 2u, true);
	ids[0] = add(K_SOLO, 0u, 1u, RADIANT_LIGHT_MODE_BEACON); /* lowest ID: no tie help */
	ids[1] = add(K_SOLO, 1u, 600u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	ids[2] = add(K_SOLO, 2u, 601u, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH);
	power_on(ids[1]);
	power_on(ids[2]);
	run_until(now_ns + 600u * SEC);
	power_on(ids[0]);
	run_until(now_ns + 600u * SEC); /* the group is 20 min old, the rider 10 */
	{
		uint32_t s1 = switches(ids[1]);
		uint32_t s2 = switches(ids[2]);

		/* Oncoming: 5 s in range. */
		set_range(0u, 1u, true);
		set_range(0u, 2u, true);
		run_until(now_ns + 5u * SEC);
		set_range(0u, 1u, false);
		set_range(0u, 2u, false);
		run_until(now_ns + 60u * SEC);
		zassert_equal(switches(ids[0]), 0u, "oncoming: the rider switched");
		zassert_equal(switches(ids[1]), s1, "oncoming: the group switched");
		/* Joins for good. */
		all_in_range();
		from = in_step_from(ids, 3u, now_ns + 90u * SEC);
		report("lone rider", from);
		zassert_true(from != NONE);
		zassert_equal(switches(ids[0]), 1u);
		zassert_equal(switches(ids[1]), s1, "the group moved to the rider");
		zassert_equal(switches(ids[2]), s2);
	}
	check_levels("lone rider");
}

/* Two RadiANT secondaries under a foreign main (polls, no marker) join the
 * group after 10 s, and so come into step with each other too. */
ZTEST(light_group, test_secondaries_under_a_foreign_main_join)
{
	uint8_t ids[3];
	uint64_t from;

	sim_reset(30u, 0x59u);
	all_in_range();
	ids[0] = add(K_SOLO, 1u, 50u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	ids[1] = add(K_FSEC, 0u, 51u, RADIANT_LIGHT_MODE_BEACON);
	ids[2] = add(K_FSEC, 0u, 52u, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH);
	for (uint8_t i = 0u; i < 3u; i++) {
		power_on(ids[i]);
	}
	run_until(now_ns + 5u * SEC);
	zassert_equal(radiant_light_master_group_role(&G[ids[1]].lm), RADIANT_LIGHT_SYNC_OFF,
		      "waits 10 s for a marker");
	run_until(now_ns + 7u * SEC);
	zassert_equal(radiant_light_master_group_role(&G[ids[1]].lm), RADIANT_LIGHT_SYNC_LEAD,
		      "no marker in 10 s: leads");
	from = in_step_from(ids, 3u, now_ns + 120u * SEC);
	report("foreign main", from);
	zassert_true(from != NONE);
	check_levels("foreign main");
}

/* 0xFA off on a main: it and its secondaries stop their beacons, the rest of
 * the group keeps its phase, the network keeps its own; on again, it
 * rejoins. */
ZTEST(light_group, test_group_cmd_off_on_a_main)
{
	struct radiant_light_group_cmd c = {.index = 1u, .seq = 5u, .on = false};
	uint8_t ids[4];
	uint8_t b[8];
	uint64_t from;
	uint32_t sent;

	sim_reset(30u, 0x5Au);
	all_in_range();
	ids[0] = add(K_MAIN, 0u, 800u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	ids[1] = add(K_SEC, 0u, 801u, RADIANT_LIGHT_MODE_BEACON);
	G[ids[1]].main = ids[0];
	G[ids[1]].index = 2u;
	ids[2] = add(K_SOLO, 1u, 802u, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH);
	ids[3] = add(K_SOLO, 2u, 803u, RADIANT_LIGHT_MODE_BEACON);
	for (uint8_t i = 0u; i < 4u; i++) {
		power_on(ids[i]);
	}
	zassert_true(in_step_from(ids, 4u, now_ns + 120u * SEC) != NONE);
	(void)radiant_light_group_cmd_encode(&c, b);
	zassert_equal(radiant_light_master_rx(&G[ids[0]].lm, b), 0);
	run_until(now_ns + 5u * SEC);
	sent = G[ids[0]].n_bcn + G[ids[1]].n_bcn;
	zassert_true(sent > 0u);
	run_until(now_ns + 10u * SEC);
	zassert_equal(G[ids[0]].n_bcn + G[ids[1]].n_bcn, sent, "beacons from the network after off");
	zassert_equal(radiant_light_master_group_role(&G[ids[1]].lm), RADIANT_LIGHT_SYNC_OFF,
		      "the secondary follows its main's off");
	from = in_step_from(&ids[2], 2u, now_ns + 300u * SEC);
	zassert_true(from != NONE, "the rest of the group lost its phase");
	from = in_step_from(ids, 2u, now_ns + 10u * SEC);
	zassert_true(from != NONE, "the network lost its own phase");
	c.on = true;
	c.seq = 6u;
	(void)radiant_light_group_cmd_encode(&c, b);
	zassert_equal(radiant_light_master_rx(&G[ids[0]].lm, b), 0);
	from = in_step_from(ids, 4u, now_ns + 90u * SEC);
	report("0xFA off then on", from);
	zassert_true(from != NONE, "did not rejoin");
	check_levels("0xFA");
}

/* The bench's test 5b (2026-12-30): two lights lose their main, which was
 * switched off and on, 32 s later. Each light goes back to its own 0x23 frames; their
 * flashes stepped by up to half a message, and two such steps in 10 min
 * switched group sync off. Then the same with another main, a few minutes on. */
ZTEST(light_group, test_a_lost_main_leaves_the_phase)
{
	uint32_t large = 0u, trips = 0u, late = 0u;
	int32_t worst = 0;

	for (uint32_t s = 0u; s < 40u; s++) {
		uint8_t ids[3];

		sim_reset(10u, 0x5B00u + 977u * s);
		all_in_range();
		for (uint8_t i = 0u; i < 3u; i++) {
			ids[i] = add(K_SOLO, i, (uint16_t)(1000u + rnd() % 60000u),
				     RADIANT_LIGHT_MODE_BEACON);
			power_on(ids[i]);
		}
		run_until(now_ns + 60u * SEC);
		for (uint8_t k = 0u; k < 2u; k++) {
			uint8_t net[3] = {ids[k], ids[(k + 1u) % 3u], ids[(k + 2u) % 3u]};
			uint8_t left = 2u;

			net_form(net, 3u);
			run_until(now_ns + 25u * SEC);
			zassert_true(G[net[1]].lm.locked && G[net[2]].lm.locked);
			power_off(net[0]);
			run_until(now_ns + 2u * SEC);
			G[net[0]].kind = K_SOLO;
			power_on(net[0]);
			while (left != 0u) {
				uint16_t p[2] = {pos_at(&G[net[1]], now_ns), pos_at(&G[net[2]], now_ns)};
				bool sec[2] = {G[net[1]].kind == K_SEC, G[net[2]].kind == K_SEC};

				/* The place expected 0.4 s on, across the change. */
				run_until(now_ns + 400u * MS);
				for (uint8_t i = 0u; i < 2u; i++) {
					struct gl *l = &G[net[1u + i]];
					int32_t d = (int16_t)(uint16_t)(pos_at(l, now_ns) - p[i] -
									32768u * 2u / 5u);

					if (sec[i] && l->kind == K_SOLO) {
						left--;
						worst = MAX(worst, d < 0 ? -d : d);
					}
				}
			}
			run_until(now_ns + 110u * SEC);
			late += spread(ids, 3u) > TOL_CNT ? 1u : 0u;
		}
		for (uint8_t i = 0u; i < 3u; i++) {
			large += G[ids[i]].sy.stats.large;
			trips += G[ids[i]].sy.stats.trips;
		}
	}
	TC_PRINT("lost main: worst step %d us, %u large, %u trips, %u of 80 not in step\n",
		 (int)(worst * 15625 / 512), large, trips, late);
	zassert_true(worst <= 40, "%d counts", worst); /* 1.2 ms, a small correction's included */
	zassert_equal(large, 0u, "%u", large);
	zassert_equal(trips, 0u, "%u", trips);
	zassert_equal(late, 0u, "%u", late);
}

/* The main is switched off and on again, and its network goes on, twice in 10 min;
 * a rider alone is beside it. The secondaries take the main's new phase, which is
 * no reason for the others to move. */
ZTEST(light_group, test_main_off_and_on_twice)
{
	uint32_t large = 0u, trips = 0u, late = 0u;

	for (uint32_t s = 0u; s < 40u; s++) {
		uint8_t ids[4];

		sim_reset(20u, 0x0FF0u + 613u * s);
		all_in_range();
		for (uint8_t i = 0u; i < 4u; i++) {
			ids[i] = add(K_SOLO, i / 3u, (uint16_t)(1000u + rnd() % 60000u),
				     RADIANT_LIGHT_MODE_BEACON);
			power_on(ids[i]);
		}
		run_until(now_ns + rnd_range(70u, 300u) * SEC);
		net_form(ids, 3u);
		for (uint8_t k = 0u; k < 2u; k++) {
			run_until(now_ns + rnd_range(30u, 200u) * SEC);
			power_off(ids[0]);
			run_until(now_ns + rnd_range(1u, 8u) * SEC);
			net_again(ids[0], 2u);
			run_until(now_ns + 90u * SEC);
			late += spread(ids, 4u) > TOL_CNT ? 1u : 0u;
		}
		for (uint8_t i = 0u; i < 4u; i++) {
			large += G[ids[i]].sy.stats.large;
			trips += G[ids[i]].sy.stats.trips;
		}
	}
	TC_PRINT("main off and on: 40 seeds, %u large, %u trips, %u of 80 not in step in 90 s\n",
		 large, trips, late);
	zassert_equal(trips, 0u, "%u", trips);
	zassert_equal(late, 0u, "%u", late);
}

/* An hour of a ride: a network of three, with a rider alone beside it, is formed
 * and ended every few minutes, its lights change mode and one is switched off and
 * on. Halfway another group comes by for some minutes. Nobody's breaker trips. */
ZTEST(light_group, test_an_ordinary_ride)
{
	uint32_t large = 0u, trips = 0u, flips = 0u;

	for (uint32_t s = 0u; s < 20u; s++) {
		static const uint8_t modes[3] = {RADIANT_LIGHT_MODE_BEACON,
						 RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH,
						 RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH};
		uint8_t ids[6];

		sim_reset(20u, 0x91DEu + 1231u * s);
		for (uint8_t i = 0u; i < 6u; i++) {
			ids[i] = add(K_SOLO, i < 3u ? 0u : (uint8_t)(i - 2u),
				     (uint16_t)(1000u + rnd() % 60000u), modes[i % 3u]);
			run_until(now_ns + rnd_range(200u, 3000u) * MS);
			power_on(ids[i]);
		}
		set_range(0u, 1u, true); /* the rider alone */
		set_range(2u, 3u, true); /* the other group */
		for (uint32_t k = 0u; k < 15u; k++) {
			uint8_t net[3] = {ids[k % 3u], ids[(k + 1u) % 3u], ids[(k + 2u) % 3u]};
			uint8_t i = ids[rnd() % 4u];

			if (k == 7u || k == 10u) {
				for (uint8_t a = 0u; a < 2u; a++) {
					set_range(a, 2u, k == 7u);
					set_range(a, 3u, k == 7u);
				}
			}
			net_form(net, 3u);
			run_until(now_ns + rnd_range(20u, 120u) * SEC);
			set_mode(&G[i], modes[rnd() % 3u]);
			run_until(now_ns + rnd_range(5u, 60u) * SEC);
			if (k % 3u == 2u) {
				/* A dead battery: the others search, and give up. */
				power_off(net[0]);
				run_until(now_ns + 40u * SEC);
				G[net[0]].kind = K_SOLO;
				power_on(net[0]);
			} else {
				net_end(net[0]);
				run_until(now_ns + 40u * SEC);
			}
			run_until(now_ns + rnd_range(10u, 60u) * SEC);
			for (uint8_t a = 0u; a < 3u; a++) {
				zassert_equal(G[net[a]].kind, K_SOLO, "seed %u, %u: light %u", s, k, a);
			}
		}
		for (uint8_t i = 0u; i < 6u; i++) {
			large += G[ids[i]].sy.stats.large;
			trips += G[ids[i]].sy.stats.trips;
			flips += G[ids[i]].sy.stats.flip_backs;
		}
	}
	TC_PRINT("ordinary ride: 20 h, %u large, %u flip-backs, %u trips\n", large, flips, trips);
	zassert_equal(trips, 0u, "%u", trips);
}

/* A paceline longer than radio range: A hears B, B hears C, A never C. */
ZTEST(light_group, test_chain)
{
	uint8_t ids[4];
	uint64_t from;

	sim_reset(30u, 0x5Bu);
	for (uint8_t i = 0u; i < 3u; i++) {
		set_range(i, (uint8_t)(i + 1u), true);
	}
	for (uint8_t i = 0u; i < 4u; i++) {
		ids[i] = add(K_SOLO, i, (uint16_t)(900u - i * 100u),
			     i % 2u ? RADIANT_LIGHT_MODE_BEACON : RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
		power_on(ids[i]);
		run_until(now_ns + 1u * SEC);
	}
	from = in_step_from(ids, 4u, now_ns + 240u * SEC);
	report("chain", from);
	zassert_true(from != NONE, "the end of the chain never came into step");
	check_levels("chain");
}

/* A buggy member forever claiming the light is 91 ms ahead: large
 * corrections, the breaker trips within 10 min, the light runs on its own
 * for 30 min (no scan, no beacon), then rejoins. */
ZTEST(light_group, test_breaker_trips_on_a_flipping_peer)
{
	uint8_t a;
	uint64_t t_trip = NONE;
	bool scanned = false;

	sim_reset(0u, 0x5Cu);
	all_in_range();
	a = add(K_SOLO, 0u, 77u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	power_on(a);
	spoof_on = true;
	spoof_rider = 1u;
	spoof_target = a;
	while (now_ns < 700u * SEC && t_trip == NONE) {
		run_until(now_ns + SEC);
		if (G[a].sy.stats.trips > 0u) {
			t_trip = now_ns;
		}
	}
	zassert_true(t_trip != NONE && t_trip <= SEC + 600u * SEC, "no trip within 10 min");
	spoof_on = false;
	while (now_ns < t_trip + 1790u * SEC) {
		run_until(now_ns + SEC);
		scanned = scanned || G[a].scan;
	}
	zassert_false(scanned, "scanned while tripped");
	run_until(t_trip + 1830u * SEC);
	zassert_false(G[a].sy.tripped, "not back after 30 min");
	check_levels("breaker");
}

/* Switch-on next to a group in step: adopted within 15 s, no hold over
 * 250 ms. The whole group asleep, woken at different times: the first one
 * on (a minute before the rest) is the domain. */
ZTEST(light_group, test_switch_on_and_wake)
{
	uint8_t ids[3];
	uint64_t on;

	sim_reset(30u, 0x5Du);
	all_in_range();
	ids[0] = add(K_SOLO, 0u, 900u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	ids[1] = add(K_SOLO, 1u, 901u, RADIANT_LIGHT_MODE_BEACON);
	ids[2] = add(K_SOLO, 2u, 5u, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH);
	power_on(ids[0]);
	power_on(ids[1]);
	zassert_true(in_step_from(ids, 2u, now_ns + 120u * SEC) != NONE);
	power_on(ids[2]);
	on = now_ns;
	while (switches(ids[2]) == 0u && now_ns < on + 15u * SEC) {
		run_until(now_ns + 100u * MS);
	}
	zassert_equal(switches(ids[2]), 1u, "not adopted within 15 s");
	check_levels("switch-on");

	/* Everyone asleep; the highest ID wakes first, the rest 70 s on. */
	for (uint8_t i = 0u; i < 3u; i++) {
		power_off(ids[i]);
	}
	run_until(now_ns + 60u * SEC);
	power_on(ids[1]);
	run_until(now_ns + 70u * SEC);
	power_on(ids[2]);
	run_until(now_ns + 3u * SEC);
	power_on(ids[0]);
	zassert_true(in_step_from(ids, 3u, now_ns + 90u * SEC) != NONE);
	zassert_equal(G[ids[0]].sy.domain, 901u, "the first one woken is the domain");
	zassert_equal(G[ids[2]].sy.domain, 901u);
	check_levels("wake");
}

/* Mode 0 (off, still connected): no beacon, no scan; a lit mode again: back
 * in step within 15 s. */
ZTEST(light_group, test_mode_0_then_lit)
{
	uint8_t ids[2];
	uint32_t sent;
	bool scanned = false;
	uint64_t on;

	sim_reset(30u, 0x5Eu);
	all_in_range();
	ids[0] = add(K_SOLO, 0u, 1000u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	ids[1] = add(K_SOLO, 1u, 1001u, RADIANT_LIGHT_MODE_BEACON);
	power_on(ids[0]);
	power_on(ids[1]);
	zassert_true(in_step_from(ids, 2u, now_ns + 120u * SEC) != NONE);
	set_mode(&G[ids[1]], 0u);
	run_until(now_ns + 2u * SEC);
	sent = G[ids[1]].n_bcn;
	zassert_true(sent > 0u);
	for (int k = 0; k < 2000; k++) {
		run_until(now_ns + 30u * MS);
		scanned = scanned || G[ids[1]].scan;
	}
	zassert_equal(G[ids[1]].n_bcn, sent);
	zassert_false(scanned);
	set_mode(&G[ids[1]], RADIANT_LIGHT_MODE_BEACON);
	on = now_ns;
	while (now_ns < on + 15u * SEC) {
		run_until(now_ns + 100u * MS);
	}
	zassert_true(spread(ids, 2u) <= TOL_CNT, "not back in step within 15 s");
	check_levels("mode 0");
}

/* Crowds of riders with a light each, switched on within 3 s a piece, 30 %
 * random loss, and `other_fps` frames of their sensors on the channel: in step
 * within 5 min of the last one, and no breaker trips. */
ZTEST(light_group, test_crowds)
{
	static const uint8_t sizes[] = {2u, 5u, 10u, 20u};

	for (size_t i = 0u; i < ARRAY_SIZE(sizes); i++) {
		uint32_t worst = 0u;
		uint32_t sum = 0u;
		uint32_t n = sizes[i];

		for (uint32_t k = 0u; k < 5u; k++) {
			uint8_t ids[NL];
			uint64_t last_on;
			uint64_t from;

			sim_reset(30u, 0x9001u + 7919u * k + n);
			other_fps = n * 28u;
			all_in_range();
			for (uint8_t j = 0u; j < n; j++) {
				ids[j] = add(K_SOLO, j, (uint16_t)(1000u + rnd() % 60000u),
					     RADIANT_LIGHT_MODE_BEACON);
			}
			for (uint8_t j = 0u; j < n; j++) {
				run_until(now_ns + rnd_range(0u, 3000u) * MS);
				power_on(ids[j]);
			}
			last_on = now_ns;
			from = in_step_from(ids, (uint8_t)n, now_ns + 300u * SEC);
			zassert_true(from != NONE, "%u riders, run %u: not in step", n, k);
			for (uint8_t j = 0u; j < n; j++) {
				zassert_equal(G[ids[j]].sy.stats.trips, 0u);
			}
			check_levels("crowd");
			sum += (uint32_t)((from - last_on) / SEC);
			worst = MAX(worst, (uint32_t)((from - last_on) / SEC));
		}
		TC_PRINT("%u riders: in step after %u s (mean), %u s (worst of 5); last run: "
			 "beacons %u, got %u, overlap %u, own slot %u, dead %u, random %u\n",
			 n, sum / 5u, worst, bs.offered, bs.got, bs.overlap, bs.own_slot, bs.dead,
			 bs.random);
	}
}

/* The beacons of a main, its secondary and a light on its own, for 6 h (the
 * secondary's slot drifts through its main's): each keeps clear of
 * the light's own slots, falls anywhere else in the message period, and comes
 * 0.3-0.75 s after the last, so that every scan window of 1.1 s has one. Each
 * carries its sender's number, whether it relays a main's phase, and the
 * position the light shows then, within 20 ms (a small correction made after
 * it was planned). */
#define BINS 16u
ZTEST(light_group, test_beacon_slot_and_page)
{
	uint8_t ids[3];
	uint32_t nearest = UINT32_MAX;
	uint32_t bins[3][BINS] = {0};
	uint64_t last[3] = {0};
	uint64_t shortest = UINT64_MAX;
	uint64_t longest = 0u;

	sim_reset(0u, 0x5Fu);
	all_in_range();
	ids[0] = add(K_MAIN, 0u, 5001u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	ids[1] = add(K_SEC, 0u, 5002u, RADIANT_LIGHT_MODE_BEACON);
	G[ids[1]].main = ids[0];
	G[ids[1]].index = 2u;
	/* 100 ppm: one slot goes through the other every 21 min. */
	for (uint8_t i = 0u; i < 2u; i++) {
		G[ids[i]].ppm = i == 0u ? 50 : -50;
		G[ids[i]].period_ns = MSG_NS(1) * 1000000u / (uint64_t)(1000000 + G[ids[i]].ppm);
	}
	ids[2] = add(K_SOLO, 1u, 3001u, RADIANT_LIGHT_MODE_BEACON);
	for (uint8_t i = 0u; i < 3u; i++) {
		power_on(ids[i]);
		run_until(now_ns + 90u * SEC); /* a group, then a joiner that holds */
	}
	while (now_ns < 6u * 3600u * SEC) {
		static const uint8_t alive[8] = {RADIANT_PROFILE_LIGHT_PAGE_MAIN_ID};
		uint32_t before[3];

		/* A controller that stays, or the main lets its secondary go. */
		(void)radiant_light_master_rx(&G[ids[0]].lm, alive);
		for (uint8_t i = 0u; i < 3u; i++) {
			before[i] = G[ids[i]].n_bcn;
		}
		run_until(now_ns + 1u * MS);
		for (uint8_t i = 0u; i < 3u; i++) {
			struct gl *l = &G[ids[i]];
			struct radiant_light_group g;
			uint16_t from;

			if (l->n_bcn == before[i]) {
				continue;
			}
			zassert_equal(radiant_light_beacon_decode(l->fb, &g, &from), 0);
			zassert_equal(from, l->dev);
			zassert_equal(g.relay, i == 1u, "light %u at %llu ms", i,
				      (unsigned long long)(now_ns / MS));
			zassert_within((int16_t)(uint16_t)(l->pos_sent - g.pos), 0,
				       RADIANT_LIGHT_SYNC_SMALL + 33, "light %u at %llu ms", i,
				       (unsigned long long)(now_ns / MS));
			nearest = MIN(nearest, light_slot_gap_us(l->bcn.slot_us, l->bcn.light_us));
			if (l->bcn.shared_us != 0u) {
				nearest = MIN(nearest, light_slot_gap_us(l->bcn.slot_us,
									 l->bcn.shared_us));
			}
			bins[i][(uint32_t)(l->bcn.slot_us - l->bcn.light_us) %
				LIGHT_CLOCK_PERIOD_US * BINS / LIGHT_CLOCK_PERIOD_US]++;
			if (last[i] != 0u) {
				shortest = MIN(shortest, l->t_bcn - last[i]);
				longest = MAX(longest, l->t_bcn - last[i]);
			}
			last[i] = l->t_bcn;
		}
	}
	TC_PRINT("nearest slot %u us; %u, %u, %u beacons, %llu-%llu ms apart\n", nearest,
		 G[ids[0]].n_bcn, G[ids[1]].n_bcn, G[ids[2]].n_bcn,
		 (unsigned long long)(shortest / MS), (unsigned long long)(longest / MS));
	zassert_true(nearest > LIGHT_BEACON_GUARD_US - 1000u, "%u us", nearest);
	zassert_true(shortest >= 300u * MS);
	/* Longer only past a refused slot, or a hold. */
	zassert_true(21600000u / G[ids[2]].n_bcn < 700u);
	/* A light on its own: all but the guard either side of its slot. */
	for (uint32_t k = 2u; k < BINS - 2u; k++) {
		zassert_true(bins[2][k] > G[ids[2]].n_bcn / (2u * BINS), "place %u: %u", k,
			     bins[2][k]);
	}
	/* The secondary's shared slot goes all round, and so do its beacons. */
	zassert_true(bins[1][3] > 0u && bins[1][8] > 0u && bins[1][12] > 0u);
	check_levels("beacon slot");
}

/* No beacon without the light's own frames: once they stop, and once the light
 * leaves to switch off, though it is dark only then and its 0x23 channel runs
 * on until its secondaries are told. */
ZTEST(light_group, test_no_beacon_from_a_light_that_stops)
{
	uint8_t ids[3];
	uint32_t sent;

	sim_reset(0u, 0x60u);
	all_in_range();
	ids[0] = add(K_SOLO, 0u, 5001u, RADIANT_LIGHT_MODE_BEACON);
	ids[1] = add(K_MAIN, 1u, 5002u, RADIANT_LIGHT_MODE_BEACON);
	ids[2] = add(K_SEC, 1u, 5003u, RADIANT_LIGHT_MODE_BEACON);
	G[ids[2]].main = ids[1];
	G[ids[2]].index = 2u;
	for (uint8_t i = 0u; i < 3u; i++) {
		power_on(ids[i]);
	}
	run_until(now_ns + 60u * SEC);

	G[ids[0]].mute23 = true;
	run_until(now_ns + 1500u * MS);
	sent = G[ids[0]].n_bcn;
	zassert_true(sent > 60u);
	run_until(now_ns + 30u * SEC);
	zassert_equal(G[ids[0]].n_bcn, sent, "beacons without the light");
	zassert_equal(radiant_light_master_group_role(&G[ids[0]].lm), RADIANT_LIGHT_SYNC_LEAD);
	G[ids[0]].mute23 = false;
	run_until(now_ns + 2u * SEC);
	zassert_true(G[ids[0]].n_bcn > sent, "and they come back with it");

	for (uint8_t i = 0u; i < 2u; i++) {
		radiant_light_master_leave(&G[ids[i]].lm);
		run_until(now_ns + 130u * MS); /* a step; the app's comes at once */
		sent = G[ids[i]].n_bcn;
		run_until(now_ns + 3u * SEC);
		zassert_equal(G[ids[i]].n_bcn, sent, "light %u sends on its way off", i);
		zassert_false(G[ids[i]].scan);
	}
}

/* The three scenarios with a time limit, over many seeds: how often the limit
 * is met, not only for the seed the cases above run. MANY 10 gives the
 * numbers in docs/evidence/bench/2026-12-29-light-sync-simulation.md. Every limit
 * must be met by every seed, but for the chain's: 2 % may be late. That is none of
 * the 20 seeds of a default run, and up to 4 of the 200 of MANY 10, where 2 are
 * (147 and 175). */
#ifndef MANY
#define MANY 1u
#endif
#define MANY_CHAIN (20u * MANY)
#define MANY_ON    (40u * MANY)
#define MANY_SPLIT (20u * MANY)

struct many {
	uint32_t n, late, sum, worst;
};

static void many_note(struct many *m, uint64_t from, uint64_t start)
{
	uint32_t ms = (uint32_t)((from - start) / MS);

	m->n++;
	if (from == NONE) {
		m->late++;
		return;
	}
	m->sum += ms;
	m->worst = MAX(m->worst, ms);
}

static void many_print(const char *what, const struct many *m)
{
	uint32_t met = MAX(m->n - m->late, 1u);

	TC_PRINT("many: %s: %u of %u seeds late; the others %u.%u s (mean), %u.%u s (worst)\n",
		 what, m->late, m->n, m->sum / met / 1000u, m->sum / met / 100u % 10u,
		 m->worst / 1000u, m->worst / 100u % 10u);
}

ZTEST(light_group, test_many_seeds)
{
	struct many chain = {0};
	struct many on = {0};
	struct many split[2] = {{0}, {0}};

	for (uint32_t s = 0u; s < MANY_CHAIN; s++) {
		uint8_t ids[4];
		uint64_t t;

		sim_reset(30u, 0x10001u + 7919u * s);
		for (uint8_t i = 0u; i < 4u; i++) {
			if (i > 0u) {
				set_range((uint8_t)(i - 1u), i, true);
			}
			ids[i] = add(K_SOLO, i, (uint16_t)(800u + i), RADIANT_LIGHT_MODE_BEACON);
			power_on(ids[i]);
			run_until(now_ns + 1u * SEC);
		}
		t = now_ns;
		many_note(&chain, in_step_from(ids, 4u, now_ns + 240u * SEC), t);
	}
	many_print("chain of four, in step within 240 s", &chain);
	for (uint32_t s = 0u; s < MANY_ON; s++) {
		uint8_t ids[3];
		uint64_t t;

		sim_reset(30u, 0x20001u + 7919u * s);
		all_in_range();
		for (uint8_t i = 0u; i < 3u; i++) {
			ids[i] = add(K_SOLO, i, (uint16_t)(700u + i), RADIANT_LIGHT_MODE_BEACON);
		}
		power_on(ids[0]);
		power_on(ids[1]);
		run_until(now_ns + 120u * SEC);
		power_on(ids[2]);
		t = now_ns;
		while (switches(ids[2]) == 0u && now_ns < t + 15u * SEC) {
			run_until(now_ns + 100u * MS);
		}
		many_note(&on, switches(ids[2]) == 0u ? NONE : now_ns, t);
	}
	many_print("switched on beside two, joined within 15 s", &on);
	for (uint32_t s = 0u; s < MANY_SPLIT; s++) {
		for (uint32_t k = 0u; k < 2u; k++) {
			uint8_t ids[2];
			uint64_t t;

			if (k == 1u && s % 4u != 0u) {
				continue;
			}
			sim_reset(30u, 0x30001u + 7919u * s + k);
			all_in_range();
			for (uint8_t i = 0u; i < 2u; i++) {
				ids[i] = add(K_SOLO, i, (uint16_t)(401u + i), RADIANT_LIGHT_MODE_BEACON);
				G[ids[i]].ppm = i == 0u ? 50 : -50;
				G[ids[i]].period_ns =
					MSG_NS(1) * 1000000u / (uint64_t)(1000000 + G[ids[i]].ppm);
				power_on(ids[i]);
			}
			run_until(now_ns + 120u * SEC);
			set_range(0u, 1u, false);
			run_until(now_ns + (k == 0u ? 180u : 3600u) * SEC);
			set_range(0u, 1u, true);
			t = now_ns;
			many_note(&split[k], in_step_from(ids, 2u, now_ns + 90u * SEC), t);
		}
	}
	many_print("apart for 3 min, in step again within 90 s", &split[0]);
	many_print("apart for 60 min, in step again within 90 s", &split[1]);
	zassert_equal(on.late + split[0].late + split[1].late, 0u);
	zassert_true(chain.late * 50u <= chain.n, "%u of %u", chain.late, chain.n);
}

ZTEST_SUITE(light_group, NULL, NULL, NULL, NULL, NULL);
