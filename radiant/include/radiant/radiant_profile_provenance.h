/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_provenance.h - the measurement side of device provenance:
 * the settings record, the state epoch, the latch and the manifest.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 - 12.1.4 (enumerations),
 * 12.1.5 (the manifest and the measurement settings record), 12.1.8 (the
 * clock, latch points 1 to 4, the epoch rules, energy and E(X)) and 12.1.11
 * (the close's "since open" fields) - this project's own written
 * specification. tools/ant_provenance_model.py is the reference model this
 * file must match (its MeasurementState and Device latch); the frozen
 * vectors tools/vectors/provenance/set1/latch.json and energy.json are
 * replayed through it by radiant/tests/src/test_prov_glue.c. No ANT+ document
 * beyond docs/device-profiles.md was needed, no sdk-ant source was consulted,
 * and nothing here derives from libant.a.
 *
 * WHAT THIS IS. The half of the provenance "profile glue" (the device core's
 * header, radiant_sec_provenance.h, names it) that owns every value a
 * manifest carries besides the two counters the core owns: class, vouch,
 * source, firmware id, tick, accumulator, sibling channel ID and the 19-byte
 * measurement settings record, latched in one step at each tick boundary
 * B(n) by the rules of 12.1.8:
 *
 *   1  radiant_profile_prov_update(): the first measurement update whose
 *      covered interval ends at or after B(n), before that update is
 *      credited, with the straddling update apportioned (exact energy). It
 *      is the body of the energy accumulator's latch hook
 *      (radiant_profile_energy_set_hook()).
 *   2  radiant_profile_prov_transmit(): while a session is open, the first
 *      transmit on the serving channel at or after B(n) + U.
 *   3  radiant_profile_prov_manifest(): signing a statement latches every
 *      crossed boundary, waiting at most min(U, 1 s) after the last one for
 *      its covering update.
 *   4  radiant_profile_prov_change(), _calibrate(), _dev_norm() (a bumping
 *      sample) and _settings_event(): a settings change latches every
 *      crossed boundary first, then applies at once, then bumps the epoch
 *      (at most one bump per tick boundary).
 *
 * The close's latch (no wait, the state at acceptance) is
 * radiant_profile_prov_close(), for the session layer (package 7a).
 *
 * KERNEL-FREE, like the codecs beside it: no lock, no clock, no thread. Every
 * instant is an argument in counts of the device's one 32,768 Hz clock (the
 * clock the measurement updates are timed on, apps/common/node_clock.h), and
 * C64 = count >> 9. The tick is C64 >> 7 for ANT and C64 >> 6 for the
 * BLE provenance carriage. THE CALLER SERIALISES
 * every call on one instance (apps/common/prov_glue.c does it with a
 * spinlock, because the update hook, the transmit path, the worker's
 * manifest and the shell reach it from four threads).
 *
 * ENERGY. The glue never reads the device's accumulator outside the update
 * hook. It keeps a private copy of it as it stands after each update
 * (`mirror`), so a latch at points 2, 3 and 4 - "E(B(n)) is the energy
 * credited by the updates processed so far" - needs no lock on the
 * accumulator's owner. At point 1, E(B(n)) comes from
 * radiant_profile_energy_at(e, u, B(n)) on the real accumulator, and a
 * refusal (-ERANGE: an instant inside an interval the accumulator no longer
 * remembers) latches nothing and faults the glue: nothing is signed or MACed
 * from then on (radiant_profile_prov_manifest() answers -EIO), so a wrong
 * energy can never be signed.
 *
 * Compiled only with CONFIG_RADIANT_SEC_PROVENANCE.
 */

#ifndef RADIANT_PROFILE_PROVENANCE_H_
#define RADIANT_PROFILE_PROVENANCE_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_energy.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_PROFILE_PROV_MANIFEST_BYTES 54u
#define RADIANT_PROFILE_PROV_SETTINGS_BYTES 19u
#define RADIANT_PROFILE_PROV_FIRMWARE_BYTES 8u
#define RADIANT_PROFILE_PROV_CHANNEL_BYTES  4u

