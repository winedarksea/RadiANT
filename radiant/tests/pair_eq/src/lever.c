/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The third node: apps/remote as it is built, a lever that is a slave of the
 * rear's channel, paired by hand (the rear's half is in node.c, PAIR_LEVER).
 *
 *   PAIR_PRESS, PAIR_PRESS_EVERY  the first press, and the time between two
 *   PAIR_JOIN   a press before those, not counted: the lever describes itself,
 *               as a real pairing ends (actuator 16.4). Pressed again each second
 *               until that is done: with one lost frame the lever was left half
 *               paired, and lost its presses from then on.
 *   PAIR_HOLD   how long a press is held
 *   PAIR_FORGET `rm forget` then, and what it says
 *   PAIR_DEAF   1: it does not acknowledge a burst that is a command (page 32,
 *               the rear's to the front), 2: nothing at all
 */
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <radiant/radiant_ant.h>
#include <stdio.h>
#include <string.h>
#include "rm_app.h"
#include "pair.h"

static const uint8_t lever_key[16] = PAIR_LEVER_KEY;

static uint32_t deaf;

static void reply_plan(void *ctx, uint8_t ch, const uint8_t *payload, uint64_t t,
		       struct radiant_ant_reply_plan *out)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(ch);
	ARG_UNUSED(t);
	if (deaf == 2u || (deaf == 1u && payload[0] == RADIANT_ACT_PAGE_COMMAND)) {
		out->action = RADIANT_ANT_REPLY_DEAF;
	}
}

void pair_provision(void)
{
	struct rm_pairing r = {
		.version = RM_PAIRING_VERSION, .valid = 1u, .device_type = 0x67,
		.slot = PAIR_LEVER_SLOT, .devnum = 14206, .period = 8190,
	};

	deaf = (uint32_t)pair_env("PAIR_DEAF", 0);
	(void)radiant_ant_reply_plan_hook_set(0u, reply_plan, NULL);
	memcpy(r.k_slot, lever_key, sizeof(lever_key));
	(void)settings_subsys_init();
	(void)settings_save_one("rm/pair", &r, sizeof(r));
}

void pair_report(const char *why)
{
	const struct rm_radio_counts *c = rm_radio_counts();
	struct rm_link *l = rm_lock();

	printf("L %u %s: state %u, %s, %u heard, %u presses, %u frames, %u failed, %u expired, %u results, %u refused, last %u/%u\n",
	       (unsigned)(pair_now() / 1000u), why, l->state, c->open ? "open" : "closed",
	       c->heard, l->n.presses, l->n.frames, l->n.failed, l->n.expired,
	       l->n.results, l->n.refused, l->last_state, l->last_reason);
	rm_unlock();
}

void pair_run(void)
{
	uint64_t next = pair_env("PAIR_PRESS", 0);
	uint64_t every = pair_env("PAIR_PRESS_EVERY", 1500000);
	uint64_t hold = pair_env("PAIR_HOLD", 80000);
	uint64_t each = pair_env("PAIR_REPORT", 1000000);
	uint64_t join = pair_env("PAIR_JOIN", 0);
	uint64_t forget = pair_env("PAIR_FORGET", 0);
	uint64_t up = 0, report = 0;
	uint8_t control = 2u;           /* front harder, then easier */

	for (;;) {
		uint64_t now = pair_now();

		if (up != 0u && now >= up) {
			rm_post_input(control, false);
			control ^= 1u;
			up = 0;
		}
		if (join != 0u && now >= join && up == 0u) {
			struct rm_link *l = rm_lock();
			bool done = l->ctl.have_session && !l->rejoin;

			rm_unlock();
			join = done ? 0u : now + 1000000u;
			if (!done) {
				control = 3u;   /* the next one is *harder* */
				rm_post_input(control, true);
				up = now + hold;
			}
		}
		if (next != 0u && now >= next && up == 0u) {
			printf("L %llu us press\n", (unsigned long long)now);
			rm_post_input(control, true);
			up = now + hold;
			next = now + every + (now * 7919u) % 8333u;
		}
		if (forget != 0u && now >= forget && up == 0u) {
			static const char *const said[] = { "nothing", "freed", "unheard",
							    "refused" };

			forget = 0u;
			rm_forget();
			printf("L FORGET %s", said[rm_forget_wait(0u)]);
			printf(" after %u ms\n", (unsigned)((pair_now() - now) / 1000u));
		}
		if (now >= report) {
			report = now + each;
			pair_report("st");
		}
		k_sleep(K_USEC(1000));
	}
}
