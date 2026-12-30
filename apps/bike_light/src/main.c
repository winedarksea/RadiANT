/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/bike_light - an ANT+ bike light on a board: radiant_light_master on
 * the 0x23 broadcast channel, the 0x24 shared channel when it joins a
 * network, and the LED driven by the pattern clock. The bench fixture for
 * the Bike Lights gates (docs/device-profiles.md 3.21): a controller (an
 * Edge, the dongle, tools/ant_light_control.py) connects it, forms a network
 * with it and changes its mode, and three of these flash in step.
 *
 * Channels: 0 is the light's own 0x23 master, 1 the 0x24 shared channel
 * (master on a main light, slave on a secondary), opened and closed as
 * radiant_light_master_action() asks, 2 the group sync scan (a background
 * scan for other lights' beacons, open 1.1 s every 20 s) and 3 this light's
 * own beacon (light_beacon.h), both with CONFIG_RADIANT_LIGHT_GROUP_SYNC.
 *
 * Contexts: radiant's event thread runs radiant_ant_on_message(), which
 * feeds the light and loads the next page; a work item makes the channel
 * changes; a timer ticks a secondary's pattern clock between the frames it
 * hears; the LED thread samples radiant_light_master_level() every 500 us;
 * a second work item runs group sync and opens and closes its channels; a
 * third moves a secondary's 0x23 slot away from its main's shared slot
 * (light_slot.h).
 * Times are on the radio's clock (radiant_radio_now()), which received
 * frames are stamped on.
 * `lock` covers the light, the clock, open_kind and the secondary's timer.
 * No radiant_ant_* call is made under it: a call that can change the light's
 * wanted channel only notes it (take_action), and the caller kicks the work
 * item after its own transmission (kick).
 *
 * LEDs: led0 is lit at any level but off, led1 (if the board has one) at
 * HIGH only, so Beacon + steady shows its base on led0 and its pulse on
 * led1. With CONFIG_BIKE_LIGHT_PWM, pwm-led0 alone shows the light, dimmed
 * by level, intensity and brake (light_duty.h), and led0/led1 are left
 * alone: pwm-led0 is one of their pins on the boards this runs on.
 *
 * The starter light (light.conf, CONFIG_BIKE_LIGHT_PRODUCT) adds the house
 * thread: the button (light_button.h), the mode to wake up in
 * (light_last.h), the battery (light_batt.h) and the watchdog's proof that
 * this thread, the LED thread and the radio run. A 2 s hold ends in System
 * OFF; the button is the way out, a USB cable is not (light_wake.h).
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/spinlock.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_event.h>
#include <radiant/radiant_light_master.h>
#include <radiant/radiant_light_sync.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_profile_light.h>
#include <radiant/radiant_wire.h>

#include "app_restart.h"
#include "light_beacon.h"
#include "light_beacon_radio.h"
#include "light_clock.h"
#include "light_devnum.h"
#include "light_glue.h"
#include "light_slot.h"

LOG_MODULE_REGISTER(bike_light, LOG_LEVEL_INF);

#define LIGHT_CH    0u
#define SHARED_CH   1u
#define SCAN_CH     2u
#define BEACON_CH   3u
BUILD_ASSERT((IS_ENABLED(CONFIG_RADIANT_LIGHT_GROUP_SYNC) ? BEACON_CH : SHARED_CH) <
		     CONFIG_RADIANT_MAX_CHANNELS,
	     "a channel number the stack does not hold");
/* Group sync housekeeping and its channels' open/close, this often. */
#define GROUP_STEP_MS 100
#define ANT_NETWORK 0u
/* Slave search before a secondary gives the main light up: 30 s (2.5 s
 * units), then radiant_light_master_shared_lost(). */
#define SHARED_SEARCH_TIMEOUT 12u
#define LED_POLL_US 500
/* The work item waits this long (50 ms steps) for EVENT_CHANNEL_CLOSED
 * before it unassigns anyway. */
#define CLOSE_WAIT_STEPS 40
/* A shared channel that would not open is tried again after this long, for
 * as long as the light still wants it. */
#define SHARED_RETRY_MS 1000

/* A certified module's transmitter (module.conf): BLE's modulation, no coded
 * PHY, 2457 MHz and +4 dBm at most, for the whole image. */
#if defined(CONFIG_BIKE_LIGHT_CERTIFIED_MODULE)
BUILD_ASSERT(IS_ENABLED(CONFIG_RADIANT_NRF_TX_BLE_1MBIT),
	     "a certified module transmits with BLE's modulation: "
	     "CONFIG_RADIANT_NRF_TX_BLE_1MBIT=y");
BUILD_ASSERT(!IS_ENABLED(CONFIG_RADIANT_PHY_LR_CODED),
	     "a certified module's light has no coded PHY: CONFIG_RADIANT_PHY_LR_CODED=n");
BUILD_ASSERT(RADIANT_PROFILE_LIGHT_RF_FREQ == 57u, "the light only uses 2457 MHz");
BUILD_ASSERT(CONFIG_BIKE_LIGHT_TX_POWER_LEVEL <= RADIANT_WIRE_RADIO_TX_POWER_LVL_4,
	     "+4 dBm at most");
#endif

/* The channel period, 4084 / 32768 s: exact in ticks on a 32768 Hz clock. */
#if CONFIG_SYS_CLOCK_TICKS_PER_SEC == 32768
#define PERIOD_TIMEOUT K_TICKS(RADIANT_PROFILE_LIGHT_PERIOD)
#else
#define PERIOD_TIMEOUT K_USEC(LIGHT_CLOCK_PERIOD_US)
#endif

static const uint8_t ant_plus_key[8] = {0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45};

static uint16_t device_number; /* set once, first in main() */
static struct radiant_light_master lm;
static struct light_clock clk;
static struct radiant_light_sync gsync; /* under lock */
static struct light_beacon bcn;         /* under lock */
static struct k_spinlock lock;

/* ── The shared channel: wanted (from the light's actions) and current ── */

enum shared_kind { SH_NONE = 0, SH_MASTER, SH_SLAVE };

static enum shared_kind want_kind;       /* under lock */
static struct radiant_light_action_args want_args;
static enum shared_kind cur_kind;        /* the work item's */
static struct radiant_light_action_args cur_args;
/* What the events may assume is open: set under `lock` once the channel
 * opened, cleared under `lock` before it is closed, so no event of a
 * channel on its way out is taken for the next one's. */
static enum shared_kind open_kind;
static bool closing;                     /* the work item's: a close started */
static atomic_t closed_seen;             /* EVENT_CHANNEL_CLOSED since then */
static uint8_t close_waits;
static bool kick_wanted;                 /* under lock: the work item must run */
/* A secondary's 0x23 slot (light_slot.h), under lock: the last 0x23 frame
 * sent, the last shared frame heard, the last check. */
static uint32_t light_tx_at;
static uint32_t shared_rx_at;
static uint32_t slot_checked_at;
static atomic_t slot_moving;             /* the 0x23 channel is closing to move */
static atomic_t light_closed;            /* its EVENT_CHANNEL_CLOSED came */
static uint8_t slot_waits;               /* the slot work item's */
static atomic_t n_slot_moves;
/* The rider switched the light off: dark, and no controller changes it. */
static atomic_t going_off;

static void shared_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(shared_work, shared_work_fn);
static void secondary_tick_fn(struct k_timer *t);
static K_TIMER_DEFINE(secondary_timer, secondary_tick_fn, NULL);

/* The radio's clock: received frames' timestamps are on it. */
static uint32_t now_us(void)
{
	return (uint32_t)radiant_radio_now();
}

/* `lock` held: which channel the pattern clock runs on changes with it. */
static void set_open_kind(enum shared_kind kind)
{
	open_kind = kind;
	light_clock_new_grid(&clk);
}

/* After every call that can change the role, `lock` held. Notes what the
 * light wants; the caller calls kick() once it released the lock and sent
 * its frame. */
static void take_action(void)
{
	struct radiant_light_action_args a;
	enum radiant_light_action act = radiant_light_master_action(&lm, &a);

	switch (act) {
	case RADIANT_LIGHT_ACT_OPEN_SHARED_MASTER:
		want_kind = SH_MASTER;
		want_args = a;
		break;
	case RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE:
		want_kind = SH_SLAVE;
		want_args = a;
		break;
	case RADIANT_LIGHT_ACT_CLOSE_SHARED:
		want_kind = SH_NONE;
		break;
	default:
		return;
	}
	kick_wanted = true;
}

static void kick(void)
{
	bool k;
	k_spinlock_key_t key = k_spin_lock(&lock);

	k = kick_wanted;
	kick_wanted = false;
	k_spin_unlock(&lock, key);
	if (k) {
		(void)k_work_reschedule(&shared_work, K_NO_WAIT);
	}
}

/* The last frame a light wrote to the shared channel, under `lock` where it is
 * made: on_shared_skipped() mends a main's. */
static uint8_t shared_page[8];

static int shared_open(enum shared_kind kind, const struct radiant_light_action_args *a)
{
	uint8_t type = kind == SH_MASTER ? RADIANT_WIRE_CHANNEL_TYPE_SHARED_MASTER :
					   RADIANT_WIRE_CHANNEL_TYPE_SHARED_SLAVE;
	bool acked = false;
	bool have;
	k_spinlock_key_t key;

	if (radiant_ant_channel_assign(SHARED_CH, type, ANT_NETWORK, 0u) != 0 ||
	    radiant_ant_channel_id_set(SHARED_CH, a->device_number,
				       RADIANT_PROFILE_LIGHT_SHARED_DEVICE_TYPE,
				       a->trans_type) != 0 ||
	    radiant_ant_channel_radio_tx_power_set(SHARED_CH, CONFIG_BIKE_LIGHT_TX_POWER_LEVEL,
						   0u) != 0 ||
	    radiant_ant_channel_period_set(SHARED_CH, RADIANT_PROFILE_LIGHT_PERIOD) != 0 ||
	    radiant_ant_channel_radio_freq_set(SHARED_CH, RADIANT_PROFILE_LIGHT_RF_FREQ) != 0 ||
	    (kind == SH_SLAVE &&
	     radiant_ant_channel_search_timeout_set(SHARED_CH, SHARED_SEARCH_TIMEOUT) != 0)) {
		LOG_ERR("shared channel set-up refused");
		(void)radiant_ant_channel_unassign(SHARED_CH);
		return -EIO;
	}
	/* radiant opens a master as far as it can from every other one. With only
	 * the 0x23 channel open that is half a period from it, where the
	 * secondaries take the main's 0x23 to be (light_slot.h). So a beacon that
	 * is booked ends here; beacon_step(), on this same work queue, books the
	 * next one. */
	if (IS_ENABLED(CONFIG_RADIANT_LIGHT_GROUP_SYNC) && kind == SH_MASTER) {
		bool beacon;

		key = k_spin_lock(&lock);
		beacon = bcn.open;
		bcn.open = false;
		k_spin_unlock(&lock, key);
		if (beacon) {
			(void)radiant_ant_channel_close(BEACON_CH);
		}
	}
	if (radiant_ant_channel_open(SHARED_CH) != 0) {
		LOG_ERR("shared channel open refused");
		(void)radiant_ant_channel_unassign(SHARED_CH);
		return -EIO;
	}
	/* The first frame once it is open (a write before is refused): a
	 * master's first message, a slave's reply buffer, which also sets its
	 * shared address. */
	key = k_spin_lock(&lock);
	/* -EAGAIN if the role changed since the work read it: nothing to
	 * load (the next work run closes the channel again). */
	have = radiant_light_master_next_shared(&lm, shared_page, &acked) == 0;
	take_action();
	set_open_kind(kind);
	/* The first check is LIGHT_SLOT_DEAF_US from now. */
	slot_checked_at = now_us() + LIGHT_SLOT_DEAF_US - LIGHT_SLOT_DEAF_AGAIN_US;
	k_spin_unlock(&lock, key);
	if (have) {
		(void)radiant_ant_broadcast_message_tx(SHARED_CH, 8u, shared_page);
	}
	kick();
	LOG_INF("shared %s open: #%u tt 0x%02x",
		kind == SH_MASTER ? "master" : "slave", a->device_number, a->trans_type);
	return 0;
}

/* Brings the shared channel to what the light wants: close (and unassign,
 * which may need a few tries while the close completes), then open. */
static void shared_work_fn(struct k_work *w)
{
	enum shared_kind kind;
	struct radiant_light_action_args a;
	k_spinlock_key_t key;

	ARG_UNUSED(w);
	key = k_spin_lock(&lock);
	kind = want_kind;
	a = want_args;
	k_spin_unlock(&lock, key);

	/* A close under way is finished even if the light now wants the
	 * same channel again (a Disconnect, then a Connect to the same main
	 * within the close): the channel is closed by then, and only the
	 * open below brings it back. */
	if (cur_kind != SH_NONE &&
	    (closing || kind != cur_kind || a.device_number != cur_args.device_number ||
	     a.trans_type != cur_args.trans_type)) {
		if (!closing) {
			bool lost;

			closing = true;
			close_waits = 0u;
			key = k_spin_lock(&lock);
			lost = open_kind == SH_NONE; /* the slave closed itself */
			set_open_kind(SH_NONE);      /* 0x23 is the reference again */
			shared_rx_at = 0u; /* the old main's grid is not the next one's */
			k_timer_stop(&secondary_timer);
			k_spin_unlock(&lock, key);
			if (!lost) {
				(void)radiant_ant_channel_close(SHARED_CH);
			}
		}
		/* Unassign only after its EVENT_CHANNEL_CLOSED went by, so
		 * no event of this channel is read as the next one's. */
		if ((atomic_get(&closed_seen) == 0 && close_waits++ < CLOSE_WAIT_STEPS) ||
		    radiant_ant_channel_unassign(SHARED_CH) != 0) {
			(void)k_work_reschedule(&shared_work, K_MSEC(50));
			return;
		}
		(void)atomic_set(&closed_seen, 0);
		closing = false;
		cur_kind = SH_NONE;
		LOG_INF("shared channel closed");
	}
	if (kind != SH_NONE && cur_kind == SH_NONE) {
		if (shared_open(kind, &a) == 0) {
			cur_kind = kind;
			cur_args = a;
		} else {
			/* Nothing else would run this again until the light
			 * changes its mind: the role would stay unserved. */
			(void)k_work_reschedule(&shared_work, K_MSEC(SHARED_RETRY_MS));
		}
	}
}

/* ── A secondary's 0x23 slot, away from its main's two ───────────────── */

enum slot_step { SLOT_IDLE = 0, SLOT_CLOSING, SLOT_OPENING };

static enum slot_step slot_step; /* the slot work item's */

static void slot_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(slot_work, slot_work_fn);

/* on_light_tx() found the 0x23 slot on one of the main's two: close the
 * channel, then, once its EVENT_CHANNEL_CLOSED came, open it again at this
 * light's place between them (light_slot.h). One silent period. */
static void slot_work_fn(struct k_work *w)
{
	uint8_t body[8];
	uint32_t sh;
	uint32_t off_us;
	uint8_t index;
	k_spinlock_key_t key;

	ARG_UNUSED(w);
	if (atomic_get(&slot_moving) == 0) {
		return;
	}
	if (slot_step == SLOT_IDLE) {
		(void)atomic_set(&light_closed, 0);
		if (radiant_ant_channel_close(LIGHT_CH) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			(void)atomic_set(&slot_moving, 0);
			return;
		}
		slot_step = SLOT_CLOSING;
		slot_waits = 0u;
	}
	if (slot_step == SLOT_CLOSING) {
		if (atomic_get(&light_closed) == 0 && slot_waits++ < CLOSE_WAIT_STEPS) {
			(void)k_work_reschedule(&slot_work, K_MSEC(50));
			return;
		}
		slot_step = SLOT_OPENING;
	}
	key = k_spin_lock(&lock);
	sh = light_slot_shared_at(light_tx_at, shared_rx_at);
	index = lm.index;
	k_spin_unlock(&lock, key);
	off_us = light_slot_reopen_us(now_us(), sh, index);
	if (radiant_ant_channel_open_with_offset(LIGHT_CH, light_slot_offset_counts(off_us)) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR &&
	    radiant_ant_channel_open(LIGHT_CH) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		/* The light is off the air until it opens: keep trying. */
		LOG_ERR("0x23 channel reopen refused");
		(void)k_work_reschedule(&slot_work, K_MSEC(SHARED_RETRY_MS));
		return;
	}
	/* A page for the first frame, as at start-up (main()). */
	key = k_spin_lock(&lock);
	light_tx_at = 0u;
	light_clock_new_grid(&clk); /* the reference, if the main has gone meanwhile */
	radiant_light_master_next(&lm, body);
	take_action();
	k_spin_unlock(&lock, key);
	(void)radiant_ant_broadcast_message_tx(LIGHT_CH, 8u, body);
	kick();
	slot_step = SLOT_IDLE;
	atomic_inc(&n_slot_moves);
	(void)atomic_set(&slot_moving, 0);
	LOG_INF("0x23 moved from the main's slots");
}

/* ── Pattern clock ────────────────────────────────────────────────────── */

static void secondary_tick_fn(struct k_timer *t)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	ARG_UNUSED(t);
	if (light_clock_timer(&clk, now_us())) {
		radiant_light_master_tick(&lm);
	}
	k_spin_unlock(&lock, key);
}

