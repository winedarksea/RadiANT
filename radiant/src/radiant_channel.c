/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_channel.c - the per-channel state machine, its configuration, and the
 * slot clock.
 *
 * Provenance: clean-room. Written from docs/sdk-ant-contract.md and
 * <radiant/radiant_ant.h> (the per-function semantics, the ordering constraints and
 * the permitted error codes), from the free ANT Message Protocol and Usage
 * Rev 5.1 (D00000652) for the channel-status byte layout and the 32768 Hz
 * period unit, and from this bench's own measurements in
 * docs/ant-radio-link.md and docs/evidence/spike-b-results.md - specifically the
 * master's one-period open-to-first-transmission delay, the 249,696.4 us slot
 * period and the acknowledged-exchange turnarounds that set the period floor.
 * Nothing here derives from sdk-ant, from libant.a, from disassembly of any
 * binary, from rtl_433's expression, or from any ANT+ device
 * profile document. See docs/decisions.md#adr-0002.
 *
 * This file includes no Zephyr header, nothing from the application, and no
 * HAL entry point, on purpose. Its gate is
 *
 *   arm-zephyr-eabi-gcc -c -std=c11 -Wall -Wextra -Werror \
 *       -I radiant/include -I radiant/tests -fsyntax-only \
 *       radiant/src/radiant_channel.c
 *
 * so a compile error here is never confused with a Zephyr or a board problem,
 * and the module can be exercised by a host-side tool with nothing but a C
 * compiler.
 *
 * Three rules this file is written to:
 * 1. Every refusal returns the exact wire byte (radiant_ant_err_t is a uint8_t sent
 *    to the host unchanged; tools/ant_conformance.py byte-diffs it). A bad
 *    channel NUMBER is INVALID_MESSAGE, a bad parameter VALUE is
 *    INVALID_PARAMETER_PROVIDED, and the range check runs first and
 *    separately so the two paths never collide.
 * 2. No HAL calls (not radiant_radio_now(), not radiant_radio_abort()) - time
 *    arrives as an argument, so the state machine is a pure function and
 *    can't arm a window radiant_sched.c wanted to merge with another
 *    channel's.
 * 3. An operation id is the only link between a channel and the radio. The
 *    HAL guarantees a cancelled operation's terminal event still arrives, so
 *    "an event for an operation nobody owns" is normal; every consumer looks
 *    the op up first and counts the miss.
 */

#include <string.h>

#include <radiant/radiant_channel.h>

/* C11 rather than Zephyr's BUILD_ASSERT, because this file includes no Zephyr
 * header. */

/* The count is the serial protocol's ceiling: the burst header carries the
 * channel in the low five bits of the channel byte. A build that raised it
 * would produce bursts addressed to the wrong channel and nothing else would
 * complain. */
_Static_assert(RADIANT_CHANNEL_COUNT <= 32u,
	       "more channels than the burst header's five bits can address");
_Static_assert(RADIANT_CHANNEL_COUNT >= 1u, "a stack with no channels");

/* The state fits in the uint8_t the per-channel record stores it in. */
_Static_assert(RADIANT_CH_STATE_COUNT <= 255, "state enum outgrew its uint8_t");

/* ---------------------------------------------------------------------------
 * Per-channel record: flat, statically sized, 32 of them, budgeted at ~72 B
 * each (2.3 KB total) so a 32-channel dongle stays a small RAM cost; the
 * _Static_assert below enforces the budget.
 *
 * Field order is by descending alignment so the record packs without holes -
 * at 32 copies, four bytes of padding is 128 bytes of RAM.
 * ---------------------------------------------------------------------------
 */

/* flags */
#define CHF_ID_SET               0x01u /* radiant_channel_id_set() has been called */
#define CHF_ACQUIRED             0x02u /* the acquired ID below is valid */
#define CHF_CLOSING_FROM_TRACKING 0x04u /* what CLOSING is closing from */
/* Bits 7:3: periods radiant_channel_catch_up() stepped over since the last
 * slot heard (skip_get()/skip_set()). In flags, not a byte of its own,
 * because struct chan sits at exactly its 72 B budget. Saturates at 31, far
 * past where the guard's ceiling clamps it anyway. */
#define CHF_SKIP_SHIFT           3u
#define CHF_SKIP_MASK            0xF8u
#define CHF_SKIP_MAX             31u

struct chan {
	/* The next instant this channel wants the radio, as a t_sync (the
	 * moment the last bit of the on-air address hits the antenna, per
	 * radiant_radio_hal.h). 64 bits is load-bearing: the mock's clock starts
	 * one second below 2^32 us, so a uint32_t here fails inside the first
	 * virtual second of the first test. */
	radiant_time_t t_next;

	/* When the current search began. The deadline is derived from this and
	 * the two timeout bytes rather than stored, so a host that extends a
	 * timeout mid-search gets the extension and not a restart. */
	radiant_time_t t_search_start;

	/* When radiant_channel_search_note_denied() last credited this channel,
	 * 0 for never. Bounds each credit by the wall clock since the previous
	 * one, so denials arriving faster than the credit can't run the deadline
	 * away from the clock. */
	radiant_time_t t_last_denied;

	/* The radio operation currently attributed to this channel, or 0. */
	uint32_t op;

	/* Total those credits have pushed the current search back. Capped at
	 * the search's own budget, so a search that is denied every chunk still
	 * gives up - after at most twice its timeout. 32 bits: the largest
	 * budget is 2 x 254 x 2.5 s, 1.27e9 us, and 64 would break the 72 B
	 * budget below. */
	uint32_t search_credit;

	uint16_t period;            /* 32768 Hz counts */
	uint16_t waveform;
	uint16_t device_number;     /* as configured; 0 is the slave wildcard */
	uint16_t acq_device_number; /* as acquired, wildcards resolved */

	/* Exponential average of |t_sync - predicted| over clean consecutive
	 * slots, in SIXTEENTHS of a microsecond (see radiant_channel_guard_us()).
	 * Sixteenths because the quantity is typically ~9 of them, and at
	 * whole-microsecond resolution a 1/8-weight EWMA can't represent 9 vs
	 * 10. 16 x 4095 us is ten times the widest guard there is. */
	uint16_t resid_q4_us;

	/* The master's announced clock accuracy in ppm, or 0 if none. Two
	 * bytes rather than the three-bit wire code, because the core must not
	 * carry a profile's vocabulary (src/profiles/ owns the ladder). Fits
	 * inside existing padding, so the 72 B budget is unmoved. */
	uint16_t clk_ppm;

	uint8_t state;              /* enum radiant_channel_state */
	uint8_t type;
	uint8_t network;
	uint8_t ext_assign;
	uint8_t device_type;
	uint8_t trans_type;
	uint8_t acq_device_type;
	uint8_t acq_trans_type;
	uint8_t rf_freq;
	uint8_t crc_mode;
	uint8_t tx_power_level;
	uint8_t tx_power_custom;
	uint8_t search_timeout;     /* 2.5 s ticks, high priority */
	uint8_t lp_search_timeout;  /* 2.5 s ticks, low priority */
	uint8_t search_priority;
	uint8_t prox_threshold;
	uint8_t prox_custom;
	uint8_t sharing_cycles;
	uint8_t hop[3];
	uint8_t sdu_mask_config;
	uint8_t miss_count;
	/* Consecutive slots lost to an arbitrated backend lending the radio to
	 * another stack. Weighted like miss_count in the guard, cleared
	 * wherever it's cleared, but kept separate so a denial never counts
	 * towards RX_FAIL_GO_TO_SEARCH. Always zero on a backend that owns the
	 * radio outright. */
	uint8_t denied_count;
	/* Clean consecutive slots the estimator above has seen since reset.
	 * Saturates; only the comparison against RADIANT_CHANNEL_GUARD_LOCK_SLOTS
	 * matters. Zero means "no evidence" -> widest guard. */
	uint8_t lock_slots;
	uint8_t flags;
};

_Static_assert(sizeof(struct chan) <= 72u,
	       "per-channel record exceeded the 72 B budget; 32 of these are "
	       "the whole reason a 32-channel stack fits");

static struct chan channels[RADIANT_CHANNEL_COUNT];

#if defined(CONFIG_RADIANT_MASTER_STANDBY)
/* A master's slot divisor: it transmits in one of every N slots. 0 and 1 are
 * every slot. Beside the record, which sits at its budget. */
static uint8_t slot_every[RADIANT_CHANNEL_COUNT];
#endif

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
#include <radiant/radiant_fast_offset.h>

_Static_assert(RADIANT_CHANNEL_COUNT <= 32u, "fo_on is one 32-bit mask");
_Static_assert(RADIANT_FAST_OFFSET_SLOTS <= 32u, "fo_cand is one 32-bit mask");

/* The fast-beacon offset (radiant_fast_offset.h), beside the record for the
 * same reason as slot_every. t_next always stays on the exact grid; the offset
 * is added where the slot is handed out (radiant_channel_next_slot()), so it
 * can never accumulate.
 *
 * fo_cand: the slot indexes (bit k = index k of the 30-slot cycle) that the
 * slot at t_next can be. A master knows its own: exactly one bit. A slave
 * starts with all 30 and narrows them from the gaps between frames it hears;
 * it applies offsets only once one bit is left and fo_proof is set (locked).
 *
 * fo_proof: a slave's only, a byte each because a thread that opens one channel
 * may be interrupted by a frame on another: a gap that a plain grid does not
 * have has been among those that narrowed fo_cand. Two offsets of the pattern
 * can be alike, and the gap between them is then the one of a master that sends
 * no offsets: such gaps alone can leave one candidate, but not prove it.
 *
 * fo_n: a slave's steps from the last frame it heard to t_next (0 = none). */
#define FO_ALL      ((1u << RADIANT_FAST_OFFSET_SLOTS) - 1u)
/* A locked slave whose frame lands further than this from where the pattern
 * puts it has the wrong place in the pattern: it starts again. The guard
 * floor (RADIANT_CHANNEL_GUARD_MIN_US): a frame further out than that is one
 * the window was not meant to need. fo_slip_us() adds the clock drift that
 * periods with no fresh sync can build up, and only that: the window itself
 * cannot be the limit, since every frame heard lands inside it, and a wrong
 * place would then never be noticed. */
#define FO_SLIP_US  100u
/* How close a gap must be to the one a candidate predicts to keep it:
 * receive jitter, plus the clock's drift per step since the last frame. */
#define FO_TOL_US   50u
#define FO_TOL_STEP_US 2u

static uint32_t fo_on;
static bool fo_proof[RADIANT_CHANNEL_COUNT];
static uint32_t fo_cand[RADIANT_CHANNEL_COUNT];
static uint8_t fo_n[RADIANT_CHANNEL_COUNT];
#endif

/* Raised by radiant_sched.c at init from caps.min_arm_lead_us. The protocol floor
 * is the default and is also the minimum a caller can set. */
static uint16_t period_floor = RADIANT_CHANNEL_PERIOD_MIN_COUNTS;

/* The same shape, for the tracked-window guard: raised at init by whoever holds
 * the backend capabilities, never lowered below the core's own minimum. */
