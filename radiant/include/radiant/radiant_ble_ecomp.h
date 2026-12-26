/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_ecomp.h - the Equipment Component Service on BLE: the GATT
 * binding of radiant_act_core (docs/radiant-actuator.md section 23, the
 * security of 10.2; radiant-dual-radio.md is the guideline).
 *
 * Provenance: this project's own specification. The reference model is
 * tools/ant_component.py (Component.ble_connect, ble_pair, ble_write,
 * _racp, feature_value, advertising, _report, _answer_pages,
 * _status_record); tools/ec_core_parity.py --ble replays its BLE
 * transcripts against this file and the core.
 *
 * Two halves, as the FTMS service is split:
 *
 *   - radiant_ble_ecomp_core.c, kernel-free (this header's first part):
 *     the link table, the security gate of every Control Point and RACP
 *     write (10.2: encrypted, LE Secure Connections, level 4 when the
 *     component declares it, the CCCD), the Control Point / Status / Event /
 *     RACP values, Feature, the advertising service data, the bond behind
 *     each BLE slot (revocation queues a bond deletion) and an outbound
 *     queue of notifications and indications. It wraps the core's io hooks
 *     (report, answer, event, status, nvm_write) and chains the
 *     application's. Compiled unmodified by radiant/tests/ble_ecomp.
 *
 *   - radiant_ble_ecomp.c, the Zephyr glue (CONFIG_RADIANT_BLE_ECOMP): the
 *     GATT service, the connection callbacks, the radiant_ble_pairing
 *     hooks, a work item that drains the queue with bt_gatt_notify /
 *     bt_gatt_indicate and deletes revoked bonds with bt_unpair.
 *
 * One lock: every call into this half and into the core holds the lock
 * the Zephyr glue owns (radiant_ble_ecomp_lock()). The core is not
 * re-entrant; the application's own calls into it (radiant_act_advance,
 * the RadiANT receive and transmit) take the same lock.
 */
#ifndef RADIANT_BLE_ECOMP_H_
#define RADIANT_BLE_ECOMP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── UUIDs (23.1) ───────────────────────────────────────────────────────── */

/* CCA4xxxx-D02F-4955-9D18-249D5C55801B: the alias is xxxx. */
#define RADIANT_BLE_ECOMP_UUID_W32(alias) (0xCCA40000u | (uint16_t)(alias))
#define RADIANT_BLE_ECOMP_UUID_W1         0xD02Fu
#define RADIANT_BLE_ECOMP_UUID_W2         0x4955u
#define RADIANT_BLE_ECOMP_UUID_W3         0x9D18u
#define RADIANT_BLE_ECOMP_UUID_W48        0x249D5C55801BULL

#define RADIANT_BLE_ECOMP_ALIAS_SERVICE  0x0001u
#define RADIANT_BLE_ECOMP_ALIAS_FEATURE  0x0002u
#define RADIANT_BLE_ECOMP_ALIAS_CP       0x0003u
#define RADIANT_BLE_ECOMP_ALIAS_STATUS   0x0004u
#define RADIANT_BLE_ECOMP_ALIAS_EVENT    0x0005u
#define RADIANT_BLE_ECOMP_ALIAS_CALL     0x0007u
#define RADIANT_BLE_ECOMP_UUID16_RACP    0x2A52u   /* the SIG's */
/* A kind's Data and the extra characteristics that follow it. */
#define RADIANT_BLE_ECOMP_ALIAS_DATA(kind) ((uint16_t)(0x0100u + 16u * (kind)))

/* The 128-bit UUID of an alias, little-endian as on the air. */
void radiant_ble_ecomp_uuid128(uint16_t alias, uint8_t out[16]);

/* ── Characteristics and ATT results ────────────────────────────────────── */

/* The characteristics a message names; the subscription bits of a link
 * are 1 << these. */
enum radiant_ble_ecomp_chr {
	RADIANT_BLE_ECOMP_CHR_CP = 0,
	RADIANT_BLE_ECOMP_CHR_STATUS,
	RADIANT_BLE_ECOMP_CHR_EVENT,
	RADIANT_BLE_ECOMP_CHR_RACP,
	RADIANT_BLE_ECOMP_CHR_DATA,      /* the kind's Data */
	RADIANT_BLE_ECOMP_CHR_DATA_X1,   /* alias Data + 1 (strength 0x0161) */
	RADIANT_BLE_ECOMP_CHR_DATA_X2,
	RADIANT_BLE_ECOMP_CHR_DATA_X3,
	RADIANT_BLE_ECOMP_CHR_COUNT,
};

