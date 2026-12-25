/* SPDX-License-Identifier: Apache-2.0 */
/* The small printf of radiant_port_fmt.h, from the PHY62xx port's console. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_port_fmt.h>

static void put_num(void (*put)(char c), uint32_t v, bool neg, unsigned int base, bool upper,
		    int width, char pad)
{
	const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
	char b[12];
	int n = 0;

	do {
		b[n++] = dig[v % base];
		v /= base;
	} while (v != 0u);
	if (neg) {
		if (pad == '0') {
			put('-');
		} else {
			b[n++] = '-';
		}
		width -= pad == '0' ? 1 : 0;
	}
	while (width-- > n) {
		put(pad);
	}
	while (n > 0) {
		put(b[--n]);
	}
}

void radiant_port_vfmt(void (*put)(char c), const char *fmt, va_list ap)
{
	for (; *fmt != '\0'; fmt++) {
		int width = 0;
		char pad = ' ';

		if (*fmt != '%') {
			put(*fmt);
			continue;
		}
		fmt++;
		if (*fmt == '0') {
			pad = '0';
			fmt++;
		}
		while (*fmt >= '0' && *fmt <= '9') {
			width = width * 10 + (*fmt++ - '0');
		}
		while (*fmt == 'l' || *fmt == 'z' || *fmt == 'h') {
			fmt++;
		}
		switch (*fmt) {
		case 'd': {
			int32_t v = va_arg(ap, int32_t);

			put_num(put, v < 0 ? 0u - (uint32_t)v : (uint32_t)v, v < 0, 10u, false,
				width, pad);
			break;
		}
		case 'u':
			put_num(put, va_arg(ap, uint32_t), false, 10u, false, width, pad);
			break;
		case 'x':
		case 'X':
			put_num(put, va_arg(ap, uint32_t), false, 16u, *fmt == 'X', width, pad);
			break;
		case 's': {
			const char *s = va_arg(ap, const char *);

			for (s = s != NULL ? s : "(null)"; *s != '\0'; s++) {
				put(*s);
			}
			break;
		}
		case 'c':
			put((char)va_arg(ap, int));
			break;
		case '%':
			put('%');
			break;
		case '\0':
			return;
		default:
			put('?');
			break;
		}
	}
}
