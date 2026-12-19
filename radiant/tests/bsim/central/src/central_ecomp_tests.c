/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The Equipment Component Service loops (docs/radiant-actuator.md 10.2, 15.3,
 * 23) against the radiant_bsim_peripheral_ecomp image: the test kind of
 * radiant/tests/act on radiant_act_core behind radiant_ble_ecomp.c.
 *
 * central_ecomp, one central, three connections:
 *   1. window closed: the advertising service data, Feature by Read Long,
 *      and a Control Point write refused on the unencrypted link (any
 *      pairing it sets off is refused too: no window);
 *   2. the peripheral opened its app window on that disconnect: LE Secure
 *      Connections bond, Request Control, MOVE_TO with its indication and
 *      Status records, RACP Report Number and Delete (refused), then Remove
 *      Controller of its own slot: the peripheral deletes the bond and the
 *      link goes;
 *   3. the stale key no longer encrypts: the slot and the bond are gone.
 *
 * central_ecomp2_a / _b, two centrals at once: each bonds (the app window,
 * then the remote window the peripheral reopens), takes control, and at a
 * shared simulated instant sends a burst of MOVE_TO writes while the
 * peripheral feeds a RadiANT controller's sealed commands into the same core
 * (the RadiANT radio is not simulated in bsim: its bursts are injected
 * in-process). Every write is answered by its own indication: success, or
 * failed where the core refuses one controller's motion while another's
 * runs (the core's arbitration, which radiant/tests/act covers).
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/printk.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gap.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>

#include <radiant/radiant_profile_actuator.h>

#include "loop_bst.h"
#include "loop_central.h"
#include "loop_values.h"

/* The RadiANT base, alias 0x0001 (radiant_ble_ecomp.h, which needs the
 * component's Kconfig this image does not have). */
#define ECOMP_W32(alias) (0xCCA40000u | (alias))
#define ECOMP_UUID_ENCODE(alias)                                              \
	BT_UUID_128_ENCODE(ECOMP_W32(alias), 0xD02Fu, 0x4955u, 0x9D18u,        \
			   0x249D5C55801BULL)
#define ALIAS_SERVICE 0x0001u
#define ALIAS_FEATURE 0x0002u
#define ALIAS_CP      0x0003u
#define ALIAS_STATUS  0x0004u
#define UUID_RACP     0x2A52u

static const struct bt_uuid_128 svc_uuid =
	BT_UUID_INIT_128(ECOMP_UUID_ENCODE(ALIAS_SERVICE));

#define ATT_AUTHENTICATION 0x05u
#define ATT_ENCRYPTION     0x0Fu

#define VALUE_TIMEOUT K_SECONDS(5)

static const uint8_t REQUEST_CONTROL[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 80, 0 };

static void finish(const char *name)
{
	if (loop_central_is_connected()) {
		loop_central_disconnect();
	}
	TEST_PASS("%s", name);
	k_sleep(K_FOREVER);
}

/* The AD structure `type` in ad[len]: its data and length, or NULL. */
static const uint8_t *ad_find(const uint8_t *ad, size_t len, uint8_t type, uint8_t *n)
{
	size_t i = 0;

	while (i + 1u < len && ad[i] != 0u) {
		uint8_t l = ad[i];

		if (i + 1u + l > len) {
			break;
		}
		if (ad[i + 1u] == type) {
			*n = (uint8_t)(l - 1u);
			return &ad[i + 2u];
		}
		i += 1u + l;
	}
	return NULL;
}

/* 23.8: service data under the 128-bit service UUID, kind, flags,
 * position. The window is closed here; the component also speaks RadiANT. */
static void check_adv(void)
{
	static const uint8_t want_uuid[16] = { ECOMP_UUID_ENCODE(ALIAS_SERVICE) };
	uint8_t ad[31];
	size_t len = loop_central_adv(ad, sizeof(ad));
	const uint8_t *sd;
	uint8_t n = 0;

	sd = ad_find(ad, len, BT_DATA_SVC_DATA128, &n);
	LOOP_CHECK(sd != NULL && n == 20u, "service data (len %u)", n);
	LOOP_CHECK(memcmp(sd, want_uuid, 16) == 0, "service data UUID");
	printk("central: adv kind %u flags 0x%02x position 0x%04x\n", sd[16], sd[17],
	       sys_get_le16(&sd[18]));
	LOOP_CHECK(sd[16] == 0u, "kind %u", sd[16]);
	LOOP_CHECK((sd[17] & 0x07u) == 0x02u, "flags 0x%02x (RadiANT, no window)", sd[17]);
}

struct ecomp_handles {
	struct loop_svc svc;
	uint16_t feature;
	uint16_t cp;
	uint16_t status;
	uint16_t racp;
};

static void discover(struct ecomp_handles *h)
{
	loop_central_discover_uuid(&svc_uuid.uuid, ALIAS_SERVICE, &h->svc);
	h->feature = loop_central_chrc(&h->svc, ALIAS_FEATURE);
	h->cp = loop_central_chrc(&h->svc, ALIAS_CP);
	h->status = loop_central_chrc(&h->svc, ALIAS_STATUS);
	h->racp = loop_central_chrc(&h->svc, UUID_RACP);
}

/* The next Control Point indication: 0x80, the request's opcode, result. */
static uint8_t cp_result(const struct ecomp_handles *h, uint8_t op)
{
	struct loop_value v;

	loop_central_wait_value(h->cp, &v, VALUE_TIMEOUT);
	LOOP_CHECK(v.len >= 3u && v.data[0] == 0x80u && v.data[1] == op,
		   "CP response %02x %02x (len %u), op 0x%02x", v.data[0], v.data[1], v.len, op);
	return v.data[2];
}

static void test_ecomp(void)
{
	static const uint8_t move[] = { RADIANT_ACT_OP_MOVE_TO, 40 };
	static const uint8_t racp_number[] = { 0x04, 0x01 };
	static const uint8_t racp_delete[] = { 0x02, 0x01 };
	static const uint8_t remove_self[] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, 0 };
	struct ecomp_handles h;
	struct loop_value v;
	uint8_t feature[256];
	size_t n;
	uint8_t att;
	enum bt_security_err err;
	bool done = false;
	int64_t end;

	TEST_START("central_ecomp");
	loop_central_init();

	/* 1. Unencrypted, window closed */
	(void)loop_central_connect();
	check_adv();
	discover(&h);
	n = loop_central_read(h.feature, feature, sizeof(feature));
	printk("central: Feature %u bytes, kind %u, table %u\n", (unsigned)n, feature[0],
	       feature[24]);
	/* longer than one ATT_MTU 23 read: Read Blob carried the rest */
	LOOP_CHECK(n > 22u && n >= 25u && (n - 25u) % 7u == 0u, "Feature length %u",
		   (unsigned)n);
	LOOP_CHECK(feature[0] == 0u && feature[1] == 1u, "Feature kind/version");
	LOOP_CHECK(feature[24] == 3u, "table size %u", feature[24]);
	att = loop_central_write(h.cp, REQUEST_CONTROL, sizeof(REQUEST_CONTROL));
	printk("central: unencrypted Control Point write: ATT 0x%02x\n", att);
	LOOP_CHECK(att == ATT_ENCRYPTION || att == ATT_AUTHENTICATION,
		   "unencrypted write: ATT 0x%02x", att);
	loop_central_disconnect();
	k_sleep(K_MSEC(300));

	/* 2. Bond (the peripheral's app window is open now) */
	(void)loop_central_connect();
	err = loop_central_secure(BT_SECURITY_L2);
	LOOP_CHECK(err == BT_SECURITY_ERR_SUCCESS, "pairing: err %d", err);
	discover(&h);
	LOOP_CHECK(loop_central_subscribe(&h.svc, h.cp, BT_GATT_CCC_INDICATE) == 0u, "CP CCC");
	LOOP_CHECK(loop_central_subscribe(&h.svc, h.status, BT_GATT_CCC_NOTIFY) == 0u,
		   "Status CCC");
	LOOP_CHECK(loop_central_subscribe(&h.svc, h.racp, BT_GATT_CCC_INDICATE) == 0u,
		   "RACP CCC");
	LOOP_CHECK(loop_central_write(h.cp, REQUEST_CONTROL, sizeof(REQUEST_CONTROL)) == 0u,
		   "Request Control write");
	LOOP_CHECK(cp_result(&h, RADIANT_ACT_OP_REQUEST_CONTROL) == RADIANT_ACT_CP_SUCCESS,
		   "Request Control result");
	loop_central_flush();
	LOOP_CHECK(loop_central_write(h.cp, move, sizeof(move)) == 0u, "MOVE_TO write");
	LOOP_CHECK(cp_result(&h, RADIANT_ACT_OP_MOVE_TO) == RADIANT_ACT_CP_SUCCESS,
		   "MOVE_TO result");
	/* the Status procedure records follow, to this link, up to the end */
	end = k_uptime_get() + 3000;
	while (!done && k_uptime_get() < end) {
		if (!loop_central_try_value(&v, K_MSEC(100)) || v.handle != h.status) {
			continue;
		}
		LOOP_CHECK(v.len == 9u && v.data[0] == 0x01u, "Status record %02x len %u",
			   v.data[0], v.len);
		printk("central: Status procedure op 0x%02x state %u\n", v.data[4], v.data[5]);
		done = v.data[4] == RADIANT_ACT_OP_MOVE_TO && v.data[5] == RADIANT_ACT_COMPLETED;
	}
	LOOP_CHECK(done, "no Status record of MOVE_TO completed");

	/* RACP: Report Number of Stored Records, all; Delete refused */
	loop_central_flush();
	LOOP_CHECK(loop_central_write(h.racp, racp_number, sizeof(racp_number)) == 0u,
		   "RACP write");
	loop_central_wait_value(h.racp, &v, VALUE_TIMEOUT);
	LOOP_CHECK(v.len == 4u && v.data[0] == 0x05u, "RACP number response %02x len %u",
		   v.data[0], v.len);
	printk("central: RACP %u stored records\n", sys_get_le16(&v.data[2]));
	LOOP_CHECK(loop_central_write(h.racp, racp_delete, sizeof(racp_delete)) == 0u,
		   "RACP delete write");
	loop_central_wait_value(h.racp, &v, VALUE_TIMEOUT);
	LOOP_CHECK(v.len == 4u && v.data[0] == 0x06u && v.data[2] == 0x02u && v.data[3] == 0x02u,
		   "RACP delete: %02x %02x %02x %02x", v.data[0], v.data[1], v.data[2],
		   v.data[3]);

	/* Remove Controller, its own slot: the component deletes the bond and
	 * the link goes (the write's response may be lost with it) */
	(void)loop_central_write(h.cp, remove_self, sizeof(remove_self));
	loop_central_wait_disconnected();
	printk("central: the component ended the link after removing the slot\n");
	k_sleep(K_MSEC(300));

	/* 3. The stale key: the component has none */
	(void)loop_central_connect();
	err = loop_central_secure(BT_SECURITY_L2);
	printk("central: encrypting with the removed bond: err %d\n", err);
	LOOP_CHECK(err != BT_SECURITY_ERR_SUCCESS, "the removed bond still encrypts");
	finish("central_ecomp");
}

