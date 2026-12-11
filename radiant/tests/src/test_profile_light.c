/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_profile_light.c - ANT+ Bike Lights 0x23/0x24 page codecs. Vectors
 * mirror tools/test_ant_pages.py's TestLightPages; the "varia_" vectors are
 * frames heard on air: the page 1/2 rows from
 * tools/vectors/varia-light-onair.antcap, the Edge commands and the
 * shared-channel exchange from the 2026-11-25 c2/c3/c7 sessions
 * (archive/captures/radio/2026-11-25-varia-c*, removed from the tree in
 * 5c0e8dea, in git at b74d1f28; four copies of each Edge frame). The "cert_"
 * cases walk field ranges, and the
 * "spec_" cases are the document's own worked examples.
 */

#include <zephyr/ztest.h>

#include <errno.h>
#include <string.h>

#include <radiant/radiant_profile_light.h>

/* Page 1 as three Garmin units sent it: RearVue 820 (relaying its two
 * secondaries at index 1 and 2), RTL515 (beam focus 0x2C), RTL510. */
static const uint8_t varia_state[][8] = {
	{0x01, 0x00, 0x2A, 0x08, 0x7D, 0xFF, 0x02, 0x00},
	{0x01, 0x00, 0xEA, 0x08, 0x60, 0xFF, 0x18, 0x00},
	{0x01, 0x01, 0x2A, 0x08, 0x7A, 0xFF, 0x12, 0x00},
	{0x01, 0x02, 0x2A, 0x08, 0x04, 0xFF, 0x10, 0x1A},
	{0x01, 0x00, 0x2A, 0x08, 0x63, 0x2C, 0x1C, 0x64},
	{0x01, 0x00, 0x2A, 0x08, 0x00, 0x2C, 0x00, 0x00},
	{0x01, 0x00, 0x2A, 0x08, 0x65, 0xFF, 0x18, 0x28},
};

static const uint8_t varia_caps[][8] = {
	{0x02, 0x00, 0x10, 0x07, 0x57, 0xF0, 0x00, 0x04}, /* RearVue 820 */
	{0x02, 0x02, 0x10, 0x07, 0x47, 0xF0, 0x00, 0x04}, /* RTL515 relayed */
	{0x02, 0x00, 0x0D, 0x07, 0x47, 0xD0, 0x00, 0x04}, /* RTL510 */
};

ZTEST(radiant_profile_light, test_varia_state_reencodes_byte_for_byte)
{
	struct radiant_profile_light_state s;
	uint8_t body[8];

	for (size_t i = 0; i < ARRAY_SIZE(varia_state); i++) {
		zassert_equal(radiant_profile_light_decode_state(varia_state[i], &s), 0);
		zassert_equal(radiant_profile_light_encode_state(&s, body), 0, "frame %zu", i);
		zassert_mem_equal(body, varia_state[i], 8, "frame %zu", i);
	}
}

ZTEST(radiant_profile_light, test_varia_state_fields)
{
	struct radiant_profile_light_state s;

	zassert_equal(radiant_profile_light_decode_state(varia_state[3], &s), 0);
	zassert_equal(s.light_index, 2u);
	zassert_true(s.radar_supported);
	zassert_equal(s.light_type, RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT);
	zassert_equal(s.battery, RADIANT_PROFILE_LIGHT_BATTERY_NEW);
	zassert_equal(s.n_sublights, 0u);
	zassert_equal(s.byte3_reserved, 1u, "every Garmin unit sets byte 3 bit 3");
	zassert_equal(s.seq, 0x04u);
	zassert_equal(s.beam_focus, RADIANT_PROFILE_LIGHT_FOCUS_NONE);
	zassert_false(s.high_beam);
	zassert_equal(s.mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_40);
	zassert_equal(s.intensity, 26u);

	zassert_equal(radiant_profile_light_decode_state(varia_state[2], &s), 0);
	zassert_true(s.high_beam);
	zassert_equal(s.mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_40);
	zassert_equal(radiant_profile_light_decode_state(varia_state[1], &s), 0);
	zassert_equal(s.battery, RADIANT_PROFILE_LIGHT_BATTERY_INVALID);
	zassert_equal(radiant_profile_light_decode_state(varia_state[4], &s), 0);
	zassert_equal(s.beam_focus, 44u);
	zassert_equal(s.mode, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH);
}

