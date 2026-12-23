/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Two gear changers on one simulated air, in lockstep: this process is one of
 * them, apps/equipment as it is built, on tests/fake_radio.c; the other is a
 * second process. pair.py joins the two with pipes and starts them. Each step
 * they exchange the next frame either sends and the time each wants to stop
 * at, and both clocks move to the earlier one. Kernel time follows the
 * radio's clock.
 *
 * Environment (times in us on the common clock):
 *   PAIR_ROLE   m the rear (moves first), s the front
 *   PAIR_RD/WR  the pipes' descriptors
 *   PAIR_START  when this node's main() runs (sets the grid's phase)
 *   PAIR_REBOOT t,t,...  the process starts again (its flash file stays)
 *   PAIR_BOOT   how long a reboot takes
 *   PAIR_END    when to stop
 *   PAIR_LOSS   frames lost, per mille; PAIR_V 1: every frame sent, 2: and
 *               every receive window
 */
#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fake_radio.h"
#include "pair.h"

extern long read(int fd, void *p, unsigned long n);
extern long write(int fd, const void *p, unsigned long n);
extern int setenv(const char *n, const char *v, int o);
extern int execv(const char *path, char *const argv[]);

struct step {
	uint64_t due;
	uint64_t t;             /* the frame's t_sync */
	uint32_t tx;            /* 0: no frame */
	uint8_t b[15];
	uint8_t rsv;
};

static int rd, wr;
static uint64_t org;            /* the common clock's zero on the radio's */
static uint32_t seed;
static uint64_t t_boot;
static uint64_t t_start;
bool pair_rear;

uint64_t pair_env(const char *n, uint64_t d)
{
	const char *s = getenv(n);

	return s != NULL ? strtoull(s, NULL, 0) : d;
}

uint64_t pair_now(void)
{
	return radiant_radio_now() - org;
}

static void done(void)
{
	pair_report("end");
	fflush(stdout);
	exit(0);
}

static void rx(void *p, unsigned long n)
{
	uint8_t *c = p;

	while (n != 0u) {
		long r = read(rd, c, n);

		if (r <= 0) {
			done();
		}
		c += r;
		n -= (unsigned long)r;
	}
}

static void tx(const void *p, unsigned long n)
{
	if (write(wr, p, n) != (long)n) {
		done();
	}
}

static uint32_t rnd(void)
{
	seed = seed * 1103515245u + 12345u;
	return (seed >> 16) & 0x7fffu;
}

/* PAIR_MPSL=1 (mpsl.conf): this node on the MPSL gate, as radiant.api.booking
 * models it (ADR 0021 decision 16): a strict arbiter, 24 ms of placement lead, 3 ms
 * on the short leads, 250 us of head margin, every grant extension given.
 * PAIR_BLE_EVERY and PAIR_BLE: BLE holds the second of every first us. */
#if defined(CONFIG_RADIANT_SCHED_RX_SHORT_LEAD)
static bool gate;

static void gate_init(void)
{
	struct radiant_radio_caps *c = fake_radio_caps_mut();

	gate = pair_env("PAIR_MPSL", 0) != 0u;
	if (!gate) {
		return;
	}
	fake_radio_allow_inside_lead(true);
	c->min_arm_lead_us = 24578;
	c->min_arm_lead_elastic_us = 3578;
	c->min_arm_lead_tx_us = 3578;
	c->min_arm_lead_rx_us = pair_env("PAIR_RXLEAD", 3578);
	c->max_window_us = 93000;
	c->booking = true;
	c->follow_on_held_only = true;
	fake_radio_book_arbiter(250, 1000);
	fake_radio_book_arbiter_tx(pair_env("PAIR_ARBTX", 1) != 0u);
	fake_radio_book_other((uint32_t)pair_env("PAIR_BLE_EVERY", 0),
			      (uint32_t)pair_env("PAIR_BLE", 3000));
}

/* The grant: the armed operation's air and the follow-on it asked for. */
static void gate_hold(void)
{
	const struct fake_radio_arm *a = NULL;
	uint64_t held = 0;

	if (!gate) {
		return;
	}
	for (uint32_t i = fake_radio_arm_count(); i > 0u && a == NULL; i--) {
		a = fake_radio_arm(i - 1u);
		a = (a != NULL && a->rc == 0) ? a : NULL;
	}
	if (a != NULL && a->follow_on_us != 0u) {
		held = ((a->kind == FAKE_RADIO_ARM_TX) ? a->t_sync_at : a->t_close) +
		       a->follow_on_us;
	}
	fake_radio_set_held_until(radiant_radio_now() < held ? held : 0u);
}

/* The gate's timer, 2 ms before a booking that nothing is armed into. Without
 * it a slot held behind the booking waited for the thread's 50 ms tick, and
 * the node fell silent for up to 1.5 s. */
static void gate_due(void)
{
	if (gate && fake_radio_is_idle() && fake_radio_book_due_within(2000u)) {
		fake_radio_fire_book_due();
	}
}
#else
static void gate_init(void)
{
}

static void gate_hold(void)
{
}

static void gate_due(void)
{
}
#endif

static int early(void)
{
	fake_radio_reset();
	/* 8 filters, so windows of two channels are merged, and the terminals
	 * 37 and 149 us late, as on the board: the fake's own defaults hide
	 * what goes wrong there. */
	fake_radio_caps_preset_nrf();
	fake_radio_caps_mut()->min_arm_lead_us = 328;
	fake_radio_caps_mut()->min_arm_lead_in_grant_us = 328;
	gate_init();
	t_boot = pair_env("PAIR_T0", 0);
	org = radiant_radio_now();
	fake_radio_advance_to(org + t_boot + 1u);
	pair_rear = getenv("PAIR_ROLE")[0] == 'm';
	return 0;
}
SYS_INIT(early, POST_KERNEL, 0);

