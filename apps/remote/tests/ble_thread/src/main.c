/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote/tests/ble_thread - main_ble.c's thread: that it sleeps with no link open, that
 * whatever comes wakes it at once, and that the watchdog is fed meanwhile (rm_wait.h).
 * tests/ble has the rules of the link (rm_ble.c) against a real component; this component
 * only connects and says yes.
 *
 * Provenance: this project's own specification (docs/radiant-dual-radio.md 5.4). The
 * Bluetooth calls below are stand-ins with the signatures of Zephyr's public headers.
 */
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_profile_actuator.h>

#include "app_restart.h"
#include "restart_record.h"
#include "../../../../equipment/src/eq_ble_scan.h"
#include "rm_buttons.h"
#include "rm_wait.h"

int remote_main(void);

#define CONNECT_MS 60           /* from the lever's advertising to the link */
#define END_MS     30           /* from bt_conn_disconnect() to its callback */

/* ── The watchdog, as tests/radio has it ────────────────────────────────── */

static struct {
	struct restart_watch w;
	bool started;
	uint32_t passes;        /* of the rm thread */
	int64_t fed;
	int64_t longest;        /* between two feeds */
} dog;

bool app_restart_begin(void)
{
	return false;
}

void app_restart_wait(void)
{
}

void app_restart_idle(void)
{
	zassert_unreachable();
}

void app_restart_alive(int64_t now, bool has_radio)
{
	if (!dog.started) {
		dog.started = true;
		dog.fed = now;
		restart_watch_init(&dog.w, now);
	}
	dog.passes++;
	if ((restart_watch_step(&dog.w, now, 0u, has_radio, false) & RESTART_DO_FEED) != 0u) {
		dog.longest = MAX(dog.longest, now - dog.fed);
		dog.fed = now;
	}
}

/* ── The buttons: the test posts their edges ────────────────────────────── */

void rm_buttons_start(void)
{
}

void rm_buttons_state(bool paired, bool pairing)
{
	(void)paired;
	(void)pairing;
}

void rm_buttons_show(enum eq_light l)
{
	(void)l;
}

/* ── The Bluetooth host and the component ───────────────────────────────── */

struct bt_conn {
	int refs;
};

static struct bt_conn the_conn;
static bt_addr_le_t component = {
	.type = BT_ADDR_LE_RANDOM, .a = { .val = { 1, 2, 3, 4, 5, 0xC6 } },
};
static const struct bt_conn_auth_cb *auth;
static bt_gatt_notify_func_t indicate;  /* the Control Point's */
static struct bt_gatt_subscribe_params *indicate_params;

static struct {
	bool near;              /* the component connects to what it hears */
	bool advertising;
	bool call;
	bool directed;
	bool no_directed;       /* the component takes no directed advertisement */
	int adv_starts;
	bool up;
	bool bonded;
	bool scans;             /* it hears the lever only in its scan windows (heard_ms()) */
	int join_ms;            /* from the link to its encryption and all after it */
	int pressed;            /* INPUT writes by action */
	int held;
	int released;
	int discovers;          /* for the Control Point */
	uint16_t cp;            /* the component's table: its handles, */
	uint8_t hash;           /* its Database Hash (each byte of it), */
	bool no_hash;           /* or none */
	bool ccc_fails;         /* the next CCC write by a handle given is refused */
	bool hash_breaks;       /* the link breaks before the next hash is read, */
	bool ccc_breaks;        /* or before the next CCC write by a handle given is answered */
} air = { .cp = 0x20u, .hash = 0x11u };

static void link_up_fn(struct k_work *w);
static void secured_fn(struct k_work *w);
static void link_down_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(link_up, link_up_fn);
static K_WORK_DELAYABLE_DEFINE(secured, secured_fn);
static void directed_over_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(directed_over, directed_over_fn);
#define DIRECTED_MS 1280        /* the controller ends high duty by itself */
#define DIRECTED_US 3750u       /* the longest between two of them */

/* eq_ble_remote.c's scan, which this build does not have. A packet, the time between two
 * and the answer take 0.65 ms, and have to lie in the window. */
#define PACKETS_US 650u
#define SCAN_US    (SCAN_INTERVAL * 625u)
#define WINDOW_US  (SCAN_WINDOW * 625u - PACKETS_US)

static uint32_t rng = 0x2D5A1F37u;

static uint32_t rnd(uint32_t below)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng % below;
}

