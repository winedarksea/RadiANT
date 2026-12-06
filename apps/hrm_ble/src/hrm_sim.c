/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * CONFIG_HRM_SENSOR_SIMULATED: the reference implementation of
 * src/hrm_sensor.h's seam, and the bench instrument this application started
 * as.
 *
 * A DK has no electrodes. This produces beats at a fixed rate so that page
 * 0x00's event count and event time - the fields that actually survive a lost
 * packet - advance the way a real strap's do. A node that merely set a computed
 * bpm would be exercising the one field that does not matter.
 *
 * IT IS A BEAT GENERATOR, NOT A RATE SETTING, and it reports through exactly
 * the same two calls a real driver uses. That is what makes it a reference
 * rather than a special case: if the simulator needed a private path into
 * radiant_profile_hr, the seam would not be carrying its own weight.
 *
 * The schedule itself is NOT here. It is a pure function in hrm_sim_sched.c so
 * that a test can drive it; this file is only the kernel plumbing around it.
 *
 * ONE WAKE PER BEAT. The work item used to run every 100 ms and ask the
 * schedule whether a beat was due, which quantised every beat to that tick and
 * woke the CPU ten times a second for 1.2 beats. It now sleeps until the next
 * beat is due: each run advances the schedule by the uptime actually elapsed
 * (not by a count of requested delays, so a late workqueue cannot make the
 * average rate drift) and asks for the remaining interval. The accumulate-
 * don't-re-anchor rule in hrm_sim_sched.c still holds; the "tick" is simply
 * the real elapsed time.
 *
 * SKIN CONTACT, for the bench (M1: "the contact bit toggling with the sim's
 * contact control"). The simulator declares contact SUPPORT, and its contact
 * STATUS is toggled by button 0 (CONFIG_HRM_SENSOR_SIM_CONTACT_BUTTON) and/or
 * a timed pattern (CONFIG_HRM_SENSOR_SIM_CONTACT_TOGGLE_S). Without contact it
 * does what a strap off the chest does: no beats, no rate, and
 * hrm_sensor_report_contact(false) - and it stops waking at all until contact
 * returns. With contact back it re-anchors the beat schedule and, from
 * SIM_REGAIN_MS later, beats and reports the rate again.
 *
 * OFF-BODY STANDBY (CONFIG_HRM_OFF_BODY_STANDBY). suspend stops the beat work
 * item and resume restarts it. Contact detection - the button and the timed
 * toggle - is independent of the beat work item and keeps running, which is
 * what the seam asks of a suspended source.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/init.h>
#if defined(CONFIG_HRM_SENSOR_SIM_CONTACT_BUTTON)
#include <zephyr/drivers/gpio.h>
#include <hal/nrf_gpio.h>
#endif

#include "hrm_sensor.h"
#include "hrm_sim_sched.h"

LOG_MODULE_DECLARE(hrm, CONFIG_HRM_LOG_LEVEL);

/*
 * The first beat after contact returns comes this long after the regain, not
 * in the same run: the regain and the first beat then reach the node's worker
 * in separate passes, so the first beat is never mistaken for one that landed
 * among a loss. (It was "the next 100 ms tick" when the work item ticked.)
 */
#define SIM_REGAIN_MS 100u

static struct hrm_sim_sched sched;

/* Uptime of the last beat-work run; workqueue only. */
static uint32_t last_run_ms;

/* Whether the last beat-work run had contact; workqueue only. */
static bool had_contact = true;

/* Simulated skin contact: 1 detected, 0 lost. Written by the button ISR and
 * the timed pattern, read by the beat work item. */
static atomic_t sim_contact = ATOMIC_INIT(1);

/* Off-body standby: the beat work item must not run. */
static atomic_t sim_suspended;

static void sim_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(sim_work, sim_work_fn);

#if defined(CONFIG_HRM_SENSOR_SIM_CONTACT_BUTTON) || CONFIG_HRM_SENSOR_SIM_CONTACT_TOGGLE_S > 0
/*
 * Flip contact and report it, as ONE step. Two controls (the button's settle
 * work and the timed pattern) can toggle - today both on the system
 * workqueue, but nothing in this file should depend on that; without the lock, A flips, B
 * flips and reports, then A reports its stale value, and the node is left
 * believing the opposite of sim_contact for good. The spinlock makes flip and
 * report atomic; hrm_sensor_report_contact() is ISR-safe and short (atomics
 * and k_work_submit()), so it may run under it.
 *
 * The beat work item no longer polls for contact, so a toggle also wakes it:
 * at once, to stop beating on a loss or to re-anchor on a regain. Not while
 * suspended - resume does that.
 */
static struct k_spinlock contact_lock;

static void sim_contact_toggle(void)
{
	k_spinlock_key_t key = k_spin_lock(&contact_lock);
	bool detected = (atomic_xor(&sim_contact, 1) & 1) == 0;

	hrm_sensor_report_contact(detected);
	k_spin_unlock(&contact_lock, key);

	if (!atomic_get(&sim_suspended)) {
		(void)k_work_reschedule(&sim_work, K_NO_WAIT);
	}
}
#endif

#if CONFIG_HRM_SENSOR_SIM_CONTACT_TOGGLE_S > 0
/* The timed pattern: its own work item, so it keeps toggling while the beat
 * work item is idle (no contact) or suspended (standby). */
static void toggle_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(toggle_work, toggle_work_fn);

static void toggle_work_fn(struct k_work *w)
{
	ARG_UNUSED(w);

	sim_contact_toggle();
	(void)k_work_schedule(&toggle_work,
			      K_SECONDS(CONFIG_HRM_SENSOR_SIM_CONTACT_TOGGLE_S));
}
#endif

#if defined(CONFIG_HRM_SENSOR_SIM_CONTACT_BUTTON)
static const struct gpio_dt_spec contact_button = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);
static struct gpio_callback contact_button_cb;

