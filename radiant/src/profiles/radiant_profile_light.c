/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_light.c - ANT+ Bike Lights page codecs, device types 0x23
 * and 0x24. See radiant_profile_light.h for the provenance and the two
 * layouts.
 *
 * No cryptography in this file and no call to radiant_sec. No radiant header
 * and no bridge header, direct or transitive.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_light.h>

bool radiant_profile_light_mode_defined(uint8_t mode)
{
	return mode <= RADIANT_PROFILE_LIGHT_MODE_STANDARD_LAST ||
	       (mode >= RADIANT_PROFILE_LIGHT_MODE_CUSTOM_FIRST &&
		mode <= RADIANT_PROFILE_LIGHT_MODE_CUSTOM_LAST);
}

static bool index_ok(uint8_t light_index)
{
	return light_index <= RADIANT_PROFILE_LIGHT_INDEX_MAX;
}

/* Table 7-5: 1 and 6 are reserved, "do not use". */
static bool type_ok(uint8_t light_type)
{
	return light_type <= 7u && light_type != 1u && light_type != 6u;
}

/* ── Page 1 ──────────────────────────────────────────────────────────── */

int radiant_profile_light_encode_state(const struct radiant_profile_light_state *s,
				       uint8_t *body)
{
	/* Battery 0 is reserved (Table 7-6); beam focus is 0-100 % or 0xFF. */
	if (s == NULL || body == NULL || !index_ok(s->light_index) ||
	    !type_ok(s->light_type) || s->battery < 1u || s->battery > 7u ||
	    s->n_sublights > 4u ||
	    (s->beam_focus > 100u && s->beam_focus != RADIANT_PROFILE_LIGHT_FOCUS_NONE) ||
	    s->mode > 63u || s->byte3_reserved > 0x1Fu || s->byte2_bit0 > 1u ||
	    s->byte6_bit0 > 1u) {
		return -EINVAL;
	}
	if (!radiant_profile_light_mode_defined(s->mode) ||
	    (s->intensity > 100u && s->intensity < RADIANT_PROFILE_LIGHT_INTENSITY_BRAKE)) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_STATE;
	body[1] = s->light_index;
	body[2] = (uint8_t)(s->byte2_bit0 | (s->radar_supported ? 0x02u : 0u) |
			    (uint8_t)(s->light_type << 2) | (uint8_t)(s->battery << 5));
	body[3] = (uint8_t)(s->n_sublights | (uint8_t)(s->byte3_reserved << 3));
	body[4] = s->seq;
	body[5] = s->beam_focus;
	body[6] = (uint8_t)(s->byte6_bit0 | (s->high_beam ? 0x02u : 0u) |
			    (uint8_t)(s->mode << 2));
	body[7] = s->intensity;
	return 0;
}

int radiant_profile_light_decode_state(const uint8_t *body,
				       struct radiant_profile_light_state *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_LIGHT_PAGE_STATE) {
		return -EINVAL;
	}
	out->light_index = body[1];
	out->byte2_bit0 = (uint8_t)(body[2] & 0x01u);
	out->radar_supported = (body[2] & 0x02u) != 0u;
	out->light_type = (uint8_t)((body[2] >> 2) & 0x07u);
	out->battery = (uint8_t)(body[2] >> 5);
	out->n_sublights = (uint8_t)(body[3] & 0x07u);
	out->byte3_reserved = (uint8_t)(body[3] >> 3);
	out->seq = body[4];
	out->beam_focus = body[5];
	out->byte6_bit0 = (uint8_t)(body[6] & 0x01u);
	out->high_beam = (body[6] & 0x02u) != 0u;
	out->mode = (uint8_t)(body[6] >> 2);
	out->intensity = body[7];
	return 0;
}

/* ── Page 2 ──────────────────────────────────────────────────────────── */

