/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ADR 0018 candidate (d2): the gate with two timeslot sessions and bookings.
 * docs/evidence/adr18-eval/d2.md.
 *
 * What these pin, each a property the design rests on:
 *   - a booking is placed in the session the scan is NOT using, while the
 *     scan's grant is live (Phase 0c F2 layout A), and the arm it was for is
 *     staged behind it with no second request;
 *   - every refusal of a booking reaches the core only as a synchronous
 *     refusal of that arm, and a refused scan extension reaches no booking;
 *   - a grant on one session is never torn down by the other session's
 *     low-priority signals (they share MPSL_TIMER0 and the radio);
 *   - a booking's grant with nothing staged is handed straight back without
 *     the backend, so the other session's staged op is never programmed into
 *     the wrong grant;
 *   - the elastic lead backs off on an elastic BLOCKED and recovers on grants;
 *   - with one session (the arbiter refuses the second) the gate is master's.
 *
 * Built against the same fakes as test_gate.c. The suite's before() asks the
 * fake arbiter for two sessions; test_gate.c's never does, so every older case
 * runs against the d2 gate in its single-session fallback.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <mpsl_timeslot.h>
#include <nrf_errno.h>

#include "radiant_radio_nrf_gate.h"

#include "../../fake_radio.h"
#include "../fake_mpsl.h"
#include "../fake_swi.h"
#include "../gate_probe.h"

#if defined(CONFIG_RADIANT_GATE_MPSL_D2)

#define WORK_MS 20

#define ROLE_NONE 0u
#define ROLE_OP   1u
#define ROLE_BOOK 2u

/* A scan chunk that starts well ahead, and a tracked window behind it. Both a
 * long way out, so no backstop (t_from - now + 20 ms) fires mid-test. */
#define SCAN_LEAD_US   400000u
#define SCAN_LEN_US    60000u
#define TRACK_AFTER_US 70000u   /* tracked window's t_from after the scan's */
#define TRACK_LEN_US   1000u

static struct gate_probe p;

static void d2_before(void *fixture)
{
	ARG_UNUSED(fixture);

	gate_shutdown();
	k_msleep(WORK_MS);

	fake_radio_bring_up();
	fake_mpsl_reset();
	fake_backend_reset();
	fake_swi_reset();
	gate_probe_reset_elastic();
	fake_mpsl_set_max_sessions(2u);

	zassert_equal(RADIANT_RADIO_OK_RC, gate_init(), "gate_init failed");
	zassert_true(fake_mpsl_is_open_s(0u) && fake_mpsl_is_open_s(1u),
		     "both sessions must be open");
	k_msleep(WORK_MS);
	/* Each session spends one EARLIEST slot on its anchor. */
	zassert_equal(1u, fake_mpsl_requests_s(0u), NULL);
	zassert_equal(1u, fake_mpsl_requests_s(1u), NULL);
	zassert_equal(MPSL_TIMESLOT_REQ_TYPE_EARLIEST,
		      fake_mpsl_last_request_s(1u)->request_type, NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	gate_probe_read(&p);
	zassert_equal(2u, p.n_open, NULL);
	zassert_true(p.d2_on, NULL);
	zassert_true(p.s_anchor_valid[0] && p.s_anchor_valid[1], NULL);
}

static void d2_after(void *fixture)
{
	ARG_UNUSED(fixture);
	gate_shutdown();
	k_msleep(WORK_MS);
	fake_mpsl_set_max_sessions(1u);
	fake_mpsl_target(0u);
	gate_probe_reset_elastic();
}

ZTEST_SUITE(radiant_gate_d2, NULL, NULL, d2_before, d2_after, NULL);

static void assert_invariant(void)
{
	gate_probe_read(&p);
	zassert_equal(p.granted, p.grant_end_calls, "%u granted, %u hand-backs",
		      p.granted, p.grant_end_calls);
	zassert_false(p.hw_held, "the radio is still on loan");
	zassert_equal(p.grant_end_calls, fake_backend()->on_grant_end, NULL);
	zassert_equal(0u, fake_mpsl_viol_low_prio_action(), NULL);
	zassert_equal(0u, fake_mpsl_viol_end_when_ended(), NULL);
	zassert_equal(0u, fake_mpsl_viol_action_no_slot(), NULL);
	zassert_equal(0u, p.overstayed + p.invalid_return + p.unknown_signal, NULL);
}

/* A scan chunk placed and granted. Returns the scan's t_from. */
static radiant_time_t scan_granted(void)
{
	radiant_time_t from = radiant_radio_now() + SCAN_LEAD_US;

	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, from, from + SCAN_LEN_US, 0u,
				   RADIANT_GATE_PRIO_NORMAL), NULL);
	k_msleep(WORK_MS);
	zassert_equal(0u, fake_mpsl_last_session(), "the scan went to session 0");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	gate_probe_read(&p);
	zassert_true(p.granted_flag && p.hw_held, NULL);
	return from;
}

ZTEST(radiant_gate_d2, test_d2_a_booking_goes_to_the_free_session_and_serves_its_arm)
{
	radiant_time_t scan = scan_granted();
	radiant_time_t t = scan + TRACK_AFTER_US;
	uint32_t       req0 = fake_mpsl_requests_s(0u);
	uint32_t       req1 = fake_mpsl_requests_s(1u);

	/* Booked while the scan's grant is live: F2 layout A. */
	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	zassert_equal(req1 + 1u, fake_mpsl_requests_s(1u),
		      "the booking was not placed in the other session");
	zassert_equal(req0, fake_mpsl_requests_s(0u), NULL);
	zassert_equal(MPSL_TIMESLOT_REQ_TYPE_NORMAL,
		      fake_mpsl_last_request_s(1u)->request_type, NULL);
	zassert_equal(MPSL_TIMESLOT_PRIORITY_HIGH,
		      fake_mpsl_last_request_s(1u)->params.normal.priority, NULL);
	/* The booked timeslot is the fixed class's: window + 250 head + 250
	 * tail + 750 end margin. */
	zassert_equal(TRACK_LEN_US + 1250u,
		      fake_mpsl_last_request_s(1u)->params.normal.length_us, NULL);
	gate_probe_read(&p);
	zassert_equal(ROLE_BOOK, p.role[1], NULL);
	zassert_true(p.granted_flag, "booking must not disturb the live grant");

	/* The scan ends on its own close and hands back. */
	gate_release();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_SESSION_IDLE), NULL);

	/* The tracked window is armed into its booking: no new request. */
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	k_msleep(WORK_MS);
	zassert_equal(req1 + 1u, fake_mpsl_requests_s(1u), "a second request was placed");
	gate_probe_read(&p);
	zassert_equal(1u, p.book_hit, NULL);
	zassert_equal(1u, p.op_sess, NULL);
	zassert_true(p.pending, NULL);

	/* Its grant arrives and is programmed. */
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	zassert_equal(2u, fake_backend()->on_grant, "the booked op was not programmed");
	gate_probe_read(&p);
	zassert_true(p.granted_flag, NULL);
	zassert_false(p.extendable, NULL);
	zassert_equal(750u, p.end_margin_us, NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	assert_invariant();
}

