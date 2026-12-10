/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The pairing key's long press (radiant_ble_key_event()/_due()): a press arms
 * the hold timer, a release before it disarms it, the window opens once per
 * press while the key is still down, and auto-repeat changes nothing.
 */

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_pairing.h>

#define HOLD 3000u

static struct radiant_ble_key_state k;

static void key_before(void *f)
{
	ARG_UNUSED(f);
	k = (struct radiant_ble_key_state){ 0 };
}

ZTEST_SUITE(ble_pairing_key, NULL, NULL, key_before, NULL, NULL);

ZTEST(ble_pairing_key, test_long_press_fires_once_while_held)
{
	zassert_equal(radiant_ble_key_event(&k, 1, 1000), RADIANT_BLE_KEY_ARM);
	zassert_false(radiant_ble_key_due(&k, 1000 + HOLD - 1, HOLD), "too early");
	zassert_true(radiant_ble_key_due(&k, 1000 + HOLD, HOLD));
	zassert_false(radiant_ble_key_due(&k, 1000 + 2 * HOLD, HOLD), "once per press");
	zassert_equal(radiant_ble_key_event(&k, 0, 1000 + 2 * HOLD), RADIANT_BLE_KEY_NONE,
		      "release after firing needs no cancel");
}

ZTEST(ble_pairing_key, test_short_press_never_fires)
{
	zassert_equal(radiant_ble_key_event(&k, 1, 0), RADIANT_BLE_KEY_ARM);
	zassert_equal(radiant_ble_key_event(&k, 0, HOLD - 1), RADIANT_BLE_KEY_DISARM);
	/* A late-running timer after the release does nothing. */
	zassert_false(radiant_ble_key_due(&k, HOLD + 10, HOLD));
}

ZTEST(ble_pairing_key, test_repeat_does_not_restart_the_hold)
{
	zassert_equal(radiant_ble_key_event(&k, 1, 0), RADIANT_BLE_KEY_ARM);
	/* Auto-repeat (value 2) and a duplicate press while down. */
	zassert_equal(radiant_ble_key_event(&k, 2, 1000), RADIANT_BLE_KEY_NONE);
	zassert_equal(radiant_ble_key_event(&k, 1, 2000), RADIANT_BLE_KEY_NONE);
	zassert_true(radiant_ble_key_due(&k, HOLD, HOLD), "measured from the first press");
}

ZTEST(ble_pairing_key, test_each_press_is_new)
{
	zassert_equal(radiant_ble_key_event(&k, 1, 0), RADIANT_BLE_KEY_ARM);
	zassert_true(radiant_ble_key_due(&k, HOLD, HOLD));
	(void)radiant_ble_key_event(&k, 0, HOLD + 1);
	zassert_equal(radiant_ble_key_event(&k, 1, 10000), RADIANT_BLE_KEY_ARM);
	zassert_false(radiant_ble_key_due(&k, 10000 + HOLD - 1, HOLD));
	zassert_true(radiant_ble_key_due(&k, 10000 + HOLD, HOLD), "a second long press fires again");
}

ZTEST(ble_pairing_key, test_stray_release_and_null)
{
	zassert_equal(radiant_ble_key_event(&k, 0, 5), RADIANT_BLE_KEY_NONE);
	zassert_false(radiant_ble_key_due(&k, 100000, HOLD), "not down");
	zassert_equal(radiant_ble_key_event(NULL, 1, 0), RADIANT_BLE_KEY_NONE);
	zassert_false(radiant_ble_key_due(NULL, 0, HOLD));
}

ZTEST(ble_pairing_key, test_bounce_after_firing_does_not_reopen)
{
	zassert_equal(radiant_ble_key_event(&k, 1, 0), RADIANT_BLE_KEY_ARM);
	zassert_true(radiant_ble_key_due(&k, HOLD, HOLD));
	/* Still held; the contact bounces at 4 s. */
	zassert_equal(radiant_ble_key_event(&k, 0, 4000), RADIANT_BLE_KEY_NONE);
	zassert_equal(radiant_ble_key_event(&k, 1, 4000 + RADIANT_BLE_KEY_SETTLE_MS - 1),
		      RADIANT_BLE_KEY_NONE, "bounce continues the press that fired");
	zassert_false(radiant_ble_key_due(&k, 4000 + 2 * HOLD, HOLD), "no second window");
	/* A real new press after the settle time is a new press. */
	(void)radiant_ble_key_event(&k, 0, 12000);
	zassert_equal(radiant_ble_key_event(&k, 1, 12000 + RADIANT_BLE_KEY_SETTLE_MS),
		      RADIANT_BLE_KEY_ARM);
	zassert_true(radiant_ble_key_due(&k, 12000 + RADIANT_BLE_KEY_SETTLE_MS + HOLD, HOLD));
}

ZTEST(ble_pairing_key, test_quick_repress_after_short_press_arms)
{
	/* The settle rule only follows a press that fired. */
	zassert_equal(radiant_ble_key_event(&k, 1, 0), RADIANT_BLE_KEY_ARM);
	zassert_equal(radiant_ble_key_event(&k, 0, 100), RADIANT_BLE_KEY_DISARM);
	zassert_equal(radiant_ble_key_event(&k, 1, 150), RADIANT_BLE_KEY_ARM);
}
