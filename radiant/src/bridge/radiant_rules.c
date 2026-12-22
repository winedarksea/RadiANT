/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_rules.c - see radiant_rules.h.
 */

#include <stdbool.h>
#include <string.h>

#include <zephyr/toolchain.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_hr_profile.h>
#include <radiant/radiant_rules.h>

/* Kconfig, with the documented default for builds that compile this file
 * without RADIANT_BRIDGE_RULES (radiant/tests compiles sources directly). */
#ifndef CONFIG_RADIANT_BRIDGE_RULES_EQUIPMENT_CLEAR_S
#define CONFIG_RADIANT_BRIDGE_RULES_EQUIPMENT_CLEAR_S 30
#endif

/* Section 6.1's numbers, stated in the section by name. */
#define ACTIVITY_ASSERT_US ((uint64_t)2 * 1000000u)
#define ACTIVITY_CLEAR_US  ((uint64_t)20 * 1000000u)

/* Not from the doc (see header's scope note): 3s is a guess at "long
 * enough not to chatter on a 4Hz stream, short enough to read as prompt" -
 * unlike 6.1's 2s/20s, this number isn't measured or specified. */
#define ZONE_DWELL_US ((uint64_t)3 * 1000000u)

/* Section 6.3's "~1 Hz decimated sampling" for the personalisation
 * histogram: one reading per second of wear, whatever the strap's rate. */
#define HR_FEED_INTERVAL_US ((uint64_t)1000000u)

/* The zone thresholds are no longer constants here. Section 6.2's worked
 * example (HR_max 180, HR_rest 65 => rest < 82, zone2 >= 134, zone3 >= 146)
 * is now the Kconfig prior, run through the same Karvonen arithmetic that a
 * personalised histogram feeds: radiant_hr_profile.c. */

/*
 * ---------------------------------------------------------------------------
 * TWO ACTIVITY SLOTS PER SOURCE, KEYED ON field_type. Read this before adding
 * a third accumulating producer.
 * ---------------------------------------------------------------------------
 * This used to be ONE struct per source with one `prev_raw` and a `field_type`
 * member recording which accumulator last wrote it. That was correct for
 * exactly as long as one adapter posted one accumulating field per source,
 * which was true while radiant_hr_adapter.c (0x36 beat count) was the only
 * producer in the tree.
 *
 * radiant_power_adapter.c posts TWO accumulating fields on ONE source: 0x36
 * event count and 0x30 energy. With a single slot the two interleave, and the
 * failure is not a lost sample - it is worse:
 *
 *   - `field_type` alternates, so the field_id at the bottom of
 *     eval_activity() alternates between WORN and ACTIVE, and one dwell state
 *     machine publishes both booleans in turn;
 *   - `prev_raw` alternates too, so each field is differenced against the
 *     OTHER field's previous value. Energy in microjoules minus an event
 *     count is a large positive number and an event count minus energy is a
 *     large negative one, so `raw_now` flaps every message regardless of
 *     whether the rider is pedalling;
 *   - eval_zone()'s "worn" gate reads that same shared `debounced`, so a
 *     power meter would drive heart-rate zone outputs.
 *
 * The fix is structural rather than a guard: each source gets its own slot for
 * RADIANT_FIELD_EVENT_COUNT (which drives RADIANT_RULE_FIELD_WORN) and one for
 * every other accumulating type (which drives RADIANT_RULE_FIELD_ACTIVE), each
 * with its own prev_raw, dwell edge and debounced output. The slot index IS
 * the discriminator, so the `field_type` member is gone - it existed only to
 * answer "which output does this drive", which the slot now answers by
 * construction and cannot get out of step with the state it labels.
 *
 * THE ACTIVE SLOT IS STILL SINGLE-OCCUPANCY. Two different non-event-count
 * accumulating types on one source (0x30 energy and 0x34 distance, say) would
 * reproduce the same defect between themselves. That is why
 * radiant_power_adapter.h reserves its FE-C elapsed-time and distance
 * field_ids instead of publishing them. A general fix is a per-field-type slot
 * map; it is not needed until a second such producer exists, and it would cost
 * RADIANT_BINDING_MAX x N of this struct in bss.
 *
 * radiant_bsc_adapter.c IS such a producer (revolutions, distance and time on
 * one source), and its device types take no part in ACTIVE - see
 * active_excluded().
 *
 * ONE SUCH PRODUCER DID EXIST, for the WORN slot: radiant_common_adapter.c's
 * page-84 charge-cycles total (EVENT_COUNT + ACCUMULATING, field 0x26) on the
 * same source as the beat count. The common page block is excluded from the
 * activity rules outright - see is_common_block() - rather than given a slot.
 */
