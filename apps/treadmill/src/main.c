/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * RadiANT treadmill: one node, two ANT+ masters, two BLE services, one radio.
 *
 * It is apps/hrm_ble's shape with what a treadmill needs added:
 *
 *   TWO ANT+ MASTERS, NOT ONE. FE-C (0x11, 8192 counts) is what a
 *   control-capable head unit pairs with; SDM (0x7C, 8134 counts) is what
 *   anything that only knows foot pods pairs with, Zwift Run included -
 *   different device types, different periods, no shared page space, so two
 *   channels and two radiant_profile_sched instances. CONFIG_TREADMILL_ANT_SDM turns
 *   the second off, since two masters beating at 4.00 and 4.03 Hz beside BLE
 *   is more contention than anything this project has measured.
 *
 *   BIDIRECTIONAL AND SYMMETRIC. Acknowledged control pages from a head unit
 *   and FTMS control-point writes from a phone both land in treadmill_cmd.c -
 *   one module, one state, one motion rule (treadmill_session.h) - so a grade
 *   set over either transport is immediately visible on the other, and
 *   neither can move the machine around the rule. FE-C page 71 reports the
 *   outcome and echo of the latest supported control command.
 *
 *   NO SUPPRESSION RULE, BUT A COMMAND OWNER. Unlike apps/hrm_ble (which
 *   stops ANT+ while a phone is connected), a treadmill is expected to serve
 *   a head unit and a fitness app at once, so every page and notification
 *   keeps going out to every listener always - there is deliberately no
 *   TREADMILL_SUPPRESS_ANT_WHEN_CONNECTED. What IS arbitrated is whose
 *   commanded grade the deck actually moves to, since two controllers
 *   writing the same function is last-writer-wins with no signal to either.
 *   The ownership token is <radiant/radiant_ctrl_arbiter.h> - it governs who
 *   the deck obeys, not who gets told; the transmit side above is unaffected.
 *
 *   COMMANDS HOP TO THE WORKQUEUE FIRST. treadmill_state.h's lock-free
 *   design requires everything touching that struct to run on the system
 *   workqueue, but an FE-C page arrives on the radiant_event thread and an
 *   FTMS write arrives on the BT RX thread. Rather than add a lock, each
 *   path stores its request and submits a k_work, restoring the invariant -
 *   which is also what lets the ownership token above need no lock.
 *
 * See docs/treadmill-reference-design.md for the porting guide, the
 * production checklist and the bench procedure; src/treadmill_source.h for
 * the one seam a manufacturer implements; and src/treadmill_state.h for why
 * there is exactly one copy of the physics.
 *
 * DEVICE PROVENANCE (CONFIG_RADIANT_SEC_PROVENANCE, provision.conf only;
 * docs/radiant-provenance-spec.md section 12): the time and distance class, class
 * 3. The node tick is the measurement update: it measures the time since the
 * last tick on the device clock (node_clock.h), and credits the belt speed
 * over exactly that interval once - into the treadmill state, which feeds the
 * legacy distance on every page, and into the one accumulator
 * (src/treadmill_prov.h, centimetres), whose latch hook takes 12.1.8's point
 * 1. Once the node port is ACTIVE (a certificate provisioned with `prov
 * cert`), the treadmill serves on FE-C through apps/common/prov_glue.c: the
 * request intercept before any control-page handling (12.3.9), the slot-3
 * client (12.3.11), and latch point 2 at FE-C's EVENT_TX. Unprovisioned or
 * disabled, nothing is served and FE-C transmits as with provenance compiled
 * out. FE-C only: CMakeLists.txt says why SDM is refused with it.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>
#include <radiant/radiant_node_ident.h>
#include <radiant/radiant_product.h>
#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_profile_fec_inbox.h>
#include <radiant/radiant_profile_sdm.h>
#include "treadmill_caps.h"
#include "treadmill_cmd.h"
#include "treadmill_session.h"
#include "treadmill_source.h"
#include "treadmill_state.h"

#if defined(CONFIG_TREADMILL_CTRL_POLICY_EXCLUSIVE)
#include <radiant/radiant_ctrl_arbiter.h>
#endif
#if defined(CONFIG_TREADMILL_BLE)
#include "treadmill_ble.h"
#endif
#if defined(CONFIG_RADIANT_BLE_PAIRING_WINDOW)
#include <radiant/radiant_ble_pairing.h>
#endif
#if defined(CONFIG_TREADMILL_HR_RX)
#include "treadmill_hr_rx.h"
#endif
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_provenance.h>
#include "node_clock.h"
#include "prov_glue.h"
#include "treadmill_prov.h"
#endif

LOG_MODULE_REGISTER(treadmill, CONFIG_TREADMILL_LOG_LEVEL);

/*
 * The public ANT+ network key, used by every ANT+ device on the air - not the
 * stack licence key (an sdk-ant concept radiant does not have). Confusing the
 * two produces a node that runs and is heard by nothing.
 */
static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

#define ANT_NETWORK       0u
#define ANT_RF_FREQ       57u
#define ANT_TRANS_TYPE    5u

#define FEC_CHANNEL   0u
#define SDM_CHANNEL   1u
/* Phase 5's heart-rate slave. Channel 2 whether or not SDM is compiled in, so
 * a channel number in a log means the same thing in every build. */
#define HR_RX_CHANNEL 2u

/* The node's housekeeping cadence. Not the page cadence and not the source's:
 * the pages are paced by EVENT_TX and the source ticks on its own. */
#define NODE_TICK_MS 100u

/* SDM page 1's update-latency field, in 1/32 s: how stale the reading in this
 * message may be. It is the node tick, converted once. */
#define SDM_LATENCY_32 ((NODE_TICK_MS * 32u) / 1000u)

/* FTMS Reset and FE-C's "assume flat" sentinel both command 0; a machine range
 * that excluded it would refuse Reset and clamp "flat" onto a slope. Kconfig's
 * own ranges already guarantee it - this is so nobody widens them unseen. */
BUILD_ASSERT(CONFIG_TREADMILL_MIN_INCLINE_DECI <= 0 &&
	     CONFIG_TREADMILL_MAX_INCLINE_DECI >= 0,
	     "the machine incline range must include 0 %");

static struct treadmill_state  state;

/*
 * THE SESSION and the motion rule's inputs (treadmill_session.h). Workqueue
 * only, except the epoch, which the receive paths (the radiant_event thread
 * for FE-C, the BT RX thread for FTMS) read at receipt through this atomic
 * mirror - updated in session_apply(), the one writer of the session.
 */
static struct treadmill_session session;
static atomic_t session_epoch;
static const struct treadmill_motion_policy motion_policy = {
	.remote_motion_allowed = treadmill_source_remote_motion_allowed,
	.remote_start = IS_ENABLED(CONFIG_TREADMILL_REMOTE_START),
};

/* What this machine advertises, derived once at boot (treadmill_caps.c). */
static struct treadmill_caps caps;
static struct radiant_profile_fec_tx   fec;
#if defined(CONFIG_TREADMILL_ANT_SDM)
static struct radiant_profile_sdm      sdm;
#endif