/* From the start of the advertising to the first packet in a window, with the windows
 * anywhere. The link layer adds 0 to 10 ms to each interval of undirected advertising. No
 * packet is ever lost here, there are no channels, and every window is whole: not a radio. */
static uint32_t heard_ms(uint32_t interval_us, uint32_t more_us)
{
	uint32_t at = SCAN_US - rnd(SCAN_US);   /* now, in the scan interval before */
	uint32_t t = 0u;

	while (at + t < SCAN_US || (at + t) % SCAN_US > WINDOW_US) {
		t += interval_us + rnd(more_us + 1u);
	}
	return t / 1000u;
}
static K_WORK_DELAYABLE_DEFINE(link_down, link_down_fn);

/* The link, the bond or the known key: what the host's thread would report. */
static void link_up_fn(struct k_work *w)
{
	(void)w;
	if (!air.advertising) {
		return;
	}
	if (!air.near) {
		(void)k_work_schedule(&link_up, K_MSEC(CONNECT_MS));
		return;
	}
	(void)k_work_cancel_delayable(&directed_over);
	air.advertising = false;
	air.up = true;
	STRUCT_SECTION_FOREACH(bt_conn_cb, cb) {
		cb->connected(&the_conn, 0u);
	}
	if (air.join_ms != 0) {
		(void)k_work_schedule(&secured, K_MSEC(air.join_ms));
	} else {
		secured_fn(NULL);
	}
}

static void secured_fn(struct k_work *w)
{
	static const struct bt_conn_pairing_feat feat;

	(void)w;
	if (!air.bonded) {
		zassert_equal(auth->pairing_accept(&the_conn, &feat), BT_SECURITY_ERR_SUCCESS);
		air.bonded = true;
	}
	STRUCT_SECTION_FOREACH(bt_conn_cb, cb) {
		cb->security_changed(&the_conn, BT_SECURITY_L2, BT_SECURITY_ERR_SUCCESS);
	}
}

/* As the host tells of it: no link, but the callback of one, with this error. */
static void directed_over_fn(struct k_work *w)
{
	(void)w;
	air.advertising = false;
	STRUCT_SECTION_FOREACH(bt_conn_cb, cb) {
		cb->connected(&the_conn, BT_HCI_ERR_ADV_TIMEOUT);
	}
}

static void link_down_fn(struct k_work *w)
{
	(void)w;
	air.up = false;
	STRUCT_SECTION_FOREACH(bt_conn_cb, cb) {
		cb->disconnected(&the_conn, BT_HCI_ERR_LOCALHOST_TERM_CONN);
	}
}

int bt_enable(bt_ready_cb_t cb)
{
	(void)cb;
	return 0;
}

int bt_conn_auth_cb_register(const struct bt_conn_auth_cb *cb)
{
	auth = cb;
	return 0;
}

int bt_conn_auth_info_cb_register(struct bt_conn_auth_info_cb *cb)
{
	(void)cb;
	return 0;
}

struct bt_conn *bt_conn_ref(struct bt_conn *c)
{
	c->refs++;
	return c;
}

void bt_conn_unref(struct bt_conn *c)
{
	c->refs--;
	zassert_true(c->refs >= 0);
}

const bt_addr_le_t *bt_conn_get_dst(const struct bt_conn *c)
{
	(void)c;
	return &component;
}

int bt_conn_le_param_update(struct bt_conn *c, const struct bt_le_conn_param *param)
{
	(void)c;
	(void)param;
	return 0;
}

int bt_conn_disconnect(struct bt_conn *c, uint8_t reason)
{
	(void)c;
	(void)reason;
	(void)k_work_schedule(&link_down, K_MSEC(END_MS));
	return 0;
}

int bt_le_adv_start(const struct bt_le_adv_param *param, const struct bt_data *ad, size_t ad_len,
		    const struct bt_data *sd, size_t sd_len)
{
	(void)ad;
	(void)sd;
	(void)sd_len;
	zassert_false(air.up);
	air.advertising = true;
	air.call = ad_len == 2u;
	air.directed = param->peer != NULL;
	air.adv_starts++;
	if (air.directed) {
		/* high duty, at the component alone; its longest interval, and an
		 * advertisement, fit the gear changer's window, so none passes without one */
		zassert_equal(param->options, BT_LE_ADV_OPT_CONN);
		zassert_true(bt_addr_le_eq(param->peer, &component) && air.bonded);
		zassert_equal(ad_len, 0u);
		BUILD_ASSERT(DIRECTED_US <= WINDOW_US);
		(void)k_work_reschedule(&directed_over, K_MSEC(DIRECTED_MS));
		if (!air.no_directed) {
			(void)k_work_reschedule(&link_up, K_MSEC(air.scans ? heard_ms(DIRECTED_US, 0u)
									   : CONNECT_MS));
		}
		return 0;
	}
	/* outside the call only its component may connect */
	zassert_equal((param->options & BT_LE_ADV_OPT_FILTER_CONN) != 0u, !air.call);
	/* the longest it may take: which one of the range the controller takes is its own */
	(void)k_work_reschedule(&link_up,
				K_MSEC(air.scans ? heard_ms(param->interval_max * 625u, 10000u)
						 : CONNECT_MS));
	return 0;
}