/* The Feature characteristic, for the access check only (it is the
 * glue's read; no subscription). */
#define RADIANT_BLE_ECOMP_CHR_FEATURE 0xF0u

/* The operations the access check knows (10.2, levels per operation). */
#define RADIANT_BLE_ECOMP_OP_READ      0u
#define RADIANT_BLE_ECOMP_OP_SUBSCRIBE 1u
#define RADIANT_BLE_ECOMP_OP_WRITE     2u

/* The 16-bit alias (or SIG UUID) of a characteristic for `kind`. */
uint16_t radiant_ble_ecomp_chr_alias(uint8_t chr, uint8_t kind);

#define RADIANT_BLE_ECOMP_ATT_OK                  0x00u
#define RADIANT_BLE_ECOMP_ATT_AUTHENTICATION      0x05u
#define RADIANT_BLE_ECOMP_ATT_INVALID_LENGTH      0x0Du
#define RADIANT_BLE_ECOMP_ATT_ENCRYPTION          0x0Fu
#define RADIANT_BLE_ECOMP_ATT_CCC_IMPROPER        0xFDu
#define RADIANT_BLE_ECOMP_ATT_IN_PROGRESS         0xFEu

/* RACP (23.6; the SIG values) beyond radiant_profile_actuator.h's. */
#define RADIANT_BLE_ECOMP_RACP_NUMBER_RESPONSE    5u
#define RADIANT_BLE_ECOMP_RACP_RESPONSE           6u
#define RADIANT_BLE_ECOMP_RACP_OPCODE_UNSUPPORTED 2u
#define RADIANT_BLE_ECOMP_RACP_INVALID_OPERATOR   3u
#define RADIANT_BLE_ECOMP_RACP_OPERATOR_UNSUPPORTED 4u
/* The SIG operator Null, Abort's only operator. */
#define RADIANT_BLE_ECOMP_RACP_OP_NULL            0u
#define RADIANT_BLE_ECOMP_RACP_NOT_COMPLETED      8u
#define RADIANT_BLE_ECOMP_RACP_OPERAND_UNSUPPORTED 9u

/* Advertising service data flags (23.8). */
#define RADIANT_BLE_ECOMP_ADV_REMOTE_WINDOW (1u << 0)
#define RADIANT_BLE_ECOMP_ADV_HAS_RADIANT   (1u << 1)
#define RADIANT_BLE_ECOMP_ADV_APP_WINDOW    (1u << 2)
/* The service data: the 128-bit service UUID, then kind, flags, position. */
#define RADIANT_BLE_ECOMP_ADV_LEN           20u

/* Feature (23.7): 25 fixed bytes, then 7 per declaration record. */
#define RADIANT_BLE_ECOMP_FEATURE_FIXED     25u

/* The longest value one queued message carries: a Control Point indication
 * with a whole page (3 + 8), the 20 bytes of an ATT_MTU of 23, and a kind's
 * Data up to 24 bytes (the tire's is 21, section 23.2). */
#ifndef RADIANT_BLE_ECOMP_VALUE_MAX
#define RADIANT_BLE_ECOMP_VALUE_MAX 24u
#endif
/* The ATT_MTU every link has before an exchange, and the value it holds.
 * A longer value goes only to a link whose ATT_MTU is at least its length
 * + 3 (23.2: a client reads it otherwise): radiant_ble_ecomp_pop() sends
 * such a value to every subscriber link by link, and drops one to a single
 * link that cannot hold it (`too_long`). */
#define RADIANT_BLE_ECOMP_MTU_MIN   23u
#define RADIANT_BLE_ECOMP_VALUE_MIN (RADIANT_BLE_ECOMP_MTU_MIN - 3u)
#ifndef RADIANT_BLE_ECOMP_QUEUE
#ifdef CONFIG_RADIANT_BLE_ECOMP_QUEUE
#define RADIANT_BLE_ECOMP_QUEUE CONFIG_RADIANT_BLE_ECOMP_QUEUE
#else
#define RADIANT_BLE_ECOMP_QUEUE 32u
#endif
#endif
#ifndef RADIANT_BLE_ECOMP_LINKS
#ifdef CONFIG_BT_MAX_CONN
#define RADIANT_BLE_ECOMP_LINKS CONFIG_BT_MAX_CONN
#else
#define RADIANT_BLE_ECOMP_LINKS 4u
#endif
#endif

