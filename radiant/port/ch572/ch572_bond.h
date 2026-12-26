/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_bond.h - one Bluetooth key that outlives a reset, in the last sector of
 * the flash. Spike (docs/ch572-ble-encryption.md): the sector is ch572_store.c's
 * too, so an image has one or the other.
 *
 * Log: 128 records of 32 bytes, the last one counts. The sector is erased at a
 * start only, before the radio is on: that stops everything for some 10 ms.
 */

#ifndef CH572_BOND_H_
#define CH572_BOND_H_

#include <stdbool.h>
#include <stdint.h>

/* At start: makes room if the log is nearly full. */
void ch572_bond_begin(void);
/* The next ch572_bond_begin() or pairing overwrites nothing: a record that says
 * there is none. Uses 400 bytes of stack. */
void ch572_bond_forget(void);
/* Time the last write took, in us, with interrupts off. */
extern uint16_t ch572_bond_us;

#endif /* CH572_BOND_H_ */
