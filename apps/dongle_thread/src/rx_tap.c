/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rx_tap.c - where ANT broadcasts become struct radiant_sample.
 *
 * apps/common/ant_serial_bridge.c calls ant_dongle_rx_tap() at the top of
 * radiant_ant_on_message(), behind CONFIG_ANT_DONGLE_RX_TAP. The symbol is resolved
 * at link time and defined here, in exactly the shape radiant_ant_on_message() itself
 * uses: no registration call, one definition, and apps/dongle - which never
 * sets the symbol - compiles the call site away entirely, so its image stays
 * byte-identical and the `zero-cost` CI job stays green.
 *
 * The tap does not change what reaches the host. It reads a copy and returns;
 * the frame still goes out the transport exactly as before. A dongle with a
 * PC attached and CONFIG_ANT_DONGLE_RX_TAP=y is the same dongle.
 *
 * ---------------------------------------------------------------------------
 * ONE HONEST DEVIATION FROM THE SPECIFICATION, RECORDED HERE SO IT IS NOT
 * "FIXED"
 * ---------------------------------------------------------------------------
 *
 * struct radiant_sample::t_us is specified (radiant_bridge.h, and
 * docs/radiant-bridge.md section 3) as "the decode-time t_sync, not dequeue
 * time, so a sink delayed behind a full bus still reports when the sample was
 * actually heard". struct radiant_ant_msg carries no timestamp at all - it is
 * deliberately wire-shaped, three fields, and radiant_ant.h says in as many
 * words that an extra field "would just be one more thing that could disagree
 * with the bytes". So the value taken here is k_uptime_ticks() at tap time,
 * which is a few hundred microseconds after t_sync and jitters with the
 * backend's event-thread scheduling.
 *
 * That is safe HERE SPECIFICALLY, and the reason is worth stating because it
 * does not generalise: the exactness that matters in this path lives in the
 * WIRE field, not in t_us. radiant_hr_adapter.h differences `event_time` at
 * its own 16-bit width and accumulates in 1/1024 s units, converting only at
 * publication - so the accumulator that carries the timing information never
 * reads t_us at all, and t_us imprecision cannot corrupt it. What t_us is used
 * for downstream is ordering and expiry, both at second granularity
 * (radiant_liveness.c's 3x-period rule).
 *
 * DO NOT "fix" this by plumbing a timestamp through the radiant_ant_* seam. That
 * seam is a published contract (docs/sdk-ant-contract.md), it is implemented
 * by the sdk_ant backend as well as by radiant, and tools/ant_conformance.py
 * pins the resulting byte stream. Widening struct radiant_ant_msg to improve a field
 * that no accumulator reads would put a conformance transcript at risk to buy
 * nothing.
 *
 * ---------------------------------------------------------------------------
 * HALF OF THIS FILE IS CONDITIONAL, AND THE CONDITION IS NOT A FEATURE FLAG
 * ---------------------------------------------------------------------------
 *
 * Everything below behind CONFIG_ANT_DONGLE_PROFILES_EXTRA - the three extra
 * adapter arrays, their init calls, the Table 4-1 common-page path and the
 * 0x0B/0x11/0x19 dispatch arms - compiles away completely when that symbol is
 * n, leaving the 0x78-only tap this file was before packages A-C, byte for
 * byte. That is not caution about the new decoders; they are tested
 * (radiant/tests) and they are on wherever the application actually wants
 * them. It is that CONFIG_RADIANT_BRIDGE alone is ALSO set by bridge.conf,
 * one of the five coexistence arms whose images docs/radiant-bridge.md
 * section 7.4's numbers were taken on, and docs/matter-bringup.md
 * measured what happened when these sources arrived on that arm unasked.
 * CONFIG_ANT_DONGLE_PROFILES_EXTRA's help in apps/dongle_thread/Kconfig is
 * the long version and is the thing to read before removing an #ifdef here.
 *
 * The Table 4-1 reasoning below is NOT conditional and stays as written: when
 * the common path is compiled, it is compiled for the reason given there, and
 * a reader who meets the #ifdef first must still meet the argument.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_hr_adapter.h>

/* Packages A-C. The module compiles these adapters for every bridge build; the
 * guard keeps the calls, and so the linked decoders, out of images without the
 * symbol - see CMakeLists.txt. It is policy, not a build precondition. */
#ifdef CONFIG_ANT_DONGLE_PROFILES_EXTRA
#include <radiant/radiant_common_adapter.h>
#include <radiant/radiant_env_adapter.h>
#include <radiant/radiant_power_adapter.h>
#include <radiant/radiant_profile_bsc.h>
#include <radiant/radiant_rd_adapter.h>
#endif
#ifdef CONFIG_ANT_DONGLE_RD_LINK
#include "rd_link.h"
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
#include "light_ctrl.h"
#endif
#endif
#ifdef CONFIG_ANT_DONGLE_RADAR
#include <radiant/radiant_profile_radar.h>
#include <radiant/radiant_radar_adapter.h>
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHTS
#include <radiant/radiant_light_adapter.h>
#include <radiant/radiant_profile_light.h>
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_SPEED
#include <radiant/radiant_bsc_adapter.h>
#endif
#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
#include "act_ctrl.h"
#endif

#include "bridge_app.h"

LOG_MODULE_REGISTER(bridge_tap, LOG_LEVEL_INF);

/* Same guard, same reason, as ant_serial_bridge.c's own copy: sdk-ant's
 * Kconfig hangs this symbol off CONFIG_ANT, so it does not exist at all on a
 * stub build, and it only bounds a table here. */
#ifndef CONFIG_ANT_TOTAL_CHANNELS_ALLOCATED
#define CONFIG_ANT_TOTAL_CHANNELS_ALLOCATED 8
#endif

#define TAP_CHANNELS CONFIG_ANT_TOTAL_CHANNELS_ALLOCATED

/*
 * The channel -> binding map. Written only by self_channels.c (from its own
 * thread, inside the pairing window) and read only from the tap; a uint32_t
 * store on the platforms this application targets is atomic, and a torn read
 * is not expressible, so this needs no lock. What it must not do is grow a
 * "create the binding if missing" path: that turns the map into promiscuous
 * ingest, which section 10.1 rule 1 refuses and section 7.2 shows the radio
 * budget cannot afford either.
 */
static uint32_t chan_source[TAP_CHANNELS] = {
	[0 ... TAP_CHANNELS - 1] = RADIANT_BINDING_NONE,
};

static uint32_t unbound_drops;

/* One decoder per binding, not per channel: the accumulator state
 * (prev_event_time, acc_1024) belongs to the SENSOR, and a sensor that is
 * re-acquired on a different channel must not restart its beat-time
 * accumulator from zero. */
static struct radiant_hr_adapter hr_adapters[RADIANT_BINDING_MAX];

#ifdef CONFIG_ANT_DONGLE_PROFILES_EXTRA
/*
 * One common-page decoder per binding, for exactly the reason above and not a
 * different one: its state (prev_cycles, the last-seen table) belongs to the
 * SENSOR too, and a sensor re-acquired on another channel must not restart its
 * charging-cycle accumulator from zero either.
 *
 * This array is indexed the same way and has the same lifetime as
 * hr_adapters[], but it is NOT parallel to it in the sense that matters: a
 * binding has exactly one profile adapter and ALSO has this one, always, for
 * every device type. See radiant_common_adapter.h - Table 4-1 keys the common
 * pages on transmission type, so there is no device type for which the common
 * decoder is the wrong decoder.
 */
static struct radiant_common_adapter common_adapters[RADIANT_BINDING_MAX];

/*
 * The other two profile adapters, on the same per-binding rule as
 * hr_adapters[] above and for the same reason - a power meter re-acquired on
 * another channel must not restart its energy integral from zero.
 *
 * ONE ARRAY SERVES BOTH BICYCLE POWER (0x0B) AND FITNESS EQUIPMENT (0x11),
 * which is deliberate and not a saving: a binding has exactly one device
 * type, so the two decode entry points are never both live on one source, and
 * the accumulated-energy integral they feed is the same quantity with the
 * same meaning. Two arrays would be two accumulators for one number.
 */
static struct radiant_power_adapter power_adapters[RADIANT_BINDING_MAX];
static struct radiant_env_adapter   env_adapters[RADIANT_BINDING_MAX];
/* Running dynamics (0x1E): a standalone pod from self_channels.c's row, or an
 * HR-RD strap's RD channel bound by src/rd_link.c - its own binding either
 * way, so the step-count accumulator belongs to that source. */
static struct radiant_rd_adapter    rd_adapters[RADIANT_BINDING_MAX];
#endif /* CONFIG_ANT_DONGLE_PROFILES_EXTRA */

#ifdef CONFIG_ANT_DONGLE_RADAR
/* Bike radar (0x28), per binding like the rest. Its 2 s target timeout is a
 * TIME rule (spec 6.4.1: "independent of ANT channel and radio state"), so
 * besides the decode below it is ticked from bridge_pump.c's loop - a radar
 * that goes silent must still read "unavailable". */
static struct radiant_radar_adapter radar_adapters[RADIANT_BINDING_MAX];
#endif

#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHTS
/* Bike light (0x23, the light's broadcast channel). Its AVAILABLE goes 0 after
 * 2 s with no light page, a time rule like the radar's, so it is ticked from
 * bridge_pump.c's loop too. */
static struct radiant_light_adapter light_adapters[RADIANT_BINDING_MAX];
#endif

#ifdef CONFIG_ANT_DONGLE_BIKE_SPEED
/* Bike speed (0x7B), per binding like the rest: its running totals belong to
 * the sensor. No tick: a stopped wheel's sensor goes on transmitting, and its
 * frames read 0 once 3 s pass with no new event; a silent sensor is
 * liveness's (radiant_profile_bsc.h). */
static struct radiant_bsc_adapter bsc_adapters[RADIANT_BINDING_MAX];
#endif

int ant_bridge_channel_bind(uint8_t channel, uint32_t source)
{
	if (channel >= TAP_CHANNELS || source >= RADIANT_BINDING_MAX) {
		return -EINVAL;
	}

	radiant_hr_adapter_init(&hr_adapters[source]);
#ifdef CONFIG_ANT_DONGLE_RD_LINK
	rd_link_source_bound(source);
#endif
#ifdef CONFIG_ANT_DONGLE_PROFILES_EXTRA
	/*
	 * EVERY adapter is reset here, not just the one this binding's device
	 * type will use. The device type is not known to be stable across a
	 * re-bind of the same slot - self_channels.c rotates what a channel
	 * searches for - so a slot that carried a power meter and now carries a
	 * thermometer must not inherit the power meter's accumulators. Resetting
	 * all of them costs a few hundred bytes of memset at bind time, which is
	 * a user action, and removes the whole class of bug.
	 *
	 * With the symbol off there is nothing to rotate INTO - self_channels.c
	 * searches one device type - so the single hr init above is the whole
	 * of the same rule, which is what it was before packages A-C.
	 */
	radiant_common_adapter_init(&common_adapters[source]);
	radiant_power_adapter_init(&power_adapters[source]);
	radiant_env_adapter_init(&env_adapters[source]);
	radiant_rd_adapter_init(&rd_adapters[source]);
#endif
#ifdef CONFIG_ANT_DONGLE_RADAR
	radiant_radar_adapter_init(&radar_adapters[source]);
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHTS
	radiant_light_adapter_init(&light_adapters[source]);
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_SPEED
	radiant_bsc_adapter_init(&bsc_adapters[source],
				 CONFIG_ANT_DONGLE_BIKE_SPEED_WHEEL_MM, 0u);
#endif
#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
	act_ctrl_source_bound(source);
#endif
	chan_source[channel] = source;
	return 0;
}

void ant_bridge_channel_unbind(uint8_t channel)
{
	if (channel < TAP_CHANNELS) {
		chan_source[channel] = RADIANT_BINDING_NONE;
	}
}

uint32_t ant_bridge_channel_source(uint8_t channel)
{
	if (channel >= TAP_CHANNELS) {
		return RADIANT_BINDING_NONE;
	}
	return chan_source[channel];
}

uint32_t ant_bridge_unbound_drops(void)
{
	return unbound_drops;
}

void ant_bridge_timeout_tick(uint64_t now_us)
{
#if defined(CONFIG_ANT_DONGLE_RADAR) || defined(CONFIG_ANT_DONGLE_BIKE_LIGHTS)
	for (uint32_t source = 0u; source < RADIANT_BINDING_MAX; source++) {
		const struct radiant_binding *b = radiant_binding_get(source);

		if (b == NULL) {
			continue;
		}
#ifdef CONFIG_ANT_DONGLE_RADAR
		if (b->devtype == RADIANT_PROFILE_RADAR_DEVICE_TYPE) {
			(void)radiant_radar_adapter_tick(&radar_adapters[source],
							 source, now_us);
		}
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHTS
		if (b->devtype == RADIANT_PROFILE_LIGHT_DEVICE_TYPE) {
			(void)radiant_light_adapter_tick(&light_adapters[source],
							 source, now_us);
		}
#endif
	}
#else
	ARG_UNUSED(now_us);
#endif
}

void ant_dongle_rx_tap(const struct radiant_ant_msg *msg)
{
	uint32_t source;
	uint8_t  channel;
#ifdef CONFIG_ANT_DONGLE_PROFILES_EXTRA
	uint8_t  page;
#endif
	const struct radiant_binding *b;

	if (msg == NULL || msg->data == NULL) {
		return;
	}

#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
	/* The component links' transfer outcomes, and their tagged answers
	 * (2-packet bursts, actuator 14.3): copied for the self thread. */
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID) {
		act_ctrl_on_event(msg);
	} else if (msg->id == RADIANT_WIRE_MESG_BURST_DATA_ID) {
		act_ctrl_on_burst(msg);
		return;
	}
#endif

#if defined(CONFIG_ANT_DONGLE_RD_LINK) || defined(CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL)
	/* The linked RD channel's active half and the light controller need
	 * their transfer outcomes; each only copies them for its own thread. */
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID) {
#ifdef CONFIG_ANT_DONGLE_RD_LINK
		rd_link_on_event(msg);
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
		light_ctrl_on_event(msg);
#endif
		return;
	}