/* ADR 0021 decision 5: a chunk armed into a booking's tail is served from the
 * air already held, asks for no request and no extension, and a chunk reaching
 * past the booked air is not served from it. */
ZTEST(radiant_gate_d2, test_d2_a_chunk_inside_a_booked_tail_is_served_from_the_grant)
{
	radiant_time_t t = radiant_radio_now() + TRACK_AFTER_US;
	const uint32_t tail = 10000u;
	uint32_t       req1;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, (uint16_t)tail), NULL);
	k_msleep(WORK_MS);
	zassert_equal(TRACK_LEN_US + tail + 1250u,
		      fake_mpsl_last_request_s(0u)->params.normal.length_us, NULL);
	/* The tracked window asks for its plain follow-on, inside the booking. */
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	req1 = fake_mpsl_requests_s(0u);
	/* The fake's grant starts when it is signalled, not at t. */
	t = radiant_radio_now();

	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_RX, t + 200u,
				   t + tail - 500u, 0u,
				   RADIANT_GATE_PRIO_NORMAL),
		      "the chunk must ride the held air");
	k_msleep(WORK_MS);
	zassert_equal(req1, fake_mpsl_requests_s(0u), "a request was placed for it");
	gate_probe_read(&p);
	zassert_false(p.extendable, "the booked grant must stay fixed-length");
	zassert_not_equal(GATE_GRANTED,
			  gate_acquire(GATE_OP_RX, t + 200u,
				       t + TRACK_LEN_US + tail + 2000u, 0u,
				       RADIANT_GATE_PRIO_NORMAL),
			  "a chunk past the booked air must not be served from it");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
}

/* The class a booking and its operation must share is fixed or elastic, not
 * receive or transmit: a transmit inside a tracked window's booking takes it.
 * tests/fake_radio.c's fbk_match_air() models this. */
ZTEST(radiant_gate_d2, test_d2_a_transmit_takes_a_tracked_windows_booking)
{
	radiant_time_t t = radiant_radio_now() + TRACK_AFTER_US;
	uint32_t       req;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	req = fake_mpsl_requests();
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_TX, t + 100u, t + 400u, 0u, RADIANT_GATE_PRIO_HIGH),
		      NULL);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_equal(1u, p.book_hit, "the transmit did not take the booking");
	zassert_equal(req, fake_mpsl_requests(), "a request of its own was placed");
}

/* Two masters 3 ms apart. MPSL refuses the second one's booking, whose air the
 * first one's follow-on holds; its transmit is still served, from that held air,
 * because the grant is asked before the bookings. fake_radio.c does it in the
 * same order, and api's test_two_masters_close_the_first_is_deaf rests on it. */
ZTEST(radiant_gate_d2, test_d2_a_transmit_with_a_refused_booking_rides_the_held_grant)
{
	const uint32_t air = 226u, follow = 4550u;
	radiant_time_t t = radiant_radio_now() + TRACK_AFTER_US;
	uint32_t       req;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + air, (uint16_t)follow), NULL);
	zassert_equal(GATE_BOOK_OK, gate_book(t + 3000u, t + 3000u + air, (uint16_t)follow), NULL);
	k_msleep(WORK_MS);
	(void)fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_true(p.book_failed[1], NULL);
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_TX, t, t + air, (uint16_t)follow,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	k_msleep(WORK_MS);
	fake_radio_advance_to(t - 250u);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	fake_radio_advance_to(t + air + 100u);
	req = fake_mpsl_requests();
	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_TX, t + 3000u, t + 3000u + air, (uint16_t)follow,
				   RADIANT_GATE_PRIO_HIGH), "not served from the held air");
	k_msleep(WORK_MS);
	zassert_equal(req, fake_mpsl_requests(), NULL);
	gate_probe_read(&p);
	zassert_equal(0u, p.book_denied, NULL);
	/* 4.6 ms behind, its frame would end past the held air. */
	zassert_not_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_TX, t + 4600u, t + 4600u + air, (uint16_t)follow,
				   RADIANT_GATE_PRIO_HIGH), NULL);
}

/* The same for a receive, and where the held air ends: a frame has to end 250 us
 * (TAIL_MARGIN_US) before the grant does. tests/fake_radio.c's fbk_in_grant(). */
ZTEST(radiant_gate_d2, test_d2_held_air_is_asked_first_and_to_the_frames_end)
{
	const uint32_t air = 96u, follow = 4550u;
	radiant_time_t t = radiant_radio_now() + TRACK_AFTER_US;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + air, (uint16_t)follow), NULL);
	zassert_equal(GATE_BOOK_OK, gate_book(t + 2000u, t + 5000u, 0u), NULL);
	k_msleep(WORK_MS);
	(void)fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_true(p.book_failed[1], NULL);
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_TX, t, t + air, (uint16_t)follow,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	k_msleep(WORK_MS);
	fake_radio_advance_to(t - 250u);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	fake_radio_advance_to(t + air + 100u);
	zassert_equal(t + air + follow, gate_held_until(), NULL);
	zassert_equal(GATE_GRANTED,
		      gate_acquire(GATE_OP_RX, t + 2000u, t + air + follow, 0u,
				   RADIANT_GATE_PRIO_HIGH), "a receive ending where the air does");
	gate_probe_read(&p);
	zassert_equal(0u, p.book_denied, "the refused booking was asked first");
	zassert_not_equal(GATE_GRANTED,
			  gate_acquire(GATE_OP_RX, t + 2000u, t + air + follow + 1u, 0u,
				       RADIANT_GATE_PRIO_HIGH), "one ending 1 us later");
}

