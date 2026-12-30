/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The ANT receive side against arbitrary frames, as any transmitter in range
 * may send: the pattern of ble_decode/src/test_decode_robust.c for the ANT
 * profile decoders, the profile state machines that take frames, and the
 * bridge adapters. The frame is an object of its own of exactly eight bytes,
 * so that ASan reports a read past it.
 */

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_bsc_adapter.h>
#include <radiant/radiant_common_adapter.h>
#include <radiant/radiant_env_adapter.h>
#include <radiant/radiant_frame.h>
#include <radiant/radiant_hr_adapter.h>
#include <radiant/radiant_light_adapter.h>
#include <radiant/radiant_light_beacon.h>
#include <radiant/radiant_light_controller.h>
#include <radiant/radiant_light_master.h>
#include <radiant/radiant_light_sync.h>
#include <radiant/radiant_matter.h>
#include <radiant/radiant_power_adapter.h>
#include <radiant/radiant_profile_bsc.h>
#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_controls.h>
#include <radiant/radiant_profile_env.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_profile_freq.h>
#include <radiant/radiant_profile_handoff.h>
#include <radiant/radiant_profile_hr.h>
#include <radiant/radiant_profile_lev.h>
#include <radiant/radiant_profile_light.h>
#include <radiant/radiant_profile_power.h>
#include <radiant/radiant_profile_radar.h>
#include <radiant/radiant_profile_rd.h>
#include <radiant/radiant_profile_rd_session.h>
#include <radiant/radiant_profile_scale.h>
#include <radiant/radiant_profile_sdm.h>
#include <radiant/radiant_profile_shift.h>
#include <radiant/radiant_profile_telemetry.h>
#include <radiant/radiant_profile_tracker.h>
#include <radiant/radiant_radar_adapter.h>
#include <radiant/radiant_rd_adapter.h>
#include <radiant/radiant_rules.h>

#include "../rx_sweep.h"

/* ---------------------------------------------------------------------------
 * The decoders that keep no state
 * ---------------------------------------------------------------------------
 */

static uint8_t body[8]; /* its own object: ASan's red zone follows byte 7 */

union any_out {
	uint8_t raw[256];
	uint64_t align;
};

#define DEC(_name, _type)                                                                          \
	static int d_##_name(const uint8_t *b, void *o)                                            \
	{                                                                                          \
		BUILD_ASSERT(sizeof(_type) <= sizeof(union any_out));                              \
		return radiant_profile_##_name(b, (_type *)o);                                     \
	}
#define ENC(_name, _type)                                                                          \
	static int e_##_name(const void *in, uint8_t *b)                                           \
	{                                                                                          \
		return radiant_profile_##_name((const _type *)in, b);                              \
	}

DEC(common_decode_70, struct radiant_profile_common_70)
DEC(common_decode_78, struct radiant_profile_common_multi)
DEC(common_decode_79, struct radiant_profile_common_multi)
DEC(common_decode_84, struct radiant_profile_common_84)
DEC(common_decode_88, uint8_t)
DEC(env_decode_capabilities, struct radiant_profile_env_capabilities)
DEC(env_decode_temperature, struct radiant_profile_env_temperature)
DEC(fec_decode_general, struct radiant_profile_fec_general)
DEC(fec_decode_trainer, struct radiant_profile_fec_trainer)
DEC(fec_decode_settings, struct radiant_profile_fec_settings)
DEC(fec_decode_treadmill, struct radiant_profile_fec_treadmill)
DEC(fec_decode_metabolic, struct radiant_profile_fec_metabolic)
DEC(fec_decode_capabilities, struct radiant_profile_fec_capabilities)
DEC(fec_decode_cmd_status, struct radiant_profile_fec_cmd_status)
DEC(fec_decode_basic_resistance, struct radiant_profile_fec_cmd_basic_resistance)
DEC(fec_decode_target_power, struct radiant_profile_fec_cmd_target_power)
DEC(fec_decode_wind_resistance, struct radiant_profile_fec_cmd_wind_resistance)
DEC(fec_decode_track_resistance, struct radiant_profile_fec_cmd_track_resistance)
DEC(fec_decode_user_config, struct radiant_profile_fec_cmd_user_config)
DEC(fec_decode_request, struct radiant_profile_fec_cmd_request)
DEC(lev_decode_page1, struct radiant_profile_lev_page1)
DEC(lev_decode_page2, struct radiant_profile_lev_page2)
DEC(lev_decode_page34, struct radiant_profile_lev_page34)
DEC(lev_decode_page3, struct radiant_profile_lev_page3)
DEC(lev_decode_page4, struct radiant_profile_lev_page4)
DEC(lev_decode_page5, struct radiant_profile_lev_page5)
DEC(lev_decode_ebike, struct radiant_profile_lev_ebike)
DEC(lev_decode_display, struct radiant_profile_lev_display)
DEC(lev_decode_request, struct radiant_profile_lev_request)
DEC(light_decode_state, struct radiant_profile_light_state)
DEC(light_decode_caps, struct radiant_profile_light_caps)
DEC(light_decode_sub_state, struct radiant_profile_light_sub_state)
DEC(light_decode_sub_caps, struct radiant_profile_light_sub_caps)
DEC(light_decode_mode, struct radiant_profile_light_mode_desc)
DEC(light_decode_ident, struct radiant_profile_light_ident)
DEC(light_decode_connect, struct radiant_profile_light_connect)
DEC(light_decode_settings, struct radiant_profile_light_settings)
DEC(power_decode_std, struct radiant_profile_power_std)
DEC(radar_decode_status, struct radiant_profile_radar_status)
DEC(radar_decode_error, struct radiant_profile_radar_error)
DEC(radar_decode_command, uint8_t)
DEC(rd_decode_speed, uint16_t)
DEC(rd_decode_leader_request, uint16_t)
DEC(scale_decode_weight, struct radiant_profile_scale_weight)
DEC(scale_decode_user_profile, struct radiant_profile_scale_user_profile)
DEC(sdm_decode_default, struct radiant_profile_sdm_default)
DEC(sdm_decode_supplementary, struct radiant_profile_sdm_supplementary)
DEC(sdm_decode_summary, struct radiant_profile_sdm_summary)
DEC(sdm_decode_capabilities, struct radiant_profile_sdm_capabilities)
DEC(shift_decode_status, struct radiant_profile_shift_status)
DEC(shift_decode_events, struct radiant_profile_shift_events)
DEC(shift_decode_functions, struct radiant_profile_shift_functions)
DEC(shift_decode_trim, struct radiant_profile_shift_trim)
DEC(command_decode, struct radiant_profile_command)
DEC(command_ack_decode, struct radiant_profile_command_ack)

ENC(fec_encode_general, struct radiant_profile_fec_general)
ENC(fec_encode_trainer, struct radiant_profile_fec_trainer)
ENC(fec_encode_settings, struct radiant_profile_fec_settings)
ENC(fec_encode_treadmill, struct radiant_profile_fec_treadmill)
ENC(fec_encode_metabolic, struct radiant_profile_fec_metabolic)
ENC(fec_encode_capabilities, struct radiant_profile_fec_capabilities)
ENC(fec_encode_cmd_status, struct radiant_profile_fec_cmd_status)
ENC(fec_encode_wind_resistance, struct radiant_profile_fec_cmd_wind_resistance)
ENC(fec_encode_track_resistance, struct radiant_profile_fec_cmd_track_resistance)
ENC(fec_encode_user_config, struct radiant_profile_fec_cmd_user_config)
ENC(lev_encode_page1, struct radiant_profile_lev_page1)
ENC(lev_encode_page2, struct radiant_profile_lev_page2)
ENC(lev_encode_page34, struct radiant_profile_lev_page34)
ENC(lev_encode_page3, struct radiant_profile_lev_page3)
ENC(lev_encode_page4, struct radiant_profile_lev_page4)
ENC(lev_encode_page5, struct radiant_profile_lev_page5)
ENC(lev_encode_ebike, struct radiant_profile_lev_ebike)
ENC(lev_encode_display, struct radiant_profile_lev_display)
ENC(lev_encode_request, struct radiant_profile_lev_request)
ENC(light_encode_state, struct radiant_profile_light_state)
ENC(light_encode_caps, struct radiant_profile_light_caps)
ENC(light_encode_sub_state, struct radiant_profile_light_sub_state)
ENC(light_encode_sub_caps, struct radiant_profile_light_sub_caps)
ENC(light_encode_mode, struct radiant_profile_light_mode_desc)
ENC(light_encode_connect, struct radiant_profile_light_connect)
ENC(light_encode_settings, struct radiant_profile_light_settings)
ENC(radar_encode_status, struct radiant_profile_radar_status)
ENC(radar_encode_error, struct radiant_profile_radar_error)
ENC(scale_encode_weight, struct radiant_profile_scale_weight)
ENC(sdm_encode_default, struct radiant_profile_sdm_default)
ENC(sdm_encode_summary, struct radiant_profile_sdm_summary)
ENC(sdm_encode_capabilities, struct radiant_profile_sdm_capabilities)
ENC(shift_encode_status, struct radiant_profile_shift_status)
ENC(shift_encode_events, struct radiant_profile_shift_events)
ENC(shift_encode_functions, struct radiant_profile_shift_functions)
ENC(shift_encode_trim, struct radiant_profile_shift_trim)
ENC(command_encode, struct radiant_profile_command)
ENC(command_ack_encode, struct radiant_profile_command_ack)

