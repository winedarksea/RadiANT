/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/dongle_thread/src/self_rows.h.
 *
 * Covers: the order follows the searching device's role (owner rulings
 * 2026-12-21), and this bridge is a sensor hub, so on the controller dongle
 * the pairing window searches the eight sensor rows, in their own order,
 * before any Equipment Component row, and the component rows follow in
 * theirs; two channels taking rows from a fresh cursor search only sensor
 * rows for their first four search timeouts; a window opening restarts the
 * cursor at heart rate, wherever the last window stopped; the cursor wraps,
 * and a cursor past the table starts again at row 0; without the controller
 * the table is the sensor rows alone, and with no extra profiles heart rate
 * alone. The single-profile window: every take is that profile's row (both
 * Environment rates in turn), a type this build has no row of is refused
 * with the cursor untouched, and a plain opening searches every row again;
 * the profile names (one key per device type, or the type as a number) and
 * the MQTT pairing/set command text. And self_window_all_paired(): false at
 * boot (no channel owned, every one presented as bound) and with a
 * host-held channel, true only when every channel is ours and bound.
 *
 * Built against 2026-12-20's order (component rows first) the sensors-first
 * cases fail.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "rows_view.h"

/* This file's own build of the table: no Kconfig symbols, so the bridge
 * without CONFIG_ANT_DONGLE_PROFILES_EXTRA. */
ROWS_VIEW_DEFINE(rows_plain);

static const uint8_t ecomp_types[] = {
	0x62u, 0x63u, 0x64u, 0x65u, 0x66u, 0x73u, 0x74u, 0x67u,
};

/* The sensor rows, in the order they have always had among themselves. */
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

static int lookup_str(const struct rows_view *v, const char *s, uint8_t *type)
{
	return v->lookup(s, strlen(s), type);
}

static int parse_str(const struct rows_view *v, const char *s, enum self_pairing_cmd *cmd,
		     uint8_t *type)
{
	return v->parse(s, strlen(s), cmd, type);
}

ZTEST(self_rows, test_sensor_rows_come_first)
{
	const struct rows_view *v = &rows_ecomp;

	zassert_equal(v->n, ARRAY_SIZE(ecomp_types) + ARRAY_SIZE(sensor_types));
	for (size_t k = 0u; k < ARRAY_SIZE(sensor_types); k++) {
		zassert_equal(v->rows[k].device_type, sensor_types[k],
			      "row %u is 0x%02x", (unsigned int)k,
			      v->rows[k].device_type);
	}
	/* The two environment rows, by period: 4 Hz, then 0.5 Hz. */
	zassert_equal(v->rows[3].period_counts, 8192u);
	zassert_equal(v->rows[4].period_counts, 65535u);
	/* No sensor row after a component row, whatever is added later. */
	for (size_t k = 1u; k < v->n; k++) {
		zassert_false(!is_ecomp(v->rows[k].device_type) &&
				      is_ecomp(v->rows[k - 1u].device_type),
			      "sensor row %u follows a component row", (unsigned int)k);
	}
}

ZTEST(self_rows, test_ecomp_rows_follow_in_their_order)
{
	const struct rows_view *v = &rows_ecomp;
	const size_t base = ARRAY_SIZE(sensor_types);

	for (size_t k = 0u; k < ARRAY_SIZE(ecomp_types); k++) {
		zassert_equal(v->rows[base + k].device_type, ecomp_types[k],
			      "component row %u is 0x%02x", (unsigned int)k,
			      v->rows[base + k].device_type);
	}
}

/* The bridge build's two self channels, each taking a row per search
 * timeout: the first four timeouts cover every sensor row and nothing else. */
ZTEST(self_rows, test_two_channels_search_sensors_first)
{
	const struct rows_view *v = &rows_ecomp;
	struct self_row_cursor c = { 0 };

	v->window_opened(&c);
	for (size_t take = 0u; take < ARRAY_SIZE(sensor_types); take++) {
		uint8_t row = v->take(&c);

		zassert_equal(row, take);
		zassert_false(is_ecomp(v->rows[row].device_type), "take %u searched 0x%02x",
			      (unsigned int)take, v->rows[row].device_type);
	}
	/* The next take is the first component row. */
	zassert_equal(v->rows[v->take(&c)].device_type, 0x62u);
}

