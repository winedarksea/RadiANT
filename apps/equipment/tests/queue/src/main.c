/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A kind's own channel while the system work queue is busy, as it is for a write
 * to flash or a reset of the pairings: the channel's pages fill the kind's queue,
 * and then the channel closes. The close must be handled all the same, or the
 * channel never opens again (a front that had been reset, on the bench, 2026-12-23).
 */
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/random/random.h>
#include <zephyr/ztest.h>

/* The channel calls of the kind's file: counted, never refused. */
#define radiant_ant_channel_unassign           fake_unassign
#define radiant_ant_channel_assign             fake_assign
#define radiant_ant_channel_id_set             fake_id_set
#define radiant_ant_channel_period_set         fake_period_set
#define radiant_ant_channel_radio_freq_set     fake_freq_set
#define radiant_ant_channel_search_timeout_set fake_timeout_set
#define radiant_ant_channel_open_with_offset   fake_open
#define radiant_ant_channel_close              fake_close
#define radiant_ant_fast_offset_set            fake_offset_set

/* what only the shell uses */
#pragma GCC diagnostic ignored "-Wunused-function"
#if defined(CONFIG_EQUIPMENT_KIND_AERO)
#include "../../../src/kind_aero.c"
#include "eq_kind.h"
#else
#include "../../../src/kind_shifting.c"
#endif

#define CHANNELS 8

static int opens[CHANNELS];
static int closes[CHANNELS];
static uint16_t periods[CHANNELS];
static bool offsets[CHANNELS];  /* the timing offset, since the last assign */

radiant_ant_err_t fake_unassign(uint8_t ch)
{
	ARG_UNUSED(ch);
	return 0;
}

radiant_ant_err_t fake_assign(uint8_t ch, uint8_t type, uint8_t net, uint8_t ext)
{
	ARG_UNUSED(type);
	ARG_UNUSED(net);
	ARG_UNUSED(ext);
	offsets[ch] = false;
	return 0;
}

radiant_ant_err_t fake_id_set(uint8_t ch, uint16_t dn, uint8_t type, uint8_t tt)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(dn);
	ARG_UNUSED(type);
	ARG_UNUSED(tt);
	return 0;
}

radiant_ant_err_t fake_period_set(uint8_t ch, uint16_t period)
{
	periods[ch] = period;
	return 0;
}

radiant_ant_err_t fake_offset_set(uint8_t ch, bool on)
{
	offsets[ch] = on;
	return 0;
}

radiant_ant_err_t fake_freq_set(uint8_t ch, uint8_t freq)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(freq);
	return 0;
}

radiant_ant_err_t fake_timeout_set(uint8_t ch, uint8_t timeout)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(timeout);
	return 0;
}

radiant_ant_err_t fake_open(uint8_t ch, uint16_t offset)
{
	ARG_UNUSED(offset);
	opens[ch]++;
	return 0;
}

radiant_ant_err_t fake_close(uint8_t ch)
{
	closes[ch]++;
	return 0;
}

/* ── The app around it ──────────────────────────────────────────────────── */

static K_MUTEX_DEFINE(mutex);
static struct eq_glue glue;

struct eq_glue *eq_lock(void)
{
	(void)k_mutex_lock(&mutex, K_FOREVER);
	return &glue;
}

void eq_unlock(void)
{
	(void)k_mutex_unlock(&mutex);
}

int64_t eq_now(void)
{
	return k_uptime_get();
}

void eq_kick(void)
{
}

void eq_retain(void)
{
}

uint16_t eq_devnum(void)
{
	return 0x1234u;
}

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	ARG_UNUSED(msg);
}

static uint32_t rnd(void *user, uint8_t bits)
{
	uint32_t v = sys_rand32_get();

	ARG_UNUSED(user);
	return bits >= 32u ? v : (v & ((1u << bits) - 1u));
}

/* Once, for both suites (src/button.c). */
void *kind_setup(void)
{
	static const struct radiant_act_io io = { .random = rnd };
	static bool done;
	struct radiant_act_config cfg;

	if (done) {
		return NULL;
	}
	done = true;
	eq_glue_config(&eq_kind, &cfg);
	cfg.devnum = 0x1234u;
	cfg.has_radiant = true;
	(void)eq_lock();
	zassert_ok(eq_glue_init(&glue, &eq_kind, &cfg, &io, eq_now()));
	if (eq_kind.init != NULL) {
		zassert_ok(eq_kind.init(&glue.core));
	}
	eq_unlock();
	eq_kind.ant_opened();
	k_msleep(50);
	return NULL;
}

ZTEST_SUITE(eq_queue, NULL, kind_setup, NULL, NULL, NULL);

