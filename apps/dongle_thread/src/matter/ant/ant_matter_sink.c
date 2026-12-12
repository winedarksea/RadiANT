/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ant_matter_sink.c - the second radiant_sink in a Matter image, and the only
 * C file in src/matter/.
 *
 * WHY IT EXISTS AT ALL, when radiant_matter.c already registers a sink. That
 * sink answers `want` with "has this field type a row in the section 8.1
 * table", which is exactly right for the VALUES and blind to the two things
 * the Matter plane also needs:
 *
 *   - BINDINGS. radiant_matter.c's sink passes NULL for binding_changed and
 *     always has: the type map has no use for a device number or a uuid. The
 *     glue does - it needs a stable key to persist an endpoint id against
 *     (trap 8) and a label to put in NodeLabel - and a sink is the only way
 *     radiant_bridge_binding_changed() reaches anything.
 *
 *   - THE FE-C EQUIPMENT TYPE, a field the Matter plane declines (it maps
 *     to no cluster) but the endpoint names need. A `want` filtered to mapped
 *     types would miss it, so this sink's want() accepts everything.
 *     (It used to read RADIANT_SAMPLE_STALE for Reachable as well; Reachable
 *     now follows the binding, owner decision 2026-12-01.)
 *
 * WHY IT IS C. See ant_matter.h's header comment: RADIANT_SINK_DEFINE() is
 * STRUCT_SECTION_ITERABLE plus a designated initialiser, and neither is
 * something to rely on from C++17.
 *
 * "bridge: N sinks" AT BOOT (src/bridge_pump.c) IS THEREFORE 4 IN A MATTER
 * ARM, not 2 and not 3. The rules evaluator, the liveness table,
 * radiant_matter.c and this file are all sinks; the count in that log line is
 * whatever linked. docs/matter-bringup.md predicted 2 from the symbol
 * table before this file existed, and the Matter CI row asserted the
 * non-Matter arm's 3 - both are superseded by this file, and the row's
 * assert_sink_names has been corrected to the exact set of four. That check is
 * an exact-set diff rather than a subset test, so adding a sink here without
 * adding it there is a CI failure by construction, which is the intent.
 */

#include <stdbool.h>

#include <zephyr/kernel.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_matter.h>
#include <radiant/radiant_profile_light.h>

#include "ant_matter.h"

/*
 * Sources whose binding the Matter plane refuses
 * (radiant_matter_devtype_admitted(): a bike light unless
 * CONFIG_RADIANT_MATTER_BIKE_LIGHT). Bit per binding index; set and cleared
 * at each bind, read by publish().
 */
static atomic_t refused;

/* Everything. See the header comment: the flags on a declined field are still
 * this sink's business. Returning true unconditionally is cheaper than any
 * filter that would have to be kept in step with radiant_matter.c's table. */
static bool matter_glue_want(const struct radiant_sample *s)
{
	ARG_UNUSED(s);
	return true;
}

static void matter_glue_publish(const struct radiant_sample *s)
{
	if (s->source >= RADIANT_BINDING_MAX) {
		/* RADIANT_BRIDGE_DIAG_SOURCE, the bus's own drop counter. It
		 * is a real, reserved, out-of-band source and it has no
		 * binding, no endpoint and no reachability. */
		return;
	}
	if (atomic_test_bit(&refused, s->source)) {
		return;
	}
	ant_matter_note_sample(s->source, s->flags, s->field_type, s->field_id,
			       s->raw);
}

static void matter_glue_binding_changed(uint32_t source, const struct radiant_binding *b)
{
	if (source >= RADIANT_BINDING_MAX) {
		return;
	}

	/*
	 * THE GUARD (radiant_matter.h). A refused binding is, to the Matter
	 * plane, the index unbound: the glue drops whatever an earlier binding
	 * left there, radiant_matter.c forgets the source - so none of its
	 * samples creates or writes anything - and this sink stops passing them
	 * on. The next admitted bind of the index clears all three.
	 */
	if (b != NULL && !radiant_matter_devtype_admitted(b->devtype)) {
		atomic_set_bit(&refused, source);
		ant_matter_binding_changed(source, NULL);
		radiant_matter_forget_source(source);
		return;
	}
#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
	/* At a bind, before anything admits the source, so the light's first
	 * sample finds it. Not at an unbind: the forget below blocks the
	 * source, and clearing the mark first would let a departing light's
	 * queued ON reach the ordinary table in between. */
	if (b != NULL) {
		radiant_matter_set_light_source(source,
						b->devtype == RADIANT_PROFILE_LIGHT_DEVICE_TYPE);
	}
#endif
	atomic_clear_bit(&refused, source);

	/* The glue first: on an unbind that marks its rows for removal. */
	ant_matter_binding_changed(source, b);

	/* Released (the self channels evicted the sensor to pair another):
	 * free radiant_matter.c's endpoints too, or the index's next binding
	 * finds them full.
	 *
	 * AFTER the call above, never before. The forget is applied on the pump
	 * thread, which can hand a freed endpoint id to the next sensor at once;
	 * if that ran before the glue's rows were marked, the new sensor's first
	 * values would land in a row the next flush deletes. Both calls only set
	 * flags, so the order costs nothing.
	 *
	 * A forget holds until the index is bound again, so a bind admits it -
	 * also after the glue call, which has set `bound` and the source's key
	 * by then. */
	if (b == NULL) {
		radiant_matter_forget_source(source);
	} else {
		radiant_matter_admit_source(source);
	}
}

RADIANT_SINK_DEFINE(radiant_matter_glue_sink, matter_glue_want, matter_glue_publish,
		    matter_glue_binding_changed);