ZTEST(radiant_profile_light, test_fresh_state_encodes_spec_reserved)
{
	struct radiant_profile_light_state s = {
		.light_index = 1u, .light_type = RADIANT_PROFILE_LIGHT_TYPE_HEADLIGHT,
		.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD, .n_sublights = 2u,
		.seq = RADIANT_PROFILE_LIGHT_SEQ_UNINIT,
		.beam_focus = RADIANT_PROFILE_LIGHT_FOCUS_NONE,
		.mode = RADIANT_PROFILE_LIGHT_MODE_STEADY_100,
		.intensity = RADIANT_PROFILE_LIGHT_INTENSITY_AUTO,
	};
	static const uint8_t want[8] = {0x01, 0x01, 0x40, 0x02, 0xFF, 0xFF, 0x04, 0xFE};
	uint8_t body[8];

	zassert_equal(radiant_profile_light_encode_state(&s, body), 0);
	zassert_mem_equal(body, want, 8);
}

ZTEST(radiant_profile_light, test_cert_state_rejects_reserved_values)
{
	struct radiant_profile_light_state s = {
		.light_index = 1u, .battery = RADIANT_PROFILE_LIGHT_BATTERY_OK, .mode = 1u,
		.beam_focus = 100u, .intensity = 100u,
	};
	uint8_t body[8];

	zassert_equal(radiant_profile_light_encode_state(&s, body), 0);
	for (uint8_t m = 15u; m <= 47u; m++) {
		s.mode = m;
		zassert_equal(radiant_profile_light_encode_state(&s, body), -EINVAL, "mode %u", m);
	}
	s.mode = 63u;
	zassert_equal(radiant_profile_light_encode_state(&s, body), 0);
	s.intensity = 101u;
	zassert_equal(radiant_profile_light_encode_state(&s, body), -EINVAL);
	s.intensity = RADIANT_PROFILE_LIGHT_INTENSITY_BRAKE;
	zassert_equal(radiant_profile_light_encode_state(&s, body), 0);
	s.light_index = 64u;
	zassert_equal(radiant_profile_light_encode_state(&s, body), -EINVAL);
	s.light_index = 1u;
	s.n_sublights = 5u;
	zassert_equal(radiant_profile_light_encode_state(&s, body), -EINVAL);
	s.n_sublights = 0u;
	s.light_type = 1u; /* Table 7-5: 1 and 6 reserved */
	zassert_equal(radiant_profile_light_encode_state(&s, body), -EINVAL);
	s.light_type = 6u;
	zassert_equal(radiant_profile_light_encode_state(&s, body), -EINVAL);
	s.light_type = RADIANT_PROFILE_LIGHT_TYPE_OTHER;
	zassert_equal(radiant_profile_light_encode_state(&s, body), 0);
	s.battery = 0u; /* Table 7-6: reserved */
	zassert_equal(radiant_profile_light_encode_state(&s, body), -EINVAL);
	s.battery = RADIANT_PROFILE_LIGHT_BATTERY_INVALID;
	s.beam_focus = 101u;
	zassert_equal(radiant_profile_light_encode_state(&s, body), -EINVAL);
	s.beam_focus = RADIANT_PROFILE_LIGHT_FOCUS_NONE;
	zassert_equal(radiant_profile_light_encode_state(&s, body), 0);
}

ZTEST(radiant_profile_light, test_mode_defined)
{
	zassert_true(radiant_profile_light_mode_defined(0u));
	zassert_true(radiant_profile_light_mode_defined(14u));
	zassert_false(radiant_profile_light_mode_defined(15u));
	zassert_false(radiant_profile_light_mode_defined(47u));
	zassert_true(radiant_profile_light_mode_defined(48u));
	zassert_true(radiant_profile_light_mode_defined(63u));
	zassert_false(radiant_profile_light_mode_defined(64u));
}

