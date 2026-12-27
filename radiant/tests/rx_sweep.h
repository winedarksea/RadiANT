/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The input of the receive sweeps: a fixed pseudo-random sequence, so a
 * failure repeats. Build with ASan and UBSan (twister --enable-asan
 * --enable-ubsan) to have an access past the frame reported.
 */
#ifndef RX_SWEEP_H_
#define RX_SWEEP_H_

#include <stddef.h>
#include <stdint.h>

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

#endif /* RX_SWEEP_H_ */