ZTEST(radiant_gate_d2, test_d2_a_refused_booking_refuses_only_its_own_arm)
{
	radiant_time_t t = radiant_radio_now() + SCAN_LEAD_US;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_equal(0u, fake_mpsl_last_session(), "the free session is 0 here");
	/* MPSL refuses it at placement. Nobody is waiting, so nobody is told. */
	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_equal(1u, p.book_blocked, NULL);
	zassert_true(p.book_failed[0], NULL);
	zassert_equal(0u, fake_backend()->on_denied, "a booking refusal reached the core");

	/* The arm it was for is refused synchronously, as a refused fresh request
	 * for that window would have been. */
	zassert_equal(GATE_DENIED,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	gate_probe_read(&p);
	zassert_equal(1u, p.book_denied, NULL);
	zassert_equal(ROLE_NONE, p.role[0], "the session is free again");
	assert_invariant();
}

/* A refused booking that asked for a scan tail is placed once more at its
 * plain length, so the tail costs listening and not the slot; refused again,
 * it refuses its arm as any refused booking does. */
ZTEST(radiant_gate_d2, test_d2_a_refused_tail_booking_is_placed_again_without_the_tail)
{
	radiant_time_t t = radiant_radio_now() + 60000u;
	uint32_t       req0;

	zassert_equal(GATE_BOOK_OK, gate_book_tail(t, t + TRACK_LEN_US, 0u, 10000u), NULL);
	k_msleep(WORK_MS);
	zassert_equal(0u, fake_mpsl_last_session(), NULL);
	zassert_equal(TRACK_LEN_US + 10000u + 1250u,
		      fake_mpsl_last_request_s(0u)->params.normal.length_us, NULL);
	req0 = fake_mpsl_requests_s(0u);

	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	zassert_equal(req0 + 1u, fake_mpsl_requests_s(0u), "not placed again");
	zassert_equal(TRACK_LEN_US + 1250u,
		      fake_mpsl_last_request_s(0u)->params.normal.length_us,
		      "placed again with the tail");
	gate_probe_read(&p);
	zassert_false(p.book_failed[0], NULL);
	zassert_equal(ROLE_BOOK, p.role[0], NULL);

	/* Refused again: no third request, and the arm is refused. */
	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	zassert_equal(req0 + 1u, fake_mpsl_requests_s(0u), "placed a third time");
	gate_probe_read(&p);
	zassert_true(p.book_failed[0], NULL);
	zassert_equal(GATE_DENIED,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	zassert_equal(0u, fake_backend()->on_denied, NULL);
}

/*
 * Phase 4, F2. The core books a window carrying a joiner and arms into it in
 * the same pass, before MPSL has answered, so the session is ROLE_OP when the
 * refusal comes. It is still placed again at plain length, the staged window is
 * still served, and the core is told nothing: the refusal costs the joiner's
 * air, never the earlier slot. Refused again, the window is denied.
 */
ZTEST(radiant_gate_d2, test_d2_a_refused_joined_booking_still_serves_the_armed_window)
{
	radiant_time_t t = radiant_radio_now() + 60000u;
	const uint32_t join = 9000u;
	uint32_t       req0;

	zassert_equal(GATE_BOOK_OK, gate_book_tail(t, t + TRACK_LEN_US, 0u, (uint16_t)join),
		      NULL);
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	gate_probe_read(&p);
	zassert_equal(1u, p.book_hit, NULL);
	zassert_equal(ROLE_OP, p.role[0], NULL);
	k_msleep(WORK_MS);
	zassert_equal(0u, fake_mpsl_last_session(), NULL);
	zassert_equal(TRACK_LEN_US + join + 1250u,
		      fake_mpsl_last_request_s(0u)->params.normal.length_us, NULL);
	req0 = fake_mpsl_requests_s(0u);

	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	zassert_equal(req0 + 1u, fake_mpsl_requests_s(0u), "not placed again");
	zassert_equal(TRACK_LEN_US + 1250u,
		      fake_mpsl_last_request_s(0u)->params.normal.length_us,
		      "placed again with the joiner's air");
	zassert_equal(0u, fake_backend()->on_denied, "the armed window was denied");
	gate_probe_read(&p);
	zassert_equal(ROLE_OP, p.role[0], NULL);
	zassert_true(p.pending, "the staged window was dropped");
	zassert_equal(0u, p.op_sess, NULL);

	/* The plain request is granted and the window programmed. */
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	zassert_equal(1u, fake_backend()->on_grant, "the armed window was not programmed");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	assert_invariant();
}

ZTEST(radiant_gate_d2, test_d2_a_joined_booking_refused_twice_denies_the_armed_window)
{
	radiant_time_t t = radiant_radio_now() + 60000u;
	uint32_t       req0;

	zassert_equal(GATE_BOOK_OK, gate_book_tail(t, t + TRACK_LEN_US, 0u, 9000u), NULL);
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	k_msleep(WORK_MS);
	req0 = fake_mpsl_requests_s(0u);
	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	zassert_equal(req0 + 1u, fake_mpsl_requests_s(0u), "placed a third time");
	zassert_equal(1u, fake_backend()->on_denied, "the refusal never reached the core");
	gate_probe_read(&p);
	zassert_equal(ROLE_NONE, p.role[0], NULL);
	zassert_false(p.pending, NULL);
	assert_invariant();
}

/* MPSL refuses a tailed booking from inside mpsl_timeslot_request(). The booking
 * put back without its tail must still be placed: cleared with the request just
 * sent, it held its session for good (bench 2026-12-22, abf6: one session at
 * role 2, owes 0 to the end of the run, every scan chunk refused). */
ZTEST(radiant_gate_d2, test_d2_a_tailed_booking_refused_inside_the_request_is_placed_again)
{
	radiant_time_t t = radiant_radio_now() + 60000u;
	uint32_t       req0 = fake_mpsl_requests_s(0u);
	uint32_t       len0;

	fake_mpsl_answer_inline(MPSL_TIMESLOT_SIGNAL_BLOCKED, 1u);
	zassert_equal(GATE_BOOK_OK, gate_book_tail(t, t + TRACK_LEN_US, 0u, 9000u), NULL);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_equal(1u, p.answered_inline, "setup: not refused inside the call");
	zassert_equal(req0 + 2u, fake_mpsl_requests_s(0u), "the booking was never placed again");
	len0 = fake_mpsl_last_request_s(0u)->params.normal.length_us;
	zassert_true(len0 < 9000u, "placed again with its tail (%u us)", len0);

	/* Granted with nothing staged: handed back, and the session is free. */
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_SESSION_IDLE);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_equal(ROLE_NONE, p.role[0], "the session is still held");
	assert_invariant();
}

/* A fresh request whose session last held a tailed booking is not shortened
 * when refused: its whole length is the operation's. */
ZTEST(radiant_gate_d2, test_d2_a_refused_fresh_request_is_not_placed_again)
{
	radiant_time_t t = radiant_radio_now() + 60000u;
	uint32_t       req0;
	uint32_t       denied0;

	/* Leave session 0 with a stale tail: book, arm, run, end. */
	zassert_equal(GATE_BOOK_OK, gate_book_tail(t, t + TRACK_LEN_US, 0u, 9000u), NULL);
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	k_msleep(WORK_MS);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_SESSION_IDLE), NULL);
	k_msleep(WORK_MS);

	t = radiant_radio_now() + 60000u;
	denied0 = fake_backend()->on_denied;
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 4150u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	k_msleep(WORK_MS);
	zassert_equal(0u, fake_mpsl_last_session(), "not the session with the stale tail");
	req0 = fake_mpsl_requests_s(0u);
	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	zassert_equal(req0, fake_mpsl_requests_s(0u), "a fresh request was placed again");
	zassert_equal(denied0 + 1u, fake_backend()->on_denied, "the refusal was not delivered");
	assert_invariant();
}

