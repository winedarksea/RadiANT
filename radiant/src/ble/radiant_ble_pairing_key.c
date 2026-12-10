/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_pairing_key.c - a long press of CONFIG_RADIANT_BLE_PAIRING_KEY,
 * reported through the Zephyr input subsystem, opens the pairing window. The
 * decisions are radiant_ble_key_event()/_due() (radiant_ble_policy.c, tested
 * by radiant/tests/ble); this is the glue. See <radiant/radiant_ble_pairing.h>.
 *
 * The callback may run in the input thread or, with
 * CONFIG_INPUT_MODE_SYNCHRONOUS, in the reporting driver's ISR: it only takes
 * a spinlock and (re)schedules a delayable work item, both ISR-safe. The
 * window opens on the system workqueue.
 */

#include <zephyr/kernel.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>

#include <radiant/radiant_ble_pairing.h>

LOG_MODULE_DECLARE(radiant_ble_adv, CONFIG_RADIANT_BLE_LOG_LEVEL);

static struct k_spinlock key_lock;
static struct radiant_ble_key_state key_state; /* guarded by key_lock */

static void hold_handler(struct k_work *work)
{
	k_spinlock_key_t key;
	bool fire;

	ARG_UNUSED(work);
	key = k_spin_lock(&key_lock);
	fire = radiant_ble_key_due(&key_state, k_uptime_get(),
				   CONFIG_RADIANT_BLE_PAIRING_KEY_HOLD_MS);
	k_spin_unlock(&key_lock, key);

	if (fire) {
		int err = radiant_ble_pairing_window_open(
			CONFIG_RADIANT_BLE_PAIRING_KEY_WINDOW_S);

		if (err != 0) {
			LOG_ERR("pairing key: window not opened (%d)", err);
		}
	}
}

static K_WORK_DELAYABLE_DEFINE(hold_work, hold_handler);

static void pairing_key_cb(struct input_event *evt, void *user_data)
{
	enum radiant_ble_key_action act;
	k_spinlock_key_t key;

	ARG_UNUSED(user_data);
	if (evt->type != INPUT_EV_KEY || evt->code != CONFIG_RADIANT_BLE_PAIRING_KEY) {
		return;
	}
	/* The timer call stays inside the lock (both calls are ISR-safe), so
	 * the timer always matches the state: outside it, with synchronous
	 * input, press N's late DISARM could cancel press N+1's ARM. */
	key = k_spin_lock(&key_lock);
	act = radiant_ble_key_event(&key_state, evt->value, k_uptime_get());
	if (act == RADIANT_BLE_KEY_ARM) {
		(void)k_work_reschedule(&hold_work,
					K_MSEC(CONFIG_RADIANT_BLE_PAIRING_KEY_HOLD_MS));
	} else if (act == RADIANT_BLE_KEY_DISARM) {
		(void)k_work_cancel_delayable(&hold_work);
	}
	k_spin_unlock(&key_lock, key);
}

INPUT_CALLBACK_DEFINE(NULL, pairing_key_cb, NULL);