/* The decoders with several outputs, each into a struct of its own. */
struct out4 {
	uint32_t w;
	uint16_t h[2];
	uint8_t b[4];
	bool f;
};

static int d_light_sub_modes(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_light_decode_sub_modes(b, &p->b[0], &p->b[1], &p->h[0]);
}

static int d_light_main_id(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_light_decode_main_id(b, &p->h[0], &p->b[0]);
}

static int d_light_supplement(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_light_decode_supplement(b, &p->b[0], &p->b[1], &p->b[2]);
}

static int d_light_disconnect(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_light_decode_disconnect(b, &p->b[0], &p->b[1]);
}

static int d_light_decimation(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_light_decode_decimation(b, &p->h[0], &p->b[0]);
}

static int d_light_request(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_light_decode_request(b, &p->b[0], &p->b[1], &p->b[2], &p->b[3]);
}

static int d_radar_targets(const uint8_t *b, void *o)
{
	return radiant_profile_radar_decode_targets(b, NULL, o);
}

static int d_radar_request(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_radar_decode_request(b, &p->b[0], &p->b[1], &p->f);
}

static int d_power_cal_request(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_power_decode_cal_request(b, &p->b[0], &p->b[1]);
}

static int d_controls_av(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_controls_decode_av(b, &p->f, &p->b[0], &p->b[1], &p->h[0],
						  &p->b[2]);
}

static int d_controls_generic(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_controls_decode_generic(b, &p->h[0], &p->h[1], (uint16_t *)&p->w,
						       &p->b[0]);
}

static int d_rd_a(const uint8_t *b, void *o)
{
	bool bidirectional;

	return radiant_profile_rd_decode_a(b, o, &bidirectional);
}

static int d_rd_b(const uint8_t *b, void *o)
{
	uint16_t leader;

	return radiant_profile_rd_decode_b(b, o, &leader);
}

static int d_rd_open_channel(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_rd_decode_open_channel(b, &p->w, &p->b[0], &p->h[0]);
}

static int d_shift_api(const uint8_t *b, void *o)
{
	struct out4 *p = o;

	return radiant_profile_shift_decode_api(b, &p->b[0], &p->w);
}

static int d_tracker_loc1(const uint8_t *b, void *o)
{
	return radiant_profile_tracker_decode_location_1(b, NULL, o);
}

static int d_tracker_loc2(const uint8_t *b, void *o)
{
	return radiant_profile_tracker_decode_location_2(b, NULL, o);
}

static int d_tracker_ident1(const uint8_t *b, void *o)
{
	return radiant_profile_tracker_decode_ident_1(b, NULL, o);
}

static int d_tracker_ident2(const uint8_t *b, void *o)
{
	return radiant_profile_tracker_decode_ident_2(b, NULL, o);
}

static int d_light_phase(const uint8_t *b, void *o)
{
	static uint8_t m[8]; /* this page's number is in byte 1 */

	m[0] = b[7];
	memcpy(&m[1], b, 7u);
	return radiant_light_phase_decode(m, o);
}

static int d_light_beacon(const uint8_t *b, void *o)
{
	uint16_t from;

	return radiant_light_beacon_decode(b, o, &from);
}

static int d_light_group_cmd(const uint8_t *b, void *o)
{
	return radiant_light_group_cmd_decode(b, o);
}

static const struct {
	const char *name;
	int (*dec)(const uint8_t *b, void *o);
	int (*enc)(const void *in, uint8_t *b); /* NULL: no plain inverse */
	uint8_t page;
	uint8_t page2; /* a second page it takes; 0: none */
} decoders[] = {
#define P(_d, _e, _p, _p2) { #_d, d_##_d, _e, _p, _p2 }
	P(common_decode_70, NULL, 0x46, 0),
	P(common_decode_78, NULL, 0x4E, 0),
	P(common_decode_79, NULL, 0x4F, 0),
	P(common_decode_84, NULL, 0x54, 0),
	P(common_decode_88, NULL, 0x58, 0),
	P(env_decode_capabilities, NULL, 0x00, 0),
	P(env_decode_temperature, NULL, 0x01, 0),
	P(fec_decode_general, e_fec_encode_general, 0x10, 0),
	P(fec_decode_trainer, e_fec_encode_trainer, 0x19, 0),
	P(fec_decode_settings, e_fec_encode_settings, 0x11, 0),
	P(fec_decode_treadmill, e_fec_encode_treadmill, 0x13, 0),
	P(fec_decode_metabolic, e_fec_encode_metabolic, 0x12, 0),
	P(fec_decode_capabilities, e_fec_encode_capabilities, 0x36, 0),
	P(fec_decode_cmd_status, e_fec_encode_cmd_status, 0x47, 0),
	P(fec_decode_basic_resistance, NULL, 0x30, 0),
	P(fec_decode_target_power, NULL, 0x31, 0),
	P(fec_decode_wind_resistance, e_fec_encode_wind_resistance, 0x32, 0),
	P(fec_decode_track_resistance, e_fec_encode_track_resistance, 0x33, 0),
	P(fec_decode_user_config, e_fec_encode_user_config, 0x37, 0),
	P(fec_decode_request, NULL, 0x46, 0),
	P(lev_decode_page1, e_lev_encode_page1, 0x01, 0),
	P(lev_decode_page2, e_lev_encode_page2, 0x02, 0),
	P(lev_decode_page34, e_lev_encode_page34, 0x22, 0),
	P(lev_decode_page3, e_lev_encode_page3, 0x03, 0),
	P(lev_decode_page4, e_lev_encode_page4, 0x04, 0),
	P(lev_decode_page5, e_lev_encode_page5, 0x05, 0),
	P(lev_decode_ebike, e_lev_encode_ebike, 0xFB, 0),
	P(lev_decode_display, e_lev_encode_display, 0x10, 0),
	P(lev_decode_request, e_lev_encode_request, 0x46, 0),
	P(light_decode_state, e_light_encode_state, 0x01, 0),
	P(light_decode_caps, e_light_encode_caps, 0x02, 0),
	P(light_decode_sub_state, e_light_encode_sub_state, 0x03, 0),
	P(light_decode_sub_caps, e_light_encode_sub_caps, 0x04, 0),
	P(light_decode_mode, e_light_encode_mode, 0x05, 0),
	P(light_sub_modes, NULL, 0x06, 0),
	P(light_decode_ident, NULL, 0x10, 0x11),
	P(light_main_id, NULL, 0x12, 0),
	P(light_supplement, NULL, 0x13, 0),
	P(light_disconnect, NULL, 0x20, 0),
	P(light_decode_connect, e_light_encode_connect, 0x21, 0),
	P(light_decode_settings, e_light_encode_settings, 0x22, 0),
	P(light_decimation, NULL, 0x23, 0),
	P(light_request, NULL, 0x46, 0),
	P(light_phase, NULL, RADIANT_LIGHT_PAGE_PHASE, 0),
	P(light_beacon, NULL, RADIANT_LIGHT_BEACON_PAGE, 0),
	P(light_group_cmd, NULL, RADIANT_LIGHT_PAGE_GROUP_CMD, 0),
	P(power_decode_std, NULL, 0x10, 0),
	P(power_cal_request, NULL, 0x01, 0),
	P(radar_targets, NULL, 0x30, 0x31),
	P(radar_decode_status, e_radar_encode_status, 0x01, 0),
	P(radar_decode_error, e_radar_encode_error, 0x57, 0),
	P(radar_decode_command, NULL, 0x02, 0),
	P(radar_request, NULL, 0x46, 0),
	P(controls_av, NULL, 0x10, 0),
	P(controls_generic, NULL, 0x49, 0),
	P(rd_a, NULL, 0x00, 0),
	P(rd_b, NULL, 0x01, 0),
	P(rd_decode_speed, NULL, 0x10, 0),
	P(rd_decode_leader_request, NULL, 0x20, 0),
	P(rd_open_channel, NULL, 0x4A, 0),
	P(scale_decode_weight, e_scale_encode_weight, 0x01, 0),
	P(scale_decode_user_profile, NULL, 0x3A, 0),
	P(sdm_decode_default, e_sdm_encode_default, 0x01, 0),
	P(sdm_decode_supplementary, NULL, 0x02, 0x03),
	P(sdm_decode_summary, e_sdm_encode_summary, 0x10, 0),
	P(sdm_decode_capabilities, e_sdm_encode_capabilities, 0x16, 0),
	P(shift_decode_status, e_shift_encode_status, 0x01, 0),
	P(shift_decode_events, e_shift_encode_events, 0x02, 0),
	P(shift_decode_functions, e_shift_encode_functions, 0x03, 0),
	P(shift_decode_trim, e_shift_encode_trim, 0x04, 0),
	P(shift_api, NULL, 0x05, 0),
	P(tracker_loc1, NULL, 0x01, 0),
	P(tracker_loc2, NULL, 0x02, 0),
	P(tracker_ident1, NULL, 0x10, 0),
	P(tracker_ident2, NULL, 0x11, 0),
	P(command_decode, e_command_encode, RADIANT_PROFILE_TLM_PAGE_COMMAND, 0),
	P(command_ack_decode, e_command_ack_encode, RADIANT_PROFILE_TLM_PAGE_COMMAND_ACK, 0),
#undef P
};

