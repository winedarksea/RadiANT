/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ANT+ USB Dongle + Thread — main entry point.
 *
 * The boot sequence is apps/common/ant_dongle_main.c, byte-for-byte the same
 * one apps/dongle boots through; see apps/common/ant_dongle_main.h. What makes
 * this application different is the second wireless stack, and the whole of
 * that difference is the hook below.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "ant_dongle_main.h"

#if defined(CONFIG_ANT_DONGLE_MATTER)
/* src/matter is on this target's include path only inside CMakeLists.txt's
 * `if(CONFIG_CHIP)` block, which is exactly the condition
 * CONFIG_ANT_DONGLE_MATTER `depends on`. */
#include "ant/ant_matter.h"
#endif
#if defined(CONFIG_ANT_DONGLE_MATTER_HR_PASSENGER)
#include <radiant/radiant_matter.h>
#endif

LOG_MODULE_REGISTER(ant_dongle_thread, LOG_LEVEL_INF);

#if defined(CONFIG_OPENTHREAD)
/*
 * ADR 0011 (docs/decisions/0011-never-a-border-router.md): on one radio the
 * bridge takes a Thread leaf role only. An MTD cannot become a Router or
 * Leader; a co-processor (RCP or NCP) build is the border router's radio, a
 * different product; and the border-router features route for others. Each
 * of these is a Kconfig choice that still builds, so the refusal is here.
 * release.yml's Thread, MQTT and Matter rows also read back
 * CONFIG_OPENTHREAD_MTD=y and FTD unset from the generated .config.
 */
BUILD_ASSERT(IS_ENABLED(CONFIG_OPENTHREAD_MTD) && !IS_ENABLED(CONFIG_OPENTHREAD_FTD),
	     "ADR 0011: the bridge is a Thread MTD (leaf) only, never an FTD");
BUILD_ASSERT(!IS_ENABLED(CONFIG_OPENTHREAD_COPROCESSOR),
	     "ADR 0011: no OpenThread co-processor (RCP/NCP) build on the ANT radio");
BUILD_ASSERT(!IS_ENABLED(CONFIG_OPENTHREAD_BORDER_ROUTER) && !IS_ENABLED(CONFIG_OPENTHREAD_BORDER_ROUTING) &&
		     !IS_ENABLED(CONFIG_OPENTHREAD_ZEPHYR_BORDER_ROUTER) &&
		     !IS_ENABLED(CONFIG_OPENTHREAD_BORDER_AGENT),
	     "ADR 0011: never a border router or border agent on the ANT radio");
#endif

/*
 * Overrides the weak default in apps/common/ant_dongle_main.c. Runs after
 * radiant_ant_init() has succeeded and before the transport comes up.
 *
 * AFTER radiant_ant_init() is the whole reason the hook is at that point rather than
 * in main(): the radio backend holds an explicit HFXO request that is
 * load-bearing - without it the 1 MHz timebase runs 0.42 % fast on the
 * internal RC between timeslots, invisible in any counter.
 *
 * Failures here are logged, not fatal: ANT+ with no second stack beats
 * refusing to boot.
 *
 * The LOG_INF lines are not decoration. A weak override that failed to take
 * (a signature typo is the classic way) is otherwise completely silent, since
 * the default does nothing and boots fine; these lines are what proves on the
 * console that this file, and not the default, is what ran.
 */
void ant_dongle_post_radio_init(void)
{
#if defined(CONFIG_ANT_DONGLE_MATTER)
	/*
	 * Package E6. THIS RETURNS IMMEDIATELY, AND THAT IS A REQUIREMENT
	 * RATHER THAN AN OPTIMISATION. This hook runs before
	 * usb_ant_class_init(), so anything that blocks here delays USB
	 * enumeration - and a dongle that has not enumerated is a dongle that
	 * looks broken. thread.conf:60-75 records what that cost the last time
	 * (31.04 s in net_config_init(), read as a hung board by a human and by
	 * ant_verify.py in the same session).
	 *
	 * ant_matter_start() therefore only creates a thread;
	 * Nrf::Matter::PrepareServer(), the explicitly-blocking StartServer()
	 * and the application task loop are all on the far side of it. See
	 * src/matter/matter_app.cpp.
	 */
#if defined(CONFIG_ANT_DONGLE_MATTER_HR_PASSENGER)
	/* docs/radiant-bridge.md section 8.3b, opted into by Kconfig. Before
	 * the Matter task starts, so the first heart-rate sample the bridge
	 * pump drains already finds the row. */
	radiant_matter_set_hr_passenger(true);
	LOG_INF("Matter: raw heart rate published as a Flow Sensor (8.3b)");
#endif
	LOG_INF("starting Matter application task");
	if (ant_matter_start() != 0) {
		LOG_ERR("Matter application task not started - this image will "
			"bridge nothing to Thread");
	}
#endif
}

int main(void)
{
	return ant_dongle_main_run();
}
