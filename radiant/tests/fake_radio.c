/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fake_radio.c - an in-memory backend for radiant/include/radiant/radiant_radio_hal.h.
 *
 * Provenance: original clean-room work. Written against
 * radiant/include/radiant/radiant_radio_hal.h (keystone K3), docs/backends.md,
 * docs/ant-radio-link.md and the measurements in docs/evidence/spike-a-results.md, plus
 * public nRF52840/nRF54L15 datasheet figures and public Silicon Labs RAIL
 * documentation for the capability presets. Nothing here derives from sdk-ant,
 * from libant.a, or from any ANT+ device profile document.
 *
 * ---------------------------------------------------------------------------
 * The shape of it
 * ---------------------------------------------------------------------------
 * Defines every function radiant_radio_hal.h declares, so the unit-test binary
 * links it in place of a backend. See fake_radio.h for the control surface a
 * test drives it with and for why the mock is deliberately strict.
 *
 * Three design choices matter here:
 *
 * 1. IT MODELS THE AIR, NOT THE API. A queued frame is a byte stream at one
 *    instant. Whether the core hears it depends on whether a window was open,
 *    whether a filter matched its leading bytes, and whether the remaining
 *    body agrees with the window's length rule - nothing is "handed to the
 *    next rx call". "The window closed with nothing in it" is the default
 *    outcome of a mistake, as on the bench.
 *
 * 2. THE ADDRESS/BODY SPLIT BELONGS TO THE RECEIVER. Spike A measured the same
 *    frame as a 5-byte address + 10-byte body under tracking config and a
 *    3-byte address + 12-byte body under search config. Storing one byte
 *    stream and cutting it at fmt->addr_len reproduces both from one queued
 *    frame, matching what radiant_search.c depends on when recovering devnum_hi
 *    and device type from the body.
 *
 * 3. NO WALL CLOCK, ANYWHERE. radiant_radio_now() reads a variable that
 *    changes only inside fake_radio_advance*() / fake_radio_step(); during a
 *    callback it reads that event's own instant. A test that sleeps to make
 *    something happen is a test that flakes.
 *
 * No dynamic allocation, no synchronisation: the test thread is the only
 * thread, and "interrupt context" is a flag the entry points check. That flag
 * enforces the HAL callback contract's MUST NOTs, so the mock doesn't train
 * core modules to write code that deadlocks on real silicon.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_radio_hal.h>
#include "fake_radio.h"
#include "common/caps_presets.h"

/* ---------------------------------------------------------------------------
 * State
 * ---------------------------------------------------------------------------
 */

enum fake_lifecycle {
	LC_DOWN = 0,   /* before radiant_radio_init() */
	LC_INIT,       /* initialised, not powered */
	LC_ENABLED     /* arm calls are legal */
};

enum due_kind {
	DUE_NONE = 0,
	DUE_AIR,      /* a frame is at the antenna */
	DUE_CLOSE,    /* the receive window's t_close */
	DUE_TX,       /* the transmit's t_sync */
	DUE_ED        /* one energy-detect index's dwell is up */
};

struct air_slot {
	struct fake_radio_air f;
	bool                  used;
	bool                  done;  /* delivered, dropped or missed */
};

struct cur_op {
	enum fake_radio_arm_kind kind;
	uint32_t                 op;
	int32_t                  arm_idx;  /* -1 when the arm log overflowed */

	struct radiant_pkt_format fmt;

	/* receive */
	struct radiant_rx_filter filters[FAKE_RADIO_MAX_FILTERS];
	uint8_t              n_filters;
	uint32_t             flags;
	radiant_time_t           t_open;
	radiant_time_t           t_close;
	/* Where acceptance starts: t_open, or later for a CC26x2 window armed
	 * inside its lead, which starts late (fake_radio_arm_floor_us()). */
	radiant_time_t           t_listen;

	/* transmit */
	radiant_time_t t_sync_req;
	radiant_time_t t_fire;
	uint32_t       tx_delay_us;  /* terminal lag past t_fire */

	/* The channel the operation tunes to, and when it starts using the
	 * air: credited to tuned_rf only once it has run (tune_credit()). */
	uint8_t        tune_rf;
	radiant_time_t t_start;

	/*
	 * energy detect
	 *
	 * ed_done counts indices already reported, so the next dwell is due at
	 * t_start + (ed_done + 1) * dwell; a test can assert on the difference
	 * between what was asked for and how far a preempted sweep got.
	 *
	 * Every index takes the WHOLE dwell here, unlike the nRF backend which
	 * leaves early once its sample burst is done: the HAL permits
	 * finishing early but requires never overrunning, so the mock sits on
	 * the bound a scheduler sized its gap against, rather than hiding an
	 * under-budgeted scheduler.
	 */
	uint8_t    ed_lo;
	uint8_t    ed_hi;
	uint8_t    ed_done;
	uint32_t   ed_dwell_us;
	radiant_time_t ed_t_start;

	bool                  force_terminal_set;
	enum radiant_radio_status force_terminal;
};

#define FBK_N 4u /* ADR 0018 (d2) booking slots in the model */

/* Which real backend's arm floor a preset models (fake_radio_arm_floor_us()). */
enum floor_model {
	FLOOR_NRF = 0,   /* air_lead_us(): ramp-up + preamble + address */
	FLOOR_CC26XX,    /* ARM_FLOOR_US / TX_ARM_FLOOR_US, + FS on a retune */
	FLOOR_LEAD       /* no band: the lead is the floor */
};

struct fake_state {
	enum fake_lifecycle  lc;
	struct radiant_radio_cbs cbs;
	void                *user;

	radiant_time_t now;
	uint32_t   next_op;

	struct radiant_radio_caps caps;

	struct cur_op cur;

	/* radiant_radio_abort() from inside a callback: the HAL's one
	 * exception to "callbacks never nest" (radiant_radio_hal.h ORDERING).
	 * Set for exactly the aborted operation's terminal, which is delivered
	 * nested before abort returns, and consumed by that delivery. */
	bool     nested_abort;

	bool     in_cb;
	uint32_t isr_calls;
	uint16_t isr_budget;
	bool     isr_work_flagged;

	int      force_arm_rc;
	/* Arm calls still to be refused with force_arm_rc. 0 = none. A count
	 * rather than a flag because an arbitrated backend's characteristic
	 * failure is a RUN of refusals, and re-arming the one-shot between them
	 * would be re-arming it from inside the very callback under test. */
	uint32_t force_arm_n;
	/* Microseconds a forced refusal spends before it returns: the clock
	 * moves forward by this much inside the arm call. 0 = instant. */
	uint32_t force_arm_cost_us;
	int32_t  tx_offset_us;
	/* The last accepted arm's follow_on_us reserve, as an absolute end (0 =
	 * none): an arbitrated backend serves an operation ending inside it at
	 * caps.min_arm_lead_in_grant_us. See lead_for(). */
	radiant_time_t reserve_end;
	/* radiant_radio_held_until() (fake_radio_set_held_until()): air an
	 * arbitrated backend still holds past the operation in progress, as the
	 * MPSL gate's grant for a scan chunk. An operation ending inside it is
	 * served at caps.min_arm_lead_in_grant_us too. 0 = none (the default). */
	radiant_time_t held_until;
	/* The arm floor (fake_radio_arm_floor_us()): which backend's, the
	 * floor of the arm call in progress, and whether that call was
	 * accepted inside the lead. tuned_rf is the CC26x2's synthesiser
	 * channel, for its retune floor. */
	enum floor_model floor_model;
	uint32_t arm_floor_us;
	bool     arm_inside_lead;
	bool     allow_inside_lead; /* fake_radio_allow_inside_lead() */
	uint8_t  tuned_rf;
	uint32_t rx_terminal_delay_us;
	/* A transmit's terminal lag past its t_sync (frame tail + ISR on the
	 * hardware presets). */
	uint32_t tx_terminal_delay_us;
	/* The delivery model the preset defaults to (restored by
	 * fake_radio_restore_delays()): its empty-terminal lag, and the ISR/SWI
	 * cost added to a frame's own tail. frame_tail_model: a received
	 * frame's event and a transmit's terminal land at the frame's END +
	 * delay_isr_us, computed per frame, until a test sets a constant. */
	uint32_t preset_rx_terminal_us;
	uint32_t delay_isr_us;
	bool     frame_tail_model;
	bool     rx_frame_delay_fixed;
	bool     tx_terminal_delay_fixed;
	/* Delivery lag of a received frame's event after its t_sync. */
	uint32_t rx_frame_delay_us;
	int8_t   default_rssi;

	/* The noise floor this mock reports on a window that heard nothing.
	 * Not in g.cur: end_op() calls clear_cur() BEFORE delivering the
	 * terminal event, so anything kept there is gone by the time it's
	 * needed. `rx_any` lives here for the same reason, reset by the rx arm
	 * rather than by the window's end. */
	bool     noise_set;
	int8_t   noise_dbm;
	bool     rx_any;

	/* What each RF index sounds like to an energy-detect dwell, per index
	 * so a channel-quality map can tell one index from another. */
	int8_t   ed_min[RADIANT_RF_INDEX_MAX + 1];
	int8_t   ed_mean[RADIANT_RF_INDEX_MAX + 1];
	bool     ed_set[RADIANT_RF_INDEX_MAX + 1];
	uint16_t ed_samples;

	/* A forced terminal status waiting for the next operation to be armed. */
	/* Operations still to have their terminal status replaced. 0 = none. */
	uint32_t              pending_force_n;
	enum radiant_radio_status pending_force;

	struct air_slot air[FAKE_RADIO_AIR_MAX];

	struct fake_radio_arm arms[FAKE_RADIO_ARM_LOG_MAX];
	uint32_t              n_arms;        /* stored */
	uint32_t              n_arms_total;  /* attempted */
	struct fake_radio_arm arm_scratch;   /* written when the log is full */

	struct fake_radio_event events[FAKE_RADIO_EVENT_LOG_MAX];
	uint32_t                n_events;
	uint32_t                n_events_total;

	struct fake_radio_viol_rec viols[FAKE_RADIO_VIOL_MAX];
	uint32_t                   n_viols;
	uint32_t                   n_viols_total;

	struct fake_radio_stats stats;

	/* The event body the callback sees. Poisoned the moment the callback
	 * returns, so retaining the pointer (forbidden - it's a DMA buffer on
	 * hardware) produces visible garbage rather than passing by luck. */
	uint8_t body_buf[RADIANT_RADIO_BODY_MAX];

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	/*
	 * ADR 0018 (d2): a booking backend's model. Each booking holds one of
	 * book_sessions request slots until its air is over or the operation
	 * it served ends; an armed operation that is not inside a booking
	 * holds one too. A booking placed while an armed ELASTIC window
	 * already covers its start is refused (Phase 0c F2 layout B: first
	 * come, first served), and counted, because a correct scheduler never
	 * does it.
	 */
	struct {
		bool           used;
		bool           refused;
		radiant_time_t open;
		radiant_time_t close;
		uint16_t       follow_on_us;
		uint8_t        tail_us; /* the longest frame past close */
	} bk[FBK_N];
	uint32_t book_sessions;
	bool     count_chunks; /* fake_radio_book_count_chunks() */
	bool     cur_rides;    /* the armed op rides held air: no slot of its own */
	uint32_t book_refuse_left;
	uint32_t book_refuse_long_left;
	uint32_t book_refuse_long_us;
	int32_t  cur_bk;  /* the booking the armed op is inside, or -1 */
	/*
	 * The grant, as the MPSL gate keeps it (g.granted, g.grant_end): from the
	 * start of the timeslot the last request or booking got, to the end of its
	 * frame, its follow-on and FBK_TAIL_US. An operation armed from a completion
	 * whose frame ends FBK_TAIL_US before that is served from it (fbk_in_grant());
	 * a completion that arms nothing into it gives it back. grant_end 0: none.
	 */
	radiant_time_t grant_lo;
	radiant_time_t grant_end;
	bool     arm_in_grant; /* the arm call in progress is served from it */
	bool     cur_elastic;
	/*
	 * The strict arbiter (fake_radio_book_arbiter()), off while arb_tail_us
	 * is 0. Every fixed-class request then holds its air plus the gate's
	 * margins, first come first served against every other request, fresh
	 * or booked, as MPSL does (Phase 0c F2): [open - head, close + follow-on
	 * + tail]. held_lo/held_hi are the air the current fixed request holds.
	 */
	uint32_t       arb_head_us;
	uint32_t       arb_tail_us;
	radiant_time_t held_lo;
	radiant_time_t held_hi;
	bool           arb_tx;        /* fake_radio_book_arbiter_tx() */
	uint32_t       other_every_us; /* fake_radio_book_other() */
	uint32_t       other_len_us;
	struct fake_radio_book_stats bstats;
#endif
};

static struct fake_state g;

/* The received last address byte of the frame air_matches() last accepted
 * through a wild_last filter, handed to the next deliver_rx() as
 * radiant_rx_event.wild_value and cleared there (ADR 0022). */
static uint8_t g_next_wild;

/*
 * The default presets advertise 1 Mbps GFSK only. This is a default, not a
 * limitation: every existing suite asserts window arithmetic that a non-zero
 * phy_switch_us would move, so making both presets dual-PHY would break
 * test_sched.c/test_search.c numbers unrelated to this phase. A test that
 * wants two PHYs opts in via fake_radio_set_phys() and the arrays below.
 */
static const enum radiant_phy fake_phys_1m[] = { RADIANT_PHY_1M_GFSK };
const enum radiant_phy fake_phys_1m_lr[] = {
	RADIANT_PHY_1M_GFSK,
	RADIANT_PHY_LR_CODED,
};
/* sizeof rather than ARRAY_SIZE: this file includes no Zephyr header, so it
 * can be built by anything with a C compiler. */
const uint8_t fake_phys_1m_lr_count =
	(uint8_t)(sizeof(fake_phys_1m_lr) / sizeof(fake_phys_1m_lr[0]));

static const struct radiant_radio_cbs fake_cbs_none = { NULL, NULL, NULL };

static const struct fake_radio_viol_rec viol_none = {
	FAKE_RADIO_VIOL_NONE, "none", 0, 0
};

/* ---------------------------------------------------------------------------
 * Violations
 * ---------------------------------------------------------------------------
 */

static void record_viol(enum fake_radio_viol code, const char *detail)
{
	g.n_viols_total++;
	if (g.n_viols >= FAKE_RADIO_VIOL_MAX) {
		return;
	}
	g.viols[g.n_viols].code = code;
	g.viols[g.n_viols].detail = detail;
	g.viols[g.n_viols].when = g.now;
	g.viols[g.n_viols].op = g.cur.op;
	g.n_viols++;
}

const char *fake_radio_viol_name(enum fake_radio_viol v)
{
	switch (v) {
	case FAKE_RADIO_VIOL_NONE:
		return "none";
	case FAKE_RADIO_VIOL_ISR_LIFECYCLE:
		return "init/enable/disable called from a callback";
	case FAKE_RADIO_VIOL_ISR_HARNESS:
		return "the test harness was driven from a callback";
	case FAKE_RADIO_VIOL_ISR_WORK:
		return "callback exceeded the HAL-call budget";
	case FAKE_RADIO_VIOL_CB_NESTED:
		return "a callback was about to nest";
	case FAKE_RADIO_VIOL_DOUBLE_TERMINAL:
		return "a second terminal event for one operation";
	case FAKE_RADIO_VIOL_EVENT_AFTER_END:
		return "an event for an operation that had ended";
	case FAKE_RADIO_VIOL_CLOCK_BACKWARDS:
		return "the virtual clock was moved backwards";
	case FAKE_RADIO_VIOL_ADVANCE_BUDGET:
		return "advance budget exhausted: the core is livelocking";
	case FAKE_RADIO_VIOL_CAPS_UNMODELLABLE:
		return "caps set to something the mock cannot model";
	case FAKE_RADIO_VIOL_QUEUE_FULL:
		return "the air queue is full";
	case FAKE_RADIO_VIOL_LOG_FULL:
		return "a record log is full";
	case FAKE_RADIO_VIOL_INSIDE_LEAD:
		return "an arm inside caps.min_arm_lead_us: the core planned too late";
	case FAKE_RADIO_VIOL_COUNT:
	default:
		return "unknown";
	}
}