ZTEST_SUITE(rx_robust, NULL, NULL, NULL, NULL, NULL);

/* Every page number to every decoder. One it does not own is refused with the
 * output as it was; an accepted page re-encoded (when its encoder takes the
 * values) decodes to the same thing. */
ZTEST(rx_robust, test_page_decoders)
{
	static union any_out out;
	static union any_out again;
	static uint8_t wire[8];
	uint32_t seed = 0x5EEDu;

	for (size_t d = 0u; d < ARRAY_SIZE(decoders); d++) {
		unsigned int ok[2] = { 0u, 0u }; /* of its page, of its second */
		unsigned int same = 0u;

		for (unsigned int i = 0u; i < 256u * 8u; i++) {
			uint8_t page = (uint8_t)i;
			int rc;

			sweep_at((uint32_t)d * 2048u + i);
			if (i >= 256u * 4u) {
				page = decoders[d].page2 != 0u && (i & 1u) != 0u
					       ? decoders[d].page2
					       : decoders[d].page;
			}
			sweep_bytes(&seed, &body[1], 7u);
			body[0] = page;
			if ((i & 7u) == 7u) {
				body[1] = 0x52u; /* the signature ... */
				body[2] = 0x01u; /* ... and version of our own pages */
			} else if ((i & 7u) == 6u) { /* a group command's: one byte on */
				body[1] &= 63u;
				body[2] = 0x52u;
				body[3] = 0x01u;
				body[5] &= 1u;
			} else if ((i & 7u) >= 4u) {
				body[4] = RADIANT_PROFILE_RD_DEVICE_TYPE; /* page 0x4A's */
				body[7] = 1u; /* page 70's "request data page" */
			}
			memset(&out, 0xA5, sizeof(out));
			rc = decoders[d].dec(body, &out);
			zassert_true(rc <= 0, "%s rc %d", decoders[d].name, rc);
			if (rc != 0) {
				for (size_t k = 0u; k < sizeof(out.raw); k++) {
					zassert_equal(out.raw[k], 0xA5u, "%s wrote and refused",
						      decoders[d].name);
				}
				continue;
			}
			ok[page == decoders[d].page ? 0 : 1]++;
			zassert_true(page == decoders[d].page ||
					     (decoders[d].page2 != 0u && page == decoders[d].page2),
				     "%s took page 0x%02x", decoders[d].name, page);
			if (decoders[d].enc == NULL) {
				continue;
			}
			memset(&out, 0, sizeof(out));
			(void)decoders[d].dec(body, &out);
			if (decoders[d].enc(&out, wire) != 0) {
				continue;
			}
			same++;
			memset(&again, 0, sizeof(again));
			zassert_ok(decoders[d].dec(wire, &again), "%s", decoders[d].name);
			zassert_mem_equal(&again, &out, sizeof(out),
					  "%s: body %02x %02x %02x %02x %02x %02x %02x %02x",
					  decoders[d].name, body[0], body[1], body[2], body[3],
					  body[4], body[5], body[6], body[7]);
		}
		TC_PRINT("sweep: %s 0x%02x: %u, 0x%02x: %u, re-encoded %u\n", decoders[d].name,
			 decoders[d].page, ok[0], decoders[d].page2, ok[1], same);
		zassert_true(ok[0] >= 32u, "%s took its page %u times", decoders[d].name, ok[0]);
		zassert_true(decoders[d].page2 == 0u || ok[1] >= 32u,
			     "%s took page 0x%02x %u times", decoders[d].name, decoders[d].page2,
			     ok[1]);
		zassert_true(decoders[d].enc == NULL || same >= 10u, "%s: %u re-encoded",
			     decoders[d].name, same);
	}
	sweep_end();
}

/* BSC's background pages carry a toggle in bit 7, so each takes two bytes. */
ZTEST(rx_robust, test_bsc_pages)
{
	uint32_t seed = 0xB5Cu;

	for (unsigned int i = 0u; i < 8000u; i++) {
		uint32_t s = 1u;
		uint16_t hi;
		uint8_t v[3];
		uint8_t page;

		sweep_at(i);
		sweep_bytes(&seed, body, sizeof(body));
		body[0] = (i & 1u) != 0u ? (uint8_t)(i >> 1) : (uint8_t)((i >> 1) & 0x87u);
		page = body[0] & RADIANT_PROFILE_BSC_PAGE_MASK;
		zassert_equal(radiant_profile_bsc_decode_page1(body, &s) == 0, page == 1u);
		zassert_true(page != 1u || s <= 2u * RADIANT_PROFILE_BSC_OPER_TIME_MAX);
		zassert_equal(radiant_profile_bsc_decode_page2(body, &v[0], &hi) == 0, page == 2u);
		zassert_equal(radiant_profile_bsc_decode_page3(body, &v[0], &v[1], &v[2]) == 0,
			      page == 3u);
		zassert_equal(radiant_profile_bsc_decode_page4(body, &v[0], &v[1], &v[2]) == 0,
			      page == 4u);
		zassert_true(page != 4u || (v[1] <= 15u && v[2] <= 7u));
		for (uint8_t p = 1u; p <= 4u; p++) {
			(void)sweep_took("bsc page", p, page == p);
		}
	}
	sweep_reached(100u);
}

/* Any bytes of any length as a frame: what is accepted has its payload inside
 * the bytes given, and with its CRC checked a random one is refused. */
ZTEST(rx_robust, test_frames)
{
	static uint8_t raw[RADIANT_FRAME_LR_BODY_MAX + 4u];
	uint32_t seed = 0xF4A3u;
	unsigned int taken = 0u;
	unsigned int lr = 0u;

	for (unsigned int i = 0u; i < 40000u; i++) {
		size_t len = sweep_rnd(&seed) % (sizeof(raw) + 1u);
		uint8_t *b = &raw[sizeof(raw) - len];
		struct radiant_frame_wire w = { 0 };
		struct radiant_frame f = { 0 };
		struct radiant_ctrl_fields ctl;
		struct radiant_channel_id id;
		const uint8_t *payload;
		uint8_t ctrl;
		uint8_t n;

		sweep_at(i);
		sweep_bytes(&seed, raw, sizeof(raw));
		if (len > 0u && (i & 1u) != 0u) {
			b[0] = (uint8_t)(len - RADIANT_FRAME_LR_LEN_BIAS);
		}
		for (int cfg = 0; cfg <= (int)RADIANT_FRAME_CFG_LR; cfg++) {
			int rc = radiant_frame_from_bytes((enum radiant_frame_cfg)cfg, b, len, &w);

			zassert_true(rc <= (int)len, "%d of %zu bytes", rc, len);
			if (cfg == (int)RADIANT_FRAME_CFG_LR) { /* its decoder is below */
				zassert_equal(rc, RADIANT_FRAME_EINVAL);
				continue;
			}
			if (!sweep_took("frame, format", (unsigned int)cfg, rc > 0)) {
				continue;
			}
			zassert_ok(radiant_frame_decode((enum radiant_frame_cfg)cfg, &w,
							RADIANT_FRAME_TRUSTED_CRC, &f));
			zassert_equal(f.payload_len, RADIANT_FRAME_PAYLOAD_STD);
			w.crc = (uint16_t)(radiant_frame_crc(&w) ^ (1u + (i % 0xFFFFu)));
			zassert_equal(radiant_frame_decode((enum radiant_frame_cfg)cfg, &w, 0u, &f),
				      RADIANT_FRAME_ECRC);
			taken++;
		}
		/* a descriptor whose lengths nobody checked */
		sweep_bytes(&seed, (uint8_t *)&w, sizeof(w));
		w.body_len = (uint8_t)(w.body_len & 0x3Fu);
		w.addr_len = (uint8_t)(w.addr_len & 7u);
		if (sweep_took("unchecked descriptor, format", i & 1u,
			       radiant_frame_decode((enum radiant_frame_cfg)(i & 1u), &w,
						    RADIANT_FRAME_TRUSTED_CRC, &f) ==
				       RADIANT_FRAME_OK)) {
			zassert_true(f.payload_len <= RADIANT_FRAME_PAYLOAD_MAX);
		}
		if (radiant_frame_lr_parse(b, (uint8_t)len, &id, &ctrl, &payload, &n) ==
		    RADIANT_FRAME_OK) {
			zassert_true(payload >= b && &payload[n] == &b[len]);
			lr++;
		}
		(void)radiant_ctrl_decode((uint8_t)i, &ctl);
	}
	sweep_reached(50u);
	zassert_true(taken > 1000u && lr > 1000u, "%u and %u", taken, lr);
}