/* 12.1.8: by default one tick boundary every 128 C64 steps of 512 counts. */
#define RADIANT_PROFILE_PROV_TICK_COUNTS    65536u
/* Ruling R77: a calibration request within 10 s of the last calibration the
 * device performed performs none (it is answered with the stored result). */
#define RADIANT_PROFILE_PROV_CAL_REPEAT     (10u * 32768u)
/* 12.1.8 point 3: the signing wait is at most min(U, 1 s). Ruling R106: a
 * caller that polls (the node port's worker, every 20 ms) may overrun it by
 * its scheduling granularity, never as far as the next boundary. */
#define RADIANT_PROFILE_PROV_SIGN_WAIT_MAX  32768u

/*
 * The longest walk one event makes over crossed, unlatched boundaries. After
 * a longer gap (a long coast, paused updates, a stall) only the LAST this
 * many are latched; the ones before them are skipped, never latched with a
 * value. That loses nothing a verifier can see: nothing changes state inside
 * one walk (a change latches first), so every skipped latch would carry the
 * same epoch as the first kept one (no state notice is lost), a slot keeps
 * only its newest checkpoint anyway (12.3.7), and 8 = 2^3 boundaries always
 * hold a tick divisible by every checkpoint interval (2^c, c = 0..3), so
 * each open session still gets the checkpoint its T makes due. It bounds the
 * work done under the caller's lock (apps/common/prov_glue.c: a spinlock)
 * to 8 latches, whether or not a session is open. Every frozen latch vector
 * walks at most 7.
 */
#define RADIANT_PROFILE_PROV_LATCH_WALK     8u

/* Firmware id variants (12.1.5 byte 3 of the id; ruling R108): the one
 * registry, so a blocklist entry for one image family never matches
 * another. */
#define RADIANT_PROFILE_PROV_VARIANT_TRAINER     1u
#define RADIANT_PROFILE_PROV_VARIANT_POWER_METER 2u
#define RADIANT_PROFILE_PROV_VARIANT_TREADMILL   3u  /* apps/treadmill (package 9) */
#define RADIANT_PROFILE_PROV_VARIANT_SCALE       4u  /* apps/scale */
#define RADIANT_PROFILE_PROV_VARIANT_SMART_TRAINER 5u  /* apps/smart_trainer */

/* Manifest offsets (12.1.5). */
#define RADIANT_PROFILE_PROV_MAN_CLASS      0u
#define RADIANT_PROFILE_PROV_MAN_VOUCH      1u
#define RADIANT_PROFILE_PROV_MAN_SOURCE     2u
#define RADIANT_PROFILE_PROV_MAN_BOOT_CTR   3u  /* the core's */
#define RADIANT_PROFILE_PROV_MAN_STMT_CTR   7u  /* the core's */
#define RADIANT_PROFILE_PROV_MAN_FIRMWARE   11u
#define RADIANT_PROFILE_PROV_MAN_TICK       19u
#define RADIANT_PROFILE_PROV_MAN_ACC        23u
#define RADIANT_PROFILE_PROV_MAN_SIBLING    27u
#define RADIANT_PROFILE_PROV_MAN_SETTINGS   31u
#define RADIANT_PROFILE_PROV_MAN_TAIL       50u

/* Settings record offsets (12.1.5). */
#define RADIANT_PROFILE_PROV_SET_KIND       0u
#define RADIANT_PROFILE_PROV_SET_LGAIN      1u
#define RADIANT_PROFILE_PROV_SET_RGAIN      3u
#define RADIANT_PROFILE_PROV_SET_CRANK      5u
#define RADIANT_PROFILE_PROV_SET_STATUS     6u
#define RADIANT_PROFILE_PROV_SET_CAL_STATE  7u
#define RADIANT_PROFILE_PROV_SET_CAL_AGE    8u
#define RADIANT_PROFILE_PROV_SET_DEV_NORM   10u
#define RADIANT_PROFILE_PROV_SET_THRESHOLD  11u
#define RADIANT_PROFILE_PROV_SET_EPOCH_REF  12u
#define RADIANT_PROFILE_PROV_SET_EPOCH      13u
#define RADIANT_PROFILE_PROV_SET_FIRST_TICK 15u

