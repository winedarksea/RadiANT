/* SPDX-License-Identifier: Apache-2.0 */
/*
 * main.c - a light joins a main light, over the real radiant stack and the fake
 * radio: the ports' whole light (radiant/port/light/light_main.c), whose main
 * loop runs in a thread and moves the fake radio's time on each time round. The
 * main light is modelled on the air: its 0x24 frames, at a phase each case sets.
 *
 * The question is the light's own 0x23 slot. While it sends there and listens
 * for a reply, it does not hear a main whose 0x24 slot is at the same time.
 * The light has group sync, as the ports' default: a beacon and a scan too.
 * bike_light.join.no_sync builds it without.
 *
 * And the light as the main: the count in its clock message (0xF8) is that of
 * the slot it goes out in, also when the main loop is late or a slot is skipped.
 *
 * Provenance: original work.
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <string.h>

#include "fake_radio.h"

#include <radiant/radiant_ant.h>
#include <radiant/radiant_channel.h>
#include <radiant/radiant_event.h>

/* The bare-metal build's pass of the event loop. The stack's own thread, which
 * this build has, does the housekeeping while this one sleeps. */
static uint64_t radiant_ant_poll(void)
{
	(void)radiant_event_drain(0u);
	k_sleep(K_USEC(100));
	return 0u;
}

#define main light_main
#include "light_main.c"
#undef main

#define MAIN_DEVICE 4242u
#define MAIN_TT     0x76u
#define CONTROLLER  0x58u

static K_THREAD_STACK_DEFINE(light_stack, 8192);
static struct k_thread light_thread;
static K_SEM_DEFINE(sem_go, 0, 1);
static K_SEM_DEFINE(sem_done, 0, 1);
static radiant_time_t run_until;

/* The main light on the air: a frame every period from main_t0. */
static radiant_time_t main_t0; /* 0: silent */
static uint32_t main_n;
static uint8_t main_index;

static radiant_time_t main_at(uint32_t n)
{
	return main_t0 + (uint64_t)n * RADIANT_PROFILE_LIGHT_PERIOD * 1000000u / 32768u;
}

