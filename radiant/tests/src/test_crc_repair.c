/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original clean-room work. The frame this file repairs over and
 * over is the one Spike A pulled off the air on real silicon
 * (docs/evidence/spike-a-results.md, archive/captures/radio/2026-08-09-nrf54l15-run*.log)
 * with its independently established CRC; the arithmetic tested is the
 * standard linearity of a CRC over GF(2). Nothing here derives from sdk-ant,
 * from libant.a, or from any ANT+ device profile document.
 *
 * The suite for radiant/src/radiant_crc_repair.c. The feature turns a
 * frame that failed its CRC into one that did not, so every bug in it
 * produces a frame that claims to be good and is not - there is no error
 * code for that and no way to see it from the host. So this suite is built
 * around two questions:
 *
 *   1. Does it repair EVERY single-bit error, exactly, back to the
 *      transmitted bytes? All 96 of them, not a sample.
 *   2. How often does it repair a MULTI-bit error into something wrong?
 *      That number is the whole safety argument and is quoted in
 *      RADIANT_CRC_REPAIR's help text, so it is measured here: every
 *      two-bit error is enumerated, the three-bit ones sampled.
 *
 * The measured answer to question 2 (found by this suite, not assumed by the
 * plan): NO two-bit error is ever repaired, because the polynomial's (x + 1)
 * factor makes syndrome popcount carry error parity - exposure is only
 * odd-weight errors of three bits and up. Both the help text and the module
 * header say so. Everything else here (refusing a search window, refusing to
 * run without a received CRC) keeps that answer confined to a population
 * where it is acceptable.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_crc_repair.h>
#include <radiant/radiant_frame.h>
#include "../fake_radio.h"

/* ---------------------------------------------------------------------------
 * Ground truth
 *
 * The same 15 bytes test_frame.c uses, split the way a tracked window sees
 * them: five address bytes the hardware matched and never handed over, ten body
 * bytes the DMA delivered. The CRC is the one measured on air, not one this
 * file computed.
 * ---------------------------------------------------------------------------
 */

static const uint8_t spike_addr[RADIANT_FRAME_ADDR_LEN_TRACKING] = {
	0xA6, 0xC5, 0x17, 0x3A, 0x0B,
};
static const uint8_t spike_body[] = {
	0x05, 0x0A, 0x10, 0xBD, 0xFF, 0x50, 0xDE, 0x11, 0x64, 0x00,
};
#define SPIKE_CRC 0x199Au

#define BODY_LEN  ((uint8_t)sizeof(spike_body))
#define BODY_BITS ((unsigned int)(BODY_LEN * 8u))
#define CRC_BITS  ((unsigned int)(RADIANT_FRAME_CRC_BYTES * 8u))

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	fake_radio_reset();
	/* Single-bit syndromes collide only if the polynomial or frame geometry changed. */
	zassert_true(radiant_crc_repair_init());
}

ZTEST_SUITE(radiant_crc_repair, NULL, NULL, before, NULL, NULL);

/* Flip bit `bit` of a body, counting from the LAST byte's least significant bit
 * - the same numbering radiant_crc_repair.c uses internally, so a test that
 * disagrees with it about which bit is which fails loudly rather than silently
 * testing a different bit. */
static void flip(uint8_t *body, unsigned int bit)
{
	body[BODY_LEN - 1u - (bit / 8u)] ^= (uint8_t)(1u << (bit % 8u));
}

/* ---------------------------------------------------------------------------
 * The frame this file assumes
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_crc_repair, test_the_undamaged_frame_has_the_measured_crc)
{
	uint16_t crc;

	/* If this fails, every other test in the file is repairing towards the
	 * wrong answer and would still pass. It goes first for that reason. */
	crc = radiant_crc16(RADIANT_CRC_INIT, spike_addr, sizeof(spike_addr));
	crc = radiant_crc16(crc, spike_body, BODY_LEN);
	zassert_equal(SPIKE_CRC, crc, "on-air 0x%04X, computed 0x%04X", SPIKE_CRC, crc);
}

/* ---------------------------------------------------------------------------
 * Every single-bit error, and only those
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_crc_repair, test_every_body_bit_is_repaired_to_the_original)
{
	unsigned int bit;

	for (bit = 0u; bit < BODY_BITS; bit++) {
		uint8_t body[sizeof(spike_body)];
		int rc;

		memcpy(body, spike_body, BODY_LEN);
		flip(body, bit);

		/*
		 * The CRC handed in is the one that was TRANSMITTED. That is
		 * what a bit flipped in flight does: the sender's CRC arrives
		 * intact and no longer matches the bytes underneath it.
		 * Recomputing it here instead would make the syndrome
		 * identically zero and the whole exercise circular.
		 */
		rc = radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
					sizeof(spike_addr), body, BODY_LEN,
					SPIKE_CRC);

		zassert_equal(RADIANT_CRC_REPAIR_BODY, rc, "bit %u rc=%d", bit, rc);
		zassert_mem_equal(body, spike_body, BODY_LEN, "bit %u", bit);
	}
}

