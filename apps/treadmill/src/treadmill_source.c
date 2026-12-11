/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The seam's plumbing: registration, the control path, and the one hop from
 * "an ISR saw a stride" to "the workqueue may touch a profile".
 *
 * Read src/treadmill_source.h first. The invariant this file is responsible
 * for is the same one apps/hrm_ble/src/hrm_sensor.c holds: NOTHING in the
 * report_* path touches a profile module, treadmill_state, the BLE stack, or
 * any kernel object that can block. One atomic store, one k_work_submit(),
 * return.
 *
 * The control path is the other direction and has the opposite rule: it is
 * called on the system workqueue, from treadmill_cmd.c only and behind the
 * motion rule, and it calls straight into the source, because moving an
 * actuator is exactly the kind of work that may block and the caller is
 * already somewhere it can.
 */

#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "treadmill_source.h"
#include "treadmill_source_ctrl.h"
#include "treadmill_state.h"

LOG_MODULE_DECLARE(treadmill, CONFIG_TREADMILL_LOG_LEVEL);

static const struct treadmill_source *registered;

/*
 * ── The lock-free report words ─────────────────────────────────────────────
 *
 * Four independent atomics rather than one packed word, and the difference
 * from hrm_sensor.c's single {seq, event_time} record is worth stating.
 *
 * There, the sequence number and the instant HAD to be consistent with each
 * other: a beat is an edge and its time is what the page carries. Here the
 * quantities are independent - a speed reading and an incline reading and a
 * stride count have no relationship that a torn read could violate. Each is a
 * level (or a counter) that the handler samples; the newest value wins and no
 * pairing is lost.
 *
 * The STRIDE counter is the one that must not be sampled destructively. It is
 * a free-running 16-bit count and the handler takes a modular difference, so a
 * burst that lands between submissions still accounts for every stride - the
 * same argument hrm_sensor.c makes about beats, and the reason the count is
 * what a receiver differences rather than the cadence.
 *
 * SINGLE PRODUCER. Exactly one source registers, so exactly one context calls
 * the report functions, so `producer_strides` needs no protection. That is
 * what treadmill_source_register()'s -EEXIST exists to keep true.
 */
static atomic_t reported_speed_mm_s;
static atomic_t reported_incline_centi;
static atomic_t reported_cadence_16;
static atomic_t reported_state = ATOMIC_INIT(TREADMILL_STATE_READY);
static atomic_t stride_count;
static uint16_t producer_strides;

/* The calorie inputs. The profile is two words, so it is published under a
 * sequence count (odd while the single producer writes): a reader that sees
 * the count move retries rather than pairing one report's mass with another's
 * age. The rate is one word plus a report count. */
static atomic_t reported_profile_mh;   /* mass_10g | height_mm << 16 */
static atomic_t reported_profile_as;   /* age_y | sex << 8 */
static atomic_t profile_seq;
static atomic_t reported_energy_mw;
static atomic_t energy_seq;
static atomic_t reported_gait = ATOMIC_INIT(TREADMILL_GAIT_AUTO);

static void report_work_fn(struct k_work *w);
static K_WORK_DEFINE(report_work, report_work_fn);

/* EVENTS, unlike levels, must not coalesce: two button presses are two
 * presses. A message queue is ISR-safe with K_NO_WAIT and keeps them in
 * order; its own work item drains it on the system workqueue. */
#define EVENT_QUEUE_DEPTH 8
K_MSGQ_DEFINE(event_q, sizeof(uint8_t), EVENT_QUEUE_DEPTH, 1);
static atomic_t events_dropped;

/*
 * THE SAFETY KEY DOES NOT RIDE THE QUEUE. A full queue may drop a button
 * press; it must never drop a key pull. So the key is a LEVEL (unknown, in,
 * out) plus a count of pulls, both set directly by report_event() and read by
 * the handler: a pull is delivered even if the key went back in before the
 * handler ran, and the level is delivered whatever happened to the queue.
 */
#define KEY_LEVEL_UNKNOWN 0
#define KEY_LEVEL_IN      1
#define KEY_LEVEL_OUT     2
static atomic_t key_level = ATOMIC_INIT(KEY_LEVEL_UNKNOWN);
static atomic_t key_out_count;
/* Set by treadmill_source_key_resync(): deliver the level again. */
static atomic_t key_resync;

static void event_work_fn(struct k_work *w);
static K_WORK_DEFINE(event_work, event_work_fn);

