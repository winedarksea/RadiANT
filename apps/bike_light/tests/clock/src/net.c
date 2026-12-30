/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_glue.h,
 * light_clock.h and radiant_light_master. The Garmin gaps are measured from
 * archive/captures/radio/2026-11-25-varia-c2-idle-radiant.antcap (git
 * b74d1f28): RearVue 820 main #25738, shared channel 0x24.
 *
 * Covers: a network of one main and three secondaries, each configured as a
 * different maker, run in model time through the app's own event order.
 * Each secondary has its own crystal (+-50 ppm), its own timer restarted on
 * each frame it hears, and event latency; the core passes it only frames
 * addressed to it or to every light. With the timer firing before the frame,
 * or the frame before the timer (both forced), with lights told their modes
 * one at a time in different messages, and with 0, 30, 60 and 90 % frame
 * loss: from the first marker a secondary hears, every light shows the level
 * its own mode gives at the main's network position, to within 1 ms. And: a
 * secondary under a Garmin main's measured timing counts exactly one tick
 * per main message.
 */

#include <zephyr/ztest.h>

#include <string.h>

#include "light_glue.h"

#define N_SEC     3
#define N_LIGHTS  (1 + N_SEC)
/* Message k of the main goes on air at T0 + MSG_NS(k): 4084 / 32768 s. */
#define MSG_NS(k) (((uint64_t)(k) * 4084000000000ull) / 32768u)
#define T0_NS     1000000000ull
#define SAMPLE_NS 100000ull
#define TOL_NS    1000000ull
#define ACK_TRIES 8u
#define NONE      UINT64_MAX

enum order {
	ORDER_RANDOM,
	ORDER_TIMER_FIRST, /* every secondary's timer fires before the frame */
	ORDER_FRAME_FIRST, /* every frame comes before the timer */
};

struct light {
	struct radiant_light_master lm;
	struct light_clock clk;
	uint8_t  index;
	int32_t  ppm;
	uint32_t off_us;      /* local clock at model time 0 */
	uint64_t period_ns;   /* the timer's period in model time */
	uint64_t timer_ns;    /* next expiry, NONE while stopped */
	uint64_t fire_ns;     /* the expiry plus its latency */
	uint8_t  reply[8];    /* reply buffer (shared layout) */
	bool     locked;      /* heard a marker: checked from then on */
	uint64_t mis_start;   /* NONE when the level matches */
	uint64_t mis_max;
	uint32_t timer_first;
	uint32_t frame_first;
	uint32_t heard;
	uint32_t markers;
};

static struct light L[N_LIGHTS];
static uint8_t n_lights;
static uint64_t rng;
static enum order order;
static uint32_t loss_pct;
static uint64_t next_sample;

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

static uint32_t local_us(const struct light *l, uint64_t t_ns)
{
	int64_t t_us = (int64_t)(t_ns / 1000u);

	return l->off_us + (uint32_t)t_us + (uint32_t)(t_us * l->ppm / 1000000);
}

/* Receive latency: radio to the app's handler. */
static uint64_t rx_lat_ns(void)
{
	switch (order) {
	case ORDER_TIMER_FIRST:
		return 300000u;
	case ORDER_FRAME_FIRST:
		return 100000u;
	default:
		return (uint64_t)rnd_range(100u, 400u) * 1000u;
	}
}

/* Timer expiry to the handler. */
static uint64_t timer_lat_ns(void)
{
	switch (order) {
	case ORDER_TIMER_FIRST:
		return 0u;
	case ORDER_FRAME_FIRST:
		return 300000u;
	default:
		return (uint64_t)rnd_range(0u, 400u) * 1000u;
	}
}

static void cfg_base(struct radiant_light_master_cfg *c, uint16_t dev)
{
	memset(c, 0, sizeof(*c));
	c->battery_capacity = 0xFFu;
	c->battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	c->id.sw_revision_supplemental = 0xFFu;
	c->device_number = dev;
	c->trans_type = 0x75u;
	c->std_modes = RADIANT_PROFILE_LIGHT_MODE_BIT(1) | RADIANT_PROFILE_LIGHT_MODE_BIT(6) |
		       RADIANT_PROFILE_LIGHT_MODE_BIT(7);
}

