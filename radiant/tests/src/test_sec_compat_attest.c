/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Compat attestation, driven end to end inside one process: emit hooks,
 * receive path, verdicts, and epoch recovery of docs/radiant-security-compat.md
 * sections 11.3 and 11.4.
 *
 * Channel 0 is the sensor, channel 1 the receiver (same 1:N shape as
 * test_sec.c). radiant_sec_compat takes every instant as an argument, so a
 * test can choose them - which lets a day of attestation or the 65,536-boot
 * cost-table row run as an assertion instead of waiting real time.
 *
 * radiant_sec_compat.c contains no page number; byte [0] is composed HERE from
 * the subtype the emit hook returned, exactly as src/profiles/ will - proving
 * the interface is usable by a profile that knows nothing about attestation
 * beyond "put this nibble in the page byte". Values mirror
 * tools/ant_pages.py's COMPAT_PAGE_BASE.
 *
 * Coverage: Tier I cadence/loss-independence/replay/skipped-page; Tier I's
 * phase lock at a receiver whose clock is not the sensor's (false wrap, late
 * delivery, an anchor before the receiver's zero, the first-contact limit, a
 * boot epoch set after the sensor wrapped, a forged first page, drift, a new
 * T); Tier II window/flipped-bit/lost-packet, its replay floor and its
 * 32-bit window index; subtype separation
 * through the emit path; epoch recovery by hint (50/1000/65536 boots stale,
 * hint collision, tag search with advertise off, backwards re-provision, and
 * a search that matches nothing but still terminates).
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <radiant/radiant_sec_compat.h>
#include "rx_sweep.h"

#define TX_CH 0u
#define RX_CH 1u

/* The measured ANT+ 4.005 Hz period, in counts of 1/32768 s, and the interval
 * it makes: one transmitted message every ~249.7 ms. */
#define TEST_PERIOD    8182u
#define PERIOD_US      (((uint64_t)TEST_PERIOD * 1000000u) / 32768u)

#define TEST_T_S       RADIANT_SEC_COMPAT_T_DEFAULT_S
#define TEST_DEVNUM    0x2C41u
#define TEST_N         8u

/* The page byte, composed here: an attestation page is COMPAT_PAGE_BASE |
 * subtype, the same nibble that went into the MAC'd nonce at position 9. */
#define PAGE_BASE      0x70u
#define PAGE_MASK      0x7Fu   /* byte 0 bit 7 is a page-change toggle */
#define DATA_PAGE      0x04u   /* a synthetic data page; no profile meaning */

/* Origin above 2^32 us, deliberately: an implementation that truncated 64-bit
 * instants to 32 bits would still pass at a zero-anchored test. */
#define T_ORIGIN       ((uint64_t)0x100000000ull + 4321u)

static const uint8_t compat_root[16] = {
	0x0f, 0x1e, 0x2d, 0x3c, 0x4b, 0x5a, 0x69, 0x78,
	0x87, 0x96, 0xa5, 0xb4, 0xc3, 0xd2, 0xe1, 0xf0,
};

/* A root that really differs from compat_root, for the cases where a different
 * root has to be the only thing that changes. */
static const uint8_t new_root[16] = {
	0xa5, 0x5a, 0x01, 0x10, 0x22, 0x33, 0x44, 0x55,
	0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd,
};

/* A genuine 24-bit hint collision under the key above, found offline by
 * birthday search. The test asserts it's a real collision first - simulating
 * one would test the search's failure path, not the claim that a hint match
 * needs the 48-bit tag to confirm it. */
#define HINT_COLLISION_DECOY 55089u
#define HINT_COLLISION_TRUE  55171u

/* ── What the module reported ───────────────────────────────────────────── */

#define VLOG_MAX 64

struct vrec {
	uint8_t                  ch;
	uint8_t                  sub;
	uint16_t                 counter;
	enum radiant_sec_verdict verdict;
};

static struct vrec vlog[VLOG_MAX];
static uint32_t    vlog_n;

/* The strong definition displacing the weak one in radiant_sec_compat.c. */
void radiant_sec_compat_verdict(uint8_t ch, uint8_t sub, uint16_t counter,
				enum radiant_sec_verdict verdict)
{
	if (vlog_n < VLOG_MAX) {
		vlog[vlog_n].ch = ch;
		vlog[vlog_n].sub = sub;
		vlog[vlog_n].counter = counter;
		vlog[vlog_n].verdict = verdict;
	}
	vlog_n++;
}

static uint32_t verdicts(uint8_t sub, enum radiant_sec_verdict want)
{
	uint32_t n = 0u;
	uint32_t i;

	for (i = 0u; i < vlog_n && i < VLOG_MAX; i++) {
		if (vlog[i].sub == sub && vlog[i].verdict == want) {
			n++;
		}
	}
	return n;
}

static uint32_t verdicts_at(uint8_t sub, uint16_t counter,
			    enum radiant_sec_verdict want)
{
	uint32_t n = 0u;
	uint32_t i;

	for (i = 0u; i < vlog_n && i < VLOG_MAX; i++) {
		if (vlog[i].sub == sub && vlog[i].counter == counter &&
		    vlog[i].verdict == want) {
			n++;
		}
	}
	return n;
}

/* ── Harness ────────────────────────────────────────────────────────────── */

#define T_US   ((uint64_t)TEST_T_S * 1000000u)
#define DAY_US ((uint64_t)86400u * 1000000u)

/*
 * The receiver's clock, as a different machine's: an offset and a rate error
 * against the sender's. Every instant below is the SENDER's; delivery converts
 * it. Both are zero unless a test sets them, and set_epoch() on the receiver
 * is still called at T_ORIGIN of its own clock, so a skewed receiver starts
 * with an anchor that is wrong by exactly the skew - which is the situation a
 * compat receiver is always in, since it never learns the sensor's real anchor.
 */
static int64_t  rx_skew_us;
static int32_t  rx_ppm;

/* Messages handed to tx_sent() since setup_pair(), mirroring the module's own
 * tx_msgs, so a test can line a Tier II close up with a chosen slot. */
static uint32_t tx_n;

static uint64_t t_of(uint32_t slot)
{
	return T_ORIGIN + (uint64_t)slot * PERIOD_US;
}

static uint64_t rx_time(uint64_t t)
{
	int64_t since = (int64_t)(t - T_ORIGIN);

	return (uint64_t)((int64_t)t + rx_skew_us +
			  (since * (int64_t)rx_ppm) / 1000000);
}

/* The subtype a receiver reads out of byte [0], done here so the round trip
 * through the page byte is asserted rather than short-circuited. */
static uint8_t sub_of(const uint8_t *pay)
{
	uint8_t page = pay[0] & PAGE_MASK;

	if (page != (PAGE_BASE | RADIANT_SEC_COMPAT_SUBTYPE_TIER_I) &&
	    page != (PAGE_BASE | RADIANT_SEC_COMPAT_SUBTYPE_TIER_II)) {
		return 0u;
	}
	return page & 0x0Fu;
}

static void setup_pair_unclaimed(uint8_t tx_sw, uint8_t rx_sw,
				 uint32_t tx_epoch, uint32_t rx_epoch)
{
	radiant_sec_compat_reset();
	vlog_n = 0u;

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_key(TX_CH, compat_root, 128,
						 TEST_DEVNUM));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_key(RX_CH, compat_root, 128,
						 TEST_DEVNUM));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_devnum(TX_CH, TEST_DEVNUM));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_devnum(RX_CH, TEST_DEVNUM));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_configure(TX_CH, tx_sw, TEST_N,
						   TEST_T_S));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_configure(RX_CH, rx_sw, TEST_N,
						   TEST_T_S));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_epoch(TX_CH, tx_epoch, T_ORIGIN, 0u,
						   TEST_PERIOD));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_epoch(RX_CH, rx_epoch, T_ORIGIN, 0u,
						   TEST_PERIOD));
	tx_n = 0u;
}

/*
 * The pair as every case below means it: a receiver that has been following
 * this sender, so the sender has claimed compat and a failed page is a forgery
 * (radiant_sec_compat_rx_claim(), docs/radiant-security-compat.md 11.8). The
 * claim is the sender's beacon hint at the epoch the RECEIVER holds - the one
 * it was following the sender in - and it survives the receiver's later epoch
 * changes, as a claim does. test_an_unclaimed_sender_fails_foreign... is the
 * case without one.
 */
static void setup_pair(uint8_t tx_sw, uint8_t rx_sw, uint32_t tx_epoch,
		       uint32_t rx_epoch)
{
	uint8_t hint[RADIANT_SEC_COMPAT_HINT_BYTES];

	setup_pair_unclaimed(tx_sw, rx_sw, tx_epoch, rx_epoch);
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_hint(TX_CH, rx_epoch, hint));
	zassert_equal(RADIANT_SEC_OK, radiant_sec_compat_rx_claim(RX_CH, hint));
}

/* One transmitted slot, as a profile would drive it: ask whether it owes an
 * attestation page, build it or an ordinary data page, tell the module what
 * went on the air, and deliver it unless lost. `air` returns the bytes sent;
 * `corrupt_bit` simulates an active injector. */
static int slot_run(uint32_t slot, bool deliver, int corrupt_bit, uint8_t *air,
		    int *rx_rc)
{
	uint8_t  pay[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t  body[RADIANT_SEC_COMPAT_BODY_BYTES];
	uint64_t t = t_of(slot);
	int      sub;
	int      rc;

	sub = radiant_sec_compat_tx_attest(TX_CH, t, body, sizeof(body));
	zassert_true(sub >= 0, "%d", sub);

	if (sub > 0) {
		pay[0] = (uint8_t)(PAGE_BASE | (uint8_t)sub);
		memcpy(&pay[1], body, sizeof(body));
	} else {
		pay[0] = DATA_PAGE;
		pay[1] = (uint8_t)slot;
		pay[2] = 0x11u;
		pay[3] = 0x22u;
		pay[4] = 0x33u;
		pay[5] = 0x44u;
		pay[6] = 0x55u;
		pay[7] = 0x66u;
	}

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_tx_sent(TX_CH, pay, sizeof(pay)));
	tx_n++;

	if (corrupt_bit >= 0) {
		pay[corrupt_bit / 8] ^= (uint8_t)(1u << (corrupt_bit % 8));
	}
	if (air != NULL) {
		memcpy(air, pay, sizeof(pay));
	}

	if (deliver) {
		rc = radiant_sec_compat_rx(RX_CH, sub_of(pay), pay, sizeof(pay),
					   rx_time(t));
		if (rx_rc != NULL) {
			*rx_rc = rc;
		}
	}
	return sub;
}

static int slot_at(uint32_t slot, bool deliver)
{
	return slot_run(slot, deliver, -1, NULL, NULL);
}

/*
 * The sender's slots from instant `t` on, one period apart, until the emit hook
 * claims one for Tier I; returns that slot's (sender) instant and its bytes in
 * `air`. Nothing is delivered. This is what lets a multi-day scenario cost one
 * call per page instead of a million slots: the sender's Tier I counter is a
 * function of time alone, so the slots skipped between pages change nothing it
 * emits.
 */
static uint64_t tier1_from(uint64_t t, uint8_t *air)
{
	uint8_t  body[RADIANT_SEC_COMPAT_BODY_BYTES];
	uint32_t i;
	int      sub;

	for (i = 0u; i < 16u; i++, t += PERIOD_US) {
		sub = radiant_sec_compat_tx_attest(TX_CH, t, body, sizeof(body));
		zassert_true(sub >= 0, "%d", sub);
		if (sub > 0) {
			air[0] = (uint8_t)(PAGE_BASE | (uint8_t)sub);
			memcpy(&air[1], body, sizeof(body));
		} else {
			air[0] = DATA_PAGE;
			memset(&air[1], (uint8_t)i, sizeof(body));
		}
		zassert_equal(RADIANT_SEC_OK,
			      radiant_sec_compat_tx_sent(TX_CH, air,
							 RADIANT_SEC_COMPAT_MSG_BYTES));
		tx_n++;
		if (sub == RADIANT_SEC_COMPAT_SUBTYPE_TIER_I) {
			return t;
		}
	}
	zassert_unreachable("no Tier I page in 16 slots");
	return 0u;
}

