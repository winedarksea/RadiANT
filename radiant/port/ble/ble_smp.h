/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_smp.h - pairing by LE Secure Connections, "Just Works", as the responder,
 * with one stored bond (Bluetooth Core, Vol 3, Part H). For ble_conn.c, with
 * BLE_SECURITY.
 *
 * Feasibility spike (docs/ch572-ble-encryption.md). It keeps nothing in SRAM
 * between pairings but a pointer: while it pairs it works in 512 bytes that the
 * chip lends it. A client without Secure Connections is refused.
 */

#ifndef BLE_SMP_H_
#define BLE_SMP_H_

#include <stdbool.h>
#include <stdint.h>

/* An address as pairing counts it: 6 bytes, lowest first, then 1 for random. */
struct ble_smp_addr {
	uint8_t v[7];
};
extern struct ble_smp_addr ble_smp_central, ble_smp_own;

#define BLE_SMP_POOL 512u

/* ── The chip supplies ─────────────────────────────────────────────────── */

/* How long the main loop may be busy now, in us. */
uint32_t ble_chip_quiet_us(void);
/* BLE_SMP_POOL bytes, aligned, or NULL; and back again. */
void *ble_chip_pool(bool take);
/* A number that nobody can foretell all of: about a bit is counted on. */
uint32_t ble_chip_noise(void);
/* The stored key, 16 bytes with the highest first, or NULL. */
const uint8_t *ble_chip_bond(void);
/* Stores one. room: BLE_SMP_ROOM bytes of SRAM to work in. */
bool ble_chip_bond_save(const uint8_t ltk[16], uint32_t *room);
#define BLE_SMP_ROOM 400u

/* ── For ble_conn.c, in the main loop ─────────────────────────────────── */

/* One piece of a pairing packet: the first one starts behind the L2CAP header. */
void ble_smp_rx(const uint8_t *p, uint8_t len, bool first);
/* A whole link packet's data (L2CAP header included) into out, which has room
 * for 27. Its length, 0 for nothing; *start: the first piece. */
uint8_t ble_smp_outgoing(uint8_t *out, bool *start);
/* The next piece of the calculation, if there is time for it. */
void ble_smp_work(void);
/* The key for the link, highest byte first, or NULL. */
const uint8_t *ble_smp_ltk(void);
void ble_smp_closed(void);

#endif /* BLE_SMP_H_ */
