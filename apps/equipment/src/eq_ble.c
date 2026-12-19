/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_ble.c - PLACEHOLDER for the BLE half of apps/equipment.
 *
 * TODO(Phase 3c): the Equipment Component GATT service lives in
 * radiant/src/ble/radiant_ble_ecomp*.c. When it merges, this file starts it
 * on the core (Control Point, Status, Event, RACP, Feature, the kind's Data
 * characteristic, advertising service data) and fills the core's BLE
 * outputs (radiant_act_io.report/answer/event/status), and ble.conf /
 * dual.conf get its Kconfig symbols. Until then the Bluetooth stack is
 * built and nothing is served: eq_ble_init() refuses, so the core declares
 * no BLE transport (page 49 and Feature never claim one).
 */
#include <errno.h>

#include <zephyr/logging/log.h>

#include "eq_app.h"

LOG_MODULE_DECLARE(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);

int eq_ble_init(void)
{
	LOG_WRN("BLE: no Equipment Component GATT service in this build yet (Phase 3c)");
	return -ENOTSUP;
}

int eq_ble_start(struct eq_glue *g)
{
	(void)g;
	return -ENOTSUP;
}
