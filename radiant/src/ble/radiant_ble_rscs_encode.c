/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_rscs_encode.c - the RSC Measurement encoder and the unit
 * helpers (<radiant/radiant_ble_rscs.h>). Pure: no kernel, no Bluetooth host.
 * The helpers moved here from apps/treadmill/src/treadmill_state.c with the
 * same results; the treadmill and the RSC publisher both call them.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_ble_rscs.h>

static size_t put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)(v >> 8);
	return 2u;
}

static size_t put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
	p[2] = (uint8_t)((v >> 16) & 0xFFu);
	p[3] = (uint8_t)(v >> 24);
	return 4u;
}

int radiant_ble_rscs_encode(const struct radiant_ble_rscs_meas *m, uint16_t features,
			    uint8_t *buf, size_t cap)
{
	bool stride;
	bool total;
	size_t need;
	size_t n;

	if (m == NULL || buf == NULL) {
		return -EINVAL;
	}

	stride = m->stride_present && (features & RADIANT_BLE_RSCS_FEAT_STRIDE) != 0u;
	total = m->total_present && (features & RADIANT_BLE_RSCS_FEAT_TOTAL) != 0u;
	need = RADIANT_BLE_RSCS_MEAS_MIN + (stride ? 2u : 0u) + (total ? 4u : 0u);
	if (cap < need) {
		return -ENOMEM;
	}

	/* Field order is the characteristic's: flags, speed, cadence, then the
	 * optional stride length and total distance in flag-bit order. */
	buf[0] = 0u;
	if (stride) {
		buf[0] |= RADIANT_BLE_RSCS_FLAG_STRIDE;
	}
	if (total) {
		buf[0] |= RADIANT_BLE_RSCS_FLAG_TOTAL;
	}
	if (m->running && (features & RADIANT_BLE_RSCS_FEAT_WALK_RUN) != 0u) {
		buf[0] |= RADIANT_BLE_RSCS_FLAG_RUNNING;
	}
	n = 1u;
	n += put_le16(&buf[n], m->speed_256);
	buf[n++] = m->cadence_spm;
	if (stride) {
		n += put_le16(&buf[n], m->stride_cm);
	}
	if (total) {
		n += put_le32(&buf[n], m->total_dm);
	}
	return (int)n;
}

uint16_t radiant_ble_rscs_speed_from_mm_s(uint32_t mm_s)
{
	uint64_t units = ((uint64_t)mm_s * 256u + 500u) / 1000u;

	return (units > 0xFFFFu) ? 0xFFFFu : (uint16_t)units;
}

uint8_t radiant_ble_rscs_cadence_from_strides16(uint32_t strides_min_16)
{
	/*
	 * TIMES TWO. One stride is two footfalls; ANT+ SDM and FE-C page 19
	 * count strides, RSC counts steps. The doubling happens BEFORE the
	 * rounding so that 85.5 strides/min is 171 steps rather than 172.
	 */
	uint64_t steps = ((uint64_t)strides_min_16 * 2u + 8u) / 16u;

	return (steps > 255u) ? 255u : (uint8_t)steps;
}

uint32_t radiant_ble_rscs_total_distance_dm(uint64_t distance_mm)
{
	return (uint32_t)((distance_mm / 100u) & 0xFFFFFFFFu);
}

uint16_t radiant_ble_rscs_stride_cm(uint32_t speed_mm_s, uint32_t strides_min_16)
{
	uint64_t num;
	uint64_t cm;

	if (strides_min_16 == 0u) {
		return 0u;
	}
	/* mm/s * 60 s/min / (strides/min) = mm per stride; the cadence is in
	 * 1/16, and mm -> cm is /10: cm = speed * 60 * 16 / (cad16 * 10). */
	num = (uint64_t)speed_mm_s * 96u; /* 60 * 16 / 10 */
	cm = (num + strides_min_16 / 2u) / strides_min_16;
	return (cm > 0xFFFFu) ? 0xFFFFu : (uint16_t)cm;
}
