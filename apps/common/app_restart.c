/* SPDX-License-Identifier: Apache-2.0 */
/*
 * app_restart.c - see app_restart.h. The fatal error handler, the watchdog
 * and the RAM kept through a reset; restart_record.c decides.
 *
 * Provenance: this project's own code.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/fatal.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/reboot.h>
#if defined(CONFIG_MPSL)
#include <mpsl/mpsl_work.h>
#endif
#if defined(CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL)
#include <radiant/radiant_radio_nrf_diag.h>
#if defined(CONFIG_APP_RESTART_TEST)
#include <mpsl/mpsl_assert.h>
#endif
#endif

#include "ant_reset_cause.h"
#include "app_restart.h"
#include "restart_record.h"

LOG_MODULE_REGISTER(app_restart, LOG_LEVEL_INF);

BUILD_ASSERT(!IS_ENABLED(CONFIG_RESET_ON_FATAL_ERROR),
	     "CONFIG_RESET_ON_FATAL_ERROR defines the same handler: set it n");

/* Kept through a reset. `live` changes all the time, so it has no check of
 * its own: it is only read after a watchdog reset, and only the marker's low
 * bits are used. */
#define LIVE_MARK 0x4C495600u
static __noinit struct restart_record record;
static __noinit struct {
	atomic_t waiting;        /* LIVE_MARK | RESTART_ON_* */
	uint32_t uptime_s;
} live;

static struct restart_watch watch;
static bool watch_started;
static atomic_t radio_seen;
static atomic_t waiting_until;   /* uptime, ms; 0: not waiting */
static uint32_t reset_cause;
static bool after_fault;
static bool ending;

/* ── The watchdog ───────────────────────────────────────────────────────── */

#if defined(CONFIG_APP_RESTART_WATCHDOG)
static const struct device *const wdt = DEVICE_DT_GET(DT_ALIAS(watchdog0));
static int wdt_channel = -1;

static void feed(void)
{
	if (wdt_channel >= 0) {
		(void)wdt_feed(wdt, wdt_channel);
	}
}

static void wdt_begin(void)
{
	const struct wdt_timeout_cfg cfg = {
		.window = { .min = 0u, .max = CONFIG_APP_RESTART_WATCHDOG_MS },
		.flags = WDT_FLAG_RESET_SOC,
	};
	int rc;

	if (!device_is_ready(wdt)) {
		LOG_ERR("watchdog not ready: a hang will not restart");
		return;
	}
	rc = wdt_install_timeout(wdt, &cfg);
	if (rc >= 0) {
		wdt_channel = rc;
		/* On in sleep: a deadlocked board sleeps. */
		rc = wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG);
	}
	if (rc < 0) {
		wdt_channel = -1;
		LOG_ERR("watchdog refused (%d): a hang will not restart", rc);
		return;
	}
	/* On the nRF52 it may still run from before a software reset. */
	feed();
}
#else
static void feed(void) { }
static void wdt_begin(void) { }
#endif

/* ── A fatal error ──────────────────────────────────────────────────────── */

static FUNC_NORETURN void record_and_reset(uint32_t reason, uint32_t pc, uint32_t lr,
					   const char *who)
{
	if (!ending) {
		ending = true;
		restart_record_fatal(&record, reason, pc, lr, who, k_uptime_get_32() / 1000u);
		feed(); /* the next start gets the whole time */
		LOG_PANIC();
		LOG_ERR("%s: restarting", record.thread);
	}
	/* a fault while the log was written comes straight here */
	sys_reboot(SYS_REBOOT_COLD);
	CODE_UNREACHABLE;
}

void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
	const char *who = k_thread_name_get(k_current_get());
	char addr[11] = "0x";
	uint8_t be[4];
	uint32_t pc = 0u;
	uint32_t lr = 0u;

#if defined(CONFIG_ARM)
	if (esf != NULL) {
		pc = esf->basic.pc;
		lr = esf->basic.lr;
	}
#else
	ARG_UNUSED(esf);
#endif
	if (who == NULL || who[0] == '\0') {
		/* No names in this image: the address, for its map file. */
		sys_put_be32((uint32_t)(uintptr_t)k_current_get(), be);
		(void)bin2hex(be, sizeof(be), &addr[2], sizeof(addr) - 2u);
		who = addr;
	}
	record_and_reset(reason, pc, lr, who);
}

#if defined(CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL) || defined(CONFIG_BT_CTLR_ASSERT_HANDLER)
/* The radio libraries' asserts. Not through k_panic(): they can come from a
 * zero-latency interrupt, where its SVC is a hard fault and the site is lost.
 * For the same reason no kernel call and no log here: the clock's lock may be
 * held by what was interrupted. The next start tells it. */