uint32_t fake_radio_viol_count(void)
{
	return g.n_viols_total;
}

const struct fake_radio_viol_rec *fake_radio_viol(uint32_t index)
{
	if (index >= g.n_viols) {
		return &viol_none;
	}
	return &g.viols[index];
}

/* ---------------------------------------------------------------------------
 * Interrupt-context accounting
 * ---------------------------------------------------------------------------
 */

/*
 * Every HAL entry point calls this first. Inside a callback it counts, and
 * past the budget it records a violation once. This is a heuristic - "do work
 * proportional to anything, queue it and return" isn't mechanically
 * checkable, but a callback looping over 32 channels calling
 * radiant_radio_now() trips the count. Blocking/sleeping/mutexes aren't
 * checkable here at all (nothing to block on single-threaded), which is why
 * fake_radio_in_callback() is public for core code to assert on directly.
 */
static void isr_tick(void)
{
	if (!g.in_cb) {
		return;
	}
	g.isr_calls++;
	if (g.isr_budget != 0u && g.isr_calls > g.isr_budget &&
	    !g.isr_work_flagged) {
		g.isr_work_flagged = true;
		record_viol(FAKE_RADIO_VIOL_ISR_WORK,
			    "callback made more HAL calls than the budget");
	}
}

static bool reject_from_callback(void)
{
	if (!g.in_cb) {
		return false;
	}
	record_viol(FAKE_RADIO_VIOL_ISR_HARNESS,
		    "the harness control surface is not callable from a callback");
	return true;
}

bool fake_radio_in_callback(void)
{
	return g.in_cb;
}

void fake_radio_set_isr_call_budget(uint16_t calls)
{
	g.isr_budget = calls;
}

/* ---------------------------------------------------------------------------
 * Capabilities
 * ---------------------------------------------------------------------------
 */

/*
 * The presets. The nRF and CC26x2 ones are the real backends' figures, from
 * radiant/tests/common/caps_presets.h (checked against the backends by the
 * parity tests). RAIL has no backend: only max_filters, addr_len_hw_max and
 * crc_in_hw are documented facts there (2/4/false: two runtime sync words,
 * four-byte matcher, a CRC engine that can't fold in a per-channel sync
 * word); its timing figures are placeholders, deliberately different from
 * the others so a core module hardcoding one backend's constant fails under
 * another.
 */
/* A preset's delivery delays (fake_radio_restore_delays()). */
static void delays_preset(uint32_t rx_terminal_us, uint32_t isr_us,
			  bool tail_model)
{
	g.preset_rx_terminal_us = rx_terminal_us;
	g.delay_isr_us = isr_us;
	g.frame_tail_model = tail_model;
	g.rx_terminal_delay_us = rx_terminal_us;
	g.rx_frame_delay_us = 0u;
	g.tx_terminal_delay_us = 0u;
	g.rx_frame_delay_fixed = false;
	g.tx_terminal_delay_fixed = false;
}

void fake_radio_caps_preset_nrf(void)
{
	/*
	 * The nRF54L15 direct-gate row of radiant/tests/common/caps_presets.h,
	 * which radiant.backend checks against radiant_radio_nrf.c: 8 filters
	 * in two address groups (one BASE0+AP0, seven BASE1+AP1..AP7), 5-byte
	 * matcher, CRC in hardware with RXCRC kept, the 168 us lead, 40 us ramp
	 * and turnarounds. The ADR 0022 wildcard on, as it ships (short match,
	 * default y); fake_radio_caps_preset_nrf_long_match() turns it off.
	 * Energy detect on (the shipping image has it off): the RAIL preset
	 * must differ, or "backends without it return ENOTSUP" is
	 * unexercisable.
	 */
	const struct radiant_radio_caps c = caps_preset_nrf54l(true, true);

	g.caps = c;
	g.caps.name = "fake:nrf";
	g.caps.phys = fake_phys_1m;
	g.floor_model = FLOOR_NRF;
	/* nRF54L15, measured (radiant_radio_nrf.c rx_close_hold_us comment):
	 * an empty window's terminal 149 us after t_close, 112 us of airtime
	 * tail plus ~37 us DISABLED -> ISR -> callback; a frame's event or a
	 * transmit's terminal at the frame's END plus the same ~37 us. */
	delays_preset(149u, 37u, true);
}

void fake_radio_caps_preset_nrf_long_match(void)
{
	fake_radio_caps_preset_nrf();
	g.caps.name = "fake:nrf long";
	g.caps.filter_wildcard_dev = false;
}

void fake_radio_caps_preset_rail(void)
{
	struct radiant_radio_caps *c = &g.caps;

	memset(c, 0, sizeof(*c));
	c->name = "fake:rail";
	c->max_filters = 2u;
	/* Equal to max_filters here: RAIL's two runtime sync words are two
	 * INDEPENDENT full addresses with no shared base register, so the
	 * group constraint never binds. The presets differ on whether
	 * max_addr_groups equals max_filters, so a module conflating the two
	 * fails under exactly one. */
	c->max_addr_groups = 2u;
	c->filter_wildcard_dev = false;
	c->addr_len_hw_max = 4u;
	c->max_body_len = RADIANT_RADIO_BODY_MAX;
	c->phys = fake_phys_1m;
	c->n_phys = 1u;
	/* Non-zero because a RAIL PHY comes out of a generated configuration
	 * and switching means reloading it; the scheduler has to budget for
	 * that where the nRF backend pays nothing. */
	c->phy_switch_us = 500u;
	c->ramp_up_us = 100u;
	c->rx_to_tx_us = 200u;
	c->tx_to_rx_us = 200u;
	c->min_arm_lead_us = 400u;
	c->time_resolution_ns = 1000u;
	c->has_sync_timestamp = true;
	c->has_rssi = true;
	c->crc_in_hw = false;
	/* False: the core's single-bit repair must be provably inert on a
	 * backend reporting only pass/fail. This preset is that backend. */
	c->has_rx_crc = false;
	/* False: makes assertable the HAL rule that a backend without energy
	 * detect refuses every arm with ENOTSUP and core policy checks the
	 * capability rather than trying. */
	c->has_ed_scan = false;
	c->tx_power_min_dbm = -26;
	c->tx_power_max_dbm = 20;
	g.floor_model = FLOOR_LEAD;
	/* No backend behind it: punctual delivery, as before item 7. */
	delays_preset(0u, 0u, false);
}

/*
 * The hardware presets: built from radiant/tests/common/caps_presets.h, the
 * table the real backends' parity tests check, so these are the shipping
 * figures rather than placeholders. The name is the fake's own.
 */
static void caps_preset_apply(const struct radiant_radio_caps *c,
			      const char *name)
{
	g.caps = *c;
	g.caps.name = name;
	g.floor_model = FLOOR_CC26XX;
	/* CC26x2: the 508 us hold is caps.rx_close_hold_us. Then:
	 *   - empty terminal: 60 us of RF driver SWI - an UNMEASURED estimate;
	 *   - received frame: its END + the backend's per-entry drain work,
	 *     123 us, measured (archive/benchmarks/2026-11-13-drain-timing/);
	 *   - transmit terminal: its END + the same 123 us - an UNMEASURED
	 *     reuse of the RX drain figure, no TX callback timing exists. */
	delays_preset(60u, 123u, true);
}

void fake_radio_caps_preset_cc26xx(bool coex)
{
	const struct radiant_radio_caps c = caps_preset_cc26xx(true, coex);

	caps_preset_apply(&c, coex ? "fake:cc26xx+coex" : "fake:cc26xx");
}

void fake_radio_caps_preset_cc26xx_long_match(bool coex)
{
	const struct radiant_radio_caps c = caps_preset_cc26xx(false, coex);

	caps_preset_apply(&c, coex ? "fake:cc26xx+coex long" : "fake:cc26xx long");
}

struct radiant_radio_caps *fake_radio_caps_mut(void)
{
	return &g.caps;
}

void fake_radio_set_phys(const enum radiant_phy *phys, uint8_t n_phys)
{
	g.caps.phys = phys;
	g.caps.n_phys = n_phys;
}

const struct radiant_radio_caps *radiant_radio_caps_get(void)
{
	isr_tick();
	return &g.caps;
}

static bool phy_supported(enum radiant_phy phy)
{
	uint8_t i;

	if (g.caps.phys == NULL) {
		return false;
	}
	for (i = 0u; i < g.caps.n_phys; i++) {
		if (g.caps.phys[i] == phy) {
			return true;
		}
	}
	return false;
}

/* Caps a test set to something with no defined meaning here. Checked on every
 * arm rather than in the setter, because the setter is a raw pointer by
 * design. */
static bool caps_modellable(void)
{
	if (g.caps.max_filters == 0u ||
	    g.caps.max_filters > FAKE_RADIO_MAX_FILTERS) {
		record_viol(FAKE_RADIO_VIOL_CAPS_UNMODELLABLE,
			    "max_filters outside 1..FAKE_RADIO_MAX_FILTERS");
		return false;
	}
	if (g.caps.phys == NULL || g.caps.n_phys == 0u) {
		record_viol(FAKE_RADIO_VIOL_CAPS_UNMODELLABLE,
			    "caps advertises no PHY");
		return false;
	}
	if (g.caps.max_body_len == 0u ||
	    g.caps.max_body_len > RADIANT_RADIO_BODY_MAX) {
		record_viol(FAKE_RADIO_VIOL_CAPS_UNMODELLABLE,
			    "max_body_len outside 1..RADIANT_RADIO_BODY_MAX");
		return false;
	}
	return true;
}

/* ---------------------------------------------------------------------------
 * Logs
 * ---------------------------------------------------------------------------
 */

static struct fake_radio_arm *new_arm_record(enum fake_radio_arm_kind kind,
					     int32_t *idx_out)
{
	struct fake_radio_arm *a;

	g.n_arms_total++;
	if (g.n_arms >= FAKE_RADIO_ARM_LOG_MAX) {
		record_viol(FAKE_RADIO_VIOL_LOG_FULL, "arm log full");
		a = &g.arm_scratch;
		*idx_out = -1;
	} else {
		a = &g.arms[g.n_arms];
		*idx_out = (int32_t)g.n_arms;
		g.n_arms++;
	}
	memset(a, 0, sizeof(*a));
	a->kind = kind;
	a->t_arm = g.now;
	a->from_callback = g.in_cb;
	return a;
}

static struct fake_radio_arm *arm_at(int32_t idx)
{
	if (idx < 0 || (uint32_t)idx >= g.n_arms) {
		return NULL;
	}
	return &g.arms[idx];
}

uint32_t fake_radio_arm_count(void)
{
	return g.n_arms_total;
}

const struct fake_radio_arm *fake_radio_arm(uint32_t index)
{
	if (index >= g.n_arms) {
		return NULL;
	}
	return &g.arms[index];
}

const struct fake_radio_arm *fake_radio_arm_for_op(uint32_t op)
{
	uint32_t i;

	if (op == 0u) {
		return NULL;
	}
	for (i = 0u; i < g.n_arms; i++) {
		if (g.arms[i].op == op) {
			return &g.arms[i];
		}
	}
	return NULL;
}

const struct fake_radio_arm *fake_radio_last_arm(void)
{
	if (g.n_arms == 0u) {
		return NULL;
	}
	return &g.arms[g.n_arms - 1u];
}

uint32_t fake_radio_event_count(void)
{
	return g.n_events_total;
}

const struct fake_radio_event *fake_radio_event(uint32_t index)
{
	if (index >= g.n_events) {
		return NULL;
	}
	return &g.events[index];
}

const struct fake_radio_event *fake_radio_last_event(void)
{
	if (g.n_events == 0u) {
		return NULL;
	}
	return &g.events[g.n_events - 1u];
}

const struct fake_radio_stats *fake_radio_stats(void)
{
	return &g.stats;
}

static void count_status(enum radiant_radio_status st, bool is_tx)
{
	if (is_tx) {
		g.stats.ev_tx++;
	}
	switch (st) {
	case RADIANT_RADIO_STATUS_OK:
		if (!is_tx) {
			g.stats.ev_ok++;
		}
		break;
	case RADIANT_RADIO_STATUS_CRC_FAIL:
		g.stats.ev_crc_fail++;
		break;
	case RADIANT_RADIO_STATUS_TIMEOUT:
		g.stats.ev_timeout++;
		break;
	case RADIANT_RADIO_STATUS_ABORTED:
		g.stats.ev_aborted++;
		break;
	case RADIANT_RADIO_STATUS_FAILED:
		g.stats.ev_failed++;
		break;
	default:
		break;
	}
}

static struct fake_radio_event *new_event_record(void)
{
	struct fake_radio_event *e;

	g.n_events_total++;
	if (g.n_events >= FAKE_RADIO_EVENT_LOG_MAX) {
		record_viol(FAKE_RADIO_VIOL_LOG_FULL, "event log full");
		return NULL;
	}
	e = &g.events[g.n_events];
	g.n_events++;
	memset(e, 0, sizeof(*e));
	return e;
}

/* ---------------------------------------------------------------------------
 * Delivering events
 * ---------------------------------------------------------------------------
 */

/* Whether a delivery must be refused because a callback is running. The
 * one exemption is the terminal radiant_radio_abort() delivers nested; the
 * permission is consumed here, so it covers that one event only. */
static bool nest_refused(const char *what)
{
	bool nested_ok = g.nested_abort;

	g.nested_abort = false;
	if (g.in_cb && !nested_ok) {
		record_viol(FAKE_RADIO_VIOL_CB_NESTED, what);
		return true;
	}
	return false;
}

/* Enter a callback; returns whether one was already running (a nested
 * abort terminal). The per-callback HAL-call budget is the outer
 * callback's: the nested terminal runs inside its abort call. */
static bool cb_enter(void)
{
	bool outer = g.in_cb;

	g.in_cb = true;
	if (!outer) {
		g.isr_calls = 0u;
		g.isr_work_flagged = false;
	}
	g.stats.callbacks++;
	return outer;
}

static void cb_leave(bool outer)
{
	g.in_cb = outer;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	/* radiant_radio_nrf.c grant_release_settle(): the grant goes back when the
	 * outermost callback returns with nothing armed into it. */
	if (!outer && g.cur.kind == FAKE_RADIO_ARM_NONE) {
		g.grant_end = 0u;
	}
#endif
}

static bool has_frame_fields(enum radiant_radio_status st)
{
	return st == RADIANT_RADIO_STATUS_OK || st == RADIANT_RADIO_STATUS_CRC_FAIL;
}

