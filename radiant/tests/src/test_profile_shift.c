/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_profile_shift.c - ANT+ Shifting 0x22: page codecs and the leader.
 * Vectors mirror tools/test_ant_pages.py's TestShiftingPages. The "cert_"
 * cases are the wire-level steps of the Shifting 2 certification test
 * instructions (Leader Rev 4 steps 15-17 and 20-37; Follower Rev 3 support
 * detection); the "spec_" cases are rules from Shifting Rev 2.
 */

#include <zephyr/ztest.h>

#include <string.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_shift.h>

static struct radiant_profile_shift sh;

static void cfg_full(struct radiant_profile_shift_cfg *c)
{
	memset(c, 0, sizeof(*c));
	c->api_level = 1u;
	c->events = true;
	c->functions = true;
	c->trim = true;
	c->n_components = 3u;
	c->comp[0].component_id = RADIANT_PROFILE_SHIFT_COMP_SYSTEM;
	c->comp[0].id = (struct radiant_profile_common_id){1u, 255u, 100u, 10u, 0xFFu, 0x11111111u};
	c->comp[1].component_id = RADIANT_PROFILE_SHIFT_COMP_REAR_DERAILLEUR;
	c->comp[1].id = (struct radiant_profile_common_id){2u, 255u, 200u, 20u, 0xFFu, 0x22222222u};
	c->comp[1].has_battery = true;
	c->comp[1].battery.status = RADIANT_PROFILE_COMMON_BATTERY_GOOD;
	c->comp[1].battery.coarse_voltage = 7u;
	c->comp[2].component_id = RADIANT_PROFILE_SHIFT_COMP_RIGHT_SHIFTER;
	c->comp[2].id = (struct radiant_profile_common_id){3u, 255u, 300u, 30u, 0xFFu, 0x33333333u};
	c->comp[2].has_battery = true;
	c->comp[2].battery.status = RADIANT_PROFILE_COMMON_BATTERY_LOW;
	c->comp[2].battery.coarse_voltage = 2u;
}

static void start_full(void)
{
	struct radiant_profile_shift_cfg c;

	cfg_full(&c);
	zassert_equal(radiant_profile_shift_init(&sh, &c), 0);
}

/* Count what the next n slots carry, by page number. */
static void run(unsigned int n, unsigned int counts[256])
{
	uint8_t body[8];

	memset(counts, 0, 256u * sizeof(counts[0]));
	for (unsigned int i = 0u; i < n; i++) {
		zassert_not_equal(radiant_profile_shift_next(&sh, body),
				  RADIANT_PROFILE_SLOT_IDLE);
		counts[body[0]]++;
	}
}

static uint8_t next_page(uint8_t *body)
{
	zassert_not_equal(radiant_profile_shift_next(&sh, body), RADIANT_PROFILE_SLOT_IDLE);
	return body[0];
}

/* ── Codecs ──────────────────────────────────────────────────────────── */

ZTEST(radiant_profile_shift, test_status_bit_placement)
{
	static const uint8_t want[8] = {0x01, 0x07, 0xF3, 0x4A, 0x6C, 0x21, 0x43, 0x65};
	struct radiant_profile_shift_status s = {
		.event_count = 7u, .trim_seq = 3u,
		.gear_rear = 10u, .gear_front = 2u, .total_rear = 12u, .total_front = 3u,
		.invalid_in_rear = 1u, .invalid_out_rear = 2u,
		.invalid_in_front = 3u, .invalid_out_front = 4u,
		.fail_rear = 5u, .fail_front = 6u,
	};
	struct radiant_profile_shift_status got;
	uint8_t body[8];

	zassert_equal(radiant_profile_shift_encode_status(&s, body), 0);
	zassert_mem_equal(body, want, 8);
	zassert_equal(radiant_profile_shift_decode_status(body, &got), 0);
	zassert_mem_equal(&got, &s, sizeof(s));
}

