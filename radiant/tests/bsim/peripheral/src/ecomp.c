/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The Equipment Component Service peripheral (radiant_bsim_peripheral_ecomp):
 * the test kind of radiant/tests/act on radiant_act_core behind
 * radiant_ble_ecomp.c, advertising the 23.8 service data, ticked from the
 * test's main thread the way an application ticks it. The centrals are in
 * ../central/src/central_ecomp_tests.c, which says what each test does.
 *
 * The RadiANT radio is not simulated in bsim. periph_ecomp2's RadiANT
 * controller is a slot given with radiant_act_pair_radiant() whose sealed
 * command bursts (radiant_act_burst_seal, its K_sess) go straight into
 * radiant_act_radiant_receive(): the same core entry the ANT channel uses.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/printk.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_ble_adv.h>
#include <radiant/radiant_ble_ecomp.h>

#include "loop_bst.h"
#include "test_kind.h"

static struct radiant_act_core core;
static struct radiant_act_config cfg;
static struct test_kind kind;

static atomic_t connections;
static atomic_t disconnections;
static atomic_t nvm_slot_writes;

static uint32_t rnd(void *user, uint8_t bits)
{
	uint32_t r = sys_rand32_get();

	ARG_UNUSED(user);
	return bits >= 32u ? r : r & ((1u << bits) - 1u);
}

static int nvm(void *user, uint8_t record, uint8_t index)
{
	ARG_UNUSED(user);
	ARG_UNUSED(index);
	if (record == RADIANT_ACT_NVM_SLOT) {
		atomic_inc(&nvm_slot_writes);
	}
	return 0;
}

static void on_connected(struct bt_conn *conn, uint8_t err)
{
	ARG_UNUSED(conn);
	if (err == 0u) {
		atomic_inc(&connections);
	}
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(reason);
	atomic_inc(&disconnections);
}

BT_CONN_CB_DEFINE(ecomp_test_conn_cb) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
};

/* ── Advertising: flags and the 23.8 service data ───────────────────────── */

static const struct bt_le_adv_param adv_param =
	BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN, BT_GAP_ADV_FAST_INT_MIN_2,
			     BT_GAP_ADV_FAST_INT_MAX_2, NULL);

static uint8_t svc_data[RADIANT_BLE_ECOMP_ADV_LEN];
static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA(BT_DATA_SVC_DATA128, svc_data, sizeof(svc_data)),
};

static void adv_changed(const uint8_t sd[RADIANT_BLE_ECOMP_ADV_LEN])
{
	memcpy(svc_data, sd, sizeof(svc_data));
	printk("periph: service data flags 0x%02x\n", svc_data[17]);
	(void)bt_le_adv_update_data(ad, ARRAY_SIZE(ad), NULL, 0);
}

/* ── Set-up and the tick ────────────────────────────────────────────────── */

static void setup(void)
{
	static const struct radiant_act_io app = {
		.random = rnd,
		.nvm_write = nvm,
	};
	struct radiant_act_io io;
	int err;

	test_kind_config(&cfg);
	radiant_ble_ecomp_svc_init(&app, NULL, &io);
	LOOP_CHECK(radiant_act_core_init(&core, &cfg, &test_kind_ops, &kind, &io,
					 k_uptime_get()) == 0,
		   "core init");
	err = bt_enable(NULL);
	LOOP_CHECK(err == 0, "bt_enable %d", err);
	LOOP_CHECK(radiant_ble_ecomp_svc_attach(&core) == 0, "attach");
	radiant_ble_ecomp_svc_adv_data(svc_data);
	radiant_ble_ecomp_svc_set_adv_cb(adv_changed);
	LOOP_CHECK(radiant_ble_adv_init(&adv_param, ad, ARRAY_SIZE(ad), NULL, 0) == 0,
		   "radiant_ble_adv_init");
	err = radiant_ble_adv_ensure();
	LOOP_CHECK(err == 0, "radiant_ble_adv_ensure %d", err);
}

static uint8_t used_slots(void)
{
	uint8_t n;

	radiant_ble_ecomp_svc_lock();
	n = radiant_act_used_slots(&core);
	radiant_ble_ecomp_svc_unlock();
	return n;
}