static void node_tick_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(node_tick, node_tick_fn);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
/*
 * The device's one distance accumulator (docs/radiant-provenance-spec.md 12.1.8:
 * speed x dt in centimetres x 1/32768 s), its carry of the millimetres not
 * yet credited as whole cm/s, and the device clock in milliseconds at the
 * last node tick. Written by the node tick on the system workqueue only;
 * apps/common/prov_glue.c reads it only inside the latch hook that update
 * runs, and keeps its own copy for every other latch.
 */
static struct radiant_profile_energy distance;
static struct treadmill_prov_distance distance_carry;
static uint64_t                      node_ms;
#endif

/* ---------------------------------------------------------------------------
 * State -> pages. The one place the SI-unit truth becomes wire fields.
 * ---------------------------------------------------------------------------
 */

static void publish_fec(void)
{
	struct radiant_profile_fec_general   g;
	struct radiant_profile_fec_settings  s;
	struct radiant_profile_fec_treadmill t;

	memset(&g, 0, sizeof(g));
	g.equipment_type = RADIANT_PROFILE_FEC_TYPE_TREADMILL;
	/* 0.25 s units in a u8, so it rolls every 64 s - and is MEANT to. A
	 * receiver differences it. */
	g.elapsed_time_qs = (uint8_t)((state.elapsed_ms / 250u) & 0xFFu);
	g.distance_m = (uint8_t)((state.distance_mm / 1000u) & 0xFFu);
	g.distance_valid = true; /* capabilities bit 2, not a sentinel */
	g.speed_mm_s = (uint16_t)state.belt_speed_mm_s;
	g.speed_valid = true;
	g.speed_virtual = false; /* a belt speed is a measurement of something */
	g.heart_rate_bpm = state.heart_rate_bpm;
	g.heart_rate_valid = (state.heart_rate_bpm != TREADMILL_HR_NONE);
	g.hr_source = state.hr_from_ant ? RADIANT_PROFILE_FEC_HR_SRC_ANTPLUS
					: RADIANT_PROFILE_FEC_HR_SRC_INVALID;
	g.state = state.state;
	g.lap_toggle = state.lap_toggle;
	radiant_profile_fec_tx_set_general(&fec, &g);

	memset(&s, 0, sizeof(s));
	s.cycle_length_cm = treadmill_stride_length_cm(state.distance_mm,
						       state.strides);
	s.cycle_length_valid = (s.cycle_length_cm != 0u);
	/* §10.1.2.1: the incline field SHALL be supported on a treadmill, and
	 * §8.8.4 asks it to match the grade a page 51 command carried. It is
	 * reported from where the deck ACTUALLY IS, which during an actuator
	 * ramp is not yet the target - claiming otherwise would be reporting a
	 * position the machine has not reached. */
	s.incline_centi_pct = state.incline_centi_pct;
	s.incline_valid = true;
	s.resistance_valid = false; /* a treadmill has no resistance level */
	s.state = state.state;
	s.lap_toggle = state.lap_toggle;
	radiant_profile_fec_tx_set_settings(&fec, &s);

	memset(&t, 0, sizeof(t));
	t.cadence_strides_min =
		treadmill_cadence_strides_min(state.cadence_strides_min_16);
	t.cadence_valid = true; /* 0 is a real standing runner, not "unknown" */
	/* 0.1 m units from millimetres. Both accumulators are unsigned and both
	 * count UP - the negative one is a magnitude of descent. */
	t.neg_vertical_dm = (uint8_t)((state.neg_vertical_mm / 100u) & 0xFFu);
	t.pos_vertical_dm = (uint8_t)((state.pos_vertical_mm / 100u) & 0xFFu);
	t.capabilities = RADIANT_PROFILE_FEC_TREADMILL_CAP_NEG_VERTICAL |
			 RADIANT_PROFILE_FEC_TREADMILL_CAP_POS_VERTICAL;
	t.state = state.state;
	t.lap_toggle = state.lap_toggle;
	radiant_profile_fec_tx_set_treadmill(&fec, &t);

#if defined(CONFIG_TREADMILL_FEC_METABOLIC)
	{
		struct radiant_profile_fec_metabolic m;

		memset(&m, 0, sizeof(m));
		/* The tick's own rate, not a delta of the total: publish() runs
		 * from every source report as well as the tick, and each call
		 * used to consume the delta, so page 18 read 0.0 kcal/h
		 * whenever a report landed between ticks. */
		m.burn_rate_deci = (state.burn_rate_deci > 0xFFFEu)
					   ? 0xFFFEu
					   : (uint16_t)state.burn_rate_deci;
		m.burn_rate_valid = true;
		/* METs are deliberately NOT reported. The estimate behind the
		 * calorie total is a population-average equation with no
		 * measurement in it (see treadmill_state.c), and a METs field
		 * is read as a physiological statement about the person on the
		 * belt in a way that a calorie counter on a console is not. */
		m.mets_valid = false;
		m.calories = (uint8_t)((state.energy_mkcal / 1000u) & 0xFFu);
		m.capabilities = RADIANT_PROFILE_FEC_METABOLIC_CAP_CALORIES;
		m.state = state.state;
		m.lap_toggle = state.lap_toggle;
		radiant_profile_fec_tx_set_metabolic(&fec, &m);
	}
#endif
}

#if defined(CONFIG_TREADMILL_ANT_SDM)
static void publish_sdm(void)
{
	uint8_t cad_whole;
	uint8_t cad_frac;

	/* floor + fraction; the rounded FE-C value here read 85.5 as 86.5. */
	treadmill_sdm_cadence(state.cadence_strides_min_16, &cad_whole, &cad_frac);
	radiant_profile_sdm_set_motion(&sdm, state.belt_speed_mm_s, cad_whole, cad_frac,
			       state.state == TREADMILL_STATE_IN_USE);
	radiant_profile_sdm_set_accumulators(&sdm, state.elapsed_ms, state.distance_mm,
				     state.strides, SDM_LATENCY_32);
	radiant_profile_sdm_set_calories(&sdm,
				 (uint8_t)((state.energy_mkcal / 1000u) & 0xFFu));
}
#endif

static void publish(void)
{
	publish_fec();
#if defined(CONFIG_TREADMILL_ANT_SDM)
	publish_sdm();
#endif
#if defined(CONFIG_TREADMILL_BLE)
	treadmill_ble_state_changed(&state);
#endif
}

/* ---------------------------------------------------------------------------
 * The seam's other half
 * ---------------------------------------------------------------------------
 *
 * RUNS ON THE SYSTEM WORKQUEUE, which is the whole reason it is a separate
 * function rather than being done inside treadmill_source_report_*(). The
 * profile modules have no lock and are already reached from the radiant
 * callback path; doing the state work here keeps that at two contexts however
 * the source is driven, including from an ISR. treadmill_source.h states the
 * rule in full.
 */
/*
 * The ONE writer of the session. Every input lands here, on the workqueue;
 * page 16's state, FTMS Training Status and the FTMS machine status all follow
 * from what it decides, and a safety-key pull revokes every remote controller.
 */
