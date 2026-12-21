/* SPDX-License-Identifier: Apache-2.0 */
/*
 * self_channels.c - the slave channels this dongle drives itself, and the
 * pairing window that decides what may bind.
 *
 * THE ZWIFT MODEL (docs/radiant-bridge.md section 10.1b). Discovery is a
 * bounded pairing state, and a sensor once paired owns a channel PINNED to its
 * device number for as long as it stays paired:
 *
 *   IDLE      assigned, closed     window closed, nothing bound
 *   DISCOVER  wildcard search,     window open, nothing bound; the search
 *             rotating profiles    profile rotates on every search timeout
 *   PINNED    the bound device's   from the moment it binds until it is
 *             number/type/trans,   evicted - never unbound by a dropout, a
 *             infinite search      search timeout or a stranger
 *
 * A pinned channel that loses its sensor just keeps searching for it, which is
 * what Zwift does: its pairing survives the rider getting off the bike, and so
 * does ours. radiant revisits a named device's set with backoff
 * (RADIANT_SEARCH_REVISIT_FIRST), so the sensor is back within a second or two
 * of transmitting again. The cost is real and is stated in section 10.1b: while
 * a pinned sensor is absent, radiant's shared sweep keeps running.
 *
 * Binding is explicit opt-in (section 10.1 rule 1, section 5): a channel may
 * bind only while a button-press window is open. Outside it, an unpaired
 * channel does not search at all - which is also the radio rule, since section
 * 7 shows continuous promiscuous ingest is the one mode that cannot coexist
 * with Thread. When the window opens and every channel is pinned, the pinned
 * sensor that has been absent longest is EVICTED to make room (once per window
 * opening; a sensor being tracked is never evicted).
 *
 * Two things keep the WRONG sensor from owning a channel. A discovering
 * channel searches with ANT proximity search (CONFIG_ANT_DONGLE_PAIRING_PROX_BIN),
 * so a neighbour's sensor across the room is not acquired at all; a pinned
 * one searches at any distance. And holding the button down for
 * CONFIG_ANT_DONGLE_PAIRING_LONG_PRESS_MS EVICTS the most recently bound
 * sensor even while it transmits, keeps it from binding again for the rest of
 * that window, and restarts the window; each further long press walks back
 * one bind. Held for CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS (20 s), it
 * wipes the settings partition and reboots (src/factory_reset.h).
 *
 * PAIRINGS SURVIVE A REBOOT (src/binding_store.h). A bind saves a record; at
 * boot the newest records are restored and their channels come up PINNED with
 * no button press. A user eviction (short or long press) deletes the record;
 * a host taking the channel only releases the binding and keeps the record,
 * so the next boot pins the sensor again. Pairing a channel ID that still has
 * a record reuses its uuid.
 *
 * Every decision is a pure function in radiant/src/bridge/radiant_self_policy.c
 * (tested in radiant/tests/src/test_self_policy.c); this file keeps the radiant_ant_*
 * calls.
 *
 * This starts on its own delayed thread rather than in
 * ant_dongle_post_radio_init(), because that weak hook already has one strong
 * override (src/main.c). The CONFIG_ANT_DONGLE_SELF_CHANNELS_DELAY_S delay is
 * a real precondition, not caution: radiant_ant.h forbids any radiant_ant_* call
 * before radiant_ant_init() returns, and the default of 5 s is comfortably past it.
 * It polls channel status (radiant_ant_channel_status_get()/radiant_ant_channel_id_get())
 * rather than watching the RX tap, because the tap runs on the backend's own
 * event thread and calling back into radiant_ant_* from there is the re-entrancy
 * radiant_ant.c's api_lock exists to prevent.
 *
 * An ANT slave's channel period must match its master's and its device type
 * must match or be wildcard 0, so a discovering channel cannot search two
 * profiles at once (8070 counts finds heart-rate straps and nothing else - a
 * power meter's slot is 8182 counts away). Hence a table of {device type,
 * period} rows. CONFIG_ANT_DONGLE_PROFILES_EXTRA decides how many rows there
 * are: off, one (heart rate, the only thing rx_tap.c then decodes); on, six.
 * There is one code path either way.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <radiant/radiant_ant.h>
#include "ant_serial_bridge.h"
#include <radiant/radiant_wire.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_self_policy.h>

#include "binding_store.h"
#include "bridge_app.h"
#ifdef CONFIG_ANT_DONGLE_RD_LINK
#include "rd_link.h"
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
#include "light_ctrl.h"
#endif
#endif
#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
#include "act_ctrl.h"
#endif

LOG_MODULE_REGISTER(self_channels, LOG_LEVEL_INF);

#define SELF_N CONFIG_ANT_DONGLE_SELF_CHANNELS

BUILD_ASSERT(SELF_N + ANT_BRIDGE_RD_LINK_CHANNELS <= ANT_BRIDGE_SELF_CHANNEL_TOP + 1,
	     "More self-driven channels were asked for than the ANT stack has "
	     "allocated.");

/*
 * The public ANT+ network key - the one every ANT+ device on the air uses, not
 * a stack licence key (an sdk-ant concept radiant does not have). The same
 * eight bytes apps/hrm_ble/src/main.c carries, and confusing the two produces
 * a receiver that runs and hears nothing.
 */
static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

#define SELF_NETWORK 0u
#define SELF_RF_FREQ 57u

/*
 * ANT's high-priority search timeout is expressed in 2.5 s ticks, and its
 * default is 10 ticks = 25 s (radiant/include/radiant/radiant_channel.h's
 * RADIANT_CHANNEL_SEARCH_TIMEOUT_DEFAULT, and the same figure radiant_ant.h
 * documents for the radiant_ant_* contract). 255 is ANT's own "never" on sdk-ant and
 * radiant alike (radiant_channel.c treats either byte at 255 as infinite),
 * and it is what Zwift sets on every paired channel.
 */
#define SELF_SEARCH_TICKS_25_S    10u
#define SELF_SEARCH_TICKS_45_S    18u
#define SELF_SEARCH_TICKS_FOREVER 255u

/*
 * One row per {device type, channel period} pair a DISCOVERING channel can
 * acquire. A pinned channel takes neither from here: it searches for exactly
 * the bound device, at the period read off the channel when it bound.
 *
 * A PERIOD IS NOT A CHOICE AND MUST NOT BE ROUNDED. It is the profile's own
 * number, in counts of 1/32768 s, and a slave told anything else does not
 * merely acquire more slowly - it never acquires at all. Each row's period is
 * transcribed from the named constant in the comment beside it, which is the
 * primary-source-derived definition in radiant/src/profiles/. Those headers
 * were not on its include path when the table was written (they are now, via
 * the module), so the numbers are written out, each naming the
 * constant it must agree with, and the agreement is a review obligation rather
 * than a compiler-enforced one.
 *
 * `name` exists so the search log line can be read by a human: "searching for
 * bicycle power" then "searching for fitness equipment" is the only thing that
 * separates "no sensors in range" from "searching for the wrong thing".
 */
struct self_profile {
	uint8_t     device_type;
	uint16_t    period_counts;
	uint8_t     search_ticks;
	const char *name;
};

