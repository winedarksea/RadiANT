/* SPDX-License-Identifier: Apache-2.0 */
/* ANT+ 0x77 simulated weighing scale with optional signed provenance. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/reboot.h>
#if defined(CONFIG_SCALE_BLE)
#include "scale_ble.h"
#endif

#include <radiant/radiant_ant.h>
#include <radiant/radiant_product.h>
#include <radiant/radiant_profile_provenance.h>
#include <radiant/radiant_profile_scale.h>
#include <radiant/radiant_sec_provenance.h>
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
#include <radiant/radiant_node_provenance.h>
#endif

#include "node_clock.h"
#include "scale_provenance.h"

LOG_MODULE_REGISTER(scale, CONFIG_LOG_DEFAULT_LEVEL);

#define SCALE_CHANNEL 0u
#define ANT_NETWORK 0u
#define ANT_RF_FREQ 57u
#define ANT_TRANS_TYPE 5u
#define WAKE_HOLD_MS 30000u
#define WAKE_CAP_MS 120000u
#define HOUSEKEEP_MS 1000u
#define STABILITY_HOLD_MS 2000u

static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

static struct radiant_profile_scale profile;
static struct k_spinlock profile_lock;
enum channel_state { CH_CLOSED = 0, CH_OPEN, CH_CLOSING };
static atomic_t channel_state = ATOMIC_INIT(CH_CLOSED);
static uint32_t tx_slots;
static bool awake = true;
static bool reopen_after_close;
static bool stepped_on;
static bool stable;
static bool unloaded_between = true;
static bool loaded_tare;
static bool zeroed_unloaded_boot = true;
static bool have_reading; /* a stable reading is held for broadcast */
static uint16_t load_kg_100;
static uint64_t stepped_at;
static uint64_t stable_at;
static uint64_t zero_at;
static uint32_t last_activity_ms;
static uint32_t wake_started_ms;
static void sleep_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(sleep_work, sleep_work_fn);
static void reading_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(reading_work, reading_work_fn);
static void profile_weight_update(uint16_t value);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static void shell_hex(const struct shell *sh, const char *label, const uint8_t *data, size_t len)
{
	char line[2u * RADIANT_SEC_PROV_CERT_BYTES + 1u];
	size_t pos = 0u;
	for (size_t i = 0; i < len; i++) {
		pos += (size_t)snprintk(line + pos, sizeof(line) - pos, "%02x", data[i]);
	}
	line[pos] = '\0';
	shell_print(sh, "%s%s", label, line);
}

static int cmd_prov_pubkey(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t pub[RADIANT_SEC_PROV_PUB_C_BYTES];
	ARG_UNUSED(argc); ARG_UNUSED(argv);
	if (radiant_node_provenance_pubkey(pub) != RADIANT_SEC_OK) {
		shell_error(sh, "device key unavailable");
		return -ENOENT;
	}
	shell_hex(sh, "", pub, sizeof(pub));
	return 0;
}

