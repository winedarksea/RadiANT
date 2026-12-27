/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_app.h - the Zephyr half of apps/remote, as its shell sees it.
 *
 * Contexts: radiant's event thread runs radiant_ant_on_message(), which
 * copies what it got into a queue; button edges go through a debounce work
 * item into the same queue; the `rm` thread runs rm_link on them under one
 * mutex and makes every radiant_ant_* call itself, outside it. It sleeps while
 * there is nothing to do: rm_wait.h lists what wakes it.
 */
#ifndef RM_APP_H_
#define RM_APP_H_

#include <stdbool.h>
#include <stdint.h>

#include "rm_multi.h"

/* Places for a pairing. */
#if defined(CONFIG_REMOTE_MULTI)
#define RM_PLACES ((uint8_t)CONFIG_REMOTE_LINKS)
#else
#define RM_PLACES ((uint8_t)1)
#endif

struct rm_multi *rm_multi_lock(void);
/* The same mutex, and the link that says most: the one that pairs, else the pairing
 * at place 0, else one that leaves. */
struct rm_link *rm_lock(void);
/* Wakes the `rm` thread too: it looks at what was changed. */
void rm_unlock(void);

/* A control went down or up (index into the control list). */
void rm_post_input(uint8_t index, bool pressed);
/* Open a pairing with a component of `device_type` (`app`: an app window) for 30 s.
 * 0, or a negative errno. Every pairing works on meanwhile. The new one takes an
 * empty place, else that of the same component or of the oldest pairing, once it is
 * complete (rm_multi.h). It waits for a pairing that is leaving. */
int rm_pair_start(uint8_t device_type, bool app);
/* Stop it. Nothing is replaced. */
void rm_pair_stop(void);
/* Forget the pairing (a pod: all of them), and ask the component to free the
 * slot, for at most RM_LEAVE_MS (rm_link_leave()). */
void rm_forget(void);
/* Forget the pairing at one place. */
void rm_forget_one(uint8_t place);
/* Wait until the pairing last forgotten at `place` has left, and how that ended.
 * May sleep; not from the rm thread. */
enum rm_left rm_forget_wait(uint8_t place);
uint8_t rm_controls(void);

struct rm_radio_counts {
	uint32_t opens;
	uint32_t closes;
	uint32_t heard;        /* messages from the master tracked */
	uint32_t excluded;     /* masters the pairer turned down */
	uint32_t refused;      /* a send the radio refused */
	uint32_t queue_full;
	uint32_t pairings;     /* begun */
	bool open;
};
const struct rm_radio_counts *rm_radio_counts(void);
#if defined(CONFIG_REMOTE_QUIET_LEVER)
/* The component's messages left to other levers. */
uint32_t rm_answers_left(void);
#endif

#if defined(CONFIG_REMOTE_MULTI)
/* main_multi.c: the pod's stored routes. */
void rm_route_persist(void *user, const struct rm_route_record *r);
#if defined(CONFIG_REMOTE_SETTINGS)
#include <zephyr/settings/settings.h>

int rm_route_set(size_t len, settings_read_cb read_cb, void *cb_arg);
const struct rm_route_record *rm_route_stored(void);
#endif
#endif

#endif /* RM_APP_H_ */
