/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The rear gear changer's own beacon, with the 0x22 leader beside it
 * (src/main.c, src/kind_shifting.c), as it leaves standby with a command for the
 * front, and as it goes back.
 *
 * A front that searches finds the rear by the first beacon it hears. When that
 * was still the page loaded in standby, the front listened at that place of the
 * grid at 4 Hz, and the leader, whose period is nearly the same, could have the
 * radio there each time: the press was lost.
 *
 * Provenance: this project's own specification. No ANT+ document was read for it.
 */
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_ant.h>

#include "eq_app.h"
#include "eq_fwd.h"
#include "fake_radio.h"

#define LDR_CH  2u              /* kind_shifting.c */
#define STEP_US (EQ_GRID_EVERY * 8331u)

int equipment_main(void);

/* What the link has for the slot: a part of a command, or nothing. */
static bool command;

bool __wrap_eq_kind_page_take(int64_t now, uint8_t page[8]);
bool __wrap_eq_kind_page_take(int64_t now, uint8_t page[8])
{
	ARG_UNUSED(now);
	memset(page, 0, 8);
	page[0] = EQ_FWD_PAGE;
	return command;
}

static void run_us(uint64_t us)
{
	radiant_time_t end = radiant_radio_now() + us;

	while (radiant_radio_now() < end) {
		radiant_time_t t = MIN(end, radiant_radio_now() + 500u);

		t = MIN(t, MAX(fake_radio_next_due(), radiant_radio_now() + 1u));
		k_sleep(K_USEC(t - radiant_radio_now()));
		k_sched_lock();
		fake_radio_advance_to(t);
		k_sched_unlock();
		k_yield();
	}
}

/* The first frame of device type `type` at or after `from` that is out, or NULL. */
static const struct fake_radio_arm *sent(uint8_t type, radiant_time_t from)
{
	for (uint32_t i = 0u; i < fake_radio_arm_count(); i++) {
		const struct fake_radio_arm *a = fake_radio_arm(i);

		if (a != NULL && a->kind == FAKE_RADIO_ARM_TX && a->rc == 0 &&
		    a->terminated && a->terminal_status == RADIANT_RADIO_STATUS_OK &&
		    a->t_sync_at >= from && a->addr[4] == type) {
			return a;
		}
	}
	return NULL;
}

/* The gear changer's own one, which is waited for. */
static const struct fake_radio_arm *beacon(radiant_time_t from)
{
	for (int ms = 0; ms < 600; ms++) {
		const struct fake_radio_arm *a = sent(RADIANT_ACT_SHIFTING_DEVICE_TYPE, from);

		if (a != NULL) {
			return a;
		}
		run_us(1000u);
	}
	zassert_unreachable("no beacon");
	return NULL;
}

static void wake(void)
{
	(void)eq_lock();
	radiant_act_wake(&eq_lock()->core, eq_now(), true);
	eq_unlock();
	eq_unlock();
	eq_kick();
}

static void *start(void)
{
	fake_radio_reset();
	fake_radio_caps_preset_nrf();
	(void)equipment_main();
	eq_lock()->core.cfg.awake_ms = 300u;
	eq_unlock();
	run_us(1000u);
	wake();
	run_us(1500000u);
	return NULL;
}

ZTEST_SUITE(eq_rear_slots, NULL, start, NULL, NULL, NULL);

/* Whenever the press comes, the first beacon after it is a part of the command,
 * also when the leader's frame was next. Only a standby beacon that was due within
 * a slot of the press goes out as it is. */
ZTEST(eq_rear_slots, test_a_wake_begins_with_the_command)
{
	int behind = 0;
	int late = 0;

	for (int n = 0; n < 60; n++) {
		const struct fake_radio_arm *a, *l;
		radiant_time_t at;

		/* another place in the 250 ms each time */
		run_us(1000000u + (uint32_t)n * 4100u);
		at = radiant_radio_now();
		command = true;
		wake();
		a = beacon(at);
		l = sent(0x22u, at);
		behind += l != NULL && l->t_sync_at < a->t_sync_at;
		if (a->body[2] != EQ_FWD_PAGE && a->t_sync_at < at + 9000u) {
			late++;
			a = beacon(a->t_sync_at + 1u);
		}
		zassert_equal(a->body[2], EQ_FWD_PAGE, "%d: page %u, %u us after the press", n,
			      a->body[2], (uint32_t)(a->t_sync_at - at));
		run_us(200000u);
		command = false;
	}
	TC_PRINT("of 60: %d just behind the leader, %d due already\n", behind, late);
	zassert_true(late < 6);
	zassert_true(behind > 0);
}

/* Every standby has the same slots, so the front and a display that listen to them
 * hear no gap, and the leader keeps its distance from them. */
ZTEST(eq_rear_slots, test_every_standby_keeps_the_same_slot)
{
	radiant_time_t t0 = 0u;

	/* with no front the leader does not move out of the way: without it */
	zassert_ok(radiant_ant_channel_close(LDR_CH));
	for (int n = 0; n < 20; n++) {
		radiant_time_t at;

		wake();
		run_us(1200000u + (uint32_t)n * 3700u);
		at = beacon(radiant_radio_now())->t_sync_at;
		if (n == 0) {
			t0 = at;
		}
		zassert_equal((at - t0) % STEP_US, 0u, "standby %d: %u us from the first one's",
			      n, (uint32_t)((at - t0) % STEP_US));
	}
}
