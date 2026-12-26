/* SPDX-License-Identifier: Apache-2.0 */
/*
 * When a component's own beacon goes out (src/main.c open_channel()): awake, a
 * kind on the standby grid moves each slot by its timing offset
 * (radiant_fast_offset.h), a kind that is not on it none, and a build without the
 * option none. In standby no slot moves.
 *
 * Provenance: this project's own specification. No ANT+ document was read for it.
 */
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_fast_offset.h>

#include "eq_app.h"
#include "fake_radio.h"

#define CYCLE EQ_GRID_EVERY

int equipment_main(void);

/* `us` of the radio's clock, the kernel's beside it. */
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

static uint32_t next_arm;

/* The t_sync of the next transmit that went out. */
static radiant_time_t next_tx(uint32_t max_us)
{
	for (uint32_t waited = 0u; waited < max_us; waited += 1000u) {
		for (; next_arm < fake_radio_arm_count(); next_arm++) {
			const struct fake_radio_arm *a = fake_radio_arm(next_arm);

			zassert_not_null(a, "the radio's log is full");
			if (a->kind != FAKE_RADIO_ARM_TX || a->rc != 0) {
				continue;
			}
			if (!a->terminated) {
				break;          /* not out yet */
			}
			if (a->terminal_status == RADIANT_RADIO_STATUS_OK) {
				next_arm++;
				return a->t_sync_at;
			}
		}
		run_us(1000u);
	}
	zassert_unreachable("no transmit in %u us", max_us);
	return 0u;
}

/* Of a slot of the pattern; 0 where there is none. */
static uint32_t want(uint32_t slot)
{
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	if (IS_ENABLED(CONFIG_EQUIPMENT_STUB_GRID)) {
		return radiant_fast_offset_us(CONFIG_EQUIPMENT_DEVICE_NUMBER, EQ_TRANS_TYPE,
					      (uint8_t)(slot % CYCLE));
	}
#endif
	ARG_UNUSED(slot);
	return 0u;
}

static void awake_for(uint32_t ms)
{
	struct radiant_act_core *c = &eq_lock()->core;

	c->cfg.awake_ms = ms;
	radiant_act_wake(c, eq_now(), true);
	eq_unlock();
	eq_kick();
}

ZTEST_SUITE(eq_slots, NULL, NULL, NULL, NULL, NULL);

ZTEST(eq_slots, test_the_own_beacon)
{
	uint32_t period = IS_ENABLED(CONFIG_EQUIPMENT_STUB_GRID) ? 8331u : 250000u;
	uint32_t moved = 0u;
	radiant_time_t t0;

	fake_radio_reset();
	fake_radio_caps_preset_nrf();
	(void)equipment_main();
	t0 = next_tx(1000000u);
	for (uint32_t k = 1u; k < 2u * CYCLE + 5u; k++) {
		int64_t off = (int64_t)(next_tx(1000000u) - t0) - (int64_t)k * period;

		zassert_equal(off, want(k), "slot %u goes out %d us from the grid, not %u", k,
			      (int)off, want(k));
		moved += off != 0 ? 1u : 0u;
	}
	TC_PRINT("%u of %u slots moved\n", moved, 2u * CYCLE + 4u);
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET) && defined(CONFIG_EQUIPMENT_STUB_GRID)
	zassert_true(moved > CYCLE, "%u", moved);
#else
	zassert_equal(moved, 0u);
#endif
	if (!IS_ENABLED(CONFIG_EQUIPMENT_STUB_GRID)) {
		return;
	}

	/* Standby: one slot in 30, exact. Then a wake: the pattern again, and the
	 * kept slot is its first. */
	awake_for(1u);
	run_us(600000u);
	next_arm = fake_radio_arm_count();
	t0 = next_tx(1000000u);
	for (uint32_t k = 1u; k <= 8u; k++) {
		zassert_equal(next_tx(1000000u) - t0, (uint64_t)k * CYCLE * period,
			      "standby beacon %u", k);
	}
	t0 += 8u * CYCLE * period;
	awake_for(60000u);
	for (uint32_t n = 0u; n < 2u * CYCLE; n++) {
		uint32_t from = (uint32_t)(next_tx(1000000u) - t0);
		uint32_t k = from / period;

		zassert_equal(from - k * period, want(k), "slot %u after the kept one", k);
	}
}