/* Queue entries a RACP transfer keeps free of live values: the longest
 * record (a full attempt is 4 notifications at MTU 23) and an answer. */
#define RADIANT_BLE_ECOMP_RECORD_ROOM 8u

#define RADIANT_BLE_ECOMP_ALL 0xFFu   /* a message to every subscriber */

/* The connection interval while a RACP transfer runs on a link whose idle
 * interval is longer, 1.25 ms units: 30 to 50 ms, what BT_LE_CONN_PARAM_DEFAULT
 * asks for. A transfer needs about the same number of connection events at
 * any interval, so a shorter one ends it sooner but refuses more of a
 * RadiANT master's slots in a row (each event blocks a few ms on the MPSL
 * gate): 15 ms would block about twice as many as 30 ms. */
#define RADIANT_BLE_ECOMP_FAST_MIN 24u
#define RADIANT_BLE_ECOMP_FAST_MAX 40u
/* The short interval stays this long after the response, for the next
 * request: from 1 s, a change takes 6 events (seconds) to come. */
#define RADIANT_BLE_ECOMP_FAST_HOLD_MS 5000
/* A request the central refused or did not answer is made again after the
 * host's 30 s (TGAP(conn_param_timeout)). */
#define RADIANT_BLE_ECOMP_ASK_AGAIN_MS 30000

/* ── The kernel-free half ───────────────────────────────────────────────── */

/* One link as the glue sees it. `level` is bt_security_t (1 open, 2
 * encrypted, 3 authenticated, 4 authenticated LE Secure Connections);
 * `sc` the link's keys are LE Secure Connections keys. */
struct radiant_ble_ecomp_link {
	bool used;
	bool bonded;
	bool sc;
	uint8_t level;
	uint8_t address[6];   /* the identity address once resolved */
	uint8_t subscribed;   /* bit 1 << enum radiant_ble_ecomp_chr */
	uint16_t mtu;         /* the ATT_MTU, RADIANT_BLE_ECOMP_MTU_MIN at first */
	uint16_t interval;    /* connection interval, 1.25 ms units; 0 unknown */
	uint8_t asked;        /* the last RADIANT_BLE_ECOMP_ASK_* of the central */
	bool open_seen;       /* `open_since` is set */
	radiant_act_ms_t open_since;
	radiant_act_ms_t fast_until;
	radiant_act_ms_t ask_next;
};

/* One queued notification (or indication: the Control Point and RACP). */
struct radiant_ble_ecomp_msg {
	uint8_t link;         /* a link index, or RADIANT_BLE_ECOMP_ALL */
	uint8_t chr;          /* enum radiant_ble_ecomp_chr */
	uint8_t len;
	uint8_t data[RADIANT_BLE_ECOMP_VALUE_MAX];
};

/* A decoded RACP request. */
struct radiant_ble_ecomp_racp {
	uint8_t opcode;
	uint8_t op;           /* the operator, 0 when absent */
	bool has_filter;
	uint8_t filter_type;
	bool has_operand;
	uint16_t operand;
	bool has_operand_2;
	uint16_t operand_2;
};
int radiant_ble_ecomp_racp_decode(const uint8_t *v, size_t len,
				  struct radiant_ble_ecomp_racp *out);

struct radiant_ble_ecomp;

/* What a kind adds on BLE (every hook optional). */
struct radiant_ble_ecomp_kind {
	/* The value of Data (which 0) or an extra characteristic (1-3) for a
	 * read: its length, or 0 (an empty value). */
	int (*data)(void *user, uint8_t which, uint8_t *out, size_t cap);
	/* A RACP request whose filter type names one of the kind's streams
	 * (0x10 onwards): the RACP response code. NULL: Operand Not
	 * Supported. 0: no response code now - the hook answered itself (a
	 * Report Number's count, radiant_ble_ecomp_racp_number()), or began
	 * a transfer (radiant_ble_ecomp_racp_stream()). */
	uint8_t (*racp)(void *user, struct radiant_ble_ecomp *e, uint8_t link,
			const struct radiant_ble_ecomp_racp *req);
	/* The next record of that transfer: queue all of its notifications
	 * (at most RADIANT_BLE_ECOMP_RECORD_ROOM) with
	 * radiant_ble_ecomp_stored() and return 0, or with none left return
	 * the response code. */
	uint8_t (*racp_next)(void *user, struct radiant_ble_ecomp *e,
			     uint8_t link);
	void *user;
};

