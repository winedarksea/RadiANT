/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_ctrl.h - the dongle as a RadiANT controller of bound Equipment
 * Components (CONFIG_ANT_DONGLE_ECOMP_CONTROL): a fan, brake, tire, aero
 * element, strength machine, dropper, suspension element or gear changer
 * that src/self_channels.c bound and pinned to a self channel.
 *
 * What it adds, on the kernel-free modules beside it:
 *   - a controller slot per component (CONFIG_ANT_DONGLE_ECOMP_SLOTS), each
 *     an act_link (act_link.h): RadiANT pairing through the component's
 *     configuration window, then Request Control and Set Controller Role
 *     (head unit by default, or bike coordinator); the pairing is kept in
 *     settings under "ecomp/<uuid>", and while an old slot is still to be
 *     removed after pairing again, that one under "ecomp/<uuid>/old";
 *   - MQTT, on the topics act_text.h lists (tools/example_aero_automation.py's
 *     CONTRACT): commands and their results, the component's retained
 *     state document (page 1, and the measurement records with age and
 *     validity), groups and presets across kinds (act_coord.h);
 *   - the brake-light relay of future-components 3.8 (act_relay.h) onto the
 *     main lights src/light_ctrl.c connected, when that is on too;
 *   - a bridge adapter for every kind: page values and measurement records
 *     onto the sample bus (field ids in act_kind.h), and "available".
 *
 * Three contexts, light_ctrl.h's split:
 *   - the RX tap (radiant's event thread) only copies and posts samples:
 *     act_ctrl_on_page(), act_ctrl_on_burst(), act_ctrl_on_event();
 *   - src/self_channels.c's polling thread owns the links and makes every
 *     radiant_ant_* call: act_ctrl_idle() stands in for its 1 s wait;
 *   - mqtt_sink.c's keepalive thread hands commands in and takes results
 *     and state documents out: act_ctrl_mqtt_in(), act_ctrl_mqtt_out().
 *
 * A RESTART result (a component that power-cycled answers with a new
 * page 48 session id while a command was outstanding): the command is
 * reported once on act/result as "<command> failed 10" (10: restart) and
 * is NOT sent again, since a relative command must not run twice; the link asks for
 * control again before the next one. The session id itself is taken as
 * radiant_act_controller takes it (owner question C2/C3 is open there).
 *
 * A command that went out and never answered is reported "unknown" (it may
 * have run); one that never went out "lost" (tools/example_aero_automation
 * .py's CONTRACT). A client resends neither blindly if it is relative.
 */
#ifndef ACT_CTRL_H_
#define ACT_CTRL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_ant.h>

#ifdef __cplusplus
extern "C" {
#endif

/* True for the device types of the component kinds this image knows. */
bool act_ctrl_is_component(uint8_t device_type);

/* A broadcast page (8 bytes) from bound source `source` on `channel`. Event
 * thread. */
void act_ctrl_on_page(uint32_t source, uint8_t channel, uint8_t device_type,
		      const uint8_t *body);
/* A BURST_DATA message on any channel. Event thread. */
void act_ctrl_on_burst(const struct radiant_ant_msg *msg);
/* A RESPONSE_EVENT message. Event thread. */
void act_ctrl_on_event(const struct radiant_ant_msg *msg);
/* Binding `source` was (re)bound to a channel: its adapter starts over. */
void act_ctrl_source_bound(uint32_t source);

/* The self thread's wait between polls, `ms` in all (light_ctrl_idle()
 * inside it when bike light control is on). */
void act_ctrl_idle(uint32_t ms);

/* A PUBLISH on one of the topics act_ctrl_mqtt_topics() names. Keepalive
 * thread. */
void act_ctrl_mqtt_in(const char *topic, size_t topic_len, const char *payload, size_t len);
/* True when `topic` is one of ours. */
bool act_ctrl_mqtt_topic(const char *topic, size_t len);
/* The subscriptions: `i` 0 and 1; NULL past the last. */
const char *act_ctrl_mqtt_sub(uint8_t i);
/* Publish what is due through `publish` (topic, payload, retain).
 * Keepalive thread, connected. */
void act_ctrl_mqtt_out(int (*publish)(const char *topic, const char *payload, bool retain));

#ifdef __cplusplus
}
#endif

#endif /* ACT_CTRL_H_ */