static void session_apply_ex(enum treadmill_session_input in, bool notify_ble)
{
	struct treadmill_session_change c = treadmill_session_input(&session, in);

	atomic_set(&session_epoch, (atomic_val_t)session.epoch);

	if (c.revoke_control) {
#if defined(CONFIG_TREADMILL_CTRL_POLICY_EXCLUSIVE)
		/* The FE-C controller, if it held the token, learns through
		 * REJECTED on its next command; the FTMS one gets 0xFF below. */
		(void)radiant_ctrl_revoke();
#endif
	}
	if (c.prev != c.next) {
		LOG_INF("session: %u -> %u (epoch %u)", (unsigned)c.prev,
			(unsigned)c.next, (unsigned)session.epoch);
		/* No lap event here: PAUSED and SAFETY_STOP also read FINISHED,
		 * and only the source's own FINISHED is a lap (deliver()). */
		treadmill_state_set_derived_state(&state, treadmill_session_fe_state(c.next));
	}
#if defined(CONFIG_TREADMILL_BLE)
	if (notify_ble && (c.prev != c.next || c.revoke_control)) {
		treadmill_ble_session_changed(c.prev, c.next, c.revoke_control);
	}
#else
	ARG_UNUSED(notify_ble);
#endif
}

static void session_apply(enum treadmill_session_input in)
{
	session_apply_ex(in, true);
}

/* FTMS Reset succeeded (treadmill_ble.c's reset_done hook, on the workqueue):
 * the session returns to IDLE and the epoch moves. Quiet towards FTMS: the
 * core has already notified Reset (0x01) and sets Training Status to Idle. */
void treadmill_node_session_reset(void)
{
	session_apply_ex(TREADMILL_SESSION_REMOTE_RESET, false);
	publish();
}

void treadmill_node_deliver(uint32_t strides)
{
	/* Touched only here, on the workqueue: the last FE state fed to the
	 * session. EDGES only - a belt still reporting IN_USE while it spins
	 * down after a console Stop must not restart the session. */
	static uint8_t fed_fe_state = TREADMILL_STATE_READY;
	uint8_t fe = treadmill_source_last_state();

	treadmill_state_set_speed(&state, treadmill_source_last_speed());
	/* "Moving" for the motion rule is the reported belt, not the session. */
	treadmill_session_set_belt(&session, treadmill_source_last_speed());
	treadmill_state_set_incline(&state, treadmill_source_last_incline());
	treadmill_state_set_cadence_16(&state,
				       treadmill_source_last_cadence_16());
	treadmill_state_add_strides(&state, strides);

	/* The calorie inputs. The profile and the external rate apply once per
	 * REPORT (by count), so a page 55 mass that arrived after the source's
	 * profile stands until the source reports again. */
	{
		static uint32_t applied_profile;
		static uint32_t applied_rate;
		struct treadmill_energy_profile p;
		uint32_t mw;
		uint32_t n;

		if (treadmill_source_last_user_profile(&p, &n) && n != applied_profile) {
			applied_profile = n;
			treadmill_state_set_profile(&state, &p);
		}
		n = treadmill_source_last_energy_rate(&mw);
		if (n != applied_rate) {
			applied_rate = n;
			treadmill_state_set_external_rate(&state, mw);
		}
		treadmill_state_set_gait_hint(&state, treadmill_source_last_gait());
	}

	if (fe != fed_fe_state) {
		fed_fe_state = fe;
		if (fe == TREADMILL_STATE_FINISHED) {
			/* §8.5.2.7.1: the lap event is the machine's own end of
			 * session, as in a899c1c. */
			treadmill_state_lap(&state);
		}
		session_apply((fe == TREADMILL_STATE_IN_USE)     ? TREADMILL_SESSION_FE_IN_USE
			      : (fe == TREADMILL_STATE_FINISHED) ? TREADMILL_SESSION_FE_FINISHED
								 : TREADMILL_SESSION_FE_READY);
	}

	publish();
}

/* The source's events, on the workqueue, in order. */
void treadmill_node_event(enum treadmill_source_event evt)
{
	switch (evt) {
	case TREADMILL_EVT_CONSOLE_START:
		session_apply(TREADMILL_SESSION_CONSOLE_START);
		break;
	case TREADMILL_EVT_CONSOLE_STOP:
		session_apply(TREADMILL_SESSION_CONSOLE_STOP);
		break;
	case TREADMILL_EVT_CONSOLE_PAUSE:
		session_apply(TREADMILL_SESSION_CONSOLE_PAUSE);
		break;
	case TREADMILL_EVT_PAUSED:
		session_apply(TREADMILL_SESSION_PAUSED);
		break;
	case TREADMILL_EVT_RESUMED:
		session_apply(TREADMILL_SESSION_RESUMED);
		break;
	case TREADMILL_EVT_SAFETY_KEY_OUT:
		session_apply(TREADMILL_SESSION_KEY_OUT);
		break;
	case TREADMILL_EVT_SAFETY_KEY_IN:
		session_apply(TREADMILL_SESSION_KEY_IN);
		break;
	case TREADMILL_EVT_PAIRING_WINDOW:
#if defined(CONFIG_RADIANT_BLE_PAIRING_WINDOW)
		/* Equipment bonding: new phones only inside a window the user
		 * opened at the console (radiant_ble_pairing.h). */
		(void)radiant_ble_pairing_window_open(CONFIG_TREADMILL_PAIRING_WINDOW_S);
		LOG_INF("pairing window open for %u s",
			(unsigned)CONFIG_TREADMILL_PAIRING_WINDOW_S);
#endif
		break;
	case TREADMILL_EVT_FORGET_BONDS:
#if defined(CONFIG_RADIANT_BLE_PAIRING_WINDOW)
		LOG_WRN("forgetting every bond: %d", radiant_ble_bonds_forget_all());
#endif
		break;
	default:
		break;
	}
	publish();
}

/* ---------------------------------------------------------------------------
 * The control path: FE-C acknowledged pages in, page 71 out
 * ---------------------------------------------------------------------------
 */

/*
 * THERE IS NO SEQUENCE NUMBER IN AN FE-C CONTROL PAGE. Unlike ANT+ Controls
 * (0x10), whose pages carry one, the FE-C command pages do not - so page 71's
 * sequence field is the FE's own count of commands received, which is what
 * lets a controller tell "you answered my command" from "you re-sent the
 * answer to the previous one".
 *
 * File scope rather than a function static because the drop path below also
 * owes an answer and that answer is a command received too.
 */

#if defined(CONFIG_TREADMILL_CTRL_POLICY_EXCLUSIVE)
/*
 * radiant_ctrl_arbiter.h spells these two page numbers itself so the ztest that
 * drives the policy does not have to pull radiant_profile_fec_tx.h in. This is the
 * cross-check that keeps the two spellings from drifting - the same guard
 * treadmill_state.c puts on its copy of the FE state values.
 */
_Static_assert(RADIANT_CTRL_PAGE_TRACK_RESISTANCE ==
		       RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE,
	       "radiant_ctrl_arbiter.h's copy of FE-C page 51 has drifted from "
	       "radiant_profile_fec_tx.h's");
_Static_assert(RADIANT_CTRL_PAGE_WIND_RESISTANCE ==
		       RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE,
	       "radiant_ctrl_arbiter.h's copy of FE-C page 50 has drifted from "
	       "radiant_profile_fec_tx.h's");
#endif

