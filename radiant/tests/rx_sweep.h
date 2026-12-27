/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The input of the receive sweeps: a fixed pseudo-random sequence, so a
 * failure repeats. Build with ASan and UBSan (twister --enable-asan
 * --enable-ubsan) to have an access past the frame reported.
 */
#ifndef RX_SWEEP_H_
#define RX_SWEEP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

/* 24 random bits: a shift by 24 or more leaves nothing. */
static inline uint32_t sweep_rnd(uint32_t *s)
{
	*s = *s * 1664525u + 1013904223u;
	return *s >> 8;
}

/* `n` bytes as a hostile sender would choose them: a quarter 0x00 or 0xFF,
 * the values fields treat as "not given". */
static inline void sweep_bytes(uint32_t *s, uint8_t *b, size_t n)
{
	for (size_t i = 0u; i < n; i++) {
		uint32_t r = sweep_rnd(s);

		b[i] = (r & 0x700u) == 0u ? 0x00u : (r & 0x700u) == 0x100u ? 0xFFu : (uint8_t)r;
	}
}

/* A page body: three in four carry a page of `pages`, the rest any page. */
static inline void sweep_body(uint32_t *s, const uint8_t *pages, size_t n, uint8_t body[8])
{
	uint32_t r = sweep_rnd(s);

	sweep_bytes(s, &body[1], 7u);
	body[0] = (r & 3u) == 0u ? (uint8_t)(r >> 2) : pages[(r >> 2) % n];
}

/*
 * What a sweep reached. Random input is mostly refused at the first check, so
 * a sweep counts what each decoder took and ends in sweep_reached(): one that
 * no longer gets past a header fails instead of passing on nothing.
 *
 * A name is counted from its first mention, taken or not, so mention it every
 * round: then one that is never taken is there with 0.
 */
static struct {
	const char *what;
	unsigned int sub; /* the page, flag, command ... of `what` */
	unsigned int n;
} sweep_counts[96];
static size_t sweep_ncounts;
static uint32_t sweep_round;
static bool sweep_on;

/* Round `i` begins; a test that fails in it says so (sweep_after()). */
static inline void sweep_at(uint32_t i)
{
	sweep_round = i;
	sweep_on = true;
}

static inline bool sweep_took(const char *what, unsigned int sub, bool took)
{
	size_t i = 0u;

	while (i < sweep_ncounts &&
	       (sweep_counts[i].sub != sub || strcmp(sweep_counts[i].what, what) != 0)) {
		i++;
	}
	zassert_true(i < ARRAY_SIZE(sweep_counts), "no room to count %s", what);
	if (i == sweep_ncounts) {
		sweep_counts[i].what = what;
		sweep_counts[i].sub = sub;
		sweep_counts[i].n = 0u;
		sweep_ncounts++;
	}
	sweep_counts[i].n += took ? 1u : 0u;
	return took;
}

/* The end of a sweep: a later failure is not a round's. */
static inline void sweep_end(void)
{
	sweep_on = false;
	sweep_ncounts = 0u;
}

/* The same, and everything counted was taken `min` times or more. */
static inline void sweep_reached(unsigned int min)
{
	size_t n = sweep_ncounts;

	sweep_end();
	zassert_true(n != 0u, "nothing was counted");
	for (size_t i = 0u; i < n; i++) {
		TC_PRINT("sweep: %s %u: %u\n", sweep_counts[i].what, sweep_counts[i].sub,
			 sweep_counts[i].n);
	}
	for (size_t i = 0u; i < n; i++) {
		zassert_true(sweep_counts[i].n >= min, "%s %u taken %u times, not %u",
			     sweep_counts[i].what, sweep_counts[i].sub, sweep_counts[i].n, min);
	}
}

/* `n` bytes in hex, for a failure's message. */
static inline const char *sweep_hex(const uint8_t *b, size_t n)
{
	static char s[2u * 64u + 1u];

	(void)bin2hex(b, MIN(n, 64u), s, sizeof(s));
	return s;
}

static void sweep_after(const struct ztest_unit_test *test, void *data)
{
	ARG_UNUSED(data);
	if (sweep_on) {
		TC_PRINT("%s stopped in round %u of its sweep\n", test->name, sweep_round);
	}
	sweep_end();
}
ZTEST_RULE(rx_sweep, NULL, sweep_after);

#endif /* RX_SWEEP_H_ */