int radiant_profile_light_encode_caps(const struct radiant_profile_light_caps *c,
				      uint8_t *body)
{
	/* 7.5.2: every light supports at least 4 secondaries (Table 7-8: 4-63). */
	if (c == NULL || body == NULL || !index_ok(c->light_index) || c->n_modes > 63u ||
	    c->n_secondaries < 4u || c->n_secondaries > 63u || c->modes_reserved > 1u ||
	    (c->std_modes & 0x8001u) != 0u) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_CAPS;
	body[1] = c->light_index;
	body[2] = (uint8_t)((c->auto_intensity ? 0x01u : 0u) | (c->beam ? 0x02u : 0u) |
			    (uint8_t)(c->n_modes << 2));
	body[3] = c->battery_capacity;
	body[4] = (uint8_t)(c->n_secondaries | (c->focus_incapable ? 0x40u : 0u) |
			    (c->intensity_capable ? 0x80u : 0u));
	/* Bit N of the mask is mode N: byte 5 holds modes 1-7 in bits 1-7,
	 * byte 6 modes 8-14 in bits 0-6. */
	body[5] = (uint8_t)((c->std_modes & 0xFEu) | c->modes_reserved);
	body[6] = (uint8_t)(((c->std_modes >> 8) & 0x7Fu) | (c->sync_brake ? 0x80u : 0u));
	body[7] = c->light_types;
	return 0;
}

int radiant_profile_light_decode_caps(const uint8_t *body,
				      struct radiant_profile_light_caps *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_LIGHT_PAGE_CAPS) {
		return -EINVAL;
	}
	out->light_index = body[1];
	out->auto_intensity = (body[2] & 0x01u) != 0u;
	out->beam = (body[2] & 0x02u) != 0u;
	out->n_modes = (uint8_t)(body[2] >> 2);
	out->battery_capacity = body[3];
	out->n_secondaries = (uint8_t)(body[4] & 0x3Fu);
	out->focus_incapable = (body[4] & 0x40u) != 0u;
	out->intensity_capable = (body[4] & 0x80u) != 0u;
	out->modes_reserved = (uint8_t)(body[5] & 0x01u);
	out->std_modes = (uint16_t)((body[5] & 0xFEu) | ((uint16_t)(body[6] & 0x7Fu) << 8));
	out->sync_brake = (body[6] & 0x80u) != 0u;
	out->light_types = body[7];
	return 0;
}

/* ── Page 3 ──────────────────────────────────────────────────────────── */

/* Intensity: 0-100 %, 0x7E auto, 0x7F invalid (Table 7-14). */
static bool sub_ok(const struct radiant_profile_light_sub *s)
{
	return type_ok(s->light_type) && radiant_profile_light_mode_defined(s->mode) &&
	       (s->intensity <= 100u || s->intensity == 0x7Eu || s->intensity == 0x7Fu);
}

int radiant_profile_light_encode_sub_state(const struct radiant_profile_light_sub_state *s,
					   uint8_t *body)
{
	const struct radiant_profile_light_sub *a;
	const struct radiant_profile_light_sub *b;

	if (s == NULL || body == NULL || !index_ok(s->light_index)) {
		return -EINVAL;
	}
	a = &s->sub[0];
	b = &s->sub[1];
	/* 7.6.1: sub-light A is 1-3 (A+1 is then 2-4). */
	if (a->index < 1u || a->index > 3u || !sub_ok(a) || !sub_ok(b) ||
	    (b->index != 0u && b->index != (uint8_t)(a->index + 1u))) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_SUB_STATE;
	body[1] = s->light_index;
	body[2] = (uint8_t)(a->index | (uint8_t)(a->light_type << 3) |
			    (a->toggle ? 0x80u : 0u));
	body[3] = (uint8_t)((a->high_beam ? 0x02u : 0u) | (uint8_t)(a->mode << 2));
	body[4] = (uint8_t)(a->intensity | (a->battery_low ? 0x80u : 0u));
	if (b->index == 0u) {
		/* No sub-light A+1: best practice is all zero. */
		body[5] = 0u;
		body[6] = 0u;
		body[7] = 0u;
		return 0;
	}
	body[5] = (uint8_t)(b->light_type | (b->toggle ? 0x80u : 0u));
	body[6] = (uint8_t)((b->high_beam ? 0x02u : 0u) | (uint8_t)(b->mode << 2));
	body[7] = (uint8_t)(b->intensity | (b->battery_low ? 0x80u : 0u));
	return 0;
}