static uint16_t guard_floor = RADIANT_CHANNEL_GUARD_MIN_US;

static uint32_t stale_ops;
static uint32_t search_timeouts;

/* ---------------------------------------------------------------------------
 * Small helpers
 * ---------------------------------------------------------------------------
 */

static bool ch_valid(uint8_t channel)
{
	return channel < RADIANT_CHANNEL_COUNT;
}

static struct chan *ch_at(uint8_t channel)
{
	return &channels[channel];
}

static bool state_on_air(uint8_t state)
{
	return state == RADIANT_CH_STATE_SEARCHING ||
	       state == RADIANT_CH_STATE_TRACKING ||
	       state == RADIANT_CH_STATE_CLOSING;
}

static bool state_assigned(uint8_t state)
{
	return state != RADIANT_CH_STATE_UNASSIGNED;
}

static radiant_time_t period_us(const struct chan *c)
{
	return radiant_channel_counts_to_us(c->period);
}

/* How far t_next moves per slot: one period, or a thinned master's N of them.
 * N times the period in whole microseconds, not the conversion of N times the
 * counts: the kept slots must be slots of the every-slot grid. */
static radiant_time_t step_us(const struct chan *c)
{
#if defined(CONFIG_RADIANT_MASTER_STANDBY)
	uint8_t every = slot_every[c - channels];

	if (every > 1u) {
		return period_us(c) * (radiant_time_t)every;
	}
#endif
	return period_us(c);
}

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
static uint32_t every_of(const struct chan *c)
{
	uint8_t every = slot_every[c - channels];

	return (every > 1u) ? every : 1u;
}

static bool fo_enabled(const struct chan *c)
{
	return (fo_on & (1u << (uint32_t)(c - channels))) != 0u;
}

static bool fo_is_master(const struct chan *c)
{
	return (c->type & RADIANT_CH_TYPE_MASTER_BIT) != 0u;
}

/* Rotate a candidate mask by k slots of the cycle (the index moves k on). */
static uint32_t fo_rot(uint32_t m, uint32_t k)
{
	k %= RADIANT_FAST_OFFSET_SLOTS;
	if (k == 0u) {
		return m;
	}
	return ((m << k) | (m >> (RADIANT_FAST_OFFSET_SLOTS - k))) & FO_ALL;
}

/* A master knows its place by itself; a slave needs the proof too. */
static bool fo_locked(const struct chan *c)
{
	uint32_t m = fo_cand[c - channels];

	return m != 0u && (m & (m - 1u)) == 0u &&
	       (fo_is_master(c) || fo_proof[c - channels]);
}

/* A slave that knows nothing of its place. */
static void fo_forget(uint8_t i)
{
	fo_cand[i] = FO_ALL;
	fo_proof[i] = false;
}

static uint8_t fo_idx(const struct chan *c)
{
	return (uint8_t)__builtin_ctz(fo_cand[c - channels]);
}

/* The offset of cycle index `idx` on this channel. A thinned master sends none:
 * its slots are its standby beacon. */
static uint32_t fo_off_at(const struct chan *c, uint32_t idx)
{
	bool acq = !fo_is_master(c) && (c->flags & CHF_ACQUIRED) != 0u;

	if (every_of(c) > 1u) {
		return 0u;
	}
	return radiant_fast_offset_us(acq ? c->acq_device_number : c->device_number,
				      acq ? c->acq_trans_type : c->trans_type,
				      (uint8_t)(idx % RADIANT_FAST_OFFSET_SLOTS));
}

/* The offset of the slot at t_next: 0 unless enabled and the place is known. */
static radiant_time_t fo_now_off(const struct chan *c)
{
	if (!fo_enabled(c) || !fo_locked(c)) {
		return 0u;
	}
	return (radiant_time_t)fo_off_at(c, fo_idx(c));
}

/* t_next moved `steps` steps of step_us() on. */
static void fo_step(const struct chan *c, uint32_t steps)
{
	uint8_t i = (uint8_t)(c - channels);

	fo_cand[i] = fo_rot(fo_cand[i], (steps % RADIANT_FAST_OFFSET_SLOTS) * every_of(c));
	if (fo_n[i] != 0u) {
		fo_n[i] = (uint8_t)((fo_n[i] + steps > 255u) ? 255u : fo_n[i] + steps);
	}
}

/* Fresh state: a master's slot at t_next is index 0, a slave knows nothing. */
static void fo_reset(const struct chan *c)
{
	uint8_t i = (uint8_t)(c - channels);

	fo_forget(i);
	if (fo_is_master(c)) {
		fo_cand[i] = 1u;
	}
	fo_n[i] = 0u;
}

/* A slave not yet locked heard a frame at t_sync, fo_n steps after the last
 * one, while t_next is that last frame's instant plus those steps: the gap
 * left over is off(now) - off(then). Keep the candidates that predict it; with
 * none left, start again from this frame. Returns true when locked. */
static bool fo_narrow(struct chan *c, radiant_time_t t_sync)
{
	uint8_t i = (uint8_t)(c - channels);
	uint32_t n = fo_n[i];
	int64_t d = (int64_t)(t_sync - c->t_next);
	uint32_t keep = 0u;
	uint32_t tol;
	uint32_t k;

	if (n == 0u || n >= RADIANT_FAST_OFFSET_SLOTS) {
		fo_forget(i);
		return false;
	}
	tol = FO_TOL_US + FO_TOL_STEP_US * n;
	for (k = 0u; k < RADIANT_FAST_OFFSET_SLOTS; k++) {
		int64_t pred;
		int64_t err;

		if ((fo_cand[i] & (1u << k)) == 0u) {
			continue;
		}
		pred = (int64_t)fo_off_at(c, k) -
		       (int64_t)fo_off_at(c, (k + RADIANT_FAST_OFFSET_SLOTS - n) %
						     RADIANT_FAST_OFFSET_SLOTS);
		err = d - pred;
		if (err <= (int64_t)tol && err >= -(int64_t)tol) {
			keep |= 1u << k;
		}
	}
	if (keep == 0u) {
		fo_forget(i);
		return false;
	}
	fo_cand[i] = keep;
	if (d > (int64_t)tol || d < -(int64_t)tol) {
		fo_proof[i] = true;
	}
	return fo_locked(c);
}
#else
static inline radiant_time_t fo_now_off(const struct chan *c)
{
	(void)c;
	return 0u;
}
#endif

/* ---------------------------------------------------------------------------
 * The window-guard estimator. Integer only: this code runs inside the radio
 * event path, and a soft-float multiply there would cost more than the
 * window it's trying to save.
 * ---------------------------------------------------------------------------
 */

/* Weight of a new sample in the running average, as a right shift. 1/8 gives
 * roughly eight slots of memory - two seconds at the ANT+ period, long enough
 * to average and short enough to follow a master's clock drifting with
 * temperature. */
#define GUARD_EWMA_SHIFT 3u

/* The most the sixteenths field can hold, in whole microseconds - a property
 * of storage, stated separately from the protocol ceiling below. */
#define GUARD_RESID_FIELD_MAX_US (65535u / 16u)

/* GUARD_MAX is sixteen worst-case periods, written as arithmetic so an
 * announced clock can re-derive it: 8 is RADIANT_CHANNEL_RX_FAIL_TO_SEARCH,
 * the other factor of two is margin. */
#define GUARD_CEIL_PERIODS \
	(RADIANT_CHANNEL_GUARD_MAX_US / RADIANT_CHANNEL_DRIFT_WORST_US)

_Static_assert(RADIANT_CHANNEL_GUARD_MAX_US ==
		       GUARD_CEIL_PERIODS * RADIANT_CHANNEL_DRIFT_WORST_US,
	       "GUARD_MAX is no longer a whole number of worst-case periods, so "
	       "an announced clock accuracy can no longer re-derive it");
_Static_assert(GUARD_CEIL_PERIODS >= 2u * RADIANT_CHANNEL_RX_FAIL_TO_SEARCH,
	       "the ceiling no longer covers every period a channel may "
	       "extrapolate before it gives up");

/* One period's worst-case disagreement between this master's clock and ours,
 * in microseconds. RADIANT_CHANNEL_DRIFT_WORST_US at every period up to 8192
 * counts; longer periods (a receiver at a half or a quarter of a heart-rate
 * strap's rate, a 0.5 Hz sensor) drift in proportion. An announcement can only
 * widen the result: ANT's own +/-50 ppm is a floor, because a claimed 20 ppm is
 * a claim and the 50 is a budget. */
static uint32_t drift_worst_us(const struct chan *c)
{
	uint32_t us;
	uint32_t ppm = c->clk_ppm;

	if (ppm < RADIANT_CHANNEL_CLOCK_PPM_ANT) {
		ppm = RADIANT_CHANNEL_CLOCK_PPM_ANT;
	}

	/* Relative accuracy: theirs plus ours. The receiver's own end of the
	 * budget does not improve because the master admitted to a bad clock.
	 * Rounded up: this is a bound. 32 bits hold it: at most 2 s at 1050 ppm. */
	ppm += RADIANT_CHANNEL_CLOCK_PPM_ANT;
	us = ((uint32_t)period_us(c) * ppm + 999999u) / 1000000u;

	return (us > RADIANT_CHANNEL_DRIFT_WORST_US) ? us : RADIANT_CHANNEL_DRIFT_WORST_US;
}

static uint32_t skip_get(const struct chan *c)
{
	return ((uint32_t)c->flags & CHF_SKIP_MASK) >> CHF_SKIP_SHIFT;
}

/* Periods the slot clock was extrapolated since the last frame heard. */
static uint32_t unsynced_periods(const struct chan *c)
{
	return (uint32_t)c->miss_count + (uint32_t)c->denied_count + skip_get(c);
}

/* The widest this channel's guard may get: RADIANT_CHANNEL_GUARD_MAX_US, or
 * the same arithmetic at a worse drift per period. With an announced clock that
 * is all GUARD_CEIL_PERIODS at once. With a long period alone it is twice the
 * drift since the last frame heard, up to the same limit: a channel that loses
 * nothing keeps the ordinary window. Also bounded by a
 * quarter period, since a window reaching into the neighbouring slot would
 * stop being a window - not binding today, but guards against a future
 * ladder entry or period floor change quietly turning a receive window into
 * a continuous scan. */
static uint32_t guard_ceiling_us(const struct chan *c)
{
	uint32_t drift = drift_worst_us(c);
	uint32_t periods = GUARD_CEIL_PERIODS;
	uint64_t ceiling;

	if (drift <= RADIANT_CHANNEL_DRIFT_WORST_US) {
		return RADIANT_CHANNEL_GUARD_MAX_US;
	}

	if (c->clk_ppm == 0u) {
		periods = 2u * (unsynced_periods(c) + 1u);
		if (periods > GUARD_CEIL_PERIODS) {
			periods = GUARD_CEIL_PERIODS;
		}
	}
	ceiling = (uint64_t)drift * periods;
	if (ceiling > (period_us(c) / 4u)) {
		ceiling = period_us(c) / 4u;
	}
	if (ceiling < (uint64_t)RADIANT_CHANNEL_GUARD_MAX_US) {
		ceiling = RADIANT_CHANNEL_GUARD_MAX_US;
	}
	return (uint32_t)ceiling;
}