#endif

	/*
	 * Broadcast only. Acknowledged and burst data carry sensor payloads
	 * too, but no ANT+ profile this bridge decodes uses them for its
	 * periodic pages, and admitting message classes the adapters have not
	 * been written against is how a bridge starts publishing decoded
	 * garbage. Widen this when an adapter needs it, not before.
	 *
	 * One adapter does: Bike Radar Rev 2.1 section 7 item 2 says a display
	 * "shall treat data sent as acknowledged messages from a sensor no
	 * differently than data sent as broadcast". Acknowledged data passes
	 * this test and is dropped below unless the binding is a radar. Burst
	 * stays out (item 3: a display ignores a sensor's bursts).
	 *
	 * LEN counts the channel byte, so a full 8-byte page is LEN 9. Shorter
	 * is not an error worth logging at this rate - it is a message class
	 * this filter should have excluded - so it is simply not decoded.
	 */
	if ((msg->id != RADIANT_WIRE_MESG_BROADCAST_DATA_ID &&
	     msg->id != RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID) ||
	    msg->len < 9u) {
		return;
	}

	channel = msg->data[0];
	source = ant_bridge_channel_source(channel);
	if (source == RADIANT_BINDING_NONE) {
		/* THE OPT-IN RULE, ENFORCED. An unbound channel's traffic is
		 * dropped here and nowhere else; there is no path from this
		 * function to radiant_binding_bind(). */
		unbound_drops++;
		return;
	}

	b = radiant_binding_get(source);
	if (b == NULL) {
		/* Unbound underneath us between the map read and here. Treat
		 * as unbound rather than as an assertion: unbinding is a user
		 * action and it may legitimately race one broadcast. */
		unbound_drops++;
		return;
	}

	if (msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID) {
#ifdef CONFIG_ANT_DONGLE_RADAR
		if (b->devtype != RADIANT_PROFILE_RADAR_DEVICE_TYPE) {
			return;
		}
#else
		return;
#endif
	}

