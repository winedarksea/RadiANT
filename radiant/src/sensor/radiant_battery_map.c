/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_battery_map.c - the battery mapping, pure: no kernel, no Bluetooth
 * host. Compiled into an image by CONFIG_RADIANT_BATTERY and, unmodified, by
 * radiant/tests/sensor on native_sim. See <radiant/radiant_battery.h>.
 */

#include <string.h>

#include <zephyr/drivers/sensor/battery.h>
#include <zephyr/toolchain.h>

#include <radiant/radiant_battery.h>
#include <radiant/radiant_profile_sdm.h>

/* Page 82 byte 7 bits 6..4: 7 is "Invalid" (6 is reserved). */
#define ANT82_STATUS_INVALID 7u
/* Coarse voltage nibble 0x0F is "Invalid". */
#define ANT82_COARSE_INVALID 0x0Fu
/* The 24-bit operating-time field. */
#define ANT82_TIME_MAX 0xFFFFFFu

BUILD_ASSERT(RADIANT_BATTERY_OCV_POINTS == BATTERY_OCV_TABLE_LEN,
	     "the OCV table shape is Zephyr's battery binding's");

/* Rest voltages of a typical single LiPo cell at 0, 10, .. 100 %, in uV. */
const int32_t radiant_battery_ocv_li_ion[RADIANT_BATTERY_OCV_POINTS] = {
	3300000, 3600000, 3690000, 3730000, 3770000, 3800000,
	3850000, 3920000, 3990000, 4070000, 4170000,
};

void radiant_battery_state_init(struct radiant_battery_state *s)
{
	if (s == NULL) {
		return;
	}
	memset(s, 0, sizeof(*s));
	s->soc_pct = RADIANT_BATTERY_SOC_UNKNOWN;
	s->mv = RADIANT_BATTERY_MV_UNKNOWN;
	s->present = true;
	s->charge = RADIANT_BATTERY_CHARGE_UNKNOWN;
	s->wired = RADIANT_BATTERY_WIRED_UNKNOWN;
	s->operating_time_s = RADIANT_BATTERY_OPTIME_UNKNOWN;
}

uint32_t radiant_battery_operating_time(uint32_t given_s, uint32_t uptime_s, bool uptime_fallback)
{
	if (given_s != RADIANT_BATTERY_OPTIME_UNKNOWN) {
		return given_s;
	}
	return uptime_fallback ? uptime_s : RADIANT_BATTERY_OPTIME_UNKNOWN;
}

void radiant_battery_merge_read(struct radiant_battery_state *s,
				const struct radiant_battery_read *r, uint8_t *fails,
				uint8_t fail_limit)
{
	uint8_t ok;

	if (s == NULL || r == NULL || fails == NULL) {
		return;
	}
	ok = r->ok;
	if (ok & RADIANT_BATTERY_READ_SOC) {
		s->soc_pct = r->soc_pct;
	}
	if (ok & RADIANT_BATTERY_READ_MV) {
		s->mv = r->mv;
	}
	if (ok & RADIANT_BATTERY_READ_PRESENT) {
		s->present = r->present;
	}
	if ((ok & r->want) == r->want) {
		*fails = 0u;
		return;
	}
	/* Something asked for did not come back: keep the last good value
	 * until fail_limit polls in a row have failed, then say unknown.
	 * "Present" is never invented from a failure. */
	if (*fails < UINT8_MAX) {
		(*fails)++;
	}
	if (*fails < fail_limit) {
		return;
	}
	if ((r->want & RADIANT_BATTERY_READ_SOC) && !(ok & RADIANT_BATTERY_READ_SOC)) {
		s->soc_pct = RADIANT_BATTERY_SOC_UNKNOWN;
	}
	if ((r->want & RADIANT_BATTERY_READ_MV) && !(ok & RADIANT_BATTERY_READ_MV)) {
		s->mv = RADIANT_BATTERY_MV_UNKNOWN;
	}
}

enum radiant_battery_level radiant_battery_level(const struct radiant_battery_state *s,
						 const struct radiant_battery_thresholds *t)
{
	uint8_t soc;

	if (s == NULL || t == NULL || !s->present || s->soc_pct > 100u) {
		return RADIANT_BATTERY_LEVEL_UNKNOWN;
	}
	soc = s->soc_pct;
	if (soc <= t->critical_pct) {
		return RADIANT_BATTERY_LEVEL_CRITICAL;
	}
	if (soc <= t->low_pct) {
		return RADIANT_BATTERY_LEVEL_LOW;
	}
	if (t->new_pct != 0u && soc >= t->new_pct) {
		return RADIANT_BATTERY_LEVEL_NEW;
	}
	if (soc < t->ok_pct) {
		return RADIANT_BATTERY_LEVEL_OK;
	}
	return RADIANT_BATTERY_LEVEL_GOOD;
}

uint8_t radiant_battery_ant82_status(enum radiant_battery_level level)
{
	switch (level) {
	case RADIANT_BATTERY_LEVEL_NEW:
		return RADIANT_PROFILE_COMMON_BATTERY_NEW;
	case RADIANT_BATTERY_LEVEL_GOOD:
		return RADIANT_PROFILE_COMMON_BATTERY_GOOD;
	case RADIANT_BATTERY_LEVEL_OK:
		return RADIANT_PROFILE_COMMON_BATTERY_OK;
	case RADIANT_BATTERY_LEVEL_LOW:
		return RADIANT_PROFILE_COMMON_BATTERY_LOW;
	case RADIANT_BATTERY_LEVEL_CRITICAL:
		return RADIANT_PROFILE_COMMON_BATTERY_CRITICAL;
	default:
		return ANT82_STATUS_INVALID;
	}
}

