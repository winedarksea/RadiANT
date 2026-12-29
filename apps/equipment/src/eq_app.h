/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_app.h - the Zephyr half of apps/equipment, as the shell, the store and
 * a kind's own shell commands see it.
 *
 * Contexts: radiant's event thread runs radiant_ant_on_message(), which only
 * copies what it got into a queue (it must not block); the `eq` thread runs
 * the core on it and on a tick, and loads the radio. The core is under one
 * mutex: take it with eq_lock() for anything that reads or changes the
 * core, and make no radiant_ant_* call while holding it.
 */
#ifndef EQ_APP_H_
#define EQ_APP_H_

#include <stdbool.h>
#include <stdint.h>

#include "eq_glue.h"

/* The component's own RadiANT channel. */
#define EQ_CH 0u

/* The glue, its core under the lock. */
struct eq_glue *eq_lock(void);
void eq_unlock(void);
/* The core's clock: milliseconds since boot. */
int64_t eq_now(void);
/* After a change made under the lock from outside the radio path (the
 * shell, a kind's hardware): run the core and the radio divisor now. */
void eq_kick(void);

/* Under the lock, after a RadiANT command ran, on whichever channel it came:
 * the retained block (CONFIG_EQUIPMENT_RETAINED_RAM) follows the slot's last
 * counter and its control session. A block left behind resumes a session whose
 * slot has no control session, and every command is then *stale session*. */
void eq_retain(void);

struct eq_radio_counts {
	uint32_t slot_events;    /* EVENT_TX and transfer ends seen */
	uint32_t loaded;         /* payloads handed to the radio */
	uint32_t load_refused;   /* the radio refused a payload */
	uint32_t queue_full;     /* events dropped: the eq thread fell behind */
	uint32_t every_set;      /* slot divisor changes */
	uint32_t resumed;        /* 1: the retained session resumed at boot */
};
const struct eq_radio_counts *eq_radio_counts(void);
uint16_t eq_devnum(void);

/* Settings (CONFIG_EQUIPMENT_SETTINGS). eq_store_load() before the core
 * starts (the X_AUTH root goes into its configuration), eq_store_apply()
 * after (slots, parameters, the map, the lock). eq_store_note() is the
 * core's nvm_write: it marks the record and a work item writes it. */
int eq_store_load(struct radiant_act_config *cfg);
void eq_store_apply(struct radiant_act_core *c);
int eq_store_note(void *user, uint8_t record, uint8_t index);
/* The core's pair_scalar hook (28.1.4): the pairing counter advanced and
 * written ("eq/pairctr") before 32 CSPRNG bytes are returned. */
int eq_store_pair_scalar(void *user, uint8_t out[32]);
uint32_t eq_store_failures(void);

/* Write what waits now; on the system work queue only, as the store's own work
 * item. 0, or -EIO when a record was not written. */
int eq_store_flush(void);
/* The mark of a reset under way ("eq/reset"): set, or deleted. */
int eq_store_reset_mark(bool on);
/* eq_store_load() found that mark: a power loss cut a reset. */
bool eq_store_reset_due(void);

/* Remove every pairing (eq_reset.c): the slots of both radios with their keys and
 * bonds, the kind's own partners (a gear changer's group), an open window.
 * Everything else stays. `resume`: the rest of one that a power loss cut, at
 * boot, before a channel is open.
 *   0        done
 *   -EBUSY   in use, nothing changed
 *   -EIO     not written: nothing changed, or (the mark stands) the next start
 *            finishes it
 * While the mark stands no window opens and no grouping begins: the next start would
 * remove what they pair. Another reset finishes it too.
 * eq_reset_run() on the system work queue; eq_reset() from any other thread,
 * without the core's lock: it waits. */
int eq_reset_run(bool resume);
int eq_reset(bool resume);
/* At boot, before a channel is open: the rest of a reset that was cut, tried
 * EQ_RESET_TRIES times. When it still cannot be written the component starts all
 * the same, with no controller and no window: its own controls work. */
#define EQ_RESET_TRIES   4
#define EQ_RESET_WAIT_MS 250
int eq_reset_finish(void);
#if defined(CONFIG_EQUIPMENT_BUTTON)
/* The button and the light (eq_button.c). */
void eq_button_start(void);
/* A reset ended, however it was asked for: show it. */
void eq_button_show_reset(int rc);
#endif

/* BLE (CONFIG_EQUIPMENT_BLE). eq_ble_init() before the core starts: 0 when
 * a GATT service will run, so the core declares BLE (has_ble).
 * eq_ble_start() once the core is up: the GATT service (eq_ble.c) on this
 * app's core, under the same lock. A failed init declares no BLE. */
int eq_ble_init(void);
int eq_ble_start(struct eq_glue *g);
/* Every slot was removed: every bond goes, which ends its link. On the system
 * work queue; nothing when the stack did not start. */
void eq_ble_forget(void);

#if defined(CONFIG_EQUIPMENT_KIND_BURST)
/* The kind's own burst for this slot (CONFIG_EQUIPMENT_KIND_BURST), under
 * the lock: true and the 3 packets to send instead of the core's payload.
 * Asked only when no burst is in flight. */
bool eq_kind_burst_take(int64_t now, uint8_t out[24]);
/* After a slot whose take gave nothing: ask again after so many ms though no
 * slot went by then (-1: no need). */
int32_t eq_kind_burst_wait(int64_t now);
/* The kind's own page for this slot (CONFIG_EQUIPMENT_SHIFTING_RELAY), the same
 * way: true and the 8 bytes to broadcast. */
bool eq_kind_page_take(int64_t now, uint8_t page[8]);
/* The end of that burst, before the next slot is asked for: `ok` when every
 * packet was acknowledged. */
void eq_kind_burst_done(int64_t now, bool ok);
#endif

#if defined(CONFIG_EQUIPMENT_BLE_REMOTE)
/* The central for BLE remotes (eq_ble_remote.c), from eq_ble_start(). */
int eq_ble_remote_start(struct eq_glue *g);
#endif

#endif /* EQ_APP_H_ */