ZTEST(radiant_profile_light, test_varia_caps_reencode_and_fields)
{
	struct radiant_profile_light_caps c;
	uint8_t body[8];

	for (size_t i = 0; i < ARRAY_SIZE(varia_caps); i++) {
		zassert_equal(radiant_profile_light_decode_caps(varia_caps[i], &c), 0);
		zassert_equal(radiant_profile_light_encode_caps(&c, body), 0, "frame %zu", i);
		zassert_mem_equal(body, varia_caps[i], 8, "frame %zu", i);
	}
	zassert_equal(radiant_profile_light_decode_caps(varia_caps[0], &c), 0);
	zassert_false(c.auto_intensity);
	zassert_false(c.beam);
	zassert_equal(c.n_modes, 4u);
	zassert_equal(c.battery_capacity, 7u);
	/* 0x57: 23 secondaries under the six-bit reading. */
	zassert_equal(c.n_secondaries, 23u);
	zassert_true(c.focus_incapable);
	zassert_false(c.intensity_capable);
	zassert_equal(c.std_modes, RADIANT_PROFILE_LIGHT_MODE_BIT(4) |
				   RADIANT_PROFILE_LIGHT_MODE_BIT(5) |
				   RADIANT_PROFILE_LIGHT_MODE_BIT(6) |
				   RADIANT_PROFILE_LIGHT_MODE_BIT(7));
	zassert_equal(c.light_types, 1u << RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT);
	zassert_equal(radiant_profile_light_decode_caps(varia_caps[2], &c), 0);
	zassert_equal(c.n_modes, 3u);
	zassert_equal(c.std_modes, RADIANT_PROFILE_LIGHT_MODE_BIT(4) |
				   RADIANT_PROFILE_LIGHT_MODE_BIT(6) |
				   RADIANT_PROFILE_LIGHT_MODE_BIT(7));
}

ZTEST(radiant_profile_light, test_cert_caps_mode_mask_spans_both_bytes)
{
	struct radiant_profile_light_caps c = {
		.light_index = 1u, .n_modes = 14u, .n_secondaries = 63u,
		.sync_brake = true, .intensity_capable = true,
	};
	struct radiant_profile_light_caps got;
	uint8_t body[8];

	for (uint8_t m = 1u; m <= 14u; m++) {
		c.std_modes |= RADIANT_PROFILE_LIGHT_MODE_BIT(m);
	}
	zassert_equal(radiant_profile_light_encode_caps(&c, body), 0);
	zassert_equal(body[4], 0xBFu);
	zassert_equal(body[5], 0xFEu);
	zassert_equal(body[6], 0xFFu);
	zassert_equal(radiant_profile_light_decode_caps(body, &got), 0);
	zassert_equal(got.std_modes, c.std_modes);
	zassert_true(got.sync_brake);
	c.std_modes |= RADIANT_PROFILE_LIGHT_MODE_BIT(0);
	zassert_equal(radiant_profile_light_encode_caps(&c, body), -EINVAL);
	c.std_modes &= (uint16_t)~RADIANT_PROFILE_LIGHT_MODE_BIT(0);
	c.n_secondaries = 64u;
	zassert_equal(radiant_profile_light_encode_caps(&c, body), -EINVAL);
	c.n_secondaries = 3u; /* 7.5.2: at least 4 */
	zassert_equal(radiant_profile_light_encode_caps(&c, body), -EINVAL);
	c.n_secondaries = 4u;
	zassert_equal(radiant_profile_light_encode_caps(&c, body), 0);
}