static void custom(struct radiant_profile_light_mode_desc *d, uint8_t seg_10ms,
		   const uint8_t *seg, uint8_t n)
{
	d->pattern = RADIANT_PROFILE_LIGHT_PATTERN_DEFINED;
	d->segment_10ms = seg_10ms;
	memcpy(d->seg, seg, n);
}

/* Four makers: what differs is what a pattern is made of. */
static struct radiant_light_master_cfg maker(int i)
{
	static const uint8_t c900[3] = {0u, 0u, 3u};          /* 900 ms */
	static const uint8_t c1000[4] = {1u, 0u, 2u, 3u};     /* 1 s */
	static const uint8_t c2000[8] = {0u, 3u, 0u, 3u, 0u, 0u, 0u, 3u}; /* 2 s */
	struct radiant_light_master_cfg c;

	switch (i) {
	case 0: /* the main: a headlight, Beacon at its default (MED) */
		cfg_base(&c, 25738u);
		c.light_type = RADIANT_PROFILE_LIGHT_TYPE_HEADLIGHT;
		c.id.manufacturer_id = 1u;
		c.beacon_modes = true;
		c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_STEADY_100;
		break;
	case 1: /* a taillight with turn signals and a HIGH Beacon */
		cfg_base(&c, 3101u);
		c.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
		c.id.manufacturer_id = 255u;
		c.std_modes |= RADIANT_PROFILE_LIGHT_MODE_BIT(4) |
			       RADIANT_PROFILE_LIGHT_MODE_BIT(10);
		c.beacon_modes = true;
		c.beacon_level = RADIANT_PROFILE_LIGHT_LEVEL_HIGH;
		c.intensity_capable = true;
		break;
	case 2: /* no Beacon: its own custom modes 63 (900 ms) and 62 (1 s) */
		cfg_base(&c, 3102u);
		c.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
		c.id.manufacturer_id = 70u;
		custom(&c.custom[0], 30u, c900, 3u);
		custom(&c.custom[1], 25u, c1000, 4u);
		c.n_custom = 2u;
		break;
	default: /* a signal light, LOW Beacon, custom 61 (2 s) */
		cfg_base(&c, 3103u);
		c.light_type = RADIANT_PROFILE_LIGHT_TYPE_SIGNAL_LEFT;
		c.id.manufacturer_id = 123u;
		c.beacon_modes = true;
		c.beacon_level = RADIANT_PROFILE_LIGHT_LEVEL_LOW;
		custom(&c.custom[0], 25u, c2000, 8u);
		c.n_custom = 1u;
		break;
	}
	return c;
}

static void settings(uint8_t index, uint8_t mode, uint8_t seq, uint8_t *body)
{
	struct radiant_profile_light_settings s;

	memset(&s, 0, sizeof(s));
	s.light_index = index;
	s.light_type = RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY;
	s.seq = seq;
	s.controller_id = 4u;
	s.beam = RADIANT_PROFILE_LIGHT_BEAM_KEEP;
	s.mode = mode;
	s.adjustment = 0xFFu;
	zassert_equal(radiant_profile_light_encode_settings(&s, body), 0);
}

/* The level light `l` must show at `t`: its own mode at the main's network
 * position. */
static uint8_t want_level(const struct light *l, uint64_t t)
{
	static struct radiant_light_master x;
	const struct light *m = &L[0];

	x = l->lm;
	x.tick = m->lm.tick;
	x.phase_origin = m->lm.phase_origin;
	x.phase_cnt = m->lm.phase_cnt;
	x.hold_left = m->lm.hold_left;
	x.hold_budget = m->lm.hold_budget;
	return radiant_light_master_level(&x, light_clock_since(&m->clk, local_us(m, t)), NULL);
}

static void sample(uint64_t t)
{
	for (uint8_t i = 1u; i < n_lights; i++) {
		struct light *l = &L[i];
		uint8_t got;

		if (!l->locked) {
			continue;
		}
		got = radiant_light_master_level(&l->lm, light_clock_since(&l->clk,
									    local_us(l, t)),
						 NULL);
		if (got != want_level(l, t)) {
			if (l->mis_start == NONE) {
				l->mis_start = t;
			}
		} else if (l->mis_start != NONE) {
			l->mis_max = MAX(l->mis_max, t - l->mis_start);
			l->mis_start = NONE;
		}
	}
}

