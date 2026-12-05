/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/dongle_thread/src/mqtt_backoff.h.
 *
 * Covers: the interval doubles from 5 s to the 5 min cap and stays there; a
 * second arm for the same attempt neither moves the deadline nor doubles
 * again; an accepted CONNACK alone resets nothing, so a broker that drops us
 * at once keeps doubling; a session resets the interval to 5 s only after 3
 * successful publishes or 60 s connected, judged at the disconnect; publishes
 * outside a session do not count; the misconfigured-broker path goes straight
 * to the cap; the wait reported for the log lines.
 */

#include <stdint.h>

#include <zephyr/ztest.h>

#include "mqtt_backoff.h"

/* Fail an attempt at the moment it is allowed, as keepalive_connect() would. */
static int64_t fail_at_deadline(struct mqtt_backoff *b)
{
	const int64_t now = b->next_attempt_ms;

	zassert_true(mqtt_backoff_may_attempt(b, now));
	mqtt_backoff_arm(b, now);
	return now;
}

ZTEST(mqtt_backoff, test_initial_state_allows_an_attempt)
{
	struct mqtt_backoff b;

	mqtt_backoff_init(&b);
	zassert_true(mqtt_backoff_may_attempt(&b, 0));
	zassert_equal(b.interval_ms, MQTT_BACKOFF_MIN_MS);
	zassert_false(b.in_session);
	zassert_equal(mqtt_backoff_wait_ms(&b, 0), 0u);
}

ZTEST(mqtt_backoff, test_failures_double_to_the_cap)
{
	static const uint32_t want[] = { 5000u, 10000u, 20000u, 40000u, 80000u,
					 160000u, 300000u, 300000u, 300000u };
	struct mqtt_backoff b;
	int64_t now = 1000;

	mqtt_backoff_init(&b);
	mqtt_backoff_arm(&b, now);
	zassert_equal(b.next_attempt_ms - now, (int64_t)want[0]);
	for (size_t i = 1; i < ARRAY_SIZE(want); i++) {
		const int64_t prev = b.next_attempt_ms;

		now = fail_at_deadline(&b);
		zassert_equal(now, prev);
		zassert_equal(b.next_attempt_ms - now, (int64_t)want[i], "step %u", (unsigned)i);
	}
	zassert_equal(b.interval_ms, MQTT_BACKOFF_MAX_MS);
}

ZTEST(mqtt_backoff, test_refused_before_the_deadline)
{
	struct mqtt_backoff b;

	mqtt_backoff_init(&b);
	mqtt_backoff_arm(&b, 100);
	zassert_false(mqtt_backoff_may_attempt(&b, 100));
	zassert_false(mqtt_backoff_may_attempt(&b, 100 + MQTT_BACKOFF_MIN_MS - 1));
	zassert_true(mqtt_backoff_may_attempt(&b, 100 + MQTT_BACKOFF_MIN_MS));
	zassert_equal(mqtt_backoff_wait_ms(&b, 100), MQTT_BACKOFF_MIN_MS);
	zassert_equal(mqtt_backoff_wait_ms(&b, 100 + MQTT_BACKOFF_MIN_MS - 1), 1u);
	zassert_equal(mqtt_backoff_wait_ms(&b, 100 + MQTT_BACKOFF_MIN_MS), 0u);
}

/* The CONNACK timeout: mqtt_abort()'s MQTT_EVT_DISCONNECT arms, then
 * keepalive_connect()'s own failure path arms again at the same attempt. */
ZTEST(mqtt_backoff, test_second_arm_for_one_attempt_is_ignored)
{
	struct mqtt_backoff b;

	mqtt_backoff_init(&b);
	mqtt_backoff_arm(&b, 0);
	mqtt_backoff_arm(&b, 0);
	mqtt_backoff_arm(&b, 10);
	zassert_equal(b.next_attempt_ms, (int64_t)MQTT_BACKOFF_MIN_MS);
	zassert_equal(b.interval_ms, 2u * MQTT_BACKOFF_MIN_MS);
}