#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
	/* An Equipment Component: every page to its link and its adapter
	 * (act_ctrl.h), common ones too; nothing below decodes its type. */
	if (act_ctrl_is_component(b->devtype)) {
		act_ctrl_on_page(source, channel, b->devtype, &msg->data[1]);
	}
#endif

	/*
	 * Dispatch on the BINDING's device type, not on anything in the
	 * payload. The page number is not a device type - ANT+ page 0x00 means
	 * different things on different profiles - so a decoder chosen from
	 * the payload would decode a power meter's page 0 as a heart rate.
	 *
	 * THAT RULE HAS EXACTLY ONE EXCEPTION AND THE SPECIFICATION IS THE ONE
	 * THAT GRANTS IT. `ANT+ Common Data Pages` Rev 3.1 section 4, Table 4-1
	 * splits the page-number byte into ranges, and says of 0x40-0x5D
	 * verbatim: "Common Data Pages. The common data pages have their
	 * formats defined. Use of these pages is defined by the transmission
	 * type of the ANT channel parameter." Transmission type - NOT device
	 * type. In that range and only that range, the layout does not depend
	 * on the profile, so reading it from the payload is not a guess about
	 * the device, it is the keying the document specifies. The rule above
	 * and this exception are the same rule stated twice: decode a page the
	 * way its OWNER says it is keyed. Table 4-1's other rows (0x00-0x3F
	 * "ANT+ Alliance Device Type Specific", 0x70-0x7F and 0xE0-0xFF
	 * manufacturer specific) are keyed on the device type, which is why the
	 * exception stops dead at 0x5D.
	 *
	 * Consequence, worth stating because it is a small change with a large
	 * blast radius: EVERY bound channel now feeds a second decoder, on
	 * every broadcast, regardless of device type. That is what makes a
	 * weather-reporting bike light or power meter work
	 * (radiant_common_adapter.h), and it is why radiant_bridge.h reserves a
	 * separate field_id block for the two-producers-one-source case.
	 *
	 * THE EXCEPTION IS COMPILED ONLY WITH CONFIG_ANT_DONGLE_PROFILES_EXTRA.
	 * Everything from here to the end of the common-page block is inside
	 * that guard, because the decoder it calls is one of the decoders the
	 * symbol links (see this file's header, and the symbol's help in
	 * Kconfig, for why bridge.conf must not grow it). The argument above is
	 * unconditional and is why the path exists AT ALL; the #ifdef is only
	 * about which images carry it.
	 */
