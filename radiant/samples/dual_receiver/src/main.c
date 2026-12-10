/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A dual ANT+/BLE receiver: the shape of a watch or head unit.
 *
 * ANT+: three receive channels (heart rate 0x78, bicycle power 0x0B, bike
 * speed and cadence 0x79), each accepting the first sensor it hears. Each
 * sensor is bound in the binding table and its messages go through the
 * profile adapter onto the sample bus.
 *
 * BLE: the reference central (radiant_ble_central.h). A pairing window is
 * open for PAIR_WINDOW_S after boot; a Heart Rate, Cycling Power or CSC
 * sensor advertising in it is connected, bonded and subscribed, and its
 * notifications go through radiant_ble_source onto the same bus. A bonded
 * sensor reconnects after a power cycle with no window.
 *
 * Every sample is printed by a zbus listener on radiant_sample_chan, with
 * its transport, so an ANT+ heart rate and a BLE heart rate show up as the
 * same field of the same type, side by side.
 *
 * THREADS. radiant_ant_on_message() runs on RadiANT's preemptible event
 * thread and only calls the adapters (ISR-safe). The binding table has no
 * lock, so every bind runs in a cooperative thread: ANT+ binds on the system
 * workqueue (bind_work), BLE binds in the host's callbacks. The main thread
 * drains the bus and ticks liveness.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/zbus/zbus.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_binding.h>
#include <radiant/radiant_ble_central.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_bsc_adapter.h>
#include <radiant/radiant_hr_adapter.h>
#include <radiant/radiant_liveness.h>
#include <radiant/radiant_power_adapter.h>
#include <radiant/radiant_zbus_sink.h>

#define PAIR_WINDOW_S 60u
#define ANT_NETWORK   0u
#define ANT_RF_FREQ   57u /* 2457 MHz, ANT+ */

/* The ANT+ network key. Without it a channel hears nothing. */
static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

/* Extended data after the channel byte and eight payload bytes:
 * flag byte, then device number (2), device type, transmission type. */
#define EXT_FLAGS_OFFSET 9u
#define EXT_FLAG_DEVICE  0x80u

enum { CH_HR, CH_POWER, CH_BSC, CH_COUNT };

struct ant_rx {
	uint8_t devtype;
	uint16_t period;
	atomic_t bound;   /* source is valid */
	atomic_t pending; /* a bind is queued */
	uint16_t devnum;
	uint8_t trans;
	uint32_t source;
	int64_t full_logged_ms; /* last "table full" message, bind_work only */
	union {
		struct radiant_hr_adapter hr;
		struct radiant_power_adapter power;
		struct radiant_bsc_adapter bsc;
	} a;
};

static struct ant_rx rx[CH_COUNT] = {
	[CH_HR] = { .devtype = 0x78u, .period = 8070u },
	[CH_POWER] = { .devtype = 0x0Bu, .period = 8182u },
	[CH_BSC] = { .devtype = 0x79u, .period = 8086u },
};

static uint64_t now_us(void)
{
	return k_ticks_to_us_floor64(k_uptime_ticks());
}

/* ── ANT+ ───────────────────────────────────────────────────────────────── */

static void bind_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	for (size_t ch = 0u; ch < CH_COUNT; ch++) {
		struct ant_rx *r = &rx[ch];
		uint32_t source;

		if (!atomic_get(&r->pending) || atomic_get(&r->bound)) {
			continue;
		}
		if (radiant_binding_bind(r->devnum, r->devtype, r->trans, NULL,
					 &source) != 0) {
			int64_t now = k_uptime_get();

			/* Let the next packet queue another try: a row may
			 * free up (a BLE peer forgotten). Say so at most every
			 * 10 s, not at the packet rate. */
			if (r->full_logged_ms == 0 || now - r->full_logged_ms >= 10000) {
				r->full_logged_ms = (now != 0) ? now : 1;
				printk("ANT+ 0x%02x %u: binding table full\n",
				       r->devtype, r->devnum);
			}
			atomic_set(&r->pending, 0);
			continue;
		}
		(void)radiant_binding_set_period(source, r->period);
		r->source = source;
		atomic_set(&r->bound, 1);
		radiant_bridge_binding_changed(source, radiant_binding_get(source));
		printk("ANT+ 0x%02x device %u bound as source %u\n", r->devtype,
		       r->devnum, source);
	}
}