/*
 * Debounce by settling: every edge, press or release, (re)schedules one
 * delayed sample CONTACT_BUTTON_QUIET_MS later, so the sample is taken only
 * once the pin has been quiet that long. The sample is compared with the last
 * STABLE level, and only an inactive -> active transition toggles contact.
 * Sampling at the first edge instead (the earlier version) could read a
 * bounce: a lost press, or a toggle on release.
 */
#define CONTACT_BUTTON_QUIET_MS 50u

static bool contact_button_stable; /* last settled level; workqueue only */

/*
 * How the driver detects the button's edges, read back after configuring it:
 * the pin's SENSE field. 0 = a GPIOTE IN channel took the pin (it holds the
 * 16 MHz clock while armed - not for a battery build); 2/3 = PORT/SENSE
 * (sw0 is in the port's sense-edge-mask: boards/sense_wake_<board>.overlay).
 * Non-static so scripts/jlink_peek.ps1 -ExtraSymbol hrm_sim_sw0_sense can
 * read it over SWD on a build with no console.
 */
uint32_t hrm_sim_sw0_sense;

static void contact_button_settled(struct k_work *w)
{
	bool level = gpio_pin_get_dt(&contact_button) > 0;

	ARG_UNUSED(w);

	if (level && !contact_button_stable) {
		sim_contact_toggle();
	}
	contact_button_stable = level;
}

static K_WORK_DELAYABLE_DEFINE(contact_button_work, contact_button_settled);

/* Interrupt context, both edges: push the sample back. ISR-safe. */
static void contact_button_isr(const struct device *port, struct gpio_callback *cb,
			       gpio_port_pins_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	(void)k_work_reschedule(&contact_button_work, K_MSEC(CONTACT_BUTTON_QUIET_MS));
}