static void guard_reset(struct chan *c)
{
	c->resid_q4_us = 0u;
	c->lock_slots = 0u;
}

static void skip_set(struct chan *c, uint32_t n)
{
	if (n > CHF_SKIP_MAX) {
		n = CHF_SKIP_MAX;
	}
	c->flags = (uint8_t)(((uint32_t)c->flags & ~CHF_SKIP_MASK) |
			     (n << CHF_SKIP_SHIFT));
}

/* Fold one measured residual into the average. `err_us` is
 * |t_sync - predicted| for a slot whose PREVIOUS slot was also heard - slots
 * after a miss are excluded because their residual covers two or more
 * periods of drift and would measure the miss, not the master's clock.
 *
 * The first sample is taken whole rather than ramped up from zero, since
 * ramping would underestimate for the first several slots (the direction
 * that loses packets); the lock counter withholds the result until there are
 * enough samples to mean anything. */
static void guard_observe(struct chan *c, radiant_time_t err_us)
{
	/* The clamp is the channel's own ceiling, not the compiled-in one: once
	 * a master announces a bad clock (e.g. an RC-clocked node with a
	 * hundreds-of-microseconds residual), clamping at the compiled-in value
	 * would just measure the clamp. With nothing announced the ceiling IS
	 * RADIANT_CHANNEL_GUARD_MAX_US, so this stays the same clamp as before. */
	uint32_t cap = guard_ceiling_us(c);
	uint32_t sample;

	if (cap > GUARD_RESID_FIELD_MAX_US) {
		cap = GUARD_RESID_FIELD_MAX_US;
	}
	sample = (err_us > (radiant_time_t)cap) ? (cap * 16u)
						: (uint32_t)(err_us * 16u);

	if (c->lock_slots == 0u) {
		c->resid_q4_us = (uint16_t)sample;
	} else {
		uint32_t avg = c->resid_q4_us;

		avg -= (avg >> GUARD_EWMA_SHIFT);
		avg += (sample >> GUARD_EWMA_SHIFT);
		c->resid_q4_us = (uint16_t)((avg > (cap * 16u)) ? (cap * 16u)
								: avg);
	}

	if (c->lock_slots < 255u) {
		c->lock_slots++;
	}
}

/* Reset one channel's configuration to its power-on defaults. Called from
 * init, assign and unassign. Assign resetting the config matters: a channel
 * reassigned to a different type must not inherit the last session's channel
 * ID, or a host that opens without setting one would silently track the
 * previous sensor instead of getting RADIANT_CH_ERR_ID_NOT_SET. */
static void chan_defaults(struct chan *c)
{
	memset(c, 0, sizeof(*c));
#if defined(CONFIG_RADIANT_MASTER_STANDBY)
	slot_every[c - channels] = 0u;
#endif
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	fo_on &= ~(1u << (uint32_t)(c - channels));
	fo_proof[c - channels] = false;
	fo_cand[c - channels] = 0u;
	fo_n[c - channels] = 0u;
#endif

	c->state = RADIANT_CH_STATE_UNASSIGNED;
	c->t_next = RADIANT_TIME_NEVER;
	c->t_search_start = RADIANT_TIME_NEVER;

	/* 8182 counts, the ANT+ 4.005 Hz default, measured as a 249,696.4 us
	 * mean over 744 intervals. NOT 8192 - see radiant_channel.h. A default
	 * 305 us/slot off from what real sensors transmit at would let a
	 * channel opened without a period walk out of the master's window in
	 * under a minute, looking like a receiver bug. */
	c->period = RADIANT_CHANNEL_PERIOD_ANT_PLUS;

	/* 66, ANT's power-on default, deliberately NOT the ANT+ frequency (57):
	 * a host that forgot to set the frequency would half-work on the ANT+
	 * band, which is harder to diagnose than finding nothing at all. */
	c->rf_freq = 66u;

	c->crc_mode = RADIANT_CH_CRC_MODE_DEFAULT;

	/* Level 3 is 0 dBm, the middle of the range and what the bench link
	 * was characterised at. */
	c->tx_power_level = 3u;

	c->search_timeout = RADIANT_CHANNEL_SEARCH_TIMEOUT_DEFAULT;
	c->lp_search_timeout = RADIANT_CHANNEL_LP_SEARCH_TIMEOUT_DEFAULT;
	c->waveform = RADIANT_CH_SEARCH_WAVEFORM_DEFAULT;
	c->sdu_mask_config = RADIANT_CH_SDU_MASK_OFF;
}

/* Leave the air. The single place a channel stops being open, so
 * CHANNEL_CLOSED has exactly one origin - a host library that reopens on it
 * hangs if missed and double-closes if duplicated, both invisible in a build
 * log. */
static void chan_finish_close(uint8_t channel, struct chan *c)
{
	c->state = RADIANT_CH_STATE_ASSIGNED;
	c->op = 0u;
	c->t_next = RADIANT_TIME_NEVER;
	c->t_search_start = RADIANT_TIME_NEVER;
	c->miss_count = 0u;
	c->denied_count = 0u;
	skip_set(c, 0u);
	c->flags &= (uint8_t)~(CHF_ACQUIRED | CHF_CLOSING_FROM_TRACKING);

	radiant_channel_event_out(channel, RADIANT_CH_EVENT_CHANNEL_CLOSED);
}

/* Begin leaving the air. Completes immediately when no radio operation is
 * bound, or parks in CLOSING when one is - the terminal event the HAL
 * promises will still arrive finishes the job. */
static void chan_begin_close(uint8_t channel, struct chan *c)
{
	if (c->state == RADIANT_CH_STATE_TRACKING) {
		c->flags |= CHF_CLOSING_FROM_TRACKING;
	} else {
		c->flags &= (uint8_t)~CHF_CLOSING_FROM_TRACKING;
	}

	if (c->op != 0u) {
		c->state = RADIANT_CH_STATE_CLOSING;
		return;
	}

	chan_finish_close(channel, c);
}

/* The absolute instant a searching channel gives up, or RADIANT_TIME_NEVER.
 *
 * Low priority runs first and hands over to high priority when it expires
 * (Rev 5.1 section 9.5.2.15), so the budget is the sum either way round; HP=0
 * leaves an LP-only search.
 * Either byte set to 255 makes the whole search infinite. Both zero makes the
 * deadline the instant the search began, so the next tick closes the channel -
 * better than a channel that sits in SEARCHING forever with both timeouts
 * off. */
/*
 * MESG_ASSIGN_CHANNEL's extended-assignment "always search" bit, named in
 * protocol/ant_wire.yaml as RADIANT_WIRE_EXT_PARAM_ALWAYS_SEARCH. This file is below
 * the wire layer and does not include radiant_wire.h, so the value is restated here
 * the same way radiant_api.c restates it as API_EXT_ASSIGN_BACKGROUND_SCAN -
 * the byte reaches both of them through radiant_channel_assign() unchanged.
 */
#define CH_EXT_ASSIGN_BACKGROUND_SCAN 0x01u

/* High priority plus low priority, from the bytes as they stand now. */
static radiant_time_t search_budget_us(const struct chan *c)
{
	return radiant_channel_search_ticks_to_us(c->search_timeout) +
	       radiant_channel_search_ticks_to_us(c->lp_search_timeout);
}

static radiant_time_t search_deadline(const struct chan *c)
{
	radiant_time_t budget;

	if (c->t_search_start == RADIANT_TIME_NEVER) {
		return RADIANT_TIME_NEVER;
	}

	/*
	 * A BACKGROUND SCAN HAS NO DEADLINE, WHATEVER THE TIMEOUT BYTES SAY.
	 *
	 * RADIANT_WIRE_EXT_PARAM_ALWAYS_SEARCH means the channel is a discovery channel
	 * the host intends to leave open indefinitely. Nothing ever acquires on
	 * it (see api_search_acquired()'s scan-mode branch), so the ordinary
	 * search-timeout machinery - a deadline meant to stop hunting for one
	 * absent device - does not apply.
	 *
	 * Without this: a scan channel opened with default timeouts stops dead
	 * at exactly 25 s (RX_SEARCH_TIMEOUT, then closes), and
	 * radiant_search_n_searching() reads 0 from then on - a discovery
	 * channel that permanently stops discovering, looking like a dongle
	 * that "stops finding sensors after a while".
	 */
	if ((c->ext_assign & CH_EXT_ASSIGN_BACKGROUND_SCAN) != 0u) {
		return RADIANT_TIME_NEVER;
	}

	if (c->search_timeout == RADIANT_CHANNEL_SEARCH_INFINITE ||
	    c->lp_search_timeout == RADIANT_CHANNEL_SEARCH_INFINITE) {
		return RADIANT_TIME_NEVER;
	}

	budget = search_budget_us(c);

	return c->t_search_start + budget;
}

/* ---------------------------------------------------------------------------
 * Module lifecycle
 * ---------------------------------------------------------------------------
 */

void radiant_channel_init(void)
{
	uint8_t i;

	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		chan_defaults(&channels[i]);
	}

	period_floor = RADIANT_CHANNEL_PERIOD_MIN_COUNTS;
	/* Back to the core's own minimum, not whatever the last backend raised
	 * it to: radiant_ant_init() calls this before the radio is enabled and sets
	 * the floor from caps afterwards. */
	guard_floor = RADIANT_CHANNEL_GUARD_MIN_US;
	stale_ops = 0u;
	search_timeouts = 0u;
}

void radiant_channel_reset_all(void)
{
	uint8_t i;

	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		struct chan *c = &channels[i];

		/* Raise CHANNEL_CLOSED for anything on air, including a channel
		 * already in CLOSING - a reset must not swallow an event the
		 * host is owed. The bridge discards these for a short window
		 * afterwards (a real stick emits nothing between reset and the
		 * startup message); that's the bridge's call, not this one's. */
		if (state_on_air(c->state)) {
			radiant_channel_event_out(i, RADIANT_CH_EVENT_CHANNEL_CLOSED);
		}

		chan_defaults(c);
	}

	/* Operations still in flight are orphaned rather than waited on: this
	 * module cannot abort one. radiant_sched.c calls radiant_radio_abort()
	 * before this and feeds the terminal event in afterwards, where it
	 * lands on no binding and is counted stale, like any other late event. */
}

void radiant_channel_period_floor_set(uint16_t counts)
{
	if (counts > RADIANT_CHANNEL_PERIOD_MIN_COUNTS) {
		period_floor = counts;
	} else {
		period_floor = RADIANT_CHANNEL_PERIOD_MIN_COUNTS;
	}
}

/* ---------------------------------------------------------------------------
 * Lifecycle
 * ---------------------------------------------------------------------------
 */

