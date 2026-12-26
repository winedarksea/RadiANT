/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_smp.h - pairing by LE Secure Connections, "Just Works", as the responder
 * (Bluetooth Core, Vol 3, Part H). For ble_conn.c, with BLE_SECURITY. A client
 * may pair and does not have to; one that knows only legacy pairing is refused.
 *
 * Who may pair: anyone, at any time; with BLE_PAIR_BUTTON, only after a button was
 * held (ble_pair.h). A product should have one. No pairing takes a stored client's
 * place. One that is stored may pair again if it shows that it is the same: by
 * its address and its secret identity key (IRK). Without that, or with
 * BLE_BONDS clients stored, a new pairing is refused until the bonds are
 * forgotten (docs/ch572-ble-encryption.md).
 *
 * It works in BLE_SMP_POOL bytes that the chip lends it while a pairing runs.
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

struct ble_bond {
	uint8_t ltk[16]; /* highest byte first */
	uint8_t irk[16]; /* lowest first; zeros: the client gave none */
	struct ble_smp_addr id;
};
#define BLE_BONDS 8u

#define BLE_SMP_POOL 512u
/* A step of a pairing: this long without one, and it is over (3.4). */
#define BLE_SMP_TIMEOUT_MS 30000u

/* ── The chip supplies ─────────────────────────────────────────────────── */

/* How long the main loop may be busy now, in us. */
uint32_t ble_chip_quiet_us(void);
/* BLE_SMP_POOL bytes, aligned, or NULL; and back again. */
void *ble_chip_pool(bool take);
/* The bond in place i, or NULL. It stays where it is until the next start. */
const struct ble_bond *ble_chip_bond(uint8_t i);
/* There is room to store another one. */
bool ble_chip_bond_room(void);
/* Stores one, instead of what is in place i. room: BLE_SMP_ROOM bytes of SRAM to
 * work in. False: not stored, and what was there still is. */
bool ble_chip_bond_save(uint8_t i, const struct ble_bond *b, uint32_t *room);
#define BLE_SMP_ROOM 400u

/* ── For ble_conn.c, in the main loop ─────────────────────────────────── */

/* The client's bond has been looked for. Until then ble_smp_ltk() and a pairing
 * request must wait. */
bool ble_smp_ready(void);
/* One piece of a pairing packet. The first one starts behind the L2CAP header, and
 * whole is the length from there; it is 0 for a piece that follows. */
void ble_smp_rx(const uint8_t *d, uint8_t len, uint8_t whole);
/* A whole link packet's data (L2CAP header included) into out, which has room
 * for 27. Its length, 0 for nothing; *start: the first piece. */
uint8_t ble_smp_outgoing(uint8_t *out, bool *start);
/* Part of a message has gone out: only the rest of it may follow, nothing else in
 * an L2CAP packet, or the client drops what it has. */
bool ble_smp_sending(void);
/* The next piece of the calculation, if there is time for it. */
void ble_smp_work(void);
/* In every pass: ends a pairing that has stopped. */
void ble_smp_tick(uint32_t now_ms);
/* The key to encrypt with now, highest byte first, or NULL. */
const uint8_t *ble_smp_ltk(void);
/* The link is encrypted with that key. */
void ble_smp_encrypted(void);
void ble_smp_closed(void);
#ifdef BLE_PAIR_BUTTON
/* A pairing is under way. */
bool ble_smp_pairing(void);
#endif

/* The bonds are gone (the chip has forgotten them). */
void ble_smp_forgotten(void);

#endif /* BLE_SMP_H_ */