ZTEST(radiant_gate_d2, test_d2_a_booking_granted_with_nothing_staged_bypasses_the_backend)
{
	radiant_time_t t = radiant_radio_now() + SCAN_LEAD_US;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START),
		      "an unclaimed booking's grant must be handed straight back");
	gate_probe_read(&p);
	zassert_equal(1u, p.book_early, NULL);
	zassert_equal(0u, fake_backend()->on_grant,
		      "the backend was asked to programme a grant nobody owns");
	assert_invariant();
}

ZTEST(radiant_gate_d2, test_d2_the_other_sessions_signals_never_tear_down_a_live_grant)
{
	radiant_time_t t;

	(void)scan_granted();
	t = radiant_radio_now() + SCAN_LEAD_US + TRACK_AFTER_US;
	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);

	/* Session 1 is refused and goes idle while session 0's grant runs. */
	(void)fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	(void)fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_SESSION_IDLE);
	gate_probe_read(&p);
	zassert_true(p.granted_flag, "session 1's IDLE cleared session 0's grant");
	zassert_true(p.hw_held, "session 1's IDLE took session 0's radio");
	zassert_true((fake_mpsl_timer0.inten & NRF_TIMER_INT_COMPARE0_MASK) != 0u,
		     "session 1's IDLE disarmed the compare that ends session 0's grant");
	zassert_equal(0u, p.late_disarm, NULL);

	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_EXTEND_FAILED), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
}

ZTEST(radiant_gate_d2, test_d2_a_refused_scan_extension_costs_the_booked_slot_nothing)
{
	radiant_time_t scan = scan_granted();
	radiant_time_t t = scan + TRACK_AFTER_US;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	/* The scan's extension is refused where the booking sits (F2 A). */
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_EXTEND_FAILED), NULL);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_equal(ROLE_BOOK, p.role[1], "the extension refusal touched the booking");
	zassert_false(p.book_failed[1], NULL);

	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	gate_probe_read(&p);
	zassert_equal(1u, p.book_hit, NULL);
	assert_invariant();
}

/*
 * The gate's half of the staged-successor case (backend: test_arm_handback.c
 * test_staged_successor_survives_extend_failed). An arm staged behind a
 * booking (g.pending, the booked session ROLE_OP) while the scan's grant is
 * live; the scan's extension is then refused. EXTEND_FAILED ends session 0's
 * timeslot and calls radiant_radio_abort(), but nothing in the gate may drop
 * the staged request: g.pending and the booking's role survive, no denial
 * reaches the backend (denied_work_fn()'s g.pending test), and the booked
 * session's START still programmes it. Documentation of the gate's side only:
 * the backend is faked here, so this is green with or without ba16a6a; the
 * fix is pinned by the backend test above.
 */
ZTEST(radiant_gate_d2, test_d2_extend_failed_leaves_a_staged_request_pending)
{
	radiant_time_t scan = scan_granted();
	radiant_time_t t = scan + TRACK_AFTER_US;
	uint32_t       denied0;
	uint32_t       grant0;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	gate_probe_read(&p);
	zassert_true(p.pending, NULL);
	zassert_equal(ROLE_OP, p.role[1], NULL);
	denied0 = fake_backend()->on_denied;
	grant0 = fake_backend()->on_grant;

	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_EXTEND_FAILED), NULL);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_true(p.pending, "EXTEND_FAILED dropped the staged request");
	zassert_equal(ROLE_OP, p.role[1], "EXTEND_FAILED touched the booked session");
	zassert_equal(denied0, fake_backend()->on_denied,
		      "the staged request was denied by another session's end");

	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	zassert_equal(grant0 + 1u, fake_backend()->on_grant,
		      "the booked START did not programme the staged request");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
}