/* ── Radio events (radiant's event thread) ────────────────────────────── */

static bool is_data(uint8_t id)
{
	return id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
	       id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	       id == RADIANT_WIRE_MESG_BURST_DATA_ID;
}

/* `lock` held: a transmission of the reference channel. */
static void clock_tx(void)
{
	light_event_ticks(&lm, &clk, now_us());
}

static void on_light_tx(void)
{
	uint8_t body[8];
	bool move = false;
	uint32_t now = now_us();
	k_spinlock_key_t key = k_spin_lock(&lock);

	/* The 0x23 channel is the reference while there is no shared master
	 * (a secondary has its timer). The tick first: light_glue.h. */
	if (open_kind == SH_NONE) {
		clock_tx();
	}
	radiant_light_master_next(&lm, body);
	bcn.light_us = now;
	take_action();
	/* A secondary: once a second, or less often while it has heard no shared
	 * frame, is its slot on one of its main's? */
	light_tx_at = now;
	if (open_kind == SH_SLAVE && atomic_get(&slot_moving) == 0 &&
	    (uint32_t)(now - slot_checked_at) >= light_slot_check_us(shared_rx_at)) {
		slot_checked_at = now;
		move = light_slot_must_move(now, light_tx_at, shared_rx_at);
	}
	k_spin_unlock(&lock, key);
	(void)radiant_ant_broadcast_message_tx(LIGHT_CH, 8u, body);
	kick();
	if (move) {
		(void)atomic_set(&slot_moving, 1);
		(void)k_work_reschedule(&slot_work, K_NO_WAIT);
	}
}