/* The next PAIR_REBOOT after this boot, or never. */
static uint64_t next_reboot(void)
{
	const char *s = getenv("PAIR_REBOOT");

	while (s != NULL && *s != '\0') {
		char *e;
		uint64_t t = strtoull(s, &e, 0);

		if (t > t_boot) {
			return t;
		}
		s = *e == ',' ? e + 1 : NULL;
	}
	return UINT64_MAX;
}

static void reboot(uint64_t now)
{
	char v[24];
	static char a0[] = "pair", a1[64], a2[32];
	char *argv[] = { a0, a1, a2, NULL };

	pair_report("reboot");
	fflush(stdout);
	snprintf(v, sizeof(v), "%llu", (unsigned long long)now);
	setenv("PAIR_T0", v, 1);
	snprintf(v, sizeof(v), "%llu",
		 (unsigned long long)(now + pair_env("PAIR_BOOT", 300000)));
	setenv("PAIR_START", v, 1);
	snprintf(a1, sizeof(a1), "-flash=%s", getenv("PAIR_FLASH"));
	snprintf(a2, sizeof(a2), "-seed=%llu", (unsigned long long)now % 4294967291u);
	execv("/proc/self/exe", argv);
	exit(1);
}

static void harness(void *a, void *b, void *c)
{
	uint64_t end = pair_env("PAIR_END", 10000000);
	uint64_t again = next_reboot();
	uint32_t loss = (uint32_t)pair_env("PAIR_LOSS", 0);
	int verbose = (int)pair_env("PAIR_V", 0);
	uint32_t told = 0, seen = 0;
	uint64_t base;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	rd = (int)pair_env("PAIR_RD", 0);
	wr = (int)pair_env("PAIR_WR", 0);
	seed = (uint32_t)pair_env("PAIR_SEED", 7) + (pair_rear ? 0u : 1000u);
	t_start = pair_env("PAIR_START", 0);
	base = k_ticks_to_us_floor64(k_uptime_ticks()) + 1000u;
	for (;;) {
		struct step me = { 0 }, ot;
		uint64_t now = pair_now();
		uint32_t n = fake_radio_arm_count();
		uint64_t t;

		if (now >= end) {
			done();
		}
		if (now >= again) {
			reboot(now);
		}
		me.due = MIN(fake_radio_next_due() - org, now + 500u);
		me.due = MIN(me.due, MIN(again, end));
		if (now < t_start) {
			me.due = MIN(me.due, t_start);
		}
		for (uint32_t k = n; k > 0u && k + 4u > n; k--) {
			const struct fake_radio_arm *q = fake_radio_arm(k - 1u);

			if (q != NULL && q->kind == FAKE_RADIO_ARM_TX && q->rc == 0 &&
			    !q->terminated && q->op != told && q->t_sync_at - org <= me.due) {
				me.tx = q->op;
				me.t = q->t_sync_at - org;
				memcpy(me.b, q->addr, 5);
				memcpy(&me.b[5], q->body, 10);
				told = q->op;
				break;
			}
		}
		for (; verbose > 1 && seen < n; seen++) {
			const struct fake_radio_arm *q = fake_radio_arm(seen);

			if (q != NULL && q->kind == FAKE_RADIO_ARM_RX && q->rc == 0) {
				printf("%c %llu RX to %llu\n", pair_rear ? 'R' : 'F',
				       (unsigned long long)(q->t_open - org),
				       (unsigned long long)(q->t_close - org));
			}
		}
		if (me.tx != 0u && verbose > 0) {
			printf("%c %llu AIR %02x%02x ctl %02x %02x%02x%02x%02x%02x%02x%02x%02x\n",
			       pair_rear ? 'R' : 'F', (unsigned long long)me.t, me.b[4],
			       me.b[3], me.b[6], me.b[7], me.b[8], me.b[9], me.b[10],
			       me.b[11], me.b[12], me.b[13], me.b[14]);
		}
		if (pair_rear) {
			tx(&me, sizeof(me));
			rx(&ot, sizeof(ot));
		} else {
			rx(&ot, sizeof(ot));
			tx(&me, sizeof(me));
		}
		if (ot.tx != 0u && rnd() % 1000u >= loss) {
			fake_radio_air_clear();
			(void)fake_radio_air_frame(org + ot.t, ot.b, 15);
		}
		t = MAX(MIN(me.due, ot.due), now + 1u);
		k_sleep(K_TIMEOUT_ABS_US(base + t - t_boot));
		k_sched_lock();
		gate_hold();
		fake_radio_advance_to(org + t);
		gate_due();
		k_sched_unlock();
		k_yield();
		k_sleep(K_TIMEOUT_ABS_US(base + t - t_boot));
	}
}
K_THREAD_DEFINE(harness_thread, 16384, harness, NULL, NULL, NULL,
		K_LOWEST_APPLICATION_THREAD_PRIO, 0, 0);

int eq_main(void);

int main(void)
{
	uint64_t start = pair_env("PAIR_START", 0);

	while (pair_now() < start) {
		k_sleep(K_USEC(20));
	}
	pair_provision();
	(void)eq_main();
	pair_run();
	return 0;
}
