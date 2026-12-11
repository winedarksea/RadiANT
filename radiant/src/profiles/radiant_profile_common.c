/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_common.c - ANT+ common pages 80, 81, 82 and 88 (encode), 84 and 88
 * (decode), and the page 70 request parser.
 *
 * Provenance: docs/device-profiles.md section "Common pages" (formerly
 * docs/ant-plus-profiles.md, absorbed into it) and its mirror
 * in tools/ant_pages.py (encode_common_80/81/82), which are this project's own
 * prior derivation. See the header for the full note and for why the serial
 * number's sentinel is a privacy rule rather than a convenience.

 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>

int radiant_profile_common_80(const struct radiant_profile_common_id *id, uint8_t *body)
{
	if (id == NULL || body == NULL) {
		return -EINVAL;
	}

	body[0] = RADIANT_PROFILE_COMMON_PAGE_80;
	body[1] = RADIANT_PROFILE_COMMON_INVALID_U8; /* reserved */
	body[2] = RADIANT_PROFILE_COMMON_INVALID_U8; /* reserved */
	body[3] = id->hw_revision;
	body[4] = (uint8_t)(id->manufacturer_id & 0xFFu);
	body[5] = (uint8_t)((id->manufacturer_id >> 8) & 0xFFu);
	body[6] = (uint8_t)(id->model_number & 0xFFu);
	body[7] = (uint8_t)((id->model_number >> 8) & 0xFFu);
	return 0;
}

int radiant_profile_common_81(const struct radiant_profile_common_id *id, uint8_t *body)
{
	if (id == NULL || body == NULL) {
		return -EINVAL;
	}

	body[0] = RADIANT_PROFILE_COMMON_PAGE_81;
	body[1] = RADIANT_PROFILE_COMMON_INVALID_U8; /* reserved */
	body[2] = id->sw_revision_supplemental;
	body[3] = id->sw_revision_main;
	body[4] = (uint8_t)(id->serial_number & 0xFFu);
	body[5] = (uint8_t)((id->serial_number >> 8) & 0xFFu);
	body[6] = (uint8_t)((id->serial_number >> 16) & 0xFFu);
	body[7] = (uint8_t)((id->serial_number >> 24) & 0xFFu);
	return 0;
}

int radiant_profile_common_82(const struct radiant_profile_common_battery *b, uint8_t *body)
{
	uint8_t descriptor;

	if (b == NULL || body == NULL || b->battery_count > 0x0Fu ||
	    b->battery_index > 0x0Fu) {
		return -EINVAL;
	}

	/* Byte [7]'s resolution bit is inverted: SET means 2-second units,
	 * clear means 16-second units. Getting it backwards scales operating
	 * time by 8 with nothing to catch it. */
	descriptor = (uint8_t)((b->coarse_voltage & 0x0Fu) |
			       ((b->status & 0x07u) << 4));
	if (!b->resolution_16s) {
		descriptor |= 0x80u;
	}

	body[0] = RADIANT_PROFILE_COMMON_PAGE_82;
	body[1] = RADIANT_PROFILE_COMMON_INVALID_U8; /* reserved */
	/* Table 6-13: count in bits 3..0, identifier in bits 7..4, 0xFF when
	 * the field is not used (count 0). */
	body[2] = (b->battery_count == 0u)
			  ? RADIANT_PROFILE_COMMON_INVALID_U8
			  : (uint8_t)(b->battery_count | (b->battery_index << 4));
	body[3] = (uint8_t)(b->operating_time & 0xFFu);
	body[4] = (uint8_t)((b->operating_time >> 8) & 0xFFu);
	body[5] = (uint8_t)((b->operating_time >> 16) & 0xFFu);
	body[6] = b->fractional_voltage;
	body[7] = descriptor;
	return 0;
}

int radiant_profile_common_decode_84(const uint8_t *body, struct radiant_profile_common_84 *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}

	/* Table 6-16 byte [0]. Checked rather than assumed: this decoder is
	 * reached from a path that dispatches on the whole 0x40-0x5D range
	 * (radiant_common_adapter.c), so "some other common page" is a routine
	 * caller here, not a bug - but it is the ADAPTER's job to filter, and a
	 * decoder that silently decoded page 0x50's manufacturer id as a
	 * temperature would make that filter's absence invisible. */
	if (body[0] != RADIANT_PROFILE_COMMON_PAGE_84) {
		return -EINVAL;
	}

	/* Byte [1] is reserved 0xFF and is deliberately NOT validated. A master
	 * that puts something else there is out of spec in a way that says
	 * nothing about bytes [2..7], and rejecting the page over it would
	 * discard good weather data to enforce a byte nobody reads. */

	out->slot[0].subpage = body[2];
	out->slot[0].raw = (uint16_t)body[4] | ((uint16_t)body[5] << 8);
	out->slot[1].subpage = body[3];
	out->slot[1].raw = (uint16_t)body[6] | ((uint16_t)body[7] << 8);

	return 0;
}

/* ── Page 70, Request Data Page ─────────────────────────────────────────── */