/* Interval k of an epoch the sender anchored at `origin`, starting `d` periods
 * into it: d is the slot slip a real seam adds. */
static uint64_t tier1_page(uint64_t origin, uint32_t k, uint32_t d,
			   uint8_t *air)
{
	return tier1_from(origin + (uint64_t)k * T_US + (uint64_t)d * PERIOD_US,
			  air);
}

/* Bytes off the air, delivered at a RECEIVER instant. */
static int deliver_rx(const uint8_t *air, uint64_t t_rx)
{
	return radiant_sec_compat_rx(RX_CH, sub_of(air), air,
				     RADIANT_SEC_COMPAT_MSG_BYTES, t_rx);
}

/* ...and at the receiver's reading of a sender instant. */
static int deliver(const uint8_t *air, uint64_t t)
{
	return deliver_rx(air, rx_time(t));
}

static uint16_t counter_of(const uint8_t *air)
{
	return (uint16_t)((uint32_t)air[1] | ((uint32_t)air[2] << 8));
}

/* radiant_sec_compat.c's ztest-only seam: what set_key's K_id derivation
 * returns while this is not RADIANT_SEC_OK. */
static int kid_fault;

int radiant_sec_compat_test_kid_fault(void);

int radiant_sec_compat_test_kid_fault(void)
{
	return kid_fault;
}

static void compat_before(void *f)
{
	ARG_UNUSED(f);
	kid_fault = RADIANT_SEC_OK;
	radiant_sec_compat_reset();
	memset(vlog, 0, sizeof(vlog));
	vlog_n = 0u;
	rx_skew_us = 0;
	rx_ppm = 0;
	tx_n = 0u;
}

ZTEST_SUITE(sec_compat_stream, NULL, NULL, compat_before, NULL, NULL);

/* ═══ Tier I, the default configuration ══════════════════════════════════ */

ZTEST(sec_compat_stream, test_tier1_emits_at_T_and_verifies_on_receipt)
{
	struct radiant_sec_compat_stats st;
	uint32_t                        emitted = 0u;
	uint32_t                        i;
	int                             rx_rc = RADIANT_SEC_OK;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   4242u, 4242u);

	/* 500 slots at ~4 Hz is a little over two minutes of air, which at
	 * T = 20 s is seven attestation pages. */
	for (i = 0u; i < 500u; i++) {
		if (slot_run(i, true, -1, NULL, &rx_rc) > 0) {
			emitted++;
			zassert_equal(RADIANT_SEC_OK, rx_rc);
		}
	}

	zassert_equal(7u, emitted,
		      "%u", emitted);

	/* The compatibility claim as arithmetic: 1.2% of slots keeps
	 * authentication cheaper than the 1.65% ANT+ itself spends on common
	 * pages 80/81. */
	zassert_true(emitted * 100u <= 500u * 2u,
		     "%u", emitted);

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(emitted, st.tier1_verified);
	zassert_equal(0u, st.tier1_unverified);
	zassert_equal(emitted, verdicts(RADIANT_SEC_COMPAT_SUBTYPE_TIER_I,
					RADIANT_SEC_VERDICT_VERIFIED));
}

ZTEST(sec_compat_stream, test_every_delivered_tier1_page_verifies_through_loss)
{
	/* The tag covers no payload, so verification rate equals PAGE DELIVERY
	 * rate regardless of what else was lost - a property no window CMAC has,
	 * and why this cheap tier is on by default. 20% loss here is fifty
	 * times the ~0.4% bench floor. */
	struct radiant_sec_compat_stats st;
	uint32_t                        emitted = 0u;
	uint32_t                        lost = 0u;
	uint32_t                        seed = 0x13579BDFu;
	uint32_t                        i;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   77u, 77u);

	/* Written out rather than via slot_run(), since whether to drop depends
	 * on what the emit hook returned. */
	for (i = 0u; i < 500u; i++) {
		uint8_t  pay[RADIANT_SEC_COMPAT_MSG_BYTES];
		uint8_t  body[RADIANT_SEC_COMPAT_BODY_BYTES];
		uint64_t t = t_of(i);
		int      sub;
		bool     drop;

		seed = seed * 1103515245u + 12345u;
		drop = ((seed >> 16) % 100u) < 20u;

		sub = radiant_sec_compat_tx_attest(TX_CH, t, body, sizeof(body));
		zassert_true(sub >= 0);
		if (sub > 0) {
			pay[0] = (uint8_t)(PAGE_BASE | (uint8_t)sub);
			memcpy(&pay[1], body, sizeof(body));
		} else {
			memset(pay, (uint8_t)i, sizeof(pay));
			pay[0] = DATA_PAGE;
		}
		zassert_equal(RADIANT_SEC_OK,
			      radiant_sec_compat_tx_sent(TX_CH, pay,
							 sizeof(pay)));

		/* Everything else is dropped at 20%; attestation pages themselves
		 * are always delivered since the claim under test is about
		 * delivered pages, not raw drop rate. */
		if (sub == 0 && drop) {
			lost++;
			continue;
		}
		if (sub > 0) {
			emitted++;
		}
		zassert_equal(RADIANT_SEC_OK,
			      radiant_sec_compat_rx(RX_CH, sub_of(pay), pay,
						    sizeof(pay), t),
			      "lost %u", lost);
	}

	zassert_true(lost > 50u, "lost %u", lost);
	zassert_equal(7u, emitted);

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(emitted, st.tier1_verified,
		      "%u of %u, lost %u", st.tier1_verified, emitted, lost);
	zassert_equal(0u, st.tier1_unverified);
}

ZTEST(sec_compat_stream, test_a_replayed_tier1_page_is_rejected_by_the_counter)
{
	struct radiant_sec_compat_stats st;
	uint8_t                         captured[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint32_t                        i;
	int                             rx_rc = RADIANT_SEC_OK;
	bool                            have = false;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   909u, 909u);

	/* Capture the first page an attacker would record. */
	for (i = 0u; i < 200u && !have; i++) {
		uint8_t air[RADIANT_SEC_COMPAT_MSG_BYTES];

		if (slot_run(i, true, -1, air, &rx_rc) > 0) {
			memcpy(captured, air, sizeof(captured));
			have = true;
			zassert_equal(RADIANT_SEC_OK, rx_rc);
		}
	}
	zassert_true(have);

	/* The recording, replayed later. Its tag is perfectly valid - the
	 * counter is what makes the replay worthless. */
	zassert_equal(RADIANT_SEC_EREPLAY,
		      radiant_sec_compat_rx(RX_CH, sub_of(captured), captured,
					    sizeof(captured), t_of(300u)));

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.tier1_replays);
	zassert_equal(1u, st.tier1_verified);
	zassert_equal(0u, st.tier1_unverified);
}

ZTEST(sec_compat_stream, test_a_skipped_page_is_unverified_on_a_pinned_receiver)
{
	/* Downgrade protection is receiver-side: a naive receiver falls back to
	 * clear if attestation is stripped off the air, but a receiver that
	 * enrolled this sensor pins it, so a stream with no attestation reads
	 * UNVERIFIED. CLEAR keeps meaning "no key here". */
	const uint8_t pinned = RADIANT_SEC_COMPAT_SW_TIER_I |
			       RADIANT_SEC_COMPAT_SW_PIN;
	uint32_t      i;
	uint32_t      emitted = 0u;
	uint64_t      t_first_page = 0u;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, pinned, 31u, 31u);

	/* Before anything has arrived, a pinned receiver is not entitled to
	 * call the stream verified. */
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, t_of(0u)));

	/* Deliver exactly one page, then skip every one after it. */
	for (i = 0u; i < 200u; i++) {
		bool deliver = (emitted == 0u);
		int  sub = slot_run(i, deliver, -1, NULL, NULL);

		if (sub == RADIANT_SEC_COMPAT_SUBTYPE_TIER_I) {
			if (emitted == 0u) {
				t_first_page = t_of(i);
			}
			emitted++;
		}
	}
	zassert_true(emitted >= 3u);

	/* Inside the horizon: verified, and it is an IDENTITY claim. */
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH,
							t_first_page + 1000u));

	/* One interval of slack and no more: a single lost page at the ~0.4%
	 * floor is ordinary, but two consecutive misses (~1.6e-5) are a
	 * signal. */
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(
			      RX_CH, t_first_page +
					     (uint64_t)TEST_T_S * 1000000u + 1u));
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(
			      RX_CH, t_first_page +
					     (uint64_t)RADIANT_SEC_COMPAT_STALE_INTERVALS *
						     TEST_T_S * 1000000u));

	/* The other half of the claim: unpinned, the same silence is CLEAR, not
	 * UNVERIFIED - otherwise the distinction is decorative. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_configure(RX_CH,
						   RADIANT_SEC_COMPAT_SW_TIER_I,
						   TEST_N, TEST_T_S));
	zassert_equal(RADIANT_SEC_VERDICT_CLEAR,
		      radiant_sec_compat_stream_verdict(RX_CH, t_of(400u)));
}

/* ═══ Tier II, when enabled ══════════════════════════════════════════════ */

#define BOTH_TIERS (RADIANT_SEC_COMPAT_SW_TIER_I | RADIANT_SEC_COMPAT_SW_TIER_II)

ZTEST(sec_compat_stream, test_an_n8_window_verifies)
{
	struct radiant_sec_compat_stats st;
	uint32_t                        i;

	setup_pair(BOTH_TIERS, BOTH_TIERS, 55u, 55u);

	/* Three windows of eight. Unlike the spread MAC, no one-window tag lag:
	 * the tag rides in the window it covers. */
	for (i = 0u; i < 24u; i++) {
		(void)slot_at(i, true);
	}

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(3u, st.tier2_verified,
		      "verified %u, unverified %u", st.tier2_verified, st.tier2_unverified);
	zassert_equal(0u, st.tier2_unverified);
	zassert_equal(1u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, 0u,
				      RADIANT_SEC_VERDICT_VERIFIED));
	zassert_equal(1u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, 1u,
				      RADIANT_SEC_VERDICT_VERIFIED));
	zassert_equal(1u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, 2u,
				      RADIANT_SEC_VERDICT_VERIFIED));
}

/*
 * A Tier-II-only pinned receiver must notice the tags stopping (review
 * 2026-10-31, D2-2). Its verdict was the last window's, with no time bound -
 * so stripping the tag pages after one good window left the stream VERIFIED
 * forever, which is exactly the downgrade the pin exists to catch.
 */
ZTEST(sec_compat_stream, test_a_tier2_only_pin_expires_when_tags_stop)
{
	uint32_t i;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_II,
		   RADIANT_SEC_COMPAT_SW_TIER_II | RADIANT_SEC_COMPAT_SW_PIN,
		   61u, 61u);
	for (i = 0u; i < TEST_N; i++) {          /* one window, tag at slot 7 */
		(void)slot_at(i, true);
	}
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, t_of(TEST_N)));
	/* Nothing more arrives: two windows' worth of silence unpins it. */
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(
			      RX_CH, t_of(TEST_N - 1u +
					  RADIANT_SEC_COMPAT_STALE_INTERVALS * TEST_N)));
}

ZTEST(sec_compat_stream, test_a_flipped_bit_lands_once_at_the_attestation_page)
{
	uint32_t before_close;
	uint32_t i;

	setup_pair(BOTH_TIERS, BOTH_TIERS, 56u, 56u);

	/* One flipped payload bit in slot 3, inside window 0. */
	for (i = 0u; i < 7u; i++) {
		(void)slot_run(i, true, (i == 3u) ? (4 * 8 + 2) : -1, NULL, NULL);
	}

	/* Nothing said yet - a window CMAC can't be judged until it closes
	 * (N-1 messages of latency), the reason this tier is off by default. */
	before_close = verdicts(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II,
				RADIANT_SEC_VERDICT_UNVERIFIED) +
		       verdicts(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II,
				RADIANT_SEC_VERDICT_VERIFIED);
	zassert_equal(0u, before_close);

	(void)slot_at(7u, true);   /* the attestation page */

	zassert_equal(1u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, 0u,
				      RADIANT_SEC_VERDICT_UNVERIFIED));
	zassert_equal(0u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, 0u,
				      RADIANT_SEC_VERDICT_VERIFIED));

	/* And the damage is bounded to that window. */
	for (i = 8u; i < 16u; i++) {
		(void)slot_at(i, true);
	}
	zassert_equal(1u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, 1u,
				      RADIANT_SEC_VERDICT_VERIFIED));
}