/* ---------------------------------------------------------------------------
 * The sensors' receive side: requests and commands from any display
 * ---------------------------------------------------------------------------
 */

static const struct radiant_profile_common_id ID = {
	.hw_revision = 1u,
	.manufacturer_id = 255u,
	.model_number = 2u,
	.sw_revision_main = 3u,
	.sw_revision_supplemental = 0xFFu,
	.serial_number = 0x12345678u,
};
static const struct radiant_profile_common_battery BAT = {
	.coarse_voltage = 3u,
	.status = RADIANT_PROFILE_COMMON_BATTERY_GOOD,
};

static union {
	struct radiant_profile_hr hr;
	struct radiant_profile_rd rd;
	struct radiant_profile_sdm sdm;
	struct radiant_profile_fec_tx fec;
	struct radiant_profile_lev lev;
	struct radiant_profile_shift shift;
	struct radiant_profile_radar radar;
} dev;

static void hr_start(void)
{
	struct radiant_profile_hr_cfg c = { .id = ID, .common_82_every = 60u, .battery = BAT };

	zassert_ok(radiant_profile_hr_init(&dev.hr, &c));
}

static int hr_rx(const uint8_t *b)
{
	return radiant_profile_hr_handle_request(&dev.hr, b);
}

static int hr_next(uint8_t *b)
{
	static uint64_t now;

	now += 250000u;
	(void)radiant_profile_hr_next(&dev.hr, now, b);
	return b[0] & RADIANT_PROFILE_HR_PAGE_MASK;
}

static void rd_start(void)
{
	struct radiant_profile_rd_cfg c = {
		.id = ID,
		.bidirectional = true,
		.have_location = true,
		.common_82_every = 60u,
		.battery = BAT,
	};

	zassert_ok(radiant_profile_rd_init(&dev.rd, &c));
}

static int rd_rx(const uint8_t *b)
{
	static uint32_t now;
	uint16_t leader;

	now += 250u;
	(void)sweep_took("rd speed", 0u, radiant_profile_rd_apply_speed(&dev.rd, b, now) == 0);
	(void)sweep_took("rd leader", 0u,
			 radiant_profile_rd_decode_leader_request(b, &leader) == 0 &&
				 radiant_profile_rd_claim_leader(&dev.rd, leader, now) == 0);
	(void)radiant_profile_rd_tick(&dev.rd, now);
	return radiant_profile_rd_handle_request(&dev.rd, b);
}

static int rd_next(uint8_t *b)
{
	(void)radiant_profile_rd_next(&dev.rd, b);
	return b[0];
}

static void sdm_start(void)
{
	struct radiant_profile_sdm_cfg c = { .id = ID, .caps.flags = 0x3Fu };

	zassert_ok(radiant_profile_sdm_init(&dev.sdm, &c));
}

static int sdm_rx(const uint8_t *b)
{
	return radiant_profile_sdm_handle_request(&dev.sdm, b);
}

static int sdm_next(uint8_t *b)
{
	(void)radiant_profile_sdm_next(&dev.sdm, b);
	return b[0];
}

static void fec_start(void)
{
	struct radiant_profile_fec_tx_cfg c = {
		.id = ID,
		.equipment_type = 25u,
		.metabolic = true,
	};

	zassert_ok(radiant_profile_fec_tx_init(&dev.fec, &c));
}

/* The commands decoded and stored as apps/trainer does. */
static int fec_rx(const uint8_t *b)
{
	struct radiant_profile_fec_cmd_wind_resistance w;
	struct radiant_profile_fec_cmd_track_resistance t;
	struct radiant_profile_fec_cmd_user_config u;

	if (sweep_took("fec wind", 0u, radiant_profile_fec_decode_wind_resistance(b, &w) == 0)) {
		radiant_profile_fec_tx_set_wind(&dev.fec, &w);
		radiant_profile_fec_tx_command_answered(&dev.fec, b[0], b[1], 0u, &b[4]);
	}
	if (sweep_took("fec track", 0u, radiant_profile_fec_decode_track_resistance(b, &t) == 0)) {
		radiant_profile_fec_tx_set_track(&dev.fec, &t);
		radiant_profile_fec_tx_command_answered(&dev.fec, b[0], b[1], 0u, &b[4]);
	}
	if (sweep_took("fec user", 0u, radiant_profile_fec_decode_user_config(b, &u) == 0)) {
		radiant_profile_fec_tx_set_user(&dev.fec, &u);
	}
	return radiant_profile_fec_tx_handle_request(&dev.fec, b);
}

static int fec_next(uint8_t *b)
{
	(void)radiant_profile_fec_tx_next(&dev.fec, b);
	return b[0];
}

static void lev_start(void)
{
	struct radiant_profile_lev_cfg c = { .id = ID, .send_page_4 = true, .send_ebike = true };

	zassert_ok(radiant_profile_lev_init(&dev.lev, &c));
}

static int lev_rx(const uint8_t *b)
{
	struct radiant_profile_lev_display disp;
	int rc = radiant_profile_lev_rx(&dev.lev, b, &disp);

	(void)sweep_took("lev display", 0u, rc == RADIANT_PROFILE_LEV_RX_DISPLAY);
	return rc == RADIANT_PROFILE_LEV_RX_REQUEST ? 0 : -EINVAL;
}

static int lev_next(uint8_t *b)
{
	(void)radiant_profile_lev_next(&dev.lev, b);
	return b[0];
}

static void shift_start(void)
{
	struct radiant_profile_shift_cfg c = {
		.api_level = 1u,
		.events = true,
		.functions = true,
		.trim = true,
		.n_components = 2u,
		.comp[0] = { .component_id = 0u, .id = ID },
		.comp[1] = { .component_id = 3u, .id = ID, .has_battery = true, .battery = BAT },
	};

	zassert_ok(radiant_profile_shift_init(&dev.shift, &c));
}

static int shift_rx(const uint8_t *b)
{
	int rc = radiant_profile_shift_rx(&dev.shift, b);

	(void)sweep_took("shift API level", 0u,
			 b[0] != RADIANT_PROFILE_SHIFT_PAGE_REQUEST && rc == 0);
	return b[0] == RADIANT_PROFILE_SHIFT_PAGE_REQUEST ? rc : -EINVAL;
}

static int shift_next(uint8_t *b)
{
	(void)radiant_profile_shift_next(&dev.shift, b);
	return b[0];
}

static void radar_start(void)
{
	struct radiant_profile_radar_cfg c = { .id = ID, .battery = BAT };

	zassert_ok(radiant_profile_radar_init(&dev.radar, &c));
}

static int radar_rx(const uint8_t *b)
{
	int rc = radiant_profile_radar_rx(&dev.radar, b);

	(void)sweep_took("radar command", 0u,
			 b[0] != RADIANT_PROFILE_RADAR_PAGE_REQUEST && rc == 0);
	return b[0] == RADIANT_PROFILE_RADAR_PAGE_REQUEST ? rc : -EINVAL;
}

static int radar_next(uint8_t *b)
{
	zassert_not_equal(radiant_profile_radar_next(&dev.radar, b),
			  RADIANT_PROFILE_RADAR_SLOT_OFF, "off with no command to switch off");
	return b[0];
}

/* Any frame, then a few messages: the device goes on sending pages it is
 * known to send, and a request it accepted is answered with that page. */