#define ACTIVITY_SLOT_WORN   0u /* RADIANT_FIELD_EVENT_COUNT */
#define ACTIVITY_SLOT_ACTIVE 1u /* every other accumulating field_type */
#define ACTIVITY_SLOTS       2u

/*
 * ---------------------------------------------------------------------------
 * "ADVANCING" IS A STATE WITH A MEMORY, NOT A TEST AGAINST THE PREVIOUS SAMPLE.
 * Read this before simplifying eval_activity() back to `s->raw > prev_raw`.
 * ---------------------------------------------------------------------------
 * The obvious implementation of 6.1's "the accumulating field is advancing" is
 * "did it advance since the previous sample", fed to the same dwell helper the
 * zone path uses. That is what this file did, it passed every test it had, and
 * it could not work on any real sensor. The arithmetic:
 *
 *   An ANT+ heart-rate strap broadcasts at 8070/32768 s = 4.06 Hz. At 60 bpm a
 *   beat arrives once a second, so the beat-count accumulator advances on
 *   roughly ONE MESSAGE IN FOUR. "Advanced since the previous sample" is
 *   therefore true, false, false, false, true, false, false, false...
 *
 *   A dwell keyed on "when did that boolean last flip" restarts its edge on
 *   every one of those flips, so the time since the edge never exceeds one
 *   message period (~246 ms) and the 2 s ACTIVITY_ASSERT_US dwell is never
 *   satisfied. RADIANT_RULE_FIELD_WORN could not assert for ANY heart rate
 *   below the message rate - i.e. for any human being. The old tests passed
 *   only because their helper advanced the accumulator on every single sample,
 *   which no sensor does.
 *
 * The fix is to stop asking "did it move since last time" and start tracking
 * WHEN IT LAST MOVED, which is what 6.1's two numbers actually describe:
 *
 *   assert  = it has been advancing for ACTIVITY_ASSERT_US   (2 s)
 *   clear   = it last advanced ACTIVITY_CLEAR_US ago         (20 s)
 *
 * A gap of three quiet messages is then simply 0.74 s of a 20 s clear budget,
 * and the same property is what 6.1 demands of "bike in use": a rider coasting
 * emits messages that carry no new energy, and the output must not drop out at
 * every descent and every traffic light.
 *
 * dwell_update() is deliberately NOT used here any more. It is still exactly
 * right for the zone path, where the input is an instantaneous heart-rate
 * reading and "has the threshold test held since it last flipped" is the
 * correct question. Two different questions, two mechanisms.
 */
struct activity_state {
	bool     tracked;    /* an accumulator sample has been seen for this slot */
	bool     have_prev;
	int64_t  prev_raw;   /* the accumulator's own previous raw value, for the delta */

	bool     advancing;         /* the accumulator has moved within ACTIVITY_CLEAR_US */
	uint64_t last_advance_us;   /* t_us of the last sample with a positive delta */
	uint64_t advance_since_us;  /* t_us at which the current advancing run began */
	bool     debounced;         /* the published, dwelled output */
};

struct zone_state {
	bool    have_hr;
	uint8_t hr_bpm;

	bool     rest_raw;
	uint64_t rest_edge_us;
	bool     rest_debounced;

	bool     zone2_raw;
	uint64_t zone2_edge_us;
	bool     zone2_debounced;

	bool     zone3_raw;
	uint64_t zone3_edge_us;
	bool     zone3_debounced;

	/*
	 * The thresholds in force. Loaded on the first HR sample after a
	 * (re)bind and recomputed only at session end - never mid-session, so
	 * a boolean cannot move under a running automation because the
	 * estimate drifted (radiant_hr_profile.h).
	 */
	bool                         th_valid;
	struct radiant_hr_thresholds th;
	bool                         profiled; /* bound: `uuid` is meaningful */
	uint64_t                     uuid;
	bool                         fed;      /* last_feed_us is meaningful */
	uint64_t                     last_feed_us;
};