ZTEST(sec_compat_stream, test_a_dropped_packet_costs_one_window_and_no_more)
{
	struct radiant_sec_compat_stats st;
	uint32_t                        i;

	setup_pair(BOTH_TIERS, BOTH_TIERS, 57u, 57u);

	/* Drop slot 3, inside window 0 - ordinary at the ~0.4% bench floor, and
	 * the honest regression a window MAC has that the spread tag doesn't. */
	for (i = 0u; i < 24u; i++) {
		(void)slot_at(i, i != 3u);
	}

	zassert_equal(1u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, 0u,
				      RADIANT_SEC_VERDICT_UNVERIFIED));
	zassert_equal(1u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, 1u,
				      RADIANT_SEC_VERDICT_VERIFIED));
	zassert_equal(1u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, 2u,
				      RADIANT_SEC_VERDICT_VERIFIED));

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(2u, st.tier2_verified);
	zassert_equal(1u, st.tier2_unverified);
}

/* A recorded window (its N-1 covered messages and its tag page), delivered
 * again from `slot` on; returns what the tag page got. */
static int replay_window(uint8_t rec[][RADIANT_SEC_COMPAT_MSG_BYTES],
			 uint32_t slot)
{
	int      rc = RADIANT_SEC_OK;
	uint32_t i;

	for (i = 0u; i < TEST_N; i++) {
		rc = deliver(rec[i], t_of(slot + i));
	}
	return rc;
}

/*
 * Tier II's replay floor (review 2026-11-13 item 8). The page carries 8 bits
 * of the window index and a receiver resolves them to the nearest of +/-128
 * windows, so time alone accepts a recording for 128 windows; the floor is
 * what refuses it, before the CMAC and counted apart from a forgery.
 */
ZTEST(sec_compat_stream, test_a_replayed_tier2_window_is_refused_by_the_floor)
{
	struct radiant_sec_compat_stats st;
	uint8_t                         rec[TEST_N][RADIANT_SEC_COMPAT_MSG_BYTES];
	uint32_t                        i;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_II, RADIANT_SEC_COMPAT_SW_TIER_II,
		   63u, 63u);
	for (i = 0u; i < TEST_N; i++) {          /* window 0, recorded */
		(void)slot_run(i, true, -1, rec[i], NULL);
	}
	for (i = TEST_N; i < 101u * TEST_N; i++) {  /* windows 1..100 */
		(void)slot_at(i, true);
	}

	zassert_equal(RADIANT_SEC_EREPLAY, replay_window(rec, 101u * TEST_N));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(101u, st.tier2_verified, "%u", st.tier2_verified);
	zassert_equal(0u, st.tier2_unverified, "%u", st.tier2_unverified);
	zassert_equal(1u, st.tier2_replays, "%u", st.tier2_replays);

	/* The stream carries on past the refusal. */
	for (i = 102u * TEST_N; i < 103u * TEST_N; i++) {
		(void)slot_at(i, true);
	}
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(102u, st.tier2_verified, "%u", st.tier2_verified);
	zassert_equal(0u, st.tier2_unverified, "%u", st.tier2_unverified);
}

/*
 * The window index is 32 bits in the nonce, so window 65536 is not window 0
 * again inside one epoch (~36 h at N = 8 and 4 Hz). With a 16-bit index the
 * recording of window 0 verified there; now it fails the tag, the genuine
 * window verifies, and a replay of that is refused by the floor.
 */
ZTEST(sec_compat_stream, test_a_tier2_window_past_65535_verifies_once)
{
	const uint32_t                  s = 65536u * TEST_N;
	struct radiant_sec_compat_stats st;
	uint8_t                         first[TEST_N][RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t                         rec[TEST_N][RADIANT_SEC_COMPAT_MSG_BYTES];
	uint32_t                        i;
	int                             rc = RADIANT_SEC_EINVAL;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_II, RADIANT_SEC_COMPAT_SW_TIER_II,
		   64u, 64u);
	for (i = 0u; i < TEST_N; i++) {
		(void)slot_run(i, false, -1, first[i], NULL);
	}
	for (i = TEST_N; i < s; i++) {    /* the sender runs; nothing heard */
		(void)slot_at(i, false);
	}

	/* Window 0 where time resolves its index byte to 65536. */
	zassert_equal(RADIANT_SEC_EBADMAC, replay_window(first, s - TEST_N));

	for (i = 0u; i < TEST_N; i++) {          /* window 65536, genuine */
		(void)slot_run(s + i, true, -1, rec[i], &rc);
	}
	zassert_equal(RADIANT_SEC_OK, rc, "%d", rc);
	for (i = s + TEST_N; i < s + 2u * TEST_N; i++) {
		(void)slot_at(i, true);
	}
	zassert_equal(RADIANT_SEC_EREPLAY,
		      replay_window(rec, s + 2u * TEST_N));

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(2u, st.tier2_verified, "%u", st.tier2_verified);
	zassert_equal(1u, st.tier2_unverified, "%u", st.tier2_unverified);
	zassert_equal(1u, st.tier2_replays, "%u", st.tier2_replays);
}

/* A new epoch restarts the sender's window count at 0, so the floor goes with
 * the old epoch: kept, it would refuse every window up to the old mark. */
ZTEST(sec_compat_stream, test_a_new_epoch_starts_a_fresh_tier2_floor)
{
	struct radiant_sec_compat_stats st;
	uint32_t                        i;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_II, RADIANT_SEC_COMPAT_SW_TIER_II,
		   65u, 65u);
	for (i = 0u; i < 3u * TEST_N; i++) {
		(void)slot_at(i, true);
	}
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_epoch(TX_CH, 66u, t_of(3u * TEST_N),
						   0u, TEST_PERIOD));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_epoch(RX_CH, 66u, t_of(3u * TEST_N),
						   0u, TEST_PERIOD));
	for (i = 3u * TEST_N; i < 4u * TEST_N; i++) {
		(void)slot_at(i, true);
	}

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(4u, st.tier2_verified, "%u", st.tier2_verified);
	zassert_equal(0u, st.tier2_replays, "%u", st.tier2_replays);
}

/* Re-sending the same configuration mid-window drops the window in flight on
 * both sides, and nothing else: the sender's window index keeps following the
 * clock, so the receiver's floor (kept, as it must be) does not refuse the
 * genuine windows that follow. A sender that restarted its count at 0 here was
 * refused by the floor until the next epoch. */
ZTEST(sec_compat_stream, test_reapplying_the_configuration_keeps_tier2_verifying)
{
	const uint32_t                  at = 3u * TEST_N + 3u;
	struct radiant_sec_compat_stats st;
	uint32_t                        i;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_II, RADIANT_SEC_COMPAT_SW_TIER_II,
		   67u, 67u);
	for (i = 0u; i < at; i++) {               /* windows 0..2, then 3 open */
		(void)slot_at(i, true);
	}
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_configure(TX_CH,
						   RADIANT_SEC_COMPAT_SW_TIER_II,
						   TEST_N, TEST_T_S));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_configure(RX_CH,
						   RADIANT_SEC_COMPAT_SW_TIER_II,
						   TEST_N, TEST_T_S));
	/* Tags now close at at + N - 1 + kN: windows 4, 5 and 6. */
	for (i = at; i < 7u * TEST_N; i++) {
		(void)slot_at(i, true);
	}

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(6u, st.tier2_verified, "verified %u, unverified %u",
		      st.tier2_verified, st.tier2_unverified);
	zassert_equal(0u, st.tier2_unverified, "%u", st.tier2_unverified);
	zassert_equal(0u, st.tier2_replays, "%u", st.tier2_replays);
	zassert_equal(1u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, 6u,
				      RADIANT_SEC_VERDICT_VERIFIED));
}

/* ═══ Both tiers ═════════════════════════════════════════════════════════ */

ZTEST(sec_compat_stream, test_the_subtype_reaches_the_nonce_through_the_emit_path)
{
	/* test_sec_compat.c asserts this at the primitive; this asserts it end
	 * to end. Both tiers' first tags of an epoch are over counter value 0,
	 * so if the subtype reached only the page byte the tags would be
	 * interchangeable. */
	uint8_t tier1_air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t tier2_air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t forged[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint32_t i;

	setup_pair(BOTH_TIERS, BOTH_TIERS, 61u, 61u);

	/* Nothing is delivered yet: the receiver must meet the forgery before
	 * it has seen the genuine page, or the counter would reject the forgery
	 * as a replay and the tag would never be reached. */
	(void)slot_run(0u, false, -1, tier1_air, NULL);
	for (i = 1u; i < 7u; i++) {
		(void)slot_at(i, false);
	}
	(void)slot_run(7u, false, -1, tier2_air, NULL);

	zassert_equal(RADIANT_SEC_COMPAT_SUBTYPE_TIER_I, sub_of(tier1_air));
	zassert_equal(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, sub_of(tier2_air));
	zassert_equal(0u, (uint32_t)tier1_air[1] | ((uint32_t)tier1_air[2] << 8));
	zassert_equal(0u, tier2_air[1]);

	zassert_true(memcmp(&tier1_air[3], &tier2_air[2],
			    RADIANT_SEC_COMPAT_TIER_I_TAG_BYTES) != 0);

	/* The substitution, attempted: a Tier II tag dressed as a Tier I page. */
	forged[0] = PAGE_BASE | RADIANT_SEC_COMPAT_SUBTYPE_TIER_I;
	forged[1] = 0u;
	forged[2] = 0u;
	memcpy(&forged[3], &tier2_air[2], RADIANT_SEC_COMPAT_TIER_I_TAG_BYTES);
	zassert_equal(RADIANT_SEC_EBADMAC,
		      radiant_sec_compat_rx(RX_CH, sub_of(forged), forged,
					    sizeof(forged), t_of(0u)));

	/* ...and the genuine page, over the same counter, does verify - so the
	 * refusal above is about the subtype and not about the counter. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_rx(RX_CH, sub_of(tier1_air), tier1_air,
					    sizeof(tier1_air), t_of(0u)));
}

/* ═══ Tier I's phase, at a receiver that never knew the sensor's anchor ══ */

/*
 * A compat receiver is never told where the sensor's epoch began: a hostless
 * strap anchors on its own power-up, and adopt_epoch() changes the epoch but
 * not the receiver's guess at the phase. Every test above gives both ends one
 * anchor, so none of them could see what follows.
 */

ZTEST(sec_compat_stream, test_a_long_running_receiver_follows_a_freshly_booted_sensor)
{
	/* A bridge up for nine days since its set_epoch, and a strap that just
	 * rebooted. More than half the counter span (32 768 x T, ~7.6 days)
	 * apart, so a counter resolved against the bridge's own anchor lands one
	 * rollover off: a false wrap, the wrong K_auth, and every page refused
	 * until the next adopt. */
	static const uint32_t           ks[] = { 0u, 1u, 2u, 40000u };
	const uint64_t                  booted = T_ORIGIN + 9u * DAY_US;
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint32_t                        i;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   1000u, 1000u);

	/* The strap reboots into the next epoch; the bridge recovers it (the
	 * searches are tested below) and adopts it. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_epoch(TX_CH, 1001u, booted, 0u,
						   TEST_PERIOD));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_adopt_epoch(RX_CH, 1001u, 0u));

	for (i = 0u; i < ARRAY_SIZE(ks); i++) {
		uint64_t t = tier1_page(booted, ks[i], 0u, air);

		zassert_equal(RADIANT_SEC_OK, deliver(air, t),
			      "interval %u", ks[i]);
	}

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(0u, st.epoch_advances,
		      "%u", st.epoch_advances);
	zassert_equal(ARRAY_SIZE(ks), st.tier1_verified);
	zassert_equal(0u, st.tier1_unverified);
}

ZTEST(sec_compat_stream, test_a_page_delivered_late_to_a_locked_receiver_is_refused)
{
	/* Jam page k and deliver its bytes later. The counter floor cannot
	 * refuse it, because k has not been seen, so a receiver that does not
	 * track the sensor's phase accepts any counter above the floor however
	 * late it arrives. */
	const uint8_t                   pinned = RADIANT_SEC_COMPAT_SW_TIER_I |
						 RADIANT_SEC_COMPAT_SW_PIN;
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t                        t;
	uint64_t                        t_late;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, pinned, 2024u, 2024u);

	t = tier1_page(T_ORIGIN, 0u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));

	/* Page 1, jammed: it never arrives on time. */
	t = tier1_page(T_ORIGIN, 1u, 0u, air);
	zassert_equal(1u, counter_of(air));
	t_late = t + T_US;

	zassert_equal(RADIANT_SEC_EREPLAY, deliver(air, t_late));

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.tier1_replays);
	zassert_equal(1u, st.tier1_verified);
	zassert_equal(0u, st.tier1_unverified);
	zassert_equal(0u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_I, 1u,
				      RADIANT_SEC_VERDICT_VERIFIED));

	/* ...and it did not refresh the freshness anchor: with nothing genuine
	 * heard since page 0, the pinned stream is past its horizon. */
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH,
							rx_time(t_late) + 1u));

	/* The lock survives the refusal: the next genuine page verifies. */
	t = tier1_page(T_ORIGIN, 2u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));
}

