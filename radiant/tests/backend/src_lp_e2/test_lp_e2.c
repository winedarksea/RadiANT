/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Stream E2's options on the direct low-power backend, against the same
 * simulated LF counter, HFXO and TIMER as src_lp/ (backend_lp_under_test.c).
 * Built only in the E2 scenarios, which also run every src_lp/ case with
 * their options on (testcase.yaml):
 *
 *   LPT_H1  CONFIG_RADIANT_NRF_LP_CONSTLAT_AT_XOTUNED (GRTC only)
 *   LPT_H2  CONFIG_RADIANT_NRF_LP_CONSTLAT_GAP, lead 100 us (GRTC only)
 *   LPT_CB  CONFIG_RADIANT_NRF_LP_SHORT_RELEASE (GRTC and RTC1)
 *
 * Each case names the risk it covers. Times are world microseconds (radio
 * time t is world LPT_W0 + t). A master slot here is a transmit far ahead,
 * slept up to, whose completion arms the turnaround window from its
 * callback (as api_sched_done() does), 1940 us after its t_sync for 500 us:
 * radiant_ant.c's default [2190 - 250, 2190 + 250].
 */

#include <errno.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_radio_hal.h>

#include "backend_lp_probe.h"

#define ARM_LEAD   230u
#define HFXO_LEAD  LPT_HFXO_LEAD
#define FAR_US     100000u
#define TURN_OPEN  1940u
#define TURN_LEN   500u
#define GAP_LEAD   100u

/* The release edge's lead: the 300 us grace (GRTC 300 ticks, RTC1 10 ticks
 * = 305 us) and the counter's minimum (GRTC 108 ticks, RTC1 4 = 122 us). An
 * RTC1 edge lies up to one tick short of its lead from a mid-tick now. */
#if defined(LPT_RTC)
#define GRACE_US    305u
#define MIN_LEAD_US 122u
#else
#define GRACE_US    300u
#define MIN_LEAD_US 108u
#endif

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	lpt_reset();
}

ZTEST_SUITE(radiant_backend_lp_e2, NULL, NULL, before, NULL, NULL);

static uint64_t t_start_world(uint64_t t_sync)
{
	return LPT_W0 + t_sync - lpt_tx_lead();
}

#if defined(LPT_H2) || defined(LPT_CB)
/*
 * One master slot up to its turnaround: a transmit `ahead` away (slept up to
 * when far), sent, and the window its callback armed. Returns the window's
 * RXEN (world); *t_sync_out the transmit's t_sync.
 */
static uint64_t master_slot(uint64_t ahead, uint32_t open_us, uint64_t *t_sync_out)
{
	struct lpt_probe *p = lpt_probe();
	uint32_t tx0 = p->tx_events;
	uint64_t t_sync = lpt_radio_now() + ahead;
	uint64_t start;
	uint64_t rxen = 0u;

	p->turn_open_us = open_us;
	p->turn_len_us = TURN_LEN;
	p->turn_rc = -1;
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	lpt_run_to(t_start_world(t_sync) - ARM_LEAD + 1u);
	zassert_true(lpt_tx_programmed(&start), "the transmit is programmed");
	zassert_within(start, t_start_world(t_sync), 1);
	lpt_tx_end();
	zassert_equal(p->tx_events, tx0 + 1u);
	zassert_equal(p->last_tx_status, RADIANT_RADIO_STATUS_OK);
	zassert_equal(p->turn_rc, RADIANT_RADIO_OK_RC, "the turnaround was armed");
	zassert_true(lpt_rx_programmed(&rxen), "the turnaround is programmed");
	if (t_sync_out != NULL) {
		*t_sync_out = t_sync;
	}
	return rxen;
}
#endif

/* ===================== H1: CONSTLAT at XOTUNED ===================== */
#if defined(LPT_H1)

/*
 * Risk: H1's ordering. EDGE 1 requests the HFXO but not CONSTLAT; the HFXO
 * callback takes CONSTLAT, before EDGE 2's (D)PPI starts the TIMER; the
 * operation is programmed on time on an exact anchor.
 */