static FUNC_NORETURN void lib_assert(const char *lib, const char *file, uint32_t line)
{
	char who[sizeof(record.thread)];

	if (!ending) {
		ending = true;
		(void)snprintf(who, sizeof(who), "%s %s:%u", lib, file, (unsigned int)line);
		restart_record_fatal(&record, RESTART_REASON_ASSERT, 0u, 0u, who, live.uptime_s);
		feed();
	}
	sys_reboot(SYS_REBOOT_COLD);
	CODE_UNREACHABLE;
}
#endif

#if defined(CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL)
/* Replaces the gate's weak one, which halts here. */
void radiant_radio_nrf_mpsl_assert_end(const char *file, uint32_t line)
{
	lib_assert("MPSL", file, line);
}
#endif

#if defined(CONFIG_BT_CTLR_ASSERT_HANDLER)
/* The SoftDevice Controller's (nrf/subsys/bluetooth/controller/hci_driver.c). */
void bt_ctlr_assert_handle(char *file, uint32_t line)
{
	lib_assert("SDC", file, line);
}
#endif

/* ── The start ──────────────────────────────────────────────────────────── */

#if defined(CONFIG_APP_RESTART_TEST)
#define BOOTS_MARK 0x424F0000u
static __noinit uint32_t crash_boots;    /* BOOTS_MARK | starts left to crash */
#endif
static void test_once_begin(void);

/* One to three lines. */
static void describe(char *buf, size_t len)
{
	size_t n;

	(void)restart_record_text(&record, buf, len);
	n = strlen(buf);
	(void)snprintf(buf + n, len - n, "\nreset cause 0x%x%s%s%s%s", (unsigned int)reset_cause,
		       (reset_cause & RESET_WATCHDOG) != 0u ? " watchdog" : "",
		       (reset_cause & RESET_CPU_LOCKUP) != 0u ? " lockup" : "",
		       (reset_cause & RESET_SOFTWARE) != 0u ? " software" : "",
		       (reset_cause & RESET_PIN) != 0u ? " pin" : "");
}

bool app_restart_begin(void)
{
	enum restart_kind kind = RESTART_NONE;
	uint32_t on = (uint32_t)atomic_get(&live.waiting);
	char text[256];
	bool fault;

	(void)ant_reset_cause(&reset_cause);
	if ((reset_cause & RESET_WATCHDOG) != 0u) {
		kind = RESTART_HANG;
	} else if ((reset_cause & RESET_CPU_LOCKUP) != 0u) {
		kind = RESTART_LOCKUP;
	}
	on = (on & ~RESTART_ON_ALL) == LIVE_MARK ? (on & RESTART_ON_ALL) : 0u;
	fault = restart_record_boot(&record, kind, on, live.uptime_s);
	after_fault = fault;

	(void)atomic_set(&live.waiting, LIVE_MARK | RESTART_ON_START);
	live.uptime_s = 0u;
	wdt_begin();
	if (fault) {
		describe(text, sizeof(text));
		LOG_WRN("restarted after a fault; %s", text);
	}
	test_once_begin();
	return fault;
}

bool app_restart_fault_text(char *buf, size_t len)
{
	if (after_fault) {
		(void)restart_record_text(&record, buf, len);
	}
	return after_fault;
}

static bool waiting(uint32_t *ms)
{
	uint32_t until = (uint32_t)atomic_get(&waiting_until);
	int32_t left = (int32_t)(until - k_uptime_get_32());

	*ms = left > 0 ? (uint32_t)left : 0u;
	return until != 0u;
}

void app_restart_wait(void)
{
	uint32_t ms = MIN(restart_record_delay_ms(&record),
			  CONFIG_APP_RESTART_WAIT_MAX_S * 1000u);
	uint32_t left;

	if (ms != 0u) {
		LOG_WRN("%u crashes in a row: starting in %u s", record.streak, ms / 1000u);
		(void)atomic_set(&waiting_until, (atomic_val_t)(k_uptime_get_32() + ms));
		while (waiting(&left) && left > 0u) {
			feed();
			k_msleep(MIN(left, 1000u));
		}
		(void)atomic_set(&waiting_until, 0);
	}
	feed();
#if defined(CONFIG_APP_RESTART_TEST)
	if ((crash_boots & 0xFFFF0000u) == BOOTS_MARK && (crash_boots & 0xFFFFu) != 0u) {
		crash_boots--;
		k_panic();
	}
#endif
}

