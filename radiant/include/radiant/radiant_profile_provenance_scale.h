/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Weight scale class-4 manifest builder. The scale has no energy accumulator:
 * tick names the instant the reading became stable and accumulator carries
 * the weight in 0.01 kg. The remaining fields use the class-4 layout in
 * radiant_profile_provenance.h.
 */
#ifndef RADIANT_PROFILE_PROVENANCE_SCALE_H_
#define RADIANT_PROFILE_PROVENANCE_SCALE_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_sec_provenance.h>
#include <radiant/radiant_profile_provenance.h>

#ifdef __cplusplus
extern "C" {
#endif

struct radiant_profile_prov_scale_cfg {
	uint8_t firmware[RADIANT_PROFILE_PROV_FIRMWARE_BYTES];
	uint8_t channel_id[RADIANT_SEC_PROV_CHANNEL_ID_BYTES];
	uint8_t resolution;        /* 0.01 kg units */
	uint8_t empty_threshold;   /* 0.01 kg units */
	uint16_t calibration_age;  /* same saturation/sentinel as class 1..3 */
	uint8_t calibration_method;
	bool simulated;
};

struct radiant_profile_prov_scale {
	struct radiant_profile_prov_scale_cfg cfg;
	uint32_t stable_c64;
	uint32_t stable_end_c64; /* valid while stable_ended */
	uint32_t request_c64;
	uint32_t zero_c64;
	uint32_t weighing_counter;
	uint16_t weight_kg_100;
	uint16_t settings_epoch;
	uint32_t calibration_c64;
	uint8_t flags;
	bool have_reading;
	bool stable_ended;
	bool calibrated_this_boot;
	bool initialized;
};

int radiant_profile_prov_scale_init(struct radiant_profile_prov_scale *p,
				     const struct radiant_profile_prov_scale_cfg *cfg);

/* Record each stable reading. The caller owns the policy for stability and
 * unloaded-between; values are copied atomically by its own lock. */
int radiant_profile_prov_scale_reading(struct radiant_profile_prov_scale *p,
				       uint32_t stable_c64, uint16_t weight_kg_100,
				       uint32_t counter,
				       bool unloaded_between, bool zeroed_unloaded,
				       bool loaded_tare);
void radiant_profile_prov_scale_invalidate(struct radiant_profile_prov_scale *p);
/* The load left the platform at `at_c64`. The reading is held and stays
 * signable (profile §3.3: the scale keeps broadcasting its result after the
 * rider steps off), but its stable duration ends here. */
void radiant_profile_prov_scale_unloaded(struct radiant_profile_prov_scale *p,
					 uint32_t at_c64);

/* Update zero record, calibration and resolution/empty settings. Only a
 * calibration bumps the epoch (12.1.5), saturating at the u16 limit. An
 * unloaded zero records its time; a loaded one sets the loaded-tare flag. */
int radiant_profile_prov_scale_zero(struct radiant_profile_prov_scale *p,
				     uint32_t zero_c64, bool unloaded);
int radiant_profile_prov_scale_calibrate(struct radiant_profile_prov_scale *p,
					  uint8_t method, uint32_t at_c64);
int radiant_profile_prov_scale_settings(struct radiant_profile_prov_scale *p,
					uint8_t resolution, uint8_t empty_threshold);

/* Called when GET_STATEMENT is accepted, before its signing work. It
 * snapshots request time for the signed manifest. */
void radiant_profile_prov_scale_request(struct radiant_profile_prov_scale *p,
					uint32_t request_c64);

/* Fill the 54-byte class-4 manifest. Returns -EINVAL when no valid reading
 * has been recorded. Core-owned counters are left zero for the signer. */
int radiant_profile_prov_scale_manifest(const struct radiant_profile_prov_scale *p,
						uint32_t now_c64,
					    uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES]);

#ifdef __cplusplus
}
#endif
#endif