radiant_channel_err_t radiant_channel_assign(uint8_t channel, uint8_t type,
				     uint8_t network, uint8_t ext_assign)
{
	struct chan *c;

	if (!ch_valid(channel)) {
		return RADIANT_CH_ERR_INVALID_MESSAGE;
	}

	c = ch_at(channel);
	if (state_assigned(c->state)) {
		return RADIANT_CH_ERR_WRONG_STATE;
	}

	if (network >= RADIANT_CHANNEL_NETWORK_COUNT) {
		return RADIANT_CH_ERR_INVALID_NETWORK;
	}

	/* `type` is not refused, deliberately: radiant_ant_channel_assign()'s
	 * permitted return set has no code for a bad type (INVALID_MESSAGE is
	 * already used by the channel number), so refusing here would put an
	 * out-of-contract byte on the wire. Its low nibble is dropped, once,
	 * here (security review 2026-11-22, Hardening): the status byte never
	 * reported it, and with it kept the adapter's readers disagreed - those
	 * that masked read 0x41 as SLAVE_RX_ONLY, those that compared raw let
	 * it acknowledge. Bits 7:4 are carried as given, reported back in the
	 * status byte, and only bit 4 and the two exact values 0x40/0x50 are
	 * interpreted. */
	chan_defaults(c);
	c->state = RADIANT_CH_STATE_ASSIGNED;
	c->type = (uint8_t)(type & RADIANT_CH_STATUS_TYPE_MASK);
	c->network = network;
	c->ext_assign = ext_assign;

	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_unassign(uint8_t channel)
{
	struct chan *c;

	if (!ch_valid(channel)) {
		return RADIANT_CH_ERR_INVALID_MESSAGE;
	}

	c = ch_at(channel);

	/* Refuses a channel that is open OR closing rather than closing it on
	 * the caller's behalf: silently closing first would swallow the
	 * CHANNEL_CLOSED event the host is waiting for. Same reason
	 * radiant_channel_status_get() keeps reporting SEARCHING/TRACKING until
	 * the close completes. */
	if (c->state != RADIANT_CH_STATE_ASSIGNED) {
		return RADIANT_CH_ERR_WRONG_STATE;
	}

	chan_defaults(c);

	return RADIANT_CH_OK;
}

/* 0 in an image that chooses the phase of every master itself: about 300 B less code. */
#ifndef RADIANT_CHANNEL_PLACE_MASTERS
#define RADIANT_CHANNEL_PLACE_MASTERS (RADIANT_CHANNEL_COUNT > 1)
#endif

#if RADIANT_CHANNEL_PLACE_MASTERS
/* The places in the new master's period that place_master() compares. */
#define PLACE_STEPS       64u
/* Masters whose slots come closer than half of this somewhere in every cycle, 8 ms
 * in counts, have no phase that keeps them apart: their periods drift through each
 * other, or are too short. */
#define PLACE_GRID_COUNTS 262u

/* t_next of a master that is on the air. The radio's interrupt moves it on, and a
 * 64-bit read is two on our processors. */
static radiant_time_t t_next_whole(const struct chan *c)
{
	const volatile radiant_time_t *p = &c->t_next;
	radiant_time_t t;

	do {
		t = *p;
	} while (t != *p);
	return t;
}

/*
 * How long after `t` master c should send its first slot, to be as far as it can
 * from the slots of our other open masters. 0 with none to keep clear of.
 *
 * All masters run from one clock. Two of one period, or of periods with a common
 * divisor, keep the phase they start with for as long as both are open. A few
 * milliseconds apart, the later one's transmit takes the reply window of the
 * earlier one, or is refused itself, in every slot of the session (ADR 0024,
 * amendment 2026-12-26).
 */
static radiant_time_t place_master(const struct chan *c, radiant_time_t t)
{
	const uint32_t step = (uint32_t)period_us(c) / PLACE_STEPS;
	/* The least distance to any other master's slot, in 16 us. */
	uint16_t gap[PLACE_STEPS];
	uint32_t best = 0u;

	memset(gap, 0xFF, sizeof(gap));
	for (uint8_t i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		const struct chan *o = &channels[i];
		radiant_time_t tn;
		uint32_t a = c->period;
		uint32_t g = o->period;
		uint32_t d;

		if (o == c || o->state != RADIANT_CH_STATE_TRACKING ||
		    (o->type & RADIANT_CH_TYPE_MASTER_BIT) == 0u) {
			continue;
		}
		while (a != 0u) {
			const uint32_t r = g % a;

			g = a;
			a = r;
		}
		if (g < PLACE_GRID_COUNTS) {
			continue;
		}
		g = (uint32_t)radiant_channel_counts_to_us(g);
		tn = t_next_whole(o);
		d = (t >= tn) ? (uint32_t)(t - tn) % g : g - (uint32_t)(tn - t) % g;
		for (uint32_t k = 0u; k < PLACE_STEPS; k++) {
			uint32_t m;

			d %= g;
			m = ((d < g - d) ? d : g - d) / 16u;
			if (m < gap[k]) {
				gap[k] = (uint16_t)m;
			}
			d += step;
		}
	}
	for (uint32_t k = 1u; k < PLACE_STEPS; k++) {
		if (gap[k] > gap[best]) {
			best = k;
		}
	}
	return (radiant_time_t)best * step;
}
#endif

radiant_channel_err_t radiant_channel_open(uint8_t channel, uint16_t offset,
				   radiant_time_t now)
{
	struct chan *c;
	radiant_time_t start;

	if (!ch_valid(channel)) {
		return RADIANT_CH_ERR_INVALID_MESSAGE;
	}

	c = ch_at(channel);
	if (c->state != RADIANT_CH_STATE_ASSIGNED) {
		return RADIANT_CH_ERR_WRONG_STATE;
	}
	if ((c->flags & CHF_ID_SET) == 0u) {
		return RADIANT_CH_ERR_ID_NOT_SET;
	}

	start = now + radiant_channel_counts_to_us(offset);

	if ((c->type & RADIANT_CH_TYPE_MASTER_BIT) != 0u) {
		/* A MASTER'S FIRST TRANSMISSION IS ONE FULL CHANNEL PERIOD
		 * AFTER THIS CALL, NOT ZERO. Measured 8/8 runs: MESG_OPEN_CHANNEL
		 * to first EVENT_TX was consistently ~250-266 ms
		 * (docs/ant-radio-link.md, "Master open-time"); whether it's a
		 * collision probe or slot alignment isn't observable from the
		 * air, so this reproduces the behaviour without claiming the
		 * mechanism.
		 *
		 * `offset` is added ON TOP of the period, not in place of it -
		 * a phase adjustment to the slot the channel would have taken
		 * anyway, which is also the only reading under which offset
		 * does what it's for (phasing one master's slot from another's). */
		c->t_next = start + period_us(c);
#if RADIANT_CHANNEL_PLACE_MASTERS
		/* No phase asked for: the clearest one within a second period. */
		if (offset == 0u) {
			c->t_next += place_master(c, c->t_next);
		}
#endif
		c->state = RADIANT_CH_STATE_TRACKING;
		c->t_search_start = RADIANT_TIME_NEVER;
	} else {
		/* A slave enters search with its first window at `start`, no
		 * period wait: it has nothing to align to yet. */
		c->t_next = start;
		c->state = RADIANT_CH_STATE_SEARCHING;
		c->t_search_start = start;
		c->search_credit = 0u;
	}

	c->miss_count = 0u;
	c->denied_count = 0u;
	skip_set(c, 0u);
	c->flags &= (uint8_t)~(CHF_ACQUIRED | CHF_CLOSING_FROM_TRACKING);
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	fo_reset(c);
#endif

	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_close(uint8_t channel, radiant_time_t now)
{
	struct chan *c;

	(void)now; /* Closing is not scheduled: the channel stops wanting the
		    * radio immediately, and any in-flight operation ends via
		    * the terminal event, not the clock. Parameter kept for
		    * signature symmetry with the other lifecycle calls. */

	if (!ch_valid(channel)) {
		return RADIANT_CH_ERR_INVALID_MESSAGE;
	}

	c = ch_at(channel);

	/* A second close on a CLOSING channel is WRONG_STATE, not a second
	 * event: the host is owed exactly one CHANNEL_CLOSED. */
	if (c->state != RADIANT_CH_STATE_SEARCHING &&
	    c->state != RADIANT_CH_STATE_TRACKING) {
		return RADIANT_CH_ERR_WRONG_STATE;
	}

	chan_begin_close(channel, c);

	return RADIANT_CH_OK;
}

/* ---------------------------------------------------------------------------
 * Configuration
 * ---------------------------------------------------------------------------
 */

/* The precondition shared by everything that retunes the radio: assigned, and
 * not on air. Retuning underneath a live host session is worse than refusing,
 * and every retail stick refuses. */
static radiant_channel_err_t require_assigned_closed(uint8_t channel,
						 struct chan **out)
{
	struct chan *c;

	if (!ch_valid(channel)) {
		return RADIANT_CH_ERR_INVALID_MESSAGE;
	}

	c = ch_at(channel);
	if (c->state != RADIANT_CH_STATE_ASSIGNED) {
		return RADIANT_CH_ERR_WRONG_STATE;
	}

	*out = c;
	return RADIANT_CH_OK;
}

/* The weaker precondition, for settings that change no radio parameter: the
 * channel must exist, but it may be on air. */
static radiant_channel_err_t require_assigned(uint8_t channel, struct chan **out)
{
	struct chan *c;

	if (!ch_valid(channel)) {
		return RADIANT_CH_ERR_INVALID_MESSAGE;
	}

	c = ch_at(channel);
	if (!state_assigned(c->state)) {
		return RADIANT_CH_ERR_WRONG_STATE;
	}

	*out = c;
	return RADIANT_CH_OK;
}

/* Readback preconditions are weaker still: a getter answers for any channel in
 * range, including an unassigned one, because "unassigned" is an answer. */
static radiant_channel_err_t require_range(uint8_t channel, struct chan **out)
{
	if (!ch_valid(channel)) {
		return RADIANT_CH_ERR_INVALID_MESSAGE;
	}

	*out = ch_at(channel);
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_id_set(uint8_t channel, uint16_t device_number,
				     uint8_t device_type, uint8_t trans_type)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned_closed(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}

	c->device_number = device_number;
	c->device_type = device_type;
	c->trans_type = trans_type;
	c->flags |= CHF_ID_SET;
	/* A new configured ID invalidates anything a previous session
	 * acquired; the two must never be readable at the same time. */
	c->flags &= (uint8_t)~CHF_ACQUIRED;

	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_id_get(uint8_t channel,
				     struct radiant_channel_id *out)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	if ((c->flags & CHF_ACQUIRED) != 0u) {
		out->device_number = c->acq_device_number;
		out->device_type = c->acq_device_type;
		out->trans_type = c->acq_trans_type;
	} else {
		out->device_number = c->device_number;
		out->device_type = c->device_type;
		out->trans_type = c->trans_type;
	}

	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_period_set(uint8_t channel, uint16_t period)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned_closed(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}

	/* The floor is a schedulability bound, not a taste: an acknowledged
	 * exchange costs ~1.55 ms each way, so a period below ~8 ms cannot
	 * contain one slot's traffic. Accepting it would promise a schedule
	 * the radio can never keep. */
	if (period < period_floor) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	c->period = period;

	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_period_get(uint8_t channel, uint16_t *out)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	*out = c->period;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_rf_freq_set(uint8_t channel, uint8_t freq)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned_closed(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (freq > RADIANT_RF_INDEX_MAX) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	c->rf_freq = freq;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_rf_freq_get(uint8_t channel, uint8_t *out)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	*out = c->rf_freq;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_tx_power_set(uint8_t channel, uint8_t level,
					   uint8_t custom)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}

	/* Bit 7 means `custom` names a raw register value, so there's nothing to
	 * range-check. With the bit clear, 0..5 are -20..+8 dBm; level 5 is
	 * accepted even where hardware can't reach +8 - radiant_sched.c carries
	 * power verbatim to the backend, which rounds to its nearest setting
	 * (radiant_radio_hal.h's struct radiant_tx_power contract), not a
	 * clamp against caps.tx_power_max_dbm. */
	if ((level & 0x80u) == 0u && level > 5u) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	c->tx_power_level = level;
	c->tx_power_custom = custom;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_tx_power_get(uint8_t channel, uint8_t *level,
					   uint8_t *custom)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (level == NULL || custom == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	*level = c->tx_power_level;
	*custom = c->tx_power_custom;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_search_timeout_set(uint8_t channel,
						 uint8_t timeout)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}

	/* Every value 0..255 is meaningful: 0 disables this priority's search,
	 * 255 makes it infinite, and everything between is 2.5 s per count.
	 * There is nothing to reject, which is why the contract lists no
	 * INVALID_PARAMETER_PROVIDED for this call. */
	c->search_timeout = timeout;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_lp_search_timeout_set(uint8_t channel,
						    uint8_t timeout)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}

	c->lp_search_timeout = timeout;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_lp_search_timeout_get(uint8_t channel,
						    uint8_t *out)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	*out = c->lp_search_timeout;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_crc_mode_set(uint8_t channel, uint8_t mode)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned_closed(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}

	/* The supported set is exactly {default}. Silently keeping the default
	 * for anything else would let the host believe it configured something
	 * it didn't, with the failure showing up as corruption, not refusal. */
	if (mode != RADIANT_CH_CRC_MODE_DEFAULT) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	c->crc_mode = mode;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_crc_mode_get(uint8_t channel, uint8_t *out)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	*out = c->crc_mode;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_freq_hop_table_set(uint8_t channel, uint8_t freq0,
						 uint8_t freq1, uint8_t freq2)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned_closed(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (freq0 > RADIANT_RF_INDEX_MAX || freq1 > RADIANT_RF_INDEX_MAX ||
	    freq2 > RADIANT_RF_INDEX_MAX) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	c->hop[0] = freq0;
	c->hop[1] = freq1;
	c->hop[2] = freq2;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_freq_hop_table_get(uint8_t channel,
						 uint8_t out[3])
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	out[0] = c->hop[0];
	out[1] = c->hop[1];
	out[2] = c->hop[2];
	return RADIANT_CH_OK;
}

/* ---------------------------------------------------------------------------
 * Search configuration
 * ---------------------------------------------------------------------------
 */

radiant_channel_err_t radiant_channel_search_waveform_set(uint8_t channel,
						  uint16_t waveform)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}

	/* The value is stored and never acted on - see the header. Refusing
	 * anything but the two values sdk-ant names keeps that an honest
	 * contract rather than a silent one. */
	if (waveform != (uint16_t)RADIANT_CH_SEARCH_WAVEFORM_DEFAULT &&
	    waveform != (uint16_t)RADIANT_CH_SEARCH_WAVEFORM_FAST) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	c->waveform = waveform;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_search_waveform_get(uint8_t channel,
						  uint16_t *out)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	*out = c->waveform;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_prox_search_set(uint8_t channel,
					      uint8_t threshold, uint8_t custom,
					      bool rssi_capable)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (threshold > RADIANT_CH_PROX_THRESHOLD_MAX &&
	    threshold != RADIANT_CH_PROX_THRESHOLD_CUSTOM) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}
	if (threshold == RADIANT_CH_PROX_THRESHOLD_CUSTOM &&
	    (custom == 0u || custom > RADIANT_CH_PROX_CUSTOM_MAX)) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}
	/* Never advertise a filter that does not run (docs/gotchas.md): the
	 * gate reads the RSSI of each search frame, and a backend that has
	 * none would fail every frame closed, i.e. never acquire. */
	if (threshold != 0u && !rssi_capable) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	c->prox_threshold = threshold;
	if (threshold == RADIANT_CH_PROX_THRESHOLD_CUSTOM) {
		c->prox_custom = custom;
	}
	return RADIANT_CH_OK;
}