static int contact_button_init(void)
{
	int err;

	if (!gpio_is_ready_dt(&contact_button)) {
		return -ENODEV;
	}
	err = gpio_pin_configure_dt(&contact_button, GPIO_INPUT);
	if (err != 0) {
		return err;
	}
	contact_button_stable = gpio_pin_get_dt(&contact_button) > 0;
	gpio_init_callback(&contact_button_cb, contact_button_isr, BIT(contact_button.pin));
	err = gpio_add_callback_dt(&contact_button, &contact_button_cb);
	if (err != 0) {
		return err;
	}
	/* Both edges, so a release re-arms the press. With sw0 in the
	 * sense-edge-mask the driver emulates them on SENSE (flipping its
	 * polarity at each edge) and the PORT event; otherwise each is a
	 * GPIOTE IN channel event. */
	err = gpio_pin_interrupt_configure_dt(&contact_button, GPIO_INT_EDGE_BOTH);
	if (err != 0) {
		return err;
	}
	hrm_sim_sw0_sense = (uint32_t)nrf_gpio_pin_sense_get(NRF_GPIO_PIN_MAP(
		DT_PROP(DT_GPIO_CTLR(DT_ALIAS(sw0), gpios), port), contact_button.pin));
	LOG_INF("hrm_sim: sw0 %s (SENSE=%u)",
		hrm_sim_sw0_sense != 0u ? "PORT/SENSE edge, low power"
					: "GPIOTE IN channel (add the sense_wake overlay "
					  "for a battery build)",
		(unsigned)hrm_sim_sw0_sense);
	return 0;
}
#endif /* CONFIG_HRM_SENSOR_SIM_CONTACT_BUTTON */

static void sim_work_fn(struct k_work *w)
{
	const uint32_t bpm = CONFIG_HRM_SENSOR_SIM_BPM;
	uint32_t now = k_uptime_get_32();
	uint32_t delay;

	ARG_UNUSED(w);

	if (atomic_get(&sim_suspended)) {
		return;
	}

	if (atomic_get(&sim_contact) == 0) {
		/* Off the chest: no beats and no rate, and no wake-ups either
		 * until a toggle reschedules this. The contact report has
		 * already invalidated the rate. */
		had_contact = false;
		return;
	}
	if (!had_contact) {
		/* Back on: a fresh schedule, whose first run beats (anchoring
		 * it) and reports the rate - SIM_REGAIN_MS from now, not in
		 * this run (see SIM_REGAIN_MS). */
		had_contact = true;
		sched = (struct hrm_sim_sched){ 0 };
		last_run_ms = now;
		(void)k_work_schedule(&sim_work, K_MSEC(SIM_REGAIN_MS));
		return;
	}

	/*
	 * Advance by the uptime elapsed since the last run. A run that comes
	 * early (a toggle's reschedule) only advances less; one that comes
	 * late advances more and the schedule's accumulate rule keeps the
	 * average. Wrap-safe: uint32 ms differences.
	 */
	if (hrm_sim_sched_tick(&sched, now - last_run_ms,
			       hrm_sim_sched_interval_ms(bpm)) != 0u) {
		/*
		 * hrm_sensor_now_1024() rather than a time carried out of the
		 * scheduler: the instant that goes on the air must be the real
		 * one, read in the context that is about to report it. The
		 * scheduler decides WHETHER a beat is due; the clock decides
		 * WHEN it happened.
		 *
		 * A real driver does better still - its AFE captured the edge -
		 * which is exactly why the seam takes an instant rather than
		 * calling this itself.
		 *
		 * The rate is reported with every beat, a repeat of the same
		 * value included: each report keeps it from going stale
		 * (CONFIG_HRM_BPM_STALE_MS).
		 */
		hrm_sensor_report_beat(hrm_sensor_now_1024());
		hrm_sensor_report_rate((uint8_t)bpm);
	}
	last_run_ms = now;

	/* Sleep until the next beat is due. The schedule keeps
	 * next_beat_ms > elapsed_ms after a beat; the guard is for an early
	 * run that found nothing due. */
	delay = (sched.next_beat_ms > sched.elapsed_ms) ?
		(sched.next_beat_ms - sched.elapsed_ms) : 1u;
	(void)k_work_schedule(&sim_work, K_MSEC(delay));
}