ZTEST(sec_compat_stream, test_a_receiver_booted_after_the_sensor_follows_it_through_a_wrap)
{
	/* The other direction: a bridge that came up nine days after the strap,
	 * so the phase it learns lies before its own clock's zero. Run across
	 * the strap's counter wrap (65 536 x T, ~15.2 days in), where a phase
	 * clamped at zero would resolve the post-wrap counter one rollover low
	 * and refuse the genuine wrap as a replay. */
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint32_t                        k;

	rx_skew_us = -(int64_t)(9u * DAY_US);
	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   300u, 300u);

	for (k = 0xFFFAu; k <= 0x10005u; k++) {
		uint64_t t = tier1_page(T_ORIGIN, k, 0u, air);

		zassert_equal(RADIANT_SEC_OK, deliver(air, t),
			      "interval %u", k);
	}

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.epoch_advances,
		      "%u", st.epoch_advances);
	zassert_equal(12u, st.tier1_verified);
	zassert_equal(0u, st.tier1_replays);
}

ZTEST(sec_compat_stream, test_first_contact_proves_the_epoch_and_not_freshness)
{
	/* What no design can do, pinned so that no later change quietly claims
	 * it. The page covers no payload and no receiver nonce, and the
	 * receiver shares no clock with the sensor, so the FIRST page a fresh
	 * receiver hears proves the epoch and says nothing about when it was
	 * sent. What the phase lock buys is everything after the first genuine
	 * page. */
	const uint8_t                   pinned = RADIANT_SEC_COMPAT_SW_TIER_I |
						 RADIANT_SEC_COMPAT_SW_PIN;
	const uint32_t                  k_old = 1000u;
	const uint32_t                  k_now = k_old +
						(uint32_t)(3u * DAY_US / T_US);
	struct radiant_sec_compat_stats st;
	uint8_t                         old0[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t                         old1[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t                        t;

	/* The receiver's host does not know the sensor's phase either. */
	rx_skew_us = 12345678;
	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, pinned, 4040u, 4040u);

	/* The attacker's recordings, three days old by the time they're used. */
	(void)tier1_page(T_ORIGIN, k_old, 0u, old0);
	(void)tier1_page(T_ORIGIN, k_old + 1u, 0u, old1);

	/* Played to the fresh receiver just before the genuine page: it
	 * verifies, and the pinned stream reads VERIFIED. The documented
	 * limit. */
	t = T_ORIGIN + (uint64_t)k_now * T_US;
	zassert_equal(RADIANT_SEC_OK, deliver(old0, t - PERIOD_US));
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, rx_time(t)));

	/* The genuine sensor heals it at once: a counter nobody could have
	 * recorded pulls the phase three days earlier in one step. */
	t = tier1_page(T_ORIGIN, k_now, 1u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));

	/* After that an older recording is refused by the counter floor... */
	zassert_equal(RADIANT_SEC_EREPLAY, deliver(old1, t + PERIOD_US));

	/* ...and a late copy of the genuine page by the phase. */
	t = tier1_page(T_ORIGIN, k_now + 1u, 0u, air);
	zassert_equal(RADIANT_SEC_EREPLAY, deliver(air, t + T_US));

	t = tier1_page(T_ORIGIN, k_now + 2u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(3u, st.tier1_verified);
	zassert_equal(2u, st.tier1_replays);
	zassert_equal(0u, st.tier1_unverified);
}

/*
 * A receiver given the sensor's BOOT epoch, and its phase, only after the
 * sensor's 16-bit counter has wrapped (65 536 x T, ~15.2 days at the default
 * T): the sensor is in boot + 1 by then. First contact reads the on-air bits
 * as a counter within the held epoch, which is one rollover low here, so it
 * falls back once to the counter resolved from the held anchor. Interval
 * 0x10007 is the page used: its low bits (7) and its resolved counter differ,
 * so the fallback is what is under test. `phase_err_us` is how far EARLY the
 * receiver's held phase is (negative: late). Returns the page's instant.
 */
#define WRAPPED_K (0x10000u + 7u)

static uint64_t boot_epoch_after_wrap(uint8_t rx_sw, int64_t phase_err_us,
				      uint8_t *air)
{
	uint64_t t;
	uint64_t now;

	/* The receiver is set again below, and set_epoch only goes forward. */
	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, rx_sw, 500u, 499u);

	t = tier1_page(T_ORIGIN, WRAPPED_K, 0u, air);
	zassert_equal((uint16_t)(WRAPPED_K & 0xFFFFu), counter_of(air));

	/* Its host learns the boot epoch, and how far into it the sensor is,
	 * one period before the page. */
	now = rx_time(t - PERIOD_US);
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_epoch(
			      RX_CH, 500u, now,
			      (uint64_t)((int64_t)(t - PERIOD_US - T_ORIGIN) +
					 phase_err_us),
			      TEST_PERIOD));
	vlog_n = 0u;
	return t;
}

ZTEST(sec_compat_stream, test_a_boot_epoch_set_after_the_sensor_wrapped_still_locks)
{
	/* Before the phase lock a receiver whose anchor matched the sensor's
	 * locked here; with it, every page failed the MAC and it never locked.
	 * Run with the held phase exact (kept: the page lies within JITTER
	 * after it), 5 s early and 5 s late (both replaced from the page). */
	static const int64_t            errs[] = { 0, 5000000, -5000000 };
	const uint8_t                   pinned = RADIANT_SEC_COMPAT_SW_TIER_I |
						 RADIANT_SEC_COMPAT_SW_PIN;
	struct radiant_sec_compat_stats st;
	uint8_t                         first[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t                        t;
	uint32_t                        i;
	uint32_t                        k;

	for (i = 0u; i < ARRAY_SIZE(errs); i++) {
		t = boot_epoch_after_wrap(pinned, errs[i], first);

		zassert_equal(RADIANT_SEC_OK, deliver(first, t),
			      "%d us", (int)errs[i]);
		zassert_equal(1u, verdicts_at(RADIANT_SEC_COMPAT_SUBTYPE_TIER_I,
					      7u, RADIANT_SEC_VERDICT_VERIFIED));
		zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
			      radiant_sec_compat_stream_verdict(RX_CH,
								rx_time(t)));

		/* Locked on the wrapped counter and the true phase: the next
		 * pages resolve and verify through the ordinary path... */
		for (k = WRAPPED_K + 1u; k <= WRAPPED_K + 3u; k++) {
			t = tier1_page(T_ORIGIN, k, 0u, air);
			zassert_equal(RADIANT_SEC_OK, deliver(air, t),
				      "%d us, 0x%x", (int)errs[i], k);
		}

		/* ...and the first page, replayed now, is refused. */
		zassert_equal(RADIANT_SEC_EREPLAY, deliver(first, t + PERIOD_US));

		radiant_sec_compat_get_stats(RX_CH, &st);
		zassert_equal(4u, st.tier1_verified);
		zassert_equal(0u, st.tier1_unverified);
		zassert_equal(1u, st.tier1_replays);
		zassert_equal(1u, st.epoch_advances,
			      "%u", st.epoch_advances);
	}
}

ZTEST(sec_compat_stream, test_a_forged_first_page_fails_once_and_moves_nothing)
{
	/* The fallback is a second MAC on the same page, not a second chance
	 * for an attacker to move state: a page that fails both is ONE
	 * forgery, and the epoch, wraps, K_auth and phase are as they were. The
	 * observable for the epoch is epoch_advances; for K_auth, a command
	 * tag (same key root, same epoch) taken before and after; for the
	 * phase, the genuine page still locking at the end. */
	const uint8_t                   pinned = RADIANT_SEC_COMPAT_SW_TIER_I |
						 RADIANT_SEC_COMPAT_SW_PIN;
	static const uint8_t            cmd[RADIANT_SEC_COMPAT_CMD_BYTES] = {
		0x01u, 0x02u, 0x03u,
	};
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t                         bad[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t                         tag_a[RADIANT_SEC_COMPAT_CMD_TAG_BYTES];
	uint8_t                         tag_b[RADIANT_SEC_COMPAT_CMD_TAG_BYTES];
	uint64_t                        t;

	t = boot_epoch_after_wrap(pinned, 0, air);

	/* A genuine page with one tag bit flipped. Held wraps 0, so the
	 * fallback derives its candidate key into a scratch one. */
	memcpy(bad, air, sizeof(bad));
	bad[5] ^= 0x10u;
	zassert_equal(RADIANT_SEC_EBADMAC, deliver(bad, t));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.tier1_unverified,
		      "%u", st.tier1_unverified);
	zassert_equal(0u, st.tier1_verified);
	zassert_equal(0u, st.tier1_replays);
	zassert_equal(0u, st.epoch_advances);
	zassert_equal(1u, vlog_n, "%u", vlog_n);

	/* Garbage carrying the Tier I page byte, at the same low bits. */
	bad[0] = (uint8_t)(PAGE_BASE | RADIANT_SEC_COMPAT_SUBTYPE_TIER_I);
	bad[1] = 7u;
	bad[2] = 0u;
	bad[3] = 0xDEu;
	bad[4] = 0xADu;
	bad[5] = 0xBEu;
	bad[6] = 0xEFu;
	bad[7] = 0x5Au;
	zassert_equal(RADIANT_SEC_EBADMAC, deliver(bad, t));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(2u, st.tier1_unverified);
	zassert_equal(0u, st.epoch_advances);

	/* A command at the receiver applies the wrap its anchor implies (held
	 * wraps 1 now), so the first try is the one needing the scratch key and
	 * a failed page must not leave wraps at 0. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_cmd_tag(RX_CH, rx_time(t), cmd,
						 sizeof(cmd), tag_a));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.epoch_advances);

	zassert_equal(RADIANT_SEC_EBADMAC, deliver(bad, t));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(3u, st.tier1_unverified);
	zassert_equal(1u, st.epoch_advances,
		      "%u", st.epoch_advances);

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_cmd_tag(RX_CH, rx_time(t), cmd,
						 sizeof(cmd), tag_b));
	zassert_mem_equal(tag_a, tag_b, sizeof(tag_a));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.epoch_advances);
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, rx_time(t)));

	/* Nothing moved, so the genuine page still locks. */
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.tier1_verified);
	zassert_equal(3u, st.tier1_unverified);
	zassert_equal(0u, st.tier1_replays);
	zassert_equal(1u, st.epoch_advances);
	zassert_equal(4u, vlog_n);
}