/* The bug this policy exists for: two units on one client id, or a broker
 * that drops us after the CONNACK. Each CONNACK used to reset the interval. */
ZTEST(mqtt_backoff, test_connack_alone_does_not_reset)
{
	struct mqtt_backoff b;
	int64_t now;

	mqtt_backoff_init(&b);
	mqtt_backoff_arm(&b, 0);
	(void)fail_at_deadline(&b);
	(void)fail_at_deadline(&b); /* next interval 40 s */
	zassert_equal(b.interval_ms, 40000u);

	now = b.next_attempt_ms;
	mqtt_backoff_session_start(&b, now);
	mqtt_backoff_arm(&b, now + 50); /* dropped 50 ms after the CONNACK */
	zassert_equal(b.next_attempt_ms - (now + 50), 40000);
	zassert_equal(b.interval_ms, 80000u);

	/* And again: still doubling. */
	now = b.next_attempt_ms;
	mqtt_backoff_session_start(&b, now);
	mqtt_backoff_arm(&b, now + 1000);
	zassert_equal(b.next_attempt_ms - (now + 1000), 80000);
	zassert_equal(b.interval_ms, 160000u);
}

ZTEST(mqtt_backoff, test_three_publishes_earn_the_reset)
{
	struct mqtt_backoff b;
	int64_t now;

	mqtt_backoff_init(&b);
	mqtt_backoff_arm(&b, 0);
	(void)fail_at_deadline(&b);
	(void)fail_at_deadline(&b);
	now = b.next_attempt_ms;

	mqtt_backoff_session_start(&b, now);
	zassert_false(mqtt_backoff_session_proven(&b, now));
	for (unsigned int i = 0; i < MQTT_BACKOFF_CLEAR_PUBLISHES; i++) {
		mqtt_backoff_published(&b);
	}
	zassert_true(mqtt_backoff_session_proven(&b, now + 10));
	mqtt_backoff_arm(&b, now + 10);
	zassert_equal(b.next_attempt_ms - (now + 10), (int64_t)MQTT_BACKOFF_MIN_MS);
	zassert_equal(b.interval_ms, 2u * MQTT_BACKOFF_MIN_MS);
	zassert_false(b.in_session);
}

ZTEST(mqtt_backoff, test_two_publishes_are_not_enough)
{
	struct mqtt_backoff b;
	int64_t now;

	mqtt_backoff_init(&b);
	mqtt_backoff_arm(&b, 0);
	(void)fail_at_deadline(&b); /* next interval 20 s */
	now = b.next_attempt_ms;

	mqtt_backoff_session_start(&b, now);
	mqtt_backoff_published(&b);
	mqtt_backoff_published(&b);
	mqtt_backoff_arm(&b, now + 10);
	zassert_equal(b.next_attempt_ms - (now + 10), 20000);
	zassert_equal(b.interval_ms, 40000u);
}

ZTEST(mqtt_backoff, test_sixty_seconds_connected_earn_the_reset)
{
	struct mqtt_backoff b;
	struct mqtt_backoff c;
	int64_t now;

	mqtt_backoff_init(&b);
	mqtt_backoff_arm(&b, 0);
	(void)fail_at_deadline(&b);
	(void)fail_at_deadline(&b);
	now = b.next_attempt_ms;
	mqtt_backoff_session_start(&b, now);
	c = b;

	/* One millisecond short: keeps doubling. */
	mqtt_backoff_arm(&c, now + MQTT_BACKOFF_CLEAR_CONNECTED_MS - 1);
	zassert_equal(c.next_attempt_ms - (now + MQTT_BACKOFF_CLEAR_CONNECTED_MS - 1), 40000);

	/* Exactly 60 s, no publishes: back to the minimum. */
	mqtt_backoff_arm(&b, now + MQTT_BACKOFF_CLEAR_CONNECTED_MS);
	zassert_equal(b.next_attempt_ms - (now + MQTT_BACKOFF_CLEAR_CONNECTED_MS),
		      (int64_t)MQTT_BACKOFF_MIN_MS);
	zassert_equal(b.interval_ms, 2u * MQTT_BACKOFF_MIN_MS);
}

