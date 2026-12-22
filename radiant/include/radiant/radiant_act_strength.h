/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_strength.h - the Strength kind of the Equipment Component
 * Service (component kind 6, device type 0x66 provisional): rep counters,
 * velocity sensors, flywheels, machines, gym machines and force gauges
 * (docs/radiant-strength.md, v1 bytes of 2026-12-18).
 *
 * Provenance: this project's own specification. The reference model is
 * tools/ant_component.py (class Strength); tools/ec_kind_parity.py replays
 * its seeded transcripts against this file byte for byte on both radios.
 *
 * What the kind adds to radiant_act_core (struct radiant_act_kind_ops):
 *
 *   - attempts and sets with 16-bit IDs (3.5), the set statistics and the
 *     velocity loss of 3.6, the load rules of 3.7;
 *   - its pages: page 1 (byte 7 the core's X_AUTH slot), the attempt head
 *     2, the detail pages 3-7 and 15, the measurement record 8, the set
 *     pages 9-13 (4.2); page 14 is reserved and never sent (section 7);
 *   - its own message schedule with the guarantees of 4.6 (the pick hook);
 *   - the configuration commands 0x10-0x15 (4.7), parameters 16-20, events
 *     16 and 17, declarations 16-23 (4.5);
 *   - history for a paired controller (4.6): page 70 record requests on
 *     RadiANT (current session), RACP on BLE (every session);
 *   - the BLE values of 6.2: Strength Data, the Attempt and Set records
 *     packed at ATT_MTU 23, and Strength Live Data.
 *
 * Out of scope (v1): section 7, resistance control. Opcodes 0x30-0x3F are
 * refused *not supported* by the core, page 14 is never sent and feature
 * bit 27 is always clear.
 *
 * The device's own measurements come in through the calls at the end
 * (radiant_act_strength_attempt(), _end_set(), _set_phase(), _live()):
 * the hardware (or apps/equipment's simulator) detects an attempt and
 * hands its numbers over. Kernel-free; every call holds the core's lock.
 */
#ifndef RADIANT_ACT_STRENGTH_H_
#define RADIANT_ACT_STRENGTH_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Feature bits 16-31 (4.4) ───────────────────────────────────────────── */

#define RADIANT_STRENGTH_FB_VELOCITY   (1u << 16)
#define RADIANT_STRENGTH_FB_ROM        (1u << 17)
#define RADIANT_STRENGTH_FB_FORCE      (1u << 18)
#define RADIANT_STRENGTH_FB_POWER      (1u << 19)
#define RADIANT_STRENGTH_FB_TWO_SIDES  (1u << 20)
#define RADIANT_STRENGTH_FB_EXTRA_VEL  (1u << 21)
#define RADIANT_STRENGTH_FB_LIVE       (1u << 22)
#define RADIANT_STRENGTH_FB_AUTO_SETS  (1u << 23)
#define RADIANT_STRENGTH_FB_LOAD       (1u << 24)
#define RADIANT_STRENGTH_FB_EXERCISE   (1u << 25)
#define RADIANT_STRENGTH_FB_FLYWHEEL   (1u << 26)
#define RADIANT_STRENGTH_FB_MOTION     (1u << 27)  /* v2: always clear */
#define RADIANT_STRENGTH_FB_HISTORY    (1u << 28)
#define RADIANT_STRENGTH_FB_TIMING     (1u << 29)
#define RADIANT_STRENGTH_FB_ECC_POWER  (1u << 30)

/* ── Opcodes (4.7), parameters, events, reasons ─────────────────────────── */

#define RADIANT_STRENGTH_OP_START_SET    0x10u
#define RADIANT_STRENGTH_OP_END_SET      0x11u
#define RADIANT_STRENGTH_OP_SET_EXERCISE 0x12u
#define RADIANT_STRENGTH_OP_RECORD_LOAD  0x13u
#define RADIANT_STRENGTH_OP_SET_TYPE     0x14u
#define RADIANT_STRENGTH_OP_TARE         0x15u
/* cfg.kind_ops with every command of 4.7 announced */
#define RADIANT_STRENGTH_KIND_OPS_ALL    0x003Fu

#define RADIANT_STRENGTH_P_REST_TIMEOUT  16u
#define RADIANT_STRENGTH_P_PARTIAL_ROM   17u
#define RADIANT_STRENGTH_P_VL_STOP       18u
#define RADIANT_STRENGTH_P_START_THRESH  19u
#define RADIANT_STRENGTH_P_PAUSE         20u

#define RADIANT_STRENGTH_EV_SET_CLOSED   16u
#define RADIANT_STRENGTH_EV_TARE_DONE    17u

#define RADIANT_STRENGTH_R_SET_IN_PROGRESS 64u

/* Set end reasons (3.4): a table of its own, never a reason code. */
#define RADIANT_STRENGTH_END_REST_TIMEOUT 0u
#define RADIANT_STRENGTH_END_COMMAND      1u
#define RADIANT_STRENGTH_END_TARGET       2u
#define RADIANT_STRENGTH_END_VL_STOP      3u
#define RADIANT_STRENGTH_END_FAILURE      4u
#define RADIANT_STRENGTH_END_DISENGAGED   5u
#define RADIANT_STRENGTH_END_FAULT        6u
#define RADIANT_STRENGTH_END_SESSION      7u
#define RADIANT_STRENGTH_END_CAP          8u
#define RADIANT_STRENGTH_END_LOCAL        9u
#define RADIANT_STRENGTH_END_UNKNOWN      0xFFu

/* Phases (page 1 byte 1 bits 4-7). */
#define RADIANT_STRENGTH_PH_IDLE          0u
#define RADIANT_STRENGTH_PH_ECCENTRIC     1u
#define RADIANT_STRENGTH_PH_BOTTOM        2u
#define RADIANT_STRENGTH_PH_CONCENTRIC    3u
#define RADIANT_STRENGTH_PH_TOP           4u
#define RADIANT_STRENGTH_PH_RESTING       5u
#define RADIANT_STRENGTH_PH_HOLDING       6u

#define RADIANT_STRENGTH_ATTEMPT_CAP      252u

/* RACP filter types of the kind's streams (6.2, 4.6). */
#define RADIANT_STRENGTH_FILTER_ATTEMPT   0x10u
#define RADIANT_STRENGTH_FILTER_SET       0x11u

/* Sentinels (guideline 2.1). */
#define RADIANT_STRENGTH_UNKNOWN16 0xFFFFu
#define RADIANT_STRENGTH_NA16      0xFFFEu
#define RADIANT_STRENGTH_NS16      0xFFFDu
#define RADIANT_STRENGTH_NA8       0xFEu
#define RADIANT_STRENGTH_NS8       0xFDu

/* BLE characteristics: `which` of radiant_ble_ecomp_notify_data(). */
#define RADIANT_STRENGTH_CHR_DATA    0u
#define RADIANT_STRENGTH_CHR_ATTEMPT 1u
#define RADIANT_STRENGTH_CHR_SET     2u
#define RADIANT_STRENGTH_CHR_LIVE    3u

#define RADIANT_STRENGTH_DATA_LEN    10u
/* One notification at the default ATT_MTU of 23 (6.2). */
#define RADIANT_STRENGTH_NOTE_MAX    20u

/* ── Sizes ──────────────────────────────────────────────────────────────── */

#ifndef RADIANT_STRENGTH_STORED_SETS
#ifdef CONFIG_RADIANT_ACT_STRENGTH_STORED_SETS
#define RADIANT_STRENGTH_STORED_SETS CONFIG_RADIANT_ACT_STRENGTH_STORED_SETS
#else
#define RADIANT_STRENGTH_STORED_SETS 8u
#endif
#endif
#ifndef RADIANT_STRENGTH_STORED_ATTEMPTS
#ifdef CONFIG_RADIANT_ACT_STRENGTH_STORED_ATTEMPTS
#define RADIANT_STRENGTH_STORED_ATTEMPTS CONFIG_RADIANT_ACT_STRENGTH_STORED_ATTEMPTS
#else
#define RADIANT_STRENGTH_STORED_ATTEMPTS 64u
#endif
#endif
/* The schedule's queues (4.6). A head waits until both copies went; a
 * detail entry is dead once two newer attempts ended, so a short ring
 * loses nothing the model would still send. */
#ifndef RADIANT_STRENGTH_HEADS_Q
#define RADIANT_STRENGTH_HEADS_Q   16u
#endif
#ifndef RADIANT_STRENGTH_DETAILS_Q
#define RADIANT_STRENGTH_DETAILS_Q 4u
#endif
#ifndef RADIANT_STRENGTH_SETS_Q
#define RADIANT_STRENGTH_SETS_Q    4u
#endif
/* 3.5: no two attempts (sets) share a low byte within 64 messages; a
 * history reply waits for it. An attempt in progress is foreseen for this
 * long after its first movement (64 messages at 8 Hz). OWNER-PENDING: the
 * foresight; an attempt that begins after a reply's head went is not
 * foreseen (strength 3.5). */
#define RADIANT_STRENGTH_LB_MSGS       64u
#define RADIANT_STRENGTH_LB_FORESEE_MS 8000

/* ── Records ────────────────────────────────────────────────────────────── */

/* The detail pages, in the order of 4.2 and of the BLE groups 7-12. */
enum radiant_strength_detail {
	RADIANT_STRENGTH_D_MOTION = 0,  /* page 3: peak velocity, ROM, MPV */
	RADIANT_STRENGTH_D_TIMING,      /* page 4: concentric, eccentric, isometric */
	RADIANT_STRENGTH_D_POWER,       /* page 5: mean, peak power; peak force */
	RADIANT_STRENGTH_D_LOAD,        /* page 6: total, left, eccentric total */
	RADIANT_STRENGTH_D_EXTRA,       /* page 7: time to peak, ecc. velocity, balance */
	RADIANT_STRENGTH_D_ECCENTRIC,   /* page 15: ecc. mean, peak power; mean force */
	RADIANT_STRENGTH_D_COUNT,
};

/* Attempt flags (page 2 byte 5, without the stored bit 6). */
#define RADIANT_STRENGTH_AF_PARTIAL     0x01u
#define RADIANT_STRENGTH_AF_ASSISTED    0x02u
#define RADIANT_STRENGTH_AF_FAILED      0x04u
#define RADIANT_STRENGTH_AF_NOT_COUNTED 0x08u
#define RADIANT_STRENGTH_AF_SIDE_SHIFT  4u
#define RADIANT_STRENGTH_AF_STORED      0x40u
#define RADIANT_STRENGTH_AF_HOLD        0x80u

/* A finalized attempt as sent: every field already in its wire form. */
struct radiant_strength_attempt {
	uint16_t id;
	uint16_t set_id;
	uint8_t flags;
	uint16_t mcv;
	uint16_t d[RADIANT_STRENGTH_D_COUNT][3];  /* page 7's balance in [EXTRA][2] */
	uint32_t session_id;
};

/* A set: in progress, or closed and as sent. */
struct radiant_strength_set {
	uint16_t id;
	uint32_t session_id;
	radiant_act_ms_t start;
	radiant_act_ms_t last_t;       /* the last attempt's end, or the start */
	int64_t duration_ms;
	uint16_t first_attempt;
	uint8_t attempts;
	uint8_t reps;
	uint8_t end_reason;
	uint8_t target;
	uint8_t flags;                 /* 3.4; bit 6 decided at the close */
	uint8_t index;                 /* saturating at 0xFC */
	uint16_t rest_s;               /* 0xFFFF unknown */
	bool has_exercise;
	uint16_t category;
	uint16_t subtype;
	/* 3.6 over the eligible attempts (counted, with a valid MCV) */
	uint8_t eligible;
	uint32_t mcv_sum;
	uint16_t first_mcv;
	uint16_t last_mcv;
	uint16_t fastest_mcv;
	uint16_t fastest_id;
	/* 3.7 over the counted attempts */
	bool has_load;
	uint16_t load;                 /* the highest known total */
	bool load_seen;
	uint16_t first_load;           /* the first counted attempt's */
	bool load_varied;
};

/* What the hardware measured for one attempt. Detail fields the device
 * could not measure this time are RADIANT_STRENGTH_NA16 (0xFE for the
 * balance); fields its feature bits leave out are set to *not supported*
 * by the kind. radiant_act_strength_attempt_init() fills a blank one. */
struct radiant_strength_attempt_in {
	uint16_t mcv;              /* 1 mm/s; a hold's is ignored */
	bool counted;
	bool partial;
	bool failed;               /* always also not counted */
	bool assisted;
	bool hold;
	uint8_t side;              /* 0 both, 1 left, 2 right, 3 unknown */
	uint16_t d[RADIANT_STRENGTH_D_COUNT][3];
};

/* ── Configuration of one device ────────────────────────────────────────── */

/* Declarations 16-23 (4.5): bit (id - 16) of `decls` sends the record.
 * 20 also needs feature bit 16; 23 is always sent; 21 shows parameters
 * 17, 19 and 20 as they are now. */
struct radiant_strength_config {
	bool two_sided;            /* left loads and balance (feature bit 20) */
	bool vl_first;             /* the first rep is V_ref (decl. 20, flag 5) */
	bool never_partial;        /* declaration 21 byte 6 0xFD */
	uint8_t max_rate;          /* declaration 23, attempts a minute */
	uint16_t stored_sets;      /* at most RADIANT_STRENGTH_STORED_SETS */
	uint16_t stored_attempts;  /* at most RADIANT_STRENGTH_STORED_ATTEMPTS */
	uint8_t decls;
	uint8_t d16[4];            /* method, mount, axis, power basis */
	uint16_t d17[2];           /* sample rate, accuracy */
	uint16_t d18[2];           /* highest load, highest force */
	uint8_t d19;               /* display unit */
	uint8_t d22[3];            /* basis, where, resistance source */
};

/* The kind's state: radiant_act_core.kind_state. */
struct radiant_strength {
	struct radiant_strength_config cfg;

	/* BLE out (Data, Attempt, Set, Live: RADIANT_STRENGTH_CHR_*) to every
	 * subscriber; NULL sends nothing. */
	void (*notify)(void *user, uint8_t which, const uint8_t *v, size_t len);
	/* Called first in every core tick: the hardware's (or a simulator's)
	 * chance to report an attempt. May be NULL. */
	void (*hw_tick)(struct radiant_act_core *c, void *user);
	/* Tare or Zero Position accepted (the hardware zeroes). May be NULL. */
	void (*on_tare)(struct radiant_act_core *c, void *user);
	void *user;

	/* the session's IDs and the state of page 1 */
	uint32_t next_attempt;     /* up to 0x10000: a new session first */
	uint32_t next_set;
	uint16_t set_count;        /* sets since the exercise changed */
	bool has_current;
	struct radiant_strength_set current;
	bool has_last_set;         /* the last closed set of this session */
	struct radiant_strength_set last_set;
	bool has_last_attempt;
	uint16_t last_attempt_id;
	bool last_not_counted;
	bool has_last_end;
	radiant_act_ms_t last_end; /* the last set's close, for the rest */
	uint8_t phase;
	bool calibrating;
	bool in_attempt;           /* an attempt has started, not yet ended */
	radiant_act_ms_t attempt_start; /* its first movement (3.8) */
	bool has_exercise;
	uint16_t ex_category;
	uint16_t ex_subtype;
	bool has_load_told;
	uint16_t told_total;
	uint16_t told_left;
	uint16_t told_first;
	uint8_t next_flags;

	/* stored history (4.6), oldest first, every session */
	struct radiant_strength_attempt att[RADIANT_STRENGTH_STORED_ATTEMPTS];
	uint16_t natt;
	struct radiant_strength_set sets[RADIANT_STRENGTH_STORED_SETS];
	uint16_t nsets;

	/* a BLE history transfer (6.2): the records still to send, as places
	 * in att[] or sets[]; dropping a stored record moves them with it */
	struct {
		uint8_t ftype;         /* RADIANT_STRENGTH_FILTER_*, 0 none */
		bool missed;           /* a record went before it was sent */
		uint16_t next;
		uint16_t end;
		uint16_t att;          /* sets: the next attempt to look at */
	} hist;

	/* the schedule (4.6) */
	uint32_t n;                /* the last message index picked */
	uint32_t since1;           /* messages since page 1 */
	bool discovery_due;
	uint8_t detail_pages[RADIANT_STRENGTH_D_COUNT];  /* page numbers */
	uint8_t ndetail;
	struct {
		uint8_t page[8];
		uint16_t id;
		uint8_t copies;
	} heads[RADIANT_STRENGTH_HEADS_Q];
	uint8_t nheads;
	struct {
		struct radiant_strength_attempt a;
		uint8_t next;          /* index into detail_pages */
		uint32_t born;
		uint32_t newer;
	} det[RADIANT_STRENGTH_DETAILS_Q];
	uint8_t ndet;
	struct {
		struct radiant_strength_set s;
		uint8_t pages[5];
		uint8_t npages;
		uint8_t next;
	} setq[RADIANT_STRENGTH_SETS_Q], setx[RADIANT_STRENGTH_SETS_Q];
	uint8_t nsetq;
	uint8_t nsetx;
	bool live_pending;
	struct radiant_act_record live;
	radiant_act_ms_t live_t;
	uint32_t dropped;          /* queue overflows */
	/* 3.5: what each of the last 64 messages named (message `n`, `v` 0
	 * nothing, else LB_ON | LB_SET for a set | the ID), and the IDs of
	 * the history reply going out (-1 none) */
	struct {
		uint32_t n;
		uint32_t v;
	} lb[RADIANT_STRENGTH_LB_MSGS];
	int32_t reply_att;
	int32_t reply_set;
	uint32_t lb_held;          /* messages a history reply waited */
	uint32_t lb_dropped;       /* stale reply detail pages not sent */
};

/* The kind's ops: radiant_act_core_init(c, cfg, &radiant_act_strength_ops,
 * &state, ...) after radiant_act_strength_configure(). */
extern const struct radiant_act_kind_ops radiant_act_strength_ops;

/* Fill the core's configuration for this kind (after
 * radiant_act_config_defaults(cfg, RADIANT_ACT_KIND_STRENGTH)): no
 * activity gating, latency class D, every command of 4.7 announced, the
 * 8 Hz observer period; `features` the device's bits. Resets `s` and
 * copies `sc` into it. */
void radiant_act_strength_configure(struct radiant_act_config *cfg,
				    struct radiant_strength *s,
				    const struct radiant_strength_config *sc,
				    uint32_t features);

/* ── The device's own detection (call under the core's lock) ────────────── */

void radiant_act_strength_attempt_init(struct radiant_strength_attempt_in *in);
/* An attempt ends: its ID, or -1. A set starts first when none is in
 * progress; the set closes after it at the target, the velocity-loss stop
 * or the cap. */
int32_t radiant_act_strength_attempt(struct radiant_act_core *c,
				     radiant_act_ms_t now,
				     const struct radiant_strength_attempt_in *in);
/* An attempt has started at `now`, its first movement (End Set then
 * finalizes it partial, not counted). A set's recorded start is its first
 * attempt's first movement (3.8); an attempt that ends without a begin
 * counts its end as its start. */
void radiant_act_strength_begin_attempt(struct radiant_act_core *c,
					radiant_act_ms_t now);
/* A set starts at the device (a button): its ID. With a set already in
 * progress nothing starts and that set's ID is returned (3.8). */
uint16_t radiant_act_strength_start_set(struct radiant_act_core *c,
					radiant_act_ms_t now, uint8_t target);
/* The set in progress ends (RADIANT_STRENGTH_END_*): its ID, or -1. */
int32_t radiant_act_strength_end_set(struct radiant_act_core *c,
				     radiant_act_ms_t now, uint8_t reason);
void radiant_act_strength_set_phase(struct radiant_act_core *c, uint8_t phase);
/* A live measurement record (4.3, ids 18-25) for page 8: only the newest
 * waits, never queued. */
void radiant_act_strength_live(struct radiant_act_core *c, radiant_act_ms_t now,
			       uint8_t quantity, uint16_t value);

/* ── Values ─────────────────────────────────────────────────────────────── */

/* The pages of a record, as the schedule and a history reply send them. */
void radiant_act_strength_head_page(const struct radiant_strength_attempt *a,
				    bool stored, uint8_t out[8]);
void radiant_act_strength_detail_page(const struct radiant_strength_attempt *a,
				      uint8_t page, uint8_t out[8]);
void radiant_act_strength_set_page(const struct radiant_act_core *c,
				   const struct radiant_strength_set *s,
				   uint8_t page, uint8_t out[8]);
/* Section 3.6: the velocity loss of a set (0xFE not available, 0xFD
 * without feature bit 16), and its mean MCV (0xFFFE none). */
uint8_t radiant_act_strength_velocity_loss(const struct radiant_act_core *c,
					   const struct radiant_strength_set *s);
uint16_t radiant_act_strength_mean_mcv(const struct radiant_strength_set *s);

/* The field codec of the kind's pages and of Strength Data: `page` 1-7,
 * 9-13 or 15 (8 bytes), or 0 for Strength Data (10 bytes); `v` the fields
 * in the order of the spec's table (reserved bits have none). Returns the
 * field count, or -EINVAL for a page it has no layout for. */
int radiant_act_strength_page_encode(uint8_t page, const uint32_t *v,
				     uint8_t *out);
int radiant_act_strength_page_decode(uint8_t page, const uint8_t *in,
				     uint32_t *v);

/* One Attempt or Set Data notification (6.2): the flags (bit 0 more
 * data, 1 stored, 2-5 index, 6-13 the groups), the record's IDs and the
 * groups' items, g[bit - 6][i]. */
struct radiant_strength_note {
	uint16_t flags;
	uint16_t record_id;
	uint16_t set_id;          /* an attempt's */
	uint32_t g[8][4];
};
/* The longest notification (ATT_MTU 247). */
#define RADIANT_STRENGTH_NOTE_CAP 244u
/* Encode: the length, or -EINVAL (a group the record kind has not, bit
 * 14's extension, or `cap` short). Decode: the length read, or -EINVAL. */
int radiant_act_strength_note_encode(bool attempt,
				     const struct radiant_strength_note *n,
				     uint8_t *out, size_t cap);
int radiant_act_strength_note_decode(bool attempt, const uint8_t *v,
				     size_t len, struct radiant_strength_note *n);

/* Strength Data (6.2), 10 bytes. */
void radiant_act_strength_data(struct radiant_act_core *c,
			       uint8_t out[RADIANT_STRENGTH_DATA_LEN]);

/* An Attempt or Set record packed into notifications at `mtu` (6.2): the
 * Head (Close) and Session groups in notification 0, then whole groups in
 * flag-bit order. `emit` gets each value. Returns the count. */
typedef void (*radiant_strength_emit_fn)(void *ctx, uint8_t which,
					 const uint8_t *v, size_t len);
int radiant_act_strength_attempt_record(const struct radiant_act_core *c,
					const struct radiant_strength_attempt *a,
					bool stored, uint16_t mtu,
					radiant_strength_emit_fn emit, void *ctx);
int radiant_act_strength_set_record(const struct radiant_act_core *c,
				    const struct radiant_strength_set *s,
				    bool stored, uint16_t mtu,
				    radiant_strength_emit_fn emit, void *ctx);

/* Strength Live Data (6.2): `flags` bits 0-3, `n` samples of `per` values
 * each (per side: position, velocity, force as the flags say), read from
 * `samples`, which holds `nsamples` values. Returns the length, or -1 when
 * `samples` is too short or the record does not fit `cap`. */
int radiant_act_strength_live_encode(uint8_t flags, uint16_t sequence,
				     uint8_t set_lo, uint8_t attempt_lo,
				     uint16_t interval_01ms,
				     const int16_t *samples, size_t nsamples,
				     uint8_t n, uint8_t *out, size_t cap);

/* BLE RACP for the kind's streams (6.2). `op` operators as RACP;
 * `has_operand_2` for within range. A Report Number gives its count in
 * `count` and returns Success; a Report selects the records and returns
 * Success when there are any (else the response code), and _racp_next()
 * then gives them one by one, one transfer at a time. */
uint8_t radiant_act_strength_racp(struct radiant_act_core *c, uint8_t opcode,
				  uint8_t op, uint8_t filter_type,
				  uint16_t operand, bool has_operand_2,
				  uint16_t operand_2, uint16_t *count);
/* The next record, whole, through `emit` (which 1 Attempt, 2 Set), oldest
 * first: 0, or with none left the response code: Success, or Procedure Not
 * Completed when the store dropped a selected record before its turn. */
uint8_t radiant_act_strength_racp_next(struct radiant_act_core *c, uint16_t mtu,
				       radiant_strength_emit_fn emit, void *ctx);

/* ── The BLE binding (radiant_ble_ecomp.h) ──────────────────────────────────
 *
 * struct radiant_ble_ecomp_kind for this kind: { .data =
 * radiant_act_strength_ble_data, .racp = radiant_act_strength_ble_racp,
 * .racp_next = radiant_act_strength_ble_racp_next, .user = the core }, and the kind's notify hook
 * radiant_act_strength_ble_notify with user the struct radiant_ble_ecomp
 * (an app on the service glue may push through its own notify instead).
 * Stored records go out at ATT_MTU 23 (the binding's queue carries 20
 * bytes), one record at a time as the queue empties. */
struct radiant_ble_ecomp;
struct radiant_ble_ecomp_racp;
int radiant_act_strength_ble_data(void *user, uint8_t which, uint8_t *out,
				  size_t cap);
uint8_t radiant_act_strength_ble_racp(void *user, struct radiant_ble_ecomp *e,
				      uint8_t link,
				      const struct radiant_ble_ecomp_racp *req);
uint8_t radiant_act_strength_ble_racp_next(void *user,
					   struct radiant_ble_ecomp *e,
					   uint8_t link);
void radiant_act_strength_ble_notify(void *user, uint8_t which,
				     const uint8_t *v, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_STRENGTH_H_ */
