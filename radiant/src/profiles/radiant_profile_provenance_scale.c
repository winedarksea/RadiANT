/* SPDX-License-Identifier: Apache-2.0 */
/* Weight scale class-4 manifest encoding and state. No radio or crypto here. */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_provenance_scale.h>

static void put_u16le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put_u32le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

int radiant_profile_prov_scale_init(struct radiant_profile_prov_scale *p,
				     const struct radiant_profile_prov_scale_cfg *cfg)
{
	if (p == NULL || cfg == NULL || (cfg->channel_id[2] & 0x7fu) != 0x77u ||
	    cfg->resolution == 0u || cfg->empty_threshold == 0u ||
	    cfg->calibration_method > RADIANT_PROFILE_PROV_CAL_AUTOMATIC ||
	    (cfg->calibration_age != RADIANT_PROFILE_PROV_CAL_AGE_NONE &&
	     (cfg->calibration_age & RADIANT_PROFILE_PROV_CAL_AGE_BOOTS) == 0u &&
	     cfg->calibration_age > RADIANT_PROFILE_PROV_CAL_AGE_MAX)) {
		return -EINVAL;
	}
	memset(p, 0, sizeof(*p));
	p->cfg = *cfg;
	p->initialized = true;
	return 0;
}

int radiant_profile_prov_scale_reading(struct radiant_profile_prov_scale *p,
				       uint32_t stable_c64, uint16_t weight_kg_100,
				       uint32_t counter,
				       bool unloaded_between, bool zeroed_unloaded,
				       bool loaded_tare)
{
	if (p == NULL || !p->initialized || weight_kg_100 == RADIANT_PROFILE_PROV_SCALE_WEIGHT_COMPUTING) {
		return -EINVAL;
	}
	p->stable_c64 = stable_c64;
	p->weight_kg_100 = weight_kg_100;
	p->weighing_counter = counter;
	p->flags = (unloaded_between ? RADIANT_PROFILE_PROV_SCALE_F_UNLOADED_BETWEEN : 0u) |
		    (zeroed_unloaded ? RADIANT_PROFILE_PROV_SCALE_F_ZEROED_UNLOADED : 0u) |
		    (loaded_tare ? RADIANT_PROFILE_PROV_SCALE_F_LOADED_TARE : 0u);
	p->have_reading = true;
	p->stable_ended = false;
	return 0;
}

void radiant_profile_prov_scale_invalidate(struct radiant_profile_prov_scale *p)
{
	if (p != NULL && p->initialized) {
		p->have_reading = false;
	}
}

void radiant_profile_prov_scale_unloaded(struct radiant_profile_prov_scale *p,
					 uint32_t at_c64)
{
	if (p != NULL && p->initialized && p->have_reading && !p->stable_ended) {
		p->stable_end_c64 = at_c64;
		p->stable_ended = true;
	}
}

int radiant_profile_prov_scale_zero(struct radiant_profile_prov_scale *p,
				     uint32_t zero_c64, bool unloaded)
{
	if (p == NULL || !p->initialized) {
		return -EINVAL;
	}
	/* Manifest offset 39 is the time of the UNLOADED zero (12.1.5), so a
	 * loaded tare never moves it. A zero taken under load is recorded as a
	 * loaded tare on the next reading; zeroed_unloaded is an at-power-on
	 * property, so is not changed. A zero is not a calibration and does
	 * not bump the settings epoch ("incremented for each calibration"). */
	if (unloaded) {
		p->zero_c64 = zero_c64;
	} else {
		p->flags |= RADIANT_PROFILE_PROV_SCALE_F_LOADED_TARE;
	}
	return 0;
}

int radiant_profile_prov_scale_calibrate(struct radiant_profile_prov_scale *p,
					  uint8_t method, uint32_t at_c64)
{
	if (p == NULL || !p->initialized || method == RADIANT_PROFILE_PROV_CAL_NONE ||
	    method > RADIANT_PROFILE_PROV_CAL_AUTOMATIC) {
		return -EINVAL;
	}
	p->cfg.calibration_method = method;
	p->calibration_c64 = at_c64;
	p->calibrated_this_boot = true;
	if (p->settings_epoch != UINT16_MAX) {
		p->settings_epoch++;
	}
	return 0;
}