static void main_queue(void)
{
	uint8_t page[8];
	uint8_t f[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;

	while (main_t0 != 0u && main_at(main_n) < radiant_radio_now() + 200000u) {
		(void)radiant_profile_light_encode_request(
			main_index, RADIANT_PROFILE_LIGHT_PAGE_STATE, 0xFFu, 1u, page);
		(void)radiant_profile_light_to_shared(page);
		len = fake_radio_build_ant_frame(f, MAIN_DEVICE,
						 RADIANT_PROFILE_LIGHT_SHARED_DEVICE_TYPE, MAIN_TT,
						 page);
		(void)fake_radio_air_frame(main_at(main_n), f, len);
		main_n++;
	}
}

/* The light as the main: its 0x24 frames on the air, and the count in each
 * marker less the number of the slot it went out in (the first marker is 0). */
static struct {
	bool on;
	radiant_time_t t0; /* the first marker */
	uint16_t count0;
	unsigned int frames, markers, wrong;
	int16_t last_wrong;
	uint32_t stall_us;     /* the loop stands still this long after */
	unsigned int stall_nth; /* every n-th frame */
	bool stall;
} air24;

/* A broadcast that went out, from the radio's callback as the frame ends. */
void radiant_ant_on_broadcast_sent(uint8_t channel, const uint8_t *payload)
{
	radiant_time_t now = radiant_radio_now();
	uint16_t count;
	int16_t late;

	if (!air24.on || channel != SHARED_CH) {
		return;
	}
	air24.frames++;
	air24.stall = air24.stall_us != 0u && air24.frames % air24.stall_nth == 0u;
	if (payload[1] != RADIANT_LIGHT_PAGE_PHASE) {
		return;
	}
	count = (uint16_t)(payload[5] | ((uint16_t)payload[6] << 8));
	if (air24.markers++ == 0u) {
		air24.t0 = now;
		air24.count0 = count;
	}
	late = (int16_t)(uint16_t)(count - air24.count0 -
				   (uint16_t)((now - air24.t0 + LIGHT_CLOCK_PERIOD_US / 2u) /
					      LIGHT_CLOCK_PERIOD_US));
	if (late != 0) {
		air24.wrong++;
		air24.last_wrong = late;
	}
}

/* Each time round the light's loop. */
void lb_drain(void)
{
	radiant_time_t now = radiant_radio_now();

	main_queue();
	k_sched_lock();
	fake_radio_advance_to(MAX(MIN(fake_radio_next_due(), now + 500u), now + 1u));
	if (air24.stall) {
		air24.stall = false;
		fake_radio_advance_to(radiant_radio_now() + air24.stall_us);
	}
	k_sched_unlock();
	if (radiant_radio_now() >= run_until) {
		k_sem_give(&sem_done);
		(void)k_sem_take(&sem_go, K_FOREVER);
	}
}

static void light_fn(void *a, void *b, void *c)
{
	(void)a;
	(void)b;
	(void)c;
	(void)light_main();
}

static void run(uint32_t us)
{
	static bool started;

	run_until = radiant_radio_now() + us;
	if (!started) {
		started = true;
		(void)k_thread_create(&light_thread, light_stack,
				      K_THREAD_STACK_SIZEOF(light_stack), light_fn, NULL, NULL,
				      NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	} else {
		k_sem_give(&sem_go);
	}
	(void)k_sem_take(&sem_done, K_FOREVER);
}

static void to_light(const uint8_t *page)
{
	zassert_ok(radiant_light_master_rx(&lm, page));
	take_action();
	kick();
}

/* A controller's Connect, as secondary `index`. */
static void connect(uint8_t index)
{
	struct radiant_profile_light_connect c;
	uint8_t page[8];

	memset(&c, 0, sizeof(c));
	c.light_index = index;
	c.n_secondaries = 1u;
	c.controller_id = CONTROLLER;
	c.light_type = LIGHT_TYPE;
	c.main_device = MAIN_DEVICE;
	c.main_trans = MAIN_TT;
	zassert_ok(radiant_profile_light_encode_connect(&c, page));
	to_light(page);
}

/* The main sends from the light's second next slot on, `off` after it. */
static void main_start(int32_t off, uint8_t index)
{
	main_index = index;
	main_n = 0u;
	main_t0 = radiant_channel_next_slot(LIGHT_CH) + 2u * LIGHT_CLOCK_PERIOD_US + off;
}

/* Until the light hears the main, or `limit_us`. The time it took. */
static uint32_t wait_heard(uint32_t limit_us)
{
	radiant_time_t t0 = radiant_radio_now();
	unsigned int rx0 = counts.shared_rx;

	while (counts.shared_rx == rx0 && radiant_radio_now() - t0 < limit_us) {
		run(5000u);
	}
	return (uint32_t)(radiant_radio_now() - t0);
}

/* The main goes, and the light leaves its network. */
static void part(void)
{
	uint8_t page[8];

	if (lm.role != RADIANT_LIGHT_UNCONNECTED) {
		zassert_ok(radiant_profile_light_encode_disconnect(0u, CONTROLLER, page));
		to_light(page);
	}
	main_t0 = 0u;
	run(1000000u);
	fake_radio_air_clear();
	zassert_equal(lm.role, RADIANT_LIGHT_UNCONNECTED);
	zassert_equal(open_kind, SH_NONE);
}

static void *setup(void)
{
	fake_radio_caps_preset_nrf();
	fake_radio_reset();
	/* The CH572's: one address at a time, and its arm lead, the ports' longest. */
	fake_radio_caps_mut()->max_filters = 1u;
	fake_radio_caps_mut()->min_arm_lead_us = 800u;
	fake_radio_set_tx_terminal_delay_us(110u);
	fake_radio_set_rx_frame_delay_us(110u);
	fake_radio_set_rx_terminal_delay_us(37u);
	run(1000000u);
	return NULL;
}

/* A main's slot at every phase, close together where the light cannot hear it. */
ZTEST(join, test_joins_from_every_phase)
{
	unsigned int deaf = 0u;
	uint8_t index = 2u;

	for (int32_t off = -3000; off < (int32_t)LIGHT_CLOCK_PERIOD_US - 3000;
	     off += off < 5000 ? 200 : 4000) {
		unsigned int m0 = rephases;
		unsigned int moved;
		uint32_t us;

		main_start(off, index);
		run(400000u);
		connect(index);
		us = wait_heard(6000000u);
		moved = rephases - m0;
		zassert_true(us < 2000000u, "off %d index %u: %u ms, moved %u", off, index,
			     us / 1000u, moved);
		if (us < LIGHT_SLOT_DEAF_US) {
			zassert_equal(moved, 0u, "off %d: heard at once", off);
		} else {
			deaf++;
			zassert_equal(moved, 1u, "off %d index %u: %u", off, index, moved);
		}
		/* Clear of the main now. One that heard it at once may have to move by the
		 * usual rule; one that was deaf is already in its place. */
		run(4000000u);
		zassert_true(rephases - m0 <= 1u, "off %d index %u", off, index);
		zassert_true(light_slot_gap_us((uint32_t)light_tx_at,
					       (uint32_t)main_at(main_n - 1u)) >
				     LIGHT_SLOT_GUARD_US - 200u,
			     "off %d index %u", off, index);
		part();
		index = index == 9u ? 2u : index + 1u;
	}
	/* The phases do hold the ones this is about: 1.1 ms before to 3.2 after. */
	zassert_true(deaf >= 15u, "%u", deaf);
}

/* No main at all: a few moves, then the search ends and the light stays put. */
ZTEST(join, test_a_silent_main)
{
	unsigned int m0 = rephases;

	connect(3u);
	run(29000000u);
	zassert_equal(rephases - m0, 4u, "%u", rephases - m0);
	zassert_equal(lm.role, RADIANT_LIGHT_SECONDARY);
	run(3000000u);
	zassert_equal(lm.role, RADIANT_LIGHT_UNCONNECTED);
	run(20000000u);
	zassert_equal(rephases - m0, 4u, "%u", rephases - m0);
	part();
}

/* A main that starts just after the first move, and on the light's new slot: the
 * second move finds it. */
ZTEST(join, test_a_main_that_starts_on_the_new_slot)
{
	unsigned int m0 = rephases;
	uint32_t us;

	connect(3u);
	run(LIGHT_SLOT_DEAF_US + 500000u);
	zassert_equal(rephases - m0, 1u);
	main_start(1000, 3u);
	us = wait_heard(10000000u);
	zassert_true(us < 8500000u, "%u ms", us / 1000u);
	zassert_equal(rephases - m0, 2u);
	part();
}

#if LIGHT_GROUP_SYNC
/* A beacon booked before the 0x23 slot moves can be on the first frame at the new
 * place: it was planned round the old one. The light's own frame goes first, and at
 * most the beacon is lost. The light hears its main all the time. */
ZTEST(join, test_a_beacon_on_the_new_slot)
{
	static const int32_t delta[] = {-3000, -1000, 0, 1000, 3000};
	const uint32_t p = LIGHT_CLOCK_PERIOD_US;

	for (uint8_t i = 0u; i < ARRAY_SIZE(delta); i++) {
		unsigned int tx, rx, moves;
		uint8_t page[8];
		uint32_t at;

		main_start(-28000, 3u);
		run(400000u);
		connect(3u);
		/* Its main sends no markers: after 10 s it takes part by itself. */
		run(12000000u);
		zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_LEAD);

		at = (uint32_t)shared_rx_at + light_slot_place_us(3u);
		while ((int32_t)(at - now_us() - LIGHT_BEACON_PERIOD_US - LIGHT_BEACON_LEAD_US) < 5000) {
			at += p;
		}
		(void)radiant_ant_channel_close(BEACON_CH);
		bcn.slot_us = at + (uint32_t)delta[i];
		zassert_true(light_beacon_body(&bcn, &lm, &clk, now_us(), page));
		zassert_true(light_beacon_send(BEACON_CH, bcn.slot_us, page));
		bcn.open = true;

		/* As phase_check() does it, in time for a first frame at `at`. */
		run(at - now_us() - p - p * 7u / 10u);
		moves = rephases;
		zassert_ok(radiant_ant_channel_close(LIGHT_CH));
		rephasing = true;
		reopen_due = radiant_radio_now() + 2000000u;
		run(at - now_us() - 5000u);
		zassert_equal(rephases, moves + 1u);
		zassert_within((int32_t)((uint32_t)radiant_channel_next_slot(LIGHT_CH) - at), 0, 500,
			       "the first frame is not where the beacon is");
		zassert_true(bcn.open, "%d: no beacon there", delta[i]);

		tx = counts.light_tx;
		rx = counts.shared_rx;
		run(8u * p);
		zassert_equal(counts.light_tx - tx, 8u, "%d: %u 0x23 frames of 8", delta[i],
			      counts.light_tx - tx);
		zassert_equal(counts.shared_rx - rx, 8u, "%d: heard %u of 8", delta[i],
			      counts.shared_rx - rx);
		zassert_equal(rephases, moves + 1u);
		part();
	}
}
#endif

/* The light as the main of one secondary, which stays silent. */
static void be_main(void)
{
	connect(1u);
	run(2000000u);
	zassert_equal(open_kind, SH_MASTER);
	memset(&air24, 0, sizeof(air24));
	air24.on = true;
}

/* The loop comes back after the next slot is booked, 2.4 ms after the frame: up
 * to 5 ms is what a CH572 with group sync does (bench, 2026-12-30). Every third
 * frame, so that both the event that asks for a marker and the one that says it
 * has gone come late. */
ZTEST(join, test_marker_count_when_the_loop_is_late)
{
	static const uint32_t stall[] = {0u, 1000u, 3000u, 6000u, 30000u};

	for (uint8_t i = 0u; i < ARRAY_SIZE(stall); i++) {
		be_main();
		air24.stall_us = stall[i];
		air24.stall_nth = 3u;
		run(40000000u);
		air24.on = false;
		zassert_true(air24.markers >= 35u, "%u us: %u markers", stall[i], air24.markers);
		zassert_equal(air24.wrong, 0u, "%u us: %u of %u markers wrong, the last by %d",
			      stall[i], air24.wrong, air24.markers, air24.last_wrong);
		part();
	}
}

/* The slot of a marker does not run: the marker goes out a period later, with
 * the count of the slot it then has. */
ZTEST(join, test_marker_count_after_a_skipped_slot)
{
	unsigned int skipped = 0u;
	bool again = false;

	be_main();
	lm.rider_sync_off = true; /* no scan: the next arm is known */
	run(3000000u);
	for (unsigned int i = 0u; i < 400u; i++) {
		unsigned int n = counts.light_tx;

		while (counts.light_tx == n) {
			run(100u);
		}
		/* The 0x23 frame is out and its reply window armed: 0x24 is next. */
		again = !again && shared_page[1] == RADIANT_LIGHT_PAGE_PHASE;
		if (again) {
			unsigned int f = air24.frames;

			fake_radio_force_next_arm(RADIANT_RADIO_ETIME);
			run(LIGHT_CLOCK_PERIOD_US * 3u / 4u);
			zassert_equal(air24.frames, f, "the slot was not skipped");
			skipped++;
		}
	}
	air24.on = false;
	lm.rider_sync_off = false;
	zassert_true(skipped >= 20u, "%u", skipped);
	zassert_true(air24.markers >= 20u, "%u", air24.markers);
	zassert_equal(air24.wrong, 0u, "%u of %u markers wrong, the last by %d", air24.wrong,
		      air24.markers, air24.last_wrong);
	part();
}

/* Where the pattern is less where the radio's clock is, in 1/32768 s. */
static uint16_t off_line(void)
{
	radiant_time_t now = radiant_radio_now();

	return (uint16_t)(radiant_light_master_cycle_pos(&lm, light_clock_since(&clk, (uint32_t)now)) -
			  (uint16_t)((now % 2000000u) * 512u / 15625u));
}

static void no_step(uint16_t before, const char *what)
{
	int32_t d = (int16_t)(uint16_t)(off_line() - before);

	TC_PRINT("%s: %d us\n", what, d * 15625 / 512);
	zassert_within(d, 0, 33, "%s: the pattern moved %d us", what, d * 15625 / 512);
}

/* The light leaves one message grid for another, as the main and as a secondary of a
 * main that sends no markers: its pattern runs on, whether the loop is late or not. */
ZTEST(join, test_the_pattern_runs_on)
{
	static const int32_t phase[] = {-50000, -21000, 25000, 60000};

	for (uint8_t i = 0u; i < 2u * ARRAY_SIZE(phase); i++) {
		uint16_t at;

		memset(&air24, 0, sizeof(air24));
		air24.on = true;
		air24.stall_us = i % 2u != 0u ? 5000u : 0u;
		air24.stall_nth = 3u;
		run(3000000u);

		at = off_line();
		connect(1u);
		run(3000000u);
		zassert_equal(open_kind, SH_MASTER);
		no_step(at, "0x23 to main");
		at = off_line();
		part();
		run(2000000u);
		no_step(at, "main to 0x23");

		at = off_line();
		main_start(phase[i / 2u], 2u);
		connect(2u);
		run(4000000u);
		zassert_equal(open_kind, SH_SLAVE);
		zassert_true(shared_rx_at != 0u);
		no_step(at, "0x23 to secondary");
		/* The main stops: the search ends 30 s on. */
		at = off_line();
		main_t0 = 0u;
		fake_radio_air_clear();
		run(35000000u);
		zassert_equal(lm.role, RADIANT_LIGHT_UNCONNECTED);
		no_step(at, "secondary to 0x23, main lost");
		part();
	}
	air24.on = false;
}

ZTEST_SUITE(join, NULL, setup, NULL, NULL, NULL);