int radiant_profile_light_decode_sub_state(const uint8_t *body,
					   struct radiant_profile_light_sub_state *out)
{
	struct radiant_profile_light_sub *a;
	struct radiant_profile_light_sub *b;

	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_LIGHT_PAGE_SUB_STATE) {
		return -EINVAL;
	}
	a = &out->sub[0];
	b = &out->sub[1];
	out->light_index = body[1];
	a->index = (uint8_t)(body[2] & 0x07u);
	a->light_type = (uint8_t)((body[2] >> 3) & 0x07u);
	a->toggle = (body[2] & 0x80u) != 0u;
	a->high_beam = (body[3] & 0x02u) != 0u;
	a->mode = (uint8_t)(body[3] >> 2);
	a->intensity = (uint8_t)(body[4] & 0x7Fu);
	a->battery_low = (body[4] & 0x80u) != 0u;
	/* All-zero bytes 5-7 are 7.6.1's "no sub-light A+1". A real A+1 that
	 * is a headlight, off, at 0 % with its toggle clear encodes the same:
	 * the wire format cannot tell them apart, and this reads it as absent. */
	b->index = (body[5] == 0u && body[6] == 0u && body[7] == 0u)
			   ? 0u
			   : (uint8_t)(a->index + 1u);
	b->light_type = (uint8_t)(body[5] & 0x07u);
	b->toggle = (body[5] & 0x80u) != 0u;
	b->high_beam = (body[6] & 0x02u) != 0u;
	b->mode = (uint8_t)(body[6] >> 2);
	b->intensity = (uint8_t)(body[7] & 0x7Fu);
	b->battery_low = (body[7] & 0x80u) != 0u;
	return 0;
}

/* ── Page 4 ──────────────────────────────────────────────────────────── */

int radiant_profile_light_encode_sub_caps(const struct radiant_profile_light_sub_caps *c,
					  uint8_t *body)
{
	if (c == NULL || body == NULL || !index_ok(c->light_index) || c->n_modes > 63u ||
	    c->sub_index < 1u || c->sub_index > 4u || c->modes_reserved > 1u ||
	    (c->std_modes & 0x8001u) != 0u) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_SUB_CAPS;
	body[1] = c->light_index;
	body[2] = (uint8_t)((c->auto_intensity ? 0x01u : 0u) | (c->beam ? 0x02u : 0u) |
			    (uint8_t)(c->n_modes << 2));
	body[3] = (uint8_t)(c->sub_index | (c->part_of_principal ? 0x08u : 0u));
	body[4] = c->battery_capacity;
	body[5] = (uint8_t)((c->std_modes & 0xFEu) | c->modes_reserved);
	body[6] = (uint8_t)(((c->std_modes >> 8) & 0x7Fu) | (c->sync_brake ? 0x80u : 0u));
	body[7] = c->light_types;
	return 0;
}

int radiant_profile_light_decode_sub_caps(const uint8_t *body,
					  struct radiant_profile_light_sub_caps *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_LIGHT_PAGE_SUB_CAPS) {
		return -EINVAL;
	}
	out->light_index = body[1];
	out->auto_intensity = (body[2] & 0x01u) != 0u;
	out->beam = (body[2] & 0x02u) != 0u;
	out->n_modes = (uint8_t)(body[2] >> 2);
	out->sub_index = (uint8_t)(body[3] & 0x07u);
	out->part_of_principal = (body[3] & 0x08u) != 0u;
	out->battery_capacity = body[4];
	out->modes_reserved = (uint8_t)(body[5] & 0x01u);
	out->std_modes = (uint16_t)((body[5] & 0xFEu) | ((uint16_t)(body[6] & 0x7Fu) << 8));
	out->sync_brake = (body[6] & 0x80u) != 0u;
	out->light_types = body[7];
	return 0;
}

/* ── Page 6 ──────────────────────────────────────────────────────────── */

