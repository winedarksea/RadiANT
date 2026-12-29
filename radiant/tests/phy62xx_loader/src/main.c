/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The PHY62xx RAM loader's stage 2 (port/phy62xx/loader/stage2_core.h). The test
 * is the line, the clock and the RAM. What counts most: whatever arrives, it ends
 * in the image or in a reset, because only a person can reset the board else.
 */

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "stage2_core.h"

#define WINDOW 0x1ffff980u
#define BYTE_T 347u /* ticks of 1/4 us, at 115200 */
#define SECOND 4000000u

static uint8_t jt[S2_JT_SIZE], image[WINDOW - S2_IMAGE_START];

/* What the host sends: bytes, each with the time it arrives. */
static uint8_t line[100000];
static uint32_t at[100000];
static uint32_t n_line, n_read, line_end;
static bool noise; /* a byte at every read of the line, for ever */

static uint32_t now, start_at, fed, fed_at, longest;
static char said[4000];
static jmp_buf done;
enum { RESET = 1, STARTED };

static int s2_getc(void)
{
	if (noise) {
		return rand() & 0xFF;
	}
	if (n_read < n_line && (int32_t)(now - at[n_read]) >= 0) {
		return line[n_read++];
	}
	return -1;
}

static void s2_puts(const char *s)
{
	zassert_true(strlen(said) + strlen(s) < sizeof(said));
	strcat(said, s);
	now += (uint32_t)strlen(s) * BYTE_T;
}

/* 24 bits, as TIM3, and it wraps in every test. */
static uint32_t s2_ticks(void)
{
	now += 8u;
	zassert_true(now - start_at < 60u * SECOND, "it goes on for ever");
	return now & 0xFFFFFFu;
}

static void s2_feed(void)
{
	fed++;
	longest = MAX(longest, now - fed_at);
	fed_at = now;
}

static uint8_t *s2_ram(uint32_t addr)
{
	if (addr < S2_IMAGE_START) {
		zassert_true(addr >= S2_JT_START && addr <= S2_JT_START + S2_JT_SIZE);
		return &jt[addr - S2_JT_START];
	}
	zassert_true(addr <= WINDOW);
	return &image[addr - S2_IMAGE_START];
}

static uint32_t s2_window(void)
{
	return WINDOW;
}

static void s2_reset(void)
{
	longjmp(done, RESET);
}

static void s2_start(void)
{
	longjmp(done, STARTED);
}

static int run(void)
{
	int how = setjmp(done);

	if (how == 0) {
		s2_run();
	}
	return how;
}

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(jt, 0xEE, sizeof(jt));
	memset(image, 0xEE, sizeof(image));
	n_line = n_read = 0u;
	noise = false;
	said[0] = '\0';
	now = start_at = fed_at = 0xFFFF0000u;
	line_end = now + 1000u;
	fed = longest = 0u;
	srand(1);
}

ZTEST_SUITE(phy62xx_loader, NULL, NULL, before, NULL, NULL);

/* ── The host ─────────────────────────────────────────────────────────── */

static void byte(uint8_t b)
{
	zassert_true(n_line < ARRAY_SIZE(line));
	line[n_line] = b;
	line_end += BYTE_T;
	at[n_line++] = line_end;
}

static void pause(uint32_t ticks)
{
	line_end += ticks;
}

static void put(const void *p, uint32_t n)
{
	for (uint32_t i = 0u; i < n; i++) {
		byte(((const uint8_t *)p)[i]);
	}
}

/* `from` is where the frame begins in line[]: a test may spoil it. */
static uint32_t frame(uint32_t op, uint32_t addr, const void *p, uint32_t n)
{
	uint32_t from = n_line;
	uint32_t head[3] = {op, addr, n};
	uint32_t crc;

	put(head, sizeof(head));
	put(p, n);
	crc = ~s2_crc(0xFFFFFFFFu, &line[from], n_line - from);
	put(&crc, sizeof(crc));
	pause(SECOND / 20u); /* the answer, and the host's time to read it */
	return from;
}

static uint8_t want_jt[S2_JT_SIZE], want[3000];

static void go(uint32_t len)
{
	uint32_t crc = s2_crc(0xFFFFFFFFu, want_jt, sizeof(want_jt));

	crc = ~s2_crc(crc, want, len);
	(void)frame(S2_OP_GO, len, &crc, sizeof(crc));
}

static void make_image(void)
{
	for (uint32_t i = 0u; i < sizeof(want_jt); i++) {
		want_jt[i] = (uint8_t)rand();
	}
	for (uint32_t i = 0u; i < sizeof(want); i++) {
		want[i] = (uint8_t)rand();
	}
}

