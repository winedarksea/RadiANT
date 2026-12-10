/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The radiant_ble_central variant of the test central
 * (radiant.bsim.central_rc, CONFIG_RADIANT_BLE_CENTRAL=y). The module's own
 * central does the scan, connect, bond, discovery, subscription and bonded
 * reconnect; radiant_ble_source turns each notification into bridge
 * samples; this file only reads the samples off the bus with a sink and
 * checks them against what the peripheral injected (loop_values.h).
 *
 * A separate image from central_tests.c on purpose: radiant_ble_central's
 * connection callbacks are static (BT_CONN_CB_DEFINE), so in the same image
 * it would take over every central-role connection, including the raw ones
 * the control-point and ATT-error tests need.
 *
 * The test (central_rc / periph_rc):
 *   1. pairing window open: the central finds the peripheral by its HRS, CPS
 *      and CSCS UUIDs, bonds, subscribes to all three measurements, and
 *      their samples carry the injected values (heart rate 142 bpm, power
 *      250 W, a crank cadence from the injected event times);
 *   2. the central's window is closed and the peripheral drops the link;
 *      the bonded peer comes back through the controller's accept list
 *      (bt_conn_le_create_auto) with no window on either side, the host
 *      resubscribes it, and samples flow again.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_ble_central.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_bsc_adapter.h>
#include <radiant/radiant_hr_adapter.h>
#include <radiant/radiant_power_adapter.h>

#include "loop_bst.h"

#define DEVTYPE_HR    0x78u
#define DEVTYPE_POWER 0x0Bu
#define DEVTYPE_BSC   0x79u

/* What the sink saw, per device type. Written by radiant_bridge_drain(),
 * which this file calls from the test thread. */
struct seen {
	uint32_t count;      /* samples of the checked field */
	int64_t last;        /* its last value, in the field's SI unit (scaled) */
	uint32_t bad;        /* samples of that field off the expected value */
};

static struct seen hr_bpm;      /* RADIANT_HR_FIELD_COMPUTED_BPM, bpm */
static struct seen pw_watts;    /* RADIANT_POWER_FIELD_INST_POWER, W */
static struct seen bsc_cadence; /* RADIANT_BSC_FIELD_CADENCE, mHz */
static uint32_t ble_rows;       /* samples whose binding is a BLE row */

/* raw x 10^exp, for exp >= -6, scaled to `unit_exp` (e.g. -3 for milli). */
static int64_t scaled(const struct radiant_sample *s, int unit_exp)
{
	int64_t v = s->raw;
	int e = s->exp - unit_exp;

	for (; e > 0; e--) {
		v *= 10;
	}
	for (; e < 0; e++) {
		v /= 10;
	}
	return v;
}

static void note(struct seen *w, int64_t v, bool ok)
{
	w->count++;
	w->last = v;
	if (!ok) {
		w->bad++;
	}
}

static void publish(const struct radiant_sample *s)
{
	const struct radiant_binding *b = radiant_binding_get(s->source);
	int64_t v;

	if (b == NULL || (s->flags & RADIANT_SAMPLE_STALE) != 0u) {
		return;
	}
	if (b->transport == RADIANT_BINDING_TRANSPORT_BLE) {
		ble_rows++;
	}
	if (b->devtype == DEVTYPE_HR && s->field_id == RADIANT_HR_FIELD_COMPUTED_BPM) {
		v = scaled(s, 0);
		note(&hr_bpm, v, v == LOOP_HR_BPM);
	} else if (b->devtype == DEVTYPE_POWER && s->field_id == RADIANT_POWER_FIELD_INST_POWER) {
		v = scaled(s, 0);
		note(&pw_watts, v, v == LOOP_CPS_POWER_W);
	} else if (b->devtype == DEVTYPE_BSC && s->field_id == RADIANT_BSC_FIELD_CADENCE) {
		/* One crank revolution per LOOP_CSC_CRANK_T/1024 s of event
		 * time: 1024/1000 Hz = 1024 mHz. */
		v = scaled(s, -3);
		note(&bsc_cadence, v, v >= 1014 && v <= 1034);
	}
}