/* Classes (12.1.4), the certificate's equipment type. */
#define RADIANT_PROFILE_PROV_CLASS_TRAINER     1u
#define RADIANT_PROFILE_PROV_CLASS_POWER_METER 2u
#define RADIANT_PROFILE_PROV_CLASS_TREADMILL   3u
#define RADIANT_PROFILE_PROV_CLASS_SCALE       4u

/* Measurement sources (12.1.4) the simulators and the treadmill use. */
#define RADIANT_PROFILE_PROV_SOURCE_TRAINER_MEASURED 1u
#define RADIANT_PROFILE_PROV_SOURCE_TRAINER_MODELLED 2u
#define RADIANT_PROFILE_PROV_SOURCE_CRANK_SINGLE     4u
#define RADIANT_PROFILE_PROV_SOURCE_RELAYED          8u
#define RADIANT_PROFILE_PROV_SOURCE_TREADMILL_BELT   9u  /* belt measured */
#define RADIANT_PROFILE_PROV_SOURCE_TREADMILL_MOTOR  10u /* modelled from the motor command */
#define RADIANT_PROFILE_PROV_SOURCE_SCALE_SIMULATED 11u

/* Weight scale settings (class 4, manifest bytes 31..53). */
#define RADIANT_PROFILE_PROV_SCALE_SET_REQUEST_TICK 0u /* u32 C64 */
#define RADIANT_PROFILE_PROV_SCALE_SET_COUNTER       4u /* u32 since boot */
#define RADIANT_PROFILE_PROV_SCALE_SET_ZERO_TICK     8u /* u32 C64 */
#define RADIANT_PROFILE_PROV_SCALE_SET_STABILITY     12u /* u16 C64 */
#define RADIANT_PROFILE_PROV_SCALE_SET_FLAGS         14u
#define RADIANT_PROFILE_PROV_SCALE_SET_CAL_METHOD    15u
#define RADIANT_PROFILE_PROV_SCALE_SET_CAL_AGE       16u /* u16 */
#define RADIANT_PROFILE_PROV_SCALE_SET_RESOLUTION    18u
#define RADIANT_PROFILE_PROV_SCALE_SET_EMPTY         19u /* manifest byte 50 */
#define RADIANT_PROFILE_PROV_SCALE_SET_EPOCH         20u /* manifest bytes 51..52 */
#define RADIANT_PROFILE_PROV_SCALE_SET_RESERVED       22u /* manifest byte 53 */
#define RADIANT_PROFILE_PROV_SCALE_SETTINGS_BYTES    23u
#define RADIANT_PROFILE_PROV_SCALE_WEIGHT_COMPUTING  0xFFFEu
#define RADIANT_PROFILE_PROV_SCALE_WEIGHT_FAILED     0xFFFFu
#define RADIANT_PROFILE_PROV_SCALE_F_UNLOADED_BETWEEN 0x01u
#define RADIANT_PROFILE_PROV_SCALE_F_ZEROED_UNLOADED  0x02u
#define RADIANT_PROFILE_PROV_SCALE_F_LOADED_TARE      0x04u

/* Vouch bits (12.1.4). Bits 6..7 are reserved. Bit 5 is defined for class 4
 * only, so VOUCH_DEFINED (the classes 1..3 mask) leaves it out. */
#define RADIANT_PROFILE_PROV_VOUCH_SIMULATED  0x01u
#define RADIANT_PROFILE_PROV_VOUCH_UNDECLARED 0x02u
#define RADIANT_PROFILE_PROV_VOUCH_DEV_NORM   0x04u
#define RADIANT_PROFILE_PROV_VOUCH_CAL_RANGE  0x08u
#define RADIANT_PROFILE_PROV_VOUCH_FAULT      0x10u
#define RADIANT_PROFILE_PROV_VOUCH_LOADED_TARE 0x20u /* class 4, loaded zero */
#define RADIANT_PROFILE_PROV_VOUCH_DEFINED    0x1Fu