struct radiant_ble_ecomp {
	struct radiant_act_core *core;
	struct radiant_act_io app;          /* the application's, chained */
	const struct radiant_ble_ecomp_kind *kind;
	/* Called (inside the lock) when a message was queued or a bond is to
	 * be deleted: the glue submits its drain work. */
	void (*wake)(void *user);
	void *wake_user;

	struct radiant_ble_ecomp_link links[RADIANT_BLE_ECOMP_LINKS];

	struct radiant_ble_ecomp_msg q[RADIANT_BLE_ECOMP_QUEUE];
	uint16_t q_head;
	uint16_t q_n;
	uint32_t dropped;                   /* queue overflows */
	/* The link the head message (to every subscriber, longer than
	 * RADIANT_BLE_ECOMP_VALUE_MIN) goes to next. */
	uint8_t fan_link;
	uint32_t too_long;                  /* values a link's MTU could not hold */

	/* The identity address behind each BLE slot, to delete its bond when
	 * the slot goes (10.2, revocation). */
	bool bond_valid[RADIANT_ACT_SLOTS];
	uint8_t bond[RADIANT_ACT_SLOTS][6];
	uint8_t unpair[RADIANT_ACT_SLOTS][6];
	uint8_t unpair_n;
	/* set when a bond may exist without a slot that the unpair list
	 * could not name (it overflowed, or a refused bond's deletion was not
	 * queued): the glue then deletes every bond that has no BLE slot */
	bool sweep;

	/* The peer whose bond was deleted for a new pairing that has not come
	 * yet: its slot waits, until the window closes. */
	bool renewing;
	uint8_t renew[6];

	/* The link of the Control Point write being run and the slot it
	 * names: a procedure that removes the requester's own slot (Remove
	 * Controller, 28.1.6) is still answered on that link, as the model
	 * answers proc.conn, though the slot is gone by the time it reports. */
	bool req_active;
	uint8_t req_link;
	uint8_t req_slot;

	/* A RACP report in progress: sent as the queue drains. Events are in
	 * racp_pages; the kind's records (racp_stream) come from its
	 * racp_next hook, one whole record at a time. Records and live values
	 * take turns: after a record, what is queued then goes first
	 * (racp_turn: that is out, the next record goes now). */
	bool racp_active;
	bool racp_stream;
	uint8_t racp_link;
	uint8_t racp_opcode;
	uint8_t racp_n;
	uint8_t racp_i;
	bool racp_turn;
	uint16_t racp_wait;                 /* queued messages still to go first */
	uint8_t racp_pages[RADIANT_ACT_EVENT_RING][8];

	/* The interval the component asks for when idle (PPCP), 1.25 ms
	 * units, set by the glue; 0: never ask for another. */
	uint16_t idle_interval;

	/* Level 4 for everything (CONFIG_RADIANT_BLE_ECOMP_L4_ALL, 10.2):
	 * set by the glue after attach; the core must declare level 4. */
	bool l4_all;

	/* Counters. */
	uint32_t refused_legacy;            /* bonds refused: not LESC */
	uint32_t refused_full;              /* bonds the core refused */
	uint32_t refused_level;             /* bonds refused: below level 4
					     * under l4_all */
};

/* Wrap the application's io (random, nvm_write and any BLE hook it wants
 * to see as well) into the io to give radiant_act_core_init(). */
void radiant_ble_ecomp_init(struct radiant_ble_ecomp *e,
			    const struct radiant_act_io *app,
			    const struct radiant_ble_ecomp_kind *kind,
			    struct radiant_act_io *core_io);
/* After radiant_act_core_init() (and after the slots were loaded from
 * NVM): the bond behind each BLE slot. */
