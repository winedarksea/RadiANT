/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_button.c - the component's one button (alias sw0) and its light (alias
 * led0, if the board has one): eq_hold.h on a board (CONFIG_EQUIPMENT_BUTTON).
 *
 * Provenance: this project's own specification (docs/radiant-dual-radio.md 5.5).
 *
 * One work item on the system work queue looks at the button every
 * EQ_BUTTON_LOOK_MS while it is down or something is shown, and at every edge;
 * otherwise twice a second, for a window that the shell or an app opened. An
 * action that blocks the queue makes a gap, which starts the time again
 * (EQ_HOLD_GAP_MS).
 */
#include <errno.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "eq_app.h"
#include "eq_hold.h"
#include "eq_kind.h"

LOG_MODULE_DECLARE(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);

#define EQ_BUTTON_LOOK_MS 25
#define EQ_BUTTON_IDLE_MS 500

static const struct gpio_dt_spec button = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET_OR(DT_ALIAS(led0), gpios, {0});

/* The system work queue only. */
static struct eq_hold hold;
static enum eq_light shown;
static int64_t shown_t;
static bool started;

static void button_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(button_work, button_fn);

static void show(enum eq_light l)
{
	if (l != shown) {
		shown = l;
		shown_t = k_uptime_get();
	}
}

void eq_button_show_reset(int rc)
{
	show(EQ_LIGHT_OFF);             /* from its start, also twice in a row */
	show(rc == 0 ? EQ_LIGHT_CLEARED : EQ_LIGHT_FAILED);
	if (started) {
		(void)k_work_reschedule(&button_work, K_NO_WAIT);
	}
}

/* What the pairing shows when nothing else is. */
static enum eq_light pairing_light(void)
{
	uint8_t window;

	if (eq_kind.pairing != NULL && eq_kind.pairing()) {
		return EQ_LIGHT_APP;
	}
	window = eq_lock()->core.window;
	eq_unlock();
	return window == RADIANT_ACT_WINDOW_REMOTE ? EQ_LIGHT_REMOTE
	       : window == RADIANT_ACT_WINDOW_APP  ? EQ_LIGHT_APP
						   : EQ_LIGHT_OFF;
}

/* What this hold began, and what the 7 s end. The button wins over an open window of
 * the other type and over a grouping, which its own window replaces; a window for a
 * remote that was open before the hold goes on, and so does one opened since. */
static bool began;
static radiant_act_ms_t began_until;    /* that window's end, which names it */

static void window_close(void)
{
	struct eq_glue *g = eq_lock();

	radiant_act_close_window(&g->core, eq_now());
	eq_unlock();
	eq_kick();
}

/* A grouping runs that no window of the core stands for. */
static bool second_runs(void)
{
	return eq_kind.second != NULL && eq_kind.pairing != NULL && eq_kind.pairing();
}

/* 3 s: the window for a remote, in every kind (owner ruling 118). */
static int pair_start(void)
{
	struct eq_glue *g = eq_lock();
	int rc = 0;

	began = false;
	if (g->core.window != RADIANT_ACT_WINDOW_REMOTE) {
		rc = radiant_act_open_window(&g->core, eq_now(), RADIANT_ACT_WINDOW_REMOTE,
					     RADIANT_ACT_LOCAL);
		began = rc == 0;
		began_until = g->core.window_until;
	}
	eq_unlock();
	if (began) {
		eq_kick();
	}
	if (rc == 0 && second_runs()) {
		(void)eq_kind.second(false);
	}
	return rc;
}

static void pair_stop(void)
{
	struct eq_glue *g;
	bool ours;

	if (!began) {
		return;
	}
	began = false;
	g = eq_lock();
	ours = g->core.window == RADIANT_ACT_WINDOW_REMOTE &&
	       g->core.window_until == began_until;
	eq_unlock();
	if (ours) {
		window_close();
	}
}

/* A short press (5.5): from the window for a remote to the second one, from that to
 * none. With nothing open it does nothing, so a knock never opens a window. */