/* Sentinels (12.1.5): unavailable is never zero. */
#define RADIANT_PROFILE_PROV_GAIN_UNITY       10000u
#define RADIANT_PROFILE_PROV_GAIN_UNAVAILABLE 0xFFFFu
#define RADIANT_PROFILE_PROV_CRANK_UNAVAILABLE 0xFFu
#define RADIANT_PROFILE_PROV_CRANK_AUTO       0xFEu  /* never a reported value */
#define RADIANT_PROFILE_PROV_DEV_NORM_NONE    (-128)
#define RADIANT_PROFILE_PROV_DEV_NORM_LIMIT   64
#define RADIANT_PROFILE_PROV_CAL_AGE_NONE     0xFFFFu
#define RADIANT_PROFILE_PROV_CAL_AGE_MAX      0x7FFEu
#define RADIANT_PROFILE_PROV_CAL_AGE_BOOTS    0x8000u

/* Per-field status values (12.1.4), two bits per field. */
#define RADIANT_PROFILE_PROV_STATUS_FACTORY     0u
#define RADIANT_PROFILE_PROV_STATUS_USER        1u
#define RADIANT_PROFILE_PROV_STATUS_UNAVAILABLE 2u
#define RADIANT_PROFILE_PROV_STATUS(l, r, c) \
	((uint8_t)((l) | ((r) << 2) | ((c) << 4)))

/* Calibration methods (12.1.4, calibration state bits 4..2). */
#define RADIANT_PROFILE_PROV_CAL_NONE      0u
#define RADIANT_PROFILE_PROV_CAL_FACTORY   1u
#define RADIANT_PROFILE_PROV_CAL_SPINDOWN  2u
#define RADIANT_PROFILE_PROV_CAL_MANUAL    3u
#define RADIANT_PROFILE_PROV_CAL_AUTOMATIC 4u

/* Which instant took a latch (12.1.8), as the model's Latched.rule. */
enum radiant_profile_prov_rule {
	RADIANT_PROFILE_PROV_RULE_BOOT = 0,
	RADIANT_PROFILE_PROV_RULE_UPDATE,   /* point 1 */
	RADIANT_PROFILE_PROV_RULE_TRANSMIT, /* point 2 */
	RADIANT_PROFILE_PROV_RULE_SIGN,     /* point 3 */
	RADIANT_PROFILE_PROV_RULE_SETTINGS, /* point 4 */
	RADIANT_PROFILE_PROV_RULE_CLOSE,    /* the close (12.1.8 "Close") */
};

/*
 * The settings fields a change may touch (12.1.5's record, without the
 * drifting dev_norm and calibration age and without the epoch fields this
 * module keeps), plus vouch and the measurement source. A change to any of
 * them is a settings change (12.1.8 point 4, epoch rule 1).
 */
struct radiant_profile_prov_fields {
	uint8_t  reported_kind;      /* 0 measured, 1 smoothed, 2 setpoint */
	uint16_t left_gain;
	uint16_t right_gain;
	uint8_t  crank_length;
	uint8_t  field_status;       /* record byte 6: field i in bits 2i+1..2i */
	uint8_t  auto_zero_supported;/* 0 or 1 */
	uint8_t  auto_zero_on;       /* 0 or 1; a change bumps (epoch rule 3) */
	uint8_t  cal_method;         /* 0..4 */
	uint8_t  cal_over_air;       /* 0 or 1 */
	uint8_t  dev_norm_threshold;
	uint8_t  vouch;
	uint8_t  source;             /* manifest byte 2 bits 3..0 */
	uint8_t  upstream;           /* manifest byte 2 bits 5..4 */
};

