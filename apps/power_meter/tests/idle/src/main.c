/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * apps/power_meter/src/meter_idle.c: when the meter sleeps, what sw0 does.
 */

#include <zephyr/ztest.h>

#include "meter_idle.h"

#define N_S  30u
#define N_MS (N_S * 1000u)

ZTEST_SUITE(power_meter_idle, NULL, NULL, NULL, NULL, NULL);

/* Idle = power 0, or cadence 0 in CRANK mode. A power-only meter with watts
 * and no cadence still has something to report. */
ZTEST(power_meter_idle, test_moving_per_mode)
{
	zassert_true(meter_idle_moving(false, 200u, 90u));
	zassert_true(meter_idle_moving(false, 200u, 0u), "TIME: power alone is motion");
	zassert_false(meter_idle_moving(false, 0u, 90u), "TIME: no power is idle");
	zassert_false(meter_idle_moving(false, 0u, 0u));

	zassert_true(meter_idle_moving(true, 200u, 90u));
	zassert_false(meter_idle_moving(true, 200u, 0u), "CRANK: a still crank is idle");
	zassert_false(meter_idle_moving(true, 0u, 90u), "CRANK: no power is idle");
	zassert_false(meter_idle_moving(true, 0u, 0u));
}

/* sleep_s 0 (the shell build's default) never sleeps, however long idle. */
ZTEST(power_meter_idle, test_zero_never_sleeps)
{
	struct meter_idle s;

	meter_idle_init(&s, 0u, 1000u);
	zassert_equal(meter_idle_step(&s, 1000u, false, false), METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, 1000u + 3600000u, false, false), METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, 0xFFFFFFF0u, false, false), METER_IDLE_AWAKE);
}

/* Exactly N s of idle sleeps; one millisecond short does not. The count
 * starts at init (boot or wake), not at the first idle look. */
ZTEST(power_meter_idle, test_sleeps_at_exactly_n)
{
	struct meter_idle s;
	uint32_t t0 = 5000u;

	meter_idle_init(&s, N_S, t0);
	for (uint32_t t = t0; t < t0 + N_MS; t += 250u) {
		zassert_equal(meter_idle_step(&s, t, false, false), METER_IDLE_AWAKE, "t=%u", t);
	}
	zassert_equal(meter_idle_step(&s, t0 + N_MS - 1u, false, false), METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, t0 + N_MS, false, false), METER_IDLE_SLEEP);
	zassert_equal(meter_idle_step(&s, t0 + N_MS + 60000u, false, false), METER_IDLE_SLEEP);
}

/* Continuously: one moving look restarts the count from that look. */
ZTEST(power_meter_idle, test_motion_restarts_the_count)
{
	struct meter_idle s;

	meter_idle_init(&s, N_S, 0u);
	zassert_equal(meter_idle_step(&s, N_MS - 250u, false, false), METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, N_MS - 100u, true, false), METER_IDLE_AWAKE);
	zassert_equal(s.last_motion_ms, N_MS - 100u);
	zassert_equal(meter_idle_step(&s, N_MS, false, false), METER_IDLE_AWAKE,
		      "the earlier idle stretch must not count");
	zassert_equal(meter_idle_step(&s, 2u * N_MS - 101u, false, false), METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, 2u * N_MS - 100u, false, false), METER_IDLE_SLEEP);
}

/* A stop counts from the press, not from the last look. At 1 rpm the crank
 * meter looks once a minute; sw0 45 s after a look must still leave the full
 * N s (it used to leave N - 45 s, or sleep at once with N = 30). A change to
 * a rider that was already idle restarts nothing. */
ZTEST(power_meter_idle, test_stop_counts_from_the_change)
{
	struct meter_idle s;

	meter_idle_init(&s, N_S, 0u);
	zassert_equal(meter_idle_step(&s, 1000u, true, false), METER_IDLE_AWAKE);
	meter_idle_rider_changed(&s, 46000u, true);
	zassert_equal(meter_idle_step(&s, 46000u, false, false), METER_IDLE_AWAKE,
		      "slept on the press");
	zassert_equal(meter_idle_step(&s, 46000u + N_MS - 1u, false, false), METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, 46000u + N_MS, false, false), METER_IDLE_SLEEP);

	meter_idle_rider_changed(&s, 46000u + N_MS + 5000u, false);
	zassert_equal(meter_idle_step(&s, 46000u + N_MS + 5000u, false, false), METER_IDLE_SLEEP,
		      "an idle rider's change restarted the count");
}

/* A moving rider never sleeps, however long it rides. */
ZTEST(power_meter_idle, test_riding_never_sleeps)
{
	struct meter_idle s;

	meter_idle_init(&s, N_S, 0u);
	for (uint32_t t = 0u; t < 10u * N_MS; t += 250u) {
		zassert_equal(meter_idle_step(&s, t, true, false), METER_IDLE_AWAKE);
	}
}

/* Provenance frames still queued hold the meter awake (HELD), and the sleep
 * follows at the first look after they are out - no fresh N s. */