/* The marker's count is right in one slot only (light_glue.h). */
BUILD_ASSERT(IS_ENABLED(CONFIG_RADIANT_MASTER_LATE_WRITE),
	     "the light needs CONFIG_RADIANT_MASTER_LATE_WRITE");

static void on_shared_master_tx(void)
{
	bool acked = false;
	bool have;
	radiant_ant_err_t rc = RADIANT_WIRE_RESPONSE_NO_ERROR;
	k_spinlock_key_t key = k_spin_lock(&lock);

	if (open_kind != SH_MASTER) {
		k_spin_unlock(&lock, key);
		return;
	}
	bcn.shared_us = now_us();
	have = light_main_shared_tx(&lm, &clk, now_us(), shared_page, &acked) == 0;
	take_action();
	k_spin_unlock(&lock, key);
	if (have) {
		rc = acked ? radiant_ant_acknowledge_message_tx(SHARED_CH, 8u, shared_page) :
			     radiant_ant_broadcast_message_tx(SHARED_CH, 8u, shared_page);
	}
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_DBG("shared frame 0x%02x refused: %d", shared_page[1], (int)rc);
	}
	kick();
}

/* The shared slot did not run: its frame goes a period later. */
static void on_shared_skipped(void)
{
	bool mended;
	k_spinlock_key_t key = k_spin_lock(&lock);

	mended = open_kind == SH_MASTER && light_main_shared_skipped(shared_page);
	k_spin_unlock(&lock, key);
	if (mended) {
		(void)radiant_ant_broadcast_message_tx(SHARED_CH, 8u, shared_page);
	}
}

static void on_shared_rx(const uint8_t *frame)
{
	uint8_t reply[8];
	bool acked;
	bool have_reply = false;
	k_spinlock_key_t key = k_spin_lock(&lock);

	if (open_kind == SH_NONE) {
		k_spin_unlock(&lock, key);
		return;
	}
	if (open_kind == SH_SLAVE) {
		shared_rx_at = now_us();
		bcn.shared_us = shared_rx_at;
		/* Its message counted, then the frame (light_glue.h). */
		(void)light_secondary_rx(&lm, &clk, now_us(), frame);
	} else {
		(void)radiant_light_master_rx_shared(&lm, frame);
	}
	take_action();
	if (open_kind == SH_SLAVE) {
		have_reply = radiant_light_master_next_shared(&lm, reply, &acked) == 0;
		take_action();
		/* Re-lock the timer to this frame (one addressed to this
		 * light or to every light; the others never reach us): the
		 * next message is a period on, heard or not. Under the lock,
		 * so a close cannot stop it in between. */
		k_timer_start(&secondary_timer, PERIOD_TIMEOUT, PERIOD_TIMEOUT);
	}
	k_spin_unlock(&lock, key);
	if (have_reply) {
		(void)radiant_ant_broadcast_message_tx(SHARED_CH, 8u, reply);
	}
	kick();
}

/* ── Group sync: the beacon and the scan ──────────────────────────────── */

/* Opens the beacon channel for the next beacon, and closes it after one, or
 * when the light has nothing to share. After light_group_step(). */
static void beacon_step(void)
{
	uint8_t page[8];
	uint32_t slot;
	bool ready = false;
	enum light_beacon_act act;
	k_spinlock_key_t key = k_spin_lock(&lock);

	act = light_beacon_step(&bcn, &lm, now_us());
	bcn.open = bcn.open && act != LIGHT_BEACON_CLOSE;
	if (act == LIGHT_BEACON_OPEN) {
		light_beacon_plan(&bcn, now_us());
		ready = light_beacon_body(&bcn, &lm, &clk, now_us(), page);
	}
	slot = bcn.slot_us;
	k_spin_unlock(&lock, key);
	if (act == LIGHT_BEACON_CLOSE) {
		(void)radiant_ant_channel_close(BEACON_CH);
	} else if (ready && light_beacon_send(BEACON_CH, slot, page)) {
		key = k_spin_lock(&lock);
		bcn.open = true;
		k_spin_unlock(&lock, key);
	}
}

static atomic_t scan_closed;
static bool scan_is_open; /* the work item's */

/* A frame the scan heard, with its RX timestamp (light_beacon_channels()). */
static void on_scan_rx(const uint8_t *d, uint8_t len)
{
	uint16_t rx_ticks;
	radiant_time_t t;
	k_spinlock_key_t key;

	if (!light_beacon_rx_ticks(d, len, &rx_ticks)) {
		return;
	}
	t = radiant_radio_now();
	key = k_spin_lock(&lock);
	light_group_rx(&lm, &gsync, &clk, (uint32_t)t, radiant_event_rx_ticks(t), &d[1],
		       rx_ticks);
	k_spin_unlock(&lock, key);
}

static void group_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(group_work, group_work_fn);

/* Sync's schedule, its corrections, and the scan window. The scan is the
 * lowest-priority thing on the radio (a background scan at low search
 * priority), so it never costs the light a 0x23 or 0x24 message (a bench
 * gate checks this). */
