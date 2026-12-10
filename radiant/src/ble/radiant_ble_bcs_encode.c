/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_bcs_encode.c - the Body Composition Measurement encoder.
 * Pure: no kernel, no Bluetooth host. See <radiant/radiant_ble_bcs.h>.
 */

#include <errno.h>

#include <radiant/radiant_ble_bcs.h>

/* The optional uint16 fields after User ID, in record order. */
static const uint16_t u16_fields[] = {
	RADIANT_BLE_BCS_FLAG_BASAL_METAB,   RADIANT_BLE_BCS_FLAG_MUSCLE_PCT,
	RADIANT_BLE_BCS_FLAG_MUSCLE_MASS,   RADIANT_BLE_BCS_FLAG_FAT_FREE_MASS,
	RADIANT_BLE_BCS_FLAG_SOFT_LEAN_MASS, RADIANT_BLE_BCS_FLAG_BODY_WATER,
	RADIANT_BLE_BCS_FLAG_IMPEDANCE,     RADIANT_BLE_BCS_FLAG_WEIGHT,
	RADIANT_BLE_BCS_FLAG_HEIGHT,
};

int radiant_ble_bcs_len(uint16_t flags)
{
	int n = 4; /* flags + Body Fat Percentage */

	if ((flags & RADIANT_BLE_BCS_FLAG_RESERVED) != 0u) {
		return -EINVAL;
	}
	n += ((flags & RADIANT_BLE_BCS_FLAG_TIME_STAMP) != 0u) ? 7 : 0;
	n += ((flags & RADIANT_BLE_BCS_FLAG_USER_ID) != 0u) ? 1 : 0;
	for (size_t i = 0u; i < sizeof(u16_fields) / sizeof(u16_fields[0]); i++) {
		n += ((flags & u16_fields[i]) != 0u) ? 2 : 0;
	}
	return n;
}

static size_t put_le16(uint8_t *p, size_t n, uint16_t v)
{
	p[n] = (uint8_t)(v & 0xFFu);
	p[n + 1u] = (uint8_t)(v >> 8);
	return n + 2u;
}

int radiant_ble_bcs_encode(const struct radiant_ble_bcs_meas *m, uint8_t *buf, size_t cap)
{
	uint16_t f;
	size_t n = 0u;
	int need;

	if (m == NULL || buf == NULL) {
		return -EINVAL;
	}
	f = m->flags;
	need = radiant_ble_bcs_len(f);
	if (need < 0) {
		return need;
	}
	if (cap < (size_t)need) {
		return -ENOMEM;
	}

	const uint16_t vals[] = {
		m->basal_metab_kj,  m->muscle_pct_deci, m->muscle_mass,
		m->fat_free_mass,   m->soft_lean_mass,  m->body_water_mass,
		m->impedance_deci,  m->weight,          m->height,
	};

	n = put_le16(buf, n, f);
	n = put_le16(buf, n, m->body_fat_deci);
	if ((f & RADIANT_BLE_BCS_FLAG_TIME_STAMP) != 0u) {
		n = put_le16(buf, n, m->time.year);
		buf[n++] = m->time.month;
		buf[n++] = m->time.day;
		buf[n++] = m->time.hours;
		buf[n++] = m->time.minutes;
		buf[n++] = m->time.seconds;
	}
	if ((f & RADIANT_BLE_BCS_FLAG_USER_ID) != 0u) {
		buf[n++] = m->user_id;
	}
	for (size_t i = 0u; i < sizeof(u16_fields) / sizeof(u16_fields[0]); i++) {
		if ((f & u16_fields[i]) != 0u) {
			n = put_le16(buf, n, vals[i]);
		}
	}
	return (int)n;
}

uint32_t radiant_ble_bcs_feature(uint32_t bits, uint8_t weight_res_code,
				 uint8_t height_res_code)
{
	return (bits & 0x7FFu) |
	       (((uint32_t)weight_res_code & 0x0Fu) << RADIANT_BLE_BCS_FEAT_WEIGHT_RES_SHIFT) |
	       (((uint32_t)height_res_code & 0x07u) << RADIANT_BLE_BCS_FEAT_HEIGHT_RES_SHIFT);
}
