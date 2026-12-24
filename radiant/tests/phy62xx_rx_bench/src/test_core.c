/* SPDX-License-Identifier: Apache-2.0 */
/* rxb_core.h: the shuffled blocks, the settings and a window's outcome. */

#include <zephyr/ztest.h>

#include "rxb_core.h"

ZTEST_SUITE(rxb_core, NULL, NULL, NULL, NULL, NULL);

/* The first of b1m.py's schedule(20261216, 0x3f, n), with modes (0, 1) and
 * (1,). tools/test_phy62xx_rx_bench.py holds the same lists. */
static const uint8_t golden_null[24] = {
	0x89, 0x8C, 0x83, 0x88, 0x81, 0x8D, 0x84, 0x82,
	0x8A, 0x85, 0x8B, 0x80, 0x80, 0x8C, 0x88, 0x82,
	0x8B, 0x8A, 0x89, 0x84, 0x8D, 0x83, 0x85, 0x81,
};
static const uint8_t golden_ble[12] = {
	0x8B, 0x8D, 0x8A, 0x89, 0x8C, 0x88,
	0x8A, 0x89, 0x8D, 0x8C, 0x88, 0x8B,
};

ZTEST(rxb_core, test_the_schedule_is_b1ms)
{
	struct rxb_block b;

	rxb_block_powers(&b, 20261216u, 0x3Fu, 6u, true);
	zassert_equal(12u, b.n);
	for (uint32_t i = 0u; i < 24u; i++) {
		zassert_equal(golden_null[i], rxb_block_next(&b), "frame %u", i);
	}
	rxb_block_powers(&b, 20261216u, 0x3Fu, 6u, false);
	zassert_equal(6u, b.n);
	for (uint32_t i = 0u; i < 12u; i++) {
		zassert_equal(golden_ble[i], rxb_block_next(&b), "frame %u", i);
	}
}

ZTEST(rxb_core, test_every_block_deals_each_entry_once)
{
	struct rxb_block b;

	memset(&b, 0, sizeof(b));
	b.rng = 7u;
	b.n = 13u;
	for (uint8_t i = 0u; i < 13u; i++) {
		b.e[i] = i < 3u ? 0u : (uint8_t)(i - 2u);
	}
	for (uint32_t k = 0u; k < 500u; k++) {
		uint32_t n[11] = {0};

		for (uint32_t i = 0u; i < 13u; i++) {
			n[rxb_block_next(&b)]++;
		}
		zassert_equal(3u, n[0]);
		for (uint32_t i = 1u; i < 11u; i++) {
			zassert_equal(1u, n[i]);
		}
	}
}

ZTEST(rxb_core, test_the_same_seed_deals_the_same_order_again)
{
	static const uint8_t e[5] = {0u, 0u, 0u, 6u, 7u};
	struct rxb_block b;
	uint8_t first[15];

	rxb_block_start(&b, e, 5u, 9u);
	for (uint32_t i = 0u; i < 15u; i++) {
		first[i] = rxb_block_next(&b);
	}
	(void)rxb_block_next(&b); /* and stopped inside a block */
	rxb_block_start(&b, e, 5u, 9u);
	for (uint32_t i = 0u; i < 15u; i++) {
		zassert_equal(first[i], rxb_block_next(&b), "window %u", i);
	}
}

ZTEST(rxb_core, test_an_empty_block_is_the_default)
{
	struct rxb_block b;

	memset(&b, 0, sizeof(b));
	zassert_equal(0u, rxb_block_next(&b));
}

ZTEST(rxb_core, test_a_body_carries_its_condition)
{
	uint8_t body[10] = {5, 0x0A, 0, 0x34, 0x12, 0x8B, 0, 0, 0, 120};

	zassert_equal(0x8Bu, rxb_cond_of(body, 10u));
	body[2] = 4u; /* another page */
	zassert_equal(0u, rxb_cond_of(body, 10u));
	body[2] = 0u;
	body[5] = 0x0Bu; /* not marked valid */
	zassert_equal(0u, rxb_cond_of(body, 10u));
}

