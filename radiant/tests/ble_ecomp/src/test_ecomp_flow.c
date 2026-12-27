/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The BLE binding's flows on native_sim (docs/radiant-actuator.md 10.2, 15.3,
 * 23): the Control Point flow (response, then a Status record for every
 * state, to the writer only), the security gate (unencrypted, legacy keys,
 * level 4, the CCCD, a link that is encrypted but not bonded), RACP's
 * operators and its requester-only records, bond to slot (the window's
 * role, open pairing's declared role and its floors, a full table refused
 * before the bond is made, the same identity taking its slot back), and
 * revocation: a removed slot deletes its bond, a deleted bond removes its
 * slot. Contention: two BLE centrals and a RadiANT controller on one
 * component.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_ble_ecomp.h>

#include "fixture.h"
#include "../../act_rx_sweep.h"

#define CHR(x) RADIANT_BLE_ECOMP_CHR_##x
#define ATT(x) RADIANT_BLE_ECOMP_ATT_##x

static const uint8_t MOVE_40[] = { RADIANT_ACT_OP_MOVE_TO, 40 };
static const uint8_t MOVE_90[] = { RADIANT_ACT_OP_MOVE_TO, 90 };

/* The state of the last Status procedure record to `link`, or -1. */
static int last_state(uint8_t link, uint8_t opcode)
{
	int st = -1;

	for (int i = 0; i < fx.n; i++) {
		const struct radiant_ble_ecomp_msg *m = &fx.out[i];

		if (m->link == link && m->chr == CHR(STATUS) &&
		    m->data[0] == RADIANT_ACT_ST_PROCEDURE && m->data[4] == opcode) {
			st = m->data[5];
		}
	}
	return st;
}

static int count(uint8_t link, uint8_t chr)
{
	int n = 0;

	for (int i = 0; i < fx.n; i++) {
		n += fx.out[i].link == link && fx.out[i].chr == chr;
	}
	return n;
}

static void stationary(void)
{
	radiant_act_set_sensor(&fx.core, fx.now, 0);
	radiant_act_confirm_stationary(&fx.core, fx.now);
}

ZTEST(ecomp_flow, test_control_point_flow)
{
	int cp;

	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	zassert_equal(fx.core.slots[0].role, RADIANT_ACT_ROLE_CONFIG_APP);
	zassert_true(radiant_ble_ecomp_protected(&fx.e, fx.core.slots[0].address));
	/* the window closed with the pairing */
	zassert_equal(fx.core.window, RADIANT_ACT_WINDOW_CLOSED);

	/* a write before Request Control: Operation Failed, reason 1 (11 #50) */
	fx_clear();
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, sizeof(MOVE_40)), ATT(OK));
	(void)fx_drain();
	cp = fx_find(0, CHR(CP), 0);
	zassert_true(cp >= 0);
	zassert_equal(fx.out[cp].data[2], RADIANT_ACT_CP_FAILED);
	zassert_equal(last_state(0, RADIANT_ACT_OP_MOVE_TO), RADIANT_ACT_REJECTED);

	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
	stationary();
	fx_clear();
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, sizeof(MOVE_40)), ATT(OK));
	(void)fx_drain();
	cp = fx_find(0, CHR(CP), 0);
	zassert_true(cp >= 0);
	zassert_equal(fx.out[cp].len, 3);
	zassert_equal(fx.out[cp].data[0], 0x80);
	zassert_equal(fx.out[cp].data[1], RADIANT_ACT_OP_MOVE_TO);
	zassert_equal(fx.out[cp].data[2], RADIANT_ACT_CP_SUCCESS);
	/* the Status record follows the response */
	zassert_true(fx_find(0, CHR(STATUS), cp) > cp);
	zassert_equal(last_state(0, RADIANT_ACT_OP_MOVE_TO), RADIANT_ACT_EXECUTING);
	fx_clear();
	fx_advance(TEST_KIND_MOVE_MS + 10);
	(void)fx_drain();
	zassert_equal(count(0, CHR(CP)), 0, "one response per command");
	zassert_equal(last_state(0, RADIANT_ACT_OP_MOVE_TO), RADIANT_ACT_COMPLETED);
	zassert_equal(fx.kind.position, 40);
}

ZTEST(ecomp_flow, test_unencrypted_write_refused)
{
	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	/* the same controller's link before it encrypted */
	radiant_ble_ecomp_security(&fx.e, 0, 1, false, true);
	fx_clear();
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, sizeof(MOVE_40)),
		      ATT(ENCRYPTION));
	zassert_equal(fx_write(0, CHR(RACP), (const uint8_t[]){ 1, 1 }, 2),
		      ATT(ENCRYPTION));
	/* a stranger's link */
	fx_link(1, 9, false, 1);
	zassert_equal(fx_write(1, CHR(CP), MOVE_40, sizeof(MOVE_40)),
		      ATT(ENCRYPTION));
	(void)fx_drain();
	zassert_equal(fx.n, 0, "nothing answered, nothing ran");
	zassert_equal(fx.kind.handled, 0);
}

ZTEST(ecomp_flow, test_legacy_keys_refused)
{
	uint8_t a[6];
	uint32_t events;

	fx_init(NULL);
	fx_addr(3, a);
	zassert_ok(radiant_act_open_window(&fx.core, fx.now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	fx_link(0, 3, false, 2);
	radiant_ble_ecomp_security(&fx.e, 0, 2, false, false);
	events = fx.core.events_total;
	/* a legacy bond is refused when it completes: no slot */
	zassert_true(radiant_ble_ecomp_bonded(&fx.e, fx.now, 0, a, false, 2) < 0);
	zassert_equal(radiant_act_ble_slot(&fx.core, a), -1);
	zassert_equal(fx.e.refused_legacy, 1);
	zassert_equal(fx.core.events_total, events + 1, "pairing refused");
	/* and its encrypted legacy link cannot write */
	radiant_ble_ecomp_security(&fx.e, 0, 2, false, true);
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, sizeof(MOVE_40)),
		      ATT(AUTHENTICATION));
	/* the window is still open for a proper pairing */
	zassert_equal(radiant_ble_ecomp_may_pair(&fx.e, fx.now, a), 0);
}

static void level4(struct radiant_act_config *cfg)
{
	cfg->ble_level4 = true;
}

ZTEST(ecomp_flow, test_level4_checked_in_the_handler)
{
	uint8_t v[64];

	fx_init(level4);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	/* a Just Works SC bond: level 2 with SC keys - Zephyr's
	 * BT_GATT_PERM_WRITE_LESC would let it through (10.2) */
	radiant_ble_ecomp_security(&fx.e, 0, 2, true, true);
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, sizeof(MOVE_40)),
		      ATT(AUTHENTICATION));
	radiant_ble_ecomp_security(&fx.e, 0, 3, true, true);
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, sizeof(MOVE_40)),
		      ATT(AUTHENTICATION));
	radiant_ble_ecomp_security(&fx.e, 0, 4, true, true);
	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
	/* Feature declares it: policy byte bit 4 */
	zassert_true(radiant_ble_ecomp_feature(&fx.e, v, sizeof(v)) > 0);
	zassert_true(v[12] & (1u << 4));
}

/* 10.2, owner ruling 2026-12-19: a head unit on a level 2 bond displays on
 * a component that declares level 4; it never commands. */
ZTEST(ecomp_flow, test_display_link_at_level2)
{
	fx_init(level4);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0, "the bond stays");
	radiant_ble_ecomp_security(&fx.e, 0, 2, true, true);
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, RADIANT_BLE_ECOMP_CHR_FEATURE,
					       RADIANT_BLE_ECOMP_OP_READ),
		      ATT(OK));
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, CHR(DATA),
					       RADIANT_BLE_ECOMP_OP_READ),
		      ATT(OK));
	for (uint8_t c = CHR(CP); c <= CHR(DATA); c++) {
		zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, c,
						       RADIANT_BLE_ECOMP_OP_SUBSCRIBE),
			      ATT(OK), "subscribe %u at level 2", c);
	}
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, sizeof(MOVE_40)),
		      ATT(AUTHENTICATION));
	zassert_equal(fx_write(0, CHR(RACP), (const uint8_t[]){ 1, 1 }, 2),
		      ATT(AUTHENTICATION));
	/* an open link reads Feature, and display needs level 2 */
	fx_link(1, 9, false, 1);
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 1, CHR(STATUS),
					       RADIANT_BLE_ECOMP_OP_SUBSCRIBE),
		      ATT(ENCRYPTION));
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 1, CHR(CP),
					       RADIANT_BLE_ECOMP_OP_SUBSCRIBE),
		      ATT(ENCRYPTION));
}

