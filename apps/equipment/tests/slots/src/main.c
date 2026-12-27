/* SPDX-License-Identifier: Apache-2.0 */
/*
 * When a component's own beacon goes out (src/main.c open_channel()): awake, a
 * kind on the standby grid moves each slot by its timing offset
 * (radiant_fast_offset.h), a kind that is not on it none, and a build without the
 * option none. In standby no slot moves. And when the answer to a command goes out,
 * when Bluetooth has the slot it was meant for, and the next beacon, when the radio
 * does not take a burst of the kind's.
 *
 * Provenance: this project's own specification. No ANT+ document was read for it.
 */
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_ant.h>
#include <radiant/radiant_fast_offset.h>
#include <radiant/radiant_wire.h>

#include "eq_app.h"
#include "fake_radio.h"

#define CYCLE EQ_GRID_EVERY

int equipment_main(void);

static void bring_up(void)
{
	static bool up;

	if (!up) {
		up = true;
		fake_radio_reset();
		fake_radio_caps_preset_nrf();
		(void)equipment_main();
	}
}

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

	bring_up();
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

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
/* The first packet of an answer (page 33 in a burst) in the log from *from on, or
 * NULL within max_us. *from moves behind it and the tries of that packet. */
static const struct fake_radio_arm *next_answer(uint32_t *from, uint32_t max_us)
{
	for (uint32_t waited = 0u; waited < max_us; waited += 1000u) {
		for (; *from < fake_radio_arm_count(); (*from)++) {
			const struct fake_radio_arm *a = fake_radio_arm(*from);

			zassert_not_null(a, "the radio's log is full");
			if (a->kind != FAKE_RADIO_ARM_TX || a->rc != 0) {
				continue;
			}
			if (!a->terminated) {
				break;
			}
			if (a->terminal_status == RADIANT_RADIO_STATUS_OK && a->body[1] == 0x8Au &&
			    a->body[2] == RADIANT_ACT_PAGE_STATUS) {
				run_us(5u * 4000u);
				*from = fake_radio_arm_count();
				return a;
			}
		}
		run_us(1000u);
	}
	return NULL;
}

static struct radiant_act_ctl ctl;      /* a lever */