static void group_work_fn(struct k_work *w)
{
	bool want;
	k_spinlock_key_t key = k_spin_lock(&lock);

	ARG_UNUSED(w);
	want = light_group_step(&lm, &gsync, k_uptime_get_32());
	k_spin_unlock(&lock, key);
	if (want && !scan_is_open && atomic_get(&scan_closed) != 0) {
		if (radiant_ant_channel_open(SCAN_CH) == RADIANT_WIRE_RESPONSE_NO_ERROR) {
			(void)atomic_set(&scan_closed, 0);
			scan_is_open = true;
		}
	} else if (!want && scan_is_open) {
		/* Opened again once its EVENT_CHANNEL_CLOSED came. */
		(void)radiant_ant_channel_close(SCAN_CH);
		scan_is_open = false;
	}
	beacon_step();
	(void)k_work_reschedule(&group_work, K_MSEC(GROUP_STEP_MS));
}

static int group_setup(void)
{
	if (!light_beacon_channels(BEACON_CH, SCAN_CH, ANT_NETWORK,
				   CONFIG_BIKE_LIGHT_TX_POWER_LEVEL)) {
		LOG_ERR("group sync channel set-up refused: group sync off");
		return -EIO;
	}
	(void)atomic_set(&scan_closed, 1);
	return 0;
}

/* `light counts`: what went on air, for the bench gate that the scan costs
 * no messages (0x23 and 0x24 TX events, 0x24 messages received). */
static atomic_t n_light_tx;
static atomic_t n_shared_tx;
static atomic_t n_shared_fail;
static atomic_t n_shared_rx;

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg == NULL || msg->data == NULL || msg->len < 1u) {
		return;
	}
	app_restart_radio_seen();
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE &&
	    msg->data[1] == RADIANT_WIRE_MESG_EVENT_ID) {
		uint8_t ch = msg->data[0];
		uint8_t code = msg->data[2];

		if (ch == LIGHT_CH && code == RADIANT_WIRE_EVENT_TX) {
			atomic_inc(&n_light_tx);
			on_light_tx();
		} else if (ch == SHARED_CH &&
			   (code == RADIANT_WIRE_EVENT_TX ||
			    code == RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED ||
			    code == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED)) {
			/* An acknowledged message ends in a transfer event
			 * instead of EVENT_TX (and none comes while it is in
			 * flight: clock_tx counts the periods). */
			atomic_inc(code == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED ? &n_shared_fail
										   : &n_shared_tx);
			on_shared_master_tx();
		} else if (ch == SHARED_CH && code == RADIANT_WIRE_EVENT_CHANNEL_COLLISION) {
			on_shared_skipped();
		} else if (ch == SCAN_CH && code == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			(void)atomic_set(&scan_closed, 1);
		} else if (ch == LIGHT_CH && code == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			(void)atomic_set(&light_closed, 1);
			if (atomic_get(&slot_moving) != 0) {
				(void)k_work_reschedule(&slot_work, K_NO_WAIT);
			}
		} else if (ch == SHARED_CH && code == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			k_spinlock_key_t key = k_spin_lock(&lock);

			if (open_kind == SH_SLAVE) {
				/* Not closed by us (that clears open_kind
				 * first): its search timed out, the main light
				 * is gone (5.2.5). */
				LOG_INF("shared slave lost the main light");
				set_open_kind(SH_NONE);
				shared_rx_at = 0u;
				k_timer_stop(&secondary_timer);
				radiant_light_master_shared_lost(&lm);
				take_action();
			}
			k_spin_unlock(&lock, key);
			(void)atomic_set(&closed_seen, 1);
			kick();
		}
		return;
	}
	if (is_data(msg->id) && msg->len >= 9u) {
		if (msg->data[0] == LIGHT_CH && atomic_get(&going_off) == 0) {
			k_spinlock_key_t key = k_spin_lock(&lock);
			int rc = radiant_light_master_rx(&lm, &msg->data[1]);

			take_action();
			k_spin_unlock(&lock, key);
			kick();
			LOG_DBG("controller page 0x%02x: %d", msg->data[1], rc);
		} else if (msg->data[0] == SHARED_CH) {
			atomic_inc(&n_shared_rx);
			on_shared_rx(&msg->data[1]);
		} else if (msg->data[0] == SCAN_CH) {
			on_scan_rx(msg->data, msg->len);
		}
	}
}

/* ── LEDs ─────────────────────────────────────────────────────────────── */

/* The LED thread's sign of life, for the house thread. */
static atomic_t led_looks;
#if defined(CONFIG_APP_RESTART_TEST)
static atomic_t hang_led;
#endif

/* Once a look, first thing. */
static void led_alive(void)
{
	atomic_inc(&led_looks);
#if defined(CONFIG_APP_RESTART_TEST)
	if (atomic_get(&hang_led) != 0) {
		k_sleep(K_FOREVER);
	}
#endif
}

#if defined(CONFIG_BIKE_LIGHT_PWM)
#include <zephyr/drivers/pwm.h>

#include "light_duty.h"

static const struct pwm_dt_spec pwm_led = PWM_DT_SPEC_GET(DT_ALIAS(pwm_led0));
/* 1 kHz, not the boards' 20 ms: 50 Hz on a small LED flickers visibly at
 * low duty (apps/dongle/rgb_xiao_nrf54lm20a.overlay). Polarity is the
 * devicetree's. */
#define LED_PWM_PERIOD PWM_MSEC(1)

/* apply()'s intensity (% or a 0xFD-0xFF sentinel), under lock. */
static uint8_t shown_intensity;
/* The duty on the pin, 0-255: a bench reads it over SWD or in `light status`. */
static atomic_t led_duty;

/* Samples the light as the GPIO thread does and writes the duty only when
 * it changes. The PWM write never masks interrupts (light_duty.h); the
 * nrfx driver's one wait, for the peripheral to stop at 0 or 100 %, is at
 * most one period. */
static void led_thread_fn(void *a, void *b, void *c)
{
	bool ready = pwm_is_ready_dt(&pwm_led);
	int last = -1;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	if (!ready) {
		LOG_ERR("pwm-led0 (%s) not ready: the light stays dark", pwm_led.dev->name);
	}
	for (;;) {
		k_spinlock_key_t key = k_spin_lock(&lock);
		uint8_t level = radiant_light_master_output(&lm, light_clock_since(&clk, now_us()));
		uint8_t duty = light_duty(lm.mode, level, shown_intensity,
					  radiant_light_master_overrides(&lm));

		k_spin_unlock(&lock, key);
		led_alive();
		if (atomic_get(&going_off) != 0) {
			duty = 0u;
		}
		if (ready && (int)duty != last) {
			uint32_t pulse = (uint32_t)(((uint64_t)LED_PWM_PERIOD * duty) /
						    LIGHT_DUTY_MAX);

			if (pwm_set_dt(&pwm_led, LED_PWM_PERIOD, pulse) == 0) {
				last = duty;
				(void)atomic_set(&led_duty, duty);
			}
		}
		k_usleep(LED_POLL_US);
	}
}
#else
#if DT_NODE_HAS_STATUS(DT_ALIAS(led0), okay)
static const struct gpio_dt_spec led_on = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#define HAVE_LED_ON 1
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(led1), okay)
static const struct gpio_dt_spec led_high = GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios);
#define HAVE_LED_HIGH 1
#endif

static void led_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
#if defined(HAVE_LED_ON)
	(void)gpio_pin_configure_dt(&led_on, GPIO_OUTPUT_INACTIVE);
#endif
#if defined(HAVE_LED_HIGH)
	(void)gpio_pin_configure_dt(&led_high, GPIO_OUTPUT_INACTIVE);
#endif
	for (;;) {
		k_spinlock_key_t key = k_spin_lock(&lock);
		/* The pattern, with any override (a brake) drawn over it. */
		uint8_t level = radiant_light_master_output(&lm, light_clock_since(&clk, now_us()));

		k_spin_unlock(&lock, key);
		led_alive();
		if (atomic_get(&going_off) != 0) {
			level = RADIANT_PROFILE_LIGHT_LEVEL_OFF;
		}
#if defined(HAVE_LED_ON)
		(void)gpio_pin_set_dt(&led_on, level != RADIANT_PROFILE_LIGHT_LEVEL_OFF);
#endif
#if defined(HAVE_LED_HIGH)
		(void)gpio_pin_set_dt(&led_high, level == RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
#endif
		ARG_UNUSED(level);
		k_usleep(LED_POLL_US);
	}
}
#endif /* CONFIG_BIKE_LIGHT_PWM */

