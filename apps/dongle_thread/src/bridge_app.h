/* SPDX-License-Identifier: Apache-2.0 */
/*
 * bridge_app.h - the application half of the RadiANT sample bus.
 *
 * radiant/src/bridge/ is the bus, the binding table, the rule evaluator and
 * the liveness table, and it reaches no radiant header and no radiant_ant_* header at
 * all - that is a property radiant/tests/CMakeLists.txt states as the reason
 * those files are compiled where they are. Everything in THIS directory is the
 * other side of that line: it is allowed to know about ANT channels, about
 * radiant_ant_*, about sockets and about buttons.
 *
 * Four files sit behind it:
 *   bridge_pump.c    - the drain thread and the 1 Hz liveness tick. Nothing
 *                      called radiant_bridge_drain() anywhere in the tree
 *                      before this file existed.
 *   rx_tap.c         - the ingest point: ANT broadcasts -> struct radiant_sample.
 *   self_channels.c  - wildcard slave channels and the pairing window.
 *   mqtt_sink.c      - one RADIANT_SINK_DEFINE onto an MQTT broker.
 */

#ifndef BRIDGE_APP_H_
#define BRIDGE_APP_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * THE ONE CLOCK. Every t_us on the bus and every now_us handed to
 * radiant_liveness_tick() comes from here, and if those two ever came from
 * different clocks the liveness table would either expire everything at once
 * or nothing ever - neither of which announces itself. One function, so there
 * is one place to be wrong.
 *
 * k_uptime_ticks() rather than k_uptime_get(): the tick counter is the
 * finest-grained monotonic source Zephyr offers portably, and converting once
 * here keeps the conversion out of the RX path's arithmetic.
 */
uint64_t ant_bridge_now_us(void);

/*
 * The channel -> binding map the RX tap consults. This is where
 * docs/radiant-bridge.md section 10.1 rule 1 ("no promiscuous ingest, ever")
 * is enforced in code rather than in prose: a broadcast arriving on a channel
 * with no entry here is DROPPED, whatever it contains. Binding is the act of
 * adding an entry, and only self_channels.c's pairing window does that.
 *
 * Returns 0, or -EINVAL for a channel outside the allocation.
 */
int  ant_bridge_channel_bind(uint8_t channel, uint32_t source);
void ant_bridge_channel_unbind(uint8_t channel);

/* RADIANT_BINDING_NONE if the channel carries no binding. */
uint32_t ant_bridge_channel_source(uint8_t channel);

/* How many broadcasts the tap has dropped for want of a binding. Exposed
 * because "the bridge is silent" and "the bridge is dropping everything on
 * purpose" look identical from outside, and this is the number that tells
 * them apart. */
uint32_t ant_bridge_unbound_drops(void);

/* The adapters' time rules: the bike radar's 2 s target timeout (spec 6.4.1)
 * for every bound 0x28 binding and the bike light's 2 s AVAILABLE timeout for
 * every bound 0x23. Called from bridge_pump.c's loop; a no-op without
 * CONFIG_ANT_DONGLE_RADAR and CONFIG_ANT_DONGLE_BIKE_LIGHTS. */
void ant_bridge_timeout_tick(uint64_t now_us);

/*
 * Open the pairing window (CONFIG_ANT_DONGLE_PAIRING_WINDOW_S seconds) as
 * though the button had been pressed. Exists so that a shell command or a
 * future host message has one entry point rather than reaching into
 * self_channels.c's state; the button is not the only legitimate way for a
 * user to say "yes, this one", it is only the one a bare DK has.
 *
 * Compiled only when CONFIG_ANT_DONGLE_SELF_CHANNELS > 0.
 */
void self_channels_open_pairing_window(void);

/*
 * Open the pairing window for ONE profile: every self channel searches only
 * the discovery rows of `device_type` (src/self_rows.h) until the window
 * closes. 0 is every row, as self_channels_open_pairing_window(). -ENOENT,
 * and nothing opened, when this build has no row of that type. Any thread;
 * the next press of sw0 (or any plain opening) searches every row again.
 *
 * Compiled only when CONFIG_ANT_DONGLE_SELF_CHANNELS > 0.
 */
int self_channels_open_pairing_window_for(uint8_t device_type);

/*
 * Whether the pairing window is open now, and closing it early. Both are a
 * single atomic and callable from any thread, including CHIP's: the Matter
 * ANT+ Discovery switch (src/matter/ant/discovery_switch.cpp) mirrors the
 * first and turns the second on when a controller switches it off. Closing
 * ends the window as expiry does; the poll logs "pairing window closed".
 *
 * Compiled only when CONFIG_ANT_DONGLE_SELF_CHANNELS > 0.
 */
bool self_channels_pairing_window_open(void);
void self_channels_close_pairing_window(void);

/*
 * A USER unbind of `source` is about to be announced: self_channels.c calls
 * this, on its own thread, just before radiant_bridge_binding_changed(source,
 * NULL) for a long press or a pairing-window eviction - never for a
 * host-takeover release, which also unbinds. A weak no-op in self_channels.c;
 * the Matter bridge (ant_bridge.cpp) defines it to tell the two apart.
 */
void self_channels_on_user_unbind(uint32_t source);

#ifdef __cplusplus
}
#endif

#endif /* BRIDGE_APP_H_ */