/*
 * The proximity bins as dBm. Bin n accepts a frame heard at or above
 * prox_bin_dbm[n - 1]; bin 1 is the closest (strongest), bin 10 the farthest.
 *
 * Provenance: Nordic's public S212 SoftDevice API documentation,
 * PROXIMITY_THRESHOLD_1..10 in ant_parameters.h, which gives each bin as an
 * APPROXIMATE level "on nRF51". The ANT Message Protocol and Usage Rev 5.1,
 * section 6.4, publishes no table and says the bins do not map to distances.
 * So these are a radio's approximate levels, not a calibrated distance, and
 * the bridge's default bin is set from bench data (TODO.md, B4).
 */
static const int8_t prox_bin_dbm[RADIANT_CH_PROX_THRESHOLD_MAX] = {
	-44, -48, -52, -56, -60, -64, -68, -72, -76, -80,
};

radiant_channel_err_t radiant_channel_prox_min_rssi(uint8_t channel, int8_t *dbm)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (dbm == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	if (c->prox_threshold == 0u) {
		*dbm = 0;
	} else if (c->prox_threshold == RADIANT_CH_PROX_THRESHOLD_CUSTOM) {
		/* [inferred] The custom byte is a positive magnitude: 60 is
		 * -60 dBm. Nordic's API names the byte "custom minimum RSSI
		 * threshold" and publishes no encoding; the setter refuses 0
		 * and anything past 127, so this never overflows. */
		*dbm = (int8_t)(-(int)c->prox_custom);
	} else {
		*dbm = prox_bin_dbm[c->prox_threshold - 1u];
	}
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_prox_search_get(uint8_t channel,
					      uint8_t *threshold,
					      uint8_t *custom)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (threshold == NULL || custom == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	*threshold = c->prox_threshold;
	*custom = c->prox_custom;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_search_priority_set(uint8_t channel,
						  uint8_t priority)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}

	/* Any non-zero value is high priority. The contract documents 0 and 1
	 * and lists no INVALID_PARAMETER_PROVIDED, so a 2 is normalised rather
	 * than refused with a code this call is not allowed to return. */
	c->search_priority = (priority != 0u) ? 1u : 0u;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_search_priority_get(uint8_t channel,
						  uint8_t *out)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	*out = c->search_priority;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_sharing_cycles_set(uint8_t channel,
						 uint8_t cycles)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_assigned(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}

	c->sharing_cycles = cycles;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_sharing_cycles_get(uint8_t channel, uint8_t *out)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	*out = c->sharing_cycles;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_sdu_mask_config_set(uint8_t channel,
						  uint8_t mask_config)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}

	c->sdu_mask_config = mask_config;
	return RADIANT_CH_OK;
}

radiant_channel_err_t radiant_channel_sdu_mask_config_get(uint8_t channel,
						  uint8_t *out)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	*out = c->sdu_mask_config;
	return RADIANT_CH_OK;
}

/* ---------------------------------------------------------------------------
 * Status
 * ---------------------------------------------------------------------------
 */

/* The low two bits of the status byte. CLOSING reports what it is closing
 * from, because the host has not yet been told the channel closed and a status
 * byte that says ASSIGNED would invite an unassign that radiant_channel_unassign()
 * then refuses. */
static uint8_t status_state_bits(const struct chan *c)
{
	switch (c->state) {
	case RADIANT_CH_STATE_UNASSIGNED:
		return RADIANT_CH_STATUS_UNASSIGNED;
	case RADIANT_CH_STATE_ASSIGNED:
		return RADIANT_CH_STATUS_ASSIGNED;
	case RADIANT_CH_STATE_SEARCHING:
		return RADIANT_CH_STATUS_SEARCHING;
	case RADIANT_CH_STATE_TRACKING:
		return RADIANT_CH_STATUS_TRACKING;
	case RADIANT_CH_STATE_CLOSING:
		return ((c->flags & CHF_CLOSING_FROM_TRACKING) != 0u)
			       ? RADIANT_CH_STATUS_TRACKING
			       : RADIANT_CH_STATUS_SEARCHING;
	default:
		return RADIANT_CH_STATUS_UNASSIGNED;
	}
}

radiant_channel_err_t radiant_channel_status_get(uint8_t channel, uint8_t *out)
{
	struct chan *c = NULL;
	radiant_channel_err_t err = require_range(channel, &c);
	uint8_t status;

	if (err != RADIANT_CH_OK) {
		return err;
	}
	if (out == NULL) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}

	/* Rev 5.1 section 9.5.7.1: state in bits 1:0, network in bits 3:2,
	 * channel type in bits 7:4. Type values already sit in the top nibble
	 * so they're masked across, not shifted. The network field is two bits,
	 * so networks 4..7 read as network mod 4 (the mask does that). */
	status = (uint8_t)(c->type & RADIANT_CH_STATUS_TYPE_MASK);
	status |= (uint8_t)(((uint8_t)(c->network << RADIANT_CH_STATUS_NETWORK_SHIFT)) &
			    RADIANT_CH_STATUS_NETWORK_MASK);
	status |= (uint8_t)(status_state_bits(c) & RADIANT_CH_STATUS_STATE_MASK);

	*out = status;
	return RADIANT_CH_OK;
}

enum radiant_channel_state radiant_channel_state_get(uint8_t channel)
{
	if (!ch_valid(channel)) {
		return RADIANT_CH_STATE_UNASSIGNED;
	}

	return (enum radiant_channel_state)channels[channel].state;
}

bool radiant_channel_is_master(uint8_t channel)
{
	const struct chan *c;

	if (!ch_valid(channel)) {
		return false;
	}

	c = &channels[channel];
	if (!state_assigned(c->state)) {
		return false;
	}

	return (c->type & RADIANT_CH_TYPE_MASTER_BIT) != 0u;
}

bool radiant_channel_is_open(uint8_t channel)
{
	if (!ch_valid(channel)) {
		return false;
	}

	return state_on_air(channels[channel].state);
}

uint8_t radiant_channel_type_get(uint8_t channel)
{
	return ch_valid(channel) ? channels[channel].type : 0u;
}

uint8_t radiant_channel_ext_assign_get(uint8_t channel)
{
	return ch_valid(channel) ? channels[channel].ext_assign : 0u;
}

radiant_channel_err_t radiant_channel_ext_assign_set(uint8_t channel,
						     uint8_t ext_assign)
{
	struct chan *c;

	if (!ch_valid(channel)) {
		return RADIANT_CH_ERR_INVALID_MESSAGE;
	}

	c = ch_at(channel);

	/* The same test radiant_channel_unassign() uses: open and closing
	 * channels are refused, so the search already started from the old
	 * byte never sees it change underneath it. */
	if (c->state != RADIANT_CH_STATE_ASSIGNED) {
		return RADIANT_CH_ERR_WRONG_STATE;
	}

	c->ext_assign = ext_assign;

	return RADIANT_CH_OK;
}

