/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_profile_compat.c - compat-C5's gate: the emitted stream is byte-exact
 * ANT+ apart from two added page numbers.
 *
 * The claim is not "the encoders round-trip" but that a RadiANT heart-rate
 * strap and power meter put a stock ANT+ stream on the air, with pages 0x70,
 * 0x71 and 0x72 added and nothing else changed. Checkable here: the cadence
 * and structure (page 80 at message 119, page 81 at 120 of every 121; the
 * toggle stepping every four transmitted messages including inserted ones;
 * one alternating beacon frame per cycle; no page number outside the
 * profile's set plus 0x70-0x72; a node with no compat layer emitting plain
 * ANT+; attestation pages verifying at a keyholder). Not checkable here:
 * whether the bytes of a heart-rate page match what a real receiver expects
 * - a C test against constants from the same author proves consistency, not
 * correctness.
 *
 * So this suite also prints the whole stream as .antcap lines (the format
 * tools/ant_pages.py's write_capture()/read_capture() define), and
 * tools/test_compat_capture.py decodes those bytes with Python encoders
 * written independently (compat-C3) and re-encodes them: byte-for-byte
 * equality between the two implementations is the gate. The capture is
 * committed to tools/vectors/ as a cross-platform regression test.
 *
 * The "@@ <name> " prefix on those lines is not part of the format - it lets
 * the capture be lifted out of ztest's console traffic with one PowerShell
 * line; the format's own header is written by the Python side.
 */

#include <zephyr/ztest.h>
#include <zephyr/sys/printk.h>
#include <string.h>

#include <radiant/radiant_sec_compat.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_compat.h>
#include <radiant/radiant_profile_hr.h>
#include <radiant/radiant_profile_power.h>
#include <radiant/radiant_profile_sched.h>
#include "rx_sweep.h"

#define TX_CH 0u
#define RX_CH 1u

/*
 * The key, epoch and device number are pinned here and in
 * tools/test_compat_capture.py, since the Python side must derive the same
 * K_auth to check the tags in the committed capture. The root is
 * tools/ant_sim.py's DEFAULT_COMPAT_ROOT (bytes 0x00..0x0F), so a capture
 * from this suite and one from the simulator are under one key.
 */
static const uint8_t compat_root[16] = {
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
	0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
};

#define TEST_EPOCH  7u
#define TEST_DEVNUM 0x2C41u
#define TEST_T_S    RADIANT_SEC_COMPAT_T_DEFAULT_S
#define TEST_N      RADIANT_SEC_COMPAT_N_DEFAULT

/*
 * The default configuration: Tier I on, Tier II off - one of the two page
 * numbers is on the air here, which is what "on/off by default" means in a
 * capture.
 *
 * The receiver pins: an unpinned receiver reads a stream with no attestation
 * as CLEAR, so asserting VERIFIED without pinning would just assert the
 * default answer. Pinning is downgrade protection - strip the attestation
 * off the air and a pinned receiver says UNVERIFIED where a naive one falls
 * back to clear and calls it normal.
 */
#define TX_SWITCHES RADIANT_SEC_COMPAT_SW_TIER_I
#define RX_SWITCHES ((uint8_t)(RADIANT_SEC_COMPAT_SW_TIER_I | \
			       RADIANT_SEC_COMPAT_SW_PIN))

/* Three cycles: enough for four Tier I intervals at the 20 s default and two
 * full passes of the beacon's two-frame set. */
#define CYCLES 3u
#define SLOTS  (CYCLES * RADIANT_PROFILE_TLM_CYCLE)

/* An origin above 2^32 microseconds: a test anchored at zero would pass an
 * implementation that truncated every instant to 32 bits (see
 * test_sec_compat_attest.c). */
#define T_ORIGIN ((uint64_t)0x100000000ull + 4321u)

#define US_PER_S 1000000u

static uint64_t period_us(uint16_t counts)
{
	return ((uint64_t)counts * US_PER_S) / 32768u;
}

/* ── What a slot produced ───────────────────────────────────────────────── */

struct slot_log {
	uint8_t                body[8];
	enum radiant_profile_slot_kind kind;
};

static struct slot_log log_buf[SLOTS];
static uint32_t        log_n;

static void log_reset(void)
{
	log_n = 0u;
	memset(log_buf, 0, sizeof(log_buf));
}

static void log_put(const uint8_t *body, enum radiant_profile_slot_kind kind)
{
	if (log_n < SLOTS) {
		memcpy(log_buf[log_n].body, body, 8);
		log_buf[log_n].kind = kind;
	}
	log_n++;
}

/*
 * One .antcap line per transmitted message, with a marker so it can be
 * lifted out of the console. The time column is two integers rather than a
 * float: Zephyr's printk has no floating point unless
 * CONFIG_CBPRINTF_FP_SUPPORT is on, and six digits of microseconds is what
 * ant_pages.format_capture_line() emits anyway.
 */
