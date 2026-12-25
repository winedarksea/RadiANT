/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spectrum_tx: ANT frames one after another, for a spectrum analyser.
 *
 * Provenance: clean-room. Written from radiant_radio_hal.h, radiant_frame.h
 * and this repository's archive/spikes/phy_ladder (the build guard and the
 * frame path). Nothing here derives from sdk-ant or an ANT+ profile document.
 *
 * The measurement (docs/radiant-link-review.md, "Measure it with a low-cost
 * analyser") compares the spectrum of RadiANT's 1 Mbit/s frames in the nRF
 * RADIO's Nrf_1Mbit mode (CONFIG_RADIANT_NRF_TX_BLE_1MBIT=n, which must be
 * said) with the same frames in Ble_1Mbit mode (=y, the default) and with a
 * BLE reference. An analyser needs
 * the transmitter on for as much of the time as possible, so this drives the
 * backend HAL directly (radiant_radio_tx()), with no scheduler and no channel:
 * each transmit's completion arms the next one at the backend's minimum arm
 * lead. The frame is an ordinary ANT broadcast (control 0x0A, ANT+ network
 * address), so a Garmin stick decodes it: that is the check that the mode
 * under measurement is still ANT.
 *
 * ANT does not whiten its data, so the spectrum can depend on the bits.
 * `pay` chooses the eight payload bytes: all zero, all one, 0x55, a PRBS9
 * stream, or a heart-rate page. The address, the header and the CRC are the
 * rest of each frame whatever the payload. `pay ble` sends another frame
 * instead, the BLE reference (ble_ref.h): only in the Ble_1Mbit build, since
 * BLE's packet in another modulation is no reference.
 *
 * Shell commands: rf <2..80>, pwr <dBm>, pay zero|ones|alt|prbs|hr|ble,
 * start, stop, stats [reset]; uf2 on the Feather.
 */

#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include <radiant/radiant_frame.h>
#include <radiant/radiant_radio_hal.h>

#include "ble_ref.h"

#include <hal/nrf_radio.h>

#if defined(CONFIG_BUILD_OUTPUT_UF2)
#include <zephyr/sys/reboot.h>
#include <hal/nrf_power.h>
#endif

BUILD_ASSERT(IS_ENABLED(CONFIG_RADIANT_BACKEND_NRF),
	     "spectrum_tx transmits: CONFIG_RADIANT_BACKEND_NRF did not take (it "
	     "depends on an nRF52 or nRF54L SoC), and the null backend sends nothing");
BUILD_ASSERT(!IS_ENABLED(CONFIG_BT), "the nrf backend owns the RADIO outright");

/* The frame's channel ID. Device type 0x60 and a number no other bench
 * program uses, so a stick can open a slave on exactly this source. */
#define ST_DEVNUM   0x5EC7u
#define ST_DEVTYPE  0x60u
#define ST_TT       0x05u

/* On top of the backend's minimum arm lead, so a callback that runs a little
 * late does not see its arm refused with ETIME. */
#define ST_SLACK_US 30u

enum pattern { PAT_ZERO, PAT_ONES, PAT_ALT, PAT_PRBS, PAT_HR, PAT_BLE, PAT_COUNT };
static const char *const pat_name[PAT_COUNT] = {"zero", "ones", "alt", "prbs", "hr", "ble"};

static const struct radiant_channel_id st_id = {
	.device_number = ST_DEVNUM,
	.device_type = ST_DEVTYPE,
	.trans_type = ST_TT,
};

static const struct radiant_radio_caps *caps;

/* Settings, read when each frame is built. */
static volatile uint8_t st_rf = 57u;
static volatile int8_t st_dbm;
static volatile enum pattern st_pat = PAT_PRBS;
static volatile bool st_running;
/* An arm accepted and its terminal event not yet in: only the TX callback
 * arms then. */
static volatile bool in_flight;

/* Counters. */
static volatile uint32_t n_sent;
static volatile uint32_t n_failed;
static volatile uint32_t n_refused;
static volatile int last_refusal;
/* The RADIO's MODE register as the last transmit left it, -1 before the first:
 * what was sent, where the Kconfig symbol only says what was meant. */
static volatile int radio_mode = -1;
static int64_t t_start_ms;
static uint32_t sent_at_start;

static uint16_t prbs = 0x1FFu;  /* PRBS9 (x^9 + x^5 + 1), never all zero */
static uint8_t hr_count;

/* The backend reads the body until the terminal event, which is when the next
 * one is built, so one buffer is enough. */
static struct radiant_frame_wire wire;
static uint8_t ble_body[BLE_REF_BODY_LEN];

static K_SEM_DEFINE(rearm_sem, 0, 1);

static uint8_t prbs_byte(void)
{
	uint8_t b = 0u;

	for (int i = 0; i < 8; i++) {
		uint16_t bit = ((prbs >> 8) ^ (prbs >> 4)) & 1u;

		prbs = (uint16_t)(((prbs << 1) | bit) & 0x1FFu);
		b = (uint8_t)((b << 1) | bit);
	}
	return b;
}