/* Every frame of it but `without`, counted from 0. */
static void send_image(int without)
{
	int k = 0;

	for (uint32_t i = 0u; i < sizeof(want_jt); i += S2_DATA_MAX) {
		if (k++ != without) {
			(void)frame(S2_OP_STORE, S2_JT_START + i, &want_jt[i], S2_DATA_MAX);
		}
	}
	for (uint32_t i = 0u; i < sizeof(want); i += S2_DATA_MAX) {
		if (k++ != without) {
			(void)frame(S2_OP_STORE, S2_IMAGE_START + i, &want[i],
				    MIN(S2_DATA_MAX, sizeof(want) - i));
		}
	}
}

static unsigned int times(const char *what)
{
	unsigned int n = 0u;

	for (const char *p = said; (p = strstr(p, what)) != NULL; p++) {
		n++;
	}
	return n;
}

static bool untouched(void)
{
	for (uint32_t i = 0u; i < sizeof(image); i++) {
		if (image[i] != 0xEEu || jt[i % sizeof(jt)] != 0xEEu) {
			return false;
		}
	}
	return true;
}

static uint32_t lived(void)
{
	return now - start_at;
}

/* ── Loading ──────────────────────────────────────────────────────────── */

ZTEST(phy62xx_loader, test_loads_and_starts)
{
	make_image();
	send_image(-1);
	go(sizeof(want));
	zassert_equal(run(), STARTED);
	zassert_str_equal(said, "\r\ns2 ready 2\r\nok\r\nok\r\nok\r\nok\r\nok\r\nok\r\nok\r\nok\r\ngo\r\n");
	zassert_mem_equal(jt, want_jt, sizeof(jt));
	zassert_mem_equal(image, want, sizeof(want));
	zassert_equal(image[sizeof(want)], 0xEE);
	zassert_equal(fed, 9u, "the image starts with the watchdog just fed");
}

/* tools/test_phy62xx_ramload.py has the same bytes, made by ramload.py. */
ZTEST(phy62xx_loader, test_golden_frames)
{
	static const uint8_t store[] = {0x53, 0x32, 0x46, 0x53, 0x38, 0x18, 0xff, 0x1f,
					8,    0,    0,    0,    1,    2,    3,    4,
					5,    6,    7,    8,    0xfb, 0xce, 0xb7, 0x60};
	static const uint8_t start[] = {0x53, 0x32, 0x46, 0x47, 8,    0,    0,    0,    4,    0,
					0,    0,    0xee, 0x89, 0x56, 0x82, 0xe9, 0x7a, 0xdb, 0xa5};

	memset(jt, 0, sizeof(jt));
	put(store, sizeof(store));
	pause(SECOND / 20u);
	put(start, sizeof(start));
	zassert_equal(run(), STARTED);
	zassert_mem_equal(image, &store[12], 8u);
}

ZTEST(phy62xx_loader, test_a_spoiled_frame_writes_nothing)
{
	/* Any one byte wrong: the operation, the address, the length, the data
	 * or the CRC. Then the right one is taken. */
	make_image();
	for (uint32_t i = 0u; i < S2_HEAD + 64u + 4u; i++) {
		uint32_t from;

		before(NULL);
		from = frame(S2_OP_STORE, S2_IMAGE_START, want, 64u);
		line[from + i] ^= 0x10u;
		pause(SECOND / 5u);
		n_read = 0u;
		zassert_equal(run(), RESET);
		zassert_true(untouched(), "byte %u", i);
		zassert_equal(times("bad"), 1u, "byte %u", i);
		zassert_equal(fed, 0u);
	}
	before(NULL);
	line[frame(S2_OP_STORE, S2_IMAGE_START, want, 64u) + 20u] ^= 1u;
	pause(SECOND / 5u);
	(void)frame(S2_OP_STORE, S2_IMAGE_START, want, 64u);
	zassert_equal(run(), RESET);
	zassert_equal(times("bad"), 1u);
	zassert_equal(times("ok"), 1u);
	zassert_mem_equal(image, want, 64u);
}

/* The bytes behind a loss were once read as commands, and a 'G' among them
 * started half an image. */
ZTEST(phy62xx_loader, test_what_is_left_of_a_frame_is_no_command)
{
	uint8_t g[S2_DATA_MAX];

	make_image();
	send_image(-1);
	memset(g, 'G', sizeof(g));
	(void)frame(S2_OP_STORE, S2_IMAGE_START + 512u, g, sizeof(g));
	/* One byte less, and one more, on the line. */
	memmove(&line[n_line - 400u], &line[n_line - 399u], 399u);
	n_line--;
	pause(SECOND / 5u);
	(void)frame(S2_OP_STORE, S2_IMAGE_START + 512u, g, sizeof(g));
	byte('G');
	pause(SECOND / 5u);
	zassert_equal(run(), RESET);
	zassert_equal(times("bad"), 2u);
	zassert_equal(times("go"), 0u);
	zassert_mem_equal(&image[512], g, sizeof(g), "the second was whole");
}