ZTEST(radiant_profile_shift, test_spec_status_gear_rule)
{
	struct radiant_profile_shift_status s = {0};
	uint8_t body[8];

	s.total_rear = 12u;
	s.gear_rear = 12u; /* must be below the total */
	zassert_equal(radiant_profile_shift_encode_status(&s, body), -EINVAL);
	s.gear_rear = RADIANT_PROFILE_SHIFT_GEAR_REAR_UNKNOWN; /* 31 is always legal */
	s.gear_front = RADIANT_PROFILE_SHIFT_GEAR_FRONT_UNKNOWN;
	zassert_equal(radiant_profile_shift_encode_status(&s, body), 0);
	s.total_rear = 0u; /* unknown total: any gear */
	s.gear_rear = 20u;
	zassert_equal(radiant_profile_shift_encode_status(&s, body), 0);
	s.invalid_in_rear = 16u; /* a nibble */
	zassert_equal(radiant_profile_shift_encode_status(&s, body), -EINVAL);
}

ZTEST(radiant_profile_shift, test_spec_status_reserved_not_interpreted)
{
	static const uint8_t in[8] = {0x01, 0x00, 0x0F, 0x00, 0x00, 0x00, 0x00, 0x00};
	struct radiant_profile_shift_status got;

	/* Byte 2 high nibble is reserved: 0x0F there decodes like 0xFF. */
	zassert_equal(radiant_profile_shift_decode_status(in, &got), 0);
	zassert_equal(got.trim_seq, 0x0Fu);
}

ZTEST(radiant_profile_shift, test_events_round_trip_and_reserved)
{
	static const uint8_t want[8] = {0x02, 0x09, 0x3F, 0x12, 0x28, 0x00, 0x00, 0x00};
	struct radiant_profile_shift_events e = {0};
	struct radiant_profile_shift_events got;
	uint8_t body[8];

	e.event_count = 9u;
	e.ev[0] = (struct radiant_profile_shift_event){3u, 15u};
	e.ev[1] = (struct radiant_profile_shift_event){1u, 2u};
	e.ev[2] = (struct radiant_profile_shift_event){2u, 8u};
	zassert_equal(radiant_profile_shift_encode_events(&e, body), 0);
	zassert_mem_equal(body, want, 8);
	zassert_equal(radiant_profile_shift_decode_events(body, &got), 0);
	zassert_mem_equal(&got, &e, sizeof(e));

	/* Reserved combinations: never encoded, flagged on decode. */
	e.ev[3] = (struct radiant_profile_shift_event){0u, 9u};
	zassert_equal(radiant_profile_shift_encode_events(&e, body), -EINVAL);
	e.ev[3] = (struct radiant_profile_shift_event){3u, 1u};
	zassert_equal(radiant_profile_shift_encode_events(&e, body), -EINVAL);
	zassert_false(radiant_profile_shift_event_valid(0u, 15u));
	zassert_false(radiant_profile_shift_event_valid(3u, 8u));
	zassert_true(radiant_profile_shift_event_valid(3u, 0u));
	zassert_true(radiant_profile_shift_event_valid(2u, 1u));

	/* Reserved bits 6-7 are not interpreted. */
	body[2] = 0xFFu;
	zassert_equal(radiant_profile_shift_decode_events(body, &got), 0);
	zassert_equal(got.ev[0].type, 3u);
	zassert_equal(got.ev[0].id, 15u);
}