static void timer_fire(struct light *l, uint64_t t)
{
	if (light_clock_timer(&l->clk, local_us(l, t))) {
		radiant_light_master_tick(&l->lm);
	}
	l->timer_ns += l->period_ns;
	l->fire_ns = l->timer_ns + timer_lat_ns();
}

/* Timers and samples before `t`, in time order. */
static void advance(uint64_t t)
{
	for (;;) {
		uint64_t best = t;
		int who = -1;

		if (next_sample < best) {
			best = next_sample;
			who = 0;
		}
		for (uint8_t i = 1u; i < n_lights; i++) {
			if (L[i].timer_ns != NONE && L[i].fire_ns < best) {
				best = L[i].fire_ns;
				who = i;
			}
		}
		if (who < 0) {
			return;
		}
		if (who == 0) {
			sample(best);
			next_sample += SAMPLE_NS;
		} else {
			timer_fire(&L[who], best);
		}
	}
}

/* main.c's on_shared_rx() for a secondary. */
static void sec_rx(struct light *l, uint64_t t, const uint8_t *frame)
{
	uint32_t now = local_us(l, t);
	bool acked;

	if (l->clk.known != 0u) {
		if ((uint32_t)(now - l->clk.last_us) < LIGHT_CLOCK_PERIOD_US / 2u) {
			l->timer_first++;
		} else {
			l->frame_first++;
		}
	}
	l->heard++;
	(void)light_secondary_rx(&l->lm, &l->clk, now, frame);
	(void)radiant_light_master_next_shared(&l->lm, l->reply, &acked);
	l->timer_ns = t + l->period_ns;
	l->fire_ns = l->timer_ns + timer_lat_ns();
	if (frame[0] == 0u && frame[1] == RADIANT_LIGHT_PAGE_PHASE &&
	    frame[2] == RADIANT_LIGHT_PHASE_SIGNATURE) {
		l->markers++;
		l->locked = true;
	}
}

static void light_init(struct light *l, int maker_i, int32_t ppm, uint32_t off_us)
{
	struct radiant_light_master_cfg c = maker(maker_i);

	memset(l, 0, sizeof(*l));
	zassert_equal(radiant_light_master_init(&l->lm, &c), 0, "maker %d", maker_i);
	l->ppm = ppm;
	l->off_us = off_us;
	/* PERIOD_TIMEOUT: 4084 ticks of the light's own 32768 Hz clock. */
	l->period_ns = MSG_NS(1) * 1000000u / (uint64_t)(1000000 + ppm);
	l->timer_ns = NONE;
	l->mis_start = NONE;
}

struct cmd {
	uint32_t k;     /* message the controller's command reaches the main in */
	uint8_t  index; /* 0 every light, 1 the main, 2.. a secondary */
	uint8_t  mode;
};

enum ev_kind { EV_RX, EV_MAIN_TX, EV_REPLY, EV_CMD };

struct ev {
	uint64_t t;
	uint8_t  kind;
	uint8_t  who;
	uint8_t  body[8];
};

