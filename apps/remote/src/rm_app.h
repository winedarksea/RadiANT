/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_app.h - the Zephyr half of apps/remote, as its shell sees it.
 *
 * Contexts: radiant's event thread runs radiant_ant_on_message(), which
 * copies what it got into a queue; button edges go through a debounce work
 * item into the same queue; the `rm` thread runs rm_link on them under one
 * mutex and makes every radiant_ant_* call itself, outside it.
 */
#ifndef RM_APP_H_
#define RM_APP_H_

#include <stdbool.h>
#include <stdint.h>

#include "rm_link.h"

struct rm_link *rm_lock(void);
void rm_unlock(void);

/* A control went down or up (index into the control list). */
void rm_post_input(uint8_t index, bool pressed);
/* Open a pairing with a component of `device_type` (`app`: an app window).
 * 0, or a negative errno. A pod with one pairing leaves the old one first, as
 * rm_forget() does, so its slot does not stay behind. One with several takes a free
 * place, or waits for one that is leaving; -ENOSPC when it is full. */
int rm_pair_start(uint8_t device_type, bool app);
/* Forget the pairing (a pod: all of them), and ask the component to free the
 * slot, for at most RM_LEAVE_MS (rm_link_leave()). */
void rm_forget(void);
/* Wait until pairing `i` (0 without REMOTE_MULTI) has left, and how that ended.
 * May sleep; not from the rm thread. */
enum rm_left rm_forget_wait(uint8_t i);
uint8_t rm_controls(void);

struct rm_radio_counts {
	uint32_t opens;
	uint32_t closes;
	uint32_t heard;        /* messages from the master tracked */
	uint32_t excluded;     /* masters the pairer turned down */
	uint32_t refused;      /* a send the radio refused */
	uint32_t queue_full;
	bool open;
};
const struct rm_radio_counts *rm_radio_counts(void);

#if defined(CONFIG_REMOTE_MULTI)
#include "rm_multi.h"

/* The pod's pairings (rm_lock() is pairing 0 under the same mutex). */
struct rm_multi *rm_multi_lock(void);
/* Forget pairing `i` (rm_forget() forgets them all). */
void rm_forget_one(uint8_t i);
#endif

#endif /* RM_APP_H_ */
