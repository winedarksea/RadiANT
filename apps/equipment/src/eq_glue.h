/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_glue.h - the kernel-free half of apps/equipment: between the component
 * core (radiant_act_core.h) and a RadiANT master channel, and between the
 * core's NVM records and flat stored blobs.
 *
 * Provenance: this project's own specification, docs/radiant-actuator.md
 * sections 6 (retained session), 13.1 (channel and periods), 13.3 (the
 * message as one rotation step), 14.1 (the page 32 burst) and 28.1.1 (a
 * window keeps the fast rate). No ANT+ document was read for it.
 *
 * The channel (13.1): ANT+ network, RF 57, transmission type 0x05, the
 * kind's device type and the component's own device number, master.
 *   - The standby grid (dropper, suspension, gear changer; an observer
 *     period of 8190): period 273 awake, one slot in 30 in standby. The
 *     core runs per slot (radiant_act_radiant_slot); when the radio is
 *     thinned to one slot in 30 every radio slot stands for 30 core slots.
 *   - Every other kind: the observer period is the channel period (4096
 *     for 8 Hz, 8192 for the fan's 4 Hz), and one radio slot is one message
 *     (radiant_act_radiant_message).
 * A message is one 8-byte broadcast, or a tagged page and its tag packet,
 * which go as one 2-packet burst.
 *
 * Inbound: a page 32 command is a 3-packet burst of 24 bytes; page 35, 61
 * and 70 are single 8-byte frames (acknowledged or broadcast data from the
 * controller in a reply slot).
 *
 * Everything here runs under the caller's lock; nothing here sleeps, logs or
 * touches the radio.
 */
#ifndef EQ_GLUE_H_
#define EQ_GLUE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>
#include <radiant/radiant_profile_actuator.h>

#include "eq_kind.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EQ_RF_CHANNEL      57u
#define EQ_TRANS_TYPE      0x05u
#define EQ_GRID_EVERY      30u     /* the standby grid keeps 1 slot in 30 */
/* Kept slots that Bluetooth has refused in a row, after which another slot is kept.
 * An observer gives up after eight. Not fewer than five: beside an interval of 22.5 ms
 * four in a row are refused and the fifth goes out, and each move costs an observer
 * its search (with three, more presses were lost there). */
#define EQ_GLUE_REFUSED    5u

struct eq_glue_counts {
	uint32_t slots;        /* core slots run */
	uint32_t messages;     /* payloads handed to the radio */
	uint32_t tagged;       /* of which a tagged 2-packet burst */
	uint32_t left_out;     /* slots the core left out (standby) */
	uint32_t rx_bursts;    /* complete 24-byte page 32 bursts */
	uint32_t rx_frames;    /* single 8-byte frames */
	uint32_t rx_broken;    /* a burst that ended short or out of order */
	uint32_t rx_ran;       /* receives the core ran or answered */
	uint32_t resent;       /* terminal answers sent again after a failed
				* burst (eq_glue_tagged_failed) */
};

struct eq_glue {
	struct radiant_act_core core;
	const struct eq_kind *kind;
	uint16_t period;       /* channel period, counts */
	bool grid;             /* the standby grid */
	uint8_t every;         /* the slot divisor the radio has now */
	uint8_t burst[24];
	uint8_t burst_n;       /* packets held, 0-3 */
	/* The slot whose tagged answers the kind sends its own way (the gear
	 * changer's primary, src/eq_fwd.h): not on this channel, where nobody
	 * acknowledges them and each takes three slots. 0xFF: none, and so
	 * after a command of that slot on this channel, until the kind sets it
	 * again: a controller is answered where it asks. */
	uint8_t relayed_slot;
	/* A bike coordinator over RadiANT talks to this component on the
	 * coordinator's own channel (the gear changer's front, which follows
	 * its primary): eq_glue_every(). */
	bool coordinator_elsewhere;
	bool followed_lent;    /* its slot has a configuration app's role for now
				* (eq_gpair_follow_lent()): it talks there still */
	int64_t own_until;     /* a command came on this channel: every slot */
	int64_t fast_until;    /* the kind needs every slot until then */
	bool joining;          /* own_until is EQ_GLUE_JOIN_MS's */
	int64_t join_t;        /* the key exchange or a command on it, last */
	uint8_t other_slot;    /* the last controller here that is no coordinator */
	int64_t other_until;   /* what it needs of own_until, its joining aside */
	int64_t group_t;       /* a command here of a coordinator's slot, or of
				* one that removed itself, last */
	int64_t room_t;        /* the open window has had room until then */
	/* Which slot of the standby cycle the radio is in, kept for such a
	 * component so that every return to the standby rate keeps the same
	 * slots, and an observer that listens to those hears no gap. */
	uint8_t phase;         /* of the slot last sent, 0 the kept one */
	uint8_t thin;          /* the divisor that leads back to slot 0 */
	bool pull_in;          /* eq_glue_pull_in(), or EQ_GLUE_REFUSED: until the
				* next slot */
	uint8_t refused;       /* kept slots in a row that did not go out */
	int64_t slot_us;       /* that slot's time; 0 before the first */
	int64_t slot_t;        /* when its event came */
	int64_t due_us;        /* the time of the slot staged after it */
	/* The same for a component whose member listens to its standby beacon (the
	 * gear changer's rear): the kind then calls eq_glue_kept() each slot. */
	bool keeps_slot;
	uint8_t late[8];       /* eq_glue_loaded() */
	bool late_have;
	int64_t late_t;
	struct eq_glue_counts n;
};

/* The channel period for an observer period, and whether it is the standby
 * grid (273 awake, one slot in 30 in standby). */
uint16_t eq_glue_period(uint32_t observer_period, bool *grid);

/* The kind's configuration: radiant_act_config_defaults() for its kind, its
 * device type, then its configure() hook. */
void eq_glue_config(const struct eq_kind *k, struct radiant_act_config *cfg);

/* Section 10.2's manufacturer option, level 4 for every BLE operation
 * (CONFIG_RADIANT_BLE_ECOMP_L4_ALL): such a component declares level 4
 * (ble_level4, page 49 bit 4), and refuses anything less (owner ruling
 * 2026-12-19). The service will not attach to a core that does not declare
 * it. eq_glue_config() applies the build's choice after the kind's hook;
 * `l4_all` false leaves the kind's own declaration. */
void eq_glue_ble_level(struct radiant_act_config *cfg, bool l4_all);

/* The BLE service did not start: the core stops declaring BLE (page 49's
 * has_ble, app route and BLE latency, the beacon's BLE bit) and its BLE
 * paths go inert. */
void eq_glue_ble_down(struct eq_glue *g);

/* Start the core for `k` with `cfg` (from eq_glue_config, then the app's
 * device number, radios and stored X_AUTH root). The radio starts at every
 * slot. 0 or the core's -EINVAL. */
int eq_glue_init(struct eq_glue *g, const struct eq_kind *k,
		 const struct radiant_act_config *cfg,
		 const struct radiant_act_io *io, int64_t now);

/* One radio slot went by (EVENT_TX, or the end of a burst in it): the next
 * payload in `tx`. False: nothing new, the radio repeats what it has (a slot
 * standby leaves out, while the radio still has every slot). */
bool eq_glue_slot(struct eq_glue *g, int64_t now, struct radiant_act_tx *tx);

/* A slot went by, and `page` is the broadcast the radio has for the next one;
 * NULL when it has a burst or nothing new. */
void eq_glue_loaded(struct eq_glue *g, int64_t now, const uint8_t page[8]);
/* Every slot is sent, and none has gone by for EQ_GLUE_LATE_MS: Bluetooth had
 * the radio. The radio stack may then wait up to 50 ms before it tries again,
 * several times over, and a component that follows every slot loses this one
 * after 67 ms (docs/radiant-shifting.md 5.1.1). True: write `page` to the radio
 * again, which makes it try at once. It is what the radio already has and has
 * not sent, so nothing goes out twice. */
#define EQ_GLUE_LATE_MS 10
bool eq_glue_late(struct eq_glue *g, int64_t now, uint8_t page[8]);

/* The tagged burst of `tx` (from eq_glue_slot) failed on the radio
 * (EVENT_TRANSFER_TX_FAILED): a terminal page 33 goes again once, in a
 * later slot (radiant_act_tagged_failed()). True when it was queued. */
bool eq_glue_tagged_failed(struct eq_glue *g, const struct radiant_act_tx *tx);

/* The slot divisor the radio should have now: 1, or EQ_GRID_EVERY on the
 * standby grid in standby, and also awake while a coordinator has a slot and
 * talks elsewhere (coordinator_elsewhere): own slots at 120 Hz take the air
 * that the coordinator's channel needs, for ever, because both grids have one
 * period (docs/radiant-shifting.md 5.1.1), and observers listen at the
 * standby rate anyway. An open window, a key exchange, and EQ_GLUE_OWN_MS
 * from a command on this channel (a lever of its own) keep every slot. The
 * caller sets it on the radio and then records it with eq_glue_set_every(). */
#define EQ_GLUE_OWN_MS 3000
/* The same after a window or a key exchange: the controller goes on here, each
 * step tried for 4 s, and at one slot in 30 it would lose this component half
 * way. It ends, as with eq_glue_joined(), when no slot is left that waits for
 * its role: the kind may not hear its coordinator, and so not say that it
 * joined, for as long as every own slot is sent (bench 2026-12-23: 20 s). */
#define EQ_GLUE_JOIN_MS 30000
/* A pairing that began and went silent for this long is over (owner ruling 112,
 * 2026-12-23): the joining ends, and eq_glue_silent_window() ends the window. No
 * living one is silent that long: the core drops a part of a key set after 2 s,
 * so an exchange that succeeds has no longer gap, and a step of the join is sent
 * twice a second and given up after 4 s. */
#define EQ_GLUE_SILENT_MS 10000
uint8_t eq_glue_every(struct eq_glue *g);
/* An answer to the coordinator, sent on this channel, was acknowledged. It goes on
 * on its own channel, and this component does not hear it there while every own slot
 * is sent: only EQ_GLUE_STEP_MS more, for a next step here. */
#define EQ_GLUE_STEP_MS 300
/* A controller removed itself: only that answer is still to come, for this long. */
#define EQ_GLUE_GONE_MS 1000
void eq_glue_tagged_done(struct eq_glue *g, int64_t now, const struct radiant_act_tx *tx);
/* For a component whose coordinator talks elsewhere, while its app window is
 * open: every own slot is sent then, and the coordinator it had is not heard. (Not
 * once the window has been without room for EQ_GLUE_SILENT_MS: nobody can pair in it,
 * and who asks meets frame 0 at the standby rate too.) True:
 * a key exchange began in this window (page 61), or a coordinator removed slots of
 * its own to make room for one, and nothing of it came for EQ_GLUE_SILENT_MS, and
 * the window is closed now, as at its time. A window in which none began keeps its whole time, as does one for remotes. */
bool eq_glue_silent_window(struct eq_glue *g, int64_t now);
/* The controller that joins has its role: EQ_GLUE_OWN_MS more, no longer. */
void eq_glue_joined(struct eq_glue *g, int64_t now);
/* Another channel of this component starts to search. The scheduler arms a
 * transmit as soon as the radio is idle and gives it up for no search, so at
 * the standby rate the search would begin after the own slot, up to 250 ms
 * later. This asks for one own slot at once; the search has the air after
 * it. The caller then runs the core (eq_glue_every()). */
void eq_glue_pull_in(struct eq_glue *g);
/* The coordinator was heard at its standby rate. Both send one slot in 30
 * then, so a kept slot of ours beside its own would stay there, and with an
 * arbiter's lead it takes the coordinator's slot every time: ours moves
 * EQ_GLUE_ASIDE_SLOTS away once. An observer of this component that listens
 * at the standby rate searches once. */
#define EQ_GLUE_ASIDE_MS    16
#define EQ_GLUE_ASIDE_SLOTS 8u
void eq_glue_step_aside(struct eq_glue *g, int64_t now);
/* The same without having heard it: a search that has found nothing for
 * EQ_GLUE_DEAF_MS may be deaf in just that slot. */
#define EQ_GLUE_DEAF_MS     2000
void eq_glue_step_away(struct eq_glue *g);
/* A slot went by, on a component with keeps_slot, before anything is taken for
 * the next one. True: it was the kept one, awake too. */
bool eq_glue_kept(struct eq_glue *g, int64_t now);
void eq_glue_set_every(struct eq_glue *g, uint8_t every);

#if defined(CONFIG_EQUIPMENT_BATTERY)
/* The battery source's reading (eq_battery_percent(), eq_kind.h): 0-100 %
 * goes to the core (radiant_act_set_battery: page 82 and the low-battery
 * rule of 9 and 12.13, which ends a motion in flight); -ENOTSUP is "no
 * battery source" and changes nothing; any other negative errno or a value
 * past 100 is a reading lost while the component runs (owner ruling
 * 2026-12-19): radiant_act_battery_unavailable(), so the component keeps
 * working, refuses nothing for it, and reports a LOW battery with the
 * reason on page 53. True when a level went in. */
bool eq_glue_battery(struct eq_glue *g, int percent);
#endif

/* One packet of an inbound burst: `seq` the burst sequence (0 the first
 * packet), `last` the last packet. A complete 3-packet burst goes to the
 * core. Returns the procedure the core ran or answered, or NULL. */
struct radiant_act_proc *eq_glue_burst(struct eq_glue *g, int64_t now,
				       uint8_t seq, bool last,
				       const uint8_t data[8]);
/* A single 8-byte frame from a controller (page 35, 61 or 70). */
struct radiant_act_proc *eq_glue_frame(struct eq_glue *g, int64_t now,
				       const uint8_t data[8]);

/* radiant_act_resume() for a core whose slots came back from stored records
 * (eq_nvm_slot_apply) after a reset that lost RAM: the session id and the
 * last counters resume, and so does the control session of each slot that
 * has a retained counter, which the stored record does not carry. Without
 * that a resumed session refuses every command *stale session* while page
 * 48 shows the same id, and no controller ever asks again. */
bool eq_glue_resume(struct eq_glue *g, const struct radiant_act_retained *block);
/* The same at boot, unless the last run ended in a crash or a hang (`fault`):
 * then the block is cleared and a new session starts, event 15 cause 2
 * (section 6). A command may have run whose counter was not in the block yet;
 * under the old session id it would run again. */
bool eq_glue_restart(struct eq_glue *g, struct radiant_act_retained *block, bool fault);

/* The 15 s hold and `eq forget` (docs/radiant-dual-radio.md 5.5): every
 * controller goes (radiant_act_forget_all()), and what this glue knows of them.
 * `resume`: a reset that a power loss cut, which was allowed when it began.
 * -EBUSY: in use (radiant_act_forget_refused()), nothing has changed. -EIO: the
 * root could not be written; nothing has changed, or with `resume` every
 * controller has gone from RAM all the same. */
int eq_glue_forget(struct eq_glue *g, int64_t now, bool resume);

/* ── Stored records (the core's radiant_act_io.nvm_write) ───────────────── */

#define EQ_NVM_VERSION 1u

/* A board can be flashed as another kind with its records left in place, and
 * the bonds are meant to survive that. So a record whose meaning is the
 * kind's says which kind wrote it, and another kind does not take it: it
 * boots with its own defaults.
 *
 *   params  the kind's: the maker's defaults are in the table, and a value
 *           from id 16 is stored by its place in the kind's own table
 *   map     the kind's: "go to g", "set mode m", the momentary action
 *   lock    the kind's: it holds this mechanism at its own lock position,
 *           and a kind without a lock could never be unlocked
 *   klist   the kind's: known by its parameter id and layout
 *   slot, xauth, eq/pairctr
 *           not the kind's: who is paired, and the key material (a pairing
 *           counter or key epoch that went back would repeat a key)
 *
 * The kind sits in bytes older firmware wrote as 0, so sizes, offsets and
 * the version are unchanged. Kind 0 is a record from before that, written by
 * an unknown kind: params and map are not taken (the maker's defaults are
 * safe for the kind that runs, another kind's values may not be); a lock
 * that is set is, by a component that has a lock, because a locked component
 * never comes back unlocked. */

/* One controller slot: what survives power loss (no session state, no
 * K_sess, which is derived again from K_slot and the session id). */
struct eq_nvm_slot {
	uint8_t version;
	uint8_t used;
	uint8_t role;
	uint8_t transport;
	uint8_t route;
	uint8_t pending;
	uint8_t has_key;
	uint8_t id_type;
	uint8_t k_slot[16];
	uint32_t key_id;
	uint8_t address[6];
	uint8_t id[16];
	uint8_t desc[RADIANT_ACT_DESC_RECORDS][7];
	uint8_t desc_have;
	uint8_t has_desc_rev;
	uint8_t desc_rev;
	uint8_t battery;
	uint8_t battery_status;
	/* paired and not heard yet, so communication loss moves nothing for it
	 * (owner ruling 121). In the byte that was the record's padding: the
	 * size and the version are unchanged, and a slot of older firmware reads
	 * 0, heard, so its loss still counts */
	uint8_t unheard;
};

struct eq_nvm_params {
	uint8_t version;
	uint8_t kind;          /* 0: not known (older firmware) */
	uint32_t set;
	int64_t values[RADIANT_ACT_PARAM_VALUES];
};

struct eq_nvm_map {
	uint8_t version;
	uint8_t kind;          /* 0: not known (older firmware) */
	uint16_t used;
	uint8_t entries[RADIANT_ACT_MAP_ENTRIES][5];
};

/* `locked` is 0 unlocked, or 1 + the kind that is locked. Older firmware
 * wrote 1 for any kind (kind 0, not known), and reads any value but 0 as
 * locked. A component with a lock honours that 1; one without a lock (a fan)
 * takes no locked record, since it has no UNLOCK to end it (owner ruling 84,
 * 2026-12-22). */
struct eq_nvm_lock {
	uint8_t version;
	uint8_t locked;
};

/* A kind's list parameter that persists (the tire's presets, parameter 29):
 * every entry's value bytes as the kind reads them back, all 0xFF for one
 * never written. One record: a component has one kind. A list longer or
 * wider than this (the gear changer's gear table) is not stored. */
#define EQ_KLIST_ENTRIES 16u
#define EQ_KLIST_LEN     4u
struct eq_nvm_klist {
	uint8_t version;
	uint8_t pid;
	uint8_t n;
	uint8_t len;
	uint8_t entries[EQ_KLIST_ENTRIES][EQ_KLIST_LEN];
};

/* 28.2.5: the root, its generation and the key epoch, one record. */
struct eq_nvm_xauth {
	uint8_t version;
	uint8_t has_root;
	uint8_t k_bcast[16];
	uint32_t generation;
	int32_t epoch;
};

void eq_nvm_slot_pack(const struct radiant_act_slot *s, struct eq_nvm_slot *r);
/* Restore slot `index` after radiant_act_core_init(): the record, a fresh
 * session state, and K_sess under the current session id. -EINVAL for a
 * record of another version or an index past the table. */
int eq_nvm_slot_apply(struct radiant_act_core *c, uint8_t index,
		      const struct eq_nvm_slot *r);

void eq_nvm_params_pack(const struct radiant_act_core *c,
			struct eq_nvm_params *r);
/* params, map and lock: -EINVAL for another version, -ESTALE for a record
 * this kind does not take (above), a locked one for a component without a
 * lock included. The core is then left as it is. */
int eq_nvm_params_apply(struct radiant_act_core *c,
			const struct eq_nvm_params *r);
void eq_nvm_map_pack(const struct radiant_act_core *c, struct eq_nvm_map *r);
int eq_nvm_map_apply(struct radiant_act_core *c, const struct eq_nvm_map *r);
void eq_nvm_lock_pack(const struct radiant_act_core *c, struct eq_nvm_lock *r);
int eq_nvm_lock_apply(struct radiant_act_core *c, const struct eq_nvm_lock *r);
/* -ENOTSUP for a parameter that is no persisting list of the kind's, or one
 * the record cannot hold. */
int eq_nvm_klist_pack(struct radiant_act_core *c, uint8_t pid,
		      struct eq_nvm_klist *r);
/* After radiant_act_core_init(): the entries written go back through the
 * kind's set_list_param. -EINVAL for another version, kind or layout. */
int eq_nvm_klist_apply(struct radiant_act_core *c,
		       const struct eq_nvm_klist *r);
void eq_nvm_xauth_pack(const struct radiant_act_core *c,
		       struct eq_nvm_xauth *r);
/* Before radiant_act_core_init(): the stored root into the configuration. */
int eq_nvm_xauth_config(struct radiant_act_config *cfg,
			const struct eq_nvm_xauth *r);

#ifdef __cplusplus
}
#endif

#endif /* EQ_GLUE_H_ */