ZTEST(rx_robust, test_sensors_take_requests)
{
	static const struct {
		const char *name;
		void (*start)(void);
		int (*rx)(const uint8_t *b); /* 0: a page request taken */
		int (*next)(uint8_t *b);     /* the page sent */
		uint8_t rx_pages[6];
		uint8_t pages[16];
		uint8_t n;
	} devs[] = {
		{ "hr", hr_start, hr_rx, hr_next, { 0x46 },
		  { 0, 1, 2, 3, 4, 6, 7, 9, 0x50, 0x51, 0x52 }, 11 },
		{ "rd", rd_start, rd_rx, rd_next, { 0x46, 0x10, 0x20, 0x46, 0x46, 0x46 },
		  { 0, 1, 0x50, 0x51, 0x52, 0x58 }, 6 },
		{ "sdm", sdm_start, sdm_rx, sdm_next, { 0x46 },
		  { 1, 2, 3, 0x10, 0x16, 0x50, 0x51 }, 7 },
		{ "fec", fec_start, fec_rx, fec_next, { 0x46, 0x32, 0x33, 0x37, 0x46, 0x46 },
		  { 0x10, 0x11, 0x12, 0x13, 0x19, 0x32, 0x33, 0x36, 0x37, 0x47, 0x50, 0x51 }, 12 },
		{ "lev", lev_start, lev_rx, lev_next, { 0x46, 0x10, 0x46, 0x46, 0x46, 0x46 },
		  { 1, 2, 3, 4, 5, 0x22, 0x50, 0x51, 0xFB }, 9 },
		{ "shift", shift_start, shift_rx, shift_next, { 0x46, 0x05, 0x46, 0x46, 0x46, 0x46 },
		  { 1, 2, 3, 4, 5, 0x4E, 0x4F, 0x50, 0x51, 0x52 }, 10 },
		{ "radar", radar_start, radar_rx, radar_next, { 0x46, 0x02, 0x46, 0x46, 0x46, 0x46 },
		  { 1, 0x30, 0x31, 0x50, 0x51, 0x52 }, 6 },
	};
	static uint8_t out[8];
	uint32_t seed = 0xD15Cu;

	for (size_t d = 0u; d < ARRAY_SIZE(devs); d++) {
		size_t nrx = devs[d].rx_pages[1] == 0u ? 1u : ARRAY_SIZE(devs[d].rx_pages);
		unsigned int taken = 0u;

		devs[d].start();
		for (unsigned int i = 0u; i < 3000u; i++) {
			bool answered = true;
			unsigned int sends = 1u + sweep_rnd(&seed) % 4u;

			sweep_at((uint32_t)d * 3000u + i);
			sweep_body(&seed, devs[d].rx_pages, nrx, body);
			if (body[0] == 0x46u && (sweep_rnd(&seed) & 3u) != 0u) {
				body[7] = 1u; /* "request data page" ... */
				body[6] = devs[d].pages[sweep_rnd(&seed) % devs[d].n];
				body[3] = (i & 1u) != 0u ? 0xFFu : (uint8_t)(i >> 1) & 0x0Fu;
			} else if (body[0] == RADIANT_PROFILE_SHIFT_PAGE_API) {
				body[1] &= 3u; /* its type */
			} else if (body[0] == RADIANT_PROFILE_RD_PAGE_LEADER_REQUEST) {
				body[1] &= 3u; /* few leaders, so that one asks again */
				body[2] = 0u;
			}
			if (devs[d].rx(body) == 0) {
				taken++;
				answered = false;
				sends = 300u;
			}
			while (sends-- != 0u && !(answered && sends > 8u)) {
				int page = devs[d].next(out);

				zassert_not_null(memchr(devs[d].pages, page, devs[d].n),
						 "%s sent page 0x%02x", devs[d].name, page);
				answered = answered || page == body[6];
			}
			zassert_true(answered, "%s: page 0x%02x asked for (%02x), never sent",
				     devs[d].name, body[6], body[5]);
		}
		zassert_true(taken > 100u, "%s took %u requests", devs[d].name, taken);
	}
	sweep_reached(20u);
}

/* ---------------------------------------------------------------------------
 * The displays' receive side
 * ---------------------------------------------------------------------------
 */

ZTEST(rx_robust, test_display_views)
{
	static const uint8_t lev_pages[] = { 1, 2, 3, 4, 5, 0x22, 0x50, 0x51, 0xFB };
	static const uint8_t rd_pages[] = { 0x00, 0x01, 0x10, 0x20, 0x4A, 0x4B, 0xCA };
	static struct radiant_profile_lev_view v;
	static struct radiant_profile_lev_disp disp;
	static struct radiant_profile_rd_session ses;
	static struct radiant_profile_rd_pod pod;
	static struct radiant_profile_rd_hrrd hrrd;
	static struct radiant_profile_rd_hunt hunt;
	static struct radiant_profile_scale scale;
	static uint8_t out[8];
	const struct radiant_profile_lev_disp_cfg dc = { .id = ID };
	const struct radiant_profile_rd_hrrd_cfg hc = {
		.leader_24 = 0x123456u,
		.rf_freq = RADIANT_PROFILE_RD_RF_2403,
	};
	uint32_t seed = 0xD15Fu;
	uint32_t now = 1000u;
	unsigned int opened = 0u;

	radiant_profile_lev_view_init(&v);
	zassert_ok(radiant_profile_lev_disp_init(&disp, &dc));
	radiant_profile_rd_session_init(&ses);
	zassert_ok(radiant_profile_rd_pod_init(&pod, true, 0x1234u));
	zassert_ok(radiant_profile_rd_hrrd_init(&hrrd, &hc));
	radiant_profile_rd_hunt_init(&hunt);
	zassert_ok(radiant_profile_scale_init(&scale, &ID));

	for (unsigned int i = 0u; i < 20000u; i++) {
		struct radiant_profile_rd_hrrd_action act;
		struct radiant_profile_rd_pod_action pact;
		uint8_t freq;
		int rc;

		sweep_at(i);
		now += sweep_rnd(&seed) % 2000u;

		sweep_body(&seed, lev_pages, ARRAY_SIZE(lev_pages), body);
		if (body[0] == RADIANT_PROFILE_LEV_PAGE_EBIKE && (i & 1u) != 0u) {
			body[1] = RADIANT_PROFILE_LEV_EBIKE_MARKER;
			body[2] = RADIANT_PROFILE_LEV_EBIKE_VERSION;
		}
		rc = radiant_profile_lev_view_rx(&v, body);
		for (size_t p = 0u; p < ARRAY_SIZE(lev_pages); p++) {
			(void)sweep_took("lev view page", lev_pages[p],
					 rc == 0 && body[0] == lev_pages[p]);
		}
		zassert_true(v.speed <= 0xFFFu, "a 12-bit speed");
		if ((i & 15u) == 0u) {
			(void)radiant_profile_lev_disp_request(&disp, body[6], body[5]);
		}
		if (radiant_profile_lev_disp_on_rx(&disp, out) ==
		    RADIANT_PROFILE_LEV_DISP_TX_ACKED) {
			(void)radiant_profile_lev_disp_tx_done(&disp, (i & 1u) != 0u);
		}

		sweep_body(&seed, rd_pages, ARRAY_SIZE(rd_pages), body);
		if ((i & 3u) == 0u) {
			/* A well-formed open command, any leader. */
			body[4] = RADIANT_PROFILE_RD_DEVICE_TYPE;
			body[5] = RADIANT_PROFILE_RD_RF_2439;
			body[6] = (uint8_t)RADIANT_PROFILE_RD_PERIOD_HR_RD;
			body[7] = (uint8_t)(RADIANT_PROFILE_RD_PERIOD_HR_RD >> 8);
		} else if (body[0] == RADIANT_PROFILE_RD_PAGE_B && (i & 4u) != 0u) {
			/* Page 1 with no leader, or with the pod's display. */
			body[6] = (i & 8u) != 0u ? 0xFFu : 0x34u;
			body[7] = (i & 8u) != 0u ? 0xFFu : 0x12u;
		}
		if (radiant_profile_rd_session_on_open_cmd(&ses, body, now) ==
		    RADIANT_PROFILE_RD_SESSION_OPEN) {
			opened++;
		}
		(void)sweep_took("rd session closed", 0u,
				 radiant_profile_rd_session_on_backchannel(&ses, body, now) ==
					 RADIANT_PROFILE_RD_SESSION_CLOSE);
		(void)radiant_profile_rd_session_tick(&ses, now);
		zassert_true(!ses.open || radiant_profile_rd_rf_index_enum(ses.rf_freq) !=
						  RADIANT_PROFILE_RD_RF_ENUM_INVALID,
			     "a session on %u", ses.rf_freq);

		radiant_profile_rd_pod_on_page(&pod, body, &pact);
		if (sweep_took("rd leader request sent", 0u,
			       pact.kind == RADIANT_PROFILE_RD_POD_SEND_LEADER_REQUEST)) {
			radiant_profile_rd_pod_on_ack_result(&pod, (i & 1u) != 0u);
		}

		radiant_profile_rd_hrrd_on_page4(&hrrd, body[1], now, &act);
		if (sweep_took("rd open command sent", 0u,
			       act.kind == RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD)) {
			radiant_profile_rd_hrrd_on_open_cmd_result(&hrrd, (i & 1u) != 0u, now);
		}
		radiant_profile_rd_hrrd_on_open_cmd_reply(&hrrd, body);
		radiant_profile_rd_hrrd_tick(&hrrd, now, &act);
		zassert_true(hrrd.rd_freq == 0u || radiant_profile_rd_rf_index_enum(hrrd.rd_freq) !=
							   RADIANT_PROFILE_RD_RF_ENUM_INVALID,
			     "listening on %u", hrrd.rd_freq);
		(void)sweep_took("rd listening", 0u, hrrd.rd_freq != 0u);

		radiant_profile_rd_hunt_on_byte1(&hunt, body[1]);
		if ((i & 31u) == 0u) {
			radiant_profile_rd_hunt_on_heard(&hunt, now);
		}
		freq = radiant_profile_rd_hunt_tick(&hunt, now);
		zassert_true(freq == 0u || radiant_profile_rd_rf_index_enum(freq) !=
						   RADIANT_PROFILE_RD_RF_ENUM_INVALID,
			     "hunting on %u", freq);
		(void)sweep_took("rd hunting", 0u, freq != 0u);

		body[0] = (i & 1u) != 0u ? RADIANT_PROFILE_SCALE_PAGE_USER_PROFILE : body[0];
		(void)sweep_took("scale user profile", 0u,
				 radiant_profile_scale_on_message(&scale, body) == 0);
		(void)radiant_profile_scale_next(&scale, out);
	}
	sweep_reached(5u);
	zassert_true(opened > 10u, "opened %u", opened);
}