ZTEST(radiant_crc_repair, test_every_crc_bit_is_recognised_and_the_body_untouched)
{
	unsigned int bit;

	for (bit = 0u; bit < CRC_BITS; bit++) {
		uint8_t body[sizeof(spike_body)];
		int rc;

		/* The damage is in the CRC field rather than the data, which is
		 * a case a receiver has no other way to tell from a corrupted
		 * payload - and getting it wrong would mean flipping a bit in a
		 * body that was already correct. */
		memcpy(body, spike_body, BODY_LEN);
		rc = radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
					sizeof(spike_addr), body, BODY_LEN,
					(uint32_t)(SPIKE_CRC ^ (1u << bit)));

		zassert_equal(RADIANT_CRC_REPAIR_IN_CRC, rc, "CRC bit %u rc=%d", bit, rc);
		zassert_mem_equal(body, spike_body, BODY_LEN, "CRC bit %u", bit);
	}
}

ZTEST(radiant_crc_repair, test_every_single_bit_error_has_its_own_syndrome)
{
	/*
	 * The bijection, demonstrated rather than asserted about the table.
	 *
	 * radiant_crc_repair_init() checks its own table for duplicates, and a
	 * test that only asked it whether it was happy would be testing the
	 * check against itself. This drives all 96 errors through the public
	 * entry point and requires each one to come back as its own kind of
	 * repair with the original bytes restored - which is the property the
	 * table exists to have, expressed in terms of what a caller sees.
	 *
	 * The two loops above already prove it for each class separately. What
	 * is left, and what this covers, is that no body bit is mistaken for a
	 * CRC bit or vice versa.
	 */
	unsigned int bit;
	unsigned int body_repairs = 0u;
	unsigned int crc_repairs = 0u;

	for (bit = 0u; bit < BODY_BITS; bit++) {
		uint8_t body[sizeof(spike_body)];

		memcpy(body, spike_body, BODY_LEN);
		flip(body, bit);
		if (radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
				       sizeof(spike_addr), body, BODY_LEN,
				       SPIKE_CRC) == RADIANT_CRC_REPAIR_BODY) {
			body_repairs++;
		}
	}
	for (bit = 0u; bit < CRC_BITS; bit++) {
		uint8_t body[sizeof(spike_body)];

		memcpy(body, spike_body, BODY_LEN);
		if (radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
				       sizeof(spike_addr), body, BODY_LEN,
				       (uint32_t)(SPIKE_CRC ^ (1u << bit))) ==
		    RADIANT_CRC_REPAIR_IN_CRC) {
			crc_repairs++;
		}
	}

	zassert_equal(BODY_BITS, body_repairs, NULL);
	zassert_equal(CRC_BITS, crc_repairs, NULL);
}

/* ---------------------------------------------------------------------------
 * Multi-bit errors: the number the Kconfig help promises
 * ---------------------------------------------------------------------------
 */

/* The CRC is linear and positions count from the end, so an address bit just
 * ahead of a 10-byte body is position 80: the table holds it, but the body
 * does not own it. The front-of-buffer bound is all that stops a write in
 * front of the caller's body (review 2026-10-31, E2-8). */
ZTEST(radiant_crc_repair, test_a_syndrome_that_names_an_address_bit_writes_nothing)
{
	struct {
		uint8_t before[24];
		uint8_t body[sizeof(spike_body)];
		uint8_t after[24];
	} g;
	uint8_t  sent_addr[RADIANT_FRAME_ADDR_LEN_TRACKING];
	uint16_t crc_sent;
	size_t   i;

	memset(&g, 0xA5, sizeof(g));
	memcpy(g.body, spike_body, sizeof(spike_body));
	memcpy(sent_addr, spike_addr, sizeof(sent_addr));
	sent_addr[sizeof(sent_addr) - 1u] ^= 0x01u;
	crc_sent = radiant_crc16(radiant_crc16(RADIANT_CRC_INIT, sent_addr,
					       sizeof(sent_addr)),
				 g.body, BODY_LEN);

	zassert_equal(RADIANT_CRC_REPAIR_ENONE,
		      radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
					 sizeof(spike_addr), g.body, BODY_LEN,
					 crc_sent), NULL);
	for (i = 0u; i < sizeof(g.before); i++) {
		zassert_equal(0xA5u, g.before[i]);
		zassert_equal(0xA5u, g.after[i]);
	}
	zassert_mem_equal(g.body, spike_body, BODY_LEN, NULL);
}