/* Started by main() once the master is made: it would otherwise sample a
 * half-made one. */
K_THREAD_DEFINE(led_thread, 1024, led_thread_fn, NULL, NULL, NULL, K_PRIO_COOP(2), 0,
		SYS_FOREVER_MS);

/* ── The house thread: button, wake-up mode, battery, watchdog ────────── */

#if defined(CONFIG_BIKE_LIGHT_HOUSE)
#define HOUSE_LOOK_MS 10
/* The most the light waits, already dark, for its network and its channels
 * to close. */
#define OFF_CLOSE_MS  3000

#if defined(CONFIG_BIKE_LIGHT_LAST_MODE)
#include <zephyr/settings/settings.h>

#include "light_last.h"

#define LAST_KEY "light/last"

static struct light_last last;
static int store_rc;

static int last_load_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
			void *param)
{
	uint8_t v;

	ARG_UNUSED(key);
	if (len == sizeof(v) && read_cb(cb_arg, &v, sizeof(v)) == (ssize_t)sizeof(v)) {
		*(uint8_t *)param = v;
	}
	return 0;
}

static void last_load(void)
{
	uint8_t stored = 0u;

	store_rc = settings_subsys_init();
	if (store_rc == 0) {
		store_rc = settings_load_subtree_direct(LAST_KEY, last_load_cb, &stored);
	}
	light_last_init(&last, stored);
}

/* A flash erase may stop the CPU, and with it the radio, for about 85 ms on
 * the nRF52. Rare: a sector is erased once in some hundred writes. */
static void last_save(uint32_t now)
{
	uint8_t mode = last.mode;

	store_rc = settings_save_one(LAST_KEY, &mode, sizeof(mode));
	if (store_rc == 0) {
		light_last_written(&last, mode);
	} else {
		light_last_retry(&last, now);
		LOG_ERR("mode %u not stored: %d", mode, store_rc);
	}
}
#endif /* CONFIG_BIKE_LIGHT_LAST_MODE */

#if defined(CONFIG_BIKE_LIGHT_BATTERY)
#include <zephyr/drivers/adc.h>

#include "light_batt.h"

#define VBATT      DT_PATH(vbatt)
#define BATT_MS    60000u

static const struct adc_dt_spec batt_adc = ADC_DT_SPEC_GET(VBATT);
static int32_t batt_mv = -1;
static uint8_t batt_level;
static bool batt_ready;

static void batt_begin(void)
{
	batt_ready = adc_is_ready_dt(&batt_adc) && adc_channel_setup_dt(&batt_adc) == 0;
	if (!batt_ready) {
		LOG_ERR("battery ADC not ready: the level stays unknown");
	}
}

static void batt_look(void)
{
	int16_t raw = 0;
	struct adc_sequence seq = {.buffer = &raw, .buffer_size = sizeof(raw)};
	int32_t mv;
	k_spinlock_key_t key;

	if (!batt_ready || adc_sequence_init_dt(&batt_adc, &seq) != 0 ||
	    adc_read_dt(&batt_adc, &seq) != 0) {
		return;
	}
	mv = raw;
	if (adc_raw_to_millivolts_dt(&batt_adc, &mv) != 0) {
		return;
	}
	batt_mv = (int32_t)(((int64_t)mv * DT_PROP(VBATT, full_ohms)) /
			    DT_PROP(VBATT, output_ohms));
	batt_level = light_batt_level(batt_mv, batt_level);
	key = k_spin_lock(&lock);
	radiant_light_master_set_battery(&lm, batt_level);
	k_spin_unlock(&lock, key);
}
#endif /* CONFIG_BIKE_LIGHT_BATTERY */

/* The watchdog is fed while this thread, the LED thread and (`has_radio`)
 * the radio run. */
static void house_alive(bool has_radio)
{
	static atomic_val_t seen;
	atomic_val_t looks = atomic_get(&led_looks);

	if (looks != seen) {
		seen = looks;
		app_restart_alive(k_uptime_get(), has_radio);
	}
}

#if defined(CONFIG_BIKE_LIGHT_BUTTON)
#include <zephyr/sys/poweroff.h>
#include <zephyr/sys/reboot.h>
#include <helpers/nrfx_reset_reason.h>
#if defined(CONFIG_SOC_SERIES_NRF52) && defined(CONFIG_BUILD_OUTPUT_UF2)
#include <hal/nrf_power.h>
#endif

#include "light_button.h"
#include "light_wake.h"

/* BIKE_LIGHT_BUTTON_MODES: CONFIG_BIKE_LIGHT_BUTTON_MODES as numbers
 * (CMakeLists.txt). */
static const uint8_t button_modes[] = {BIKE_LIGHT_BUTTON_MODES};
#define BUTTON_MODE_OK(m)                                                                      \
	BUILD_ASSERT((m) != 0 && BIKE_LIGHT_MODE_ADVERTISED(m),                                \
		     "CONFIG_BIKE_LIGHT_BUTTON_MODES: a mode the light does not advertise, or 0")
FOR_EACH(BUTTON_MODE_OK, (;), BIKE_LIGHT_BUTTON_MODES);

static const struct gpio_dt_spec button_pin = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);
static struct light_button button;
#if defined(CONFIG_SHELL)
static atomic_t press_ms; /* `light press`: still down for so long */
#endif

static bool button_down(void)
{
#if defined(CONFIG_SHELL)
	atomic_val_t left = atomic_get(&press_ms);

	if (left > 0) {
		(void)atomic_set(&press_ms, MAX(left - HOUSE_LOOK_MS, 0));
		return true;
	}
#endif
	return gpio_pin_get_dt(&button_pin) > 0;
}

static void button_press(void)
{
	uint8_t back = 0u;
	uint8_t mode;
	k_spinlock_key_t key;

#if defined(CONFIG_BIKE_LIGHT_LAST_MODE)
	back = last.mode;
#endif
	key = k_spin_lock(&lock);
	mode = light_button_next(button_modes, ARRAY_SIZE(button_modes), lm.mode, back);
	(void)radiant_light_master_set_local_mode(&lm, mode);
	take_action();
	k_spin_unlock(&lock, key);
	kick();
	LOG_INF("button: mode %u", mode);
}

/* Nothing on the shared channel, nothing to come, no 0x23 move under way. */
static bool network_closed(void)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	bool closed = want_kind == SH_NONE && cur_kind == SH_NONE && !kick_wanted &&
		      lm.role == RADIANT_LIGHT_UNCONNECTED && atomic_get(&slot_moving) == 0;

	k_spin_unlock(&lock, key);
	return closed;
}

/* The next start runs the application, not the Adafruit bootloader. The press
 * that starts the light is still down then, and on the Feather that pin asks
 * the bootloader to stay (BUTTON_DFU). DFU_MAGIC_SKIP in GPREGRET, which a
 * software reset and System OFF keep, comes before that (its src/main.c,
 * check_dfu_mode(), 0.11.0). It also uses up one reset: from off, three taps
 * on RESET reach the bootloader, not two. */
static void skip_bootloader(void)
{
#if defined(CONFIG_SOC_SERIES_NRF52) && defined(CONFIG_BUILD_OUTPUT_UF2)
	NRF_POWER->GPREGRET = 0x6Du;
#endif
}

/* System OFF, the button armed as the wake. The reset causes are cleared, so
 * the next start sees its own only. */
static void power_off(void)
{
	skip_bootloader();
	nrfx_reset_reason_clear(UINT32_MAX);
	(void)gpio_pin_interrupt_configure_dt(&button_pin, GPIO_INT_LEVEL_ACTIVE);
	sys_poweroff();
}