ZTEST(radiant_profile_shift, test_functions_nibbles_and_unused_bit)
{
	static const uint8_t want[8] = {0x03, 0xE2, 0x84, 0x00, 0xE0, 0x00, 0x00, 0x00};
	struct radiant_profile_shift_functions f = {0};
	struct radiant_profile_shift_functions got;
	uint8_t body[8];

	f.flags[0] = RADIANT_PROFILE_SHIFT_FS_SINGLE;
	f.flags[1] = RADIANT_PROFILE_SHIFT_FS_MASK;
	f.flags[2] = RADIANT_PROFILE_SHIFT_FS_DOUBLE;
	f.flags[3] = RADIANT_PROFILE_SHIFT_FS_LONG;
	f.flags[7] = RADIANT_PROFILE_SHIFT_FS_MASK;
	zassert_equal(radiant_profile_shift_encode_functions(&f, body), 0);
	zassert_mem_equal(body, want, 8);
	/* Bit 0 is "unused - ignore": set on the air, masked on decode. */
	body[1] |= 0x11u;
	zassert_equal(radiant_profile_shift_decode_functions(body, &got), 0);
	zassert_mem_equal(&got, &f, sizeof(f));
	f.flags[4] = 0x01u;
	zassert_equal(radiant_profile_shift_encode_functions(&f, body), -EINVAL);
}

ZTEST(radiant_profile_shift, test_trim_round_trip_and_bounds)
{
	static const uint8_t want[8] = {0x04, 0x05, 0x1E, 0x0A, 0x0F, 0x0A, 0x00, 0x00};
	struct radiant_profile_shift_trim t = {5u, 30u, 10u, 15u, 10u};
	struct radiant_profile_shift_trim got;
	uint8_t body[8];

	zassert_equal(radiant_profile_shift_encode_trim(&t, body), 0);
	zassert_mem_equal(body, want, 8);
	zassert_equal(radiant_profile_shift_decode_trim(body, &got), 0);
	zassert_mem_equal(&got, &t, sizeof(t));
	t.trim_front = 11u; /* above its outboard-most index */
	zassert_equal(radiant_profile_shift_encode_trim(&t, body), -EINVAL);
}

ZTEST(radiant_profile_shift, test_api_page)
{
	static const uint8_t want[8] = {0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0xFF, 0xFF};
	uint8_t body[8];
	uint8_t type;
	uint32_t level;

	zassert_equal(radiant_profile_shift_encode_api(0u, 1u, body), 0);
	zassert_mem_equal(body, want, 8);
	zassert_equal(radiant_profile_shift_decode_api(body, &type, &level), 0);
	zassert_equal(type, 0u);
	zassert_equal(level, 1u);
	zassert_equal(radiant_profile_shift_encode_api(2u, 1u, body), -EINVAL);
}

ZTEST(radiant_profile_shift, test_common_78_79)
{
	static const uint8_t want78[8] = {0x4E, 0xFF, 0x23, 0x02, 0xFF, 0x00, 0xC8, 0x00};
	static const uint8_t want79[8] = {0x4F, 0x23, 0xFF, 0x14, 0x22, 0x22, 0x22, 0x22};
	struct radiant_profile_common_id id = {2u, 255u, 200u, 20u, 0xFFu, 0x22222222u};
	struct radiant_profile_common_multi m;
	uint8_t body[8];

	zassert_equal(radiant_profile_common_78(&id, 3u, 2u, body), 0);
	zassert_mem_equal(body, want78, 8);
	memset(&m, 0, sizeof(m));
	zassert_equal(radiant_profile_common_decode_78(body, &m), 0);
	zassert_equal(m.count, 3u);
	zassert_equal(m.component, 2u);
	zassert_equal(m.id.model_number, 200u);
	zassert_equal(radiant_profile_common_79(&id, 3u, 2u, body), 0);
	zassert_mem_equal(body, want79, 8);
	zassert_equal(radiant_profile_common_decode_79(body, &m), 0);
	zassert_equal(m.id.serial_number, 0x22222222u);
	zassert_equal(m.id.sw_revision_main, 20u);
	/* Count 0: both nibbles unused, 0xFF. */
	zassert_equal(radiant_profile_common_78(&id, 0u, 9u, body), 0);
	zassert_equal(body[2], 0xFFu);
	zassert_equal(radiant_profile_common_79(&id, 16u, 0u, body), -EINVAL);
}