ZTEST(radiant_crc_repair, test_no_two_bit_error_is_ever_repaired)
{
	unsigned int a;
	unsigned int b;
	unsigned int pairs = 0u;

	/*
	 * EVERY two-bit error in the body - 80 choose 2, 3160 of them - and not
	 * one may be repaired. Not "rarely": never. This is a property of the
	 * polynomial, not luck: CRC-16/CCITT (x^16 + x^12 + x^5 + 1) evaluates
	 * to 0 at x=1 and is divisible by (x + 1), so a syndrome's popcount
	 * parity always matches the error's bit-weight parity - odd-weight and
	 * even-weight syndromes are disjoint sets, and a two-bit error can never
	 * land on a one-bit error's syndrome.
	 *
	 * EAGREE must not appear either: that would mean a frame the backend
	 * called a CRC failure computes to a matching CRC here, a configuration
	 * fault rather than a damaged frame.
	 */
	for (a = 0u; a < BODY_BITS; a++) {
		for (b = a + 1u; b < BODY_BITS; b++) {
			uint8_t body[sizeof(spike_body)];
			int rc;

			memcpy(body, spike_body, BODY_LEN);
			flip(body, a);
			flip(body, b);
			pairs++;

			rc = radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING,
						spike_addr, sizeof(spike_addr),
						body, BODY_LEN, SPIKE_CRC);

			zassert_equal(RADIANT_CRC_REPAIR_ENONE, rc, "bits %u,%u rc=%d", a, b, rc);
		}
	}

	zassert_equal(3160u, pairs);
}

ZTEST(radiant_crc_repair, test_the_syndrome_parity_rule_the_above_rests_on)
{
	unsigned int bit;

	/* The parity property stated directly, so a future polynomial change
	 * fails HERE with an explanation instead of three tests away as a
	 * drifted rate: every single-bit error's syndrome must have odd
	 * popcount, or the two-bit guarantee above quietly becomes probabilistic. */
	for (bit = 0u; bit < BODY_BITS; bit++) {
		uint8_t vector[sizeof(spike_body)];
		uint16_t syndrome;
		unsigned int popcount = 0u;
		unsigned int i;

		memset(vector, 0, sizeof(vector));
		vector[0] = (uint8_t)(1u << (bit % 8u));
		syndrome = radiant_crc16(0u, vector, (bit / 8u) + 1u);

		for (i = 0u; i < 16u; i++) {
			popcount += (unsigned int)((syndrome >> i) & 1u);
		}
		zassert_equal(1u, popcount & 1u, "bit %u, syndrome 0x%04X", bit, syndrome);
	}
}

ZTEST(radiant_crc_repair, test_three_bit_errors_collide_at_the_predicted_rate)
{
	unsigned int a;
	unsigned int b;
	unsigned int c;
	unsigned int triples = 0u;
	unsigned int false_repairs = 0u;
	unsigned int correct_repairs = 0u;

	/*
	 * The false-accept rate, measured rather than asserted: odd-weight
	 * errors CAN collide with a single-bit syndrome (both have odd
	 * popcount). Over body and CRC bits it is 1 in 138, the number
	 * RADIANT_CRC_REPAIR's help text gives; three wrong BODY bits, as here,
	 * come out near that.
	 *
	 * Subsampled with a fixed stride (80 choose 3 = 82160, too slow for
	 * this suite's console budget); fixed rather than random so the test
	 * cannot pass on some runs and fail on others.
	 */
	for (a = 0u; a < BODY_BITS; a++) {
		for (b = a + 1u; b < BODY_BITS; b++) {
			for (c = b + 1u; c < BODY_BITS; c++) {
				uint8_t body[sizeof(spike_body)];
				int rc;

				triples++;
				if ((triples % 8u) != 0u) {
					continue;
				}

				memcpy(body, spike_body, BODY_LEN);
				flip(body, a);
				flip(body, b);
				flip(body, c);

				rc = radiant_crc_repair(
					RADIANT_FRAME_CFG_TRACKING, spike_addr,
					sizeof(spike_addr), body, BODY_LEN,
					SPIKE_CRC);

				zassert_not_equal(RADIANT_CRC_REPAIR_EAGREE, rc);

				if (rc == RADIANT_CRC_REPAIR_BODY ||
				    rc == RADIANT_CRC_REPAIR_IN_CRC) {
					false_repairs++;
					if (memcmp(body, spike_body,
						   BODY_LEN) == 0) {
						correct_repairs++;
					}
				}
			}
		}
	}

	zassert_equal(0u, correct_repairs);

	/* A wide band on purpose: checks the ORDER of the claimed rate, not its
	 * distribution. Worse than 1 in 100 would mean the syndrome space is
	 * smaller than argued; zero would mean the repair path was never
	 * reached. */
	zassert_true(false_repairs > 0u, "%u samples", triples / 8u);
	zassert_true(false_repairs * 100u < (triples / 8u), "%u of %u",
		     false_repairs, triples / 8u);
}