/* First in main(): a light that was off and started only because a USB cable
 * was plugged in goes off again, before the LED or the radio starts. The
 * charger does not need the chip. hwinfo cannot tell this start from a
 * power-on (RESET_POR for both), and app_restart_begin() clears the register. */
static void check_wake(void)
{
#if NRFX_RESET_REASON_HAS_VBUS
	uint32_t causes = nrfx_reset_reason_get();

	if (!light_wake_stay_off(causes, NRFX_RESET_REASON_VBUS_MASK, false) ||
	    gpio_pin_configure_dt(&button_pin, GPIO_INPUT) != 0) {
		return;
	}
	k_msleep(1); /* the pull-up */
	if (light_wake_stay_off(causes, NRFX_RESET_REASON_VBUS_MASK, button_down())) {
		power_off();
	}
#endif
}

/* One look at the button while the light goes off. A press after the hold is
 * the rider wanting it on again. */
static bool off_wake;

static void off_look(bool has_radio)
{
	enum light_button_event e;

	house_alive(has_radio);
	e = light_button_look(&button, k_uptime_get_32(), button_down());
	if (!off_wake && light_wake_pressed(&button, e)) {
		off_wake = true;
		LOG_INF("button: on again");
	}
	k_msleep(HOUSE_LOOK_MS);
}

/* Dark at once, the secondaries told, the radio closed, the mode stored,
 * then System OFF once the button is up, or a restart if it was pressed
 * again. Does not return. */
static void light_off(void)
{
	static struct k_work_sync sync;
	k_spinlock_key_t key;
	int64_t end;

	LOG_INF("button: off");
	(void)atomic_set(&going_off, 1);
	key = k_spin_lock(&lock);
	radiant_light_master_leave(&lm);
	take_action();
	k_spin_unlock(&lock, key);
	kick();
	/* The beacon and the scan end now: a light that leaves has no part in
	 * the group. */
	if (IS_ENABLED(CONFIG_RADIANT_LIGHT_GROUP_SYNC) && lm.cfg.group_sync) {
		(void)k_work_reschedule(&group_work, K_NO_WAIT);
	}
	end = k_uptime_get() + OFF_CLOSE_MS;
	while (!network_closed() && k_uptime_get() < end) {
		off_look(true);
	}
	(void)k_work_cancel_delayable_sync(&shared_work, &sync);
	(void)k_work_cancel_delayable_sync(&slot_work, &sync);
	if (IS_ENABLED(CONFIG_RADIANT_LIGHT_GROUP_SYNC)) {
		(void)k_work_cancel_delayable_sync(&group_work, &sync);
		if (scan_is_open) {
			(void)radiant_ant_channel_close(SCAN_CH);
		}
		(void)radiant_ant_channel_close(BEACON_CH);
	}
	(void)radiant_ant_channel_close(SHARED_CH); /* only if the wait ran out */
	(void)atomic_set(&light_closed, 0);
	(void)radiant_ant_channel_close(LIGHT_CH);
	end = k_uptime_get() + OFF_CLOSE_MS;
	while (atomic_get(&light_closed) == 0 && k_uptime_get() < end) {
		off_look(false);
	}
#if defined(CONFIG_BIKE_LIGHT_LAST_MODE)
	if (light_last_changed(&last)) {
		last_save(k_uptime_get_32());
	}
#endif
	/* Armed while it is down, the wake would come at once. */
	while (!off_wake && !light_button_is_up(&button)) {
		off_look(false);
	}
	LOG_INF("off");
	end = k_uptime_get() + 100; /* the log goes out */
	while (k_uptime_get() < end) {
		off_look(false);
	}
	if (off_wake || button_down()) {
		skip_bootloader();
		sys_reboot(SYS_REBOOT_COLD);
	}
	/* A press from here on wakes it: the pin's level is armed. */
	power_off();
}
#endif /* CONFIG_BIKE_LIGHT_BUTTON */

static void house_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
#if defined(CONFIG_BIKE_LIGHT_BATTERY)
	uint32_t batt_at = k_uptime_get_32();

	batt_begin();
	batt_look();
#endif
#if defined(CONFIG_BIKE_LIGHT_BUTTON)
	(void)gpio_pin_configure_dt(&button_pin, GPIO_INPUT);
	light_button_init(&button, k_uptime_get_32());
#endif
	for (;;) {
		uint32_t now = k_uptime_get_32();

		ARG_UNUSED(now);
		house_alive(true);
#if defined(CONFIG_BIKE_LIGHT_BUTTON)
		switch (light_button_look(&button, now, button_down())) {
		case LIGHT_BUTTON_PRESS:
			button_press();
			break;
		case LIGHT_BUTTON_HOLD:
			light_off();
			break;
		default:
			break;
		}
#endif
#if defined(CONFIG_BIKE_LIGHT_LAST_MODE)
		light_last_note(&last, lm.mode, now); /* one byte: no lock */
		if (light_last_due(&last, now)) {
			last_save(now);
		}
#endif
#if defined(CONFIG_BIKE_LIGHT_BATTERY)
		if ((uint32_t)(now - batt_at) >= BATT_MS) {
			batt_at = now;
			batt_look();
		}
#endif
		k_msleep(HOUSE_LOOK_MS);
	}
}

/* Started by main() once the light is on the air. */
K_THREAD_DEFINE(house_thread, 2048, house_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(8), 0,
		SYS_FOREVER_MS);
#endif /* CONFIG_BIKE_LIGHT_HOUSE */

/* ── Shell ────────────────────────────────────────────────────────────── */

#if defined(CONFIG_SHELL)

static const char *role_name(enum radiant_light_role r)
{
	switch (r) {
	case RADIANT_LIGHT_MAIN:      return "main";
	case RADIANT_LIGHT_SECONDARY: return "secondary";
	default:                      return "unconnected";
	}
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	enum radiant_light_role role = lm.role;
	uint8_t index = lm.index;
	uint8_t mode = lm.mode;
	uint8_t n_sec = lm.n_secondaries;
	uint32_t tick = lm.tick;
	uint32_t origin = lm.phase_origin;

	k_spin_unlock(&lock, key);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!app_restart_shell_status(sh)) {
		return 0;
	}
	shell_print(sh, "#%u tt 0x%02x: %s, index %u, mode %u, %u secondaries, "
		    "network count %u, shared %s", device_number,
		    CONFIG_BIKE_LIGHT_TRANS_TYPE, role_name(role), index, mode, n_sec,
		    (unsigned int)(uint16_t)(tick - origin),
		    open_kind == SH_MASTER ? "master" : open_kind == SH_SLAVE ? "slave" : "none");
#if defined(CONFIG_BIKE_LIGHT_PWM)
	shell_print(sh, "duty %ld/255", atomic_get(&led_duty));
#endif
#if defined(CONFIG_BIKE_LIGHT_LAST_MODE)
	shell_print(sh, "wakes up in mode %u (stored %u, rc %d)", last.mode, last.stored,
		    store_rc);
#endif
#if defined(CONFIG_BIKE_LIGHT_BATTERY)
	shell_print(sh, "battery %d mV, level %u", (int)batt_mv, batt_level);
#endif
	return 0;
}

static atomic_t counts_since;

static int cmd_counts(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t ms = k_uptime_get_32() - (uint32_t)atomic_get(&counts_since);

	shell_print(sh, "%u ms: 0x23 tx %ld moved %ld, 0x24 tx %ld failed %ld, 0x24 rx %ld", ms,
		    atomic_get(&n_light_tx), atomic_get(&n_slot_moves), atomic_get(&n_shared_tx),
		    atomic_get(&n_shared_fail), atomic_get(&n_shared_rx));
	if (argc > 1 && strcmp(argv[1], "reset") == 0) {
		atomic_set(&n_light_tx, 0);
		atomic_set(&n_shared_tx, 0);
		atomic_set(&n_shared_fail, 0);
		atomic_set(&n_shared_rx, 0);
		atomic_set(&counts_since, (atomic_val_t)k_uptime_get_32());
	}
	return 0;
}

/* `light mode <n>`: as a Light Settings for every light from a controller
 * would, so the LED can be checked without one (it counts as a controller
 * message, 5.2.5). */