ZTEST(self_rows, test_window_opening_restarts_at_first_sensor)
{
	const struct rows_view *v = &rows_ecomp;
	struct self_row_cursor c = { 0 };

	/* A window that stopped in the component rows. */
	for (size_t k = 0u; k < 11u; k++) {
		(void)v->take(&c);
	}
	zassert_true(is_ecomp(v->rows[c.next].device_type));

	v->window_opened(&c);
	zassert_equal(v->take(&c), 0u);
	zassert_equal(v->rows[0].device_type, 0x78u);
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

ZTEST(self_rows, test_without_controller_sensors_alone)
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
	uint8_t type = 0u;

	zassert_equal(v->n, 1u);
	zassert_equal(v->rows[0].device_type, 0x78u);
	zassert_equal(v->rows[0].period_counts, 8070u);
	zassert_equal(v->take(&c), 0u);
	zassert_equal(v->take(&c), 0u);
	v->window_opened(&c);
	zassert_equal(v->take(&c), 0u);
	/* Heart rate is the one profile it can be asked for. */
	zassert_equal(v->window_opened_only(&c, 0x78u), 0);
	zassert_equal(v->take(&c), 0u);
	zassert_equal(lookup_str(v, "power", &type), -ENOENT);
}

/* A window for the fan alone: every channel searches the fan row, for every
 * take, and no other row is allowed. */
ZTEST(self_rows, test_single_profile_searches_that_row_only)
{
	const struct rows_view *v = &rows_ecomp;
	struct self_row_cursor c = { 0 };
	const uint8_t fan_row = (uint8_t)ARRAY_SIZE(sensor_types);

	/* From anywhere in the table. */
	for (size_t k = 0u; k < 5u; k++) {
		(void)v->take(&c);
	}
	zassert_equal(v->window_opened_only(&c, 0x62u), 0);
	for (size_t k = 0u; k < 2u * v->n; k++) {
		zassert_equal(v->take(&c), fan_row, "take %u", (unsigned int)k);
	}
	for (uint8_t row = 0u; row < v->n; row++) {
		zassert_equal(v->allowed(&c, row), row == fan_row, "row %u", row);
	}
	zassert_false(v->allowed(&c, 0xFFu), "no row");

	/* A plain opening (a press of sw0) searches every row again. */
	v->window_opened(&c);
	zassert_equal(v->take(&c), 0u);
	zassert_equal(v->take(&c), 1u);
	for (uint8_t row = 0u; row < v->n; row++) {
		zassert_true(v->allowed(&c, row));
	}
}

/* Environment has two rows (4 Hz and 0.5 Hz): a window for it takes them in
 * turn, so two channels search both rates at once. */
ZTEST(self_rows, test_single_profile_environment_takes_both_rates)
{
	const struct rows_view *v = &rows_ecomp;
	struct self_row_cursor c = { 0 };

	zassert_equal(v->window_opened_only(&c, 0x19u), 0);
	for (size_t k = 0u; k < 6u; k++) {
		uint8_t row = v->take(&c);

		zassert_equal(row, (k % 2u == 0u) ? 3u : 4u, "take %u row %u",
			      (unsigned int)k, row);
		zassert_equal(v->rows[row].device_type, 0x19u);
	}
}

ZTEST(self_rows, test_single_profile_without_its_row_refused)
{
	const struct rows_view *v = &rows_sensors;
	struct self_row_cursor c = { 0 };

	(void)v->take(&c);
	(void)v->take(&c);
	zassert_equal(v->window_opened_only(&c, 0x62u), -ENOENT, "no fan row here");
	zassert_equal(c.next, 2u, "the cursor is untouched");
	zassert_equal(c.only, 0u);
	zassert_equal(v->window_opened_only(&c, 0x99u), -ENOENT);

	/* 0 is every row. */
	zassert_equal(v->window_opened_only(&c, 0u), 0);
	zassert_equal(v->take(&c), 0u);
	zassert_equal(v->take(&c), 1u);

	/* Were a type with no row set, every row is searched, not none. */
	c.only = 0x62u;
	c.next = 0u;
	zassert_equal(v->take(&c), 0u);
	zassert_equal(v->take(&c), 1u);
}

/* One key per device type, unique across types, one word each. */
ZTEST(self_rows, test_keys_one_per_device_type)
{
	const struct rows_view *v = &rows_ecomp;

	for (size_t a = 0u; a < v->n; a++) {
		const char *ka = v->rows[a].key;

		zassert_not_null(ka);
		zassert_true(strlen(ka) > 0u);
		zassert_is_null(strchr(ka, ' '), "key \"%s\" has a space", ka);
		for (size_t b = 0u; b < v->n; b++) {
			bool same_type = v->rows[a].device_type == v->rows[b].device_type;

			zassert_equal(strcmp(ka, v->rows[b].key) == 0, same_type,
				      "rows %u and %u", (unsigned int)a, (unsigned int)b);
		}
	}
}