int radiant_profile_common_decode_70(const uint8_t *body, struct radiant_profile_common_70 *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_COMMON_PAGE_70) {
		return -EINVAL;
	}
	if (body[7] != RADIANT_PROFILE_COMMON_REQUEST_CMD_DATA_PAGE) {
		return -ENOTSUP;
	}
	/* Byte [5]: 0x00 is the document's "invalid", 0x80 is "until a
	 * successful acknowledge". */
	if (body[5] == 0u) {
		return -EINVAL;
	}

	out->page = body[6];
	out->count = (uint8_t)(body[5] & 0x7Fu);
	out->acked = (body[5] & 0x80u) != 0u;
	out->until_ack = (body[5] == 0x80u);
	out->descriptor1 = body[3];
	out->descriptor2 = body[4];
	return 0;
}

int radiant_profile_common_encode_70(uint8_t page, uint8_t response, uint8_t *body)
{
	if (body == NULL || response == 0u) {
		return -EINVAL;
	}

	body[0] = RADIANT_PROFILE_COMMON_PAGE_70;
	body[1] = RADIANT_PROFILE_COMMON_INVALID_U8; /* reserved */
	body[2] = RADIANT_PROFILE_COMMON_INVALID_U8; /* reserved */
	body[3] = RADIANT_PROFILE_COMMON_INVALID_U8; /* descriptor 1: no subpage */
	body[4] = RADIANT_PROFILE_COMMON_INVALID_U8; /* descriptor 2: no subpage */
	body[5] = response;
	body[6] = page;
	body[7] = RADIANT_PROFILE_COMMON_REQUEST_CMD_DATA_PAGE;
	return 0;
}

/* ── Page 88, Sensor Location ───────────────────────────────────────────── */

int radiant_profile_common_88(uint8_t location, uint8_t *body)
{
	if (body == NULL) {
		return -EINVAL;
	}

	body[0] = RADIANT_PROFILE_COMMON_PAGE_88;
	for (int i = 1; i < 7; i++) {
		body[i] = RADIANT_PROFILE_COMMON_INVALID_U8; /* reserved */
	}
	body[7] = location;
	return 0;
}

int radiant_profile_common_decode_88(const uint8_t *body, uint8_t *location)
{
	if (body == NULL || location == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_COMMON_PAGE_88) {
		return -EINVAL;
	}
	*location = body[7];
	return 0;
}

/* ── Pages 78 and 79, multi-component manufacturer and product ─────────── */

static int multi_byte(uint8_t count, uint8_t component, uint8_t *out)
{
	if (count > 0x0Fu || component > 0x0Fu) {
		return -EINVAL;
	}
	*out = (count == 0u) ? RADIANT_PROFILE_COMMON_INVALID_U8
			     : (uint8_t)(count | (uint8_t)(component << 4));
	return 0;
}

int radiant_profile_common_78(const struct radiant_profile_common_id *id,
			      uint8_t count, uint8_t component, uint8_t *body)
{
	uint8_t comp;

	if (id == NULL || body == NULL || multi_byte(count, component, &comp) != 0) {
		return -EINVAL;
	}

	body[0] = RADIANT_PROFILE_COMMON_PAGE_78;
	body[1] = RADIANT_PROFILE_COMMON_INVALID_U8; /* reserved */
	body[2] = comp;
	body[3] = id->hw_revision;
	body[4] = (uint8_t)(id->manufacturer_id & 0xFFu);
	body[5] = (uint8_t)((id->manufacturer_id >> 8) & 0xFFu);
	body[6] = (uint8_t)(id->model_number & 0xFFu);
	body[7] = (uint8_t)((id->model_number >> 8) & 0xFFu);
	return 0;
}

int radiant_profile_common_79(const struct radiant_profile_common_id *id,
			      uint8_t count, uint8_t component, uint8_t *body)
{
	uint8_t comp;

	if (id == NULL || body == NULL || multi_byte(count, component, &comp) != 0) {
		return -EINVAL;
	}

	body[0] = RADIANT_PROFILE_COMMON_PAGE_79;
	body[1] = comp;
	body[2] = id->sw_revision_supplemental;
	body[3] = id->sw_revision_main;
	body[4] = (uint8_t)(id->serial_number & 0xFFu);
	body[5] = (uint8_t)((id->serial_number >> 8) & 0xFFu);
	body[6] = (uint8_t)((id->serial_number >> 16) & 0xFFu);
	body[7] = (uint8_t)((id->serial_number >> 24) & 0xFFu);
	return 0;
}

int radiant_profile_common_decode_78(const uint8_t *body,
				     struct radiant_profile_common_multi *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_COMMON_PAGE_78) {
		return -EINVAL;
	}
	out->count = (uint8_t)(body[2] & 0x0Fu);
	out->component = (uint8_t)(body[2] >> 4);
	out->id.hw_revision = body[3];
	out->id.manufacturer_id = (uint16_t)(body[4] | ((uint16_t)body[5] << 8));
	out->id.model_number = (uint16_t)(body[6] | ((uint16_t)body[7] << 8));
	return 0;
}

int radiant_profile_common_decode_79(const uint8_t *body,
				     struct radiant_profile_common_multi *out)
{
	if (body == NULL || out == NULL || body[0] != RADIANT_PROFILE_COMMON_PAGE_79) {
		return -EINVAL;
	}
	out->count = (uint8_t)(body[1] & 0x0Fu);
	out->component = (uint8_t)(body[1] >> 4);
	out->id.sw_revision_supplemental = body[2];
	out->id.sw_revision_main = body[3];
	out->id.serial_number = (uint32_t)body[4] | ((uint32_t)body[5] << 8) |
				((uint32_t)body[6] << 16) | ((uint32_t)body[7] << 24);
	return 0;
}
