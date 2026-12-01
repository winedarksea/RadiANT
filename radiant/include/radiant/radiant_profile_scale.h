/* SPDX-License-Identifier: Apache-2.0 */
/* Stack independent ANT+ Weight Scale profile (device type 0x77). */
#ifndef RADIANT_PROFILE_SCALE_H_
#define RADIANT_PROFILE_SCALE_H_

#include <stdbool.h>
#include <stdint.h>
#include <radiant/radiant_profile_common.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_PROFILE_SCALE_DEVICE_TYPE 0x77u
#define RADIANT_PROFILE_SCALE_RF 57u
#define RADIANT_PROFILE_SCALE_PERIOD 8192u
#define RADIANT_PROFILE_SCALE_TRANS_TYPE 5u
#define RADIANT_PROFILE_SCALE_PAGE_WEIGHT 0x01u
#define RADIANT_PROFILE_SCALE_PAGE_USER_PROFILE 0x3Au
#define RADIANT_PROFILE_SCALE_PAGE_REQUEST 0x46u
#define RADIANT_PROFILE_SCALE_PAGE_80 0x50u
#define RADIANT_PROFILE_SCALE_PAGE_81 0x51u

#define RADIANT_PROFILE_SCALE_CAP_SELECTED (1u << 0)
#define RADIANT_PROFILE_SCALE_CAP_EXCHANGE (1u << 1)
#define RADIANT_PROFILE_SCALE_CAP_ANT_FS (1u << 2)
#define RADIANT_PROFILE_SCALE_CAP_USER_DATA_SHIFT 3u
#define RADIANT_PROFILE_SCALE_CAP_USER_DATA_MASK (3u << RADIANT_PROFILE_SCALE_CAP_USER_DATA_SHIFT)
#define RADIANT_PROFILE_SCALE_CAP_USER_DATA_SEND (1u << RADIANT_PROFILE_SCALE_CAP_USER_DATA_SHIFT)
#define RADIANT_PROFILE_SCALE_CAP_USER_DATA_NEVER (2u << RADIANT_PROFILE_SCALE_CAP_USER_DATA_SHIFT)
#define RADIANT_PROFILE_SCALE_CAP_DISPLAY_NO_STORAGE (1u << 7)

struct radiant_profile_scale_weight {
	uint16_t user_id;
	uint8_t capabilities;
	uint16_t weight_kg_100; /* 0xFFFE computing, 0xFFFF failed */
};

struct radiant_profile_scale_user_profile {
	uint16_t user_id;
	uint8_t capabilities;
	uint8_t gender_age; /* bit 7 gender, bits 0..6 age */
	uint8_t height_cm;
	uint8_t descriptive;
};

struct radiant_profile_scale_legacy_data {
	uint16_t hydration_100; /* page 2 */
	uint16_t body_fat_100;  /* page 2 */
	uint16_t active_metabolic_4; /* page 3, quarter kcal/day */
	uint16_t basal_metabolic_4;  /* page 3, quarter kcal/day */
	uint16_t muscle_kg_100; /* page 4 */
	uint8_t bone_kg_10;     /* page 4 */
};

struct radiant_profile_scale {
	struct radiant_profile_common_id common_id;
	struct radiant_profile_scale_weight weight;
	uint32_t messages;
	uint8_t cycle_pos;
	uint8_t common_page; /* alternates 80/81 */
	bool profile_received;
	struct radiant_profile_scale_user_profile user_profile;
	struct radiant_profile_scale_legacy_data legacy;
};

int radiant_profile_scale_encode_weight(const struct radiant_profile_scale_weight *in,
					uint8_t body[8]);
int radiant_profile_scale_decode_weight(const uint8_t body[8],
					struct radiant_profile_scale_weight *out);
/* Invalid display profile, explicitly declaring that it stores no profiles. */
int radiant_profile_scale_encode_display_profile(uint8_t body[8]);
int radiant_profile_scale_decode_user_profile(const uint8_t body[8],
					      struct radiant_profile_scale_user_profile *out);

int radiant_profile_scale_init(struct radiant_profile_scale *scale,
			       const struct radiant_profile_common_id *id);
void radiant_profile_scale_set_weight(struct radiant_profile_scale *scale,
				      uint16_t user_id, uint8_t capabilities,
				      uint16_t weight_kg_100);
void radiant_profile_scale_set_legacy_data(struct radiant_profile_scale *scale,
					   const struct radiant_profile_scale_legacy_data *data);
/* One broadcast slot. Page 1 occurs at least every fourth message; both common
 * pages occur once in each 21-message window and alternate their order. */
int radiant_profile_scale_next(struct radiant_profile_scale *scale, uint8_t body[8]);
/* Route an acknowledged/broadcast received data body here. Page 58 is retained;
 * page 70 and other pages are intentionally ignored (no ANT-FS support). */
int radiant_profile_scale_on_message(struct radiant_profile_scale *scale,
				     const uint8_t body[8]);
uint32_t radiant_profile_scale_messages(const struct radiant_profile_scale *scale);

#ifdef __cplusplus
}
#endif
#endif
