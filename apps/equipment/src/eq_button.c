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
 * the other type, which its own replaces; one of its own type, or a grouping, that was
 * under way before the hold goes on, and so does one that began since. */
static bool began;
static uint8_t began_window;            /* CLOSED: a grouping, not a window */
static radiant_act_ms_t began_until;    /* that window's end, which names it */

static int pair_start(void)
{
	struct eq_glue *g;
	int rc;

	began = false;
	if (eq_kind.button != NULL) {
		rc = eq_kind.button(true);
		if (rc == -EALREADY) {
			return 0;
		}
	} else {
		g = eq_lock();
		if (g->core.window == RADIANT_ACT_WINDOW_REMOTE) {
			eq_unlock();
			return 0;
		}
		rc = radiant_act_open_window(&g->core, eq_now(), RADIANT_ACT_WINDOW_REMOTE,
					     RADIANT_ACT_LOCAL);
		eq_unlock();
		eq_kick();
	}
	if (rc == 0) {
		g = eq_lock();
		began = true;
		began_window = g->core.window;
		began_until = g->core.window_until;
		eq_unlock();
	}
	return rc;
}

static void pair_stop(void)
{
	struct eq_glue *g;

	if (!began) {
		return;
	}
	began = false;
	g = eq_lock();
	if (began_window != RADIANT_ACT_WINDOW_CLOSED &&
	    (g->core.window != began_window || g->core.window_until != began_until)) {
		eq_unlock();
		return;
	}
	if (eq_kind.button == NULL) {
		radiant_act_close_window(&g->core, eq_now());
	}
	eq_unlock();
	if (eq_kind.button != NULL) {
		(void)eq_kind.button(false);
	}
	eq_kick();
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

static void button_fn(struct k_work *w)
{
	int64_t now = k_uptime_get();

	ARG_UNUSED(w);
	switch (eq_hold_step(&hold, now, gpio_pin_get_dt(&button) > 0)) {
	case EQ_HOLD_PAIR:
		if (pair_start() != 0) {
			show(EQ_LIGHT_FAILED);
		}
		break;
	case EQ_HOLD_WARN:
		pair_stop();
		show(EQ_LIGHT_WARN);
		LOG_WRN("button: let go, or every pairing is removed in 3 s");
		break;
	case EQ_HOLD_LET_GO:
		show(EQ_LIGHT_OFF);
		LOG_INF("button: let go, nothing removed");
		break;
	case EQ_HOLD_RESET:
		(void)eq_reset_run(false);      /* shows how it went */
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

	eq_hold_init(&hold);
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