ZTEST(radiant_crc_repair, test_a_wholly_corrupted_body_is_refused)
{
	uint8_t body[sizeof(spike_body)];
	unsigned int i;
	unsigned int refused = 0u;

	/* Not a burst error in the CRC's sense - just noise, which is what a
	 * demodulator that lost lock produces. Almost all of it must be
	 * refused; the handful that are not are the same 1-in-683 collision
	 * measured above. */
	for (i = 0u; i < 200u; i++) {
		unsigned int j;

		for (j = 0u; j < BODY_LEN; j++) {
			/* A cheap deterministic scramble. Deterministic
			 * matters: a random failure nobody can reproduce is
			 * worse than no test. */
			body[j] = (uint8_t)((i * 37u) + (j * 91u) + 17u);
		}
		if (radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
				       sizeof(spike_addr), body, BODY_LEN,
				       SPIKE_CRC) == RADIANT_CRC_REPAIR_ENONE) {
			refused++;
		}
	}

	zassert_true(refused >= 190u, "%u of 200", refused);
}

/* ---------------------------------------------------------------------------
 * The refusals that keep the false-accept rate where it was argued for
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_crc_repair, test_a_search_window_is_refused_by_the_module_itself)
{
	uint8_t body[sizeof(spike_body)];

	/*
	 * The test this feature's safety rests on. A search window's CRC
	 * failures are the 19-27 noise-triggered address matches per 15 s that
	 * radiant_search.c counts and discards - three matched bytes from
	 * nothing at all. Repairing one in 683 of those would manufacture a
	 * device number out of thermal noise. The refusal lives inside the
	 * module, not at the call site, so it cannot be forgotten by a future
	 * caller holding an rx_event with no idea which window produced it.
	 */
	memcpy(body, spike_body, BODY_LEN);
	flip(body, 3u);
	zassert_equal(RADIANT_CRC_REPAIR_EINVAL,
		      radiant_crc_repair(RADIANT_FRAME_CFG_SEARCH, spike_addr,
					 RADIANT_FRAME_ADDR_LEN_SEARCH, body,
					 BODY_LEN, SPIKE_CRC));

	/* And the body was not touched on the way to being refused. */
	flip(body, 3u);
	zassert_mem_equal(body, spike_body, BODY_LEN, NULL);
}

ZTEST(radiant_crc_repair, test_bad_arguments_are_refused_without_touching_anything)
{
	uint8_t body[sizeof(spike_body)];

	memcpy(body, spike_body, BODY_LEN);
	zassert_equal(RADIANT_CRC_REPAIR_EINVAL,
		      radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, NULL,
					 sizeof(spike_addr), body, BODY_LEN,
					 SPIKE_CRC), NULL);
	zassert_equal(RADIANT_CRC_REPAIR_EINVAL,
		      radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
					 sizeof(spike_addr), NULL, BODY_LEN,
					 SPIKE_CRC), NULL);
	zassert_equal(RADIANT_CRC_REPAIR_EINVAL,
		      radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
					 sizeof(spike_addr), body, 0u,
					 SPIKE_CRC), NULL);
	zassert_equal(RADIANT_CRC_REPAIR_EINVAL,
		      radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
					 sizeof(spike_addr), body,
					 RADIANT_FRAME_BODY_MAX + 1u,
					 SPIKE_CRC), NULL);
	zassert_mem_equal(body, spike_body, BODY_LEN, NULL);
}

ZTEST(radiant_crc_repair, test_a_frame_whose_crc_actually_matches_is_named_separately)
{
	uint8_t body[sizeof(spike_body)];

	/*
	 * The backend said CRC_FAIL and the software CRC over the same bytes
	 * says otherwise. That is a different polynomial or a different
	 * coverage - a configuration fault - and reporting it as "no single bit
	 * explains this" would send whoever reads the counter looking for a
	 * marginal link instead of a misconfigured CRC engine.
	 */
	memcpy(body, spike_body, BODY_LEN);
	zassert_equal(RADIANT_CRC_REPAIR_EAGREE,
		      radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
					 sizeof(spike_addr), body, BODY_LEN,
					 SPIKE_CRC), NULL);
	zassert_mem_equal(body, spike_body, BODY_LEN, NULL);
}

