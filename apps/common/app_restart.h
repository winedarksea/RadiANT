/* SPDX-License-Identifier: Apache-2.0 */
/*
 * app_restart.h - restart after a crash or a hang (CONFIG_APP_RESTART,
 * apps/common/Kconfig.restart). Without it every call is an empty inline.
 *
 * main() calls app_restart_begin() first, then app_restart_wait(). The app's
 * thread calls app_restart_alive() in its loop. A main() that gives up calls
 * app_restart_idle() instead of returning.
 *
 * Provenance: this project's own code.
 */
#ifndef APP_RESTART_H_
#define APP_RESTART_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(CONFIG_APP_RESTART)

/* Reads why the board started and starts the watchdog. True after a crash or
 * a hang: RAM kept through the reset is then not to be trusted. */
bool app_restart_begin(void);
/* After repeated crashes: stays here a while (restart_record.h). */
void app_restart_wait(void);
/* From the app's thread, each time round. `has_radio`: a radio that is
 * silent for 20 s counts as a hang (app_restart_radio_seen()). */
void app_restart_alive(int64_t now, bool has_radio);
/* From the radio's event thread, for each event. */
void app_restart_radio_seen(void);
/* main() could not start the app: keeps the board up for its console. */
void app_restart_idle(void);
#if defined(CONFIG_SHELL)
struct shell;
/* The first lines of the app's `status` command. False: the start is held
 * back and there is nothing else to show. */
bool app_restart_shell_status(const struct shell *sh);
#endif
#if defined(CONFIG_APP_RESTART_TEST)
/* BENCH ONLY. How: see app_restart.c. */
int app_restart_shell_crash(const struct shell *sh, size_t argc, char **argv);
#define APP_RESTART_CRASH_HELP \
	"<panic|fault|overflow|boot [n]|main|workq|mpsl|bt|radio|irq>: crash or hang"
#endif

#else

static inline bool app_restart_begin(void) { return false; }
static inline void app_restart_wait(void) { }
static inline void app_restart_alive(int64_t now, bool has_radio)
{
	(void)now;
	(void)has_radio;
}
static inline void app_restart_radio_seen(void) { }
static inline void app_restart_idle(void) { }
#if defined(CONFIG_SHELL)
struct shell;
static inline bool app_restart_shell_status(const struct shell *sh) { (void)sh; return true; }
#endif

#endif
#endif /* APP_RESTART_H_ */