/* ── The busy work queue, and what the radio says meanwhile ─────────────── */

static K_SEM_DEFINE(go, 0, 1);

static void busy_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	(void)k_sem_take(&go, K_FOREVER);
}

static K_WORK_DEFINE(busy_work, busy_fn);

static void pages(uint8_t ch, int n)
{
	for (int i = 0; i < n; i++) {
		uint8_t d[9] = { ch, 1u, 0u, 0u, 0u, 0u, 0u, 0u, 0xF0u };
		const struct radiant_ant_msg m = {
			.id = RADIANT_WIRE_MESG_BROADCAST_DATA_ID, .len = sizeof(d), .data = d,
		};

		zassert_true(eq_kind.ant_message(&m));
	}
}

static void event(uint8_t ch, uint8_t code)
{
	uint8_t d[3] = { ch, RADIANT_WIRE_MESG_EVENT_ID, code };
	const struct radiant_ant_msg m = {
		.id = RADIANT_WIRE_MESG_RESPONSE_EVENT_ID, .len = sizeof(d), .data = d,
	};

	zassert_true(eq_kind.ant_message(&m));
}

/* `n` pages, and the close. */
static void closed_while_busy(uint8_t ch, int n)
{
	(void)k_work_submit(&busy_work);
	k_msleep(1);
	pages(ch, n);
	event(ch, RADIANT_WIRE_EVENT_CHANNEL_CLOSED);
	k_sem_give(&go);
	k_msleep(300);
}

struct sev {
	uint8_t type;
	uint8_t n;
};

EQ_EVQ_DEFINE(sq, struct sev, 8);

/* Any mix of data and 5 types of state event into a full queue: the newest of each
 * state is there, in the order they came. */
ZTEST(eq_queue, test_no_state_event_is_lost)
{
	for (int round = 0; round < 2000; round++) {
		uint8_t newest[6] = { 0 };
		uint8_t seen[6] = { 0 };
		uint8_t last = 0u;
		struct sev e;
		int got = 0;

		sq.dropped = 0u;
		for (uint8_t n = 1; n <= 40u; n++) {
			e.type = (uint8_t)(sys_rand32_get() % 9u);
			e.type = e.type > 5u ? 0u : e.type;
			e.n = n;
			(void)eq_evq_put(&sq, &e, e.type != 0u);
			newest[e.type] = e.type != 0u ? n : 0u;
		}
		zassert_equal(sq.dropped, 32u);
		while (eq_evq_get(&sq, &e, K_NO_WAIT) == 0) {
			zassert_true(e.n > last, "in order");
			last = e.n;
			seen[e.type] = e.type != 0u ? e.n : 0u;
			got++;
		}
		zassert_equal(got, 8);
		zassert_mem_equal(seen, newest, sizeof(seen));
	}
}

/* The timing offset of a 120 Hz beacon: for a channel at 273 counts, and no other. */
static void offset_as_the_period(uint8_t ch, uint16_t period)
{
	zassert_equal(periods[ch], period);
	zassert_equal(offsets[ch], period == 273u &&
				   IS_ENABLED(CONFIG_RADIANT_FAST_SLOT_OFFSET),
		      "channel %u at %u counts", ch, period);
}

#if defined(CONFIG_EQUIPMENT_KIND_AERO)
ZTEST(eq_queue, test_speed_sensor_has_no_timing_offset)
{
	closed_while_busy(SPD_CH, 1);
	offset_as_the_period(SPD_CH, periods[SPD_CH]);
	zassert_not_equal(periods[SPD_CH], 273u);
}

ZTEST(eq_queue, test_speed_sensor_opens_again)
{
	for (int n = 0; n < 40; n++) {
		int was = opens[SPD_CH];

		closed_while_busy(SPD_CH, n);
		zassert_equal(opens[SPD_CH], was + 1, "%d pages before the close", n);
	}
}
#elif defined(CONFIG_EQUIPMENT_SHIFTING_LISTEN)
/* The front follows its rear at 8190 counts without it, and at 273 with it. */
ZTEST(eq_queue, test_listening_channel_follows_the_timing_offset)
{
	closed_while_busy(LST_CH, 0);
	event(LST_CH, RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH);
	event(LST_CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED);
	k_msleep(300);
	offset_as_the_period(LST_CH, RADIANT_ACT_PERIOD_STANDBY);
	eq_fwd_pace_awake(&lst_pace);
	closed_while_busy(LST_CH, 1);           /* heard: it opens at 273 counts */
	offset_as_the_period(LST_CH, 273u);
	event(LST_CH, RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH);
	event(LST_CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED);
	k_msleep(300);
	offset_as_the_period(LST_CH, RADIANT_ACT_PERIOD_STANDBY);
}