uint8_t radiant_channel_network_get(uint8_t channel)
{
	return ch_valid(channel) ? channels[channel].network : 0u;
}

/* ---------------------------------------------------------------------------
 * The scheduler seam
 * ---------------------------------------------------------------------------
 */

radiant_time_t radiant_channel_next_slot(uint8_t channel)
{
	const struct chan *c;

	if (!ch_valid(channel)) {
		return RADIANT_TIME_NEVER;
	}

	c = &channels[channel];

	/* A CLOSING channel returns RADIANT_TIME_NEVER even though its clock
	 * still holds a time: it has stopped wanting the radio, and arming one
	 * more window for it would produce a second in-flight operation. */
	if (c->state != RADIANT_CH_STATE_SEARCHING &&
	    c->state != RADIANT_CH_STATE_TRACKING) {
		return RADIANT_TIME_NEVER;
	}
	if (c->t_next == RADIANT_TIME_NEVER) {
		return RADIANT_TIME_NEVER;
	}

	/* The grid slot plus its fast-beacon offset, if any: added here, never
	 * folded into t_next. */
	return c->t_next + fo_now_off(c);
}

#if defined(CONFIG_RADIANT_MASTER_STANDBY)
radiant_time_t radiant_channel_slot_step_us(uint8_t channel)
{
	return ch_valid(channel) ? step_us(&channels[channel]) : 0u;
}

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
/* A new divisor of a thinned master: the slot due goes out, and the one
 * `every` slots after it is the first of those it keeps, so that one is index 0
 * of the cycle. With 30 the slot due is index 0 too. A smaller divisor leads a
 * master back to the slots it kept before (apps/equipment, eq_glue.c), and its
 * 4 Hz listeners must find them without an offset when it sends every slot
 * again. A slot already staged at its old offset still goes out there; the
 * grid does not move with it. */
static void fo_thin(uint8_t channel, uint8_t every, uint8_t old)
{
	if (every > 1u && every != old) {
		fo_cand[channel] = fo_rot(1u, RADIANT_FAST_OFFSET_SLOTS -
						      every % RADIANT_FAST_OFFSET_SLOTS);
	}
}
#endif

radiant_channel_err_t radiant_channel_slot_every_set(uint8_t channel, uint8_t every,
						     radiant_time_t earliest,
						     bool *moved)
{
	struct chan *c;
	radiant_time_t p;
	uint8_t old;

	*moved = false;
	if (!ch_valid(channel)) {
		return RADIANT_CH_ERR_INVALID_MESSAGE;
	}
	if (every == 0u) {
		return RADIANT_CH_ERR_INVALID_PARAM;
	}
	c = &channels[channel];
	if (!state_assigned(c->state) ||
	    (c->type & RADIANT_CH_TYPE_MASTER_BIT) == 0u) {
		return RADIANT_CH_ERR_WRONG_STATE;
	}

	old = slot_every[channel];
	slot_every[channel] = every;
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	fo_thin(channel, every, old);
#endif

	/* Thinning needs nothing more: the slot already due goes out and the
	 * next one is N later. Going faster pulls the due slot back to the first
	 * one of the same grid that can still be armed. */
	if (every >= old || c->state != RADIANT_CH_STATE_TRACKING ||
	    c->t_next == RADIANT_TIME_NEVER) {
		return RADIANT_CH_OK;
	}
	p = period_us(c);
	if (c->t_next >= earliest + p) {
		radiant_time_t back = (c->t_next - earliest) / p;

		c->t_next -= back * p;
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
		/* The index moves back with it, so the kept slot is index 0 again
		 * when the grid reaches it. */
		fo_cand[channel] = fo_rot(fo_cand[channel],
					  RADIANT_FAST_OFFSET_SLOTS -
						  (uint32_t)(back % RADIANT_FAST_OFFSET_SLOTS));
		fo_thin(channel, every, old);
#endif
		*moved = true;
	}
	return RADIANT_CH_OK;
}
#endif

static uint32_t guard_core_us(uint8_t channel)
{
	const struct chan *c;
	uint32_t guard;
	uint32_t floor_us;
	uint32_t drift;

	/* Every early return here is the channel's CEILING, not the floor,
	 * because each means "no evidence": an out-of-range channel, one not
	 * tracking, or one whose estimator hasn't locked all get the widest
	 * window (RADIANT_CHANNEL_GUARD_MAX_US, or more for an announced
	 * clock). The unlocked case matters most: an RC-clocked master can be
	 * outside the old ceiling on its very first extrapolated slot, so
	 * waiting for lock would wait for a lock that can never happen. */
	if (!ch_valid(channel)) {
		return RADIANT_CHANNEL_GUARD_MAX_US;
	}

	c = &channels[channel];
	if (c->state != RADIANT_CH_STATE_TRACKING ||
	    c->lock_slots < RADIANT_CHANNEL_GUARD_LOCK_SLOTS) {
		return guard_ceiling_us(c);
	}

	/* Sixteenths back to microseconds. The multiply is done first so the
	 * safety factor is applied at the estimator's resolution rather than to
	 * an already-rounded number. */
	guard = ((uint32_t)c->resid_q4_us * RADIANT_CHANNEL_GUARD_K) / 16u;

	/*
	 * THE FLOOR IS APPLIED BEFORE THE MISS TERM, NOT AFTER - the ordering is
	 * the safety argument. The guard must cover the period being received
	 * plus every period extrapolated since the last fresh sync (N misses =
	 * N+1 periods of disagreement). Applying the floor first and adding the
	 * miss term after gets that right; clamping afterwards instead
	 * (max(floor, k*avg + N*drift)) reads almost the same but is quietly
	 * weaker - with a well-behaved master the miss term can disappear
	 * inside the floor, and by seven misses the window covers only 175 us
	 * of a 200 us worst case, with no error code to show for it.
	 */
	drift = drift_worst_us(c);

	/* The floor covers the period being RECEIVED, so an announced clock
	 * raises it (at 500 ppm / 2 s heartbeat, one period alone is 1.1 ms).
	 * With nothing announced it changes nothing up to a 1 s period, where
	 * drift reaches the 100 us floor. */
	floor_us = guard_floor;
	if (floor_us < drift) {
		floor_us = drift;
	}
	if (guard < floor_us) {
		guard = floor_us;
	}
	/* TWO COUNTERS, ONE WEIGHT: a period extrapolated with no fresh sync is
	 * unmeasured disagreement whether we chose not to listen or weren't
	 * given the air, so a denial is charged at the same rate as a miss. The
	 * sum is bounded - RX_FAIL_TO_SEARCH (8) and DENY_TO_SEARCH (16) each
	 * promote to SEARCHING before their term can exceed the ceiling - and
	 * the clamp below covers any interleaving of the two.
	 *
	 * A THIRD, SAME WEIGHT: periods radiant_channel_catch_up() stepped
	 * over during an inbound burst were extrapolated with no fresh sync
	 * too - the master was there, but nothing measured where. Unlike the
	 * other two it is never evidence for SEARCHING; the clamp bounds it. */
	guard += unsynced_periods(c) * drift;

	if (guard > guard_ceiling_us(c)) {
		guard = guard_ceiling_us(c);
	}
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	/* radiant_channel_guard_us() has its own window after two misses here. */
	if (fo_enabled(c)) {
		return guard;
	}
#endif
	/* TWO MISSES IN A ROW MAY BE A MASTER THAT MOVED, which no drift term
	 * covers: a heart-rate strap (#11625) sends each frame that follows a
	 * watch's request 92 us early, four or five in a row, every 10.8 s. The
	 * third slot is up to 372 us out by then. So the one window after two
	 * misses reaches GUARD_MAX further on each side. One, because most misses
	 * are ordinary loss, and not after a third denial: another stack that
	 * refuses the longer window each time must not hold the channel here. */
	if (c->miss_count == 2u && c->denied_count <= 2u) {
		guard += RADIANT_CHANNEL_GUARD_MAX_US;
	}
	return guard;
}

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
radiant_channel_err_t radiant_channel_fast_offset_set(uint8_t channel, bool on)
{
	struct chan *c;
	uint32_t bit;

	if (!ch_valid(channel)) {
		return RADIANT_CH_ERR_INVALID_MESSAGE;
	}
	c = &channels[channel];
	if (!state_assigned(c->state)) {
		return RADIANT_CH_ERR_WRONG_STATE;
	}
	bit = 1u << channel;
	if (!on) {
		fo_on &= ~bit;
		return RADIANT_CH_OK;
	}
	if ((fo_on & bit) != 0u) {
		return RADIANT_CH_OK;
	}
	fo_on |= bit;
	/* A master's slot at t_next becomes index 0 if it had none (opened
	 * before this); a slave finds its place from the next two frames. */
	if (!fo_is_master(c)) {
		fo_forget(channel);
		fo_n[channel] = 0u;
	} else if (!fo_locked(c)) {
		fo_cand[channel] = 1u;
	}
	return RADIANT_CH_OK;
}
#endif

radiant_time_t radiant_channel_grid_slot(uint8_t channel)
{
	radiant_time_t t = radiant_channel_next_slot(channel);

	return (t == RADIANT_TIME_NEVER) ? t : channels[channel].t_next;
}

radiant_time_t radiant_channel_slot_after(uint8_t channel, uint32_t n)
{
	const struct chan *c;
	radiant_time_t t = radiant_channel_next_slot(channel);
	radiant_time_t step;

	if (t == RADIANT_TIME_NEVER || n == 0u) {
		return t;
	}
	c = &channels[channel];
	step = step_us(c);
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	if (fo_enabled(c) && fo_locked(c)) {
		uint32_t idx = (fo_idx(c) + (n % RADIANT_FAST_OFFSET_SLOTS) * every_of(c)) %
			       RADIANT_FAST_OFFSET_SLOTS;

		return c->t_next + (radiant_time_t)n * step + (radiant_time_t)fo_off_at(c, idx);
	}
#endif
	return t + (radiant_time_t)n * step;
}

uint32_t radiant_channel_guard_us(uint8_t channel)
{
	uint32_t guard = guard_core_us(channel);

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	/* A slave on an enabled channel that has not found its master's place
	 * in the pattern expects each frame on the last one's instant plus a
	 * step, and the frame can land anywhere within the largest offset of
	 * that on either side.
	 *
	 * On a channel that has found it, two misses in a row may be the sign of a
	 * wrong place (the master went to standby and back within 8 slots), and
	 * only a frame that is heard shows it (fo_on_slot()). So the one window
	 * after them reaches every place that frame can have. One, and not each
	 * window until a frame comes: far more often the master or the channel was
	 * busy, and beside Bluetooth a window 2 ms longer is refused more often.
	 * For the same reason none once a window of this run was denied. A wrong
	 * place gives two misses again within a cycle or two. */
	if (ch_valid(channel)) {
		const struct chan *c = &channels[channel];

		if (fo_enabled(c) && !fo_is_master(c) &&
		    c->state == RADIANT_CH_STATE_TRACKING &&
		    (!fo_locked(c) || (c->miss_count == 2u && c->denied_count == 0u))) {
			guard += RADIANT_FAST_OFFSET_MAX_US;
		}
	}
#endif
	return guard;
}