static void deliver_rx(uint32_t op, enum radiant_radio_status status, bool terminal,
		       radiant_time_t t_sync, uint8_t filter_index,
		       const uint8_t *body, uint8_t body_len, int8_t rssi_dbm,
		       bool crc_rx_set, uint32_t crc_rx, bool late)
{
	struct radiant_rx_event evt;
	struct fake_radio_event *rec;
	bool frame = has_frame_fields(status);
	bool outer;

	if (nest_refused("rx callback would nest")) {
		return;
	}

	memset(&evt, 0, sizeof(evt));
	/* A nested delivery is an ABORTED terminal (no body), and the outer
	 * callback's event - body included - is still live: leave it alone. */
	if (!g.in_cb) {
		memset(g.body_buf, 0, sizeof(g.body_buf));
		if (frame && body != NULL && body_len > 0u) {
			memcpy(g.body_buf, body,
			       body_len > sizeof(g.body_buf) ? sizeof(g.body_buf)
							     : body_len);
		}
	}

	evt.op = op;
	evt.status = status;
	/* The HAL says filter_index, body and rssi are meaningful only for OK
	 * and CRC_FAIL. Leaving them as a NULL body on the other statuses makes
	 * a core module that reads them anyway fault in CI instead of quietly
	 * using a stale value. t_sync on a terminal is the window's requested
	 * t_close, not exact, as on every backend (end_op() passes it). */
	evt.t_sync = (frame || terminal) ? t_sync : 0u;
	evt.t_sync_exact = frame ? g.caps.has_sync_timestamp : false;
	evt.filter_index = frame ? filter_index : 0u;
	evt.wild_value = frame ? g_next_wild : 0u;
	g_next_wild = 0u;
	evt.body = frame ? g.body_buf : NULL;
	evt.body_len = frame ? body_len : 0u;
	evt.has_rssi = frame && g.caps.has_rssi;
	evt.rssi_dbm = evt.has_rssi ? rssi_dbm : 0;

	/* The received CRC, on CRC_FAIL only and only if the backend claims to
	 * keep one. Enforced here rather than left to the caller, so a core
	 * module reading crc_rx where it shouldn't finds it absent exactly as
	 * it would on hardware. */
	evt.has_crc_rx = (status == RADIANT_RADIO_STATUS_CRC_FAIL) &&
			 g.caps.has_rx_crc && crc_rx_set;
	evt.crc_rx = evt.has_crc_rx ? crc_rx : 0u;

	/* The noise floor: a terminal TIMEOUT for a window that delivered
	 * nothing. The mock enforces "delivered nothing" itself rather than
	 * trusting the test to set it up, since a core module getting this
	 * wrong would measure transmitters and call them noise. */
	if (status == RADIANT_RADIO_STATUS_TIMEOUT && terminal &&
	    g.noise_set && !g.rx_any) {
		evt.has_noise = true;
		evt.noise_dbm = g.noise_dbm;
	}
	if (frame) {
		g.rx_any = true;
	}

	rec = new_event_record();
	if (rec != NULL) {
		rec->op = op;
		rec->kind = FAKE_RADIO_ARM_RX;
		rec->status = status;
		rec->terminal = terminal;
		rec->t = g.now;
		rec->t_sync = evt.t_sync;
		rec->t_sync_exact = evt.t_sync_exact;
		rec->filter_index = evt.filter_index;
		rec->body_len = evt.body_len;
		if (evt.body_len > 0u) {
			memcpy(rec->body, g.body_buf, evt.body_len);
		}
		rec->has_rssi = evt.has_rssi;
		rec->rssi_dbm = evt.rssi_dbm;
		rec->has_crc_rx = evt.has_crc_rx;
		rec->crc_rx = evt.crc_rx;
		rec->late = late;
	}
	count_status(status, false);
	if (late) {
		g.stats.ev_late++;
	}

	outer = cb_enter();
	if (g.cbs.rx != NULL) {
		g.cbs.rx(&evt, g.user);
	}
	cb_leave(outer);
	if (!outer) {
		memset(g.body_buf, FAKE_RADIO_BODY_POISON, sizeof(g.body_buf));
	}
}

static void deliver_tx(uint32_t op, enum radiant_radio_status status,
		       radiant_time_t t_sync, bool late)
{
	struct radiant_tx_event evt;
	struct fake_radio_event *rec;
	bool outer;

	if (nest_refused("tx callback would nest")) {
		return;
	}

	memset(&evt, 0, sizeof(evt));
	evt.op = op;
	evt.status = status;
	/* The caller passes the achieved t_sync on OK and the requested one
	 * otherwise: the HAL's value for a transmit that did not go out, never
	 * exact. A core module that reads it without checking the status gets
	 * a plausible time, as on hardware - which is why the core must not
	 * read it on failure, and the tests that pin that inject a misleading
	 * value of their own. */
	evt.t_sync = t_sync;
	evt.t_sync_exact = (status == RADIANT_RADIO_STATUS_OK) &&
			   g.caps.has_sync_timestamp;

	rec = new_event_record();
	if (rec != NULL) {
		rec->op = op;
		rec->kind = FAKE_RADIO_ARM_TX;
		rec->status = status;
		rec->terminal = true;
		rec->t = g.now;
		rec->t_sync = evt.t_sync;
		rec->t_sync_exact = evt.t_sync_exact;
		rec->late = late;
	}
	count_status(status, true);
	if (late) {
		g.stats.ev_late++;
	}

	outer = cb_enter();
	if (g.cbs.tx != NULL) {
		g.cbs.tx(&evt, g.user);
	}
	cb_leave(outer);
}

/* One energy-detect event. `terminal` selects the HAL's two shapes: an OK
 * measurement for one index, or the operation's end carrying nothing. The
 * mock enforces the split itself (terminal fields zeroed here, not by the
 * caller), since a stale number reading like a fresh one is a bug no
 * assertion would catch. */
static void deliver_ed(uint32_t op, enum radiant_radio_status status,
		       bool terminal, uint8_t rf_index, int8_t min_dbm,
		       int8_t mean_dbm, uint16_t samples)
{
	struct radiant_ed_event evt;
	struct fake_radio_event *rec;
	bool measured = (status == RADIANT_RADIO_STATUS_OK) && !terminal;
	bool outer;

	if (nest_refused("ed callback would nest")) {
		return;
	}

	memset(&evt, 0, sizeof(evt));
	evt.op = op;
	evt.status = status;
	evt.rf_index = measured ? rf_index : 0u;
	evt.min_dbm = measured ? min_dbm : 0;
	evt.mean_dbm = measured ? mean_dbm : 0;
	evt.samples = measured ? samples : 0u;

	rec = new_event_record();
	if (rec != NULL) {
		rec->op = op;
		rec->kind = FAKE_RADIO_ARM_ED;
		rec->status = status;
		rec->terminal = terminal;
		rec->t = g.now;
		rec->rf_index = evt.rf_index;
		rec->ed_min_dbm = evt.min_dbm;
		rec->ed_mean_dbm = evt.mean_dbm;
		rec->ed_samples = evt.samples;
	}
	if (measured) {
		g.stats.ev_ed++;
	} else {
		count_status(status, false);
	}

	outer = cb_enter();
	if (g.cbs.ed != NULL) {
		g.cbs.ed(&evt, g.user);
	}
	cb_leave(outer);
}

/* ---------------------------------------------------------------------------
 * Ending an operation
 * ---------------------------------------------------------------------------
 */

static void mark_terminal(int32_t arm_idx, enum radiant_radio_status st)
{
	struct fake_radio_arm *a = arm_at(arm_idx);

	if (a == NULL) {
		return;
	}
	if (a->terminated) {
		record_viol(FAKE_RADIO_VIOL_DOUBLE_TERMINAL,
			    "operation already had a terminal event");
		return;
	}
	a->terminated = true;
	a->terminal_status = st;
	a->t_terminal = g.now;
}

static void clear_cur(void)
{
	memset(&g.cur, 0, sizeof(g.cur));
	g.cur.kind = FAKE_RADIO_ARM_NONE;
	g.cur.arm_idx = -1;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	/* Whatever ended the operation, its booking has served; the session is
	 * free again. */
	if (g.cur_bk >= 0 && g.cur_bk < (int32_t)FBK_N) {
		g.bk[g.cur_bk].used = false;
	}
	g.cur_bk = -1;
	g.cur_elastic = false;
	g.cur_rides = false;
#endif
}

/* The slot is freed *before* the terminal callback runs: chaining is done by
 * arming the next operation from inside the completion callback, so holding
 * the slot would EBUSY the one call pattern the contract permits. */
static void tune_credit(enum radiant_radio_status status);

static void end_op(enum radiant_radio_status status, radiant_time_t t_sync)
{
	enum fake_radio_arm_kind kind = g.cur.kind;
	uint32_t op = g.cur.op;
	int32_t arm_idx = g.cur.arm_idx;
	radiant_time_t t_sync_req = g.cur.t_sync_req;
	radiant_time_t t_close = g.cur.t_close;

	if (kind == FAKE_RADIO_ARM_NONE) {
		return;
	}
	mark_terminal(arm_idx, status);
	tune_credit(status);
	clear_cur();

	if (kind == FAKE_RADIO_ARM_TX) {
		/* t_sync is meaningful only on OK; otherwise the requested time. */
		deliver_tx(op, status,
			   (status == RADIANT_RADIO_STATUS_OK) ? t_sync : t_sync_req,
			   false);
	} else if (kind == FAKE_RADIO_ARM_ED) {
		deliver_ed(op, status, true, 0u, 0, 0, 0u);
	} else {
		/* An RX terminal reports the requested t_close (HAL item 5). */
		deliver_rx(op, status, true, t_close, 0u, NULL, 0u, 0, false, 0u,
			   false);
	}
}

/* ---------------------------------------------------------------------------
 * The air
 * ---------------------------------------------------------------------------
 */

void fake_radio_air_init(struct fake_radio_air *f)
{
	if (f == NULL) {
		return;
	}
	memset(f, 0, sizeof(*f));
	f->match = FAKE_RADIO_MATCH_ADDR;
	f->crc_bad = false;
	f->rssi_set = true;
	f->rssi_dbm = g.default_rssi;
}

int fake_radio_air_add(const struct fake_radio_air *f)
{
	uint32_t i;

	if (reject_from_callback()) {
		return RADIANT_RADIO_ESTATE;
	}
	if (f == NULL || f->len == 0u || f->len > FAKE_RADIO_AIR_FRAME_MAX) {
		return RADIANT_RADIO_EINVAL;
	}
	for (i = 0u; i < FAKE_RADIO_AIR_MAX; i++) {
		if (!g.air[i].used) {
			g.air[i].used = true;
			g.air[i].done = false;
			g.air[i].f = *f;
			if (!g.air[i].f.rssi_set) {
				g.air[i].f.rssi_set = true;
				g.air[i].f.rssi_dbm = g.default_rssi;
			}
			return RADIANT_RADIO_OK_RC;
		}
	}
	record_viol(FAKE_RADIO_VIOL_QUEUE_FULL, "air queue full");
	return RADIANT_RADIO_EBUSY;
}

int fake_radio_air_frame(radiant_time_t t_sync, const uint8_t *bytes, uint8_t len)
{
	struct fake_radio_air f;

	if (bytes == NULL || len == 0u || len > FAKE_RADIO_AIR_FRAME_MAX) {
		return RADIANT_RADIO_EINVAL;
	}
	fake_radio_air_init(&f);
	f.t_sync = t_sync;
	f.len = len;
	memcpy(f.bytes, bytes, len);
	return fake_radio_air_add(&f);
}

uint32_t fake_radio_air_master(radiant_time_t t_first, uint32_t period_us,
			       uint32_t count, const uint8_t *bytes,
			       uint8_t len)
{
	uint32_t queued = 0u;
	uint32_t i;

	for (i = 0u; i < count; i++) {
		radiant_time_t t = t_first + (radiant_time_t)period_us * (radiant_time_t)i;

		if (fake_radio_air_frame(t, bytes, len) != RADIANT_RADIO_OK_RC) {
			break;
		}
		queued++;
	}
	return queued;
}

/* Deterministic, so a failing noise test reproduces exactly. */
static uint32_t noise_rand(uint32_t *state)
{
	uint32_t x = *state;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;
	return x;
}

uint32_t fake_radio_air_noise(radiant_time_t t0, radiant_time_t t1, uint32_t count,
			      int8_t rssi_dbm)
{
	uint32_t state = 0x5EED0001u;
	uint32_t queued = 0u;
	uint32_t i;
	uint64_t span = (t1 > t0) ? (uint64_t)(t1 - t0) : 0u;

	for (i = 0u; i < count; i++) {
		struct fake_radio_air f;
		uint8_t b;

		fake_radio_air_init(&f);
		f.t_sync = t0;
		if (count > 1u && span > 0u) {
			f.t_sync = t0 + (radiant_time_t)((span * (uint64_t)i) /
						     (uint64_t)(count - 1u));
		}
		f.crc_bad = true;
		f.rssi_set = true;
		f.rssi_dbm = rssi_dbm;
		f.match = FAKE_RADIO_MATCH_NOISE;
		f.filter_index = (uint8_t)(i & 0xFFu);
		/* 12 bytes: the STATLEN Spike A ran the search configuration
		 * with, so a noise trigger is the same size as the real thing
		 * it is being mistaken for. */
		f.len = 12u;
		for (b = 0u; b < f.len; b++) {
			f.bytes[b] = (uint8_t)(noise_rand(&state) & 0xFFu);
		}
		if (fake_radio_air_add(&f) != RADIANT_RADIO_OK_RC) {
			break;
		}
		queued++;
	}
	return queued;
}

void fake_radio_air_clear(void)
{
	if (reject_from_callback()) {
		return;
	}
	memset(g.air, 0, sizeof(g.air));
}

uint32_t fake_radio_air_pending(void)
{
	uint32_t i;
	uint32_t n = 0u;

	for (i = 0u; i < FAKE_RADIO_AIR_MAX; i++) {
		if (g.air[i].used && !g.air[i].done) {
			n++;
		}
	}
	return n;
}

void fake_radio_set_default_rssi(int8_t dbm)
{
	g.default_rssi = dbm;
}

void fake_radio_set_noise(int8_t dbm)
{
	g.noise_set = true;
	g.noise_dbm = dbm;
}

void fake_radio_set_ed(uint8_t rf_index, int8_t min_dbm, int8_t mean_dbm)
{
	if (rf_index > RADIANT_RF_INDEX_MAX) {
		return;
	}
	g.ed_min[rf_index] = min_dbm;
	g.ed_mean[rf_index] = mean_dbm;
	g.ed_set[rf_index] = true;
}

void fake_radio_clear_ed(void)
{
	memset(g.ed_min, 0, sizeof(g.ed_min));
	memset(g.ed_mean, 0, sizeof(g.ed_mean));
	memset(g.ed_set, 0, sizeof(g.ed_set));
	g.ed_samples = FAKE_RADIO_ED_SAMPLES;
}

void fake_radio_set_ed_samples(uint16_t samples)
{
	g.ed_samples = samples;
}

void fake_radio_clear_noise(void)
{
	g.noise_set = false;
	g.noise_dbm = 0;
}

uint8_t fake_radio_build_ant_frame(uint8_t *out, uint16_t devnum,
				   uint8_t dev_type, uint8_t trans_type,
				   const uint8_t *payload8)
{
	uint8_t i;
	uint8_t n = 0u;

	if (out == NULL) {
		return 0u;
	}
	/* docs/ant-radio-link.md, confirmed byte for byte in
	 * docs/evidence/spike-a-results.md: A6 C5 | dl dh | dtype | ttype | 0x0A | 8 */
	out[n++] = 0xA6u;
	out[n++] = 0xC5u;
	out[n++] = (uint8_t)(devnum & 0xFFu);
	out[n++] = (uint8_t)((devnum >> 8) & 0xFFu);
	out[n++] = dev_type;
	out[n++] = trans_type;
	out[n++] = 0x0Au;
	for (i = 0u; i < 8u; i++) {
		out[n++] = (payload8 != NULL) ? payload8[i] : 0u;
	}
	return n;
}

/* ---------------------------------------------------------------------------
 * Matching a frame against the armed window
 * ---------------------------------------------------------------------------
 */

/* A wild_last filter accepts any final address byte - but only on a fake
 * whose caps claim filter_wildcard_dev, as on real hardware, so a test that
 * forgets the cap gets the stock behaviour rather than a silent wildcard. */
static bool filter_is_wild(const struct radiant_rx_filter *flt)
{
	return g.caps.filter_wildcard_dev && flt->wild_last;
}

static bool air_matches(const struct fake_radio_air *f, uint8_t *filter_index)
{
	uint8_t i;

	if (g.cur.kind != FAKE_RADIO_ARM_RX || g.cur.n_filters == 0u) {
		return false;
	}

	switch (f->match) {
	case FAKE_RADIO_MATCH_ADDR:
		if (f->len < g.cur.fmt.addr_len) {
			return false;
		}
		for (i = 0u; i < g.cur.n_filters; i++) {
			if (g.cur.filters[i].addr_len != g.cur.fmt.addr_len) {
				continue;
			}
			if (filter_is_wild(&g.cur.filters[i])) {
				if (memcmp(f->bytes, g.cur.filters[i].addr,
					   g.cur.fmt.addr_len - 1u) == 0) {
					*filter_index = i;
					return true;
				}
				continue;
			}
			if (memcmp(f->bytes, g.cur.filters[i].addr,
				   g.cur.fmt.addr_len) == 0) {
				*filter_index = i;
				return true;
			}
		}
		return false;
	case FAKE_RADIO_MATCH_INDEX:
		if (f->filter_index >= g.cur.n_filters) {
			return false;
		}
		*filter_index = f->filter_index;
		return true;
	case FAKE_RADIO_MATCH_NOISE:
		*filter_index = (uint8_t)(f->filter_index % g.cur.n_filters);
		return true;
	default:
		return false;
	}
}