static K_WORK_DEFINE(bind_work, bind_fn);

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	struct ant_rx *r;
	const uint8_t *body;
	uint64_t t = now_us();

	if ((msg->id != RADIANT_WIRE_MESG_BROADCAST_DATA_ID &&
	     msg->id != RADIANT_WIRE_MESG_EXT_BROADCAST_DATA_ID) ||
	    msg->len < EXT_FLAGS_OFFSET || msg->data[0] >= CH_COUNT) {
		return;
	}
	r = &rx[msg->data[0]];
	body = &msg->data[1];

	if (!atomic_get(&r->bound)) {
		if (msg->len >= EXT_FLAGS_OFFSET + 5u &&
		    (msg->data[EXT_FLAGS_OFFSET] & EXT_FLAG_DEVICE) != 0u &&
		    atomic_cas(&r->pending, 0, 1)) {
			r->devnum = msg->data[EXT_FLAGS_OFFSET + 1u] |
				    ((uint16_t)msg->data[EXT_FLAGS_OFFSET + 2u] << 8);
			r->trans = msg->data[EXT_FLAGS_OFFSET + 4u];
			(void)k_work_submit(&bind_work);
		}
		return;
	}

	switch (msg->data[0]) {
	case CH_HR:
		(void)radiant_hr_adapter_decode(&r->a.hr, r->source, body, t);
		break;
	case CH_POWER:
		(void)radiant_power_adapter_decode(&r->a.power, r->source, body, t);
		break;
	case CH_BSC:
		(void)radiant_bsc_adapter_decode_combined(&r->a.bsc, r->source,
							  body, t);
		break;
	default:
		break;
	}
}

#define TRY(call)                                                       \
	do {                                                            \
		radiant_ant_err_t rc_ = (call);                         \
		if (rc_ != RADIANT_WIRE_RESPONSE_NO_ERROR) {            \
			printk("%s failed: 0x%02x\n", #call, rc_);      \
			return -EIO;                                    \
		}                                                       \
	} while (0)

static int ant_start(void)
{
	radiant_hr_adapter_init(&rx[CH_HR].a.hr);
	radiant_power_adapter_init(&rx[CH_POWER].a.power);
	radiant_bsc_adapter_init(&rx[CH_BSC].a.bsc, 0u, 0u);

	TRY(radiant_ant_init());
	TRY(radiant_ant_network_address_set(ANT_NETWORK, ant_plus_key));
	TRY(radiant_ant_lib_config_set(RADIANT_WIRE_LIB_CONFIG_MESG_OUT_INC_DEVICE_ID));
	for (uint8_t ch = 0u; ch < CH_COUNT; ch++) {
		TRY(radiant_ant_channel_assign(ch, RADIANT_WIRE_CHANNEL_TYPE_SLAVE,
					       ANT_NETWORK, 0u));
		/* Device number 0 and transmission type 0: any sensor. */
		TRY(radiant_ant_channel_id_set(ch, 0u, rx[ch].devtype, 0u));
		TRY(radiant_ant_channel_period_set(ch, rx[ch].period));
		TRY(radiant_ant_channel_radio_freq_set(ch, ANT_RF_FREQ));
		TRY(radiant_ant_channel_search_timeout_set(ch, 0xFFu));
		TRY(radiant_ant_channel_open(ch));
	}
	return 0;
}

/* ── The sample printer ─────────────────────────────────────────────────── */

static void on_sample(const struct zbus_channel *chan)
{
	const struct radiant_zbus_sample *m = zbus_chan_const_msg(chan);
	const struct radiant_binding *b = radiant_binding_get(m->sample.source);
	const char *tr = (m->transport == RADIANT_BINDING_TRANSPORT_BLE) ? "BLE " :
			 (m->transport == RADIANT_BINDING_TRANSPORT_ANT) ? "ANT+" :
									   "-   ";

	printk("%s 0x%02x #%-5u src %u field 0x%02x type 0x%02x = %lld e%d%s\n",
	       tr, (b != NULL) ? b->devtype : 0u, (b != NULL) ? b->devnum : 0u,
	       m->sample.source, m->sample.field_id, m->sample.field_type,
	       (long long)m->sample.raw, m->sample.exp,
	       (m->sample.flags & RADIANT_SAMPLE_STALE) ? " STALE" : "");
}

ZBUS_LISTENER_DEFINE(dual_receiver_printer, on_sample);
ZBUS_CHAN_ADD_OBS(radiant_sample_chan, dual_receiver_printer, 0);

/* ── Main ───────────────────────────────────────────────────────────────── */

int main(void)
{
	int rc;

	radiant_binding_init();

	rc = bt_enable(NULL);
	if (rc != 0) {
		printk("bt_enable failed (%d)\n", rc);
		return 0;
	}
	(void)settings_load();

	if (ant_start() != 0) {
		return 0;
	}

	rc = radiant_ble_central_init();
	if (rc != 0) {
		printk("central init failed (%d)\n", rc);
	}
	rc = radiant_ble_central_pair_window_open(PAIR_WINDOW_S);
	printk("BLE pairing window: %s\n",
	       (rc == 0) ? "open for 60 s" : "not opened (bonds full)");

	for (;;) {
		(void)radiant_bridge_drain();
		(void)radiant_liveness_tick(now_us());
		k_sleep(K_MSEC(100));
	}
	return 0;
}
