/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_sensor_settings' kernel-free core: the table, and the rate limit -
 * a set change is due after the set guard, a running value is never due on
 * its own, a disconnect asks for it at most once per flush period (deferred,
 * not dropped), an unchanged value is no change, and a failed write retries.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_sensor_settings.h>

#define GUARD 1000u
#define FLUSH 60000u
#define NEVER RADIANT_SENSOR_SETTINGS_NEVER

static struct radiant_sensor_settings_entry tab[4];
static struct radiant_sensor_settings_core c;

static void settings_before(void *f)
{
	ARG_UNUSED(f);
	radiant_sensor_settings_core_init(&c, tab, ARRAY_SIZE(tab), GUARD, FLUSH);
}

ZTEST_SUITE(radiant_sensor_settings, NULL, NULL, settings_before, NULL, NULL);

static int64_t put_u16(const char *k, uint16_t v, enum radiant_sensor_settings_kind kind,
		       uint32_t now)
{
	return radiant_sensor_settings_core_put(&c, k, &v, sizeof(v), kind, now);
}

static int64_t put_u32(const char *k, uint32_t v, enum radiant_sensor_settings_kind kind,
		       uint32_t now)
{
	return radiant_sensor_settings_core_put(&c, k, &v, sizeof(v), kind, now);
}

ZTEST(radiant_sensor_settings, test_keys)
{
	zassert_true(radiant_sensor_settings_key_valid("crank"));
	zassert_true(radiant_sensor_settings_key_valid("abcdefghijkl"), "12 characters");
	zassert_false(radiant_sensor_settings_key_valid("abcdefghijklm"), "13 characters");
	zassert_false(radiant_sensor_settings_key_valid(""));
	zassert_false(radiant_sensor_settings_key_valid(NULL));
	zassert_false(radiant_sensor_settings_key_valid("a/b"));
	zassert_false(radiant_sensor_settings_key_valid("a=b"));
}

ZTEST(radiant_sensor_settings, test_put_get_and_bounds)
{
	uint8_t big[RADIANT_SENSOR_SETTINGS_VAL_MAX + 1u] = { 0 };
	uint16_t v = 0;
	uint8_t small;

	zassert_equal(put_u16("crank", 1725u, RADIANT_SENSOR_SETTINGS_SET, 0u), 0);
	zassert_equal(radiant_sensor_settings_core_get(&c, "crank", &v, sizeof(v)), 2);
	zassert_equal(v, 1725u);
	zassert_equal(radiant_sensor_settings_core_get(&c, "crank", &small, 1u), -ENOMEM);
	zassert_equal(radiant_sensor_settings_core_get(&c, "nope", &v, sizeof(v)), -ENOENT);
	zassert_equal(radiant_sensor_settings_core_put(&c, "big", big, sizeof(big),
						       RADIANT_SENSOR_SETTINGS_SET, 0u),
		      -EINVAL);
	zassert_equal(radiant_sensor_settings_core_put(&c, "zero", big, 0u,
						       RADIANT_SENSOR_SETTINGS_SET, 0u),
		      -EINVAL);
	zassert_equal(radiant_sensor_settings_core_put(&c, "a/b", big, 1u,
						       RADIANT_SENSOR_SETTINGS_SET, 0u),
		      -EINVAL);
	zassert_equal(radiant_sensor_settings_core_put(&c, "k", big, 1u,
						       (enum radiant_sensor_settings_kind)7, 0u),
		      -EINVAL);
}

ZTEST(radiant_sensor_settings, test_table_full)
{
	zassert_true(put_u16("a", 1u, RADIANT_SENSOR_SETTINGS_UPDATE, 0u) >= 0);
	zassert_true(put_u16("b", 1u, RADIANT_SENSOR_SETTINGS_UPDATE, 0u) >= 0);
	zassert_true(put_u16("c", 1u, RADIANT_SENSOR_SETTINGS_UPDATE, 0u) >= 0);
	zassert_true(put_u16("d", 1u, RADIANT_SENSOR_SETTINGS_UPDATE, 0u) >= 0);
	zassert_equal(put_u16("e", 1u, RADIANT_SENSOR_SETTINGS_UPDATE, 0u), -ENOMEM);
	/* An existing key still updates. */
	zassert_true(put_u16("b", 2u, RADIANT_SENSOR_SETTINGS_UPDATE, 0u) >= 0);
}