ZTEST(sec_compat_stream, test_a_forged_page_moves_nothing_on_a_locked_receiver)
{
	/* The same rule once locked. The receiver sits in the upper half of the
	 * counter's range, where low on-air bits read as the next rollover, so
	 * any page with a small counter asks for the next epoch. Its tag must
	 * match before the epoch moves. */
	const uint32_t                  k = 0x9000u;
	const uint8_t                   pinned = RADIANT_SEC_COMPAT_SW_TIER_I |
						 RADIANT_SEC_COMPAT_SW_PIN;
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t                         bad[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t                        t;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, pinned, 500u, 500u);
	t = tier1_page(T_ORIGIN, k, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));

	/* Counter 5 resolves to 0x10005: one wrap ahead. */
	memcpy(bad, air, sizeof(bad));
	bad[1] = 5u;
	bad[2] = 0u;
	zassert_equal(RADIANT_SEC_EBADMAC, deliver(bad, t + PERIOD_US));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.tier1_unverified);
	zassert_equal(0u, st.epoch_advances, "%u", st.epoch_advances);

	/* The stream goes on in the epoch it was in. */
	t = tier1_page(T_ORIGIN, k + 1u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));

	/* Past a genuine wrap, a counter from before it asks for the epoch
	 * just left. That is a replay, and moves nothing either. */
	t = tier1_page(T_ORIGIN, WRAPPED_K, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(3u, st.tier1_verified);
	zassert_equal(1u, st.epoch_advances);
	bad[1] = 0xF0u;
	bad[2] = 0xFFu;
	zassert_equal(RADIANT_SEC_EREPLAY, deliver(bad, t + PERIOD_US));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.tier1_replays);
	zassert_equal(1u, st.epoch_advances, "%u", st.epoch_advances);
}

/* One slot the emit hook must not claim, to move the sender's message count. */
static void tx_filler(uint64_t t)
{
	uint8_t body[RADIANT_SEC_COMPAT_BODY_BYTES];
	uint8_t pay[RADIANT_SEC_COMPAT_MSG_BYTES];

	zassert_equal(0, radiant_sec_compat_tx_attest(TX_CH, t, body,
						      sizeof(body)));
	memset(pay, 0x5A, sizeof(pay));
	pay[0] = DATA_PAGE;
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_tx_sent(TX_CH, pay, sizeof(pay)));
	tx_n++;
}

/*
 * Two days of pages at a receiver whose crystal runs `ppm` off the sensor's,
 * each page `k % 4` periods into its interval - the slot slip a real seam adds.
 * The sender runs both tiers, so a Tier II close also pre-empts some pages by a
 * slot. Ends with a page deliberately pre-empted at d = 3, which leaves at
 * d = 4: the most slip the receiver allows for.
 */
static void drift_run(int32_t ppm)
{
	const uint32_t                  pages = (uint32_t)(2u * DAY_US / T_US);
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t                        t;
	uint32_t                        k;
	uint32_t                        j;
	int                             rc;

	setup_pair(BOTH_TIERS, RADIANT_SEC_COMPAT_SW_TIER_I, 5050u, 5050u);
	rx_ppm = ppm;

	for (k = 0u; k < pages; k++) {
		t = tier1_page(T_ORIGIN, k, k % 4u, air);
		rc = deliver(air, t);
		if (rc != RADIANT_SEC_OK) {
			zassert_equal(RADIANT_SEC_OK, rc,
				      "%u (d %u) at %d ppm: %d", k, k % 4u, ppm, rc);
		}
	}

	/* Line a Tier II close up with slot d = 3 of interval k. The filler
	 * slots sit at the end of interval k - 1, whose page has gone. */
	j = 0u;
	while ((tx_n % TEST_N) != (uint32_t)(TEST_N - 1u)) {
		tx_filler(T_ORIGIN + (uint64_t)k * T_US -
			  (uint64_t)(TEST_N - j) * PERIOD_US);
		j++;
	}
	t = tier1_page(T_ORIGIN, k, 3u, air);
	zassert_equal(T_ORIGIN + (uint64_t)k * T_US + 4u * PERIOD_US, t);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t),
		      "%d ppm", ppm);

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(0u, st.tier1_replays,
		      "%u at %d ppm",
		      st.tier1_replays, ppm);
	zassert_equal(pages + 1u, st.tier1_verified);
	zassert_equal(0u, st.tier1_unverified);
}

ZTEST(sec_compat_stream, test_a_receiver_running_fast_keeps_the_lock)
{
	drift_run(200);
}

ZTEST(sec_compat_stream, test_a_receiver_running_slow_keeps_the_lock)
{
	drift_run(-200);
}

ZTEST(sec_compat_stream, test_a_new_interval_clears_the_phase_lock)
{
	/* A new T changes what both the counter and the anchor mean. Judged
	 * against the old lock, the first page at T = 40 s - a counter half the
	 * last one seen - would be refused as a replay for as long as the old
	 * counter took to reach. */
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t                        t;

	rx_skew_us = 7000000;
	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   6060u, 6060u);

	t = tier1_page(T_ORIGIN, 100u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_configure(TX_CH,
						   RADIANT_SEC_COMPAT_SW_TIER_I,
						   TEST_N, 2u * TEST_T_S));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_configure(RX_CH,
						   RADIANT_SEC_COMPAT_SW_TIER_I,
						   TEST_N, 2u * TEST_T_S));

	t = tier1_from(T_ORIGIN + 52u * 2u * T_US, air);
	zassert_equal(52u, counter_of(air));
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));
	t = tier1_from(T_ORIGIN + 53u * 2u * T_US, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(0u, st.tier1_replays);
	zassert_equal(3u, st.tier1_verified);
}

/* ═══ Occasional contact: recovering an epoch nobody broadcasts ══════════ */

/* Every recovery phase is bounded; `ops` counts across all three. */
#define OPS_CEILING (RADIANT_SEC_COMPAT_EPOCH_FORWARD + 1u +		\
		     RADIANT_SEC_COMPAT_EPOCH_BACKWARD +		\
		     RADIANT_SEC_COMPAT_EPOCH_SCAN + 1u)

/* Run one full Tier II window and report whether it verified. The confirmation
 * step of every recovery below: a 48-bit tag is what a 24-bit hint match has to
 * survive. */
static bool window_verifies(uint32_t first_slot)
{
	uint32_t before = verdicts(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II,
				   RADIANT_SEC_VERDICT_VERIFIED);
	uint32_t i;

	for (i = first_slot; i < first_slot + 2u * TEST_N; i++) {
		(void)slot_at(i, true);
	}
	return verdicts(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II,
			RADIANT_SEC_VERDICT_VERIFIED) > before;
}

static void recover_by_hint(uint32_t epoch, uint32_t staleness)
{
	uint8_t  hint[RADIANT_SEC_COMPAT_HINT_BYTES];
	uint32_t found = 0u;
	uint32_t ops = 0u;
	uint8_t  path = 0xFFu;

	setup_pair(BOTH_TIERS, BOTH_TIERS, epoch, epoch - staleness);

	/* The beacon's key-group hint, as the sensor would put it on the air.
	 * K_id is epoch-less, so both ends compute it from the same root. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_hint(TX_CH, epoch, hint));

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_recover_hint(RX_CH, hint,
						      epoch - staleness, &found,
						      &ops, &path, 0u),
		      "%u", staleness);
	zassert_equal(epoch, found, "%u", found);
	zassert_equal(RADIANT_SEC_COMPAT_PATH_FORWARD, path);

	/* docs/radiant-security-compat.md section 11.3's cost table: the search tries
	 * `last_seen` itself first (the common case), so the op count is one
	 * higher than the staleness. */
	zassert_equal(staleness + 1u, ops,
		      "%u: %u ops", staleness, ops);
	zassert_true(ops <= OPS_CEILING);

	/* And the 48-bit confirmation. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_adopt_epoch(RX_CH, found, 0u));
	zassert_true(window_verifies(0u));
}

ZTEST(sec_compat_stream, test_a_receiver_50_boots_behind_recovers_by_hint)
{
	recover_by_hint(500000u, 50u);
}

ZTEST(sec_compat_stream, test_a_receiver_1000_boots_behind_recovers_by_hint)
{
	recover_by_hint(500000u, 1000u);
}

ZTEST(sec_compat_stream, test_a_receiver_65536_boots_behind_recovers_by_hint)
{
	/* The absurd row of the cost table, and the ceiling itself: 65 536
	 * boots behind is the last candidate the forward phase tries. */
	recover_by_hint(500000u, RADIANT_SEC_COMPAT_EPOCH_FORWARD);
}

ZTEST(sec_compat_stream, test_a_hint_collision_is_settled_by_the_48_bit_tag)
{
	uint8_t  decoy_hint[RADIANT_SEC_COMPAT_HINT_BYTES];
	uint8_t  true_hint[RADIANT_SEC_COMPAT_HINT_BYTES];
	uint32_t last_seen = HINT_COLLISION_DECOY - 5u;
	uint32_t found = 0u;
	uint32_t ops = 0u;
	uint8_t  path = 0xFFu;

	setup_pair(BOTH_TIERS, BOTH_TIERS, HINT_COLLISION_TRUE, last_seen);

	/* First: the vector is a REAL collision. A pinned pair that stopped
	 * colliding - because the key changed, or the hint width did - would
	 * otherwise leave this test passing while testing nothing. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_hint(TX_CH, HINT_COLLISION_DECOY,
					      decoy_hint));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_hint(TX_CH, HINT_COLLISION_TRUE,
					      true_hint));
	zassert_mem_equal(decoy_hint, true_hint, sizeof(true_hint));
	zassert_true(HINT_COLLISION_DECOY < HINT_COLLISION_TRUE);

	/* The search stops at the collision, which is what 24 bits buys. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_recover_hint(RX_CH, true_hint,
						      last_seen, &found, &ops,
						      &path, 0u));
	zassert_equal(HINT_COLLISION_DECOY, found);
	zassert_equal(6u, ops);

	/* ...and the window refuses it. THE POINT: a hint match is not a
	 * confirmation, and 40 or 48 bits cannot be survived by a 24-bit
	 * collision. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_adopt_epoch(RX_CH, found, 0u));
	zassert_false(window_verifies(0u));

	/* The receiver resumes the search past the collision and finds the real
	 * one, which is what makes a collision a delay rather than a failure. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_recover_hint(RX_CH, true_hint,
						      found + 1u, &found, &ops,
						      &path, 0u));
	zassert_equal(HINT_COLLISION_TRUE, found);
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_adopt_epoch(RX_CH, found, 0u));
	zassert_true(window_verifies(2u * TEST_N));
}

/* ── advertise = off: no hint to search against ─────────────────────────── */

/* With no beacon to match against, candidate epochs are trial-verified against
 * the attestation tag itself: one block/candidate for Tier I, N for Tier II.
 * Slower to re-acquire, not undiscoverable. */
static void recover_by_tier1_tag(uint32_t epoch, uint32_t staleness)
{
	uint8_t  air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint32_t found = 0u;
	uint32_t ops = 0u;
	uint8_t  path = 0xFFu;
	uint16_t counter;

	setup_pair(BOTH_TIERS, BOTH_TIERS, epoch, epoch - staleness);

	/* One Tier I page off the air, and nothing else known about the
	 * sender. */
	zassert_equal(RADIANT_SEC_COMPAT_SUBTYPE_TIER_I,
		      slot_run(0u, false, -1, air, NULL));
	counter = (uint16_t)((uint32_t)air[1] | ((uint32_t)air[2] << 8));

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_recover_tier1(RX_CH, TEST_DEVNUM,
						       counter, &air[3],
						       epoch - staleness, &found,
						       &ops, &path, 0u),
		      "%u", staleness);
	zassert_equal(epoch, found);
	zassert_equal(RADIANT_SEC_COMPAT_PATH_FORWARD, path);
	zassert_equal(staleness + 1u, ops);
	zassert_true(ops <= OPS_CEILING);

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_adopt_epoch(RX_CH, found, 0u));
	zassert_true(window_verifies(1u));
}

ZTEST(sec_compat_stream, test_advertise_off_recovers_50_boots_behind)
{
	recover_by_tier1_tag(400000u, 50u);
}

