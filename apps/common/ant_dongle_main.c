/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The ANT-serial dongle boot sequence — see ant_dongle_main.h for why it lives
 * here rather than in either application's own src/main.c.
 *
 * All protocol work happens in the ANT bridge thread (ant_serial_bridge.c) and
 * in radiant_ant_on_message(), which the bridge implements and the radio backend
 * calls. This just initialises the subsystems in order, then sleeps forever.
 */

#include <zephyr/kernel.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/logging/log.h>

#include "ant_dongle_main.h"
#include "ant_heartbeat_led.h"
#include "ant_reset_cause.h"
#include "ant_serial_bridge.h"
#include "ant_transport.h"
#include "app_restart.h"
#include "diag_flash_log.h"

/* The radio contract - whichever backend is compiled in behind it. Bringing
 * the stack up is the only thing the boot sequence needs from it.
 */
#include <radiant/radiant_ant.h>

/* Measured on an nRF54L15 DK, alternating builds: XTAL heard 14 broadcasts,
 * SYNTH heard none, XTAL heard 14 again. Nothing announces the failure - the
 * clock starts, radiant_ant_init() returns 0, channels open and acknowledge every
 * command, and the radio just never receives. Refused at build time rather
 * than warned about, since the warning would be read once and the silence
 * debugged forever. Mechanism not established; nRF52840 is unaffected and
 * synth.conf remains a supported fallback there.
 *
 * apps/dongle_thread needs this MORE than apps/dongle does, being nRF54-only,
 * which is one of the reasons the assert moved here with the rest of the boot
 * sequence rather than staying behind in one application's main.c.
 */
BUILD_ASSERT(!(IS_ENABLED(CONFIG_CLOCK_CONTROL_NRF_K32SRC_SYNTH) &&
	       IS_ENABLED(CONFIG_SOC_COMPATIBLE_NRF54LX)),
	     "A synthesized low-frequency clock does not keep ANT's timing on "
	     "nRF54L. The build boots and hears nothing. This part needs a real "
	     "32.768 kHz crystal; see synth.conf.");

/* Registered here rather than in either application's main.c, and deliberately
 * still called `ant_dongle`: this is the name apps/dongle's boot log has always
 * carried, and nothing should have to re-learn a log prefix because a function
 * moved between files. apps/dongle_thread's boot line differs in its text
 * (CONFIG_ANT_DONGLE_MAIN_BANNER), not in its module.
 */
LOG_MODULE_REGISTER(ant_dongle, LOG_LEVEL_INF);

/* The default post-radio hook: nothing. See the header for why it is weak. */
__weak void ant_dongle_post_radio_init(void)
{
}

/*
 * The UF2 bootloader ejects its mass-storage drive and soft-resets into this
 * image. macOS needs a moment to finish that detach; enumerating into the gap
 * leaves the dongle unusable until replugged. That race only exists right
 * after a flash - a cold plug has nothing to detach from, so RESETREAS
 * distinguishes the cases (software reset vs. power-on vs. pin reset) and
 * only the former waits. RESETREAS latches until cleared; ant_reset_cause()
 * clears it on its first read, or the wait would never be skipped again.
 *
 * On a board with no UF2 bootloader (every apps/dongle_thread P4 gate board)
 * CONFIG_ANT_DONGLE_UF2_SETTLE_MS may be 0 and this is a no-op; it stays
 * compiled so a USB-capable board built from either application behaves the
 * same way.
 */
static void settle_after_uf2_bootloader(bool cause_known, uint32_t cause)
{
	if (CONFIG_ANT_DONGLE_UF2_SETTLE_MS == 0) {
		return;
	}

	if (cause_known) {
		/* Power-on reset leaves RESETREAS empty and is the only cause
		 * guaranteeing no mass-storage device preceded us. Every other
		 * cause (bootloader jump, or RESET pressed while the drive is
		 * still mounted) can race, so both wait.
		 */
		if (cause == 0) {
			return;
		}

		LOG_INF("settling %d ms for the bootloader",
			CONFIG_ANT_DONGLE_UF2_SETTLE_MS);
	}

	/* Wait unconditionally if the reset cause could not be established,
	 * rather than assume a cold boot and risk the race.
	 */
	k_sleep(K_MSEC(CONFIG_ANT_DONGLE_UF2_SETTLE_MS));
}