ZTEST(radiant_crc_repair, test_init_is_idempotent)
{
	zassert_true(radiant_crc_repair_init(), NULL);
	zassert_true(radiant_crc_repair_init(), NULL);
	zassert_true(radiant_crc_repair_ready(), NULL);
}

ZTEST(radiant_crc_repair, test_the_table_has_no_duplicates_for_either_geometry)
{
	uint16_t syndromes[RADIANT_CRC_REPAIR_ENTRIES];
	size_t n = 0u;
	size_t i;
	size_t j;

	/*
	 * The bijection over the WHOLE table, both frame geometries at once,
	 * rebuilt independently of the module's own self-check (which is only
	 * the code agreeing with itself): recomputes every syndrome from
	 * radiant_crc16() directly and compares pairwise. Both geometries
	 * together because the table is sized for RADIANT_FRAME_BODY_MAX, and
	 * both frames' body lengths are suffixes of that range - a bijection
	 * over the whole range is one for both.
	 */
	zassert_true(RADIANT_FRAME_HDR_LEN_TRACKING + RADIANT_FRAME_PAYLOAD_STD
			     <= RADIANT_FRAME_BODY_MAX);
	zassert_true(RADIANT_FRAME_HDR_LEN_SEARCH + RADIANT_FRAME_PAYLOAD_STD
			     <= RADIANT_FRAME_BODY_MAX);

	for (i = 0u; i < (size_t)RADIANT_FRAME_BODY_MAX * 8u; i++) {
		uint8_t vector[RADIANT_FRAME_BODY_MAX];

		memset(vector, 0, sizeof(vector));
		vector[0] = (uint8_t)(1u << (i % 8u));
		syndromes[n] = radiant_crc16(0u, vector, (i / 8u) + 1u);
		zassert_not_equal(0u, syndromes[n], "bit %u", i);
		n++;
	}
	for (i = 0u; i < (size_t)RADIANT_FRAME_CRC_BYTES * 8u; i++) {
		syndromes[n] = (uint16_t)(1u << i);
		n++;
	}
	zassert_equal(RADIANT_CRC_REPAIR_ENTRIES, n, NULL);

	for (i = 0u; i < n; i++) {
		for (j = i + 1u; j < n; j++) {
			zassert_not_equal(syndromes[i], syndromes[j], "entries %u, %u", i, j);
		}
	}
}

ZTEST(radiant_crc_repair, test_an_absent_received_crc_cannot_produce_a_repair)
{
	uint8_t body[sizeof(spike_body)];
	int rc;

	/*
	 * Defence in depth for the caps.has_rx_crc gate, which lives in
	 * radiant_api.c - this module has no capability knowledge of its own.
	 * If that gate is ever bypassed, a backend without the capability
	 * leaves crc_rx at zero; the answer here must be a refusal, not a
	 * confident wrong repair of an otherwise-correct frame.
	 */
	memcpy(body, spike_body, BODY_LEN);
	rc = radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, spike_addr,
				sizeof(spike_addr), body, BODY_LEN, 0u);

	zassert_equal(RADIANT_CRC_REPAIR_ENONE, rc, "rc=%d", rc);
	zassert_mem_equal(body, spike_body, BODY_LEN);
}

/* ---------------------------------------------------------------------------
 * What the HAL hands over, and what it refuses to
 * ---------------------------------------------------------------------------
 */

static uint32_t n_rx;
static bool     last_has_crc_rx;
static uint32_t last_crc_rx;

static void repair_rx_cb(const struct radiant_rx_event *evt, void *user)
{
	ARG_UNUSED(user);

	/* CRC_FAIL only - load-bearing, not tidy: the window's terminal TIMEOUT
	 * arrives through this same callback with has_crc_rx legitimately
	 * false, and would overwrite the frame's answer if not filtered out. */
	if (evt->status != RADIANT_RADIO_STATUS_CRC_FAIL) {
		return;
	}
	n_rx++;
	last_has_crc_rx = evt->has_crc_rx;
	last_crc_rx = evt->crc_rx;
}

static void repair_tx_cb(const struct radiant_tx_event *evt, void *user)
{
	ARG_UNUSED(evt);
	ARG_UNUSED(user);
}

static const struct radiant_radio_cbs repair_cbs = { repair_rx_cb, repair_tx_cb };

/* Arm a tracked window that asks for CRC failures, put one damaged frame in it,
 * and return what the event carried. */
