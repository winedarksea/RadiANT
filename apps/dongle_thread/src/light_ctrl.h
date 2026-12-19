/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_ctrl.h - commanding a bound ANT+ bike light from the dongle
 * (CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL), with radiant_light_controller.
 *
 * Three contexts, the split src/rd_link.c uses:
 * - any thread queues a request: light_ctrl_request() (the MQTT command
 *   topic, see light_ctrl_cmd.h);
 * - the RX tap (radiant's event thread) only copies what it heard:
 *   light_ctrl_on_page(), light_ctrl_on_event();
 * - src/self_channels.c's polling thread owns the controller and makes every
 *   radiant_ant_* call: light_ctrl_idle() stands in for its 1 s sleep, and
 *   polls every 125 ms while a command or a transfer is in flight.
 *
 * One controller per light, up to LIGHT_CTRL_SLOTS, one request at a time.
 * A light the dongle connected keeps its slot (and its keep-alive) while it
 * is connected; a request for one more light takes an idle slot, or is
 * answered "busy".
 *
 * A network (L3): "connect" makes a light a main light; "join <main uuid>"
 * on another light's topic grows the main light by one secondary and
 * connects the light as that secondary, on its own channel (5.2.6.1, as the
 * Edge does). Each light must be bound and pinned to a self channel. A
 * secondary's "mode"/"off" then go through its main light with its index;
 * "mode N all"/"off all" on the main light's topic reach every light.
 *
 * "sync off"/"sync on": group sync across riders (RadiANT page 0xFA), on the
 * light's own channel. On a main light's topic it is the whole network's
 * (index 1: the main light carries it to its secondaries). A light without
 * it never echoes: "failed".
 */

#ifndef LIGHT_CTRL_H_
#define LIGHT_CTRL_H_

#include <stdint.h>

#include <radiant/radiant_ant.h>

#include "light_ctrl_cmd.h"

#define LIGHT_CTRL_SLOTS 4

/* C linkage: the Matter glue (ant_bridge.cpp) queues requests too. */
#ifdef __cplusplus
extern "C" {
#endif

/* Any thread. 0, or -ENOBUFS when the queue (4) is full. The result is
 * published either way. */
int light_ctrl_request(const struct light_ctrl_req *r);

/* A broadcast page from a bound 0x23 source. Event thread. */
void light_ctrl_on_page(uint32_t source, const uint8_t *body);

/* A RESPONSE_EVENT message. Event thread. */
void light_ctrl_on_event(const struct radiant_ant_msg *msg);

/* The self thread's wait between polls, `ms` in all. */
void light_ctrl_idle(uint32_t ms);

/* Where a result goes: mqtt_sink.c (the option depends on the sink). `uuid`
 * is the request's (struct light_ctrl_req), the light it was queued for, since
 * the binding at `source` may name another light by then; 0 when unchecked. */
void light_ctrl_publish_result(uint32_t source, uint64_t uuid, uint8_t op,
			       const char *result);

#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
/* The brake-light relay (act_ctrl.c): page 34 brake override `setting`
 * (RADIANT_PROFILE_LIGHT_BRAKE_FORCE or _CANCEL) to every main light this
 * dongle connected. Self-channel thread. The number of lights sent to; 0
 * when it connected none; -EBUSY when every one's controller was busy. */
int light_ctrl_brake(uint8_t setting);
#endif

#ifdef __cplusplus
}
#endif

#endif /* LIGHT_CTRL_H_ */