static const struct self_profile self_profiles[] = {
	/* RADIANT_PROFILE_HR_PERIOD, radiant/include/radiant/radiant_profile_hr.h: 8070 counts is
	 * ~4.06 Hz, the ANT+ heart rate profile's standard rate. (The profile
	 * also defines 16140 and 32280 half/quarter rates; no strap on this
	 * bench transmits at either, and every extra row costs the whole table
	 * a search timeout per sweep, so they are deliberately absent.)
	 *
	 * With CONFIG_ANT_DONGLE_PROFILES_EXTRA off this is the ONLY row,
	 * because rx_tap.c then has only the heart-rate adapter: acquiring
	 * anything else would spend a channel and a binding on a device whose
	 * broadcasts are dropped. */
	{ 0x78u, 8070u, SELF_SEARCH_TICKS_25_S, "heart rate" },

#ifdef CONFIG_ANT_DONGLE_PROFILES_EXTRA
	/* RADIANT_PROFILE_POWER_PERIOD, radiant/include/radiant/radiant_profile_power.h: 8182
	 * counts, ~4.005 Hz. Note it is NOT 8192 - the Bicycle Power profile is
	 * one of the few that is not exactly 4 Hz, and a reader "tidying" this
	 * to match its neighbours would silently delete power-meter support. */
	{ 0x0Bu, 8182u, SELF_SEARCH_TICKS_25_S, "bicycle power" },

	/* RADIANT_PROFILE_FEC_PERIOD, radiant/include/radiant/radiant_profile_fec.h: 8192 counts,
	 * exactly 4 Hz, the one rate the Fitness Equipment profile defines.
	 * This is the indoor-trainer path - the device type Zwift's own trainer
	 * control speaks - and therefore the one that feeds "bike in use". */
	{ 0x11u, 8192u, SELF_SEARCH_TICKS_25_S, "fitness equipment" },

	/*
	 * Environment, device type 0x19. TWO ROWS, NOT ONE, AND THAT IS THE
	 * WHOLE POINT.
	 *
	 * RADIANT_PROFILE_ENV_PERIOD_4_HZ (8192) and RADIANT_PROFILE_ENV_PERIOD_0P5_HZ (65535),
	 * radiant/include/radiant/radiant_profile_env.h. The profile's section 5.1 permits
	 * BOTH, and page 0's transmission-info field is where a sensor declares
	 * which one it defaults to. The Garmin tempe - the ANT+ thermometer
	 * anyone actually owns - is the 0.5 Hz one.
	 *
	 * Reading page 0 to learn the rate and then retuning is the obvious
	 * design and it does not work: page 0 arrives on the channel, and there
	 * is no channel until the period already matches. A slave fixed at 8192
	 * never hears a tempe say it is a tempe. The only way to acquire an
	 * unknown-rate Environment sensor is to try both rates, which is
	 * exactly what a rotation over a table already does - so the 0.5 Hz
	 * variant is a row, and costs one more step of the sweep rather than
	 * any new mechanism.
	 *
	 * Both 0x19 rows get 45 s of search (RADIANT_PROFILE_ENV_SEARCH_TIMEOUT_S), not
	 * the ANT default 25 s; section 5.1 recommends that figure because at
	 * one transmission every two seconds a 25 s window is a thin sample of
	 * a slow master, and states it for the profile rather than one rate.
	 */
	{ 0x19u, 8192u,  SELF_SEARCH_TICKS_45_S, "environment (4 Hz)" },
	{ 0x19u, 65535u, SELF_SEARCH_TICKS_45_S, "environment (0.5 Hz)" },

	/* RADIANT_PROFILE_RD_PERIOD, radiant/include/radiant/radiant_profile_rd.h:
	 * 4096 counts, 8 Hz - a STANDALONE running dynamics pod (RF 57). An
	 * HR-RD strap's RD channel is not found here: it is at 8070 on one of
	 * four other frequencies, and src/rd_link.c follows it from the
	 * heart-rate binding. Receive only: the bridge never sends a pod page
	 * 0x20 (it is not a display that needs to lead). */
	{ 0x1Eu, 4096u, SELF_SEARCH_TICKS_25_S, "running dynamics" },
#endif
#ifdef CONFIG_ANT_DONGLE_RADAR
	/* RADIANT_PROFILE_RADAR_PERIOD: 4084 counts, ~8.02 Hz (measured 4084.0 on
	 * three Garmin units). A combined radar + tail light also opens 0x23
	 * on the same device number; only 0x28 is discovered here. */
	{ 0x28u, 4084u, SELF_SEARCH_TICKS_25_S, "bike radar" },
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHTS
	/* RADIANT_PROFILE_LIGHT_PERIOD: 4084 counts, the same as the radar's (a
	 * combined unit runs both on one device number and ttype 0x05; the two
	 * bind as separate sources - bindings key on the device type). */
	{ 0x23u, 4084u, SELF_SEARCH_TICKS_25_S, "bike light" },
#endif
#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
	/* RadiANT Equipment Components (docs/radiant-actuator.md 13.1, the
	 * observer periods; act_link_period_for()): the fan at 8192, brake,
	 * aero, tire and strength at 4096, the dropper, the suspension
	 * element and the gear changer on the standby grid, opened at 8190 (every 30th 273-count
	 * slot). RF 57 and the public network, as every row here. */
	{ 0x62u, 8192u, SELF_SEARCH_TICKS_25_S, "fan" },
	{ 0x63u, 4096u, SELF_SEARCH_TICKS_25_S, "brake" },
	{ 0x64u, 4096u, SELF_SEARCH_TICKS_25_S, "aero element" },
	{ 0x65u, 4096u, SELF_SEARCH_TICKS_25_S, "tire" },
	{ 0x66u, 4096u, SELF_SEARCH_TICKS_25_S, "strength" },
	{ 0x73u, 8190u, SELF_SEARCH_TICKS_25_S, "dropper" },
	{ 0x74u, 8190u, SELF_SEARCH_TICKS_25_S, "suspension" },
	{ 0x67u, 8190u, SELF_SEARCH_TICKS_25_S, "gear changer" },
#endif
};

#define SELF_PROFILE_N ARRAY_SIZE(self_profiles)

/*
 * Per-channel state. Written and read only by the polling thread below, so it
 * needs no synchronisation - and saying so here is cheaper than someone later
 * adding a mutex to be safe.
 */
struct self_chan {
	uint8_t  row;           /* discovery profile, an index into self_profiles */
	bool     owned;         /* we assigned it since the last host reset */
	uint32_t owned_gen;     /* the host reset generation `owned` was set in */
	bool     open_pinned;   /* the current open is configure_pinned_and_open()'s */
	bool     open_discover; /* the current open is a discovery search */
	uint32_t last_tracking_ms; /* the last poll that saw it TRACKING its bound sensor */
	/* Order of binding, from bind_counter: larger = bound later, 0 = no
	 * binding of ours. What the long press evicts by. */
	uint32_t bind_seq;
};

static uint32_t bind_counter;

static struct self_chan self[SELF_N];

/* A channel with no row yet (it has not searched since boot). */
#define SELF_ROW_NONE 0xFFu

/*
 * The row the next channel to search takes: ONE cursor for all the channels,
 * not a row each channel steps by one. Stepping by one kept N searching
 * channels on N adjacent rows, and each step moved that run of rows along by
 * one: after the first search timeout every channel searched the row its
 * neighbour had just searched, so the table advanced one row per timeout
 * whatever N was, and a 60 s window never reached the rows past the first
 * N + 2 (the Equipment Component rows at the end of the table, the bench's
 * fan). Taking rows in turn moves it N rows per timeout, every channel on a
 * row no other one searches (while the table has rows to spare), and the
 * next window carries on from where this one stopped.
 */
static uint8_t next_row;

static uint8_t take_row(void)
{
	uint8_t row = next_row;

	next_row = (uint8_t)((next_row + 1u) % SELF_PROFILE_N);
	return row;
}

/*
 * Channels are claimed from the TOP of the allocation downward, and this is
 * not cosmetic. Every ANT host library allocates from channel 0 upward, so a
 * PC attached to a dongle that is also running self channels collides last
 * this way rather than first. There is no arbitration between the two - the
 * host's MESG_ASSIGN_CHANNEL for a channel this file has assigned will simply
 * be refused CHANNEL_IN_WRONG_STATE - which is a large part of why
 * CONFIG_ANT_DONGLE_SELF_CHANNELS defaults to 0. The CAPABILITIES reply
 * (ant_serial_bridge.c) tells the host about the channels below these only,
 * so a host that believes it never reaches them.
 */
static uint8_t self_channel_index(uint8_t i)
{
	return (uint8_t)(ANT_BRIDGE_SELF_CHANNEL_TOP - i);
}

/*
 * Pairing window deadline, in k_uptime_get_32() ms; 0 means closed.
 *
 * 32 bits and an atomic_t, not the int64_t it used to be: it is written from
 * the button's GPIO ISR and read on the polling thread, and a 64-bit store is
 * two stores on a 32-bit core, so the thread could read half of an old deadline
 * and half of a new one. A 32-bit deadline wraps every ~49.7 days, which is why
 * every comparison is the signed difference window_open_at() takes, and why the
 * poll clears an expired deadline back to 0 (see self_thread_fn()): a stale
 * deadline left in place would read as open again 2^31 ms after it passed.
 */
static atomic_t window_until;

/*
 * Raised by the long press (long_press_fn()), taken - read and cleared in one
 * step - by the polling thread. An atomic for the same reason window_until is.
 */
static atomic_t force_evict;

/*
 * Raised by the press edge (pair_pressed()) and lowered by long_press_fn()
 * once it has decided short or long, after raising force_evict for a long one.
 * While it is up the poll defers the ordinary eviction: the press has opened
 * the window, but whether it is a short press (free one channel by evicting
 * the longest-absent sensor) or the start of a long one (evict the newest) is
 * not known yet. Acting on the edge took both: holding the button to drop a
 * neighbour's strap also unpaired an absent sensor at the first poll. The
 * window itself opens at once, so a free channel can still bind.
 */
static atomic_t press_settling;

static atomic_val_t window_deadline(void)
{
	uint32_t until = k_uptime_get_32() +
			 (uint32_t)CONFIG_ANT_DONGLE_PAIRING_WINDOW_S * 1000u;

	/* 0 is "closed", so a deadline that happens to land on it is moved
	 * one millisecond rather than silently not opening the window. */
	return (atomic_val_t)(until == 0u ? 1u : until);
}

static bool window_open_at(uint32_t until, uint32_t now)
{
	return until != 0u && (int32_t)(until - now) > 0;
}

void self_channels_open_pairing_window(void)
{
	(void)atomic_set(&window_until, window_deadline());
	LOG_INF("pairing window open for %d s",
		CONFIG_ANT_DONGLE_PAIRING_WINDOW_S);
}

bool self_channels_pairing_window_open(void)
{
	return window_open_at((uint32_t)atomic_get(&window_until),
			      k_uptime_get_32());
}

void self_channels_close_pairing_window(void)
{
	/* 0 is "closed" (window_until). The poll sees it on its next pass,
	 * logs the close and ends a long press's evictions, as at expiry. */
	(void)atomic_set(&window_until, 0);
}

/* -- The button ---------------------------------------------------- */

#if DT_NODE_HAS_STATUS(DT_ALIAS(sw0), okay)
#include <zephyr/drivers/gpio.h>

static const struct gpio_dt_spec pair_button =
	GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);
static struct gpio_callback pair_cb;

static struct k_work_delayable long_press_work;

