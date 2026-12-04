/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The Matter image's half of the sw0 factory reset (src/factory_reset.h):
 * run the wipe on the CHIP thread, with the Thread stack locked, the way
 * CHIP's own ConfigurationManagerImpl::DoFactoryReset() does it
 * (modules/lib/matter/src/platform/Zephyr/ConfigurationManagerImpl.cpp,
 * NCS v3.4.0). On that thread no CHIP KVS write can interleave with the
 * clear, and with the lock held OpenThread cannot write its dataset or frame
 * counters into the store either.
 *
 * Not ConfigurationMgr().InitiateFactoryReset(): with
 * CONFIG_CHIP_FACTORY_RESET_ERASE_SETTINGS off (it lives under the factory
 * data backend, and this build is FACTORY_DATA_NONE) that clears CHIP's keys
 * and Thread only, and leaves radiant/bind/..., radiant/hrp/... and br/... behind.
 * The long press is the full wipe; removing the last fabric stays the narrow
 * one (src/matter/README.md).
 *
 * The board reboots inside the handler, so nothing after the wipe runs: no
 * kFactoryReset event, no PlatformMgr().Shutdown(). Neither is needed - the
 * partition is empty and the next boot is a first boot.
 */

#include "factory_reset.h"

#include <platform/CHIPDeviceLayer.h>
#include <platform/PlatformManager.h>
#include <platform/ThreadStackManager.h>

#include <zephyr/logging/log.h>

LOG_MODULE_DECLARE(app, CONFIG_CHIP_APP_LOG_LEVEL);

using namespace ::chip::DeviceLayer;

namespace
{

void FactoryResetHandler(intptr_t)
{
	ThreadStackMgr().LockThreadStack();
	ant_dongle_factory_reset();
}

} /* namespace */

extern "C" bool ant_matter_factory_reset_schedule(void)
{
	const CHIP_ERROR err = PlatformMgr().ScheduleWork(FactoryResetHandler);

	if (err != CHIP_NO_ERROR) {
		LOG_ERR("factory reset: ScheduleWork failed: %" CHIP_ERROR_FORMAT,
			err.Format());
		return false;
	}
	return true;
}