/* 10.2 and 23.3 (owner ruling 2026-12-19, accepted as recommended):
 * Feature alone is readable before pairing, for discovery; every other
 * read and every subscription needs an encrypted link (level 2), declared
 * level 4 or not. */
ZTEST(ecomp_flow, test_open_link_reads_feature_only)
{
	fx_init(NULL);
	fx_link(0, 9, false, 1);
	zassert_equal(radiant_ble_ecomp_level_needed(&fx.e,
						     RADIANT_BLE_ECOMP_CHR_FEATURE,
						     RADIANT_BLE_ECOMP_OP_READ, 0xFFu),
		      1u);
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, RADIANT_BLE_ECOMP_CHR_FEATURE,
					       RADIANT_BLE_ECOMP_OP_READ),
		      ATT(OK));
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, CHR(DATA),
					       RADIANT_BLE_ECOMP_OP_READ),
		      ATT(ENCRYPTION));
	for (uint8_t c = CHR(CP); c <= CHR(DATA); c++) {
		zassert_equal(radiant_ble_ecomp_level_needed(
				      &fx.e, c, RADIANT_BLE_ECOMP_OP_SUBSCRIBE, 0xFFu),
			      2u, "subscribe %u", c);
		zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, c,
						       RADIANT_BLE_ECOMP_OP_SUBSCRIBE),
			      ATT(ENCRYPTION), "subscribe %u open", c);
	}
	/* encrypted at level 2: display is open to it, Feature too */
	radiant_ble_ecomp_security(&fx.e, 0, 2, true, false);
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, CHR(DATA),
					       RADIANT_BLE_ECOMP_OP_READ),
		      ATT(OK));
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, CHR(EVENT),
					       RADIANT_BLE_ECOMP_OP_SUBSCRIBE),
		      ATT(OK));
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, RADIANT_BLE_ECOMP_CHR_FEATURE,
					       RADIANT_BLE_ECOMP_OP_READ),
		      ATT(OK));
}

/* While a reset is not all written nothing is added: the next start would remove it. */
ZTEST(ecomp_flow, test_add_controller_refused_while_held)
{
	uint8_t add[19] = { RADIANT_ACT_OP_ADD_CONTROLLER, 0, 0 };
	uint8_t used;

	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
	radiant_ble_ecomp_security(&fx.e, 0, 4, true, true);
	used = radiant_act_used_slots(&fx.core);
	fx.core.windows_held = true;
	(void)fx_write(0, CHR(CP), add, sizeof(add));
	zassert_equal(radiant_act_used_slots(&fx.core), used);
	fx.core.windows_held = false;
	(void)fx_write(0, CHR(CP), add, sizeof(add));
	zassert_equal(radiant_act_used_slots(&fx.core), used + 1u);
}

/* Add Controller carries a key: level 4 always, declared or not (10.2). */
ZTEST(ecomp_flow, test_add_controller_needs_level4)
{
	/* role 0, transport 0 (RadiANT), K_slot */
	uint8_t add[19] = { RADIANT_ACT_OP_ADD_CONTROLLER, 0, 0 };

	for (uint8_t i = 0; i < 16u; i++) {
		add[3 + i] = i;
	}
	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS,
		      "other commands at level 2");
	zassert_equal(fx_write(0, CHR(CP), add, sizeof(add)),
		      ATT(AUTHENTICATION));
	radiant_ble_ecomp_security(&fx.e, 0, 4, true, true);
	fx_clear();
	zassert_equal(fx_write(0, CHR(CP), add, sizeof(add)), ATT(OK));
	(void)fx_drain();
	zassert_true(fx_find(0, CHR(CP), 0) >= 0, "answered at level 4");
}

static void level4_all(struct radiant_act_config *cfg)
{
	cfg->ble_level4 = true;
}

/* CONFIG_RADIANT_BLE_ECOMP_L4_ALL: level 4 for every operation; a bond
 * below it is refused like a legacy one. */
ZTEST(ecomp_flow, test_level4_for_everything)
{
	uint8_t a[6];
	uint32_t events;

	fx_init(level4_all);
	fx.e.l4_all = true;
	fx_addr(3, a);
	zassert_ok(radiant_act_open_window(&fx.core, fx.now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	fx_link(0, 3, false, 2);
	events = fx.core.events_total;
	zassert_true(radiant_ble_ecomp_bonded(&fx.e, fx.now, 0, a, true, 2) < 0);
	zassert_equal(radiant_act_ble_slot(&fx.core, a), -1);
	zassert_equal(fx.e.refused_level, 1);
	zassert_equal(fx.core.events_total, events + 1, "pairing refused");
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, RADIANT_BLE_ECOMP_CHR_FEATURE,
					       RADIANT_BLE_ECOMP_OP_READ),
		      ATT(AUTHENTICATION));
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, CHR(STATUS),
					       RADIANT_BLE_ECOMP_OP_SUBSCRIBE),
		      ATT(AUTHENTICATION));
	/* the window is still open: a level 4 bond is taken */
	radiant_ble_ecomp_security(&fx.e, 0, 4, true, false);
	zassert_true(radiant_ble_ecomp_bonded(&fx.e, fx.now, 0, a, true, 4) >= 0);
	zassert_equal(radiant_ble_ecomp_access(&fx.e, 0, RADIANT_BLE_ECOMP_CHR_FEATURE,
					       RADIANT_BLE_ECOMP_OP_READ),
		      ATT(OK));
	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
	/* and a link that falls below it (a test's view) is refused */
	radiant_ble_ecomp_security(&fx.e, 0, 3, true, true);
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, sizeof(MOVE_40)),
		      ATT(AUTHENTICATION));
}

ZTEST(ecomp_flow, test_cccd_and_length)
{
	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	radiant_ble_ecomp_subscribe(&fx.e, 0, CHR(CP), false);
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, sizeof(MOVE_40)),
		      ATT(CCC_IMPROPER));
	radiant_ble_ecomp_subscribe(&fx.e, 0, CHR(CP), true);
	radiant_ble_ecomp_subscribe(&fx.e, 0, CHR(RACP), false);
	zassert_equal(fx_write(0, CHR(RACP), (const uint8_t[]){ 1, 1 }, 2),
		      ATT(CCC_IMPROPER));
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, 0), ATT(INVALID_LENGTH));
}

ZTEST(ecomp_flow, test_encrypted_but_not_bonded)
{
	int i;

	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	/* the same identity address, encrypted, but no bond (a spoof) */
	fx_link(1, 1, false, 2);
	fx_clear();
	zassert_equal(fx_write(1, CHR(CP), MOVE_40, sizeof(MOVE_40)), ATT(OK));
	zassert_equal(fx_write(1, CHR(RACP), (const uint8_t[]){ 1, 1 }, 2),
		      ATT(OK));
	(void)fx_drain();
	i = fx_find(1, CHR(CP), 0);
	zassert_true(i >= 0);
	zassert_equal(fx.out[i].data[2], RADIANT_ACT_CP_NOT_PERMITTED);
	i = fx_find(1, CHR(RACP), 0);
	zassert_true(i >= 0);
	zassert_equal(fx.out[i].data[3], RADIANT_BLE_ECOMP_RACP_OPCODE_UNSUPPORTED);
	zassert_equal(count(0, CHR(CP)), 0, "nothing to the real controller");
}