int radiant_profile_light_encode_sub_modes(uint8_t light_index, uint8_t sub_index,
					   uint16_t custom_modes, uint8_t *body)
{
	if (body == NULL || !index_ok(light_index) || sub_index < 1u || sub_index > 4u) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_SUB_MODES;
	body[1] = light_index;
	body[2] = sub_index;
	body[3] = 0u;
	body[4] = 0u;
	body[5] = 0u;
	body[6] = (uint8_t)(custom_modes & 0xFFu);
	body[7] = (uint8_t)(custom_modes >> 8);
	return 0;
}

int radiant_profile_light_decode_sub_modes(const uint8_t *body, uint8_t *light_index,
					   uint8_t *sub_index, uint16_t *custom_modes)
{
	if (body == NULL || light_index == NULL || sub_index == NULL ||
	    custom_modes == NULL || body[0] != RADIANT_PROFILE_LIGHT_PAGE_SUB_MODES) {
		return -EINVAL;
	}
	*light_index = body[1];
	*sub_index = (uint8_t)(body[2] & 0x07u);
	*custom_modes = (uint16_t)(body[6] | ((uint16_t)body[7] << 8));
	return 0;
}

/* ── Page 5 ──────────────────────────────────────────────────────────── */

uint8_t radiant_profile_light_mode_segments(const struct radiant_profile_light_mode_desc *m)
{
	uint8_t n = 0u;

	for (uint8_t i = 0u; i < RADIANT_PROFILE_LIGHT_SEGMENTS; i++) {
		if (m->seg[i] != RADIANT_PROFILE_LIGHT_LEVEL_OFF) {
			n = (uint8_t)(i + 1u);
		}
	}
	return n;
}

int radiant_profile_light_encode_mode(const struct radiant_profile_light_mode_desc *m,
				      uint8_t *body)
{
	/* Colours 4-6 are reserved (Table 7-18). */
	if (m == NULL || body == NULL || !index_ok(m->light_index) ||
	    !radiant_profile_light_mode_defined(m->mode) ||
	    m->pattern > RADIANT_PROFILE_LIGHT_PATTERN_DEFINED || m->duration_s > 31u ||
	    (m->colour > 3u && m->colour != 7u)) {
		return -EINVAL;
	}
	for (unsigned int i = 0u; i < RADIANT_PROFILE_LIGHT_SEGMENTS; i++) {
		if (m->seg[i] > RADIANT_PROFILE_LIGHT_LEVEL_HIGH) {
			return -EINVAL;
		}
	}
	if (m->pattern == RADIANT_PROFILE_LIGHT_PATTERN_DEFINED &&
	    (m->segment_10ms == 0u || radiant_profile_light_mode_segments(m) == 0u)) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_MODE;
	body[1] = m->light_index;
	body[2] = (uint8_t)(m->mode | (uint8_t)(m->pattern << 6));
	body[3] = m->segment_10ms;
	body[4] = (uint8_t)(m->duration_s | (uint8_t)(m->colour << 5));
	for (unsigned int i = 0u; i < 3u; i++) {
		body[5u + i] = (uint8_t)(m->seg[4u * i] | (uint8_t)(m->seg[4u * i + 1u] << 2) |
					 (uint8_t)(m->seg[4u * i + 2u] << 4) |
					 (uint8_t)(m->seg[4u * i + 3u] << 6));
	}
	return 0;
}

int radiant_profile_light_decode_mode(const uint8_t *body,
				      struct radiant_profile_light_mode_desc *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_LIGHT_PAGE_MODE) {
		return -EINVAL;
	}
	out->light_index = body[1];
	out->mode = (uint8_t)(body[2] & 0x3Fu);
	out->pattern = (uint8_t)(body[2] >> 6);
	out->segment_10ms = body[3];
	out->duration_s = (uint8_t)(body[4] & 0x1Fu);
	out->colour = (uint8_t)(body[4] >> 5);
	for (unsigned int i = 0u; i < RADIANT_PROFILE_LIGHT_SEGMENTS; i++) {
		out->seg[i] = (uint8_t)((body[5u + i / 4u] >> (2u * (i % 4u))) & 0x03u);
	}
	return 0;
}

/* ── Pages 16, 17 ────────────────────────────────────────────────────── */