/*
 * The equipment-state rule. Structurally simpler than either of the two above
 * and the difference is the input, not the code: FE-C page 16 byte 7 is the
 * machine SAYING it is in use, where every other rule here is inferring
 * something from a number that moves.
 *
 * SO THERE IS NO ASSERT DWELL. Waiting two seconds to believe a direct report
 * would only add latency to a fact already established. There IS a short clear
 * dwell, because a treadmill drops to READY the moment a runner steps off the
 * belt for a drink and a display that flickered on every walk break is worse
 * than one that lags by a few seconds.
 *
 * STALE is honoured the same way the activity rule honours it: a source off
 * the air is not occupied, immediately and without the clear dwell, which is
 * what stops an unplugged treadmill reading "in use" forever on a dashboard.
 */
#define EQUIPMENT_CLEAR_US \
	((uint64_t)CONFIG_RADIANT_BRIDGE_RULES_EQUIPMENT_CLEAR_S * 1000000u)

/*
 * WHY 30 s AND NOT THE 5 s THIS USED TO BE. A trainer is not a treadmill: FE-C
 * trainers (apps/trainer's model among them) report READY whenever cadence is
 * zero, so "in use" cleared five seconds after the rider stopped pedalling -
 * at every traffic light in a Zwift ride and every interval rest. The rule is
 * meant to drive lights and fans, where a lag of half a minute is harmless and
 * a flicker is not. Kconfig, because a gym that wants a machine freed promptly
 * and a home that wants the fan to ride out a rest are both legitimate.
 */

struct equipment_state {
	bool     tracked;
	bool     raw;          /* the last decoded state was IN_USE */
	uint64_t raw_edge_us;  /* when `raw` last changed */
	bool     debounced;    /* the published output */
};

struct rule_state {
	struct activity_state  activity[ACTIVITY_SLOTS];
	struct zone_state      zone;
	struct equipment_state equipment;

	/* BIT(RADIANT_RULE_FIELD_*): this output has been posted at least once
	 * since the last reset. See emit(). */
	uint8_t announced;
};

BUILD_ASSERT(RADIANT_RULE_FIELD_ZONE3 < 8u, "announced is a uint8_t bitmap");
BUILD_ASSERT(RADIANT_BINDING_MAX <= 32u, "reset_pending is one atomic_t");

static struct rule_state states[RADIANT_BINDING_MAX];

/*
 * BIT(source): a bind or unbind landed for this source and its state must be
 * wiped before the next sample is evaluated.
 *
 * Why a deferred bit and not a memset in the callback: binding_changed runs on
 * the self-channel thread while the pump drains on its own, so a memset there
 * would race eval_*() mid-update. Same shape as radiant_matter.c's
 * forget_pending / apply_forgets(). try_bind() announces the bind before the
 * tap attributes any sample to the new binding, so the bit is always set
 * before the new sensor's first sample is drained.
 *
 * Without this, a sensor that reused a slot inherited the previous sensor's
 * prev_raw and debounced outputs: its first real report was suppressed as "no
 * change", and the Matter endpoint never learned the new sensor's state.
 */
static atomic_t reset_pending;

void radiant_rules_reset(void)
{
	memset(states, 0, sizeof(states));
	(void)atomic_clear(&reset_pending);
}

static void rules_binding_changed(uint32_t source, const struct radiant_binding *b)
{
	ARG_UNUSED(b);
	if (source < RADIANT_BINDING_MAX) {
		(void)atomic_or(&reset_pending, (atomic_val_t)BIT(source));
	}
}

static void apply_resets(void)
{
	atomic_val_t pending = atomic_clear(&reset_pending);
	uint32_t     src;

	if (pending == 0) {
		return;
	}
	for (src = 0u; src < RADIANT_BINDING_MAX; src++) {
		if ((pending & BIT(src)) != 0) {
			memset(&states[src], 0, sizeof(states[src]));
		}
	}
}

/*
 * The outputs this build derives: BIT(RADIANT_RULE_FIELD_*) per
 * CONFIG_RADIANT_BRIDGE_RULES_OUT_* (radiant/Kconfig). Compile-time, so a
 * disabled output's announced bit (emit() still sets it) can never go stale
 * against a mask that changed underneath it.
 *
 * Only the POST is masked. Dwell, worn gating and personalisation run as
 * before: the zone outputs read Worn's debounced state, and the histogram is
 * fed while worn, so turning one output off must not change any other.
 */