enum air_fit {
	AIR_FIT_OK = 0,
	AIR_FIT_BADLEN,   /* the receiver would read the wrong number of bytes */
	AIR_FIT_OVERSIZE  /* longer than fmt->max_body_len: never delivered */
};

/*
 * Cut the queued byte stream at fmt->addr_len and check what remains against
 * the window's length rule. A mismatch is a CRC failure, not an error: a
 * receiver configured for the wrong body length reads the wrong bytes as its
 * CRC. This makes a len_bias mistake in the frame layer show up as loss in a
 * scheduler test rather than as nothing at all.
 */
static enum air_fit air_body(const struct fake_radio_air *f,
			     const uint8_t **body, uint8_t *body_len)
{
	const struct radiant_pkt_format *fmt = &g.cur.fmt;
	uint8_t avail;
	int32_t need;

	if (f->match == FAKE_RADIO_MATCH_NOISE) {
		/* A demodulator that locked onto noise produces bytes, not a
		 * well-formed body. Hand over what there is, bounded. */
		*body = f->bytes;
		*body_len = (f->len > fmt->max_body_len) ? fmt->max_body_len
							 : f->len;
		return AIR_FIT_OK;
	}

	if (f->len < fmt->addr_len) {
		return AIR_FIT_BADLEN;
	}
	avail = (uint8_t)(f->len - fmt->addr_len);
	if (avail > fmt->max_body_len) {
		return AIR_FIT_OVERSIZE;
	}

	*body = f->bytes + fmt->addr_len;
	*body_len = avail;

	if (fmt->len_mode == RADIANT_LEN_FIXED) {
		need = (int32_t)fmt->body_len;
	} else {
		if (fmt->len_offset >= avail) {
			return AIR_FIT_BADLEN;
		}
		need = (int32_t)(*body)[fmt->len_offset] +
		       (int32_t)fmt->len_bias;
	}
	if (need < 0 || need != (int32_t)avail) {
		return AIR_FIT_BADLEN;
	}
	return AIR_FIT_OK;
}

/* ---------------------------------------------------------------------------
 * The clock and the event pump
 * ---------------------------------------------------------------------------
 */

/*
 * Frames whose instant has passed with nobody to hear them. A frame the
 * armed window accepted is not missed while its delivery is still pending
 * (a frame's event lands after its t_sync: fake_radio_set_rx_frame_delay_us()
 * and the presets' frame tails), or the clock reaching that delivery would
 * count it missed and delivered both.
 */
static bool pending_delivery(const struct fake_radio_air *f)
{
	uint8_t fidx = 0u;

	return g.cur.kind == FAKE_RADIO_ARM_RX && f->t_sync >= g.cur.t_listen &&
	       f->t_sync <= g.cur.t_close && air_matches(f, &fidx);
}

static void mark_missed(radiant_time_t before)
{
	uint32_t i;

	for (i = 0u; i < FAKE_RADIO_AIR_MAX; i++) {
		if (g.air[i].used && !g.air[i].done &&
		    g.air[i].f.t_sync < before &&
		    !pending_delivery(&g.air[i].f)) {
			g.air[i].done = true;
			g.stats.air_missed++;
		}
	}
}

static void clock_to(radiant_time_t t)
{
	if (t <= g.now) {
		return;
	}
	g.now = t;
	mark_missed(g.now);
}

/*
 * When an empty window ends: past t_close by the receiver hold the backend
 * advertises (caps.rx_close_hold_us; the CC26x2 listens 508 us on, because
 * its end trigger stops sync search, not reception) and then the terminal's
 * delivery lag. The radio stays busy until then; acceptance stays
 * [t_open, t_close], so a frame inside the hold is not heard.
 */
static radiant_time_t rx_close_due(radiant_time_t t_close)
{
	const radiant_time_t after = (radiant_time_t)g.caps.rx_close_hold_us +
				     (radiant_time_t)g.rx_terminal_delay_us;

	return (RADIANT_TIME_NEVER - t_close < after) ? RADIANT_TIME_NEVER
						      : t_close + after;
}

/* Bytes of CRC the format carries on air. */
static uint32_t crc_bytes(const struct radiant_pkt_format *fmt)
{
	return ((uint32_t)fmt->crc.width_bits + 7u) / 8u;
}

/* A received frame's delivery lag past its t_sync: the knob's constant, or
 * on the hardware presets the rest of the frame on air (body and CRC, 8 us a
 * byte at 1 M) plus the ISR. */
static uint32_t frame_delay(const struct fake_radio_air *f)
{
	uint32_t tail_bytes;

	if (g.rx_frame_delay_fixed || !g.frame_tail_model) {
		return g.rx_frame_delay_us;
	}
	tail_bytes = ((f->len > g.cur.fmt.addr_len)
			      ? (uint32_t)(f->len - g.cur.fmt.addr_len) : 0u) +
		     crc_bytes(&g.cur.fmt);
	return tail_bytes * 8u + g.delay_isr_us;
}

static bool next_due(radiant_time_t *t_out, enum due_kind *kind_out,
		     int32_t *air_out)
{
	uint32_t i;
	radiant_time_t best = RADIANT_TIME_NEVER;
	radiant_time_t best_t_sync = RADIANT_TIME_NEVER;
	int32_t best_i = -1;

	*air_out = -1;

	/*
	 * A denied operation never occupies the radio, and that matters: every
	 * other forced terminal replaces the status of an operation that
	 * genuinely ran (a FAILED window held the receiver its whole duration),
	 * but DENIED means the request was accepted and never granted - the
	 * window never opened. Holding the radio until t_close anyway would let
	 * the scheduler wrongly fail to arm something else in that span, and a
	 * slot whose deadline falls there would expire as a manufactured MISS
	 * rather than a real one.
	 *
	 * Ends at t_open, not at the arm: a real denial is LATE (MPSL delivers
	 * SIGNAL_BLOCKED at or after the requested start), so t_open is the
	 * earliest a denial can honestly arrive while still occupying the
	 * core's slot for the same span it would on hardware.
	 *
	 * Transmit needs no case below: it's an instant (ends at t_fire
	 * already), so the ordinary path already models a denied one.
	 */
	if (g.cur.force_terminal_set &&
	    g.cur.force_terminal == RADIANT_RADIO_STATUS_DENIED) {
		switch (g.cur.kind) {
		case FAKE_RADIO_ARM_RX:
			*t_out = g.cur.t_open;
			*kind_out = DUE_CLOSE;
			return true;
		case FAKE_RADIO_ARM_ED:
			/* ed_done was set past the last index when the force
			 * was taken, so DUE_ED reports no measurement and goes
			 * straight to terminal - what an unheard sweep
			 * produces. Set elsewhere so this stays a pure query. */
			*t_out = g.cur.ed_t_start;
			*kind_out = DUE_ED;
			return true;
		default:
			break;
		}
	}

	if (g.cur.kind == FAKE_RADIO_ARM_TX) {
		*t_out = g.cur.t_fire + (radiant_time_t)g.cur.tx_delay_us;
		*kind_out = DUE_TX;
		return true;
	}
	if (g.cur.kind == FAKE_RADIO_ARM_ED) {
		/* The next index's dwell ends one dwell after the last. Once
		 * every index has reported, due time stops advancing, so the
		 * next dispatch is the terminal event with no gap - a sweep
		 * whose terminal arrived a dwell late would let a scheduler
		 * that overbooked the gap look correct. */
		uint32_t n = (uint32_t)(g.cur.ed_hi - g.cur.ed_lo) + 1u;
		uint32_t k = (g.cur.ed_done < n) ? (g.cur.ed_done + 1u) : n;

		*t_out = g.cur.ed_t_start +
			 (radiant_time_t)k * (radiant_time_t)g.cur.ed_dwell_us;
		*kind_out = DUE_ED;
		return true;
	}
	if (g.cur.kind != FAKE_RADIO_ARM_RX) {
		*kind_out = DUE_NONE;
		return false;
	}

	for (i = 0u; i < FAKE_RADIO_AIR_MAX; i++) {
		const struct fake_radio_air *f = &g.air[i].f;
		uint8_t fidx = 0u;

		if (!g.air[i].used || g.air[i].done) {
			continue;
		}
		/* Acceptance is judged on t_sync; only the delivery is late
		 * (fake_radio_set_rx_frame_delay_us()). */
		const radiant_time_t due = f->t_sync + frame_delay(f);

		if (due < g.now ||
		    f->t_sync < g.cur.t_listen || f->t_sync > g.cur.t_close) {
			continue;
		}
		if (!air_matches(f, &fidx)) {
			continue;
		}
		if (due < best || (due == best && f->t_sync < best_t_sync)) {
			best = due;
			best_t_sync = f->t_sync;
			best_i = (int32_t)i;
		}
	}

	/* A frame whose t_sync is exactly t_close is inside the window, so it
	 * is delivered before the window closes. */
	if (best_i >= 0) {
		*t_out = best;
		*kind_out = DUE_AIR;
		*air_out = best_i;
		return true;
	}
	*t_out = rx_close_due(g.cur.t_close);
	*kind_out = DUE_CLOSE;
	return true;
}

static void dispatch_air(int32_t idx)
{
	struct air_slot *s = &g.air[idx];
	const uint8_t *body = NULL;
	uint8_t body_len = 0u;
	uint8_t fidx = 0u;
	enum air_fit fit;
	bool crc_ok;
	bool terminal;
	enum radiant_radio_status status;
	uint32_t op = g.cur.op;
	int32_t arm_idx = g.cur.arm_idx;
	int8_t rssi;

	s->done = true;

	if (!air_matches(&s->f, &fidx)) {
		g.stats.air_missed++;
		return;
	}

	fit = air_body(&s->f, &body, &body_len);
	if (fit == AIR_FIT_OVERSIZE) {
		/* The HAL says max_body_len is an RX bound and anything longer
		 * is rejected, so the core never sees this at all. */
		g.stats.air_dropped_oversize++;
		return;
	}
	if (fit == AIR_FIT_BADLEN) {
		g.stats.air_dropped_len++;
	}

	crc_ok = !s->f.crc_bad && (fit == AIR_FIT_OK) &&
		 (s->f.match != FAKE_RADIO_MATCH_NOISE);

	if (!crc_ok && (g.cur.flags & RADIANT_RX_REPORT_CRC_FAIL) == 0u) {
		/* Off by default. The count is still kept, because it is what
		 * makes "unexplained loss" a number rather than a shrug. */
		g.stats.crc_fail_suppressed++;
		return;
	}

	status = crc_ok ? RADIANT_RADIO_STATUS_OK : RADIANT_RADIO_STATUS_CRC_FAIL;
	rssi = s->f.rssi_set ? s->f.rssi_dbm : g.default_rssi;

	/* RADIANT_RX_STOP_ON_FIRST closes the window on the first *accepted* frame;
	 * a CRC failure is not accepted, so a noise trigger must not close a
	 * tracked window (Spike A: search address triggers matcher on noise
	 * several times a second). */
	terminal = crc_ok && ((g.cur.flags & RADIANT_RX_STOP_ON_FIRST) != 0u);

	g.stats.air_delivered++;
	if (terminal) {
		mark_terminal(arm_idx, status);
		tune_credit(status);
		clear_cur();
	} else {
		struct fake_radio_arm *a = arm_at(arm_idx);

		if (a != NULL) {
			a->n_rx_events++;
		}
	}
	g_next_wild = (s->f.match == FAKE_RADIO_MATCH_ADDR &&
		       fidx < g.cur.n_filters &&
		       filter_is_wild(&g.cur.filters[fidx]) &&
		       g.cur.fmt.addr_len > 0u)
			      ? s->f.bytes[g.cur.fmt.addr_len - 1u] : 0u;
	deliver_rx(op, status, terminal, s->f.t_sync, fidx, body, body_len,
		   rssi, s->f.crc_rx_set, s->f.crc_rx, false);
}

static void dispatch(enum due_kind kind, int32_t air_idx)
{
	switch (kind) {
	case DUE_AIR:
		dispatch_air(air_idx);
		break;
	case DUE_CLOSE: {
		enum radiant_radio_status st = g.cur.force_terminal_set
						   ? g.cur.force_terminal
						   : RADIANT_RADIO_STATUS_TIMEOUT;
		end_op(st, 0u);
		break;
	}
	case DUE_TX: {
		enum radiant_radio_status st = g.cur.force_terminal_set
						   ? g.cur.force_terminal
						   : RADIANT_RADIO_STATUS_OK;
		end_op(st, g.cur.t_fire);
		break;
	}
	case DUE_ED: {
		uint32_t n = (uint32_t)(g.cur.ed_hi - g.cur.ed_lo) + 1u;
		uint8_t  rf;
		uint32_t op;
		int32_t  arm_idx;

		if (g.cur.ed_done >= n) {
			enum radiant_radio_status st =
				g.cur.force_terminal_set
					? g.cur.force_terminal
					: RADIANT_RADIO_STATUS_TIMEOUT;

			end_op(st, 0u);
			break;
		}

		rf = (uint8_t)(g.cur.ed_lo + g.cur.ed_done);
		op = g.cur.op;
		arm_idx = g.cur.arm_idx;
		g.cur.ed_done++;

		/*
		 * Zero samples means this dwell measured nothing, and the HAL
		 * forbids an OK event that claims otherwise - so no event is
		 * delivered for that index at all and the sweep moves on. A
		 * consumer has to survive a map with holes in it; that is what
		 * this models.
		 */
		if (g.ed_samples == 0u) {
			break;
		}
		{
			struct fake_radio_arm *a = arm_at(arm_idx);

			if (a != NULL) {
				a->n_rx_events++;
			}
		}
		deliver_ed(op, RADIANT_RADIO_STATUS_OK, false, rf,
			   g.ed_set[rf] ? g.ed_min[rf] : FAKE_RADIO_ED_MIN_DBM,
			   g.ed_set[rf] ? g.ed_mean[rf] : FAKE_RADIO_ED_MEAN_DBM,
			   g.ed_samples);
		break;
	}
	case DUE_NONE:
	default:
		break;
	}
}

static void run_until(radiant_time_t target)
{
	uint32_t guard = 0u;

	for (;;) {
		radiant_time_t due = RADIANT_TIME_NEVER;
		enum due_kind kind = DUE_NONE;
		int32_t air_idx = -1;

		if (!next_due(&due, &kind, &air_idx)) {
			break;
		}
		if (due > target) {
			break;
		}
		guard++;
		if (guard > FAKE_RADIO_ADVANCE_BUDGET) {
			record_viol(FAKE_RADIO_VIOL_ADVANCE_BUDGET,
				    "too many events in one advance");
			break;
		}
		clock_to(due);
		dispatch(kind, air_idx);
	}
	clock_to(target);
}

void fake_radio_set_origin(radiant_time_t t)
{
	if (reject_from_callback()) {
		return;
	}
	if (g.cur.kind != FAKE_RADIO_ARM_NONE || fake_radio_air_pending() > 0u) {
		record_viol(FAKE_RADIO_VIOL_ISR_HARNESS,
			    "set_origin with the radio busy or frames queued");
		return;
	}
	g.now = t;
}

void fake_radio_advance_to(radiant_time_t t)
{
	if (reject_from_callback()) {
		return;
	}
	if (t < g.now) {
		record_viol(FAKE_RADIO_VIOL_CLOCK_BACKWARDS,
			    "advance_to an instant already passed");
		return;
	}
	run_until(t);
}

void fake_radio_advance(uint64_t us)
{
	fake_radio_advance_to(g.now + (radiant_time_t)us);
}