ZTEST(radiant_backend_lp_e2, test_h1_constlat_at_callback_not_edge1)
{
	struct lpt_stats st;
	uint64_t t_sync = lpt_radio_now() + FAR_US;
	uint64_t ts = t_start_world(t_sync);
	uint64_t e1 = ts - ARM_LEAD - HFXO_LEAD;
	uint64_t start;

	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	lpt_run(200u);
	zassert_equal(lpt_state(), LPT_ASLEEP);
	zassert_equal(lpt_constlat_refs(), 0);

	lpt_run_to(e1 + 2u);
	zassert_equal(lpt_state(), LPT_WAKING, "EDGE 1 fired");
	zassert_true(lpt_hfxo_on(), "EDGE 1 requested the HFXO");
	zassert_equal(lpt_constlat_refs(), 0, "but not CONSTLAT");
	lpt_run_to(e1 + LPT_HFXO_STARTUP - 10u);
	zassert_equal(lpt_constlat_refs(), 0, "not during the start-up");
	lpt_run_to(e1 + LPT_HFXO_STARTUP + 2u);
	zassert_equal(lpt_constlat_refs(), 1, "the callback took CONSTLAT");
	zassert_equal(lpt_state(), LPT_WAKING, "before EDGE 2");

	lpt_run_to(ts - ARM_LEAD + 1u);
	zassert_true(lpt_tx_programmed(&start));
	zassert_within(start, ts, 1);
	zassert_true(lpt_timer_at_anchor());
	lpt_stats(&st);
	zassert_equal(st.hfxo_late_edge2, 0);
	zassert_equal(st.late_wakes, 0);
	zassert_equal(st.late_anchors, 0);
}

/*
 * Risk: a crystal slower than the allowance - EDGE 2 before the callback.
 * The TIMER started on HFINT without CONSTLAT, which is already an inexact
 * segment; the callback must take CONSTLAT before the re-anchor's capture,
 * and the operation still lands on time.
 */
ZTEST(radiant_backend_lp_e2, test_h1_late_edge2_constlat_before_reanchor)
{
	struct lpt_stats st0, st;
	uint64_t t_sync = lpt_radio_now() + FAR_US;
	uint64_t ts = t_start_world(t_sync);
	uint64_t start;

	lpt_stats(&st0);
	lpt_set_hfxo_startup(HFXO_LEAD + 100u);
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	lpt_run(200u);
	lpt_run_to(ts - ARM_LEAD + 1u);
	zassert_equal(lpt_state(), LPT_AWAKE);
	zassert_equal(lpt_constlat_refs(), 0, "EDGE 2 came before the callback");
	zassert_false(lpt_tx_programmed(&start));
	lpt_run_to(ts - ARM_LEAD + 100u + 1u);
	zassert_equal(lpt_constlat_refs(), 1, "the callback took CONSTLAT");
	zassert_true(lpt_tx_programmed(&start));
	zassert_within(start, ts, 1);
	lpt_run(200u);
	lpt_stats(&st);
	zassert_equal(st.reanchors, st0.reanchors + 1u);
	zassert_true(lpt_timer_at_anchor());
	zassert_equal(st.late_wakes, 0);
}

/* Risk: a synchronous start (another client holds the HFXO) still takes
 * CONSTLAT, at once, inside EDGE 1's own request. */
ZTEST(radiant_backend_lp_e2, test_h1_sync_start_takes_constlat)
{
	uint64_t t_sync = lpt_radio_now() + FAR_US;
	uint64_t e1 = t_start_world(t_sync) - ARM_LEAD - HFXO_LEAD;
	uint64_t start;

	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	lpt_run(200u);
	zassert_equal(lpt_state(), LPT_ASLEEP);
	lpt_hfxo_shared(true);
	lpt_run_to(e1 + 2u);
	zassert_equal(lpt_constlat_refs(), 1, "taken with the synchronous callback");
	lpt_run_to(t_start_world(t_sync) - ARM_LEAD + 1u);
	zassert_true(lpt_tx_programmed(&start));
	zassert_within(start, t_start_world(t_sync), 1);
}

/* Risk: an HFXO start that fails never reaches the success branch; the drop
 * to always-on must still hold CONSTLAT. */
ZTEST(radiant_backend_lp_e2, test_h1_hfxo_error_still_holds_constlat)
{
	uint64_t t_sync = lpt_radio_now() + FAR_US;

	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	lpt_run(200u);
	lpt_hfxo_errors(false, true);
	lpt_run_to(t_start_world(t_sync) - ARM_LEAD - HFXO_LEAD + LPT_HFXO_STARTUP + 20u);
	zassert_equal(lpt_state(), LPT_OFF);
	zassert_equal(lpt_constlat_refs(), 1);
}

/* Risk: a wake that must start at once (an arm inside the wake lead) takes
 * CONSTLAT from the callback too, before its operation runs. */