/* radiant_profile_prov_change()'s mask: which members of the change apply. */
#define RADIANT_PROFILE_PROV_F_KIND      0x0001u
#define RADIANT_PROFILE_PROV_F_LGAIN     0x0002u
#define RADIANT_PROFILE_PROV_F_RGAIN     0x0004u
#define RADIANT_PROFILE_PROV_F_CRANK     0x0008u
#define RADIANT_PROFILE_PROV_F_STATUS    0x0010u
#define RADIANT_PROFILE_PROV_F_AZ_SUP    0x0020u
#define RADIANT_PROFILE_PROV_F_AZ_ON     0x0040u
#define RADIANT_PROFILE_PROV_F_CAL_METH  0x0080u
#define RADIANT_PROFILE_PROV_F_CAL_AIR   0x0100u
#define RADIANT_PROFILE_PROV_F_THRESHOLD 0x0200u
#define RADIANT_PROFILE_PROV_F_VOUCH     0x0400u
#define RADIANT_PROFILE_PROV_F_SOURCE    0x0800u
#define RADIANT_PROFILE_PROV_F_UPSTREAM  0x1000u
#define RADIANT_PROFILE_PROV_F_ALL       0x1FFFu

struct radiant_profile_prov_cfg {
	uint8_t  cls;                /* 1..3, = the certificate's equipment type */
	struct radiant_profile_prov_fields fields; /* the state at boot */
	int8_t   dev_norm;           /* at boot; -128 unavailable */
	/* A calibration before this boot (12.1.5 "Calibration age"):
	 * 0x8000 | boots since it (saturating at 0x7FFE), or 0xFFFF when there
	 * is none or it was kept in RAM only. */
	uint16_t cal_age_boot;
	/* U, the nominal update period (12.1.8), in counts, at most one tick. */
	uint32_t update_period;
	uint8_t  firmware[RADIANT_PROFILE_PROV_FIRMWARE_BYTES]; /* 12.1.5 */
	uint8_t  sibling[RADIANT_PROFILE_PROV_CHANNEL_BYTES];   /* zero: none */
	/* Ruling R107: vouch bits no change can ever clear (a simulator sets
	 * bit 0, simulated), and a source no change can move. */
	uint8_t  vouch_floor;
	bool     source_fixed;
	bool     one_second_ticks;  /* BLE carriage, with the ANT cadence by default */
};

/* One latched boundary: tick n, E(B(n)) and the manifest state, taken in
 * one step (12.1.8 "What is captured"). */
struct radiant_profile_prov_latched {
	uint64_t at;          /* the count at which it was taken */
	uint32_t tick;        /* n mod 2^32 */
	uint32_t energy;      /* E(B(n)), joules (or cm) mod 2^32 */
	uint8_t  rule;        /* enum radiant_profile_prov_rule */
	uint8_t  vouch;
	uint8_t  source_byte; /* manifest byte 2 */
	uint8_t  settings[RADIANT_PROFILE_PROV_SETTINGS_BYTES];
};

/*
 * A fold of vouch bits and dev_norm values (12.1.11, ruling R72): the OR of
 * every vouch byte folded, the lowest and highest AVAILABLE dev_norm, and
 * whether an unavailable one was seen. dn_low/dn_high are -128 while no
 * available value has been folded (the close tail's encoding).
 */
struct radiant_profile_prov_hist {
	uint8_t vouch;
	int8_t  dn_low;
	int8_t  dn_high;
	bool    dn_unavailable;
};

/*
 * The session layer's seam (package 7a). Both are called synchronously,
 * from inside the call that caused them, under whatever serialisation the
 * caller holds (apps/common/prov_glue.c: its spinlock), so they must not
 * block, take a lock or run AES/PSA: copy what is needed and act later.
 *   latched()       every boundary latched (not the boot latch), in order;
 *                   checkpoints and state notices are computed from these.
 *   state_changed() after every change to vouch or dev_norm (and every
 *                   settings change or calibration), with the state then:
 *                   an open session folds it into its "since open" (R72).
 */