ZTEST(power_meter_idle, test_provenance_holds_then_releases)
{
	struct meter_idle s;

	meter_idle_init(&s, N_S, 0u);
	zassert_equal(meter_idle_step(&s, N_MS - 1u, false, true), METER_IDLE_AWAKE,
		      "before N s the hold is not reported");
	zassert_equal(meter_idle_step(&s, N_MS, false, true), METER_IDLE_HELD);
	zassert_equal(meter_idle_step(&s, N_MS + 4000u, false, true), METER_IDLE_HELD);
	zassert_equal(meter_idle_step(&s, N_MS + 4250u, false, false), METER_IDLE_SLEEP);
	/* Motion while held cancels it. */
	meter_idle_init(&s, N_S, 0u);
	zassert_equal(meter_idle_step(&s, N_MS, false, true), METER_IDLE_HELD);
	zassert_equal(meter_idle_step(&s, N_MS + 250u, true, true), METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, N_MS + 500u, false, false), METER_IDLE_AWAKE);
}

/* The 32-bit uptime wraps every 49.7 days; the count is a difference. */
ZTEST(power_meter_idle, test_uptime_wrap)
{
	struct meter_idle s;
	uint32_t t0 = 0xFFFFFFFFu - 10000u;

	meter_idle_init(&s, N_S, t0);
	zassert_equal(meter_idle_step(&s, t0 + 20000u, false, false), METER_IDLE_AWAKE,
		      "wrapped, 20 s idle");
	zassert_equal(meter_idle_step(&s, t0 + N_MS, false, false), METER_IDLE_SLEEP,
		      "wrapped, 30 s idle");
	/* Motion just before the wrap, idle across it. */
	meter_idle_init(&s, N_S, 0u);
	(void)meter_idle_step(&s, 0xFFFFFF00u, true, false);
	zassert_equal(meter_idle_step(&s, 0xFFFFFF00u + N_MS - 1u, false, false),
		      METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, 0xFFFFFF00u + N_MS, false, false), METER_IDLE_SLEEP);
}

/* The Kconfig ceiling, an hour, does not overflow. */
ZTEST(power_meter_idle, test_hour_ceiling)
{
	struct meter_idle s;

	meter_idle_init(&s, 3600u, 0u);
	zassert_equal(s.sleep_ms, 3600000u);
	zassert_equal(meter_idle_step(&s, 3599999u, false, false), METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, 3600000u, false, false), METER_IDLE_SLEEP);
}

/* A wake (meter_idle_init again) gives the rider a full N s, whatever the
 * count stood at before the sleep. */
ZTEST(power_meter_idle, test_wake_restarts_full_count)
{
	struct meter_idle s;

	meter_idle_init(&s, N_S, 0u);
	zassert_equal(meter_idle_step(&s, N_MS, false, false), METER_IDLE_SLEEP);
	meter_idle_init(&s, N_S, 10u * N_MS);
	zassert_equal(meter_idle_step(&s, 10u * N_MS + 1u, false, false), METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, 11u * N_MS - 1u, false, false), METER_IDLE_AWAKE);
	zassert_equal(meter_idle_step(&s, 11u * N_MS, false, false), METER_IDLE_SLEEP);
}

/* sw0 stops a moving rider and resumes exactly what it was doing. */
ZTEST(power_meter_idle, test_toggle_round_trip)
{
	struct meter_ride ride = { 0u, 0u };
	uint16_t p = 250u;
	uint8_t c = 85u;

	zassert_false(meter_idle_toggle(false, &p, &c, &ride));
	zassert_equal(p, 0u);
	zassert_equal(c, 0u);
	zassert_false(meter_idle_moving(false, p, c), "stopped must be idle");
	zassert_false(meter_idle_moving(true, p, c), "stopped must be idle in CRANK too");
	zassert_equal(ride.power_w, 250u);
	zassert_equal(ride.cadence_rpm, 85u);

	zassert_true(meter_idle_toggle(false, &p, &c, &ride));
	zassert_equal(p, 250u);
	zassert_equal(c, 85u);

	/* And again, in CRANK mode. */
	zassert_false(meter_idle_toggle(true, &p, &c, &ride));
	zassert_true(meter_idle_toggle(true, &p, &c, &ride));
	zassert_equal(p, 250u);
	zassert_equal(c, 85u);
}

/* Nothing worth resuming - never moved, or a power-only ride with no
 * cadence resumed in CRANK mode - resumes the boot rider, which moves. */
ZTEST(power_meter_idle, test_toggle_resumes_boot_rider)
{
	struct meter_ride ride = { 0u, 0u };
	uint16_t p = 0u;
	uint8_t c = 0u;

	zassert_true(meter_idle_toggle(false, &p, &c, &ride));
	zassert_equal(p, METER_IDLE_DEFAULT_POWER_W);
	zassert_equal(c, METER_IDLE_DEFAULT_CADENCE_RPM);

	/* TIME: 180 W with no cadence is motion; stopped, then resumed in
	 * CRANK, where it would not be. */
	p = 180u;
	c = 0u;
	zassert_false(meter_idle_toggle(false, &p, &c, &ride));
	zassert_true(meter_idle_toggle(true, &p, &c, &ride));
	zassert_true(meter_idle_moving(true, p, c));
	zassert_equal(p, METER_IDLE_DEFAULT_POWER_W);
	zassert_equal(c, METER_IDLE_DEFAULT_CADENCE_RPM);
}

/* A press with the rider already idle (e.g. stopped from the shell with
 * `meter power=0`) resumes it: one press always wakes a sleeping meter. */
ZTEST(power_meter_idle, test_press_on_idle_rider_resumes)
{
	struct meter_ride ride = { 220u, 95u };
	uint16_t p = 0u;
	uint8_t c = 95u;

	zassert_true(meter_idle_toggle(false, &p, &c, &ride));
	zassert_equal(p, 220u);
	zassert_equal(c, 95u);
}