#if defined(CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS)
#include "factory_reset.h"
#include "factory_reset_hold.h"

BUILD_ASSERT(CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS >
		     CONFIG_ANT_DONGLE_PAIRING_LONG_PRESS_MS,
	     "The factory reset hold must be longer than the long press, or "
	     "the long press could never be used without wiping.");

/*
 * THE FACTORY RESET HOLD (CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS, 20 s).
 * A second work item beside long_press_work, on the same edge. The press
 * edge stamps press_edge_ms and puts factory_reset_work at the first
 * checkpoint; each run samples the pin and either stops (released), logs the
 * countdown and moves to the next checkpoint, or resets. Every decision is
 * factory_reset_hold_step() (src/factory_reset_hold.h, which says why
 * press-release-press cannot add up to a reset); this is the I/O.
 *
 * The 3 s long press fires on the way, as on any hold: it evicts the newest
 * pairing and restarts the window. Harmless, since the wipe follows.
 */
static struct k_work_delayable factory_reset_work;

/* k_uptime_get_32() at the latest press edge. Written by the ISR. */
static atomic_t press_edge_ms;

static void factory_reset_fn(struct k_work *work)
{
	/* Only this handler reads or writes it, on the system work queue. */
	static bool countdown_logged;
	struct factory_reset_hold_step s;
	bool held;
	uint32_t edge;

	ARG_UNUSED(work);

	/* Pin, then stamp, then clock: see factory_reset_hold_step(). */
	held = gpio_pin_get_dt(&pair_button) > 0;
	edge = (uint32_t)atomic_get(&press_edge_ms);
	s = factory_reset_hold_step(k_uptime_get_32() - edge, held,
				    CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS);

	switch (s.action) {
	case FACTORY_RESET_HOLD_WAIT:
		/* A re-press between two samples shows as the countdown
		 * starting again from the top at its first checkpoint. */
		if (s.warn) {
			countdown_logged = true;
			LOG_WRN("sw0 held: factory reset in %u s - release to "
				"cancel", (unsigned int)s.remaining_s);
		}
		/* Not k_work_reschedule(): if the ISR moved the item while
		 * this ran, its schedule is the newer one and this is a
		 * no-op. Recomputing from the stamp covers the rest. */
		(void)k_work_schedule(&factory_reset_work, K_MSEC(s.next_ms));
		break;
	case FACTORY_RESET_HOLD_RESET:
		LOG_WRN("sw0 held %u s: FACTORY RESET",
			(unsigned int)(CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS /
				       1000));
		ant_dongle_factory_reset_request();
		break;
	default:
		if (countdown_logged) {
			countdown_logged = false;
			LOG_INF("sw0 released: factory reset cancelled");
		}
		break;
	}
}
#endif /* CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS */

/*
 * The long press, CONFIG_ANT_DONGLE_PAIRING_LONG_PRESS_MS after the press
 * edge. Runs on the system work queue, never in the ISR. It acts if the button
 * is still held, so it fires at 3 s rather than waiting for a release edge,
 * and a bounce on release cannot fake one. A bounce on the press restarts the
 * delay (k_work_reschedule()), which only moves it a few milliseconds later.
 * Like the ISR it decides nothing: it raises force_evict and restarts the
 * window, and the polling thread does the rest.
 */
static void long_press_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	if (gpio_pin_get_dt(&pair_button) > 0) {
		(void)atomic_set(&force_evict, 1);
		(void)atomic_set(&window_until, window_deadline());
	}
	/* Last, so a poll that sees it down also sees force_evict. */
	(void)atomic_set(&press_settling, 0);
}

static void pair_pressed(const struct device *dev, struct gpio_callback *cb,
			 uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	/* ISR context. Only a timestamp is written and a work item scheduled;
	 * every decision that follows is taken on the polling thread below,
	 * where an radiant_ant_* call is legal. */
	(void)atomic_set(&press_settling, 1);
	(void)atomic_set(&window_until, window_deadline());
	(void)k_work_reschedule(&long_press_work,
				K_MSEC(CONFIG_ANT_DONGLE_PAIRING_LONG_PRESS_MS));
#if defined(CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS)
	/* Stamp first, so a run the reschedule triggers reads this edge.
	 * Every press edge, a bounce included, restarts the count. */
	(void)atomic_set(&press_edge_ms, (atomic_val_t)k_uptime_get_32());
	(void)k_work_reschedule(&factory_reset_work,
				K_MSEC(FACTORY_RESET_HOLD_FIRST_MS));
#endif
}

static void button_init(void)
{
	int rc;

	if (!gpio_is_ready_dt(&pair_button)) {
		LOG_ERR("pairing button not ready - NOTHING CAN EVER BIND on "
			"this build");
		return;
	}

	k_work_init_delayable(&long_press_work, long_press_fn);
#if defined(CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS)
	k_work_init_delayable(&factory_reset_work, factory_reset_fn);
#endif

	rc = gpio_pin_configure_dt(&pair_button, GPIO_INPUT);
	if (rc == 0) {
		rc = gpio_pin_interrupt_configure_dt(&pair_button,
						     GPIO_INT_EDGE_TO_ACTIVE);
	}
	if (rc != 0) {
		LOG_ERR("pairing button setup failed: %d - NOTHING CAN EVER "
			"BIND on this build", rc);
		return;
	}

	gpio_init_callback(&pair_cb, pair_pressed, BIT(pair_button.pin));
	(void)gpio_add_callback(pair_button.port, &pair_cb);
	LOG_INF("pairing button ready (hold %d ms to evict the newest paired "
		"sensor)", CONFIG_ANT_DONGLE_PAIRING_LONG_PRESS_MS);
#if defined(CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS)
	LOG_INF("hold sw0 %d s to erase every pairing, fabric and network "
		"setting (factory reset)",
		CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS / 1000);
#endif
}
#else
static void button_init(void)
{
	/*
	 * No sw0 alias on this board. Say so loudly rather than falling back
	 * to binding automatically: the fallback would be exactly the
	 * promiscuous ingest section 10.1 rule 1 forbids, arrived at by a
	 * board file rather than by a decision.
	 */
	LOG_WRN("no sw0 alias on this board: there is no way to open a pairing "
		"window, so no device will ever bind and the self channels will "
		"stay idle.");
}
#endif

/* -- The channels -------------------------------------------------- */

/*
 * Assign channel i as ours. Returns 0 when it is assigned AND recorded as
 * owned; -EAGAIN when a host reset was running across the assign, which has
 * been undone; -EIO when the stack refused, with its answer in *refusal. Logs
 * nothing: what a refusal means depends on why the caller was assigning - see
 * log_assign_refusal(). On anything but 0 the channel is not ours this poll and
 * the caller must not configure or open it.
 *
 * THE RESET CHECK. A host SYSTEM_RESET runs on the bridge thread, not this one,
 * and can land anywhere in a poll. The poll's new-generation check (the top of
 * self_thread_fn()'s loop) keeps `owned` only on a channel whose owned_gen is
 * the generation just seen, so owned_gen must be a generation the assign
 * really happened AFTER. The snapshot taken here, after the assign returned,
 * gives that unless the reset was still running when it was taken:
 * reset_busy covers the whole of handle_system_reset() from before
 * radiant_ant_stack_reset() to after the generation bump and the reset's fences,
 * and the STARTUP sent (ant_serial_bridge.h),
 * so an assign the wipe could have undone - or one landing between the wipe
 * and the bump, which would be recorded against the OLD generation and cleared
 * as the host's - is always seen busy. That case is put back to unassigned
 * rather than guessed at; the next poll reads the channel UNASSIGNED and
 * re-establishes it cleanly. The unassign cannot hit a host channel: while the
 * reset is busy the bridge thread is inside it and processes no host ASSIGN.
 *
 * What is left is an assign that returned before the reset began, followed by
 * the entire reset, the host's round trip from STARTUP to its next command and
 * a host ASSIGN of this same channel, all before the snapshot below - this
 * thread pre-empted across the whole reset and that round trip between two
 * adjacent calls. That would be recorded as ours in the new generation. The
 * reset no longer ends in a fixed 50 ms sleep, so this needs the reset plus a
 * host round trip rather than over 50 ms; accepted by the owner. It is
 * stated rather than fixed: nothing this side of the bridge can tell an assign
 * the wipe undid from one made after it.
 */
static int assign_one(uint8_t i, radiant_ant_err_t *refusal)
{
	uint8_t ch = self_channel_index(i);
	struct ant_bridge_host_state hs;
	radiant_ant_err_t rc;

	*refusal = 0u;
	rc = radiant_ant_channel_assign(ch, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, SELF_NETWORK, 0u);
	if (rc != 0u) {
		*refusal = rc;
		return -EIO;
	}

	ant_serial_bridge_host_state(SELF_NETWORK, &hs);
	if (hs.reset_busy) {
		/* Ours or already wiped; either way not to be counted.
		 * A refusal means the reset got there first. */
		(void)radiant_ant_channel_unassign(ch);
		self[i].owned = false;
		self[i].open_pinned = false;
		self[i].open_discover = false;
		return -EAGAIN;
	}

	self[i].owned = true;
	self[i].owned_gen = hs.reset_gen;
	self[i].open_pinned = false;
	self[i].open_discover = false;
	return 0;
}

