/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provenance: clean-room. See act.h.
 *
 * Common part of the Phase 0B spike: the press line, the tag, the shell root.
 */
#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/shell/shell.h>
#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>
#include <radiant/radiant_sec.h>

#include "act.h"

const char *const act_link_names[LINK_COUNT] = {
	"ack", "burst2", "burst3", "cold", "b1", "b3", "ri", "bw",
};

uint16_t act_dev_num = ACT_DEV_NUM;
uint8_t act_freq = ACT_FREQ;

int act_link_parse(const char *s)
{
	for (int i = 0; i < LINK_COUNT; i++) {
		if (strcmp(s, act_link_names[i]) == 0) {
			return i;
		}
	}
	return -EINVAL;
}

/* A fixed spike key: the experiment measures the cost of the check, not
 * the secrecy of the key. */
static const uint8_t spike_key_raw[16] = {
	0x30, 0x42, 0x2d, 0x61, 0x63, 0x74, 0x2d, 0x6c,
	0x61, 0x74, 0x65, 0x6e, 0x63, 0x79, 0x2d, 0x31,
};
static struct radiant_sec_key spike_key;
static bool key_ok;

int act_tag(const uint8_t *msg, size_t len, uint8_t *out, size_t n)
{
	uint8_t full[RADIANT_SEC_BLOCK_BYTES];

	if (!key_ok || n > sizeof(full) ||
	    radiant_sec_cmac(&spike_key, msg, len, full) != 0) {
		return -EIO;
	}
	memcpy(out, full, n);
	return 0;
}

int act_tag_check(const uint8_t *msg, size_t len, const uint8_t *tag, size_t n)
{
	uint8_t want[RADIANT_SEC_BLOCK_BYTES];

	if (act_tag(msg, len, want, n) != 0) {
		return -EIO;
	}
	return radiant_sec_ct_equal(want, tag, n) ? 0 : -EACCES;
}

/* ── Press line ────────────────────────────────────────────────────────── */

static const struct device *const gpio0 = DEVICE_DT_GET(DT_NODELABEL(gpio0));
static struct gpio_callback line_cb_data;
static void (*line_user_cb)(void);

static void line_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	if (line_user_cb != NULL) {
		line_user_cb();
	}
}

int line_init(bool output)
{
	if (!device_is_ready(gpio0)) {
		return -ENODEV;
	}
	if (output) {
		return gpio_pin_configure(gpio0, CONFIG_ACT_PRESS_PIN, GPIO_OUTPUT_INACTIVE);
	}
	return gpio_pin_configure(gpio0, CONFIG_ACT_PRESS_PIN, GPIO_INPUT | GPIO_PULL_DOWN);
}

void line_set(int v)
{
	(void)gpio_pin_set_raw(gpio0, CONFIG_ACT_PRESS_PIN, v);
}

int line_get(void)
{
	return gpio_pin_get_raw(gpio0, CONFIG_ACT_PRESS_PIN);
}

int line_irq(bool on, void (*cb)(void))
{
	if (!on) {
		return gpio_pin_interrupt_configure(gpio0, CONFIG_ACT_PRESS_PIN,
						    GPIO_INT_DISABLE);
	}
	line_user_cb = cb;
	gpio_init_callback(&line_cb_data, line_isr, BIT(CONFIG_ACT_PRESS_PIN));
	(void)gpio_add_callback(gpio0, &line_cb_data);
	return gpio_pin_interrupt_configure(gpio0, CONFIG_ACT_PRESS_PIN,
					    GPIO_INT_EDGE_RISING);
}

/* ── Shell root ────────────────────────────────────────────────────────── */

#if defined(CONFIG_ACT_UF2_REBOOT)
#include <zephyr/sys/reboot.h>
#include <hal/nrf_power.h>

static void uf2_reboot_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	NRF_POWER->GPREGRET = 0x57u;   /* DFU_MAGIC_UF2_RESET */
	sys_reboot(SYS_REBOOT_COLD);
}
static K_WORK_DELAYABLE_DEFINE(uf2_reboot_work, uf2_reboot_fn);

static int cmd_uf2(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "rebooting into the UF2 bootloader");
	k_work_schedule(&uf2_reboot_work, K_MSEC(200));
	return 0;
}
SHELL_SUBCMD_ADD((act), uf2, NULL, "reboot into the UF2 bootloader", cmd_uf2, 1, 0);
#endif

SHELL_SUBCMD_SET_CREATE(act_cmds, (act));
SHELL_CMD_REGISTER(act, &act_cmds, "Phase 0B transport spike", NULL);

extern int role_init(void);

static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

int main(void)
{
	int rc;

	key_ok = radiant_sec_key_import(&spike_key, spike_key_raw, 128u) == 0;
	rc = radiant_ant_init();
	if (rc == 0) {
		rc = radiant_ant_network_address_set(ACT_NET, ant_plus_key);
	}
	if (rc != 0) {
		printk("act: radiant init failed 0x%02x\n", rc);
		return 0;
	}
	rc = role_init();
	printk("act: %s ready (rc %d, key %d)\n",
	       IS_ENABLED(CONFIG_ACT_ROLE_COMPONENT) ? "component" : "remote", rc, key_ok);
	return 0;
}
