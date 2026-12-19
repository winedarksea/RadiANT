/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_pairing.h - the bonding policy for equipment.
 *
 * A treadmill or a trainer in a gym or a living room must not accept a new
 * pairing from whoever walks past, but must always let its owner recover
 * after replacing a phone. So (CONFIG_RADIANT_BLE_PAIRING_WINDOW):
 *
 *   - New pairings are accepted only while a pairing window is open.
 *     radiant_ble_pairing_window_open(seconds) is called from a local console
 *     button by the source driver - physical presence is the authorisation.
 *     CONFIG_RADIANT_BLE_PAIRING_WINDOW_AT_BOOT_S opens one for N seconds
 *     after power-on, the usual product pattern for "power-cycle to pair".
 *   - Outside the window, a pairing request is refused with "pairing not
 *     allowed" (BT_SMP_APP_PAIRING_ACCEPT); bonded peers still connect and
 *     encrypt with their stored keys, which involves no pairing.
 *   - CAPACITY IS CONFIG_BT_MAX_PAIRED - 1. One key slot is always kept
 *     spare. Without it a Pairing Request finding the pool full is dropped
 *     inside SMP before pairing_accept runs, with no event at all, and
 *     Zephyr's own answer, BT_KEYS_OVERWRITE_OLDEST, must not be used: it
 *     evicts the oldest bond in that same handler, before pairing_accept
 *     can refuse, so every refused stranger would erase a bond. With the
 *     spare: outside the window the refusal releases the stranger's slot
 *     and no bond is touched; inside it the new bond takes the spare, and
 *     ONLY AFTER that bond succeeds is the least recently used bond deleted
 *     (never the new one, never a connected peer's) to restore the spare.
 *     A peer that merely connects - a guest's app reading the unencrypted
 *     data characteristics - never costs a bond. The order is this layer's
 *     own (settings record "rble/lru": one entry per bond, keyed by its
 *     identity address, written when a pairing completes bonded and touched
 *     each time a bonded peer re-encrypts).
 *   - radiant_ble_bonds_forget_all() for service.
 *
 * The layer registers the auth callbacks itself at boot (SYS_INIT); an
 * application using this option does not register its own. Pairing stays
 * Just Works, as before - the window, not a passkey, is what gates it.
 */
#ifndef RADIANT_BLE_PAIRING_H_
#define RADIANT_BLE_PAIRING_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Longest window radiant_ble_pairing_window_open() accepts. */
#define RADIANT_BLE_PAIRING_WINDOW_MAX_S 600u

/* ── Kernel-free ──────────────────────────────────────────────────────────── */

/*
 * Whether a pairing request at `now_ms` is inside a window that was opened at
 * `opened_ms` for `len_ms` (0 = closed). 64-bit uptime: a 32-bit millisecond
 * clock wraps after 49.7 days and would re-open an expired window.
 */
bool radiant_ble_pairing_window_allows(uint64_t opened_ms, uint32_t len_ms,
				       uint64_t now_ms);

/* A bonded peer's identity address: type byte, then the six address bytes
 * (bt_addr_le_t's layout, copied byte-wise so this stays kernel-free). */
#define RADIANT_BLE_ADDR_BYTES 7u

struct radiant_ble_lru_entry {
	uint8_t  addr[RADIANT_BLE_ADDR_BYTES];
	uint32_t seq; /* 0 = empty slot; higher = used more recently */
};

/* One encoded entry in the "rble/lru" record: 7 address bytes, seq LE32. */
#define RADIANT_BLE_LRU_ENTRY_BYTES 11u
/* The record's first byte. A new key, so v1 by definition. */
#define RADIANT_BLE_LRU_FORMAT_V1 1u

/*
 * Record that `addr` just used its bond. Updates its entry, or takes an
 * empty slot, or replaces the least recent entry. `next_seq` is the counter
 * (the highest seq in the table); it is advanced.
 */
void radiant_ble_lru_touch(struct radiant_ble_lru_entry *t, size_t n,
			   const uint8_t addr[RADIANT_BLE_ADDR_BYTES],
			   uint32_t *next_seq);

/* Forget `addr` (its bond was deleted). */
void radiant_ble_lru_forget(struct radiant_ble_lru_entry *t, size_t n,
			    const uint8_t addr[RADIANT_BLE_ADDR_BYTES]);

/*
 * Move `from`'s entry to `to` (an RPA resolved to its identity address). If
 * `to` already has an entry the two merge, keeping the more recent seq.
 * Returns true if anything changed.
 */
bool radiant_ble_lru_rekey(struct radiant_ble_lru_entry *t, size_t n,
			   const uint8_t from[RADIANT_BLE_ADDR_BYTES],
			   const uint8_t to[RADIANT_BLE_ADDR_BYTES]);

/*
 * Which bond to evict to make room: among `bonds[0..nb)` whose `connected`
 * flag is false, the one whose LRU seq is lowest. A bond with no LRU entry
 * counts as least recent of all (seq 0). Ties go to the lower index. Returns
 * the index into `bonds`, or -1 when every bond is connected (or nb is 0).
 */
int radiant_ble_lru_pick_victim(const struct radiant_ble_lru_entry *t, size_t n,
				const uint8_t (*bonds)[RADIANT_BLE_ADDR_BYTES],
				const bool *connected, size_t nb);

/*
 * After a bond completed: which bond to delete to get back to `capacity`
 * (CONFIG_BT_MAX_PAIRED - 1, the spare slot free). -1 when nb <= capacity
 * (nothing to do); otherwise the least recently used bond that is neither
 * connected nor `keep` (the peer that just paired), or -2 when every bond is
 * shielded. At most 64 bonds.
 */
int radiant_ble_lru_over_capacity_victim(const struct radiant_ble_lru_entry *t,
					 size_t n,
					 const uint8_t (*bonds)[RADIANT_BLE_ADDR_BYTES],
					 const bool *connected, size_t nb,
					 size_t capacity,
					 const uint8_t keep[RADIANT_BLE_ADDR_BYTES]);

/* The record codec. encode returns the bytes written (1 + 11 * used
 * entries) or -1 if `cap` is too small; decode fills `t` (zeroing the rest)
 * and returns the entry count, or -1 for a malformed record. */
int radiant_ble_lru_encode(const struct radiant_ble_lru_entry *t, size_t n,
			   uint8_t *out, size_t cap);
int radiant_ble_lru_decode(const uint8_t *in, size_t len,
			   struct radiant_ble_lru_entry *t, size_t n,
			   uint32_t *max_seq);

/* ── The pairing key (CONFIG_RADIANT_BLE_PAIRING_KEY) ────────────────────────
 *
 * A long press of one input key (Zephyr input subsystem, INPUT_EV_KEY with
 * code CONFIG_RADIANT_BLE_PAIRING_KEY) opens a pairing window of
 * CONFIG_RADIANT_BLE_PAIRING_KEY_WINDOW_S: physical presence, the same
 * authorisation as a console button. The window opens when the key has been
 * held CONFIG_RADIANT_BLE_PAIRING_KEY_HOLD_MS, while it is still down, once
 * per press; a shorter press does nothing (it stays free for the product's
 * own short-press action). After the window opened, a release and re-press
 * within RADIANT_BLE_KEY_SETTLE_MS is contact bounce of the same press and
 * cannot open it again; a new long press after that can (re-opening the
 * window restarts its clock). The decisions are these two kernel-free
 * functions; radiant_ble_pairing_key.c is the INPUT_CALLBACK_DEFINE glue.
 */
#define RADIANT_BLE_KEY_SETTLE_MS 500
enum radiant_ble_key_action {
	RADIANT_BLE_KEY_NONE = 0,
	RADIANT_BLE_KEY_ARM,    /* pressed: start the hold timer */
	RADIANT_BLE_KEY_DISARM, /* released before the hold: cancel it */
};

struct radiant_ble_key_state {
	int64_t down_ms;
	int64_t up_ms; /* the last release */
	bool down;
	bool fired; /* this press has already opened the window */
};

/* A key event: `value` as Zephyr reports it (0 release, else press or
 * auto-repeat). */
enum radiant_ble_key_action radiant_ble_key_event(struct radiant_ble_key_state *k,
						  int32_t value, int64_t now_ms);

/* The hold timer fell due: true (once per press) when the key is still down
 * and has been for `hold_ms` - open the window now. */
bool radiant_ble_key_due(struct radiant_ble_key_state *k, int64_t now_ms,
			 uint32_t hold_ms);

/* ── Zephyr glue ──────────────────────────────────────────────────────────── */

/* Open (or re-open, restarting the clock) a window of 1..600 s. Returns 0 or
 * -EINVAL. Opening evicts nothing. */
int radiant_ble_pairing_window_open(uint32_t seconds);

void radiant_ble_pairing_window_close(void);

bool radiant_ble_pairing_window_is_open(void);

/* Delete every bond on the default identity. Returns bt_unpair()'s result. */
int radiant_ble_bonds_forget_all(void);

/* ── Hooks (CONFIG_RADIANT_BLE_PAIRING_HOOKS) ─────────────────────────────────
 *
 * A service that ties bonds to something of its own (the Equipment Component
 * Service's controller slots, docs/radiant-actuator.md 10.2) takes over three
 * decisions. Every hook is optional. Addresses are bt_addr_le_t bytes.
 *
 *   - accept: whether a Pairing Request may proceed, in place of the window
 *     check (`window_open` is that check's answer; `peer_sc` the request
 *     asks for LE Secure Connections). A refusal costs no bond.
 *   - bonded: a pairing completed bonded; false deletes that bond at once,
 *     before the least recently used one would be evicted for it.
 *   - protect: true keeps a bond out of the LRU eviction - never silently
 *     revoked. With every other bond protected the spare key slot stays
 *     used and the next Pairing Request is dropped by the host: the
 *     service refuses that pairing in `accept` first.
 *   - deleted: a bond was deleted, whatever deleted it.
 */
struct bt_conn;

struct radiant_ble_pairing_hooks {
	bool (*accept)(struct bt_conn *conn, bool window_open, bool peer_sc);
	bool (*bonded)(struct bt_conn *conn,
		       const uint8_t identity[RADIANT_BLE_ADDR_BYTES]);
	bool (*protect)(const uint8_t identity[RADIANT_BLE_ADDR_BYTES]);
	void (*deleted)(const uint8_t identity[RADIANT_BLE_ADDR_BYTES]);
};

/* Install (or with NULL remove) the hooks. One set at a time. */
void radiant_ble_pairing_set_hooks(const struct radiant_ble_pairing_hooks *h);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_PAIRING_H_ */
