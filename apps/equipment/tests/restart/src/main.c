/* SPDX-License-Identifier: Apache-2.0 */
/* The kernel-free half of the restart after a crash (restart_record.h). */
#include <string.h>

#include <zephyr/ztest.h>
#include <zephyr/fatal.h>

#include "restart_record.h"

static struct restart_record r;
static char text[256];

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(&r, 0xA5, sizeof(r)); /* power-up noise */
}

static const char *say(void)
{
	(void)restart_record_text(&r, text, sizeof(text));
	return text;
}

static void crash(void)
{
	restart_record_fatal(&r, K_ERR_STACK_CHK_FAIL, 0x1234, 0x5678, "sysworkq", 7);
}

ZTEST(restart, test_a_cold_start_is_no_fault)
{
	zassert_false(restart_record_boot(&r, RESTART_NONE, RESTART_ON_BT, 99));
	zassert_equal(restart_record_delay_ms(&r), 0);
	zassert_str_equal(say(), "restarts since power-up: 0 crashes, 0 hangs");
}

ZTEST(restart, test_a_fatal_error_is_told_once)
{
	crash();
	zassert_true(restart_record_boot(&r, RESTART_NONE, 0, 0));
	zassert_str_equal(say(), "restarts since power-up: 1 crashes, 0 hangs\n"
			  "last: stack overflow (2) in sysworkq, pc 0x00001234 lr 0x00005678, "
			  "after 7 s");
	/* a restart by command after it: no fault, the last one still shown */
	zassert_false(restart_record_boot(&r, RESTART_NONE, 0, 0));
	zassert_equal(r.fatal, 1);
	zassert_not_null(strstr(say(), "stack overflow"));
}

/* The handler hung while it wrote the log and the watchdog ended it: one
 * crash, not a hang. */
ZTEST(restart, test_the_handlers_record_wins_over_the_reset_cause)
{
	crash();
	zassert_true(restart_record_boot(&r, RESTART_HANG, RESTART_ON_WORKQ, 3));
	zassert_equal(r.fatal, 1);
	zassert_equal(r.hang, 0);
	zassert_equal(r.kind, RESTART_FATAL);
}

ZTEST(restart, test_a_hang_names_who_did_not_answer)
{
	zassert_true(restart_record_boot(&r, RESTART_HANG, RESTART_ON_WORKQ | RESTART_ON_RADIO,
					 65));
	zassert_str_equal(say(), "restarts since power-up: 0 crashes, 1 hangs\n"
			  "last: hang after 65 s, no answer from: [system work queue] [radio]");
	zassert_true(restart_record_boot(&r, RESTART_HANG, 0, 8));
	zassert_str_equal(say(), "restarts since power-up: 0 crashes, 2 hangs\n"
			  "last: hang of the app thread, after 8 s");
	zassert_true(restart_record_boot(&r, RESTART_LOCKUP, 0, 8));
	zassert_equal(r.fatal, 1);
	zassert_not_null(strstr(say(), "lockup"));
}

/* MPSL or the SoftDevice Controller: the site, no address. */
ZTEST(restart, test_an_assert_names_its_file_and_line)
{
	restart_record_fatal(&r, RESTART_REASON_ASSERT, 0, 0, "MPSL 69:108", 41);
	zassert_true(restart_record_boot(&r, RESTART_NONE, 0, 0));
	zassert_str_equal(say(), "restarts since power-up: 1 crashes, 0 hangs\n"
			  "last: assert in MPSL 69:108, after 41 s");
}

/* A dongle does not keep the time of a lockup: none is claimed. */
ZTEST(restart, test_a_lockup_at_an_unknown_time)
{
	zassert_true(restart_record_boot(&r, RESTART_LOCKUP, 0, 0));
	zassert_str_equal(say(), "restarts since power-up: 1 crashes, 0 hangs\n"
			  "last: CPU lockup (a fault in a fault)");
}

/* RAM lost or overwritten, but the reset cause says watchdog: still a fault,
 * so the retained session is not used. */
ZTEST(restart, test_a_hang_with_the_record_lost_is_a_fault)
{
	crash();
	r.lr ^= 1u;
	zassert_true(restart_record_boot(&r, RESTART_HANG, 0, 0));
	zassert_equal(r.fatal, 0);
	zassert_equal(r.hang, 1);
}