#ifdef CONFIG_ANT_DONGLE_PROFILES_EXTRA
	page = msg->data[1];

	/*
	 * THE ONE PLACE THE DEVICE TYPE STILL HAS TO BE CONSULTED BEFORE THE
	 * RANGE TEST, AND IT IS NOT A CONTRADICTION OF THE PARAGRAPH ABOVE.
	 *
	 * Heart rate (0x78) carries a page-change TOGGLE in bit 7 of the page
	 * byte, on every page it sends INCLUDING the common ones -
	 * tools/ant_pages.py's decode_hr() states this and masks the same bit
	 * for the same reason ("a decoder that dispatched on the raw byte would
	 * see each page under two different numbers and find neither"). So on a
	 * strap, page 84 arrives as 0x54 or 0xD4 depending on where the toggle
	 * happens to be, and 0xD4 is not in any range Table 4-1 defines.
	 *
	 * Without this mask the common path would work on every device type
	 * except the single most common ANT+ sensor there is, and it would do
	 * so intermittently - roughly half the broadcasts - which is the worst
	 * possible failure shape to debug on a bench.
	 *
	 * This is masking a bit the PROFILE defines, not choosing a decoder from
	 * the payload. The page number underneath is still the common page
	 * number, still keyed on transmission type, and still handled by the
	 * device-type-independent path below.
	 */
	if (b->devtype == 0x78u) {
		page &= 0x7Fu;
#ifdef CONFIG_ANT_DONGLE_RD_LINK
		/* Page 4 byte [1] (the RD frequency enum) and a strap's page
		 * 0x4A reply, for src/rd_link.c: copied, then on as before. */
		rd_link_on_hr_page(source, page, &msg->data[1]);
#endif
	}

	/*
	 * BIKE SPEED AND CADENCE NEVER CARRY A COMMON PAGE, and the combined
	 * sensor cannot: 0x79 has no page byte at all, byte [0] is the low half
	 * of the cadence event time, so about 12 % of its frames land in
	 * 0x40-0x5D and would be handed to radiant_common_adapter as page 80 or
	 * 84 garbage. 0x7A/0x7B define pages 0-3 only (bit 7 a toggle) and no
	 * common pages, but a legacy sensor's byte [0] is undefined until it
	 * has changed once (radiant_profile_bsc.h, trap 2) and can land in that
	 * range too, so all three device types skip the path.
	 *
	 * REACHABLE FOR 0x7B ONLY, with CONFIG_ANT_DONGLE_BIKE_SPEED (default
	 * n): a binding only comes from self_channels.c's search rows (and
	 * their flash restore), and 0x79 and 0x7A have none. Whoever adds
	 * those needs a dispatch branch at the marker below, on the same
	 * bsc_adapters[], and the rows behind a default-off Kconfig (each
	 * costs one search timeout per sweep). The test is not #ifdef'd: a
	 * 0x7B binding restored from flash into a build without the option
	 * must skip the common path too.
	 */
	if (b->devtype != RADIANT_PROFILE_BSC_DEVICE_TYPE_COMBINED &&
	    b->devtype != RADIANT_PROFILE_BSC_DEVICE_TYPE_CADENCE &&
	    b->devtype != RADIANT_PROFILE_BSC_DEVICE_TYPE_SPEED &&
	    radiant_common_adapter_is_common_page(page)) {
		/*
		 * Handed over with byte [0] already de-toggled, so the adapter
		 * never has to know that one profile decorates the page number.
		 * Eight bytes on the stack, in a function that is already
		 * copying a frame, and it keeps radiant_common_adapter.c free
		 * of a device-type special case that would exist solely to
		 * undo one.
		 */
		uint8_t body[8];

		memcpy(body, &msg->data[1], sizeof(body));
		body[0] = page;

		(void)radiant_common_adapter_decode(&common_adapters[source],
						    source, body,
						    ant_bridge_now_us());
#ifdef CONFIG_ANT_DONGLE_RADAR
		/*
		 * Common page 87 is ALSO the radar profile's error state
		 * (Bike Radar 6.3.2/6.10.4): its arrival clears the targets
		 * and shows "unavailable" (6.4.2), so the radar adapter must
		 * see it. This is the device type naming what a common page
		 * means for it, not a payload-chosen decoder.
		 */
		if (b->devtype == RADIANT_PROFILE_RADAR_DEVICE_TYPE &&
		    page == RADIANT_PROFILE_RADAR_PAGE_ERROR) {
			(void)radiant_radar_adapter_decode(&radar_adapters[source],
							   source, body,
							   ant_bridge_now_us());
		}
#endif
		/*
		 * Returned, not fallen through. A common page has no
		 * device-type-specific meaning by construction, so handing it
		 * on to the profile adapter afterwards could only produce a
		 * misdecode - radiant_hr_adapter_decode() reads bytes [4..7] of
		 * ANY page it is given, so page 84's humidity would publish as
		 * a heart rate.
		 */
		return;
	}