ZTEST(radiant_gate_d2, test_d2_an_aborted_booked_op_re_arms_into_the_same_booking)
{
	radiant_time_t t = radiant_radio_now() + SCAN_LEAD_US;
	uint32_t       req;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	req = fake_mpsl_requests();
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	/* The core tears it down before it opens (a rebuild) ... */
	gate_forget_pending();
	gate_probe_read(&p);
	zassert_false(p.pending, NULL);
	zassert_equal(ROLE_BOOK, p.role[0], "the placed request was forgotten");
	/* ... and re-arms the same window: it rejoins the booking. */
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	k_msleep(WORK_MS);
	zassert_equal(req, fake_mpsl_requests(), "a fresh request was placed");
	gate_probe_read(&p);
	zassert_equal(2u, p.book_hit, NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	zassert_equal(1u, fake_backend()->on_grant, NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	assert_invariant();
}

ZTEST(radiant_gate_d2, test_d2_a_booking_needs_a_full_lead_and_a_free_session)
{
	radiant_time_t now = radiant_radio_now();
	radiant_time_t t;

	/* 5 ms of notice is a fresh-request lead the other stack was swept to
	 * refuse (bug 26); a booking exists to give it a full one. */
	zassert_equal(GATE_BOOK_EDENIED, gate_book(now + 5000u, now + 6000u, 0u), NULL);
	gate_probe_read(&p);
	zassert_equal(1u, p.book_near, NULL);

	/* Two bookings fill both sessions; a third finds none. */
	t = now + SCAN_LEAD_US;
	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	zassert_equal(GATE_BOOK_OK,
		      gate_book(t + 20000u, t + 20000u + TRACK_LEN_US, 0u), NULL);
	zassert_equal(GATE_BOOK_EBUSY,
		      gate_book(t + 40000u, t + 40000u + TRACK_LEN_US, 0u), NULL);
	/* Asking again for one already booked is not a second booking. */
	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	gate_probe_read(&p);
	zassert_equal(2u, p.book_placed, NULL);
	zassert_equal(1u, p.book_busy, NULL);
	/* And with both sessions held, an ordinary acquire finds none either. */
	zassert_equal(GATE_DENIED,
		      gate_acquire(GATE_OP_RX, t + 80000u, t + 80000u + TRACK_LEN_US,
				   0u, RADIANT_GATE_PRIO_HIGH), NULL);
	gate_probe_read(&p);
	zassert_equal(1u, p.den_nosess, NULL);
	k_msleep(WORK_MS);
	assert_invariant();
}

/* The lead policy (ADR 0021, decision 4): OPEN until the arbiter has refused a
 * run of extensions, CONTENDED until it grants one. A refused request says
 * nothing: BLE refuses at any notice. */
#define LEAD_OPEN_US      CONFIG_RADIANT_GATE_MPSL_D2_SCAN_LEAD_US
#define LEAD_CONTENDED_US CONFIG_RADIANT_GATE_MPSL_D2_CONTENDED_LEAD_US

static void elastic_granted(void)
{
	radiant_time_t from = radiant_radio_now() + SCAN_LEAD_US;

	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, from, from + SCAN_LEN_US, 0u,
				   RADIANT_GATE_PRIO_NORMAL), NULL);
	k_msleep(WORK_MS);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(fake_mpsl_last_session(),
					 MPSL_TIMESLOT_SIGNAL_START), NULL);
}

static void extension_refused(void)
{
	elastic_granted();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_EXTEND,
		      fake_mpsl_signal_s(fake_mpsl_last_session(),
					 MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(fake_mpsl_last_session(),
					 MPSL_TIMESLOT_SIGNAL_EXTEND_FAILED), NULL);
	k_msleep(WORK_MS);
}

ZTEST(radiant_gate_d2, test_d2_the_elastic_lead_starts_open)
{
	radiant_time_t now = radiant_radio_now();

	gate_probe_read(&p);
	zassert_equal(LEAD_OPEN_US, p.el_lead_us, NULL);
	zassert_equal(LEAD_OPEN_US + 250u, fake_backend()->elastic_lead_us,
		      "the published lead must include the head margin");

	/* A tracked window at 3 ms of notice is too near; a scan chunk is not. */
#if !defined(CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD_RX)
	zassert_equal(GATE_DENIED,
		      gate_acquire(GATE_OP_RX, now + 3000u, now + 4000u, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
#endif
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, now + 3000u, now + 43000u, 0u,
				   RADIANT_GATE_PRIO_NORMAL), NULL);
	k_msleep(5);
	assert_invariant();
}

ZTEST(radiant_gate_d2, test_d2_a_refused_request_does_not_grow_the_lead)
{
	for (uint32_t i = 0u; i < 3u; i++) {
		radiant_time_t from = radiant_radio_now() + SCAN_LEAD_US;

		zassert_equal(GATE_PENDING,
			      gate_acquire(GATE_OP_RX, from, from + SCAN_LEN_US, 0u,
					   RADIANT_GATE_PRIO_NORMAL), NULL);
		k_msleep(WORK_MS);
		(void)fake_mpsl_signal_s(fake_mpsl_last_session(),
					 MPSL_TIMESLOT_SIGNAL_BLOCKED);
		k_msleep(WORK_MS);
	}
	gate_probe_read(&p);
	zassert_equal(LEAD_OPEN_US, p.el_lead_us,
		      "a refused request grew the lead: BLE refuses at any notice");
}

/* Beside OpenThread a request at the OPEN lead is refused almost every time, so
 * there may never be a grant to ask for an extension from. A long unbroken run
 * of refused requests counts too; a BLE advertiser does not produce one. */
ZTEST(radiant_gate_d2, test_d2_a_long_run_of_refused_requests_is_contended)
{
	for (uint32_t i = 0u; i < 16u; i++) {
		radiant_time_t from = radiant_radio_now() + SCAN_LEAD_US;

		gate_probe_read(&p);
		zassert_equal(LEAD_OPEN_US, p.el_lead_us, "contended after %u", i);
		zassert_equal(GATE_PENDING,
			      gate_acquire(GATE_OP_RX, from, from + SCAN_LEN_US, 0u,
					   RADIANT_GATE_PRIO_NORMAL), NULL);
		k_msleep(WORK_MS);
		(void)fake_mpsl_signal_s(fake_mpsl_last_session(),
					 MPSL_TIMESLOT_SIGNAL_BLOCKED);
		k_msleep(WORK_MS);
		/* A long run also abandons the anchor; hand it a fresh one. */
		for (uint32_t k = 0u; k < 2u; k++) {
			gate_probe_read(&p);
			if (!p.s_anchor_valid[k]) {
				gate_probe_refresh_anchor(k);
			}
		}
	}
	gate_probe_read(&p);
	zassert_equal(LEAD_CONTENDED_US, p.el_lead_us, NULL);
}

