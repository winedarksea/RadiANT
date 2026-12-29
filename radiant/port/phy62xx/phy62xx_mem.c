/* SPDX-License-Identifier: Apache-2.0 */
/* memmove(): the ROM has memcpy(), memset() and memcmp(), not this one. */

#include <stddef.h>
#include <stdint.h>

void *memmove(void *to, const void *from, size_t n)
{
	uint8_t *d = to;
	const uint8_t *s = from;

	if ((uintptr_t)d - (uintptr_t)s >= n) {
		while (n-- != 0u) {
			*d++ = *s++;
		}
	} else {
		while (n-- != 0u) {
			d[n] = s[n];
		}
	}
	return to;
}
