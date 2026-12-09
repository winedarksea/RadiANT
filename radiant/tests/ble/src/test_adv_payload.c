/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_ble_adv_payload_build(): the three applications' payloads byte for
 * byte, the element order, the devnum suffix, and the 31-byte budget
 * (overflow is -E2BIG, the exact fit is not).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_adv.h>
#include <radiant/radiant_ble_adv_payload.h>

static struct radiant_ble_adv_payload p;

/* The on-air bytes of the AD (or SD): len, type, data for each element. */
static size_t serialise(const struct radiant_ble_ad_elem *v, uint8_t n, uint8_t *out)
{
	size_t k = 0;

	for (uint8_t i = 0; i < n; i++) {
		out[k++] = (uint8_t)(v[i].len + 1u);
		out[k++] = v[i].type;
		memcpy(&out[k], v[i].data, v[i].len);
		k += v[i].len;
	}
	return k;
}

ZTEST_SUITE(ble_adv_payload, NULL, NULL, NULL, NULL, NULL);

ZTEST(ble_adv_payload, test_hrm_payload_bytes)
{
	static const uint16_t uuids[] = { 0x180D };
	const struct radiant_ble_adv_payload_cfg cfg = {
		.uuid16 = uuids, .uuid16_count = 1,
		.appearance_in = RADIANT_BLE_ADV_IN_SD, .appearance = 833,
		.name_in = RADIANT_BLE_ADV_IN_AD, .name = "RadiANT HR", .devnum = 4242,
	};
	static const uint8_t want_ad[] = {
		2, 0x01, 0x06,
		3, 0x03, 0x0D, 0x18,
		16, 0x09, 'R', 'a', 'd', 'i', 'A', 'N', 'T', ' ', 'H', 'R', ' ', '4', '2', '4', '2',
	};
	static const uint8_t want_sd[] = { 3, 0x19, 0x41, 0x03 };
	uint8_t buf[64];

	zassert_ok(radiant_ble_adv_payload_build(&p, &cfg));
	zassert_equal(p.ad_count, 3);
	zassert_equal(serialise(p.ad, p.ad_count, buf), sizeof(want_ad));
	zassert_mem_equal(buf, want_ad, sizeof(want_ad));
	zassert_equal(p.ad_bytes, sizeof(want_ad));
	zassert_equal(p.sd_count, 1);
	zassert_equal(serialise(p.sd, p.sd_count, buf), sizeof(want_sd));
	zassert_mem_equal(buf, want_sd, sizeof(want_sd));
	zassert_equal(p.sd_bytes, sizeof(want_sd));
	zassert_equal(strcmp(p.name, "RadiANT HR 4242"), 0);
}

ZTEST(ble_adv_payload, test_treadmill_payload_bytes)
{
	static const uint16_t uuids[] = { 0x1826, 0x1814 };
	static const uint8_t svc[] = { 0x26, 0x18, 0x01, 0x01, 0x00 };
	const struct radiant_ble_adv_payload_cfg cfg = {
		.uuid16 = uuids, .uuid16_count = 2,
		.svc_data = svc, .svc_data_len = sizeof(svc),
		.name_in = RADIANT_BLE_ADV_IN_SD, .name = "RadiANT Treadmill",
	};
	static const uint8_t want_ad[] = {
		2, 0x01, 0x06,
		5, 0x03, 0x26, 0x18, 0x14, 0x18,
		6, 0x16, 0x26, 0x18, 0x01, 0x01, 0x00,
	};
	uint8_t buf[64];

	zassert_ok(radiant_ble_adv_payload_build(&p, &cfg));
	zassert_equal(serialise(p.ad, p.ad_count, buf), sizeof(want_ad));
	zassert_mem_equal(buf, want_ad, sizeof(want_ad));
	zassert_equal(p.ad_bytes, RADIANT_BLE_ADV_BYTES_FLAGS + RADIANT_BLE_ADV_BYTES_UUID16(2u) +
				  RADIANT_BLE_ADV_BYTES_SVC_DATA(5u));
	zassert_equal(p.sd_count, 1);
	zassert_equal(p.sd[0].type, RADIANT_BLE_AD_NAME_COMPLETE);
	zassert_equal(p.sd[0].len, strlen("RadiANT Treadmill"));
	zassert_mem_equal(p.sd[0].data, "RadiANT Treadmill", p.sd[0].len);
	/* The service data is copied: the caller's buffer may go. */
	zassert_not_equal(p.ad[2].data, svc);
}

ZTEST(ble_adv_payload, test_flags_only_and_omitted_elements)
{
	const struct radiant_ble_adv_payload_cfg cfg = { 0 };

	zassert_ok(radiant_ble_adv_payload_build(&p, &cfg));
	zassert_equal(p.ad_count, 1);
	zassert_equal(p.ad[0].type, RADIANT_BLE_AD_FLAGS);
	zassert_equal(p.ad[0].data[0], RADIANT_BLE_AD_FLAGS_VALUE);
	zassert_equal(p.sd_count, 0);
	zassert_equal(p.name[0], '\0');
}