/* Apply one acknowledged FE-C page on the system workqueue. */
static void apply_control_page(const struct radiant_profile_fec_inbox_entry *entry)
{
	const uint8_t *body = entry->body;
	uint32_t rx_epoch = entry->epoch;
	uint8_t status = RADIANT_PROFILE_FEC_CMD_STATUS_FAIL;
	uint8_t page = body[0];

	/*
	 * THE TOKEN IS CLAIMED INSIDE treadmill_cmd.c, for pages 50 and 51 - the
	 * only pages this machine gates, and only when it declares Simulation
	 * mode - and only AFTER the page has passed the epoch check, so a page
	 * received before a safety-key pull cannot re-take the token the pull
	 * revoked. The claim is IMPLICIT (FE-C has no acquire), so it loses to an
	 * FTMS Request Control and is answered REJECTED.
	 */
	switch (page) {
	case RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE: {
		struct radiant_profile_fec_cmd_track_resistance cmd;

		if (radiant_profile_fec_decode_track_resistance(body, &cmd) != 0) {
			break;
		}
		/* cmd.grade_centi_pct is already 0 when the controller sent the
		 * 0xFFFF sentinel, which §8.8.4.1 defines as "assume flat" -
		 * not as "no command". Byte 7's rolling resistance is decoded
		 * and deliberately not acted on (§8.8.4.2).
		 *
		 * A simulation grade, so it CLAMPS to the machine range
		 * (CONFIG_TREADMILL_MIN/MAX_INCLINE_DECI) and answers PASS: the
		 * road may be steeper than the deck, and refusing would make a
		 * controller drop simulation mode mid-ride. Any ANT+
		 * transmitter can send this page; the clamp is what keeps it
		 * inside what the machine can physically do.
		 *
		 * A MOTION PATH: treadmill_cmd_fec_track_resistance() puts it
		 * behind the motion rule. No token, a refusal by the rule, or a
		 * request received before a local stop (rx_epoch) is REJECTED. */
		{
			int32_t before = state.target_incline_centi_pct;

			status = treadmill_cmd_fec_track_resistance(cmd.grade_centi_pct,
								    rx_epoch);
#if defined(CONFIG_TREADMILL_BLE)
			/* FTMS subscribers hear a target set over ANT+ too. */
			if (status == RADIANT_PROFILE_FEC_CMD_STATUS_PASS &&
			    state.target_incline_centi_pct != before) {
				treadmill_ble_target_incline_changed(
					state.target_incline_centi_pct);
			}
#else
			ARG_UNUSED(before);
#endif
		}
		LOG_INF("FE-C page 51: grade %d.%02d %% -> status %u",
			cmd.grade_centi_pct / 100,
			(cmd.grade_centi_pct < 0 ? -cmd.grade_centi_pct
						 : cmd.grade_centi_pct) % 100,
			(unsigned)status);
		break;
	}

	case RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE:
		/* Part of the simulation-mode parameter set, and a treadmill
		 * has nothing to do with any of it. Accepted and acknowledged
		 * rather than refused: refusing one parameter of a set the
		 * machine advertises support for is how a controller decides
		 * simulation mode is broken and stops sending page 51 too - and
		 * refused exactly when page 51 would be for the epoch. */
		status = treadmill_cmd_fec_wind(rx_epoch);
		break;

	case RADIANT_PROFILE_FEC_PAGE_USER_CONFIG: {
		struct radiant_profile_fec_cmd_user_config cmd;

		if (radiant_profile_fec_decode_user_config(body, &cmd) == 0 &&
		    cmd.user_weight_valid) {
			treadmill_state_set_user_mass(&state, cmd.user_weight_10g);
		}
		return;
	}

	case RADIANT_PROFILE_FEC_PAGE_REQUEST:
		(void)radiant_profile_fec_tx_handle_request(&fec, body);
		return;

	default:
		return;
	}

	radiant_profile_fec_tx_command_answered(&fec, page, entry->sequence, status, &body[4]);
}

/* The ANT event thread records the current epoch. The system workqueue owns
 * equipment state and applies the latest waiting page of each control type.
 */
static struct radiant_profile_fec_inbox fec_cmd_inbox;
static struct k_spinlock fec_cmd_lock;

static void fec_cmd_work_fn(struct k_work *w)
{
	ARG_UNUSED(w);

	for (;;) {
		struct radiant_profile_fec_inbox_entry entry;
		k_spinlock_key_t key = k_spin_lock(&fec_cmd_lock);
		enum radiant_profile_fec_inbox_result result =
			radiant_profile_fec_inbox_pop(&fec_cmd_inbox, &entry);

		k_spin_unlock(&fec_cmd_lock, key);
		if (result != RADIANT_PROFILE_FEC_INBOX_PAGE) {
			break;
		}
		apply_control_page(&entry);
	}
}

static K_WORK_DEFINE(fec_cmd_work, fec_cmd_work_fn);

static void queue_control_page(const uint8_t *body)
{
	k_spinlock_key_t key = k_spin_lock(&fec_cmd_lock);
	int rc = radiant_profile_fec_inbox_push(&fec_cmd_inbox, body,
					      (uint32_t)atomic_get(&session_epoch));

	k_spin_unlock(&fec_cmd_lock, key);
	if (rc == 0) {
		(void)k_work_submit(&fec_cmd_work);
	} else if (rc == -ENOMEM) {
		LOG_WRN("FE-C page %u dropped: the configuration and request queue is full", body[0]);
	}
}

/* The session, for treadmill_ble.c's Training Status. Workqueue. */
const struct treadmill_session *treadmill_node_session(void)
{
	return &session;
}

/* The epoch, from any thread. */
uint32_t treadmill_node_epoch(void)
{
	return (uint32_t)atomic_get(&session_epoch);
}

const struct treadmill_state *treadmill_node_state(void)
{
	return &state;
}

#if defined(CONFIG_TREADMILL_CTRL_POLICY_EXCLUSIVE)
/* The FE-C implicit claim, made by treadmill_cmd.c after its epoch check. */
static bool fec_claim(void)
{
	return radiant_ctrl_claim(RADIANT_CTRL_ANT, false, (uint32_t)k_uptime_get_32()) == 0;
}
#endif

#if defined(CONFIG_TREADMILL_HR_RX)
/* Phase 5: an ANT+ strap's bpm, from treadmill_hr_rx.c on the workqueue. */
void treadmill_node_heart_rate(uint8_t bpm)
{
	treadmill_state_set_heart_rate(&state, bpm, true);
	publish();
}
#endif

/* ---------------------------------------------------------------------------
 * The radio
 * ---------------------------------------------------------------------------
 */

/*
 * Load the next page for one channel, paced by EVENT_TX rather than a wall
 * clock: the stack raises it exactly when a payload just went on the air,
 * which is when the next one should be staged. A timer-driven load would drift
 * against the channel period and, under an arbiter, stage for slots never
 * granted.
 */
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
/*
 * FE-C SERVES PROVENANCE (12.3.11), as on apps/trainer's FE-C-serving build:
 * once the slot-3 client is attached, radiant_profile_fec_tx.h's caller
 * obligations hold - next(), the radio write of exactly that body and
 * radiant_profile_fec_tx_result() as ONE serialised step under fec_step_lock,
 * and a result() for every write. F1 is an on-air property: a refused write
 * leaves the radio's buffer as it was - possibly slot 3's provenance page -
 * so the slot is rewritten with its own page before the next message leaves.
 * The write's final verdict is the one reported (F3: a refused provenance
 * page stays pending). Only the radiant event thread calls this (EVENT_TX);
 * the mutex is for the attach in treadmill_provenance_start(). Lock order:
 * fec_step_lock -> api_lock (the write, the claim's peek) -> the glue's
 * spinlock; nothing takes them the other way. The only refusals here are a
 * closed channel, where the retry is moot, and a transfer in flight, which
 * this master never starts. With no client attached (unprovisioned) next()
 * asks for no claim, so FE-C carries exactly what it carries with provenance
 * compiled out (F2).
 */