static void run_one_crc_fail(bool crc_rx_set)
{
	struct radiant_rx_filter filter;
	struct radiant_rx_req    req;
	struct fake_radio_air    air;
	uint32_t             op = 0u;
	radiant_time_t           t0;

	n_rx = 0u;
	last_has_crc_rx = false;
	last_crc_rx = 0u;

	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_init(&repair_cbs, NULL),
		      NULL);
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_enable(), NULL);
	t0 = radiant_radio_now();

	memset(&filter, 0, sizeof(filter));
	memcpy(filter.addr, spike_addr, sizeof(spike_addr));
	filter.addr_len = RADIANT_FRAME_ADDR_LEN_TRACKING;

	memset(&req, 0, sizeof(req));
	req.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	req.rf_index = RADIANT_RF_INDEX_ANT_PLUS;
	req.filters = &filter;
	req.n_filters = 1u;
	req.t_open = t0 + 1000u;
	req.t_close = t0 + 500000u;
	req.flags = RADIANT_RX_REPORT_CRC_FAIL;
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_rx(&req, &op), NULL);

	/* The whole on-air frame - address THEN body - because that is what the
	 * mock matches its filters against and then splits at fmt->addr_len. A
	 * body on its own matches nothing and is delivered nowhere. */
	fake_radio_air_init(&air);
	air.t_sync = t0 + 2000u;
	memcpy(air.bytes, spike_addr, sizeof(spike_addr));
	memcpy(air.bytes + sizeof(spike_addr), spike_body, BODY_LEN);
	/* One flipped bit, in the body, as the air does it. */
	air.bytes[sizeof(spike_addr)] ^= 0x01u;
	air.len = (uint8_t)(sizeof(spike_addr) + BODY_LEN);
	air.crc_bad = true;
	air.crc_rx_set = crc_rx_set;
	air.crc_rx = SPIKE_CRC;
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_add(&air), NULL);

	fake_radio_advance_to(t0 + 600000u);
	zassert_true(n_rx >= 1u);
	zassert_equal(0u, fake_radio_viol_count(), "%s",
		      fake_radio_viol_name(fake_radio_viol(0)->code));
}

ZTEST(radiant_crc_repair, test_a_backend_with_the_capability_hands_over_the_crc)
{
	fake_radio_caps_preset_nrf();
	run_one_crc_fail(true);

	zassert_true(last_has_crc_rx);
	zassert_equal(SPIKE_CRC, last_crc_rx, NULL);
}

ZTEST(radiant_crc_repair, test_a_backend_without_the_capability_hands_over_nothing)
{
	/*
	 * The gate that makes the repair path inert rather than wrong on a
	 * backend that reports only a pass/fail bit. Without it the core would
	 * form a syndrome against a zero and "repair" whichever bit that
	 * happened to name - on every CRC failure, on a window that had no
	 * information in it at all.
	 */
	fake_radio_caps_preset_rail();
	zassert_false(radiant_radio_caps_get()->has_rx_crc);

	run_one_crc_fail(true);

	zassert_false(last_has_crc_rx);
	zassert_equal(0u, last_crc_rx, NULL);
}

ZTEST(radiant_crc_repair, test_an_event_that_carries_no_crc_says_so)
{
	/* The capability is there, but this particular frame was not given a
	 * CRC to report. has_crc_rx is per event and not per backend, and a
	 * core that read crc_rx without checking it would get a zero syndrome
	 * and a confident wrong answer. */
	fake_radio_caps_preset_nrf();
	run_one_crc_fail(false);

	zassert_false(last_has_crc_rx, NULL);
	zassert_equal(0u, last_crc_rx, NULL);
}

/* ---------------------------------------------------------------------------
 * The payload history (radiant_crc_repair_agrees())
 * ---------------------------------------------------------------------------
 */

#define STILL RADIANT_CRC_REPAIR_STILL_FRAMES

static struct radiant_crc_repair_history hist;

static void note(uint8_t ch, const uint8_t *p)
{
	radiant_crc_repair_note(&hist, ch, p, 8u);
}

static bool agrees(uint8_t ch, const uint8_t *p)
{
	return radiant_crc_repair_agrees(&hist, ch, p, 8u);
}

/* Frame `n` of a heart-rate strap: page 0 with its toggle, a beat a frame. */
static void hr_page0(unsigned int n, uint8_t *p)
{
	static const uint8_t still[4] = { 0x00u, 0xFFu, 0xFFu, 0xFFu };
	uint16_t t = (uint16_t)(n * 853u);

	memcpy(p, still, 4u);
	p[0] = ((n / 4u) & 1u) ? 0x80u : 0x00u;
	p[4] = (uint8_t)t;
	p[5] = (uint8_t)(t >> 8);
	p[6] = (uint8_t)n;
	p[7] = (uint8_t)(70u + (n & 1u));
}

