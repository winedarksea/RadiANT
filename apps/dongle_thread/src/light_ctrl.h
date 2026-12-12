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
 * One light at a time (L2). A request for another light takes the
 * controller over; the first light then drops its network on its own 2 min
 * timeout (5.2.5).
 */

#ifndef LIGHT_CTRL_H_
#define LIGHT_CTRL_H_

#include <stdint.h>

#include <radiant/radiant_ant.h>

#include "light_ctrl_cmd.h"

/* Any thread. 0, or -ENOBUFS when the queue (4) is full. The result is
 * published either way. */
int light_ctrl_request(const struct light_ctrl_req *r);

/* A broadcast page from a bound 0x23 source. Event thread. */
void light_ctrl_on_page(uint32_t source, const uint8_t *body);

/* A RESPONSE_EVENT message. Event thread. */
void light_ctrl_on_event(const struct radiant_ant_msg *msg);

/* The self thread's wait between polls, `ms` in all. */
void light_ctrl_idle(uint32_t ms);

/* Where a result goes: mqtt_sink.c when the sink is built, else the log. */
void light_ctrl_publish_result(uint32_t source, uint8_t op, const char *result);

#endif /* LIGHT_CTRL_H_ */