struct radiant_profile_prov_hooks {
	void (*latched)(const struct radiant_profile_prov_latched *lt, void *user);
	void (*state_changed)(uint64_t at, uint8_t vouch, int8_t dev_norm, void *user);
	void *user;
};

/* R72 bins: changes since the last latched boundary, by the tick interval
 * they happened in. Two are exact whenever at most one boundary is crossed
 * and unlatched with changes on both sides of it. Beyond that two bins
 * merge, and the merged bin is kept until the later interval is latched: the
 * fold can then also hold values from BEFORE the last latched boundary, so
 * radiant_profile_prov_latch_hist() and _statement_hist() are inexact in
 * that case - wider, never narrower (no value since the boundary is lost).
 * 12.1.11 asks for the exact range; the case needs non-bumping dev_norm
 * samples in two or more unlatched intervals, which no simulator here has
 * (their dev_norm is unavailable). Package 6b's G3. */
#define RADIANT_PROFILE_PROV_HIST_BINS 2u

struct radiant_profile_prov {
	/* Constant for the boot. */
	uint8_t  cls;
	uint8_t  tick_shift;
	uint32_t update_period;
	uint8_t  firmware[RADIANT_PROFILE_PROV_FIRMWARE_BYTES];
	uint8_t  sibling[RADIANT_PROFILE_PROV_CHANNEL_BYTES];
	uint8_t  vouch_floor;         /* R107 */
	bool     source_fixed;        /* R107 */

	/* The measurement state (12.1.5, 12.1.8). */
	struct radiant_profile_prov_fields f;
	int8_t   dev_norm;
	int8_t   epoch_ref;           /* dev_norm at the last bump */
	uint16_t epoch;
	uint32_t first_affected;
	uint64_t bump_interval;       /* k of the (B(k), B(k+1)) last bumped */
	bool     bumped;
	bool     cal_this_boot;
	uint64_t cal_tick;            /* tick of a calibration in this boot */
	uint64_t cal_at;              /* ... and its count (R77's window) */
	uint16_t cal_age_boot;

	/* The latch. */
	uint64_t next_n;              /* the next boundary to latch */
	struct radiant_profile_prov_latched last;
	struct radiant_profile_energy mirror; /* the accumulator after the last update */
	bool     sessions_open;       /* latch point 2's input (package 7a) */
	bool     fault;               /* E(X) refused: nothing is signed */

	/* R72 (12.1.11). */
	struct {
		bool     used;
		uint64_t kmax;
		struct radiant_profile_prov_hist h;
	} bins[RADIANT_PROFILE_PROV_HIST_BINS];
	struct radiant_profile_prov_hist stmt; /* since the last statement's tick */
	bool     stmt_valid;

	struct radiant_profile_prov_hooks hooks;
};

/*
 * Boot: the state in `cfg`, epoch 0 with first affected tick 0 and the boot
 * dev_norm as its reference, vouch bit 2 from dev_norm, and the boot latch
 * B(0) (energy 0). `e` is the device's accumulator, copied as the mirror;
 * call this before its first update (and before installing the hook).
 * -EINVAL for a configuration a verifier would reject as malformed (12.1.4,
 * 12.1.5): a class outside 1..3, a source its class does not permit, a
 * reserved vouch bit, a record whose sentinels and statuses disagree, a
 * treadmill whose fixed fields are not fixed, U outside 1 .. 2 s, a vouch
 * floor with a reserved bit or one the boot vouch does not carry (R107).
 */
int radiant_profile_prov_init(struct radiant_profile_prov *p,
			      const struct radiant_profile_prov_cfg *cfg,
			      const struct radiant_profile_energy *e);

void radiant_profile_prov_set_hooks(struct radiant_profile_prov *p,
				    const struct radiant_profile_prov_hooks *hooks);