/* The two wrong frames the study recorded: heard with three wrong bits each,
 * and sent. Type, transmission type, control, d0..d7, CRC; device 12345. */
ZTEST(radiant_crc_repair, test_the_two_recorded_wrong_repairs_are_refused)
{
	static const uint8_t heard[2][13] = {
		{ 0x78, 0x05, 0x0A, 0x00, 0xBB, 0xF7, 0xFF, 0x00, 0x3E, 0x9F, 0x78, 0x31, 0xC5 },
		{ 0x78, 0x05, 0x0A, 0x00, 0xFD, 0xDF, 0xFD, 0x91, 0x77, 0x45, 0x78, 0xF8, 0x3E },
	};
	static const uint8_t sent[2][8] = {
		{ 0x00, 0xFF, 0xFF, 0xFF, 0x00, 0x3E, 0x9F, 0x78 },
		{ 0x00, 0xFF, 0xFF, 0xFF, 0x91, 0x77, 0x45, 0x78 },
	};
	static const uint8_t addr[5] = { 0xA6, 0xC5, 0x39, 0x30, 0x78 };
	unsigned int i;
	unsigned int n;

	for (i = 0u; i < 2u; i++) {
		uint8_t body[10];
		uint8_t p[8];

		memset(&hist, 0, sizeof(hist));
		for (n = 0u; n < STILL; n++) {
			memcpy(p, sent[i], 8u);
			p[5] = (uint8_t)(p[5] - 2u * (STILL - n)); /* beat time */
			p[6] = (uint8_t)(p[6] - (STILL - n));      /* beat count */
			note(0u, p);
		}
		memcpy(body, &heard[i][1], sizeof(body));
		zassert_equal(RADIANT_CRC_REPAIR_BODY,
			      radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, addr, 5u,
						 body, 10u,
						 ((uint32_t)heard[i][11] << 8) | heard[i][12]),
			      "setup: frame %u no longer looks like one bit", i);
		zassert_true(memcmp(&body[2], sent[i], 8u) != 0);
		zassert_false(agrees(0u, &body[2]), "frame %u", i);
		zassert_true(agrees(0u, sent[i]), "frame %u as sent", i);
	}
}

ZTEST(radiant_crc_repair, test_one_flipped_still_bit_is_refused_and_moving_data_kept)
{
	uint8_t p[8];
	unsigned int n;
	unsigned int bit;

	memset(&hist, 0, sizeof(hist));
	for (n = 0u; n < 40u; n++) {
		hr_page0(n, p);
		note(3u, p);
	}
	hr_page0(n, p);
	zassert_true(agrees(3u, p), "the next frame, as sent");
	/* Bytes 0-3 hold still; byte 0's top bit is a toggle and is not judged. */
	for (bit = 1u; bit < 32u; bit++) {
		p[bit / 8u] ^= (uint8_t)(0x80u >> (bit % 8u));
		zassert_false(agrees(3u, p), "bit %u", bit);
		p[bit / 8u] ^= (uint8_t)(0x80u >> (bit % 8u));
	}
	zassert_false(agrees(2u, p), "another channel's history was used");
}

/* A new page or a new channel is trusted only for the payload it last sent,
 * until STILL frames have shown what stands still. */
ZTEST(radiant_crc_repair, test_too_little_history_is_refused)
{
	uint8_t p[8];
	uint8_t next[8];
	unsigned int n;

	memset(&hist, 0, sizeof(hist));
	hr_page0(0u, p);
	zassert_false(agrees(0u, p), "nothing heard yet");
	for (n = 0u; n < STILL + 2u; n++) {
		hr_page0(n, p);
		zassert_equal(n >= STILL, agrees(0u, p), "frame %u", n);
		note(0u, p);
		zassert_true(agrees(0u, p), "the same payload again, frame %u", n);
	}
	hr_page0(n, next);
	next[0] = 0x02u;
	zassert_false(agrees(0u, next), "a page never heard");
	zassert_false(radiant_crc_repair_agrees(&hist, 0u, p, 7u));
	zassert_false(radiant_crc_repair_agrees(NULL, 0u, p, 8u));
	zassert_false(radiant_crc_repair_agrees(&hist, 0u, NULL, 8u));
}

/* Pages that alternate every frame, with nothing in common: each is compared
 * with itself. A trainer's 0x19 and 0x10, and page 0x50 once a round. */