ZTEST(ecomp_flow, test_racp_operators)
{
	static const uint8_t number_all[] = { 4, RADIANT_ACT_RACP_OP_ALL };
	static const uint8_t report_last[] = { 1, RADIANT_ACT_RACP_OP_LAST, 1 };
	static const uint8_t report_all[] = { 1, RADIANT_ACT_RACP_OP_ALL };
	static const uint8_t del[] = { 2, RADIANT_ACT_RACP_OP_ALL };
	static const uint8_t abort_[] = { 3, 0 };
	static const uint8_t stream[] = { 1, RADIANT_ACT_RACP_OP_ALL, 0x10 };
	int i;
	int n_ring;

	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	fx_link(1, 7, false, 1);  /* an open subscriber: no stored records */
	radiant_ble_ecomp_subscribe(&fx.e, 1, CHR(EVENT), true);
	for (int k = 0; k < 20; k++) {
		(void)radiant_act_log_event(&fx.core, RADIANT_ACT_EV_CALIBRATION,
					    NULL, 0);
	}
	n_ring = fx.core.ring_n;
	zassert_equal(n_ring, RADIANT_ACT_EVENT_RING);

	fx_clear();
	zassert_equal(fx_write(0, CHR(RACP), number_all, sizeof(number_all)),
		      ATT(OK));
	(void)fx_drain();
	i = fx_find(0, CHR(RACP), 0);
	zassert_true(i >= 0);
	zassert_equal(fx.out[i].data[0], RADIANT_BLE_ECOMP_RACP_NUMBER_RESPONSE);
	zassert_equal(fx.out[i].data[2], n_ring);

	fx_clear();
	zassert_equal(fx_write(0, CHR(RACP), report_all, sizeof(report_all)),
		      ATT(OK));
	(void)fx_drain();
	zassert_equal(count(0, CHR(EVENT)), n_ring, "every stored event");
	zassert_equal(count(1, CHR(EVENT)), 0, "to the requester only");
	zassert_equal(count(RADIANT_BLE_ECOMP_ALL, CHR(EVENT)), 0);
	i = fx_find(0, CHR(RACP), 0);
	zassert_equal(i, fx.n - 1, "the response ends the transfer");
	zassert_equal(fx.out[i].data[3], RADIANT_ACT_RACP_SUCCESS);

	fx_clear();
	zassert_equal(fx_write(0, CHR(RACP), report_last, sizeof(report_last)),
		      ATT(OK));
	(void)fx_drain();
	zassert_equal(count(0, CHR(EVENT)), 1);

	/* Delete is refused (23.6) */
	fx_clear();
	zassert_equal(fx_write(0, CHR(RACP), del, sizeof(del)), ATT(OK));
	(void)fx_drain();
	i = fx_find(0, CHR(RACP), 0);
	zassert_equal(fx.out[i].data[2], 2);
	zassert_equal(fx.out[i].data[3], RADIANT_BLE_ECOMP_RACP_OPCODE_UNSUPPORTED);

	/* a transfer in progress: another report waits (0xFE), Abort ends it */
	fx_clear();
	zassert_equal(fx_write(0, CHR(RACP), report_all, sizeof(report_all)),
		      ATT(OK));
	zassert_equal(fx_write(0, CHR(RACP), report_all, sizeof(report_all)),
		      ATT(IN_PROGRESS));
	zassert_equal(fx_write(0, CHR(RACP), abort_, sizeof(abort_)), ATT(OK));
	(void)fx_drain();
	zassert_equal(count(0, CHR(EVENT)), 0, "aborted before any record");
	i = fx_find(0, CHR(RACP), 0);
	zassert_equal(fx.out[i].data[2], 3);
	zassert_equal(fx.out[i].data[3], RADIANT_ACT_RACP_SUCCESS);

	/* a kind stream with no hook */
	fx_clear();
	zassert_equal(fx_write(0, CHR(RACP), stream, sizeof(stream)), ATT(OK));
	(void)fx_drain();
	i = fx_find(0, CHR(RACP), 0);
	zassert_equal(fx.out[i].data[3],
		      RADIANT_BLE_ECOMP_RACP_OPERAND_UNSUPPORTED);

	/* the requester leaves mid-transfer: nothing more is sent */
	fx_clear();
	zassert_equal(fx_write(0, CHR(RACP), report_all, sizeof(report_all)),
		      ATT(OK));
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 0);
	(void)fx_drain();
	zassert_equal(count(0, CHR(EVENT)) + count(0, CHR(RACP)), 0);
}

/* 23.6, the SIG RACP: an operator the opcode does not take is answered
 * Invalid Operator (0x03): Null or an RFU value on a report, anything but
 * Null on Abort. Nothing else is sent, and no transfer starts. */
ZTEST(ecomp_flow, test_racp_invalid_operator)
{
	static const uint8_t bad[][2] = {
		{ RADIANT_ACT_RACP_REPORT, RADIANT_BLE_ECOMP_RACP_OP_NULL },
		{ RADIANT_ACT_RACP_REPORT, 7 },
		{ RADIANT_ACT_RACP_REPORT_NUMBER, 0xFF },
		{ RADIANT_ACT_RACP_ABORT, RADIANT_ACT_RACP_OP_ALL },
	};
	static const uint8_t number_all[] = { RADIANT_ACT_RACP_REPORT_NUMBER,
					      RADIANT_ACT_RACP_OP_ALL };
	int i;

	zassert_equal(RADIANT_BLE_ECOMP_RACP_INVALID_OPERATOR, 0x03u);
	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	(void)radiant_act_log_event(&fx.core, RADIANT_ACT_EV_CALIBRATION, NULL, 0);
	for (size_t k = 0; k < ARRAY_SIZE(bad); k++) {
		fx_clear();
		zassert_equal(fx_write(0, CHR(RACP), bad[k], 2), ATT(OK));
		(void)fx_drain();
		zassert_equal(count(0, CHR(EVENT)), 0, "case %u", (unsigned)k);
		zassert_equal(count(0, CHR(RACP)), 1, "case %u", (unsigned)k);
		i = fx_find(0, CHR(RACP), 0);
		zassert_true(i >= 0);
		zassert_equal(fx.out[i].data[0], RADIANT_BLE_ECOMP_RACP_RESPONSE);
		zassert_equal(fx.out[i].data[2], bad[k][0]);
		zassert_equal(fx.out[i].data[3],
			      RADIANT_BLE_ECOMP_RACP_INVALID_OPERATOR, "case %u",
			      (unsigned)k);
		zassert_false(fx.e.racp_active, "no transfer started");
	}
	/* a valid one is still answered */
	fx_clear();
	zassert_equal(fx_write(0, CHR(RACP), number_all, sizeof(number_all)),
		      ATT(OK));
	(void)fx_drain();
	i = fx_find(0, CHR(RACP), 0);
	zassert_true(i >= 0);
	zassert_equal(fx.out[i].data[0], RADIANT_BLE_ECOMP_RACP_NUMBER_RESPONSE);
}

/* *Within range* (4) is a valid operator the event store has no case for:
 * Operator Not Supported (0x04), for a report and for Report Number, with
 * nothing else sent and no transfer started (follow-up accepted
 * 2026-12-19; it was an empty answer, *no records*). */
ZTEST(ecomp_flow, test_racp_within_range_not_supported)
{
	static const uint8_t opcodes[] = { RADIANT_ACT_RACP_REPORT,
					   RADIANT_ACT_RACP_REPORT_NUMBER };
	int i;

	zassert_equal(RADIANT_BLE_ECOMP_RACP_OPERATOR_UNSUPPORTED, 0x04u);
	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	(void)radiant_act_log_event(&fx.core, RADIANT_ACT_EV_CALIBRATION, NULL, 0);
	for (size_t k = 0; k < ARRAY_SIZE(opcodes); k++) {
		const uint8_t req[] = { opcodes[k], 4u, RADIANT_ACT_FILTER_EVENT,
					0, 0, 10, 0 };

		fx_clear();
		zassert_equal(fx_write(0, CHR(RACP), req, sizeof(req)), ATT(OK));
		(void)fx_drain();
		zassert_equal(count(0, CHR(EVENT)), 0, "case %u", (unsigned)k);
		zassert_equal(count(0, CHR(RACP)), 1, "case %u", (unsigned)k);
		i = fx_find(0, CHR(RACP), 0);
		zassert_true(i >= 0);
		zassert_equal(fx.out[i].data[0], RADIANT_BLE_ECOMP_RACP_RESPONSE);
		zassert_equal(fx.out[i].data[2], opcodes[k]);
		zassert_equal(fx.out[i].data[3],
			      RADIANT_BLE_ECOMP_RACP_OPERATOR_UNSUPPORTED,
			      "case %u", (unsigned)k);
		zassert_false(fx.e.racp_active, "no transfer started");
	}
}

static void safe_after_2(struct radiant_act_config *cfg)
{
	cfg->comm_loss = RADIANT_ACT_COMM_SAFE_AFTER_T;
	cfg->comm_loss_t_s = 2;
}

/* Owner ruling 121: a remote whose bond is deleted at the component is gone: with no
 * other, communication loss moves nothing. */
ZTEST(ecomp_flow, test_unpaired_remote_is_none_to_lose)
{
	uint8_t a[6];

	fx_addr(1, a);
	for (int gone = 0; gone < 2; gone++) {
		fx_init(safe_after_2);
		zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 0);
		zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
		if (gone != 0) {
			zassert_true(radiant_act_ble_unpaired(&fx.core, fx.now, a));
		}
		fx_advance(5000);
		zassert_equal(fx.core.at_fallback, gone == 0);
	}
}