void radiant_ble_ecomp_attach(struct radiant_ble_ecomp *e,
			      struct radiant_act_core *core);
/* After radiant_ble_ecomp_attach(), at a start: removes the BLE slots without a bond,
 * and those whose address a lower slot has (an older version could make a second one).
 * `bonds`: bit i, a bond for slot i's address is stored. Returns the slots removed. */
uint32_t radiant_ble_ecomp_tidy(struct radiant_ble_ecomp *e, radiant_act_ms_t now,
				uint32_t bonds);

/* Links. */
void radiant_ble_ecomp_connected(struct radiant_ble_ecomp *e, uint8_t link,
				 const uint8_t address[6], bool bonded);
void radiant_ble_ecomp_security(struct radiant_ble_ecomp *e, uint8_t link,
				uint8_t level, bool sc, bool bonded);
void radiant_ble_ecomp_subscribe(struct radiant_ble_ecomp *e, uint8_t link,
				 uint8_t chr, bool on);
/* The link's ATT_MTU after an exchange (bt_gatt_get_mtu()). */
void radiant_ble_ecomp_mtu(struct radiant_ble_ecomp *e, uint8_t link,
			   uint16_t mtu);
/* The link's connection interval, 1.25 ms units, at connecting and after
 * every update (a refused one reports the interval the link still has). */
void radiant_ble_ecomp_interval(struct radiant_ble_ecomp *e, uint8_t link,
				uint16_t interval);
/* What to ask the central of *link for now: RADIANT_BLE_ECOMP_ASK_FAST
 * (_FAST_MIN to _FAST_MAX) while a RACP transfer runs on a slower link,
 * ASK_IDLE (the idle parameters) once it is over, or ASK_NONE. The request
 * counts as made; the glue sets the link's ask_next when it could not make
 * it. `sending`: the glue still holds something to send (the response).
 * *wait_ms: call again after that long, 0: at the next event. */
#define RADIANT_BLE_ECOMP_ASK_NONE 0u
#define RADIANT_BLE_ECOMP_ASK_FAST 1u
#define RADIANT_BLE_ECOMP_ASK_IDLE 2u
uint8_t radiant_ble_ecomp_conn_ask(struct radiant_ble_ecomp *e,
				   radiant_act_ms_t now, bool sending,
				   uint8_t *link, uint32_t *wait_ms);
/* How long the host may have no buffer for a notification before it is
 * dropped: 1 s and four intervals of the slowest link (the links share the
 * buffers, and a buffer is free again only after a connection event). */
uint32_t radiant_ble_ecomp_send_wait_ms(const struct radiant_ble_ecomp *e);
/* True when a value of `len` bytes fits one notification on the link. */
bool radiant_ble_ecomp_fits(const struct radiant_ble_ecomp *e, uint8_t link,
			    size_t len);
/* The links to end, bit 1 << link: not encrypted for RADIANT_BLE_ECOMP_OPEN_MS
 * while nothing could pair on them. Such a link gets no more than Feature (10.2),
 * and advertising stops when the links run out. A pairing window starts the time
 * again, so a phone that shows its pairing dialog is not cut off. Call it about
 * once a second. */
#define RADIANT_BLE_ECOMP_OPEN_MS 10000
uint32_t radiant_ble_ecomp_stale_links(struct radiant_ble_ecomp *e,
				       radiant_act_ms_t now);
void radiant_ble_ecomp_disconnected(struct radiant_ble_ecomp *e,
				    radiant_act_ms_t now, uint8_t link);
/* The BLE slot of a link (a bonded link whose identity holds one), or -1. */
int radiant_ble_ecomp_link_slot(const struct radiant_ble_ecomp *e,
				uint8_t link);

/* The security level an operation needs (10.2, levels per operation):
 * 4 for everything under l4_all; a write 4 for Add Controller (`opcode`,
 * the Control Point's first byte; 0xFF none) and where the core declares
 * level 4, else 2; a read of Feature 1 (open: discovery reads it before
 * pairing); any other read or subscription 2. `chr` a
 * RADIANT_BLE_ECOMP_CHR_* or RADIANT_BLE_ECOMP_CHR_FEATURE, `op` a
 * RADIANT_BLE_ECOMP_OP_*. */
uint8_t radiant_ble_ecomp_level_needed(const struct radiant_ble_ecomp *e,
				       uint8_t chr, uint8_t op,
				       uint8_t opcode);