static void count_bond(const struct bt_bond_info *info, void *user)
{
	ARG_UNUSED(info);
	(*(int *)user)++;
}

static int bonds(void)
{
	int n = 0;

	bt_foreach_bond(BT_ID_DEFAULT, count_bond, &n);
	return n;
}

/* One application tick: the core's time, a stationary bike, the queue. */
static void tick(void)
{
	int64_t now = k_uptime_get();

	radiant_ble_ecomp_svc_lock();
	radiant_act_set_sensor(&core, now, 0);
	radiant_act_confirm_stationary(&core, now);
	radiant_act_advance(&core, now);
	radiant_ble_ecomp_svc_unlock();
	radiant_ble_ecomp_svc_kick();
	radiant_ble_adv_watchdog();
}

static void run_until_disconnections(int n)
{
	while (atomic_get(&disconnections) < n) {
		tick();
		k_sleep(K_MSEC(5));
	}
}

static void periph_pass(const char *name)
{
	k_sleep(K_MSEC(200));
	TEST_PASS_AND_EXIT("%s", name);
}

/* ── periph_ecomp ───────────────────────────────────────────────────────── */

static void test_ecomp(void)
{
	TEST_START("periph_ecomp");
	setup();

	/* 1. the unencrypted write was refused, nothing bonded */
	run_until_disconnections(1);
	LOOP_CHECK(used_slots() == 0u && bonds() == 0, "connection 1: slots %u bonds %d",
		   used_slots(), bonds());
	radiant_ble_ecomp_svc_lock();
	LOOP_CHECK(kind.handled == 0, "a command ran unencrypted");
	radiant_ble_ecomp_svc_unlock();
	LOOP_CHECK(radiant_ble_ecomp_svc_open_window(RADIANT_ACT_WINDOW_APP) == 0, "window");
	printk("periph: app window open\n");

	/* 2. bonded, commanded, removed its own slot: the bond went with it */
	run_until_disconnections(2);
	radiant_ble_ecomp_svc_lock();
	LOOP_CHECK(kind.handled == 1 && kind.position == 40, "MOVE_TO: ran %d, position %u",
		   kind.handled, kind.position);
	radiant_ble_ecomp_svc_unlock();
	LOOP_CHECK(used_slots() == 0u, "connection 2: slots %u", used_slots());
	LOOP_CHECK(bonds() == 0, "connection 2: the removed slot's bond is still there");
	LOOP_CHECK(atomic_get(&nvm_slot_writes) >= 2, "slot records written %ld",
		   (long)atomic_get(&nvm_slot_writes));

	/* 3. the stale key found nothing */
	run_until_disconnections(3);
	LOOP_CHECK(used_slots() == 0u && bonds() == 0, "connection 3: slots %u bonds %d",
		   used_slots(), bonds());
	LOOP_CHECK(radiant_ble_ecomp_svc()->refused_full == 0u, "refused_full");
	periph_pass("periph_ecomp");
}

/* ── periph_ecomp2: two centrals and a RadiANT controller ───────────────── */

static const uint8_t K_SLOT[16] = {
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
	0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
};
static uint32_t radiant_counter = 1u;

/* A RadiANT controller's command: sealed, then into the core. Under the
 * lock. True when the core took it as a procedure. */
static bool radiant_command(uint8_t slot, const uint8_t *body, size_t len)
{
	struct radiant_act_cmd_head h = {
		.slot = slot,
		.session_check = (uint8_t)(core.session_id & 0xFFu),
		.counter = radiant_counter++,
	};
	struct radiant_act_peer peer = {
		.device_type = core.device_type,
		.devnum = cfg.devnum,
		.session_id = core.session_id,
		.slot = slot,
	};
	struct radiant_sec_key k;
	uint8_t burst[24];

	LOOP_CHECK(radiant_act_cmd_encode(&h, body, len, burst) == 0, "cmd encode");
	LOOP_CHECK(radiant_act_k_sess(K_SLOT, core.session_id, cfg.devnum, &k) == 0, "K_sess");
	LOOP_CHECK(radiant_act_burst_seal(&k, &peer, burst) == 0, "seal");
	return radiant_act_radiant_receive(&core, k_uptime_get(), burst, sizeof(burst)) != NULL;
}

