/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against radiant_zbus_sink.h.
 *
 * Covers: every drained sample reaches a zbus listener on
 * radiant_sample_chan unchanged, with its binding's transport (BLE for a
 * radiant_ble_source row, ANT for an ANT row, NONE for an unbound source).
 */

#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>
#include <zephyr/zbus/zbus.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_ble_source.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_zbus_sink.h>

#define ZCAP_MAX 16

static struct radiant_zbus_sample zcap[ZCAP_MAX];
static uint32_t zcap_n;

static void zcap_cb(const struct zbus_channel *chan)
{
	const struct radiant_zbus_sample *m = zbus_chan_const_msg(chan);

	if (zcap_n < ZCAP_MAX) {
		zcap[zcap_n++] = *m;
	}
}

ZBUS_LISTENER_DEFINE(test_zbus_listener, zcap_cb);
ZBUS_CHAN_ADD_OBS(radiant_sample_chan, test_zbus_listener, 0);

static void zreset(void *unused)
{
	ARG_UNUSED(unused);
	radiant_bridge_reset();
	radiant_binding_init();
	radiant_ble_source_reset();
	memset(zcap, 0, sizeof(zcap));
	zcap_n = 0u;
}

static void post(uint32_t source, int64_t raw)
{
	struct radiant_sample s = {
		.source = source,
		.field_id = 0u,
		.field_type = RADIANT_FIELD_HEART_RATE,
		.raw = raw,
		.t_us = 1234u,
	};

	radiant_bridge_post(&s);
}

ZTEST(radiant_zbus_sink, test_samples_carry_their_transport)
{
	static const bt_addr_le_t peer = {
		.type = BT_ADDR_LE_PUBLIC,
		.a = { .val = { 9, 8, 7, 6, 5, 4 } },
	};
	struct radiant_ble_source *src;
	uint32_t ant;
	uint32_t ble;
	const uint8_t hr[] = { 0x00, 72 };

	zassert_equal(radiant_binding_bind(4242u, 0x78u, 1u, NULL, &ant), 0);
	src = radiant_ble_source_attach(&peer, RADIANT_BLE_SOURCE_HR);
	zassert_not_null(src);
	ble = radiant_ble_source_binding(src);

	post(ant, 61);
	zassert_equal(radiant_ble_source_on_notify(src, 0x2A37u, hr, sizeof(hr),
						   5000u), 1);
	post(7u, 3); /* bound to nothing */
	zassert_equal(radiant_bridge_drain(), 3u);

	zassert_equal(zcap_n, 3u);
	zassert_equal(zcap[0].sample.source, ant);
	zassert_equal(zcap[0].sample.raw, 61);
	zassert_equal(zcap[0].sample.t_us, 1234u);
	zassert_equal(zcap[0].transport, RADIANT_BINDING_TRANSPORT_ANT);

	zassert_equal(zcap[1].sample.source, ble);
	zassert_equal(zcap[1].sample.field_type, RADIANT_FIELD_HEART_RATE);
	zassert_equal(zcap[1].sample.raw, 72);
	zassert_equal(zcap[1].sample.t_us, 5000u);
	zassert_equal(zcap[1].transport, RADIANT_BINDING_TRANSPORT_BLE);

	zassert_equal(zcap[2].transport, RADIANT_ZBUS_TRANSPORT_NONE);
	zassert_equal(radiant_zbus_sink_dropped(), 0u);
}

ZTEST_SUITE(radiant_zbus_sink, NULL, NULL, zreset, NULL, NULL);