static K_MUTEX_DEFINE(fec_step_lock);

static void load_fec_page(void)
{
	uint8_t                        body[8];
	enum radiant_profile_slot_kind kind;
	radiant_ant_err_t              rc;

	k_mutex_lock(&fec_step_lock, K_FOREVER);
	/* 12.1.8 point 2: a transmit on the serving channel. */
	prov_glue_transmit();
	/* The slot client's page, fetched here - outside the scheduler lock -
	 * so the claim inside next() never blocks (prov_glue.h). */
	prov_glue_prefetch();
	/* The encode is locked against publish() on the workqueue, as below. */
	k_sched_lock();
	kind = radiant_profile_fec_tx_next(&fec, body);
	k_sched_unlock();
	if (kind != RADIANT_PROFILE_SLOT_IDLE) {
		rc = radiant_ant_broadcast_message_tx(FEC_CHANNEL, sizeof(body), body);
		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			/* The slot's own page again, before the next message. */
			rc = radiant_ant_broadcast_message_tx(FEC_CHANNEL, sizeof(body), body);
		}
		radiant_profile_fec_tx_result(&fec, rc == RADIANT_WIRE_RESPONSE_NO_ERROR);
	}
	k_mutex_unlock(&fec_step_lock);
}
#else
static void load_fec_page(void)
{
	uint8_t body[8];
	enum radiant_profile_slot_kind kind;

	/* The event thread is preemptible and publish() runs on the
	 * cooperative workqueue, which can therefore land mid-encode and give
	 * this page half old, half new fields. Lock the encode only - never
	 * the send, which takes a mutex. */
	k_sched_lock();
	kind = radiant_profile_fec_tx_next(&fec, body);
	k_sched_unlock();
	if (kind == RADIANT_PROFILE_SLOT_IDLE) {
		return;
	}
	(void)radiant_ant_broadcast_message_tx(FEC_CHANNEL, sizeof(body), body);
}
#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

#if defined(CONFIG_TREADMILL_ANT_SDM)
/*
 * Paced by EVENT_TX like FE-C, and ALSO by EVENT_TRANSFER_TX_COMPLETED and
 * _FAILED: a page-70 reply the display asked to have acknowledged goes out as
 * acknowledged data, and that slot ends with one of those two and no EVENT_TX
 * (radiant_profile_sdm_handle_request()). Without the second trigger the
 * channel would stop being refilled after the first acknowledged reply and
 * repeat it for the rest of the session.
 */
static void load_sdm_page(void)
{
	uint8_t body[8];
	enum radiant_profile_slot_kind kind;
	bool acked;

	/* As load_fec_page(): SDM page 1's distance_m/distance_frac pair torn
	 * across a metre roll-over reads as a 255 m jump. */
	k_sched_lock();
	kind = radiant_profile_sdm_next(&sdm, body);
	acked = radiant_profile_sdm_reply_acked(&sdm);
	k_sched_unlock();
	if (kind == RADIANT_PROFILE_SLOT_IDLE) {
		return;
	}
	if (acked) {
		if (radiant_ant_acknowledge_message_tx(SDM_CHANNEL, sizeof(body), body) ==
		    RADIANT_WIRE_RESPONSE_NO_ERROR) {
			return; /* the transfer's end event loads the next page */
		}
		/* Refused (a secured master, a transfer still in flight): the
		 * copy still goes out, as broadcast, and counts as not
		 * acknowledged. */
		radiant_profile_sdm_reply_result(&sdm, false);
	}
	(void)radiant_ant_broadcast_message_tx(SDM_CHANNEL, sizeof(body), body);
}
#endif

/*
 * The backend's only way up. A dongle forwards this to USB; a node is the
 * application the messages were for.
 */
void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg == NULL || msg->data == NULL) {
		return;
	}

#if defined(CONFIG_TREADMILL_HR_RX)
	/* First refusal to the slave, because it owns a channel of its own and
	 * every test below is keyed on a channel number this one is not. */
	if (treadmill_hr_rx_message(msg)) {
		return;
	}
#endif

	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE) {
		/* data[0] channel, data[1] the message id being responded to
		 * (0 for an event), data[2] the code. */
#if defined(CONFIG_TREADMILL_ANT_SDM)
		if (msg->data[0] == SDM_CHANNEL &&
		    (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED ||
		     msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED)) {
			/* The end of an acknowledged page-70 reply, and of its
			 * slot (load_sdm_page()). */
			radiant_profile_sdm_reply_result(
				&sdm, msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED);
			load_sdm_page();
			return;
		}
#endif
		if (msg->data[2] != RADIANT_WIRE_EVENT_TX) {
			return;
		}
		if (msg->data[0] == FEC_CHANNEL) {
			load_fec_page();
		}
#if defined(CONFIG_TREADMILL_ANT_SDM)
		else if (msg->data[0] == SDM_CHANNEL) {
			load_sdm_page();
		}
#endif
		return;
	}

	/*
	 * THE CONTROL PAGES ARRIVE HERE, as ACKNOWLEDGED data on a channel this
	 * node is the MASTER of. That is not the usual direction and it is the
	 * whole of FE-C's "C": a controller sends an acknowledged message into
	 * a master's channel and the master answers on its next page 71.
	 *
	 * radiant/src/radiant_burst.c refuses at config time any backend that
	 * cannot acknowledge, which is the right behaviour and means this path
	 * is not portable to every backend for free. It is worth knowing that
	 * before the first control page rather than at it.
	 */
	if ((msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	     msg->id == RADIANT_WIRE_MESG_EXT_ACKNOWLEDGED_DATA_ID) &&
	    msg->len >= 9u && msg->data[0] == FEC_CHANNEL) {
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		/* 12.3.9: a provenance request never reaches page 71. Nothing is
		 * taken while provenance is not served. */
		if (prov_glue_intercept(FEC_CHANNEL, &msg->data[1], msg->len - 1u)) {
			return;
		}
#endif
		queue_control_page(&msg->data[1]);
	}

#if defined(CONFIG_TREADMILL_ANT_SDM)
	/*
	 * A DISPLAY'S PAGE 70 ON THE SDM CHANNEL. Rev 1.6 6.7.1 [MD_0013]: the
	 * SDM "shall be able to transmit the capabilities page upon request",
	 * and page 22 is this profile's only validity signal - a display that
	 * asks for it and hears nothing assumes every field is valid,
	 * calories included. Before 2026-12-11 this branch did not exist and
	 * the request was dropped.
	 *
	 * No workqueue hop: it touches only the on-request slot, which
	 * load_sdm_page() reads on this same thread (radiant_event). An
	 * unsupported page or command type is answered by not responding, as
	 * Common Pages expects.
	 */
	if ((msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	     msg->id == RADIANT_WIRE_MESG_EXT_ACKNOWLEDGED_DATA_ID) &&
	    msg->len >= 9u && msg->data[0] == SDM_CHANNEL &&
	    msg->data[1] == RADIANT_PROFILE_SDM_PAGE_REQUEST) {
		int rc = radiant_profile_sdm_handle_request(&sdm, &msg->data[1]);

		LOG_DBG("SDM page 70 for page 0x%02x: %d", msg->data[7], rc);
	}
