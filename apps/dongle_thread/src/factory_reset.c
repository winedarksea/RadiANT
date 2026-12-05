/* SPDX-License-Identifier: Apache-2.0 */
/*
 * factory_reset.c - the full wipe behind a long hold of sw0. See
 * factory_reset.h for what is wiped and why it is a clear AND an erase.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/flash.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/reboot.h>

#if defined(CONFIG_SETTINGS_ZMS)
#include <zephyr/kvss/zms.h>
#elif defined(CONFIG_SETTINGS_NVS)
#include <zephyr/kvss/nvs.h>
#else
/* Kconfig's depends on ANT_DONGLE_FACTORY_RESET_PRESS_MS keeps this out. */
#error "factory_reset.c needs SETTINGS_ZMS or SETTINGS_NVS"
#endif

#if defined(CONFIG_OPENTHREAD)
#include <zephyr/net/openthread.h>
#endif

#include "factory_reset.h"

LOG_MODULE_REGISTER(factory_reset, LOG_LEVEL_INF);

/* How long the OpenThread lock is tried for before wiping without it. */
#define OT_LOCK_TRIES    50
#define OT_LOCK_RETRY_MS 20

static void ot_lock_bounded(void)
{
#if defined(CONFIG_OPENTHREAD)
	/* k_mutex is recursive, so the CHIP thread, which already holds it,
	 * gets it at once. Bounded, not openthread_mutex_lock(): a stack
	 * wedged with the lock held must not stop the reset it is the cure
	 * for. */
	for (int i = 0; i < OT_LOCK_TRIES; i++) {
		if (openthread_mutex_try_lock() == 0) {
			return;
		}
		k_msleep(OT_LOCK_RETRY_MS);
	}
	LOG_WRN("factory reset: OpenThread lock busy, wiping without it");
#endif
}

/* Steps 1 and 2 of factory_reset.h. Returns 0 or the first error. */
static int wipe_settings(void)
{
	void *storage = NULL;
	const struct device *dev;
	off_t offset;
	size_t size;
	int rc;

	rc = settings_storage_get(&storage);
	if (rc == 0 && storage == NULL) {
		/* The backend has no storage_get hook. */
		rc = -ENOENT;
	}
	if (rc != 0) {
		LOG_ERR("factory reset: no settings storage (%d)", rc);
		return rc;
	}

#if defined(CONFIG_SETTINGS_ZMS)
	struct zms_fs *fs = storage;

	/* Read before the clear: it leaves them in place but the store
	 * not ready, and these are all the erase needs. */
	dev = fs->flash_device;
	offset = fs->offset;
	size = (size_t)fs->sector_size * fs->sector_count;
	rc = zms_clear(fs);
#else
	struct nvs_fs *fs = storage;

	dev = fs->flash_device;
	offset = fs->offset;
	size = (size_t)fs->sector_size * fs->sector_count;
	rc = nvs_clear(fs);
#endif
	if (rc != 0) {
		/* -EACCES: the store was never mounted, so nothing was written
		 * through it either. Erase anyway: the bytes are still
		 * there whatever the store thinks. */
		LOG_ERR("factory reset: clear failed (%d), erasing anyway",
			rc);
	}
	if (dev == NULL || size == 0u) {
		LOG_ERR("factory reset: settings store has no flash range");
		return -ENODEV;
	}

	/* flash_erase() first, flash_flatten() if the driver has no erase or
	 * refuses the range. Not flatten alone: with no explicit-erase cap
	 * (nRF54L RRAM) it becomes flash_fill() in CONFIG_FLASH_FILL_BUFFER_SIZE
	 * chunks, and under SOC_FLASH_NRF_RADIO_SYNC_MPSL every chunk waits for
	 * its own timeslot. The RRAM driver's erase writes the erase value over
	 * the whole range in one synchronised operation. */
	rc = flash_erase(dev, offset, size);
	if (rc == -ENOSYS || rc == -ENOTSUP || rc == -EINVAL) {
		rc = flash_flatten(dev, offset, size);
	}
	if (rc != 0) {
		LOG_ERR("factory reset: erase of %u B at 0x%lx failed (%d)",
			(unsigned int)size, (long)offset, rc);
		return rc;
	}
	LOG_WRN("factory reset: settings partition (%u B at 0x%lx) erased",
		(unsigned int)size, (long)offset);
	return 0;
}

/* Set on entry to the wipe, so the Matter fallback does not start a second
 * one beside a CHIP-thread wipe that is merely slow. */
static atomic_t wipe_started;

FUNC_NORETURN void ant_dongle_factory_reset(void)
{
	int rc;

	/* One wipe only: the Matter fallback and a CHIP-thread pass that got
	 * the thread-stack lock late can both arrive here. The loser parks;
	 * the winner reboots the chip under it. */
	if (!atomic_cas(&wipe_started, 0, 1)) {
		k_sleep(K_FOREVER);
		CODE_UNREACHABLE;
	}
	LOG_WRN("factory reset: erasing every pairing, fabric and network "
		"setting, then rebooting");
	ot_lock_bounded();

	rc = wipe_settings();
	if (rc != 0) {
		/* Rebooting is still right: the store is not ready, so the
		 * image cannot save anything until it remounts, and a repeat
		 * hold retries the wipe. */
		LOG_ERR("factory reset incomplete (%d) - rebooting; hold sw0 "
			"again to retry", rc);
	}

	/* Synchronous logging, so the lines above reach RTT before the
	 * reboot rather than dying in the deferred buffer. */
	LOG_PANIC();
	sys_reboot(SYS_REBOOT_COLD);
	CODE_UNREACHABLE;
}

#if defined(CONFIG_ANT_DONGLE_MATTER)
/*
 * The CHIP thread normally reboots within one work-queue pass. This covers a
 * CHIP thread that is wedged or never runs the item: wipe from the system work
 * queue instead, without CHIP's ordering, rather than leave a user holding a
 * button that did nothing.
 */
#define MATTER_FALLBACK_MS 5000

static void matter_fallback_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	if (atomic_get(&wipe_started) != 0) {
		/* The CHIP thread is wiping; it reboots when done. */
		return;
	}
	LOG_ERR("factory reset: the CHIP thread did not run it in %d ms - "
		"wiping from the work queue", MATTER_FALLBACK_MS);
	ant_dongle_factory_reset();
}

static K_WORK_DELAYABLE_DEFINE(matter_fallback_work, matter_fallback_fn);
#endif

void ant_dongle_factory_reset_request(void)
{
#if defined(CONFIG_ANT_DONGLE_MATTER)
	(void)k_work_schedule(&matter_fallback_work,
			      K_MSEC(MATTER_FALLBACK_MS));
	if (ant_matter_factory_reset_schedule()) {
		return;
	}
	LOG_ERR("factory reset: CHIP refused the work item - wiping here");
#endif
	ant_dongle_factory_reset();
}
