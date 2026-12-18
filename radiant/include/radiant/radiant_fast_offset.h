/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The timing offset of a fast beacon (docs/radiant-link-review.md, "Fast
 * beacons that do not collide for long").
 *
 * A fast master (a gear changer at 120 Hz) delays each slot of its every-slot
 * grid by 0 to RADIANT_FAST_OFFSET_MAX_US, by a pattern that repeats every
 * RADIANT_FAST_OFFSET_SLOTS slots. Slot 0 of the cycle is never delayed: it is
 * the slot a thinned master keeps (radiant_ant_master_slot_every_set()), so the
 * 4 Hz home beacon keeps its exact period. Two masters on one frequency with
 * different device numbers get different patterns, so two that are aligned
 * separate within a few slots instead of colliding slot after slot.
 *
 * The pattern depends on the 20-bit device number only (the 16-bit number and
 * the transmission type's upper nibble), never on a frequency: two bikes that
 * compute the same frequency still get different patterns.
 *
 * Pure integer, no state: a following member and the published test vectors
 * (tools/gen_fast_offset_vectors.py) compute the same values.
 */
#ifndef RADIANT_FAST_OFFSET_H_
#define RADIANT_FAST_OFFSET_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Slots in one cycle of the pattern: the standby divisor of a gear changer
 * (docs/radiant-shifting.md), 30 slots of 273 counts = one 4 Hz period. */
#define RADIANT_FAST_OFFSET_SLOTS 30u

/* The largest offset, inclusive. */
#define RADIANT_FAST_OFFSET_MAX_US 1000u

/**
 * The delay of slot `slot` (0 to RADIANT_FAST_OFFSET_SLOTS - 1) of a master
 * whose channel ID is `devnum` / `tt`, in microseconds: 0 for slot 0 and for a
 * slot outside the cycle, otherwise 0 to RADIANT_FAST_OFFSET_MAX_US.
 */
uint32_t radiant_fast_offset_us(uint16_t devnum, uint8_t tt, uint8_t slot);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_FAST_OFFSET_H_ */