static void run(enum order o, uint32_t loss, uint64_t seed, const struct cmd *cmds,
		size_t n_cmds, uint32_t n_msgs)
{
	static const int32_t ppm[N_SEC] = {50, -50, 37};
	static const uint32_t off[N_SEC] = {0x10000000u, 0xFFF00000u, 12345u};
	struct radiant_light_action_args a;
	uint8_t body[8];
	uint8_t c[8];
	bool acked = false;
	uint32_t tries = 0u;
	size_t ci = 0u;

	order = o;
	loss_pct = loss;
	rng = seed;
	n_lights = N_LIGHTS;
	light_init(&L[0], 0, 0, 0u);
	L[0].locked = true;
	c[0] = 0x21u; /* Connect, main with N_SEC secondaries (the Edge's) */
	c[1] = 1u;
	c[2] = N_SEC;
	c[3] = 4u;
	c[4] = 0x58u;
	c[5] = 0x8Au;
	c[6] = 0x64u;
	c[7] = 0x76u;
	zassert_equal(radiant_light_master_rx(&L[0].lm, c), 0);
	zassert_equal(radiant_light_master_action(&L[0].lm, &a),
		      RADIANT_LIGHT_ACT_OPEN_SHARED_MASTER);
	for (uint8_t i = 1u; i < N_LIGHTS; i++) {
		int32_t p = ppm[i - 1u];

		if (o == ORDER_TIMER_FIRST) {
			p = 50;  /* fast: the timer runs ahead of the main */
		} else if (o == ORDER_FRAME_FIRST) {
			p = -50; /* slow */
		}
		light_init(&L[i], i, p, off[i - 1u]);
		L[i].index = (uint8_t)(i + 1u);
		c[1] = L[i].index;
		c[2] = 0xFFu;
		zassert_equal(radiant_light_master_rx(&L[i].lm, c), 0);
		zassert_equal(radiant_light_master_action(&L[i].lm, &a),
			      RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE);
	}
	/* shared_open(): the main's first frame, loaded with no tick. */
	zassert_equal(radiant_light_master_next_shared(&L[0].lm, body, &acked), 0);
	next_sample = T0_NS;

	for (uint32_t k = 0u; k < n_msgs; k++) {
		uint64_t t_air = T0_NS + MSG_NS(k);
		struct ev ev[N_SEC * 2u + 3u];
		size_t n = 0u;
		bool target_heard = false;

		for (uint8_t i = 1u; i < N_LIGHTS; i++) {
			if ((body[0] == 0u || body[0] == L[i].index) && !lost()) {
				ev[n] = (struct ev){t_air + rx_lat_ns(), EV_RX, i, {0}};
				memcpy(ev[n].body, body, 8u);
				n++;
				target_heard = target_heard || body[0] == L[i].index;
				if (body[0] == L[i].index &&
				    body[1] == RADIANT_PROFILE_LIGHT_PAGE_REQUEST && !lost()) {
					/* Its reply, 2.2 ms on (the Garmin
					 * secondary's measured delay). */
					ev[n++] = (struct ev){t_air + 2200000u, EV_REPLY, i, {0}};
				}
			}
		}
		/* EVENT_TX; an acknowledged message instead ends in a transfer
		 * event once acknowledged or out of retries. */
		if (!acked || target_heard || ++tries >= ACK_TRIES) {
			tries = 0u;
			ev[n++] = (struct ev){t_air + (uint64_t)rnd_range(0u, 400u) * 1000u,
					      EV_MAIN_TX, 0u, {0}};
		}
		if (ci < n_cmds && cmds[ci].k == k) {
			ev[n++] = (struct ev){t_air + 50000000u, EV_CMD, 0u, {0}};
		}
		/* In time order. */
		for (size_t i = 1u; i < n; i++) {
			for (size_t j = i; j > 0u && ev[j].t < ev[j - 1u].t; j--) {
				struct ev tmp = ev[j];

				ev[j] = ev[j - 1u];
				ev[j - 1u] = tmp;
			}
		}
		for (size_t i = 0u; i < n; i++) {
			advance(ev[i].t);
			switch (ev[i].kind) {
			case EV_RX:
				sec_rx(&L[ev[i].who], ev[i].t, ev[i].body);
				break;
			case EV_REPLY:
				(void)radiant_light_master_rx_shared(&L[0].lm, L[ev[i].who].reply);
				break;
			case EV_MAIN_TX:
				zassert_equal(light_main_shared_tx(&L[0].lm, &L[0].clk,
								   local_us(&L[0], ev[i].t),
								   body, &acked),
					      0);
				break;
			default:
				settings(cmds[ci].index, cmds[ci].mode, (uint8_t)k, c);
				(void)radiant_light_master_rx(&L[0].lm, c);
				ci++;
				break;
			}
		}
		advance(T0_NS + MSG_NS(k + 1u));
	}

	for (uint8_t i = 0u; i < N_LIGHTS; i++) {
		struct light *l = &L[i];

		if (l->mis_start != NONE) {
			l->mis_max = MAX(l->mis_max, next_sample - l->mis_start);
		}
		TC_PRINT("order %d loss %u%%: light %u mode %u heard %u markers %u "
			 "timer-first %u frame-first %u, worst mismatch %llu us\n",
			 (int)o, loss, i + 1u, l->lm.mode, l->heard, l->markers,
			 l->timer_first, l->frame_first,
			 (unsigned long long)(l->mis_max / 1000u));
	}
	for (uint8_t i = 1u; i < N_LIGHTS; i++) {
		struct light *l = &L[i];

		zassert_true(l->markers > 0u, "light %u heard no marker", i + 1u);
		zassert_true(l->mis_max <= TOL_NS,
			     "order %d loss %u%%: light %u off the main's network position "
			     "for %llu us", (int)o, loss, i + 1u,
			     (unsigned long long)(l->mis_max / 1000u));
		if (o == ORDER_TIMER_FIRST) {
			zassert_true(l->timer_first > 0u && l->frame_first == 0u,
				     "setup: the timer did not always fire first");
		} else if (o == ORDER_FRAME_FIRST) {
			zassert_true(l->frame_first > 0u && l->timer_first == 0u,
				     "setup: the frame did not always come first");
		}
	}
}