#define OUT_BIT(sym, id) (IS_ENABLED(sym) ? BIT(id) : 0u)
#define ENABLED_OUTPUTS                                              \
	(OUT_BIT(CONFIG_RADIANT_BRIDGE_RULES_OUT_WORN,               \
		 RADIANT_RULE_FIELD_WORN) |                          \
	 OUT_BIT(CONFIG_RADIANT_BRIDGE_RULES_OUT_ACTIVE,             \
		 RADIANT_RULE_FIELD_ACTIVE) |                        \
	 OUT_BIT(CONFIG_RADIANT_BRIDGE_RULES_OUT_AT_REST,            \
		 RADIANT_RULE_FIELD_AT_REST) |                       \
	 OUT_BIT(CONFIG_RADIANT_BRIDGE_RULES_OUT_ZONE2,              \
		 RADIANT_RULE_FIELD_ZONE2) |                         \
	 OUT_BIT(CONFIG_RADIANT_BRIDGE_RULES_OUT_ZONE3,              \
		 RADIANT_RULE_FIELD_ZONE3) |                         \
	 OUT_BIT(CONFIG_RADIANT_BRIDGE_RULES_OUT_IN_USE,             \
		 RADIANT_RULE_FIELD_EQUIPMENT_IN_USE))

bool radiant_rules_output_enabled(uint8_t field_id)
{
	return field_id <= RADIANT_RULE_FIELD_ZONE3 &&
	       (ENABLED_OUTPUTS & BIT(field_id)) != 0u;
}

/*
 * THE ONLY CALL TO radiant_bridge_post() IN THIS FILE, which is why the mask
 * is applied here: emit() (announce and change) and eval_activity()'s STALE
 * zone drop, which bypasses emit(), all end here. Keep it that way: a new
 * derived post that skipped this function would also skip the mask.
 */
static void post_occupancy(uint32_t source, uint8_t field_id, bool occupied,
			   uint64_t t_us)
{
	struct radiant_sample s = {
		.source = source,
		.field_id = field_id,
		.field_type = RADIANT_FIELD_OCCUPANCY,
		.flags = RADIANT_SAMPLE_DERIVED,
		.exp = 0,
		.raw = occupied ? 1 : 0,
		.t_us = t_us,
	};

	if (!radiant_rules_output_enabled(field_id)) {
		return;
	}
	radiant_bridge_post(&s);
}

/*
 * Post `value` if it changed, OR if this output has never been posted since
 * the last reset.
 *
 * THE SECOND HALF IS THE FIX FOR "AN IDLE MACHINE HAS NO ENDPOINT". These
 * outputs used to be posted on change only, and every one of them starts
 * false - so a trainer nobody had ridden yet never posted anything, and the
 * Matter plane (which creates an endpoint on a row's first sample) and MQTT
 * discovery never learned the output existed. Announcing the current value on
 * the first sample that feeds the rule makes the endpoint exist at once, and
 * also makes a restored endpoint reachable as soon as its sensor is heard. The
 * attribute then holds its value, so nothing needs re-posting afterwards.
 *
 * ONLY FOR A BOUND SOURCE. The announcement exists to give a binding its
 * endpoints. A source with no binding is either a test harness posting raw
 * samples or the tail of a sensor that was just evicted, whose queued samples
 * must not re-announce the outputs the eviction removed. Changes are still
 * posted for an unbound source, as they always were.
 */
static void emit(uint32_t source, uint8_t field_id, bool value, bool changed,
		 uint64_t t_us)
{
	uint8_t bit = (uint8_t)BIT(field_id);

	if (changed ||
	    ((states[source].announced & bit) == 0u &&
	     radiant_binding_get(source) != NULL)) {
		states[source].announced |= bit;
		post_occupancy(source, field_id, value, t_us);
	}
}

/*
 * The dwell rule shared by activity and zones: `raw` is this instant's
 * threshold test, `debounced` is what was last published. `raw` must hold
 * for `assert_us`/`clear_us` (as appropriate) since it last flipped before
 * `debounced` is allowed to follow it. Returns true if `debounced` changed.
 */