static int cmd_prov_cert(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t cert[RADIANT_SEC_PROV_CERT_BYTES];
	int rc;

	if (argc == 1u) {
		if (!radiant_sec_prov_cert(cert)) {
			shell_print(sh, "no certificate");
			return 0;
		}
		shell_hex(sh, "", cert, sizeof(cert));
		return 0;
	}
	if (strlen(argv[1]) != 2u * sizeof(cert)) {
		shell_error(sh, "certificate must be 240 hex digits");
		return -EINVAL;
	}
	for (size_t i = 0; i < sizeof(cert); i++) {
		int hi = hex_nibble(argv[1][2u * i]);
		int lo = hex_nibble(argv[1][2u * i + 1u]);
		if (hi < 0 || lo < 0) {
			shell_error(sh, "certificate is not hex");
			return -EINVAL;
		}
		cert[i] = (uint8_t)((hi << 4) | lo);
	}
	uint8_t pub[RADIANT_SEC_PROV_PUB_C_BYTES];
	if (radiant_node_provenance_pubkey(pub) != RADIANT_SEC_OK ||
	    radiant_sec_prov_cert_check(cert, pub) != RADIANT_SEC_OK ||
	    cert[22] != RADIANT_PROFILE_PROV_CLASS_SCALE || cert[15] != 0x04u) {
		shell_error(sh, "certificate must match this key and name scale class/profile 0x77 only");
		return -EINVAL;
	}
	shell_print(sh, "closing channel before writing the scale certificate");
	radiant_node_provenance_quiesce();
	if (atomic_get(&channel_state) == CH_OPEN) {
		atomic_set(&channel_state, CH_CLOSING);
		(void)radiant_ant_channel_close(SCALE_CHANNEL);
	}
	for (int i = 0; i < 100 && !radiant_ant_provenance_radio_quiet(); i++) {
		k_sleep(K_MSEC(20));
	}
	rc = radiant_node_provenance_cert_replace(cert);
	if (rc != RADIANT_SEC_OK) {
		shell_error(sh, "certificate write failed: %d; reboot to resume", rc);
		return rc;
	}
	shell_print(sh, "certificate stored; rebooting");
	k_sleep(K_MSEC(100));
	sys_reboot(SYS_REBOOT_COLD);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(scale_prov_cmds,
	SHELL_CMD_ARG(pubkey, NULL, "device public key for certificate issuance", cmd_prov_pubkey, 1, 0),
	SHELL_CMD_ARG(cert, NULL, "cert [240 hex digits]: read or replace certificate", cmd_prov_cert, 1, 1),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(prov, &scale_prov_cmds, "scale provenance provisioning", NULL);
#endif

static int channel_configure(void)
{
	radiant_ant_err_t rc;

	rc = radiant_ant_channel_assign(SCALE_CHANNEL, RADIANT_WIRE_CHANNEL_TYPE_MASTER,
					ANT_NETWORK, 0u);
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_id_set(SCALE_CHANNEL, CONFIG_SCALE_DEVICE_NUMBER,
						RADIANT_PROFILE_SCALE_DEVICE_TYPE, ANT_TRANS_TYPE);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_period_set(SCALE_CHANNEL, RADIANT_PROFILE_SCALE_PERIOD);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_radio_freq_set(SCALE_CHANNEL, ANT_RF_FREQ);
	}
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("channel setup failed: %d", (int)rc);
		return -EIO;
	}
	return 0;
}

static int channel_wake(void)
{
	if (atomic_get(&channel_state) == CH_CLOSING) {
		reopen_after_close = true;
		return 0;
	}
	if (atomic_get(&channel_state) == CH_OPEN) {
		return 0;
	}
	atomic_set(&channel_state, CH_OPEN);
	if (radiant_ant_channel_open(SCALE_CHANNEL) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		atomic_set(&channel_state, CH_CLOSED);
		LOG_ERR("channel reopen failed");
		return -EIO;
	}
	return 0;
}

static bool provenance_busy(void)
{
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	return radiant_node_provenance_tx_pending();
#else
	return false;
#endif
}

static void sleep_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
#if defined(CONFIG_SCALE_BLE)
	scale_ble_tick(awake);
#endif
	uint32_t now = k_uptime_get_32();
	bool cap_expired = (uint32_t)(now - wake_started_ms) >= WAKE_CAP_MS;
	if (!cap_expired && (stepped_on || provenance_busy() ||
	    (uint32_t)(now - last_activity_ms) < WAKE_HOLD_MS)) {
		(void)k_work_reschedule(&sleep_work, K_MSEC(HOUSEKEEP_MS));
		return;
	}
	if (atomic_cas(&channel_state, CH_OPEN, CH_CLOSING)) {
		if (radiant_ant_channel_close(SCALE_CHANNEL) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			atomic_set(&channel_state, CH_OPEN);
			(void)k_work_reschedule(&sleep_work, K_MSEC(HOUSEKEEP_MS));
			return;
		}
		LOG_INF("sleeping after %u ms awake", WAKE_HOLD_MS);
	}
	awake = false;
	(void)k_work_reschedule(&sleep_work, K_MSEC(HOUSEKEEP_MS));
}

static void activity(void)
{
	uint32_t now = k_uptime_get_32();
	if (!awake) {
		wake_started_ms = now;
	}
	last_activity_ms = now;
	awake = true;
	(void)channel_wake();
	(void)k_work_reschedule(&sleep_work, K_MSEC(HOUSEKEEP_MS));
}

static void reading_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	if (!stepped_on || !stable) {
		return;
	}
	stable_at = node_clock_now();
	uint32_t stable_c64 = (uint32_t)(stable_at >> 9);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	int rc = scale_provenance_reading(stable_c64, load_kg_100,
					  unloaded_between, zeroed_unloaded_boot, loaded_tare);
	if (rc != 0) {
		LOG_ERR("provenance reading rejected: %d", rc);
		return;
	}