int bt_le_adv_stop(void)
{
	(void)k_work_cancel_delayable(&link_up);
	(void)k_work_cancel_delayable(&directed_over);
	air.advertising = false;
	return 0;
}

int bt_le_filter_accept_list_clear(void)
{
	return 0;
}

int bt_le_filter_accept_list_add(const bt_addr_le_t *addr)
{
	return bt_addr_le_eq(addr, &component) ? 0 : -EINVAL;
}

bool bt_le_bond_exists(uint8_t id, const bt_addr_le_t *addr)
{
	(void)id;
	return air.bonded && bt_addr_le_eq(addr, &component);
}

void bt_foreach_bond(uint8_t id, void (*func)(const struct bt_bond_info *info, void *user_data),
		     void *user_data)
{
	struct bt_bond_info info = { .addr = component };

	(void)id;
	if (air.bonded) {
		func(&info, user_data);
	}
}

int bt_unpair(uint8_t id, const bt_addr_le_t *addr)
{
	(void)id;
	(void)addr;
	air.bonded = false;
	return 0;
}

/* The link breaks: the host's thread ends what waits for an answer, then tells of it. */
static void breaks(void)
{
	air.up = false;
	(void)k_work_reschedule(&link_down, K_NO_WAIT);
}

int bt_gatt_discover(struct bt_conn *c, struct bt_gatt_discover_params *params)
{
	static const struct bt_uuid_128 cp = BT_UUID_INIT_128(BT_UUID_128_ENCODE(
		0xCCA40003u, 0xD02Fu, 0x4955u, 0x9D18u, 0x249D5C55801Bull));
	bool is_cp = params->uuid->type == BT_UUID_TYPE_128 &&
		     memcmp(BT_UUID_128(params->uuid)->val, cp.val, sizeof(cp.val)) == 0;
	const struct bt_gatt_chrc chrc = {
		.uuid = params->uuid, .value_handle = is_cp ? air.cp : air.cp + 3u,
	};
	const struct bt_gatt_attr attr = { .user_data = (void *)&chrc };

	if (!air.up) {
		return -ENOTCONN;
	}
	air.discovers += is_cp;
	(void)params->func(c, &attr, params);
	return 0;
}

/* Only the Database Hash is read, by its UUID. */
int bt_gatt_read(struct bt_conn *c, struct bt_gatt_read_params *params)
{
	uint8_t hash[16];

	zassert_equal(params->handle_count, 0u);
	zassert_equal(params->by_uuid.uuid->type, BT_UUID_TYPE_16);
	zassert_equal(BT_UUID_16(params->by_uuid.uuid)->val, BT_UUID_GATT_DB_HASH_VAL);
	memset(hash, air.hash, sizeof(hash));
	if (air.hash_breaks) {
		air.hash_breaks = false;
		breaks();
		(void)params->func(c, BT_ATT_ERR_UNLIKELY, params, NULL, 0u);
		return 0;
	}
	if (air.no_hash) {
		(void)params->func(c, BT_ATT_ERR_ATTRIBUTE_NOT_FOUND, params, NULL, 0u);
	} else {
		(void)params->func(c, 0u, params, hash, sizeof(hash));
	}
	return 0;
}

int bt_gatt_subscribe(struct bt_conn *c, struct bt_gatt_subscribe_params *params)
{
	if (params->value == BT_GATT_CCC_INDICATE) {
		if (params->ccc_handle == 0u) {
			params->ccc_handle = air.cp + 1u;       /* the host finds it */
		} else if (air.ccc_fails) {
			air.ccc_fails = false;
			params->subscribe(c, BT_ATT_ERR_INVALID_HANDLE, params);
			return 0;
		} else if (air.ccc_breaks) {
			air.ccc_breaks = false;
			breaks();
			params->subscribe(c, BT_ATT_ERR_UNLIKELY, params);
			return 0;
		}
		zassert_equal(params->value_handle, air.cp, "handles of another table");
		zassert_equal(params->ccc_handle, air.cp + 1u);
		indicate = params->notify;
		indicate_params = params;
	}
	params->subscribe(c, 0u, params);
	return 0;
}