ZTEST(self_rows, test_lookup_names_and_numbers)
{
	const struct rows_view *v = &rows_ecomp;
	static const struct {
		const char *s;
		uint8_t type;
	} ok[] = {
		{ "heart_rate", 0x78u },  { "power", 0x0Bu },       { "fitness_equipment", 0x11u },
		{ "environment", 0x19u }, { "running_dynamics", 0x1Eu }, { "radar", 0x28u },
		{ "bike_light", 0x23u },  { "fan", 0x62u },         { "brake", 0x63u },
		{ "aero", 0x64u },        { "tire", 0x65u },        { "strength", 0x66u },
		{ "dropper", 0x73u },     { "suspension", 0x74u },  { "gear_changer", 0x67u },
		{ "0x78", 0x78u },        { "0X0b", 0x0Bu },        { "120", 0x78u },
		{ "17", 0x11u },          { "0x062", 0x62u },
	};
	uint8_t type;

	for (size_t k = 0u; k < ARRAY_SIZE(ok); k++) {
		type = 0u;
		zassert_equal(lookup_str(v, ok[k].s, &type), 0, "\"%s\"", ok[k].s);
		zassert_equal(type, ok[k].type, "\"%s\" is 0x%02x", ok[k].s, type);
	}

	/* Well formed, but no row of it: unknown_profile. */
	type = 0xEEu;
	zassert_equal(lookup_str(v, "bogus", &type), -ENOENT);
	zassert_equal(lookup_str(v, "Heart_rate", &type), -ENOENT, "exact, no case folding");
	zassert_equal(lookup_str(v, "heart", &type), -ENOENT, "no prefix match");
	zassert_equal(lookup_str(v, "0x99", &type), -ENOENT);
	zassert_equal(lookup_str(v, "255", &type), -ENOENT);
	zassert_equal(lookup_str(&rows_sensors, "fan", &type), -ENOENT,
		      "a component kind without the controller");
	zassert_equal(type, 0xEEu, "untouched on failure");

	/* Not a name at all. */
	zassert_equal(v->lookup("", 0u, &type), -EINVAL);
	zassert_equal(lookup_str(v, "0", &type), -EINVAL);
	zassert_equal(lookup_str(v, "0x", &type), -EINVAL);
	zassert_equal(lookup_str(v, "0x100", &type), -EINVAL);
	zassert_equal(lookup_str(v, "256", &type), -EINVAL);
	zassert_equal(lookup_str(v, "1200", &type), -EINVAL);
	zassert_equal(lookup_str(v, "0x7g", &type), -EINVAL);
	zassert_equal(lookup_str(v, "12a", &type), -EINVAL);
	zassert_equal(type, 0xEEu);
}

ZTEST(self_rows, test_pairing_command_text)
{
	const struct rows_view *v = &rows_ecomp;
	enum self_pairing_cmd cmd;
	uint8_t type;

	type = 0xEEu;
	zassert_equal(parse_str(v, "open", &cmd, &type), 0);
	zassert_equal(cmd, SELF_PAIRING_OPEN);
	zassert_equal(type, 0u, "every row");

	zassert_equal(parse_str(v, "open\r\n", &cmd, &type), 0, "a hand-typed newline");
	zassert_equal(type, 0u);

	zassert_equal(parse_str(v, "close", &cmd, &type), 0);
	zassert_equal(cmd, SELF_PAIRING_CLOSE);

	zassert_equal(parse_str(v, "open heart_rate", &cmd, &type), 0);
	zassert_equal(cmd, SELF_PAIRING_OPEN);
	zassert_equal(type, 0x78u);

	zassert_equal(parse_str(v, "open gear_changer\n", &cmd, &type), 0);
	zassert_equal(type, 0x67u);

	zassert_equal(parse_str(v, "open 0x19", &cmd, &type), 0);
	zassert_equal(type, 0x19u);

	zassert_equal(parse_str(v, "open bogus", &cmd, &type), -ENOENT);
	zassert_equal(parse_str(&rows_sensors, "open fan", &cmd, &type), -ENOENT);

	zassert_equal(parse_str(v, "", &cmd, &type), -EINVAL);
	zassert_equal(parse_str(v, "OPEN", &cmd, &type), -EINVAL);
	zassert_equal(parse_str(v, "opened", &cmd, &type), -EINVAL);
	zassert_equal(parse_str(v, "open ", &cmd, &type), -EINVAL);
	zassert_equal(parse_str(v, "open  fan", &cmd, &type), -EINVAL);
	zassert_equal(parse_str(v, "close fan", &cmd, &type), -EINVAL);
	zassert_equal(parse_str(v, "pair", &cmd, &type), -EINVAL);
	zassert_equal(v->parse(NULL, 0u, &cmd, &type), -EINVAL);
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