static int next_window(void)
{
	struct eq_glue *g;
	uint8_t window;
	int rc;

	if (second_runs()) {
		return eq_kind.second(false);
	}
	g = eq_lock();
	window = g->core.window;
	if (window == RADIANT_ACT_WINDOW_REMOTE && eq_kind.second == NULL) {
		rc = radiant_act_open_window(&g->core, eq_now(), RADIANT_ACT_WINDOW_APP,
					     RADIANT_ACT_LOCAL);
		eq_unlock();
		eq_kick();
		return rc;
	}
	eq_unlock();
	if (window == RADIANT_ACT_WINDOW_REMOTE) {
		return eq_kind.second(true);    /* its own replaces this window */
	}
	if (window == RADIANT_ACT_WINDOW_APP) {
		if (eq_kind.second != NULL) {
			return eq_kind.second(false);
		}
		window_close();
	}
	return 0;
}

static void light(int64_t now)
{
	bool over;
	bool on;

	if (shown != EQ_LIGHT_WARN && shown != EQ_LIGHT_CLEARED && shown != EQ_LIGHT_FAILED) {
		show(pairing_light());
	}
	on = eq_light_on(shown, now - shown_t, &over);
	if (over) {
		show(EQ_LIGHT_OFF);
	}
	if (led.port != NULL) {
		(void)gpio_pin_set_dt(&led, on ? 1 : 0);
	}
}

/* What the looks saw, for a bench: a hold that did nothing was let go early, was no
 * press, or had a gap. */
static void log_look(int64_t now, bool down)
{
	static bool was;
	static int64_t down_t;

	if (down && !was) {
		down_t = now;
		LOG_INF("button: down");
	} else if (!down && was) {
		LOG_INF("button: up after %d ms", (int)(now - down_t));
	}
	was = down;
	if (hold.gap_ms != 0u) {
		LOG_INF("button: nobody looked for %u ms, the hold counts again", hold.gap_ms);
		hold.gap_ms = 0u;
	}
}

static void button_fn(struct k_work *w)
{
	int64_t now = k_uptime_get();
	bool down = gpio_pin_get_dt(&button) > 0;
	enum eq_hold_do what = eq_hold_step(&hold, now, down);

	ARG_UNUSED(w);
	log_look(now, down);
	switch (what) {
	case EQ_HOLD_PAIR:
		if (pair_start() != 0) {
			show(EQ_LIGHT_FAILED);
		}
		break;
	case EQ_HOLD_WARN:
		pair_stop();
		show(EQ_LIGHT_WARN);
		LOG_WRN("button: let go, or every pairing is removed in %d s",
			(EQ_HOLD_RESET_MS - EQ_HOLD_WARN_MS) / 1000);
		break;
	case EQ_HOLD_LET_GO:
		show(EQ_LIGHT_OFF);
		LOG_INF("button: let go, nothing removed");
		break;
	case EQ_HOLD_RESET:
		(void)eq_reset_run(false);      /* shows how it went */
		break;
	case EQ_HOLD_PRESS:
		if (next_window() != 0) {
			show(EQ_LIGHT_FAILED);
		}
		break;
	default:
		break;
	}
	light(k_uptime_get());
	(void)k_work_reschedule(&button_work,
				K_MSEC(hold.down || shown != EQ_LIGHT_OFF
					       ? EQ_BUTTON_LOOK_MS
					       : EQ_BUTTON_IDLE_MS));
}

static void button_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	(void)k_work_reschedule(&button_work, K_NO_WAIT);
}

void eq_button_start(void)
{
	static struct gpio_callback cb;

	eq_hold_init(&hold, EQ_HOLD_TIMES_COMPONENT);
	if (led.port != NULL && gpio_is_ready_dt(&led)) {
		(void)gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
	}
	if (!gpio_is_ready_dt(&button) || gpio_pin_configure_dt(&button, GPIO_INPUT) != 0) {
		LOG_ERR("button: not ready, only the shell pairs and resets");
		return;
	}
	gpio_init_callback(&cb, button_isr, BIT(button.pin));
	if (gpio_add_callback(button.port, &cb) == 0) {
		(void)gpio_pin_interrupt_configure_dt(&button, GPIO_INT_EDGE_BOTH);
	}
	started = true;
	(void)k_work_reschedule(&button_work, K_NO_WAIT);
}
