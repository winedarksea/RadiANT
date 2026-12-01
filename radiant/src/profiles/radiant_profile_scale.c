/* SPDX-License-Identifier: Apache-2.0 */
#include <errno.h>
#include <string.h>
#include <radiant/radiant_profile_scale.h>

int radiant_profile_scale_encode_weight(const struct radiant_profile_scale_weight *in,
					uint8_t body[8])
{
	if (in == NULL || body == NULL) return -EINVAL;
	body[0] = RADIANT_PROFILE_SCALE_PAGE_WEIGHT;
	body[1] = (uint8_t)in->user_id;
	body[2] = (uint8_t)(in->user_id >> 8);
	body[3] = in->capabilities;
	body[4] = 0xFFu;
	body[5] = 0xFFu;
	body[6] = (uint8_t)in->weight_kg_100;
	body[7] = (uint8_t)(in->weight_kg_100 >> 8);
	return 0;
}

int radiant_profile_scale_decode_weight(const uint8_t body[8],
					struct radiant_profile_scale_weight *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_SCALE_PAGE_WEIGHT)
		return -EINVAL;
	out->user_id = (uint16_t)body[1] | ((uint16_t)body[2] << 8);
	out->capabilities = body[3];
	out->weight_kg_100 = (uint16_t)body[6] | ((uint16_t)body[7] << 8);
	return 0;
}

int radiant_profile_scale_encode_display_profile(uint8_t body[8])
{
	if (body == NULL) return -EINVAL;
	body[0] = RADIANT_PROFILE_SCALE_PAGE_USER_PROFILE;
	body[1] = 0xFFu; body[2] = 0xFFu;
	body[3] = RADIANT_PROFILE_SCALE_CAP_DISPLAY_NO_STORAGE;
	body[4] = 0xFFu;
	body[5] = 0u; body[6] = 0u; body[7] = 0u;
	return 0;
}

int radiant_profile_scale_decode_user_profile(const uint8_t body[8],
					      struct radiant_profile_scale_user_profile *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_SCALE_PAGE_USER_PROFILE)
		return -EINVAL;
	out->user_id = (uint16_t)body[1] | ((uint16_t)body[2] << 8);
	out->capabilities = body[3];
	out->gender_age = body[5]; out->height_cm = body[6]; out->descriptive = body[7];
	return 0;
}

static void scale_encode_legacy(const struct radiant_profile_scale *s, uint8_t page,
				uint8_t body[8])
{
	body[0] = page;
	body[1] = (uint8_t)s->user_profile.user_id;
	body[2] = (uint8_t)(s->user_profile.user_id >> 8);
	body[3] = 0xFFu;
	if (page == 0x02u) {
		body[4] = (uint8_t)s->legacy.hydration_100;
		body[5] = (uint8_t)(s->legacy.hydration_100 >> 8);
		body[6] = (uint8_t)s->legacy.body_fat_100;
		body[7] = (uint8_t)(s->legacy.body_fat_100 >> 8);
	} else if (page == 0x03u) {
		body[4] = (uint8_t)s->legacy.active_metabolic_4;
		body[5] = (uint8_t)(s->legacy.active_metabolic_4 >> 8);
		body[6] = (uint8_t)s->legacy.basal_metabolic_4;
		body[7] = (uint8_t)(s->legacy.basal_metabolic_4 >> 8);
	} else {
		body[4] = 0xFFu;
		body[5] = (uint8_t)s->legacy.muscle_kg_100;
		body[6] = (uint8_t)(s->legacy.muscle_kg_100 >> 8);
		body[7] = s->legacy.bone_kg_10;
	}
}

int radiant_profile_scale_init(struct radiant_profile_scale *s,
			       const struct radiant_profile_common_id *id)
{
	if (s == NULL || id == NULL) return -EINVAL;
	memset(s, 0, sizeof(*s));
	s->common_id = *id;
	s->weight.user_id = 0xFFFFu;
	/* Exchange supported; ANT-FS absent; legacy body pages available after
	 * a valid profile arrives. These pages are for display only. */
	s->weight.capabilities = RADIANT_PROFILE_SCALE_CAP_EXCHANGE |
		RADIANT_PROFILE_SCALE_CAP_USER_DATA_SEND;
	s->weight.weight_kg_100 = 0xFFFEu;
	s->legacy.hydration_100 = 0xFFFFu;
	s->legacy.body_fat_100 = 0xFFFFu;
	s->legacy.active_metabolic_4 = 0xFFFFu;
	s->legacy.basal_metabolic_4 = 0xFFFFu;
	s->legacy.muscle_kg_100 = 0xFFFFu;
	s->legacy.bone_kg_10 = 0xFFu;
	s->common_page = RADIANT_PROFILE_SCALE_PAGE_80;
	s->legacy_next = 2u;
	return 0;
}

