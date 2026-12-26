/* SPDX-License-Identifier: Apache-2.0 */
/*
 * hrm_bench.c - the bench console (CONFIG_HRM_BENCH_SHELL): `hrm status`, and
 * on a UF2 board `hrm uf2`, which reboots into the bootloader. The app logs its
 * device number and its Bluetooth state once, at boot, and a board whose console
 * is its own USB port is not enumerated yet by then: a host has to be able to ask.
 */

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#if defined(CONFIG_HRM_BLE_HRS)
#include <zephyr/bluetooth/bluetooth.h>
#include <radiant/radiant_ble_adv.h>
#endif

#include "hrm_bench.h"

static uint16_t bench_devnum;

void hrm_bench_set_device(uint16_t devnum)
{
	bench_devnum = devnum;
}

/*
 * How often advertising has begun. radiant_ble_adv.c calls bt_le_adv_start() for
 * every start, and again and again as a watchdog; it answers 0 only if
 * advertising was not running. So a count that has moved between two `hrm status`
 * means a stop in between, which the state on its own does not show. The linker
 * sends the calls here (CMakeLists.txt).
 */
static atomic_t adv_starts;

#if defined(CONFIG_HRM_BLE_HRS)
int __real_bt_le_adv_start(const struct bt_le_adv_param *param, const struct bt_data *ad,
			   size_t ad_len, const struct bt_data *sd, size_t sd_len);

int __wrap_bt_le_adv_start(const struct bt_le_adv_param *param, const struct bt_data *ad,
			   size_t ad_len, const struct bt_data *sd, size_t sd_len)
{
	const int err = __real_bt_le_adv_start(param, ad, ad_len, sd, sd_len);

	if (err == 0) {
		atomic_inc(&adv_starts);
	}
	return err;
}
#endif

/* tools/ant_two_master.py reads this line. */
static const char *bluetooth(void)
{
#if defined(CONFIG_HRM_BLE_HRS)
	if (!bt_is_ready()) {
		return "failed";
	}
	return radiant_ble_adv_is_active() ? "advertising" : "idle";
#else
	return "none";
#endif
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "hrm: device #%u bluetooth %s starts %u up %u ms", bench_devnum,
		    bluetooth(), (unsigned)atomic_get(&adv_starts), (unsigned)k_uptime_get_32());
	return 0;
}

SHELL_SUBCMD_SET_CREATE(hrm_cmds, (hrm));
SHELL_SUBCMD_ADD((hrm), status, NULL, "device number (0: not on the air), Bluetooth, advertising starts, uptime",
		 cmd_status, 1, 0);
SHELL_CMD_REGISTER(hrm, &hrm_cmds, "Heart-rate node", NULL);

#if defined(CONFIG_HRM_UF2_REBOOT)
#include <zephyr/drivers/uart.h>
#include <zephyr/fatal.h>
#include <zephyr/init.h>
#include <zephyr/sys/reboot.h>
#include <hal/nrf_power.h>

/* DFU_MAGIC_UF2_RESET in the Adafruit nRF52 bootloader: it reads GPREGRET at
 * reset and stays in UF2 mode. */
static FUNC_NORETURN void uf2_reboot(void)
{
	NRF_POWER->GPREGRET = 0x57u;
	sys_reboot(SYS_REBOOT_COLD);
}

/* In the shell's own thread, so not behind the system workqueue. */
static int cmd_uf2(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "rebooting into the UF2 bootloader");
	k_msleep(200);
	uf2_reboot();
	return 0;
}
SHELL_SUBCMD_ADD((hrm), uf2, NULL, "reboot into the UF2 bootloader", cmd_uf2, 1, 0);

/*
 * The way back that needs no thread: the host opens the port at 1200 baud and
 * lets DTR go, as for an Arduino board. Polled from the timer interrupt, from
 * before main() on. The shell is the lowest thread of the image, and the
 * scheduler's own thread above it never sleeps when a radio backend refuses
 * every operation at once: with the null backend the port was there, and
 * `hrm uf2` did nothing (2026-12-26, a Feather lost until its button).
 */
#define TOUCH_BAUD    1200u
#define TOUCH_POLL_MS 100

static void touch_poll(struct k_timer *timer)
{
	static const struct device *const port = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
	static bool held; /* DTR seen up at 1200 baud: only its fall counts */
	uint32_t baud = 0u;
	uint32_t dtr = 0u;

	ARG_UNUSED(timer);
	(void)uart_line_ctrl_get(port, UART_LINE_CTRL_BAUD_RATE, &baud);
	(void)uart_line_ctrl_get(port, UART_LINE_CTRL_DTR, &dtr);
	if (baud != TOUCH_BAUD) {
		held = false;
	} else if (dtr != 0u) {
		held = true;
	} else if (held) {
		uf2_reboot();
	}
}
static K_TIMER_DEFINE(touch_timer, touch_poll, NULL);

static int touch_start(void)
{
	k_timer_start(&touch_timer, K_MSEC(TOUCH_POLL_MS), K_MSEC(TOUCH_POLL_MS));
	return 0;
}
SYS_INIT(touch_start, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEVICE);

/* A crash ends in the bootloader too: halted, or crashing again at every start,
 * the board would need its button. No LOG_PANIC(): it may wait for the USB port. */
void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
	ARG_UNUSED(reason);
	ARG_UNUSED(esf);
	uf2_reboot();
}
#endif