static void dump_capture(const char *name, uint8_t device_type,
			 uint16_t devnum, uint64_t period)
{
	uint32_t i;

	for (i = 0u; i < log_n && i < SLOTS; i++) {
		uint64_t       t = (uint64_t)i * period;
		const uint8_t *b = log_buf[i].body;

		printk("@@ %s %u.%06u %02X %04X "
		       "%02x%02x%02x%02x%02x%02x%02x%02x\n",
		       name, (uint32_t)(t / US_PER_S), (uint32_t)(t % US_PER_S),
		       device_type, devnum,
		       b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
	}
}

/* The subtype a receiver reads out of byte [0]. On heart rate the toggle bit
 * has to come off first, which is the whole reason ant_pages.decode() takes a
 * device type that looks redundant. */
static uint8_t sub_of(const uint8_t *body)
{
	uint8_t page = (uint8_t)(body[0] & RADIANT_PROFILE_COMPAT_PAGE_MASK);

	if (page != RADIANT_PROFILE_COMPAT_PAGE_ATTEST_I &&
	    page != RADIANT_PROFILE_COMPAT_PAGE_ATTEST_II) {
		return 0u;
	}
	return (uint8_t)(page & 0x0Fu);
}

static uint32_t count_page(uint8_t page)
{
	uint32_t i, n = 0u;

	for (i = 0u; i < log_n && i < SLOTS; i++) {
		if ((log_buf[i].body[0] & RADIANT_PROFILE_COMPAT_PAGE_MASK) == page) {
			n++;
		}
	}
	return n;
}

/* ── Bringing a pair of channels up ─────────────────────────────────────── */

static void keys_up(uint8_t tx_sw, uint8_t rx_sw, uint16_t period_counts)
{
	radiant_sec_compat_reset();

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
		      radiant_sec_compat_set_epoch(TX_CH, TEST_EPOCH, T_ORIGIN,
						   0u, period_counts));
	zassert_equal(RADIANT_SEC_OK,
		      radiant_sec_compat_set_epoch(RX_CH, TEST_EPOCH, T_ORIGIN,
						   0u, period_counts));
}

static void compat_up(struct radiant_profile_compat *pc)
{
	struct radiant_profile_compat_cfg cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.ch = TX_CH;
	cfg.epoch = TEST_EPOCH;
	cfg.advertise = true;
	cfg.attest_available = true;
	cfg.policy = RADIANT_PROFILE_COMPAT_POLICY_NEVER;
	cfg.window = TEST_N;
	cfg.mode = RADIANT_PROFILE_COMPAT_MODE_FIXED;

	zassert_equal(0, radiant_profile_compat_init(pc, &cfg));
}

/* ── The two sensors ────────────────────────────────────────────────────── */

static void hr_cfg_fill(struct radiant_profile_hr_cfg *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->id.hw_revision = 1u;
	cfg->id.manufacturer_id = 0x00FFu;
	cfg->id.model_number = 0x0001u;
	cfg->id.sw_revision_main = 1u;
	cfg->id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	/* The page 81 privacy rule, as the default a strap should ship with:
	 * a 32-bit globally unique serial in the clear defeats identity tiers 1
	 * and 2 outright, whatever else the node does. */
	cfg->id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg->manufacturer_id_8 = 0xFFu;
	cfg->serial_upper16 = 0x4553u;
	cfg->model_number_8 = 1u;
	cfg->hw_version = 1u;
	cfg->sw_version = 1u;
}

static void power_cfg_fill(struct radiant_profile_power_cfg *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->id.hw_revision = 1u;
	cfg->id.manufacturer_id = 0x00FFu;
	cfg->id.model_number = 0x0001u;
	cfg->id.sw_revision_main = 1u;
	cfg->id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg->id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg->pages[0] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
	cfg->n_pages = 1u;
}

/*
 * Run a heart-rate strap for `slots` messages, beating at a fixed 60 bpm so the
 * stream is reproducible: a capture whose values came from a random walk cannot
 * be committed and diffed.
 */
static void run_hr(struct radiant_profile_hr *hr, struct radiant_profile_compat *pc,
		   uint32_t slots)
{
	uint64_t period = period_us(RADIANT_PROFILE_HR_PERIOD);
	uint32_t i;

	log_reset();
	radiant_profile_hr_set_computed(hr, 60u);

	for (i = 0u; i < slots; i++) {
		uint8_t                body[8];
		uint64_t               now = T_ORIGIN + (uint64_t)i * period;
		enum radiant_profile_slot_kind kind;

		/* One beat a second: 1024 counts of the profile's 1/1024 s
		 * event time, and at ~4.06 Hz that is one beat every four
		 * messages. */
		if ((i % 4u) == 0u) {
			radiant_profile_hr_beat(hr, (uint16_t)((i / 4u) * 1024u));
		}
		radiant_profile_hr_set_operating_time(hr, i / 4u);

		kind = radiant_profile_hr_next(hr, now, body);
		zassert_not_equal(RADIANT_PROFILE_SLOT_IDLE, kind, "slot %u", i);
		log_put(body, kind);

		if (pc != NULL) {
			zassert_equal(RADIANT_SEC_OK,
				      radiant_sec_compat_rx(RX_CH, sub_of(body),
							    body, 8u, now));
		}
	}
}

/* The device's one energy accumulator, fed one 8182/32768 s update of 200 W
 * per slot; page 0x10 copies its legacy pair. */
static struct radiant_profile_energy power_energy;

static void run_power(struct radiant_profile_power *pw, struct radiant_profile_compat *pc,
		      uint32_t slots)
{
	uint64_t period = period_us(RADIANT_PROFILE_POWER_PERIOD);
	uint32_t i;

	log_reset();

	for (i = 0u; i < slots; i++) {
		uint8_t                body[8];
		uint64_t               now = T_ORIGIN + (uint64_t)i * period;
		enum radiant_profile_slot_kind kind;
		struct radiant_profile_energy_update u = {
			.end = power_energy.last_end + RADIANT_PROFILE_POWER_PERIOD,
			.dt = RADIANT_PROFILE_POWER_PERIOD,
			.power_w = 200u,
		};

		zassert_ok(radiant_profile_energy_update(&power_energy, &u));
		radiant_profile_power_event(pw, &power_energy, 80u);

		kind = radiant_profile_power_next(pw, now, body);
		zassert_not_equal(RADIANT_PROFILE_SLOT_IDLE, kind, "slot %u", i);
		log_put(body, kind);

		if (pc != NULL) {
			zassert_equal(RADIANT_SEC_OK,
				      radiant_sec_compat_rx(RX_CH, sub_of(body),
							    body, 8u, now));
		}
	}
}

static void compat_before_each(void *f)
{
	ARG_UNUSED(f);
	radiant_sec_compat_reset();
	log_reset();
	radiant_profile_energy_init(&power_energy);
}