ZTEST(radiant_backend_lp_e2, test_h1_asap_wake_constlat_before_operation)
{
	struct lpt_stats st;
	uint64_t t_sync;
	uint64_t start;

	zassert_equal(lpt_tx_at(lpt_radio_now() + FAR_US), RADIANT_RADIO_OK_RC);
	lpt_run(200u);
	zassert_equal(lpt_abort(), RADIANT_RADIO_OK_RC);
	zassert_equal(lpt_state(), LPT_ASLEEP);
	t_sync = lpt_radio_now() + lpt_tx_lead() + HFXO_LEAD + ARM_LEAD + 50u;
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	zassert_equal(lpt_constlat_refs(), 0, "requested with the HFXO, not yet up");
	lpt_run_to(t_start_world(t_sync) - 1u);
	zassert_equal(lpt_constlat_refs(), 1);
	zassert_true(lpt_tx_programmed(&start));
	zassert_within(start, t_start_world(t_sync), 1);
	lpt_stats(&st);
	zassert_equal(st.asap_wakes, 1);
	zassert_equal(st.late_wakes, 0);
}

#endif /* LPT_H1 */

/* ===================== The CONSTLAT duty counter ===================== */
#if !defined(LPT_RTC)

/*
 * Risk: radiant_nrf_lp_constlat_us is the bench's only way to resolve the
 * CONSTLAT duty (E1 R-P), so it must count exactly the time CONSTLAT was
 * held: with H1, the HFXO's own on-time (both run from the callback to the
 * release); without it, that plus one start-up per wake.
 */
ZTEST(radiant_backend_lp_e2, test_constlat_us_counts_held_time)
{
	struct lpt_probe *p = lpt_probe();
	struct lpt_stats st;
	struct lpt_e2 e;
	const uint32_t periods = 5u;
	uint64_t expect;

	p->period_us = 246277u;
	p->next_sync = lpt_radio_now() + FAR_US;
	zassert_equal(lpt_tx_at(p->next_sync), RADIANT_RADIO_OK_RC);
	for (uint32_t i = 0u; i < periods; i++) {
		lpt_run_to(t_start_world(p->next_sync) - ARM_LEAD + 1u);
		lpt_tx_end();
	}
	lpt_run(1000u);
	zassert_equal(lpt_state(), LPT_ASLEEP);
	lpt_stats(&st);
	lpt_e2(&e);
	expect = lpt_hfxo_on_us();
#if !defined(LPT_H1)
	expect += (uint64_t)st.wakes * LPT_HFXO_STARTUP;
#endif
	zassert_true(st.wakes >= periods);
	zassert_within(e.constlat_us, expect, 2u * (st.wakes + 1u),
		       "constlat_us %u, held %llu", e.constlat_us,
		       (unsigned long long)expect);
}

#endif /* !LPT_RTC */

/* ===================== H2: the CONSTLAT gap ===================== */
#if defined(LPT_H2)

/*
 * Risk: H2's ordering. A transmit's completion arms the turnaround; CONSTLAT
 * is freed at the terminal and requested again GAP_LEAD before RXEN, so the
 * receiver always ramps with it; the window then runs as before.
 */
ZTEST(radiant_backend_lp_e2, test_h2_gap_frees_and_restores_before_rxen)
{
	struct lpt_stats st;
	struct lpt_e2 e;
	uint64_t rxen = master_slot(FAR_US, TURN_OPEN, NULL);
	uint64_t chk;

	lpt_e2(&e);
	zassert_true(e.gap_open, "the gap opened at the transmit's terminal");
	zassert_equal(lpt_constlat_refs(), 0, "CONSTLAT freed in the gap");
	zassert_true(e.gap_compare);
	zassert_within(e.gap_compare_world, rxen - GAP_LEAD, 1, "compare at %llu, RXEN %llu",
		       (unsigned long long)e.gap_compare_world, (unsigned long long)rxen);
	zassert_true(rxen - lpt_world() > GAP_LEAD + 200u, "the gap is worth it");
	zassert_true(lpt_hfxo_on(), "the HFXO stays: only CONSTLAT goes");
	zassert_true(lpt_timer_running());
	zassert_false(lpt_constlat_hw(), "the chip is out of constant latency");
	zassert_true(e.link_on, "the compare is connected to TASKS_CONSTLAT");

	lpt_run_to(e.gap_compare_world - 1u);
	zassert_equal(lpt_constlat_refs(), 0);
	zassert_false(lpt_constlat_hw());
	lpt_run_to(e.gap_compare_world + 1u);
	zassert_equal(lpt_constlat_refs(), 1, "back before the ramp");
	zassert_true(lpt_constlat_hw());
	lpt_e2(&e);
	zassert_false(e.link_on, "disconnected once the gap closed");
	lpt_run_to(rxen - 1u);
	zassert_equal(lpt_constlat_refs(), 1, "held at RXEN");
	zassert_true(lpt_constlat_hw());
	zassert_true(lpt_rx_programmed(&chk));
	zassert_equal(chk, rxen, "the window is untouched");

	lpt_rx_close();
	zassert_equal(lpt_probe()->rx_events, 1);
	zassert_equal(lpt_probe()->last_rx_status, RADIANT_RADIO_STATUS_TIMEOUT);
	lpt_e2(&e);
	zassert_equal(e.gaps, 1);
	zassert_equal(e.late, 0);
	zassert_equal(e.hw_miss, 0);
	zassert_false(e.gap_open);
	lpt_run(1000u);
	zassert_equal(lpt_state(), LPT_ASLEEP, "and sleeps after the window");
	zassert_equal(lpt_constlat_refs(), 0);
	lpt_stats(&st);
	zassert_equal(st.spurious, 0);
	zassert_equal(st.late_anchors, 0);
}