ZTEST(radiant_gate_d2, test_d2_a_grant_breaks_the_run_of_refused_requests)
{
	for (uint32_t round = 0u; round < 2u; round++) {
		for (uint32_t i = 0u; i < 15u; i++) {
			radiant_time_t from = radiant_radio_now() + SCAN_LEAD_US;

			zassert_equal(GATE_PENDING,
				      gate_acquire(GATE_OP_RX, from, from + SCAN_LEN_US,
						   0u, RADIANT_GATE_PRIO_NORMAL), NULL);
			k_msleep(WORK_MS);
			(void)fake_mpsl_signal_s(fake_mpsl_last_session(),
						 MPSL_TIMESLOT_SIGNAL_BLOCKED);
			k_msleep(WORK_MS);
			for (uint32_t k = 0u; k < 2u; k++) {
				gate_probe_read(&p);
				if (!p.s_anchor_valid[k]) {
					gate_probe_refresh_anchor(k);
				}
			}
		}
		elastic_granted();
		gate_release();
		zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
			      fake_mpsl_signal_s(fake_mpsl_last_session(),
						 MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
		k_msleep(WORK_MS);
	}
	gate_probe_read(&p);
	zassert_equal(LEAD_OPEN_US, p.el_lead_us, NULL);
}

ZTEST(radiant_gate_d2, test_d2_a_run_of_refused_extensions_is_contended)
{
	extension_refused();
	extension_refused();
	gate_probe_read(&p);
	zassert_equal(LEAD_OPEN_US, p.el_lead_us, "contended before the run was over");

	extension_refused();
	gate_probe_read(&p);
	zassert_equal(LEAD_CONTENDED_US, p.el_lead_us, NULL);
	zassert_equal(LEAD_CONTENDED_US + 250u, fake_backend()->elastic_lead_us, NULL);
	assert_invariant();
}

ZTEST(radiant_gate_d2, test_d2_a_granted_extension_opens_the_lead_again)
{
	extension_refused();
	extension_refused();
	extension_refused();

	/* The skip has to lapse before anything is asked for again. */
	for (uint32_t i = 0u; i < 64u; i++) {
		elastic_granted();
		zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
			      fake_mpsl_signal_s(fake_mpsl_last_session(),
						 MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
		k_msleep(WORK_MS);
	}
	gate_probe_read(&p);
	zassert_equal(LEAD_CONTENDED_US, p.el_lead_us,
		      "the lead relaxed with no sign the arbiter had");

	elastic_granted();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_EXTEND,
		      fake_mpsl_signal_s(fake_mpsl_last_session(),
					 MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(fake_mpsl_last_session(),
					 MPSL_TIMESLOT_SIGNAL_EXTEND_SUCCEEDED), NULL);
	gate_probe_read(&p);
	zassert_equal(LEAD_OPEN_US, p.el_lead_us, NULL);
	gate_release();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(fake_mpsl_last_session(),
					 MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
}

/* Beside a stack that refuses every extension (OpenThread: ext=0/3470 in one
 * run), the d2 Thread runs halted on MPSL ASSERT 69:108 right after an
 * EXTEND_FAILED. After three refusals in a row the gate stops asking: the next
 * elastic grants end at their first compare exactly as a refused extension
 * would have ended them, with no ACTION_EXTEND. */
ZTEST(radiant_gate_d2, test_d2_refused_extensions_are_not_asked_for_again)
{
	for (uint32_t i = 0u; i < 4u; i++) {
		radiant_time_t from = radiant_radio_now() + SCAN_LEAD_US;
		uint8_t        act;

		zassert_equal(GATE_PENDING,
			      gate_acquire(GATE_OP_RX, from, from + SCAN_LEN_US, 0u,
					   RADIANT_GATE_PRIO_NORMAL), NULL);
		k_msleep(WORK_MS);
		zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
			      fake_mpsl_signal_s(fake_mpsl_last_session(),
						 MPSL_TIMESLOT_SIGNAL_START), NULL);
		act = fake_mpsl_signal_s(fake_mpsl_last_session(),
					 MPSL_TIMESLOT_SIGNAL_TIMER0);
		if (i < 3u) {
			zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_EXTEND, act,
				      "grant %u: the chain should still ask", i);
			zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
				      fake_mpsl_signal_s(fake_mpsl_last_session(),
							 MPSL_TIMESLOT_SIGNAL_EXTEND_FAILED),
				      NULL);
		} else {
			zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END, act,
				      "after three refusals the gate asked again");
		}
		k_msleep(WORK_MS);
	}
	gate_probe_read(&p);
	zassert_equal(3u, p.extends_failed, NULL);
	assert_invariant();
}

/*
 * A low-priority signal runs in MPSL's cooperative thread, and the other
 * session's START is a zero-latency interrupt, so only a masked check-then-act
 * keeps that START from landing between the test of g.ts_live and the disarm.
 * The fake cannot land one there; it can say whether the disarm was masked.
 */
ZTEST(radiant_gate_d2, test_d2_session_idle_disarms_with_the_callback_masked)
{
	(void)scan_granted();
	fake_mpsl_timer0.int_disable_zli_depth = 0u;

	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_SESSION_IDLE);

	zassert_true(fake_mpsl_timer0.int_disable_zli_depth > 0u,
		     "SESSION_IDLE tore a grant down unmasked");
	zassert_equal(0u, fake_swi()->zli_depth, "unbalanced lock");
	assert_invariant();
}