#endif
}

static int ant_master_start(uint8_t channel, uint16_t devnum,
			    uint8_t device_type, uint16_t period)
{
	radiant_ant_err_t rc;

	rc = radiant_ant_channel_assign(channel, RADIANT_WIRE_CHANNEL_TYPE_MASTER, ANT_NETWORK,
				 0u);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ch%u assign: %d", channel, (int)rc);
		return -EIO;
	}

	rc = radiant_ant_channel_id_set(channel, devnum, device_type, ANT_TRANS_TYPE);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ch%u channel id: %d", channel, (int)rc);
		return -EIO;
	}

	/* THE PERIOD IS THE PROFILE'S AND NOT A CHOICE, and the two here are
	 * eight counts apart in a way that reads as a typo: 8192 is FE-C's
	 * 4.00 Hz and 8134 is SDM's ~4.03 Hz. A receiver told the wrong one
	 * never opens the channel and nothing anywhere names the period as the
	 * reason. */
	rc = radiant_ant_channel_period_set(channel, period);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ch%u period: %d", channel, (int)rc);
		return -EIO;
	}

	rc = radiant_ant_channel_radio_freq_set(channel, ANT_RF_FREQ);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ch%u rf freq: %d", channel, (int)rc);
		return -EIO;
	}

	/* No pre-open stage. It was here to stop the first frame going out
	 * empty, and it never could: radiant_ant_broadcast_message_tx() refuses a
	 * channel that is not open yet (NOT_OPENED, by design), so it only
	 * consumed a page for nothing. open() posts the first slot from
	 * whatever the buffer holds (zeros at boot; FE-C has no page 0x00, so
	 * receivers ignore it) and EVENT_TX after that slot starts the real
	 * stream, group-aligned. */
	rc = radiant_ant_channel_open(channel);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("ch%u open: %d", channel, (int)rc);
		return -EIO;
	}

	return 0;
}