void app_restart_idle(void)
{
	for (;;) {
		live.uptime_s = k_uptime_get_32() / 1000u;
		feed();
		k_msleep(5000);
	}
}

#if defined(CONFIG_SHELL)
bool app_restart_shell_status(const struct shell *sh)
{
	char text[256];
	uint32_t ms;

	describe(text, sizeof(text));
	shell_print(sh, "%s", text);
	if (waiting(&ms)) {
		shell_print(sh, "not started: %u crashes in a row, starting in %u s",
			    record.streak, (ms + 999u) / 1000u);
		return false;
	}
	return true;
}
#endif

/* ── Proof that the queues run ──────────────────────────────────────────── */

struct ask {
	struct k_work item;
	struct k_work_q *queue;
	uint32_t bit;
};
static struct ask asks[3];
static size_t nasks;

static void answer(struct k_work *item)
{
	(void)atomic_and(&live.waiting, ~(atomic_val_t)CONTAINER_OF(item, struct ask, item)->bit);
}

static void ask_add(struct k_work_q *queue, uint32_t bit)
{
	k_work_init(&asks[nasks].item, answer);
	asks[nasks].queue = queue;
	asks[nasks].bit = bit;
	nasks++;
}

#if defined(CONFIG_BT_RECV_WORKQ_BT) && defined(CONFIG_THREAD_MONITOR)
/* The host's receive queue is static in hci_core.c: found by its thread. */
static void find_bt(const struct k_thread *t, void *user)
{
	const char *name = k_thread_name_get((k_tid_t)t);
	struct k_work_q *q = CONTAINER_OF((struct k_thread *)t, struct k_work_q, thread);

	if (name != NULL && strcmp(name, "BT RX WQ") == 0 && q->thread_id == t) {
		*(struct k_work_q **)user = q;
	}
}
#endif

static void watch_begin(int64_t now)
{
	restart_watch_init(&watch, now);
	ask_add(&k_sys_work_q, RESTART_ON_WORKQ);
#if defined(CONFIG_MPSL)
	ask_add(&mpsl_work_q, RESTART_ON_MPSL);
#endif
#if defined(CONFIG_BT_RECV_WORKQ_BT) && defined(CONFIG_THREAD_MONITOR)
	struct k_work_q *bt = NULL;

	k_thread_foreach_unlocked(find_bt, &bt);
	if (bt != NULL) {
		ask_add(bt, RESTART_ON_BT);
	} else {
		LOG_WRN("Bluetooth receive queue not found: not watched");
	}
#endif
	(void)atomic_set(&live.waiting, LIVE_MARK);
	watch_started = true;
	feed();
}

#if defined(CONFIG_APP_RESTART_TEST)
static atomic_t hang_main;
static atomic_t hang_radio;
#endif

void app_restart_radio_seen(void)
{
	(void)atomic_set(&radio_seen, 1);
#if defined(CONFIG_APP_RESTART_TEST)
	if (atomic_get(&hang_radio) != 0) {
		k_sleep(K_FOREVER);
	}
#endif
}

void app_restart_alive(int64_t now, bool has_radio)
{
	uint32_t todo;
	uint32_t on;

	if (!watch_started) {
		watch_begin(now);
	}
#if defined(CONFIG_APP_RESTART_TEST)
	if (atomic_get(&hang_main) != 0) {
		k_sleep(K_FOREVER);
	}
#endif
	on = (uint32_t)atomic_get(&live.waiting) & RESTART_ON_ALL & ~RESTART_ON_RADIO;
	todo = restart_watch_step(&watch, now, on, has_radio, atomic_set(&radio_seen, 0) != 0);
	if ((todo & RESTART_DO_STEADY) != 0u) {
		restart_record_steady(&record);
	}
	if ((todo & RESTART_DO_SILENT) != 0u) {
		(void)atomic_or(&live.waiting, RESTART_ON_RADIO);
	}
	if ((todo & RESTART_DO_FEED) != 0u) {
		live.uptime_s = (uint32_t)(now / 1000);
		(void)atomic_and(&live.waiting, ~(atomic_val_t)RESTART_ON_RADIO);
		feed();
	}
	if ((todo & RESTART_DO_ASK) != 0u) {
		for (size_t i = 0; i < nasks; i++) {
			(void)atomic_or(&live.waiting, asks[i].bit);
			if (k_work_submit_to_queue(asks[i].queue, &asks[i].item) < 0) {
				/* the queue does not take work: nothing to prove */
				(void)atomic_and(&live.waiting, ~(atomic_val_t)asks[i].bit);
			}
		}
	}
}