/* The ATT result of a read or a subscription on `link` (no link: level
 * 1): OK when the level is met; Insufficient Encryption below level 2,
 * else Insufficient Authentication. Writes go through
 * radiant_ble_ecomp_write(). */
uint8_t radiant_ble_ecomp_access(const struct radiant_ble_ecomp *e,
				 uint8_t link, uint8_t chr, uint8_t op);

/* A write to the Control Point or RACP: the ATT result (10.2, 23.3, 23.6).
 * The security gate runs first: an unencrypted link gets Insufficient
 * Encryption; keys that are not LE Secure Connections, or below the level
 * the write needs (radiant_ble_ecomp_level_needed), Insufficient
 * Authentication; a characteristic whose indications are off, CCC
 * Improperly Configured. */
uint8_t radiant_ble_ecomp_write(struct radiant_ble_ecomp *e,
				radiant_act_ms_t now, uint8_t link,
				uint8_t chr, const uint8_t *data, size_t len);

/* Pairing (10.2). `may_pair`: 0 when a pairing from `address` (an
 * identity, or an unresolved address) would get a slot now, else a
 * negative refusal reason - checked before the bond is made, so a refused
 * pairing costs no bond. `bonded`: a pairing completed bonded; the slot
 * index, or a negative reason (the glue deletes the bond at once). */
int radiant_ble_ecomp_may_pair(struct radiant_ble_ecomp *e,
			       radiant_act_ms_t now, const uint8_t address[6]);
int radiant_ble_ecomp_bonded(struct radiant_ble_ecomp *e, radiant_act_ms_t now,
			     uint8_t link, const uint8_t address[6], bool sc,
			     uint8_t level);
/* A bond deleted outside this service (a factory reset of the bonds): its
 * slot goes, cause 1. */
void radiant_ble_ecomp_bond_deleted(struct radiant_ble_ecomp *e,
				    radiant_act_ms_t now,
				    const uint8_t address[6]);
/* A bond deleted so that the same peer can pair anew: its links count as not
 * bonded, and its slot stays for the new bond while the window is open. */
void radiant_ble_ecomp_bond_renewed(struct radiant_ble_ecomp *e,
				    radiant_act_ms_t now,
				    const uint8_t address[6]);
/* About once a second: the window closed without that new bond, and the slot goes. */
void radiant_ble_ecomp_renew_check(struct radiant_ble_ecomp *e,
				   radiant_act_ms_t now);
/* True: the bond is tied to a slot, and radiant_ble_pairing must never
 * evict it (10.2: no silent eviction). */
bool radiant_ble_ecomp_protected(const struct radiant_ble_ecomp *e,
				 const uint8_t address[6]);

/* Values. */
int radiant_ble_ecomp_feature(struct radiant_ble_ecomp *e, uint8_t *out,
			      size_t cap);
uint8_t radiant_ble_ecomp_adv_flags(const struct radiant_ble_ecomp *e);
void radiant_ble_ecomp_adv_data(const struct radiant_ble_ecomp *e,
				uint8_t out[RADIANT_BLE_ECOMP_ADV_LEN]);
/* A Status record (23.4) of the core's state now: its length. */
int radiant_ble_ecomp_status_encode(struct radiant_ble_ecomp *e, uint8_t code,
				    uint8_t *out, size_t cap);

/* The kind's Data notification to every subscriber, and a stored record
 * to the RACP requester (from the kind's racp hook). */
int radiant_ble_ecomp_notify_data(struct radiant_ble_ecomp *e, uint8_t which,
				  const uint8_t *v, size_t len);
int radiant_ble_ecomp_stored(struct radiant_ble_ecomp *e, uint8_t link,
			     uint8_t which, const uint8_t *v, size_t len);
/* The kind's racp hook begins a transfer of stored records to `link` (it
 * then returns 0): the records come from racp_next. */
void radiant_ble_ecomp_racp_stream(struct radiant_ble_ecomp *e, uint8_t link);
/* True for a notification of a stored record. */
bool radiant_ble_ecomp_is_stored(const struct radiant_ble_ecomp_msg *m);
/* The glue could not send `m`: a transfer it belonged to ends with
 * Procedure Not Completed (Success means that every record was sent). */
