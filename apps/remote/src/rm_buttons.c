/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_buttons.c - see rm_buttons.h.
 *
 * Provenance: this project's own specification (docs/radiant-dual-radio.md 5.5).
 */
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include "rm_buttons.h"

LOG_MODULE_DECLARE(remote, CONFIG_REMOTE_LOG_LEVEL);

#define DEBOUNCE_MS 15
#define LOOK_MS     25

#define SW_SPEC(n) GPIO_DT_SPEC_GET_OR(DT_ALIAS(sw##n), gpios, {0})

static const struct gpio_dt_spec buttons[RM_BUTTONS_MAX] = {
	SW_SPEC(0), SW_SPEC(1), SW_SPEC(2), SW_SPEC(3),
};
static struct gpio_callback button_cb[RM_BUTTONS_MAX];
static struct k_work_delayable button_work[RM_BUTTONS_MAX];

/* The system work queue only. */
static struct rm_btn btn;

#if defined(CONFIG_REMOTE_BUTTON_PAIR)
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET_OR(DT_ALIAS(led0), gpios, {0});
static enum eq_light shown;
static int64_t shown_t;

static atomic_t paired;
static atomic_t pairing;
static atomic_t to_show;        /* an enum eq_light, or 0 */

static void look_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(look_work, look_fn);

static void look_soon(void)
{
	(void)k_work_reschedule(&look_work, K_NO_WAIT);
}

static void show(enum eq_light l)
{
	shown = l;
	shown_t = k_uptime_get();
}

static void light(void)
{
	enum eq_light next = (enum eq_light)atomic_set(&to_show, EQ_LIGHT_OFF);
	bool over;
	bool on;

	/* the warning goes on until it is let go, or everything goes */
	if (next != EQ_LIGHT_OFF && (shown != EQ_LIGHT_WARN || next == EQ_LIGHT_CLEARED)) {
		show(next);
	}
	if (shown == EQ_LIGHT_OFF && atomic_get(&pairing) != 0) {
		show(EQ_LIGHT_REMOTE);
	} else if (shown == EQ_LIGHT_REMOTE && atomic_get(&pairing) == 0) {
		show(EQ_LIGHT_OFF);
	}
	on = eq_light_on(shown, k_uptime_get() - shown_t, &over);
	if (over) {
		show(EQ_LIGHT_OFF);
	}
	if (led.port != NULL) {
		(void)gpio_pin_set_dt(&led, on ? 1 : 0);
	}
}

static void act(enum rm_btn_do what)
{
	if (what == RM_BTN_NOTHING) {
		return;
	}
	if (what == RM_BTN_WARN) {
		show(EQ_LIGHT_WARN);
		LOG_WRN("buttons: let go, or the pairing is forgotten in %d s",
			(RM_BTN_FORGET_MS - RM_BTN_WARN_MS) / 1000);
	} else if (what == RM_BTN_LET_GO) {
		show(EQ_LIGHT_OFF);
		LOG_INF("buttons: let go, nothing forgotten");
	}
	rm_button_do(what);
}

static void log_gap(void)
{
	if (btn.hold.gap_ms != 0u) {
		LOG_INF("buttons: nobody looked for %u ms, the hold counts again",
			btn.hold.gap_ms);
		btn.hold.gap_ms = 0u;
	}
}

static void look_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	act(rm_btn_look(&btn, k_uptime_get()));
	log_gap();
	light();
	if (rm_btn_looks(&btn) || (led.port != NULL && shown != EQ_LIGHT_OFF)) {
		(void)k_work_reschedule(&look_work, K_MSEC(LOOK_MS));
	}
}

void rm_buttons_state(bool is_paired, bool is_pairing)
{
	(void)atomic_set(&paired, is_paired);
	if ((atomic_set(&pairing, is_pairing) != 0) != is_pairing) {
		look_soon();
	}
}

void rm_buttons_show(enum eq_light l)
{
	(void)atomic_set(&to_show, l);
	look_soon();
}
#endif

static void log_edge(uint8_t i, int64_t now, bool down)
{
	static int64_t down_t[RM_BUTTONS_MAX];

	if (down == btn.level[i]) {
		return;                 /* a bounce */
	}
	if (down) {
		down_t[i] = now;
		LOG_INF("button %u: down", i);
	} else {
		LOG_INF("button %u: up after %d ms", i, (int)(now - down_t[i]));
	}
}

static void button_settle(struct k_work *w)
{
	int64_t now = k_uptime_get();
	struct k_work_delayable *d = k_work_delayable_from_work(w);
	uint8_t i = (uint8_t)(d - button_work);
	bool down = gpio_pin_get_dt(&buttons[i]) > 0;

	log_edge(i, now, down);
#if defined(CONFIG_REMOTE_BUTTON_PAIR)
	act(rm_btn_edge(&btn, now, i, down, atomic_get(&paired) != 0));
	log_gap();
	look_soon();
#else
	(void)rm_btn_edge(&btn, now, i, down, false);
#endif
}

static void button_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	uint8_t i = (uint8_t)(cb - button_cb);

	ARG_UNUSED(dev);
	ARG_UNUSED(pins);
	(void)k_work_reschedule(&button_work[i], K_MSEC(DEBOUNCE_MS));
}

void rm_buttons_start(void)
{
	bool down[RM_BUTTONS_MAX] = { false };
	uint8_t n = 0u;

#if defined(CONFIG_REMOTE_BUTTON_PAIR)
	if (led.port != NULL && gpio_is_ready_dt(&led)) {
		(void)gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
	}
#endif
	while (n < MIN(CONFIG_REMOTE_BUTTONS, RM_BUTTONS_MAX) && buttons[n].port != NULL &&
	       gpio_is_ready_dt(&buttons[n]) &&
	       gpio_pin_configure_dt(&buttons[n], GPIO_INPUT) == 0) {
		down[n] = gpio_pin_get_dt(&buttons[n]) > 0;
		n++;
	}
	rm_btn_init(&btn, n, IS_ENABLED(CONFIG_REMOTE_BUTTON_PAIR), down, rm_post_input);
	for (uint8_t i = 0; i < n; i++) {
		k_work_init_delayable(&button_work[i], button_settle);
		gpio_init_callback(&button_cb[i], button_isr, BIT(buttons[i].pin));
		if (gpio_add_callback(buttons[i].port, &button_cb[i]) == 0) {
			(void)gpio_pin_interrupt_configure_dt(&buttons[i], GPIO_INT_EDGE_BOTH);
		}
	}
#if defined(CONFIG_REMOTE_BUTTON_PAIR)
	look_soon();
#endif
}