static int sim_start(const struct hrm_sensor *sensor)
{
	ARG_UNUSED(sensor);

	/* Report the rate before the first beat so that the very first page the
	 * ANT+ master stages - which is built before the channel opens, because
	 * a master transmits the instant it does - already carries byte 7. */
	hrm_sensor_report_rate((uint8_t)CONFIG_HRM_SENSOR_SIM_BPM);
	hrm_sensor_report_contact(true);

#if defined(CONFIG_HRM_SENSOR_SIM_CONTACT_BUTTON)
	{
		int err = contact_button_init();

		if (err != 0) {
			LOG_WRN("hrm_sim: contact button: %d (contact stays on)", err);
		} else {
			LOG_INF("hrm_sim: button 0 toggles skin contact");
		}
	}
#endif
#if CONFIG_HRM_SENSOR_SIM_CONTACT_TOGGLE_S > 0
	LOG_INF("hrm_sim: skin contact toggles every %u s",
		(unsigned)CONFIG_HRM_SENSOR_SIM_CONTACT_TOGGLE_S);
	(void)k_work_schedule(&toggle_work,
			      K_SECONDS(CONFIG_HRM_SENSOR_SIM_CONTACT_TOGGLE_S));
#endif

	last_run_ms = k_uptime_get_32();
	(void)k_work_schedule(&sim_work, K_NO_WAIT);
	return 0;
}

static int sim_stop(const struct hrm_sensor *sensor)
{
	ARG_UNUSED(sensor);
	(void)k_work_cancel_delayable(&sim_work);
#if CONFIG_HRM_SENSOR_SIM_CONTACT_TOGGLE_S > 0
	(void)k_work_cancel_delayable(&toggle_work);
#endif
	return 0;
}

/* Off-body standby: stop beating; contact detection is untouched. Both run on
 * the system workqueue, as the beat work item does. */
static void sim_suspend(const struct hrm_sensor *sensor)
{
	ARG_UNUSED(sensor);
	(void)atomic_set(&sim_suspended, 1);
	(void)k_work_cancel_delayable(&sim_work);
}

static void sim_resume(const struct hrm_sensor *sensor)
{
	ARG_UNUSED(sensor);
	/* Through the regain path: a fresh schedule, the first beat
	 * SIM_REGAIN_MS later. */
	had_contact = false;
	(void)atomic_set(&sim_suspended, 0);
	(void)k_work_reschedule(&sim_work, K_NO_WAIT);
}

static const struct hrm_sensor_api sim_api = {
	.start = sim_start,
	.stop = sim_stop,
	/* No poll: contact is driven by the button ISR and the timed toggle,
	 * and there is no AGC to run. Leaving it NULL rather than supplying an
	 * empty function is deliberate - the seam documents poll as optional,
	 * and an application that only ever saw non-NULL ones would grow the
	 * assumption. */
	.suspend = sim_suspend,
	.resume = sim_resume,
};

static const struct hrm_sensor sim_sensor = {
	.name = "simulated",
	.api = &sim_api,
	/* Simulated contact is part of what the bench checks (the BLE
	 * Measurement's contact bits), so the simulator declares support. */
	.contact_supported = true,
};

static int sim_register(void)
{
	int err = hrm_sensor_register(&sim_sensor);

	if (err != 0) {
		LOG_ERR("hrm_sim: register: %d", err);
	}
	return 0;
}

/*
 * APPLICATION level, which runs before main(). Registration has to happen
 * before main()'s hrm_sensor_start(), and a SYS_INIT is how a real driver would
 * do it too - so the reference implementation uses the mechanism it is
 * recommending rather than a call main() makes on its behalf.
 */
SYS_INIT(sim_register, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