/* The centrals' shared instant (central_ecomp_tests.c ECOMP2_BURST_MS). */
#define ECOMP2_BURST_MS 6000

static void test_ecomp2(void)
{
	static const uint8_t rc[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 80, 0 };
	uint8_t move[2] = { RADIANT_ACT_OP_MOVE_TO, 0 };
	int rslot;
	int sent = 0;
	int taken = 0;
	int64_t next_cmd = ECOMP2_BURST_MS - 100;
	uint8_t windows = 0;

	TEST_START("periph_ecomp2");
	setup();
	radiant_ble_ecomp_svc_lock();
	rslot = radiant_act_pair_radiant(&core, k_uptime_get(), K_SLOT, RADIANT_ACT_ROUTE_APP,
					 RADIANT_ACT_ROLE_RIDER, false);
	LOOP_CHECK(rslot == 0, "RadiANT slot %d", rslot);
	LOOP_CHECK(radiant_command((uint8_t)rslot, rc, sizeof(rc)), "RadiANT Request Control");
	radiant_ble_ecomp_svc_unlock();

	while (atomic_get(&disconnections) < 2) {
		int64_t now = k_uptime_get();

		/* the app window for the first central, a remote window for
		 * the second, each opened once its predecessor has bonded */
		if (windows == 0u ||
		    (windows == 1u && used_slots() == 2u)) {
			LOOP_CHECK(radiant_ble_ecomp_svc_open_window(
					   windows == 0u ? RADIANT_ACT_WINDOW_APP
							 : RADIANT_ACT_WINDOW_REMOTE) == 0,
				   "window %u", windows);
			windows++;
		}
		/* the RadiANT controller's commands across both bursts */
		if (now >= next_cmd && sent < 12) {
			move[1] = (uint8_t)(100u + sent);
			radiant_ble_ecomp_svc_lock();
			taken += radiant_command((uint8_t)rslot, move, sizeof(move)) ? 1 : 0;
			radiant_ble_ecomp_svc_unlock();
			sent++;
			next_cmd = now + 50;
		}
		tick();
		k_sleep(K_MSEC(5));
	}
	printk("periph: RadiANT %d of %d commands taken; kind ran %d MOVE_TO\n", taken, sent,
	       kind.handled);
	LOOP_CHECK(sent == 12 && taken == 12, "RadiANT commands %d of %d", taken, sent);
	radiant_ble_ecomp_svc_lock();
	/* each central's 8 and the controller's 12, every one a procedure */
	LOOP_CHECK(kind.handled >= 2 * 8 + 12, "MOVE_TO ran %d", kind.handled);
	LOOP_CHECK(radiant_ble_ecomp_svc()->dropped == 0u, "queue dropped %u",
		   (unsigned)radiant_ble_ecomp_svc()->dropped);
	radiant_ble_ecomp_svc_unlock();
	LOOP_CHECK(used_slots() == 3u && bonds() == 2, "slots %u bonds %d", used_slots(),
		   bonds());

	/* the reverse revocation: the bonds deleted here (a factory reset of
	 * the Bluetooth keys) take their slots; the RadiANT slot stays */
	LOOP_CHECK(bt_unpair(BT_ID_DEFAULT, NULL) == 0, "bt_unpair");
	for (int i = 0; i < 20; i++) {
		tick();
		k_sleep(K_MSEC(5));
	}
	LOOP_CHECK(bonds() == 0 && used_slots() == 1u, "after bt_unpair: slots %u bonds %d",
		   used_slots(), bonds());
	radiant_ble_ecomp_svc_lock();
	LOOP_CHECK(radiant_act_slot_of(&core, (uint8_t)rslot) != NULL, "RadiANT slot kept");
	radiant_ble_ecomp_svc_unlock();
	periph_pass("periph_ecomp2");
}

static const struct bst_test_instance ecomp_tests[] = {
	LOOP_TEST("periph_ecomp", test_ecomp),
	LOOP_TEST("periph_ecomp2", test_ecomp2),
	BSTEST_END_MARKER,
};

struct bst_test_list *periph_ecomp_tests_install(struct bst_test_list *tests)
{
	return bst_add_tests(tests, ecomp_tests);
}