ZTEST(radiant_sensor_settings, test_set_change_is_due_after_the_guard)
{
	/* The first write ever is due at once. */
	zassert_equal(put_u16("loc", 5u, RADIANT_SENSOR_SETTINGS_SET, 1000u), 0);
	radiant_sensor_settings_core_written(&c, 1000u);
	zassert_equal(radiant_sensor_settings_core_due_in(&c, 1000u), NEVER, "clean");

	/* A second set 200 ms later waits out the guard. */
	zassert_equal(put_u16("loc", 6u, RADIANT_SENSOR_SETTINGS_SET, 1200u), GUARD - 200u);
	/* A burst inside the guard: still one write at the guard's end. */
	zassert_equal(put_u16("loc", 7u, RADIANT_SENSOR_SETTINGS_SET, 1500u), GUARD - 500u);
	zassert_equal(radiant_sensor_settings_core_due_in(&c, 2000u), 0u);
}

ZTEST(radiant_sensor_settings, test_running_value_never_due_on_its_own)
{
	for (uint32_t t = 0u, n = 0u; t < 10u * FLUSH; t += 100u, n++) {
		zassert_equal(put_u32("wheel", n, RADIANT_SENSOR_SETTINGS_UPDATE, t), NEVER,
			      "t %u", t);
	}
	zassert_true(radiant_sensor_settings_core_dirty(&c));
}

ZTEST(radiant_sensor_settings, test_disconnect_flushes_rate_limited)
{
	zassert_equal(radiant_sensor_settings_core_disconnect(&c, 0u), NEVER,
		      "nothing dirty: nothing to do");

	(void)put_u32("wheel", 10u, RADIANT_SENSOR_SETTINGS_UPDATE, 0u);
	zassert_equal(radiant_sensor_settings_core_disconnect(&c, 5000u), 0u,
		      "first write ever: now");
	radiant_sensor_settings_core_written(&c, 5000u);

	/* Counting resumes; a disconnect 10 s after the last write defers to
	 * the flush period's end... */
	(void)put_u32("wheel", 20u, RADIANT_SENSOR_SETTINGS_UPDATE, 10000u);
	zassert_equal(radiant_sensor_settings_core_disconnect(&c, 15000u), FLUSH - 10000u);
	/* ...and stays requested: a reconnect does not cancel it. */
	zassert_equal(radiant_sensor_settings_core_due_in(&c, 64999u), 1u);
	zassert_equal(radiant_sensor_settings_core_due_in(&c, 65000u), 0u);
}

ZTEST(radiant_sensor_settings, test_set_change_takes_running_values_along)
{
	uint32_t w;

	(void)put_u32("wheel", 99u, RADIANT_SENSOR_SETTINGS_UPDATE, 0u);
	zassert_equal(put_u16("loc", 4u, RADIANT_SENSOR_SETTINGS_SET, 0u), 0u);
	/* One pass takes every dirty entry. */
	radiant_sensor_settings_core_written(&c, 0u);
	zassert_false(radiant_sensor_settings_core_dirty(&c));
	zassert_equal(radiant_sensor_settings_core_get(&c, "wheel", &w, sizeof(w)), 4);
	zassert_equal(w, 99u);
}

ZTEST(radiant_sensor_settings, test_unchanged_value_is_no_change)
{
	(void)put_u16("loc", 4u, RADIANT_SENSOR_SETTINGS_SET, 0u);
	radiant_sensor_settings_core_written(&c, 0u);
	zassert_equal(put_u16("loc", 4u, RADIANT_SENSOR_SETTINGS_SET, 10u), NEVER);
	zassert_false(radiant_sensor_settings_core_dirty(&c));

	/* A SET of an unchanged value does not make a dirty count urgent. */
	(void)put_u32("wheel", 1u, RADIANT_SENSOR_SETTINGS_UPDATE, 20u);
	zassert_equal(put_u16("loc", 4u, RADIANT_SENSOR_SETTINGS_SET, 30u), NEVER);
}