int bt_gatt_write(struct bt_conn *c, struct bt_gatt_write_params *params)
{
	const uint8_t *v = params->data;
	const uint8_t yes[3] = { RADIANT_ACT_CP_RESPONSE, v[0], RADIANT_ACT_CP_SUCCESS };

	zassert_true(air.up);
	zassert_equal(params->handle, air.cp);
	if (v[0] == RADIANT_ACT_OP_INPUT) {
		air.pressed += v[4] == RADIANT_ACT_ACTION_PRESSED;
		air.held += v[4] == RADIANT_ACT_ACTION_HELD;
		air.released += v[4] == RADIANT_ACT_ACTION_RELEASED;
	}
	params->func(c, 0u, params);
	(void)indicate(c, indicate_params, yes, sizeof(yes));
	return 0;
}

/* ── The tests ──────────────────────────────────────────────────────────── */

static void a_minute(const char *what)
{
	uint32_t was = dog.passes;

	dog.longest = 0;
	k_sleep(K_SECONDS(60));
	printk("  %s: %u wakes in 60 s, the watchdog fed every %d ms at most\n", what,
	       dog.passes - was, (int)dog.longest);
	zassert_false(air.up || air.advertising, "%s", what);
	zassert_true(dog.passes - was <= 60000u / RM_SLEEP_MS + 1u, "%s: %u wakes", what,
		     dog.passes - was);
	zassert_true(dog.longest > 0 && dog.longest <= 2 * RM_SLEEP_MS + RESTART_ROUND_MS,
		     "%s: %d ms", what, (int)dog.longest);
}

/* The time without an input runs out, and the link with it. */
static void until_the_link_ends(void)
{
	zassert_true(air.up);
	k_sleep(K_SECONDS(CONFIG_REMOTE_BLE_IDLE_S - 10));
	zassert_true(air.up, "not before its time");
	k_sleep(K_SECONDS(12));
	zassert_false(air.up);
}

/* A tap with no link: the lever advertises at once, and the press and its release arrive. */
static void tap_out_of_a_sleep(const char *when)
{
	int starts = air.adv_starts;
	int pressed = air.pressed;
	int released = air.released;

	zassert_false(air.up || air.advertising, "%s", when);
	rm_post_input(0u, true);
	k_sleep(K_MSEC(1));
	zassert_true(air.advertising && air.directed, "%s: a sleeping lever did not wake", when);
	k_sleep(K_MSEC(79));
	rm_post_input(0u, false);
	k_sleep(K_MSEC(300));
	zassert_equal(air.adv_starts, starts + 1, "%s", when);
	zassert_equal(air.pressed, pressed + 1, "%s", when);
	zassert_equal(air.released, released + 1, "%s", when);
}

static void *setup(void)
{
	air.near = true;
	zassert_ok(remote_main());
	return NULL;
}

/* Each test begins with a paired lever that sleeps. The first one pairs it. */
static void before(void *f)
{
	(void)f;
	air.near = true;
	if (!air.bonded) {
		k_sleep(K_SECONDS(10));
		a_minute("not paired");
		rm_button_do(RM_BTN_PAIR);
		k_sleep(K_MSEC(1));
		zassert_true(air.advertising && air.call, "a hold wakes it");
		k_sleep(K_SECONDS(2));
		zassert_true(air.up && air.bonded);
		until_the_link_ends();
	}
	k_sleep(K_SECONDS(2));
	air.held = 0;
}

ZTEST_SUITE(rm_ble_thread, NULL, setup, before, NULL, NULL);

/* Bench recipe P5 step 6: after the 20 minutes, and after an hour, one press shifts. Here at
 * other times too, so that it comes at any time between two wakes for the watchdog. */
ZTEST(rm_ble_thread, test_a_press_out_of_a_long_sleep)
{
	a_minute("paired, the link has ended");
	tap_out_of_a_sleep("after 20 minutes");
	until_the_link_ends();
	k_sleep(K_SECONDS(3600));
	tap_out_of_a_sleep("after an hour");
	until_the_link_ends();
	for (int i = 0; i < 12; i++) {
		k_sleep(K_MSEC(10000 + 450 * i));
		tap_out_of_a_sleep("between two wakes");
		until_the_link_ends();
	}
	a_minute("after the last one");
}

