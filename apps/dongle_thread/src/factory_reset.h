/* SPDX-License-Identifier: Apache-2.0 */
/*
 * factory_reset.h - the full wipe behind a long hold of sw0.
 *
 * Compiled when CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS exists, which is the
 * MQTT and Matter bridge images (self channels plus a ZMS or NVS settings
 * backend). src/self_channels.c decides when (src/factory_reset_hold.h);
 * this file does the wipe.
 *
 * WHAT IS WIPED: the whole settings partition - ANT+ pairings
 * (radiant/bind/...), heart-rate profiles (radiant/hrp/...), the Matter bridge's
 * endpoints (br/...), CHIP's fabrics, ACLs and counters, and the Thread
 * dataset. The image then reboots as it left the factory: a Matter image
 * reopens its BLE commissioning window, because its fabric table is empty.
 *
 * HOW. settings_storage_get() returns the backend's file system, as CHIP's
 * own ConfigurationManagerImpl::DoFactoryReset() does under
 * CONFIG_CHIP_FACTORY_RESET_ERASE_SETTINGS (which our FACTORY_DATA_NONE build
 * has off, so CHIP's own reset leaves radiant/ and br/ behind). Then:
 *
 *   1. zms_clear() (nvs_clear() on SETTINGS_NVS). Under the store's own lock,
 *      every record becomes unreachable and the store is marked not ready,
 *      so no other thread can write after this point.
 *   2. flash_erase() over the same range (flash_flatten() if the driver has
 *      no erase). ON RRAM THE CLEAR ALONE ERASES NOTHING: the nRF54L RRAM
 *      driver declares no explicit-erase capability, so ZMS skips its sector
 *      erase there and zms_clear() only writes a new sector header with a
 *      bumped cycle count. The old bytes stay readable in a dump. The RRAM
 *      driver's erase writes the erase value over the whole partition, which
 *      is what the "deleted, not erased" item (TODO.md, ADR 0020) asks for.
 *      On a part with real erase it costs one more erase pass.
 *
 * Step 1 first so that a power cut during the slow step 2 still boots to an
 * empty store.
 */

#ifndef FACTORY_RESET_H_
#define FACTORY_RESET_H_

#include <stdbool.h>

#include <zephyr/toolchain.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Wipe and reboot, on the calling thread. Never returns.
 *
 * Takes the OpenThread API lock first if it can get it within a second
 * (OpenThread writes its dataset and frame counters through the same store),
 * and goes on without it if not: the store's own lock already orders the
 * clear against any other writer, and the reboot follows. The Matter image
 * calls this on the CHIP thread with the lock already held (the shim in
 * src/matter/factory_reset_matter.cpp), as CHIP's DoFactoryReset does.
 */
FUNC_NORETURN void ant_dongle_factory_reset(void);

/*
 * What the button calls, from the system work queue.
 *
 * Matter image: hands the wipe to the CHIP thread and returns. CHIP's own
 * KVS writes then cannot interleave with it. If the CHIP thread has not
 * rebooted the board within a few seconds, a fallback work item wipes from
 * the system work queue instead.
 *
 * Other images: ant_dongle_factory_reset() directly; does not return.
 */
void ant_dongle_factory_reset_request(void);

#ifdef CONFIG_ANT_DONGLE_MATTER
/*
 * src/matter/factory_reset_matter.cpp. Schedules a CHIP-thread pass that
 * takes the Thread stack lock and calls ant_dongle_factory_reset(). Returns
 * false if CHIP refused the work item.
 */
bool ant_matter_factory_reset_schedule(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* FACTORY_RESET_H_ */