ZTEST(ecomp_flow, test_remove_controller_deletes_its_bond)
{
	uint8_t a1[6];
	uint8_t a2[6];
	uint8_t rm[] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, 0 };
	int i;

	fx_init(NULL);
	fx_addr(1, a1);
	fx_addr(2, a2);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	zassert_equal(fx_pair(1, 2, RADIANT_ACT_WINDOW_REMOTE), 1);
	zassert_equal(fx.core.slots[1].role, RADIANT_ACT_ROLE_RIDER);
	zassert_true(radiant_ble_ecomp_protected(&fx.e, a2));
	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
	zassert_equal(fx_request_control(1), RADIANT_ACT_CP_SUCCESS);

	/* the configuration app removes the remote's slot */
	rm[1] = 1;
	fx_clear();
	zassert_equal(fx_write(0, CHR(CP), rm, sizeof(rm)), ATT(OK));
	(void)fx_drain();
	i = fx_find(0, CHR(CP), 0);
	zassert_equal(fx.out[i].data[2], RADIANT_ACT_CP_SUCCESS);
	zassert_equal(fx.nunpaired, 1, "its bond goes (bt_unpair)");
	zassert_mem_equal(fx.unpaired[0], a2, 6);
	zassert_false(radiant_ble_ecomp_protected(&fx.e, a2));
	/* until the host drops the link, its writes find no slot */
	fx_clear();
	zassert_equal(fx_write(1, CHR(CP), MOVE_40, sizeof(MOVE_40)), ATT(OK));
	(void)fx_drain();
	i = fx_find(1, CHR(CP), 0);
	zassert_equal(fx.out[i].data[2], RADIANT_ACT_CP_NOT_PERMITTED);
	/* bt_unpair's own bond_deleted callback finds nothing left to do */
	radiant_ble_ecomp_bond_deleted(&fx.e, fx.now, a2);
	zassert_equal(radiant_act_used_slots(&fx.core), 1);
	/* reconnecting without keys: unencrypted, refused */
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 1);
	fx_link(1, 2, false, 1);
	zassert_equal(fx_write(1, CHR(CP), MOVE_40, sizeof(MOVE_40)),
		      ATT(ENCRYPTION));
	/* and it cannot pair again outside a window */
	zassert_true(radiant_ble_ecomp_may_pair(&fx.e, fx.now, a2) < 0);
}

/* 28.1.6: any role removes its own slot. The answer still goes to the
 * requester (the model's proc.conn): the Control Point response, Success,
 * and the Status record of the procedure, though the slot is gone by the
 * time the core reports - and only then is the bond deleted. */
ZTEST(ecomp_flow, test_remove_own_slot_is_answered)
{
	uint8_t a1[6];
	uint8_t rm[] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, 1 };
	int i;

	fx_init(NULL);
	fx_addr(1, a1);
	zassert_equal(fx_pair(0, 2, RADIANT_ACT_WINDOW_APP), 0);
	zassert_equal(fx_pair(1, 1, RADIANT_ACT_WINDOW_REMOTE), 1);
	zassert_equal(fx_request_control(1), RADIANT_ACT_CP_SUCCESS);
	fx_clear();
	zassert_equal(fx_write(1, CHR(CP), rm, sizeof(rm)), ATT(OK));
	(void)fx_drain();
	zassert_equal(radiant_ble_ecomp_link_slot(&fx.e, 1), -1, "slot gone");
	i = fx_find(1, CHR(CP), 0);
	zassert_true(i >= 0, "no Control Point response to the requester");
	zassert_equal(fx.out[i].data[0], RADIANT_ACT_CP_RESPONSE);
	zassert_equal(fx.out[i].data[1], RADIANT_ACT_OP_REMOVE_CONTROLLER);
	zassert_equal(fx.out[i].data[2], RADIANT_ACT_CP_SUCCESS);
	zassert_equal(last_state(1, RADIANT_ACT_OP_REMOVE_CONTROLLER),
		      RADIANT_ACT_COMPLETED, "no Status record to the requester");
	zassert_equal(count(0, CHR(CP)), 0, "the other link got an answer");
	zassert_equal(fx.nunpaired, 1, "its bond goes");
	zassert_mem_equal(fx.unpaired[0], a1, 6);
	/* the answer is not left on for a later procedure of that slot */
	zassert_false(fx.e.req_active);
	fx_clear();
	zassert_equal(fx_write(1, CHR(CP), rm, sizeof(rm)), ATT(OK));
	(void)fx_drain();
	i = fx_find(1, CHR(CP), 0);
	zassert_equal(fx.out[i].data[2], RADIANT_ACT_CP_NOT_PERMITTED);
	zassert_equal(count(1, CHR(STATUS)), 0);
}

ZTEST(ecomp_flow, test_deleted_bond_removes_its_slot)
{
	uint8_t a1[6];
	int ev;

	fx_init(NULL);
	fx_addr(1, a1);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 0);
	fx_clear();
	radiant_ble_ecomp_bond_deleted(&fx.e, fx.now, a1);
	(void)fx_drain();
	zassert_equal(radiant_act_ble_slot(&fx.core, a1), -1);
	/* event 7, controller removed, cause 1 (reset at the component) */
	ev = fx_find(RADIANT_BLE_ECOMP_ALL, CHR(EVENT), 0);
	zassert_true(ev >= 0);
	zassert_equal(fx.out[ev].data[2], RADIANT_ACT_EV_CONTROLLER_REMOVED);
	zassert_equal(fx.out[ev].data[5], 1);
	/* the link lost its bond: its writes find no slot */
	zassert_equal(radiant_ble_ecomp_link_slot(&fx.e, 0), -1);
}

/* A bond deleted for a new pairing: the slot waits for the same remote, which gets it
 * back though a lower one is free. Until then the old link may do nothing. */
ZTEST(ecomp_flow, test_renewed_bond_keeps_its_slot)
{
	uint8_t a1[6];
	uint8_t a2[6];

	fx_init(NULL);
	fx_addr(1, a1);
	fx_addr(2, a2);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 0);
	zassert_equal(fx_pair(1, 2, RADIANT_ACT_WINDOW_REMOTE), 1);
	radiant_ble_ecomp_bond_deleted(&fx.e, fx.now, a1);
	radiant_ble_ecomp_bond_renewed(&fx.e, fx.now, a2);
	(void)fx_drain();
	zassert_equal(radiant_act_ble_slot(&fx.core, a2), 1, "the slot stays");
	zassert_equal(radiant_ble_ecomp_link_slot(&fx.e, 1), -1, "its link has none");
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 1);
	zassert_equal(fx_pair(1, 2, RADIANT_ACT_WINDOW_REMOTE), 1, "the same slot");
	zassert_equal(radiant_ble_ecomp_link_slot(&fx.e, 1), 1);
}

ZTEST(ecomp_flow, test_same_identity_keeps_its_new_bond)
{
	uint8_t a1[6];

	fx_init(NULL);
	fx_addr(1, a1);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 0);
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 0);
	/* the phone lost its keys and pairs again in a window: same slot,
	 * cause 2, and the new bond is not deleted */
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	(void)fx_drain();
	zassert_equal(fx.nunpaired, 0);
	zassert_equal(fx.core.slots[0].role, RADIANT_ACT_ROLE_CONFIG_APP);
	zassert_true(radiant_ble_ecomp_protected(&fx.e, a1));
}

/* 16.4: record 7 is only declared. It frees the old slot of a controller that bonded
 * anew, and no slot of another role. */
ZTEST(ecomp_flow, test_record_7_replaces_its_own_role_only)
{
	static const uint8_t ident[] = { RADIANT_ACT_OP_DESCRIBE, 7, 0x11, 0x22, 0x33, 0x44,
					 0xFF, 0xFF };
	uint8_t lever[6], app[6], anew[6];

	fx_init(NULL);
	fx_addr(1, lever);
	fx_addr(2, app);
	fx_addr(3, anew);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 0);
	zassert_equal(fx_write(0, CHR(CP), ident, sizeof(ident)), ATT(OK));
	(void)fx_drain();
	zassert_true(fx_pair(1, 2, RADIANT_ACT_WINDOW_APP) >= 0);
	zassert_equal(fx_write(1, CHR(CP), ident, sizeof(ident)), ATT(OK));
	(void)fx_drain();
	zassert_true(radiant_act_ble_slot(&fx.core, lever) >= 0, "the rider's lever stays");
	zassert_true(radiant_act_ble_slot(&fx.core, app) >= 0);

	/* the lever, its keys and address lost, in a remote window */
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 0);
	zassert_true(fx_pair(0, 3, RADIANT_ACT_WINDOW_REMOTE) >= 0);
	zassert_equal(fx_write(0, CHR(CP), ident, sizeof(ident)), ATT(OK));
	(void)fx_drain();
	zassert_true(radiant_act_ble_slot(&fx.core, lever) < 0, "its old slot goes");
	zassert_true(radiant_act_ble_slot(&fx.core, anew) >= 0);
	zassert_true(radiant_act_ble_slot(&fx.core, app) >= 0);
}