/* The handles found on one link serve the next, for as long as the component's table is the
 * same one, and a component whose handles changed gets no write to an old one. */
ZTEST(rm_ble_thread, test_the_handles_are_kept)
{
	int was;

	tap_out_of_a_sleep("the first finds them, if no test did");
	until_the_link_ends();
	was = air.discovers;
	tap_out_of_a_sleep("kept");
	until_the_link_ends();
	zassert_equal(air.discovers, was, "looked for again");

	air.cp = 0x30u;                 /* new firmware */
	air.hash = 0x22u;
	tap_out_of_a_sleep("another table");
	until_the_link_ends();
	zassert_equal(air.discovers, was + 1);
	tap_out_of_a_sleep("kept again");
	until_the_link_ends();
	zassert_equal(air.discovers, was + 1);

	air.ccc_fails = true;
	tap_out_of_a_sleep("the handles are refused");
	until_the_link_ends();
	zassert_equal(air.discovers, was + 2);

	air.no_hash = true;
	for (int i = 0; i < 2; i++) {   /* nothing can be kept */
		tap_out_of_a_sleep("no hash");
		until_the_link_ends();
		zassert_equal(air.discovers, was + 3 + i);
	}
	air.no_hash = false;
	tap_out_of_a_sleep("a hash again");
	until_the_link_ends();
}

/* A link that breaks before its answer says nothing about the handles. */
ZTEST(rm_ble_thread, test_a_broken_link_leaves_the_handles)
{
	bool *const breaks_at[] = { &air.hash_breaks, &air.ccc_breaks };

	tap_out_of_a_sleep("the first finds them, if no test did");
	until_the_link_ends();
	for (size_t i = 0; i < ARRAY_SIZE(breaks_at); i++) {
		int was = air.discovers;
		int pressed = air.pressed;

		*breaks_at[i] = true;
		rm_post_input(0u, true);
		k_sleep(K_MSEC(80));
		rm_post_input(0u, false);
		k_sleep(K_MSEC(500));
		zassert_false(*breaks_at[i]);
		zassert_equal(air.pressed, pressed + 1, "%u: over the next link", (unsigned int)i);
		until_the_link_ends();
		zassert_equal(air.discovers, was, "%u: looked for again", (unsigned int)i);
	}
}

/* Paired with a second component: its handles are kept in place of the first one's. */
ZTEST(rm_ble_thread, test_the_handles_of_another_component)
{
	int was;

	tap_out_of_a_sleep("the first finds them, if no test did");
	until_the_link_ends();
	component.a.val[0] ^= 0xFFu;
	air.bonded = false;
	rm_button_do(RM_BTN_PAIR);
	k_sleep(K_SECONDS(2));
	zassert_true(air.up && air.bonded);
	until_the_link_ends();
	k_sleep(K_SECONDS(2));
	was = air.discovers;
	tap_out_of_a_sleep("the second component");
	until_the_link_ends();
	zassert_equal(air.discovers, was, "looked for again");
}

/* A press while the link of before is going down: it gets a new one. */
ZTEST(rm_ble_thread, test_a_press_as_the_link_ends)
{
	int pressed;

	tap_out_of_a_sleep("first");
	k_sleep(K_SECONDS(CONFIG_REMOTE_BLE_IDLE_S - 1));
	while (!k_work_delayable_is_pending(&link_down)) {
		zassert_true(air.up);
		k_sleep(K_MSEC(1));
	}
	pressed = air.pressed;
	rm_post_input(0u, true);
	k_sleep(K_MSEC(500));
	rm_post_input(0u, false);
	k_sleep(K_MSEC(300));
	zassert_equal(air.pressed, pressed + 1);
	until_the_link_ends();
	a_minute("after it");
}

/* A press with the component away: 10 s of advertising, then it sleeps. */
ZTEST(rm_ble_thread, test_a_press_with_nobody_there)
{
	int pressed = air.pressed;

	air.near = false;
	rm_post_input(0u, true);
	k_sleep(K_MSEC(80));
	rm_post_input(0u, false);
	zassert_true(air.advertising);
	k_sleep(K_SECONDS(11));
	a_minute("nobody there");
	zassert_equal(air.pressed, pressed);
	air.near = true;
	tap_out_of_a_sleep("it is back");
	until_the_link_ends();
}