void fake_radio_advance_past_frame(radiant_time_t t_sync)
{
	radiant_time_t due = t_sync;
	uint32_t i;

	for (i = 0u; i < FAKE_RADIO_AIR_MAX; i++) {
		if (g.air[i].used && !g.air[i].done &&
		    g.air[i].f.t_sync == t_sync &&
		    g.cur.kind == FAKE_RADIO_ARM_RX) {
			due = t_sync + (radiant_time_t)frame_delay(&g.air[i].f);
			break;
		}
	}
	fake_radio_advance_to(due + 1u);
}

void fake_radio_advance_past_tx(radiant_time_t t_sync)
{
	radiant_time_t due = t_sync;

	/* The transmit may be armed on the way (from a callback): reach its
	 * t_sync first, then its terminal. */
	if (!(g.cur.kind == FAKE_RADIO_ARM_TX && g.cur.t_sync_req == t_sync)) {
		fake_radio_advance_to(t_sync);
	}
	if (g.cur.kind == FAKE_RADIO_ARM_TX && g.cur.t_sync_req == t_sync) {
		due = g.cur.t_fire + (radiant_time_t)g.cur.tx_delay_us;
	}
	fake_radio_advance_to(due + 1u);
}

void fake_radio_advance_past_close(radiant_time_t t_close)
{
	radiant_time_t due = rx_close_due(t_close);

	fake_radio_advance_to((due == RADIANT_TIME_NEVER) ? due : due + 1u);
}

radiant_time_t fake_radio_next_due(void)
{
	radiant_time_t due = RADIANT_TIME_NEVER;
	enum due_kind kind = DUE_NONE;
	int32_t air_idx = -1;

	if (!next_due(&due, &kind, &air_idx)) {
		return RADIANT_TIME_NEVER;
	}
	return due;
}

bool fake_radio_step(void)
{
	radiant_time_t due = RADIANT_TIME_NEVER;
	enum due_kind kind = DUE_NONE;
	int32_t air_idx = -1;

	if (reject_from_callback()) {
		return false;
	}
	if (!next_due(&due, &kind, &air_idx)) {
		return false;
	}
	clock_to(due);
	dispatch(kind, air_idx);
	return true;
}

/* ---------------------------------------------------------------------------
 * Validation of an arm request
 * ---------------------------------------------------------------------------
 */

static void count_rc(int rc)
{
	switch (rc) {
	case RADIANT_RADIO_EINVAL:
		g.stats.rc_einval++;
		break;
	case RADIANT_RADIO_ENOTSUP:
		g.stats.rc_enotsup++;
		break;
	case RADIANT_RADIO_EBUSY:
		g.stats.rc_ebusy++;
		break;
	case RADIANT_RADIO_ETIME:
		g.stats.rc_etime++;
		break;
	case RADIANT_RADIO_ESTATE:
		g.stats.rc_estate++;
		break;
	default:
		break;
	}
	if (rc != RADIANT_RADIO_OK_RC) {
		g.stats.arms_rejected++;
	}
}

/*
 * Per-operation configuration is validated in full on every arm call, so
 * tracking, search and extension formats cannot contaminate each other: a
 * module that fills in half a struct and inherits the rest would produce a
 * subtly-wrong window on hardware rather than a failing one. A zero addr_len,
 * zero max_body_len, or a length rule that doesn't describe the body are all
 * rejected here, loudly, at the arm call.
 */
static int check_fmt(const struct radiant_pkt_format *fmt)
{
	if (fmt == NULL) {
		return RADIANT_RADIO_EINVAL;
	}
	if ((unsigned int)fmt->phy >= (unsigned int)RADIANT_PHY_COUNT) {
		return RADIANT_RADIO_EINVAL;
	}
	if (!phy_supported(fmt->phy)) {
		return RADIANT_RADIO_ENOTSUP;
	}
	if (fmt->addr_len < 2u || fmt->addr_len > RADIANT_RADIO_ADDR_MAX) {
		return RADIANT_RADIO_EINVAL;
	}
	if (fmt->max_body_len == 0u || fmt->max_body_len > RADIANT_RADIO_BODY_MAX) {
		return RADIANT_RADIO_EINVAL;
	}
	if (fmt->max_body_len > g.caps.max_body_len) {
		return RADIANT_RADIO_ENOTSUP;
	}
	switch (fmt->len_mode) {
	case RADIANT_LEN_FIXED:
		if (fmt->body_len == 0u || fmt->body_len > fmt->max_body_len) {
			return RADIANT_RADIO_EINVAL;
		}
		break;
	case RADIANT_LEN_FROM_BODY:
		if (fmt->len_offset >= fmt->max_body_len) {
			return RADIANT_RADIO_EINVAL;
		}
		break;
	default:
		return RADIANT_RADIO_EINVAL;
	}
	/* The mock computes no CRC - a queued frame simply says whether its CRC
	 * was good - but it still refuses a width it could not have produced,
	 * so an unset crc block is caught here rather than believed. */
	if (fmt->crc.width_bits != 0u && fmt->crc.width_bits != 16u) {
		return RADIANT_RADIO_ENOTSUP;
	}
	return RADIANT_RADIO_OK_RC;
}

static int8_t clamp_dbm(int8_t dbm)
{
	if (dbm < g.caps.tx_power_min_dbm) {
		return g.caps.tx_power_min_dbm;
	}
	if (dbm > g.caps.tx_power_max_dbm) {
		return g.caps.tx_power_max_dbm;
	}
	return dbm;
}

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
static void fbk_prune(void)
{
	for (uint32_t i = 0u; i < FBK_N; i++) {
		if (g.bk[i].used && (int32_t)i != g.cur_bk &&
		    g.bk[i].close + (radiant_time_t)g.bk[i].follow_on_us < g.now) {
			g.bk[i].used = false;
		}
	}
}

static radiant_time_t fbk_lo(radiant_time_t open);

static uint32_t fbk_sessions_used(void)
{
	uint32_t n = 0u;

	/* Counted as the gate does: the timeslot carrying the armed operation
	 * has started, so its slot already takes the next request. */
	const bool started = g.count_chunks && g.cur.kind == FAKE_RADIO_ARM_RX &&
			     g.now >= fbk_lo(g.cur.t_open);

	for (uint32_t i = 0u; i < FBK_N; i++) {
		n += (g.bk[i].used && !(started && (int32_t)i == g.cur_bk)) ? 1u : 0u;
	}
	if (g.cur.kind != FAKE_RADIO_ARM_NONE && g.cur_bk < 0 && !started &&
	    !(g.count_chunks && g.cur_rides)) {
		n++;
	}
	return n;
}

/* The strict arbiter's view of a request's air: the gate's head margin before
 * it, and its tail and end margins plus MPSL's own guard after it. */
static radiant_time_t fbk_lo(radiant_time_t open)
{
	return (open > (radiant_time_t)g.arb_head_us) ? open - (radiant_time_t)g.arb_head_us
						      : 0u;
}

static radiant_time_t fbk_hi(radiant_time_t close, uint32_t follow_on_us)
{
	return close + (radiant_time_t)follow_on_us + (radiant_time_t)g.arb_tail_us;
}

static bool fbk_air_overlaps(radiant_time_t a_open, radiant_time_t a_close, uint32_t a_fo,
			     radiant_time_t b_open, radiant_time_t b_close, uint32_t b_fo)
{
	return fbk_lo(a_open) < fbk_hi(b_close, b_fo) &&
	       fbk_lo(b_open) < fbk_hi(a_close, a_fo);
}

/* Air the other stack holds (fake_radio_book_other()). */
static bool fbk_other_has(radiant_time_t open, radiant_time_t close, uint32_t fo)
{
	radiant_time_t lo = fbk_lo(open);

	if (g.other_every_us == 0u) {
		return false;
	}
	return lo % g.other_every_us < g.other_len_us ||
	       lo / g.other_every_us != fbk_hi(close, fo) / g.other_every_us;
}

/* The booking whose air holds a fixed operation's, or -1. Of either kind:
 * gate_acquire() asks only that both are of the fixed class, and a booking always
 * is (radiant.gate, test_d2_a_transmit_takes_a_tracked_windows_booking). */
static int32_t fbk_match(radiant_time_t open, radiant_time_t close, uint16_t follow_on_us)
{
	if (!g.caps.booking) {
		return -1;
	}
	fbk_prune();
	for (uint32_t i = 0u; i < FBK_N; i++) {
		if (g.bk[i].used && open >= g.bk[i].open &&
		    close + (radiant_time_t)follow_on_us <=
			    g.bk[i].close + (radiant_time_t)g.bk[i].follow_on_us) {
			return (int32_t)i;
		}
	}
	return -1;
}

/* radiant_radio_nrf_gate_mpsl.c's HEAD_MARGIN_US and TAIL_MARGIN_US. */
#define FBK_HEAD_US 250u
#define FBK_TAIL_US 250u

/* radiant_radio_nrf.c: preamble and address in front of a t_sync, with the ramp's
 * 40 us, and body and CRC behind it. */
static uint32_t fbk_frame_head(uint8_t addr_len)
{
	return 40u + (1u + (uint32_t)addr_len) * 8u;
}

static uint32_t fbk_frame_tail(uint8_t body_len)
{
	return ((uint32_t)body_len + 2u) * 8u;
}

/* gate_acquire()'s first question, before any booking: does the grant that is
 * running now hold this frame to its end? Or does the test say that air is held
 * up to `end`, the operation's last instant (fake_radio_set_held_until(): a grant
 * MPSL has extended, which this file does not model)? */
static bool fbk_in_grant(radiant_time_t from, radiant_time_t to, radiant_time_t end)
{
	if (g.caps.booking && g.held_until != 0u && end <= g.held_until) {
		return true;
	}
	return g.caps.booking && g.grant_end != 0u && g.now >= g.grant_lo &&
	       from >= g.now && to + FBK_TAIL_US <= g.grant_end;
}

/* An accepted operation that is not served from the running grant gets one of its
 * own: its booking's air, or its frame and follow-on. */
static void fbk_grant(int32_t bk, radiant_time_t from, radiant_time_t to,
		      uint16_t follow_on_us)
{
	if (g.arm_in_grant) {
		return;
	}
	if (bk >= 0) {
		from = (from < g.bk[bk].open) ? from : g.bk[bk].open;
		to = g.bk[bk].close + g.bk[bk].tail_us;
		follow_on_us = g.bk[bk].follow_on_us;
	}
	g.grant_lo = (from > FBK_HEAD_US) ? from - FBK_HEAD_US : 0u;
	g.grant_end = to + (radiant_time_t)follow_on_us + FBK_TAIL_US;
}

/* The lead an arm needs on a booking backend: the in-grant lead inside a
 * booking, the elastic lead for an elastic window, otherwise the ordinary
 * test. Sets *denied for an arm into a booking the arbiter refused. */
static bool fbk_too_late(radiant_time_t open, radiant_time_t close,
			 uint16_t follow_on_us, bool elastic,
			 bool *denied, int32_t *bk_out);
#endif

/* `end` is the operation's last instant: inside the previous arm's reserve, the
 * in-grant lead applies instead, as on an arbitrated backend holding that air.
 * Unchanged wherever min_arm_lead_in_grant_us is 0 (every preset). */
static uint32_t lead_for(radiant_time_t end)
{
	bool reserve = true;

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	/* This backend's reserve is a grant, which does not move with each arm. */
	if (g.arm_in_grant && g.caps.min_arm_lead_in_grant_us != 0u) {
		return g.caps.min_arm_lead_in_grant_us;
	}
	reserve = !g.caps.booking;
#endif
	if (reserve && g.caps.min_arm_lead_in_grant_us != 0u && g.reserve_end != 0u &&
	    end <= g.reserve_end) {
		return g.caps.min_arm_lead_in_grant_us;
	}
	if (g.caps.min_arm_lead_in_grant_us != 0u && g.held_until != 0u &&
	    end <= g.held_until) {
		return g.caps.min_arm_lead_in_grant_us;
	}
	return g.caps.min_arm_lead_us;
}

/* A bounded window's: caps.min_arm_lead_rx_us where it is the shorter (ADR 0021
 * decision 16). */
static uint32_t lead_for_rx(radiant_time_t end)
{
	const uint32_t lead = lead_for(end);

#if defined(CONFIG_RADIANT_SCHED_RX_SHORT_LEAD)
	if (g.caps.min_arm_lead_rx_us != 0u && g.caps.min_arm_lead_rx_us < lead) {
		return g.caps.min_arm_lead_rx_us;
	}
#endif
	return lead;
}

/* The model behind fake_radio_arm_floor_us(), before the cap at the lead. */
static uint32_t floor_raw(enum fake_radio_arm_kind kind,
			  const struct radiant_pkt_format *fmt,
			  uint8_t addr_len, uint8_t rf_index)
{
	const bool tx = (kind == FAKE_RADIO_ARM_TX);

	if (kind == FAKE_RADIO_ARM_ED || fmt == NULL) {
		return UINT32_MAX;
	}
	switch (g.floor_model) {
	case FLOOR_NRF: {
		/* radiant_radio_nrf.c air_lead_us() (+ T_SYNC_CAL_TX_US 1). */
		uint32_t air = (fmt->phy == RADIANT_PHY_LR_CODED)
				       ? 40u + 80u + 256u
				       : 40u + (1u + (uint32_t)addr_len) * 8u;

		return air + (tx ? 1u : 0u);
	}
	case FLOOR_CC26XX: {
		/* radiant_radio_cc26xx.c ARM_FLOOR_US, TX_ARM_FLOOR_US at the
		 * shipped TX_TIME_CAL_US (+100), FS_SETTLE_US on a retune. */
		uint32_t f = 150u;

		if (tx) {
			int32_t start = (int32_t)((1u + (uint32_t)addr_len) * 8u) +
					150 - 100;

			f += (start > 0) ? (uint32_t)start : 0u;
		}
		if (rf_index != g.tuned_rf) {
			f += 250u;
		}
		return f;
	}
	case FLOOR_LEAD:
	default:
		return UINT32_MAX;
	}
}

/*
 * The arm-time test the real backends make: refuse (true, ETIME) only inside
 * the hardware floor g.arm_floor_us (set by the arm call), never above the
 * lead that applies. Between the floor and the lead the arm is accepted and
 * marked inside the lead.
 */
static bool refuse_late_lead(radiant_time_t t, uint32_t lead)
{
	uint32_t fl = (g.arm_floor_us < lead) ? g.arm_floor_us : lead;

	if (t >= g.now + (radiant_time_t)lead) {
		return false;
	}
	if (t < g.now + (radiant_time_t)fl) {
		return true;
	}
	g.arm_inside_lead = true;
	return false;
}

static bool refuse_late(radiant_time_t t, radiant_time_t end)
{
	return refuse_late_lead(t, lead_for_rx(end));
}

/* A transmit's: caps.min_arm_lead_tx_us where it is the shorter (EC plan 3a,
 * the MPSL gate's adaptive lead), as the backend would place it. */
static bool refuse_late_tx(radiant_time_t t)
{
	uint32_t lead = lead_for(t);

#if defined(CONFIG_RADIANT_SCHED_TX_SHORT_LEAD)
	if (g.caps.min_arm_lead_tx_us != 0u && g.caps.min_arm_lead_tx_us < lead) {
		lead = g.caps.min_arm_lead_tx_us;
	}
#endif
	return refuse_late_lead(t, lead);
}

/* Book-keeping for an accepted arm the floor test passed inside the lead. */
static void note_arm_accepted(struct fake_radio_arm *rec, uint8_t rf_index)
{
	(void)rf_index;
	if (g.arm_inside_lead) {
		g.stats.arms_inside_lead++;
		rec->inside_lead = true;
		/* The backend serves it, but the core subtracts the lead itself
		 * when it plans, so reaching here is a planning bug unless the
		 * test pushed the arm into the band on purpose. Recorded as a
		 * violation so every suite's viol_count() == 0 teardown catches
		 * it, as finish()'s rc_etime == 0 did before the floor model. */
		if (!g.allow_inside_lead) {
			record_viol(FAKE_RADIO_VIOL_INSIDE_LEAD,
				    "armed inside caps.min_arm_lead_us");
		}
	}
}

/*
 * The CC26x2's synthesiser channel is credited only once the operation that
 * retuned it ran (radiant_radio_cc26xx.c tuned_rf_resolve(): the chained FS
 * DONE_OK and the op ran). An operation denied, or aborted before its start,
 * leaves tuned_rf as it was. Called with the terminal status before the
 * operation is cleared.
 */