ZTEST(ble_adv_payload, test_ad_budget_exact_fit_and_overflow)
{
	static const uint16_t uuids[] = { 0x180D };
	/* 3 + 4 + (2 + 22) = 31: the hrm_ble name budget, exactly. */
	struct radiant_ble_adv_payload_cfg cfg = {
		.uuid16 = uuids, .uuid16_count = 1,
		.name_in = RADIANT_BLE_ADV_IN_AD, .name = "ABCDEFGHIJKLMNOPQRSTUV",
	};

	zassert_ok(radiant_ble_adv_payload_build(&p, &cfg));
	zassert_equal(p.ad_bytes, 31);

	/* One more character: refused, never a 32-byte payload. */
	cfg.name = "ABCDEFGHIJKLMNOPQRSTUVW";
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -E2BIG);
	zassert_equal(p.ad_count, 0, "nothing usable on error");

	/* The suffix counts too: 16 + " 65535" = 22 fits, 17 + 6 does not. */
	cfg.name = "ABCDEFGHIJKLMNOP";
	cfg.devnum = 65535;
	zassert_ok(radiant_ble_adv_payload_build(&p, &cfg));
	zassert_equal(p.ad_bytes, 31);
	cfg.name = "ABCDEFGHIJKLMNOPQ";
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -E2BIG);
}

ZTEST(ble_adv_payload, test_sd_budget)
{
	struct radiant_ble_adv_payload_cfg cfg = {
		.name_in = RADIANT_BLE_ADV_IN_SD,
		.name = "ABCDEFGHIJKLMNOPQRSTUVWXYZ012", /* 29 = 31 - 2 */
	};

	zassert_ok(radiant_ble_adv_payload_build(&p, &cfg));
	zassert_equal(p.sd_bytes, 31);
	/* Appearance beside it: 4 more bytes do not fit. */
	cfg.appearance_in = RADIANT_BLE_ADV_IN_SD;
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -E2BIG);
	/* ...but they do in the AD. */
	cfg.appearance_in = RADIANT_BLE_ADV_IN_AD;
	zassert_ok(radiant_ble_adv_payload_build(&p, &cfg));
}

ZTEST(ble_adv_payload, test_suffix_that_overflows_storage_falls_back)
{
	/* 29 characters: the suffix cannot fit the name store, so the base
	 * name goes alone (radiant_ble_name_with_devnum()'s rule). */
	const struct radiant_ble_adv_payload_cfg cfg = {
		.name_in = RADIANT_BLE_ADV_IN_SD,
		.name = "ABCDEFGHIJKLMNOPQRSTUVWXYZ012", .devnum = 7,
	};

	zassert_ok(radiant_ble_adv_payload_build(&p, &cfg));
	zassert_equal(strcmp(p.name, cfg.name), 0);
}

ZTEST(ble_adv_payload, test_invalid_configs)
{
	static const uint16_t uuids[5] = { 1, 2, 3, 4, 5 };
	static const uint8_t svc[RADIANT_BLE_ADV_SVC_DATA_MAX + 1] = { 0 };
	struct radiant_ble_adv_payload_cfg cfg = { 0 };

	zassert_equal(radiant_ble_adv_payload_build(NULL, &cfg), -EINVAL);
	zassert_equal(radiant_ble_adv_payload_build(&p, NULL), -EINVAL);

	cfg = (struct radiant_ble_adv_payload_cfg){ .uuid16 = uuids, .uuid16_count = 5 };
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -EINVAL, "too many UUIDs");
	cfg = (struct radiant_ble_adv_payload_cfg){ .uuid16_count = 1 };
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -EINVAL, "count without list");

	cfg = (struct radiant_ble_adv_payload_cfg){ .svc_data = svc, .svc_data_len = 1 };
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -EINVAL, "shorter than its UUID");
	cfg.svc_data_len = sizeof(svc);
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -EINVAL, "too long");
	cfg = (struct radiant_ble_adv_payload_cfg){ .svc_data_len = 3 };
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -EINVAL, "length without data");

	cfg = (struct radiant_ble_adv_payload_cfg){ .name_in = RADIANT_BLE_ADV_IN_AD };
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -EINVAL, "NULL name");
	cfg.name = "";
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -EINVAL, "empty name");
	cfg.name = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123"; /* 30 */
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -EINVAL, "longer than any element");

	cfg = (struct radiant_ble_adv_payload_cfg){
		.appearance_in = (enum radiant_ble_adv_place)9 };
	zassert_equal(radiant_ble_adv_payload_build(&p, &cfg), -EINVAL);
}

ZTEST(ble_adv_payload, test_element_order_and_appearance_bytes)
{
	static const uint16_t uuids[] = { 0x1818 };
	static const uint8_t svc[] = { 0x18, 0x18, 0xAA };
	const struct radiant_ble_adv_payload_cfg cfg = {
		.uuid16 = uuids, .uuid16_count = 1,
		.svc_data = svc, .svc_data_len = sizeof(svc),
		.appearance_in = RADIANT_BLE_ADV_IN_AD, .appearance = 0x0484,
		.name_in = RADIANT_BLE_ADV_IN_AD, .name = "PM",
	};

	zassert_ok(radiant_ble_adv_payload_build(&p, &cfg));
	zassert_equal(p.ad_count, 5);
	zassert_equal(p.ad[0].type, RADIANT_BLE_AD_FLAGS);
	zassert_equal(p.ad[1].type, RADIANT_BLE_AD_UUID16_ALL);
	zassert_equal(p.ad[2].type, RADIANT_BLE_AD_SVC_DATA16);
	zassert_equal(p.ad[3].type, RADIANT_BLE_AD_GAP_APPEARANCE);
	zassert_equal(p.ad[3].data[0], 0x84);
	zassert_equal(p.ad[3].data[1], 0x04);
	zassert_equal(p.ad[4].type, RADIANT_BLE_AD_NAME_COMPLETE);
	zassert_equal(p.ad_bytes, 3 + 4 + 5 + 4 + 4);
}