ZTEST(radiant_sensor_settings, test_load_keeps_clean_and_never_overwrites_newer)
{
	uint16_t stored = 1700u;
	uint16_t v = 0;

	zassert_ok(radiant_sensor_settings_core_load(&c, "crank", &stored, sizeof(stored)));
	zassert_false(radiant_sensor_settings_core_dirty(&c), "loaded is not dirty");
	zassert_equal(radiant_sensor_settings_core_get(&c, "crank", &v, sizeof(v)), 2);
	zassert_equal(v, 1700u);

	/* Put before load (a set during boot): flash is older. */
	(void)put_u16("loc", 9u, RADIANT_SENSOR_SETTINGS_SET, 0u);
	stored = 1u;
	zassert_ok(radiant_sensor_settings_core_load(&c, "loc", &stored, sizeof(stored)));
	zassert_equal(radiant_sensor_settings_core_get(&c, "loc", &v, sizeof(v)), 2);
	zassert_equal(v, 9u);

	/* Setting the loaded value again is no change. */
	zassert_equal(put_u16("crank", 1700u, RADIANT_SENSOR_SETTINGS_SET, 0u), 0u,
		      "loc is still pending, due now");
	radiant_sensor_settings_core_written(&c, 0u);
	zassert_equal(put_u16("crank", 1700u, RADIANT_SENSOR_SETTINGS_SET, 5u), NEVER);
}

ZTEST(radiant_sensor_settings, test_failed_write_retries_as_a_flush)
{
	(void)put_u16("loc", 3u, RADIANT_SENSOR_SETTINGS_SET, 0u);
	radiant_sensor_settings_core_written(&c, 100u);
	radiant_sensor_settings_core_failed(&c, "loc");
	zassert_true(radiant_sensor_settings_core_dirty(&c));
	zassert_equal(radiant_sensor_settings_core_due_in(&c, 100u), FLUSH);
	zassert_equal(radiant_sensor_settings_core_due_in(&c, 100u + FLUSH), 0u);
	/* An unknown key changes nothing. */
	radiant_sensor_settings_core_failed(&c, "nope");
}

ZTEST(radiant_sensor_settings, test_clock_wrap)
{
	const uint32_t t0 = UINT32_MAX - 300u;

	(void)put_u16("loc", 3u, RADIANT_SENSOR_SETTINGS_SET, t0);
	radiant_sensor_settings_core_written(&c, t0);
	zassert_equal(put_u16("loc", 4u, RADIANT_SENSOR_SETTINGS_SET, t0 + 200u), GUARD - 200u);
	zassert_equal(radiant_sensor_settings_core_due_in(&c, t0 + GUARD), 0u,
		      "across the 32-bit wrap");
}

ZTEST(radiant_sensor_settings, test_failed_pass_backs_off_even_with_zero_periods)
{
	/* Guard and flush both 0 (the Kconfig ranges allow it): without the
	 * backoff a persistent flash error re-runs the pass at once, forever. */
	radiant_sensor_settings_core_init(&c, tab, ARRAY_SIZE(tab), 0u, 0u);
	(void)put_u16("loc", 3u, RADIANT_SENSOR_SETTINGS_SET, 0u);

	uint32_t want = RADIANT_SENSOR_SETTINGS_RETRY_MIN_MS;
	uint32_t t = 0u;

	for (int pass = 0; pass < 12; pass++) {
		struct radiant_sensor_settings_entry one;

		radiant_sensor_settings_core_written(&c, t);
		zassert_ok(radiant_sensor_settings_core_next(&c, &one));
		radiant_sensor_settings_core_failed(&c, one.key);
		radiant_sensor_settings_core_pass_end(&c);
		zassert_equal(radiant_sensor_settings_core_due_in(&c, t), want, "pass %d", pass);
		zassert_equal(radiant_sensor_settings_core_due_in(&c, t + want), 0u);
		t += want;
		want = (want * 2u > RADIANT_SENSOR_SETTINGS_RETRY_MAX_MS)
			       ? RADIANT_SENSOR_SETTINGS_RETRY_MAX_MS : want * 2u;
	}
	zassert_equal(c.retry_ms, RADIANT_SENSOR_SETTINGS_RETRY_MAX_MS, "capped");

	/* A clean pass clears the backoff. */
	struct radiant_sensor_settings_entry one;

	radiant_sensor_settings_core_written(&c, t);
	zassert_ok(radiant_sensor_settings_core_next(&c, &one));
	radiant_sensor_settings_core_pass_end(&c);
	zassert_equal(c.retry_ms, 0u);
	(void)put_u16("loc", 4u, RADIANT_SENSOR_SETTINGS_SET, t);
	zassert_equal(radiant_sensor_settings_core_due_in(&c, t), 0u, "guard 0 again");
}