/* Awake, and the lever paired. */
static struct radiant_act_core *lever_up(void)
{
	static const uint8_t key[16] = { 0xA0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
	static struct radiant_act_core *c;

	bring_up();
	awake_for(60000u);
	if (c == NULL) {
		int slot;

		c = &eq_lock()->core;
		slot = radiant_act_pair_radiant(c, eq_now(), key, RADIANT_ACT_ROUTE_APP,
						RADIANT_ACT_ROLE_RIDER, false);
		zassert_true(slot >= 0, "%d", slot);
		radiant_act_ctl_init(&ctl, key, (uint8_t)slot, c->device_type,
				     CONFIG_EQUIPMENT_DEVICE_NUMBER, 0, NULL);
		zassert_ok(radiant_act_ctl_set_session(&ctl, c->session_id));
		eq_unlock();
	}
	return c;
}

/* The component hears a command of the lever's. Its counter. */
static uint32_t lever_says(struct radiant_act_core *c)
{
	static const uint8_t rc[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 0xFF, 0xFF };
	uint8_t burst[24];
	uint32_t counter;

	zassert_ok(radiant_act_ctl_command(&ctl, eq_now(), rc, sizeof(rc), 0u, burst, &counter));
	(void)eq_lock();
	(void)radiant_act_radiant_receive(c, eq_now(), burst, 24);
	eq_unlock();
	return counter;
}

/* Bluetooth has the radio for the slot at `t` and `more` after it, and at no other
 * time for minutes. */
static void bluetooth_at(radiant_time_t t, uint32_t more)
{
	uint64_t busy = t - 1500u;

	fake_radio_book_arbiter(250u, 1000u);
	fake_radio_book_arbiter_tx(true);
	fake_radio_book_other((uint32_t)(busy / ((busy >> 31) + 1u)), 3000u + more * 8331u);
}

/* Nobody acknowledges here, so each answer that goes out fails and goes once more, a
 * step after the command. The answer whose slot Bluetooth has never went out: it goes
 * in the slots right after, and once more after that. */
ZTEST(eq_slots, test_the_slot_of_an_answer_is_refused)
{
	const uint32_t period = 8331u;
	const uint32_t step = CYCLE * period;
	struct radiant_act_core *c = lever_up();
	uint64_t gap[2];

	for (uint32_t refused = 0u; refused < 2u; refused++) {
		const struct fake_radio_arm *a;
		radiant_time_t t0;
		uint32_t from;

		run_us(3000000u);
		next_arm = fake_radio_arm_count();
		t0 = next_tx(1000000u);
		from = fake_radio_arm_count();
		(void)lever_says(c);
		if (refused != 0u) {
			bluetooth_at(t0 + gap[0], 0u);  /* the slot it had before */
		}
		a = next_answer(&from, 4u * step);
		zassert_not_null(a, "no answer");
		gap[refused] = a->t_sync_at - t0;
		TC_PRINT("refused %u: the answer %u us after the beacon\n", refused,
			 (uint32_t)gap[refused]);
		a = next_answer(&from, 4u * step);
		zassert_not_null(a, "and not once more");
		TC_PRINT("  and once more after %u us\n", (uint32_t)(a->t_sync_at - t0));
		zassert_within(a->t_sync_at - t0, step, period + 1000u);
		zassert_is_null(next_answer(&from, 4u * step), "a third time");
		fake_radio_book_other(0u, 0u);
	}
	zassert_true(gap[1] > gap[0], "the slot was not refused");
	zassert_true(gap[1] < gap[0] + 3u * period, "%u us late", (uint32_t)(gap[1] - gap[0]));
}

/* Three commands of one lever, and the slot of the first answer is refused: a newer
 * command took its place, so it is over. The other two were not tried: they go. */
ZTEST(eq_slots, test_the_slots_after_a_refused_one)
{
	struct radiant_act_core *c = lever_up();
	const struct fake_radio_arm *a;
	uint32_t n[3];
	uint32_t from;
	radiant_time_t t0;

	run_us(3000000u);
	next_arm = fake_radio_arm_count();
	t0 = next_tx(1000000u);
	from = fake_radio_arm_count();
	for (uint32_t i = 0u; i < 3u; i++) {
		n[i] = lever_says(c);
	}
	bluetooth_at(t0 + 2u * 8331u, 0u);
	for (uint32_t i = 1u; i < 3u; i++) {
		a = next_answer(&from, 100000u);
		zassert_not_null(a, "answer %u never went", i);
		zassert_equal(a->body[4], (uint8_t)n[i], "answer %u: the one to %u", i, a->body[4]);
	}
	fake_radio_book_other(0u, 0u);
}

/* The kind's burst: asked for once more 2 ms after a slot, as the rear does for a
 * command to the front (eq_kind_burst_wait()). */
static bool kb_wanted, kb_due;
static uint32_t kb_refused;
static radiant_time_t page_at;          /* the first page written after that */

bool eq_kind_burst_take(int64_t now, uint8_t out[24])
{
	bool take = kb_due;

	ARG_UNUSED(now);
	kb_due = false;
	memset(out, 0, 24);
	return take;
}

int32_t eq_kind_burst_wait(int64_t now)
{
	ARG_UNUSED(now);
	if (!kb_wanted) {
		return -1;
	}
	kb_wanted = false;
	kb_due = true;
	return 2;
}

void eq_kind_burst_done(int64_t now, bool ok)
{
	ARG_UNUSED(now);
	ARG_UNUSED(ok);
}

radiant_ant_err_t __real_radiant_ant_burst_tx(uint8_t channel, uint16_t size, uint8_t *data,
					      uint8_t segment);
radiant_ant_err_t __wrap_radiant_ant_burst_tx(uint8_t channel, uint16_t size, uint8_t *data,
					      uint8_t segment);
/* No kind's burst is taken, as while the channel acknowledges a frame it hears. */
radiant_ant_err_t __wrap_radiant_ant_burst_tx(uint8_t channel, uint16_t size, uint8_t *data,
					      uint8_t segment)
{
	if (data[0] == 0u && segment == RADIANT_ANT_BURST_SEGMENT_START) {
		kb_refused++;
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_PROGRESS;
	}
	return __real_radiant_ant_burst_tx(channel, size, data, segment);
}

radiant_ant_err_t __real_radiant_ant_broadcast_message_tx(uint8_t channel, uint8_t size,
							 const uint8_t *data);
radiant_ant_err_t __wrap_radiant_ant_broadcast_message_tx(uint8_t channel, uint8_t size,
							 const uint8_t *data);
radiant_ant_err_t __wrap_radiant_ant_broadcast_message_tx(uint8_t channel, uint8_t size,
							 const uint8_t *data)
{
	if (kb_refused != 0u && page_at == 0u) {
		page_at = radiant_radio_now();
	}
	return __real_radiant_ant_broadcast_message_tx(channel, size, data);
}

/* The page loaded before stays the next one, and is still written again when Bluetooth
 * has its slot (eq_glue_late()): the radio stack may wait 50 ms with it, and a front
 * gives a silent rear up after 67 ms. */
static void burst_not_taken(bool *ask)
{
	radiant_time_t t0;
	radiant_time_t t1;

	kb_refused = 0u;
	page_at = 0u;
	bring_up();
	awake_for(60000u);
	run_us(3000000u);
	next_arm = fake_radio_arm_count();
	t0 = next_tx(1000000u);
	run_us(3000u);
	*ask = true;
	bluetooth_at(t0 + 2u * 8331u, 1u);
	t0 = next_tx(1000000u);
	t1 = next_tx(1000000u);
	fake_radio_book_other(0u, 0u);
	zassert_equal(kb_refused, 1u, "%u", kb_refused);
	zassert_true(t1 - t0 > 2u * 8331u + 1000u, "the slots were not refused");
	zassert_true(page_at != 0u && page_at < t1, "the page was left alone");
}

ZTEST(eq_slots, test_the_slots_after_a_burst_not_taken)
{
	burst_not_taken(&kb_wanted);
}

/* The same when a slot asks for the burst: nothing was loaded for the next one. */
ZTEST(eq_slots, test_the_slots_after_a_burst_not_taken_at_a_slot)
{
	burst_not_taken(&kb_due);
}
#endif /* CONFIG_RADIANT_SCHED_BOOKING */
