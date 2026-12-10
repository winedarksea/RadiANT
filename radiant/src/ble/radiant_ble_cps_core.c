/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_cps_core.c - the Cycling Power Measurement encoder and the
 * Cycling Power Control Point layer over radiant_ble_sc's CPS dialect. Pure:
 * no kernel, no Bluetooth host. Compiled into an image by
 * CONFIG_RADIANT_BLE_CPS and, unmodified, by radiant/tests/cps on native_sim.
 * See <radiant/radiant_ble_cps.h>.
 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_ble_cps.h>

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
	put16(p, (uint16_t)v);
	put16(&p[2], (uint16_t)(v >> 16));
}

int radiant_ble_cps_encode(const struct radiant_ble_cps_meas *m, uint32_t features,
			   uint8_t *buf, size_t cap)
{
	uint16_t flags = 0u;
	size_t need = 4u;
	size_t at;

	if (m == NULL || buf == NULL) {
		return -EINVAL;
	}
	if (m->balance_present && (features & RADIANT_BLE_CPS_F_BALANCE) != 0u) {
		flags |= RADIANT_BLE_CPS_MF_BALANCE;
		if (m->balance_left_ref) {
			flags |= RADIANT_BLE_CPS_MF_BALANCE_LEFT;
		}
		need += 1u;
	}
	if (m->torque_present && (features & RADIANT_BLE_CPS_F_TORQUE) != 0u) {
		flags |= RADIANT_BLE_CPS_MF_TORQUE;
		if (m->torque_crank_source) {
			flags |= RADIANT_BLE_CPS_MF_TORQUE_CRANK;
		}
		need += 2u;
	}
	if (m->wheel_present && (features & RADIANT_BLE_CPS_F_WHEEL) != 0u) {
		flags |= RADIANT_BLE_CPS_MF_WHEEL;
		need += 6u;
	}
	if (m->crank_present && (features & RADIANT_BLE_CPS_F_CRANK) != 0u) {
		flags |= RADIANT_BLE_CPS_MF_CRANK;
		need += 4u;
	}
	if (m->energy_present && (features & RADIANT_BLE_CPS_F_ENERGY) != 0u) {
		flags |= RADIANT_BLE_CPS_MF_ENERGY;
		need += 2u;
	}
	if (m->offset_indicator && (features & RADIANT_BLE_CPS_F_OFFSET_IND) != 0u) {
		flags |= RADIANT_BLE_CPS_MF_OFFSET_IND;
	}
	if (cap < need) {
		return -ENOMEM;
	}

	/* CPS 1.1 field order: flags, power, balance, torque, wheel, crank,
	 * (extreme magnitudes, angles, dead spots: never present), energy. */
	put16(&buf[0], flags);
	put16(&buf[2], (uint16_t)m->power_w);
	at = 4u;
	if ((flags & RADIANT_BLE_CPS_MF_BALANCE) != 0u) {
		buf[at++] = m->balance_half_pct;
	}
	if ((flags & RADIANT_BLE_CPS_MF_TORQUE) != 0u) {
		put16(&buf[at], m->acc_torque_32nm);
		at += 2u;
	}
	if ((flags & RADIANT_BLE_CPS_MF_WHEEL) != 0u) {
		put32(&buf[at], m->wheel_revs);
		put16(&buf[at + 4u], m->wheel_time_2048);
		at += 6u;
	}
	if ((flags & RADIANT_BLE_CPS_MF_CRANK) != 0u) {
		put16(&buf[at], m->crank_revs);
		put16(&buf[at + 2u], m->crank_time_1024);
		at += 4u;
	}
	if ((flags & RADIANT_BLE_CPS_MF_ENERGY) != 0u) {
		put16(&buf[at], m->energy_kj);
		at += 2u;
	}
	return (int)at;
}

bool radiant_ble_cps_features_valid(uint32_t features)
{
	if ((features & ~RADIANT_BLE_CPS_F_IMPLEMENTED) != 0u) {
		return false;
	}
	/* Distributed System Support 11 is reserved. */
	return ((features >> 20) & 3u) != 3u;
}

bool radiant_ble_cps_crank_length_valid(uint16_t half_mm)
{
	return half_mm >= RADIANT_BLE_CPS_CRANK_MIN_HALF_MM &&
	       half_mm <= RADIANT_BLE_CPS_CRANK_MAX_HALF_MM;
}

struct radiant_ble_sc_sensor radiant_ble_cps_sc_sensor(const struct radiant_ble_cps_sensor *s)
{
	struct radiant_ble_sc_sensor sc;

	memset(&sc, 0, sizeof(sc));
	if (s == NULL) {
		return sc;
	}
	sc.cumulative_supported = (s->features & RADIANT_BLE_CPS_F_WHEEL) != 0u;
	sc.calibration_supported = false; /* no op in the CPS dialect */
	sc.multiple_locations = (s->features & RADIANT_BLE_CPS_F_MULTI_LOCATION) != 0u;
	sc.locations = s->locations;
	sc.n_locations = s->n_locations;
	return sc;
}