static void tune_credit(enum radiant_radio_status status)
{
	if (g.cur.kind != FAKE_RADIO_ARM_RX && g.cur.kind != FAKE_RADIO_ARM_TX) {
		return;
	}
	if (status == RADIANT_RADIO_STATUS_DENIED ||
	    (status == RADIANT_RADIO_STATUS_ABORTED && g.now < g.cur.t_start)) {
		return;
	}
	g.tuned_rf = g.cur.tune_rf;
}

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
static bool fbk_too_late(radiant_time_t open, radiant_time_t close,
			 uint16_t follow_on_us, bool elastic,
			 bool *denied, int32_t *bk_out)
{
	uint32_t ig = (g.caps.min_arm_lead_in_grant_us != 0u)
			      ? g.caps.min_arm_lead_in_grant_us
			      : g.caps.min_arm_lead_us;
	int32_t  i;

	*denied = false;
	*bk_out = -1;
	/* The running grant first, as gate_acquire(): a reply window, an R1
	 * neighbour joined to the booking in front of it, or a scan chunk in a
	 * booked tail (ADR 0021 decision 5), whatever became of a booking over
	 * the same air. */
	if (g.arm_in_grant) {
		if (refuse_late_lead(open, ig)) {
			return true;
		}
		if (elastic) {
			g.bstats.tail_arms++;
		} else {
			g.bstats.rides++;
		}
		return false;
	}
	/* The gate never serves a scan chunk from a booking: another class. */
	i = elastic ? -1 : fbk_match(open, close, follow_on_us);
	if (i >= 0) {
		if (g.bk[i].refused) {
			g.bk[i].used = false;
			g.bstats.denied++;
			*denied = true;
			return false;
		}
		*bk_out = i;
		return open < g.now + (radiant_time_t)ig;
	}
	if (elastic && g.count_chunks &&
	    fbk_sessions_used() >= ((g.book_sessions != 0u) ? g.book_sessions : 2u)) {
		g.bstats.chunk_no_session++;
		*denied = true;
		return false;
	}
	if (elastic && g.caps.booking && g.caps.min_arm_lead_elastic_us != 0u) {
		return open < g.now + (radiant_time_t)g.caps.min_arm_lead_elastic_us;
	}
	/* Strict arbiter: a fixed arm at the in-grant lead that no held air
	 * covers (a joiner whose cover was refused) is the gate's too-near
	 * refusal, DENIED rather than ETIME: the instant is reachable, the air
	 * is not. */
	if (!elastic && g.caps.booking && g.arb_tail_us != 0u &&
	    open >= g.now + (radiant_time_t)ig &&
	    open < g.now + (radiant_time_t)lead_for_rx(close)) {
		*denied = true;
		return false;
	}
	return refuse_late(open, close);
}

/* The gate's too-near floor for a transmit of its own: three quarters of the
 * lead it advertises for one (PLACE_MIN_US, SHORT_MIN_US). */
static bool fbk_too_near_tx(radiant_time_t t)
{
	uint32_t lead = g.caps.min_arm_lead_us;

#if defined(CONFIG_RADIANT_SCHED_TX_SHORT_LEAD)
	if (g.caps.min_arm_lead_tx_us != 0u && g.caps.min_arm_lead_tx_us < lead) {
		lead = g.caps.min_arm_lead_tx_us;
	}
#endif
	return t < g.now + (radiant_time_t)((lead * 3u) / 4u);
}

int radiant_radio_book(const struct radiant_rx_req *rx,
		       const struct radiant_tx_req *tx)
{
	radiant_time_t open;
	radiant_time_t close;
	uint16_t       fo;
	uint32_t       i;
	int32_t        have;

	isr_tick();
	g.bstats.calls++;
	if (!g.caps.booking) {
		return RADIANT_RADIO_ENOTSUP;
	}
	if (g.lc != LC_ENABLED) {
		return RADIANT_RADIO_ESTATE;
	}
	if ((rx == NULL) == (tx == NULL)) {
		return RADIANT_RADIO_EINVAL;
	}
	if (rx != NULL) {
		if (rx->fmt == NULL || rx->t_close < rx->t_open ||
		    (rx->flags & RADIANT_RX_ELASTIC) != 0u) {
			return RADIANT_RADIO_EINVAL;
		}
		open = rx->t_open;
		close = rx->t_close;
		fo = (uint16_t)(rx->follow_on_us + rx->book_tail_us);
	} else {
		open = tx->t_sync_at;
		close = tx->t_sync_at;
		fo = (uint16_t)(tx->follow_on_us + tx->book_tail_us);
	}
	have = fbk_match(open, close, fo);
	if (have >= 0 && !g.bk[have].refused) {
		return RADIANT_RADIO_OK_RC; /* already booked */
	}
	if (fbk_sessions_used() >= ((g.book_sessions != 0u) ? g.book_sessions : 2u)) {
		g.bstats.busy++;
		return RADIANT_RADIO_EBUSY;
	}
	/* A booking is placed with a full lead or not at all - the gate's
	 * PLACE_MIN_US is three quarters of its advertised lead. */
	if (open < g.now + (radiant_time_t)((g.caps.min_arm_lead_us * 3u) / 4u)) {
		g.bstats.near++;
		return RADIANT_RADIO_EDENIED;
	}
	for (i = 0u; i < FBK_N; i++) {
		if (!g.bk[i].used) {
			break;
		}
	}
	if (i >= FBK_N) {
		g.bstats.busy++;
		return RADIANT_RADIO_EBUSY;
	}
	g.bk[i].used = true;
	g.bk[i].open = open;
	g.bk[i].close = close;
	g.bk[i].follow_on_us = fo;
	g.bk[i].tail_us = (uint8_t)fbk_frame_tail((rx != NULL) ? rx->fmt->body_len
							       : tx->body_len);
	g.bk[i].refused = false;
	if (g.bstats.placed == 0u || fo < g.bstats.fo_min) {
		g.bstats.fo_min = fo;
	}
	if (fo > g.bstats.fo_max) {
		g.bstats.fo_max = fo;
	}
	/* First come, first served (Phase 0c F2): air another live booking
	 * already holds, its follow-on and tail included, is refused. */
	for (uint32_t k = 0u; k < FBK_N; k++) {
		if (k != i && g.bk[k].used && !g.bk[k].refused &&
		    (g.arb_tail_us != 0u
			     ? fbk_air_overlaps(open, close, fo, g.bk[k].open,
						g.bk[k].close, g.bk[k].follow_on_us)
			     : (open <= g.bk[k].close +
						(radiant_time_t)g.bk[k].follow_on_us &&
				close + (radiant_time_t)fo >= g.bk[k].open))) {
			g.bk[i].refused = true;
			g.bstats.overlaps++;
		}
	}
	/* Strict: and the air the current fixed request holds. */
	if (!g.bk[i].refused && g.arb_tail_us != 0u &&
	    ((g.held_hi > g.now && fbk_lo(open) < g.held_hi &&
	      g.held_lo < fbk_hi(close, fo)) ||
	     fbk_other_has(open, close, fo))) {
		g.bk[i].refused = true;
		g.bstats.overlaps++;
	}
	if (g.bk[i].refused) {
		/* Counted above. */
	} else if (g.cur.kind == FAKE_RADIO_ARM_RX && g.cur_elastic &&
	    g.cur.t_open <= open && g.cur.t_close >= open) {
		/* F2 layout B: the elastic grant already holds this instant. */
		g.bk[i].refused = true;
		g.bstats.layout_b++;
	} else if (g.book_refuse_left > 0u) {
		g.book_refuse_left--;
		g.bk[i].refused = true;
	} else if (g.book_refuse_long_left > 0u &&
		   close + (radiant_time_t)fo - open > (radiant_time_t)g.book_refuse_long_us) {
		/* Refused at its full length. One asking for air past its
		 * follow-on is placed again at plain length, as the gate does, and
		 * fits wherever the longer one would have; any other is refused. */
		g.book_refuse_long_left--;
		if (rx != NULL && rx->book_tail_us != 0u &&
		    close + (radiant_time_t)rx->follow_on_us - open <=
			    (radiant_time_t)g.book_refuse_long_us) {
			g.bk[i].follow_on_us = rx->follow_on_us;
			g.bstats.replaced++;
		} else {
			g.bk[i].refused = true;
		}
	}
	g.bstats.placed++;
	return RADIANT_RADIO_OK_RC;
}

/* The same refusal for a fresh fixed request: refused outright, as the gate
 * denies a refused ROLE_OP request. */
static bool fbk_refuse_long_fresh(radiant_time_t open, radiant_time_t close, uint16_t fo)
{
	if (g.book_refuse_long_left == 0u ||
	    close + (radiant_time_t)fo - open <= (radiant_time_t)g.book_refuse_long_us) {
		return false;
	}
	g.book_refuse_long_left--;
	return true;
}

void fake_radio_book_arbiter(uint32_t head_us, uint32_t tail_us)
{
	g.arb_head_us = head_us;
	g.arb_tail_us = tail_us;
}

void fake_radio_book_arbiter_tx(bool on) { g.arb_tx = on; }
void fake_radio_book_other(uint32_t every_us, uint32_t len_us)
{
	g.other_every_us = every_us;
	g.other_len_us = len_us;
}

void fake_radio_book_sessions(uint32_t n) { g.book_sessions = n; }
void fake_radio_book_count_chunks(bool on) { g.count_chunks = on; }
bool fake_radio_book_due_within(uint32_t us)
{
	for (uint32_t i = 0u; i < FBK_N; i++) {
		if (g.bk[i].used && !g.bk[i].refused && (int32_t)i != g.cur_bk &&
		    g.bk[i].open > g.now && g.bk[i].open <= g.now + (radiant_time_t)us) {
			return true;
		}
	}
	return false;
}
void fake_radio_book_refuse_next(uint32_t n) { g.book_refuse_left = n; }
void fake_radio_book_refuse_long(uint32_t longer_than_us, uint32_t n)
{
	g.book_refuse_long_us = longer_than_us;
	g.book_refuse_long_left = n;
}
const struct fake_radio_book_stats *fake_radio_book_stats(void) { return &g.bstats; }
void fake_radio_fire_book_due(void)
{
	if (g.cbs.book_due != NULL) {
		g.cbs.book_due(g.user);
	}
}
#endif

static void set_reserve(radiant_time_t end, uint16_t follow_on_us)
{
	g.reserve_end = (follow_on_us != 0u) ? end + (radiant_time_t)follow_on_us
					     : 0u;
}

/* ---------------------------------------------------------------------------
 * HAL: lifecycle
 * ---------------------------------------------------------------------------
 */

int radiant_radio_init(const struct radiant_radio_cbs *cbs, void *user)
{
	isr_tick();
	if (g.in_cb) {
		record_viol(FAKE_RADIO_VIOL_ISR_LIFECYCLE,
			    "radiant_radio_init() from a callback");
		return RADIANT_RADIO_ESTATE;
	}
	/* NULL rx/tx entries stay legal HERE, unlike on the real backends (HAL
	 * EINVAL): a test double, so a suite that asserts on the event log can
	 * leave a callback out (fake_radio.h's example, fake_radio_bring_up()). */
	if (cbs == NULL) {
		return RADIANT_RADIO_EINVAL;
	}
	/* Once per fake_radio_reset(), as nRF and TI allow once per boot. */
	if (g.lc != LC_DOWN) {
		return RADIANT_RADIO_ESTATE;
	}
	g.cbs = *cbs;
	g.user = user;
	clear_cur();
	g.nested_abort = false;
	g.lc = LC_INIT;
	return RADIANT_RADIO_OK_RC;
}

int radiant_radio_enable(void)
{
	isr_tick();
	if (g.in_cb) {
		record_viol(FAKE_RADIO_VIOL_ISR_LIFECYCLE,
			    "radiant_radio_enable() from a callback");
		return RADIANT_RADIO_ESTATE;
	}
	if (g.lc == LC_DOWN) {
		return RADIANT_RADIO_ESTATE;
	}
	g.lc = LC_ENABLED;
	/* The CC26x2's enable tunes the synthesiser to the ANT+ channel. */
	g.tuned_rf = RADIANT_RF_INDEX_ANT_PLUS;
	return RADIANT_RADIO_OK_RC;
}

int radiant_radio_disable(void)
{
	isr_tick();
	if (g.in_cb) {
		record_viol(FAKE_RADIO_VIOL_ISR_LIFECYCLE,
			    "radiant_radio_disable() from a callback");
		return RADIANT_RADIO_ESTATE;
	}
	if (g.lc == LC_DOWN) {
		return RADIANT_RADIO_ESTATE;
	}
	if (g.cur.kind != FAKE_RADIO_ARM_NONE) {
		end_op(RADIANT_RADIO_STATUS_ABORTED, 0u);
	}
	g.lc = LC_INIT;
	return RADIANT_RADIO_OK_RC;
}

radiant_time_t radiant_radio_now(void)
{
	isr_tick();
	return g.now;
}

radiant_time_t radiant_radio_held_until(void)
{
	isr_tick();
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	/* gate_held_until(), unless a test says what is held. */
	if (g.held_until == 0u && g.caps.booking && g.now >= g.grant_lo &&
	    g.grant_end > (radiant_time_t)FBK_TAIL_US) {
		return g.grant_end - (radiant_time_t)FBK_TAIL_US;
	}
#endif
	return g.held_until;
}

void fake_radio_set_held_until(radiant_time_t t)
{
	g.held_until = t;
}

/* ---------------------------------------------------------------------------
 * HAL: arming
 * ---------------------------------------------------------------------------
 */

static void take_pending_force(void);

/* True if this span exceeds what the configured caps.max_window_us allows. 0 is
 * unbounded and is what both presets report, so this is inert unless a suite
 * asks for a ceiling. */
static bool window_over_cap(radiant_time_t t_open, radiant_time_t t_close)
{
	if (g.caps.max_window_us == 0u || t_close <= t_open) {
		return false;
	}
	return (t_close - t_open) > (radiant_time_t)g.caps.max_window_us;
}

static int arm_preflight(void)
{
	g.arm_inside_lead = false;
	g.arm_floor_us = UINT32_MAX;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	g.arm_in_grant = false;
#endif
	if (g.lc != LC_ENABLED) {
		return RADIANT_RADIO_ESTATE;
	}
	if (g.force_arm_n > 0u) {
		int rc = g.force_arm_rc;

		g.force_arm_n--;
		if (g.force_arm_n == 0u) {
			g.force_arm_rc = RADIANT_RADIO_OK_RC;
		}
		if (rc != RADIANT_RADIO_OK_RC) {
			g.stats.rc_forced++;
			/* Not fake_radio_advance*(): that dispatches due events and
			 * refuses callback context, and this is the middle of an arm
			 * call. The clock only moves; nothing is delivered. */
			if (g.force_arm_cost_us != 0u) {
				clock_to(g.now + (radiant_time_t)g.force_arm_cost_us);
			}
			return rc;
		}
	}
	if (g.cur.kind != FAKE_RADIO_ARM_NONE) {
		return RADIANT_RADIO_EBUSY;
	}
	if (!caps_modellable()) {
		return RADIANT_RADIO_ENOTSUP;
	}
	return RADIANT_RADIO_OK_RC;
}

static uint32_t alloc_op(void)
{
	g.next_op++;
	if (g.next_op == 0u) {
		/* 0 is "no operation" in every event comparison the core will
		 * write, so it is never handed out. */
		g.next_op = 1u;
	}
	return g.next_op;
}