int treadmill_source_register(const struct treadmill_source *src)
{
	if (src == NULL || src->api == NULL || src->api->start == NULL) {
		return -EINVAL;
	}

	if (registered != NULL) {
		/*
		 * Error level, not warning. Two sources both reporting would
		 * break the single-producer rule above, and the resulting node
		 * would report the interleaving of two belts as one. There is
		 * no safe way to pick, so the first registration keeps the seam
		 * and this is loud.
		 */
		LOG_ERR("treadmill_source: '%s' refused, '%s' is already "
			"registered",
			src->name ? src->name : "(unnamed)",
			registered->name ? registered->name : "(unnamed)");
		return -EEXIST;
	}

	registered = src;
	return 0;
}

const char *treadmill_source_name(void)
{
	return (registered == NULL) ? NULL : registered->name;
}

int treadmill_source_start(void)
{
	if (registered == NULL) {
		/*
		 * The CONFIG_TREADMILL_SOURCE_CUSTOM failure, spelled out where
		 * an integrator will actually meet it. Deliberately not a
		 * fallback to the simulator: a machine quietly reporting a
		 * simulated runner while somebody stands on it is invisible
		 * from the receiving end, and one reporting nothing is not.
		 */
		LOG_ERR("treadmill_source: nothing registered - the node will "
			"report a stopped belt forever. Under "
			"CONFIG_TREADMILL_SOURCE_CUSTOM your driver must call "
			"treadmill_source_register() before this point.");
		return -ENODEV;
	}

	return registered->api->start(registered);
}

int treadmill_source_stop(void)
{
	if (registered == NULL) {
		return -ENODEV;
	}
	if (registered->api->stop == NULL) {
		return 0;
	}
	return registered->api->stop(registered);
}

void treadmill_source_poll(void)
{
	if (registered != NULL && registered->api->poll != NULL) {
		registered->api->poll(registered);
	}
}

int treadmill_source_set_incline(int32_t centi_pct)
{
	if (registered == NULL) {
		return -ENODEV;
	}
	if (registered->api->set_incline == NULL) {
		/* A source that did not implement the entry point is a machine
		 * with a fixed deck, which is -ENOTSUP and not an error: see
		 * the api's own contract for what each radio must then say. */
		return -ENOTSUP;
	}
	return registered->api->set_incline(registered, centi_pct);
}

int treadmill_source_set_speed(uint32_t mm_s)
{
	if (registered == NULL) {
		return -ENODEV;
	}
	if (registered->api->set_speed == NULL) {
		return -ENOTSUP;
	}
	return registered->api->set_speed(registered, mm_s);
}

/* The workout hooks. Reached only from treadmill_cmd.c, behind the motion
 * rule (treadmill_source_ctrl.h). */
static int call_hook(int (*fn)(const struct treadmill_source *src))
{
	if (registered == NULL) {
		return -ENODEV;
	}
	if (fn == NULL) {
		return -ENOTSUP;
	}
	return fn(registered);
}

int treadmill_source_workout_start(void)
{
	return call_hook((registered != NULL) ? registered->api->workout_start : NULL);
}

int treadmill_source_workout_pause(void)
{
	if (registered != NULL && registered->api->workout_pause == NULL) {
		/* Pause is a mandatory FTMS op code and a stop: without the
		 * hook, the machine stops the belt instead. */
		return treadmill_source_set_speed(0u);
	}
	return call_hook((registered != NULL) ? registered->api->workout_pause : NULL);
}

int treadmill_source_workout_resume(void)
{
	return call_hook((registered != NULL) ? registered->api->workout_resume : NULL);
}

int treadmill_source_workout_stop(void)
{
	if (registered != NULL && registered->api->workout_stop == NULL) {
		/* A Stop must never be "not supported" on a machine that can be
		 * told a speed: fall back to speed 0. */
		return treadmill_source_set_speed(0u);
	}
	return call_hook((registered != NULL) ? registered->api->workout_stop : NULL);
}

bool treadmill_source_remote_motion_allowed(void)
{
	/* No source, or no answer: NO. See the api's remote_motion_allowed. */
	if (registered == NULL || registered->api->remote_motion_allowed == NULL) {
		return false;
	}
	return registered->api->remote_motion_allowed(registered);
}

void treadmill_source_get_caps(struct treadmill_source_caps *out)
{
	const struct treadmill_source_api *api =
		(registered != NULL) ? registered->api : NULL;

	*out = (struct treadmill_source_caps){ 0 };
	if (api == NULL) {
		return;
	}
	out->set_speed = (api->set_speed != NULL);
	out->set_incline = (api->set_incline != NULL);
	out->workout_start = (api->workout_start != NULL);
	out->workout_pause = (api->workout_pause != NULL);
	out->workout_resume = (api->workout_resume != NULL);
	out->workout_stop = (api->workout_stop != NULL);
	out->remote_motion_allowed = (api->remote_motion_allowed != NULL);
}