#endif /* CONFIG_ANT_DONGLE_PROFILES_EXTRA */

	/*
	 * Below here: device-type dispatch, as before.
	 *
	 * Running dynamics (0x1E) arrives on its own channel with its own
	 * binding: a standalone pod, or an HR-RD strap's RD channel that
	 * src/rd_link.c bound.
	 *
	 * >>> NEW PROFILE ADAPTERS GO HERE, one `else if` per device type. <<<
	 * Each needs its own per-binding adapter array beside hr_adapters[] and
	 * its own init call in ant_bridge_channel_bind(), for the reason stated
	 * there. Nothing new goes ABOVE the common-range test: a profile adapter
	 * that sees a common page is the bug this restructure exists to remove.
	 *
	 * Bicycle power (0x0B) and fitness equipment (0x11) sharing one adapter
	 * array below is the same rule as power_adapters[]'s declaration above,
	 * not a second decision.
	 */
	if (b->devtype == 0x78u) {
		/* Pages 0x70-0x72 (toggle masked) are RadiANT's compat beacon
		 * and attestation pages, whose bytes [4..7] are tag, not heart
		 * rate - and also a Garmin HRM-Pro's own pages of the same
		 * numbers (docs/radiant-security-compat.md 11.8). Skipped: every
		 * other heart-rate page repeats the rate, so nothing is lost. */
		uint8_t hr_page = msg->data[1] & 0x7Fu;

		if (hr_page < 0x70u || hr_page > 0x72u) {
			(void)radiant_hr_adapter_decode(&hr_adapters[source], source,
							&msg->data[1],
							ant_bridge_now_us());
		}
	}