/* Every light in slow flash, told at once (index 0). */
static const struct cmd same_mode[] = {
	{3u, 0u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH},
};

/* Each light told its own mode, in different messages; the main steady
 * first. Includes a self-cancelling turn signal (light 2) and a change for
 * every light at once. */
static const struct cmd mixed[] = {
	{8u, 2u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH},
	{13u, 3u, 63u},  /* its custom 900 ms */
	{21u, 4u, RADIANT_LIGHT_MODE_BEACON},
	{150u, 1u, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH},
	{260u, 3u, 62u}, /* its custom 1 s */
	{330u, 2u, RADIANT_PROFILE_LIGHT_MODE_TURN_L_SELF},
	{420u, 0u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH},
	{520u, 4u, 61u}, /* its custom 2 s */
	{600u, 1u, RADIANT_LIGHT_MODE_BEACON},
	{700u, 2u, RADIANT_LIGHT_MODE_BEACON},
};

ZTEST(light_net, test_same_mode_frame_first)
{
	run(ORDER_FRAME_FIRST, 0u, 0x1234567u, same_mode, ARRAY_SIZE(same_mode), 400u);
}

ZTEST(light_net, test_same_mode_timer_first)
{
	run(ORDER_TIMER_FIRST, 0u, 0x2345678u, same_mode, ARRAY_SIZE(same_mode), 400u);
}

ZTEST(light_net, test_mixed_modes_under_loss)
{
	static const uint32_t loss[] = {0u, 30u, 60u, 90u};
	static const enum order ord[] = {ORDER_RANDOM, ORDER_TIMER_FIRST, ORDER_FRAME_FIRST};

	for (size_t o = 0u; o < ARRAY_SIZE(ord); o++) {
		for (size_t i = 0u; i < ARRAY_SIZE(loss); i++) {
			run(ord[o], loss[i], 0x9E3779B97F4A7C15ull ^ (o * 16u + i), mixed,
			    ARRAY_SIZE(mixed), 900u);
		}
	}
}

/* Gaps between the frames a RearVue 820 main sent its one secondary, in us
 * (the first 330 of the c2 session). The 249 ms gaps are messages the
 * capture did not see; 176916 then 73853 is a forwarded Light Settings the
 * scanner time-stamped 52 ms late. */