#endif
	profile_weight_update(load_kg_100);
	have_reading = true;
#if defined(CONFIG_SCALE_BLE)
	scale_ble_indicate(load_kg_100);
#endif
	unloaded_between = false;
	LOG_INF("stable reading %u.%02u kg at C64=%u after %u ms",
		load_kg_100 / 100u, load_kg_100 % 100u, stable_c64, STABILITY_HOLD_MS);
}

static void transmit_slot(void)
{
	uint8_t body[8];
	bool sent_provenance = false;
	radiant_ant_err_t rc;

	/* Provenance may use every second slot, and only one the profile says
	 * is free: it counts on-air messages, so page 1 stays at least every
	 * fourth message and a common page at least every 21st (profile §6.3,
	 * docs/radiant-provenance-spec.md 12.3.15). */
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	bool provenance_slot = (tx_slots & 1u) == 0u;

	if (provenance_slot && radiant_node_provenance_tx_pending()) {
		k_spinlock_key_t key = k_spin_lock(&profile_lock);
		bool free_slot = radiant_profile_scale_slot_free(&profile);
		k_spin_unlock(&profile_lock, key);
		if (free_slot && radiant_node_provenance_tx_peek(body)) {
			sent_provenance = true;
		}
	}
#endif
	if (!sent_provenance) {
		k_spinlock_key_t key = k_spin_lock(&profile_lock);
		int prc = radiant_profile_scale_next(&profile, body);
		k_spin_unlock(&profile_lock, key);
		if (prc != 0) {
			return;
		}
	}
	rc = radiant_ant_broadcast_message_tx(SCALE_CHANNEL, sizeof(body), body);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	if (sent_provenance && rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		radiant_node_provenance_tx_commit();
		k_spinlock_key_t key = k_spin_lock(&profile_lock);
		radiant_profile_scale_note_foreign(&profile);
		k_spin_unlock(&profile_lock, key);
	}
#else
	ARG_UNUSED(sent_provenance);
#endif
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_WRN("broadcast failed: %d", (int)rc);
	}
	tx_slots++;
}

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg == NULL || msg->data == NULL) {
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE &&
	    msg->data[0] == SCALE_CHANNEL) {
		if (msg->data[2] == RADIANT_WIRE_EVENT_TX && atomic_get(&channel_state) == CH_OPEN) {
			transmit_slot();
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_CLOSED &&
			   atomic_cas(&channel_state, CH_CLOSING, CH_CLOSED)) {
			if (reopen_after_close) {
				reopen_after_close = false;
				(void)channel_wake();
			}
		}
		return;
	}
	if ((msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	     msg->id == RADIANT_WIRE_MESG_EXT_ACKNOWLEDGED_DATA_ID) &&
	    msg->len >= 9u && msg->data[0] == SCALE_CHANNEL) {
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		if (radiant_node_provenance_intercept(SCALE_CHANNEL, &msg->data[1], msg->len - 1u)) {
			activity();
			return;
		}
#endif
		k_spinlock_key_t key = k_spin_lock(&profile_lock);
		(void)radiant_profile_scale_on_message(&profile, &msg->data[1]);
		k_spin_unlock(&profile_lock, key);
	}
}

static void profile_weight_update(uint16_t value)
{
	k_spinlock_key_t key = k_spin_lock(&profile_lock);
	radiant_profile_scale_set_weight(&profile, 0xFFFFu,
		RADIANT_PROFILE_SCALE_CAP_EXCHANGE | RADIANT_PROFILE_SCALE_CAP_USER_DATA_SEND,
		value);
	k_spin_unlock(&profile_lock, key);
}