void radiant_battery_ant82(const struct radiant_battery_state *s,
			   enum radiant_battery_level level, uint8_t battery_count,
			   uint8_t battery_index, struct radiant_profile_common_battery *out)
{
	uint32_t t;
	uint32_t op_s;

	if (out == NULL) {
		return;
	}
	memset(out, 0, sizeof(*out));
	out->battery_count = (battery_count > 0x0Fu) ? 0u : battery_count;
	out->battery_index = (battery_index > 0x0Fu) ? 0u : battery_index;
	out->status = radiant_battery_ant82_status(level);
	out->coarse_voltage = ANT82_COARSE_INVALID;
	out->fractional_voltage = RADIANT_PROFILE_COMMON_INVALID_U8;
	if (s == NULL) {
		out->status = ANT82_STATUS_INVALID;
		return;
	}

	/* Whole volts 0..14 in the nibble, the rest in 1/256 V, rounded and
	 * kept below the next volt. */
	if (s->mv != RADIANT_BATTERY_MV_UNKNOWN && s->mv < 15000u) {
		uint32_t frac = (((uint32_t)(s->mv % 1000u)) * 256u + 500u) / 1000u;

		out->coarse_voltage = (uint8_t)(s->mv / 1000u);
		out->fractional_voltage = (uint8_t)((frac > 255u) ? 255u : frac);
	}

	/* 2 s units while they fit; 16 s units after; saturate. The field has
	 * no "not known" value: an unknown time goes out as 0. */
	op_s = (s->operating_time_s == RADIANT_BATTERY_OPTIME_UNKNOWN) ? 0u : s->operating_time_s;
	t = op_s / 2u;
	if (t <= ANT82_TIME_MAX) {
		out->resolution_16s = false;
		out->operating_time = t;
	} else {
		t = op_s / 16u;
		out->resolution_16s = true;
		out->operating_time = (t > ANT82_TIME_MAX) ? ANT82_TIME_MAX : t;
	}
}

uint8_t radiant_battery_sdm(const struct radiant_battery_state *s,
			    enum radiant_battery_level level)
{
	switch (level) {
	case RADIANT_BATTERY_LEVEL_NEW:
		return RADIANT_PROFILE_SDM_BATTERY_NEW;
	case RADIANT_BATTERY_LEVEL_GOOD:
		return RADIANT_PROFILE_SDM_BATTERY_GOOD;
	case RADIANT_BATTERY_LEVEL_OK:
		return RADIANT_PROFILE_SDM_BATTERY_OK;
	case RADIANT_BATTERY_LEVEL_LOW:
	case RADIANT_BATTERY_LEVEL_CRITICAL:
		return RADIANT_PROFILE_SDM_BATTERY_LOW;
	default:
		return (s != NULL && !s->present) ? RADIANT_PROFILE_SDM_BATTERY_NEW
						  : RADIANT_PROFILE_SDM_BATTERY_OK;
	}
}

void radiant_battery_bas(const struct radiant_battery_state *s,
			 enum radiant_battery_level level,
			 struct radiant_battery_bas *out)
{
	if (out == NULL) {
		return;
	}
	memset(out, 0, sizeof(*out));
	out->wired = RADIANT_BATTERY_WIRED_UNKNOWN;
	out->charge_state = RADIANT_BATTERY_CHARGE_UNKNOWN;
	if (s == NULL) {
		return;
	}
	out->present = s->present ? 1u : 0u;
	out->level_valid = s->present && s->soc_pct <= 100u;
	out->level_pct = out->level_valid ? s->soc_pct : 0u;
	out->wired = (s->wired <= RADIANT_BATTERY_WIRED_UNKNOWN) ? s->wired
								 : RADIANT_BATTERY_WIRED_UNKNOWN;
	out->charge_state = (s->charge <= RADIANT_BATTERY_CHARGE_IDLE)
				    ? s->charge : RADIANT_BATTERY_CHARGE_UNKNOWN;
	switch (level) {
	case RADIANT_BATTERY_LEVEL_NEW:
	case RADIANT_BATTERY_LEVEL_GOOD:
	case RADIANT_BATTERY_LEVEL_OK:
		out->charge_level = RADIANT_BATTERY_BAS_LEVEL_GOOD;
		break;
	case RADIANT_BATTERY_LEVEL_LOW:
		out->charge_level = RADIANT_BATTERY_BAS_LEVEL_LOW;
		break;
	case RADIANT_BATTERY_LEVEL_CRITICAL:
		out->charge_level = RADIANT_BATTERY_BAS_LEVEL_CRITICAL;
		break;
	default:
		out->charge_level = RADIANT_BATTERY_BAS_LEVEL_UNKNOWN;
		break;
	}
}

uint8_t radiant_battery_soc_from_ocv(const int32_t ocv_uv[RADIANT_BATTERY_OCV_POINTS],
				     uint32_t uv)
{
	int32_t milli_pct;

	if (ocv_uv == NULL) {
		return RADIANT_BATTERY_SOC_UNKNOWN;
	}
	if (uv > (uint32_t)INT32_MAX) {
		uv = (uint32_t)INT32_MAX;
	}
	milli_pct = battery_soc_lookup(ocv_uv, uv);
	if (milli_pct <= 0) {
		return 0u;
	}
	if (milli_pct >= 100000) {
		return 100u;
	}
	return (uint8_t)((milli_pct + 500) / 1000);
}