int radiant_profile_light_encode_mfr(const struct radiant_profile_light_ident *i,
				     uint8_t *body)
{
	if (i == NULL || body == NULL || !index_ok(i->light_index)) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_MFR;
	body[1] = i->light_index;
	body[2] = 0u; /* reserved */
	body[3] = i->hw_revision;
	body[4] = (uint8_t)(i->manufacturer_id & 0xFFu);
	body[5] = (uint8_t)(i->manufacturer_id >> 8);
	body[6] = (uint8_t)(i->model_number & 0xFFu);
	body[7] = (uint8_t)(i->model_number >> 8);
	return 0;
}

int radiant_profile_light_encode_product(const struct radiant_profile_light_ident *i,
					 uint8_t *body)
{
	if (i == NULL || body == NULL || !index_ok(i->light_index)) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_PRODUCT;
	body[1] = i->light_index;
	body[2] = i->sw_supplemental;
	body[3] = i->sw_main;
	body[4] = (uint8_t)(i->serial_number & 0xFFu);
	body[5] = (uint8_t)((i->serial_number >> 8) & 0xFFu);
	body[6] = (uint8_t)((i->serial_number >> 16) & 0xFFu);
	body[7] = (uint8_t)((i->serial_number >> 24) & 0xFFu);
	return 0;
}

int radiant_profile_light_decode_ident(const uint8_t *body,
				       struct radiant_profile_light_ident *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] == RADIANT_PROFILE_LIGHT_PAGE_MFR) {
		out->light_index = body[1];
		out->hw_revision = body[3];
		out->manufacturer_id = (uint16_t)(body[4] | ((uint16_t)body[5] << 8));
		out->model_number = (uint16_t)(body[6] | ((uint16_t)body[7] << 8));
		return 0;
	}
	if (body[0] == RADIANT_PROFILE_LIGHT_PAGE_PRODUCT) {
		out->light_index = body[1];
		out->sw_supplemental = body[2];
		out->sw_main = body[3];
		out->serial_number = (uint32_t)body[4] | ((uint32_t)body[5] << 8) |
				     ((uint32_t)body[6] << 16) | ((uint32_t)body[7] << 24);
		return 0;
	}
	return -EINVAL;
}

/* ── Page 18 ─────────────────────────────────────────────────────────── */

int radiant_profile_light_encode_main_id(uint16_t device_number, uint8_t trans_type,
					 uint8_t *body)
{
	if (body == NULL) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_MAIN_ID;
	body[1] = 0xFFu;
	body[2] = 0xFFu;
	body[3] = 0xFFu;
	body[4] = 0xFFu;
	body[5] = (uint8_t)(device_number & 0xFFu);
	body[6] = (uint8_t)(device_number >> 8);
	body[7] = trans_type;
	return 0;
}

int radiant_profile_light_decode_main_id(const uint8_t *body, uint16_t *device_number,
					 uint8_t *trans_type)
{
	if (body == NULL || device_number == NULL || trans_type == NULL ||
	    body[0] != RADIANT_PROFILE_LIGHT_PAGE_MAIN_ID) {
		return -EINVAL;
	}
	*device_number = (uint16_t)(body[5] | ((uint16_t)body[6] << 8));
	*trans_type = body[7];
	return 0;
}

/* ── Page 19 ─────────────────────────────────────────────────────────── */

int radiant_profile_light_encode_supplement(uint8_t light_index, uint8_t sub_index,
					    uint8_t battery_pct, uint8_t *body)
{
	if (body == NULL || !index_ok(light_index) || sub_index > 4u ||
	    (battery_pct > 100u && battery_pct != 0xFFu)) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_SUPPLEMENT;
	body[1] = light_index;
	body[2] = sub_index;
	body[3] = 0u;
	body[4] = 0u;
	body[5] = 0u;
	body[6] = 0u;
	body[7] = battery_pct;
	return 0;
}

