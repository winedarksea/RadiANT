/* SPDX-License-Identifier: Apache-2.0 */
/*
 * stage2_core.h - the RAM loader's protocol (loader/README.md), without the
 * chip: stage2.c runs it on a PHY62xx, radiant/tests/phy62xx_loader on a PC.
 *
 * Provenance: clean-room, ours.
 *
 * Every command is one frame, little-endian:
 *
 *   op32  addr32  len32  <len bytes, at most S2_DATA_MAX>  crc32 of all before
 *
 *   S2_OP_STORE  the bytes go to addr
 *   S2_OP_GO     addr is the image's length from IMAGE_START, the 4 bytes are
 *                the CRC-32 of the jump table and then the image, as they must
 *                now be in RAM
 *
 * The answers: "ok", "go" (then the image runs), or "bad" once the line has
 * been silent for S2_GAP. A frame is kept on the stack until its CRC is right,
 * so noise, or a frame that lost a byte, writes nothing and starts nothing.
 *
 * Nobody can press a button when this hangs. So it runs for S2_LIFE from one
 * right frame to the next, whatever else arrives, and then resets the chip into
 * the image in flash. The watchdog, fed only by a right frame, does the same if
 * this code itself is stuck.
 */

#ifndef STAGE2_CORE_H_
#define STAGE2_CORE_H_

#include <stdbool.h>
#include <stdint.h>

#define S2_OP_STORE 0x53463253u /* "S2FS" */
#define S2_OP_GO    0x47463253u /* "S2FG" */
#define S2_DATA_MAX 512u
#define S2_HEAD     12u

/* Of the 4 MHz clock, which has 24 bits. */
#define S2_GAP  400000u  /* 0.1 s of silence ends a frame */
#define S2_LIFE 6000000u /* 1.5 s; the watchdog's time is about 2 s */

/* What an image may fill: the jump table, and from its start to the window.
 * Between them is the ROM's own data. */
#define S2_JT_START    0x1fff0000u
#define S2_JT_SIZE     0x400u
#define S2_IMAGE_START 0x1fff1838u

/* The chip's, or the test's. */
static int s2_getc(void); /* -1: none */
static void s2_puts(const char *s);
static uint32_t s2_ticks(void);
static void s2_feed(void);
static uint8_t *s2_ram(uint32_t addr);
static uint32_t s2_window(void);                       /* this code: the image ends below */
__attribute__((noreturn)) static void s2_reset(void);  /* into the image in flash */
__attribute__((noreturn)) static void s2_start(void);  /* the image, at S2_IMAGE_START */

struct s2_frame {
	uint32_t op, addr, len;
	uint8_t data[S2_DATA_MAX + 4u];
};

static uint32_t s2_since(uint32_t t)
{
	return (s2_ticks() - t) & 0xFFFFFFu;
}

static uint32_t s2_crc(uint32_t crc, const uint8_t *p, uint32_t n)
{
	while (n-- != 0u) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
		}
	}
	return crc;
}

/* n bytes, or false at S2_GAP without one. Does not return after S2_LIFE. */
static bool s2_get(uint8_t *p, uint32_t n, uint32_t alive)
{
	while (n-- != 0u) {
		uint32_t t = s2_ticks();
		int c;

		do {
			if (s2_since(alive) > S2_LIFE) {
				s2_puts("s2 reset\r\n");
				s2_reset();
			}
			c = s2_getc();
			if (c < 0 && s2_since(t) > S2_GAP) {
				return false;
			}
		} while (c < 0);
		*p++ = (uint8_t)c;
	}
	return true;
}

/* Does the frame's CRC fit? Over the CRC too, the rest is this constant. */
static bool s2_whole(const struct s2_frame *f)
{
	return s2_crc(0xFFFFFFFFu, (const uint8_t *)f, S2_HEAD + f->len + 4u) == 0xDEBB20E3u;
}

static bool s2_store(const struct s2_frame *f)
{
	uint32_t a = f->addr, n = f->len;
	uint32_t top = a < S2_IMAGE_START ? S2_JT_START + S2_JT_SIZE : s2_window();
	uint8_t *to;

	if (a < S2_JT_START || a > top || n > top - a) {
		return false;
	}
	to = s2_ram(a);
	for (uint32_t i = 0u; i < n; i++) {
		((volatile uint8_t *)to)[i] = f->data[i];
	}
	return true;
}

static bool s2_go(const struct s2_frame *f)
{
	uint32_t crc;

	if (f->len != 4u || f->addr < 8u || f->addr > s2_window() - S2_IMAGE_START) {
		return false;
	}
	crc = s2_crc(0xFFFFFFFFu, s2_ram(S2_JT_START), S2_JT_SIZE);
	crc = ~s2_crc(crc, s2_ram(S2_IMAGE_START), f->addr);
	return crc == ((uint32_t)f->data[0] | (uint32_t)f->data[1] << 8 |
		       (uint32_t)f->data[2] << 16 | (uint32_t)f->data[3] << 24);
}

__attribute__((noreturn)) static void s2_run(void)
{
	struct s2_frame f;
	uint8_t *b = (uint8_t *)&f;
	uint32_t alive = s2_ticks();

	s2_puts("\r\ns2 ready 2\r\n");
	for (;;) {
		bool ok = false;

		if (!s2_get(b, 1u, alive)) {
			continue; /* nothing yet */
		}
		if (s2_get(b + 1, S2_HEAD - 1u, alive) && f.len <= S2_DATA_MAX &&
		    s2_get(f.data, f.len + 4u, alive) && s2_whole(&f)) {
			ok = f.op == S2_OP_STORE ? s2_store(&f)
						 : f.op == S2_OP_GO && s2_go(&f);
		}
		if (!ok) {
			/* The rest of it, whatever it was: none is a frame. */
			while (s2_get(b, 1u, alive)) {
			}
			s2_puts("bad\r\n");
			continue;
		}
		alive = s2_ticks();
		s2_feed();
		if (f.op == S2_OP_GO) {
			s2_puts("go\r\n");
			s2_start();
		}
		s2_puts("ok\r\n");
	}
}

#endif /* STAGE2_CORE_H_ */