ZTEST(sec_compat_stream, test_advertise_off_recovers_1000_boots_behind)
{
	recover_by_tier1_tag(400000u, 1000u);
}

ZTEST(sec_compat_stream, test_advertise_off_recovers_65536_boots_behind)
{
	recover_by_tier1_tag(400000u, RADIANT_SEC_COMPAT_EPOCH_FORWARD);
}

ZTEST(sec_compat_stream, test_advertise_off_recovers_against_a_window_tag)
{
	/* Same path against Tier II (N blocks/candidate, not one). Needs its own
	 * test since it must be handed the covered messages too, in order. */
	const uint32_t epoch = 300000u;
	const uint32_t staleness = 50u;
	uint8_t        covered[TEST_N - 1u][RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t        air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint32_t       found = 0u;
	uint32_t       ops = 0u;
	uint8_t        path = 0xFFu;
	uint32_t       i;

	setup_pair(BOTH_TIERS, BOTH_TIERS, epoch, epoch - staleness);

	for (i = 0u; i < TEST_N - 1u; i++) {
		(void)slot_run(i, false, -1, covered[i], NULL);
	}
	zassert_equal(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II,
		      slot_run(TEST_N - 1u, false, -1, air, NULL));

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_recover_tier2(RX_CH, TEST_DEVNUM,
						       air[1], &covered[0][0],
						       TEST_N, &air[2],
						       epoch - staleness, &found,
						       &ops, &path, 0u));
	zassert_equal(epoch, found);
	zassert_equal(staleness + 1u, ops);
	zassert_equal(RADIANT_SEC_COMPAT_PATH_FORWARD, path);
}

/* ── The re-provisioned sensor, and the bound ───────────────────────────── */

ZTEST(sec_compat_stream, test_a_re_provisioned_sensor_is_found_by_the_scan)
{
	/* The epoch moved backwards: for a hostless strap the epoch is the boot
	 * counter, so re-provisioning resets it low and a forward search can
	 * never succeed. Asserting WHICH PHASE answered matters - an unbounded
	 * search would also eventually find it. */
	const uint32_t last_seen = 5000u;
	const uint32_t reset_to = 3u;
	uint8_t        hint[RADIANT_SEC_COMPAT_HINT_BYTES];
	uint32_t       found = 0u;
	uint32_t       ops = 0u;
	uint8_t        path = 0xFFu;

	setup_pair(BOTH_TIERS, BOTH_TIERS, reset_to, last_seen);

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_hint(TX_CH, reset_to, hint));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_recover_hint(RX_CH, hint, last_seen,
						      &found, &ops, &path,
						      RADIANT_SEC_COMPAT_ADOPT_REPROVISION));

	zassert_equal(reset_to, found);
	zassert_equal(RADIANT_SEC_COMPAT_PATH_SCAN, path);
	/* Forward exhausted, the small backward probe spent, and then found at
	 * the fourth candidate of the scan. Spelled out rather than bounded
	 * loosely, because the whole claim is that each phase has a ceiling. */
	zassert_equal(RADIANT_SEC_COMPAT_EPOCH_FORWARD + 1u +
			      RADIANT_SEC_COMPAT_EPOCH_BACKWARD + reset_to + 1u,
		      ops, "%u", ops);
	zassert_true(ops <= OPS_CEILING);

	/* Lower than the held epoch: adopting it needs the flag too. */
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_adopt_epoch(RX_CH, found, 0u));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_adopt_epoch(RX_CH, found,
						     RADIANT_SEC_COMPAT_ADOPT_REPROVISION));
	zassert_true(window_verifies(0u));
}

ZTEST(sec_compat_stream, test_an_old_session_does_not_roll_a_receiver_back)
{
	/* The receiver followed the sensor to NEW. An attacker replays a
	 * beacon and a Tier I page recorded at OLD: both genuine, both valid
	 * under OLD's keys. Without the re-provision flag the search starts at
	 * the held epoch, whatever last_seen the caller passes, and adopt
	 * refuses OLD; so the old page never verifies. */
	const uint32_t                  old_e = 1000u;
	const uint32_t                  new_e = 1010u;
	struct radiant_sec_compat_stats st;
	uint8_t                         hint[RADIANT_SEC_COMPAT_HINT_BYTES];
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint32_t                        found = 0xDEADu;
	uint32_t                        ops = 0u;
	uint8_t                         path = 0xFFu;
	uint64_t                        t;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   old_e, new_e);
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_hint(TX_CH, old_e, hint));
	t = tier1_page(T_ORIGIN, 1u, 0u, air);

	zassert_equal(RADIANT_SEC_EBADMAC,
		      radiant_sec_compat_recover_hint(RX_CH, hint, old_e,
						      &found, &ops, &path, 0u));
	zassert_equal(RADIANT_SEC_COMPAT_PATH_NONE, path);
	zassert_equal(RADIANT_SEC_COMPAT_EPOCH_FORWARD + 1u, ops, "%u", ops);

	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_adopt_epoch(RX_CH, old_e, 0u));
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_adopt_epoch(RX_CH, new_e + 1u, 0x80u));
	zassert_equal(RADIANT_SEC_EBADMAC, deliver(air, t));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(0u, st.tier1_verified);
	zassert_equal(0u, st.epoch_recoveries);

	/* The user says the sensor was re-provisioned: the backward probe
	 * finds OLD, adopt takes it, and the page verifies. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_recover_hint(RX_CH, hint, new_e,
						      &found, &ops, &path,
						      RADIANT_SEC_COMPAT_ADOPT_REPROVISION));
	zassert_equal(old_e, found, "%u", found);
	zassert_equal(RADIANT_SEC_COMPAT_PATH_BACKWARD, path);
	zassert_equal(RADIANT_SEC_COMPAT_EPOCH_FORWARD + 1u + (new_e - old_e),
		      ops, "%u", ops);
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_adopt_epoch(RX_CH, old_e,
						     RADIANT_SEC_COMPAT_ADOPT_REPROVISION));
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));
}

ZTEST(sec_compat_stream, test_adopting_the_held_epoch_keeps_the_replay_floor)
{
	/* An equal epoch is a no-op. If it cleared the Tier I state, a
	 * recorded page would pass again as a first contact. */
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t                        t;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   909u, 909u);
	t = tier1_page(T_ORIGIN, 1u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_adopt_epoch(RX_CH, 909u, 0u));
	zassert_equal(RADIANT_SEC_EREPLAY, deliver(air, t + PERIOD_US));

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.tier1_replays);
	zassert_equal(1u, st.tier1_verified);
}

ZTEST(sec_compat_stream, test_the_same_root_again_keeps_the_compat_epoch_gate)
{
	/* Item 9 on the compat surface: re-installing the root a channel holds
	 * is a no-op, so it is no way to set an older epoch (a rollback) and
	 * no gap in a locked stream. A different base device number closes the
	 * gate, and so does a different root on its own. (Until review
	 * 2026-11-14 the "different root" step reused compat_root's bytes, so
	 * it changed only the device number back.) */
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t                         air2[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t                        t;
	uint64_t                        t2;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   909u, 909u);
	t = tier1_page(T_ORIGIN, 1u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));

	zassert_ok(radiant_sec_compat_set_key(RX_CH, compat_root, 128,
					      TEST_DEVNUM));
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_set_epoch(RX_CH, 909u, T_ORIGIN, 0u,
						   TEST_PERIOD));
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_set_epoch(RX_CH, 908u, T_ORIGIN, 0u,
						   TEST_PERIOD));
	/* Still locked: the recorded page is still spent, the next verifies. */
	zassert_equal(RADIANT_SEC_EREPLAY, deliver(air, t + PERIOD_US));
	t2 = tier1_page(T_ORIGIN, 2u, 0u, air2);
	zassert_equal(RADIANT_SEC_OK, deliver(air2, t2));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(2u, st.tier1_verified);

	/* A different base device number is a different key set. */
	zassert_ok(radiant_sec_compat_set_key(RX_CH, compat_root, 128,
					      TEST_DEVNUM + 1u));
	zassert_ok(radiant_sec_compat_set_epoch(RX_CH, 5u, T_ORIGIN, 0u,
						TEST_PERIOD));
	/* ...which is now the held set: sent again, it is a no-op. */
	zassert_ok(radiant_sec_compat_set_key(RX_CH, compat_root, 128,
					      TEST_DEVNUM + 1u));
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_set_epoch(RX_CH, 4u, T_ORIGIN, 0u,
						   TEST_PERIOD));

	/* A different root closes the gate on its own - the base device
	 * number stays TEST_DEVNUM + 1 - so an epoch below the 5 just set is
	 * accepted next. */
	zassert_ok(radiant_sec_compat_set_key(RX_CH, new_root, 128,
					      TEST_DEVNUM + 1u));
	zassert_ok(radiant_sec_compat_set_epoch(RX_CH, 3u, T_ORIGIN, 0u,
						TEST_PERIOD));
}

ZTEST(sec_compat_stream, test_a_search_that_matches_nothing_still_ends)
{
	/* The claim that makes every number above safe in a receiver's event
	 * thread: the search ENDS, even on a miss. `last_seen` sits four below
	 * the counter's top, exercising the overflow guard (forward search must
	 * stop at 0xFFFFFFFF, not wrap) at the cost of one scan instead of two.
	 * The target epoch is unreachable by any phase, so the answer is a
	 * bounded refusal. Without the re-provision flag only the forward phase
	 * runs; with it, the backward probe and the scan follow. */
	const uint32_t last_seen = 0xFFFFFFFCu;
	const uint32_t unreachable = 150000u;
	const uint32_t expect_ops = 4u + RADIANT_SEC_COMPAT_EPOCH_BACKWARD +
				    RADIANT_SEC_COMPAT_EPOCH_SCAN + 1u;
	uint8_t        hint[RADIANT_SEC_COMPAT_HINT_BYTES];
	uint32_t       found = 0xDEADu;
	uint32_t       ops = 0u;
	uint8_t        path = 0xFFu;

	setup_pair(BOTH_TIERS, BOTH_TIERS, unreachable, 1u);

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_hint(TX_CH, unreachable, hint));
	zassert_equal(RADIANT_SEC_EBADMAC,
		      radiant_sec_compat_recover_hint(RX_CH, hint, last_seen,
						      &found, &ops, &path, 0u));
	zassert_equal(RADIANT_SEC_COMPAT_PATH_NONE, path);
	zassert_equal(4u, ops, "%u", ops);

	path = 0xFFu;
	zassert_equal(RADIANT_SEC_EBADMAC,
		      radiant_sec_compat_recover_hint(RX_CH, hint, last_seen,
						      &found, &ops, &path,
						      RADIANT_SEC_COMPAT_ADOPT_REPROVISION));
	zassert_equal(RADIANT_SEC_COMPAT_PATH_NONE, path);
	zassert_equal(expect_ops, ops,
		      "%u vs %u", ops, expect_ops);
	zassert_true(ops <= OPS_CEILING);
	zassert_equal(0xDEADu, found);
}

/* ── Refusals ───────────────────────────────────────────────────────────── */