ZTEST_SUITE(radiant_profile_compat, NULL, NULL, compat_before_each, NULL, NULL);

/* ═══ The cadence is the cadence, with the compat pages in it ════════════ */

ZTEST(radiant_profile_compat, test_hr_keeps_the_119_120_121_interleave)
{
	struct radiant_profile_hr     hr;
	struct radiant_profile_hr_cfg cfg;
	struct radiant_profile_compat pc;
	uint32_t              i;

	keys_up(TX_SWITCHES, RX_SWITCHES,
		RADIANT_PROFILE_HR_PERIOD);
	hr_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_hr_init(&hr, &cfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_hr_set_compat(&hr, &pc));

	run_hr(&hr, &pc, SLOTS);

	/* Nothing displaces the common pages: the seam never offers message
	 * 119 or 120, so a client can't. tools/ant_verify.py fails a sensor
	 * whose common-page gap exceeds 121. */
	for (i = 0u; i < log_n; i++) {
		uint8_t page = (uint8_t)(log_buf[i].body[0] &
					 RADIANT_PROFILE_COMPAT_PAGE_MASK);

		if ((i % RADIANT_PROFILE_TLM_CYCLE) == RADIANT_PROFILE_TLM_SLOT_PAGE_80) {
			zassert_equal(RADIANT_PROFILE_COMMON_PAGE_80, page, "message %u", i);
		} else if ((i % RADIANT_PROFILE_TLM_CYCLE) == RADIANT_PROFILE_TLM_SLOT_PAGE_81) {
			zassert_equal(RADIANT_PROFILE_COMMON_PAGE_81, page, "message %u", i);
		} else {
			zassert_true(page != RADIANT_PROFILE_COMMON_PAGE_80 &&
					     page != RADIANT_PROFILE_COMMON_PAGE_81,
				     "message %u", i);
		}
	}
}

ZTEST(radiant_profile_compat, test_hr_emits_no_page_outside_the_allocation)
{
	struct radiant_profile_hr     hr;
	struct radiant_profile_hr_cfg cfg;
	struct radiant_profile_compat pc;
	uint32_t              i;

	keys_up(TX_SWITCHES, RX_SWITCHES,
		RADIANT_PROFILE_HR_PERIOD);
	hr_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_hr_init(&hr, &cfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_hr_set_compat(&hr, &pc));

	run_hr(&hr, &pc, SLOTS);

	for (i = 0u; i < log_n; i++) {
		uint8_t page = (uint8_t)(log_buf[i].body[0] &
					 RADIANT_PROFILE_COMPAT_PAGE_MASK);
		bool    ant_plus = page <= RADIANT_PROFILE_HR_PAGE_PREVIOUS_BEAT ||
				   page == RADIANT_PROFILE_HR_PAGE_CAPABILITIES ||
				   page == RADIANT_PROFILE_COMMON_PAGE_80 ||
				   page == RADIANT_PROFILE_COMMON_PAGE_81 ||
				   page == RADIANT_PROFILE_COMMON_PAGE_82;

		zassert_true(ant_plus || radiant_profile_compat_is_compat_page(page),
			     "message %u page 0x%02X", i, page);
	}

	/* Every one of the profile's own pages appeared: a rotation stuck on
	 * its background set would otherwise pass every assertion above. */
	zassert_true(count_page(RADIANT_PROFILE_HR_PAGE_PREVIOUS_BEAT) > 0u);
	zassert_true(count_page(RADIANT_PROFILE_HR_PAGE_DEFAULT) > 0u);
	zassert_true(count_page(RADIANT_PROFILE_HR_PAGE_CUMULATIVE) > 0u);
	zassert_true(count_page(RADIANT_PROFILE_HR_PAGE_MANUFACTURER) > 0u);
	zassert_true(count_page(RADIANT_PROFILE_HR_PAGE_PRODUCT) > 0u);
	zassert_true(count_page(RADIANT_PROFILE_HR_PAGE_CAPABILITIES) > 0u);
}

ZTEST(radiant_profile_compat, test_the_toggle_counts_transmitted_messages)
{
	struct radiant_profile_hr     hr;
	struct radiant_profile_hr_cfg cfg;
	struct radiant_profile_compat pc;
	uint32_t              i;

	keys_up(TX_SWITCHES, RX_SWITCHES,
		RADIANT_PROFILE_HR_PERIOD);
	hr_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_hr_init(&hr, &cfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_hr_set_compat(&hr, &pc));

	run_hr(&hr, &pc, SLOTS);

	/* The toggle steps every four transmitted messages, and the common and
	 * compat pages count as messages too (docs/decisions.md#adr-0008): inserted
	 * pages must not disturb the toggle sequence. */
	for (i = 0u; i < log_n; i++) {
		bool want = ((i / RADIANT_PROFILE_HR_TOGGLE_INTERVAL) & 1u) != 0u;
		bool got = (log_buf[i].body[0] & RADIANT_PROFILE_HR_PAGE_TOGGLE) != 0u;

		zassert_equal(want, got, "message %u", i);
	}
}