/* ── The report path ────────────────────────────────────────────────────── */

void treadmill_source_report_speed(uint32_t mm_s)
{
	atomic_set(&reported_speed_mm_s, (atomic_val_t)mm_s);
	k_work_submit(&report_work);
}

void treadmill_source_report_incline(int32_t centi_pct)
{
	atomic_set(&reported_incline_centi, (atomic_val_t)centi_pct);
	k_work_submit(&report_work);
}

void treadmill_source_report_cadence_16(uint32_t strides_min_16)
{
	atomic_set(&reported_cadence_16, (atomic_val_t)strides_min_16);
	k_work_submit(&report_work);
}

void treadmill_source_report_state(uint8_t fe_state)
{
	atomic_set(&reported_state, (atomic_val_t)fe_state);
	k_work_submit(&report_work);
}

void treadmill_source_report_user_profile(uint16_t mass_10g, uint16_t height_mm,
					  uint8_t age_y, uint8_t sex)
{
	(void)atomic_inc(&profile_seq); /* odd: writing */
	atomic_set(&reported_profile_mh,
		   (atomic_val_t)((uint32_t)mass_10g | ((uint32_t)height_mm << 16)));
	atomic_set(&reported_profile_as, (atomic_val_t)((uint32_t)age_y | ((uint32_t)sex << 8)));
	(void)atomic_inc(&profile_seq); /* even: done */
	k_work_submit(&report_work);
}

void treadmill_source_report_gait(uint8_t gait)
{
	atomic_set(&reported_gait, (atomic_val_t)gait);
	k_work_submit(&report_work);
}

void treadmill_source_report_energy_rate(uint32_t mw)
{
	atomic_set(&reported_energy_mw, (atomic_val_t)mw);
	(void)atomic_inc(&energy_seq);
	k_work_submit(&report_work);
}

void treadmill_source_report_stride(void)
{
	producer_strides++;
	atomic_set(&stride_count, (atomic_val_t)producer_strides);

	/* Limit-1 by construction: k_work is not delayable and re-submitting a
	 * pending item is a no-op, so a burst of strides cannot queue work
	 * unboundedly. The handler's modular difference is what makes a
	 * coalesced submission still account for every one of them. */
	k_work_submit(&report_work);
}

/*
 * The handler. Runs on the system workqueue - the context that already
 * existed - so the profile modules stay at two contexts however the source is
 * driven, including from an ISR.
 */
static void report_work_fn(struct k_work *w)
{
	/* Touched only here, on the system workqueue. */
	static uint16_t consumed_strides;

	uint16_t seq = (uint16_t)atomic_get(&stride_count);
	uint16_t strides;

	ARG_UNUSED(w);

	/* Modular difference: `seq - consumed_strides` in uint16_t arithmetic
	 * is the number of strides since the last pass whether or not either
	 * value wrapped, which is the only reason the counter can be 16 bits.
	 * At 90 strides/min the wrap is twelve hours away and it is still not
	 * an event when it comes. */
	strides = (uint16_t)(seq - consumed_strides);
	consumed_strides = seq;

	treadmill_node_deliver(strides);
}

int treadmill_source_report_event(enum treadmill_source_event evt)
{
	uint8_t e = (uint8_t)evt;

	if (evt == TREADMILL_EVT_SAFETY_KEY_OUT || evt == TREADMILL_EVT_SAFETY_KEY_IN) {
		/* Not droppable: a level and a counter, then a wake-up. */
		if (evt == TREADMILL_EVT_SAFETY_KEY_OUT) {
			atomic_set(&key_level, KEY_LEVEL_OUT);
			atomic_inc(&key_out_count);
		} else {
			atomic_set(&key_level, KEY_LEVEL_IN);
		}
		(void)k_work_submit(&event_work);
		return 0;
	}

	if (k_msgq_put(&event_q, &e, K_NO_WAIT) != 0) {
		/* Not LOG_*: this may be an ISR. Counted, and the handler
		 * reports the count on its next pass. */
		atomic_inc(&events_dropped);
		(void)k_work_submit(&event_work);
		return -ENOSPC;
	}
	(void)k_work_submit(&event_work);
	return 0;
}