ZTEST(sec_compat_stream, test_the_shape_of_a_misconfigured_channel)
{
	uint8_t body[RADIANT_SEC_COMPAT_BODY_BYTES];

	/* Nothing is due on a channel with no key, and it is 0 rather than an
	 * error so a profile can call the hook unconditionally in its slot
	 * loop. */
	zassert_equal(0, radiant_sec_compat_tx_attest(TX_CH, t_of(0u), body,
						      sizeof(body)));
	zassert_equal(RADIANT_SEC_ENOKEY,
		      radiant_sec_compat_configure(TX_CH, BOTH_TIERS, TEST_N,
						   TEST_T_S));

	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_key(TX_CH, compat_root, 128,
						 TEST_DEVNUM));

	/* N is enumerated, not ranged. */
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_configure(TX_CH, BOTH_TIERS, 5u,
						   TEST_T_S));
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_configure(TX_CH, BOTH_TIERS, 64u,
						   TEST_T_S));
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_configure(TX_CH, 0x80u, TEST_N,
						   TEST_T_S));
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_configure(TX_CH, BOTH_TIERS, TEST_N,
						   0u));

	/* And the epoch gate is D3's, unchanged: forward only, with headroom
	 * for a wrap to advance into. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_configure(TX_CH, BOTH_TIERS, TEST_N,
						   TEST_T_S));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_epoch(TX_CH, 100u, T_ORIGIN, 0u,
						   TEST_PERIOD));
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_set_epoch(TX_CH, 100u, T_ORIGIN, 0u,
						   TEST_PERIOD));
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_set_epoch(TX_CH, 99u, T_ORIGIN, 0u,
						   TEST_PERIOD));
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_set_epoch(TX_CH, 0xFFFFFFFFu, T_ORIGIN,
						   0u, TEST_PERIOD));

	/* A released channel attests nothing. */
	radiant_sec_compat_channel_release(TX_CH);
	zassert_equal(0, radiant_sec_compat_tx_attest(TX_CH, t_of(0u), body,
						      sizeof(body)));
}

/*
 * Review 2026-11-13 item 1, on the compat surface: an epoch ceiling. A Tier I
 * wrap past it is refused with EAGAIN - the attestation page is withheld,
 * nothing is spent - and the receiver, with no ceiling, still follows once the
 * sender's ceiling is raised.
 */
ZTEST(sec_compat_stream, test_a_compat_wrap_past_the_ceiling_waits_for_it)
{
	struct radiant_sec_compat_stats st;
	uint8_t                         body[RADIANT_SEC_COMPAT_BODY_BYTES];
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t                        t;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   300u, 300u);
	zassert_ok(radiant_sec_compat_set_epoch_ceiling(TX_CH, 300u));
	zassert_equal(RADIANT_SEC_ENOKEY,
		      radiant_sec_compat_set_epoch_ceiling(7u, 300u));

	/* Interval 0xFFFF verifies; the next one is the wrap. */
	t = tier1_page(T_ORIGIN, 0xFFFFu, 0u, air);
	zassert_ok(deliver(air, t));
	zassert_equal(RADIANT_SEC_EAGAIN,
		      radiant_sec_compat_tx_attest(TX_CH,
						   T_ORIGIN + 0x10000u * T_US,
						   body, sizeof(body)));
	radiant_sec_compat_get_stats(TX_CH, &st);
	zassert_equal(0u, st.epoch_advances);

	zassert_ok(radiant_sec_compat_set_epoch_ceiling(TX_CH, 301u));
	t = tier1_page(T_ORIGIN, 0x10000u, 1u, air);
	zassert_ok(deliver(air, t));
	radiant_sec_compat_get_stats(TX_CH, &st);
	zassert_equal(1u, st.epoch_advances);
}

/* Review follow-up (item 4): a compat context that has transmitted refuses
 * compat RX, so a reflected Tier I page cannot move the epoch it attests
 * under (rx_tier1() may move it, backwards too, on first contact). */
ZTEST(sec_compat_stream, test_a_transmitting_compat_context_refuses_rx)
{
	uint8_t  air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t t;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   300u, 300u);
	t = tier1_page(T_ORIGIN, 3u, 0u, air);
	zassert_equal(RADIANT_SEC_EINVAL,
		      radiant_sec_compat_rx(TX_CH, sub_of(air), air,
					    sizeof(air), t));
	/* The receiver beside it still verifies. */
	zassert_ok(deliver(air, t));
}

/* Re-review L2: a context an authority armed for TX (it carries a ceiling)
 * refuses compat RX even before its first transmission. (This is also why
 * rx_tier1()'s own ceiling check cannot be reached from outside.) */
ZTEST(sec_compat_stream, test_an_authority_armed_compat_context_refuses_rx)
{
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t                        t;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   300u, 300u);
	zassert_ok(radiant_sec_compat_set_epoch_ceiling(RX_CH, 301u));
	t = tier1_page(T_ORIGIN, 0x10003u, 0u, air);
	zassert_equal(RADIANT_SEC_EINVAL, deliver(air, t));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(0u, st.epoch_advances);
	zassert_equal(0u, st.tier1_verified + st.tier1_unverified);

	/* Cleared by its own authority, it receives again. */
	zassert_ok(radiant_sec_compat_set_epoch_ceiling(RX_CH, UINT32_MAX));
	zassert_ok(deliver(air, t));
}

/* Review 2026-11-14 item 4: a different root on the compat surface restarts the
 * on-air device number at the provisioning one, as radiant_sec_set_key() does.
 * Before, a non-zero on-air number survived the change, so a context moved to
 * another number (set_devnum, e.g. a Tier 2 receiver's trial) went on using it
 * under the new root, where no peer keyed with that root expects it. */
ZTEST(sec_compat_stream, test_a_new_root_restarts_the_on_air_device_number)
{
	uint8_t  air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t t;

	zassert_ok(radiant_sec_compat_set_key(TX_CH, compat_root, 128,
					      TEST_DEVNUM));
	zassert_ok(radiant_sec_compat_set_devnum(TX_CH, TEST_DEVNUM + 7u));
	zassert_ok(radiant_sec_compat_set_key(TX_CH, new_root, 128,
					      TEST_DEVNUM));
	zassert_ok(radiant_sec_compat_set_key(RX_CH, new_root, 128,
					      TEST_DEVNUM));
	zassert_ok(radiant_sec_compat_configure(TX_CH,
						RADIANT_SEC_COMPAT_SW_TIER_I,
						TEST_N, TEST_T_S));
	zassert_ok(radiant_sec_compat_configure(RX_CH,
						RADIANT_SEC_COMPAT_SW_TIER_I,
						TEST_N, TEST_T_S));
	zassert_ok(radiant_sec_compat_set_epoch(TX_CH, 5u, T_ORIGIN, 0u,
						TEST_PERIOD));
	zassert_ok(radiant_sec_compat_set_epoch(RX_CH, 5u, T_ORIGIN, 0u,
						TEST_PERIOD));

	t = tier1_page(T_ORIGIN, 1u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t),
		      "the new root's first page went out under the old "
		      "on-air device number");
}

/* Review 2026-11-14 item 4: a K_id derivation that fails after the new root
 * imported must not leave a half-replaced context - the new root in, K_id
 * gone, and the old root's epoch gate and K_auth still live, still attesting.
 * A failed install leaves no root at all, so no context, as a failed import
 * does in radiant_sec_set_key(). */
ZTEST(sec_compat_stream, test_a_failed_id_derivation_leaves_no_half_replaced_context)
{
	uint8_t  air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t  body[RADIANT_SEC_COMPAT_BODY_BYTES];
	uint64_t t;
	uint32_t i;
	int      rc;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I, RADIANT_SEC_COMPAT_SW_TIER_I,
		   909u, 909u);
	t = tier1_page(T_ORIGIN, 1u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));

	kid_fault = RADIANT_SEC_ENOTSUP;
	rc = radiant_sec_compat_set_key(TX_CH, new_root, 128, TEST_DEVNUM);
	kid_fault = RADIANT_SEC_OK;
	zassert_equal(RADIANT_SEC_ENOTSUP, rc, "%d", rc);

	/* Nothing attests any more: not the old root's K_auth under its epoch
	 * gate, and not the new root, which never finished installing. */
	for (i = 0u; i < 16u; i++) {
		zassert_equal(0,
			      radiant_sec_compat_tx_attest(
				      TX_CH, T_ORIGIN + 2u * T_US +
						     (uint64_t)i * PERIOD_US,
				      body, sizeof(body)),
			      "a half-replaced context attested at slot %u", i);
	}
	zassert_equal(RADIANT_SEC_ENOKEY,
		      radiant_sec_compat_set_epoch(TX_CH, 3u, T_ORIGIN, 0u,
						   TEST_PERIOD));

	/* A fresh slot that fails the same way is given back, not left keyed
	 * without a K_id. */
	kid_fault = RADIANT_SEC_ENOTSUP;
	zassert_equal(RADIANT_SEC_ENOTSUP,
		      radiant_sec_compat_set_key(TX_CH, new_root, 128,
						 TEST_DEVNUM));
	kid_fault = RADIANT_SEC_OK;
	zassert_equal(RADIANT_SEC_ENOKEY,
		      radiant_sec_compat_set_epoch(TX_CH, 3u, T_ORIGIN, 0u,
						   TEST_PERIOD));

	/* And the install works once the derivation does. */
	zassert_ok(radiant_sec_compat_set_key(TX_CH, new_root, 128,
					      TEST_DEVNUM));
	zassert_ok(radiant_sec_compat_set_epoch(TX_CH, 3u, T_ORIGIN, 0u,
						TEST_PERIOD));
}

/* Review 2026-11-14 follow-up: the other half of the on-air rule. The same root
 * and base device number again is a no-op, so an on-air number the context was
 * moved to (a Tier 2 receiver's trial) survives the re-send - only a root that
 * is actually installed restarts it. */
ZTEST(sec_compat_stream, test_the_same_root_again_keeps_a_moved_on_air_device_number)
{
	uint8_t  air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t t;

	zassert_ok(radiant_sec_compat_set_key(TX_CH, compat_root, 128,
					      TEST_DEVNUM));
	zassert_ok(radiant_sec_compat_set_devnum(TX_CH, TEST_DEVNUM + 7u));
	zassert_ok(radiant_sec_compat_set_key(TX_CH, compat_root, 128,
					      TEST_DEVNUM));
	zassert_ok(radiant_sec_compat_set_key(RX_CH, compat_root, 128,
					      TEST_DEVNUM));
	zassert_ok(radiant_sec_compat_set_devnum(RX_CH, TEST_DEVNUM + 7u));
	zassert_ok(radiant_sec_compat_configure(TX_CH,
						RADIANT_SEC_COMPAT_SW_TIER_I,
						TEST_N, TEST_T_S));
	zassert_ok(radiant_sec_compat_configure(RX_CH,
						RADIANT_SEC_COMPAT_SW_TIER_I,
						TEST_N, TEST_T_S));
	zassert_ok(radiant_sec_compat_set_epoch(TX_CH, 5u, T_ORIGIN, 0u,
						TEST_PERIOD));
	zassert_ok(radiant_sec_compat_set_epoch(RX_CH, 5u, T_ORIGIN, 0u,
						TEST_PERIOD));

	t = tier1_page(T_ORIGIN, 1u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t),
		      "an idempotent re-send reset the moved on-air number");
}

/* Review 2026-11-17 item 5: a new root (or base device number) disarms the
 * epoch, and it must take the old identity's verdict and freshness with it.
 * Before, a pinned receiver rekeyed between pages still read VERIFIED off the
 * previous root's last page until the next set_epoch, and last_verdict kept
 * the old root's answer. The same root again is a no-op and keeps both. */
ZTEST(sec_compat_stream, test_a_new_root_drops_the_tier1_verdict_until_new_evidence)
{
	uint8_t  air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint64_t t;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I,
		   RADIANT_SEC_COMPAT_SW_TIER_I | RADIANT_SEC_COMPAT_SW_PIN,
		   909u, 909u);
	t = tier1_page(T_ORIGIN, 1u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, rx_time(t)));

	/* The same root again keeps the verdict. */
	zassert_ok(radiant_sec_compat_set_key(RX_CH, compat_root, 128,
					      TEST_DEVNUM));
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, rx_time(t)));
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_last_verdict(RX_CH));

	/* A new root does not: nothing has been proven under it yet. */
	zassert_ok(radiant_sec_compat_set_key(RX_CH, new_root, 128,
					      TEST_DEVNUM));
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, rx_time(t)),
		      "the old root's page still verifies the rekeyed stream");
	zassert_equal(RADIANT_SEC_VERDICT_CLEAR,
		      radiant_sec_compat_last_verdict(RX_CH));

	/* Rearmed: still nothing, and the old root's next page fails - as a
	 * foreign page, since the new root dropped the sender's claim and
	 * nothing under it has claimed it since. */
	zassert_ok(radiant_sec_compat_set_epoch(RX_CH, 909u, T_ORIGIN, 0u,
						TEST_PERIOD));
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, rx_time(t)));
	t = tier1_page(T_ORIGIN, 2u, 0u, air);
	zassert_equal(RADIANT_SEC_EFOREIGN, deliver(air, t));
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, rx_time(t)));

	/* A page under the new root is what verifies it. */
	zassert_ok(radiant_sec_compat_set_key(TX_CH, new_root, 128,
					      TEST_DEVNUM));
	zassert_ok(radiant_sec_compat_set_epoch(TX_CH, 909u, T_ORIGIN, 0u,
						TEST_PERIOD));
	t = tier1_page(T_ORIGIN, 3u, 0u, air);
	zassert_equal(RADIANT_SEC_OK, deliver(air, t));
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, rx_time(t)));
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_last_verdict(RX_CH));
}