ZTEST(radiant_profile_compat, test_the_beacon_is_one_frame_per_cycle_and_alternates)
{
	struct radiant_profile_hr     hr;
	struct radiant_profile_hr_cfg cfg;
	struct radiant_profile_compat pc;
	uint32_t              i;
	uint32_t              seen = 0u;
	uint8_t               expect_index = 0u;

	keys_up(TX_SWITCHES, RX_SWITCHES,
		RADIANT_PROFILE_HR_PERIOD);
	hr_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_hr_init(&hr, &cfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_hr_set_compat(&hr, &pc));

	run_hr(&hr, &pc, SLOTS);

	for (i = 0u; i < log_n; i++) {
		const uint8_t *b = log_buf[i].body;
		uint8_t        page = (uint8_t)(b[0] & RADIANT_PROFILE_COMPAT_PAGE_MASK);
		uint8_t        index;
		uint8_t        count;

		if (page != RADIANT_PROFILE_COMPAT_PAGE_BEACON) {
			continue;
		}
		index = (uint8_t)((b[1] >> 4) & 0x0Fu);
		count = (uint8_t)((b[1] & 0x0Fu) + 1u);

		zassert_equal(RADIANT_PROFILE_COMPAT_BEACON_FRAMES, count);
		zassert_equal(expect_index, index, "message %u", i);
		zassert_equal(0u, b[7]);
		expect_index = (uint8_t)((expect_index + 1u) %
					 RADIANT_PROFILE_COMPAT_BEACON_FRAMES);
		seen++;
	}

	/*
	 * Exactly one per 121-message cycle: 0.8% of slots, half of the 2.0%
	 * the compatibility claim rests on. Exactly, not "at least" - a node
	 * owes its first Tier I page on the beacon's slot, so a client that
	 * treated a displaced frame as lost would emit two frames in three
	 * cycles (the first run of this suite did, which is why
	 * radiant_profile_compat.c owes the frame instead of dropping it).
	 */
	zassert_equal(CYCLES, seen, "got %u in %u", seen, CYCLES);
}

/* ═══ The attestation half ═══════════════════════════════════════════════ */

ZTEST(radiant_profile_compat, test_tier1_pages_ride_the_stream_and_verify)
{
	struct radiant_profile_hr               hr;
	struct radiant_profile_hr_cfg           cfg;
	struct radiant_profile_compat           pc;
	struct radiant_sec_compat_stats st;
	uint32_t                        emitted;

	keys_up(TX_SWITCHES, RX_SWITCHES,
		RADIANT_PROFILE_HR_PERIOD);
	hr_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_hr_init(&hr, &cfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_hr_set_compat(&hr, &pc));

	run_hr(&hr, &pc, SLOTS);

	emitted = count_page(RADIANT_PROFILE_COMPAT_PAGE_ATTEST_I);

	/* T = 20 s at ~4.06 Hz is one page in ~81, so three cycles of 121 is
	 * four intervals plus the one served at t = 0. The exact count is the
	 * point - a Tier I page every slot would also verify, but at 100%
	 * airtime instead of the 1.2% this tier is meant to cost. */
	zassert_true(emitted >= 4u && emitted <= 6u, "slots %u got %u", SLOTS, emitted);

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(emitted, st.tier1_verified,
		      "%u sent, %u verified", emitted,
		      st.tier1_verified);
	zassert_equal(0u, st.tier1_unverified);
	zassert_equal(RADIANT_SEC_VERDICT_VERIFIED,
		      radiant_sec_compat_stream_verdict(
			      RX_CH, T_ORIGIN + (uint64_t)(SLOTS - 1u) *
						       period_us(RADIANT_PROFILE_HR_PERIOD)));
}

ZTEST(radiant_profile_compat, test_a_strap_with_no_compat_layer_is_stock_ant_plus)
{
	struct radiant_profile_hr     hr;
	struct radiant_profile_hr_cfg cfg;
	uint32_t              i;

	/* The configuration most straps should ship in, and not a degraded
	 * mode: no client is registered, so the rotation never learns one
	 * existed - a build without compat attestation is a plain ANT+
	 * sensor, not a broken one. */
	radiant_sec_compat_reset();
	hr_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_hr_init(&hr, &cfg));

	run_hr(&hr, NULL, RADIANT_PROFILE_TLM_CYCLE);

	for (i = 0u; i < log_n; i++) {
		uint8_t page = (uint8_t)(log_buf[i].body[0] &
					 RADIANT_PROFILE_COMPAT_PAGE_MASK);

		zassert_false(radiant_profile_compat_is_compat_page(page),
			      "message %u page 0x%02X", i, page);
	}
}

/* ═══ Tier I's slip through the real seam ════════════════════════════════ */

/* A seam client that always has two frames: with one active, the beacon set
 * is promoted to a frame every eight messages, the busiest the seam gets. */
static uint8_t busy_frames(void *user, uint64_t now_us)
{
	ARG_UNUSED(user);
	ARG_UNUSED(now_us);
	return 2u;
}

static bool busy_frame(void *user, uint8_t i, uint8_t *payload)
{
	ARG_UNUSED(user);
	memset(payload, (uint8_t)(0xA0u + i), 6u);
	return true;
}

