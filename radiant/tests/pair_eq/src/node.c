/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The gear changer kind as it is, with the grouping given (as `eq gear
 * coordinator` / `eq gear member` do), a lever that needs no radio on the
 * rear, and a line a second of what `eq gear` shows.
 */
#include <stdio.h>
#include <stdlib.h>
#include "pair.h"

#include "../../../../apps/equipment/src/kind_shifting.c"

static const uint8_t pair_key[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
static const uint8_t __maybe_unused lever_key[16] = PAIR_LEVER_KEY;
static bool first_boot;

#define T_MS ((unsigned)(pair_now() / 1000u))

/* GROUP=<us>: the two are grouped again by their buttons, as `eq gear pair`
 * on the front and half a second later on the rear, every GROUP_EVERY us. */
static bool group_now(uint64_t now, uint64_t early)
{
	static uint64_t next;
	static bool up;
	uint64_t from = pair_env("PAIR_GROUP", 0);
	uint64_t each = pair_env("PAIR_GROUP_EVERY", 30000000);

	if (!up && from != 0u) {
		/* after a restart, no button of the past is pressed again */
		up = true;
		for (next = from; !first_boot && next <= now + early;) {
			next += each;
		}
	}
	if (from == 0u || now + early < MAX(next, from)) {
		return false;
	}
	next = MAX(next, from) + each;
	return true;
}

#if defined(CONFIG_RADIANT_ACK_FAULTS) && !defined(FWD_PRIMARY)
/* PAIR_DEAF on the front: 1, it acknowledges only a burst that is a command
 * (page 32), not the rear's answers to a lever; 2, nothing at all. */
static uint32_t deaf;

static void reply_plan(void *ctx, uint8_t ch, const uint8_t *payload, uint64_t t,
		       struct radiant_ant_reply_plan *out)
{
	static bool command;

	ARG_UNUSED(ctx);
	ARG_UNUSED(ch);
	ARG_UNUSED(t);
	/* the later packets of one burst follow its first */
	command = payload[0] == RADIANT_ACT_PAGE_COMMAND ||
		  (command && payload[0] != RADIANT_ACT_PAGE_STATUS);
	if (deaf == 2u || (deaf == 1u && !command)) {
		out->action = RADIANT_ANT_REPLY_DEAF;
	}
}
#endif
/* What a grouping meets (owner ruling 105). SPOIL=1: the rear hears no answer
 * to Set Role, which ran; SPOIL=2: and the front's new slot goes then, as if a
 * hold cleared it. TAKEOVER=<us>: another rear, not on this air, gets a
 * coordinator slot at the front. */
static bool once_at(uint64_t now, const char *name)
{
	uint64_t at = pair_env(name, 0);
	static bool done;

	if (done || at == 0u || now < at || !first_boot) {
		return false;
	}
	done = true;
	return true;
}

/* BUSY=<ms>: the first and the last write of a reset take that long on the system
 * work queue, as on real flash. The front closes its listening channel in between. */
int __real_eq_store_reset_mark(bool on);
int __wrap_eq_store_reset_mark(bool on);
int __wrap_eq_store_reset_mark(bool on)
{
	k_msleep((int32_t)pair_env("PAIR_BUSY", 0));
	return __real_eq_store_reset_mark(on);
}

#if defined(FWD_PRIMARY)
/* AWAY=<us>: an old slot is left at a front that is off, and the rear searches for it. */
static void away_now(uint64_t now)
{
	static bool done;
	uint64_t at = pair_env("PAIR_AWAY", 0);
	struct eq_gpair_old rec = { .devnum = 999u, .slot = 1u, .end = 64u };
	struct gp_left l;

	if (done || at == 0u || now < at || !first_boot) {
		return;
	}
	done = true;
	memset(rec.key, 0x5A, sizeof(rec.key));
	(void)k_mutex_lock(&gp_mutex, K_FOREVER);
	(void)eq_lock();
	gp_left_load(&l, true);
	l.n = eq_gpair_left_put(l.rec, l.n, &rec);
	(void)gp_left_write(&l);
	gp_turn = 0u;
	printf("R %u AWAY %d\n", T_MS, gp_release(false));
	eq_unlock();
	(void)k_mutex_unlock(&gp_mutex);
}
#endif

/* RESET=<us>: every pairing goes, as the button held for 15 s or `eq forget`. */
static bool reset_now(uint64_t now)
{
	static bool done;
	uint64_t at = pair_env("PAIR_RESET", 0);
	int rc;

	if (done || at == 0u || now < at || !first_boot) {
		return false;
	}
	done = true;
	rc = eq_reset(false);
	printf("%c %u RESET rc %d, %u slots left\n", pair_rear ? 'R' : 'F', T_MS, rc,
	       radiant_act_used_slots(&eq_lock()->core));
	eq_unlock();
	return true;
}

void pair_provision(void)
{
	first_boot = getenv("PAIR_T0") == NULL;
#if defined(CONFIG_RADIANT_ACK_FAULTS) && !defined(FWD_PRIMARY)
	deaf = (uint32_t)pair_env("PAIR_DEAF", 0);
	(void)radiant_ant_reply_plan_hook_set(LST_CH, reply_plan, NULL);
#endif
#if defined(FWD_PRIMARY)
	if (first_boot) {
		struct fwd_rec r = { .devnum = 14351, .slot = 0 };

		memcpy(r.key, pair_key, 16);
		(void)settings_subsys_init();
		(void)settings_save_one("eq/gfwd", &r, sizeof(r));
	}
#endif
}

void pair_report(const char *why)
{
#if defined(FWD_PRIMARY)
	printf("R %u %s: %s, %u forwarded, %u bursts, %u heard, %u results, %u refused\n",
	       T_MS, why,
	       eq_fwd_primary_ready(&fwd) ? "ready"
	       : eq_fwd_primary_taken(&fwd) ? "taken"
	       : fwd.ctl.have_session ? "asking" : "no session",
	       fwd.n.commands, fwd.n.sent, fwd.n.heard, fwd.n.results, fwd.n.refused);
#else
	printf("F %u %s: period %u, %u pages, %u ev lost, rc %d, %u cmd, %u up, %u failed, %u dropped, lock %u, out %d busy %d\n",
	       T_MS, why, lst_period, lst_heard, lst_q.dropped, lst_rc, mem.n.received,
	       mem.n.relayed, mem.n.up_failed, mem.n.up_dropped, lst_lock.devnum,
	       mem.up_out, up_busy);
#endif
}

#if defined(FWD_PRIMARY)
static uint32_t lat[4096];
static uint32_t first[4096];    /* to the front's first answer */
static uint32_t n_lat, n_press, n_fail;

static int cmp(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return x < y ? -1 : x > y;
}

/* The front to its other gear, and back with the next press. */
static struct radiant_act_proc *press_front(int slot, uint8_t seq)
{
	uint8_t b[7];
	uint8_t cp;
	size_t len = radiant_act_shifting_input_body(
		seq, 2,
		(seq & 1u) == 0u ? RADIANT_ACT_SHIFTING_FN_FRONT_EASIER
				 : RADIANT_ACT_SHIFTING_FN_FRONT_HARDER,
		RADIANT_ACT_ACTION_PRESSED, seq, 0, b);

	return radiant_act_ble_command(core, eq_now(), (uint8_t)slot, b, len, &cp);
}

static void lever_run(void)
{
	static const uint8_t addr[6] = { 1, 2, 3, 4, 5, 0xC0 };
	uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	uint64_t from = pair_env("PAIR_PRESS", 0);
	uint64_t every = pair_env("PAIR_PRESS_EVERY", 700000);
	uint64_t next = from;
	uint64_t report = 0, t0 = 0;
	uint64_t each = pair_env("PAIR_REPORT", 1000000);
	uint64_t press2 = pair_env("PAIR_PRESS2", 0), next2 = 0;
	struct radiant_act_proc *p = NULL;
	uint32_t serial = 0, results = 0, n_first = 0;
	bool answered = true;
	uint8_t seq = 0, cp;
	bool was = false;
	int slot;

	(void)eq_lock();
	core->cfg.has_ble = true;       /* for the lever only */
	core->cfg.awake_ms = (uint32_t)pair_env("PAIR_AWAKE", 0);
	if (first_boot && pair_env("PAIR_LEVER", 0) != 0u) {
		printf("R lever slot %d\n",
		       radiant_act_pair_radiant(core, eq_now(), lever_key,
						RADIANT_ACT_ROUTE_APP,
						RADIANT_ACT_ROLE_RIDER, false));
	}
	(void)radiant_act_open_window(core, eq_now(), RADIANT_ACT_WINDOW_REMOTE, RADIANT_ACT_LOCAL);
	slot = radiant_act_ble_pair(core, eq_now(), addr);
	eq_unlock();
	for (;;) {
		uint64_t now = pair_now();
		static uint8_t g_state, g_step;
		static uint64_t g_t0;

		if (reset_now(now)) {
			/* the lever pairs again */
			(void)eq_lock();
			(void)radiant_act_open_window(core, eq_now(), RADIANT_ACT_WINDOW_REMOTE,
						      RADIANT_ACT_LOCAL);
			slot = radiant_act_ble_pair(core, eq_now(), addr);
			eq_unlock();
		}
		away_now(now);
		if (group_now(now, 0u)) {
			g_t0 = now;
			printf("R %u GROUP rc %d\n", T_MS, gp_start());
		}
		(void)eq_lock();
		if (pair_env("PAIR_SPOIL", 0) != 0u && gp.step == 3u &&
		    gp.state == EQ_GPAIR_JOINING && gp.step_out) {
			gp.step_counter = 0u;   /* no answer is this step's */
		}
		/* STOP=<step>: the rider stops it when that step (eq_gpair.c enum
		 * step) goes out while the old slot is lent (FILL=6) */
		if (gp.old_lent && eq_gpair_running(&gp) && gp.step_out && gp.out &&
		    gp.step == pair_env("PAIR_STOP", 0)) {
			eq_gpair_cancel(&gp);
			if (pair_env("PAIR_STOP2", 0) != 0u) {
				eq_gpair_cancel(&gp);
			}
			(void)k_work_submit(&gp_work);
			printf("R %u stopped\n", T_MS);
		}
		if (g_t0 != 0u && (gp.state != g_state || gp.step != g_step)) {
			g_state = gp.state;
			g_step = gp.step;
			printf("R %u group: %s, step %u, after %u ms\n", T_MS,
			       eq_gpair_state_name(g_state), g_step,
			       (unsigned)((now - g_t0) / 1000u));
		}
		if (eq_fwd_primary_ready(&fwd) != was) {
			was = !was;
			printf("R %u %s\n", T_MS, was ? "READY" : "NOT READY");
		}
		if (!answered && fwd.n.results != results) {
			answered = true;
			first[n_first++ % 4096u] = (uint32_t)(now - t0);
		}
		if (p != NULL && (p->serial != serial || radiant_act_proc_terminal(p))) {
			bool ok = p->serial == serial && p->state == RADIANT_ACT_COMPLETED;

			if (ok) {
				lat[n_lat++ % 4096u] = (uint32_t)(now - t0);
			} else {
				n_fail++;
				printf("R %u press failed: state %u reason %u after %u us\n", T_MS,
				       p->state, p->reason, (unsigned)(now - t0));
			}
			p = NULL;
		}
		if (next2 != 0u && now >= next2) {
			next2 = 0;
			(void)press_front(slot, ++seq);
			printf("R %llu us press %u\n", (unsigned long long)now,
			       fwd.ctl.counter - 1u);
		}
		if (from != 0u && now >= next && p == NULL) {
			(void)radiant_act_ble_command(core, eq_now(), (uint8_t)slot, request,
						      sizeof(request), &cp);
			p = press_front(slot, ++seq);
			n_press++;
			next2 = press2 != 0u ? now + press2 : 0u;
			printf("R %llu us press %u\n", (unsigned long long)now,
			       fwd.ctl.counter - 1u);
			results = fwd.n.results;
			answered = false;
			t0 = now;
			if (p != NULL) {
				serial = p->serial;
			} else {
				printf("R %u press refused\n", T_MS);
				n_fail++;
			}
			/* any phase of the grid */
			next = now + every + (now * 7919u) % 8333u;
		}
		eq_unlock();
		eq_kick();
		if (now >= report) {
			report = now + each;
			pair_report("st");
			if (n_press != 0u) {
				static uint32_t s[4096];
				uint32_t n = MIN(n_lat, 4096u);

				memcpy(s, lat, sizeof(s));
				qsort(s, n, sizeof(s[0]), cmp);
				printf("R %u PRESS %u ok %u fail %u median %u p95 %u max %u us\n",
				       T_MS, n_press, n_lat, n_fail, n ? s[n / 2u] : 0u,
				       n ? s[n * 95u / 100u] : 0u, n ? s[n - 1u] : 0u);
				n = MIN(n_first, 4096u);
				memcpy(s, first, sizeof(s));
				qsort(s, n, sizeof(s[0]), cmp);
				printf("R %u FIRST %u median %u p95 %u max %u us\n", T_MS, n_first,
				       n ? s[n / 2u] : 0u, n ? s[n * 95u / 100u] : 0u,
				       n ? s[n - 1u] : 0u);
			}
		}
		k_sleep(K_USEC(1000));
	}
}

void pair_run(void) { lever_run(); }
#else
/* When a forwarded shift begins to run here (the primary prints when it took
 * the press; pair.py LATE=<ms> compares the two). */
static void shift_watch(uint64_t now)
{
	static struct radiant_act_shifting_p1 was;
	static uint32_t got;
	struct radiant_act_shifting_p1 p1;
	uint8_t raw[8];

	radiant_act_shifting_page1_raw(&eq_lock()->core, raw);
	if (mem.slot < 16u && core->slots[mem.slot].last_counter != got) {
		got = core->slots[mem.slot].last_counter;
		printf("F %llu us got %u\n", (unsigned long long)now, got);
	}
	eq_unlock();
	radiant_act_shifting_p1_decode(raw, &p1);
	if ((p1.requested_gear != 0xFFu && p1.requested_gear != was.requested_gear) ||
	    (p1.shift_count != was.shift_count && was.requested_gear == 0xFFu)) {
		printf("F %llu us shift\n", (unsigned long long)now);
	}
	was = p1;
}

void pair_run(void)
{
	uint64_t each = pair_env("PAIR_REPORT", 1000000);

	if (first_boot) {
		/* OLD=1: the front that was grouped before this one, by another
		 * key, and still follows the rear */
		bool old = pair_env("PAIR_OLD", 0) != 0u;
		int slot;

		(void)eq_lock();
		slot = radiant_act_pair_radiant(core, eq_now(), old ? lever_key : pair_key,
						RADIANT_ACT_ROUTE_APP,
						RADIANT_ACT_ROLE_COORDINATOR, false);
		radiant_act_shifting_set_primary_slot(core, (uint8_t)slot);
		eq_fwd_member_init(&mem, (uint8_t)slot);
		lst_member_slot(0xFFu);
		if (old) {
			lst_lock.devnum = 14206;
			lst_lock.slot = (uint8_t)slot;
		}
#if defined(GPAIR_FRONT)
		(void)eq_gpair_follow(&gp_f, core);
		gp_rev = core->state_rev;
#endif
		eq_unlock();
		printf("F slot %d\n", slot);
		/* FILL=<n>: so many levers have a slot here too */
		for (uint64_t i = 0; i < pair_env("PAIR_FILL", 0); i++) {
			uint8_t key[16];

			memset(key, 0x31 + (int)i, sizeof(key));
			(void)eq_lock();
			(void)radiant_act_pair_radiant(core, eq_now(), key, RADIANT_ACT_ROUTE_APP,
						       RADIANT_ACT_ROLE_RIDER, false);
			eq_unlock();
		}
	}
	core->cfg.awake_ms = (uint32_t)pair_env("PAIR_AWAKE", 0);
	/* FAST=1: the front's own beacon at 120 Hz, as with a lever of its own */
	eq_lock()->coordinator_elsewhere = pair_env("PAIR_FAST", 0) == 0u;
	eq_unlock();
	for (uint64_t report = 0;;) {
		uint64_t now = pair_now();

		(void)reset_now(now);
		if (group_now(now, 500000u)) {
			printf("F %u window rc %d\n", T_MS, gp_window(true));
		}
		(void)eq_lock();
		if (once_at(now, "PAIR_TAKEOVER")) {
			uint8_t other[16];

			memset(other, 0xB7, sizeof(other));
			printf("F %u taken over, slot %d\n", T_MS,
			       radiant_act_pair_radiant(core, eq_now(), other,
							RADIANT_ACT_ROUTE_APP,
							RADIANT_ACT_ROLE_COORDINATOR,
							false));
		}
		if (pair_env("PAIR_SPOIL", 0) == 2u && gp_joined) {
			gp_joined = false;
			core->slots[mem.slot].used = false;
			core->state_rev++;
			printf("F %u slot %u cleared\n", T_MS, mem.slot);
		}
		eq_unlock();
		shift_watch(now);
		if (now >= report) {
			report = now + each;
			pair_report("st");
		}
		k_sleep(K_USEC(1000));
	}
}
#endif