ZTEST(eq_queue, test_listening_channel_opens_again)
{
	for (int n = 0; n < 40; n++) {
		int was = opens[LST_CH];

		closed_while_busy(LST_CH, n);
		zassert_equal(opens[LST_CH], was + 1, "%d pages before the close", n);
		zassert_not_equal(lst_period, 0u);
	}
}

/* `eq forget` while the rear is heard: the reset closes the channel itself. */
ZTEST(eq_queue, test_reset_opens_the_listening_channel_again)
{
	int was = opens[LST_CH];
	int shut = closes[LST_CH];

	(void)k_work_submit(&busy_work);
	k_msleep(1);
	pages(LST_CH, 20);
	(void)mem_forget();
	zassert_equal(closes[LST_CH], shut + 1);
	event(LST_CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED);
	k_sem_give(&go);
	k_msleep(300);
	zassert_equal(opens[LST_CH], was + 1);
}

/* The end of the message that goes up, and a rear that is lost. */
ZTEST(eq_queue, test_an_answer_ends_and_a_rear_is_lost)
{
	uint32_t lost = lst_n.lost;

	(void)k_work_submit(&busy_work);
	k_msleep(1);
	up_busy = true;
	pages(LST_CH, 20);
	event(LST_CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED);
	pages(LST_CH, 20);
	event(LST_CH, RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH);
	pages(LST_CH, 20);
	k_sem_give(&go);
	k_msleep(300);
	zassert_false(up_busy);
	zassert_equal(lst_n.lost, lost + 1u);
	pages(LST_CH, 1);
	k_msleep(50);
	zassert_true(lst_tracking, "heard again");
}

/* A message that goes up and has no end for 3 s: no other goes up, or it would take
 * the late end for its own. The channel closes, and that is the way out. */
ZTEST(eq_queue, test_a_late_end_is_nobody_elses)
{
	for (int how = 0; how < 2; how++) {
		int shut;
		int was;

		closed_while_busy(LST_CH, 1);   /* heard: it opens at 273 counts */
		pages(LST_CH, 1);
		k_msleep(50);
		shut = closes[LST_CH];
		was = opens[LST_CH];
		up_busy = true;
		up_t = k_uptime_get();
		/* held while the rear is gone: it goes when that is back */
		lst_tracking = false;
		k_msleep(UP_STUCK_MS + 1000);
		pages(LST_CH, 1);
		k_msleep(50);
		zassert_true(up_busy);
		zassert_equal(closes[LST_CH], shut);

		k_msleep(UP_STUCK_MS);
		pages(LST_CH, 3);
		k_msleep(50);
		zassert_true(up_busy, "it still waits for its end");
		zassert_equal(closes[LST_CH], shut + 1);
		if (how == 1) {
			event(LST_CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED);
		}
		event(LST_CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED);
		k_msleep(300);
		zassert_false(up_busy);
		zassert_equal(opens[LST_CH], was + 1);
	}
}
#else
/* The front sends every slot while it groups, each at its offset, and the 0x22
 * leader's 8192 counts have none. */
ZTEST(eq_queue, test_grouping_channel_follows_the_timing_offset)
{
	zassert_ok(gp_chan_open());
	offset_as_the_period(GP_CH, 273u);
	gp_open = false;
	offset_as_the_period(LDR_CH, 8192u);
}

/* The rear's second window (src/button.c shows when it opens and closes). */
ZTEST(eq_queue, test_the_button_groups_and_stops)
{
	zassert_ok(gp_button(true));
	zassert_equal(gp_button(true), -EALREADY);
	zassert_true(gp_busy());
	zassert_ok(gp_button(false));
	k_msleep(300);
	zassert_false(gp_busy());
}

ZTEST(eq_queue, test_search_channel_of_a_grouping_ends)
{
	for (int n = 0; n < 40; n++) {
		gp_open = true;
		gp_closing = true;
		gp_owned = true;
		closed_while_busy(GP_CH, n);
		zassert_false(gp_open, "%d pages before the close", n);
		zassert_false(gp_closing);
		zassert_false(gp_owned, "the burst that was out ended");
	}
}

ZTEST(eq_queue, test_leader_opens_again)
{
	for (int n = 0; n < 40; n++) {
		int was = opens[LDR_CH];

		ldr_moving = true;
		closed_while_busy(LDR_CH, n);
		zassert_equal(opens[LDR_CH], was + 1, "%d pages before the close", n);
	}
}
#endif