/* The BLE slots of `id`, as bits. */
static uint32_t slots_of(uint8_t id)
{
	uint8_t a[6];
	uint32_t m = 0u;

	fx_addr(id, a);
	for (uint8_t i = 0; i < fx.cfg.table_size; i++) {
		if (fx.core.slots[i].used && memcmp(fx.core.slots[i].address, a, 6) == 0) {
			m |= 1u << i;
		}
	}
	return m;
}

/* A join as the lever's: records 0, 1 and 7, then Request Control. */
static void join(uint8_t link)
{
	static const uint8_t rec[][8] = {
		{ RADIANT_ACT_OP_DESCRIBE, 0, 1, 1u << 2, 0xFF, 0xFF, 1, 0 },
		{ RADIANT_ACT_OP_DESCRIBE, 1, 1, 0, 0xFF, 0xFF, 0xFF, 0xFF },
		{ RADIANT_ACT_OP_DESCRIBE, 7, 0x11, 0x22, 0x33, 0x44, 0xFF, 0xFF },
	};

	for (size_t i = 0; i < ARRAY_SIZE(rec); i++) {
		zassert_equal(fx_write(link, CHR(CP), rec[i], sizeof(rec[i])), ATT(OK));
	}
	(void)fx_drain();
	zassert_equal(fx_request_control(link), RADIANT_ACT_CP_SUCCESS);
}

/* The slots as stored, a new core, and the bonds of the ids in `bonds` (bits). */
static uint32_t restart(uint32_t bonds)
{
	struct radiant_act_slot kept[RADIANT_ACT_SLOTS];
	uint32_t have = 0u, gone;

	memcpy(kept, fx.core.slots, sizeof(kept));
	fx_init(NULL);
	memcpy(fx.core.slots, kept, sizeof(kept));
	radiant_ble_ecomp_attach(&fx.e, &fx.core);
	for (uint8_t id = 1; id < 8u; id++) {
		have |= (bonds & (1u << id)) != 0u ? slots_of(id) : 0u;
	}
	gone = radiant_ble_ecomp_tidy(&fx.e, fx.now, have);
	(void)fx_drain();
	return gone;
}

static void again(uint8_t link, uint8_t id)
{
	uint8_t a[6];

	fx_addr(id, a);
	radiant_ble_ecomp_bond_renewed(&fx.e, fx.now, a);
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, link);
	zassert_true(fx_pair(link, id, RADIANT_ACT_WINDOW_REMOTE) >= 0);
	join(link);
}

/* Measured on air, 2026-12-26: a lever that had sent record 7 was not known by its
 * address any more, and each second pairing left it two slots. */
ZTEST(ecomp_flow, test_described_remote_pairs_again_in_its_slot)
{
	fx_init(NULL);
	zassert_equal(fx_pair(1, 2, RADIANT_ACT_WINDOW_REMOTE), 0);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 1);
	join(0);
	for (int round = 0; round < 2; round++) {
		for (int i = 0; i < 3; i++) {
			again(0, 1);
			zassert_equal(slots_of(1), BIT(1), "round %d, %d", round, i);
			zassert_true(fx.core.slots[1].session_active);
			zassert_true(fx.core.slots[1].has_desc_rev);
			zassert_equal(fx.nunpaired, 0, "its new bond stays");
		}
		zassert_equal(restart(BIT(1) | BIT(2)), 0u);
		zassert_equal(slots_of(1), BIT(1));
		zassert_equal(slots_of(2), BIT(0));
	}
	/* the bond kept at the component, a new one all the same */
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 1);
	zassert_equal(slots_of(1), BIT(1));
	/* a stranger gets a slot of its own */
	join(0);
	zassert_equal(fx_pair(2, 3, RADIANT_ACT_WINDOW_REMOTE), 2);
	zassert_equal(slots_of(1), BIT(1));
}

/* A start: a described slot without a bond goes too; and of two slots with one address,
 * stored by an older version, the one without a description goes and the bond stays. */
ZTEST(ecomp_flow, test_start_tidies_the_slots)
{
	fx_init(NULL);
	zassert_equal(fx_pair(1, 2, RADIANT_ACT_WINDOW_REMOTE), 0);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 1);
	join(0);
	fx.core.slots[2] = fx.core.slots[1];
	fx.core.slots[2].index = 2;
	fx.core.slots[2].id_type = RADIANT_ACT_ID_ADDRESS;
	fx.core.slots[2].has_desc_rev = false;
	zassert_equal(restart(BIT(1) | BIT(2)), BIT(2));
	zassert_equal(slots_of(1), BIT(1));
	zassert_true(fx.core.slots[1].has_desc_rev);
	zassert_equal(fx.nunpaired, 0, "the bond is slot 1's");
	zassert_equal(restart(BIT(2)), BIT(1), "described, and no bond");
	zassert_equal(slots_of(2), BIT(0));
}

/* The old bond is gone and the new pairing does not come: the slot goes with the
 * window, and only that slot. */
ZTEST(ecomp_flow, test_renewed_slot_goes_with_the_window)
{
	uint8_t a1[6];

	fx_init(NULL);
	fx_addr(1, a1);
	zassert_equal(fx_pair(1, 2, RADIANT_ACT_WINDOW_REMOTE), 0);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 1);
	join(0);
	zassert_ok(radiant_act_open_window(&fx.core, fx.now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	radiant_ble_ecomp_bond_renewed(&fx.e, fx.now, a1);
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 0);
	radiant_ble_ecomp_renew_check(&fx.e, fx.now);
	zassert_equal(slots_of(1), BIT(1), "the window is open");
	fx_advance(RADIANT_ACT_WINDOW_MS + 10);
	radiant_ble_ecomp_renew_check(&fx.e, fx.now);
	zassert_equal(slots_of(1), 0u);
	zassert_equal(slots_of(2), BIT(0));
	/* paired in time: nothing goes later */
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 1);
	again(0, 1);
	fx_advance(RADIANT_ACT_WINDOW_MS + 10);
	radiant_ble_ecomp_renew_check(&fx.e, fx.now);
	zassert_equal(slots_of(1), BIT(1));
}

static void small_table(struct radiant_act_config *cfg)
{
	cfg->table_size = 3;
}

ZTEST(ecomp_flow, test_full_table_refused_never_evicted)
{
	uint8_t a[6];

	fx_init(small_table);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 0);
	zassert_equal(fx_pair(1, 2, RADIANT_ACT_WINDOW_REMOTE), 1);
	zassert_equal(fx_pair(2, 3, RADIANT_ACT_WINDOW_APP), 2);
	/* a fourth: refused before its bond is made */
	fx_addr(4, a);
	zassert_ok(radiant_act_open_window(&fx.core, fx.now,
					   RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_equal(radiant_ble_ecomp_may_pair(&fx.e, fx.now, a),
		      -(int)RADIANT_ACT_R_CONTROLLERS_FULL);
	/* and if a host bonds it anyway, the core refuses the slot */
	fx_link(3 % RADIANT_BLE_ECOMP_LINKS, 4, false, 2);
	zassert_equal(radiant_ble_ecomp_bonded(&fx.e, fx.now,
					       3 % RADIANT_BLE_ECOMP_LINKS, a,
					       true, 2),
		      -(int)RADIANT_ACT_R_CONTROLLERS_FULL);
	zassert_equal(fx.e.refused_full, 1);
	(void)fx_drain();
	zassert_equal(fx.nunpaired, 0, "no windowed slot evicted");
	for (uint8_t id = 1; id <= 3; id++) {
		fx_addr(id, a);
		zassert_true(radiant_ble_ecomp_protected(&fx.e, a));
	}
	/* outside a window nothing pairs */
	fx_advance(RADIANT_ACT_WINDOW_MS + 10);
	zassert_equal(radiant_ble_ecomp_may_pair(&fx.e, fx.now, a),
		      -(int)RADIANT_ACT_R_NOT_PERMITTED);
}

static void open_policy(struct radiant_act_config *cfg)
{
	cfg->table_size = 4;
	cfg->policy = RADIANT_ACT_POLICY_OPEN;
	cfg->open_role = RADIANT_ACT_ROLE_HEAD_UNIT;
}

ZTEST(ecomp_flow, test_open_pairing_floors)
{
	uint8_t a[6];

	fx_init(open_policy);
	/* open pairing: the declared role, no window */
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_CLOSED), 0);
	zassert_equal(fx.core.slots[0].role, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_equal(fx.core.slots[0].route, RADIANT_ACT_ROUTE_OPEN);
	fx_advance(10);
	zassert_equal(fx_pair(1, 2, RADIANT_ACT_WINDOW_CLOSED), 1);
	fx_advance(10);
	/* table 4 keeps 2 for windowed pairing: a third open controller
	 * evicts the least recently used open one, and its bond goes */
	zassert_equal(fx_pair(2, 3, RADIANT_ACT_WINDOW_CLOSED), 0);
	(void)fx_drain();
	fx_addr(1, a);
	zassert_equal(fx.nunpaired, 1);
	zassert_mem_equal(fx.unpaired[0], a, 6);
	zassert_equal(radiant_act_ble_slot(&fx.core, a), -1);
	/* windowed slots are still free */
	zassert_equal(fx_pair(3, 4, RADIANT_ACT_WINDOW_REMOTE), 2);
}