/* ── The leader ──────────────────────────────────────────────────────── */

ZTEST(radiant_profile_shift, test_init_rejects_level0_with_level1_pages)
{
	struct radiant_profile_shift_cfg c;

	cfg_full(&c);
	c.api_level = 0u;
	zassert_equal(radiant_profile_shift_init(&sh, &c), -EINVAL);
	c.events = c.functions = c.trim = false;
	zassert_equal(radiant_profile_shift_init(&sh, &c), 0);
	c.n_components = 0u;
	zassert_equal(radiant_profile_shift_init(&sh, &c), -EINVAL);
}

ZTEST(radiant_profile_shift, test_level0_sends_only_level0_pages)
{
	struct radiant_profile_shift_cfg c;
	unsigned int counts[256];
	uint8_t body[8];

	cfg_full(&c);
	c.api_level = 0u;
	c.events = c.functions = c.trim = false;
	zassert_equal(radiant_profile_shift_init(&sh, &c), 0);
	run(1210u, counts);
	zassert_equal(counts[0x02] + counts[0x03] + counts[0x04] + counts[0x05], 0u);
	zassert_true(counts[0x01] > 1000u);
	zassert_equal(counts[0x4E], 10u);
	zassert_equal(counts[0x4F], 10u);
	/* Page 1's trim nibble says "undefined" without page 4. */
	zassert_equal(next_page(body), 0x01u);
	zassert_equal(body[2] & 0x0Fu, 0x0Fu);

	/* Follower Rev 3: a request for page 5 gets no answer at level 0, so the
	 * follower assumes level 0. */
	static const uint8_t req5[8] = {0x46, 0xFF, 0xFF, 0x00, 0xFF, 0x02, 0x05, 0x01};

	zassert_equal(radiant_profile_shift_rx(&sh, req5), -ENOTSUP);
}

ZTEST(radiant_profile_shift, test_level1_cadence)
{
	unsigned int counts[256];

	start_full();
	run(RADIANT_PROFILE_SHIFT_BATTERY_EVERY * 4u, counts);
	/* Page 2 about one data slot in four, page 5 one in 60. */
	zassert_within(counts[0x02], 240u, 6u, "%u", counts[0x02]);
	zassert_within(counts[0x05], 16u, 1u, "%u", counts[0x05]);
	zassert_within(counts[0x52], 4u, 1u, "%u", counts[0x52]);
	zassert_equal(counts[0x03] + counts[0x04], 0u, "3/4 are on change only");
	zassert_equal(counts[0x50] + counts[0x51], 0u, "78/79 replace 80/81");
}

ZTEST(radiant_profile_shift, test_cert_full_gear_range)
{
	/* Leader Rev 4 steps 15-17: shift through the range, then try past both
	 * ends; the gear never leaves the range and the invalid counts move. */
	struct radiant_profile_shift_status s = {0};
	uint8_t body[8];
	uint8_t last_count;

	start_full();
	s.total_rear = 12u;
	s.total_front = 2u;
	for (uint8_t g = 0u; g < 12u; g++) {
		s.gear_rear = g;
		zassert_equal(radiant_profile_shift_set_status(&sh, &s), 1);
		zassert_equal(next_page(body), 0x01u);
		zassert_equal(body[3] & 0x1Fu, g);
	}
	last_count = body[1];
	/* Past the outboard-most: same gear, invalid outboard count +1. */
	s.invalid_out_rear = 1u;
	zassert_equal(radiant_profile_shift_set_status(&sh, &s), 1);
	zassert_equal(next_page(body), 0x01u);
	zassert_equal(body[1], (uint8_t)(last_count + 1u));
	zassert_equal(body[5] >> 4, 1u);
	zassert_equal(body[3] & 0x1Fu, 11u);
	/* Front, past the inboard-most. */
	s.invalid_in_front = 1u;
	zassert_equal(radiant_profile_shift_set_status(&sh, &s), 1);
	/* No change, no count. */
	zassert_equal(radiant_profile_shift_set_status(&sh, &s), 0);
	/* A gear at the total is refused and changes nothing. */
	s.gear_rear = 12u;
	zassert_equal(radiant_profile_shift_set_status(&sh, &s), -EINVAL);
}

