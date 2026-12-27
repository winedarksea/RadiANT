/* SPDX-License-Identifier: Apache-2.0 */
/*
 * restart_record.h - what a crash leaves behind, how long to wait after
 * repeated ones, and when the watchdog may be fed. Kernel-free
 * (apps/equipment/tests/restart); app_restart.c is the hardware half.
 *
 * Provenance: this project's own code.
 */
#ifndef RESTART_RECORD_H_
#define RESTART_RECORD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum restart_kind {
	RESTART_NONE = 0,
	RESTART_FATAL,           /* the fatal error handler ran */
	RESTART_HANG,            /* the watchdog fired */
	RESTART_LOCKUP,          /* a fault inside the fault handler */
};

/* `reason` of an assert in MPSL or the SoftDevice Controller, above every
 * K_ERR_*. `thread` then holds the library and its file and line. */
#define RESTART_REASON_ASSERT 0x100u

/* In RAM the C runtime does not clear; `check` tells it from noise. */
struct restart_record {
	uint32_t magic;
	uint32_t fatal;          /* counts since power-up */
	uint32_t hang;
	uint32_t reason;         /* K_ERR_*, of the last fatal error */
	uint32_t pc;
	uint32_t lr;
	uint32_t uptime_s;       /* at the last fault */
	uint32_t waiting;        /* RESTART_ON_* bits, of the last hang */
	uint8_t kind;            /* enum restart_kind, of the last fault */
	uint8_t fresh;           /* written by the handler, not yet counted */
	uint8_t streak;          /* faults in a row, each soon after a start */
	uint8_t reserved;
	char thread[16];
	uint32_t check;
};

/* Who has not shown yet that it runs. None: the app's own thread hangs. */
#define RESTART_ON_WORKQ 0x01u   /* the system work queue */
#define RESTART_ON_MPSL  0x02u   /* MPSL's work queue */
#define RESTART_ON_BT    0x04u   /* the Bluetooth receive queue */
#define RESTART_ON_RADIO 0x08u   /* no radio event for RESTART_RADIO_MS */
#define RESTART_ON_START 0x10u   /* main() has not finished */
#define RESTART_ON_ALL   0x1Fu

/* The handler's half: the counts and the streak are kept. */
void restart_record_fatal(struct restart_record *r, uint32_t reason, uint32_t pc, uint32_t lr,
			  const char *thread, uint32_t uptime_s);

/* At boot, once: counts what ended the last run. `kind`: RESTART_HANG or
 * RESTART_LOCKUP from the reset cause, else RESTART_NONE; `waiting` and
 * `uptime_s`: the state at a hang. True when it was a fault. */
bool restart_record_boot(struct restart_record *r, enum restart_kind kind, uint32_t waiting,
			 uint32_t uptime_s);

/* The app has run for RESTART_STEADY_MS: the next crash is a first one. */
void restart_record_steady(struct restart_record *r);

/* How long to stay still before this start. */
uint32_t restart_record_delay_ms(const struct restart_record *r);

/* Two lines at most, for the console. */
int restart_record_text(const struct restart_record *r, char *buf, size_t len);

/* ── When to feed ───────────────────────────────────────────────────────── */

#define RESTART_ROUND_MS  2000
#define RESTART_RADIO_MS  20000
#define RESTART_STEADY_MS 60000

struct restart_watch {
	int64_t started;
	int64_t next;
	int64_t radio_at;
	bool round;
	bool steady;
};

#define RESTART_DO_ASK    0x01u  /* ask every queue to run an item */
#define RESTART_DO_FEED   0x02u  /* all have: feed the watchdog */
#define RESTART_DO_STEADY 0x04u  /* once: restart_record_steady() */
#define RESTART_DO_SILENT 0x08u  /* not fed: the radio is silent */

void restart_watch_init(struct restart_watch *w, int64_t now);
/* From the app's thread. `waiting`: queues that have not answered. */
uint32_t restart_watch_step(struct restart_watch *w, int64_t now, uint32_t waiting,
			    bool has_radio, bool radio_seen);

#endif /* RESTART_RECORD_H_ */
