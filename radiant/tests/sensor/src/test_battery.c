/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_battery's pure mapping: one level from the state of charge, then
 * ANT+ page 82, the SDM 2-bit code and Zephyr BAS's values from that level,
 * and the OCV table lookup (Zephyr's battery_soc_lookup()).
 */

#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_battery.h>
#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_sdm.h>

static const struct radiant_battery_thresholds th = {
	.new_pct = 0u, .ok_pct = 40u, .low_pct = 15u, .critical_pct = 5u,
};

static struct radiant_battery_state at(uint8_t soc)
{
	struct radiant_battery_state s;

	radiant_battery_state_init(&s);
	s.soc_pct = soc;
	return s;
}

ZTEST_SUITE(radiant_battery, NULL, NULL, NULL, NULL, NULL);

ZTEST(radiant_battery, test_state_init_is_unknown)
{
	struct radiant_battery_state s;

	memset(&s, 0xA5, sizeof(s));
	radiant_battery_state_init(&s);
	zassert_equal(s.soc_pct, RADIANT_BATTERY_SOC_UNKNOWN);
	zassert_equal(s.mv, RADIANT_BATTERY_MV_UNKNOWN);
	zassert_true(s.present);
	zassert_equal(s.charge, RADIANT_BATTERY_CHARGE_UNKNOWN);
	zassert_equal(s.wired, RADIANT_BATTERY_WIRED_UNKNOWN);
	zassert_equal(s.operating_time_s, 0u);
}

ZTEST(radiant_battery, test_level_thresholds_edges)
{
	static const struct {
		uint8_t soc;
		enum radiant_battery_level want;
	} rows[] = {
		{ 0, RADIANT_BATTERY_LEVEL_CRITICAL },  { 5, RADIANT_BATTERY_LEVEL_CRITICAL },
		{ 6, RADIANT_BATTERY_LEVEL_LOW },       { 15, RADIANT_BATTERY_LEVEL_LOW },
		{ 16, RADIANT_BATTERY_LEVEL_OK },       { 39, RADIANT_BATTERY_LEVEL_OK },
		{ 40, RADIANT_BATTERY_LEVEL_GOOD },     { 100, RADIANT_BATTERY_LEVEL_GOOD },
		{ 101, RADIANT_BATTERY_LEVEL_UNKNOWN },
		{ RADIANT_BATTERY_SOC_UNKNOWN, RADIANT_BATTERY_LEVEL_UNKNOWN },
	};

	for (size_t i = 0; i < ARRAY_SIZE(rows); i++) {
		struct radiant_battery_state s = at(rows[i].soc);

		zassert_equal(radiant_battery_level(&s, &th), rows[i].want, "soc %u",
			      rows[i].soc);
	}
}

ZTEST(radiant_battery, test_level_new_only_when_configured)
{
	struct radiant_battery_thresholds t = th;
	struct radiant_battery_state s = at(100);

	zassert_equal(radiant_battery_level(&s, &t), RADIANT_BATTERY_LEVEL_GOOD,
		      "new_pct 0: never New");
	t.new_pct = 95u;
	zassert_equal(radiant_battery_level(&s, &t), RADIANT_BATTERY_LEVEL_NEW);
	s.soc_pct = 95u;
	zassert_equal(radiant_battery_level(&s, &t), RADIANT_BATTERY_LEVEL_NEW);
	s.soc_pct = 94u;
	zassert_equal(radiant_battery_level(&s, &t), RADIANT_BATTERY_LEVEL_GOOD);
	/* Critical and Low win over a (mis)configured New. */
	t.new_pct = 1u;
	s.soc_pct = 3u;
	zassert_equal(radiant_battery_level(&s, &t), RADIANT_BATTERY_LEVEL_CRITICAL);
}

ZTEST(radiant_battery, test_level_unknown_without_battery_or_args)
{
	struct radiant_battery_state s = at(80);

	s.present = false;
	zassert_equal(radiant_battery_level(&s, &th), RADIANT_BATTERY_LEVEL_UNKNOWN);
	zassert_equal(radiant_battery_level(NULL, &th), RADIANT_BATTERY_LEVEL_UNKNOWN);
	s.present = true;
	zassert_equal(radiant_battery_level(&s, NULL), RADIANT_BATTERY_LEVEL_UNKNOWN);
}

ZTEST(radiant_battery, test_ant82_status_numbering)
{
	zassert_equal(radiant_battery_ant82_status(RADIANT_BATTERY_LEVEL_NEW), 1u);
	zassert_equal(radiant_battery_ant82_status(RADIANT_BATTERY_LEVEL_GOOD), 2u);
	zassert_equal(radiant_battery_ant82_status(RADIANT_BATTERY_LEVEL_OK), 3u);
	zassert_equal(radiant_battery_ant82_status(RADIANT_BATTERY_LEVEL_LOW), 4u);
	zassert_equal(radiant_battery_ant82_status(RADIANT_BATTERY_LEVEL_CRITICAL), 5u);
	zassert_equal(radiant_battery_ant82_status(RADIANT_BATTERY_LEVEL_UNKNOWN), 7u,
		      "7 = Invalid");
}

ZTEST(radiant_battery, test_ant82_page_bytes)
{
	struct radiant_battery_state s = at(62);
	struct radiant_profile_common_battery b;
	uint8_t body[8];

	s.mv = 3871u;              /* 3 V + 871 mV -> 223/256 (0.871 * 256 = 222.98) */
	s.operating_time_s = 7201u; /* 3600 two-second units */
	radiant_battery_ant82(&s, radiant_battery_level(&s, &th), 0x00u, &b);
	zassert_ok(radiant_profile_common_82(&b, body));

	zassert_equal(body[0], 0x52);
	zassert_equal(body[1], 0xFF);
	zassert_equal(body[2], 0x00);
	zassert_equal(body[3] | (body[4] << 8) | (body[5] << 16), 3600);
	zassert_equal(body[6], 223);
	/* bit 7 set = 2 s units, status 2 (Good) in bits 6..4, 3 V coarse. */
	zassert_equal(body[7], 0x80 | (2 << 4) | 3);
}

ZTEST(radiant_battery, test_ant82_voltage_edges)
{
	struct radiant_battery_state s = at(50);
	struct radiant_profile_common_battery b;

	s.mv = RADIANT_BATTERY_MV_UNKNOWN;
	radiant_battery_ant82(&s, RADIANT_BATTERY_LEVEL_GOOD, 0u, &b);
	zassert_equal(b.coarse_voltage, 0x0F, "unknown voltage is Invalid");
	zassert_equal(b.fractional_voltage, 0xFF);

	s.mv = 15000u;
	radiant_battery_ant82(&s, RADIANT_BATTERY_LEVEL_GOOD, 0u, &b);
	zassert_equal(b.coarse_voltage, 0x0F, "15 V does not fit the nibble");

	s.mv = 14999u;
	radiant_battery_ant82(&s, RADIANT_BATTERY_LEVEL_GOOD, 0u, &b);
	zassert_equal(b.coarse_voltage, 14u);
	zassert_equal(b.fractional_voltage, 255u, "rounding never carries into the volt");

	s.mv = 3000u;
	radiant_battery_ant82(&s, RADIANT_BATTERY_LEVEL_GOOD, 0u, &b);
	zassert_equal(b.coarse_voltage, 3u);
	zassert_equal(b.fractional_voltage, 0u);

	radiant_battery_ant82(NULL, RADIANT_BATTERY_LEVEL_GOOD, 0u, &b);
	zassert_equal(b.status, 7u);
	zassert_equal(b.coarse_voltage, 0x0F);
}

ZTEST(radiant_battery, test_ant82_operating_time_resolution)
{
	struct radiant_battery_state s = at(50);
	struct radiant_profile_common_battery b;

	/* The largest time 2 s units hold: 0xFFFFFF units. */
	s.operating_time_s = 0xFFFFFFu * 2u + 1u;
	radiant_battery_ant82(&s, RADIANT_BATTERY_LEVEL_GOOD, 0u, &b);
	zassert_false(b.resolution_16s);
	zassert_equal(b.operating_time, 0xFFFFFFu);

	/* One unit more switches to 16 s units. */
	s.operating_time_s = 0x1000000u * 2u;
	radiant_battery_ant82(&s, RADIANT_BATTERY_LEVEL_GOOD, 0u, &b);
	zassert_true(b.resolution_16s);
	zassert_equal(b.operating_time, 0x1000000u * 2u / 16u);

	/* And saturates rather than wraps. */
	s.operating_time_s = UINT32_MAX;
	radiant_battery_ant82(&s, RADIANT_BATTERY_LEVEL_GOOD, 0u, &b);
	zassert_true(b.resolution_16s);
	zassert_equal(b.operating_time, UINT32_MAX / 16u > 0xFFFFFFu ? 0xFFFFFFu
								     : UINT32_MAX / 16u);
}

ZTEST(radiant_battery, test_sdm_code_numbering)
{
	struct radiant_battery_state s = at(50);

	zassert_equal(radiant_battery_sdm(&s, RADIANT_BATTERY_LEVEL_NEW),
		      RADIANT_PROFILE_SDM_BATTERY_NEW);
	zassert_equal(radiant_battery_sdm(&s, RADIANT_BATTERY_LEVEL_GOOD),
		      RADIANT_PROFILE_SDM_BATTERY_GOOD);
	zassert_equal(radiant_battery_sdm(&s, RADIANT_BATTERY_LEVEL_OK),
		      RADIANT_PROFILE_SDM_BATTERY_OK);
	zassert_equal(radiant_battery_sdm(&s, RADIANT_BATTERY_LEVEL_LOW),
		      RADIANT_PROFILE_SDM_BATTERY_LOW);
	zassert_equal(radiant_battery_sdm(&s, RADIANT_BATTERY_LEVEL_CRITICAL),
		      RADIANT_PROFILE_SDM_BATTERY_LOW, "SDM has no Critical");
	zassert_equal(radiant_battery_sdm(&s, RADIANT_BATTERY_LEVEL_UNKNOWN),
		      RADIANT_PROFILE_SDM_BATTERY_OK);
	s.present = false;
	zassert_equal(radiant_battery_sdm(&s, RADIANT_BATTERY_LEVEL_UNKNOWN),
		      RADIANT_PROFILE_SDM_BATTERY_NEW, "mains: not on a cell");
	/* The SDM numbering is not page 82's. */
	zassert_equal(RADIANT_PROFILE_SDM_BATTERY_NEW, 0u);
	zassert_equal(RADIANT_PROFILE_SDM_BATTERY_LOW, 3u);
}

ZTEST(radiant_battery, test_bas_mapping)
{
	struct radiant_battery_state s = at(12);
	struct radiant_battery_bas b;

	s.charge = RADIANT_BATTERY_CHARGE_CHARGING;
	s.wired = RADIANT_BATTERY_WIRED_YES;
	radiant_battery_bas(&s, radiant_battery_level(&s, &th), &b);
	zassert_true(b.level_valid);
	zassert_equal(b.level_pct, 12u);
	zassert_equal(b.present, 1u);
	zassert_equal(b.wired, 1u, "BLS: connected");
	zassert_equal(b.charge_state, 1u, "BLS: charging");
	zassert_equal(b.charge_level, RADIANT_BATTERY_BAS_LEVEL_LOW);
	zassert_equal(RADIANT_BATTERY_BAS_LEVEL_LOW, 2u, "BLS: Low is 2");

	s.soc_pct = 4u;
	radiant_battery_bas(&s, radiant_battery_level(&s, &th), &b);
	zassert_equal(b.charge_level, 3u, "BLS: Critical is 3 (raises BCS)");

	for (uint8_t soc = 16u; soc <= 100u; soc++) {
		s.soc_pct = soc;
		radiant_battery_bas(&s, radiant_battery_level(&s, &th), &b);
		zassert_equal(b.charge_level, RADIANT_BATTERY_BAS_LEVEL_GOOD, "%u", soc);
	}
}

ZTEST(radiant_battery, test_bas_unknowns_leave_level_alone)
{
	struct radiant_battery_state s = at(RADIANT_BATTERY_SOC_UNKNOWN);
	struct radiant_battery_bas b;

	radiant_battery_bas(&s, radiant_battery_level(&s, &th), &b);
	zassert_false(b.level_valid, "no bt_bas_set_battery_level() for unknown");
	zassert_equal(b.charge_level, RADIANT_BATTERY_BAS_LEVEL_UNKNOWN);
	zassert_equal(b.wired, 2u, "BLS: unknown is 2");
	zassert_equal(b.charge_state, 0u, "BLS: unknown is 0");

	s.soc_pct = 70u;
	s.present = false;
	radiant_battery_bas(&s, radiant_battery_level(&s, &th), &b);
	zassert_false(b.level_valid);
	zassert_equal(b.present, 0u);

	/* Out-of-range enums never reach Zephyr's setters. */
	s.present = true;
	s.charge = 9u;
	s.wired = 9u;
	radiant_battery_bas(&s, radiant_battery_level(&s, &th), &b);
	zassert_equal(b.charge_state, RADIANT_BATTERY_CHARGE_UNKNOWN);
	zassert_equal(b.wired, RADIANT_BATTERY_WIRED_UNKNOWN);
}

ZTEST(radiant_battery, test_soc_from_ocv)
{
	const int32_t *t = radiant_battery_ocv_li_ion;

	/* Below and above the table: clamped. */
	zassert_equal(radiant_battery_soc_from_ocv(t, 2000000u), 0u);
	zassert_equal(radiant_battery_soc_from_ocv(t, 4300000u), 100u);
	/* On the points. */
	for (unsigned int i = 0; i < RADIANT_BATTERY_OCV_POINTS; i++) {
		zassert_equal(radiant_battery_soc_from_ocv(t, (uint32_t)t[i]), i * 10u,
			      "point %u", i);
	}
	/* Halfway between 50 % and 60 %. */
	zassert_equal(radiant_battery_soc_from_ocv(t, (uint32_t)(t[5] + t[6]) / 2u), 55u);
	/* Monotonic. */
	for (uint32_t uv = 3300000u, last = 0u; uv <= 4170000u; uv += 5000u) {
		uint8_t soc = radiant_battery_soc_from_ocv(t, uv);

		zassert_true(soc >= last, "%u uV", uv);
		last = soc;
	}
	zassert_equal(radiant_battery_soc_from_ocv(NULL, 3800000u), RADIANT_BATTERY_SOC_UNKNOWN);
}