ZTEST(radiant_profile_light, test_sub_state_pairs)
{
	struct radiant_profile_light_sub_state s = {
		.light_index = 1u,
		.sub = {
			{.index = 3u, .light_type = RADIANT_PROFILE_LIGHT_TYPE_SIGNAL_LEFT,
			 .toggle = true, .high_beam = true, .mode = 11u, .intensity = 0x7Eu,
			 .battery_low = true},
			{.index = 4u, .light_type = RADIANT_PROFILE_LIGHT_TYPE_SIGNAL_RIGHT,
			 .mode = 13u, .intensity = 50u},
		},
	};
	static const uint8_t want[8] = {0x03, 0x01, 0xA3, 0x2E, 0xFE, 0x05, 0x34, 0x32};
	struct radiant_profile_light_sub_state got;
	uint8_t body[8];

	zassert_equal(radiant_profile_light_encode_sub_state(&s, body), 0);
	zassert_mem_equal(body, want, 8);
	zassert_equal(radiant_profile_light_decode_sub_state(body, &got), 0);
	zassert_equal(got.sub[0].index, 3u);
	zassert_equal(got.sub[1].index, 4u);
	zassert_equal(got.sub[1].mode, 13u);
	zassert_true(got.sub[0].battery_low);

	/* No sub-light A+1: bytes 5-7 zero (7.6.1 best practice). */
	s.sub[1].index = 0u;
	zassert_equal(radiant_profile_light_encode_sub_state(&s, body), 0);
	zassert_equal(body[5] | body[6] | body[7], 0u);
	zassert_equal(radiant_profile_light_decode_sub_state(body, &got), 0);
	zassert_equal(got.sub[1].index, 0u);

	s.sub[1].index = 2u; /* not A+1 */
	zassert_equal(radiant_profile_light_encode_sub_state(&s, body), -EINVAL);
	s.sub[1].index = 0u;
	s.sub[0].index = 4u; /* A is 1-3 */
	zassert_equal(radiant_profile_light_encode_sub_state(&s, body), -EINVAL);
	s.sub[0].index = 3u;
	s.sub[0].intensity = 101u; /* 0-100, 0x7E, 0x7F */
	zassert_equal(radiant_profile_light_encode_sub_state(&s, body), -EINVAL);
	s.sub[0].intensity = 0x7Fu;
	zassert_equal(radiant_profile_light_encode_sub_state(&s, body), 0);
	s.sub[0].mode = 20u;
	zassert_equal(radiant_profile_light_encode_sub_state(&s, body), -EINVAL);
	s.sub[0].mode = 11u;
	s.sub[0].light_type = 6u;
	zassert_equal(radiant_profile_light_encode_sub_state(&s, body), -EINVAL);
}

ZTEST(radiant_profile_light, test_sub_caps_and_sub_modes)
{
	struct radiant_profile_light_sub_caps c = {
		.light_index = 1u, .beam = true, .n_modes = 6u, .sub_index = 2u,
		.part_of_principal = true, .battery_capacity = 0xFFu,
		.std_modes = RADIANT_PROFILE_LIGHT_MODE_BIT(1) | RADIANT_PROFILE_LIGHT_MODE_BIT(14),
		.light_types = 0x01u,
	};
	static const uint8_t want4[8] = {0x04, 0x01, 0x1A, 0x0A, 0xFF, 0x02, 0x40, 0x01};
	static const uint8_t want6[8] = {0x06, 0x01, 0x02, 0x00, 0x00, 0x00, 0x01, 0x80};
	struct radiant_profile_light_sub_caps got;
	uint8_t body[8];
	uint8_t li;
	uint8_t si;
	uint16_t cm;

	zassert_equal(radiant_profile_light_encode_sub_caps(&c, body), 0);
	zassert_mem_equal(body, want4, 8);
	zassert_equal(radiant_profile_light_decode_sub_caps(body, &got), 0);
	zassert_equal(got.sub_index, 2u);
	zassert_true(got.part_of_principal);
	zassert_equal(got.std_modes, c.std_modes);
	c.sub_index = 5u;
	zassert_equal(radiant_profile_light_encode_sub_caps(&c, body), -EINVAL);

	/* Custom modes 48 and 63. */
	zassert_equal(radiant_profile_light_encode_sub_modes(1u, 2u, 0x8001u, body), 0);
	zassert_mem_equal(body, want6, 8);
	zassert_equal(radiant_profile_light_decode_sub_modes(body, &li, &si, &cm), 0);
	zassert_equal(si, 2u);
	zassert_equal(cm, 0x8001u);
	zassert_equal(radiant_profile_light_encode_sub_modes(1u, 0u, 0u, body), -EINVAL);
}