void radiant_ble_ecomp_not_sent(struct radiant_ble_ecomp *e,
				const struct radiant_ble_ecomp_msg *m);
/* A kind's Report Number answer (its racp hook then returns 0). */
void radiant_ble_ecomp_racp_number(struct radiant_ble_ecomp *e, uint8_t link,
				  uint16_t count);

/* The glue's drain: the next message (false: none). A RACP transfer takes
 * turns with what is queued: everything queued, then one record, then
 * everything queued by then, and so on. So a value waits behind one record,
 * and a record behind one queue of values, however many come. A transfer of
 * the kind's records waits while a bond is to be deleted. `pop_unpair`: the
 * next bond to delete. */
bool radiant_ble_ecomp_pop(struct radiant_ble_ecomp *e,
			   struct radiant_ble_ecomp_msg *out);
bool radiant_ble_ecomp_pop_unpair(struct radiant_ble_ecomp *e,
				  uint8_t address[6]);

/* ── The Zephyr glue (CONFIG_RADIANT_BLE_ECOMP) ─────────────────────────────
 *
 * The order at boot: radiant_ble_ecomp_svc_init() (it gives the io for the
 * core), radiant_act_core_init() with that io, the slots loaded from NVM,
 * bt_enable() and settings_load() (the bonds), then
 * radiant_ble_ecomp_svc_attach(): a BLE slot whose bond is gone is removed,
 * and the radiant_ble_pairing hooks go in. Every later call into the core
 * holds radiant_ble_ecomp_svc_lock() and takes k_uptime_get() as its time.
 *
 * Pairing: radiant_ble_ecomp_svc_open_window(RADIANT_ACT_WINDOW_REMOTE or
 * _APP) from the component's own button (physical presence); a pairing is
 * accepted only while the core's window is open with room for its role, or
 * under open pairing, and only with LE Secure Connections. The bond then
 * gets a slot (or is deleted at once); a bond tied to a slot is never
 * evicted by radiant_ble_pairing's LRU; removing the slot deletes the bond.
 *
 * Advertising (23.8): the application advertises
 * radiant_ble_ecomp_svc_adv_data() as BT_DATA_SVC_DATA128 and updates it
 * from the callback, which runs when the flags change (a window opened or
 * closed).
 */
void radiant_ble_ecomp_svc_init(const struct radiant_act_io *app,
				const struct radiant_ble_ecomp_kind *kind,
				struct radiant_act_io *core_io);
int radiant_ble_ecomp_svc_attach(struct radiant_act_core *core);
/* An application that already guards the core with a lock of its own
 * gives it here, before radiant_ble_ecomp_svc_init(), so that one lock
 * covers both (it must be recursive: a k_mutex is). Without it the glue
 * uses its own mutex, which the application must then take around its
 * calls into the core (radiant_ble_ecomp_svc_lock()). */
void radiant_ble_ecomp_svc_set_lock(void (*lock_fn)(void), void (*unlock_fn)(void));
void radiant_ble_ecomp_svc_lock(void);
void radiant_ble_ecomp_svc_unlock(void);
/* Send what is queued (the io hooks do this themselves). */
void radiant_ble_ecomp_svc_kick(void);
struct radiant_ble_ecomp *radiant_ble_ecomp_svc(void);
int radiant_ble_ecomp_svc_open_window(uint8_t window);
/* Deletes the bond of `identity` (a bt_addr_le_t's bytes) so that this peer can
 * pair anew, and keeps its slot; bt_unpair() alone removes the slot too. Ends its
 * link. Without a new pairing the slot goes when the window closes. Not from a
 * Bluetooth callback, and not under the lock. */
int radiant_ble_ecomp_svc_renew_bond(const uint8_t identity[7]);
void radiant_ble_ecomp_svc_set_adv_cb(
	void (*cb)(const uint8_t sd[RADIANT_BLE_ECOMP_ADV_LEN]));
void radiant_ble_ecomp_svc_adv_data(uint8_t sd[RADIANT_BLE_ECOMP_ADV_LEN]);
/* The kind's Data (which 0) or an extra characteristic (1-3), notified. */
int radiant_ble_ecomp_svc_notify_data(uint8_t which, const uint8_t *v,
				      size_t len);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_ECOMP_H_ */