static int cmd_mode(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_profile_light_settings s;
	uint8_t body[8];
	unsigned long v;
	char *end;
	int rc;
	k_spinlock_key_t key;

	v = strtoul(argv[1], &end, 10);
	if (argc != 2 || *end != '\0' || v > 63u) {
		shell_error(sh, "mode 0-63 (0: beam off)");
		return -EINVAL;
	}
	memset(&s, 0, sizeof(s));
	s.light_index = 0u;
	s.controller_id = 0xFEu;
	s.light_type = RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY;
	s.adjustment = 0xFFu;
	s.beam = v == 0u ? RADIANT_PROFILE_LIGHT_BEAM_OFF : RADIANT_PROFILE_LIGHT_BEAM_LOW;
	s.mode = (uint8_t)v;
	key = k_spin_lock(&lock);
	s.seq = (uint8_t)((lm.seq + 1u) % RADIANT_PROFILE_LIGHT_SEQ_UNINIT);
	rc = radiant_profile_light_encode_settings(&s, body);
	if (rc == 0) {
		rc = radiant_light_master_rx(&lm, body);
		take_action();
	}
	k_spin_unlock(&lock, key);
	kick();
	/* A main light accepts, and passes on, a mode it lacks itself. */
	if (rc == 0 && !BIKE_LIGHT_MODE_ADVERTISED(v)) {
		rc = -ENOTSUP;
	}
	if (rc != 0) {
		shell_error(sh, "refused: %d", rc);
	}
	return rc;
}

/* `light brake [on|off]`: the light's own brake source, as an IMU would
 * drive it (on: until off, or the brake timeout). No argument: what shows. */
static int cmd_brake(const struct shell *sh, size_t argc, char **argv)
{
	k_spinlock_key_t key;
	uint8_t mask;
	int rc = 0;

	key = k_spin_lock(&lock);
	if (argc > 1 && strcmp(argv[1], "on") == 0) {
		rc = radiant_light_master_override(&lm, RADIANT_LIGHT_OVR_BRAKE_LOCAL,
						   RADIANT_PROFILE_LIGHT_LEVEL_HIGH,
						   CONFIG_BIKE_LIGHT_BRAKE_TIMEOUT_MS);
	} else if (argc > 1 && strcmp(argv[1], "off") == 0) {
		rc = radiant_light_master_override(&lm, RADIANT_LIGHT_OVR_BRAKE_LOCAL,
						   RADIANT_PROFILE_LIGHT_LEVEL_OFF, 0u);
	} else if (argc > 1) {
		rc = -EINVAL;
	}
	mask = radiant_light_master_overrides(&lm);
	k_spin_unlock(&lock, key);
	if (rc != 0) {
		shell_error(sh, "brake [on|off]");
		return rc;
	}
	shell_print(sh, "brake: page 34 %s, local %s (overrides 0x%02x)",
		    (mask & BIT(RADIANT_LIGHT_OVR_BRAKE)) != 0u ? "on" : "off",
		    (mask & BIT(RADIANT_LIGHT_OVR_BRAKE_LOCAL)) != 0u ? "on" : "off", mask);
	return 0;
}

static const char *sync_role_name(enum radiant_light_sync_role r)
{
	switch (r) {
	case RADIANT_LIGHT_SYNC_LEAD:   return "lead";
	case RADIANT_LIGHT_SYNC_FOLLOW: return "follow";
	default:                        return "off";
	}
}

/* `light sync`: the group's state; `light sync on|off`: as a controller's
 * 0xFA to this light would (a controller message, 5.2.5). */
static int cmd_sync(const struct shell *sh, size_t argc, char **argv)
{
	static struct radiant_light_sync s;
	enum radiant_light_sync_role role;
	uint32_t hold_left;
	uint32_t held_max;
	bool rider_off;
	bool beacon;
	uint16_t pos;
	k_spinlock_key_t key;

	if (argc == 2) {
		struct radiant_light_group_cmd c = {.index = 0u};
		uint8_t body[8];
		int rc;

		if (strcmp(argv[1], "on") != 0 && strcmp(argv[1], "off") != 0) {
			shell_error(sh, "sync [on|off]");
			return -EINVAL;
		}
		c.on = strcmp(argv[1], "on") == 0;
		key = k_spin_lock(&lock);
		c.seq = (uint8_t)((lm.seq + 1u) % RADIANT_PROFILE_LIGHT_SEQ_UNINIT);
		(void)radiant_light_group_cmd_encode(&c, body);
		rc = radiant_light_master_rx(&lm, body);
		take_action();
		k_spin_unlock(&lock, key);
		kick();
		if (rc != 0) {
			shell_error(sh, "refused: %d", rc);
		}
		return rc;
	}
	key = k_spin_lock(&lock);
	s = gsync;
	role = radiant_light_master_group_role(&lm);
	hold_left = lm.hold_left;
	held_max = lm.held_max;
	rider_off = lm.rider_sync_off;
	pos = radiant_light_master_cycle_pos(&lm, light_clock_since(&clk, now_us()));
	beacon = bcn.open;
	k_spin_unlock(&lock, key);
	shell_print(sh, "role %s%s%s, domain %u age %u, cycle pos %u, scan %s, beacon %s",
		    sync_role_name(role), s.tripped ? " (breaker tripped)" : "",
		    rider_off ? " (rider off)" : "", s.domain,
		    radiant_light_sync_age_code(s.now_ms - s.born_ms), pos,
		    scan_is_open ? "open" : "closed", beacon ? "open" : "closed");
	shell_print(sh, "last window: %u heard, %u members, median %d counts; pending %d; "
		    "hold left %u, longest hold %u counts; rate %d counts/1000 s",
		    s.n_heard, s.stats.last_members, s.stats.last_median,
		    s.pending_set ? (int)s.pending : 0, (unsigned int)hold_left,
		    (unsigned int)held_max, (int)s.rate);
	shell_print(sh, "windows %u heard %u corrections %u large %u switches %u "
		    "flip-backs %u trips %u", s.stats.windows, s.stats.heard,
		    s.stats.corrections, s.stats.large, s.stats.switches, s.stats.flip_backs,
		    s.stats.trips);
	return 0;
}

#if defined(CONFIG_BIKE_LIGHT_BUTTON)
/* `light press [ms]`: the button down for so long (default 200), through the
 * same debounce. 2100 or more switches the light off. */
static int cmd_press(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long ms = argc > 1 ? strtoul(argv[1], NULL, 10) : 200u;

	if (ms == 0u || ms > 60000u) {
		shell_error(sh, "press [1-60000 ms]");
		return -EINVAL;
	}
	(void)atomic_set(&press_ms, (atomic_val_t)ms);
	return 0;
}
#endif

#if defined(CONFIG_APP_RESTART_TEST)
/* BENCH ONLY. `led` hangs the LED thread, the rest is app_restart.c's. */
static int cmd_crash(const struct shell *sh, size_t argc, char **argv)
{
	if (strcmp(argv[1], "led") == 0) {
		shell_print(sh, "crash test: led");
		(void)atomic_set(&hang_led, 1);
		return 0;
	}
	return app_restart_shell_crash(sh, argc, argv);
}
#endif

#if defined(CONFIG_BIKE_LIGHT_UF2_REBOOT)
#include <zephyr/sys/reboot.h>
#include <hal/nrf_power.h>

/* DFU_MAGIC_UF2_RESET in the Adafruit nRF52 bootloader: it reads GPREGRET
 * at reset, stays in UF2 mode and clears it. Written directly, as in
 * apps/common/usb_ant_class.c. */
static void uf2_reboot_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	NRF_POWER->GPREGRET = 0x57u;
	sys_reboot(SYS_REBOOT_COLD);
}

static K_WORK_DELAYABLE_DEFINE(uf2_reboot_work, uf2_reboot_fn);

