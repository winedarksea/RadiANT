/* SPDX-License-Identifier: Apache-2.0 */
/*
 * safe_nrf52.c - the Pro Micro safety net for the provenance self-test. The
 * board has no button, so every failure has to end in the UF2 bootloader,
 * never in a hung or boot-looping image. Ported from the phase 0 spike
 * (radiant/spike/prov_crypto/src/spike_safe_nrf52.c at commit d2dbdc33,
 * local tag archive/prov-spike).
 *
 * Provenance: nRF52840 Product Specification (POWER.RESETREAS, GPREGRET; the
 * WDT, which only a reset other than a soft reset stops); the Adafruit nRF52
 * bootloader's published source (DFU_MAGIC_UF2_RESET = 0x57 read from
 * GPREGRET; RESETREAS is read but never cleared by it; it does not feed a
 * running WDT); Zephyr watchdog and UART line-control APIs.
 *
 * Routes, all ending in the bootloader:
 *   1. Early boot: RESETREAS says DOG or LOCKUP -> clear it, GPREGRET = 0x57,
 *      soft reset (after a WDT reset the WDT is stopped).
 *   2. Watchdog (4 s), fed by a thread above the provenance worker.
 *   3. Fatal error: with the WDT running, spin until it fires; before it
 *      runs, GPREGRET = 0x57 and soft reset.
 *   4. `bootloader` on the shell, or the host opening the console at 1200
 *      baud: stop feeding (the WDT then does route 1), or soft reset if the
 *      WDT is not running.
 * Only built for the nRF52840 (the other boards have a debugger).
 */

#include <zephyr/kernel.h>

#if defined(CONFIG_SOC_NRF52840) && defined(CONFIG_WATCHDOG)

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/fatal.h>
#include <zephyr/init.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/printk.h>

#include <hal/nrf_power.h>
#include <cmsis_core.h>

#define UF2_GPREGRET_MAGIC 0x57u
#define WDT_TIMEOUT_MS     4000u
#define WDT_FEED_PRIO      (CONFIG_RADIANT_SEC_PROVENANCE_PRIORITY - 1)

static uint32_t boot_resetreas;
static volatile bool wdt_running;
static volatile bool want_bootloader;

static void soft_reset_to_bootloader(void)
{
	NRF_POWER->GPREGRET = UF2_GPREGRET_MAGIC;
	NVIC_SystemReset();
}

static int safe_early(void)
{
	uint32_t rr = NRF_POWER->RESETREAS;

	boot_resetreas = rr;
	NRF_POWER->RESETREAS = rr;
	if ((rr & (POWER_RESETREAS_DOG_Msk | POWER_RESETREAS_LOCKUP_Msk)) != 0u) {
		soft_reset_to_bootloader();
	}
	return 0;
}

SYS_INIT(safe_early, EARLY, 0);

void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
	ARG_UNUSED(esf);
	if (!wdt_running) {
		soft_reset_to_bootloader();
	}
	printk("PVSELF fatal reason=%u -> bootloader via watchdog\n", reason);
	(void)arch_irq_lock();
	for (;;) {
	}
}

static const struct device *const wdt = DEVICE_DT_GET(DT_NODELABEL(wdt0));
static const struct device *const con = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
static int wdt_chan = -1;

static void feeder(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		uint32_t baud = 0;

		if (device_is_ready(con) &&
		    uart_line_ctrl_get(con, UART_LINE_CTRL_BAUD_RATE, &baud) == 0 &&
		    baud == 1200u) {
			want_bootloader = true;
		}
		if (want_bootloader) {
			if (!wdt_running) {
				soft_reset_to_bootloader();
			}
		} else if (wdt_running) {
			(void)wdt_feed(wdt, wdt_chan);
		}
		k_msleep(250);
	}
}

K_THREAD_DEFINE(pvself_wdt, 768, feeder, NULL, NULL, NULL, WDT_FEED_PRIO, 0, 0);

static int safe_wdt_init(void)
{
	struct wdt_timeout_cfg cfg = {
		.window = { .min = 0, .max = WDT_TIMEOUT_MS },
		.callback = NULL,
		.flags = WDT_FLAG_RESET_SOC,
	};

	if (!device_is_ready(wdt)) {
		return 0;
	}
	wdt_chan = wdt_install_timeout(wdt, &cfg);
	if (wdt_chan < 0) {
		return 0;
	}
	if (wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG) == 0) {
		wdt_running = true;
	}
	return 0;
}

SYS_INIT(safe_wdt_init, APPLICATION, 10);

static int cmd_bootloader(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "PVSELF bootloader via %s within %u ms",
		    wdt_running ? "watchdog" : "soft reset", WDT_TIMEOUT_MS + 500u);
	want_bootloader = true;
	return 0;
}

static int cmd_safe(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "PVSELF safe resetreas=0x%08x wdt_running=%d wdt_timeout_ms=%u",
		    boot_resetreas, wdt_running ? 1 : 0, WDT_TIMEOUT_MS);
	return 0;
}

static int cmd_crash(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "PVSELF crash: k_oops now");
	k_msleep(100);
	k_oops();
	return 0;
}

SHELL_CMD_REGISTER(bootloader, NULL, "reboot into the UF2 bootloader", cmd_bootloader);
SHELL_STATIC_SUBCMD_SET_CREATE(pvself_safe_cmds,
	SHELL_CMD(status, NULL, "reset reason and watchdog state", cmd_safe),
	SHELL_CMD(crash, NULL, "k_oops (tests the fatal route)", cmd_crash),
	SHELL_SUBCMD_SET_END
);
SHELL_CMD_REGISTER(safe, &pvself_safe_cmds, "Pro Micro safety net", NULL);

#endif