ZTEST(radiant_profile_light, test_spec_mode_pattern_example)
{
	/* 7.8.6.1: "medium flash, bright flash (twice as long), off", rotated
	 * to end lit: O O O M O H H => byte 5 0x80, byte 6 0x3C, byte 7 0x00. */
	struct radiant_profile_light_mode_desc m = {
		.light_index = 1u, .mode = 48u,
		.pattern = RADIANT_PROFILE_LIGHT_PATTERN_DEFINED, .segment_10ms = 5u,
		.seg = {0, 0, 0, 2, 0, 3, 3},
	};
	struct radiant_profile_light_mode_desc got;
	uint8_t body[8];

	zassert_equal(radiant_profile_light_encode_mode(&m, body), 0);
	zassert_equal(body[2], 0xB0u);
	zassert_equal(body[5], 0x80u);
	zassert_equal(body[6], 0x3Cu);
	zassert_equal(body[7], 0x00u);
	zassert_equal(radiant_profile_light_mode_segments(&m), 7u);
	zassert_equal(radiant_profile_light_decode_mode(body, &got), 0);
	zassert_mem_equal(got.seg, m.seg, sizeof(m.seg));
	zassert_equal(got.pattern, RADIANT_PROFILE_LIGHT_PATTERN_DEFINED);
	zassert_equal(got.segment_10ms, 5u);
}

ZTEST(radiant_profile_light, test_beacon_pattern_is_rotated_to_end_lit)
{
	/* A one-in-twelve beacon flash is written "off x11, high", not
	 * "high, off x11": the latter would read back as a 1-segment steady. */
	struct radiant_profile_light_mode_desc m = {
		.light_index = 1u, .mode = 63u, .colour = 3u,
		.pattern = RADIANT_PROFILE_LIGHT_PATTERN_DEFINED, .segment_10ms = 10u,
		.seg = {[11] = RADIANT_PROFILE_LIGHT_LEVEL_HIGH},
	};
	uint8_t body[8];

	zassert_equal(radiant_profile_light_encode_mode(&m, body), 0);
	zassert_equal(radiant_profile_light_mode_segments(&m), 12u);
	zassert_equal(body[7], 0xC0u);
	zassert_equal(body[4], 0x60u);

	memset(m.seg, 0, sizeof(m.seg));
	m.seg[0] = RADIANT_PROFILE_LIGHT_LEVEL_HIGH;
	zassert_equal(radiant_profile_light_mode_segments(&m), 1u);
}

ZTEST(radiant_profile_light, test_cert_mode_rejects)
{
	struct radiant_profile_light_mode_desc m = {
		.light_index = 1u, .mode = 50u,
		.pattern = RADIANT_PROFILE_LIGHT_PATTERN_DEFINED, .segment_10ms = 0u,
		.seg = {3},
	};
	uint8_t body[8];

	zassert_equal(radiant_profile_light_encode_mode(&m, body), -EINVAL, "segment time 0");
	m.segment_10ms = 1u;
	zassert_equal(radiant_profile_light_encode_mode(&m, body), 0);
	m.seg[0] = 0u;
	zassert_equal(radiant_profile_light_encode_mode(&m, body), -EINVAL, "all off");
	m.pattern = 3u;
	zassert_equal(radiant_profile_light_encode_mode(&m, body), -EINVAL, "reserved pattern");
	m.pattern = RADIANT_PROFILE_LIGHT_PATTERN_STEADY;
	m.segment_10ms = 0u;
	zassert_equal(radiant_profile_light_encode_mode(&m, body), 0, "steady needs no segments");
	m.seg[3] = 4u;
	zassert_equal(radiant_profile_light_encode_mode(&m, body), -EINVAL);
	m.seg[3] = 0u;
	m.mode = 20u; /* reserved mode number */
	zassert_equal(radiant_profile_light_encode_mode(&m, body), -EINVAL);
	m.mode = 50u;
	m.colour = 5u; /* colours 4-6 reserved */
	zassert_equal(radiant_profile_light_encode_mode(&m, body), -EINVAL);
	m.colour = 7u;
	zassert_equal(radiant_profile_light_encode_mode(&m, body), 0);
}