ZTEST(rxb_core, test_a_setting_changes_its_bits_and_no_others)
{
	static struct rxb_settings s;

	memset(&s, 0, sizeof(s));
	s.base[0] = 0x3D068001u;
	s.base[5] = 57u;
	zassert_ok(rxb_setting_add(&s, 1u, 0x40030000u, 0xFF000000u, 0x34000000u));
	zassert_ok(rxb_setting_add(&s, 2u, 0x400300B4u, 0x00FF0000u, 0x000A0000u));

	zassert_equal(0x34000000u, rxb_setting_bits(&s, 1u, 0));
	zassert_equal(0u, rxb_setting_bits(&s, 1u, 5));
	/* The other setting and the default put the first one's bits back. */
	zassert_equal(0x3D000000u, rxb_setting_bits(&s, 2u, 0));
	zassert_equal(0x3D000000u, rxb_setting_bits(&s, 0u, 0));
	zassert_equal(0x000A0000u, rxb_setting_bits(&s, 2u, 5));
	zassert_equal(0u, rxb_setting_bits(&s, 0u, 5));
}

ZTEST(rxb_core, test_a_dropped_setting_leaves_the_others)
{
	static struct rxb_settings s;

	memset(&s, 0, sizeof(s));
	s.base[3] = 0x22086680u;
	zassert_ok(rxb_setting_add(&s, 2u, 0x40030050u, 0x0000001Fu, 0x10u));
	zassert_ok(rxb_setting_add(&s, 3u, 0x40030050u, 0xFFFFFFFFu, 0x22085580u));
	rxb_setting_drop(&s, 3u);
	zassert_equal(0x1Fu, s.used[3]);
	zassert_equal(0x10u, rxb_setting_bits(&s, 2u, 3));
	zassert_equal(0u, rxb_setting_bits(&s, 3u, 3));
	rxb_setting_drop(&s, 2u);
	zassert_equal(0u, s.used[3]);
}

ZTEST(rxb_core, test_only_listed_receive_bits_can_be_set)
{
	static struct rxb_settings s;

	memset(&s, 0, sizeof(s));
	/* Another register, bits outside the list, a value outside the mask,
	 * no bits, the default itself, a setting past the last. */
	zassert_not_ok(rxb_setting_add(&s, 1u, 0x40030040u, 1u, 1u));
	zassert_not_ok(rxb_setting_add(&s, 1u, 0x400300DCu, 0x20u, 0x20u)); /* LNA supply */
	zassert_not_ok(rxb_setting_add(&s, 1u, 0x40030000u, 0xFF000001u, 1u));
	zassert_not_ok(rxb_setting_add(&s, 1u, 0x40030000u, 0xFF000000u, 0x00100000u));
	zassert_not_ok(rxb_setting_add(&s, 1u, 0x40030000u, 0u, 0u));
	zassert_not_ok(rxb_setting_add(&s, 0u, 0x40030000u, 0xFF000000u, 0u));
	zassert_not_ok(rxb_setting_add(&s, RXB_N_CFG, 0x40030000u, 0xFF000000u, 0u));
	for (size_t r = 0u; r < RXB_N_REGS; r++) {
		zassert_equal(0u, s.used[r]);
	}
}

ZTEST(rxb_core, test_the_stack_counters_name_the_outcome)
{
	struct rxb_repair a = {5u, 6u, 7u};
	struct rxb_repair b = a;

	zassert_equal(RXB_FAILED, rxb_verdict(&a, &b));
	b.refuted++;
	zassert_equal(RXB_REFUTED, rxb_verdict(&a, &b));
	b = a;
	b.implausible++;
	zassert_equal(RXB_IMPLAUSIBLE, rxb_verdict(&a, &b));
	b = a;
	b.repaired++;
	zassert_equal(RXB_REPAIRED, rxb_verdict(&a, &b));

	zassert_equal('N', rxb_letter(RXB_ABORTED));
	zassert_equal('U', rxb_letter(RXB_UNHEARD));
	zassert_equal('A', rxb_letter(RXB_OTHER));
	zassert_equal('X', rxb_letter(RXB_FAILED));
	zassert_equal('R', rxb_letter(RXB_REPAIRED));
	zassert_equal('C', rxb_letter(RXB_CLEAN));
}