static void payload_fill(uint8_t *p)
{
	switch (st_pat) {
	case PAT_ZERO:
		memset(p, 0x00, 8);
		break;
	case PAT_ONES:
		memset(p, 0xFF, 8);
		break;
	case PAT_ALT:
		memset(p, 0x55, 8);
		break;
	case PAT_PRBS:
		for (int i = 0; i < 8; i++) {
			p[i] = prbs_byte();
		}
		break;
	default:
		/* A heart-rate page 4 as a strap sends it: previous beat time,
		 * beat time, beat count, 72 bpm. */
		hr_count++;
		p[0] = 0x04u;
		p[1] = 0xFFu;
		p[2] = (uint8_t)((hr_count * 853u) & 0xFFu);
		p[3] = (uint8_t)((hr_count * 853u) >> 8);
		p[4] = (uint8_t)(((hr_count + 1u) * 853u) & 0xFFu);
		p[5] = (uint8_t)(((hr_count + 1u) * 853u) >> 8);
		p[6] = hr_count;
		p[7] = 72u;
		break;
	}
}

/* Build and arm the next frame. From the TX callback (radio interrupt) or the
 * thread. Returns the HAL's result. */
static int arm_next(void)
{
	struct radiant_ctrl_fields ctrl = {.slot_opener = true};  /* 0x0A, broadcast */
	struct radiant_frame f;
	struct radiant_tx_req req;
	uint8_t payload[RADIANT_FRAME_PAYLOAD_STD];
	uint32_t op = 0u;
	int rc;

	memset(&req, 0, sizeof(req));
	req.rf_index = st_rf;
	req.power.dbm = st_dbm;
	if (st_pat == PAT_BLE) {
		uint8_t rand[BLE_REF_RAND_LEN];

		for (size_t i = 0; i < sizeof(rand); i++) {
			rand[i] = prbs_byte();
		}
		ble_ref_build(req.rf_index, rand, req.addr, ble_body);
		req.fmt = &ble_ref_fmt;
		req.addr_len = BLE_REF_ADDR_LEN;
		req.body = ble_body;
		req.body_len = BLE_REF_BODY_LEN;
	} else {
		payload_fill(payload);
		if (radiant_frame_make(&f, &st_id, &ctrl, payload, sizeof(payload)) !=
			    RADIANT_FRAME_OK ||
		    radiant_frame_encode(RADIANT_FRAME_CFG_TRACKING, radiant_net_addr_ant_plus,
					 &f, &wire) != RADIANT_FRAME_OK) {
			return RADIANT_RADIO_EINVAL;
		}
		req.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
		memcpy(req.addr, wire.addr, RADIANT_RADIO_ADDR_MAX);
		req.addr_len = wire.addr_len;
		req.body = wire.body;
		req.body_len = wire.body_len;
	}
	req.t_sync_at = radiant_radio_now() + (radiant_time_t)caps->min_arm_lead_us + ST_SLACK_US;
	rc = radiant_radio_tx(&req, &op);
	if (rc == RADIANT_RADIO_OK_RC) {
		in_flight = true;
	} else {
		n_refused++;
		last_refusal = rc;
	}
	return rc;
}

static void on_tx(const struct radiant_tx_event *evt, void *user)
{
	ARG_UNUSED(user);

	in_flight = false;
	if (evt->status == RADIANT_RADIO_STATUS_OK) {
		radio_mode = (int)nrf_radio_mode_get(NRF_RADIO);
		n_sent++;
	} else {
		n_failed++;
	}
	if (st_running && arm_next() != RADIANT_RADIO_OK_RC) {
		/* The thread tries again shortly. */
		k_sem_give(&rearm_sem);
	}
}

static void on_rx(const struct radiant_rx_event *evt, void *user)
{
	ARG_UNUSED(evt);
	ARG_UNUSED(user);
}

static const struct radiant_radio_cbs cbs = {.rx = on_rx, .tx = on_tx, .ed = NULL};

static int cmd_rf(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		long v = strtol(argv[1], NULL, 0);

		if (v < 2 || v > 80) {
			shell_error(sh, "rf 2..80 (2402..2480 MHz)");
			return -EINVAL;
		}
		st_rf = (uint8_t)v;
	}
	shell_print(sh, "rf %u (%u MHz)", st_rf, 2400u + st_rf);
	return 0;
}

static int cmd_pwr(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		st_dbm = (int8_t)strtol(argv[1], NULL, 0);
	}
	shell_print(sh, "pwr %d dBm (backend range %d..%d, clamped to it)", st_dbm,
		    caps->tx_power_min_dbm, caps->tx_power_max_dbm);
	return 0;
}

static int cmd_pay(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		int i;

		for (i = 0; i < PAT_COUNT && strcmp(argv[1], pat_name[i]) != 0; i++) {
		}
		if (i == PAT_COUNT) {
			shell_error(sh, "pay zero|ones|alt|prbs|hr|ble");
			return -EINVAL;
		}
		if (i == PAT_BLE && !IS_ENABLED(CONFIG_RADIANT_NRF_TX_BLE_1MBIT)) {
			shell_error(sh, "pay ble needs CONFIG_RADIANT_NRF_TX_BLE_1MBIT=y");
			return -ENOTSUP;
		}
		st_pat = (enum pattern)i;
	}
	shell_print(sh, "pay %s", pat_name[st_pat]);
	return 0;
}