/*
 * Risk: an abort in the gap (the window torn down before its RXEN) must take
 * CONSTLAT back at once and withdraw the compare, which then never fires
 * against a later operation.
 */
ZTEST(radiant_backend_lp_e2, test_h2_abort_in_gap_restores_constlat)
{
	struct lpt_stats st;
	struct lpt_e2 e;
	uint64_t rxen = master_slot(FAR_US, TURN_OPEN, NULL);

	lpt_run(300u);
	zassert_equal(lpt_constlat_refs(), 0);
	zassert_equal(lpt_abort(), RADIANT_RADIO_OK_RC);
	zassert_equal(lpt_probe()->last_rx_status, RADIANT_RADIO_STATUS_ABORTED);
	zassert_equal(lpt_constlat_refs(), 1, "CONSTLAT back with the terminal");
	zassert_true(lpt_constlat_hw());
	lpt_e2(&e);
	zassert_false(e.gap_open);
	zassert_false(e.gap_compare, "the compare was withdrawn");
	zassert_false(e.link_on, "and disconnected");
	zassert_equal(e.hw_miss, 0, "a gap ended before its compare is no miss");
	lpt_run_to(rxen + 1000u);
	lpt_e2(&e);
	zassert_equal(e.late, 0);
	lpt_stats(&st);
	zassert_equal(st.spurious, 0, "nothing fired for the withdrawn gap");
	zassert_equal(lpt_state(), LPT_ASLEEP);
	zassert_equal(lpt_constlat_refs(), 0, "and freed with the HFXO");
}

/* Risk: an arm reaching the gate in the gap (whatever it becomes) may run
 * the radio, so CONSTLAT comes back before the gate answers. */
ZTEST(radiant_backend_lp_e2, test_h2_arm_in_gap_restores_constlat)
{
	struct lpt_e2 e;

	(void)master_slot(FAR_US, TURN_OPEN, NULL);
	zassert_equal(lpt_constlat_refs(), 0);
	(void)lpt_acquire(lpt_radio_now() + 1000u, false);
	zassert_equal(lpt_constlat_refs(), 1);
	lpt_e2(&e);
	zassert_false(e.gap_open);
	zassert_false(e.gap_compare);
}

/*
 * Risk (review finding 1): interrupts held off across RXEN - the scheduler
 * pass runs under irq_lock for up to ~215 us, and the transmit's own event
 * wakes it inside the gap. The compare's (D)PPI must have the chip in
 * constant latency at RXEN with no interrupt run at all; the interrupt,
 * when it finally runs, only takes nrfx's reference, and is counted late
 * (not a miss).
 */
ZTEST(radiant_backend_lp_e2, test_h2_irq_off_past_rxen_restored_by_hardware)
{
	struct lpt_stats st;
	struct lpt_e2 e;
	uint64_t rxen = master_slot(FAR_US, TURN_OPEN, NULL);
	uint64_t chk;

	lpt_e2(&e);
	zassert_true(e.gap_open);
	/* An irq_lock span from inside the gap to 150 us after RXEN. */
	lpt_hold_isr_until(rxen + 150u);
	lpt_run_to(e.gap_compare_world + 1u);
	zassert_true(lpt_constlat_hw(), "the (D)PPI acted at the compare");
	zassert_equal(lpt_constlat_refs(), 0, "no interrupt has run");
	lpt_run_to(rxen);
	zassert_true(lpt_constlat_hw(), "constant latency at RXEN, interrupts off");
	lpt_run_to(rxen + 149u);
	zassert_true(lpt_constlat_hw());
	zassert_equal(lpt_constlat_refs(), 0, "still held off");
	lpt_run_to(rxen + 151u);
	zassert_equal(lpt_constlat_refs(), 1, "the reference reconciled");
	zassert_true(lpt_constlat_hw());
	lpt_e2(&e);
	zassert_false(e.gap_open);
	zassert_false(e.link_on);
	zassert_equal(e.gaps, 1);
	zassert_equal(e.late, 1, "the software take was late");
	zassert_equal(e.hw_miss, 0, "but the hardware was not");
	lpt_hold_isr_until(0u);
	zassert_true(lpt_rx_programmed(&chk));
	zassert_equal(chk, rxen, "the window is untouched");
	lpt_rx_close();
	zassert_equal(lpt_probe()->last_rx_status, RADIANT_RADIO_STATUS_TIMEOUT);
	lpt_run(1000u);
	zassert_equal(lpt_state(), LPT_ASLEEP);
	zassert_equal(lpt_constlat_refs(), 0);
	zassert_false(lpt_constlat_hw(), "freed with the HFXO");
	lpt_stats(&st);
	zassert_equal(st.spurious, 0);
	zassert_equal(st.late_anchors, 0);
}