void radiant_profile_scale_set_weight(struct radiant_profile_scale *s, uint16_t user_id,
				      uint8_t capabilities, uint16_t weight)
{
	if (s == NULL) return;
	s->weight.user_id = user_id; s->weight.capabilities = capabilities;
	s->weight.weight_kg_100 = weight;
}

void radiant_profile_scale_set_legacy_data(struct radiant_profile_scale *s,
					   const struct radiant_profile_scale_legacy_data *data)
{
	if (s != NULL && data != NULL) s->legacy = *data;
}

/* Page 1 is forced once three other messages have passed (it is then the
 * fourth). The common page is due one message early, at 19, so that when
 * page 1 takes that slot the common page still lands by the 21st. */
#define SINCE_PAGE1_FORCE  3u
#define SINCE_COMMON_DUE   19u
#define SINCE_LEGACY_DUE   3u

static uint8_t inc_sat(uint8_t v)
{
	return v == UINT8_MAX ? v : (uint8_t)(v + 1u);
}

static bool profile_in_use(const struct radiant_profile_scale *s)
{
	return s->profile_received && s->user_profile.user_id != 0xFFFFu &&
	       (s->weight.capabilities & RADIANT_PROFILE_SCALE_CAP_EXCHANGE) != 0u;
}

static bool legacy_enabled(const struct radiant_profile_scale *s)
{
	/* Only a display that sent a real user profile can use pages 2..4
	 * (profile §6.4.2.4/§6.4.2.5); they are never part of a signed
	 * object. */
	return profile_in_use(s) &&
	       (s->weight.capabilities & RADIANT_PROFILE_SCALE_CAP_USER_DATA_MASK) ==
		       RADIANT_PROFILE_SCALE_CAP_USER_DATA_SEND;
}

bool radiant_profile_scale_slot_free(const struct radiant_profile_scale *s)
{
	return s != NULL && s->since_page1 < SINCE_PAGE1_FORCE &&
	       s->since_common < SINCE_COMMON_DUE;
}

void radiant_profile_scale_note_foreign(struct radiant_profile_scale *s)
{
	if (s == NULL) return;
	s->since_page1 = inc_sat(s->since_page1);
	s->since_common = inc_sat(s->since_common);
	s->since_legacy = inc_sat(s->since_legacy);
}

int radiant_profile_scale_next(struct radiant_profile_scale *s, uint8_t body[8])
{
	enum { K_PAGE1, K_COMMON, K_LEGACY } kind;
	int rc;
	if (s == NULL || body == NULL) return -EINVAL;
	if (s->since_page1 >= SINCE_PAGE1_FORCE) {
		kind = K_PAGE1;
	} else if (s->since_common >= SINCE_COMMON_DUE) {
		kind = K_COMMON;
	} else if (legacy_enabled(s) && s->since_legacy >= SINCE_LEGACY_DUE) {
		kind = K_LEGACY;
	} else {
		kind = K_PAGE1;
	}
	if (kind == K_COMMON) {
		rc = (s->common_page == RADIANT_PROFILE_SCALE_PAGE_80) ?
			radiant_profile_common_80(&s->common_id, body) :
			radiant_profile_common_81(&s->common_id, body);
		if (rc == 0) s->common_page = (uint8_t)(s->common_page ==
			RADIANT_PROFILE_SCALE_PAGE_80 ? RADIANT_PROFILE_SCALE_PAGE_81 :
			RADIANT_PROFILE_SCALE_PAGE_80);
	} else if (kind == K_LEGACY) {
		scale_encode_legacy(s, s->legacy_next, body);
		s->legacy_next = (uint8_t)(s->legacy_next == 4u ? 2u : s->legacy_next + 1u);
		rc = 0;
	} else {
		/* §6.4.1: page 1 names the profile in use, so a display can
		 * associate the data with its user. */
		struct radiant_profile_scale_weight w = s->weight;
		if (profile_in_use(s)) {
			w.user_id = s->user_profile.user_id;
		}
		rc = radiant_profile_scale_encode_weight(&w, body);
	}
	if (rc != 0) return rc;
	s->since_page1 = kind == K_PAGE1 ? 0u : inc_sat(s->since_page1);
	s->since_common = kind == K_COMMON ? 0u : inc_sat(s->since_common);
	s->since_legacy = kind == K_LEGACY ? 0u : inc_sat(s->since_legacy);
	s->messages++;
	return 0;
}

int radiant_profile_scale_on_message(struct radiant_profile_scale *s, const uint8_t body[8])
{
	if (s == NULL || body == NULL) return -EINVAL;
	if (body[0] == RADIANT_PROFILE_SCALE_PAGE_USER_PROFILE) {
		int rc = radiant_profile_scale_decode_user_profile(body, &s->user_profile);
		if (rc == 0) s->profile_received = s->user_profile.user_id != 0xFFFFu;
		return rc;
	}
	/* In particular, page 70 is ignored because this implementation has no ANT-FS. */
	return 0;
}

uint32_t radiant_profile_scale_messages(const struct radiant_profile_scale *s)
{
	return s == NULL ? 0u : s->messages;
}