/* ── Contention: two BLE centrals and a RadiANT controller ─────────────── */

static const uint8_t K_SLOT[16] = {
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
	0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
};
static uint32_t radiant_counter = 1;

static void radiant_command(uint8_t slot, const uint8_t *body, size_t len)
{
	struct radiant_act_cmd_head h = {
		.slot = slot,
		.session_check = (uint8_t)(fx.core.session_id & 0xFFu),
		.counter = radiant_counter++,
	};
	struct radiant_act_peer peer = {
		.device_type = fx.core.device_type,
		.devnum = fx.cfg.devnum,
		.session_id = fx.core.session_id,
		.slot = slot,
	};
	struct radiant_sec_key k;
	uint8_t burst[24];

	zassert_ok(radiant_act_cmd_encode(&h, body, len, burst));
	zassert_ok(radiant_act_k_sess(K_SLOT, fx.core.session_id, fx.cfg.devnum,
				      &k));
	zassert_ok(radiant_act_burst_seal(&k, &peer, burst));
	zassert_not_null(radiant_act_radiant_receive(&fx.core, fx.now, burst,
						     sizeof(burst)));
}

ZTEST(ecomp_flow, test_two_centrals_and_a_radiant_controller)
{
	static const uint8_t rc[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 80, 0 };
	int rslot;

	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	zassert_equal(fx_pair(1, 2, RADIANT_ACT_WINDOW_REMOTE), 1);
	rslot = radiant_act_pair_radiant(&fx.core, fx.now, K_SLOT,
					 RADIANT_ACT_ROUTE_APP,
					 RADIANT_ACT_ROLE_RIDER, false);
	zassert_equal(rslot, 2);
	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
	zassert_equal(fx_request_control(1), RADIANT_ACT_CP_SUCCESS);
	radiant_command((uint8_t)rslot, rc, sizeof(rc));
	stationary();

	/* central 0 moves; central 1 supersedes it before it ends; the
	 * RadiANT controller supersedes central 1 */
	fx_clear();
	zassert_equal(fx_write(0, CHR(CP), MOVE_40, sizeof(MOVE_40)), ATT(OK));
	fx_advance(20);
	zassert_equal(fx_write(1, CHR(CP), MOVE_90, sizeof(MOVE_90)), ATT(OK));
	(void)fx_drain();
	zassert_equal(last_state(0, RADIANT_ACT_OP_MOVE_TO),
		      RADIANT_ACT_SUPERSEDED, "to the superseded writer");
	zassert_equal(last_state(1, RADIANT_ACT_OP_MOVE_TO),
		      RADIANT_ACT_EXECUTING);
	fx_advance(20);
	fx_clear();
	radiant_command((uint8_t)rslot, MOVE_40, sizeof(MOVE_40));
	(void)fx_drain();
	zassert_equal(last_state(1, RADIANT_ACT_OP_MOVE_TO),
		      RADIANT_ACT_SUPERSEDED);
	zassert_equal(count(0, CHR(STATUS)) + count(0, CHR(CP)), 0,
		      "nothing about others' procedures to central 0");
	zassert_equal(count(1, CHR(CP)), 0, "no response for a later state");
	fx_advance(TEST_KIND_MOVE_MS + 10);
	zassert_equal(fx.kind.position, 40);
	zassert_equal(fx.e.dropped, 0);
}

/* An app adds a lever on RadiANT, the lever describes itself, and the app adds it again
 * with the same key, as after a lost answer: one slot, with its description and its
 * counters. Another key is another lever. */
ZTEST(ecomp_flow, test_add_controller_twice_is_one_slot)
{
	static const uint8_t rec[][8] = {
		{ RADIANT_ACT_OP_DESCRIBE, 0, 1, 1u << 2, 0xFF, 0xFF, 1, 0 },
		{ RADIANT_ACT_OP_DESCRIBE, 1, 1, 0, 0xFF, 0xFF, 0xFF, 0xFF },
		{ RADIANT_ACT_OP_DESCRIBE, 7, 0x11, 0x22, 0x33, 0x44, 0xFF, 0xFF },
	};
	uint8_t add[19] = { RADIANT_ACT_OP_ADD_CONTROLLER, RADIANT_ACT_ROLE_RIDER,
			    RADIANT_ACT_TRANSPORT_RADIANT };
	const struct radiant_act_slot *s = &fx.core.slots[1];
	uint32_t counter;
	int cp;

	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
	radiant_ble_ecomp_security(&fx.e, 0, 4, true, true);
	memcpy(&add[3], K_SLOT, sizeof(K_SLOT));
	zassert_equal(fx_write(0, CHR(CP), add, sizeof(add)), ATT(OK));
	zassert_equal(radiant_act_used_slots(&fx.core), 2);
	for (size_t i = 0; i < ARRAY_SIZE(rec); i++) {
		radiant_command(1, rec[i], sizeof(rec[i]));
	}
	zassert_true(s->has_desc_rev);
	counter = s->last_counter;
	zassert_true(s->has_last_counter);

	add[1] = RADIANT_ACT_ROLE_HEAD_UNIT;
	fx_clear();
	zassert_equal(fx_write(0, CHR(CP), add, sizeof(add)), ATT(OK));
	(void)fx_drain();
	cp = fx_find(0, CHR(CP), 0);
	zassert_true(cp >= 0);
	zassert_equal(fx.out[cp].data[2], RADIANT_ACT_CP_SUCCESS);
	zassert_equal(fx.out[cp].data[3], 1, "the slot it has");
	zassert_equal(radiant_act_used_slots(&fx.core), 2);
	zassert_equal(s->role, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_true(s->has_desc_rev && s->has_last_counter);
	zassert_equal(s->last_counter, counter, "no old frame counts as new");

	add[3] ^= 1u;
	zassert_equal(fx_write(0, CHR(CP), add, sizeof(add)), ATT(OK));
	zassert_equal(radiant_act_used_slots(&fx.core), 3);
}

/* A burst of commands from one central: every one answered in order, each
 * a procedure of its own, nothing dropped. */
ZTEST(ecomp_flow, test_command_burst)
{
	uint8_t body[2] = { RADIANT_ACT_OP_MOVE_TO, 0 };
	int responses = 0;

	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
	stationary();
	fx_clear();
	for (uint8_t k = 1; k <= 10; k++) {
		body[1] = (uint8_t)(10u * k);
		zassert_equal(fx_write(0, CHR(CP), body, sizeof(body)), ATT(OK));
	}
	(void)fx_drain();
	for (int i = 0; i < fx.n; i++) {
		if (fx.out[i].chr == CHR(CP)) {
			zassert_equal(fx.out[i].data[2], RADIANT_ACT_CP_SUCCESS);
			responses++;
		}
	}
	zassert_equal(responses, 10);
	zassert_equal(fx.e.dropped, 0);
	fx_advance(TEST_KIND_MOVE_MS + 10);
	zassert_equal(fx.kind.position, 100, "the last one wins");
}

/* The procedure id of the first Status record of `opcode` to `link`, or -1. */
static int first_proc_id(uint8_t link, uint8_t opcode)
{
	for (int i = 0; i < fx.n; i++) {
		const struct radiant_ble_ecomp_msg *m = &fx.out[i];

		if (m->link == link && m->chr == CHR(STATUS) &&
		    m->data[0] == RADIANT_ACT_ST_PROCEDURE && m->data[4] == opcode) {
			return m->data[2] | (m->data[3] << 8);
		}
	}
	return -1;
}

/* INPUT repeated by request sequence: answered again, never run again
 * (no new procedure: any record of the repeat names the first one). */
ZTEST(ecomp_flow, test_repeat_by_request_sequence)
{
	static const uint8_t input[] = { RADIANT_ACT_OP_INPUT, 5, 0, 1, 1, 3, 0 };
	uint8_t first_cp[RADIANT_BLE_ECOMP_VALUE_MAX];
	int first_id;
	int again_id;
	int i;

	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 0);
	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
	fx_clear();
	zassert_equal(fx_write(0, CHR(CP), input, sizeof(input)), ATT(OK));
	(void)fx_drain();
	i = fx_find(0, CHR(CP), 0);
	zassert_true(i >= 0);
	memcpy(first_cp, fx.out[i].data, fx.out[i].len);
	first_id = first_proc_id(0, RADIANT_ACT_OP_INPUT);
	zassert_true(first_id >= 0, "the first INPUT is a procedure");
	fx_clear();
	zassert_equal(fx_write(0, CHR(CP), input, sizeof(input)), ATT(OK));
	(void)fx_drain();
	i = fx_find(0, CHR(CP), 0);
	zassert_true(i >= 0, "the repeat is answered");
	zassert_mem_equal(fx.out[i].data, first_cp, 3, "with the same response");
	again_id = first_proc_id(0, RADIANT_ACT_OP_INPUT);
	zassert_true(again_id == -1 || again_id == first_id,
		     "the repeat made procedure %d (first %d)", again_id, first_id);
}