RADIANT_SINK_DEFINE(loop_rc_sink, NULL, publish, NULL);

/* Drain the bus until `done()` or LOOP_CENTRAL timeout. */
static void drain_until(bool (*done)(void), uint32_t timeout_ms, const char *what)
{
	int64_t end = k_uptime_get() + timeout_ms;

	while (!done()) {
		LOOP_CHECK(k_uptime_get() < end, "timed out: %s", what);
		(void)radiant_bridge_drain();
		k_sleep(K_MSEC(100));
	}
}

static uint32_t hr_base;

static bool all_three(void)
{
	return hr_bpm.count >= 3u && pw_watts.count >= 3u && bsc_cadence.count >= 3u;
}

/* Counted by an observer beside radiant_ble_central's own callbacks: the
 * bonded reconnect can land within a few milliseconds of the disconnect,
 * faster than polling radiant_ble_central_connected() would see the gap. */
static atomic_t links_up;
static atomic_t links_down;

static void obs_connected(struct bt_conn *conn, uint8_t err)
{
	ARG_UNUSED(conn);
	if (err == 0u) {
		atomic_inc(&links_up);
	}
}

static void obs_disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(reason);
	atomic_inc(&links_down);
}

BT_CONN_CB_DEFINE(rc_observer) = {
	.connected = obs_connected,
	.disconnected = obs_disconnected,
};

static bool disconnected(void)
{
	return atomic_get(&links_down) >= 1;
}

static bool resumed(void)
{
	return atomic_get(&links_up) >= 2 && radiant_ble_central_connected() == 1u &&
	       hr_bpm.count >= hr_base + 3u;
}

static void test_rc(void)
{
	int err;

	TEST_START("central_rc");
	radiant_binding_init();
	err = bt_enable(NULL);
	LOOP_CHECK(err == 0, "bt_enable %d", err);
	LOOP_CHECK(radiant_ble_central_init() == 0, "radiant_ble_central_init");
	LOOP_CHECK(radiant_ble_central_pair_window_open(30u) == 0, "pair window");

	/* 1. Found, bonded, subscribed: samples carry the injected values. */
	drain_until(all_three, 20000u, "HR, power and CSC samples");
	printk("central: samples HR %u (last %lld), power %u (last %lld), cadence %u "
	       "(last %lld mHz), BLE-row samples %u\n",
	       hr_bpm.count, (long long)hr_bpm.last, pw_watts.count, (long long)pw_watts.last,
	       bsc_cadence.count, (long long)bsc_cadence.last, ble_rows);
	LOOP_CHECK(radiant_ble_central_connected() == 1u, "connected %u",
		   radiant_ble_central_connected());
	LOOP_CHECK(ble_rows > 0u, "no sample on a BLE binding row");

	/* 2. No window here; the peripheral drops the link and closes its
	 * own. The bond brings it back. */
	radiant_ble_central_pair_window_close();
	drain_until(disconnected, 20000u, "the peripheral's disconnect");
	hr_base = hr_bpm.count;
	printk("central: link dropped, %u HR samples so far\n", hr_base);
	drain_until(resumed, 20000u, "bonded reconnect and resumed samples");
	printk("central: reconnected, %u HR samples\n", hr_bpm.count);

	LOOP_CHECK(hr_bpm.bad == 0u, "%u HR samples off 142 bpm (last %lld)", hr_bpm.bad,
		   (long long)hr_bpm.last);
	LOOP_CHECK(pw_watts.bad == 0u, "%u power samples off 250 W (last %lld)", pw_watts.bad,
		   (long long)pw_watts.last);
	LOOP_CHECK(bsc_cadence.bad == 0u, "%u cadence samples off 1024 mHz (last %lld)",
		   bsc_cadence.bad, (long long)bsc_cadence.last);
	TEST_PASS("central_rc");
	for (;;) {
		(void)radiant_bridge_drain();
		k_sleep(K_MSEC(100));
	}
}

