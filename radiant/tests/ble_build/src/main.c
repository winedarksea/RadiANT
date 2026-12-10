/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A dual ANT+/BLE speed and cadence sensor's wiring, compiled and never run
 * (radiant.ble_build.cscs is build-only). The system workqueue drives the
 * publisher, the ANT+ master's setters and the CSCS notifications, as
 * <radiant/radiant_sensor_csc.h> requires; the SC Control Point's Set
 * Cumulative Value callback runs there too. A driver reporting from an ISR
 * hops to the workqueue before calling csc_wheel_event()/csc_crank_event().
 * The ANT+ transmit slot (csc_ant_slot(), on the preemptible radiant event
 * thread) locks the scheduler around next(), so neither tears the other's
 * time/revs pair (<radiant/radiant_profile_bsc_tx.h>, THREADING).
 *
 * Not shown: the ANT+ channel (radiant_ant_* with the master's period from
 * radiant_profile_bsc_tx_period()), advertising (radiant_ble_adv_payload with
 * UUID 0x1816 and appearance 1157, Cycling: Speed and Cadence Sensor), and a
 * driver calling csc_wheel_event() / csc_crank_event().
 */

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/settings/settings.h>

#include <radiant/radiant_ble_cscs.h>
#include <radiant/radiant_ble_sc.h>
#include <radiant/radiant_profile_bsc_tx.h>
#include <radiant/radiant_sensor_csc.h>

static struct radiant_sensor_csc csc;
static struct radiant_profile_bsc_tx bsc;

static const uint8_t locations[] = {
	RADIANT_BLE_SC_LOC_REAR_WHEEL,
	RADIANT_BLE_SC_LOC_FRONT_WHEEL,
	RADIANT_BLE_SC_LOC_REAR_DROPOUT,
};

static const struct radiant_ble_cscs_sensor cscs_sensor = {
	.locations = locations,
	.n_locations = ARRAY_SIZE(locations),
	.location = RADIANT_BLE_SC_LOC_REAR_WHEEL,
	.set_cumulative = radiant_sensor_csc_set_cumulative_cb,
	.ctx = &csc,
};

static void tick_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(tick, tick_fn);

/* The driver's reports, on the system workqueue. */
void csc_wheel_event(uint16_t revs, uint16_t t_1024)
{
	struct radiant_profile_bsc_event ev;

	(void)radiant_sensor_csc_wheel(&csc, revs, t_1024);
	radiant_sensor_csc_bsc_wheel(&csc, &ev);
	radiant_profile_bsc_tx_set_wheel(&bsc, &ev);
}

void csc_crank_event(uint16_t revs, uint16_t t_1024)
{
	struct radiant_profile_bsc_event ev;

	(void)radiant_sensor_csc_crank(&csc, revs, t_1024);
	radiant_sensor_csc_bsc_crank(&csc, &ev);
	radiant_profile_bsc_tx_set_crank(&bsc, &ev);
}

/* The ANT+ transmit slot's body, on the radiant event thread. Locked against
 * the setters on the workqueue, as apps/treadmill locks its FE-C next(). */
enum radiant_profile_slot_kind csc_ant_slot(uint8_t *body)
{
	enum radiant_profile_slot_kind kind;

	k_sched_lock();
	kind = radiant_profile_bsc_tx_next(&bsc, body);
	k_sched_unlock();
	return kind;
}

static void tick_fn(struct k_work *w)
{
	struct radiant_ble_cscs_meas m;

	ARG_UNUSED(w);
	/* Recorded with or without a BLE collector: a power cut mid-ride loses
	 * at most CONFIG_RADIANT_BLE_CSCS_PERSIST_S of revolutions. */
	radiant_ble_cscs_record_wheel(radiant_sensor_csc_wheel_total(&csc));
	if (radiant_sensor_csc_ble_step(&csc, k_uptime_get_32(), radiant_ble_cscs_subscribed(),
					&m)) {
		(void)radiant_ble_cscs_notify(&m);
	}
	(void)k_work_reschedule(&tick, K_MSEC(250));
}

int main(void)
{
	const struct radiant_profile_bsc_tx_cfg cfg = {
		.device_type = RADIANT_PROFILE_BSC_DEVICE_TYPE_COMBINED,
	};

	radiant_sensor_csc_init(&csc, true, true);
	(void)radiant_profile_bsc_tx_init(&bsc, &cfg);

	if (bt_enable(NULL) != 0) {
		return 0;
	}
	(void)settings_load(); /* before register: restores the count and location */
	(void)radiant_ble_cscs_register(&cscs_sensor);
	(void)k_work_reschedule(&tick, K_NO_WAIT);
	return 0;
}