ZTEST(radiant_profile_light, test_ident_pages)
{
	struct radiant_profile_light_ident id = {
		.light_index = 2u, .hw_revision = 0x0Au, .manufacturer_id = 0x0001u,
		.model_number = 0x0E08u, .sw_supplemental = 0xFFu, .sw_main = 0x28u,
		.serial_number = 0xCD0FE825u,
	};
	static const uint8_t want16[8] = {0x10, 0x02, 0x00, 0x0A, 0x01, 0x00, 0x08, 0x0E};
	static const uint8_t want17[8] = {0x11, 0x02, 0xFF, 0x28, 0x25, 0xE8, 0x0F, 0xCD};
	struct radiant_profile_light_ident got;
	uint8_t body[8];

	zassert_equal(radiant_profile_light_encode_mfr(&id, body), 0);
	zassert_mem_equal(body, want16, 8);
	memset(&got, 0, sizeof(got));
	zassert_equal(radiant_profile_light_decode_ident(body, &got), 0);
	zassert_equal(got.model_number, 0x0E08u);
	zassert_equal(radiant_profile_light_encode_product(&id, body), 0);
	zassert_mem_equal(body, want17, 8);
	zassert_equal(radiant_profile_light_decode_ident(body, &got), 0);
	zassert_equal(got.serial_number, 0xCD0FE825u);
	zassert_equal(got.sw_main, 0x28u);
	body[0] = 0x50u;
	zassert_equal(radiant_profile_light_decode_ident(body, &got), -EINVAL);
}

ZTEST(radiant_profile_light, test_main_id_and_supplement)
{
	static const uint8_t want18[8] = {0x12, 0xFF, 0xFF, 0xFF, 0xFF, 0x8A, 0x64, 0x75};
	static const uint8_t want19[8] = {0x13, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4B};
	uint8_t body[8];
	uint16_t dev;
	uint8_t tt;
	uint8_t li;
	uint8_t si;
	uint8_t pct;

	zassert_equal(radiant_profile_light_encode_main_id(25738u, 0x75u, body), 0);
	zassert_mem_equal(body, want18, 8);
	zassert_equal(radiant_profile_light_decode_main_id(body, &dev, &tt), 0);
	zassert_equal(dev, 25738u);
	zassert_equal(tt, 0x75u);
	zassert_equal(radiant_profile_light_to_shared(body), -EINVAL, "page 18 has no index");

	zassert_equal(radiant_profile_light_encode_supplement(1u, 0u, 75u, body), 0);
	zassert_mem_equal(body, want19, 8);
	zassert_equal(radiant_profile_light_decode_supplement(body, &li, &si, &pct), 0);
	zassert_equal(pct, 75u);
	zassert_equal(radiant_profile_light_encode_supplement(1u, 0u, 0xFFu, body), 0);
	zassert_equal(radiant_profile_light_encode_supplement(1u, 0u, 101u, body), -EINVAL);
	zassert_equal(radiant_profile_light_encode_supplement(1u, 5u, 50u, body), -EINVAL);
}

/* The Edge's two Connect commands for a RearVue 820 network (main light
 * 25738, broadcast tt 0x75): byte 7 is the SHARED tt, 0x76. */
static const uint8_t varia_connect[][8] = {
	{0x21, 0x01, 0x01, 0x04, 0x58, 0x8A, 0x64, 0x76},
	{0x21, 0x02, 0xFF, 0x04, 0x58, 0x8A, 0x64, 0x76},
};