/*
 * Risk: the late counter. A compare whose interrupt runs inside 10 us of
 * RXEN, or after it, is counted late; one serviced 20 us early is not. None
 * of them is a hardware miss.
 */
ZTEST(radiant_backend_lp_e2, test_h2_late_compare_is_counted)
{
	struct lpt_e2 e;
	uint64_t rxen = master_slot(FAR_US, TURN_OPEN, NULL);

	lpt_hold_isr_until(rxen - 5u);
	lpt_run_to(rxen - 6u);
	zassert_equal(lpt_constlat_refs(), 0, "held off");
	zassert_true(lpt_constlat_hw(), "but the (D)PPI acted");
	lpt_run_to(rxen - 4u);
	zassert_equal(lpt_constlat_refs(), 1);
	lpt_e2(&e);
	zassert_equal(e.late, 1, "serviced 5 us before RXEN: late");
	lpt_hold_isr_until(0u);
	lpt_rx_close();

	/* An on-time one is not counted. */
	rxen = master_slot(FAR_US, TURN_OPEN, NULL);
	lpt_hold_isr_until(rxen - GAP_LEAD + 80u);
	lpt_run_to(rxen - 1u);
	lpt_e2(&e);
	zassert_equal(e.late, 1, "80 us late is still 20 us early");
	zassert_equal(e.gaps, 2);
	zassert_equal(e.hw_miss, 0);
	lpt_hold_isr_until(0u);
}

/*
 * Risk (review finding 3): the gap ended by another event after RXEN with
 * the compare's interrupt still held off - here an abort - takes the
 * reference late; that must be counted too, and the (D)PPI's restore
 * recognised (the tick passed), not counted as a miss. The held interrupt,
 * when it runs, finds nothing to do.
 */
ZTEST(radiant_backend_lp_e2, test_h2_gap_end_after_rxen_is_counted)
{
	struct lpt_e2 e;
	uint64_t rxen = master_slot(FAR_US, TURN_OPEN, NULL);

	lpt_hold_isr_until(rxen + 100u);
	lpt_run_to(rxen + 20u);
	zassert_true(lpt_constlat_hw());
	zassert_equal(lpt_constlat_refs(), 0);
	zassert_equal(lpt_abort(), RADIANT_RADIO_OK_RC);
	zassert_equal(lpt_constlat_refs(), 1);
	lpt_e2(&e);
	zassert_false(e.gap_open);
	zassert_false(e.link_on);
	zassert_equal(e.late, 1, "the reference taken 20 us after RXEN");
	zassert_equal(e.hw_miss, 0, "the compare's tick had passed: no miss");
	lpt_hold_isr_until(0u);
	lpt_run(200u);
	zassert_equal(lpt_constlat_refs(), 1, "the stale interrupt took nothing");

	/* Ended before RXEN (but after the compare): on time. */
	rxen = master_slot(FAR_US, TURN_OPEN, NULL);
	lpt_hold_isr_until(rxen + 100u);
	lpt_run_to(rxen - GAP_LEAD + 20u);
	zassert_true(lpt_constlat_hw());
	zassert_equal(lpt_abort(), RADIANT_RADIO_OK_RC);
	lpt_e2(&e);
	zassert_equal(e.late, 1, "80 us before RXEN is not late");
	zassert_equal(e.hw_miss, 0);
	lpt_hold_isr_until(0u);
}

/*
 * Risk: the bench's gate (E1 R-H) is the hardware miss: a connection that
 * did not act (here broken) leaves CONSTLATSTAT clear at the compare's
 * interrupt - counted, and nrfx's request still restores CONSTLAT.
 */
ZTEST(radiant_backend_lp_e2, test_h2_broken_link_counts_hw_miss)
{
	struct lpt_e2 e;
	uint64_t rxen = master_slot(FAR_US, TURN_OPEN, NULL);

	lpt_break_gap_link(true);
	lpt_run_to(rxen - GAP_LEAD + 1u);
	zassert_equal(lpt_constlat_refs(), 1);
	zassert_true(lpt_constlat_hw(), "restored by the interrupt instead");
	lpt_e2(&e);
	zassert_equal(e.hw_miss, 1);
	zassert_equal(e.late, 0);
	lpt_break_gap_link(false);
}

