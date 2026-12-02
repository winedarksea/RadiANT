/* SPDX-License-Identifier: Apache-2.0 */
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <radiant/radiant_profile_scale.h>

ZTEST(radiant_profile_scale, test_channel_parameters)
{
	zassert_equal(RADIANT_PROFILE_SCALE_DEVICE_TYPE, 0x77u, NULL);
	zassert_equal(RADIANT_PROFILE_SCALE_RF, 57u, NULL);
	zassert_equal(RADIANT_PROFILE_SCALE_PERIOD, 8192u, NULL);
	zassert_equal(RADIANT_PROFILE_SCALE_TRANS_TYPE, 5u, NULL);
}

ZTEST(radiant_profile_scale, test_weight_layout_and_sentinels)
{
	struct radiant_profile_scale_weight w = { .user_id = 0x1234, .capabilities = 0x02,
		.weight_kg_100 = 7500 }, decoded;
	uint8_t body[8];
	zassert_ok(radiant_profile_scale_encode_weight(&w, body));
	zassert_mem_equal(body, ((uint8_t[]){1,0x34,0x12,2,0xFF,0xFF,0x4C,0x1D}), 8);
	zassert_ok(radiant_profile_scale_decode_weight(body, &decoded));
	zassert_equal(decoded.weight_kg_100, 7500, NULL);
	w.weight_kg_100 = 0xFFFE; zassert_ok(radiant_profile_scale_encode_weight(&w, body));
	zassert_equal(body[6], 0xFE, NULL); zassert_equal(body[7], 0xFF, NULL);
	w.weight_kg_100 = 0xFFFF; zassert_ok(radiant_profile_scale_encode_weight(&w, body));
	zassert_equal((uint16_t)(body[6] | (body[7] << 8)), 0xFFFF, NULL);
}

ZTEST(radiant_profile_scale, test_cadence_and_page58_exchange)
{
	struct radiant_profile_scale s;
	struct radiant_profile_common_id id = { .hw_revision=1, .manufacturer_id=2,
		.model_number=3, .sw_revision_main=4, .sw_revision_supplemental=0xFF,
		.serial_number=0xFFFFFFFF };
	uint8_t body[8], p58[8], pages[42];
	unsigned int page1=0, p80=0, p81=0;
	uint8_t commons[4], ncommons=0;
	zassert_ok(radiant_profile_scale_init(&s, &id));
	for (unsigned int i=0; i<42; i++) {
		zassert_ok(radiant_profile_scale_next(&s, body));
		pages[i] = body[0];
		if (body[0] == 1) page1++;
		if (body[0] == 0x50) { p80++; commons[ncommons++]=body[0]; }
		if (body[0] == 0x51) { p81++; commons[ncommons++]=body[0]; }
	}
	/* Check every overlapping four-message window, including the cycle wrap. */
	for (unsigned int i=0; i<39; i++) {
		zassert_true(pages[i]==1 || pages[i+1]==1 || pages[i+2]==1 || pages[i+3]==1,
			     "page 1 every four messages");
	}
	for (unsigned int i=39; i<42; i++) {
		zassert_true(pages[i]==1 || pages[(i+1)%42]==1 || pages[(i+2)%42]==1 ||
			     pages[(i+3)%42]==1, "page 1 timing at cycle wrap");
	}
	/* §6.3: one common page in every 21 messages, alternating 80/81. */
	zassert_equal(page1, 40, NULL);
	zassert_equal(p80, 1, NULL); zassert_equal(p81, 1, NULL);
	zassert_mem_equal(commons, ((uint8_t[]){0x50,0x51}), 2);
	zassert_equal(radiant_profile_scale_messages(&s), 42, NULL);
	zassert_equal(s.weight.capabilities, 0x0A, NULL);
	zassert_ok(radiant_profile_scale_encode_display_profile(p58));
	zassert_mem_equal(p58, ((uint8_t[]){0x3A,0xFF,0xFF,0x80,0xFF,0,0,0}), 8);
	zassert_ok(radiant_profile_scale_on_message(&s, p58));
	zassert_false(s.profile_received, "invalid profile does not enable legacy pages");
	zassert_equal(s.user_profile.user_id, 0xFFFF, NULL);
	zassert_equal(s.user_profile.capabilities, 0x80, NULL);
}