ZTEST(radiant_profile_shift, test_spec_event_count_wraps)
{
	struct radiant_profile_shift_status s = {0};
	uint8_t body[8];

	start_full();
	s.total_rear = 12u;
	for (unsigned int i = 0u; i < 256u; i++) {
		s.gear_rear = (uint8_t)(i % 2u);
		zassert_equal(radiant_profile_shift_set_status(&sh, &s), 1);
	}
	zassert_equal(next_page(body), 0x01u);
	zassert_equal(body[1], 0u, "256 changes wrap the u8 back to 0");
}

ZTEST(radiant_profile_shift, test_cert_function_sets_and_events)
{
	/* Leader Rev 4 steps 20-24: disable all, enable all with every press
	 * type, then trigger every function set. */
	struct radiant_profile_shift_functions f = {0};
	struct radiant_profile_shift_events got;
	uint8_t body[8];
	unsigned int threes = 0u;

	start_full();
	for (unsigned int i = 0u; i < RADIANT_PROFILE_SHIFT_FUNCTION_SETS; i++) {
		f.flags[i] = RADIANT_PROFILE_SHIFT_FS_MASK;
	}
	zassert_equal(radiant_profile_shift_set_functions(&sh, &f), 1);
	zassert_equal(radiant_profile_shift_set_functions(&sh, &f), 0);

	/* The configuration-changed event goes first, then page 3 x4. */
	zassert_equal(next_page(body), 0x02u);
	zassert_equal(radiant_profile_shift_decode_events(body, &got), 0);
	zassert_equal(got.ev[0].type, RADIANT_PROFILE_SHIFT_EVENT_SYSTEM);
	zassert_equal(got.ev[0].id, RADIANT_PROFILE_SHIFT_EVENT_ID_CONFIG_CHANGED);
	for (unsigned int i = 0u; i < 8u; i++) {
		threes += (next_page(body) == 0x03u) ? 1u : 0u;
	}
	zassert_equal(threes, RADIANT_PROFILE_SHIFT_CHANGE_COPIES);

	for (uint8_t fs = 1u; fs <= 8u; fs++) {
		for (uint8_t type = 0u; type <= 2u; type++) {
			zassert_equal(radiant_profile_shift_add_event(&sh, type, fs), 0);
		}
	}
	zassert_equal(next_page(body), 0x02u);
	zassert_equal(radiant_profile_shift_decode_events(body, &got), 0);
	zassert_equal(got.event_count, 25u);
	zassert_equal(got.ev[0].id, 8u);
	zassert_equal(got.ev[0].type, 2u);
	zassert_equal(got.ev[4].id, 7u);
	zassert_equal(got.ev[4].type, 1u);
	zassert_equal(radiant_profile_shift_add_event(&sh, 3u, 15u), 0);
	zassert_equal(radiant_profile_shift_add_event(&sh, 0u, 0u), -EINVAL);
	zassert_equal(radiant_profile_shift_add_event(&sh, 3u, 2u), -EINVAL);
}