static bool dwell_update(bool raw, uint64_t *edge_us, bool *raw_prev,
			 bool *debounced, uint64_t now_us, uint64_t assert_us,
			 uint64_t clear_us, bool force_now)
{
	bool changed = false;

	if (raw != *raw_prev) {
		*raw_prev = raw;
		*edge_us = now_us;
	}

	if (force_now) {
		if (*debounced != raw) {
			*debounced = raw;
			changed = true;
		}
		return changed;
	}

	if (raw && !*debounced && (now_us - *edge_us) >= assert_us) {
		*debounced = true;
		changed = true;
	} else if (!raw && *debounced && (now_us - *edge_us) >= clear_us) {
		*debounced = false;
		changed = true;
	}

	return changed;
}

/*
 * ANT+ Environment's device type, spelled here with the citation rather than
 * by including radiant_profile_env.h, the way FEC_STATE_IN_USE is below: the
 * bridge sits above the profile decoders. The pairing bit (bit 7) is masked
 * off before the compare.
 */
#define ENV_DEVICE_TYPE 0x19u
#define DEVTYPE_ID_MASK 0x7Fu

/*
 * WORN IS NOT A THERMOMETER'S OUTPUT. An Environment sensor posts its page 1
 * event count as RADIANT_FIELD_EVENT_COUNT (radiant_env_adapter.c), so it
 * lands in the WORN slot, and since the count steps on every message a
 * thermometer on a shelf "was worn" two seconds after it was heard - posted on
 * field_id 0, the id its temperature uses. "Worn" (section 6.1) is a strap on
 * a body; a sensor counting its own broadcasts has no such state.
 *
 * Gated on the BINDING, so an unbound source (every test that posts raw
 * accumulators) keeps the rule. Only WORN: no Environment series feeds the
 * ACTIVE slot, and the zone and equipment rules are not driven by this one.
 */
static bool worn_excluded(uint32_t source)
{
	const struct radiant_binding *b = radiant_binding_get(source);

	return b != NULL && (b->devtype & DEVTYPE_ID_MASK) == ENV_DEVICE_TYPE;
}

/*
 * A SPEED OR CADENCE SENSOR HAS NO ACTIVE OUTPUT. Section 6.1 leaves it out
 * ("not enabled in v1"), and it could not be right as the slot stands: the
 * sensor posts two or three accumulating totals on one source
 * (radiant_bsc_adapter.c), and differenced against each other they advance on
 * every frame, so a stopped wheel read "in use" for as long as its sensor
 * transmitted. Gated on the BINDING, as worn_excluded() is.
 */
#define BSC_COMBINED_DEVICE_TYPE 0x79u
#define BSC_SPEED_DEVICE_TYPE    0x7Bu

static bool active_excluded(uint32_t source)
{
	const struct radiant_binding *b = radiant_binding_get(source);
	uint8_t type;

	if (b == NULL) {
		return false;
	}
	type = b->devtype & DEVTYPE_ID_MASK;
	return type >= BSC_COMBINED_DEVICE_TYPE && type <= BSC_SPEED_DEVICE_TYPE;
}

/*
 * Load the zone thresholds for whatever is bound to `source` now: its
 * personalisation slot if it gets one, the Kconfig prior otherwise (an
 * unbound source, a zero-slot build). Called on the first HR sample after a
 * reset, which is "at bind or load".
 */
static void zone_load(uint32_t source, struct zone_state *z)
{
	const struct radiant_binding *b = radiant_binding_get(source);

	z->profiled = false;
	if (b != NULL) {
		z->uuid = b->uuid;
		z->profiled = radiant_hr_profile_attach(b->uuid);
	}
	if (z->profiled) {
		radiant_hr_profile_thresholds(z->uuid, &z->th);
	} else {
		radiant_hr_thresholds_default(NULL, &z->th);
	}
	z->th_valid = true;
}

/* A session ended (worn cleared, or STALE): offer the histogram a save and
 * adopt the thresholds it now gives. The only mid-life recompute. */
static void zone_session_end(uint32_t source)
{
	struct zone_state *z = &states[source].zone;

	z->fed = false;
	if (!z->th_valid || !z->profiled) {
		return;
	}
	(void)radiant_hr_profile_session_end(z->uuid);
	radiant_hr_profile_thresholds(z->uuid, &z->th);
}

