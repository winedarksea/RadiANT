/* SPDX-License-Identifier: Apache-2.0 */
/*
 * prov_shell.c - the `provenance` shell command for a node with device
 * provenance (apps/trainer, apps/power_meter, apps/treadmill's provision.conf).
 *
 * Provenance: docs/radiant-provenance-spec.md section 12; the design's "Code
 * structure" row for apps/common/provenance_shell.c.
 *
 *   provenance status             state, serving, counters, epoch, last latch
 *   provenance counters           the core's and the node port's counters
 *   provenance settings           the settings record in effect now, decoded
 *   provenance pubkey             the device key, compressed (provisioning)
 *   provenance cert               the certificate held, hex
 *   prov cert <240 hex>           replace it: channels close, the record is
 *                                 written, the device reboots (no flash write
 *                                 under an open channel, 12.1.8)
 *
 * `prov` is the same command under a short name: `prov cert <240 hex>` is
 * 250 characters, inside the 256-byte shell command buffer the nodes already
 * have, where `provenance cert <240 hex>` would need 257 (and a larger buffer
 * costs 128 B of RAM the trainer's provenance row cannot spare).
 *
 * TEST IMAGES ONLY (CONFIG_PROV_GLUE_SHELL_TEST_HOOKS, default n, never in a
 * shipping prj.conf; ruling R107): commands that move signed state, for
 * bench tests of the latch and the epoch. Even there, no change can clear
 * the vouch floor (a simulator's bit 0) or move a fixed source: the
 * measurement side refuses it (radiant_profile_prov_change()).
 *
 *   provenance set <field> <value>   a settings change (latch point 4):
 *                                    kind lgain rgain crank status azsup azon
 *                                    threshold vouch
 *   provenance cal <method> [air]    a triggered calibration (epoch rule 2)
 *   provenance devnorm <value>       a dev_norm sample (-128 unavailable)
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>

#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_profile_provenance.h>
#include <radiant/radiant_sec_provenance.h>

#include "prov_glue.h"

static const char *const rule_names[] = { "boot", "update", "transmit", "sign", "settings",
					  "close" };

static const char *state_name(enum radiant_sec_prov_state s)
{
	switch (s) {
	case RADIANT_SEC_PROV_UNPROVISIONED:     return "unprovisioned (no certificate)";
	case RADIANT_SEC_PROV_ACTIVE:            return "active";
	case RADIANT_SEC_PROV_DISABLED_MISMATCH: return "DISABLED: certificate key mismatch";
	case RADIANT_SEC_PROV_DISABLED_NO_KEY:   return "DISABLED: certificate without key";
	case RADIANT_SEC_PROV_DISABLED_BAD_CERT: return "DISABLED: malformed certificate";
	case RADIANT_SEC_PROV_DISABLED_STORAGE:  return "DISABLED: storage";
	case RADIANT_SEC_PROV_DISABLED_CRYPTO:   return "DISABLED: crypto";
	default:                                 return "off";
	}
}

static void print_hex(const struct shell *sh, const char *label, const uint8_t *b, size_t n)
{
	char line[2u * RADIANT_SEC_PROV_CERT_BYTES + 1u];
	size_t k = 0u;

	for (size_t i = 0u; i < n && k + 2u < sizeof(line); i++) {
		k += (size_t)snprintk(line + k, sizeof(line) - k, "%02x", b[i]);
	}
	line[k] = '\0';
	shell_print(sh, "%s%s", label, line);
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_profile_prov s;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "provenance: %s, serving %s, boot %u, statements %u",
		    state_name(radiant_node_provenance_state()),
		    prov_glue_serving() ? "yes" : "no",
		    (unsigned int)radiant_sec_prov_boot_counter(),
		    (unsigned int)radiant_sec_prov_statement_counter());
	if (!prov_glue_snapshot(&s)) {
		shell_print(sh, "measurement side: not set up (serves only when active)");
		return 0;
	}
	shell_print(sh, "class %u vouch 0x%02x source %u upstream %u epoch %u first_affected %u "
		    "sessions_open %u fault %u",
		    s.cls, s.f.vouch, s.f.source, s.f.upstream, s.epoch,
		    (unsigned int)s.first_affected, s.sessions_open ? 1u : 0u, s.fault ? 1u : 0u);
	/* The accumulator's unit is the class's (12.1.5 field 23). */
	shell_print(sh, "last latch: tick %u accumulator %u %s rule %s at %u/32768 s",
		    (unsigned int)s.last.tick, (unsigned int)s.last.energy,
		    s.cls == RADIANT_PROFILE_PROV_CLASS_TREADMILL ? "cm" : "J",
		    s.last.rule < ARRAY_SIZE(rule_names) ? rule_names[s.last.rule] : "?",
		    (unsigned int)s.last.at);
	return 0;
}