ZTEST(radiant_profile_light, test_varia_connect_reencodes)
{
	struct radiant_profile_light_connect c;
	uint8_t body[8];

	for (size_t i = 0; i < ARRAY_SIZE(varia_connect); i++) {
		zassert_equal(radiant_profile_light_decode_connect(varia_connect[i], &c), 0);
		zassert_equal(radiant_profile_light_encode_connect(&c, body), 0, "frame %zu", i);
		zassert_mem_equal(body, varia_connect[i], 8, "frame %zu", i);
	}
	zassert_equal(radiant_profile_light_decode_connect(varia_connect[0], &c), 0);
	zassert_equal(c.light_index, RADIANT_PROFILE_LIGHT_INDEX_MAIN);
	zassert_equal(c.n_secondaries, 1u);
	zassert_equal(c.controller_id, 4u);
	zassert_equal(c.sub_index, 0u);
	zassert_equal(c.state, RADIANT_PROFILE_LIGHT_CONNECT_STATE_STEADY);
	zassert_equal(c.light_type, RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT);
	zassert_equal(c.main_device, 25738u);
	zassert_equal(c.main_trans & 0x0Fu, RADIANT_PROFILE_LIGHT_SHARED_TT_LSN);

	c.light_index = 0u;
	zassert_equal(radiant_profile_light_encode_connect(&c, body), -EINVAL);
	c.light_index = RADIANT_PROFILE_LIGHT_INDEX_NO_CHANGE;
	zassert_equal(radiant_profile_light_encode_connect(&c, body), 0);
	c.n_secondaries = 63u;
	zassert_equal(radiant_profile_light_encode_connect(&c, body), -EINVAL);
	c.n_secondaries = 0u; /* 1-62 or 0xFF */
	zassert_equal(radiant_profile_light_encode_connect(&c, body), -EINVAL);
	c.n_secondaries = 1u;
	c.light_type = 1u;
	zassert_equal(radiant_profile_light_encode_connect(&c, body), -EINVAL);
}

/* The Edge's Light Settings commands: low beam + mode 4 to light 1 and 2,
 * then beam off to 1, 2 and every light (index 0, type 15). */
static const uint8_t varia_settings[][8] = {
	{0x22, 0x01, 0x28, 0x80, 0x04, 0x10, 0x12, 0xFF},
	{0x22, 0x02, 0x28, 0x81, 0x04, 0x10, 0x12, 0xFF},
	{0x22, 0x01, 0xF8, 0x82, 0x04, 0x10, 0x01, 0xFF},
	{0x22, 0x02, 0xF8, 0x83, 0x04, 0x10, 0x01, 0xFF},
	{0x22, 0x00, 0xF8, 0x84, 0x04, 0x10, 0x01, 0xFF},
};

ZTEST(radiant_profile_light, test_varia_settings_reencode)
{
	struct radiant_profile_light_settings s;
	uint8_t body[8];

	for (size_t i = 0; i < ARRAY_SIZE(varia_settings); i++) {
		zassert_equal(radiant_profile_light_decode_settings(varia_settings[i], &s), 0);
		zassert_equal(radiant_profile_light_encode_settings(&s, body), 0, "frame %zu", i);
		zassert_mem_equal(body, varia_settings[i], 8, "frame %zu", i);
	}
	zassert_equal(radiant_profile_light_decode_settings(varia_settings[0], &s), 0);
	zassert_true(s.all_sublights);
	zassert_equal(s.light_type, RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT);
	zassert_equal(s.seq, 0x80u);
	zassert_equal(s.controller_id, 4u);
	zassert_true(s.keep_focus);
	zassert_false(s.adjust_intensity);
	zassert_equal(s.beam, RADIANT_PROFILE_LIGHT_BEAM_LOW);
	zassert_equal(s.mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_40);
	zassert_equal(radiant_profile_light_decode_settings(varia_settings[4], &s), 0);
	zassert_equal(s.light_index, 0u);
	zassert_equal(s.light_type, RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY);
	zassert_equal(s.beam, RADIANT_PROFILE_LIGHT_BEAM_OFF);
	zassert_equal(s.mode, 0u);
}