void radiant_channel_clock_accuracy_set(uint8_t channel, uint16_t ppm)
{
	if (!ch_valid(channel)) {
		return;
	}

	/* Clamped, not refused: an announcement worse than the clamp is either
	 * a typo or hostile, and the widest window this core builds is the
	 * safe answer either way - it costs receive current, never packets. */
	channels[channel].clk_ppm = (ppm > RADIANT_CHANNEL_CLOCK_PPM_MAX)
					    ? (uint16_t)RADIANT_CHANNEL_CLOCK_PPM_MAX
					    : ppm;
}

uint16_t radiant_channel_clock_accuracy_get(uint8_t channel)
{
	if (!ch_valid(channel)) {
		return 0u;
	}
	return channels[channel].clk_ppm;
}

void radiant_channel_guard_floor_set(uint16_t us)
{
	if (us < RADIANT_CHANNEL_GUARD_MIN_US) {
		return;
	}
	guard_floor = (us > RADIANT_CHANNEL_GUARD_MAX_US)
			      ? (uint16_t)RADIANT_CHANNEL_GUARD_MAX_US
			      : us;
}

uint16_t radiant_channel_residual_us(uint8_t channel)
{
	const struct chan *c;

	if (!ch_valid(channel)) {
		return 0u;
	}

	c = &channels[channel];
	if (c->lock_slots < RADIANT_CHANNEL_GUARD_LOCK_SLOTS) {
		return 0u;
	}
	return (uint16_t)(c->resid_q4_us / 16u);
}

radiant_time_t radiant_channel_search_deadline(uint8_t channel)
{
	const struct chan *c;

	if (!ch_valid(channel)) {
		return RADIANT_TIME_NEVER;
	}

	c = &channels[channel];
	if (c->state != RADIANT_CH_STATE_SEARCHING) {
		return RADIANT_TIME_NEVER;
	}

	return search_deadline(c);
}

void radiant_channel_search_note_denied(radiant_time_t now, uint32_t window_us)
{
	uint8_t i;

	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		struct chan *c = &channels[i];
		radiant_time_t credit = (radiant_time_t)window_us;
		radiant_time_t budget;

		if (c->state != RADIANT_CH_STATE_SEARCHING ||
		    c->t_search_start == RADIANT_TIME_NEVER) {
			continue;
		}
		/* An arbiter re-places a refused chunk at its own lead, tens of
		 * ms, and can refuse it again: a fixed credit per denial then
		 * outruns the clock and the search never times out. */
		if (now >= c->t_last_denied && now - c->t_last_denied < credit) {
			credit = now - c->t_last_denied;
		}
		c->t_last_denied = now;
		/* Capping each credit at the clock only stops the deadline
		 * outrunning time; denials back to back still move it exactly
		 * as fast as time does, forever. Bound the total too. */
		budget = search_budget_us(c);
		if (c->search_credit >= budget) {
			continue;
		}
		if (budget - c->search_credit < credit) {
			credit = budget - c->search_credit;
		}
		c->search_credit += (uint32_t)credit;
		c->t_search_start += credit;
	}
}

radiant_time_t radiant_channel_earliest_slot(uint8_t *channel_out)
{
	radiant_time_t best = RADIANT_TIME_NEVER;
	uint8_t best_ch = 0u;
	bool found = false;
	uint8_t i;

	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		radiant_time_t t = radiant_channel_next_slot(i);

		if (t == RADIANT_TIME_NEVER) {
			continue;
		}
		if (!found || t < best) {
			best = t;
			best_ch = i;
			found = true;
		}
	}

	if (found && channel_out != NULL) {
		*channel_out = best_ch;
	}

	return found ? best : RADIANT_TIME_NEVER;
}

void radiant_channel_bind_op(uint8_t channel, uint32_t op)
{
	if (!ch_valid(channel)) {
		return;
	}

	channels[channel].op = op;
}

int radiant_channel_op_owner(uint32_t op)
{
	uint8_t i;

	/* op 0 is not an operation - radiant_radio_tx()/rx() only ever hand out
	 * non-zero ids - so it must never match the cleared binding of an idle
	 * channel. */
	if (op == 0u) {
		return -1;
	}

	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		if (channels[i].op == op) {
			return (int)i;
		}
	}

	return -1;
}

/*
 * A frame went out or came in at t_sync: t_next moves on by whole steps, past the
 * slot nearest to it. Returns the number of steps.
 *
 * A MASTER OWNS ITS GRID, so its t_next is where it was before the transmit, not the
 * instant the transmit reports. A backend can report a constant microsecond or two off
 * the instant it was asked for (nRF), and a slot of the fast-beacon pattern is late on
 * purpose: taken as the new origin, either adds up slot after slot.
 *
 * One step as a rule. More when a transfer's packet 0 went out some slots ahead, none
 * when t_next was already moved past this frame's slot. A loop, not a divide: some of our
 * processors have none, and no transmit is asked for more than API_XFER_SLIP_MAX steps
 * ahead (radiant_ant.c).
 */
static uint32_t step_past(struct chan *c, radiant_time_t t_sync)
{
	const uint32_t step = (uint32_t)step_us(c);
	uint32_t n = 0u;

	/* 32 bits, signed: the two are never 35 minutes apart. */
	while ((int32_t)((uint32_t)t_sync + step / 2u - (uint32_t)c->t_next) >= 0) {
		c->t_next += step;
		n++;
	}
	return n;
}

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
/* How far a locked slave's frame may land from its predicted instant and
 * still be its place in the pattern: FO_SLIP_US, plus the drift the guard
 * charges for each period extrapolated since the last frame heard (missed,
 * denied or stepped over). A frame after a run of misses is late or early by
 * that drift, not lost in the pattern. */
static radiant_time_t fo_slip_us(const struct chan *c)
{
	uint32_t n = (uint32_t)c->miss_count + (uint32_t)c->denied_count + skip_get(c);

	return (radiant_time_t)FO_SLIP_US + (radiant_time_t)n * drift_worst_us(c);
}

/* radiant_channel_on_slot() on a channel with the fast-beacon offset. */
static void fo_on_slot(struct chan *c, radiant_time_t t_sync)
{
	uint8_t i = (uint8_t)(c - channels);
	radiant_time_t step = step_us(c);
	bool clean = c->miss_count == 0u && c->denied_count == 0u && skip_get(c) == 0u &&
		     c->t_next != RADIANT_TIME_NEVER;

	if (fo_is_master(c)) {
		fo_step(c, step_past(c, t_sync));
	} else if (fo_locked(c)) {
		radiant_time_t off = (radiant_time_t)fo_off_at(c, fo_idx(c));
		radiant_time_t want = c->t_next + off;
		radiant_time_t r = (t_sync > want) ? (t_sync - want) : (want - t_sync);

		if (r > fo_slip_us(c)) {
			/* Not where the pattern puts it: the wrong place in the
			 * pattern (or a master that stopped sending offsets). Start
			 * again from this frame, on its raw instant. */
			fo_forget(i);
			c->t_next = t_sync + step;
		} else {
			if (clean) {
				guard_observe(c, r);
			}
			c->t_next = t_sync - off + step;
		}
		fo_step(c, 1u);
	} else {
		/* Still finding its place: the gap is the pattern, not the clock,
		 * so the estimator is not fed. */
		if (fo_narrow(c, t_sync)) {
			c->t_next = t_sync - (radiant_time_t)fo_off_at(c, fo_idx(c)) + step;
		} else {
			c->t_next = t_sync + step;
		}
		fo_step(c, 1u);
	}
	fo_n[i] = 1u;
	c->miss_count = 0u;
	c->denied_count = 0u;
	skip_set(c, 0u);
}
#endif

void radiant_channel_on_slot(uint8_t channel, radiant_time_t t_sync)
{
	struct chan *c;

	if (!ch_valid(channel)) {
		return;
	}

	c = &channels[channel];
	if (c->state != RADIANT_CH_STATE_TRACKING) {
		return;
	}

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	if (fo_enabled(c)) {
		fo_on_slot(c, t_sync);
		return;
	}
#endif

	/*
	 * The residual, measured before the re-anchor throws away the
	 * prediction it's measured against - the only place a fresh sync and
	 * its predicted instant both exist.
	 *
	 * Only on a slot whose predecessor was heard (miss_count == 0): after a
	 * miss the prediction is extrapolated extra periods, so the difference
	 * would measure link loss rather than the master's clock.
	 *
	 * A denial extrapolates the prediction identically, so it gates the
	 * estimator identically - the residual here is our own extrapolation
	 * error either way, and after a run of denials it sums over all of
	 * them. Feeding that into an 8-slot EWMA would pin the window wide for
	 * ~two seconds after a busy patch in another stack, on a link behaving
	 * perfectly.
	 */
	if (c->miss_count == 0u && c->denied_count == 0u && skip_get(c) == 0u) {
		const int32_t resid = (int32_t)(t_sync - c->t_next);

		guard_observe(c, (radiant_time_t)((resid < 0) ? -resid : resid));
	}

	/* A slave re-anchors on the frame it heard, not the predicted time: a
	 * constant prediction error would otherwise accumulate silently - the
	 * drift estimate still locks, but the window slides until yield
	 * degrades to the bench's ~0.4% collision floor. A master keeps its own
	 * grid (step_past()). */
	if ((c->type & RADIANT_CH_TYPE_MASTER_BIT) == 0u) {
		c->t_next = t_sync;
	}
	(void)step_past(c, t_sync);
	c->miss_count = 0u;
	/* A slot heard is a fresh sync, retiring every period of extrapolation
	 * behind it - whichever counter charged it. */
	c->denied_count = 0u;
	skip_set(c, 0u);
}

void radiant_channel_on_acquired(uint8_t channel, const struct radiant_channel_id *id,
			     radiant_time_t t_sync)
{
	struct chan *c;

	if (!ch_valid(channel) || id == NULL) {
		return;
	}

	c = &channels[channel];
	if (c->state != RADIANT_CH_STATE_SEARCHING) {
		return;
	}

	/* Proximity search is ONE-SHOT (ANT Message Protocol Rev 5.1, sections
	 * 6.4 and 9.5.2.22; AN12 Proximity Search, section 4): a successful
	 * acquisition clears it, so a search after a drop, or the next open,
	 * finds the device at any distance unless the host sets it again. A
	 * search timeout keeps it. A background scan never comes through here
	 * (it never acquires), so it keeps it too. */
	c->prox_threshold = 0u;

	/* The wildcards resolve here and nowhere else: the configured ID stays
	 * untouched so closing and reopening searches again instead of
	 * silently narrowing to the last sensor. */
	c->acq_device_number = id->device_number;
	c->acq_device_type = id->device_type;
	c->acq_trans_type = id->trans_type;
	c->flags |= CHF_ACQUIRED;

	c->state = RADIANT_CH_STATE_TRACKING;
	c->t_search_start = RADIANT_TIME_NEVER;
	c->t_next = t_sync + period_us(c);
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	/* t_next is this frame's raw instant plus one step: the first gap the
	 * slave can narrow its place in the pattern from. */
	fo_forget(channel);
	fo_n[channel] = 1u;
#endif
	c->miss_count = 0u;
	c->denied_count = 0u;
	skip_set(c, 0u);
	/* A newly acquired master is one nothing has been measured about; the
	 * previous master's clock is not evidence about this one. */
	guard_reset(c);
}