int radiant_profile_light_decode_supplement(const uint8_t *body, uint8_t *light_index,
					    uint8_t *sub_index, uint8_t *battery_pct)
{
	if (body == NULL || light_index == NULL || sub_index == NULL ||
	    battery_pct == NULL || body[0] != RADIANT_PROFILE_LIGHT_PAGE_SUPPLEMENT) {
		return -EINVAL;
	}
	*light_index = body[1];
	*sub_index = (uint8_t)(body[2] & 0x07u);
	*battery_pct = body[7];
	return 0;
}

/* ── Commands ────────────────────────────────────────────────────────── */

int radiant_profile_light_encode_disconnect(uint8_t light_index, uint8_t controller_id,
					    uint8_t *body)
{
	if (body == NULL || !index_ok(light_index)) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT;
	body[1] = light_index;
	/* Table 7-32 says "reserved, set to 0x00" in byte 2's value column
	 * and 7.16.2 says the controller fills it: 7.16.2 is followed. */
	body[2] = controller_id;
	for (unsigned int i = 3u; i < 8u; i++) {
		body[i] = 0u;
	}
	return 0;
}

int radiant_profile_light_decode_disconnect(const uint8_t *body, uint8_t *light_index,
					    uint8_t *controller_id)
{
	if (body == NULL || light_index == NULL || controller_id == NULL ||
	    body[0] != RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT) {
		return -EINVAL;
	}
	*light_index = body[1];
	*controller_id = body[2];
	return 0;
}

int radiant_profile_light_encode_connect(const struct radiant_profile_light_connect *c,
					 uint8_t *body)
{
	if (c == NULL || body == NULL || c->sub_index > 4u || c->state > 3u ||
	    !type_ok(c->light_type)) {
		return -EINVAL;
	}
	if (c->light_index != RADIANT_PROFILE_LIGHT_INDEX_NO_CHANGE &&
	    (c->light_index < 1u || c->light_index > RADIANT_PROFILE_LIGHT_INDEX_MAX)) {
		return -EINVAL;
	}
	if (c->n_secondaries != 0xFFu && (c->n_secondaries < 1u || c->n_secondaries > 62u)) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_CONNECT;
	body[1] = c->light_index;
	body[2] = c->n_secondaries;
	body[3] = c->controller_id;
	body[4] = (uint8_t)(c->sub_index | (uint8_t)(c->state << 3) |
			    (uint8_t)(c->light_type << 5));
	body[5] = (uint8_t)(c->main_device & 0xFFu);
	body[6] = (uint8_t)(c->main_device >> 8);
	body[7] = c->main_trans;
	return 0;
}

int radiant_profile_light_decode_connect(const uint8_t *body,
					 struct radiant_profile_light_connect *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_LIGHT_PAGE_CONNECT) {
		return -EINVAL;
	}
	out->light_index = body[1];
	out->n_secondaries = body[2];
	out->controller_id = body[3];
	out->sub_index = (uint8_t)(body[4] & 0x07u);
	out->state = (uint8_t)((body[4] >> 3) & 0x03u);
	out->light_type = (uint8_t)(body[4] >> 5);
	out->main_device = (uint16_t)(body[5] | ((uint16_t)body[6] << 8));
	out->main_trans = body[7];
	return 0;
}

int radiant_profile_light_encode_settings(const struct radiant_profile_light_settings *s,
					  uint8_t *body)
{
	if (s == NULL || body == NULL || !index_ok(s->light_index) || s->sub_index > 4u ||
	    s->light_type > 15u || s->auto_setting > 2u || s->brake_setting > 2u ||
	    s->beam > 3u || s->mode > 63u) {
		return -EINVAL;
	}
	/* Table 7-41: 1, 6 and 8-14 are reserved command types. */
	if (s->light_type == 1u || s->light_type == 6u ||
	    (s->light_type >= 8u && s->light_type <= 14u)) {
		return -EINVAL;
	}
	if (s->mode != 0u && !radiant_profile_light_mode_defined(s->mode)) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_SETTINGS;
	body[1] = s->light_index;
	body[2] = (uint8_t)(s->sub_index | (s->all_sublights ? 0x08u : 0u) |
			    (uint8_t)(s->light_type << 4));
	body[3] = s->seq;
	body[4] = s->controller_id;
	body[5] = (uint8_t)(s->auto_setting | (uint8_t)(s->brake_setting << 2) |
			    (s->keep_focus ? 0x10u : 0u) | (s->adjust_intensity ? 0x20u : 0u));
	body[6] = (uint8_t)(s->beam | (uint8_t)(s->mode << 2));
	body[7] = s->adjustment;
	return 0;
}