/* Why an assign was being attempted, which decides what a refusal means. */
enum self_assign_why {
	/* The channel read UNASSIGNED: boot, or a host reset wiped it. */
	SELF_ASSIGN_AFTER_RESET,
	/* rotate_and_reopen() just closed and unassigned a channel that was
	 * ours, to rebuild it. */
	SELF_ASSIGN_AFTER_TEARDOWN,
};

/*
 * -EAGAIN is a host reset that was running across the assign (assign_one()):
 * nothing is wrong, the assign was undone, and the next poll finds the channel
 * UNASSIGNED and re-establishes it.
 *
 * CHANNEL_IN_WRONG_STATE means the channel is still assigned, and who holds it
 * depends on the path:
 *
 * - After a reset, it is a channel somebody else already assigned, and that
 *   somebody is the host: its ASSIGN landed between this poll reading the
 *   channel unassigned and assigning it. That is the reset race
 *   self_key_poll()'s caller leaves as designed, and the channel is the host's
 *   from then on - the next poll sees it assigned but not owned and takes the
 *   RELEASE path for whatever was bound to it. Saying NOTHING CAN EVER BIND
 *   there was false.
 *
 * - After our own teardown, the channel was ours a moment ago, and the likely
 *   holder is still us: sdk-ant's close is asynchronous, so the unassign before
 *   this assign was refused because the close had not landed, and the channel
 *   is still assigned, possibly still open. Blaming the host there was false
 *   too. `owned` and the open flags are untouched, so the next poll reads the
 *   channel as it really is and radiant_self_decide() retries: ASSIGNED with
 *   open_discover set is ROTATE (this path again, now on a closed channel, which
 *   retunes in place), still TRACKING is BIND, which finds the same duplicate
 *   and rotates again, still SEARCHING waits for the close to land, UNASSIGNED
 *   is REESTABLISH, and with the window shut any of them goes to IDLE.
 *
 * Any other refusal still means exactly what it says.
 */
