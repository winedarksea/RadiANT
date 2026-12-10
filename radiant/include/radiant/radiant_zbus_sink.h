/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_zbus_sink.h - bridge samples republished on a zbus channel
 * (CONFIG_RADIANT_ZBUS_SINK).
 *
 * A sink like any other (RADIANT_SINK_DEFINE): radiant_bridge_drain() hands
 * it every sample, and it publishes each one on radiant_sample_chan as a
 * struct radiant_zbus_sample. A UI adds a listener or subscriber to that
 * channel instead of writing a sink. The sensor path never sees zbus: the
 * profile adapters, the BLE source and the publishers post to the bridge
 * ring as before, and only the drain (thread context) publishes here.
 *
 * The transport travels with the sample because the bridge's record has no
 * room for it and a UI wants to show "BLE" or "ANT+" beside a value; it is
 * read from the binding table at publish time (RADIANT_ZBUS_TRANSPORT_NONE
 * for a source with no binding, such as the bus's own diagnostics).
 */

#ifndef RADIANT_ZBUS_SINK_H_
#define RADIANT_ZBUS_SINK_H_

#include <stdint.h>

#include <zephyr/zbus/zbus.h>

#include <radiant/radiant_bridge.h>

#ifdef __cplusplus
extern "C" {
#endif

/* struct radiant_zbus_sample::transport when the source has no binding. */
#define RADIANT_ZBUS_TRANSPORT_NONE 0xFFu

struct radiant_zbus_sample {
	struct radiant_sample sample;
	uint8_t transport; /* RADIANT_BINDING_TRANSPORT_*, or _NONE above */
};

ZBUS_CHAN_DECLARE(radiant_sample_chan);

/* Samples not published because the channel stayed busy past
 * CONFIG_RADIANT_ZBUS_SINK_TIMEOUT_MS. */
uint32_t radiant_zbus_sink_dropped(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ZBUS_SINK_H_ */
