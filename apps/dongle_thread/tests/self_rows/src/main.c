/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/dongle_thread/src/self_rows.h.
 *
 * Covers: on the controller dongle the pairing window searches the eight
 * Equipment Component rows before any sensor row (owner ruling 2026-12-20),
 * and the sensor rows after them keep their order; two channels taking rows
 * from a fresh cursor search only component rows for their first four
 * search timeouts; a window opening restarts the cursor at the first
 * component row, wherever the last window stopped; the cursor wraps, and a
 * cursor past the table starts again at row 0; without the controller the
 * table is the sensor rows in their old order, and with no extra profiles
 * heart rate alone. And self_window_all_paired(): false at boot (no channel
 * owned, every one presented as bound) and with a host-held channel, true
 * only when every channel is ours and bound.
 *
 * Built against the old order (component rows last, the cursor carrying on
 * across windows) the ecomp_* cases fail.
 */

#include <stdint.h>

#include <zephyr/ztest.h>

#include "rows_view.h"

/* This file's own build of the table: no Kconfig symbols, so the bridge
 * without CONFIG_ANT_DONGLE_PROFILES_EXTRA. */
static uint8_t plain_take(struct self_row_cursor *c)
{
	return self_row_take(c);
}

static void plain_window_opened(struct self_row_cursor *c)
{
	self_row_window_opened(c);
}

static const struct rows_view rows_plain = {
	.rows = self_profiles,
	.n = SELF_PROFILE_N,
	.take = plain_take,
	.window_opened = plain_window_opened,
};

static const uint8_t ecomp_types[] = {
	0x62u, 0x63u, 0x64u, 0x65u, 0x66u, 0x73u, 0x74u, 0x67u,
};

/* The sensor rows in the order they had before the ruling. */
static const uint8_t sensor_types[] = {
	0x78u, 0x0Bu, 0x11u, 0x19u, 0x19u, 0x1Eu, 0x28u, 0x23u,
};

static bool is_ecomp(uint8_t device_type)
{
	for (size_t k = 0u; k < ARRAY_SIZE(ecomp_types); k++) {
		if (ecomp_types[k] == device_type) {
			return true;
		}
	}
	return false;
}

ZTEST(self_rows, test_ecomp_rows_come_first)
{
	const struct rows_view *v = &rows_ecomp;

	zassert_equal(v->n, ARRAY_SIZE(ecomp_types) + ARRAY_SIZE(sensor_types));
	for (size_t k = 0u; k < ARRAY_SIZE(ecomp_types); k++) {
		zassert_equal(v->rows[k].device_type, ecomp_types[k],
			      "row %u is 0x%02x", (unsigned int)k,
			      v->rows[k].device_type);
	}
	/* No component row after a sensor row, whatever is added later. */
	for (size_t k = 1u; k < v->n; k++) {
		zassert_false(is_ecomp(v->rows[k].device_type) &&
				      !is_ecomp(v->rows[k - 1u].device_type),
			      "component row %u follows a sensor row", (unsigned int)k);
	}
}

ZTEST(self_rows, test_ecomp_sensor_rows_keep_their_order)
{
	const struct rows_view *v = &rows_ecomp;
	const size_t base = ARRAY_SIZE(ecomp_types);

	for (size_t k = 0u; k < ARRAY_SIZE(sensor_types); k++) {
		zassert_equal(v->rows[base + k].device_type, sensor_types[k],
			      "sensor row %u is 0x%02x", (unsigned int)k,
			      v->rows[base + k].device_type);
	}
	/* The two environment rows, by period: 4 Hz, then 0.5 Hz. */
	zassert_equal(v->rows[base + 3u].period_counts, 8192u);
	zassert_equal(v->rows[base + 4u].period_counts, 65535u);
}

/* The bridge build's two self channels, each taking a row per search
 * timeout: the first four timeouts (100 s at 25 s each) cover every
 * component kind and nothing else. */
ZTEST(self_rows, test_ecomp_two_channels_search_components_first)
{
	const struct rows_view *v = &rows_ecomp;
	struct self_row_cursor c = { 0 };
	bool seen[ARRAY_SIZE(ecomp_types)] = { false };

	v->window_opened(&c);
	for (size_t take = 0u; take < ARRAY_SIZE(ecomp_types); take++) {
		uint8_t row = v->take(&c);
		uint8_t type = v->rows[row].device_type;

		zassert_true(is_ecomp(type), "take %u searched 0x%02x",
			     (unsigned int)take, type);
		for (size_t k = 0u; k < ARRAY_SIZE(ecomp_types); k++) {
			if (ecomp_types[k] == type) {
				zassert_false(seen[k], "0x%02x twice", type);
				seen[k] = true;
			}
		}
	}
	/* The next take is the first sensor row. */
	zassert_equal(v->rows[v->take(&c)].device_type, 0x78u);
}