/* ---------------------------------------------------------------------------
 * Bike lights
 * ---------------------------------------------------------------------------
 */

static const uint8_t light_pages[] = { 0x01, 0x12, 0x20, 0x21, 0x22, 0x22, 0x46,
				       RADIANT_LIGHT_PAGE_PHASE, RADIANT_LIGHT_PAGE_GROUP_CMD };

/* A frame that gets past the first checks often enough to reach every role. */
static void light_frame(uint32_t *seed, uint8_t b[8])
{
	uint32_t r;

	sweep_body(seed, light_pages, ARRAY_SIZE(light_pages), b);
	r = sweep_rnd(seed);
	if ((r & 3u) != 0u) {
		b[1] = (uint8_t)((r >> 2) % 10u); /* a light index in use */
	}
	switch (b[0]) {
	case RADIANT_PROFILE_LIGHT_PAGE_CONNECT:
		if ((r & 0x10000u) != 0u) {
			b[2] = (uint8_t)((r >> 8) % 10u); /* the secondaries */
		}
		break;
	case RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT:
		if ((r & 0x70000u) != 0u) {
			b[1] = 9u; /* rare, or no network ever stands */
		}
		break;
	case RADIANT_PROFILE_LIGHT_PAGE_REQUEST:
		b[1] = (r & 0x10000u) != 0u ? 0xFFu : b[1]; /* any light */
		b[6] = (r & 0x20000u) != 0u ? (uint8_t)(1u + ((r >> 18) & 1u)) : b[6];
		b[7] = 1u;
		break;
	case RADIANT_LIGHT_PAGE_PHASE:
		b[1] = RADIANT_LIGHT_PHASE_SIGNATURE;
		b[2] = RADIANT_LIGHT_PHASE_VERSION;
		break;
	case RADIANT_LIGHT_PAGE_GROUP_CMD: /* the light index comes first */
		b[2] = RADIANT_LIGHT_GROUP_SIGNATURE;
		b[3] = RADIANT_LIGHT_GROUP_VERSION;
		b[5] &= RADIANT_LIGHT_GROUP_CMD_ON;
		break;
	default:
		break;
	}
}