static void eval_activity(uint32_t source, const struct radiant_sample *s)
{
	/* The slot, not a member of the slot: see the block comment on
	 * struct activity_state. 0x36 is the only type that drives WORN. */
	uint32_t slot = (s->field_type == RADIANT_FIELD_EVENT_COUNT)
				? ACTIVITY_SLOT_WORN
				: ACTIVITY_SLOT_ACTIVE;
	struct activity_state *a = &states[source].activity[slot];
	uint8_t  field_id = (slot == ACTIVITY_SLOT_WORN)
				    ? RADIANT_RULE_FIELD_WORN
				    : RADIANT_RULE_FIELD_ACTIVE;
	bool     stale = (s->flags & RADIANT_SAMPLE_STALE) != 0u;
	uint64_t t = s->t_us;
	bool     desired;

	if (slot == ACTIVITY_SLOT_WORN ? worn_excluded(source) : active_excluded(source)) {
		return;
	}

	a->tracked = true;

	/* The first sample per slot announces the output (false) - see emit(). */
	emit(source, field_id, a->debounced, false, t);

	if (!stale) {
		int64_t delta;

		if (!a->have_prev) {
			a->have_prev = true;
			a->prev_raw = s->raw;
			return; /* nothing to difference against yet */
		}

		delta = s->raw - a->prev_raw;
		a->prev_raw = s->raw;

		if (delta > 0) {
			/* A run of advancing starts at the FIRST positive
			 * delta, not at every one of them: re-stamping
			 * advance_since_us on each beat is precisely the bug
			 * this replaced, and would push the assert out
			 * forever. */
			if (!a->advancing) {
				a->advance_since_us = t;
			}
			a->advancing = true;
			a->last_advance_us = t;
		} else if (a->advancing &&
			   (t - a->last_advance_us) >= ACTIVITY_CLEAR_US) {
			a->advancing = false;
		}

		/* Both of 6.1's numbers, in one line: advancing now, and long
		 * enough that the 2 s assert dwell is satisfied. The clear side
		 * is not a second dwell - it is the moment `advancing` above
		 * goes false, 20 s after the accumulator last moved. */
		desired = a->advancing &&
			  (t - a->advance_since_us) >= ACTIVITY_ASSERT_US;
	} else {
		/* Liveness overrides the dwell entirely (see header's scope
		 * note - this module reacts to STALE but doesn't produce it).
		 * The advancing run is abandoned too, so a source that comes
		 * back on air must earn its 2 s again rather than resuming a
		 * run that started before the outage. */
		a->advancing = false;
		a->prev_raw = s->raw;
		desired = false;
	}

	if (desired != a->debounced) {
		a->debounced = desired;
		emit(source, field_id, a->debounced, true, t);
		if (slot == ACTIVITY_SLOT_WORN && !desired) {
			/* Worn cleared: the session is over (section 6.5). */
			zone_session_end(source);
		}
	}

	if (stale) {
		/* Zones are gated on "worn"; losing liveness must drop them
		 * too, immediately (section 6.2). Deliberately NOT gated on
		 * the slot: STALE is a property of the source's liveness
		 * (radiant_liveness.c stamps it per binding), so whichever
		 * accumulator carries the flag, the strap is off the air. */
		struct zone_state *z = &states[source].zone;

		if (z->rest_debounced) {
			z->rest_debounced = false;
			post_occupancy(source, RADIANT_RULE_FIELD_AT_REST, false,
				       s->t_us);
		}
		if (z->zone2_debounced) {
			z->zone2_debounced = false;
			post_occupancy(source, RADIANT_RULE_FIELD_ZONE2, false,
				       s->t_us);
		}
		if (z->zone3_debounced) {
			z->zone3_debounced = false;
			post_occupancy(source, RADIANT_RULE_FIELD_ZONE3, false,
				       s->t_us);
		}
		/* Off the air is a session end too. Repeats are harmless: the
		 * save is gated on new samples. */
		zone_session_end(source);
	}
}