ZTEST(radiant_sensor_settings, test_pass_hands_out_entries_one_at_a_time)
{
	struct radiant_sensor_settings_entry one;
	uint16_t v = 7u;
	int seen = 0;

	(void)put_u16("a", 1u, RADIANT_SENSOR_SETTINGS_SET, 0u);
	(void)put_u16("b", 2u, RADIANT_SENSOR_SETTINGS_UPDATE, 0u);
	(void)put_u16("c", 3u, RADIANT_SENSOR_SETTINGS_UPDATE, 0u);
	radiant_sensor_settings_core_written(&c, 0u);
	zassert_false(radiant_sensor_settings_core_dirty(&c), "pending, not dirty");

	/* A put during the pass marks its key dirty again (written next time). */
	zassert_ok(radiant_sensor_settings_core_next(&c, &one));
	seen++;
	(void)put_u16("c", 4u, RADIANT_SENSOR_SETTINGS_UPDATE, 1u);
	while (radiant_sensor_settings_core_next(&c, &one) == 0) {
		seen++;
	}
	zassert_equal(seen, 3);
	zassert_true(radiant_sensor_settings_core_dirty(&c));
	zassert_equal(radiant_sensor_settings_core_next(&c, &one), -ENOENT);

	/* A load while an entry is pending does not overwrite it. */
	(void)put_u16("a", 9u, RADIANT_SENSOR_SETTINGS_SET, 2u);
	radiant_sensor_settings_core_written(&c, 2u);
	zassert_ok(radiant_sensor_settings_core_load(&c, "a", &v, sizeof(v)));
	zassert_equal(radiant_sensor_settings_core_get(&c, "a", &v, sizeof(v)), 2);
	zassert_equal(v, 9u);
}

ZTEST(radiant_sensor_settings, test_stale_loaded_keys_give_way_to_live_ones)
{
	uint16_t stored = 1u;
	uint16_t v;

	/* Four keys a firmware update retired, all in flash. */
	zassert_ok(radiant_sensor_settings_core_load(&c, "old1", &stored, sizeof(stored)));
	zassert_ok(radiant_sensor_settings_core_load(&c, "old2", &stored, sizeof(stored)));
	zassert_ok(radiant_sensor_settings_core_load(&c, "keep", &stored, sizeof(stored)));
	zassert_ok(radiant_sensor_settings_core_load(&c, "old3", &stored, sizeof(stored)));
	/* A fifth stored key does not evict: loads never push each other out. */
	zassert_equal(radiant_sensor_settings_core_load(&c, "old4", &stored, sizeof(stored)),
		      -ENOMEM);

	/* "keep" is read by the application: a live key. */
	zassert_equal(radiant_sensor_settings_core_get(&c, "keep", &v, sizeof(v)), 2);

	/* Live puts take the stale slots... */
	zassert_true(put_u16("crank", 1725u, RADIANT_SENSOR_SETTINGS_SET, 0u) >= 0);
	zassert_true(put_u16("loc", 2u, RADIANT_SENSOR_SETTINGS_SET, 0u) >= 0);
	zassert_true(put_u16("wheel", 2096u, RADIANT_SENSOR_SETTINGS_SET, 0u) >= 0);
	/* ...but never a live one, nor a dirty one. */
	zassert_equal(put_u16("more", 1u, RADIANT_SENSOR_SETTINGS_SET, 0u), -ENOMEM);
	zassert_equal(radiant_sensor_settings_core_get(&c, "keep", &v, sizeof(v)), 2);
	zassert_equal(v, 1u);
	zassert_equal(radiant_sensor_settings_core_get(&c, "old1", &v, sizeof(v)), -ENOENT);
}
