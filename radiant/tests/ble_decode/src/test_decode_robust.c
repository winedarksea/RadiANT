/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Every decoder against arbitrary bytes, as any device in range may send:
 * a deterministic pseudo-random sweep of flags and lengths. Each call returns
 * -EMSGSIZE with the output cleared, or a byte count in [1, len]; and the
 * bytes it counted are on their own enough to decode to the same result (the
 * decoder never depended on anything past them).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_decode.h>

#include "decode_util.h"

ZTEST_SUITE(radiant_ble_decode_robust, NULL, NULL, NULL, NULL, NULL);

static const struct {
	decode_fn fn;
	size_t out_size;
	const char *name;
} decoders[] = {
	{ dec_hrs, sizeof(struct radiant_ble_dec_hrs), "hrs" },
	{ dec_cps, sizeof(struct radiant_ble_dec_cps), "cps" },
	{ dec_csc, sizeof(struct radiant_ble_dec_csc), "csc" },
	{ dec_rsc, sizeof(struct radiant_ble_dec_rsc), "rsc" },
	{ dec_bike, sizeof(struct radiant_ble_dec_ftms_bike), "bike" },
	{ dec_tmd, sizeof(struct radiant_ble_dec_ftms_treadmill), "treadmill" },
	{ dec_ctd, sizeof(struct radiant_ble_dec_ftms_cross_trainer), "cross trainer" },
	{ dec_step, sizeof(struct radiant_ble_dec_ftms_step_climber), "step climber" },
	{ dec_stair, sizeof(struct radiant_ble_dec_ftms_stair_climber), "stair climber" },
	{ dec_rwd, sizeof(struct radiant_ble_dec_ftms_rower), "rower" },
};

static uint32_t lcg(uint32_t *s)
{
	*s = *s * 1664525u + 1013904223u;
	return *s >> 8;
}

ZTEST(radiant_ble_decode_robust, test_random_bytes)
{
	uint32_t seed = 0x2A63u;
	uint8_t buf[48];
	union any_dec a;
	union any_dec b;
	unsigned int ok = 0;
	unsigned int short_ = 0;

	for (unsigned int iter = 0; iter < 4000u; iter++) {
		size_t len = lcg(&seed) % (sizeof(buf) + 1u);

		for (size_t k = 0; k < sizeof(buf); k++) {
			buf[k] = (uint8_t)lcg(&seed);
		}
		for (size_t d = 0; d < ARRAY_SIZE(decoders); d++) {
			int rc;

			memset(&a, 0xA5, sizeof(a));
			rc = decoders[d].fn(buf, len, &a);
			if (rc == -EMSGSIZE) {
				zassert_true(all_zero(&a, decoders[d].out_size), "%s len %zu",
					     decoders[d].name, len);
				short_++;
				continue;
			}
			zassert_true(rc >= 1 && (size_t)rc <= len, "%s rc %d len %zu",
				     decoders[d].name, rc, len);
			memset(&b, 0x5A, sizeof(b));
			zassert_equal(decoders[d].fn(buf, (size_t)rc, &b), rc, "%s",
				      decoders[d].name);
			zassert_mem_equal(&a, &b, decoders[d].out_size, "%s",
					  decoders[d].name);
			ok++;
		}
	}
	/* The sweep exercised both outcomes. */
	zassert_true(ok > 1000u && short_ > 1000u, "ok %u short %u", ok, short_);
}

ZTEST(radiant_ble_decode_robust, test_all_flags_set)
{
	/* Every flag bit set, RFU included: each decoder takes its largest
	 * layout and still stops within the buffer. */
	/* 63: an HRS RR run after flags, uint16 rate and energy needs an even rest. */
	uint8_t buf[63];
	union any_dec out;

	memset(buf, 0xFF, sizeof(buf));
	for (size_t d = 0; d < ARRAY_SIZE(decoders); d++) {
		int rc = decoders[d].fn(buf, sizeof(buf), &out);

		zassert_true(rc >= 1 && (size_t)rc <= sizeof(buf), "%s rc %d",
			     decoders[d].name, rc);
	}
}

ZTEST(radiant_ble_decode_robust, test_null_buffer_clears_output)
{
	/* The header's promise: on ANY error every has_* is false, including
	 * a NULL buffer with a stale output from an earlier packet. */
	union any_dec out;

	memset(&out, 0xA5, sizeof(out));
	zassert_equal(radiant_ble_decode_hrs(NULL, 4, &out.hrs), -EINVAL);
	zassert_true(all_zero(&out.hrs, sizeof(out.hrs)));
	memset(&out, 0xA5, sizeof(out));
	zassert_equal(radiant_ble_decode_cps(NULL, 4, &out.cps), -EINVAL);
	zassert_true(all_zero(&out.cps, sizeof(out.cps)));
	memset(&out, 0xA5, sizeof(out));
	zassert_equal(radiant_ble_decode_csc(NULL, 4, &out.csc), -EINVAL);
	zassert_true(all_zero(&out.csc, sizeof(out.csc)));
	memset(&out, 0xA5, sizeof(out));
	zassert_equal(radiant_ble_decode_rsc(NULL, 4, &out.rsc), -EINVAL);
	zassert_true(all_zero(&out.rsc, sizeof(out.rsc)));
	memset(&out, 0xA5, sizeof(out));
	zassert_equal(radiant_ble_decode_ftms_bike(NULL, 4, &out.bike), -EINVAL);
	zassert_true(all_zero(&out.bike, sizeof(out.bike)));
	memset(&out, 0xA5, sizeof(out));
	zassert_equal(radiant_ble_decode_ftms_treadmill(NULL, 4, &out.tmd), -EINVAL);
	zassert_true(all_zero(&out.tmd, sizeof(out.tmd)));
	memset(&out, 0xA5, sizeof(out));
	zassert_equal(radiant_ble_decode_ftms_cross_trainer(NULL, 4, &out.ctd), -EINVAL);
	zassert_true(all_zero(&out.ctd, sizeof(out.ctd)));
	memset(&out, 0xA5, sizeof(out));
	zassert_equal(radiant_ble_decode_ftms_step_climber(NULL, 4, &out.step), -EINVAL);
	zassert_true(all_zero(&out.step, sizeof(out.step)));
	memset(&out, 0xA5, sizeof(out));
	zassert_equal(radiant_ble_decode_ftms_stair_climber(NULL, 4, &out.stair), -EINVAL);
	zassert_true(all_zero(&out.stair, sizeof(out.stair)));
	memset(&out, 0xA5, sizeof(out));
	zassert_equal(radiant_ble_decode_ftms_rower(NULL, 4, &out.rwd), -EINVAL);
	zassert_true(all_zero(&out.rwd, sizeof(out.rwd)));
}