/* The controller ends the directed advertising after 1.28 s. A component that takes none
 * finds the lever after that, and the next press goes over the link. */
ZTEST(rm_ble_thread, test_after_the_directed_advertising)
{
	int starts = air.adv_starts;
	int pressed = air.pressed;

	air.no_directed = true;
	rm_post_input(0u, true);
	k_sleep(K_MSEC(80));
	rm_post_input(0u, false);
	k_sleep(K_MSEC(DIRECTED_MS - 90));
	zassert_true(air.advertising && air.directed);
	k_sleep(K_MSEC(30));
	zassert_true(air.advertising && !air.directed && !air.call);
	zassert_equal(air.adv_starts, starts + 2);
	k_sleep(K_MSEC(300));
	zassert_true(air.up);
	zassert_equal(air.pressed, pressed, "too old");
	rm_post_input(0u, true);
	k_sleep(K_MSEC(80));
	rm_post_input(0u, false);
	k_sleep(K_MSEC(100));
	zassert_equal(air.pressed, pressed + 1);
	air.no_directed = false;
	until_the_link_ends();
}

/* Nobody answers the first press, and the rider presses again: that press is sent to the
 * component as the first one was, whichever advertising runs. */
ZTEST(rm_ble_thread, test_a_second_press_with_no_link)
{
	static const int after[] = { 1100, 3000 };

	for (size_t i = 0; i < ARRAY_SIZE(after); i++) {
		int pressed = air.pressed;

		air.near = false;
		rm_post_input(0u, true);
		k_sleep(K_MSEC(80));
		rm_post_input(0u, false);
		k_sleep(K_MSEC(after[i] - 80));
		zassert_equal(air.directed, after[i] < DIRECTED_MS);
		rm_post_input(0u, true);
		k_sleep(K_MSEC(80));
		rm_post_input(0u, false);
		k_sleep(K_MSEC(DIRECTED_MS + 20 - 1100 - 80));
		zassert_true(air.advertising && air.directed, "%d ms after", after[i]);
		air.near = true;
		k_sleep(K_MSEC(300));
		zassert_equal(air.pressed, pressed + 1, "%d ms after", after[i]);
		until_the_link_ends();
		k_sleep(K_SECONDS(1));
	}
}

/* A button held down in a bag. */
ZTEST(rm_ble_thread, test_a_button_held_in_a_bag)
{
	int released = air.released;
	int held;

	rm_post_input(0u, true);
	k_sleep(K_SECONDS(CONFIG_REMOTE_HOLD_MAX_S + 1));
	held = air.held;
	zassert_true(held > 500, "%d", held);
	k_sleep(K_SECONDS(CONFIG_REMOTE_BLE_IDLE_S));
	a_minute("a button held down");
	rm_post_input(0u, false);
	k_sleep(K_SECONDS(1));
	zassert_equal(air.held, held);
	zassert_equal(air.released, released);
	zassert_false(air.advertising || air.up, "nothing goes");
	tap_out_of_a_sleep("let go");
	until_the_link_ends();
}

/* The first press after the link has ended, 200 times, with the gear changer's scan windows
 * anywhere. From the link to the first write 300 ms (assumed). It tests the lever's thread:
 * every press arrives once, and its release after it, never one without the other.
 *
 * It is no evidence about lost presses on the air. heard_ms() loses no packet, so with
 * directed advertisements closer together than a window is long, every press arrives by
 * construction. The bench has to tell (tools/first_press_bench.py). */
ZTEST(rm_ble_thread, test_two_hundred_first_presses)
{
	air.scans = true;
	air.join_ms = 300;
	for (int i = 0; i < 200; i++) {
		int pressed = air.pressed;
		int released = air.released;

		zassert_false(air.up || air.advertising);
		rm_post_input(0u, true);
		k_sleep(K_MSEC(80));
		rm_post_input(0u, false);
		k_sleep(K_MSEC(1500)); /* the slowest takes about 0.8 s */
		zassert_true(air.up);
		zassert_equal(air.pressed, pressed + 1, "press %d: written %d times", i,
			      air.pressed - pressed);
		zassert_equal(air.released, released + 1, "press %d", i);
		(void)k_work_schedule(&link_down, K_NO_WAIT); /* the component ends it */
		k_sleep(K_MSEC(100));
	}
	air.scans = false;
	air.join_ms = 0;
}