/*
 * Latch point 1, the energy hook's body: `e` and `u` exactly as
 * radiant_profile_energy_hook_t receives them (before `u` is credited),
 * `now` the count at which the update is processed (>= u->end). Latches
 * every unlatched boundary at or before u->end with E(B(n)) from
 * radiant_profile_energy_at(e, u, B(n)), then copies the accumulator as it
 * will stand after `u` into the mirror. 0, or -EIO when E(B(n)) was refused
 * (the glue is faulted; nothing more is latched).
 */
int radiant_profile_prov_update(struct radiant_profile_prov *p,
				const struct radiant_profile_energy *e,
				const struct radiant_profile_energy_update *u,
				uint64_t now);

/* Latch point 2: a transmit on the serving channel at `now`. Nothing while
 * no session is open (radiant_profile_prov_set_sessions_open()). Like every
 * latch, it walks at most RADIANT_PROFILE_PROV_LATCH_WALK boundaries. */
void radiant_profile_prov_transmit(struct radiant_profile_prov *p, uint64_t now);

/* Latch point 2's input: true from the signing of a session's opening
 * statement until the session ends (a held close is not a session). The
 * session layer (package 7a) sets it. */
void radiant_profile_prov_set_sessions_open(struct radiant_profile_prov *p, bool open);

/*
 * Latch point 3 and the statement manifest: latch every crossed boundary
 * but the last; latch the last too once its covering update has latched it
 * or `now` has reached B(last) + min(U, 1 s); then fill `out` (54 bytes,
 * counters zero: the core writes them) from the last latched boundary and
 * snapshot the R72 fold for the session layer
 * (radiant_profile_prov_statement_hist()).
 * 0; -EAGAIN while the wait runs (`*wait_until`, when not NULL, is the count
 * at which a call will succeed even with no update); -EIO when faulted.
 */
int radiant_profile_prov_manifest(struct radiant_profile_prov *p, uint64_t now,
				  uint8_t out[RADIANT_PROFILE_PROV_MANIFEST_BYTES],
				  uint64_t *wait_until);

/*
 * Latch point 4: a change to the fields `mask` names (12.1.8 point 4, epoch
 * rule 1). A change that changes nothing does nothing. Otherwise every
 * crossed boundary is latched (energy so far), the change applies at once,
 * vouch bit 2 follows dev_norm, and the epoch bumps (once per tick
 * boundary). Returns 1 when something changed, 0 when nothing did, -EINVAL
 * (nothing latched, nothing changed) for a value a verifier would reject as
 * malformed or one that clears a bit of the vouch floor, -EPERM for a
 * source or upstream change when the source is fixed (R107).
 */
int radiant_profile_prov_change(struct radiant_profile_prov *p, uint64_t now,
				const struct radiant_profile_prov_fields *val,
				uint32_t mask);

/*
 * A triggered calibration (epoch rule 2), through the device's own controls
 * or, `over_air`, by an unauthenticated ANT calibration page (12.1.4
 * calibration state bit 5): latch, method and bit 5 set, calibration age
 * restarted in ticks, epoch bumped (once per tick boundary).
 *
 * Ruling R77: within RADIANT_PROFILE_PROV_CAL_REPEAT (10 s) of the last
 * calibration this boot performed, -EALREADY and nothing happens - no latch,
 * no setting, no bump: the device answers the request with that
 * calibration's stored result and performs none. So a nearby radio bumps the
 * epoch through calibration at most once per 10 s. (A request exactly 10 s
 * after is a new calibration.) -EINVAL for method 0 (none) or a reserved one.
 */
int radiant_profile_prov_calibrate(struct radiant_profile_prov *p, uint64_t now,
				   uint8_t method, bool over_air);

/*
 * A dev_norm sample (-128 unavailable). One that bumps the epoch - a change
 * of availability (rule 4), of vouch bit 2 (rule 1), or a move of more than
 * the threshold from the epoch reference (rule 5, in 16 bits) - latches
 * first, as a settings change; one that does not only drifts (R54). -EINVAL
 * on a treadmill (its dev_norm is fixed at -128).
 */