static void eval_zone(uint32_t source, const struct radiant_sample *s)
{
	struct zone_state    *z = &states[source].zone;
	const struct activity_state *a =
		&states[source].activity[ACTIVITY_SLOT_WORN];
	bool               worn;
	bool               reading;
	bool               changed;

	z->have_hr = true;
	z->hr_bpm = (uint8_t)s->raw;
	/* 0 is the profile's "no reading" (radiant_profile_hr.h), posted by the adapter
	 * for liveness's sake. It satisfies neither threshold, so a contact
	 * dropout clears both outputs after the dwell instead of asserting
	 * AT_REST (review 2026-10-31, C2-2). */
	reading = s->raw > 0 && s->raw <= (int64_t)UINT8_MAX;

	/* "Both require the monitor to be worn" (section 6.2) - gated on the
	 * same binding's WORN output (0x36-derived), not ACTIVE. Reading the
	 * EVENT_COUNT slot specifically is what enforces that now; it used to
	 * be a field_type test against shared state, which a second producer
	 * could overwrite between the two calls. */
	worn = a->tracked && a->debounced;

	if (!z->th_valid) {
		zone_load(source, z);
	}

	/* Personalisation input (section 6.3): non-zero readings from a worn
	 * strap only, decimated to ~1 Hz. The histogram's own range check
	 * drops artifacts outside 30-219 bpm. */
	if (worn && reading && z->profiled &&
	    (!z->fed || (s->t_us - z->last_feed_us) >= HR_FEED_INTERVAL_US)) {
		z->fed = true;
		z->last_feed_us = s->t_us;
		radiant_hr_profile_add(z->uuid, z->hr_bpm);
	}

	changed = dwell_update(worn && reading && z->hr_bpm < z->th.rest_below,
			       &z->rest_edge_us, &z->rest_raw, &z->rest_debounced,
			       s->t_us, ZONE_DWELL_US, ZONE_DWELL_US, !worn);
	emit(source, RADIANT_RULE_FIELD_AT_REST, z->rest_debounced, changed, s->t_us);

	changed = dwell_update(worn && reading && z->hr_bpm >= z->th.zone2_at,
			       &z->zone2_edge_us, &z->zone2_raw, &z->zone2_debounced,
			       s->t_us, ZONE_DWELL_US, ZONE_DWELL_US, !worn);
	emit(source, RADIANT_RULE_FIELD_ZONE2, z->zone2_debounced, changed, s->t_us);

	changed = dwell_update(worn && reading && z->hr_bpm >= z->th.zone3_at,
			       &z->zone3_edge_us, &z->zone3_raw, &z->zone3_debounced,
			       s->t_us, ZONE_DWELL_US, ZONE_DWELL_US, !worn);
	emit(source, RADIANT_RULE_FIELD_ZONE3, z->zone3_debounced, changed, s->t_us);
}

/*
 * One FE state sample.
 *
 * The value is PROFILE_FEC_STATE_*, which this file deliberately does not
 * include a profile header to learn: radiant_bridge.h's rule is that the
 * bridge sits strictly above the profile decoders and touches no ANT frame.
 * The one number it needs is the IN_USE code, spelled here with the citation
 * rather than by including include/radiant/radiant_profile_fec.h and dragging the whole
 * page codec into the sample bus.
 *
 * 0 and 5..7 are reserved in Table 8-10 and are passed through by the decoder
 * rather than remapped - so anything that is not exactly IN_USE is "not
 * occupied", which is the safe direction: a reserved future state read as
 * occupied would leave a gym counting machines nobody is on.
 */
#define FEC_STATE_IN_USE 3

/*
 * AND THE FIELD ID IT ARRIVES ON, for the same reason and spelled the same way
 * (radiant_power_adapter.h's RADIANT_POWER_FIELD_FEC_STATE, hardcoded here
 * rather than included, so the bridge stays above the profile decoders).
 *
 * WHY THE TYPE TEST IS NOT ENOUGH. RADIANT_FIELD_ENUM_GENERIC is a vocabulary
 * type, not a series: the FE-C adapter now posts the EQUIPMENT TYPE (0x0D,
 * treadmill = 19, rower = 22, indoor bike = 25) on that same type and the same
 * source, for radiant_naming.c. Accepting every ENUM_GENERIC sample would feed
 * those codes into eval_equipment(), where each one is "not IN_USE" and would
 * fight the real state sample over one shared equipment_state slot - four
 * times a second, so "in use" would clear on the machine's own model number.
 * That is the ACTIVITY_SLOT_WORN/ACTIVE defect at the top of this file, in a
 * different disguise: two producers, one slot, no discriminator.
 *
 * Gating on the id is the discriminator. A future third ENUM_GENERIC series on
 * one source is then ignored by this module until someone adds a rule and an
 * id for it, which is the safe default.
 */
#define FEC_STATE_FIELD_ID 0x08u