ZTEST(radiant_profile_shift, test_cert_trim_range)
{
	/* Leader Rev 4 step 26: trim both derailleurs from inboard-most to
	 * outboard-most. The sequence number moves in step in pages 1 and 4 and
	 * page 1's event count does not. */
	struct radiant_profile_shift_trim t = {0u, 4u, 2u, 0u, 0u};
	struct radiant_profile_shift_trim got;
	uint8_t body[8];
	uint8_t count0;

	start_full();
	zassert_equal(next_page(body), 0x01u);
	count0 = body[1];
	zassert_equal(body[2] & 0x0Fu, 0u);
	for (unsigned int i = 1u; i <= 6u; i++) {
		t.trim_rear = (uint8_t)((i <= 4u) ? i : 4u);
		t.trim_front = (uint8_t)((i <= 4u) ? 0u : i - 4u);
		zassert_equal(radiant_profile_shift_set_trim(&sh, &t), 1);
		zassert_equal(next_page(body), 0x04u);
		zassert_equal(radiant_profile_shift_decode_trim(body, &got), 0);
		zassert_equal(got.trim_seq, i);
		zassert_equal(got.trim_rear, t.trim_rear);
		zassert_equal(got.trim_front, t.trim_front);
	}
	/* Drain page 4 copies, then page 1 carries the same nibble. */
	for (unsigned int i = 0u; i < 3u; i++) {
		zassert_equal(next_page(body), 0x04u);
	}
	while (next_page(body) != 0x01u) {
	}
	zassert_equal(body[2] & 0x0Fu, 6u);
	zassert_equal(body[1], count0);
	t.trim_front = 3u; /* past the outboard-most */
	zassert_equal(radiant_profile_shift_set_trim(&sh, &t), -EINVAL);
}

ZTEST(radiant_profile_shift, test_trim_seq_wraps_at_16)
{
	struct radiant_profile_shift_trim t = {0u, 1u, 0u, 0u, 0u};

	start_full();
	for (unsigned int i = 0u; i < 16u; i++) {
		t.trim_rear = (uint8_t)((i + 1u) % 2u);
		zassert_equal(radiant_profile_shift_set_trim(&sh, &t), 1);
	}
	zassert_equal(sh.trim.trim_seq, 0u);
	zassert_equal(sh.status.trim_seq, 0u);
}

ZTEST(radiant_profile_shift, test_cert_multi_component_info_and_battery)
{
	/* Leader Rev 4 steps 28-37: after 10 minutes every component's 78 and
	 * 79 has been seen, and the regular page 82 is the lowest battery. */
	uint8_t body[8];
	bool seen78[16] = {false};
	bool seen79[16] = {false};
	unsigned int n82 = 0u;

	start_full();
	for (unsigned int i = 0u; i < 2400u; i++) { /* 10 min at 4 Hz */
		(void)next_page(body);
		if (body[0] == 0x4Eu) {
			seen78[body[2] >> 4] = true;
			zassert_equal(body[2] & 0x0Fu, 3u);
		} else if (body[0] == 0x4Fu) {
			seen79[body[1] >> 4] = true;
		} else if (body[0] == 0x52u) {
			n82++;
			/* 2 batteries (the system component has none), id 4. */
			zassert_equal(body[2], 0x42u, "right shifter (Low) is lowest");
		}
	}
	zassert_true(seen78[0] && seen78[2] && seen78[4]);
	zassert_true(seen79[0] && seen79[2] && seen79[4]);
	zassert_true(n82 >= 9u, "%u", n82);
}

ZTEST(radiant_profile_shift, test_request_by_component)
{
	static const uint8_t req82_rd[8] = {0x46, 0xFF, 0xFF, 0x02, 0xFF, 0x03, 0x52, 0x01};
	static const uint8_t req78_sys[8] = {0x46, 0xFF, 0xFF, 0x00, 0xFF, 0x01, 0x4E, 0x01};
	static const uint8_t req82_sys[8] = {0x46, 0xFF, 0xFF, 0x00, 0xFF, 0x01, 0x52, 0x01};
	static const uint8_t req79_none[8] = {0x46, 0xFF, 0xFF, 0x09, 0xFF, 0x01, 0x4F, 0x01};
	uint8_t body[8];

	start_full();
	zassert_equal(radiant_profile_shift_rx(&sh, req82_rd), 0);
	for (unsigned int i = 0u; i < 3u; i++) {
		zassert_equal(next_page(body), 0x52u);
		zassert_equal(body[2], 0x22u, "rear derailleur's battery");
	}
	zassert_equal(next_page(body), 0x01u);
	zassert_equal(radiant_profile_shift_rx(&sh, req78_sys), 0);
	zassert_equal(next_page(body), 0x4Eu);
	zassert_equal(body[2], 0x03u, "system component, 3 components");
	/* The system component has no battery; component 9 does not exist. */
	zassert_equal(radiant_profile_shift_rx(&sh, req82_sys), -ENOTSUP);
	zassert_equal(radiant_profile_shift_rx(&sh, req79_none), -ENOTSUP);
}