ZTEST(mqtt_backoff, test_publishes_outside_a_session_do_not_count)
{
	struct mqtt_backoff b;
	int64_t now;

	mqtt_backoff_init(&b);
	mqtt_backoff_arm(&b, 0);
	(void)fail_at_deadline(&b); /* next interval 20 s */
	now = b.next_attempt_ms;

	for (unsigned int i = 0; i < 10u; i++) {
		mqtt_backoff_published(&b);
	}
	zassert_equal(b.session_publishes, 0u);
	mqtt_backoff_session_start(&b, now);
	mqtt_backoff_published(&b);
	mqtt_backoff_arm(&b, now + 10);
	zassert_equal(b.next_attempt_ms - (now + 10), 20000);

	/* The ended session's count does not carry into the next one. */
	now = b.next_attempt_ms;
	mqtt_backoff_session_start(&b, now);
	mqtt_backoff_published(&b);
	mqtt_backoff_published(&b);
	zassert_false(mqtt_backoff_session_proven(&b, now + 10));
}

/* After a reset, a failed reconnect doubles again from the minimum. */
ZTEST(mqtt_backoff, test_reset_then_failures_double_from_the_minimum)
{
	struct mqtt_backoff b;
	int64_t now;

	mqtt_backoff_init(&b);
	mqtt_backoff_arm(&b, 0);
	for (unsigned int i = 0; i < 10u; i++) {
		(void)fail_at_deadline(&b);
	}
	zassert_equal(b.interval_ms, MQTT_BACKOFF_MAX_MS);

	now = b.next_attempt_ms;
	mqtt_backoff_session_start(&b, now);
	mqtt_backoff_arm(&b, now + MQTT_BACKOFF_CLEAR_CONNECTED_MS + 5);
	zassert_equal(b.next_attempt_ms - (now + MQTT_BACKOFF_CLEAR_CONNECTED_MS + 5),
		      (int64_t)MQTT_BACKOFF_MIN_MS);

	now = fail_at_deadline(&b);
	zassert_equal(b.next_attempt_ms - now, 10000);
	now = fail_at_deadline(&b);
	zassert_equal(b.next_attempt_ms - now, 20000);
}

/* A second arm inside one attempt still closes the session, so a stale
 * session can never earn a later reset. */
ZTEST(mqtt_backoff, test_ignored_arm_still_closes_the_session)
{
	struct mqtt_backoff b;

	mqtt_backoff_init(&b);
	mqtt_backoff_arm(&b, 0);
	mqtt_backoff_session_start(&b, 10);
	for (unsigned int i = 0; i < MQTT_BACKOFF_CLEAR_PUBLISHES; i++) {
		mqtt_backoff_published(&b);
	}
	mqtt_backoff_arm(&b, 20); /* deadline 5000 still ahead: ignored */
	zassert_false(b.in_session);
	zassert_equal(b.next_attempt_ms, (int64_t)MQTT_BACKOFF_MIN_MS);
	zassert_equal(b.interval_ms, 2u * MQTT_BACKOFF_MIN_MS);
	zassert_false(mqtt_backoff_session_proven(&b, 100000));
}

ZTEST(mqtt_backoff, test_misconfigured_broker_goes_to_the_cap)
{
	struct mqtt_backoff b;

	mqtt_backoff_init(&b);
	mqtt_backoff_set_max(&b);
	mqtt_backoff_arm(&b, 7);
	zassert_equal(b.next_attempt_ms - 7, (int64_t)MQTT_BACKOFF_MAX_MS);
	zassert_equal(b.interval_ms, MQTT_BACKOFF_MAX_MS);
	zassert_equal(mqtt_backoff_wait_ms(&b, 7), MQTT_BACKOFF_MAX_MS);
}

ZTEST_SUITE(mqtt_backoff, NULL, NULL, NULL, NULL, NULL);
