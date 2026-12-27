/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Shared helpers for the decoder suites: one signature for every decoder (so
 * a sweep can walk all ten), and the truncation sweep.
 */
#ifndef DECODE_UTIL_H_
#define DECODE_UTIL_H_

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_decode.h>

typedef int (*decode_fn)(const uint8_t *buf, size_t len, void *out);

static inline int dec_hrs(const uint8_t *b, size_t n, void *o)
{
	return radiant_ble_decode_hrs(b, n, o);
}
static inline int dec_cps(const uint8_t *b, size_t n, void *o)
{
	return radiant_ble_decode_cps(b, n, o);
}
static inline int dec_csc(const uint8_t *b, size_t n, void *o)
{
	return radiant_ble_decode_csc(b, n, o);
}
static inline int dec_rsc(const uint8_t *b, size_t n, void *o)
{
	return radiant_ble_decode_rsc(b, n, o);
}
static inline int dec_bike(const uint8_t *b, size_t n, void *o)
{
	return radiant_ble_decode_ftms_bike(b, n, o);
}
static inline int dec_tmd(const uint8_t *b, size_t n, void *o)
{
	return radiant_ble_decode_ftms_treadmill(b, n, o);
}
static inline int dec_ctd(const uint8_t *b, size_t n, void *o)
{
	return radiant_ble_decode_ftms_cross_trainer(b, n, o);
}
static inline int dec_step(const uint8_t *b, size_t n, void *o)
{
	return radiant_ble_decode_ftms_step_climber(b, n, o);
}
static inline int dec_stair(const uint8_t *b, size_t n, void *o)
{
	return radiant_ble_decode_ftms_stair_climber(b, n, o);
}
static inline int dec_rwd(const uint8_t *b, size_t n, void *o)
{
	return radiant_ble_decode_ftms_rower(b, n, o);
}

/* Big enough for any decoded struct. */
union any_dec {
	struct radiant_ble_dec_hrs hrs;
	struct radiant_ble_dec_cps cps;
	struct radiant_ble_dec_csc csc;
	struct radiant_ble_dec_rsc rsc;
	struct radiant_ble_dec_ftms_bike bike;
	struct radiant_ble_dec_ftms_treadmill tmd;
	struct radiant_ble_dec_ftms_cross_trainer ctd;
	struct radiant_ble_dec_ftms_step_climber step;
	struct radiant_ble_dec_ftms_stair_climber stair;
	struct radiant_ble_dec_ftms_rower rwd;
};

static inline bool all_zero(const void *p, size_t n)
{
	const uint8_t *b = p;

	for (size_t i = 0; i < n; i++) {
		if (b[i] != 0u) {
			return false;
		}
	}
	return true;
}

/*
 * vec[0..len) decodes to exactly `len` bytes; every shorter prefix is
 * -EMSGSIZE and leaves the output all zero (so no has_* survives). The prefix
 * is copied to the END of a scratch buffer whose next bytes are a field-shaped
 * pattern, so a decoder that read past `len` would see plausible data rather
 * than zeros. Valid only for fixed layouts (not HRS RR runs).
 */
/* Every prefix of vec is -EMSGSIZE with the output cleared, except the one of
 * narrow_len bytes, which is the narrow FTMS layout (resistance or pace one
 * byte each) and decodes whole. narrow_len = SIZE_MAX: no such prefix. */
static inline void check_truncation_narrow(decode_fn fn, const uint8_t *vec, size_t len,
					   size_t out_size, size_t narrow_len)
{
	uint8_t scratch[96];
	union any_dec out;

	zassert_true(len <= 64u);
	memset(&out, 0xA5, sizeof(out));
	zassert_equal(fn(vec, len, &out), (int)len, "full vector (len %zu)", len);
	for (size_t n = 0; n < len; n++) {
		uint8_t *at = &scratch[64u - n];

		memset(scratch, 0x5A, sizeof(scratch));
		memcpy(at, vec, n);
		memset(&out, 0xA5, sizeof(out));
		if (n == narrow_len) {
			zassert_equal(fn(at, n, &out), (int)n, "narrow layout at %zu", n);
			continue;
		}
		zassert_equal(fn(at, n, &out), -EMSGSIZE, "prefix %zu of %zu", n, len);
		zassert_true(all_zero(&out, out_size), "output not cleared at prefix %zu", n);
	}
}

static inline void check_truncation(decode_fn fn, const uint8_t *vec, size_t len,
				    size_t out_size)
{
	check_truncation_narrow(fn, vec, len, out_size, SIZE_MAX);
}

#endif /* DECODE_UTIL_H_ */