static void node_tick_fn(struct k_work *w)
{
	ARG_UNUSED(w);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/*
	 * THE MEASUREMENT UPDATE (docs/radiant-provenance-spec.md 12.1.8): the one
	 * place this device credits distance. The interval is MEASURED on the
	 * device clock - the work item runs late by its own duration and by any
	 * queue delay, so the nominal 100 ms would read low - and the belt speed
	 * now covers it, once: into the accumulator first (its latch hook takes
	 * point 1 before the update is credited), then into the state the pages'
	 * legacy distance comes from, so the signed and the broadcast distance
	 * come from the same update and cannot drift apart.
	 */
	{
		uint64_t now = node_clock_now();
		uint64_t ms = node_clock_ms(now);

		(void)treadmill_prov_distance_update(&distance_carry, &distance,
						     state.belt_speed_mm_s, now);
		treadmill_state_tick(&state, (uint32_t)(ms - node_ms));
		node_ms = ms;
	}
#else
	/* The physics. Told how much time passed rather than reading a clock,
	 * which is what lets the same function run inside a ztest. */
	treadmill_state_tick(&state, NODE_TICK_MS);
#endif

	/* The slow, level-valued things a source may want a thread context
	 * for. Never stride events; see the seam. */
	treadmill_source_poll();

#if defined(CONFIG_TREADMILL_CTRL_POLICY_EXCLUSIVE)
	/*
	 * Expire an idle ANT+ claim. THE ONLY RELEASE IT HAS: ANT+ is
	 * connectionless, so a head unit that has walked away generates no
	 * event at all - it simply stops sending page 51. A BLE owner is not
	 * touched here; that one is released by Reset or by a disconnect.
	 */
	radiant_ctrl_tick((uint32_t)k_uptime_get_32());
#endif

#if defined(CONFIG_TREADMILL_BLE)
	/* The advertising watchdog (radiant_ble_adv.h): cheap unless a probe
	 * is due, and the backstop for advertising ending unseen. */
	treadmill_ble_tick();
#endif

	publish();

	k_work_schedule(&node_tick, K_MSEC(NODE_TICK_MS));
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
static void unit_boot_fn(void *arg)
{
	struct radiant_product_unit *unit = arg;

	(void)radiant_product_unit_boot(CONFIG_TREADMILL_DEVICE_NUMBER, unit);
}

/*
 * The treadmill's measurement side (docs/radiant-provenance-spec.md 12.1.4, 12.1.5;
 * src/treadmill_prov.h): class 3, the source TREADMILL_PROVENANCE_SOURCE
 * names (fixed), vouch bit 0 as a floor on the simulator (ruling R107), the
 * time and distance column's fixed values, firmware id variant 3, no
 * sibling. U is twice the node tick's nominal 100 ms: the work item runs late
 * by its own duration and by queue delay, and U is the LONGEST interval
 * between updates (12.1.8), so a late tick still covers its boundary before
 * the signing wait (min(U, 1 s)) gives up on it. Served on FE-C, the only
 * channel, with the FE-C carriage's floor T and checkpoint budget.
 */
static void treadmill_provenance_start(uint16_t devnum)
{
	const struct treadmill_prov_params params = {
		.devnum = devnum,
		.trans_type = ANT_TRANS_TYPE,
		.serve_ch = FEC_CHANNEL,
		.source = IS_ENABLED(CONFIG_TREADMILL_PROVENANCE_SOURCE_BELT)
				  ? RADIANT_PROFILE_PROV_SOURCE_TREADMILL_BELT
				  : RADIANT_PROFILE_PROV_SOURCE_TREADMILL_MOTOR,
		.simulated = IS_ENABLED(CONFIG_TREADMILL_SOURCE_SIMULATED),
		.update_period = (2u * NODE_TICK_MS * NODE_CLOCK_HZ) / 1000u,
		.version = radiant_product_get()->version,
		.build_id = CONFIG_PROV_GLUE_BUILD_ID,
		.floor_t = CONFIG_RADIANT_SEC_PROVENANCE_FEC_FLOOR_T,
		.budget16 = CONFIG_RADIANT_SEC_PROVENANCE_FEC_BUDGET,
	};
	struct prov_glue_cfg cfg;
	int                  err;

	if (radiant_node_provenance_state() != RADIANT_SEC_PROV_ACTIVE) {
		LOG_INF("provenance: not active (see `provenance status`); nothing served");
		return;
	}
	treadmill_prov_cfg(&params, &cfg);
	/* The accumulator is quiescent: the node tick is not scheduled yet. */
	err = prov_glue_init(&cfg, &distance);
	if (err == 0) {
		err = prov_glue_serve();
	}
	if (err != 0) {
		LOG_ERR("provenance: not served (%d)", err);
		return;
	}
	k_mutex_lock(&fec_step_lock, K_FOREVER);
	err = radiant_profile_fec_tx_set_ext(&fec, &prov_glue_fec_ext);
	k_mutex_unlock(&fec_step_lock);
	if (err != 0) {
		prov_glue_unserve();
		LOG_ERR("provenance: the slot client was refused (%d); not served", err);
		return;
	}
	LOG_INF("provenance: serving on FE-C, class 3 (time and distance)");
}

/* `prov cert <hex>`: every channel closes before the record is written
 * (12.1.8: no flash write under an open channel); the device then reboots.
 * The heart-rate slave is a channel too. */
int prov_glue_app_close_channels(void)
{
	(void)radiant_ant_channel_close(FEC_CHANNEL);
#if defined(CONFIG_TREADMILL_HR_RX)
	(void)radiant_ant_channel_close(HR_RX_CHANNEL);
#endif
	return 0;
}
#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

int main(void)
{
	struct radiant_profile_fec_tx_cfg fec_cfg;
	const struct radiant_product     *product = radiant_product_get();
	struct radiant_product_unit       unit;
	uint16_t                          devnum;
	int                               err;

	/*
	 * Assembled by the preprocessor into ONE string literal before it
	 * reaches the macro, rather than by putting an #if inside the argument
	 * list. Preprocessor directives inside a function-like macro's
	 * arguments are undefined behaviour in C, and LOG_INF is a macro -
	 * it happens to work on some toolchains, which is the worst of both.
	 */
#if defined(CONFIG_TREADMILL_ANT_SDM)
#define ANT_BANNER "ANT+ 0x11 FE-C + 0x7C SDM"
#else
#define ANT_BANNER "ANT+ 0x11 FE-C only (SDM disabled)"
#endif
	LOG_INF("RadiANT treadmill: " ANT_BANNER);

	if (radiant_ant_init() != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("radiant_ant_init failed");
		return 0;
	}

	/*
	 * Device number and serial from the identity record (ADR 0009). On the
	 * first boot of a part with no record, radiant_node_ident_boot()
	 * generates K_dev from the on-chip TRNG and stores it first (ADR 0020),
	 * so every treadmill flashed from one build gets its own number - which
	 * a gym needs.
	 *
	 * radiant_product_unit_boot() owns the failure branch. A development
	 * build falls back to the Kconfig number with no transforms, logged as
	 * an error on every boot: on that branch every machine built from the
	 * same image shares one identity, which for a gym is fatal. A strict
	 * build (CONFIG_RADIANT_PRODUCT_STRICT) does not return until the
	 * identity boots - nothing is on the air yet, so that is staying off it.
	 * See docs/treadmill-reference-design.md.
	 *
	 * The common-page identity (0x50/0x51) is not the ANT channel id -
	 * conflating them produces a machine that is found and then
	 * misidentifies itself. It comes from radiant_product
	 * (CONFIG_RADIANT_PRODUCT_*, the record the BLE DIS strings come from
	 * too) and the unit's 32-bit serial; production checklist item 2 in
	 * docs/treadmill-reference-design.md.
	 */
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* Under api_lock: with provenance, radiant_sec_kdf() and _cmac() assert
	 * it (the shared AES key schedule is not re-entrant, and provenance's
	 * worker reaches it too), and the identity derivation inside the unit
	 * boot is a caller like any other. Nothing is on the air yet, so a
	 * strict build's retry loop holding it delays nothing. */
	(void)radiant_ant_provenance_locked(unit_boot_fn, &unit);
#else
	(void)radiant_product_unit_boot(CONFIG_TREADMILL_DEVICE_NUMBER, &unit);
#endif
	devnum = unit.devnum;

	treadmill_state_init(&state);
	treadmill_state_set_energy_config(&state, CONFIG_TREADMILL_ENERGY_RUN_ABOVE_MM_S,
					  CONFIG_TREADMILL_ENERGY_WALK_BELOW_MM_S,
					  IS_ENABLED(CONFIG_TREADMILL_ENERGY_NET));
	treadmill_session_init(&session, &motion_policy);
	atomic_set(&session_epoch, (atomic_val_t)session.epoch);
	/* A key report the source made before the session existed would
	 * otherwise be lost: the session starts UNKNOWN. */
	treadmill_source_key_resync();
	/* The machine range bounds every command path, FE-C page 51 included.
	 * Kconfig's ranges already keep 0 inside it; asserted at file scope. */
	(void)treadmill_state_set_limits(
		&state, treadmill_fec_incline_from_ftms(CONFIG_TREADMILL_MIN_INCLINE_DECI),
		treadmill_fec_incline_from_ftms(CONFIG_TREADMILL_MAX_INCLINE_DECI),
		treadmill_mm_s_from_ftms_speed(CONFIG_TREADMILL_MAX_SPEED_CENTI_KPH));

	/*
	 * WHAT THIS MACHINE ADVERTISES, from what its driver implements (the
	 * source registered from a SYS_INIT, before main()) and the Kconfig
	 * switches that can only take a capability away. FE-C page 54's
	 * Simulation bit and FTMS's Target Setting bits are claims; they are
	 * made exactly when the command they promise will be honoured.
	 */
	{
		struct treadmill_source_caps src;
		const struct treadmill_caps_cfg ccfg = {
			.allow_speed = IS_ENABLED(CONFIG_TREADMILL_CAP_SPEED_TARGET),
			.allow_incline = IS_ENABLED(CONFIG_TREADMILL_CAP_INCLINE_TARGET),
			.heart_rate = IS_ENABLED(CONFIG_TREADMILL_HR_RX),
			.energy = IS_ENABLED(CONFIG_TREADMILL_FEC_METABOLIC),
		};
		struct treadmill_cmd_cfg cmd_cfg = {
			.state = &state,
			.session = &session,
#if defined(CONFIG_TREADMILL_CTRL_POLICY_EXCLUSIVE)
			.ctrl_owner = radiant_ctrl_owner,
			.fec_claim = fec_claim,
#endif
		};

		treadmill_source_get_caps(&src);
		treadmill_caps_derive(&src, &ccfg, &caps);
		cmd_cfg.incline_cmd = caps.incline_cmd;
		cmd_cfg.speed_cmd = caps.speed_cmd;
		treadmill_cmd_bind(&cmd_cfg);

#if defined(CONFIG_TREADMILL_CTRL_POLICY_EXCLUSIVE)
		/* Pages 50/51 are gated only when Simulation mode is declared;
		 * otherwise they are ungated and answer NOT_SUPPORTED. */
		radiant_ctrl_init(CONFIG_TREADMILL_CTRL_ANT_TIMEOUT_MS,
				  caps.fec_simulation ? RADIANT_CTRL_GATE_SIMULATION : 0u);
#endif
	}

	memset(&fec_cfg, 0, sizeof(fec_cfg));
	(void)radiant_product_fill_common_id(product, unit.serial, &fec_cfg.id);
	fec_cfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TREADMILL;
	/*
	 * SIMULATION MODE IS WHAT UNLOCKS PAGE 51, and declaring it is a claim
	 * this node has to be able to keep: a controller reads page 54, sees
	 * bit 2, and only then sends a track-resistance command. The bit and
	 * the honouring go together in both directions, which is why the bit
	 * is DERIVED (treadmill_caps.c): set exactly when a page 51 would
	 * reach a set_incline() the source implements.
	 */
	fec_cfg.caps.capabilities = caps.fec_simulation ? RADIANT_PROFILE_FEC_CAP_SIMULATION : 0u;
	radiant_profile_fec_inbox_init(&fec_cmd_inbox, fec_cfg.caps.capabilities, true);
	fec_cfg.caps.max_resistance_valid = false;
#if defined(CONFIG_TREADMILL_FEC_METABOLIC)
	fec_cfg.metabolic = true;
#endif

	err = radiant_profile_fec_tx_init(&fec, &fec_cfg);
	if (err != 0) {
		LOG_ERR("radiant_profile_fec_tx_init: %d", err);
		return 0;
	}

#if defined(CONFIG_TREADMILL_ANT_SDM)
	{
		struct radiant_profile_sdm_cfg sdm_cfg;

		memset(&sdm_cfg, 0, sizeof(sdm_cfg));
		(void)radiant_product_fill_common_id(product, unit.serial, &sdm_cfg.id);
		/* OTHER, not laces and not midsole: this is not on anybody's
		 * shoe, and a receiver that draws a foot-pod icon from the
		 * location field should not draw one here. */
		sdm_cfg.location = RADIANT_PROFILE_SDM_LOC_OTHER;
		sdm_cfg.battery = RADIANT_PROFILE_SDM_BATTERY_NEW; /* mains */
		sdm_cfg.health = RADIANT_PROFILE_SDM_HEALTH_OK;
		/* On this profile the capability bits ARE the validity signal -
		 * there is no 0xFF sentinel anywhere - so these must name
		 * exactly the fields this machine really produces. No calories
		 * bit unless page 18's estimate is compiled in - and without
		 * the bit the master sends no page 3 either, so the estimate
		 * never reaches a foot-pod receiver by the back door. Page 22
		 * itself goes out on request (radiant_ant_on_message()). */
		sdm_cfg.caps.flags = RADIANT_PROFILE_SDM_CAP_TIME |
				     RADIANT_PROFILE_SDM_CAP_DISTANCE |
				     RADIANT_PROFILE_SDM_CAP_SPEED |
				     RADIANT_PROFILE_SDM_CAP_LATENCY |
				     RADIANT_PROFILE_SDM_CAP_CADENCE;
#if defined(CONFIG_TREADMILL_FEC_METABOLIC)
		sdm_cfg.caps.flags |= RADIANT_PROFILE_SDM_CAP_CALORIES;
#endif

		err = radiant_profile_sdm_init(&sdm, &sdm_cfg);
		if (err != 0) {
			LOG_ERR("radiant_profile_sdm_init: %d", err);
			return 0;
		}
	}
#endif

	/*
	 * Between the profiles and the channels opening, which is the only
	 * correct window: the profiles must exist before a report can land in
	 * them, and the source must be running before a channel opens so the
	 * first staged page already carries a reading.
	 *
	 * The NAME is logged rather than the option, so a manufacturer reads
	 * THEIR driver's name at boot - or the reference simulator's, and there
	 * is no third answer. A -ENODEV here is the deliberate
	 * CONFIG_TREADMILL_SOURCE_CUSTOM failure.
	 */
	err = treadmill_source_start();
	if (err != 0) {
		LOG_ERR("treadmill source did not start: %d", err);
	} else {
		LOG_INF("treadmill source: %s", treadmill_source_name());
	}

	publish();

	if (radiant_ant_network_address_set(ANT_NETWORK, ant_plus_key) !=
	    RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("network key");
		return 0;
	}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* The device clock starts: the first node tick's update covers the time
	 * from here, for the accumulator and the state alike. Then provenance,
	 * before FE-C opens, so the first slot already has its client and the
	 * first acknowledged frame its intercept. */
	radiant_profile_energy_init(&distance);
	treadmill_prov_distance_init(&distance_carry);
	{
		uint64_t now = node_clock_now();

		(void)radiant_profile_energy_start(&distance, now);
		node_ms = node_clock_ms(now);
	}
	treadmill_provenance_start(devnum);
#endif

	if (ant_master_start(FEC_CHANNEL, devnum, RADIANT_PROFILE_FEC_DEVICE_TYPE,
			     RADIANT_PROFILE_FEC_PERIOD) != 0) {
		return 0;
	}
#if defined(CONFIG_TREADMILL_ANT_SDM)
	/*
	 * FALLS THROUGH ON FAILURE, and it used to `return 0`.
	 *
	 * That early return was a second, independent path to "BLE never
	 * starts" - and to "the heart-rate slave never starts" - triggered by
	 * something with no connection to either: a failure to open the
	 * SECOND ANT+ master. It reported nothing beyond the ch%u log line
	 * already emitted inside ant_master_start(), so the symptom was a node
	 * transmitting FE-C perfectly with no BLE and no explanation.
	 *
	 * Falling through is also the right product behaviour on its own
	 * terms: SDM is the compatibility channel, and losing it should cost
	 * the watches that only speak foot pod, not the head unit and the
	 * phone as well. The FE-C master above still returns, because without
	 * it there is no treadmill on the air at all.
	 */
	if (ant_master_start(SDM_CHANNEL, devnum, RADIANT_PROFILE_SDM_DEVICE_TYPE,
			     RADIANT_PROFILE_SDM_PERIOD) != 0) {
		LOG_ERR("the SDM master did not start; continuing with FE-C "
			"only. Anything that pairs with a foot pod - Zwift Run, "
			"most watches - will not see this machine.");
	}
#endif

	k_work_schedule(&node_tick, K_MSEC(NODE_TICK_MS));
	LOG_INF("transmitting: device #%u", devnum);

#if defined(CONFIG_TREADMILL_HR_RX)
	/* Phase 5, after the masters: a slave that fails to acquire must not
	 * look like a master that failed to transmit. */
	err = treadmill_hr_rx_start(HR_RX_CHANNEL);
	if (err != 0) {
		LOG_ERR("the heart-rate slave did not start: %d. The machine "
			"still runs; page 16's heart-rate field stays invalid.",
			err);
	}
#endif

#if defined(CONFIG_TREADMILL_BLE)
	/*
	 * Last, for the same reason apps/hrm_ble starts its controller last:
	 * bringing BLE up after the ANT+ channels means a failure to advertise
	 * cannot be mistaken for a failure to transmit.
	 *
	 * THE RETURN IS CAPTURED, and it used to be cast to (void).
	 * treadmill_ble_start() LOG_ERRs every step it can fail at, so this
	 * line adds little on its own - but "little" is not "nothing": it is
	 * the one place that says the node is now ANT+-only, in one line, at
	 * the level a reader greps for, rather than leaving that conclusion to
	 * be assembled from an error further up and the absence of the
	 * advertising line further down.
	 */
	err = treadmill_ble_start(devnum, unit.serial, &caps);
	if (err != 0) {
		/* Only fatal steps get here (controller or RSC init): a
		 * failed first advertising start is retried by radiant_ble_adv
		 * and returns 0. */
		LOG_ERR("BLE did not start: %d. The ANT+ masters above are "
			"unaffected and this node is now ANT+ only - no FTMS, "
			"no RSC, and nothing to find in a BLE scan.", err);
	}
#endif

	return 0;
}