struct radiant_ble_cps_cp_decision
radiant_ble_cps_cp_decide(const struct radiant_ble_cps_sensor *s, const uint8_t *data,
			  size_t len, bool indications_enabled, bool in_progress)
{
	struct radiant_ble_cps_cp_decision dec;
	struct radiant_ble_sc_sensor sc = radiant_ble_cps_sc_sensor(s);
	struct radiant_ble_sc_cp_decision base;

	memset(&dec, 0, sizeof(dec));
	base = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_cps, &sc, data, len,
					indications_enabled, in_progress);
	if (s == NULL && base.att_err == 0u) {
		base.att_err = RADIANT_BLE_ATT_INVALID_ATT_LEN;
	}
	dec.att_err = base.att_err;
	dec.request_op = base.request_op;
	dec.result = base.result;
	if (dec.att_err != 0u) {
		return dec;
	}

	switch (base.action) {
	case RADIANT_BLE_SC_ACT_SET_CUMULATIVE:
		dec.action = RADIANT_BLE_CPS_ACT_SET_CUMULATIVE;
		dec.cumulative = base.cumulative;
		return dec;
	case RADIANT_BLE_SC_ACT_SET_LOCATION:
		dec.action = RADIANT_BLE_CPS_ACT_SET_LOCATION;
		dec.location = base.location;
		return dec;
	case RADIANT_BLE_SC_ACT_UNKNOWN_OP:
		break;
	default:
		/* NONE (answered as it is: a refusal, or the location list).
		 * START_CALIBRATION cannot come from the CPS dialect. */
		return dec;
	}

	/* This layer's op codes. Everything else stays Op Code Not
	 * Supported, as the core left it. */
	dec.result = RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED;
	switch (dec.request_op) {
	case RADIANT_BLE_CPS_OP_SET_CRANK_LENGTH:
		if ((s->features & RADIANT_BLE_CPS_F_CRANK_LENGTH) == 0u) {
			break;
		}
		if (len != 3u) {
			dec.result = RADIANT_BLE_SC_RESULT_INVALID_PARAM;
			break;
		}
		dec.crank_length = (uint16_t)(data[1] | ((uint16_t)data[2] << 8));
		if (!radiant_ble_cps_crank_length_valid(dec.crank_length)) {
			dec.result = RADIANT_BLE_SC_RESULT_INVALID_PARAM;
			break;
		}
		dec.action = RADIANT_BLE_CPS_ACT_SET_CRANK_LENGTH;
		dec.result = RADIANT_BLE_SC_RESULT_SUCCESS;
		break;
	case RADIANT_BLE_CPS_OP_REQUEST_CRANK_LENGTH:
		if ((s->features & RADIANT_BLE_CPS_F_CRANK_LENGTH) == 0u) {
			break;
		}
		if (len != 1u) {
			dec.result = RADIANT_BLE_SC_RESULT_INVALID_PARAM;
			break;
		}
		dec.action = RADIANT_BLE_CPS_ACT_REQUEST_CRANK_LENGTH;
		dec.result = RADIANT_BLE_SC_RESULT_SUCCESS;
		break;
	case RADIANT_BLE_CPS_OP_START_OFFSET_COMP:
		if ((s->features & RADIANT_BLE_CPS_F_OFFSET_COMP) == 0u) {
			break;
		}
		if (len != 1u) {
			dec.result = RADIANT_BLE_SC_RESULT_INVALID_PARAM;
			break;
		}
		dec.action = RADIANT_BLE_CPS_ACT_START_OFFSET;
		dec.result = RADIANT_BLE_SC_RESULT_SUCCESS;
		break;
	default:
		break;
	}
	return dec;
}

int radiant_ble_cps_cp_respond(const struct radiant_ble_cps_sensor *s,
			       const struct radiant_ble_cps_cp_decision *dec, uint16_t value,
			       uint8_t *buf, size_t cap)
{
	const uint8_t *params = NULL;
	uint8_t v[2];
	size_t n = 0u;

	if (s == NULL || dec == NULL || dec->att_err != 0u) {
		return -EINVAL;
	}
	if (dec->result == RADIANT_BLE_SC_RESULT_SUCCESS) {
		if (dec->request_op == RADIANT_BLE_CPS_OP_REQUEST_LOCATIONS &&
		    (s->features & RADIANT_BLE_CPS_F_MULTI_LOCATION) != 0u) {
			params = s->locations;
			n = (s->locations != NULL) ? s->n_locations : 0u;
		} else if (dec->action == RADIANT_BLE_CPS_ACT_REQUEST_CRANK_LENGTH ||
			   dec->action == RADIANT_BLE_CPS_ACT_START_OFFSET) {
			put16(v, value);
			params = v;
			n = 2u;
		}
	}
	return radiant_ble_sc_cp_response(&radiant_ble_sc_dialect_cps, dec->request_op,
					  dec->result, params, n, buf, cap);
}