ZTEST(radiant_profile_compat, test_tier1_leaves_within_the_receivers_jitter_allowance)
{
	/*
	 * radiant_sec_compat.c's receiver learns the sensor's phase from the
	 * Tier I pages themselves, allows a genuine page 4 periods of slot slip
	 * (its JITTER), and refuses one more than ~8 periods later than its lock
	 * says. The slack is tight by decision (2026-11-07), which is safe only
	 * while the seam really does get every Tier I page out within those 4
	 * periods. This drives the real seam with everything that competes for
	 * it - Tier II, the beacon and a client at the promoted cadence - and
	 * measures the slip, so a future claimant that pushes Tier I later fails
	 * here instead of as false replays in the field.
	 *
	 * The receiver's clock is five days ahead of the strap's, so it holds
	 * the wrong phase until the first Tier I page teaches it the right one.
	 * Its Tier II windows verifying afterwards is the other half: the window
	 * index is resolved against the same learned phase.
	 */
	const uint8_t                   both = RADIANT_SEC_COMPAT_SW_TIER_I |
					       RADIANT_SEC_COMPAT_SW_TIER_II;
	const uint64_t                  period = period_us(RADIANT_PROFILE_HR_PERIOD);
	const uint64_t                  t_us = (uint64_t)TEST_T_S * US_PER_S;
	const uint32_t                  slots = (uint32_t)(100u * t_us / period);
	const uint64_t                  skew = (uint64_t)5u * 86400u * US_PER_S +
					       7300000u;
	struct radiant_profile_hr               hr;
	struct radiant_profile_hr_cfg           cfg;
	struct radiant_profile_compat           pc;
	struct radiant_profile_compat_client    client;
	struct radiant_sec_compat_stats st;
	uint64_t                        max_slip = 0u;
	uint32_t                        pages = 0u;
	uint32_t                        windows = 0u;
	uint32_t                        i;

	keys_up(both, (uint8_t)(both | RADIANT_SEC_COMPAT_SW_PIN),
		RADIANT_PROFILE_HR_PERIOD);
	hr_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_hr_init(&hr, &cfg));
	compat_up(&pc);

	memset(&client, 0, sizeof(client));
	client.frames = busy_frames;
	client.frame = busy_frame;
	client.user = &client;
	zassert_equal(0, radiant_profile_compat_set_client(&pc, &client));
	zassert_equal(0, radiant_profile_hr_set_compat(&hr, &pc));
	radiant_profile_hr_set_computed(&hr, 60u);

	for (i = 0u; i < slots; i++) {
		uint8_t                body[8];
		uint64_t               now = T_ORIGIN + (uint64_t)i * period;
		enum radiant_profile_slot_kind kind;
		int                    rc;

		if ((i % 4u) == 0u) {
			radiant_profile_hr_beat(&hr, (uint16_t)((i / 4u) * 1024u));
		}
		radiant_profile_hr_set_operating_time(&hr, i / 4u);

		kind = radiant_profile_hr_next(&hr, now, body);
		zassert_not_equal(RADIANT_PROFILE_SLOT_IDLE, kind, "slot %u", i);

		if (sub_of(body) == RADIANT_SEC_COMPAT_SUBTYPE_TIER_I) {
			uint32_t k = (uint32_t)body[1] | ((uint32_t)body[2] << 8);
			uint64_t start = T_ORIGIN + (uint64_t)k * t_us;
			uint64_t slip;

			zassert_true(now >= start, "interval %u", k);
			slip = now - start;
			zassert_true(slip <= 4u * period,
				     "interval %u slip %u", k, (uint32_t)slip);
			if (slip > max_slip) {
				max_slip = slip;
			}
			pages++;
		}

		/* Every message, Tier II tags included: a tag that falls due on
		 * message 119 or 120, which the seam never offers, is owed past
		 * them (radiant_sec_compat_tx_sent()) and the receiver counts to
		 * it, so no window is lost with no packet lost. */
		rc = radiant_sec_compat_rx(RX_CH, sub_of(body), body, 8u,
					   now + skew);
		zassert_equal(RADIANT_SEC_OK, rc,
			      "message %u page 0x%02X: %d", i, body[0], rc);
		if (sub_of(body) == RADIANT_SEC_COMPAT_SUBTYPE_TIER_II) {
			windows++;
		}
	}

	radiant_sec_compat_get_stats(RX_CH, &st);
	TC_PRINT("%u Tier I pages over %u slots, worst slip %u us (allowance "
		 "%u us); Tier II windows %u verified, %u not\n", pages, slots,
		 (uint32_t)max_slip, (uint32_t)(4u * period), st.tier2_verified,
		 st.tier2_unverified);

	zassert_true(pages >= 99u, "pages %u", pages);
	zassert_true(max_slip > period, "intervals %u", pages);

	zassert_equal(0u, st.tier1_replays,
		      "%u late", st.tier1_replays);
	zassert_equal(pages, st.tier1_verified);
	/* Resolved against the phase Tier I taught the receiver: against the
	 * five-day-wrong one it held before, no window could verify. And ALL of
	 * them, not "more than not": with no packet lost, an unverified window
	 * is a defect (before the owed-tag fix, 17 of 998 were). */
	zassert_true(windows >= 900u, "windows %u", windows);
	zassert_equal(windows, st.tier2_verified,
		      "%u sent, %u ok, %u not", windows,
		      st.tier2_verified, st.tier2_unverified);
	zassert_equal(0u, st.tier2_unverified);
}

/* ═══ Bicycle power, the other compat target ═════════════════════════════ */

ZTEST(radiant_profile_compat, test_power_keeps_the_interleave_and_its_own_pages)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_cfg cfg;
	struct radiant_profile_compat    pc;
	uint32_t                 i;

	keys_up(TX_SWITCHES, RX_SWITCHES,
		RADIANT_PROFILE_POWER_PERIOD);
	power_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_power_init(&pw, &cfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_power_set_compat(&pw, &pc));

	run_power(&pw, &pc, SLOTS);

	for (i = 0u; i < log_n; i++) {
		uint8_t page = log_buf[i].body[0];
		bool    ant_plus = page == RADIANT_PROFILE_POWER_PAGE_STANDARD ||
				   page == RADIANT_PROFILE_COMMON_PAGE_80 ||
				   page == RADIANT_PROFILE_COMMON_PAGE_81 ||
				   page == RADIANT_PROFILE_COMMON_PAGE_82;

		/* NO TOGGLE ON THIS DEVICE TYPE. Byte [0] is a whole page
		 * number, so it is compared unmasked - a stray toggle bit would
		 * make page 0x10 into page 0x90 and this is where that shows. */
		zassert_true(ant_plus || radiant_profile_compat_is_compat_page(page),
			     "message %u page 0x%02X", i, page);
		zassert_false((page & RADIANT_PROFILE_COMPAT_PAGE_TOGGLE) != 0u, "message %u", i);

		if ((i % RADIANT_PROFILE_TLM_CYCLE) == RADIANT_PROFILE_TLM_SLOT_PAGE_80) {
			zassert_equal(RADIANT_PROFILE_COMMON_PAGE_80, page);
		} else if ((i % RADIANT_PROFILE_TLM_CYCLE) == RADIANT_PROFILE_TLM_SLOT_PAGE_81) {
			zassert_equal(RADIANT_PROFILE_COMMON_PAGE_81, page);
		}
	}

	zassert_equal(CYCLES, count_page(RADIANT_PROFILE_COMPAT_PAGE_BEACON));
	zassert_true(count_page(RADIANT_PROFILE_COMPAT_PAGE_ATTEST_I) >= 4u);
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