ZTEST(phy62xx_loader, test_only_the_whole_image_starts)
{
	make_image();
	/* Each frame missing in turn. */
	for (int k = 0; k < 8; k++) {
		before(NULL);
		send_image(k);
		go(sizeof(want));
		zassert_equal(run(), RESET, "without frame %d", k);
		zassert_equal(times("bad"), 1u);
	}
	/* A length that is not the image's. */
	before(NULL);
	send_image(-1);
	go(sizeof(want));
	line[n_line - 16u]++;
	zassert_equal(run(), RESET);
	/* The start alone, over what is in the RAM. */
	before(NULL);
	go(sizeof(want));
	zassert_equal(run(), RESET);
}

ZTEST(phy62xx_loader, test_a_start_with_a_wrong_length)
{
	static const uint32_t lens[] = {0u, 7u, WINDOW - S2_IMAGE_START + 1u, 0xFFFFFFFFu};
	uint32_t crc = 0u;

	ARRAY_FOR_EACH(lens, i) {
		before(NULL);
		(void)frame(S2_OP_GO, lens[i], &crc, 4u);
		zassert_equal(run(), RESET);
		zassert_equal(times("bad"), 1u);
	}
	before(NULL);
	(void)frame(S2_OP_GO, 8u, &crc, 3u);
	(void)run();
	zassert_equal(times("bad"), 1u);
}

ZTEST(phy62xx_loader, test_where_an_image_may_be)
{
	static const struct {
		uint32_t addr, len;
		bool ok;
	} t[] = {
		{S2_JT_START, 512u, true},
		{S2_JT_START + 512u, 512u, true},
		{S2_JT_START + 513u, 512u, false}, /* into the ROM's configuration */
		{S2_JT_START - 4u, 8u, false},
		{S2_JT_START + 0x800u, 4u, false}, /* the ROM's data */
		{S2_IMAGE_START - 4u, 8u, false},
		{S2_IMAGE_START, 4u, true},
		{WINDOW - 512u, 512u, true},
		{WINDOW - 511u, 512u, false}, /* into this code */
		{WINDOW, 4u, false},
		{0x1fffffe0u, 32u, false}, /* its stack */
		{0xFFFFFFFCu, 8u, false},
		{0u, 4u, false},
	};
	static const uint8_t data[512];

	ARRAY_FOR_EACH(t, i) {
		before(NULL);
		(void)frame(S2_OP_STORE, t[i].addr, data, t[i].len);
		zassert_equal(run(), RESET);
		zassert_equal(times("ok"), t[i].ok ? 1u : 0u, "%08x", t[i].addr);
		zassert_equal(times("bad"), t[i].ok ? 0u : 1u, "%08x", t[i].addr);
		zassert_equal(untouched(), !t[i].ok);
	}
}

/* ── It always ends ───────────────────────────────────────────────────── */

ZTEST(phy62xx_loader, test_silence_resets)
{
	zassert_equal(run(), RESET);
	zassert_within(lived(), S2_LIFE, SECOND / 10u);
	zassert_equal(fed, 0u);
	zassert_str_equal(said, "\r\ns2 ready 2\r\ns2 reset\r\n");
}

ZTEST(phy62xx_loader, test_noise_resets)
{
	noise = true;
	zassert_equal(run(), RESET);
	zassert_within(lived(), S2_LIFE, SECOND / 10u);
	zassert_equal(fed, 0u, "noise kept the watchdog quiet");
	zassert_true(untouched());
}

/* A question every now and then, as ramload.py's to an image that hangs. */
ZTEST(phy62xx_loader, test_a_trickle_resets)
{
	for (int i = 0; i < 100; i++) {
		put("\rq\r", 3u);
		pause(SECOND / 12u);
	}
	zassert_equal(run(), RESET);
	zassert_within(lived(), S2_LIFE, SECOND / 10u);
	zassert_equal(fed, 0u);
}

ZTEST(phy62xx_loader, test_a_load_that_stops_resets)
{
	make_image();
	send_image(-1);
	n_line -= 300u; /* in the middle of the last frame */
	zassert_equal(run(), RESET);
	zassert_equal(fed, 7u);
	zassert_within(now - fed_at, S2_LIFE, SECOND / 10u);
}

ZTEST(phy62xx_loader, test_a_long_load_goes_on)
{
	make_image();
	for (int i = 0; i < 20; i++) {
		send_image(-1);
	}
	go(sizeof(want));
	zassert_equal(run(), STARTED);
	zassert_true(lived() > 10u * SECOND, "longer than the clock's 24 bits");
	zassert_true(longest < SECOND / 5u, "the watchdog has 2 s");
}
