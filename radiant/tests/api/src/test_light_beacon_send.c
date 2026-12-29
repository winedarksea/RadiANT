/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_light_beacon_send.c - a bike light's group sync beacon through the real
 * stack (apps/bike_light/src/light_beacon_radio.h): the channel is opened for
 * each one, and what goes out is the page given, once, at the slot planned.
 * Joins the api suite.
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <string.h>

#include "fake_radio.h"

#include <radiant/radiant_ant.h>
#include <radiant/radiant_event.h>
#include <radiant/radiant_sched.h>

#include "light_beacon_radio.h"

#define BEACON 2u
#define SCAN   3u

static uint32_t bs_n;
static uint32_t bs_at;
static uint8_t bs_page[8];

/* On to `at` (32 bits of the radio's clock, which wrap in this case), noting
 * each beacon that goes out. */
static void bs_run_to(uint32_t at)
{
	static uint32_t seen;
	radiant_time_t t = radiant_radio_now() + (at - (uint32_t)radiant_radio_now());

	while (radiant_radio_now() < t) {
		k_sched_lock();
		if (seen > fake_radio_event_count()) {
			seen = 0u; /* another case's log */
		}
		fake_radio_advance_to(MIN(radiant_radio_now() + 500u, t));
		for (; seen < fake_radio_event_count(); seen++) {
			const struct fake_radio_event *e = fake_radio_event(seen);
			const struct fake_radio_arm *a;

			if (e->kind != FAKE_RADIO_ARM_TX || e->status != RADIANT_RADIO_STATUS_OK) {
				continue;
			}
			a = fake_radio_arm_for_op(e->op);
			if (a->addr[4] == RADIANT_LIGHT_BEACON_DEVICE_TYPE) {
				bs_n++;
				bs_at = (uint32_t)e->t_sync;
				memcpy(bs_page, &a->body[2], 8u);
			}
		}
		k_sched_unlock();
		(void)radiant_event_drain(0u);
		k_sleep(K_USEC(100));
	}
}

ZTEST(api, test_light_beacon_send)
{
	static const uint8_t key[8] = {0xB9u, 0xA5u, 0x21u, 0xFBu, 0xBDu, 0x72u, 0xC3u, 0x45u};
	struct light_beacon b = {0};
	uint8_t page[8];

	(void)radiant_ant_stack_reset();
	k_sched_lock();
	fake_radio_caps_preset_nrf();
	fake_radio_reset();
	(void)radiant_radio_init(radiant_sched_radio_cbs(), NULL);
	(void)radiant_radio_enable();
	k_sched_unlock();
	zassert_ok(radiant_ant_network_address_set(0u, key));
	zassert_true(light_beacon_channels(BEACON, SCAN, 0u, 3u));

	for (uint8_t i = 1u; i <= 4u; i++) {
		b.light_us = (uint32_t)radiant_radio_now() - 20000u;
		light_beacon_plan(&b, (uint32_t)radiant_radio_now());
		memset(page, i, sizeof(page));
		bs_n = 0u;
		zassert_true(light_beacon_send(BEACON, b.slot_us, page));
		bs_run_to(b.slot_us + 2000u);
		zassert_equal(bs_n, 1u, "beacon %u: %u frames", i, bs_n);
		zassert_mem_equal(bs_page, page, 8u, "beacon %u carries page %u", i, bs_page[0]);
		zassert_within((int32_t)(bs_at - b.slot_us), -20, 40, "beacon %u: %d us off", i,
			       (int32_t)(bs_at - b.slot_us));
		zassert_ok(radiant_ant_channel_close(BEACON));
		bs_run_to(b.slot_us + 2u * LIGHT_BEACON_PERIOD_US);
		zassert_equal(bs_n, 1u, "closed, and sent again");
	}

	/* Too late for its slot, or no slot that near: nothing is sent, and the
	 * channel can be opened for the next. */
	bs_n = 0u;
	b.slot_us = (uint32_t)radiant_radio_now() + LIGHT_BEACON_PERIOD_US - 100u;
	zassert_false(light_beacon_send(BEACON, b.slot_us, page));
	bs_run_to(b.slot_us + 2u * LIGHT_BEACON_PERIOD_US);
	zassert_equal(bs_n, 0u);
	zassert_ok(radiant_ant_channel_open(BEACON));

	(void)radiant_ant_stack_reset();
	k_sched_lock();
	fake_radio_advance(400000u);
	(void)radiant_sched_tick();
	k_sched_unlock();
	(void)radiant_event_drain(0u);
}