ZTEST(radiant_gate_d2, test_d2_session_closed_disarms_with_the_callback_masked)
{
	(void)scan_granted();
	fake_mpsl_timer0.int_disable_zli_depth = 0u;

	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_SESSION_CLOSED);

	zassert_true(fake_mpsl_timer0.int_disable_zli_depth > 0u,
		     "SESSION_CLOSED tore a grant down unmasked");
	zassert_equal(0u, fake_swi()->zli_depth, "unbalanced lock");
}

ZTEST(radiant_gate_d2, test_d2_blocked_disarms_with_the_callback_masked)
{
	(void)scan_granted();
	fake_mpsl_timer0.int_disable_zli_depth = 0u;

	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_BLOCKED);

	zassert_true(fake_mpsl_timer0.int_disable_zli_depth > 0u,
		     "BLOCKED tore a stale grant down unmasked");
	zassert_equal(0u, fake_swi()->zli_depth, "unbalanced lock");
}

/* Two writes make the arm the booking's owner, and a START between them hands
 * the grant back. */
ZTEST(radiant_gate_d2, test_d2_the_booking_match_is_masked)
{
	radiant_time_t t = radiant_radio_now() + SCAN_LEAD_US;
	uint32_t       locks;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	locks = fake_swi()->zli_locks;

	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);

	zassert_true(fake_swi()->zli_locks > locks, "the match ran unmasked");
	zassert_equal(0u, fake_swi()->zli_depth, "unbalanced lock");
	gate_probe_read(&p);
	zassert_equal(1u, p.book_hit, NULL);
}

/*
 * A refused booking waits for its arm, so the arm can be refused. If the arm
 * never comes (its channel closed, its slot moved or was missed) nothing else
 * frees the session: two of those and every later acquire is refused for good.
 */
ZTEST(radiant_gate_d2, test_d2_refused_bookings_nobody_arms_do_not_hold_their_sessions)
{
	radiant_time_t t = radiant_radio_now() + SCAN_LEAD_US;
	radiant_time_t from;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	zassert_equal(GATE_BOOK_OK,
		      gate_book(t + 20000u, t + 20000u + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	(void)fake_mpsl_signal_s(1u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);

	/* Both windows pass with no arm. */
	fake_radio_advance_to(t + 30000u);
	from = radiant_radio_now() + SCAN_LEAD_US;
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, from, from + SCAN_LEN_US, 0u,
				   RADIANT_GATE_PRIO_NORMAL),
		      "the sessions are still held by bookings long over");
	gate_probe_read(&p);
	zassert_equal(0u, p.den_nosess, NULL);
}

/* The same leak by the other road: an operation aborted before its answer
 * becomes a booking, and that booking is then refused. */
ZTEST(radiant_gate_d2, test_d2_a_refused_forgotten_request_does_not_hold_its_session)
{
	radiant_time_t from = radiant_radio_now() + SCAN_LEAD_US;

	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, from, from + SCAN_LEN_US, 0u,
				   RADIANT_GATE_PRIO_NORMAL), NULL);
	k_msleep(WORK_MS);
	gate_forget_pending();
	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_BLOCKED);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_equal(ROLE_BOOK, p.role[0], NULL);
	zassert_true(p.book_failed[0], NULL);

	fake_radio_advance_to(from + SCAN_LEN_US + 1000u);
	from = radiant_radio_now() + SCAN_LEAD_US;
	zassert_equal(GATE_BOOK_OK, gate_book(from, from + TRACK_LEN_US, 0u), NULL);
	zassert_equal(GATE_BOOK_OK,
		      gate_book(from + 20000u, from + 20000u + TRACK_LEN_US, 0u),
		      "the refused request still holds its session");
}

/*
 * An aborted scan chunk's request stays with MPSL and is kept as a booking, but
 * it asked for a short first bite and means to grow. A tracked window inside its
 * air would depend on an extension, which ADR 0013 rule 1 forbids.
 */
ZTEST(radiant_gate_d2, test_d2_a_tracked_arm_does_not_ride_a_forgotten_scan_request)
{
	radiant_time_t from = radiant_radio_now() + SCAN_LEAD_US;
	radiant_time_t t = from + 20000u;
	uint32_t       req1;

	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, from, from + SCAN_LEN_US, 0u,
				   RADIANT_GATE_PRIO_NORMAL), NULL);
	k_msleep(WORK_MS);
	gate_forget_pending();
	gate_probe_read(&p);
	zassert_equal(ROLE_BOOK, p.role[0], NULL);
	req1 = fake_mpsl_requests_s(1u);

	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_equal(0u, p.book_hit, "staged behind a request that needs an extension");
	zassert_equal(1u, p.op_sess, NULL);
	zassert_equal(req1 + 1u, fake_mpsl_requests_s(1u), "no request of its own");
	zassert_equal(MPSL_TIMESLOT_PRIORITY_HIGH,
		      fake_mpsl_last_request_s(1u)->params.normal.priority, NULL);
}

ZTEST(radiant_gate_d2, test_d2_a_booking_is_not_satisfied_by_a_forgotten_scan_request)
{
	radiant_time_t from = radiant_radio_now() + SCAN_LEAD_US;
	radiant_time_t t = from + 20000u;

	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, from, from + SCAN_LEN_US, 0u,
				   RADIANT_GATE_PRIO_NORMAL), NULL);
	k_msleep(WORK_MS);
	gate_forget_pending();

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	gate_probe_read(&p);
	zassert_equal(1u, p.book_placed, "it was called booked without a request");
	zassert_equal(ROLE_BOOK, p.role[1], NULL);
}

/* A scan chunk that lands inside a tracked booking must not take it. */
ZTEST(radiant_gate_d2, test_d2_a_scan_chunk_does_not_take_a_tracked_booking)
{
	radiant_time_t t = radiant_radio_now() + SCAN_LEAD_US;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + 5000u, 0u), NULL);
	k_msleep(WORK_MS);
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t + 1000u, t + 3000u, 0u,
				   RADIANT_GATE_PRIO_NORMAL), NULL);
	gate_probe_read(&p);
	zassert_equal(0u, p.book_hit, "a chunk was staged behind a tracked booking");
	zassert_equal(ROLE_BOOK, p.role[0], "the booking was taken");
}