ZTEST(radiant_crc_repair, test_rotating_pages_keep_their_repairs)
{
	uint8_t a[8] = { 0x19, 0x00, 0xFF, 0x00, 0x00, 0x72, 0x00, 0x30 };
	uint8_t b[8] = { 0x10, 0x19, 0x00, 0x00, 0x00, 0x1B, 0xFF, 0x3C };
	uint8_t c[8] = { 0x50, 0xFF, 0xFF, 0x01, 0x59, 0x00, 0x7F, 0x0C };
	unsigned int n;

	memset(&hist, 0, sizeof(hist));
	for (n = 0u; n < 200u; n++) {
		a[1] = (uint8_t)n;
		a[3] = (uint8_t)(n * 37u);
		a[4] = (uint8_t)((n * 37u) >> 8);
		b[2] = (uint8_t)(n * 5u);
		b[3] = (uint8_t)(n * 3u);
		b[4] = (uint8_t)(n * 71u);
		zassert_equal(n >= STILL, agrees(0u, a), "0x19, round %u", n);
		zassert_equal(n >= STILL, agrees(0u, b), "0x10, round %u", n);
		note(0u, a);
		note(0u, b);
		if ((n % 32u) == 31u) {
			zassert_equal(n > 32u, agrees(0u, c), "0x50, round %u", n);
			note(0u, c);
		}
	}
	/* One page's bytes under the other's number. */
	b[0] = 0x19u;
	zassert_false(agrees(0u, b));
}

/* Nothing holds still, so nothing is vouched for: random data, and random data
 * behind a page number. */
ZTEST(radiant_crc_repair, test_encrypted_payloads_are_refused)
{
	uint32_t rng = 20261225u;
	uint8_t p[8];
	unsigned int clear;
	unsigned int n;
	unsigned int i;

	for (clear = 0u; clear < 2u; clear++) {
		memset(&hist, 0, sizeof(hist));
		for (n = 0u; n < 2000u; n++) {
			for (i = 0u; i < 8u; i++) {
				rng = rng * 1664525u + 1013904223u;
				p[i] = (uint8_t)(rng >> 24);
			}
			if (clear != 0u) {
				p[0] = 0x16u;
			}
			zassert_false(agrees(0u, p), "frame %u", n);
			note(0u, p);
		}
	}
}

ZTEST(radiant_crc_repair, test_forgetting_a_channel_leaves_the_others)
{
	uint8_t p[8];
	unsigned int n;

	memset(&hist, 0, sizeof(hist));
	for (n = 0u; n < 20u; n++) {
		hr_page0(n, p);
		note(0u, p);
		note(31u, p);
	}
	radiant_crc_repair_forget(&hist, 0u);
	radiant_crc_repair_forget(NULL, 0u);
	zassert_false(agrees(0u, p));
	zassert_true(agrees(31u, p));
	/* And starts from nothing, not from what the entry held. */
	hr_page0(20u, p);
	note(0u, p);
	hr_page0(21u, p);
	zassert_false(agrees(0u, p));
	zassert_true(agrees(31u, p));
}

/* A channel whose byte 0 is random takes its share of the table and no more:
 * the pages of others stay, across a wrap of the table's clock too. */
ZTEST(radiant_crc_repair, test_a_random_channel_does_not_push_out_the_others)
{
	uint8_t p[8];
	uint8_t junk[8] = { 0u };
	unsigned int n;
	unsigned int i;
	unsigned int mine = 0u;

	memset(&hist, 0, sizeof(hist));
	hist.clock = 65000u;
	for (n = 0u; n < 400u; n++) {
		hr_page0(n, p);
		if (n >= STILL) {
			zassert_true(agrees(1u, p), "frame %u", n);
		}
		note(1u, p);
		for (i = 0u; i < 5u; i++) {
			junk[0] = (uint8_t)(n * 5u + i);
			note(0u, junk);
		}
	}
	for (i = 0u; i < RADIANT_CRC_REPAIR_PAGES; i++) {
		mine += (hist.page[i].owner == 1u) ? 1u : 0u;
	}
	zassert_equal(RADIANT_CRC_REPAIR_CHAN_PAGES, mine);
}

/* More pages than the table holds: the oldest gives way, nothing breaks. */
ZTEST(radiant_crc_repair, test_a_full_table_gives_up_the_oldest_page)
{
	uint8_t p[8] = { 0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u };
	uint8_t ch;

	memset(&hist, 0, sizeof(hist));
	for (ch = 0u; ch < 32u; ch++) {
		note(ch, p);
	}
	zassert_true(agrees(0u, p));
	note(0u, p);          /* now channel 1's is the oldest */
	p[0] = 1u;
	note(0u, p);
	p[0] = 0u;
	zassert_true(agrees(0u, p));
	zassert_false(agrees(1u, p));
	zassert_true(agrees(2u, p));
}