ZTEST(restart, test_a_crash_loop_waits_longer_each_time)
{
	static const uint32_t want[] = { 0, 0, 5000, 10000, 20000, 40000, 60000, 60000 };

	for (size_t i = 0; i < ARRAY_SIZE(want); i++) {
		crash();
		zassert_true(restart_record_boot(&r, RESTART_NONE, 0, 0));
		zassert_equal(restart_record_delay_ms(&r), want[i], "crash %u", (unsigned int)i);
	}
	for (int i = 0; i < 300; i++) {
		crash();
		(void)restart_record_boot(&r, RESTART_NONE, 0, 0);
	}
	zassert_equal(restart_record_delay_ms(&r), 60000, "the streak does not wrap");
	zassert_equal(r.fatal, 308);
	/* it ran: the next one is a first one, the count goes on */
	restart_record_steady(&r);
	crash();
	(void)restart_record_boot(&r, RESTART_NONE, 0, 0);
	zassert_equal(restart_record_delay_ms(&r), 0);
	zassert_equal(r.fatal, 309);
}

ZTEST(restart, test_the_thread_name_is_bounded)
{
	restart_record_fatal(&r, K_ERR_KERNEL_PANIC, 0, 0, "a name\x01 far longer than it holds", 0);
	zassert_mem_equal(r.thread, "a name? far lon", 16);
	restart_record_fatal(&r, 77, 0, 0, NULL, 0);
	zassert_not_null(strstr(say(), "fault (77) in ?"));
}

ZTEST(restart, test_a_short_buffer_is_not_overrun)
{
	char small[60];

	(void)restart_record_boot(&r, RESTART_HANG, RESTART_ON_ALL, 1);
	for (size_t len = 1; len < sizeof(small); len++) {
		memset(small, 'x', sizeof(small));
		(void)restart_record_text(&r, small, len);
		zassert_equal(small[len], 'x');
		zassert_true(strlen(small) < len);
	}
}

/* ── The watchdog ───────────────────────────────────────────────────────── */

ZTEST(restart, test_fed_only_when_every_queue_answered)
{
	struct restart_watch w;

	restart_watch_init(&w, 100);
	zassert_equal(restart_watch_step(&w, 100, 0, false, false), RESTART_DO_ASK);
	zassert_equal(restart_watch_step(&w, 120, RESTART_ON_WORKQ, false, false), 0);
	zassert_equal(restart_watch_step(&w, 9000, RESTART_ON_BT, false, false), 0, "never fed");
	zassert_equal(restart_watch_step(&w, 9020, 0, false, false),
		      RESTART_DO_FEED | RESTART_DO_ASK);
	zassert_equal(restart_watch_step(&w, 9040, 0, false, false), RESTART_DO_FEED);
	zassert_equal(restart_watch_step(&w, 9060, 0, false, false), 0, "once a round");
	zassert_equal(restart_watch_step(&w, 11020, 0, false, false), RESTART_DO_ASK);
}

ZTEST(restart, test_a_silent_radio_is_not_fed)
{
	struct restart_watch w;
	int64_t now = 0;
	int64_t fed = 0;
	uint32_t todo;

	restart_watch_init(&w, now);
	/* standby: a slot in 250 ms */
	for (; now < 50000; now += 250) {
		todo = restart_watch_step(&w, now, 0, true, true);
		zassert_equal(todo & RESTART_DO_SILENT, 0);
		fed = (todo & RESTART_DO_FEED) != 0u ? now : fed;
		zassert_true(now - fed <= RESTART_ROUND_MS + 250);
	}
	/* then nothing: the last feed comes before 20 s */
	for (; now < 100000; now += 20) {
		todo = restart_watch_step(&w, now, 0, true, false);
		fed = (todo & RESTART_DO_FEED) != 0u ? now : fed;
	}
	zassert_true(fed < 50000 + RESTART_RADIO_MS, "%lld", (long long)fed);
	zassert_true(restart_watch_step(&w, now, 0, true, false) & RESTART_DO_SILENT);
	/* one event is enough again */
	zassert_true(restart_watch_step(&w, now, 0, true, true) & RESTART_DO_FEED);
}

ZTEST(restart, test_steady_once_after_a_minute)
{
	struct restart_watch w;
	int n = 0;

	restart_watch_init(&w, 5000);
	for (int64_t now = 5000; now < 200000; now += 20) {
		if ((restart_watch_step(&w, now, 0, false, false) & RESTART_DO_STEADY) != 0u) {
			zassert_equal(now, 5000 + RESTART_STEADY_MS);
			n++;
		}
	}
	zassert_equal(n, 1);
}

ZTEST_SUITE(restart, NULL, NULL, before, NULL, NULL);