static int cmd_uf2(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "rebooting into the UF2 bootloader");
	/* Let the reply drain over CDC ACM first. */
	k_work_schedule(&uf2_reboot_work, K_MSEC(200));
	return 0;
}
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(light_cmds,
	SHELL_CMD_ARG(status, NULL, "role, index, mode, pattern clock", cmd_status, 1, 0),
	SHELL_CMD_ARG(sync, NULL, "[on|off]: group sync state, or set it as 0xFA would",
		      cmd_sync, 1, 1),
	SHELL_CMD_ARG(mode, NULL, "<0-63>: set the mode as a controller would", cmd_mode, 2, 0),
	SHELL_CMD_ARG(brake, NULL, "[on|off]: the light's own brake (as an IMU), or what shows",
		      cmd_brake, 1, 1),
	SHELL_CMD_ARG(counts, NULL, "[reset]: 0x23/0x24 events since the last reset", cmd_counts,
		      1, 1),
#if defined(CONFIG_BIKE_LIGHT_BUTTON)
	SHELL_CMD_ARG(press, NULL, "[ms]: the button, down for so long (200)", cmd_press, 1, 1),
#endif
#if defined(CONFIG_APP_RESTART_TEST)
	SHELL_CMD_ARG(crash, NULL, "led, or " APP_RESTART_CRASH_HELP, cmd_crash, 2, 1),
#endif
#if defined(CONFIG_BIKE_LIGHT_UF2_REBOOT)
	SHELL_CMD_ARG(uf2, NULL, "reboot into the UF2 bootloader", cmd_uf2, 1, 0),
#endif
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(light, &light_cmds, "bike light", NULL);
#endif /* CONFIG_SHELL */

/* ── Start ────────────────────────────────────────────────────────────── */

/* radiant_light_master_init() refuses a power-up mode the light does not
 * advertise, and the light would never reach the air. */
BUILD_ASSERT(BIKE_LIGHT_MODE_ADVERTISED(CONFIG_BIKE_LIGHT_INITIAL_MODE),
	     "CONFIG_BIKE_LIGHT_INITIAL_MODE must be a mode the light advertises: 0, 1, 6, 7, "
	     "62 or 63, 2-5 with CONFIG_BIKE_LIGHT_PWM, and 61 with "
	     "CONFIG_BIKE_LIGHT_BRAKE_ONLY_MODE; not 6, 7, 62 or 63 with "
	     "CONFIG_BIKE_LIGHT_STEADY_ONLY (light_glue.h)");

/* Called by the light with `lock` held (every caller of the master's entry
 * points holds it). */
static void apply(void *ctx, uint8_t mode, bool high_beam, uint8_t intensity)
{
	ARG_UNUSED(ctx);
#if defined(CONFIG_BIKE_LIGHT_PWM)
	shown_intensity = intensity;
#endif
	LOG_INF("mode %u%s, intensity %u", mode, high_beam ? ", high beam" : "", intensity);
}

/* The mode the light starts in. */
static uint8_t start_mode(void)
{
#if defined(CONFIG_BIKE_LIGHT_LAST_MODE)
	last_load();
	/* A stored mode this build no longer has is not kept. */
	if (light_mode_kept(last.mode)) {
		return last.mode;
	}
	light_last_init(&last, 0u);
#endif
	return CONFIG_BIKE_LIGHT_INITIAL_MODE;
}

int main(void)
{
	struct radiant_light_master_cfg cfg;
	uint8_t body[8];
	int err;

#if defined(CONFIG_BIKE_LIGHT_BUTTON)
	check_wake();
#endif
	(void)app_restart_begin();
	app_restart_wait();
	device_number = CONFIG_BIKE_LIGHT_DEVICE_NUMBER;
	if (device_number == 0u) {
		uint8_t id[8];
		int n = (int)hwinfo_get_device_id(id, sizeof(id));

		device_number = light_devnum(id, n);
	}
	memset(&cfg, 0, sizeof(cfg));
	cfg.light_type = CONFIG_BIKE_LIGHT_TYPE;
	cfg.std_modes = BIKE_LIGHT_STD_MODES;
	cfg.beacon_modes = BIKE_LIGHT_BEACON_MODES;
	cfg.brake_only_mode = BIKE_LIGHT_BRAKE_ONLY;
	cfg.battery_capacity = 0xFFu;
	/* Unknown until /vbatt is read, if there is one. */
	cfg.battery = RADIANT_PROFILE_LIGHT_BATTERY_INVALID;
	cfg.initial_mode = start_mode();
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = CONFIG_BIKE_LIGHT_MANUFACTURER_ID;
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 1u;
	cfg.id.sw_revision_supplemental = 0xFFu;
	cfg.id.serial_number = device_number;
	cfg.device_number = device_number;
	cfg.trans_type = CONFIG_BIKE_LIGHT_TRANS_TYPE;
	cfg.group_sync = IS_ENABLED(CONFIG_RADIANT_LIGHT_GROUP_SYNC);
	cfg.sync_brake = IS_ENABLED(CONFIG_BIKE_LIGHT_SYNC_BRAKE);
	cfg.auto_intensity = IS_ENABLED(CONFIG_BIKE_LIGHT_AUTO_INTENSITY);
	cfg.intensity_capable = IS_ENABLED(CONFIG_BIKE_LIGHT_PWM);
	cfg.brake_timeout_ms = CONFIG_BIKE_LIGHT_BRAKE_TIMEOUT_MS;
	cfg.apply = apply;
	(void)atomic_set(&closed_seen, 0);
	err = radiant_light_master_init(&lm, &cfg);
	if (err != 0) {
		LOG_ERR("radiant_light_master_init: %d", err);
		app_restart_idle();
		return 0;
	}
#if defined(CONFIG_BIKE_LIGHT_PWM)
	/* init() calls no apply(): the power-up mode's intensity. */
	shown_intensity = lm.intensity;
#endif
	k_thread_start(led_thread);
	LOG_INF("RadiANT bike light: ANT+ 0x23 #%u tt 0x%02x, manufacturer %u",
		device_number, CONFIG_BIKE_LIGHT_TRANS_TYPE,
		CONFIG_BIKE_LIGHT_MANUFACTURER_ID);

	if (radiant_ant_init() != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_network_address_set(ANT_NETWORK, ant_plus_key) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_assign(LIGHT_CH, RADIANT_WIRE_CHANNEL_TYPE_MASTER, ANT_NETWORK,
				       0u) != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_id_set(LIGHT_CH, device_number,
				       RADIANT_PROFILE_LIGHT_DEVICE_TYPE,
				       CONFIG_BIKE_LIGHT_TRANS_TYPE) != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_radio_tx_power_set(LIGHT_CH, CONFIG_BIKE_LIGHT_TX_POWER_LEVEL,
						   0u) != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_period_set(LIGHT_CH, RADIANT_PROFILE_LIGHT_PERIOD) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_radio_freq_set(LIGHT_CH, RADIANT_PROFILE_LIGHT_RF_FREQ) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("0x23 channel set-up refused");
		app_restart_idle();
		return 0;
	}
	if (radiant_ant_channel_open(LIGHT_CH) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("0x23 channel open refused");
		app_restart_idle();
		return 0;
	}
	/* The first page once it is open (a write before is refused). */
	{
		k_spinlock_key_t key = k_spin_lock(&lock);

		radiant_light_master_next(&lm, body);
		take_action();
		k_spin_unlock(&lock, key);
	}
	(void)radiant_ant_broadcast_message_tx(LIGHT_CH, 8u, body);
	kick();
	/* Group sync: a fresh start at every switch-on (nothing stored). */
	if (IS_ENABLED(CONFIG_RADIANT_LIGHT_GROUP_SYNC)) {
		bool ok = group_setup() == 0;
		k_spinlock_key_t key = k_spin_lock(&lock);

		if (ok) {
			radiant_light_sync_init(&gsync, device_number, k_uptime_get_32());
		} else {
			/* The light still keeps its network's phase. */
			lm.cfg.group_sync = false;
		}
		k_spin_unlock(&lock, key);
		if (ok) {
			(void)k_work_reschedule(&group_work, K_NO_WAIT);
		}
	}
#if defined(CONFIG_BIKE_LIGHT_HOUSE)
	k_thread_start(house_thread);
#endif
	return 0;
}
