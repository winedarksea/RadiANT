/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_zbus_sink.c - see radiant_zbus_sink.h.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/zbus/zbus.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_zbus_sink.h>

#ifdef CONFIG_RADIANT_ZBUS_SINK_TIMEOUT_MS
#define PUB_TIMEOUT K_MSEC(CONFIG_RADIANT_ZBUS_SINK_TIMEOUT_MS)
#else
#define PUB_TIMEOUT K_MSEC(10)
#endif

ZBUS_CHAN_DEFINE(radiant_sample_chan, struct radiant_zbus_sample, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(0));

static atomic_t dropped;

uint32_t radiant_zbus_sink_dropped(void)
{
	return (uint32_t)atomic_get(&dropped);
}

static void zbus_sink_publish(const struct radiant_sample *s)
{
	const struct radiant_binding *b = radiant_binding_get(s->source);
	struct radiant_zbus_sample msg = {
		.sample = *s,
		.transport = (b != NULL) ? b->transport
					 : RADIANT_ZBUS_TRANSPORT_NONE,
	};

	if (zbus_chan_pub(&radiant_sample_chan, &msg, PUB_TIMEOUT) != 0) {
		atomic_inc(&dropped);
	}
}

RADIANT_SINK_DEFINE(radiant_zbus_sink, NULL, zbus_sink_publish, NULL);