static void log_assign_refusal(uint8_t ch, int res, radiant_ant_err_t rc,
			       enum self_assign_why why)
{
	if (res == -EAGAIN) {
		LOG_INF("self channel %u: host reset in progress - "
			"re-establishing on the next poll", ch);
	} else if (rc == (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE &&
		   why == SELF_ASSIGN_AFTER_TEARDOWN) {
		LOG_INF("self channel %u: teardown still in progress, retrying "
			"next poll", ch);
	} else if (rc == (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE) {
		LOG_INF("self channel %u: the host assigned it first; it is the "
			"host's until its next reset", ch);
	} else {
		LOG_ERR("channel %u assign: %u - NOTHING CAN EVER BIND on this "
			"channel", ch, rc);
	}
}

/*
 * The most device IDs one channel's exclusion list can hold, on either backend:
 * the radiant backend's API_ID_LIST_MAX (radiant/src/ant_api/radiant_ant.c,
 * "what a retail stick accepts") and sdk-ant's ant_id_list_config() list size
 * (0-4, include/ant_interface.h). One more is RADIANT_WIRE_INVALID_LIST_ID.
 */
#define SELF_ID_LIST_MAX 4u

/*
 * Devices a long press evicted while the current window has been open. Each
 * is kept from binding again until the window closes: on the discovery
 * exclusion list (exclude_pinned()) and, as the backstop, in try_bind(). A
 * long press restarts the window, so a second one inside it keeps the first
 * eviction too. Written and read by the polling thread only.
 *
 * SELF_ID_LIST_MAX entries. A long press past that is refused until the
 * window closes: overwriting the oldest would let that sensor pair again in
 * the same window. With the shipping two self channels the exclusion list
 * holds one pinned device plus the evicted ones, so it can be one short; a
 * build with more channels can be shorter still, and try_bind() catches what
 * the list could not hold.
 */
struct self_evicted {
	uint16_t devnum;
	uint8_t  devtype;
	uint8_t  trans;
};

static struct self_evicted evicted[SELF_ID_LIST_MAX];
static uint8_t evicted_n;    /* valid entries, at most SELF_ID_LIST_MAX */
static uint8_t evicted_next; /* the slot the next eviction overwrites */

static void evicted_remember(const struct radiant_binding *b)
{
	evicted[evicted_next].devnum = b->devnum;
	evicted[evicted_next].devtype = b->devtype;
	evicted[evicted_next].trans = b->trans_type;
	evicted_next = (uint8_t)((evicted_next + 1u) % SELF_ID_LIST_MAX);
	if (evicted_n < SELF_ID_LIST_MAX) {
		evicted_n++;
	}
}

static bool evicted_holds(uint16_t devnum, uint8_t devtype, uint8_t trans)
{
	for (uint8_t k = 0u; k < evicted_n; k++) {
		if (evicted[k].devnum == devnum && evicted[k].devtype == devtype &&
		    evicted[k].trans == trans) {
			return true;
		}
	}
	return false;
}

static bool exclude_add(uint8_t ch, uint8_t n, uint16_t devnum, uint8_t devtype,
			uint8_t trans)
{
	/* Wire order: [devnum_lo, devnum_hi, devtype, trans_type]. */
	uint8_t id[4] = {
		(uint8_t)(devnum & 0xFFu), (uint8_t)(devnum >> 8), devtype, trans,
	};
	radiant_ant_err_t rc = radiant_ant_id_list_add(ch, id, n);

	if (rc != 0u) {
		LOG_WRN("channel %u exclusion list add %u: %u", ch, n, rc);
		return false;
	}
	return true;
}

/*
 * Give a discovering channel an EXCLUSION list of the devices bound to the
 * other self channels, so its wildcard search cannot acquire them.
 *
 * Why it is needed, from the bench: after an eviction, the freed channel's
 * search kept acquiring the sensor PINNED on the other self channel - a
 * device the radio has cached and hears every period, so the search steered
 * straight to it - and try_bind() refused it ("not binding it twice"),
 * rotate_and_reopen() tore the channel down and rebuilt it, and the same
 * thing happened again a second later, for as long as the window stayed open.
 * It never reached the new sensor the button was pressed for. With the list,
 * the search skips the pinned devices and the duplicate check in try_bind()
 * is a backstop for a device that binds elsewhere after this search opened.
 *
 * Backend-agnostic by construction: the list is the ANT API's own
 * (radiant_ant_id_list_add()/_config(), radiant_ant.h), native on sdk-ant, and on
 * radiant consulted at steer time, so the sweep does not chase an excluded
 * device, and again at offer time, when an acquisition is handed to the
 * channel (api_id_list_permits(), radiant_ant.c).
 *
 * The list outlives a close and an unassign, so it is ALWAYS reconfigured
 * here, with size 0 when nothing is bound elsewhere: an exclusion written on
 * an earlier open would otherwise still apply. Nothing here is fatal. A
 * refused call leaves a search that may find a pinned device again, which
 * try_bind() catches; and a partly written list is enabled only for the
 * entries that were actually written.
 *
 * The channel must be assigned and closed.
 */
static void exclude_pinned(uint8_t ch)
{
	static bool overflow_logged;
	uint8_t n = 0u;
	uint8_t j;
	radiant_ant_err_t rc;

	for (j = 0u; j < SELF_N; j++) {
		uint8_t other = self_channel_index(j);
		uint32_t source;
		const struct radiant_binding *b;

		if (other == ch) {
			continue;
		}
		source = ant_bridge_channel_source(other);
		if (source == RADIANT_BINDING_NONE) {
			continue;
		}
		b = radiant_binding_get(source);
		if (b == NULL) {
			continue;
		}
		if (n >= SELF_ID_LIST_MAX) {
			/* Only with six or more self channels (Kconfig allows
			 * eight). The ones left out can still be found, and
			 * try_bind() turns them away. */
			if (!overflow_logged) {
				overflow_logged = true;
				LOG_WRN("more than %u devices pinned on other self "
					"channels: the discovery exclusion list holds "
					"%u, the rest are caught at bind time",
					SELF_ID_LIST_MAX, SELF_ID_LIST_MAX);
			}
			break;
		}

		if (!exclude_add(ch, n, b->devnum, b->devtype, b->trans_type)) {
			break;
		}
		n++;
	}

	/* Then what a long press evicted in this window (see `evicted`). */
	for (j = 0u; j < evicted_n && n < SELF_ID_LIST_MAX; j++) {
		if (!exclude_add(ch, n, evicted[j].devnum, evicted[j].devtype,
				 evicted[j].trans)) {
			break;
		}
		n++;
	}

	rc = radiant_ant_id_list_config(ch, n, 1u);
	if (rc != 0u) {
		LOG_WRN("channel %u exclusion list (%u entries): %u - a pinned "
			"device may be found again and rotated away", ch, n, rc);
	}
}

/*
 * Proximity search on a discovering channel: only a sensor heard at least as
 * strongly as CONFIG_ANT_DONGLE_PAIRING_PROX_BIN (or, when set,
 * CONFIG_ANT_DONGLE_PAIRING_PROX_DBM) is acquired, so the one held next to the
 * dongle binds and the next bike's does not. Set on EVERY discovery open:
 * ANT proximity search is one-shot (ANT Message Protocol Rev 5.1, section
 * 6.4), so an acquisition clears it - including one this file then refuses
 * and rotates away from - while a search timeout keeps it.
 *
 * Not fatal when refused - the window still works, it just binds the first
 * device heard, near or far - but said as an error, once, because a user who
 * set the bin is relying on it: a backend with no RSSI on its search frames
 * refuses rather than store a filter it cannot run.
 */
static void discover_prox(uint8_t ch)
{
	static bool refusal_logged;
	/* The custom form is Nordic's C-API threshold 0x80 with a positive
	 * magnitude: -60 dBm is passed as 60 (radiant_ant.h). */
	uint8_t threshold = (CONFIG_ANT_DONGLE_PAIRING_PROX_DBM != 0)
				    ? 0x80u
				    : (uint8_t)CONFIG_ANT_DONGLE_PAIRING_PROX_BIN;
	uint8_t custom = (uint8_t)(-CONFIG_ANT_DONGLE_PAIRING_PROX_DBM);
	radiant_ant_err_t rc;

	rc = radiant_ant_prox_search_set(ch, threshold, custom);
	if (rc != 0u && !refusal_logged) {
		refusal_logged = true;
		LOG_ERR("channel %u proximity search (bin %u, custom %d dBm) "
			"refused: %u - this backend cannot enforce it, so the "
			"pairing window will bind the FIRST device heard, near or "
			"far", ch, (unsigned int)CONFIG_ANT_DONGLE_PAIRING_PROX_BIN,
			CONFIG_ANT_DONGLE_PAIRING_PROX_DBM, rc);
	}
}

/*
 * Point an ASSIGNED, CLOSED channel at one discovery row and put it on air.
 *
 * All four configuration calls are legal in exactly this state and in no
 * other: radiant_ant.h says radiant_ant_channel_id_set(), radiant_ant_channel_period_set() and
 * radiant_ant_channel_radio_freq_set() answer RADIANT_WIRE_CHANNEL_IN_WRONG_STATE when the
 * channel is "unassigned or open", and the radiant backend implements that as
 * require_assigned_closed() (radiant/src/radiant_channel.c). A channel whose
 * search has just timed out is precisely assigned-and-closed - the backend
 * raises RX_SEARCH_TIMEOUT and then closes itself, in that order - so this
 * needs NO unassign/reassign to retune.
 */
static int configure_and_open(uint8_t ch, const struct self_profile *p)
{
	radiant_ant_err_t rc;

	/* All three ID fields wildcard except the device type. Fully wildcard
	 * (0) is not the more general option it looks like: it widens the ID
	 * match while leaving the period fixed, so it acquires
	 * indiscriminately AND still only within one profile's rate. */
	rc = radiant_ant_channel_id_set(ch, 0u, p->device_type, 0u);
	if (rc != 0u) {
		LOG_WRN("channel %u id: %u", ch, rc);
		return -EIO;
	}

	rc = radiant_ant_channel_period_set(ch, p->period_counts);
	if (rc != 0u) {
		LOG_WRN("channel %u period: %u", ch, rc);
		return -EIO;
	}

	rc = radiant_ant_channel_radio_freq_set(ch, SELF_RF_FREQ);
	if (rc != 0u) {
		LOG_WRN("channel %u freq: %u", ch, rc);
		return -EIO;
	}

	/* Deliberately not fatal. A backend that refuses this leaves the ANT
	 * default 25 s in place, which is right for three rows of four and
	 * merely thin for the 0.5 Hz one - a worse search, not a broken
	 * channel. */
	rc = radiant_ant_channel_search_timeout_set(ch, p->search_ticks);
	if (rc != 0u) {
		LOG_WRN("channel %u search timeout: %u (leaving the default)",
			ch, rc);
	}

	/* Reached only with the channel assigned and closed - every set above
	 * refuses anything else, and rotate_and_reopen()'s first try on a
	 * still-OPEN channel leaves at radiant_ant_channel_id_set() - which is the
	 * one state the list calls accept. */
	exclude_pinned(ch);

	discover_prox(ch);

	rc = radiant_ant_channel_open(ch);
	if (rc != 0u) {
		LOG_WRN("channel %u open: %u", ch, rc);
		return -EIO;
	}

	LOG_INF("self channel %u searching for %s (devtype 0x%02x, period %u, "
		"wildcard device number, proximity bin %u)", ch, p->name,
		p->device_type, p->period_counts,
		(unsigned int)CONFIG_ANT_DONGLE_PAIRING_PROX_BIN);
	return 0;
}

static void discover_open(uint8_t i)
{
	if (self[i].row == SELF_ROW_NONE) {
		self[i].row = take_row();
	}
	if (configure_and_open(self_channel_index(i), &self_profiles[self[i].row]) == 0) {
		self[i].open_discover = true;
		self[i].open_pinned = false;
	}
}

/*
 * Discovery timed out, or is holding a device another channel already
 * receives. Advance one row and reopen, so that N channels sweep the whole
 * table over time instead of retrying one profile forever.
 *
 * The fallback is the reason for the extra calls. configure_and_open() is
 * correct for the assigned-and-closed state that a timed-out search leaves
 * behind - but a channel rotated away from a duplicate is still OPEN, and the
 * backend runs on its own thread, so a refusal here means the channel is not
 * where we thought it was. Rather than open it with a half-applied
 * configuration (a channel searching for the new device type at the old period
 * would find nothing, forever, silently), tear it down and rebuild: close,
 * unassign - which radiant_ant.h requires a closed channel for, hence the order
 * - and reassign. Both leading calls may fail; each is a no-op when the
 * channel is already past that state.
 */
static void rotate_and_reopen(uint8_t i)
{
	uint8_t ch = self_channel_index(i);

	self[i].row = take_row();
	if (configure_and_open(ch, &self_profiles[self[i].row]) == 0) {
		self[i].open_discover = true;
		self[i].open_pinned = false;
		return;
	}

	LOG_WRN("self channel %u would not retune in place - reassigning", ch);
	(void)radiant_ant_channel_close(ch);
	(void)radiant_ant_channel_unassign(ch);
	{
		radiant_ant_err_t refusal;
		int res = assign_one(i, &refusal);

		if (res == 0) {
			discover_open(i);
		} else {
			log_assign_refusal(ch, res, refusal,
					   SELF_ASSIGN_AFTER_TEARDOWN);
		}
	}
}

/*
 * Put an ASSIGNED, CLOSED, bound channel on air searching for its sensor and
 * nothing else: the binding's device number, device type AND transmission
 * type, the period the channel had when it bound, and an infinite search.
 *
 * trans_type is pinned too, which is one place this differs from Zwift (it
 * leaves the transmission type wildcard 0). Its upper nibble extends the
 * device number, and a wildcard there would let tracking_bound_device()'s
 * trans comparison flap between two sensors that differ only in it.
 */
static int configure_pinned_and_open(uint8_t i, const struct radiant_binding *b)
{
	uint8_t ch = self_channel_index(i);
	uint16_t period = b->period;
	radiant_ant_err_t rc;

	if (period == 0u) {
		/* The read at bind time failed. The row it was found on is the
		 * best guess left; liveness already says it has no expiry. */
		period = self[i].row < SELF_PROFILE_N ? self_profiles[self[i].row].period_counts
						     : 8192u;
	}

	rc = radiant_ant_channel_id_set(ch, b->devnum, b->devtype, b->trans_type);
	if (rc == 0u) {
		rc = radiant_ant_channel_period_set(ch, period);
	}
	if (rc == 0u) {
		rc = radiant_ant_channel_radio_freq_set(ch, SELF_RF_FREQ);
	}
	if (rc != 0u) {
		LOG_WRN("channel %u could not be pinned: %u", ch, rc);
		return -EIO;
	}
	rc = radiant_ant_channel_search_timeout_set(ch, SELF_SEARCH_TICKS_FOREVER);
	if (rc != 0u) {
		/* Survivable: a pinned channel whose search times out comes
		 * back here on the next poll and is reopened pinned. */
		LOG_WRN("channel %u infinite search refused: %u", ch, rc);
	}
	/* The channel names its device exactly, so it wants no list - and the
	 * exclusion list exclude_pinned() gave it while it was discovering
	 * outlives the close, so it is switched off here rather than left to
	 * apply to a pinned search. Not fatal: an exclusion list only ever
	 * names devices bound to OTHER channels, never this one's. */
	rc = radiant_ant_id_list_config(ch, 0u, 0u);
	if (rc != 0u) {
		LOG_WRN("channel %u id list off: %u", ch, rc);
	}
	/* And no proximity gate. A paired sensor must be found again at any
	 * distance - the rider who walks the bike to the far side of the room
	 * is still the rider. Mostly redundant: proximity search is one-shot,
	 * so the acquisition this channel bound from has already cleared it.
	 * Kept as cheap insurance against a backend that does not clear it
	 * (and a bind made some other way). */
	rc = radiant_ant_prox_search_set(ch, 0u, 0u);
	if (rc != 0u) {
		LOG_WRN("channel %u proximity off: %u", ch, rc);
	}
	rc = radiant_ant_channel_open(ch);
	if (rc != 0u) {
		LOG_WRN("channel %u open: %u", ch, rc);
		return -EIO;
	}

	self[i].open_pinned = true;
	self[i].open_discover = false;
	LOG_INF("self channel %u pinned to device %u (type 0x%02x, trans %u, "
		"period %u)", ch, b->devnum, b->devtype, b->trans_type, period);
	return 0;
}

/* Close for a reason this file chose. The next poll sees the channel ASSIGNED
 * and decides from there - which is also what makes an asynchronous close
 * (sdk-ant) work the same as a synchronous one (radiant). */
static void close_one(uint8_t i)
{
	(void)radiant_ant_channel_close(self_channel_index(i));
	self[i].open_pinned = false;
	self[i].open_discover = false;
}

/* bridge_app.h. */
__weak void self_channels_on_user_unbind(uint32_t source)
{
	ARG_UNUSED(source);
}

/* The binding behind channel i is released: the tap stops attributing the
 * channel's traffic, the row is freed (so a ninth distinct pairing is not
 * "binding table full"), and every sink is told the source is gone. `user`:
 * the user asked (a long press, a window eviction), not a host takeover. */
static void release_binding(uint8_t i, bool user)
{
	uint8_t ch = self_channel_index(i);
	uint32_t source = ant_bridge_channel_source(ch);

	self[i].bind_seq = 0u;
	ant_bridge_channel_unbind(ch);
	if (source != RADIANT_BINDING_NONE) {
		if (user) {
			self_channels_on_user_unbind(source);
		}
		(void)radiant_binding_unbind(source);
		radiant_bridge_binding_changed(source, NULL);
	}
}

/*
 * A tracking discovery channel with no binding, inside the pairing window.
 * Everything that makes binding legal happens here: the identity read, the
 * one-device-one-channel check, the bind, the period read-back, and the map
 * entry the tap consults. Called only when the policy said BIND, which it says
 * only with the window open - section 10.1 rule 1 in code.
 *
 * The identity comes from radiant_ant_channel_id_get(), never from the table row
 * the channel was searching on. A wildcard search resolves to a real device
 * type, and it is the resolved one that reaches radiant_binding_bind() and
 * therefore rx_tap.c's devtype dispatch - so a binding records what the
 * sensor IS, not what was being looked for.
 *
 * Returns false if the channel is holding a device another channel already
 * receives, and must be rotated away by the caller; true in every other case
 * (bound, or nothing to do yet).
 */
static bool try_bind(uint8_t ch)
{
	uint16_t devnum = 0u;
	uint8_t  devtype = 0u;
	uint8_t  trans = 0u;
	uint16_t period = 0u;
	uint32_t source = RADIANT_BINDING_NONE;
	uint32_t existing;
	int      rc;

	if (radiant_ant_channel_id_get(ch, &devnum, &devtype, &trans) != 0u) {
		return true;
	}
	if (devnum == 0u) {
		/* Tracking but the wildcard has not resolved yet. */
		return true;
	}

	/*
	 * ONE DEVICE, ONE CHANNEL. Measured on this bench: the Wahoo #52233 was
	 * acquired on channel 6, and 47 s later a rotating channel 7 acquired
	 * THE SAME DEVICE and bound it again as the same source 0.
	 *
	 * radiant_binding_bind() de-duplicates - it returns the existing source
	 * rather than a second row - so the damage is all on this side of it: a
	 * self channel spent on a device already pinned elsewhere is one that
	 * never searches again; ant_bridge_channel_bind() RESETS EVERY ADAPTER
	 * for the source, so a re-bind zeroes the sensor's accumulators
	 * mid-session; and radiant_bridge_binding_changed() re-arms every sink's
	 * per-binding state.
	 *
	 * With pinning this would be the common case: a pinned sensor that
	 * dropped out is still being searched for on its own channel, and a
	 * discovering channel can find it first - and after an eviction the
	 * freed channel found the other channel's pinned sensor every second,
	 * forever. exclude_pinned() now keeps a discovering search off every
	 * device bound elsewhere WHEN IT OPENS, so this is the backstop: a
	 * device that bound on another channel after this search opened, one
	 * past the list's four entries, or a backend that refused the list.
	 * The pinned channel gets it back; this one moves on (false).
	 */
	/* A device a long press evicted in this window does not come straight
	 * back. exclude_pinned() keeps the search off it when the list has
	 * room; this is the backstop, and it rotates the same way. */
	if (evicted_holds(devnum, devtype, trans)) {
		LOG_INF("channel %u is tracking device %u, evicted by a long press "
			"in this window - not binding it, rotating instead", ch,
			devnum);
		return false;
	}

	existing = radiant_binding_find(devnum, devtype, trans);
	if (existing != RADIANT_BINDING_NONE) {
		uint8_t i;

		for (i = 0u; i < SELF_N; i++) {
			uint8_t other = self_channel_index(i);

			if (other == ch) {
				continue;
			}
			if (ant_bridge_channel_source(other) == existing) {
				LOG_INF("channel %u is tracking device %u, which "
					"channel %u is pinned to - not binding it "
					"twice, rotating instead",
					ch, devnum, other);
				return false;
			}
		}
	}

	/*
	 * A channel ID with a stored record was paired before and is not bound
	 * now (a host took its channel, or it lost the boot restore to newer
	 * pairings): it gets its old uuid back, so its MQTT topics carry on.
	 * An eviction deleted the record, so an evicted sensor is new here.
	 * The period is the channel's, read below, not the record's.
	 */
	rc = -ENOENT;
	if (existing == RADIANT_BINDING_NONE) {
		struct binding_record kept;

		if (binding_store_lookup(devnum, devtype, trans, &kept)) {
			rc = radiant_binding_restore(devnum, devtype, trans,
						     kept.uuid, kept.label, 0u,
						     &source);
			if (rc == 0) {
				LOG_INF("device %u was paired before: keeping "
					"its identity", devnum);
			}
		}
	}
	if (rc != 0) {
		rc = radiant_binding_bind(devnum, devtype, trans, NULL, &source);
	}
	if (rc != 0) {
		LOG_ERR("binding table full: device %u not bound (%d)", devnum,
			rc);
		return true;
	}

	/*
	 * The period comes off the channel, not from the table row this channel
	 * happens to be searching on: the row is a statement of what was ASKED
	 * FOR rather than of what the channel settled on. This is the number
	 * radiant_liveness.c multiplies by 8 to decide the sensor has gone away,
	 * and the one the pinned channel is reopened at. A read that fails leaves
	 * period 0, which the liveness table treats as "no honest expiry" and
	 * counts - see radiant_liveness.h.
	 */
	if (radiant_ant_channel_period_get(ch, &period) == 0u) {
		(void)radiant_binding_set_period(source, period);
	} else {
		LOG_WRN("channel %u period read failed: source %u will never "
			"be marked stale", ch, source);
	}

	/*
	 * THE SINKS ARE TOLD BEFORE THE TAP ATTRIBUTES ANYTHING. The pump thread
	 * drains concurrently, so with these two the other way round a first
	 * sample could reach the Matter glue before it knew the source was
	 * bound. The glue refuses rows for an unbound source, and the sample
	 * that creates a Matter endpoint is the one that carries its constant
	 * attributes (OccupancySensorType, pressure's Scale) - written once,
	 * never again - so the refusal lost them for the life of the binding.
	 */
	radiant_bridge_binding_changed(source, radiant_binding_get(source));
	(void)ant_bridge_channel_bind(ch, source);

	LOG_INF("bound device %u (type 0x%02x, trans %u) on channel %u as "
		"source %u, period %u", devnum, devtype, trans, ch, source,
		period);

	/* The one write a bind makes, and binds happen only inside a
	 * button-opened window. Last, so a slow flash write delays nothing
	 * above. A failure is logged there; the binding works regardless. */
	(void)binding_store_save(radiant_binding_get(source));
	/* -Werror=return-type on this file (CMakeLists.txt): this return was
	 * once missing and the built code returned a stale register, rotating
	 * a just-bound channel away. */
	return true;
}

/* Is a bound channel tracking the device it is bound to? On radiant a pinned
 * id cannot acquire anything else, so this mainly guards sdk-ant and the
 * moment between a bind and its re-pin. Unresolved id = no evidence. */
static bool tracking_bound_device(uint8_t ch)
{
	const struct radiant_binding *b =
		radiant_binding_get(ant_bridge_channel_source(ch));
	uint16_t devnum = 0u;
	uint8_t  devtype = 0u;
	uint8_t  trans = 0u;

	if (b == NULL) {
		return false;
	}
	if (radiant_ant_channel_id_get(ch, &devnum, &devtype, &trans) != 0u ||
	    devnum == 0u) {
		return true;
	}
	return devnum == b->devnum && devtype == b->devtype &&
	       trans == b->trans_type;
}

/*
 * The self network's key, against what the host has done to it. Called at boot
 * and on every poll; radiant_self_key_decide() makes it a no-op except once per
 * host reset (or boot) and once per host key write.
 *
 * Why this exists: a host SYSTEM_RESET - Zwift sends one at startup - wipes
 * every channel and every key, ours included, and the poll below used to find
 * its channels UNASSIGNED and do nothing about it. The bridge then received
 * nothing until the next reboot.
 *
 * Returns true when this call is the first to see a reset, i.e. every self
 * channel was wiped since the last poll. *gen is the reset generation from the
 * same snapshot that decided it, so the caller's "which channels were assigned
 * after this reset" test compares against exactly the generation judged new,
 * not a second, later read that a further reset could already have moved.
 */
static struct radiant_self_key_state key_state;

static bool self_key_poll(uint32_t *gen)
{
	struct ant_bridge_host_state hs;
	struct radiant_self_key_in in;
	bool new_generation = false;

	ant_serial_bridge_host_state(SELF_NETWORK, &hs);
	*gen = hs.reset_gen;
	in.reset_gen = hs.reset_gen;
	in.key_writes = hs.key_writes;
	in.key_written = hs.key_written;
	in.key_is_ours = hs.key_written &&
			 memcmp(hs.key, ant_plus_key, sizeof(ant_plus_key)) == 0;

	switch (radiant_self_key_decide(&key_state, &in, &new_generation)) {
	case RADIANT_SELF_KEY_APPLY:
		if (radiant_ant_network_address_set(SELF_NETWORK, ant_plus_key) != 0u) {
			LOG_ERR("ANT+ network key rejected - self channels will "
				"hear nothing");
			break;
		}
		/* The host may have written its own key between the snapshot
		 * and the write above. The host owns the stack, so put its key
		 * back; the next poll reports it if it is not the ANT+ one. */
		ant_serial_bridge_host_state(SELF_NETWORK, &hs);
		if (hs.key_writes != in.key_writes && hs.key_written) {
			(void)radiant_ant_network_address_set(SELF_NETWORK, hs.key);
		}
		break;
	case RADIANT_SELF_KEY_HOST_FOREIGN:
		LOG_WRN("the host set its own key on network %u: self channels "
			"hear nothing until it sets the ANT+ key or resets",
			SELF_NETWORK);
		break;
	default:
		break;
	}
	return new_generation;
}

static enum radiant_self_radio radio_of(uint8_t status)
{
	switch (status & RADIANT_WIRE_STATUS_CHANNEL_STATE_MASK) {
	case RADIANT_WIRE_STATUS_ASSIGNED_CHANNEL:
		return RADIANT_SELF_RADIO_ASSIGNED;
	case RADIANT_WIRE_STATUS_SEARCHING_CHANNEL:
		return RADIANT_SELF_RADIO_SEARCHING;
	case RADIANT_WIRE_STATUS_TRACKING_CHANNEL:
		return RADIANT_SELF_RADIO_TRACKING;
	default:
		return RADIANT_SELF_RADIO_UNASSIGNED;
	}
}

static void act(uint8_t i, enum radiant_self_action a, bool booting)
{
	uint8_t ch = self_channel_index(i);

	switch (a) {
	case RADIANT_SELF_REESTABLISH: {
		radiant_ant_err_t refusal;
		int res = assign_one(i, &refusal);

		if (res != 0) {
			log_assign_refusal(ch, res, refusal,
					   SELF_ASSIGN_AFTER_RESET);
		} else if (!booting) {
			LOG_INF("self channel %u re-established after host reset",
				ch);
		}
		break;
	}
	case RADIANT_SELF_RELEASE:
		LOG_WRN("self channel %u was taken by the host after its reset - "
			"releasing the sensor bound to it", ch);
		release_binding(i, false);
		break;
	case RADIANT_SELF_PIN_REOPEN: {
		const struct radiant_binding *b =
			radiant_binding_get(ant_bridge_channel_source(ch));
		uint8_t status = 0u;

		if (radiant_ant_channel_status_get(ch, &status) == 0u &&
		    radio_of(status) == RADIANT_SELF_RADIO_ASSIGNED) {
			if (b != NULL) {
				(void)configure_pinned_and_open(i, b);
			}
		} else {
			close_one(i);
		}
		break;
	}
	case RADIANT_SELF_BIND:
		if (!try_bind(ch)) {
			rotate_and_reopen(i);
		} else if (ant_bridge_channel_source(ch) != RADIANT_BINDING_NONE) {
			/* Bound: close, and the next poll reopens it pinned. */
			self[i].last_tracking_ms = k_uptime_get_32();
			self[i].bind_seq = ++bind_counter;
			close_one(i);
		}
		break;
	case RADIANT_SELF_DISCOVER_OPEN:
		discover_open(i);
		break;
	case RADIANT_SELF_ROTATE:
		if (self[i].open_discover) {
			LOG_INF("self channel %u search timed out on %s - rotating",
				ch, self_profiles[self[i].row].name);
		}
		rotate_and_reopen(i);
		break;
	case RADIANT_SELF_CLOSE_TO_IDLE:
		close_one(i);
		break;
	default:
		break;
	}
}

/*
 * The bindings bridge_pump.c restored from flash get a channel each, with no
 * button press: the same map entry and sink notice try_bind() gives a fresh
 * bind, in the same order. The channels are not touched here. The first poll
 * finds them UNASSIGNED and re-establishes them, and the next finds them
 * assigned, owned and bound and opens them pinned (radiant_self_decide()), the
 * path a channel takes after a host reset.
 *
 * bridge_pump.c restores at most SELF_N, oldest pairing first, so bind_seq
 * keeps the pairing order and a long press still walks back from the newest.
 */
static void restore_pinned(void)
{
	uint32_t sources[SELF_N];
	uint32_t now = k_uptime_get_32();
	size_t n = binding_store_boot_sources(sources, SELF_N, 10000u);

	for (size_t k = 0u; k < n; k++) {
		uint8_t ch = self_channel_index((uint8_t)k);
		const struct radiant_binding *b = radiant_binding_get(sources[k]);

		if (b == NULL) {
			continue;
		}
		radiant_bridge_binding_changed(sources[k], b);
		(void)ant_bridge_channel_bind(ch, sources[k]);
		self[k].bind_seq = ++bind_counter;
		/* Absence is counted from boot, for the short press's pick. */
		self[k].last_tracking_ms = now;
		LOG_INF("self channel %u: re-pinning device %u (type 0x%02x, "
			"trans %u) from the binding store, source %u", ch,
			b->devnum, b->devtype, b->trans_type,
			(unsigned int)sources[k]);
	}
}

static void self_thread_fn(void *a, void *b, void *c)
{
	struct radiant_self_evict_in evict[SELF_N];
	enum radiant_self_radio radio[SELF_N];
	uint32_t last_window = 0u;
	bool was_open = false;
	bool opened;
	bool booting = true;
#if defined(CONFIG_ANT_DONGLE_PAIRING_WINDOW_BENCH_REPEAT_S) && \
	CONFIG_ANT_DONGLE_PAIRING_WINDOW_BENCH_REPEAT_S > 0
	int64_t last_bench_open = k_uptime_get();
#endif
	uint8_t i;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	LOG_INF("self channels: %d, from channel %u downward", SELF_N,
		self_channel_index(0));

	button_init();

#if defined(CONFIG_ANT_DONGLE_PAIRING_WINDOW_AT_BOOT)
	/*
	 * A BENCH INSTRUMENT, NOT A FEATURE: off by default, selected by no
	 * shipping image, and it says on the console exactly what it did so a
	 * log can never be mistaken for one from a normal build.
	 *
	 * It exists because the liveness STALE path is the one thing in the
	 * bridge that cannot be verified without a binding, a binding needs the
	 * pairing window, and the window needs a finger on sw0. That is correct
	 * for the product - section 10.1 rule 1 makes binding explicit opt-in
	 * and says so cannot be retrofitted - and it makes the single most
	 * important bridge test unreachable from an automated bench.
	 *
	 * This does NOT weaken the rule it works around. The window still
	 * opens once, still expires after CONFIG_ANT_DONGLE_PAIRING_WINDOW_S,
	 * and still binds only devices acquired inside it; what changes is who
	 * opened it.
	 */
	LOG_WRN("BENCH BUILD: opening the pairing window at boot without a "
		"button press. No shipping image does this - see "
		"CONFIG_ANT_DONGLE_PAIRING_WINDOW_AT_BOOT.");
	self_channels_open_pairing_window();
#endif

	/* Each channel takes its first row from the cursor when it first
	 * searches (discover_open()), so the channels not restored pinned
	 * below start on the table's first rows, each on its own. */
	for (i = 0u; i < SELF_N; i++) {
		self[i].row = SELF_ROW_NONE;
	}

	restore_pinned();

	/* Boot is the first generation: the key is applied here unless a host
	 * already set one in the delay before this thread started. The
	 * channels themselves are assigned by the first pass of the loop - a
	 * boot is a reset this file has not yet re-established from. */
	radiant_self_key_init(&key_state);
	{
		uint32_t boot_gen;

		(void)self_key_poll(&boot_gen);
	}

	for (;;) {
		bool win;
		bool settling;
		uint32_t now;
		uint32_t until;
		uint32_t gen;
		uint8_t pick;
		uint8_t forced = RADIANT_SELF_EVICT_NONE;

		if (self_key_poll(&gen)) {
			/* A host reset wiped every channel. Whatever the host
			 * assigns from here is its own - except a channel this
			 * file assigned in the generation just seen: that can
			 * only be an assign (a REESTABLISH, or
			 * rotate_and_reopen()'s rebuild) that landed after the
			 * wipe because the reset arrived mid-poll, and clearing
			 * it would leave it assigned, not owned, and dead until
			 * the NEXT host reset. assign_one() refuses to record an
			 * assign made while a reset is still running, so a
			 * channel whose owned_gen matches really was assigned
			 * after it. */
			for (i = 0u; i < SELF_N; i++) {
				if (self[i].owned_gen == gen) {
					continue;
				}
				self[i].owned = false;
				self[i].open_pinned = false;
				self[i].open_discover = false;
			}
		}

#if defined(CONFIG_ANT_DONGLE_PAIRING_WINDOW_BENCH_REPEAT_S) && \
	CONFIG_ANT_DONGLE_PAIRING_WINDOW_BENCH_REPEAT_S > 0
		/* The bench instrument's second half: see the Kconfig help. */
		if (k_uptime_get() - last_bench_open >=
		    (int64_t)CONFIG_ANT_DONGLE_PAIRING_WINDOW_BENCH_REPEAT_S * 1000) {
			last_bench_open = k_uptime_get();
			LOG_WRN("BENCH BUILD: reopening the pairing window (every "
				"%d s, CONFIG_ANT_DONGLE_PAIRING_WINDOW_BENCH_REPEAT_S)",
				CONFIG_ANT_DONGLE_PAIRING_WINDOW_BENCH_REPEAT_S);
			self_channels_open_pairing_window();
		}
#endif

		/* ONE read of the deadline per poll, and both `win` and the
		 * `opened` edge come from it. Two reads would let a press landing
		 * between them report a window as open without its edge, or the
		 * edge of a window this poll judged closed.
		 *
		 * press_settling is read before it: a press still settling
		 * defers the `opened` edge below, and reading it first means a
		 * poll that finds it down also finds the long press's
		 * force_evict and window restart (long_press_fn() lowers it
		 * last). */
		settling = atomic_get(&press_settling) != 0;
		now = k_uptime_get_32();
		until = (uint32_t)atomic_get(&window_until);
		win = window_open_at(until, now);
		if (until != 0u && !win) {
			/* Expired: put it back to 0, so the 32-bit deadline
			 * cannot wrap round to "open" ~24.8 days from now. A
			 * compare-and-set, so a press the ISR records in between
			 * is kept rather than wiped; this poll then sees it on
			 * the next pass. */
			(void)atomic_cas(&window_until, (atomic_val_t)until, 0);
		}
		/* Eviction is decided on the poll that first sees a window open,
		 * and only then: a press of the button is a request for one free
		 * channel now, not a licence to evict any sensor that blips while
		 * the window happens to be open. */
		opened = false;
		if (until != last_window && !settling) {
			last_window = until;
			opened = win;
		}
		/* The close, however it came: expiry, or
		 * self_channels_close_pairing_window() (the Matter ANT+ Discovery
		 * switch turned off). */
		if (was_open && !win) {
			LOG_INF("pairing window closed");
		}
		was_open = win;
		/* A long press's evictions last until the window closes. */
		if (!win) {
			evicted_n = 0u;
			evicted_next = 0u;
		}

		for (i = 0u; i < SELF_N; i++) {
			uint8_t status = 0u;
			uint8_t ch = self_channel_index(i);
			bool bound = ant_bridge_channel_source(ch) != RADIANT_BINDING_NONE;

			radio[i] = (radiant_ant_channel_status_get(ch, &status) == 0u)
					   ? radio_of(status)
					   : RADIANT_SELF_RADIO_UNASSIGNED;
			if (bound && self[i].owned &&
			    radio[i] == RADIANT_SELF_RADIO_TRACKING) {
				self[i].last_tracking_ms = now;
			}
			/* A channel that is not ours is neither free nor
			 * evictable: present it as tracking and bound. */
			evict[i].bound = bound || !self[i].owned;
			evict[i].tracking = !self[i].owned ||
					    radio[i] == RADIANT_SELF_RADIO_TRACKING;
			evict[i].last_tracking_ms = self[i].last_tracking_ms;
			evict[i].owned = self[i].owned;
			evict[i].bind_seq = self[i].bind_seq;
		}

		/*
		 * The long press: evict the newest bind, tracking or not, and
		 * keep it out for the rest of the window. It replaces the
		 * ordinary pick on this poll - it has just freed a channel, so
		 * that pick has nothing to do, and the window restart that came
		 * with it would otherwise read as a fresh press and take a
		 * second, absent sensor too.
		 */
		if (atomic_cas(&force_evict, 1, 0)) {
			forced = (evicted_n < SELF_ID_LIST_MAX)
					 ? radiant_self_pick_evict_forced(evict, SELF_N)
					 : RADIANT_SELF_EVICT_NONE;
			if (evicted_n >= SELF_ID_LIST_MAX) {
				/* Another eviction would overwrite the oldest
				 * entry and let that sensor pair again in this
				 * same window: refuse, rather than undo an
				 * earlier press without saying so. */
				LOG_INF("long press: already evicted %u sensors in "
					"this window - wait for it to close (%d s "
					"after the last press)",
					SELF_ID_LIST_MAX,
					CONFIG_ANT_DONGLE_PAIRING_WINDOW_S);
			} else if (forced == RADIANT_SELF_EVICT_NONE) {
				LOG_INF("long press: no paired sensor to evict");
			} else {
				const struct radiant_binding *fb = radiant_binding_get(
					ant_bridge_channel_source(self_channel_index(forced)));

				if (fb != NULL) {
					evicted_remember(fb);
					/* A user eviction: forget it for good. */
					binding_store_evict(fb);
				}
				LOG_INF("long press: evicting device %u (type 0x%02x) "
					"from self channel %u, the newest pairing; it "
					"cannot pair again in this window",
					fb != NULL ? fb->devnum : 0u,
					fb != NULL ? fb->devtype : 0u,
					self_channel_index(forced));
				release_binding(forced, true);
				close_one(forced);
			}
		}

		pick = (opened && forced == RADIANT_SELF_EVICT_NONE)
			       ? radiant_self_pick_evict(evict, SELF_N, win, false, now)
			       : RADIANT_SELF_EVICT_NONE;
		if (opened && forced == RADIANT_SELF_EVICT_NONE &&
		    pick == RADIANT_SELF_EVICT_NONE) {
			bool full = true;

			for (i = 0u; i < SELF_N; i++) {
				full = full && evict[i].bound;
			}
			if (full) {
				/* The one refusal a user would otherwise read as
				 * "the button does nothing". */
				LOG_INF("pairing window open, but every self channel "
					"is tracking a paired sensor - nothing to evict, "
					"so nothing new can pair");
			}
		}
		if (pick != RADIANT_SELF_EVICT_NONE) {
			const struct radiant_binding *eb = radiant_binding_get(
				ant_bridge_channel_source(self_channel_index(pick)));

			LOG_INF("evicting device %u from self channel %u (absent "
				"%u s) to make room for a new pairing",
				eb != NULL ? eb->devnum : 0u, self_channel_index(pick),
				(now - self[pick].last_tracking_ms) / 1000u);
			/* Also a user eviction (the press asked for room). */
			binding_store_evict(eb);
			release_binding(pick, true);
			close_one(pick);
		}

		if (forced != RADIANT_SELF_EVICT_NONE) {
			pick = forced;
		}

		for (i = 0u; i < SELF_N; i++) {
			uint8_t ch = self_channel_index(i);
			struct radiant_self_chan_in in;

			if (i == pick) {
				continue; /* acted on above; re-read next poll */
			}
			in.radio = radio[i];
			in.owned = self[i].owned;
			in.bound = ant_bridge_channel_source(ch) != RADIANT_BINDING_NONE;
			in.open_pinned = self[i].open_pinned;
			in.open_discover = self[i].open_discover;
			in.window_open = win;
			in.identity_matches = !(in.bound && in.owned &&
						radio[i] == RADIANT_SELF_RADIO_TRACKING) ||
					      tracking_bound_device(ch);
			if (in.bound && in.owned && radio[i] == RADIANT_SELF_RADIO_TRACKING &&
			    !in.identity_matches) {
				LOG_WRN("channel %u is tracking a device other than the "
					"one pinned to it - re-pinning", ch);
			}
			act(i, radiant_self_decide(&in), booting);
		}

#ifdef CONFIG_ANT_DONGLE_RD_LINK
		/* The linked RD channel, after the self channels' binds and
		 * releases this poll: it follows a heart-rate binding. */
		rd_link_poll(now, gen);
#endif

		booting = false;
#if defined(CONFIG_ANT_DONGLE_ECOMP_CONTROL)
		/* The same 1 s, polling the components' links every 125 ms
		 * (act_ctrl.h), and the bike lights inside it. */
		act_ctrl_idle(1000u);
#elif defined(CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL)
		/* The same 1 s, polling a bike light command every 125 ms while
		 * one is in flight (light_ctrl.h). */
		light_ctrl_idle(1000u);
#else
		k_sleep(K_SECONDS(1));
#endif
	}
}

/* 1536 measured with 1176 B unused before the binding store; a bind and an
 * eviction now also make a settings write (ZMS) on this thread. */
#if defined(CONFIG_ANT_DONGLE_ECOMP_CONTROL)
/* A component pairing's X25519 and the controller's AES on this thread. */
#define SELF_STACK_SIZE 4096
#elif defined(CONFIG_ANT_DONGLE_BINDING_STORE)
#define SELF_STACK_SIZE 2048
#else
#define SELF_STACK_SIZE 1536
#endif

/*
 * Priority below the ANT host thread for the same reason bridge_pump.c's is:
 * nothing here is time-critical, and a once-a-second status poll must never be
 * in a position to delay a receive window.
 */
K_THREAD_DEFINE(self_channels_tid, SELF_STACK_SIZE, self_thread_fn, NULL, NULL,
		NULL, RADIANT_ANT_HOST_THREAD_PRIORITY + 2, 0,
		CONFIG_ANT_DONGLE_SELF_CHANNELS_DELAY_S * 1000);