static int cmd_scale(const struct shell *sh, size_t argc, char **argv)
{
	if (argc == 2u && strncmp(argv[1], "load=", 5u) == 0) {
		char *end;
		float kg = strtof(argv[1] + 5u, &end);
		if (*end != '\0' || kg < 0.0f || kg > 600.0f) {
			shell_error(sh, "load must be 0..600 kg, e.g. load=75.20");
			return -EINVAL;
		}
		activity();
		load_kg_100 = (uint16_t)(kg * 100.0f + 0.5f);
		if (stepped_on) {
			stable = false;
			(void)k_work_cancel_delayable(&reading_work);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
			scale_provenance_invalidate();
#endif
			have_reading = false;
#if defined(CONFIG_SCALE_BLE)
			scale_ble_clear_reading();
#endif
			profile_weight_update(RADIANT_PROFILE_PROV_SCALE_WEIGHT_COMPUTING);
		}
		shell_print(sh, "load set to %u.%02u kg", load_kg_100 / 100u, load_kg_100 % 100u);
		return 0;
	}
#if defined(CONFIG_SCALE_BLE)
	if (argc == 2u && strcmp(argv[1], "pair") == 0) {
		int rc = scale_ble_pairing_window(CONFIG_SCALE_BLE_PAIRING_WINDOW_S);

		if (rc != 0) {
			shell_error(sh, "pairing window not opened (%d)", rc);
			return rc;
		}
		shell_print(sh, "BLE pairing window open for %u s",
			    (unsigned)CONFIG_SCALE_BLE_PAIRING_WINDOW_S);
		return 0;
	}
#endif
	if (argc == 3u && strcmp(argv[1], "step") == 0 &&
	    (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0)) {
		bool was_on = stepped_on;
		stepped_on = strcmp(argv[2], "on") == 0;
		if (stepped_on && !was_on) {
			wake_started_ms = k_uptime_get_32();
		}
		activity();
		(void)channel_wake();
		if (stepped_on) {
			stepped_at = node_clock_now();
			stable = false;
			(void)k_work_cancel_delayable(&reading_work);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
			scale_provenance_invalidate();
#endif
			have_reading = false;
#if defined(CONFIG_SCALE_BLE)
			scale_ble_clear_reading();
#endif
			profile_weight_update(RADIANT_PROFILE_PROV_SCALE_WEIGHT_COMPUTING);
		} else if (was_on) {
			/* The simulator models stepping fully off the platform, so
			 * the empty threshold is crossed here. A completed reading is
			 * held: the scale keeps broadcasting its result after the
			 * rider steps off (profile §3.3), and it stays signable with
			 * its stable duration ended now. Stepping off before a
			 * reading completed is a failed measurement. */
			unloaded_between = true;
			load_kg_100 = 0u;
			stable = false;
			(void)k_work_cancel_delayable(&reading_work);
			if (have_reading) {
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
				scale_provenance_unloaded((uint32_t)(node_clock_now() >> 9));
#endif
			} else {
				profile_weight_update(RADIANT_PROFILE_PROV_SCALE_WEIGHT_FAILED);
			}
		}
		shell_print(sh, "step %s", stepped_on ? "on" : "off");
		return 0;
	}
	if (argc == 3u && strcmp(argv[1], "stable") == 0 &&
	    (strcmp(argv[2], "yes") == 0 || strcmp(argv[2], "no") == 0)) {
		if (!stepped_on) {
			/* Nothing is on the platform: a held reading stands. */
			shell_print(sh, "nothing on the scale; step on first");
			return 0;
		}
		stable = strcmp(argv[2], "yes") == 0;
		if (!stable) {
			(void)k_work_cancel_delayable(&reading_work);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
			scale_provenance_invalidate();
#endif
			have_reading = false;
#if defined(CONFIG_SCALE_BLE)
			scale_ble_clear_reading();
#endif
			profile_weight_update(RADIANT_PROFILE_PROV_SCALE_WEIGHT_COMPUTING);
			shell_print(sh, "reading unstable");
			return 0;
		}
		activity();
		profile_weight_update(RADIANT_PROFILE_PROV_SCALE_WEIGHT_COMPUTING);
		(void)k_work_reschedule(&reading_work, K_MSEC(STABILITY_HOLD_MS));
		shell_print(sh, "holding stable for %u ms before recording", STABILITY_HOLD_MS);
		return 0;
	}
	if (argc == 2u && strcmp(argv[1], "zero") == 0) {
		activity();
		bool unloaded = !stepped_on || load_kg_100 < CONFIG_SCALE_EMPTY_THRESHOLD;
		zero_at = node_clock_now();
		/* Flag bit 1 is the power-on zero (12.1.5): a later loaded tare
		 * sets bit 2 and leaves it alone; an unloaded re-zero clears the
		 * tare offset and is an unloaded zero again. */
		loaded_tare = !unloaded;
		if (unloaded) {
			zeroed_unloaded_boot = true;
		}
		stable = false;
		(void)k_work_cancel_delayable(&reading_work);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		scale_provenance_invalidate();
#endif
		have_reading = false;
#if defined(CONFIG_SCALE_BLE)
		scale_ble_clear_reading();
#endif
		/* 0xFFFE is "computing/idle" (profile 6.4): nothing was measured
		 * and nothing failed. */
		profile_weight_update(RADIANT_PROFILE_PROV_SCALE_WEIGHT_COMPUTING);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		(void)scale_provenance_zero((uint32_t)(zero_at >> 9), unloaded);
#endif
		shell_print(sh, "zero recorded (%s)", unloaded ? "unloaded" : "loaded tare");
		return 0;
	}
	if (argc == 3u && strcmp(argv[1], "calibrate") == 0) {
		activity();
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		stable = false;
		(void)k_work_cancel_delayable(&reading_work);
		scale_provenance_invalidate();
		have_reading = false;
#if defined(CONFIG_SCALE_BLE)
		scale_ble_clear_reading();
#endif
		/* The held reading was measured under the old calibration: stop
		 * broadcasting it, as a zero does. */
		profile_weight_update(RADIANT_PROFILE_PROV_SCALE_WEIGHT_COMPUTING);
#endif
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		uint8_t method = (strcmp(argv[2], "factory") == 0) ? RADIANT_PROFILE_PROV_CAL_FACTORY :
			(strcmp(argv[2], "manual") == 0) ? RADIANT_PROFILE_PROV_CAL_MANUAL :
			(strcmp(argv[2], "automatic") == 0) ? RADIANT_PROFILE_PROV_CAL_AUTOMATIC : 0u;
		/* No spin-down: a scale has nothing to spin. */
		int rc = scale_provenance_calibrate(method);
		if (rc != 0) {
			shell_error(sh, "calibration method refused");
			return rc;
		}
#else
		ARG_UNUSED(argv);
#endif
		shell_print(sh, "calibration settings updated");
		return 0;
	}
	if (argc == 1u) {
		k_spinlock_key_t key = k_spin_lock(&profile_lock);
		uint32_t messages = radiant_profile_scale_messages(&profile);
		k_spin_unlock(&profile_lock, key);
		shell_print(sh, "awake=%u step=%u stable=%u load=%u.%02u kg profile_msgs=%u",
			    awake ? 1u : 0u, stepped_on ? 1u : 0u, stable ? 1u : 0u,
			    load_kg_100 / 100u, load_kg_100 % 100u,
			    messages);
		return 0;
	}
	shell_error(sh, "scale [load=kg] | step on|off | stable yes|no | zero | calibrate METHOD"
		    " | pair");
	return -EINVAL;
}