/* 10.2: a central that never encrypts gets nothing but Feature, and holds a link: it is
 * ended after RADIANT_BLE_ECOMP_OPEN_MS. One that can still pair is not. */
ZTEST(ecomp_flow, test_a_link_never_encrypted_is_ended)
{
	uint8_t a[6];

	fx_init(NULL);
	fx_addr(1, a);
	fx_link(0, 9, false, 1);
	fx_link(1, 1, true, 2);
	zassert_equal(radiant_ble_ecomp_stale_links(&fx.e, fx.now), 0u);
	fx_advance(RADIANT_BLE_ECOMP_OPEN_MS - 100);
	zassert_equal(radiant_ble_ecomp_stale_links(&fx.e, fx.now), 0u);
	fx_advance(100);
	zassert_equal(radiant_ble_ecomp_stale_links(&fx.e, fx.now), 1u,
		      "the open link, never the encrypted one");
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 0);
	zassert_equal(radiant_ble_ecomp_stale_links(&fx.e, fx.now), 0u);

	/* its time starts at the end of the pairing window */
	fx_link(0, 9, false, 1);
	zassert_equal(radiant_ble_ecomp_stale_links(&fx.e, fx.now), 0u, "a new link");
	zassert_ok(radiant_act_open_window(&fx.core, fx.now, RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	fx_addr(9, a);
	while (radiant_ble_ecomp_may_pair(&fx.e, fx.now, a) == 0) {
		zassert_equal(radiant_ble_ecomp_stale_links(&fx.e, fx.now), 0u);
		fx_advance(1000);
	}
	fx_advance(RADIANT_BLE_ECOMP_OPEN_MS - 2000);
	zassert_equal(radiant_ble_ecomp_stale_links(&fx.e, fx.now), 0u);
	fx_advance(2000);
	zassert_equal(radiant_ble_ecomp_stale_links(&fx.e, fx.now), 1u);
	radiant_ble_ecomp_security(&fx.e, 0, 2, true, true);
	zassert_equal(radiant_ble_ecomp_stale_links(&fx.e, fx.now), 0u);
}

/* A disconnect is not a revocation: the link is unbound once, the slot
 * stays, and a second disconnect of the same link does nothing more. */
ZTEST(ecomp_flow, test_link_lost_keeps_the_slot)
{
	uint8_t a[6];
	int n;

	fx_init(NULL);
	fx_addr(1, a);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_REMOTE), 0);
	zassert_equal(fx_request_control(0), RADIANT_ACT_CP_SUCCESS);
	fx_clear();
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 0);
	n = fx_drain();
	zassert_equal(radiant_ble_ecomp_link_slot(&fx.e, 0), -1);
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 0);
	zassert_equal(fx_drain(), 0, "the second disconnect changed something");
	zassert_true(n >= 0);
	zassert_equal(radiant_act_ble_slot(&fx.core, a), 0);
	zassert_equal(fx.nunpaired, 0, "no bond deleted");
}

ZTEST(ecomp_flow, test_queue_overflow_is_counted)
{
	fx_init(NULL);
	for (int k = 0; k < RADIANT_BLE_ECOMP_QUEUE + 5; k++) {
		(void)radiant_act_log_event(&fx.core, RADIANT_ACT_EV_CALIBRATION,
					    NULL, 0);
	}
	zassert_equal(fx.e.dropped, 5);
	zassert_equal(fx_drain(), RADIANT_BLE_ECOMP_QUEUE);
}

/* ── A RACP transfer on a slow link (23.6) ─────────────────────────────── */

static const uint8_t REPORT_ALL[] = { 1, RADIANT_ACT_RACP_OP_ALL };

/* Link 0 paired, a full event store, idle interval 1 s. */
static void slow_link(uint16_t interval)
{
	fx_init(NULL);
	zassert_equal(fx_pair(0, 1, RADIANT_ACT_WINDOW_APP), 0);
	for (int k = 0; k < 20; k++) {
		(void)radiant_act_log_event(&fx.core, RADIANT_ACT_EV_CALIBRATION,
					    NULL, 0);
	}
	fx_clear();
	fx.e.idle_interval = 800;
	radiant_ble_ecomp_interval(&fx.e, 0, interval);
}

static uint8_t ask(bool sending, uint32_t *wait_ms)
{
	uint32_t w;
	uint8_t link = 0xFF;
	uint8_t a = radiant_ble_ecomp_conn_ask(&fx.e, fx.now, sending, &link, &w);

	zassert_equal(link, a == RADIANT_BLE_ECOMP_ASK_NONE ? 0xFF : 0);
	if (wait_ms != NULL) {
		*wait_ms = w;
	}
	return a;
}

#define ASK_NONE RADIANT_BLE_ECOMP_ASK_NONE
#define ASK_FAST RADIANT_BLE_ECOMP_ASK_FAST
#define ASK_IDLE RADIANT_BLE_ECOMP_ASK_IDLE

/* Values that never let the queue empty do not hold up an event report. */
ZTEST(ecomp_flow, test_event_report_beside_constant_live_values)
{
	static const uint8_t v[2];
	struct radiant_ble_ecomp_msg m;
	int events = 0;
	int pops = 0;

	slow_link(800);
	zassert_ok(radiant_ble_ecomp_notify_data(&fx.e, 0, v, sizeof(v)));
	zassert_equal(fx_write(0, CHR(RACP), REPORT_ALL, sizeof(REPORT_ALL)), ATT(OK));
	do {
		zassert_true(pops++ < 1000, "%d events", events);
		zassert_ok(radiant_ble_ecomp_notify_data(&fx.e, 0, v, sizeof(v)));
		zassert_true(radiant_ble_ecomp_pop(&fx.e, &m));
		events += m.chr == CHR(EVENT) && m.link == 0u;
	} while (m.chr != CHR(RACP));
	zassert_equal(events, RADIANT_ACT_EVENT_RING);
	zassert_equal(m.data[3], RADIANT_ACT_RACP_SUCCESS);
}

/* A response is handed over, not queued: live values cannot push it out. */
ZTEST(ecomp_flow, test_live_values_leave_room_during_a_transfer)
{
	static const uint8_t v[2];

	slow_link(800);
	zassert_equal(fx_write(0, CHR(RACP), REPORT_ALL, sizeof(REPORT_ALL)), ATT(OK));
	for (int k = 0; k < RADIANT_BLE_ECOMP_QUEUE; k++) {
		(void)radiant_ble_ecomp_notify_data(&fx.e, 0, v, sizeof(v));
	}
	zassert_equal(fx.e.q_n, RADIANT_BLE_ECOMP_QUEUE - RADIANT_BLE_ECOMP_RECORD_ROOM);
	zassert_equal(fx.e.dropped, RADIANT_BLE_ECOMP_RECORD_ROOM);
	(void)fx_drain();
	zassert_equal(count(0, CHR(RACP)), 1);
}