static void eval_equipment(uint32_t source, const struct radiant_sample *s)
{
	struct equipment_state *e = &states[source].equipment;
	bool     stale = (s->flags & RADIANT_SAMPLE_STALE) != 0u;
	uint64_t t = s->t_us;
	bool     raw = (!stale && s->raw == FEC_STATE_IN_USE);
	bool     desired;

	e->tracked = true;

	if (raw != e->raw) {
		e->raw = raw;
		e->raw_edge_us = t;
	}

	if (stale) {
		/* Liveness overrides the dwell entirely, exactly as it does in
		 * eval_activity(). An unplugged treadmill must go unoccupied
		 * rather than stick. */
		desired = false;
	} else if (raw) {
		/* No assert dwell: the machine said so. */
		desired = true;
	} else {
		desired = e->debounced &&
			  ((t - e->raw_edge_us) < EQUIPMENT_CLEAR_US);
	}

	/* The first FE state sample announces In Use, whatever it says - an
	 * idle trainer then shows `false` instead of no endpoint at all. */
	emit(source, RADIANT_RULE_FIELD_EQUIPMENT_IN_USE, desired,
	     desired != e->debounced, t);
	e->debounced = desired;
}

/* Page-84 accumulators (radiant_common_adapter.c) live in the common field_id
 * block and are not activity: the charge-cycles total is EVENT_COUNT +
 * ACCUMULATING on the SAME source as the profile's beat/event count, and
 * sharing a slot's prev_raw with it turns every interleave into a delta - a
 * frozen strap still sending page 84 asserted WORN (review 2026-10-31, C1-2).
 * So the "no second such producer exists" claim at the top of this file was
 * false; this is the discriminator. */
static bool is_common_block(uint8_t field_id)
{
	return field_id >= RADIANT_FIELD_ID_COMMON_BASE &&
	       field_id <= RADIANT_FIELD_ID_COMMON_MAX;
}

static bool rules_want(const struct radiant_sample *s)
{
	if ((s->flags & RADIANT_SAMPLE_DERIVED) != 0u) {
		/* Never re-evaluate this module's own output - the loop
		 * guard section 6 implies. */
		return false;
	}
	if (s->source == RADIANT_BRIDGE_DIAG_SOURCE) {
		return false;
	}
	if (s->source >= RADIANT_BINDING_MAX) {
		/* No rule state slot for a source outside the binding table's
		 * range. Declining rather than asserting. */
		return false;
	}
	/* RADIANT_FIELD_ENUM_GENERIC is the third accepted type and it was
	 * missing until apps/treadmill needed it: the FE state was on the bus
	 * from the day the FE-C decoder landed and nothing read it, so a bound
	 * treadmill published a speed and a state enum and asserted no
	 * occupancy at all. See RADIANT_RULE_FIELD_EQUIPMENT_IN_USE. */
	if ((s->flags & RADIANT_SAMPLE_ACCUMULATING) != 0u) {
		return !is_common_block(s->field_id);
	}
	return s->field_type == RADIANT_FIELD_HEART_RATE ||
	       (s->field_type == RADIANT_FIELD_ENUM_GENERIC &&
		s->field_id == FEC_STATE_FIELD_ID);
}

static void rules_publish(const struct radiant_sample *s)
{
	apply_resets();

	if (s->source >= RADIANT_BINDING_MAX) {
		/* rules_want() refuses these; this module's tests post past
		 * it, so the index is checked here too. */
		return;
	}

	if ((s->flags & RADIANT_SAMPLE_ACCUMULATING) != 0u) {
		/* Repeated here for the reason the FE-state id test below is:
		 * this module's own tests post without consulting want(). */
		if (!is_common_block(s->field_id)) {
			eval_activity(s->source, s);
		}
	} else if (s->field_type == RADIANT_FIELD_HEART_RATE) {
		eval_zone(s->source, s);
	} else if (s->field_type == RADIANT_FIELD_ENUM_GENERIC &&
		   s->field_id == FEC_STATE_FIELD_ID) {
		/* The id test is repeated rather than left to rules_want():
		 * publish() is reachable from a caller that did not consult
		 * want() (radiant_bridge_drain() does, but this module's own
		 * tests post directly), and "the filter upstream already
		 * checked" is how a routing bug survives its own test. */
		eval_equipment(s->source, s);
	}
}

RADIANT_SINK_DEFINE(radiant_rules_sink, rules_want, rules_publish,
		    rules_binding_changed);