int radiant_radio_tx(const struct radiant_tx_req *req, uint32_t *op)
{
	struct fake_radio_arm *rec;
	int32_t rec_idx;
	int rc;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	radiant_time_t tx_from = 0u; /* the frame's air, as the gate is asked for it */
	radiant_time_t tx_to = 0u;
#endif

	isr_tick();

	rec = new_arm_record(FAKE_RADIO_ARM_TX, &rec_idx);

	if (req == NULL || op == NULL) {
		rec->rc = RADIANT_RADIO_EINVAL;
		count_rc(rec->rc);
		return rec->rc;
	}

	rec->rf_index = req->rf_index;
	rec->power = req->power;
	rec->t_sync_at = req->t_sync_at;
	rec->follow_on_us = req->follow_on_us;
	if (req->fmt != NULL) {
		rec->fmt = *req->fmt;
	}
	rec->addr_len = req->addr_len;
	if (req->addr_len <= RADIANT_RADIO_ADDR_MAX) {
		memcpy(rec->addr, req->addr, req->addr_len);
	}
	rec->body_len = req->body_len;
	if (req->body != NULL && req->body_len > 0u &&
	    req->body_len <= RADIANT_RADIO_BODY_MAX) {
		memcpy(rec->body, req->body, req->body_len);
	}

	rc = arm_preflight();
	if (rc == RADIANT_RADIO_OK_RC) {
		rc = check_fmt(req->fmt);
	}
	if (rc == RADIANT_RADIO_OK_RC && req->rf_index > RADIANT_RF_INDEX_MAX) {
		rc = RADIANT_RADIO_EINVAL;
	}
	if (rc == RADIANT_RADIO_OK_RC) {
		/* No address, no transmit - keeps the mock as strict as the
		 * real backend has to be. */
		if (req->addr_len != req->fmt->addr_len ||
		    req->addr_len > RADIANT_RADIO_ADDR_MAX) {
			rc = RADIANT_RADIO_EINVAL;
		}
	}
	if (rc == RADIANT_RADIO_OK_RC) {
		if (req->body == NULL || req->body_len == 0u ||
		    req->body_len > req->fmt->max_body_len ||
		    req->body_len > RADIANT_RADIO_BODY_MAX) {
			rc = RADIANT_RADIO_EINVAL;
		}
	}
	if (rc == RADIANT_RADIO_OK_RC) {
		/* The body the core hands over must already agree with the
		 * format's own length rule. A backend cannot fix this up: it
		 * DMAs the bytes it was given. */
		if (req->fmt->len_mode == RADIANT_LEN_FIXED) {
			if (req->body_len != req->fmt->body_len) {
				rc = RADIANT_RADIO_EINVAL;
			}
		} else {
			int32_t declared;

			if (req->fmt->len_offset >= req->body_len) {
				rc = RADIANT_RADIO_EINVAL;
			} else {
				declared =
					(int32_t)req->body[req->fmt->len_offset] +
					(int32_t)req->fmt->len_bias;
				if (declared != (int32_t)req->body_len) {
					rc = RADIANT_RADIO_EINVAL;
				}
			}
		}
	}
	if (rc == RADIANT_RADIO_OK_RC) {
		g.arm_floor_us = floor_raw(FAKE_RADIO_ARM_TX, req->fmt,
					   req->addr_len, req->rf_index);
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
		/* T_SYNC_CAL_TX_US is the 1. */
		tx_from = req->t_sync_at - (fbk_frame_head(req->addr_len) + 1u);
		tx_to = req->t_sync_at + fbk_frame_tail(req->body_len);
		g.arm_in_grant = fbk_in_grant(tx_from, tx_to, req->t_sync_at);
#endif
		if (req->t_sync_at == RADIANT_TIME_NEVER) {
			rc = RADIANT_RADIO_EINVAL;
		} else if (refuse_late_tx(req->t_sync_at)) {
			/* A backend never silently transmits late: a late
			 * master frame lands in the next slot and is worse
			 * than no frame at all. */
			rc = RADIANT_RADIO_ETIME;
		}
	}
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	/* In gate_acquire()'s order: a transmit that fits the air a grant still
	 * holds rides it, whatever became of a booking of its own; else one
	 * inside a booking's air is served by that booking or refused with it;
	 * else it is a fresh request, which only the strict arbiter with
	 * fake_radio_book_arbiter_tx() judges. */
	const bool rides = g.arm_in_grant;
	int32_t tx_bk = -1;

	if (rc == RADIANT_RADIO_OK_RC && !rides) {
		tx_bk = fbk_match(req->t_sync_at, req->t_sync_at, req->follow_on_us);
	}
	if (tx_bk >= 0) {
		if (g.bk[tx_bk].refused) {
			g.bk[tx_bk].used = false;
			g.bstats.denied++;
			rc = RADIANT_RADIO_EDENIED;
		} else {
			g.held_lo = fbk_lo(g.bk[tx_bk].open);
			g.held_hi = fbk_hi(g.bk[tx_bk].close, g.bk[tx_bk].follow_on_us);
			g.bstats.hits++;
		}
	} else if (rc == RADIANT_RADIO_OK_RC && !rides && g.arb_tx && g.arb_tail_us != 0u) {
		bool taken = fbk_other_has(req->t_sync_at, req->t_sync_at,
					   req->follow_on_us);

		for (uint32_t k = 0u; k < FBK_N && !taken; k++) {
			taken = g.bk[k].used && !g.bk[k].refused &&
				fbk_air_overlaps(req->t_sync_at, req->t_sync_at,
						 req->follow_on_us, g.bk[k].open,
						 g.bk[k].close, g.bk[k].follow_on_us);
		}
		if (fbk_too_near_tx(req->t_sync_at)) {
			rc = RADIANT_RADIO_EDENIED;
			g.bstats.near++;
		} else if (taken) {
			rc = RADIANT_RADIO_EDENIED;
			g.bstats.fresh_refused++;
		} else {
			g.held_lo = fbk_lo(req->t_sync_at);
			g.held_hi = fbk_hi(req->t_sync_at, req->follow_on_us);
		}
	}
#endif

	rec->rc = rc;
	count_rc(rc);
	if (rc != RADIANT_RADIO_OK_RC) {
		return rc;
	}

	rec->power_dbm_eff = req->power.use_raw ? req->power.dbm
						: clamp_dbm(req->power.dbm);
	if (req->fmt->addr_len > g.caps.addr_len_hw_max) {
		g.stats.arms_addr_len_over_hw++;
	}

	clear_cur();
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	g.cur_bk = tx_bk;
	g.cur_rides = rides;
	fbk_grant(tx_bk, tx_from, tx_to, req->follow_on_us);
#endif
	g.cur.kind = FAKE_RADIO_ARM_TX;
	g.cur.op = alloc_op();
	g.cur.arm_idx = rec_idx;
	g.cur.fmt = *req->fmt;
	g.cur.t_sync_req = req->t_sync_at;
	note_arm_accepted(rec, req->rf_index);
	g.cur.t_fire = req->t_sync_at;
	g.cur.tune_rf = req->rf_index;
	g.cur.t_start = req->t_sync_at;
	g.cur.tx_delay_us = (g.tx_terminal_delay_fixed || !g.frame_tail_model)
				    ? g.tx_terminal_delay_us
				    : ((uint32_t)req->body_len + crc_bytes(req->fmt)) *
						  8u + g.delay_isr_us;
	if (g.tx_offset_us > 0) {
		g.cur.t_fire += (radiant_time_t)g.tx_offset_us;
	} else if (g.tx_offset_us < 0) {
		radiant_time_t back = (radiant_time_t)(-(int64_t)g.tx_offset_us);

		g.cur.t_fire = (g.cur.t_fire > g.now + back) ? g.cur.t_fire - back
							     : g.now;
	}

	take_pending_force();

	set_reserve(req->t_sync_at, req->follow_on_us);
	rec->op = g.cur.op;
	*op = g.cur.op;
	g.stats.arms_tx++;
	return RADIANT_RADIO_OK_RC;
}

/*
 * How many distinct address groups a filter set holds. A group is
 * addr[0 .. addr_len-2] (everything the nRF puts in a BASE register; the last
 * byte is the freely-varying prefix). Deliberately a second implementation of
 * the same definition the scheduler uses, so a disagreement shows up as a
 * refused arm in a test rather than a lost sensor on a bench.
 */
static uint8_t count_addr_groups(const struct radiant_rx_filter *filters,
				 uint8_t n)
{
	uint8_t groups = 0u;
	uint8_t i;
	uint8_t j;

	for (i = 0u; i < n; i++) {
		bool seen = false;
		size_t len = (filters[i].addr_len > 1u)
				     ? (size_t)(filters[i].addr_len - 1u)
				     : 0u;

		for (j = 0u; j < i; j++) {
			if (filters[j].addr_len == filters[i].addr_len &&
			    (len == 0u ||
			     memcmp(filters[j].addr, filters[i].addr, len) == 0)) {
				seen = true;
				break;
			}
		}
		if (!seen) {
			groups++;
		}
	}
	return groups;
}

int radiant_radio_rx(const struct radiant_rx_req *req, uint32_t *op)
{
	struct fake_radio_arm *rec;
	int32_t rec_idx;
	int rc;
	uint8_t i;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	bool    bk_denied = false;
	int32_t bk_idx = -1;
#endif

	isr_tick();

	rec = new_arm_record(FAKE_RADIO_ARM_RX, &rec_idx);

	if (req == NULL || op == NULL) {
		rec->rc = RADIANT_RADIO_EINVAL;
		count_rc(rec->rc);
		return rec->rc;
	}

	rec->rf_index = req->rf_index;
	rec->t_open = req->t_open;
	rec->t_close = req->t_close;
	rec->flags = req->flags;
	rec->follow_on_us = req->follow_on_us;
	rec->n_filters = req->n_filters;
	if (req->fmt != NULL) {
		rec->fmt = *req->fmt;
	}
	if (req->filters != NULL && req->n_filters > 0u &&
	    req->n_filters <= FAKE_RADIO_MAX_FILTERS) {
		memcpy(rec->filters, req->filters,
		       sizeof(struct radiant_rx_filter) * req->n_filters);
	}

	rc = arm_preflight();
	if (rc == RADIANT_RADIO_OK_RC) {
		rc = check_fmt(req->fmt);
	}
	if (rc == RADIANT_RADIO_OK_RC && req->rf_index > RADIANT_RF_INDEX_MAX) {
		rc = RADIANT_RADIO_EINVAL;
	}
	if (rc == RADIANT_RADIO_OK_RC) {
		/* The capability gate: a scheduler that hardcoded 8 fails here
		 * the moment a suite sets caps.max_filters = 2. */
		if (req->filters == NULL || req->n_filters == 0u) {
			rc = RADIANT_RADIO_EINVAL;
		} else if (req->n_filters > g.caps.max_filters ||
			   req->n_filters > FAKE_RADIO_MAX_FILTERS) {
			/* Well formed, beyond the capability: ENOTSUP on every
			 * backend (HAL item 5). */
			rc = RADIANT_RADIO_ENOTSUP;
		}
	}
	if (rc == RADIANT_RADIO_OK_RC) {
		for (i = 0u; i < req->n_filters; i++) {
			if (req->filters[i].addr_len != req->fmt->addr_len) {
				rc = RADIANT_RADIO_EINVAL;
				break;
			}
		}
	}
	if (rc == RADIANT_RADIO_OK_RC) {
		/*
		 * The address-group gate. The nRF matcher holds one BASE0+AP0
		 * and seven BASE1+AP1..AP7, so a window expresses at most two
		 * distinct values of addr[0 .. addr_len-2]: never binds on the
		 * 3-byte search format, binds on the third tracked channel on
		 * the 5-byte tracking format. The real backend answers ENOTSUP
		 * and so does this, with the same code - a mock more capable
		 * than the hardware would certify the bug it exists to catch.
		 */
		if (count_addr_groups(req->filters, req->n_filters) >
		    g.caps.max_addr_groups) {
			rc = RADIANT_RADIO_ENOTSUP;
		}
	}
	if (rc == RADIANT_RADIO_OK_RC) {
		/*
		 * The separation gate (caps.min_filter_hamming_bits). A CC26x2
		 * correlator armed with two sync words 1-3 bits apart hears
		 * neither, with no error at any layer. The cc26xx backend refuses
		 * such a window with ENOTSUP, and so does this, so every suite
		 * that sets the field guards scheduler rule 6 through finish().
		 */
		uint8_t j;

		for (i = 0u; rc == RADIANT_RADIO_OK_RC && i < req->n_filters; i++) {
			for (j = 0u; j < i; j++) {
				if (!radiant_rx_filters_separable(&g.caps,
								  &req->filters[i],
								  &req->filters[j])) {
					rc = RADIANT_RADIO_ENOTSUP;
					break;
				}
			}
		}
	}
	if (rc == RADIANT_RADIO_OK_RC) {
		const uint32_t known = RADIANT_RX_STOP_ON_FIRST |
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
				       RADIANT_RX_ELASTIC |
#endif
				       RADIANT_RX_REPORT_CRC_FAIL;

		if ((req->flags & ~known) != 0u) {
			rc = RADIANT_RADIO_EINVAL;
		} else if ((req->flags & RADIANT_RX_STOP_ON_FIRST) != 0u &&
			   req->n_filters > 1u) {
			/* STOP_ON_FIRST must not be set on a merged or search
			 * window, where more than one master may transmit
			 * inside one window - i.e. more than one filter. */
			rc = RADIANT_RADIO_EINVAL;
		}
	}
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	/* Served from the running grant (a follow-on, a joined neighbour, a scan
	 * chunk in a booked tail)? */
	const radiant_time_t rx_from =
		(rc == RADIANT_RADIO_OK_RC)
			? req->t_open - fbk_frame_head(req->fmt->addr_len) : 0u;
	const radiant_time_t rx_to =
		(rc == RADIANT_RADIO_OK_RC)
			? req->t_close + fbk_frame_tail(req->fmt->body_len) : 0u;

	g.arm_in_grant = rc == RADIANT_RADIO_OK_RC &&
			 fbk_in_grant(rx_from, rx_to, req->t_close);
#endif
	if (rc == RADIANT_RADIO_OK_RC) {
		g.arm_floor_us = floor_raw(FAKE_RADIO_ARM_RX, req->fmt,
					   req->fmt->addr_len, req->rf_index);
		if (req->t_open == RADIANT_TIME_NEVER ||
		    req->t_close == RADIANT_TIME_NEVER) {
			/* RADIANT_TIME_NEVER is never a valid arm time: an
			 * open-ended window isn't expressible; background scan
			 * re-arms bounded windows. */
			rc = RADIANT_RADIO_EINVAL;
		} else if (req->t_close < req->t_open) {
			rc = RADIANT_RADIO_EINVAL;
		} else if (window_over_cap(req->t_open, req->t_close)) {
			/* Longer than caps.max_window_us, an API ceiling on an
			 * arbitrated backend (MPSL_TIMESLOT_LENGTH_MAX_US is
			 * 100000), not a preference. Refused with ENOTSUP
			 * rather than quietly shortened - a shortened window
			 * would let the scheduler credit a dwell never spent.
			 * A property of the request, so checked before the lead
			 * and the arbiter, as every backend does (HAL item 5).
			 */
			rc = RADIANT_RADIO_ENOTSUP;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
		} else if (fbk_too_late(req->t_open, req->t_close,
					req->follow_on_us,
					(req->flags & RADIANT_RX_ELASTIC) != 0u,
					&bk_denied, &bk_idx) || bk_denied) {
			rc = bk_denied ? RADIANT_RADIO_EDENIED : RADIANT_RADIO_ETIME;
#else
		} else if (refuse_late(req->t_open, req->t_close)) {
			rc = RADIANT_RADIO_ETIME;
#endif
		}
	}
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	/*
	 * The strict arbiter. A booked arm holds its booking's air; an arm
	 * riding held air asks for nothing; any other fixed arm is a fresh
	 * request, refused if a live booking already holds any of its air (MPSL
	 * would answer BLOCKED; the scheduler scores that the same as this
	 * synchronous refusal), and otherwise holds its own.
	 */
	if (rc == RADIANT_RADIO_OK_RC && g.arb_tail_us != 0u && g.caps.booking &&
	    (req->flags & RADIANT_RX_ELASTIC) == 0u) {
		if (bk_idx >= 0) {
			g.held_lo = fbk_lo(g.bk[bk_idx].open);
			g.held_hi = fbk_hi(g.bk[bk_idx].close, g.bk[bk_idx].follow_on_us);
		} else if (!g.arm_in_grant) {
			if (fbk_refuse_long_fresh(req->t_open, req->t_close,
						  req->follow_on_us) ||
			    fbk_other_has(req->t_open, req->t_close,
					  req->follow_on_us)) {
				rc = RADIANT_RADIO_EDENIED;
				g.bstats.fresh_refused++;
			}
			for (uint32_t k = 0u; rc == RADIANT_RADIO_OK_RC && k < FBK_N; k++) {
				if (g.bk[k].used && !g.bk[k].refused &&
				    fbk_air_overlaps(req->t_open, req->t_close,
						     req->follow_on_us, g.bk[k].open,
						     g.bk[k].close, g.bk[k].follow_on_us)) {
					rc = RADIANT_RADIO_EDENIED;
					g.bstats.fresh_refused++;
					break;
				}
			}
			if (rc == RADIANT_RADIO_OK_RC) {
				g.held_lo = fbk_lo(req->t_open);
				g.held_hi = fbk_hi(req->t_close, req->follow_on_us);
			}
		}
	}
#endif

	rec->rc = rc;
	count_rc(rc);
	if (rc != RADIANT_RADIO_OK_RC) {
		return rc;
	}

	if (req->fmt->addr_len > g.caps.addr_len_hw_max) {
		g.stats.arms_addr_len_over_hw++;
	}

	clear_cur();
	g.cur.kind = FAKE_RADIO_ARM_RX;
	g.cur.op = alloc_op();
	g.cur.arm_idx = rec_idx;
	g.cur.fmt = *req->fmt;
	g.cur.n_filters = req->n_filters;
	memcpy(g.cur.filters, req->filters,
	       sizeof(struct radiant_rx_filter) * req->n_filters);
	g.cur.flags = req->flags;
	g.cur.t_open = req->t_open;
	g.cur.t_close = req->t_close;
	g.cur.t_listen = req->t_open;
	if (g.floor_model == FLOOR_CC26XX) {
		/*
		 * radiant_radio_cc26xx.c rx_start(): the command starts at
		 * t_open - (1 + addr_len) * 8 - RX_RAMP_UP_US (150), with
		 * pastTrig = 1, and the RF core cannot start it before the
		 * arm floor (ARM_FLOOR_US 150, + FS_SETTLE_US 250 on a retune)
		 * has passed. A start that late listens only from the first
		 * t_sync its ramp and preamble allow: the head is lost.
		 */
		radiant_time_t first = g.now + (radiant_time_t)g.arm_floor_us +
				       150u +
				       (radiant_time_t)((1u + req->fmt->addr_len) * 8u);

		if (first > g.cur.t_listen) {
			g.cur.t_listen = first;
		}
	}
	note_arm_accepted(rec, req->rf_index);
	g.cur.tune_rf = req->rf_index;
	g.cur.t_start = g.cur.t_listen;
	/* One window, one answer to "did this hear anything". Reset at the arm
	 * rather than at the terminal event, because the terminal event is
	 * where it is read. */
	g.rx_any = false;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	g.cur_bk = bk_idx;
	g.cur_elastic = (req->flags & RADIANT_RX_ELASTIC) != 0u;
	g.cur_rides = g.arm_in_grant;
	/* A scan chunk's grant only runs about a millisecond ahead of it, unless
	 * it asked for a follow-on, and then that far. */
	if (!g.cur_elastic || req->follow_on_us != 0u) {
		fbk_grant(bk_idx, rx_from, rx_to, req->follow_on_us);
	} else if (!g.arm_in_grant) {
		g.grant_end = 0u;
	}
	if (bk_idx >= 0) {
		g.bstats.hits++;
	} else if (g.caps.booking && !g.cur_elastic) {
		g.bstats.unbooked_fixed++;
		if (!g.arm_in_grant) {
			g.bstats.fresh_fixed++;
		}
	}
#endif

	take_pending_force();

	set_reserve(req->t_close, req->follow_on_us);
	rec->op = g.cur.op;
	*op = g.cur.op;
	g.stats.arms_rx++;
	return RADIANT_RADIO_OK_RC;
}