/*
 * The match tests the role before it masks. A START landing there has already
 * handed the grant back, so the arm must not be staged behind it: nothing would
 * ever answer it but the backstop.
 */
static void start_on_session_0(void)
{
	(void)fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START);
}

ZTEST(radiant_gate_d2, test_d2_a_start_just_before_the_match_masks_is_seen)
{
	radiant_time_t t = radiant_radio_now() + SCAN_LEAD_US;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	fake_radio_advance_to(t - 1000u);

	fake_swi_before_next_lock(start_on_session_0);
	zassert_equal(GATE_DENIED,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	gate_probe_read(&p);
	zassert_false(p.pending, "staged behind a grant already handed back");
	zassert_equal(0u, p.book_hit, NULL);
	zassert_equal(ROLE_NONE, p.role[0], NULL);
}

/* op_forget() reads the owed flag and writes the role, and that session's START
 * between the two leaves a booking no request stands behind. */
ZTEST(radiant_gate_d2, test_d2_forgetting_a_staged_op_is_masked)
{
	radiant_time_t t = radiant_radio_now() + SCAN_LEAD_US;
	uint32_t       locks;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	locks = fake_swi()->zli_locks;

	gate_forget_pending();

	zassert_true(fake_swi()->zli_locks > locks, "op_forget ran unmasked");
	zassert_equal(0u, fake_swi()->zli_depth, "unbalanced lock");
}

/* A booking nobody has armed into reaches the core a little before it starts,
 * once. An armed one, or one still far off, does not. */
ZTEST(radiant_gate_d2, test_d2_a_booking_due_tells_the_core_once)
{
	radiant_time_t t = radiant_radio_now() + SCAN_LEAD_US;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);

	gate_probe_fire_booking_due();
	zassert_equal(0u, fake_backend()->booking_due, "told while still far off");

	fake_radio_advance_to(t - 2100u);
	gate_probe_fire_booking_due();
	zassert_equal(1u, fake_backend()->booking_due, "the core was not told");
	gate_probe_fire_booking_due();
	zassert_equal(1u, fake_backend()->booking_due, "told twice");
}

ZTEST(radiant_gate_d2, test_d2_an_armed_booking_is_not_due)
{
	radiant_time_t t = radiant_radio_now() + SCAN_LEAD_US;

	zassert_equal(GATE_BOOK_OK, gate_book(t, t + TRACK_LEN_US, 0u), NULL);
	k_msleep(WORK_MS);
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t, t + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);

	fake_radio_advance_to(t - 2100u);
	gate_probe_fire_booking_due();
	zassert_equal(0u, fake_backend()->booking_due, NULL);
}

/*
 * Requests reach MPSL in the order the core made them, not in session order.
 * MPSL is first come, first served on overlapping air (Phase 0c F2), so when
 * two requests are waiting in one work run the order IS which one is refused.
 * Measured (phase-3c.md): with the earlier channel's fresh request in session
 * 1 and the later channel's booking in session 0, index order placed the
 * booking first and the earlier tracked channel lost every third slot.
 *
 * The shape here is the bench's: a tracked grant live in session 0, the next
 * slot of the earlier channel acquired fresh (it goes to the idle session 1),
 * then the later channel booked into session 0, and the grant ended, all
 * before the work queue runs.
 */
ZTEST(radiant_gate_d2, test_d2_requests_reach_mpsl_in_the_order_they_were_made)
{
	radiant_time_t t0 = radiant_radio_now() + 60000u;
	radiant_time_t ta;
	uint32_t       req0;
	uint32_t       req1;

	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, t0, t0 + TRACK_LEN_US, 0u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	k_msleep(WORK_MS);
	zassert_equal(0u, fake_mpsl_last_session(), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	req0 = fake_mpsl_requests_s(0u);
	req1 = fake_mpsl_requests_s(1u);
	ta = radiant_radio_now() + 240000u;

	k_sched_lock();
	/* The earlier channel's next slot, fresh: the idle session. */
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_RX, ta, ta + TRACK_LEN_US, 4150u,
				   RADIANT_GATE_PRIO_HIGH), NULL);
	/* The later channel's next slot, booked: the only free session. */
	zassert_equal(GATE_BOOK_OK, gate_book(ta + 5000u, ta + 5000u + TRACK_LEN_US, 4150u),
		      NULL);
	gate_probe_read(&p);
	zassert_equal(1u, p.op_sess, "the fresh request must take the idle session");
	zassert_equal(ROLE_BOOK, p.role[0], NULL);
	/* The grant in session 0 ends before the work queue gets to run. */
	gate_release();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_sched_unlock();
	k_msleep(WORK_MS);

	zassert_equal(req0 + 1u, fake_mpsl_requests_s(0u), NULL);
	zassert_equal(req1 + 1u, fake_mpsl_requests_s(1u), NULL);
	zassert_equal(0u, fake_mpsl_last_session(),
		      "the booking made second reached MPSL first: the arbiter would "
		      "refuse the earlier channel's slot");
}

ZTEST(radiant_gate_d2, test_d2_one_session_is_masters_gate)
{
	gate_shutdown();
	k_msleep(WORK_MS);
	fake_mpsl_reset();
	fake_backend_reset();
	fake_mpsl_set_max_sessions(1u);
	zassert_equal(RADIANT_RADIO_OK_RC, gate_init(), NULL);
	k_msleep(WORK_MS);
	gate_probe_read(&p);
	zassert_equal(1u, p.n_open, NULL);
	zassert_false(p.d2_on, NULL);
	zassert_equal(0u, fake_backend()->elastic_lead_us,
		      "a single-session gate advertised an elastic lead");
	zassert_equal(GATE_BOOK_ENOTSUP,
		      gate_book(radiant_radio_now() + SCAN_LEAD_US,
				radiant_radio_now() + SCAN_LEAD_US + 1000u, 0u), NULL);
	zassert_false(gate_booking(), NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal_s(0u, MPSL_TIMESLOT_SIGNAL_START), NULL);
	assert_invariant();
}

#endif /* CONFIG_RADIANT_GATE_MPSL_D2 */