int radiant_profile_prov_dev_norm(struct radiant_profile_prov *p, uint64_t now, int8_t value);

/*
 * A settings change that moves no record field (the power meter's update
 * mode, G1 in package 6b's report): latch every crossed boundary, then bump
 * the epoch, as radiant_profile_prov_change() does when a field moves.
 */
void radiant_profile_prov_settings_event(struct radiant_profile_prov *p, uint64_t now);

/*
 * The close's latch (12.1.8 "Close", 12.1.11), for the session layer: latch
 * every crossed boundary with no wait, then the manifest in effect at `now`
 * (tick = floor(C64 / C64 steps per tick), accumulator E(now) from updates so far,
 * settings, vouch and epoch including every change applied before now;
 * counters zero), the device time C64 mod 2^32 and that accumulator.
 * -EIO when faulted, nothing written.
 */
int radiant_profile_prov_close(struct radiant_profile_prov *p, uint64_t now,
			       uint8_t man[RADIANT_PROFILE_PROV_MANIFEST_BYTES],
			       uint32_t *device_time, uint32_t *acc);

/*
 * R72 (12.1.11): the fold an opening statement starts its "since open"
 * from: the vouch byte and dev_norm of the last statement manifest
 * radiant_profile_prov_manifest() produced, every state change since that
 * manifest's tick boundary (including those before the manifest was taken),
 * and the state now. A session layer reads it when the opening statement's
 * signature completes and folds every later change from state_changed().
 * False (out zeroed) when no manifest has been produced this boot.
 *
 * THE CONTRACT (package 7a): the snapshot belongs to the LAST manifest
 * produced. Read it at the opening statement's job finish, in the same
 * api_lock hold as radiant_sec_prov_job_finish(), before anything can ask
 * for another manifest - including the core's one immediate retry after a
 * failed signature (ruling R83), whose manifest restarts the snapshot. Lock
 * order for a caller of the glue: pw_lock (an application's) -> api_lock ->
 * the glue's spinlock; the worker already holds api_lock when it asks for a
 * manifest, so a session layer never takes pw_lock from there.
 */
bool radiant_profile_prov_statement_hist(const struct radiant_profile_prov *p,
					 struct radiant_profile_prov_hist *out);

/* The fold of every state change since the last latched boundary B(n)
 * (retained up to that boundary's latch instant and beyond), with the
 * state now. */
void radiant_profile_prov_latch_hist(const struct radiant_profile_prov *p,
				     struct radiant_profile_prov_hist *out);

/* The last latched boundary. */
const struct radiant_profile_prov_latched *
radiant_profile_prov_last(const struct radiant_profile_prov *p);

/* The 19-byte settings record in effect at `now` (shell, close). */
void radiant_profile_prov_settings_now(const struct radiant_profile_prov *p, uint64_t now,
				       uint8_t out[RADIANT_PROFILE_PROV_SETTINGS_BYTES]);

/*
 * E(x) in joules (or cm) mod 2^32 through the latch's own arithmetic:
 * every update processed, plus `pending` (the update a hook has in hand)
 * when not NULL, counted for the part at or before x. `e` NULL reads the
 * mirror. -ERANGE as radiant_profile_energy_at(), except that a
 * accumulator that has credited nothing reads 0 for any earlier instant.
 */
int radiant_profile_prov_energy_at(const struct radiant_profile_prov *p,
				   const struct radiant_profile_energy *e,
				   const struct radiant_profile_energy_update *pending,
				   uint64_t x, uint32_t *joules);

/* Encode the 19-byte record a verifier would decode from these values;
 * the module's own encoder, public for tests and the shell. */
void radiant_profile_prov_encode_settings(const struct radiant_profile_prov_fields *f,
					  uint16_t cal_age, int8_t dev_norm,
					  int8_t epoch_ref, uint16_t epoch,
					  uint32_t first_affected,
					  uint8_t out[RADIANT_PROFILE_PROV_SETTINGS_BYTES]);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_PROVENANCE_H_ */