ZTEST(ecomp_flow, test_short_interval_for_a_transfer)
{
	uint32_t w;

	slow_link(800);
	zassert_equal(ask(false, &w), ASK_NONE, "idle");
	zassert_equal(w, 0);
	zassert_equal(fx_write(0, CHR(RACP), REPORT_ALL, sizeof(REPORT_ALL)), ATT(OK));
	zassert_equal(ask(false, NULL), ASK_FAST);
	zassert_equal(ask(false, NULL), ASK_NONE, "asked once");
	radiant_ble_ecomp_interval(&fx.e, 0, 40);
	zassert_equal(ask(false, NULL), ASK_NONE, "granted");
	(void)fx_drain();
	/* the response is with the host until it is confirmed */
	fx.now += 4000;
	zassert_equal(ask(true, NULL), ASK_NONE);
	fx.now += 4000;
	zassert_equal(ask(false, &w), ASK_NONE, "held for the next request");
	zassert_equal(w, 1000);
	/* a request within the hold: no change between the two */
	zassert_equal(fx_write(0, CHR(RACP), REPORT_ALL, sizeof(REPORT_ALL)), ATT(OK));
	zassert_equal(ask(false, NULL), ASK_NONE);
	(void)fx_drain();
	fx.now += RADIANT_BLE_ECOMP_FAST_HOLD_MS - 1;
	zassert_equal(ask(false, &w), ASK_NONE);
	zassert_equal(w, 1);
	fx.now += 1;
	zassert_equal(ask(false, NULL), ASK_IDLE);
	zassert_equal(ask(false, NULL), ASK_NONE);
	/* a transfer begun before the idle interval comes: asked again then */
	zassert_equal(fx_write(0, CHR(RACP), REPORT_ALL, sizeof(REPORT_ALL)), ATT(OK));
	zassert_equal(ask(false, NULL), ASK_NONE, "still short");
	radiant_ble_ecomp_interval(&fx.e, 0, 800);
	zassert_equal(ask(false, NULL), ASK_FAST);
	(void)fx_drain();
	radiant_ble_ecomp_interval(&fx.e, 0, 24);
	fx.now += RADIANT_BLE_ECOMP_FAST_HOLD_MS;
	zassert_equal(ask(false, NULL), ASK_IDLE);
	radiant_ble_ecomp_interval(&fx.e, 0, 800);
	fx.now += RADIANT_BLE_ECOMP_ASK_AGAIN_MS;
	zassert_equal(ask(false, &w), ASK_NONE, "settled");
	zassert_equal(w, 0);
	/* a short interval of the central's own choice is left alone */
	radiant_ble_ecomp_interval(&fx.e, 0, 12);
	zassert_equal(ask(false, NULL), ASK_NONE);
}

/* The host's own request for the idle interval lands during a transfer. */
ZTEST(ecomp_flow, test_idle_interval_comes_during_a_transfer)
{
	slow_link(12);
	zassert_equal(fx_write(0, CHR(RACP), REPORT_ALL, sizeof(REPORT_ALL)), ATT(OK));
	zassert_equal(ask(false, NULL), ASK_NONE, "short already");
	radiant_ble_ecomp_interval(&fx.e, 0, 800);
	zassert_equal(ask(false, NULL), ASK_FAST);
}

ZTEST(ecomp_flow, test_short_interval_refused)
{
	uint32_t w;

	slow_link(800);
	zassert_equal(fx_write(0, CHR(RACP), REPORT_ALL, sizeof(REPORT_ALL)), ATT(OK));
	zassert_equal(ask(false, NULL), ASK_FAST);
	radiant_ble_ecomp_interval(&fx.e, 0, 800);   /* what a refusal reports */
	zassert_equal(ask(false, &w), ASK_NONE, "not at once again");
	zassert_equal(w, RADIANT_BLE_ECOMP_ASK_AGAIN_MS);
	fx.now += w;
	zassert_equal(ask(false, NULL), ASK_FAST);
	/* over before the grant: nothing to go back from, then the grant */
	(void)fx_drain();
	fx.now += RADIANT_BLE_ECOMP_FAST_HOLD_MS;
	zassert_equal(ask(false, &w), ASK_NONE);
	zassert_equal(w, 0);
	radiant_ble_ecomp_interval(&fx.e, 0, 40);
	zassert_equal(ask(false, NULL), ASK_IDLE);
	/* the way back refused: again later */
	radiant_ble_ecomp_interval(&fx.e, 0, 40);
	zassert_equal(ask(false, &w), ASK_NONE);
	fx.now += w;
	zassert_equal(ask(false, NULL), ASK_IDLE);
}

/* The link goes with the request pending: nothing is left for the next. */
ZTEST(ecomp_flow, test_link_lost_with_the_short_interval_pending)
{
	uint32_t w;

	slow_link(800);
	zassert_equal(fx_write(0, CHR(RACP), REPORT_ALL, sizeof(REPORT_ALL)), ATT(OK));
	zassert_equal(ask(false, NULL), ASK_FAST);
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 0);
	radiant_ble_ecomp_interval(&fx.e, 0, 40);
	zassert_equal(ask(true, &w), ASK_NONE);
	zassert_equal(w, 0);
	fx_link(0, 1, true, 2);
	radiant_ble_ecomp_interval(&fx.e, 0, 12);
	zassert_equal(ask(true, &w), ASK_NONE);
	zassert_equal(w, 0);
	(void)fx_drain();
	zassert_equal(count(0, CHR(EVENT)) + count(0, CHR(RACP)), 0);
}

/* A kind with a short idle interval of its own never asks. */
ZTEST(ecomp_flow, test_fast_kind_never_asks)
{
	slow_link(800);
	fx.e.idle_interval = 12;
	zassert_equal(fx_write(0, CHR(RACP), REPORT_ALL, sizeof(REPORT_ALL)), ATT(OK));
	zassert_equal(ask(false, NULL), ASK_NONE);
}

ZTEST(ecomp_flow, test_send_wait_follows_the_slowest_link)
{
	slow_link(12);
	zassert_equal(radiant_ble_ecomp_send_wait_ms(&fx.e), 1060);
	fx_link(1, 7, false, 1);
	radiant_ble_ecomp_interval(&fx.e, 1, 800);
	zassert_equal(radiant_ble_ecomp_send_wait_ms(&fx.e), 5000);
	radiant_ble_ecomp_disconnected(&fx.e, fx.now, 1);
	zassert_equal(radiant_ble_ecomp_send_wait_ms(&fx.e), 1060);
}

static void sweep_drain(void)
{
	(void)fx_drain();
	fx.n = 0;
	fx.nunpaired = 0;
}

/* Arbitrary commands with this binding behind the core, then arbitrary writes
 * to every characteristic from links at each level: one that is not
 * encrypted never starts a procedure. */
ZTEST(ecomp_flow, test_arbitrary_writes)
{
	static uint8_t v[RADIANT_BLE_ECOMP_VALUE_MAX];
	uint32_t seed = 0xB1Eu;
	unsigned int ok = 0u;

	fx_init(NULL);
	act_rx_sweep(&fx.core, &fx.now, 3000u, sweep_drain);

	fx_init(NULL);
	zassert_true(fx_pair(0u, 1u, RADIANT_ACT_WINDOW_APP) >= 0);
	fx_link(1u, 2u, false, 1u);
	fx_link(2u, 3u, false, 2u);
	for (unsigned int i = 0u; i < 20000u; i++) {
		uint8_t link = (uint8_t)(sweep_rnd(&seed) % 4u);
		uint8_t chr = (uint8_t)(sweep_rnd(&seed) % (RADIANT_BLE_ECOMP_CHR_COUNT + 1u));
		uint8_t len = (uint8_t)(sweep_rnd(&seed) % (sizeof(v) + 1u));
		uint8_t *b = &v[sizeof(v) - len];
		uint32_t serial = fx.core.proc_serial;
		uint8_t rc;

		sweep_at(i);
		if (i % 512u == 511u) { /* a command may have removed the slot */
			fx_init(NULL);
			zassert_true(fx_pair(0u, 1u, RADIANT_ACT_WINDOW_APP) >= 0);
			fx_link(1u, 2u, false, 1u);
			fx_link(2u, 3u, false, 2u);
			serial = fx.core.proc_serial;
		}
		if ((i & 1u) == 0u) {
			chr = (i & 2u) != 0u ? RADIANT_BLE_ECOMP_CHR_CP
					     : RADIANT_BLE_ECOMP_CHR_RACP;
		}
		sweep_bytes(&seed, v, sizeof(v));
		if (len != 0u && (i & 4u) != 0u) {
			b[0] = (uint8_t)(sweep_rnd(&seed) % 0x30u);
		}
		rc = fx_write(link, chr, b, len);
		ok += rc == RADIANT_BLE_ECOMP_ATT_OK;
		(void)sweep_took("command", 0u,
				 chr == CHR(CP) && rc == RADIANT_BLE_ECOMP_ATT_OK);
		(void)sweep_took("record request", 0u,
				 chr == CHR(RACP) && rc == RADIANT_BLE_ECOMP_ATT_OK);
		if (link == 1u || link == 3u) {
			zassert_not_equal(rc, RADIANT_BLE_ECOMP_ATT_OK, "link %u", link);
			zassert_equal(fx.core.proc_serial, serial, "link %u ran a command", link);
		}
		act_rx_check(&fx.core);
		fx_advance(sweep_rnd(&seed) % 100u);
		sweep_drain();
	}
	sweep_reached(500u);
	zassert_true(ok > 1000u, "%u writes taken", ok);
}

ZTEST_SUITE(ecomp_flow, NULL, NULL, NULL, NULL, NULL);