int ant_dongle_main_run(void)
{
	int ret;
	uint32_t cause;
	/* Read and cleared here, first, and cached for everyone after: the
	 * settle below, and the bridge's boot STARTUP. See ant_reset_cause.h. */
	bool cause_known = ant_reset_cause(&cause);

	/* Every boot, not only the ones that settle: a board that rebooted
	 * itself mid-session is otherwise indistinguishable on the console from
	 * one that was power-cycled. */
	if (cause_known) {
		LOG_INF("reset cause 0x%08x", cause);
	} else {
		LOG_INF("reset cause unknown (no hwinfo)");
	}
	/* Says so when the last run ended in a crash (CONFIG_APP_RESTART). */
	(void)app_restart_begin();

	/* Credentials that must never reach a user, named on every boot so an
	 * RTT log says which kind of image produced it. Both symbols live in
	 * apps/dongle_thread/Kconfig (see their help); every other app has
	 * neither, and IS_ENABLED() reads an undefined symbol as off. */
	if (IS_ENABLED(CONFIG_ANT_DONGLE_BENCH_THREAD_CREDENTIALS)) {
		LOG_WRN("fixed bench Thread network, do not deploy");
	}
	if (IS_ENABLED(CONFIG_ANT_DONGLE_TEST_MATTER_CREDENTIALS)) {
		LOG_WRN("test DAC and default passcode (20202021): Matter test "
			"credentials, see docs/decisions.md#adr-0027");
	}

	settle_after_uf2_bootloader(cause_known, cause);

	LOG_INF("%s starting", CONFIG_ANT_DONGLE_MAIN_BANNER);

	/* ANT/MPSL must own clock startup before USB asks for the HFXO.
	 * If usb_enable() runs first on this target, USB can hang or fail to
	 * enumerate because the clock path is not fully initialized yet. */
	ret = radiant_ant_init();
	if (ret) {
		LOG_ERR("radiant_ant_init failed: %d", ret);
		(void)diag_flash_log_flush();
		return ret;
	}
	LOG_INF("radiant_ant_init ok");

	/* Weak; a no-op unless the application overrode it. See the header for
	 * why it is placed exactly here (the backend's HFXO request) and why
	 * failure inside it is the application's business, not this file's.
	 */
	ant_dongle_post_radio_init();

	usb_ant_class_init();
	LOG_INF("usb_ant_class_init ok");

	/* The bridge owns ANT event forwarding: it defines radiant_ant_on_message(),
	 * which the radio backend calls. Nothing is registered.
	 */
	ret = ant_serial_bridge_init();
	if (ret) {
		LOG_ERR("ant_serial_bridge_init failed: %d", ret);
		(void)diag_flash_log_flush();
		return ret;
	}
	LOG_INF("ant_serial_bridge_init ok");

	/* Whichever of the three transports was compiled in. On a USB build
	 * this enumerates; on a UART build it opens the port. Anything
	 * stack-specific that has to happen first — the bcdDevice override, the
	 * USBD descriptor and configuration registration — belongs to the
	 * transport and is done in there.
	 */
	LOG_INF("enabling transport");
	ret = ant_transport_enable();
	if (ret) {
		LOG_ERR("ant_transport_enable failed: %d", ret);
		(void)diag_flash_log_flush();
		return ret;
	}

	LOG_INF("transport up");

	/* After the transport, never before: a UART write before
	 * ant_transport_enable() is refused (-ENODEV). A no-op on USB builds. */
	ant_serial_bridge_announce_boot();

	(void)diag_flash_log_flush();

	/* The heartbeat owns the main thread from here; it never returns. See
	 * apps/common/ant_heartbeat_led.h - the pattern, the activity mode and
	 * the off-switch all live behind that one call, and a board with no
	 * led0 alias gets a thread that sleeps.
	 */
	ant_heartbeat_led_run();

	return 0;
}