int radiant_profile_prov_scale_settings(struct radiant_profile_prov_scale *p,
					uint8_t resolution, uint8_t empty_threshold)
{
	if (p == NULL || !p->initialized || resolution == 0u || empty_threshold == 0u) {
		return -EINVAL;
	}
	/* Both values travel in every manifest, so a verifier sees a change
	 * directly; the epoch counts calibrations only (12.1.5). */
	p->cfg.resolution = resolution;
	p->cfg.empty_threshold = empty_threshold;
	return 0;
}

void radiant_profile_prov_scale_request(struct radiant_profile_prov_scale *p,
					uint32_t request_c64)
{
	if (p != NULL && p->initialized) {
		p->request_c64 = request_c64;
	}
}

int radiant_profile_prov_scale_manifest(const struct radiant_profile_prov_scale *p,
					       uint32_t now_c64,
					       uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES])
{
	uint8_t *s;
	uint8_t vouch;
	uint16_t cal_age;
	uint16_t stability;

	if (p == NULL || out == NULL || !p->initialized || !p->have_reading) {
		return -EINVAL;
	}
	cal_age = p->cfg.calibration_age;
	if (p->calibrated_this_boot) {
		uint32_t age = (now_c64 - p->calibration_c64) / 128u;
		cal_age = age >= RADIANT_PROFILE_PROV_CAL_AGE_MAX ?
			RADIANT_PROFILE_PROV_CAL_AGE_MAX : (uint16_t)age;
	}
	uint32_t stable_age = (p->stable_ended ? p->stable_end_c64 : now_c64) - p->stable_c64;
	stability = stable_age > UINT16_MAX ? UINT16_MAX : (uint16_t)stable_age;
	memset(out, 0, RADIANT_SEC_PROV_MANIFEST_BYTES);
	out[RADIANT_PROFILE_PROV_MAN_CLASS] = RADIANT_PROFILE_PROV_CLASS_SCALE;
	vouch = p->cfg.simulated ? RADIANT_PROFILE_PROV_VOUCH_SIMULATED : 0u;
	if ((p->flags & RADIANT_PROFILE_PROV_SCALE_F_LOADED_TARE) != 0u) {
		vouch |= RADIANT_PROFILE_PROV_VOUCH_LOADED_TARE;
	}
	if (p->weight_kg_100 == RADIANT_PROFILE_PROV_SCALE_WEIGHT_FAILED) {
		vouch |= RADIANT_PROFILE_PROV_VOUCH_FAULT;
	}
	out[RADIANT_PROFILE_PROV_MAN_VOUCH] = vouch;
	out[RADIANT_PROFILE_PROV_MAN_SOURCE] = RADIANT_PROFILE_PROV_SOURCE_SCALE_SIMULATED;
	memcpy(out + RADIANT_PROFILE_PROV_MAN_FIRMWARE, p->cfg.firmware, sizeof(p->cfg.firmware));
	put_u32le(out + RADIANT_PROFILE_PROV_MAN_TICK, p->stable_c64);
	put_u32le(out + RADIANT_PROFILE_PROV_MAN_ACC, p->weight_kg_100);
	s = out + RADIANT_PROFILE_PROV_MAN_SETTINGS;
	put_u32le(s + RADIANT_PROFILE_PROV_SCALE_SET_REQUEST_TICK, p->request_c64);
	put_u32le(s + RADIANT_PROFILE_PROV_SCALE_SET_COUNTER, p->weighing_counter);
	put_u32le(s + RADIANT_PROFILE_PROV_SCALE_SET_ZERO_TICK, p->zero_c64);
	put_u16le(s + RADIANT_PROFILE_PROV_SCALE_SET_STABILITY, stability);
	s[RADIANT_PROFILE_PROV_SCALE_SET_FLAGS] = p->flags;
	s[RADIANT_PROFILE_PROV_SCALE_SET_CAL_METHOD] = p->cfg.calibration_method;
	put_u16le(s + RADIANT_PROFILE_PROV_SCALE_SET_CAL_AGE, cal_age);
	s[RADIANT_PROFILE_PROV_SCALE_SET_RESOLUTION] = p->cfg.resolution;
	s[RADIANT_PROFILE_PROV_SCALE_SET_EMPTY] = p->cfg.empty_threshold;
	put_u16le(s + RADIANT_PROFILE_PROV_SCALE_SET_EPOCH, p->settings_epoch);
	s[RADIANT_PROFILE_PROV_SCALE_SET_RESERVED] = 0u;
	return 0;
}