ZTEST(self_rows, test_ecomp_window_opening_restarts_at_first_component)
{
	const struct rows_view *v = &rows_ecomp;
	struct self_row_cursor c = { 0 };

	/* A window that stopped in the sensor rows. */
	for (size_t k = 0u; k < 11u; k++) {
		(void)v->take(&c);
	}
	zassert_false(is_ecomp(v->rows[c.next].device_type));

	v->window_opened(&c);
	zassert_equal(v->take(&c), 0u);
	zassert_equal(v->rows[0].device_type, 0x62u);
	zassert_equal(v->take(&c), 1u);
}

ZTEST(self_rows, test_cursor_wraps_and_recovers)
{
	const struct rows_view *v = &rows_ecomp;
	struct self_row_cursor c = { 0 };

	for (size_t k = 0u; k < v->n; k++) {
		zassert_equal(v->take(&c), k);
	}
	zassert_equal(v->take(&c), 0u, "the cursor wraps to row 0");

	c.next = 0xFEu;
	zassert_equal(v->take(&c), 0u, "a cursor past the table restarts");
	zassert_equal(v->take(&c), 1u);
}

ZTEST(self_rows, test_without_controller_order_unchanged)
{
	const struct rows_view *v = &rows_sensors;
	struct self_row_cursor c = { 0 };

	zassert_equal(v->n, ARRAY_SIZE(sensor_types));
	for (size_t k = 0u; k < ARRAY_SIZE(sensor_types); k++) {
		zassert_equal(v->rows[k].device_type, sensor_types[k]);
		zassert_false(is_ecomp(v->rows[k].device_type));
	}
	v->window_opened(&c);
	zassert_equal(v->rows[v->take(&c)].device_type, 0x78u);
}

ZTEST(self_rows, test_plain_bridge_heart_rate_only)
{
	const struct rows_view *v = &rows_plain;
	struct self_row_cursor c = { 0 };

	zassert_equal(v->n, 1u);
	zassert_equal(v->rows[0].device_type, 0x78u);
	zassert_equal(v->rows[0].period_counts, 8070u);
	zassert_equal(v->take(&c), 0u);
	zassert_equal(v->take(&c), 0u);
	v->window_opened(&c);
	zassert_equal(v->take(&c), 0u);
}

static void set_chan(struct radiant_self_evict_in *ch, bool owned, bool bound)
{
	/* As self_channels.c presents a channel to the pick: one not owned
	 * reads as bound and tracking. */
	ch->owned = owned;
	ch->bound = bound || !owned;
	ch->tracking = !owned || bound;
	ch->last_tracking_ms = 0u;
	ch->bind_seq = bound ? 1u : 0u;
}

ZTEST(self_rows, test_all_paired_false_at_boot)
{
	struct radiant_self_evict_in ch[5];

	/* The boot window's first poll: nothing assigned yet. */
	for (size_t k = 0u; k < ARRAY_SIZE(ch); k++) {
		set_chan(&ch[k], false, false);
	}
	zassert_false(self_window_all_paired(ch, ARRAY_SIZE(ch)));

	/* Restored from the binding store but not yet re-established. */
	set_chan(&ch[0], false, true);
	zassert_false(self_window_all_paired(ch, ARRAY_SIZE(ch)));
}

ZTEST(self_rows, test_all_paired_only_when_true)
{
	struct radiant_self_evict_in ch[2];

	set_chan(&ch[0], true, true);
	set_chan(&ch[1], true, true);
	zassert_true(self_window_all_paired(ch, 2u));

	/* One free channel. */
	set_chan(&ch[1], true, false);
	zassert_false(self_window_all_paired(ch, 2u));

	/* One the host took. */
	set_chan(&ch[1], false, false);
	zassert_false(self_window_all_paired(ch, 2u));

	zassert_false(self_window_all_paired(ch, 0u), "no channels");
}

ZTEST_SUITE(self_rows, NULL, NULL, NULL, NULL, NULL);