static bool never_claim(uint32_t m, uint8_t *body, void *user)
{
	ARG_UNUSED(m);
	ARG_UNUSED(body);
	ARG_UNUSED(user);
	ztest_test_fail();
	return false;
}

static void never_sent(bool transmitted, void *user)
{
	ARG_UNUSED(transmitted);
	ARG_UNUSED(user);
	ztest_test_fail();
}

/*
 * Compat and a capped client (provenance, in v1) on one Bicycle Power channel
 * are mutually exclusive: with compat installed, a capped client and a
 * second compat layer are both refused, nothing is replaced silently, and
 * the compat stream is the one the test above asserts. The other order is in
 * test_profile_power.c.
 */
ZTEST(radiant_profile_compat, test_power_compat_then_provenance_is_refused_at_init)
{
	struct radiant_profile_power     pw;
	struct radiant_profile_power_cfg cfg;
	struct radiant_profile_compat    pc;
	struct radiant_profile_compat    pc2;
	struct radiant_profile_power_ext ext = {
		.claim = never_claim,
		.sent = never_sent,
		.user = NULL,
	};
	uint32_t i;

	keys_up(TX_SWITCHES, RX_SWITCHES, RADIANT_PROFILE_POWER_PERIOD);
	power_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_power_init(&pw, &cfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_power_set_compat(&pw, &pc));

	zassert_equal(-EBUSY, radiant_profile_power_set_ext(&pw, &ext));
	compat_up(&pc2);
	zassert_equal(-EBUSY, radiant_profile_power_set_compat(&pw, &pc2));
	zassert_equal(-EBUSY, radiant_profile_power_set_compat(&pw, &pc));
	zassert_equal_ptr(&pc, pw.compat);
	zassert_false(pw.have_ext);
	/* Removing a capped client that is not there leaves compat alone. */
	zassert_equal(0, radiant_profile_power_set_ext(&pw, NULL));
	zassert_equal_ptr(&pc, pw.compat);

	run_power(&pw, &pc, SLOTS);
	zassert_equal(CYCLES, count_page(RADIANT_PROFILE_COMPAT_PAGE_BEACON));
	zassert_true(count_page(RADIANT_PROFILE_COMPAT_PAGE_ATTEST_I) >= 4u);
	for (i = 0u; i < log_n; i++) {
		zassert_true(log_buf[i].body[0] < RADIANT_PROFILE_POWER_EXT_PAGE_FIRST,
			     "message %u", i);
	}

	/* Compat removed, the capped client is still refused: no runtime
	 * switch between the two until the next init. */
	zassert_equal(0, radiant_profile_power_set_compat(&pw, NULL));
	zassert_is_null(pw.compat);
	zassert_equal(-EBUSY, radiant_profile_power_set_ext(&pw, &ext));
	zassert_equal(0, radiant_profile_power_init(&pw, &cfg));
	zassert_equal(0, radiant_profile_power_set_ext(&pw, &ext));
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

/* ═══ The captures the Python gate reads ═════════════════════════════════ */

ZTEST(radiant_profile_compat, test_emit_captures_for_the_python_cross_check)
{
	struct radiant_profile_hr        hr;
	struct radiant_profile_hr_cfg    hcfg;
	struct radiant_profile_power     pw;
	struct radiant_profile_power_cfg pcfg;
	struct radiant_profile_compat    pc;

	keys_up(TX_SWITCHES, RX_SWITCHES,
		RADIANT_PROFILE_HR_PERIOD);
	hr_cfg_fill(&hcfg);
	zassert_equal(0, radiant_profile_hr_init(&hr, &hcfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_hr_set_compat(&hr, &pc));
	run_hr(&hr, &pc, SLOTS);
	dump_capture("compat-hr", RADIANT_PROFILE_HR_DEVICE_TYPE, TEST_DEVNUM,
		     period_us(RADIANT_PROFILE_HR_PERIOD));

	keys_up(TX_SWITCHES, RX_SWITCHES,
		RADIANT_PROFILE_POWER_PERIOD);
	power_cfg_fill(&pcfg);
	zassert_equal(0, radiant_profile_power_init(&pw, &pcfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_power_set_compat(&pw, &pc));
	run_power(&pw, &pc, SLOTS);
	dump_capture("compat-power", RADIANT_PROFILE_POWER_DEVICE_TYPE, TEST_DEVNUM,
		     period_us(RADIANT_PROFILE_POWER_PERIOD));
}

/* ═══ Another vendor's pages on the compat numbers ═══════════════════════ */

/*
 * A Garmin HRM-Pro (device type 0x78, device 42347, transmission type 0xD1)
 * sends HR pages 0x71 and 0x72 of its own, heard on air 2026-12-11
 * (docs/radiant-security-compat.md section 11.8). Bytes as captured where the
 * capture has them: 0x72 was `72 01 49 20 fb 96 0f 52`, its toggled copy
 * 0xF2; 0x71 only as `71 01 00 ff ..`, so its bytes [4..7] here are an HR
 * shared tail (event time, beat count, bpm) standing in for what was not
 * written down. The main page 0x0A and page 0x04 carry the same tail.
 */
#define GARMIN_PERIOD 8070u
#define RX_BOTH ((uint8_t)(RADIANT_SEC_COMPAT_SW_TIER_I | \
			   RADIANT_SEC_COMPAT_SW_TIER_II | \
			   RADIANT_SEC_COMPAT_SW_PIN))

static const uint8_t garmin_stream[][8] = {
	{ 0x0A, 0xFF, 0x00, 0x00, 0xfb, 0x96, 0x0f, 0x52 },
	{ 0x72, 0x01, 0x49, 0x20, 0xfb, 0x96, 0x0f, 0x52 },
	{ 0x8A, 0xFF, 0x00, 0x00, 0xfb, 0x96, 0x0f, 0x52 },
	{ 0xF2, 0x01, 0x49, 0x20, 0xfb, 0x96, 0x0f, 0x52 },
	{ 0x71, 0x01, 0x00, 0xff, 0x30, 0x9a, 0x10, 0x52 },
	{ 0xF1, 0x01, 0x00, 0xff, 0x30, 0x9a, 0x10, 0x52 },
	{ 0x04, 0x01, 0x00, 0x00, 0x30, 0x9a, 0x10, 0x52 },
};

#define GARMIN_N        ARRAY_SIZE(garmin_stream)
#define GARMIN_ATTEST_N 4u   /* the 0x71/0x72 pages above, toggled or not */

static bool garmin_is_attest_number(const uint8_t *b)
{
	uint8_t page = (uint8_t)(b[0] & RADIANT_PROFILE_COMPAT_PAGE_MASK);

	return page == RADIANT_PROFILE_COMPAT_PAGE_ATTEST_I ||
	       page == RADIANT_PROFILE_COMPAT_PAGE_ATTEST_II;
}

/* Feed the Garmin stream from `t0`; return how many came back foreign. */
static uint32_t feed_garmin(uint64_t t0, int want_attest_rc)
{
	uint64_t period = period_us(GARMIN_PERIOD);
	uint32_t i, foreign = 0u;
	int      rc;

	for (i = 0u; i < GARMIN_N; i++) {
		rc = radiant_profile_compat_rx(RX_CH, garmin_stream[i], true,
					       t0 + (uint64_t)i * period);
		if (garmin_is_attest_number(garmin_stream[i])) {
			zassert_equal(want_attest_rc, rc, "page 0x%02X: %d",
				      garmin_stream[i][0], rc);
		} else {
			zassert_equal(RADIANT_SEC_OK, rc, "page 0x%02X: %d",
				      garmin_stream[i][0], rc);
		}
		if (rc == RADIANT_SEC_EFOREIGN) {
			foreign++;
		}
	}
	return foreign;
}

ZTEST(radiant_profile_compat, test_garmin_hr_pages_are_foreign_not_forgeries)
{
	struct radiant_sec_compat_stats st;

	keys_up(TX_SWITCHES, RX_BOTH, GARMIN_PERIOD);

	zassert_equal(GARMIN_ATTEST_N,
		      feed_garmin(T_ORIGIN, RADIANT_SEC_EFOREIGN));

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(GARMIN_ATTEST_N, st.foreign, "%u", st.foreign);
	/* Not an attestation failure: neither forgery counter moved, nothing
	 * was judged, and no replay was charged either. */
	zassert_equal(0u, st.tier1_unverified);
	zassert_equal(0u, st.tier2_unverified);
	zassert_equal(0u, st.tier1_verified + st.tier2_verified);
	zassert_equal(0u, st.tier1_replays + st.tier2_replays);
	zassert_equal(RADIANT_SEC_VERDICT_CLEAR,
		      radiant_sec_compat_last_verdict(RX_CH));

	/* And no security property bought it: a pinned stream nothing has
	 * verified is still UNVERIFIED, never VERIFIED and never CLEAR. */
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_stream_verdict(
			      RX_CH, T_ORIGIN + GARMIN_N * period_us(GARMIN_PERIOD)));
}