/*
 * Forgetting a bond whose source slots another peer now holds
 * (central_rc_forget / periph_rc_first + periph_rc_second, rc_forget.sh).
 * CONFIG_RADIANT_BLE_SOURCE_MAX is 3, one peer's worth (HR, power, CSC):
 *   1. the first peripheral bonds and streams, then stops advertising and
 *      drops the link: its three sources are detached, still its own;
 *   2. the second peripheral bonds in a new pairing window; with no free
 *      source slot, attach() hands it the first peer's detached three;
 *   3. the first peer's bond is deleted (bt_unpair): the central forgets
 *      that identity's sources. The second peer must keep streaming - a
 *      forget through a handle kept from step 1 would unbind it.
 */
static bt_addr_le_t first_peer;
static uint32_t first_bonds;

static void note_bond(const struct bt_bond_info *info, void *user_data)
{
	ARG_UNUSED(user_data);
	bt_addr_le_copy(&first_peer, &info->addr);
	first_bonds++;
}

static void reset_seen(void)
{
	memset(&hr_bpm, 0, sizeof(hr_bpm));
	memset(&pw_watts, 0, sizeof(pw_watts));
	memset(&bsc_cadence, 0, sizeof(bsc_cadence));
}

static bool streaming_again(void)
{
	return hr_bpm.count >= 5u && pw_watts.count >= 3u && bsc_cadence.count >= 3u;
}

static void test_rc_forget(void)
{
	char addr[BT_ADDR_LE_STR_LEN];
	int err;

	TEST_START("central_rc_forget");
	radiant_binding_init();
	err = bt_enable(NULL);
	LOOP_CHECK(err == 0, "bt_enable %d", err);
	LOOP_CHECK(radiant_ble_central_init() == 0, "radiant_ble_central_init");
	LOOP_CHECK(radiant_ble_central_pair_window_open(15u) == 0, "pair window");

	/* 1. The first peer. */
	drain_until(all_three, 20000u, "the first peer's samples");
	radiant_ble_central_pair_window_close();
	bt_foreach_bond(BT_ID_DEFAULT, note_bond, NULL);
	LOOP_CHECK(first_bonds == 1u, "bonds %u", first_bonds);
	bt_addr_le_to_str(&first_peer, addr, sizeof(addr));
	printk("central: first peer %s bonded and streaming\n", addr);
	drain_until(disconnected, 20000u, "the first peer's disconnect");

	/* 2. The second peer, into the first one's detached source slots. */
	reset_seen();
	LOOP_CHECK(radiant_ble_central_pair_window_open(30u) == 0, "second pair window");
	drain_until(all_three, 40000u, "the second peer's samples");
	radiant_ble_central_pair_window_close();
	printk("central: second peer streaming (HR %u, power %u, cadence %u)\n", hr_bpm.count,
	       pw_watts.count, bsc_cadence.count);

	/* 3. Delete the first peer's bond; the second keeps streaming. */
	err = bt_unpair(BT_ID_DEFAULT, &first_peer);
	LOOP_CHECK(err == 0, "bt_unpair %d", err);
	printk("central: first peer's bond deleted\n");
	(void)radiant_bridge_drain();
	reset_seen();
	drain_until(streaming_again, 15000u, "the second peer's samples after the delete");
	LOOP_CHECK(radiant_ble_central_connected() == 1u, "connected %u",
		   radiant_ble_central_connected());
	LOOP_CHECK(hr_bpm.bad == 0u && pw_watts.bad == 0u && bsc_cadence.bad == 0u,
		   "off-value samples: HR %u, power %u, cadence %u", hr_bpm.bad, pw_watts.bad,
		   bsc_cadence.bad);
	printk("central: second peer still streaming (HR %u)\n", hr_bpm.count);
	TEST_PASS("central_rc_forget");
	for (;;) {
		(void)radiant_bridge_drain();
		k_sleep(K_MSEC(100));
	}
}

static const struct bst_test_instance central_tests[] = {
	LOOP_TEST("central_rc", test_rc),
	LOOP_TEST("central_rc_forget", test_rc_forget),
	BSTEST_END_MARKER,
};

struct bst_test_list *central_tests_install(struct bst_test_list *tests)
{
	return bst_add_tests(tests, central_tests);
}