ZTEST(radiant_profile_scale, test_legacy_pages_only_after_valid_profile)
{
	struct radiant_profile_scale s;
	struct radiant_profile_common_id id = {0};
	struct radiant_profile_scale_legacy_data legacy = {
		.hydration_100=5000, .body_fat_100=1500,
		.active_metabolic_4=9200, .basal_metabolic_4=6000,
		.muscle_kg_100=2300, .bone_kg_10=80,
	};
	uint8_t body[8], profile[8] = {0x3A,0x34,0x12,0x80,0xFF,0x2A,170,0};
	bool saw[3] = {false,false,false};
	zassert_ok(radiant_profile_scale_init(&s, &id));
	radiant_profile_scale_set_legacy_data(&s, &legacy);
	for (unsigned int i=0; i<21; i++) {
		zassert_ok(radiant_profile_scale_next(&s, body));
		zassert_true(body[0] == 1 || body[0] == 0x50 || body[0] == 0x51,
			     "legacy data absent without profile");
	}
	zassert_ok(radiant_profile_scale_on_message(&s, profile));
	zassert_true(s.profile_received, NULL);
	for (unsigned int i=0; i<21; i++) {
		zassert_ok(radiant_profile_scale_next(&s, body));
		if (body[0] == 1) {
			/* §6.4.1: page 1 names the profile in use. */
			zassert_equal(body[1], 0x34, NULL); zassert_equal(body[2], 0x12, NULL);
		}
		if (body[0] >= 2 && body[0] <= 4) {
			saw[body[0] - 2u] = true;
			zassert_equal(body[1], 0x34, NULL); zassert_equal(body[2], 0x12, NULL);
			if (body[0] == 2) zassert_mem_equal(&body[4], ((uint8_t[]){0x88,0x13,0xDC,0x05}), 4);
			if (body[0] == 3) zassert_mem_equal(&body[4], ((uint8_t[]){0xF0,0x23,0x70,0x17}), 4);
			if (body[0] == 4) zassert_mem_equal(&body[4], ((uint8_t[]){0xFF,0xFC,0x08,80}), 4);
		}
	}
	zassert_true(saw[0] && saw[1] && saw[2], "legacy pages 2-4");
}

/* The app gives every second slot to provenance when one is pending and the
 * profile says the slot is free. Counted on air, page 1 stays at least every
 * fourth message and a common page at least every 21st, with legacy pages
 * on and with them off. */
static void check_shared_air(bool legacy)
{
	struct radiant_profile_scale s;
	struct radiant_profile_common_id id = {0};
	uint8_t body[8], profile[8] = {0x3A,0x34,0x12,0x80,0xFF,0x2A,170,0};
	uint8_t air[400];
	unsigned int foreign = 0, since1 = 0, sincec = 0;

	zassert_ok(radiant_profile_scale_init(&s, &id));
	if (legacy) zassert_ok(radiant_profile_scale_on_message(&s, profile));
	for (unsigned int i = 0; i < ARRAY_SIZE(air); i++) {
		if ((i & 1u) == 0u && radiant_profile_scale_slot_free(&s)) {
			radiant_profile_scale_note_foreign(&s);
			air[i] = 0xF6;
			foreign++;
		} else {
			zassert_ok(radiant_profile_scale_next(&s, body));
			air[i] = body[0];
		}
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(air); i++) {
		since1 = air[i] == 1 ? 0 : since1 + 1;
		sincec = (air[i] == 0x50 || air[i] == 0x51) ? 0 : sincec + 1;
		zassert_true(since1 <= 3, "page 1 gap at %u", i);
		zassert_true(sincec <= 20, "common page gap at %u", i);
	}
	/* Provenance still gets close to half the air. */
	zassert_true(foreign >= ARRAY_SIZE(air) * 2u / 5u, "foreign %u", foreign);
}

ZTEST(radiant_profile_scale, test_page_rules_hold_with_provenance_on_air)
{
	check_shared_air(false);
	check_shared_air(true);
}

ZTEST(radiant_profile_scale, test_page70_is_ignored)
{
	struct radiant_profile_scale s;
	struct radiant_profile_common_id id = {0};
	uint8_t page70[8] = {0x46, 1, 0xFF, 0xFF, 0xFF, 0, 0, 0};
	zassert_ok(radiant_profile_scale_init(&s, &id));
	zassert_equal(radiant_profile_scale_on_message(&s, page70), 0, NULL);
	zassert_equal(s.messages, 0, NULL);
	zassert_false(s.profile_received, NULL);
}

ZTEST_SUITE(radiant_profile_scale, NULL, NULL, NULL, NULL, NULL);