ZTEST(rx_robust, test_light_master)
{
	static struct radiant_light_master m;
	static uint8_t out[8];
	struct radiant_light_master_cfg c = {
		.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT,
		.std_modes = 0x7FFEu & ~RADIANT_PROFILE_LIGHT_MODE_BIT(3),
		.beacon_modes = true,
		.n_custom = 1u,
		.intensity_capable = true,
		.auto_intensity = true,
		.sync_brake = true,
		.battery_capacity = 0xFFu,
		.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD,
		.group_sync = true,
		.id = ID,
		.device_number = 25738u,
		.trans_type = 0x75u,
	};
	/* what a light takes on its own channel, and on the shared one */
	static const uint8_t own[] = { 0x12, 0x20, 0x21, 0x22, 0x46,
				       RADIANT_LIGHT_PAGE_GROUP_CMD };
	static const uint8_t shared[] = { 0x01, 0x20, 0x22, 0x46, RADIANT_LIGHT_PAGE_PHASE };
	uint32_t seed = 0x11647u;
	unsigned int role[3] = { 0 };

	c.custom[0].pattern = RADIANT_PROFILE_LIGHT_PATTERN_DEFINED;
	c.custom[0].segment_10ms = 10u;
	c.custom[0].seg[0] = RADIANT_PROFILE_LIGHT_LEVEL_HIGH;
	zassert_ok(radiant_light_master_init(&m, &c));

	for (unsigned int i = 0u; i < 60000u; i++) {
		struct radiant_profile_light_state st;
		uint32_t us = sweep_rnd(&seed) % 125000u;
		uint8_t segment;
		uint8_t page;
		bool acked;
		int rc;

		sweep_at(i);
		light_frame(&seed, body);
		page = body[0];
		if ((i & 1u) != 0u) {
			rc = radiant_light_master_rx(&m, body);
		} else {
			if (page == RADIANT_LIGHT_PAGE_PHASE) { /* its number is in byte 1 */
				memmove(&body[1], body, 7u);
			} else if ((i & 2u) != 0u) {
				(void)radiant_profile_light_to_shared(body);
			}
			rc = radiant_light_master_rx_shared(&m, body);
		}
		for (size_t p = 0u; p < ARRAY_SIZE(own); p++) {
			(void)sweep_took("light page", own[p],
					 (i & 1u) != 0u && rc == 0 && page == own[p]);
		}
		for (size_t p = 0u; p < ARRAY_SIZE(shared); p++) {
			(void)sweep_took("shared page", shared[p],
					 (i & 1u) == 0u && rc == 0 && page == shared[p]);
		}

		zassert_true(m.role <= RADIANT_LIGHT_SECONDARY, "role %d", m.role);
		role[m.role]++;
		zassert_true(m.role == RADIANT_LIGHT_MAIN ? m.index == 1u
			     : m.role == RADIANT_LIGHT_SECONDARY
				     ? m.index >= 2u && m.index <= 63u
				     : m.index == 0u,
			     "role %d index %u", m.role, m.index);
		zassert_true(m.n_secondaries <= RADIANT_LIGHT_MAX_SECONDARIES);
		zassert_true(m.n_secondaries == 0u || (m.poll_i < m.n_secondaries &&
						       m.relay_next < m.n_secondaries),
			     "poll %u relay %u of %u", m.poll_i, m.relay_next, m.n_secondaries);

		radiant_light_master_tick(&m);
		zassert_true(radiant_light_master_level(&m, us, &segment) <=
			     RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
		zassert_true(segment < RADIANT_PROFILE_LIGHT_SEGMENTS);
		(void)radiant_light_master_output(&m, us);
		(void)radiant_light_master_cycle_pos(&m, us);
		(void)radiant_light_master_action(&m, NULL);
		radiant_light_master_next(&m, out);
		if (out[0] == RADIANT_PROFILE_LIGHT_PAGE_STATE) {
			zassert_ok(radiant_profile_light_decode_state(out, &st));
			zassert_true(st.light_index <= RADIANT_PROFILE_LIGHT_INDEX_MAX,
				     "page 1 with index %u", st.light_index);
		}
		(void)radiant_light_master_next_shared(&m, out, &acked);
		if (i % 512u == 511u) {
			radiant_light_master_leave(&m); /* a button: start again */
		}
	}
	sweep_reached(4u);
	zassert_true(role[RADIANT_LIGHT_MAIN] > 1000u && role[RADIANT_LIGHT_SECONDARY] > 1000u,
		     "main %u secondary %u", role[RADIANT_LIGHT_MAIN],
		     role[RADIANT_LIGHT_SECONDARY]);
}

static unsigned int ctl_done;

static void on_ctl_done(void *ctx, enum radiant_light_ctrl_cmd cmd,
			enum radiant_light_ctrl_result r)
{
	ARG_UNUSED(ctx);
	for (uint8_t c = RADIANT_LIGHT_CTRL_CONNECT; c <= RADIANT_LIGHT_CTRL_DISCONNECT; c++) {
		(void)sweep_took("light command confirmed", c,
				 c == cmd && r == RADIANT_LIGHT_CTRL_OK);
	}
	ctl_done++;
}

/* The controller and group sync, both fed by lights it does not know. */
ZTEST(rx_robust, test_light_controller_and_sync)
{
	static const uint8_t pages[] = { 0x01, 0x02, 0x03, RADIANT_LIGHT_PAGE_GROUP_CMD };
	static struct radiant_light_ctrl c;
	static struct radiant_light_sync s;
	static uint8_t out[8];
	const struct radiant_light_ctrl_cfg cfg = { .controller_id = 4u, .done = on_ctl_done };
	uint32_t seed = 0xC7Cu;
	uint32_t now = 1000u;
	unsigned int asked = 0u;

	ctl_done = 0u;
	zassert_ok(radiant_light_ctrl_init(&c, &cfg, now));
	zassert_ok(radiant_light_ctrl_set_light(&c, 25738u, 0x75u));
	radiant_light_sync_init(&s, 25738u, now);

	for (unsigned int i = 0u; i < 40000u; i++) {
		struct radiant_light_group g;
		uint16_t from;
		uint32_t r = sweep_rnd(&seed);
		int32_t counts;

		sweep_at(i);
		now += r % 300u;
		sweep_body(&seed, pages, ARRAY_SIZE(pages), body);
		if ((r & 0x3000u) != 0u) {
			body[1] = (uint8_t)((r >> 16) % 3u);
			body[4] = (r & 0x40000u) != 0u ? c.seq : cfg.controller_id;
		}
		if (!radiant_light_ctrl_busy(&c)) {
			struct radiant_profile_light_settings set = {
				.light_type = 15u,
				.all_sublights = true,
				.mode = 4u,
				.adjustment = 0xFFu,
			};
			int rc = (r & 0x4000u) != 0u ? radiant_light_ctrl_connect(&c, 0u)
				 : (r & 0x8000u) != 0u
					 ? radiant_light_ctrl_settings(&c, &set)
					 : radiant_light_ctrl_disconnect(&c);

			asked += rc == 0;
		}
		radiant_light_ctrl_rx(&c, body, now);
		if (radiant_light_ctrl_next(&c, now, out) == 1) {
			radiant_light_ctrl_tx_result(&c, (r & 1u) != 0u, now);
		}
		zassert_true(ctl_done + (radiant_light_ctrl_busy(&c) ? 1u : 0u) == asked,
			     "asked %u, ended %u", asked, ctl_done);

		body[0] = RADIANT_LIGHT_BEACON_PAGE;
		(void)radiant_light_sync_step(&s, now, RADIANT_LIGHT_SYNC_LEAD, 0u,
					      (r & 0xF0000u) == 0u);
		if (radiant_light_beacon_decode(body, &g, &from) == 0) {
			zassert_true(g.domain != 0u);
			radiant_light_sync_heard(&s, (uint16_t)(r >> 4) % 40u, &g,
						 (int16_t)sweep_rnd(&seed));
		}
		zassert_true(s.n_heard <= RADIANT_LIGHT_SYNC_MEMBERS);
		zassert_true(s.n_cand <= RADIANT_LIGHT_SYNC_CANDS);
		if (radiant_light_sync_take(&s, &counts)) {
			zassert_within(counts, 0, (int32_t)RADIANT_LIGHT_SYNC_CYCLE,
				       "correction %d", counts);
		}
		(void)radiant_light_sync_take_drift(&s, &counts);
	}
	sweep_reached(100u);
	zassert_true(asked > 100u && s.stats.heard > 100u, "asked %u heard %u", asked,
		     s.stats.heard);
}

/* ---------------------------------------------------------------------------
 * RadiANT's own pages: descriptor, data, handoff, frequency
 * ---------------------------------------------------------------------------
 */

/* Random frames never make a whole descriptor, so three in four sets start
 * from a valid one with a few bytes changed. An accepted descriptor encodes
 * back to one that decodes the same, and decodes every data page in bounds. */
ZTEST(rx_robust, test_descriptor_and_data)
{
	static struct radiant_profile_desc_rx rx;
	static struct radiant_profile_descriptor d;
	static struct radiant_profile_descriptor back;
	static uint8_t frames[RADIANT_PROFILE_TLM_MAX_FRAMES * RADIANT_PROFILE_TLM_FRAME_LEN];
	static uint8_t wire[sizeof(frames)];
	uint32_t seed = 0xDE5Cu;
	unsigned int ok = 0u;
	unsigned int changed_ok = 0u;

	for (unsigned int i = 0u; i < 6000u; i++) {
		struct radiant_profile_descriptor base = {
			.version = RADIANT_PROFILE_TLM_VERSION,
			.schema_id = (uint8_t)i,
			.period = 8192u,
			.rf_index = RADIANT_PROFILE_TLM_RF_INDEX_DEFAULT,
			.n_fields = (uint8_t)(1u + i % 14u),
		};
		unsigned int changes = sweep_rnd(&seed) % 4u;
		int n;

		sweep_at(i);
		for (unsigned int k = 0u; k < base.n_fields; k++) {
			base.fields[k] = (struct radiant_profile_field){
				.id = (uint8_t)(k + 1u),
				.type = RADIANT_PROFILE_TLM_TYPE_HEART_RATE,
				.width_code = 4u,
				.page = (uint8_t)(1u + k / 6u),
				.bit_offset = (uint8_t)(8u * (k % 6u)),
			};
		}
		n = radiant_profile_desc_encode(&base, frames, RADIANT_PROFILE_TLM_MAX_FRAMES);
		zassert_true(n > 1 && n <= (int)RADIANT_PROFILE_TLM_MAX_FRAMES, "%d", n);
		for (unsigned int k = 0u; k < changes; k++) {
			size_t at = sweep_rnd(&seed) % ((size_t)n * RADIANT_PROFILE_TLM_FRAME_LEN);

			if ((sweep_rnd(&seed) & 1u) != 0u) {
				frames[at] = (uint8_t)sweep_rnd(&seed);
			} else {
				frames[at] ^= (uint8_t)(1u << (sweep_rnd(&seed) % 8u));
			}
		}

		/* The set, in pieces of one frame, with strangers between. */
		if ((i & 3u) == 0u) {
			radiant_profile_desc_rx_init(&rx);
		}
		for (int f = 0; f < n; f++) {
			sweep_bytes(&seed, body, sizeof(body));
			(void)radiant_profile_desc_rx_feed(&rx, body);
			memcpy(body, &frames[f * 8], 8u);
			(void)sweep_took("set whole by frames", 0u,
					 radiant_profile_desc_rx_feed(&rx, body) == 1);
			zassert_true(rx.count <= RADIANT_PROFILE_TLM_MAX_FRAMES);
		}
		(void)sweep_took("set whole by one long frame", 0u,
				 radiant_profile_desc_rx_feed_long(&rx, frames,
								   (uint8_t)(n * 8)) == 1);

		if (radiant_profile_desc_rx_take(&rx, &d) != 0) {
			continue;
		}
		ok++;
		changed_ok += changes != 0u;
		zassert_true(d.n_fields <= RADIANT_PROFILE_TLM_MAX_FIELDS);
		for (unsigned int p = 0u; p < 256u; p += 1u + (p >> 5) * 7u) {
			int64_t values[RADIANT_PROFILE_TLM_MAX_FIELDS] = { 0 };
			uint16_t present = 0u;
			int rc;

			sweep_bytes(&seed, body, sizeof(body));
			body[0] = (uint8_t)p;
			rc = radiant_profile_data_decode(&d, body, values, d.n_fields, &present);
			zassert_true(rc <= (int)d.n_fields, "%d of %u", rc, d.n_fields);
			zassert_true(rc < 0 || __builtin_popcount(present) == rc);
			(void)sweep_took("data page", 0u, rc > 0);
		}
		n = radiant_profile_desc_encode(&d, wire, RADIANT_PROFILE_TLM_MAX_FRAMES);
		if (sweep_took("descriptor re-encoded", 0u, n > 0)) {
			zassert_ok(radiant_profile_desc_decode(wire, (uint8_t)n, &back));
			zassert_mem_equal(&back, &d, sizeof(d));
		}
	}
	sweep_reached(500u);
	zassert_true(ok > 1000u && changed_ok > 100u, "ok %u, of them changed %u", ok, changed_ok);
}

ZTEST(rx_robust, test_tagged_command_lengths)
{
	static uint8_t buf[40];
	uint32_t seed = 0x7A6u;

	for (unsigned int i = 0u; i < 20000u; i++) {
		uint8_t len = (uint8_t)(sweep_rnd(&seed) % (sizeof(buf) + 1u));
		uint8_t *b = &buf[sizeof(buf) - len]; /* ends where the object does */
		struct radiant_profile_command cmd;
		struct radiant_profile_command_ack ack;
		uint8_t tag[8];
		uint8_t cap = (uint8_t)(sweep_rnd(&seed) % (sizeof(tag) + 1u));
		int rc;

		sweep_at(i);
		sweep_bytes(&seed, buf, sizeof(buf));
		if (len != 0u && (i & 3u) != 0u) {
			b[0] = (i & 1u) != 0u ? RADIANT_PROFILE_TLM_PAGE_COMMAND
					      : RADIANT_PROFILE_TLM_PAGE_COMMAND_ACK;
		}
		rc = radiant_profile_command_decode_tag(b, len, &cmd, tag, cap);
		zassert_true(rc <= (int)cap && rc < (int)len + (rc < 0), "rc %d", rc);
		(void)sweep_took("command and tag", 0u, rc > 0);
		rc = radiant_profile_command_ack_decode_tag(b, len, &ack, tag, cap);
		zassert_true(rc <= (int)cap && rc < (int)len + (rc < 0), "rc %d", rc);
		(void)sweep_took("acknowledgement and tag", 0u, rc > 0);
	}
	sweep_reached(30u);
}

ZTEST(rx_robust, test_handoff_and_frequency)
{
	static const uint8_t pages[] = { RADIANT_PROFILE_HANDOFF_PAGE, RADIANT_PROFILE_FREQ_PAGE };
	static struct radiant_profile_handoff_rx hrx;
	static struct radiant_profile_freq_rx frx;
	struct radiant_profile_handoff h;
	uint32_t seed = 0xF4E9u;
	unsigned int handed = 0u;
	unsigned int moved = 0u;

	radiant_profile_freq_rx_init(&frx);
	for (unsigned int i = 0u; i < 60000u; i++) {
		uint8_t order[RADIANT_PROFILE_FREQ_REACQUIRE_MAX];
		uint8_t rf;
		uint8_t n;

		sweep_at(i);
		sweep_body(&seed, pages, ARRAY_SIZE(pages), body);
		body[1] = (i & 0x40u) != 0u ? 7u : body[1]; /* one counter for both halves */
		if (body[0] == RADIANT_PROFILE_HANDOFF_PAGE) {
			body[2] = (uint8_t)((sweep_rnd(&seed) & 1u) << 4) | 1u;
		}
		if (radiant_profile_handoff_rx_frame(&hrx, body, &h) == 1) {
			handed++;
			zassert_true(h.period != 0u && h.device_type >= 1u &&
				     h.device_type <= 127u);
			zassert_true(h.phase <= RADIANT_PROFILE_HANDOFF_PHASE_MAX);
			zassert_true(radiant_profile_handoff_phase_counts(&h) <= h.period);
			(void)radiant_profile_handoff_next_slot(&h, 1000000u);
		}

		if (body[0] == RADIANT_PROFILE_FREQ_PAGE && (i & 1u) != 0u) {
			memset(&body[1], 0, 7u);
			(void)radiant_profile_freq_encode((uint8_t)(sweep_rnd(&seed) % 125u),
							  (uint8_t)(1u + i % 8u), body);
		}
		(void)radiant_profile_freq_rx_slot(&frx, body, (i % 97u) == 0u ? 7u : 8u);
		if (radiant_profile_freq_rx_due(&frx)) {
			zassert_ok(radiant_profile_freq_rx_target(&frx, &rf));
			zassert_true(rf <= 124u, "moved to %u", rf);
			radiant_profile_freq_rx_clear(&frx);
			moved++;
		}
		n = radiant_profile_freq_reacquire_order(&frx, order, sizeof(order));
		zassert_true(n >= 1u && n <= sizeof(order));
	}
	sweep_end();
	zassert_true(handed > 10u && moved > 10u, "handed %u moved %u", handed, moved);
}

/* ---------------------------------------------------------------------------
 * The bridge adapters, into the sample bus and its real sinks
 * ---------------------------------------------------------------------------
 */

static bool watching;
static uint32_t watch_source;
static int64_t last_total[256]; /* by field id: an accumulating field's last value */
static unsigned int seen_samples;

static bool watch_want(const struct radiant_sample *s)
{
	return watching && s->source == watch_source;
}

static void watch_publish(const struct radiant_sample *s)
{
	seen_samples++;
	if ((s->flags & RADIANT_SAMPLE_ACCUMULATING) != 0u) {
		zassert_true(s->raw >= last_total[s->field_id],
			     "field %u of source %u went back", s->field_id, s->source);
		last_total[s->field_id] = s->raw;
	}
}

RADIANT_SINK_DEFINE(rx_sweep_sink, watch_want, watch_publish, NULL);

static union {
	struct radiant_hr_adapter hr;
	struct radiant_power_adapter power;
	struct radiant_bsc_adapter bsc;
	struct radiant_rd_adapter rd;
	struct radiant_env_adapter env;
	struct radiant_common_adapter common;
	struct radiant_light_adapter light;
	struct radiant_radar_adapter radar;
} ad;

#define ADAPTER(_name, _init, _call)                                                               \
	static void ai_##_name(void)                                                               \
	{                                                                                          \
		_init;                                                                             \
	}                                                                                          \
	static uint32_t ad_##_name(uint32_t src, uint64_t t)                                       \
	{                                                                                          \
		return _call;                                                                      \
	}

ADAPTER(hr, radiant_hr_adapter_init(&ad.hr), radiant_hr_adapter_decode(&ad.hr, src, body, t))
ADAPTER(power, radiant_power_adapter_init(&ad.power),
	radiant_power_adapter_decode(&ad.power, src, body, t))
ADAPTER(fec, radiant_power_adapter_init(&ad.power),
	radiant_power_adapter_decode_fec(&ad.power, src, body, t))
ADAPTER(bsc, radiant_bsc_adapter_init(&ad.bsc, 0u, 0u),
	radiant_bsc_adapter_decode_combined(&ad.bsc, src, body, t))
ADAPTER(speed, radiant_bsc_adapter_init(&ad.bsc, 65535u, 3000u),
	radiant_bsc_adapter_decode_speed(&ad.bsc, src, body, t))
ADAPTER(cadence, radiant_bsc_adapter_init(&ad.bsc, 0u, 0u),
	radiant_bsc_adapter_decode_cadence(&ad.bsc, src, body, t))
ADAPTER(rd, radiant_rd_adapter_init(&ad.rd), radiant_rd_adapter_decode(&ad.rd, src, body, t))
ADAPTER(env, radiant_env_adapter_init(&ad.env), radiant_env_adapter_decode(&ad.env, src, body, t))
ADAPTER(common, radiant_common_adapter_init(&ad.common),
	radiant_common_adapter_decode(&ad.common, src, body, t))
ADAPTER(light, radiant_light_adapter_init(&ad.light),
	radiant_light_adapter_decode(&ad.light, src, body, t) +
		radiant_light_adapter_tick(&ad.light, src, t))
ADAPTER(radar, radiant_radar_adapter_init(&ad.radar),
	radiant_radar_adapter_decode(&ad.radar, src, body, t) +
		radiant_radar_adapter_tick(&ad.radar, src, t))

/* A bound source of the adapter's device type, so the rules and the Matter
 * table take its samples too. Each call posts as many samples as it says, and
 * no running total ever goes back. */
ZTEST(rx_robust, test_bridge_adapters)
{
	static const struct {
		const char *name;
		uint8_t devtype;
		void (*init)(void);
		uint32_t (*decode)(uint32_t src, uint64_t t);
		uint8_t pages[4];
		uint8_t n; /* how many of them, first to last, give a sample */
	} adapters[] = {
		{ "hr", 0x78, ai_hr, ad_hr, { 0x00, 0x04, 0x84, 0x80 }, 4 },
		{ "power", 0x0B, ai_power, ad_power, { 0x10, 0x10, 0x11, 0x12 }, 2 },
		{ "fec", 0x11, ai_fec, ad_fec, { 0x10, 0x19, 0x10, 0x19 }, 4 },
		{ "bsc", 0x79, ai_bsc, ad_bsc, { 0x00, 0x01, 0x80, 0xFF }, 4 },
		{ "speed", 0x7B, ai_speed, ad_speed, { 0x00, 0x05, 0x80, 0x85 }, 4 },
		{ "cadence", 0x7A, ai_cadence, ad_cadence, { 0x00, 0x04, 0x80, 0x84 }, 4 },
		{ "rd", 0x1E, ai_rd, ad_rd, { 0x00, 0x01, 0x00, 0x01 }, 4 },
		{ "env", 0x19, ai_env, ad_env, { 0x01, 0x01, 0x01, 0x00 }, 3 },
		{ "common", 0x19, ai_common, ad_common, { 0x54, 0x54, 0x54, 0x52 }, 3 },
		{ "light", 0x23, ai_light, ad_light, { 0x01, 0x01, 0x02, 0x03 }, 4 },
		{ "radar", 0x28, ai_radar, ad_radar, { 0x01, 0x30, 0x31, 0x57 }, 4 },
	};
	uint32_t seed = 0xB41Du;

	for (size_t a = 0u; a < ARRAY_SIZE(adapters); a++) {
		uint64_t t = 1000000u;
		uint32_t src = 0u;

		radiant_bridge_reset();
		radiant_rules_reset();
		radiant_matter_reset();
		radiant_binding_init();
		zassert_ok(radiant_binding_bind((uint16_t)(100u + a), adapters[a].devtype, 1u,
						"sweep", &src),
			   "%s", adapters[a].name);
		memset(last_total, 0, sizeof(last_total));
		seen_samples = 0u;
		watch_source = src;
		watching = true;
		adapters[a].init();
		for (unsigned int i = 0u; i < 4000u; i++) {
			uint32_t before = radiant_bridge_stats_get()->posted;
			uint32_t r = sweep_rnd(&seed);
			uint32_t n;

			sweep_at((uint32_t)a * 4000u + i);
			t += (r & 0x3Fu) == 0u ? 60000000u : (r & 0x3Fu) == 1u ? 0u : r % 2000000u;
			sweep_body(&seed, adapters[a].pages, 4u, body);
			if (adapters[a].devtype == 0x19u) { /* a subpage in use */
				body[2] = (uint8_t)((r >> 8) % 10u);
				body[3] = (uint8_t)((r >> 12) % 10u);
			}
			n = adapters[a].decode(src, t);
			zassert_equal(radiant_bridge_stats_get()->posted - before, n,
				      "%s said %u", adapters[a].name, n);
			for (size_t p = 0u; p < adapters[a].n; p++) {
				(void)sweep_took(adapters[a].name, adapters[a].pages[p],
						 n != 0u && body[0] == adapters[a].pages[p]);
			}
			(void)radiant_bridge_drain();
		}
		watching = false;
		sweep_reached(100u);
		zassert_true(seen_samples > 500u, "%s posted %u", adapters[a].name, seen_samples);
	}
	radiant_bridge_reset();
	radiant_rules_reset();
	radiant_matter_reset();
	radiant_binding_init();
}