static const char *radio_mode_name(void)
{
	switch (radio_mode) {
	case -1:
		return "none";
	case NRF_RADIO_MODE_NRF_1MBIT:
		return "Nrf_1Mbit";
	case NRF_RADIO_MODE_BLE_1MBIT:
		return "Ble_1Mbit";
	default:
		return "other";
	}
}

static int cmd_start(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (st_running) {
		shell_print(sh, "already running");
		return 0;
	}
	t_start_ms = k_uptime_get();
	sent_at_start = n_sent;
	radio_mode = -1;
	st_running = true;
	k_sem_give(&rearm_sem);
	shell_print(sh, "started: rf %u, %d dBm, pay %s", st_rf, st_dbm, pat_name[st_pat]);
	return 0;
}

static int cmd_stop(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	st_running = false;
	shell_print(sh, "stopped");
	return 0;
}

static int cmd_stats(const struct shell *sh, size_t argc, char **argv)
{
	int64_t ms = k_uptime_get() - t_start_ms;
	uint32_t sent = n_sent - sent_at_start;

	shell_print(sh,
		    "%s, rf %u, %d dBm, pay %s, %s | sent %u failed %u refused %u (last %d) | "
		    "%u frames/s over %u ms, lead %u us, MODE register %d %s",
		    IS_ENABLED(CONFIG_RADIANT_NRF_TX_BLE_1MBIT) ? "Ble_1Mbit" : "Nrf_1Mbit", st_rf,
		    st_dbm, pat_name[st_pat], st_running ? "running" : "stopped", sent, n_failed,
		    n_refused, last_refusal, (ms > 0) ? (uint32_t)((uint64_t)sent * 1000u / ms) : 0u,
		    (uint32_t)ms, caps->min_arm_lead_us + ST_SLACK_US, radio_mode,
		    radio_mode_name());
	if (argc > 1 && strcmp(argv[1], "reset") == 0) {
		t_start_ms = k_uptime_get();
		sent_at_start = n_sent;
		n_failed = 0u;
		n_refused = 0u;
		last_refusal = 0;
	}
	return 0;
}

#if defined(CONFIG_BUILD_OUTPUT_UF2)
/* DFU_MAGIC_UF2_RESET in the Adafruit nRF52 bootloader, as apps/bike_light's
 * `light uf2`: it reads GPREGRET at reset, stays in UF2 mode and clears it. */
static void uf2_reboot_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	NRF_POWER->GPREGRET = 0x57u;
	sys_reboot(SYS_REBOOT_COLD);
}

static K_WORK_DELAYABLE_DEFINE(uf2_reboot_work, uf2_reboot_fn);

static int cmd_uf2(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	st_running = false;
	shell_print(sh, "rebooting into the UF2 bootloader");
	/* Let the reply drain over CDC ACM first. */
	k_work_schedule(&uf2_reboot_work, K_MSEC(200));
	return 0;
}

SHELL_CMD_ARG_REGISTER(uf2, NULL, "reboot into the UF2 bootloader", cmd_uf2, 1, 0);
#endif

SHELL_CMD_ARG_REGISTER(rf, NULL, "[2..80]: RF channel, 2400+N MHz", cmd_rf, 1, 1);
SHELL_CMD_ARG_REGISTER(pwr, NULL, "[dBm]: transmit power", cmd_pwr, 1, 1);
SHELL_CMD_ARG_REGISTER(pay, NULL, "[zero|ones|alt|prbs|hr|ble]: payload bytes", cmd_pay, 1, 1);
SHELL_CMD_ARG_REGISTER(start, NULL, "transmit back to back", cmd_start, 1, 0);
SHELL_CMD_ARG_REGISTER(stop, NULL, "stop transmitting", cmd_stop, 1, 0);
SHELL_CMD_ARG_REGISTER(stats, NULL, "[reset]: counters and frame rate", cmd_stats, 1, 1);

int main(void)
{
	int rc = radiant_radio_init(&cbs, NULL);

	if (rc == RADIANT_RADIO_OK_RC) {
		rc = radiant_radio_enable();
	}
	caps = radiant_radio_caps_get();
	printk("spectrum_tx: %s, #%u type 0x%02x tt 0x%02x, init %d\n",
	       IS_ENABLED(CONFIG_RADIANT_NRF_TX_BLE_1MBIT) ? "Ble_1Mbit" : "Nrf_1Mbit", ST_DEVNUM,
	       ST_DEVTYPE, ST_TT, rc);

	for (;;) {
		k_sem_take(&rearm_sem, K_FOREVER);
		while (st_running) {
			/* The radio interrupt is the other place that arms: hold it
			 * off while deciding, so only one of the two ever does. */
			unsigned int key = irq_lock();
			int r = in_flight ? RADIANT_RADIO_OK_RC : arm_next();

			irq_unlock(key);
			if (r == RADIANT_RADIO_OK_RC) {
				break;
			}
			k_sleep(K_MSEC(1));
		}
	}
	return 0;
}