static int cmd_counters(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_sec_prov_stats cs;
	struct radiant_node_provenance_stats ns;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	radiant_sec_prov_get_stats(&cs);
	radiant_node_provenance_get_stats(&ns);
	shell_print(sh, "frames in %u dropped %u keepalive_limited %u status sent %u suppressed %u",
		    cs.frames_in, cs.frames_dropped, cs.keepalive_limited, cs.status_sent,
		    cs.status_suppressed);
	shell_print(sh, "objects %u signatures %u job_failures %u manifest_refused %u pages out %u",
		    cs.objects_started, cs.signatures, cs.job_failures, cs.manifest_refused,
		    cs.pages_out);
	shell_print(sh, "partial_timeouts %u holds_expired %u ctl_dropped %u dup_refused %u "
		    "dup_evicted %u",
		    cs.partial_timeouts, cs.holds_expired, cs.ctl_dropped, cs.dup_reply_refused,
		    cs.dup_reply_evicted);
	shell_print(sh, "node: lock takes %u nvm writes %u jobs %u intercepted %u "
		    "housekeeping %u ctl_offered %u slots_opened %u",
		    ns.lock_takes, ns.nvm_writes, ns.jobs, ns.intercepted, ns.housekeeping,
		    ns.ctl_offered, ns.slots_opened);
	return 0;
}

static int cmd_settings(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t r[RADIANT_PROFILE_PROV_SETTINGS_BYTES];

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!prov_glue_settings_now(r)) {
		shell_print(sh, "measurement side: not set up (serves only when active)");
		return 0;
	}
	print_hex(sh, "record ", r, sizeof(r));
	shell_print(sh, "kind %u lgain %u rgain %u crank %u status 0x%02x cal_state 0x%02x "
		    "cal_age 0x%04x",
		    r[0], r[1] | (r[2] << 8), r[3] | (r[4] << 8), r[5], r[6], r[7],
		    r[8] | (r[9] << 8));
	shell_print(sh, "dev_norm %d threshold %u epoch_ref %d epoch %u first_affected %u",
		    (int8_t)r[10], r[11], (int8_t)r[12], r[13] | (r[14] << 8),
		    (unsigned int)(r[15] | (r[16] << 8) | (r[17] << 16) | ((uint32_t)r[18] << 24)));
	return 0;
}

static int cmd_pubkey(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t pub[RADIANT_SEC_PROV_PUB_C_BYTES];

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (radiant_node_provenance_pubkey(pub) != RADIANT_SEC_OK) {
		shell_error(sh, "no device key");
		return -ENOENT;
	}
	print_hex(sh, "", pub, sizeof(pub));
	return 0;
}

static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

static int cmd_cert(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t cert[RADIANT_SEC_PROV_CERT_BYTES];
	int rc;

	if (argc < 2) {
		if (!radiant_sec_prov_cert(cert)) {
			shell_print(sh, "no certificate");
			return 0;
		}
		print_hex(sh, "", cert, sizeof(cert));
		return 0;
	}
	if (strlen(argv[1]) != 2u * sizeof(cert)) {
		shell_error(sh, "a certificate is %u hex digits (`prov cert <hex>` fits a line)",
			    (unsigned int)(2u * sizeof(cert)));
		return -EINVAL;
	}
	for (size_t i = 0u; i < sizeof(cert); i++) {
		int hi = hex_nibble(argv[1][2u * i]);
		int lo = hex_nibble(argv[1][2u * i + 1u]);

		if (hi < 0 || lo < 0) {
			shell_error(sh, "not hex");
			return -EINVAL;
		}
		cert[i] = (uint8_t)((hi << 4) | lo);
	}
	shell_print(sh, "closing every channel to write the certificate");
	rc = prov_glue_cert_write(cert);
	if (rc != 0) {
		shell_error(sh, "certificate refused: %d (channels stay closed until a reboot)", rc);
		return rc;
	}
	shell_print(sh, "certificate written; rebooting");
	k_sleep(K_MSEC(100));
	sys_reboot(SYS_REBOOT_COLD);
	return 0;
}

#if defined(CONFIG_PROV_GLUE_SHELL_TEST_HOOKS)
static const struct {
	const char *name;
	uint32_t    mask;
} set_fields[] = {
	{ "kind",      RADIANT_PROFILE_PROV_F_KIND },
	{ "lgain",     RADIANT_PROFILE_PROV_F_LGAIN },
	{ "rgain",     RADIANT_PROFILE_PROV_F_RGAIN },
	{ "crank",     RADIANT_PROFILE_PROV_F_CRANK },
	{ "status",    RADIANT_PROFILE_PROV_F_STATUS },
	{ "azsup",     RADIANT_PROFILE_PROV_F_AZ_SUP },
	{ "azon",      RADIANT_PROFILE_PROV_F_AZ_ON },
	{ "threshold", RADIANT_PROFILE_PROV_F_THRESHOLD },
	{ "vouch",     RADIANT_PROFILE_PROV_F_VOUCH },
};

