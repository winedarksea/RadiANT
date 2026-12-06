/* SPDX-License-Identifier: Apache-2.0 */
/*
 * treadmill_prov.c - the treadmill's half of device provenance. See
 * treadmill_prov.h.
 *
 * Provenance: docs/radiant-provenance-spec.md 12.1.4, 12.1.5, 12.1.8 and 12.3.11;
 * ruling R108. This project's own written specification.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_provenance.h>

#include "treadmill_prov.h"

void treadmill_prov_distance_init(struct treadmill_prov_distance *d)
{
	if (d != NULL) {
		d->carry = 0u;
	}
}

int treadmill_prov_distance_update(struct treadmill_prov_distance *d,
				   struct radiant_profile_energy *e, uint32_t speed_mm_s,
				   uint64_t now)
{
	struct radiant_profile_energy_update u;
	uint64_t dt;
	uint64_t total;
	uint64_t cm_s;
	int rc;

	if (d == NULL || e == NULL) {
		return -EINVAL;
	}
	if (!e->started) {
		return -ENODATA;
	}
	if (now < e->floor_end) {
		return -ERANGE;
	}
	dt = now - e->floor_end;
	if (dt == 0u) {
		return 0;
	}
	if (dt > UINT32_MAX) {
		return -ERANGE;
	}
	/* mm x counts: 15 996 mm/s (the belt's ceiling) x 2^32 counts fits 64
	 * bits with room to spare, and so does the carry (< 10 x dt). */
	total = (uint64_t)speed_mm_s * dt + d->carry;
	cm_s = total / (10u * dt);
	if (cm_s > UINT16_MAX) {
		/* 655 m/s: no belt. Credit the ceiling and drop the rest rather
		 * than wrap. */
		cm_s = UINT16_MAX;
		total = cm_s * 10u * dt;
	}
	u.end = now;
	u.dt = (uint32_t)dt;
	u.power_w = (uint16_t)cm_s;
	rc = radiant_profile_energy_update(e, &u);
	if (rc != 0) {
		return rc;
	}
	d->carry = total - cm_s * 10u * dt;
	return 0;
}

void treadmill_prov_cfg(const struct treadmill_prov_params *p, struct prov_glue_cfg *out)
{
	struct radiant_profile_prov_cfg *c = &out->prov;

	memset(out, 0, sizeof(*out));
	c->cls = RADIANT_PROFILE_PROV_CLASS_TREADMILL;
	/* Ruling R153: a speed modelled from the motor command is the setpoint
	 * reported in place of a measurement (kind 2), fixed at boot like the
	 * modelled trainer's (R104); a belt-measured speed is kind 0. */
	c->fields.reported_kind =
		(p->source == RADIANT_PROFILE_PROV_SOURCE_TREADMILL_MOTOR) ? 2u : 0u;
	c->fields.left_gain = RADIANT_PROFILE_PROV_GAIN_UNITY;
	c->fields.right_gain = RADIANT_PROFILE_PROV_GAIN_UNAVAILABLE;
	c->fields.crank_length = RADIANT_PROFILE_PROV_CRANK_UNAVAILABLE;
	c->fields.field_status = RADIANT_PROFILE_PROV_STATUS(
		RADIANT_PROFILE_PROV_STATUS_FACTORY, RADIANT_PROFILE_PROV_STATUS_UNAVAILABLE,
		RADIANT_PROFILE_PROV_STATUS_UNAVAILABLE);
	c->fields.cal_method = RADIANT_PROFILE_PROV_CAL_NONE;
	c->fields.dev_norm_threshold = 0u;
	c->fields.vouch = p->simulated ? RADIANT_PROFILE_PROV_VOUCH_SIMULATED : 0u;
	c->vouch_floor = c->fields.vouch;
	c->fields.source = p->source;
	c->source_fixed = true;
	c->dev_norm = RADIANT_PROFILE_PROV_DEV_NORM_NONE;
	c->cal_age_boot = RADIANT_PROFILE_PROV_CAL_AGE_NONE;
	c->update_period = p->update_period;
	prov_glue_firmware_id(p->version, RADIANT_PROFILE_PROV_VARIANT_TREADMILL, p->build_id,
			      c->firmware);
	/* c->sibling stays zero: an FE-C-only device (12.1.5). */

	out->serve_ch = p->serve_ch;
	out->channel_id[0] = (uint8_t)p->devnum;
	out->channel_id[1] = (uint8_t)(p->devnum >> 8);
	out->channel_id[2] = RADIANT_PROFILE_FEC_DEVICE_TYPE;
	out->channel_id[3] = p->trans_type;
	out->floor_t = p->floor_t;
	out->budget16 = p->budget16;
}
