/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provenance: original clean-room work, written against
 * radiant/src/radiant_hal_shared.h.
 *
 * The rules the nRF and cc26xx backends share. The old_*() functions are the
 * two backends' own code from before it was shared (commit 4c3077e2), so these
 * cases show that sharing changed no answer.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/ztest.h>
#include <zephyr/sys/util.h>

#include "../../src/radiant_hal_shared.h"

ZTEST_SUITE(radiant_hal_shared, NULL, NULL, NULL, NULL, NULL);

/* ---- Operation ids ---- */

static uint32_t old_nrf_id(uint32_t *next)
{
	uint32_t id = (*next)++;

	if (*next == 0u) {
		*next = 1u;
	}
	return id;
}

static uint32_t old_ti_id(uint32_t *next)
{
	uint32_t id = (*next)++;

	if (id == 0u) {
		id = (*next)++;
	}
	if (*next == 0u) {
		*next = 1u;
	}
	return id;
}

ZTEST(radiant_hal_shared, test_op_ids_as_both_backends_gave_them)
{
	static const uint32_t start[] = { 1u, 0x7FFFFFFEu, UINT32_MAX - 3u };

	for (size_t s = 0; s < ARRAY_SIZE(start); s++) {
		uint32_t a = start[s], n = start[s], t = start[s];

		for (int i = 0; i < 8; i++) {
			const uint32_t id = radiant_hal_op_id_next(&a);

			zassert_not_equal(0u, id);
			zassert_equal(old_nrf_id(&n), id);
			zassert_equal(old_ti_id(&t), id);
		}
	}
}

/* ---- Which windows give way ---- */

ZTEST(radiant_hal_shared, test_window_class_by_length)
{
	static const uint64_t open[] = { 0u, 1u, UINT32_MAX - 5000u, 1ull << 40 };

	for (size_t o = 0; o < ARRAY_SIZE(open); o++) {
		for (uint32_t len = 0u; len <= 20001u; len++) {
			struct radiant_rx_req req;

			memset(&req, 0, sizeof(req));
			req.t_open = open[o];
			req.t_close = open[o] + len;
			req.flags = RADIANT_RX_STOP_ON_FIRST | RADIANT_RX_REPORT_CRC_FAIL;
			zassert_equal((req.t_close - req.t_open) >= 10000u,
				      radiant_hal_rx_gives_way(&req), "len %u", len);
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
			req.flags |= RADIANT_RX_ELASTIC;
			zassert_true(radiant_hal_rx_gives_way(&req), "len %u", len);
#endif
		}
	}
}

/* ---- The nearest power setting ---- */

/* nRF: a descending table, the first of two equally near wins. */
static size_t old_nrf_nearest(const int8_t *t, size_t n, int8_t dbm)
{
	size_t best = 0;
	int    best_err = abs((int)dbm - (int)t[0]);

	for (size_t i = 1; i < n; i++) {
		int err = abs((int)dbm - (int)t[i]);

		if (err < best_err) {
			best_err = err;
			best = i;
		}
	}
	return best;
}

/* cc26xx: an ascending table, the last of two equally near wins. */
static size_t old_ti_nearest(const int8_t *t, size_t n, int8_t dbm)
{
	size_t best = 0;
	int    best_err = abs((int)dbm - (int)t[0]);

	for (size_t i = 1; i < n; i++) {
		int err = abs((int)dbm - (int)t[i]);

		if (err <= best_err) {
			best_err = err;
			best = i;
		}
	}
	return best;
}

static size_t new_nearest(const int8_t *t, size_t n, int8_t dbm)
{
	size_t best = 0;

	for (size_t i = 1; i < n; i++) {
		if (radiant_hal_dbm_nearer(dbm, t[i], t[best])) {
			best = i;
		}
	}
	return best;
}

ZTEST(radiant_hal_shared, test_nearest_power_on_every_backend_table)
{
	/* radiant_txp_table[] for a +8, a +4 and a 0 dBm part. */
	static const int8_t nrf8[] = { 8, 7, 6, 5, 4, 3, 2, 0, -4, -8, -12, -16, -20, -40 };
	static const int8_t nrf4[] = { 4, 3, 0, -4, -8, -12, -16, -20, -40 };
	static const int8_t nrf0[] = { 0, -4, -8, -12, -16, -20, -40 };
	/* radiant_cc26xx_txp[]. */
	static const int8_t ti[] = { -20, -15, -10, -5, 0, 1, 2, 3, 4, 5 };

	for (int dbm = INT8_MIN; dbm <= INT8_MAX; dbm++) {
		const int8_t d = (int8_t)dbm;

		zassert_equal(old_nrf_nearest(nrf8, ARRAY_SIZE(nrf8), d),
			      new_nearest(nrf8, ARRAY_SIZE(nrf8), d), "%d dBm", dbm);
		zassert_equal(old_nrf_nearest(nrf4, ARRAY_SIZE(nrf4), d),
			      new_nearest(nrf4, ARRAY_SIZE(nrf4), d), "%d dBm", dbm);
		zassert_equal(old_nrf_nearest(nrf0, ARRAY_SIZE(nrf0), d),
			      new_nearest(nrf0, ARRAY_SIZE(nrf0), d), "%d dBm", dbm);
		zassert_equal(old_ti_nearest(ti, ARRAY_SIZE(ti), d),
			      new_nearest(ti, ARRAY_SIZE(ti), d), "%d dBm", dbm);
	}
}