int radiant_radio_ed(const struct radiant_ed_req *req, uint32_t *op)
{
	struct fake_radio_arm *rec;
	int32_t rec_idx;
	int rc;

	isr_tick();

	if (op == NULL) {
		count_rc(RADIANT_RADIO_EINVAL);
		return RADIANT_RADIO_EINVAL;
	}
	*op = 0u;
	if (req == NULL) {
		count_rc(RADIANT_RADIO_EINVAL);
		return RADIANT_RADIO_EINVAL;
	}

	rec = new_arm_record(FAKE_RADIO_ARM_ED, &rec_idx);
	rec->rf_index = req->rf_index_lo;
	rec->rf_index_hi = req->rf_index_hi;
	rec->ed_dwell_us = req->dwell_us;
	rec->t_open = req->t_start;

	rc = arm_preflight();
	if (rc != RADIANT_RADIO_OK_RC) {
		goto refuse;
	}
	/* Capability checked HERE, before request validation, matching the
	 * rule's own order ("backends without it return ENOTSUP") - otherwise
	 * a malformed request on an incapable backend would answer EINVAL and
	 * a test for the refusal would exercise the wrong branch. */
	if (!g.caps.has_ed_scan) {
		rc = RADIANT_RADIO_ENOTSUP;
		goto refuse;
	}
	if (g.cbs.ed == NULL) {
		/* No consumer: refused rather than armed, since a sweep whose
		 * events have nowhere to go still occupies the radio. */
		rc = RADIANT_RADIO_ENOTSUP;
		goto refuse;
	}
	if (req->rf_index_hi < req->rf_index_lo ||
	    req->rf_index_hi > RADIANT_RF_INDEX_MAX || req->dwell_us == 0u) {
		rc = RADIANT_RADIO_EINVAL;
		goto refuse;
	}
	/* An ED chunk's span is (hi - lo + 1) * dwell, so the same ceiling
	 * applies as to a receive window, and is checked as early. */
	if (window_over_cap(req->t_start,
			    req->t_start +
				    (radiant_time_t)((uint32_t)req->rf_index_hi -
						     req->rf_index_lo + 1u) *
					    (radiant_time_t)req->dwell_us)) {
		rc = RADIANT_RADIO_ENOTSUP;
		goto refuse;
	}
	if (req->t_start < g.now + (radiant_time_t)lead_for(RADIANT_TIME_NEVER)) {
		rc = RADIANT_RADIO_ETIME;
		goto refuse;
	}

	clear_cur();
	g.cur.kind = FAKE_RADIO_ARM_ED;
	g.cur.op = alloc_op();
	g.cur.arm_idx = rec_idx;
	g.cur.ed_lo = req->rf_index_lo;
	g.cur.ed_hi = req->rf_index_hi;
	g.cur.ed_done = 0u;
	g.cur.ed_dwell_us = req->dwell_us;
	g.cur.ed_t_start = req->t_start;
	take_pending_force();

	rec->op = g.cur.op;
	rec->rc = RADIANT_RADIO_OK_RC;
	*op = g.cur.op;
	g.reserve_end = 0u;
	g.stats.arms_ed++;
	return RADIANT_RADIO_OK_RC;

refuse:
	rec->rc = rc;
	/* count_rc() is what increments arms_rejected; doing it here as well
	 * would double-count every refusal on this one entry point. */
	count_rc(rc);
	return rc;
}

static uint32_t abort_calls;

uint32_t fake_radio_abort_calls(void)
{
	return abort_calls;
}

int radiant_radio_abort(void)
{
	abort_calls++;
	isr_tick();

	if (g.lc == LC_DOWN) {
		return RADIANT_RADIO_ESTATE;
	}
	if (g.cur.kind == FAKE_RADIO_ARM_NONE) {
		return RADIANT_RADIO_OK_RC;
	}

	/* From inside a callback the ABORTED terminal is delivered nested,
	 * here, before this returns (the HAL's one exception to "callbacks
	 * never nest", as the nRF and TI backends do). end_op() frees the slot
	 * first, so the caller - or the nested callback - may re-arm. */
	if (g.in_cb) {
		g.nested_abort = true;
	}
	end_op(RADIANT_RADIO_STATUS_ABORTED, 0u);
	g.nested_abort = false;
	return RADIANT_RADIO_OK_RC;
}

/* ---------------------------------------------------------------------------
 * Fault injection
 * ---------------------------------------------------------------------------
 */

void fake_radio_force_next_arm(int rc)
{
	fake_radio_force_arm_repeat(rc, 1u);
}

void fake_radio_force_arm_repeat(int rc, uint32_t count)
{
	g.force_arm_rc = rc;
	g.force_arm_n = (rc == RADIANT_RADIO_OK_RC) ? 0u : count;
}

void fake_radio_set_forced_arm_cost_us(uint32_t us)
{
	g.force_arm_cost_us = us;
}

void fake_radio_set_rx_terminal_delay_us(uint32_t delay)
{
	g.rx_terminal_delay_us = delay;
}

void fake_radio_set_rx_frame_delay_us(uint32_t delay)
{
	g.rx_frame_delay_us = delay;
	g.rx_frame_delay_fixed = true;
}

void fake_radio_set_tx_terminal_delay_us(uint32_t delay)
{
	g.tx_terminal_delay_us = delay;
	g.tx_terminal_delay_fixed = true;
}

void fake_radio_restore_delays(void)
{
	g.rx_terminal_delay_us = g.preset_rx_terminal_us;
	g.rx_frame_delay_us = 0u;
	g.tx_terminal_delay_us = 0u;
	g.rx_frame_delay_fixed = false;
	g.tx_terminal_delay_fixed = false;
}

void fake_radio_force_terminal_repeat(enum radiant_radio_status status,
				      uint32_t count)
{
	g.pending_force = status;
	g.pending_force_n = count;
	/* Deliberately NOT applied to g.cur here, unlike the one-shot below: a
	 * run is set up before the operations it applies to exist, so taking
	 * one from an already-armed operation would silently miscount. Every
	 * operation installed from now on takes one. */
	if (count == 0u) {
		g.cur.force_terminal_set = false;
	}
}

void fake_radio_force_next_terminal(enum radiant_radio_status status)
{
	/* Applied to the operation armed next, and only to its natural
	 * terminal event (window close or transmit completion) - an operation
	 * ended by RADIANT_RX_STOP_ON_FIRST or abort keeps its real status. */
	if (g.cur.kind != FAKE_RADIO_ARM_NONE) {
		g.cur.force_terminal_set = true;
		g.cur.force_terminal = status;
		g.pending_force_n = 0u;
		return;
	}
	/* clear_cur() wipes g.cur on the way into the next arm call, so this
	 * waits in its own field until there is an operation to put it on. */
	g.pending_force_n = 1u;
	g.pending_force = status;
}

/* Called by both arm paths once the new operation is installed. */
static void take_pending_force(void)
{
	if (g.pending_force_n == 0u) {
		return;
	}
	g.cur.force_terminal_set = true;
	g.cur.force_terminal = g.pending_force;
	g.pending_force_n--;

	/* A denied ED sweep measured no index at all (see next_due()); marking
	 * done here, at install, keeps next_due() a pure query. */
	if (g.pending_force == RADIANT_RADIO_STATUS_DENIED &&
	    g.cur.kind == FAKE_RADIO_ARM_ED) {
		g.cur.ed_done = (uint32_t)(g.cur.ed_hi - g.cur.ed_lo) + 1u;
	}
}

uint32_t fake_radio_arm_floor_us(enum fake_radio_arm_kind kind,
				 const struct radiant_pkt_format *fmt,
				 uint8_t addr_len, uint8_t rf_index)
{
	uint32_t raw = floor_raw(kind, fmt, addr_len, rf_index);
	uint32_t lead = g.caps.min_arm_lead_us;

	return (raw < lead) ? raw : lead;
}

void fake_radio_allow_inside_lead(bool allow)
{
	g.allow_inside_lead = allow;
}

void fake_radio_set_tx_offset_us(int32_t us)
{
	g.tx_offset_us = us;
}

int fake_radio_inject_late_rx(uint32_t op, const struct fake_radio_air *f,
			      uint8_t filter_index)
{
	const uint8_t *body;
	uint8_t body_len;

	if (reject_from_callback()) {
		return RADIANT_RADIO_ESTATE;
	}
	if (f == NULL || f->len == 0u) {
		return RADIANT_RADIO_EINVAL;
	}
	body = f->bytes;
	body_len = f->len;
	if (body_len > RADIANT_RADIO_BODY_MAX) {
		body_len = RADIANT_RADIO_BODY_MAX;
	}
	deliver_rx(op,
		   f->crc_bad ? RADIANT_RADIO_STATUS_CRC_FAIL : RADIANT_RADIO_STATUS_OK,
		   false, f->t_sync, filter_index, body, body_len,
		   f->rssi_set ? f->rssi_dbm : g.default_rssi,
		   f->crc_rx_set, f->crc_rx, true);
	return RADIANT_RADIO_OK_RC;
}

/* The t_sync_at an accepted transmit with this op id asked for, from the arm
 * log; `fallback` if the log no longer holds it. */
static radiant_time_t requested_t_sync(uint32_t op, radiant_time_t fallback)
{
	for (uint32_t i = g.n_arms; i > 0u; i--) {
		const struct fake_radio_arm *a = &g.arms[i - 1u];

		if (a->op == op && a->kind == FAKE_RADIO_ARM_TX) {
			return a->t_sync_at;
		}
	}
	return fallback;
}

int fake_radio_inject_late_tx(uint32_t op, enum radiant_radio_status status)
{
	if (reject_from_callback()) {
		return RADIANT_RADIO_ESTATE;
	}
	deliver_tx(op, status,
		   (status == RADIANT_RADIO_STATUS_OK) ? g.now
						       : requested_t_sync(op, g.now),
		   true);
	return RADIANT_RADIO_OK_RC;
}

int fake_radio_end_current(enum radiant_radio_status status)
{
	if (reject_from_callback()) {
		return RADIANT_RADIO_ESTATE;
	}
	end_op(status, g.now);
	return RADIANT_RADIO_OK_RC;
}

/* ---------------------------------------------------------------------------
 * Idle
 * ---------------------------------------------------------------------------
 */

const char *fake_radio_busy_reason(void)
{
	if (g.cur.kind == FAKE_RADIO_ARM_TX) {
		return "a transmit is still armed";
	}
	if (g.cur.kind == FAKE_RADIO_ARM_RX) {
		return "a receive window is still armed";
	}
	if (g.cur.kind == FAKE_RADIO_ARM_ED) {
		return "an energy-detect sweep is still armed";
	}
	return NULL;
}

bool fake_radio_is_idle(void)
{
	return fake_radio_busy_reason() == NULL;
}

/* ---------------------------------------------------------------------------
 * Reset
 * ---------------------------------------------------------------------------
 */

void fake_radio_reset(void)
{
	if (g.in_cb) {
		record_viol(FAKE_RADIO_VIOL_ISR_HARNESS,
			    "fake_radio_reset() from a callback");
		return;
	}
	memset(&g, 0, sizeof(g));
	g.lc = LC_DOWN;
	g.cbs = fake_cbs_none;
	g.now = FAKE_RADIO_T_ORIGIN;
	g.next_op = 0u;
	g.isr_budget = 16u;
	g.default_rssi = FAKE_RADIO_RSSI_BENCH_DBM;
	/* Not zero: zero is the "this dwell measured nothing" case, and a
	 * suite that never mentions energy detect should get dwells that
	 * measure something. */
	g.ed_samples = FAKE_RADIO_ED_SAMPLES;
	clear_cur();
	fake_radio_caps_preset_nrf();
}

void fake_radio_bring_up(void)
{
	fake_radio_reset();
	(void)radiant_radio_init(&fake_cbs_none, NULL);
	(void)radiant_radio_enable();
}

#if defined(CONFIG_RADIANT_DIAG_COUNTERS)
#include <radiant/radiant_diag.h>

/* 0xF7 backend page (ADR 0023): nothing measured here; the caller's
 * pre-filled "not measured" stands for every field. */
uint8_t radiant_radio_diag_get(struct radiant_radio_diag *out)
{
	(void)out;
	return RADIANT_DIAG_BACKEND_FAKE;
}
#endif