static const uint32_t garmin_gaps_us[] = {
	124604, 124633, 124634, 124634, 124634, 124634, 124633, 124634,
	124634, 124634, 124634, 124603, 124634, 124633, 124634, 124634,
	124634, 124634, 124633, 124634, 124634, 124634, 124603, 124634,
	124634, 124633, 124634, 124634, 124634, 124633, 124634, 124634,
	124634, 124603, 124634, 124634, 124633, 124634, 124634, 124634,
	249267, 124634, 124603, 124634, 124634, 124634, 124634, 124633,
	124634, 124634, 124634, 124634, 124633, 124634, 124603, 124634,
	249268, 124634, 124633, 124634, 124634, 124634, 124634, 124603,
	124634, 124633, 124634, 124634, 124634, 124634, 124633, 124634,
	124634, 249237, 124634, 124634, 124633, 124634, 124634, 124634,
	124634, 124633, 124634, 124634, 124603, 124634, 124634, 124634,
	124633, 124634, 124634, 124634, 124633, 124634, 124634, 249237,
	124634, 124634, 124633, 124634, 124634, 124634, 124634, 124633,
	124634, 124603, 124634, 124634, 124634, 124634, 124633, 124634,
	124634, 124634, 124634, 124603, 124634, 124633, 249268, 124634,
	124634, 124633, 124634, 124634, 124634, 124603, 124634, 124634,
	124633, 124634, 124634, 124634, 124634, 124633, 124634, 124634,
	124603, 124634, 124634, 124634, 124633, 124634, 124634, 124634,
	124633, 124634, 124634, 124603, 124634, 124634, 124634, 124633,
	124634, 124634, 124634, 124634, 124633, 124604, 124633, 124634,
	124634, 124634, 124634, 124633, 124634, 124634, 124634, 124634,
	124603, 124634, 124633, 124634, 124634, 124634, 124634, 124633,
	124634, 124634, 124634, 124603, 124634, 124634, 124633, 124634,
	124634, 124634, 124634, 124633, 124634, 124634, 124603, 124634,
	124634, 124634, 124633, 124634, 124634, 124634, 124633, 124634,
	124604, 124633, 124634, 124634, 124634, 124634, 124633, 124634,
	124634, 124634, 124633, 124604, 124634, 124633, 124634, 124634,
	124634, 124633, 124634, 124634, 124634, 124634, 124603, 124634,
	124633, 124634, 124634, 124634, 124634, 124633, 124634, 124634,
	124634, 124603, 124634, 124634, 124633, 124634, 124634, 124634,
	124634, 124633, 124634, 124603, 124634, 124634, 124634, 124634,
	124633, 249268, 124634, 124634, 124633, 124604, 124633, 124634,
	124634, 176916, 73853, 124634, 124633, 124634, 124634, 124634,
	124603, 124634, 124634, 124633, 124634, 124634, 124634, 124633,
	124634, 124634, 124634, 124603, 124634, 124634, 124633, 124634,
	124634, 124634, 124634, 124633, 124634, 124603, 124634, 124634,
	124634, 124634, 124633, 124634, 124634, 124634, 124634, 124633,
	124604, 124633, 249268, 124634, 124634, 124633, 124634, 124634,
	124634, 124634, 124603, 124634, 124633, 124634, 124634, 124634,
	124634, 124633, 124634, 124634, 124634, 124603, 124634, 124634,
	124633, 124634, 124634, 124634, 124634, 124633, 124634, 124634,
	249237, 249268
};

ZTEST(light_net, test_garmin_main_timing_counts_each_message_once)
{
	static const uint8_t poll[8] = {0x02, 0x46, 0xFF, 0xFF, 0xFF, 0x01, 0x01, 0x01};
	static const int32_t ppm[] = {-50, 0, 50};

	for (size_t p = 0u; p < ARRAY_SIZE(ppm); p++) {
		struct radiant_light_action_args a;
		struct radiant_light_master_cfg c = maker(1);
		struct light *l = &L[1];
		uint64_t t = T0_NS;
		uint32_t want;

		order = ORDER_RANDOM;
		rng = 0xC0FFEEu + p;
		n_lights = 2u;
		next_sample = NONE;
		light_init(l, 1, ppm[p], 0xFFFE0000u);
		zassert_equal(radiant_light_master_init(&l->lm, &c), 0);
		zassert_equal(radiant_light_master_rx(&l->lm,
						      (const uint8_t[8]){0x21, 0x02, 0xFF, 0x04,
									 0x58, 0x8A, 0x64, 0x76}),
			      0);
		(void)radiant_light_master_action(&l->lm, &a);
		sec_rx(l, t + rx_lat_ns(), poll);
		want = l->lm.tick;
		for (size_t i = 0u; i < ARRAY_SIZE(garmin_gaps_us); i++) {
			uint64_t rx;

			t += (uint64_t)garmin_gaps_us[i] * 1000u;
			if (i == LIGHT_CLOCK_SETTLE) {
				/* While it finds the grid, a frame earlier than the
				 * first ones runs the pattern on without a tick. */
				zassert_within(l->lm.tick, want, LIGHT_CLOCK_SETTLE);
				want = l->lm.tick;
			}
			want += (garmin_gaps_us[i] + LIGHT_CLOCK_PERIOD_US / 2u) /
				LIGHT_CLOCK_PERIOD_US;
			rx = t + rx_lat_ns();
			advance(rx);
			sec_rx(l, rx, poll);
			zassert_true(i < LIGHT_CLOCK_SETTLE || l->lm.tick == want, "%d ppm, frame %zu: %u ticks for %u messages",
				      (int)ppm[p], i + 1u, l->lm.tick, want);
		}
	}
}

ZTEST_SUITE(light_net, NULL, NULL, NULL, NULL, NULL);