/*
 * Risk: without the connection (refused at init) the gap would depend on
 * the interrupt again: it is never entered, and CONSTLAT stays held.
 */
ZTEST(radiant_backend_lp_e2, test_h2_no_gap_without_link)
{
	struct lpt_e2 e;
	uint64_t chk;

	lpt_reset_gap_link_refused();
	(void)master_slot(FAR_US, TURN_OPEN, NULL);
	lpt_e2(&e);
	zassert_false(e.gap_open);
	zassert_false(e.gap_compare);
	zassert_false(e.link_on);
	zassert_equal(e.gaps, 0);
	zassert_equal(lpt_constlat_refs(), 1);
	zassert_true(lpt_constlat_hw());
	zassert_true(lpt_rx_programmed(&chk), "the window runs as before");
}

/* Risk: a gap too short to pay for itself (RXEN within lead + 200 us) is
 * not entered: CONSTLAT stays, no compare, no extra wake. */
ZTEST(radiant_backend_lp_e2, test_h2_short_gap_not_entered)
{
	struct lpt_e2 e;
	uint64_t rxen = master_slot(FAR_US, 600u, NULL);

	zassert_true(rxen - lpt_world() < GAP_LEAD + 200u);
	lpt_e2(&e);
	zassert_false(e.gap_open);
	zassert_equal(e.gaps, 0);
	zassert_equal(lpt_constlat_refs(), 1);
}

/* Risk: a gap is only for a transmit's completion that left a window
 * programmed: a transmit with nothing after it, or a window ending, opens
 * none. */
ZTEST(radiant_backend_lp_e2, test_h2_no_gap_without_turnaround)
{
	struct lpt_probe *p = lpt_probe();
	struct lpt_e2 e;
	uint64_t t_sync = lpt_radio_now() + FAR_US;

	p->turn_open_us = 0u;
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	lpt_run_to(t_start_world(t_sync) - ARM_LEAD + 1u);
	lpt_tx_end();
	lpt_e2(&e);
	zassert_false(e.gap_open);
	zassert_equal(e.gaps, 0);

	/* A window far enough ahead, but not after a transmit. */
	zassert_equal(lpt_rx_at(lpt_radio_now() + 2000u, 500u), RADIANT_RADIO_OK_RC);
	lpt_e2(&e);
	zassert_false(e.gap_open);
	zassert_equal(lpt_constlat_refs(), 1);
}

/* Risk: no gap during a linger (the HF channel may carry the linger's end,
 * and a lingering schedule is still acquiring). */
ZTEST(radiant_backend_lp_e2, test_h2_no_gap_while_lingering)
{
	struct lpt_e2 e;

	zassert_equal(lpt_enable(), RADIANT_RADIO_OK_RC);
	(void)master_slot(3000u, TURN_OPEN, NULL);
	lpt_e2(&e);
	zassert_false(e.gap_open);
	zassert_equal(e.gaps, 0);
	zassert_equal(lpt_constlat_refs(), 1);
}

#endif /* LPT_H2 */

/* ===================== C-B: the short release ===================== */
#if defined(LPT_CB)

static uint64_t release_lead_now(void)
{
	uint64_t at;

	zassert_equal(lpt_state(), LPT_RELEASING, "a release is committed");
	zassert_true(lpt_anchor_world(&at));
	return at - lpt_world();
}

/*
 * Risk: C-B's core. An empty turnaround that ran to its close commits the
 * release with the minimum lead, and the backend sleeps and wakes on time
 * for the next slot.
 */
ZTEST(radiant_backend_lp_e2, test_cb_empty_turnaround_short_release)
{
	struct lpt_probe *p = lpt_probe();
	struct lpt_stats st;
	uint64_t t_sync;
	uint64_t lead;
	uint64_t start;

	(void)master_slot(FAR_US, TURN_OPEN, &t_sync);
	lpt_rx_close();
	zassert_equal(p->last_rx_status, RADIANT_RADIO_STATUS_TIMEOUT);
	zassert_true(p->last_rx_noise, "an empty window that ran to its close");
	lead = release_lead_now();
	zassert_true(lead <= MIN_LEAD_US && lead + LPT_TICK_US + 1u >= MIN_LEAD_US,
		     "release lead %llu, want the minimum %u",
		     (unsigned long long)lead, MIN_LEAD_US);
	lpt_run(MIN_LEAD_US + 50u);
	zassert_equal(lpt_state(), LPT_ASLEEP);

	/* The API thread posts the next slot after the terminal. */
	t_sync += 246277u;
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	zassert_true(lpt_staged());
	lpt_run_to(t_start_world(t_sync) - ARM_LEAD + 1u);
	zassert_true(lpt_tx_programmed(&start));
	zassert_within(start, t_start_world(t_sync), 1);
	lpt_stats(&st);
	zassert_equal(st.asap_wakes, 0);
	zassert_equal(st.late_wakes, 0);
	zassert_equal(st.late_anchors, 0);
}