/* ---- The 0xF7 counters ---- */

/* nRF's nrf_diag_early() and cc26xx's cc_diag_early(), which differed only in
 * where the stamp came from. */
static void old_early(struct radiant_hal_diag_arm *d, radiant_time_t now,
		      radiant_time_t at, uint32_t lead, uint32_t stamp)
{
	const radiant_time_t floor = now + (radiant_time_t)lead;

	if (stamp != 0u) {
		const uint32_t us = (uint32_t)now - stamp;

		if (us > d->pass_to_arm_max_us) {
			d->pass_to_arm_max_us = us;
		}
	}
	if (at < floor) {
		d->early_etime++;
	} else {
		const uint64_t slack = at - floor;
		const uint32_t s32 = (slack > RADIANT_DIAG_NO_SAMPLE - 1u)
					     ? RADIANT_DIAG_NO_SAMPLE - 1u : (uint32_t)slack;

		if (s32 < d->arm_slack_min_us) {
			d->arm_slack_min_us = s32;
		}
	}
}

ZTEST(radiant_hal_shared, test_early_arm_counters)
{
	static const uint64_t now[] = { 1000u, UINT32_MAX, (1ull << 32) + 20u, 1ull << 40 };
	static const int64_t  at[] = { -500, 0, 87, 88, 89, 5000, 0x7FFFFFFELL + 88, 1ll << 33 };
	static const uint32_t behind[] = { 0u, 1u, 55u, 400u };
	struct radiant_hal_diag_arm a = { .arm_slack_min_us = RADIANT_DIAG_NO_SAMPLE };
	struct radiant_hal_diag_arm b = a;

	/* Backwards, so that the smallest slack comes last. */
	for (size_t n = 0; n < ARRAY_SIZE(now); n++) {
		for (size_t i = ARRAY_SIZE(at); i-- > 0u;) {
			for (size_t p = 0; p < ARRAY_SIZE(behind); p++) {
				const uint32_t stamp = (uint32_t)now[n] - behind[p];

				old_early(&a, now[n], now[n] + (uint64_t)at[i], 88u, stamp);
				radiant_hal_diag_arm(&b, now[n], now[n] + (uint64_t)at[i],
						     88u, stamp);
				zassert_equal(a.pass_to_arm_max_us, b.pass_to_arm_max_us);
				zassert_equal(a.arm_slack_min_us, b.arm_slack_min_us);
				zassert_equal(a.early_etime, b.early_etime);
			}
		}
	}
	zassert_equal(400u, b.pass_to_arm_max_us);
	zassert_equal(0u, b.arm_slack_min_us);
	/* -500, 0 and 87 of 8 instants were inside the 88 us lead. */
	zassert_equal(3u * ARRAY_SIZE(now) * ARRAY_SIZE(behind), b.early_etime);
}

ZTEST(radiant_hal_shared, test_each_window_ends_in_one_counter)
{
	struct radiant_hal_diag_term t = { 0 };

	radiant_hal_diag_term(&t, true, RADIANT_RADIO_STATUS_TIMEOUT);
	radiant_hal_diag_term(&t, true, RADIANT_RADIO_STATUS_ABORTED);
	zassert_true(t.ok == 2u && t.empty == 0u && t.error == 0u);
	radiant_hal_diag_term(&t, false, RADIANT_RADIO_STATUS_TIMEOUT);
	zassert_true(t.ok == 2u && t.empty == 1u && t.error == 0u);
	radiant_hal_diag_term(&t, false, RADIANT_RADIO_STATUS_ABORTED);
	radiant_hal_diag_term(&t, false, RADIANT_RADIO_STATUS_DENIED);
	radiant_hal_diag_term(&t, false, RADIANT_RADIO_STATUS_FAILED);
	zassert_true(t.ok == 2u && t.empty == 1u && t.error == 3u);
}