/* ── Two centrals and a RadiANT controller ──────────────────────────────── */

#define ECOMP2_BURST   8
/* The shared instant (simulated uptime) at which both bursts start. */
#define ECOMP2_BURST_MS 9000

static void ecomp2(const char *name, uint32_t delay_ms, uint8_t base)
{
	uint8_t body[2] = { RADIANT_ACT_OP_MOVE_TO, 0 };
	struct ecomp_handles h;
	enum bt_security_err err;
	int answered = 0;
	int succeeded = 0;
	int64_t wait;

	TEST_START("%s", name);
	k_sleep(K_MSEC(delay_ms));
	loop_central_init();
	(void)loop_central_connect();
	err = loop_central_secure(BT_SECURITY_L2);
	LOOP_CHECK(err == BT_SECURITY_ERR_SUCCESS, "%s pairing: err %d", name, err);
	discover(&h);
	LOOP_CHECK(loop_central_subscribe(&h.svc, h.cp, BT_GATT_CCC_INDICATE) == 0u, "CP CCC");
	LOOP_CHECK(loop_central_write(h.cp, REQUEST_CONTROL, sizeof(REQUEST_CONTROL)) == 0u,
		   "Request Control write");
	LOOP_CHECK(cp_result(&h, RADIANT_ACT_OP_REQUEST_CONTROL) == RADIANT_ACT_CP_SUCCESS,
		   "%s Request Control result", name);

	wait = ECOMP2_BURST_MS - k_uptime_get();
	LOOP_CHECK(wait > 0, "%s ready only at %lld ms", name, (long long)k_uptime_get());
	k_sleep(K_MSEC(wait));
	for (int k = 0; k < ECOMP2_BURST; k++) {
		body[1] = (uint8_t)(base + k);
		LOOP_CHECK(loop_central_write(h.cp, body, sizeof(body)) == 0u, "%s write %d",
			   name, k);
	}
	for (int k = 0; k < ECOMP2_BURST; k++) {
		uint8_t r = cp_result(&h, RADIANT_ACT_OP_MOVE_TO);

		LOOP_CHECK(r == RADIANT_ACT_CP_SUCCESS || r == RADIANT_ACT_CP_FAILED,
			   "%s burst %d: result %u", name, k, r);
		answered++;
		succeeded += r == RADIANT_ACT_CP_SUCCESS ? 1 : 0;
	}
	printk("central %s: %d of %d commands answered, %d succeeded\n", name, answered,
	       ECOMP2_BURST, succeeded);
	LOOP_CHECK(succeeded >= 1, "%s: no command ran", name);
	k_sleep(K_MSEC(500));
	finish(name);
}

static void test_ecomp2_a(void)
{
	ecomp2("central_ecomp2_a", 0u, 10u);
}

static void test_ecomp2_b(void)
{
	ecomp2("central_ecomp2_b", 1500u, 50u);
}

static const struct bst_test_instance ecomp_tests[] = {
	LOOP_TEST("central_ecomp", test_ecomp),
	LOOP_TEST("central_ecomp2_a", test_ecomp2_a),
	LOOP_TEST("central_ecomp2_b", test_ecomp2_b),
	BSTEST_END_MARKER,
};

struct bst_test_list *central_ecomp_tests_install(struct bst_test_list *tests)
{
	return bst_add_tests(tests, ecomp_tests);
}