static void event_work_fn(struct k_work *w)
{
	/* Touched only here, on the system workqueue. */
	static atomic_val_t consumed_outs;
	static atomic_val_t delivered_level = KEY_LEVEL_UNKNOWN;
	uint8_t e;
	atomic_val_t dropped = atomic_set(&events_dropped, 0);
	atomic_val_t outs = atomic_get(&key_out_count);
	atomic_val_t level = atomic_get(&key_level);

	ARG_UNUSED(w);

	/* The key first: safety before buttons. A pull that happened since the
	 * last pass is delivered even if the key is back in now, and then the
	 * level it is at. */
	if (atomic_cas(&key_resync, 1, 0)) {
		delivered_level = KEY_LEVEL_UNKNOWN;
	}
	if (outs != consumed_outs ||
	    (level == KEY_LEVEL_OUT && delivered_level != KEY_LEVEL_OUT)) {
		bool pulled = (outs != consumed_outs);
		unsigned int discarded = 0u;

		consumed_outs = outs;
		delivered_level = KEY_LEVEL_OUT;
		treadmill_node_event(TREADMILL_EVT_SAFETY_KEY_OUT);

		/*
		 * The key overtakes the queue, so a console Start or Stop that
		 * was queued BEFORE the pull would otherwise land after it -
		 * and after an IN delivered just below - and clear the latch
		 * with no console action after key-in. Console events queued
		 * before this pull are therefore discarded; the user presses
		 * again. Other events (the paused/resumed echoes, the pairing
		 * control) are still delivered, in order.
		 */
		if (pulled) {
			while (k_msgq_get(&event_q, &e, K_NO_WAIT) == 0) {
				if (e == TREADMILL_EVT_CONSOLE_START ||
				    e == TREADMILL_EVT_CONSOLE_STOP ||
				    e == TREADMILL_EVT_CONSOLE_PAUSE) {
					discarded++;
					continue;
				}
				treadmill_node_event((enum treadmill_source_event)e);
			}
			if (discarded != 0u) {
				LOG_WRN("treadmill_source: %u console event(s) queued before a "
					"safety-key pull discarded", discarded);
			}
		}
	}
	if (level == KEY_LEVEL_IN && delivered_level != KEY_LEVEL_IN) {
		delivered_level = KEY_LEVEL_IN;
		treadmill_node_event(TREADMILL_EVT_SAFETY_KEY_IN);
	}

	if (dropped != 0) {
		LOG_ERR("treadmill_source: %ld event(s) lost, the queue was full",
			(long)dropped);
	}
	while (k_msgq_get(&event_q, &e, K_NO_WAIT) == 0) {
		treadmill_node_event((enum treadmill_source_event)e);
	}
}

/* ---------------------------------------------------------------------------
 * Accessors for the levels, read by the application's deliver function. Not in
 * the public header: they exist so treadmill_node_deliver() can sample the
 * report words on the workqueue without every caller learning the atomics.
 * ---------------------------------------------------------------------------
 */

void treadmill_source_key_resync(void)
{
	/* A key report made before the session existed was delivered into a
	 * session that init then reset to UNKNOWN: deliver the level again. */
	atomic_set(&key_resync, 1);
	(void)k_work_submit(&event_work);
}

uint32_t treadmill_source_last_speed(void)
{
	return (uint32_t)atomic_get(&reported_speed_mm_s);
}

int32_t treadmill_source_last_incline(void)
{
	return (int32_t)atomic_get(&reported_incline_centi);
}

uint32_t treadmill_source_last_cadence_16(void)
{
	return (uint32_t)atomic_get(&reported_cadence_16);
}

uint8_t treadmill_source_last_state(void)
{
	return (uint8_t)atomic_get(&reported_state);
}

bool treadmill_source_last_user_profile(struct treadmill_energy_profile *out, uint32_t *count)
{
	/* NO RETRY LOOP. The producer may be a thread below the workqueue's
	 * priority, and spinning here while it sits half-way through a write
	 * would never let it finish. A torn read is refused instead; the
	 * producer's own k_work_submit() after its write delivers again. */
	uint32_t seq = (uint32_t)atomic_get(&profile_seq);
	uint32_t mh = (uint32_t)atomic_get(&reported_profile_mh);
	uint32_t as = (uint32_t)atomic_get(&reported_profile_as);

	if ((seq & 1u) != 0u || seq != (uint32_t)atomic_get(&profile_seq)) {
		return false;
	}
	out->mass_10g = (uint16_t)(mh & 0xFFFFu);
	out->height_mm = (uint16_t)(mh >> 16);
	out->age_y = (uint8_t)(as & 0xFFu);
	out->sex = (uint8_t)((as >> 8) & 0xFFu);
	*count = seq / 2u;
	return true;
}

uint32_t treadmill_source_last_energy_rate(uint32_t *mw)
{
	/* Count after value: the producer stores the value first, so a count
	 * seen here never runs ahead of its value. */
	uint32_t seq = (uint32_t)atomic_get(&energy_seq);

	*mw = (uint32_t)atomic_get(&reported_energy_mw);
	return seq;
}

uint8_t treadmill_source_last_gait(void)
{
	return (uint8_t)atomic_get(&reported_gait);
}