/* Risk: a turnaround that heard a frame keeps the 300 us grace: the reply
 * or acknowledgement may still be armed after the terminal. */
ZTEST(radiant_backend_lp_e2, test_cb_heard_turnaround_keeps_grace)
{
	uint64_t lead;

	(void)master_slot(FAR_US, TURN_OPEN, NULL);
	lpt_rx_heard();
	lpt_rx_close();
	zassert_equal(lpt_probe()->last_rx_status, RADIANT_RADIO_STATUS_TIMEOUT);
	lead = release_lead_now();
	zassert_true(lead <= GRACE_US && lead + LPT_TICK_US + 1u >= GRACE_US,
		     "release lead %llu, want the grace %u", (unsigned long long)lead,
		     GRACE_US);
}

/* Risk: an aborted window keeps the grace: the scheduler pass after an
 * abort is exactly the arm the grace is for. */
ZTEST(radiant_backend_lp_e2, test_cb_aborted_window_keeps_grace)
{
	uint64_t lead;

	(void)master_slot(FAR_US, TURN_OPEN, NULL);
	zassert_equal(lpt_abort(), RADIANT_RADIO_OK_RC);
	zassert_equal(lpt_probe()->last_rx_status, RADIANT_RADIO_STATUS_ABORTED);
	lead = release_lead_now();
	zassert_true(lead + LPT_TICK_US + 1u >= GRACE_US, "release lead %llu",
		     (unsigned long long)lead);
}

/* Risk: a reply armed from the empty window's own callback is never put to
 * sleep: the release is decided after the callback. */
ZTEST(radiant_backend_lp_e2, test_cb_arm_from_callback_stays_awake)
{
	struct lpt_probe *p = lpt_probe();
	uint64_t start;

	(void)master_slot(FAR_US, TURN_OPEN, NULL);
	p->on_rx_arm_tx_us = lpt_tx_lead() + 1500u;
	lpt_rx_close();
	zassert_equal(p->nested_rc, RADIANT_RADIO_OK_RC);
	zassert_equal(lpt_state(), LPT_AWAKE);
	zassert_true(lpt_tx_programmed(&start));
}

/*
 * Risk (E1's stated cost): a near operation posted just after an empty
 * terminal. Inside the short lead it still calls the release off; after the
 * edge it finds the backend asleep and wakes as soon as possible - one more
 * HFXO start - but is never late.
 */
ZTEST(radiant_backend_lp_e2, test_cb_near_arm_after_empty_release)
{
	struct lpt_stats st0, st;
	uint64_t t_sync;
	uint64_t start;

	(void)master_slot(FAR_US, TURN_OPEN, NULL);
	lpt_rx_close();
	lpt_stats(&st0);
	t_sync = lpt_radio_now() + 3000u;
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	zassert_equal(lpt_state(), LPT_AWAKE, "called off inside the short lead");
	zassert_true(lpt_tx_programmed(&start));
	zassert_within(start, t_start_world(t_sync), 1);
	lpt_stats(&st);
	zassert_equal(st.release_cancels, st0.release_cancels + 1u);
	lpt_tx_end();
	lpt_rx_close();

	/* Again, with the arm after the edge. */
	(void)master_slot(FAR_US, TURN_OPEN, NULL);
	lpt_rx_close();
	lpt_run(MIN_LEAD_US + 20u);
	zassert_equal(lpt_state(), LPT_ASLEEP);
	lpt_stats(&st0);
	/* Inside the wake lead: no EDGE 1 can be planned for it. */
	t_sync = lpt_radio_now() + lpt_tx_lead() + ARM_LEAD + HFXO_LEAD - 100u;
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	lpt_run_to(t_start_world(t_sync) - 1u);
	zassert_true(lpt_tx_programmed(&start));
	zassert_within(start, t_start_world(t_sync), 1);
	lpt_stats(&st);
	zassert_equal(st.asap_wakes, st0.asap_wakes + 1u, "the cost: one ASAP wake");
	zassert_equal(st.late_wakes, 0);
}

/*
 * Risk (review finding 2, the band C-B's help documents): an operation
 * armed after the short edge but where the grace would still have run,
 * starting sooner than the HFXO start-up plus the arming lead. The grace
 * would have called the release off and run it on the running crystal (the
 * heard-turnaround half shows that); with the short release it FAILS,
 * counted in late_wakes, never sent late, and the backend recovers.
 */
