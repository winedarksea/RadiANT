/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_energy.h - the one energy accumulator a power device keeps.
 *
 * Provenance: docs/radiant-provenance-spec.md 12.1.8, "Energy" and "E(X), the
 * accumulator at an instant" - this project's own written specification. The
 * two legacy fields it also feeds (an update event count and a running sum of
 * watts) are the ones docs/device-profiles.md tables for FE-C page 25 and
 * Bicycle Power page 0x10. No ANT+ document beyond those tables was needed,
 * no sdk-ant source was consulted, and nothing here derives from libant.a.
 *
 * Kernel-free, like the page codecs beside it: it is TOLD the time, in counts
 * of the 32,768 Hz device clock, so a test can drive an hour of riding in a
 * counted loop.
 *
 * ---------------------------------------------------------------------------
 * The rule this file is
 * ---------------------------------------------------------------------------
 *
 * A device credits energy in exactly one place: each MEASUREMENT UPDATE (each
 * time it recomputes the power it broadcasts) carries a power P and the
 * interval dt that power covers, measured on the device clock, and adds
 * P x dt here, in watts x (1/32768 s), in 64 bits. Joules (the floor of the
 * accumulator over 32768) are taken only when somebody reads them.
 *
 *   - dt is the interval the value COVERS. For a periodic update, the measured
 *     time since the previous update (radiant_profile_energy_periodic()):
 *     never a nominal constant - a trainer that passes 250 ms while its work
 *     item runs long reads low, and the Bicycle Power channel period
 *     8182/32768 s is not 0.25 s (crediting 0.25 s per message runs 0.12 %
 *     high). For an event-driven meter, the revolution's own duration
 *     (radiant_profile_energy_update() with dt): never the time since the
 *     previous call, which after a coast would credit the coast at the
 *     stroke's power. Coasting credits nothing.
 *   - The same update feeds the legacy accumulators every profile on the
 *     device carries (FE-C page 25's event count and accumulated power,
 *     Bicycle Power page 0x10's): the event count advances by one and the
 *     running sum by P, here, once. A profile COPIES them
 *     (radiant_profile_power_event(); trainer_model_pages() for FE-C) and
 *     never accumulates a second time, so the verified and legacy streams
 *     cannot diverge, and on a dual-profile device both channels carry the
 *     same pair from the same update while the energy advances once.
 *   - Watt-ticks, not millijoules or whole joules: an 8182/32768 s update at
 *     3 W is 24546 watt-ticks exactly, where millijoules would drop a
 *     fraction on every update (about 1.2 J an hour at 3 W) and whole joules
 *     would lose everything below 4 W.
 *
 * Covered intervals never overlap: an update whose interval starts before the
 * previous one ended is refused (-ERANGE) and changes nothing - neither the
 * energy nor the legacy pair - since crediting it would count the overlap
 * twice. A gap between intervals (a coast) is simply not credited.
 *
 * 64 bits of watt-ticks at the profile's 65,535 W ceiling last 272 years.
 *
 * THREADING: none. The caller serialises every call on one accumulator.
 */

#ifndef RADIANT_PROFILE_ENERGY_H_
#define RADIANT_PROFILE_ENERGY_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The device clock's rate: the accumulator's time unit is 1/32768 s. */
#define RADIANT_PROFILE_ENERGY_HZ 32768u

/* One measurement update: power P over the interval (end - dt, end]. */
struct radiant_profile_energy_update {
	uint64_t end;     /* device clock, 1/32768 s: where the interval ends */
	uint32_t dt;      /* 1/32768 s; <= end (0: credits nothing, moves nothing) */
	uint16_t power_w;
};

struct radiant_profile_energy;

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
/*
 * The latch seam (docs/radiant-provenance-spec.md 12.1.8, latch point 1): called by
 * radiant_profile_energy_update() for every update it accepts, BEFORE that
 * update is credited and before anything else it does, with the accumulator
 * as it stands and the update in hand. radiant_profile_energy_at(e, u, B)
 * then gives the exact E(B) of a boundary B the update straddles. The hook
 * must not call back into this accumulator.
 */
typedef void (*radiant_profile_energy_hook_t)(const struct radiant_profile_energy *e,
					      const struct radiant_profile_energy_update *u,
					      void *user);
#endif

struct radiant_profile_energy {
	/* The verified accumulator: watts x 1/32768 s since init. */
	uint64_t acc;

	/* The last accepted update's covered interval and power; before any
	 * update, the clock start (radiant_profile_energy_start()) as an empty
	 * interval at 0 W. */
	uint64_t last_start;
	uint64_t last_end;
	uint16_t last_power_w;
	bool     started;

	/* The overlap floor: the end of the last accepted update of any length
	 * (a zero-length one included) or of the clock start. A new update may
	 * not start before it, and a periodic update covers from it - as
	 * tools/ant_provenance_model.py's EnergyModel, which records every
	 * update's end. E(X) still apportions only the last_* interval. */
	uint64_t floor_end;

	/* The legacy pair, for every profile on the device to copy. */
	uint8_t  event_count;  /* +1 per accepted update, wraps at 256 */
	uint16_t acc_power_w;  /* + P per accepted update, wraps at 65536 */
	uint32_t updates;      /* accepted updates since init (diagnostic) */

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	radiant_profile_energy_hook_t before_update;
	void                         *before_update_user;
#endif
};

/* Zero everything. The accumulator has no clock start until one of the
 * functions below gives it one. */
void radiant_profile_energy_init(struct radiant_profile_energy *e);

/*
 * The clock start for a periodic device: the first
 * radiant_profile_energy_periodic() covers (now, its own now]. Credits
 * nothing and advances no legacy field. -EINVAL for NULL; -EALREADY once an
 * update or a start has been taken.
 */
int radiant_profile_energy_start(struct radiant_profile_energy *e, uint64_t now);

/*
 * One measurement update: P x u->dt credited, the event count +1 and the
 * running sum + P. A zero-length update (dt == 0) credits nothing and moves
 * neither the legacy pair nor the remembered last interval; it only counts
 * in `updates`, raises the overlap floor to its end, and can be a clock
 * start. Returns 0; -EINVAL for NULL or
 * dt > end;
 * -ERANGE when the interval starts before the previous one ended (nothing is
 * credited or advanced).
 */
int radiant_profile_energy_update(struct radiant_profile_energy *e,
				  const struct radiant_profile_energy_update *u);

/*
 * A periodic device's update: P over (the overlap floor - the previous
 * update's end, a zero-length one included - now], so the
 * measured elapsed time, whatever the nominal period. Needs a clock start
 * (radiant_profile_energy_start() or an earlier update): -ENODATA without
 * one; otherwise as radiant_profile_energy_update().
 */
int radiant_profile_energy_periodic(struct radiant_profile_energy *e, uint16_t power_w,
				    uint64_t now);

/* floor(acc / 32768) modulo 2^32: the joules a manifest or checkpoint carries
 * (12.1.5, field 23). */
uint32_t radiant_profile_energy_joules(const struct radiant_profile_energy *e);

/*
 * E(X) in watt-ticks (12.1.8): every update processed so far, plus `pending`
 * when it is not NULL (the update a latch hook has in hand, not yet
 * credited), each counted for the part of its interval at or before x.
 *
 * Exact for any x at or after the start of the last processed update's
 * interval (the case a latch meets: a boundary is latched no later than the
 * first update that ends after it). For an earlier x it returns -ERANGE and
 * writes nothing. -EINVAL for NULL.
 */
int radiant_profile_energy_at(const struct radiant_profile_energy *e,
			      const struct radiant_profile_energy_update *pending,
			      uint64_t x, uint64_t *acc_out);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
/* Install the latch seam; NULL removes it. Provenance package 6b's. */
void radiant_profile_energy_set_hook(struct radiant_profile_energy *e,
				     radiant_profile_energy_hook_t hook, void *user);
#endif

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_ENERGY_H_ */
