/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a dongle keeps of a crash and says at its next start: app_restart.c with
 * a reset that jumps back into the test. RAM kept through a real reset, and an
 * assert in a zero-latency interrupt, are for a board.
 */
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/ztest.h>

static void *back[5];

static FUNC_NORETURN void fake_reboot(int type)
{
	ARG_UNUSED(type);
	__builtin_longjmp(back, 1);
}

#define sys_reboot(type) fake_reboot(type)
#include "../../../../common/app_restart.c"

BUILD_ASSERT(!IS_ENABLED(CONFIG_APP_RESTART_WATCHDOG), "nothing on a dongle feeds it");

static char text[160];

static __noinline void crash_by(void (*how)(void))
{
	ending = false; /* a new run */
	if (__builtin_setjmp(back) == 0) {
		how();
		zassert_unreachable("no reset");
	}
	irq_unlock(0);
}

static void by_panic(void) { k_panic(); }
static void by_mpsl(void) { radiant_radio_nrf_mpsl_assert_end("69", 108u); }
static void by_sdc(void) { bt_ctlr_assert_handle("72", 1234u); }

static void by_mpsl_while_ending(void)
{
	ending = true;
	by_mpsl();
}

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(&record, 0xA5, sizeof(record)); /* power-up noise */
}

ZTEST(crash, test_no_crash_says_nothing)
{
	zassert_false(app_restart_begin());
	strcpy(text, "untouched");
	zassert_false(app_restart_fault_text(text, sizeof(text)));
	zassert_str_equal(text, "untouched");
}

ZTEST(crash, test_a_panic_is_told_at_the_next_start_only)
{
	char who[16];

	k_thread_name_set(NULL, ""); /* ztest turns names on; a dongle has none */
	crash_by(by_panic);
	zassert_true(app_restart_begin());
	zassert_true(app_restart_fault_text(text, sizeof(text)));
	zassert_not_null(strstr(text, "1 crashes, 0 hangs\nlast: kernel panic (4) in 0x"), "%s", text);
	/* its address */
	(void)snprintf(who, sizeof(who), "0x%08x", (unsigned int)(uintptr_t)k_current_get());
	zassert_str_equal(record.thread, who);

	zassert_false(app_restart_begin());
	zassert_false(app_restart_fault_text(text, sizeof(text)));
}

ZTEST(crash, test_the_radio_libraries_asserts_keep_their_site)
{
	crash_by(by_mpsl);
	zassert_true(app_restart_begin());
	(void)app_restart_fault_text(text, sizeof(text));
	zassert_not_null(strstr(text, "last: assert in MPSL 69:108"), "%s", text);
	zassert_is_null(strstr(text, "after"), "a dongle does not keep the time");
	crash_by(by_sdc);
	zassert_true(app_restart_begin());
	(void)app_restart_fault_text(text, sizeof(text));
	zassert_not_null(strstr(text, "2 crashes, 0 hangs\nlast: assert in SDC 72:1234"), "%s",
			 text);
}

/* A second fault, while the first is written to the log, does not replace it. */
ZTEST(crash, test_the_first_fault_is_the_one_kept)
{
	crash_by(by_sdc);
	crash_by(by_mpsl_while_ending);
	zassert_true(app_restart_begin());
	zassert_str_equal(record.thread, "SDC 72:1234");
}

/* The bootloader, or another image, used that RAM. */
ZTEST(crash, test_an_overwritten_record_says_nothing)
{
	crash_by(by_mpsl);
	record.thread[0] ^= 1;
	zassert_false(app_restart_begin());
	zassert_false(app_restart_fault_text(text, sizeof(text)));
}

ZTEST_SUITE(crash, NULL, NULL, before, NULL, NULL);