static int cmd_set(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_profile_prov_fields f;
	char *end = NULL;
	unsigned long v;
	uint32_t mask = 0u;
	int rc;

	ARG_UNUSED(argc);
	v = strtoul(argv[2], &end, 0);
	if (*end != '\0' || v > 0xFFFFu) {
		shell_error(sh, "value is 0..65535");
		return -EINVAL;
	}
	for (size_t i = 0u; i < ARRAY_SIZE(set_fields); i++) {
		if (strcmp(argv[1], set_fields[i].name) == 0) {
			mask = set_fields[i].mask;
		}
	}
	memset(&f, 0, sizeof(f));
	f.reported_kind = f.crank_length = f.field_status = (uint8_t)v;
	f.auto_zero_supported = f.auto_zero_on = f.dev_norm_threshold = (uint8_t)v;
	f.vouch = f.source = f.upstream = (uint8_t)v;
	f.left_gain = f.right_gain = (uint16_t)v;
	if (mask == 0u ||
	    (v > 0xFFu && mask != RADIANT_PROFILE_PROV_F_LGAIN &&
	     mask != RADIANT_PROFILE_PROV_F_RGAIN)) {
		shell_error(sh, "fields: kind lgain rgain crank status azsup azon threshold vouch "
			    "(8-bit except the gains)");
		return -EINVAL;
	}
	rc = prov_glue_change(&f, mask);
	if (rc < 0) {
		shell_error(sh, "refused: %d", rc);
		return rc;
	}
	shell_print(sh, rc > 0 ? "changed (latched, epoch bumped)" : "unchanged");
	return 0;
}

static int cmd_cal(const struct shell *sh, size_t argc, char **argv)
{
	char *end = NULL;
	unsigned long m = strtoul(argv[1], &end, 0);
	bool air = (argc > 2 && strcmp(argv[2], "air") == 0);
	int rc;

	if (*end != '\0' || m > 0xFFu) {
		shell_error(sh, "method: 1 factory, 2 spindown, 3 manual zero, 4 automatic");
		return -EINVAL;
	}
	rc = prov_glue_calibrate((uint8_t)m, air);
	if (rc == -EALREADY) {
		shell_print(sh, "within 10 s of the last calibration: none performed (R77)");
		return 0;
	}
	if (rc != 0) {
		shell_error(sh, "refused: %d", rc);
		return rc;
	}
	shell_print(sh, "calibration %lu%s recorded", m, air ? " (over the air)" : "");
	return 0;
}

static int cmd_devnorm(const struct shell *sh, size_t argc, char **argv)
{
	char *end = NULL;
	long v = strtol(argv[1], &end, 0);
	int rc;

	ARG_UNUSED(argc);
	if (*end != '\0' || v < -128 || v > 127) {
		shell_error(sh, "dev_norm is -128 (unavailable) .. 127");
		return -EINVAL;
	}
	rc = prov_glue_dev_norm((int8_t)v);
	if (rc != 0) {
		shell_error(sh, "refused: %d", rc);
		return rc;
	}
	shell_print(sh, "dev_norm %ld", v);
	return 0;
}

#endif /* CONFIG_PROV_GLUE_SHELL_TEST_HOOKS */

SHELL_STATIC_SUBCMD_SET_CREATE(sub_provenance,
	SHELL_CMD_ARG(status, NULL, "state, serving, epoch, last latch", cmd_status, 1, 0),
	SHELL_CMD_ARG(counters, NULL, "core and node counters", cmd_counters, 1, 0),
	SHELL_CMD_ARG(settings, NULL, "the settings record in effect now", cmd_settings, 1, 0),
	SHELL_CMD_ARG(pubkey, NULL, "the device public key (compressed, hex)", cmd_pubkey, 1, 0),
	SHELL_CMD_ARG(cert, NULL, "cert [<240 hex>]: print, or replace and reboot", cmd_cert,
		      1, 1),
#if defined(CONFIG_PROV_GLUE_SHELL_TEST_HOOKS)
	SHELL_CMD_ARG(set, NULL, "set <field> <value>: a settings change (test hook)", cmd_set,
		      3, 0),
	SHELL_CMD_ARG(cal, NULL, "cal <method> [air]: a calibration (test hook)", cmd_cal, 2, 1),
	SHELL_CMD_ARG(devnorm, NULL, "devnorm <value>: a dev_norm sample (test hook)",
		      cmd_devnorm, 2, 0),
#endif
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(provenance, &sub_provenance, "device provenance (docs/radiant-security.md 12)",
		   NULL);
SHELL_CMD_REGISTER(prov, &sub_provenance, "short for provenance", NULL);