int radiant_profile_light_decode_settings(const uint8_t *body,
					  struct radiant_profile_light_settings *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_LIGHT_PAGE_SETTINGS) {
		return -EINVAL;
	}
	out->light_index = body[1];
	out->sub_index = (uint8_t)(body[2] & 0x07u);
	out->all_sublights = (body[2] & 0x08u) != 0u;
	out->light_type = (uint8_t)(body[2] >> 4);
	out->seq = body[3];
	out->controller_id = body[4];
	out->auto_setting = (uint8_t)(body[5] & 0x03u);
	out->brake_setting = (uint8_t)((body[5] >> 2) & 0x03u);
	out->keep_focus = (body[5] & 0x10u) != 0u;
	out->adjust_intensity = (body[5] & 0x20u) != 0u;
	out->beam = (uint8_t)(body[6] & 0x03u);
	out->mode = (uint8_t)(body[6] >> 2);
	out->adjustment = body[7];
	return 0;
}

int radiant_profile_light_encode_decimation(uint16_t timeout_ms, uint8_t rate,
					    uint8_t *body)
{
	if (body == NULL || rate > 1u) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_DECIMATION;
	body[1] = 0xFFu;
	body[2] = 0xFFu;
	body[3] = 0xFFu;
	body[4] = 0xFFu;
	body[5] = (uint8_t)(timeout_ms & 0xFFu);
	body[6] = (uint8_t)(timeout_ms >> 8);
	body[7] = rate;
	return 0;
}

int radiant_profile_light_decode_decimation(const uint8_t *body, uint16_t *timeout_ms,
					    uint8_t *rate)
{
	if (body == NULL || timeout_ms == NULL || rate == NULL ||
	    body[0] != RADIANT_PROFILE_LIGHT_PAGE_DECIMATION) {
		return -EINVAL;
	}
	*timeout_ms = (uint16_t)(body[5] | ((uint16_t)body[6] << 8));
	*rate = body[7];
	return 0;
}

int radiant_profile_light_encode_request(uint8_t light_index, uint8_t page,
					 uint8_t descriptor1, uint8_t response,
					 uint8_t *body)
{
	if (body == NULL || response == 0u ||
	    (light_index != 0xFFu && !index_ok(light_index))) {
		return -EINVAL;
	}
	body[0] = RADIANT_PROFILE_LIGHT_PAGE_REQUEST;
	body[1] = light_index;
	body[2] = 0xFFu;
	body[3] = descriptor1;
	body[4] = 0xFFu;
	body[5] = response;
	body[6] = page;
	body[7] = 0x01u;
	return 0;
}

int radiant_profile_light_decode_request(const uint8_t *body, uint8_t *light_index,
					 uint8_t *page, uint8_t *descriptor1,
					 uint8_t *response)
{
	if (body == NULL || light_index == NULL || page == NULL || descriptor1 == NULL ||
	    response == NULL || body[0] != RADIANT_PROFILE_LIGHT_PAGE_REQUEST ||
	    body[7] != 0x01u || body[5] == 0u) {
		return -EINVAL;
	}
	*light_index = body[1];
	*descriptor1 = body[3];
	*response = body[5];
	*page = body[6];
	return 0;
}

/* ── Shared layout ───────────────────────────────────────────────────── */

int radiant_profile_light_to_shared(uint8_t *body)
{
	uint8_t t;

	if (body == NULL || body[0] == RADIANT_PROFILE_LIGHT_PAGE_MAIN_ID) {
		return -EINVAL;
	}
	t = body[0];
	body[0] = body[1];
	body[1] = t;
	return 0;
}

void radiant_profile_light_from_shared(uint8_t *body)
{
	uint8_t t;

	if (body == NULL) {
		return;
	}
	t = body[0];
	body[0] = body[1];
	body[1] = t;
}
