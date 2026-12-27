/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_wait.h - where the `rm` thread of apps/remote waits, in both levers (main.c,
 * main_ble.c). There is no other place where it waits for work.
 *
 * The rule for whoever gives the thread something to do, in any context: put it in the
 * queue or set the flag FIRST, then call rm_wake(). The thread looks at the queue and at
 * every flag after each wait, so nothing set before a rm_wake() is left. Without that call
 * it is seen up to RM_SLEEP_MS later.
 *
 * What the thread looks at, who sets it and where:
 *
 *   both levers
 *     evq             radio events (radiant's event thread; the Bluetooth host's threads),
 *                     button edges (system work queue), `rm press` (shell, system work
 *                     queue) and the Bluetooth lever's `rm pair` and `rm forget` (shell)
 *     lost_*          what did not fit in evq, set by post() where the event came from
 *     to_do           rm_button_do(): a hold ended (system work queue)
 *   main.c
 *     multi, reopen, next_pair, linger_until
 *                     the `rm` commands (shell), under the lock: rm_unlock() wakes
 *   main_ble.c
 *     conn            the Bluetooth host's thread; EV_CONNECTED follows
 *     status_waits, write_pending
 *                     the Bluetooth host's threads, only while a link is open: no sleep then
 *
 * Everything with a time (a press and its answer, a hold, a retry, a pairing, the linger,
 * advertising, a record to store again) is looked at every RM_TICK_MS, as before: the
 * caller says `idle` only when there is none. So the next deadline of an idle lever is
 * the watchdog's, and RM_SLEEP_MS is short enough for that. The buttons' own times and
 * the light are not the rm thread's (rm_buttons.c, on the system work queue).
 *
 * Provenance: this project's own code.
 */
#ifndef RM_WAIT_H_
#define RM_WAIT_H_

#include <stdbool.h>

#include <zephyr/kernel.h>

#define RM_TICK_MS 20

/* restart_watch_step() feeds the watchdog in two steps, 2 s or more after the last time:
 * one wake asks the other threads for a sign of life, the next one feeds. So it is fed in
 * at most 2 s and two of these. */
#if defined(CONFIG_APP_RESTART_WATCHDOG_MS)
#define RM_SLEEP_MS MIN(5000, CONFIG_APP_RESTART_WATCHDOG_MS / 4)
#else
#define RM_SLEEP_MS 5000
#endif

/* Any context, interrupts too. */
void rm_wake(void);

/* The rm thread: until there is an event (true, and it is in `event`), a rm_wake(), or
 * RM_TICK_MS (`idle`: RM_SLEEP_MS) have passed. */
bool rm_wait(struct k_msgq *q, void *event, bool idle);

#endif /* RM_WAIT_H_ */
