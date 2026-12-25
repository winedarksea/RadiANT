/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_mem.c - memcpy() and memset() that run from SRAM.
 *
 * The C library's are in flash, where they were a quarter of the time between
 * a request and its answer (README.md, "The radio"). These take the library's
 * place by being linked first.
 */

#include <stddef.h>
#include <stdint.h>

/* The compiler must not turn the loops below into calls to themselves. */
#define FAST                                                                                       \
	__attribute__((noinline, used, section(".highcode.ch572"),                                 \
		       optimize("no-tree-loop-distribute-patterns")))

typedef uint32_t __attribute__((may_alias)) word_t;

FAST void *memcpy(void *restrict to, const void *restrict from, size_t n)
{
	uint8_t *d = to;
	const uint8_t *s = from;

	if ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0u) {
		for (; n >= 4u; n -= 4u, d += 4, s += 4) {
			*(word_t *)d = *(const word_t *)s;
		}
	}
	while (n-- > 0u) {
		*d++ = *s++;
	}
	return to;
}

FAST void *memset(void *to, int v, size_t n)
{
	uint8_t *d = to;

	if (((uintptr_t)d & 3u) == 0u) {
		for (; n >= 4u; n -= 4u, d += 4) {
			*(word_t *)d = (uint8_t)v * 0x01010101u;
		}
	}
	while (n-- > 0u) {
		*d++ = (uint8_t)v;
	}
	return to;
}
