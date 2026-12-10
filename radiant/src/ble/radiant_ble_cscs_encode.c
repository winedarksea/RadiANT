/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_cscs_encode.c - the CSC Measurement and CSC Feature values,
 * pure: no kernel, no Bluetooth host. See <radiant/radiant_ble_cscs.h>.
 */

#include <errno.h>

#include <radiant/radiant_ble_cscs.h>

static uint8_t *put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)(v >> 8);
	return p + 2;
}

int radiant_ble_cscs_encode(const struct radiant_ble_cscs_meas *m, uint8_t *buf, size_t cap)
{
	size_t need = 1u;
	uint8_t *p;

	if (m == NULL || buf == NULL) {
		return -EINVAL;
	}
	need += m->wheel_present ? 6u : 0u;
	need += m->crank_present ? 4u : 0u;
	if (cap < need) {
		return -ENOMEM;
	}

	buf[0] = (uint8_t)((m->wheel_present ? RADIANT_BLE_CSCS_FLAG_WHEEL : 0u) |
			   (m->crank_present ? RADIANT_BLE_CSCS_FLAG_CRANK : 0u));
	p = &buf[1];
	if (m->wheel_present) {
		p = put16(p, (uint16_t)(m->wheel_revs & 0xFFFFu));
		p = put16(p, (uint16_t)(m->wheel_revs >> 16));
		p = put16(p, m->wheel_time_1024);
	}
	if (m->crank_present) {
		p = put16(p, m->crank_revs);
		p = put16(p, m->crank_time_1024);
	}
	return (int)need;
}

uint16_t radiant_ble_cscs_feature(bool wheel, bool crank, bool multi_location)
{
	return (uint16_t)((wheel ? RADIANT_BLE_CSCS_FEAT_WHEEL : 0u) |
			  (crank ? RADIANT_BLE_CSCS_FEAT_CRANK : 0u) |
			  (multi_location ? RADIANT_BLE_CSCS_FEAT_MULTI_LOC : 0u));
}
