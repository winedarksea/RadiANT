/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A receiver's BLE half, compiled and never run (radiant.ble_build.central
 * is build-only): the reference central opens a pairing window at boot,
 * every subscribed measurement goes through radiant_ble_source onto the
 * sample bus, and a zbus listener sees each drained sample with its
 * transport. radiant/samples/dual_receiver is the same with ANT+ beside it.
 */

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/zbus/zbus.h>

#include <radiant/radiant_ble_central.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_zbus_sink.h>

static void on_sample(const struct zbus_channel *chan)
{
	const struct radiant_zbus_sample *m = zbus_chan_const_msg(chan);

	printk("src %u tr %u field 0x%02x = %lld e%d\n", m->sample.source,
	       m->transport, m->sample.field_id, (long long)m->sample.raw,
	       m->sample.exp);
}

ZBUS_LISTENER_DEFINE(central_build_listener, on_sample);
ZBUS_CHAN_ADD_OBS(radiant_sample_chan, central_build_listener, 0);

int main(void)
{
	int rc = bt_enable(NULL);

	if (rc != 0) {
		return 0;
	}
	(void)radiant_ble_central_init();
	(void)radiant_ble_central_pair_window_open(60u);
	for (;;) {
		(void)radiant_bridge_drain();
		k_sleep(K_MSEC(250));
	}
	return 0;
}