/* A sender that put a beacon with this key's hint on the air has claimed
 * compat, and a failed attestation page from it is a forgery again. */
ZTEST(radiant_profile_compat, test_a_forged_page_after_a_beacon_claim_is_counted)
{
	struct radiant_profile_hr       hr;
	struct radiant_profile_hr_cfg   cfg;
	struct radiant_profile_compat   pc;
	struct radiant_sec_compat_stats st;
	const uint8_t                  *beacon = NULL;
	uint8_t                         other[8];
	uint32_t                        i;

	keys_up(TX_SWITCHES, RX_BOTH, RADIANT_PROFILE_HR_PERIOD);
	hr_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_hr_init(&hr, &cfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_hr_set_compat(&hr, &pc));
	run_hr(&hr, NULL, SLOTS);   /* sent, not received */

	for (i = 0u; i < log_n && i < SLOTS; i++) {
		const uint8_t *b = log_buf[i].body;

		if ((b[0] & RADIANT_PROFILE_COMPAT_PAGE_MASK) ==
			    RADIANT_PROFILE_COMPAT_PAGE_BEACON &&
		    (b[1] >> 4) == RADIANT_PROFILE_COMPAT_FRAME_BEACON_0) {
			beacon = b;
			break;
		}
	}
	zassert_not_null(beacon, "no beacon frame 0 in %u slots", SLOTS);

	/* A beacon whose hint is another key's claims nothing. */
	memcpy(other, beacon, sizeof(other));
	other[5] ^= 0x01u;
	zassert_equal(RADIANT_SEC_OK,
		      radiant_profile_compat_rx(RX_CH, other, true, T_ORIGIN));
	zassert_equal(GARMIN_ATTEST_N,
		      feed_garmin(T_ORIGIN + US_PER_S, RADIANT_SEC_EFOREIGN));

	/* This key's hint claims; the same pages are now forgeries. */
	zassert_equal(RADIANT_SEC_OK,
		      radiant_profile_compat_rx(RX_CH, beacon, true,
						T_ORIGIN + 2u * US_PER_S));
	zassert_equal(0u, feed_garmin(T_ORIGIN + 3u * US_PER_S,
				      RADIANT_SEC_EBADMAC));

	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(GARMIN_ATTEST_N, st.foreign, "%u", st.foreign);
	zassert_equal(2u, st.tier1_unverified, "%u", st.tier1_unverified);
	zassert_equal(2u, st.tier2_unverified, "%u", st.tier2_unverified);
	zassert_equal(RADIANT_SEC_VERDICT_UNVERIFIED,
		      radiant_sec_compat_last_verdict(RX_CH));
}

