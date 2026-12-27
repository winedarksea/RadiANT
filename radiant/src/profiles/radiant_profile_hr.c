/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_hr.c - ANT+ Heart Rate, device type 0x78.
 *
 * Provenance: the ANT+ Heart Rate Monitor device profile, as published in the
 * HRM sample documentation on thisisant.com - publicly retrievable, added to
 * this project on 2026-08-11 - by way of this repository's own two prior statements
 * of the same layouts: docs/device-profiles.md section "Heart Rate, device
 * type 0x78" (formerly docs/ant-plus-profiles.md, absorbed into it; cited by
 * section rather than by line number so the citation cannot silently drift)
 * and tools/ant_pages.py's five heart-rate
 * encoders, which are the byte-for-byte reference this file is checked
 * against. ANT+ device profiles are open spec and implementable anywhere in
 * this library (fact 5 of docs/decisions.md#adr-0008, amending
 * docs/decisions.md#adr-0002). No sdk-ant source was consulted
 * and nothing here derives from libant.a.
 *
 * There is no cryptography in this file and no call to radiant_sec anywhere in
 * it. See the header.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_compat.h>
#include <radiant/radiant_profile_hr.h>
#include <radiant/radiant_profile_sched.h>

/* The background rotation, in the order a strap walks it. */
static const uint8_t hr_background[RADIANT_PROFILE_HR_BACKGROUND_PAGES] = {
	RADIANT_PROFILE_HR_PAGE_DEFAULT,
	RADIANT_PROFILE_HR_PAGE_CUMULATIVE,
	RADIANT_PROFILE_HR_PAGE_MANUFACTURER,
	RADIANT_PROFILE_HR_PAGE_PRODUCT,
	RADIANT_PROFILE_HR_PAGE_CAPABILITIES,
	RADIANT_PROFILE_HR_PAGE_BATTERY,      /* while unknown, back to the start */
	RADIANT_PROFILE_HR_PAGE_MANUFACTURER, /* again: the number must be odd */
};

/* ── The pages ──────────────────────────────────────────────────────────── */

int radiant_profile_hr_encode(uint8_t page, const uint8_t body3[3], uint16_t event_time,
		      uint8_t beats, uint8_t computed_hr, bool toggle,
		      uint8_t *out)
{
	if (body3 == NULL || out == NULL) {
		return -EINVAL;
	}
	if (page > RADIANT_PROFILE_HR_PAGE_MASK) {
		/* Byte 0 bit 7 is the page-change toggle, so a page number here
		 * is 7-bit; nothing at or above 0x80 is expressible. Worth an
		 * error rather than a silent truncation. */
		return -EINVAL;
	}

	out[0] = (uint8_t)(page | (toggle ? RADIANT_PROFILE_HR_PAGE_TOGGLE : 0u));
	out[1] = body3[0];
	out[2] = body3[1];
	out[3] = body3[2];
	out[4] = (uint8_t)(event_time & 0xFFu);
	out[5] = (uint8_t)((event_time >> 8) & 0xFFu);
	out[6] = beats;
	out[7] = computed_hr;
	return 0;
}

/* Every encoder below hands radiant_profile_hr_encode() the same four tail values;
 * a page that changed bytes [4..7] would be a broken sensor, not a new page. */
static int hr_page(const struct radiant_profile_hr *hr, uint8_t page,
		   const uint8_t body3[3], bool toggle, uint8_t *out)
{
	if (hr == NULL) {
		return -EINVAL;
	}
	return radiant_profile_hr_encode(page, body3, hr->event_time, hr->beats,
				 hr->computed_hr, toggle, out);
}

int radiant_profile_hr_encode_default(const struct radiant_profile_hr *hr, bool toggle,
			      uint8_t *out)
{
	const uint8_t body3[3] = { RADIANT_PROFILE_COMMON_INVALID_U8,
				   RADIANT_PROFILE_COMMON_INVALID_U8,
				   RADIANT_PROFILE_COMMON_INVALID_U8 };

	return hr_page(hr, RADIANT_PROFILE_HR_PAGE_DEFAULT, body3, toggle, out);
}

int radiant_profile_hr_encode_cumulative(const struct radiant_profile_hr *hr, bool toggle,
				 uint8_t *out)
{
	uint8_t body3[3];

	if (hr == NULL) {
		return -EINVAL;
	}
	body3[0] = (uint8_t)(hr->operating_time_2s & 0xFFu);
	body3[1] = (uint8_t)((hr->operating_time_2s >> 8) & 0xFFu);
	body3[2] = (uint8_t)((hr->operating_time_2s >> 16) & 0xFFu);
	return hr_page(hr, RADIANT_PROFILE_HR_PAGE_CUMULATIVE, body3, toggle, out);
}

int radiant_profile_hr_encode_manufacturer(const struct radiant_profile_hr *hr, bool toggle,
				   uint8_t *out)
{
	uint8_t body3[3];

	if (hr == NULL) {
		return -EINVAL;
	}
	/* Eight bits of manufacturer id here, against common page 80's
	 * sixteen - different fields, separate struct members. */
	body3[0] = hr->cfg.manufacturer_id_8;
	body3[1] = (uint8_t)(hr->cfg.serial_upper16 & 0xFFu);
	body3[2] = (uint8_t)((hr->cfg.serial_upper16 >> 8) & 0xFFu);
	return hr_page(hr, RADIANT_PROFILE_HR_PAGE_MANUFACTURER, body3, toggle, out);
}

int radiant_profile_hr_encode_product(const struct radiant_profile_hr *hr, bool toggle,
			      uint8_t *out)
{
	uint8_t body3[3];

	if (hr == NULL) {
		return -EINVAL;
	}
	body3[0] = hr->cfg.hw_version;
	body3[1] = hr->cfg.sw_version;
	body3[2] = hr->cfg.model_number_8;
	return hr_page(hr, RADIANT_PROFILE_HR_PAGE_PRODUCT, body3, toggle, out);
}

int radiant_profile_hr_encode_previous_beat(const struct radiant_profile_hr *hr, bool toggle,
				    uint8_t *out)
{
	uint8_t body3[3];

	if (hr == NULL) {
		return -EINVAL;
	}
	/* Byte [1] is manufacturer-specific, 0xFF when unused - or an HR-RD
	 * strap's RD frequency enum (radiant_profile_hr_set_page4_byte1());
	 * bytes [2..3] are the PREVIOUS heartbeat event time, giving an R-R
	 * interval against bytes [4..5] from one packet. */
	body3[0] = hr->page4_byte1;
	body3[1] = (uint8_t)(hr->previous_event_time & 0xFFu);
	body3[2] = (uint8_t)((hr->previous_event_time >> 8) & 0xFFu);
	return hr_page(hr, RADIANT_PROFILE_HR_PAGE_PREVIOUS_BEAT, body3, toggle, out);
}

int radiant_profile_hr_encode_capabilities(const struct radiant_profile_hr *hr, bool toggle,
				   uint8_t *out)
{
	/* Reserved, features supported, features enabled. */
	const uint8_t body3[3] = { RADIANT_PROFILE_COMMON_INVALID_U8, 0u, 0u };

	return hr_page(hr, RADIANT_PROFILE_HR_PAGE_CAPABILITIES, body3, toggle, out);
}

int radiant_profile_hr_encode_battery(const struct radiant_profile_hr *hr, bool toggle,
			      uint8_t *out)
{
	uint8_t body3[3];

	if (hr == NULL) {
		return -EINVAL;
	}
	if (!hr->battery_known && hr->battery_level > 100u) {
		return -ENOTSUP;
	}
	body3[0] = hr->battery_level;
	if (hr->battery_known) {
		body3[1] = hr->cfg.battery.fractional_voltage;
		body3[2] = (uint8_t)((hr->cfg.battery.coarse_voltage & 0x0Fu) |
				     ((hr->cfg.battery.status & 0x07u) << 4));
	} else {
		body3[1] = RADIANT_PROFILE_COMMON_INVALID_U8;
		body3[2] = 0x7Fu; /* status and voltage invalid, bit 7 reserved */
	}
	return hr_page(hr, RADIANT_PROFILE_HR_PAGE_BATTERY, body3, toggle, out);
}

int radiant_profile_hr_encode_device_info(const struct radiant_profile_hr *hr, bool toggle,
				  uint8_t *out)
{
	uint8_t body3[3];

	if (hr == NULL) {
		return -EINVAL;
	}
	body3[0] = (uint8_t)(0xFCu | (hr->cfg.beats_computed ? 1u : 0u));
	body3[1] = RADIANT_PROFILE_COMMON_INVALID_U8;
	body3[2] = RADIANT_PROFILE_COMMON_INVALID_U8;
	return hr_page(hr, RADIANT_PROFILE_HR_PAGE_DEVICE_INFO, body3, toggle, out);
}

/* ── The master ─────────────────────────────────────────────────────────── */

bool radiant_profile_hr_toggle(const struct radiant_profile_hr *hr)
{
	if (hr == NULL) {
		return false;
	}
	/* Transmitted messages, not data pages - common and compat pages are
	 * messages too, and a toggle that skipped them would drift out of the
	 * sensor's sequence. */
	return ((hr->messages / RADIANT_PROFILE_HR_TOGGLE_INTERVAL) & 1u) != 0u;
}

static bool hr_toggle_cb(void *user)
{
	return radiant_profile_hr_toggle((const struct radiant_profile_hr *)user);
}

/*
 * One data slot. `page` (what the engine's rotation offered) is ignored:
 * this profile's rotation is not round-robin - page 0x04 goes out every data
 * slot except one in 65, which takes the next background page instead.
 */
/* The pages this master serves on request, WITHOUT the toggle. */
static int hr_encode_requested(const struct radiant_profile_hr *hr, uint8_t page,
			       uint8_t *body)
{
	switch (page) {
	/* Every page this master sends is also served on request.
	 * An Edge 1040 asks for 0x02 and 0x03 right after pairing. */
	case RADIANT_PROFILE_HR_PAGE_DEFAULT:
		return radiant_profile_hr_encode_default(hr, false, body);
	case RADIANT_PROFILE_HR_PAGE_CUMULATIVE:
		return radiant_profile_hr_encode_cumulative(hr, false, body);
	case RADIANT_PROFILE_HR_PAGE_MANUFACTURER:
		return radiant_profile_hr_encode_manufacturer(hr, false, body);
	case RADIANT_PROFILE_HR_PAGE_PRODUCT:
		return radiant_profile_hr_encode_product(hr, false, body);
	case RADIANT_PROFILE_HR_PAGE_PREVIOUS_BEAT:
		return radiant_profile_hr_encode_previous_beat(hr, false, body);
	case RADIANT_PROFILE_HR_PAGE_CAPABILITIES:
		return radiant_profile_hr_encode_capabilities(hr, false, body);
	case RADIANT_PROFILE_HR_PAGE_BATTERY:
		return radiant_profile_hr_encode_battery(hr, false, body);
	case RADIANT_PROFILE_HR_PAGE_DEVICE_INFO:
		return radiant_profile_hr_encode_device_info(hr, false, body);
	case RADIANT_PROFILE_COMMON_PAGE_80:
		return radiant_profile_common_80(&hr->cfg.id, body);
	case RADIANT_PROFILE_COMMON_PAGE_81:
		return radiant_profile_common_81(&hr->cfg.id, body);
	case RADIANT_PROFILE_COMMON_PAGE_82:
		if (hr->cfg.common_82_every != 0u) {
			return radiant_profile_common_82(&hr->cfg.battery, body);
		}
		break;
	default:
		break;
	}
	if (hr->cfg.request_page == NULL) {
		return -ENOTSUP;
	}
	return hr->cfg.request_page(page, body, hr->cfg.request_user);
}

static int hr_data_page(uint8_t page, uint8_t counter, uint8_t *body,
			void *user)
{
	struct radiant_profile_hr *hr = (struct radiant_profile_hr *)user;
	bool               toggle;
	uint8_t            background;

	(void)page;
	/* Device type 0x78 has no envelope-style event counter; its
	 * accumulators are the beat count and event time in the shared tail. */
	(void)counter;

	if (hr == NULL) {
		return -EINVAL;
	}

	toggle = radiant_profile_hr_toggle(hr);

	/* A page 70 request takes the slot BEFORE the data-page count moves,
	 * so the one-in-65 background page is delayed, not lost. */
	if (hr->on_request_left != 0u) {
		int rc = hr_encode_requested(hr, hr->on_request_page, body);

		hr->on_request_left--;
		if (rc == 0) {
			if (toggle) {
				body[0] |= RADIANT_PROFILE_HR_PAGE_TOGGLE;
			}
			return 0;
		}
		/* The builder changed its mind: send the rotation's page. */
	}

	hr->data_pages++;

	if ((hr->data_pages % RADIANT_PROFILE_HR_BACKGROUND_INTERVAL) != 0u) {
		return radiant_profile_hr_encode_previous_beat(hr, toggle, body);
	}

	background = hr_background[hr->background_next];
	hr->background_next = (uint8_t)((hr->background_next + 1u) %
					RADIANT_PROFILE_HR_BACKGROUND_PAGES);
	if (background == RADIANT_PROFILE_HR_PAGE_BATTERY) {
		if (radiant_profile_hr_encode_battery(hr, toggle, body) == 0) {
			return 0;
		}
		background = hr_background[0];
		hr->background_next = 1u;
	}

	switch (background) {
	case RADIANT_PROFILE_HR_PAGE_DEFAULT:
		return radiant_profile_hr_encode_default(hr, toggle, body);
	case RADIANT_PROFILE_HR_PAGE_CUMULATIVE:
		return radiant_profile_hr_encode_cumulative(hr, toggle, body);
	case RADIANT_PROFILE_HR_PAGE_MANUFACTURER:
		return radiant_profile_hr_encode_manufacturer(hr, toggle, body);
	case RADIANT_PROFILE_HR_PAGE_CAPABILITIES:
		return radiant_profile_hr_encode_capabilities(hr, toggle, body);
	default:
		return radiant_profile_hr_encode_product(hr, toggle, body);
	}
}

/*
 * The common pages carry the toggle too - every page on this device type
 * does, so a sensor that emitted 0x50 with the toggle clear while its data
 * pages carried it set would be inconsistent with itself.
 */
static int hr_common_80(uint8_t *body, void *user)
{
	struct radiant_profile_hr *hr = (struct radiant_profile_hr *)user;
	int                rc;

	if (hr == NULL) {
		return -EINVAL;
	}
	rc = radiant_profile_common_80(&hr->cfg.id, body);
	if (rc == 0 && radiant_profile_hr_toggle(hr)) {
		body[0] |= RADIANT_PROFILE_HR_PAGE_TOGGLE;
	}
	return rc;
}

static int hr_common_81(uint8_t *body, void *user)
{
	struct radiant_profile_hr *hr = (struct radiant_profile_hr *)user;
	int                rc;

	if (hr == NULL) {
		return -EINVAL;
	}
	rc = radiant_profile_common_81(&hr->cfg.id, body);
	if (rc == 0 && radiant_profile_hr_toggle(hr)) {
		body[0] |= RADIANT_PROFILE_HR_PAGE_TOGGLE;
	}
	return rc;
}

static int hr_common_82(uint8_t *body, void *user)
{
	struct radiant_profile_hr *hr = (struct radiant_profile_hr *)user;
	int                rc;

	if (hr == NULL) {
		return -EINVAL;
	}
	rc = radiant_profile_common_82(&hr->cfg.battery, body);
	if (rc == 0 && radiant_profile_hr_toggle(hr)) {
		body[0] |= RADIANT_PROFILE_HR_PAGE_TOGGLE;
	}
	return rc;
}

int radiant_profile_hr_init(struct radiant_profile_hr *hr, const struct radiant_profile_hr_cfg *cfg)
{
	struct radiant_profile_sched_cfg sched_cfg;

	if (hr == NULL || cfg == NULL) {
		return -EINVAL;
	}

	memset(hr, 0, sizeof(*hr));
	hr->cfg = *cfg;
	hr->page4_byte1 = RADIANT_PROFILE_COMMON_INVALID_U8;
	hr->battery_level = RADIANT_PROFILE_COMMON_INVALID_U8;
	hr->battery_known = cfg->common_82_every != 0u;
	hr->rotation[0] = RADIANT_PROFILE_HR_PAGE_PREVIOUS_BEAT;

	memset(&sched_cfg, 0, sizeof(sched_cfg));
	sched_cfg.desc = NULL; /* pages are fixed by the ANT+ HR document, not
				* announced by a schema */
	sched_cfg.pages = hr->rotation;
	sched_cfg.n_pages = (uint8_t)sizeof(hr->rotation);
	sched_cfg.data_page = hr_data_page;
	sched_cfg.common_80 = hr_common_80;
	sched_cfg.common_81 = hr_common_81;
	sched_cfg.common_82 = (cfg->common_82_every != 0u) ? hr_common_82 : NULL;
	sched_cfg.common_82_every = cfg->common_82_every;
	sched_cfg.user = hr;

	return radiant_profile_sched_init(&hr->sched, &sched_cfg);
}

int radiant_profile_hr_set_compat(struct radiant_profile_hr *hr, struct radiant_profile_compat *compat)
{
	if (hr == NULL) {
		return -EINVAL;
	}

	hr->compat = compat;
	if (compat == NULL) {
		return radiant_profile_sched_set_client(&hr->sched, NULL);
	}

	/* The compat layer needs one fact about heart rate: the toggle for the
	 * message about to go out. */
	compat->cfg.toggle = hr_toggle_cb;
	compat->cfg.user = hr;
	return radiant_profile_compat_attach(compat, &hr->sched);
}

void radiant_profile_hr_beat(struct radiant_profile_hr *hr, uint16_t event_time)
{
	if (hr == NULL) {
		return;
	}
	hr->previous_event_time = hr->event_time;
	hr->event_time = event_time;
	hr->beats++; /* wraps at 256, and is MEANT to */
}

void radiant_profile_hr_beats(struct radiant_profile_hr *hr, uint16_t n, uint16_t event_time)
{
	if (hr == NULL || n == 0u) {
		return;
	}
	/* prev is the last beat actually delivered, not one of the n. */
	hr->previous_event_time = hr->event_time;
	hr->event_time = event_time;
	hr->beats = (uint8_t)(hr->beats + n);
}

void radiant_profile_hr_set_computed(struct radiant_profile_hr *hr, uint8_t bpm)
{
	if (hr != NULL) {
		hr->computed_hr = bpm;
	}
}

void radiant_profile_hr_set_operating_time(struct radiant_profile_hr *hr, uint32_t seconds)
{
	if (hr != NULL) {
		hr->operating_time_2s = (seconds / RADIANT_PROFILE_HR_OPERATING_UNIT_S) &
					0xFFFFFFu;
	}
}

enum radiant_profile_slot_kind radiant_profile_hr_next(struct radiant_profile_hr *hr, uint64_t now_us,
				       uint8_t *body)
{
	enum radiant_profile_slot_kind kind;

	if (hr == NULL || body == NULL) {
		return RADIANT_PROFILE_SLOT_IDLE;
	}

	if (hr->compat != NULL) {
		kind = radiant_profile_compat_next(hr->compat, &hr->sched, now_us, body);
	} else {
		kind = radiant_profile_sched_next(&hr->sched, body);
	}

	/* AFTER the message is built, not before: the toggle for message k is
	 * (k / 4) & 1, so advancing first would put every message in the next
	 * message's phase. */
	if (kind != RADIANT_PROFILE_SLOT_IDLE) {
		hr->messages++;
	}
	return kind;
}

void radiant_profile_hr_set_battery(struct radiant_profile_hr *hr,
				  const struct radiant_profile_common_battery *b)
{
	if (hr == NULL || b == NULL) {
		return;
	}
	hr->cfg.battery = *b;
	hr->battery_known = true;
}

void radiant_profile_hr_set_battery_level(struct radiant_profile_hr *hr, uint8_t percent)
{
	if (hr != NULL) {
		hr->battery_level =
			percent <= 100u ? percent : RADIANT_PROFILE_COMMON_INVALID_U8;
	}
}

void radiant_profile_hr_set_page4_byte1(struct radiant_profile_hr *hr, uint8_t v)
{
	if (hr != NULL) {
		hr->page4_byte1 = v;
	}
}

int radiant_profile_hr_request(struct radiant_profile_hr *hr, uint8_t page, uint8_t count)
{
	uint8_t scratch[8];
	int     rc;

	if (hr == NULL) {
		return -EINVAL;
	}
	rc = hr_encode_requested(hr, page, scratch);
	if (rc != 0) {
		return rc;
	}
	hr->on_request_page = page;
	hr->on_request_left = (count == 0u) ? 1u : count;
	return 0;
}

int radiant_profile_hr_handle_request(struct radiant_profile_hr *hr, const uint8_t *body)
{
	struct radiant_profile_common_70 req;
	int rc;

	if (hr == NULL) {
		return -EINVAL;
	}
	rc = radiant_profile_common_decode_70(body, &req);
	if (rc != 0) {
		return rc;
	}
	return radiant_profile_hr_request(hr, req.page,
					  req.until_ack ? RADIANT_PROFILE_HR_REQUEST_UNTIL_ACK_COPIES
							: req.count);
}