ZTEST(radiant_backend_lp_e2, test_cb_near_arm_in_lost_grace_fails)
{
	struct lpt_probe *p = lpt_probe();
	struct lpt_stats st0, st;
	uint64_t t_sync;
	uint64_t start;
	uint32_t failed0;

	/* Grace kept (a heard turnaround): the same arm, 20 us after where the
	 * short edge would be, calls the release off and runs. */
	(void)master_slot(FAR_US, TURN_OPEN, NULL);
	lpt_rx_heard();
	lpt_rx_close();
	lpt_run(MIN_LEAD_US + 20u);
	zassert_equal(lpt_state(), LPT_RELEASING, "still in the grace");
	t_sync = lpt_radio_now() + lpt_tx_lead() + HFXO_LEAD - 100u;
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	zassert_equal(lpt_state(), LPT_AWAKE);
	zassert_true(lpt_tx_programmed(&start));
	zassert_within(start, t_start_world(t_sync), 1);
	lpt_tx_end();
	lpt_rx_close();

	/* Short release (an empty turnaround): asleep, and the arm fails. */
	(void)master_slot(FAR_US, TURN_OPEN, NULL);
	lpt_rx_close();
	zassert_true(p->last_rx_noise);
	lpt_run(MIN_LEAD_US + 20u);
	zassert_equal(lpt_state(), LPT_ASLEEP, "past the short edge");
	lpt_stats(&st0);
	failed0 = p->failed_events;
	t_sync = lpt_radio_now() + lpt_tx_lead() + HFXO_LEAD - 100u;
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	lpt_run(HFXO_LEAD + 300u);
	lpt_stats(&st);
	zassert_equal(p->failed_events, failed0 + 1u, "FAILED, not sent late");
	zassert_equal(st.late_wakes, st0.late_wakes + 1u);
	zassert_equal(st.asap_wakes, st0.asap_wakes + 1u);
	zassert_equal(st.late_anchors, 0);
	zassert_equal(lpt_state(), LPT_ASLEEP, "and back to sleep");

	/* The next slot runs on time. */
	t_sync = lpt_radio_now() + FAR_US;
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	lpt_run_to(t_start_world(t_sync) - ARM_LEAD + 1u);
	zassert_true(lpt_tx_programmed(&start));
	zassert_within(start, t_start_world(t_sync), 1);
}

#endif /* LPT_CB */

/* ===================== Together ===================== */

/*
 * Risk: the options together across many slots of a bidirectional master:
 * every transmit on its microsecond, the timebase exact, no fault counter
 * moving, and (with H2) CONSTLAT held at every RXEN, a gap in every slot and
 * no late compare.
 */
ZTEST(radiant_backend_lp_e2, test_e2_periodic_bidirectional_master)
{
	struct lpt_probe *p = lpt_probe();
	struct lpt_stats st;
	struct lpt_e2 e;
	const uint32_t periods = 12u;
	uint64_t t_sync = lpt_radio_now() + FAR_US;

	p->turn_open_us = TURN_OPEN;
	p->turn_len_us = TURN_LEN;
	zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	for (uint32_t i = 0u; i < periods; i++) {
		uint64_t start;
		uint64_t rxen;

		lpt_run_to(t_start_world(t_sync) - ARM_LEAD + 1u);
		zassert_true(lpt_tx_programmed(&start), "slot %u", i);
		zassert_within(start, t_start_world(t_sync), 1, "slot %u", i);
		lpt_tx_end();
		zassert_equal(p->turn_rc, RADIANT_RADIO_OK_RC);
		zassert_true(lpt_rx_programmed(&rxen));
		lpt_run_to(rxen - 1u);
		zassert_equal(lpt_constlat_refs(), LPT_CONSTLAT_ON, "slot %u: at RXEN", i);
		if ((i % 3u) == 1u) {
			lpt_rx_heard();
		}
		lpt_rx_close();
		zassert_within(lpt_radio_now(), lpt_world() - LPT_W0, 1u + LPT_ASLEEP_SLACK_US);
		t_sync += 246277u;
		zassert_equal(lpt_tx_at(t_sync), RADIANT_RADIO_OK_RC);
	}
	lpt_stats(&st);
	zassert_true(st.sleeps >= periods, "sleeps %u", st.sleeps);
	zassert_equal(st.late_anchors, 0);
	zassert_equal(st.late_wakes, 0);
	zassert_equal(st.range_errors, 0);
	zassert_equal(st.disagreements, 0);
	zassert_equal(st.spurious, 0);
	zassert_equal(st.asap_wakes, 0);
	zassert_equal(st.hfxo_late_edge2, 0);
	lpt_e2(&e);
#if defined(LPT_H2)
	zassert_equal(e.gaps, periods);
	zassert_equal(e.late, 0);
#endif
}