ZTEST(radiant_profile_shift, test_spec_request_rules)
{
	static const uint8_t req5[8] = {0x46, 0xFF, 0xFF, 0x00, 0xFF, 0x02, 0x05, 0x01};
	static const uint8_t req5_desc[8] = {0x46, 0xFF, 0xFF, 0xFF, 0xFF, 0x02, 0x05, 0x01};
	static const uint8_t req1_ack[8] = {0x46, 0xFF, 0xFF, 0xFF, 0xFF, 0x82, 0x01, 0x01};
	static const uint8_t req_count0[8] = {0x46, 0xFF, 0xFF, 0xFF, 0xFF, 0x80, 0x01, 0x01};
	static const uint8_t req_cmd2[8] = {0x46, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x01, 0x02};
	static const uint8_t req_63[8] = {0x46, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x3F, 0x01};
	uint8_t body[8];

	start_full();
	/* 8.8.1: page 5 only for descriptor 1 == 0. */
	zassert_equal(radiant_profile_shift_rx(&sh, req5_desc), -ENOTSUP);
	zassert_equal(radiant_profile_shift_rx(&sh, req5), 0);
	zassert_equal(next_page(body), 0x05u);
	zassert_equal(body[1], 0u);
	zassert_equal(body[2], 1u);
	zassert_equal(next_page(body), 0x05u);
	/* 8.10: bit 7 is ignored; replies go out broadcast, count 2. */
	zassert_equal(radiant_profile_shift_rx(&sh, req1_ack), 0);
	zassert_equal(sh.req_left, 2u);
	/* Count 0 is not a permitted value. */
	zassert_equal(radiant_profile_shift_rx(&sh, req_count0), -EINVAL);
	zassert_equal(radiant_profile_shift_rx(&sh, req_cmd2), -EINVAL);
	/* 8.9: pages 6-63 do not exist. */
	zassert_equal(radiant_profile_shift_rx(&sh, req_63), -ENOTSUP);
}

ZTEST(radiant_profile_shift, test_follower_api_level_recorded)
{
	static const uint8_t f1[8] = {0x05, 0x01, 0x01, 0x00, 0x00, 0x00, 0xFF, 0xFF};
	static const uint8_t l0[8] = {0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0xFF, 0xFF};

	start_full();
	zassert_equal(radiant_profile_shift_rx(&sh, l0), -EINVAL, "leader type from a follower");
	zassert_false(sh.follower_api_known);
	zassert_equal(radiant_profile_shift_rx(&sh, f1), 0);
	zassert_true(sh.follower_api_known);
	zassert_equal(sh.follower_api, 1u);
}

ZTEST(radiant_profile_shift, test_request_preempts_change_copies)
{
	static const uint8_t req4[8] = {0x46, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x04, 0x01};
	struct radiant_profile_shift_status s = {0};
	uint8_t body[8];

	start_full();
	s.total_rear = 5u;
	s.gear_rear = 1u;
	zassert_equal(radiant_profile_shift_set_status(&sh, &s), 1);
	zassert_equal(radiant_profile_shift_rx(&sh, req4), 0);
	zassert_equal(next_page(body), 0x04u);
	zassert_equal(next_page(body), 0x01u);
	zassert_equal(next_page(body), 0x01u);
}

ZTEST_SUITE(radiant_profile_shift, NULL, NULL, NULL, NULL, NULL);