#ifdef CONFIG_ANT_DONGLE_PROFILES_EXTRA
	else if (b->devtype == 0x0Bu) {
		(void)radiant_power_adapter_decode(&power_adapters[source],
						   source, &msg->data[1],
						   ant_bridge_now_us());
	} else if (b->devtype == 0x11u) {
		(void)radiant_power_adapter_decode_fec(&power_adapters[source],
						       source, &msg->data[1],
						       ant_bridge_now_us());
	} else if (b->devtype == 0x19u) {
		(void)radiant_env_adapter_decode(&env_adapters[source], source,
						 &msg->data[1],
						 ant_bridge_now_us());
	} else if (b->devtype == 0x1Eu) {
		(void)radiant_rd_adapter_decode(&rd_adapters[source], source,
						&msg->data[1], ant_bridge_now_us());
	}
#endif /* CONFIG_ANT_DONGLE_PROFILES_EXTRA */
#ifdef CONFIG_ANT_DONGLE_RADAR
	else if (b->devtype == RADIANT_PROFILE_RADAR_DEVICE_TYPE) {
		(void)radiant_radar_adapter_decode(&radar_adapters[source], source,
						   &msg->data[1],
						   ant_bridge_now_us());
	}
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHTS
	else if (b->devtype == RADIANT_PROFILE_LIGHT_DEVICE_TYPE) {
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
		light_ctrl_on_page(source, &msg->data[1]);
#endif
		(void)radiant_light_adapter_decode(&light_adapters[source], source,
						   &msg->data[1],
						   ant_bridge_now_us());
	}
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_SPEED
	else if (b->devtype == RADIANT_PROFILE_BSC_DEVICE_TYPE_SPEED) {
		/* Every page: bytes [4..7] are the wheel event on all of them. */
		(void)radiant_bsc_adapter_decode_speed(&bsc_adapters[source], source,
						       &msg->data[1],
						       ant_bridge_now_us());
	}
#endif
}