ZTEST(radiant_profile_light, test_cert_settings_rejects)
{
	struct radiant_profile_light_settings s = {.light_index = 1u, .light_type = 2u};
	uint8_t body[8];

	zassert_equal(radiant_profile_light_encode_settings(&s, body), 0);
	for (uint8_t t = 8u; t <= 14u; t++) {
		s.light_type = t;
		zassert_equal(radiant_profile_light_encode_settings(&s, body), -EINVAL);
	}
	s.light_type = 1u;
	zassert_equal(radiant_profile_light_encode_settings(&s, body), -EINVAL);
	s.light_type = 3u;
	zassert_equal(radiant_profile_light_encode_settings(&s, body), 0);
	s.auto_setting = 3u;
	zassert_equal(radiant_profile_light_encode_settings(&s, body), -EINVAL);
	s.auto_setting = 0u;
	s.mode = 20u;
	zassert_equal(radiant_profile_light_encode_settings(&s, body), -EINVAL);
}

ZTEST(radiant_profile_light, test_disconnect_and_decimation)
{
	static const uint8_t want32[8] = {0x20, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
	static const uint8_t want35[8] = {0x23, 0xFF, 0xFF, 0xFF, 0xFF, 0x30, 0x75, 0x01};
	uint8_t body[8];
	uint8_t li;
	uint8_t id;
	uint16_t ms;
	uint8_t rate;

	zassert_equal(radiant_profile_light_encode_disconnect(0u, 4u, body), 0);
	zassert_mem_equal(body, want32, 8);
	zassert_equal(radiant_profile_light_decode_disconnect(body, &li, &id), 0);
	zassert_equal(id, 4u);
	zassert_equal(radiant_profile_light_encode_decimation(30000u, 1u, body), 0);
	zassert_mem_equal(body, want35, 8);
	zassert_equal(radiant_profile_light_decode_decimation(body, &ms, &rate), 0);
	zassert_equal(ms, 30000u);
	zassert_equal(rate, 1u);
	zassert_equal(radiant_profile_light_encode_decimation(1u, 2u, body), -EINVAL);
}

ZTEST(radiant_profile_light, test_varia_request_and_shared_exchange)
{
	/* The Edge asking for common page 80 until acknowledged. */
	static const uint8_t edge_req[8] = {0x46, 0xFF, 0xFF, 0xFF, 0xFF, 0x80, 0x50, 0x01};
	/* RearVue 820 -> RTL515 on the shared channel (0x24), and the reply. */
	uint8_t rv_req[8] = {0x02, 0x46, 0xFF, 0xFF, 0xFF, 0x01, 0x01, 0x01};
	uint8_t reply[8] = {0x02, 0x01, 0x2A, 0x08, 0x04, 0xFF, 0x10, 0x1A};
	struct radiant_profile_light_state s;
	uint8_t body[8];
	uint8_t li;
	uint8_t page;
	uint8_t d1;
	uint8_t resp;

	zassert_equal(radiant_profile_light_encode_request(0xFFu, 0x50u, 0xFFu, 0x80u, body), 0);
	zassert_mem_equal(body, edge_req, 8);
	zassert_equal(radiant_profile_light_decode_request(edge_req, &li, &page, &d1, &resp), 0);
	zassert_equal(page, 0x50u);
	zassert_equal(resp, 0x80u);

	radiant_profile_light_from_shared(rv_req);
	zassert_equal(radiant_profile_light_decode_request(rv_req, &li, &page, &d1, &resp), 0);
	zassert_equal(li, 2u);
	zassert_equal(page, RADIANT_PROFILE_LIGHT_PAGE_STATE);
	zassert_equal(resp, 1u);

	radiant_profile_light_from_shared(reply);
	zassert_mem_equal(reply, varia_state[3], 8, "the main light relays it unchanged");
	zassert_equal(radiant_profile_light_decode_state(reply, &s), 0);
	zassert_equal(radiant_profile_light_to_shared(reply), 0);
	zassert_equal(reply[0], 0x02u);
	zassert_equal(reply[1], RADIANT_PROFILE_LIGHT_PAGE_STATE);

	zassert_equal(radiant_profile_light_encode_request(1u, 5u, 48u, 0u, body), -EINVAL);
	body[5] = 0u;
	zassert_equal(radiant_profile_light_decode_request(body, &li, &page, &d1, &resp), -EINVAL);
}

ZTEST_SUITE(radiant_profile_light, NULL, NULL, NULL, NULL, NULL);