/* No beacon at all (advertise = off is a supported mode): a genuine page still
 * verifies through the helper, and that verification is the claim. */
ZTEST(radiant_profile_compat, test_a_verified_page_claims_without_a_beacon)
{
	struct radiant_profile_hr       hr;
	struct radiant_profile_hr_cfg   cfg;
	struct radiant_profile_compat   pc;
	struct radiant_sec_compat_stats st;
	uint64_t                        period = period_us(RADIANT_PROFILE_HR_PERIOD);
	uint64_t                        end;
	uint32_t                        i;

	keys_up(TX_SWITCHES, RX_SWITCHES, RADIANT_PROFILE_HR_PERIOD);
	hr_cfg_fill(&cfg);
	zassert_equal(0, radiant_profile_hr_init(&hr, &cfg));
	compat_up(&pc);
	zassert_equal(0, radiant_profile_hr_set_compat(&hr, &pc));
	run_hr(&hr, NULL, SLOTS);

	for (i = 0u; i < log_n && i < SLOTS; i++) {
		const uint8_t *b = log_buf[i].body;

		if ((b[0] & RADIANT_PROFILE_COMPAT_PAGE_MASK) ==
		    RADIANT_PROFILE_COMPAT_PAGE_BEACON) {
			continue;   /* as if advertise were off */
		}
		zassert_equal(RADIANT_SEC_OK,
			      radiant_profile_compat_rx(RX_CH, b, true,
							T_ORIGIN + (uint64_t)i * period),
			      "slot %u page 0x%02X", i, b[0]);
	}
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_true(st.tier1_verified >= 2u, "%u", st.tier1_verified);

	/* A Tier I forgery after the lock: the interval after the last one sent
	 * (past the floor), at its start (inside the phase slack), and a tag
	 * nobody computed - counted, not foreign. */
	end = T_ORIGIN + (uint64_t)SLOTS * period;
	{
		uint8_t  forged[8] = { RADIANT_PROFILE_COMPAT_PAGE_ATTEST_I, 0, 0,
				       0xDE, 0xAD, 0xBE, 0xEF, 0x5A };
		uint32_t k = (uint32_t)((end - T_ORIGIN) /
					((uint64_t)TEST_T_S * US_PER_S)) + 1u;
		uint64_t at = T_ORIGIN + (uint64_t)k * TEST_T_S * US_PER_S;

		forged[1] = (uint8_t)(k & 0xFFu);
		forged[2] = (uint8_t)(k >> 8);
		zassert_equal(RADIANT_SEC_EBADMAC,
			      radiant_profile_compat_rx(RX_CH, forged, true, at));
	}
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(1u, st.tier1_unverified, "%u", st.tier1_unverified);
	zassert_equal(0u, st.foreign, "%u", st.foreign);
}

/* Bicycle power's byte [0] is a whole page number: 0xF1 there is a
 * manufacturer page, never Tier I, and costs nothing. */
ZTEST(radiant_profile_compat, test_power_manufacturer_page_0xf1_is_not_tier1)
{
	static const uint8_t mfr[8] = { 0xF1, 0x01, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00 };
	struct radiant_sec_compat_stats st;

	keys_up(TX_SWITCHES, RX_BOTH, RADIANT_PROFILE_POWER_PERIOD);
	zassert_equal(RADIANT_SEC_OK,
		      radiant_profile_compat_rx(RX_CH, mfr, false, T_ORIGIN));
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(0u, st.foreign + st.tier1_unverified + st.tier1_verified);
}

/* Any page into the compat receive, with and without the page-change toggle:
 * none is verified. Before the sender's own beacon the attestation pages are a
 * stranger's, after it (half way) they are forgeries of either tier. */
ZTEST(radiant_profile_compat, test_arbitrary_pages)
{
	static const uint8_t pages[] = { RADIANT_PROFILE_COMPAT_PAGE_BEACON,
					 RADIANT_PROFILE_COMPAT_PAGE_ATTEST_I,
					 RADIANT_PROFILE_COMPAT_PAGE_ATTEST_II };
	static uint8_t body[8];
	struct radiant_sec_compat_stats st;
	uint8_t hint[RADIANT_SEC_COMPAT_HINT_BYTES];
	uint32_t seed = 0xC0FFu;

	keys_up(TX_SWITCHES, RX_BOTH, RADIANT_PROFILE_HR_PERIOD);
	zassert_ok(radiant_sec_compat_hint(TX_CH, TEST_EPOCH, hint));
	for (uint32_t i = 0u; i < 20000u; i++) {
		sweep_at(i);
		if (i == 10000u) {
			zassert_ok(radiant_sec_compat_rx_claim(RX_CH, hint));
		}
		sweep_body(&seed, pages, ARRAY_SIZE(pages), body);
		(void)radiant_profile_compat_rx(RX_CH, body, (i & 1u) != 0u,
						T_ORIGIN + (uint64_t)i * 250000u);
	}
	radiant_sec_compat_get_stats(RX_CH, &st);
	zassert_equal(st.tier1_verified + st.tier2_verified, 0u);
	sweep_end();
	zassert_true(st.foreign > 1000u && st.tier1_unverified > 1000u &&
			     st.tier2_unverified > 1000u,
		     "%u foreign, forged %u of tier I and %u of tier II", st.foreign,
		     st.tier1_unverified, st.tier2_unverified);
}