/* ── BENCH ONLY ─────────────────────────────────────────────────────────── */

#if defined(CONFIG_APP_RESTART_TEST)

static void hang_fn(struct k_work *item)
{
	ARG_UNUSED(item);
	k_sleep(K_FOREVER);
}

static volatile uint32_t depth;
static __noinline uint32_t deeper(uint32_t n)
{
	volatile uint32_t pad[8];

	pad[0] = n;
	depth = n;
	if (n != 0u) {
		(void)deeper(n - 1u);
	}
	return pad[0];
}

static void overflow_fn(struct k_work *item)
{
	ARG_UNUSED(item);
	(void)deeper(UINT32_MAX);
}

/*
 * Crashes: panic, fault (an undefined instruction), overflow (the system
 * work queue's stack, as on the bench 2026-12-22), boot <n> (panics now and
 * in each of the next n starts). Hangs: main (the app's thread), workq,
 * mpsl, bt (a queue whose item never returns), radio (its event thread),
 * irq (interrupts off). The other ways into the record: abort (the C
 * library's, CHIP's), mpsl_assert and sdc_assert (called from a thread, not
 * from the interrupt a real one comes from).
 */
static int crash(const char *how, uint32_t arg)
{
	/* initialised here, so scripts/check_workq_stack.py does not size the
	 * queue for the overflow */
	static struct k_work item;
	struct k_work_q *queue = NULL;

	if (strcmp(how, "panic") == 0) {
		k_panic();
	} else if (strcmp(how, "boot") == 0) {
		crash_boots = BOOTS_MARK | MIN(arg, 0xFFFFu);
		k_panic();
	} else if (strcmp(how, "fault") == 0) {
#if defined(CONFIG_ARM)
		__asm__ volatile("udf #0");
#endif
	} else if (strcmp(how, "overflow") == 0) {
		k_work_init(&item, overflow_fn);
		(void)k_work_submit(&item);
		return 0;
	} else if (strcmp(how, "abort") == 0) {
		abort();
#if defined(CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL)
	} else if (strcmp(how, "mpsl_assert") == 0) {
		mpsl_assert_handle("0", 1u);
#endif
#if defined(CONFIG_BT_CTLR_ASSERT_HANDLER)
	} else if (strcmp(how, "sdc_assert") == 0) {
		bt_ctlr_assert_handle("0", 1u);
#endif
	} else if (strcmp(how, "main") == 0) {
		(void)atomic_set(&hang_main, 1);
		return 0;
	} else if (strcmp(how, "radio") == 0) {
		(void)atomic_set(&hang_radio, 1);
		return 0;
	} else if (strcmp(how, "irq") == 0) {
		(void)irq_lock();
		for (;;) {
		}
	}
	for (size_t i = 0; i < nasks; i++) {
		if ((strcmp(how, "workq") == 0 && asks[i].bit == RESTART_ON_WORKQ) ||
		    (strcmp(how, "mpsl") == 0 && asks[i].bit == RESTART_ON_MPSL) ||
		    (strcmp(how, "bt") == 0 && asks[i].bit == RESTART_ON_BT)) {
			queue = asks[i].queue;
		}
	}
	if (queue == NULL) {
		return -EINVAL;
	}
	k_work_init(&item, hang_fn);
	(void)k_work_submit_to_queue(queue, &item);
	return 0;
}

#if defined(CONFIG_SHELL)
int app_restart_shell_crash(const struct shell *sh, size_t argc, char **argv)
{
	int rc;

	shell_print(sh, "crash test: %s", argv[1]);
	k_msleep(100);   /* the line goes out first */
	rc = crash(argv[1], argc > 2u ? (uint32_t)strtoul(argv[2], NULL, 0) : 0u);
	if (rc != 0) {
		shell_error(sh, "%s", APP_RESTART_CRASH_HELP);
	}
	return rc;
}

static void test_once_begin(void) { }
#else
static void once_fn(struct k_work *item)
{
	ARG_UNUSED(item);
	LOG_WRN("crash test: " CONFIG_APP_RESTART_TEST_ONCE);
	k_msleep(100);
	if (crash(CONFIG_APP_RESTART_TEST_ONCE, 0u) != 0) {
		LOG_ERR("crash test: not in this image");
	}
}

/* An image without a shell. Not after a fault, so it crashes once. */
static void test_once_begin(void)
{
	static struct k_work_delayable once;

	if (!after_fault) {
		k_work_init_delayable(&once, once_fn);
		(void)k_work_schedule(&once, K_SECONDS(30));
	}
}
#endif
#else
static void test_once_begin(void) { }
#endif