/* ...and the Tier II-only half, whose verdict is its own last window. */
ZTEST(sec_compat_stream, test_a_new_root_drops_the_tier2_verdict_until_new_evidence)
{
	uint32_t i;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_II,
		   RADIANT_SEC_COMPAT_SW_TIER_II | RADIANT_SEC_COMPAT_SW_PIN,
		   61u, 61u);
	for (i = 0u; i < TEST_N; i++) {          /* window 0, tag at slot 7 */
		(void)slot_at(i, true);
	}
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, t_of(TEST_N)));

	/* The same root again keeps the verdict. */
	zassert_ok(radiant_sec_compat_set_key(RX_CH, compat_root, 128,
					      TEST_DEVNUM));
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, t_of(TEST_N)));
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_last_verdict(RX_CH));

	/* A new base device number is a new identity too. */
	zassert_ok(radiant_sec_compat_set_key(RX_CH, compat_root, 128,
					      TEST_DEVNUM + 1u));
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, t_of(TEST_N)),
		      "the old identity's window still verifies the rekeyed "
		      "stream");
	zassert_equal(RADIANT_SEC_VERDICT_CLEAR,
		      radiant_sec_compat_last_verdict(RX_CH));

	/* Back to the sender's devnum under a new root, rearmed: still
	 * nothing, and the old identity's next window fails. */
	zassert_ok(radiant_sec_compat_set_key(RX_CH, new_root, 128,
					      TEST_DEVNUM));
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, t_of(TEST_N)));
	zassert_ok(radiant_sec_compat_set_epoch(RX_CH, 61u, T_ORIGIN, 0u,
						TEST_PERIOD));
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, t_of(TEST_N)));
	for (i = TEST_N; i < 2u * TEST_N; i++) {
		(void)slot_at(i, true);
	}
	/* Foreign, not a forgery: the new root dropped the sender's claim. */
	zassert_equal(0u, verdicts(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II,
				   RADIANT_SEC_VERDICT_UNVERIFIED));
	{
		struct radiant_sec_compat_stats st;

		radiant_sec_compat_get_stats(RX_CH, &st);
		zassert_equal(1u, st.foreign, "%u", st.foreign);
		zassert_equal(0u, st.tier2_unverified, "%u", st.tier2_unverified);
	}
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, t_of(2u * TEST_N)));

	/* A window under the new root is what verifies it. */
	zassert_ok(radiant_sec_compat_set_key(TX_CH, new_root, 128,
					      TEST_DEVNUM));
	zassert_ok(radiant_sec_compat_set_epoch(TX_CH, 61u, T_ORIGIN, 0u,
						TEST_PERIOD));
	for (i = 2u * TEST_N; i < 3u * TEST_N; i++) {
		(void)slot_at(i, true);
	}
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(RX_CH, t_of(3u * TEST_N)));
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_last_verdict(RX_CH));
}

/* ═══ Another vendor's pages on the attestation numbers ══════════════════ */

/*
 * docs/radiant-security-compat.md section 11.8: the page numbers are not
 * RadiANT's alone (a Garmin HRM-Pro sends its own 0x71 and 0x72), so a page
 * that fails before the sender claimed compat is foreign - counted apart, no
 * verdict - and one that fails after the claim is a forgery, as it always was.
 * Bytes are the HRM-Pro's 0x72 as captured, and its 0x71's first four bytes
 * with a stand-in tail.
 */
ZTEST(sec_compat_stream, test_an_unclaimed_sender_fails_foreign_and_a_claimed_one_forged)
{
	static const uint8_t garmin71[RADIANT_SEC_COMPAT_MSG_BYTES] = {
		0x71, 0x01, 0x00, 0xff, 0x30, 0x9a, 0x10, 0x52,
	};
	static const uint8_t garmin72[RADIANT_SEC_COMPAT_MSG_BYTES] = {
		0x72, 0x01, 0x49, 0x20, 0xfb, 0x96, 0x0f, 0x52,
	};
	struct radiant_sec_compat_stats st;
	uint8_t                         hint[RADIANT_SEC_COMPAT_HINT_BYTES];
	uint8_t                         wrong[RADIANT_SEC_COMPAT_HINT_BYTES];

	setup_pair_unclaimed(BOTH_TIERS, BOTH_TIERS, 61u, 61u);

	zassert_equal(RADIANT_SEC_EFOREIGN, deliver_rx(garmin71, t_of(0u)));
	zassert_equal(RADIANT_SEC_EFOREIGN, deliver_rx(garmin72, t_of(1u)));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(2u, st.foreign, "%u", st.foreign);
	zassert_equal(0u, st.tier1_unverified + st.tier2_unverified);
	zassert_equal(0u, vlog_n, "%u verdicts reported", vlog_n);
	zassert_equal(RADIANT_SEC_VERDICT_CLEAR,
		      radiant_sec_compat_last_verdict(RX_CH));

	/* A hint that is not this key's at this epoch claims nothing. */
	zassert_equal(RADIANT_SEC_OK, radiant_sec_compat_hint(TX_CH, 61u, hint));
	memcpy(wrong, hint, sizeof(wrong));
	wrong[2] ^= 0x80u;
	zassert_equal(RADIANT_SEC_EBADMAC, radiant_sec_compat_rx_claim(RX_CH, wrong));
	zassert_equal(RADIANT_SEC_EFOREIGN, deliver_rx(garmin71, t_of(2u)));

	/* The sender's own hint claims, and the same bytes are now forgeries:
	 * counted, and reported through the hook. */
	zassert_equal(RADIANT_SEC_OK, radiant_sec_compat_rx_claim(RX_CH, hint));
	zassert_equal(RADIANT_SEC_EBADMAC, deliver_rx(garmin71, t_of(3u)));
	zassert_equal(RADIANT_SEC_EBADMAC, deliver_rx(garmin72, t_of(4u)));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(3u, st.foreign, "%u", st.foreign);
	zassert_equal(1u, st.tier1_unverified, "%u", st.tier1_unverified);
	zassert_equal(1u, st.tier2_unverified, "%u", st.tier2_unverified);
	zassert_equal(1u, verdicts(RADIANT_SEC_COMPAT_SUBTYPE_TIER_I,
				   RADIANT_SEC_VERDICT_UNVERIFIED));
	zassert_equal(1u, verdicts(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II,
				   RADIANT_SEC_VERDICT_UNVERIFIED));

	/* The claim is about the sender, so a new epoch keeps it... */
	zassert_equal(RADIANT_SEC_OK, radiant_sec_compat_adopt_epoch(RX_CH, 62u, 0u));
	zassert_equal(RADIANT_SEC_EBADMAC, deliver_rx(garmin71, t_of(5u)));

	/* ...and a new root drops it. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_key(RX_CH, new_root, 128, TEST_DEVNUM));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_configure(RX_CH, BOTH_TIERS, TEST_N, TEST_T_S));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_epoch(RX_CH, 61u, T_ORIGIN, 0u,
						   TEST_PERIOD));
	zassert_equal(RADIANT_SEC_EFOREIGN, deliver_rx(garmin71, t_of(6u)));
}

/* A genuine stream claims by verifying, with no beacon: the advertise = off
 * case, and the reason a page is tried at all before a claim. */
ZTEST(sec_compat_stream, test_a_verified_page_is_the_claim)
{
	struct radiant_sec_compat_stats st;
	uint8_t                         air[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint8_t                         bad[RADIANT_SEC_COMPAT_MSG_BYTES];
	uint32_t                        i;
	int                             rc = RADIANT_SEC_EINVAL;

	setup_pair_unclaimed(BOTH_TIERS, BOTH_TIERS, 63u, 63u);

	(void)slot_run(0u, true, -1, air, &rc);
	zassert_equal(RADIANT_SEC_COMPAT_SUBTYPE_TIER_I, sub_of(air));
	zassert_equal(RADIANT_SEC_OK, rc, "%d", rc);

	/* Window 0 with a flipped bit: judged as a forgery now. */
	for (i = 1u; i < TEST_N; i++) {
		(void)slot_run(i, true, (i == 3u) ? (4 * 8 + 2) : -1, bad, &rc);
	}
	zassert_equal(RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, sub_of(bad));
	zassert_equal(RADIANT_SEC_EBADMAC, rc, "%d", rc);
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.tier1_verified);
	zassert_equal(1u, st.tier2_unverified, "%u", st.tier2_unverified);
	zassert_equal(0u, st.foreign, "%u", st.foreign);
}

/* Arbitrary attestation pages of either tier, of any length, and arbitrary
 * claims, commands and announcements, in between the sensor's own: none is
 * verified, and the sensor's still are. */
ZTEST(sec_compat_stream, test_arbitrary_pages_are_never_verified)
{
	static uint8_t frame[RADIANT_SEC_COMPAT_MSG_BYTES];
	static uint8_t tag[RADIANT_SEC_COMPAT_ANNOUNCE_TAG_BYTES];
	struct radiant_sec_compat_stats st;
	uint32_t seed = 0xC0Au;

	setup_pair(RADIANT_SEC_COMPAT_SW_TIER_I | RADIANT_SEC_COMPAT_SW_TIER_II,
		   RADIANT_SEC_COMPAT_SW_TIER_I | RADIANT_SEC_COMPAT_SW_TIER_II, 7u, 7u);
	for (uint32_t i = 0u; i < 20000u; i++) {
		uint8_t len = (sweep_rnd(&seed) & 7u) != 0u
				      ? (uint8_t)sizeof(frame)
				      : (uint8_t)(sweep_rnd(&seed) % sizeof(frame));
		uint8_t *b = &frame[sizeof(frame) - len];
		uint64_t t = t_of(i) + sweep_rnd(&seed) % 100000u;

		sweep_at(i);
		(void)slot_run(i, true, -1, NULL, NULL);
		if ((i & 0x200u) == 0u) {
			continue;
		}
		sweep_bytes(&seed, frame, sizeof(frame));
		vlog_n = 0u;
		(void)radiant_sec_compat_rx(RX_CH, (uint8_t)(sweep_rnd(&seed) % 4u), b, len, t);
		for (uint32_t k = 0u; k < vlog_n && k < VLOG_MAX; k++) {
			zassert_not_equal(vlog[k].verdict, RADIANT_SEC_VERDICT_VERIFIED);
		}
		/* each refused for its tag, so for nothing before it */
		zassert_equal(radiant_sec_compat_rx_claim(RX_CH, frame), RADIANT_SEC_EBADMAC);
		zassert_equal(radiant_sec_compat_cmd_verify(RX_CH, t, frame,
							    RADIANT_SEC_COMPAT_CMD_BYTES,
							    &frame[RADIANT_SEC_COMPAT_CMD_BYTES]),
			      RADIANT_SEC_EBADMAC);
		sweep_bytes(&seed, tag, sizeof(tag));
		zassert_equal(radiant_sec_compat_announce_verify(RX_CH, t, frame, sizeof(frame),
								 tag),
			      RADIANT_SEC_EBADMAC);
	}
	sweep_end();
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_true(st.tier1_verified > 100u && st.tier1_unverified > 100u,
		     "tier I: %u and %u", st.tier1_verified, st.tier1_unverified);
	zassert_true(st.tier2_verified > 100u && st.tier2_unverified > 100u,
		     "tier II: %u and %u", st.tier2_verified, st.tier2_unverified);
}
