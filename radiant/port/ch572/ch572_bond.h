/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_bond.h - port/ble/ble_smp.h's bonds on the CH572, in two sectors of the
 * flash of their own, 0x39000 to 0x3AFFF: below ch572_store.c's, so neither can
 * reach the other's. CH572_BONDS in the build keeps the image out of them.
 *
 * One sector counts: the one with a header, and the later one of two. It is a log
 * of 64-byte records, each with a checksum, and the last one for each of the
 * BLE_BONDS places counts. A record is written in a gap of the radio, in about
 * 0.3 ms. An erase takes tens of ms, so it waits for a start, before the radio:
 * the bonds are copied to the other sector, that one gets its header last, and
 * only then is the old one erased. Power lost at any point loses at most the
 * bond that was being written.
 */

#ifndef CH572_BOND_H_
#define CH572_BOND_H_

#include <stdbool.h>
#include <stdint.h>

#define CH572_BOND_ADDR 0x39000u

/* At the start, before the radio. room: 400 bytes of SRAM to work in. */
void ch572_bond_begin(uint32_t *room);
/* Forgets all of them, at once; their keys are erased at the next start. When
 * the radio has 3 ms. False: not written. */
bool ch572_bond_forget(uint32_t *room);

#endif /* CH572_BOND_H_ */
