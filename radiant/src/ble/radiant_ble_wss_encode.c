/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_wss_encode.c - the Weight Measurement encoder and the Weight
 * Scale Feature helpers. Pure: no kernel, no Bluetooth host. See
 * <radiant/radiant_ble_wss.h>.
 */

#include <errno.h>

#include <radiant/radiant_ble_wss.h>

static size_t put_le16(uint8_t *p, size_t n, uint16_t v)
{
	p[n] = (uint8_t)(v & 0xFFu);
	p[n + 1u] = (uint8_t)(v >> 8);
	return n + 2u;
}

int radiant_ble_wss_encode(const struct radiant_ble_wss_meas *m, uint8_t *buf, size_t cap)
{
	uint8_t flags;
	size_t need = 3u;
	size_t n = 0u;
	bool ok;

	if (m == NULL || buf == NULL) {
		return -EINVAL;
	}
	ok = m->weight != RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL;
	flags = m->imperial ? RADIANT_BLE_WSS_FLAG_IMPERIAL : 0u;
	if (ok && m->has_time) {
		flags |= RADIANT_BLE_WSS_FLAG_TIME_STAMP;
		need += 7u;
	}
	if (ok && m->has_user) {
		flags |= RADIANT_BLE_WSS_FLAG_USER_ID;
		need += 1u;
	}
	if (ok && m->has_bmi_height) {
		flags |= RADIANT_BLE_WSS_FLAG_BMI_HEIGHT;
		need += 4u;
	}
	if (cap < need) {
		return -ENOMEM;
	}

	buf[n++] = flags;
	n = put_le16(buf, n, m->weight);
	if ((flags & RADIANT_BLE_WSS_FLAG_TIME_STAMP) != 0u) {
		n = put_le16(buf, n, m->time.year);
		buf[n++] = m->time.month;
		buf[n++] = m->time.day;
		buf[n++] = m->time.hours;
		buf[n++] = m->time.minutes;
		buf[n++] = m->time.seconds;
	}
	if ((flags & RADIANT_BLE_WSS_FLAG_USER_ID) != 0u) {
		buf[n++] = m->user_id;
	}
	if ((flags & RADIANT_BLE_WSS_FLAG_BMI_HEIGHT) != 0u) {
		n = put_le16(buf, n, m->bmi_deci);
		n = put_le16(buf, n, m->height);
	}
	return (int)n;
}

uint16_t radiant_ble_wss_weight_si(uint32_t kg_100)
{
	/* 327.67 kg = 65534 x 0.005 kg, the largest valid value. */
	return (kg_100 <= 32767u) ? (uint16_t)(kg_100 * 2u) : RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL;
}

uint16_t radiant_ble_wss_weight_imperial(uint32_t kg_100)
{
	/* 1 kg = 2.20462262 lb; 0.01 kg -> 0.01 lb units, rounded. */
	uint64_t lb_100 = ((uint64_t)kg_100 * 220462262ull + 50000000ull) / 100000000ull;

	return (lb_100 < RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL) ? (uint16_t)lb_100
							     : RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL;
}

uint8_t radiant_ble_wss_weight_res_code(uint32_t res_10g)
{
	/* The SI step of each code, in 0.01 kg; code 7 (0.005 kg) is finer than
	 * any scale stated in 0.01 kg can be. */
	switch (res_10g) {
	case 50u:
		return 1u;
	case 20u:
		return 2u;
	case 10u:
		return 3u;
	case 5u:
		return 4u;
	case 2u:
		return 5u;
	case 1u:
		return 6u;
	default:
		return 0u;
	}
}

uint32_t radiant_ble_wss_feature(bool time_stamp, bool multi_user, bool bmi,
				 uint8_t weight_res_code, uint8_t height_res_code)
{
	uint32_t f = 0u;

	f |= time_stamp ? RADIANT_BLE_WSS_FEAT_TIME_STAMP : 0u;
	f |= multi_user ? RADIANT_BLE_WSS_FEAT_MULTI_USER : 0u;
	f |= bmi ? RADIANT_BLE_WSS_FEAT_BMI : 0u;
	f |= ((uint32_t)weight_res_code & 0x0Fu) << RADIANT_BLE_WSS_FEAT_WEIGHT_RES_SHIFT;
	f |= ((uint32_t)height_res_code & 0x07u) << RADIANT_BLE_WSS_FEAT_HEIGHT_RES_SHIFT;
	return f;
}

bool radiant_ble_wss_meas_fits_feature(const struct radiant_ble_wss_meas *m, uint32_t feature)
{
	if (m == NULL) {
		return false;
	}
	if (m->weight == RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL) {
		return true;
	}
	if (m->has_time && (feature & RADIANT_BLE_WSS_FEAT_TIME_STAMP) == 0u) {
		return false;
	}
	if (m->has_user && (feature & RADIANT_BLE_WSS_FEAT_MULTI_USER) == 0u) {
		return false;
	}
	if (m->has_bmi_height && (feature & RADIANT_BLE_WSS_FEAT_BMI) == 0u) {
		return false;
	}
	return true;
}
