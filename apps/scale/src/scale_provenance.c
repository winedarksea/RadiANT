/* SPDX-License-Identifier: Apache-2.0 */
/* Scale-specific 0x77 provenance glue: plain statements, no sessions/energy. */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/util.h>

#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_profile_provenance_scale.h>
#include <radiant/radiant_product.h>
#include <radiant/radiant_sec_provenance.h>

#include "node_clock.h"
#include "scale_provenance.h"

static struct radiant_profile_prov_scale scale_state;
static struct k_spinlock scale_lock;
static struct radiant_sec_prov_serve_cfg serve_cfg;
static uint8_t serve_channel;
static bool ready;
static bool serving;

static void firmware_id(const char *version, uint8_t out[8])
{
	uint32_t part[3] = { 0u, 0u, 0u };
	uint8_t i = 0u;

	memset(out, 0, 8u);
	for (const char *c = version; c != NULL && *c != '\0' && i < 3u; c++) {
		if (*c >= '0' && *c <= '9') {
			part[i] = MIN(part[i] * 10u + (uint32_t)(*c - '0'), 255u);
		} else if (*c == '.') {
			i++;
		} else {
			break;
		}
	}
	out[0] = (uint8_t)part[0];
	out[1] = (uint8_t)part[1];
	out[2] = (uint8_t)part[2];
	out[3] = RADIANT_PROFILE_PROV_VARIANT_SCALE;
}

static int manifest_fn(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES], void *ctx)
{
	k_spinlock_key_t key;
	uint32_t now_c64 = (uint32_t)(node_clock_now() >> 9);
	int rc;

	ARG_UNUSED(ctx);
	key = k_spin_lock(&scale_lock);
	if (!scale_state.have_reading || (uint32_t)(now_c64 - scale_state.stable_c64) < 128u) {
		rc = -EAGAIN;
	} else {
		rc = radiant_profile_prov_scale_manifest(&scale_state, now_c64, out);
	}
	k_spin_unlock(&scale_lock, key);
	if (rc == 0) {
		return RADIANT_SEC_OK;
	}
	/* A request can arrive before a stable reading. Let the core's bounded
	 * manifest retry wait for the shell/simulated load to settle. */
	return (rc == -EINVAL || rc == -EAGAIN) ? RADIANT_SEC_EAGAIN : RADIANT_SEC_ESTATE;
}

static void statement_accepted(uint32_t now_ms, void *ctx)
{
	k_spinlock_key_t key;

	ARG_UNUSED(now_ms);
	ARG_UNUSED(ctx);
	key = k_spin_lock(&scale_lock);
	radiant_profile_prov_scale_request(&scale_state,
						 (uint32_t)(node_clock_now() >> 9));
	k_spin_unlock(&scale_lock, key);
}

int scale_provenance_init(uint16_t devnum, uint8_t resolution, uint8_t empty_threshold)
{
	struct radiant_profile_prov_scale_cfg cfg;
	int rc;

	memset(&cfg, 0, sizeof(cfg));
	cfg.channel_id[0] = (uint8_t)devnum;
	cfg.channel_id[1] = (uint8_t)(devnum >> 8);
	cfg.channel_id[2] = 0x77u;
	cfg.channel_id[3] = 5u;
	cfg.resolution = resolution;
	cfg.empty_threshold = empty_threshold;
	cfg.calibration_age = RADIANT_PROFILE_PROV_CAL_AGE_NONE;
	cfg.simulated = true;
	firmware_id(radiant_product_get()->version, cfg.firmware);
	rc = radiant_profile_prov_scale_init(&scale_state, &cfg);
	if (rc != 0) {
		return rc;
	}
	memset(&serve_cfg, 0, sizeof(serve_cfg));
	memcpy(serve_cfg.channel_id, cfg.channel_id, sizeof(cfg.channel_id));
	serve_cfg.floor_t = CONFIG_RADIANT_SEC_PROVENANCE_BP_FLOOR_T;
	serve_cfg.budget16 = CONFIG_RADIANT_SEC_PROVENANCE_BP_BUDGET;
	serve_cfg.no_sessions = true;
	serve_cfg.manifest_wait_ms = 20000u;
	serve_cfg.statement_accepted = statement_accepted;
	serve_channel = 0u;
	ready = true;
	return 0;
}

int scale_provenance_serve(void)
{
	if (!ready) {
		return -ENODEV;
	}
	if (radiant_node_provenance_state() != RADIANT_SEC_PROV_ACTIVE) {
		return RADIANT_SEC_ESTATE;
	}
	if (serving) {
		return 0;
	}
	int rc = radiant_node_provenance_serve(serve_channel, &serve_cfg, manifest_fn, NULL);
	serving = rc == RADIANT_SEC_OK;
	return rc;
}

int scale_provenance_reading(uint32_t stable_c64, uint16_t weight_kg_100,
			     bool unloaded_between, bool zeroed_unloaded, bool loaded_tare)
{
	k_spinlock_key_t key;
	uint32_t counter;
	int rc;

	if (!ready) {
		return -ENODEV;
	}
	key = k_spin_lock(&scale_lock);
	counter = scale_state.weighing_counter + 1u;
	rc = radiant_profile_prov_scale_reading(&scale_state, stable_c64, weight_kg_100,
						counter,
						unloaded_between, zeroed_unloaded, loaded_tare);
	k_spin_unlock(&scale_lock, key);
	return rc;
}

int scale_provenance_zero(uint32_t zero_c64, bool unloaded)
{
	k_spinlock_key_t key;
	int rc;

	if (!ready) {
		return -ENODEV;
	}
	key = k_spin_lock(&scale_lock);
	rc = radiant_profile_prov_scale_zero(&scale_state, zero_c64, unloaded);
	k_spin_unlock(&scale_lock, key);
	return rc;
}

void scale_provenance_invalidate(void)
{
	k_spinlock_key_t key;
	if (!ready) {
		return;
	}
	key = k_spin_lock(&scale_lock);
	radiant_profile_prov_scale_invalidate(&scale_state);
	k_spin_unlock(&scale_lock, key);
}

void scale_provenance_unloaded(uint32_t at_c64)
{
	k_spinlock_key_t key;
	if (!ready) {
		return;
	}
	key = k_spin_lock(&scale_lock);
	radiant_profile_prov_scale_unloaded(&scale_state, at_c64);
	k_spin_unlock(&scale_lock, key);
}

int scale_provenance_calibrate(uint8_t method)
{
	k_spinlock_key_t key;
	int rc;

	if (!ready) {
		return -ENODEV;
	}
	key = k_spin_lock(&scale_lock);
	rc = radiant_profile_prov_scale_calibrate(&scale_state, method,
						  (uint32_t)(node_clock_now() >> 9));
	k_spin_unlock(&scale_lock, key);
	return rc;
}