SHELL_CMD_ARG_REGISTER(scale, NULL,
	"simulated scale: load=kg, step on|off, stable yes|no, zero, calibrate METHOD, pair",
	cmd_scale, 1, 3);

int main(void)
{
	struct radiant_profile_common_id id;

	LOG_INF("RadiANT ANT+ Weight Scale 0x77, device #%u", CONFIG_SCALE_DEVICE_NUMBER);
	if (radiant_ant_init() != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_network_address_set(ANT_NETWORK, ant_plus_key) !=
		RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ANT initialization failed");
		return 0;
	}
	(void)radiant_product_fill_common_id(radiant_product_get(), CONFIG_SCALE_DEVICE_NUMBER, &id);
	if (radiant_profile_scale_init(&profile, &id) != 0) {
		LOG_ERR("scale profile initialization failed");
		return 0;
	}
	load_kg_100 = 0u;
	zero_at = node_clock_now();
	last_activity_ms = k_uptime_get_32();
	wake_started_ms = last_activity_ms;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	if (scale_provenance_init(CONFIG_SCALE_DEVICE_NUMBER, CONFIG_SCALE_RESOLUTION,
				  CONFIG_SCALE_EMPTY_THRESHOLD) == 0) {
		(void)scale_provenance_zero((uint32_t)(zero_at >> 9), true);
		if (scale_provenance_serve() == 0) {
			LOG_INF("device provenance active on 0x77 (simulator is signed negative)");
		} else {
			LOG_INF("device provenance unavailable until a matching certificate is provisioned");
		}
	}
#endif
	if (channel_configure() != 0 || channel_wake() != 0) {
		return 0;
	}
#if defined(CONFIG_SCALE_BLE)
	/* The DIS serial is page 81's: the device number. */
	if (scale_ble_start(CONFIG_SCALE_DEVICE_NUMBER, CONFIG_SCALE_DEVICE_NUMBER) != 0) {
		LOG_ERR("BLE WSS startup failed");
	}
#endif
	activity();
	LOG_INF("transmitting ANT+ Weight Scale; shell: scale, scale load=75.20, scale step on");
	return 0;
}
