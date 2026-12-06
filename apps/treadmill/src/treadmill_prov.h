/* SPDX-License-Identifier: Apache-2.0 */
/*
 * treadmill_prov.h - the treadmill's half of device provenance: the time and
 * distance class's measurement update and its configuration
 * (CONFIG_RADIANT_SEC_PROVENANCE, apps/treadmill/provision.conf).
 *
 * Provenance: docs/radiant-provenance-spec.md 12.1.4 (class 3, sources 9 and 10,
 * the vouch bits), 12.1.5 (the manifest, the settings record's time and
 * distance column, "The time and distance class is pinned now"), 12.1.8
 * ("A time and distance device credits distance the same way (speed x dt,
 * in centimetres x 1/32768 s)") and 12.3.11 (FE-C carriage); ruling R108
 * (variant 3). This project's own written specification; no ANT+ document
 * and no sdk-ant source was needed.
 *
 * THE ACCUMULATOR IS THE POWER NODES' ONE. radiant_profile_energy.h keeps
 * "value x (1/32768 s)" in 64 bits and floors to whole units when it latches;
 * for this class the value is a speed in cm/s and the units are centimetres
 * (12.1.5 field 23), so apps/common/prov_glue.c, the latch and the session
 * layer run unchanged. The belt speed is in mm/s, a tenth of the unit the
 * accumulator takes, so each update credits a whole cm/s value chosen so
 * that the credited distance tracks speed x dt in mm exactly, to within less
 * than 1 cm/s x one update's dt (treadmill_prov_distance_update()). A plain
 * truncation to cm/s would read up to 0.99 cm/s low on every update: 0.3 %
 * at 3 m/s, a systematic gap against the legacy distance FE-C page 16
 * carries from the same update.
 *
 * KERNEL-FREE: no lock, no clock, no thread. The caller serialises every call
 * on one accumulator (apps/treadmill: the system workqueue's node tick).
 */

#ifndef TREADMILL_PROV_H_
#define TREADMILL_PROV_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_energy.h>

#include "prov_glue.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The distance update's carry: the part of speed x dt (mm x 1/32768 s) not
 * yet credited as whole cm/s over an update's interval. Always below
 * 10 x the last update's dt. */
struct treadmill_prov_distance {
	uint64_t carry;
};

void treadmill_prov_distance_init(struct treadmill_prov_distance *d);

/*
 * One measurement update (12.1.8): the belt at `speed_mm_s` over the interval
 * from the accumulator's overlap floor (its last update, or its clock start)
 * to `now`, counts of the device clock. Credits floor((speed_mm_s x dt +
 * carry) / (10 x dt)) cm/s over that interval through
 * radiant_profile_energy_update() - so the latch hook runs first, exactly as
 * on the power nodes - and keeps the remainder. 0 on success or when `now`
 * is the floor (nothing to cover); -ENODATA with no clock start; -ERANGE for
 * an instant before the floor or an interval longer than 2^32 counts (36 h;
 * nothing credited); -EINVAL for NULL.
 */
int treadmill_prov_distance_update(struct treadmill_prov_distance *d,
				   struct radiant_profile_energy *e, uint32_t speed_mm_s,
				   uint64_t now);

/* What the treadmill's measurement side is built from. */
struct treadmill_prov_params {
	uint16_t devnum;         /* the FE-C channel's device number */
	uint8_t  trans_type;     /* its transmission type */
	uint8_t  serve_ch;       /* its radiant_ant channel number */
	uint8_t  source;         /* RADIANT_PROFILE_PROV_SOURCE_TREADMILL_* */
	bool     simulated;      /* vouch bit 0 as a floor (ruling R107) */
	uint32_t update_period;  /* U, counts of the device clock */
	const char *version;     /* "major.minor.patch" (the product record) */
	uint32_t build_id;       /* CONFIG_PROV_GLUE_BUILD_ID (ruling R108) */
	uint8_t  floor_t;        /* CONFIG_RADIANT_SEC_PROVENANCE_FEC_FLOOR_T */
	uint8_t  budget16;       /* CONFIG_RADIANT_SEC_PROVENANCE_FEC_BUDGET */
};

/*
 * The glue configuration of a treadmill serving on FE-C (12.1.4, 12.1.5):
 * class 3; the source given, fixed (a change can never move it, R107);
 * vouch bit 0 as a floor when simulated, else 0; reported-speed kind by the
 * source, fixed at boot (ruling R153, R104 by analogy): 2 (the setpoint
 * reported in place of a measurement) for source 10, modelled from the motor
 * command - the simulator's - and 0 (as measured) for source 9, belt measured;
 * the belt gain at unity, factory; the time and distance column's fixed
 * values (no right gain, no crank length, status 2 for both; dev_norm,
 * its threshold and the epoch reference unavailable); no auto-zero and no
 * calibration (this machine performs none, so the age is unavailable);
 * firmware id variant 3 (RADIANT_PROFILE_PROV_VARIANT_TREADMILL); no
 * sibling (an FE-C-only device); the serving channel ID
 * (devnum, 0x11, trans_type).
 */
void treadmill_prov_cfg(const struct treadmill_prov_params *p, struct prov_glue_cfg *out);

#ifdef __cplusplus
}
#endif

#endif /* TREADMILL_PROV_H_ */