bool radiant_channel_on_slot_missed(uint8_t channel, radiant_time_t now)
{
	struct chan *c;

	(void)now; /* The clock advances from the slot that was MISSED, not
		    * from the moment the miss was noticed. Advancing from
		    * `now` would let scheduler latency walk the phase away
		    * from the master, one late notification at a time. */

	if (!ch_valid(channel)) {
		return false;
	}

	c = &channels[channel];
	if (c->state != RADIANT_CH_STATE_SEARCHING &&
	    c->state != RADIANT_CH_STATE_TRACKING) {
		return false;
	}

	if (c->t_next != RADIANT_TIME_NEVER) {
		c->t_next += step_us(c);
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
		fo_step(c, 1u);
#endif
	}

	/*
	 * A MASTER ADVANCES ITS SLOT AND NOTHING ELSE. The miss accounting
	 * below is a slave's (eight silent windows means the sensor is gone);
	 * a master has nothing to hear - a preempted/late transmit is
	 * contention, not loss of a peer.
	 *
	 * The advance itself is not optional: a master's t_next only moves on
	 * a completed transmit, so a missed one left it stuck in the past
	 * forever, which produced a hot loop (repost -> scheduler refuses the
	 * unreachable instant -> completes synchronously -> reposts again) with
	 * no fault and no log line - the dongle simply stopped, from a single
	 * missed transmit.
	 */
	if ((c->type & RADIANT_CH_TYPE_MASTER_BIT) != 0u) {
		return false;
	}

	if (c->state != RADIANT_CH_STATE_TRACKING) {
		/* A searching channel misses by definition until it acquires;
		 * counting those would send it back to a state it is already
		 * in. */
		return false;
	}

	if (c->miss_count < 255u) {
		c->miss_count++;
	}

	if (c->miss_count < RADIANT_CHANNEL_RX_FAIL_TO_SEARCH) {
		return false;
	}

	/* Back to search. The acquired ID is dropped with the tracking state -
	 * leaving it readable would tell a host it's still tracking a sensor
	 * that stopped transmitting. */
	c->state = RADIANT_CH_STATE_SEARCHING;
	c->flags &= (uint8_t)~CHF_ACQUIRED;
	c->miss_count = 0u;
	c->denied_count = 0u;
	skip_set(c, 0u);
	c->t_search_start = c->t_next;
	c->search_credit = 0u;
	/* An average built while the channel knew where the master was is not
	 * evidence about wherever it turns up next. */
	guard_reset(c);
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	fo_reset(c);
#endif

	radiant_channel_event_out(channel, RADIANT_CH_EVENT_RX_FAIL_GO_TO_SEARCH);

	return true;
}

bool radiant_channel_on_slot_denied(uint8_t channel, radiant_time_t now)
{
	struct chan *c;
	radiant_time_t t_before;
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	uint32_t cand_before;
	uint8_t n_before;
#endif

	if (!ch_valid(channel)) {
		return false;
	}

	c = &channels[channel];
	if (c->state != RADIANT_CH_STATE_SEARCHING &&
	    c->state != RADIANT_CH_STATE_TRACKING) {
		return false;
	}

	t_before = c->t_next;
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	cand_before = fo_cand[channel];
	n_before = fo_n[channel];
#endif

	/*
	 * THE CLOCK MOVES, AND IT MOVES FROM THE SLOT THAT WAS LOST - identical
	 * to a miss and non-optional for the identical reason: a master whose
	 * t_next is left in the past gets re-posted, refused synchronously by
	 * the scheduler, and re-posted again, a hot loop reachable from a
	 * single denied transmit under an arbiter.
	 *
	 * ONE PERIOD, NOT "WHOLE PERIODS UNTIL AHEAD OF now" - tested, not
	 * assumed: test_a_quiet_tracked_channel_misses_the_same_either_way
	 * compares miss counts over twelve periods with every window denied
	 * vs. twelve with none. They're equal, so the simpler rule stands.
	 */
	if (c->t_next != RADIANT_TIME_NEVER) {
		c->t_next += step_us(c);
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
		fo_step(c, 1u);
#endif
	}

	/* A master has nothing to hear, so the accounting below - which is
	 * entirely about how confident a slave is that it still knows where its
	 * master is - does not apply to it. Same early return, same reason, as
	 * radiant_channel_on_slot_missed(). */
	if ((c->type & RADIANT_CH_TYPE_MASTER_BIT) != 0u) {
		return false;
	}

	if (c->state != RADIANT_CH_STATE_TRACKING) {
		return false;
	}

	if (c->denied_count < 255u) {
		c->denied_count++;
	}

	if (c->denied_count < RADIANT_CHANNEL_DENY_TO_SEARCH) {
		return false;
	}

	/*
	 * The guard has been at RADIANT_CHANNEL_GUARD_MAX_US too long to cover
	 * what has accumulated behind it (RADIANT_CHANNEL_DENY_TO_SEARCH) -
	 * staying TRACKING now means opening windows where the master
	 * demonstrably isn't.
	 *
	 * PROMOTED RATHER THAN HANDLED SEPARATELY: folded into the miss path so
	 * there is exactly one place that returns a channel to SEARCHING and
	 * one origin for RX_FAIL_GO_TO_SEARCH. on_slot_missed() advances t_next
	 * itself, so the advance above is undone first to avoid charging this
	 * slot's period twice.
	 */
	c->denied_count = 0u;
	c->t_next = t_before;
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	fo_cand[channel] = cand_before;
	fo_n[channel] = n_before;
#endif
	c->miss_count = (uint8_t)(RADIANT_CHANNEL_RX_FAIL_TO_SEARCH - 1u);
	return radiant_channel_on_slot_missed(channel, now);
}

void radiant_channel_catch_up(uint8_t channel, radiant_time_t earliest)
{
	struct chan *c;
	radiant_time_t p;
	radiant_time_t n;

	if (!ch_valid(channel)) {
		return;
	}

	c = &channels[channel];
	if (c->state != RADIANT_CH_STATE_SEARCHING &&
	    c->state != RADIANT_CH_STATE_TRACKING) {
		return;
	}
	if (c->t_next == RADIANT_TIME_NEVER || c->t_next >= earliest) {
		return;
	}

	/* A thinned master steps to the next slot it keeps: any other is one its
	 * standby listeners do not hear, and its grid would stay there. */
	p = step_us(c);
	if (p == 0u) {
		return;
	}
	/* Whole steps, all at once: the phase stays the master's. */
	n = (earliest - c->t_next + p - 1u) / p;
	c->t_next += n * p;
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	fo_step(c, (uint32_t)(n % RADIANT_FAST_OFFSET_SLOTS));
	/* fo_step() counted only n mod 30 of them: a gap past the cycle is no
	 * gap to narrow from. */
	if (fo_n[channel] != 0u && n >= RADIANT_FAST_OFFSET_SLOTS) {
		fo_n[channel] = 255u;
	}
#endif
	/* Charged to the guard only (radiant_channel_guard_us()), never as a
	 * miss: each period stepped over is one more of extrapolation. */
	skip_set(c, skip_get(c) + (uint32_t)((n > CHF_SKIP_MAX) ? CHF_SKIP_MAX : n));
}

void radiant_channel_on_heard_unanchored(uint8_t channel,
					 radiant_time_t earliest)
{
	struct chan *c;

	radiant_channel_catch_up(channel, earliest);

	if (!ch_valid(channel)) {
		return;
	}
	c = &channels[channel];
	if (c->state != RADIANT_CH_STATE_TRACKING) {
		return;
	}
	/*
	 * The master was heard, so the misses and denials behind this window
	 * stop counting toward SEARCHING, as radiant_channel_on_slot() retires
	 * them. Nothing re-anchored, though, so the periods they extrapolated
	 * still widen the guard: they move into the skip count, which carries
	 * the same per-period weight in radiant_channel_guard_us() and is never
	 * evidence for SEARCHING. skip_set() saturates; the guard's own ceiling
	 * covers anything that loses.
	 */
	skip_set(c, skip_get(c) + (uint32_t)c->miss_count +
			    (uint32_t)c->denied_count);
	c->miss_count = 0u;
	c->denied_count = 0u;
}

uint8_t radiant_channel_denied_count(uint8_t channel)
{
	if (!ch_valid(channel)) {
		return 0u;
	}
	return channels[channel].denied_count;
}

int radiant_channel_on_terminal(uint32_t op, enum radiant_radio_status status,
			    radiant_time_t now)
{
	int owner;
	struct chan *c;

	(void)now;
	(void)status; /* The close completes whatever the terminal status was.
		       * TIMEOUT and ABORTED are indistinguishable to a channel
		       * that already asked to leave the air, and whether a
		       * window that ended empty counts as a missed slot is
		       * radiant_sched.c's call - only it knows whether the window
		       * was merged with another channel's. */

	owner = radiant_channel_op_owner(op);
	if (owner < 0) {
		/*
		 * THIS IS NOT AN ERROR PATH. The HAL guarantees a cancelled
		 * operation's terminal event still arrives, with no fault
		 * injection, so a close that raced a window always produces
		 * exactly one of these. Counting it is what makes the race
		 * observable in a test; treating it as an anomaly would make
		 * every clean close look like a fault.
		 */
		stale_ops++;
		return -1;
	}

	c = &channels[owner];
	c->op = 0u;

	if (c->state == RADIANT_CH_STATE_CLOSING) {
		chan_finish_close((uint8_t)owner, c);
	}

	return owner;
}

uint32_t radiant_channel_tick(radiant_time_t now)
{
	uint32_t timed_out = 0u;
	uint8_t i;

	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		struct chan *c = &channels[i];
		radiant_time_t deadline;

		if (c->state != RADIANT_CH_STATE_SEARCHING) {
			continue;
		}

		deadline = search_deadline(c);
		if (deadline == RADIANT_TIME_NEVER || now < deadline) {
			continue;
		}

		/* Both events, in this order: RX_SEARCH_TIMEOUT tells the host
		 * the search failed, CHANNEL_CLOSED tells it it may unassign.
		 * Raising only one would strand the channel un-unassignable or
		 * look like the host's own close came back. */
		radiant_channel_event_out(i, RADIANT_CH_EVENT_RX_SEARCH_TIMEOUT);
		chan_begin_close(i, c);

		search_timeouts++;
		timed_out++;
	}

	return timed_out;
}

/* ---------------------------------------------------------------------------
 * Counters
 * ---------------------------------------------------------------------------
 */

uint32_t radiant_channel_stale_op_count(void)
{
	return stale_ops;
}

uint32_t radiant_channel_search_timeout_count(void)
{
	return search_timeouts;
}
