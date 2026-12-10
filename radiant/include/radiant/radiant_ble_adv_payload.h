/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_adv_payload.h - the advertising and scan-response payload of a
 * RadiANT BLE peripheral, built once instead of hand-written per application.
 *
 * WHY. apps/hrm_ble, apps/smart_trainer and apps/treadmill each carried their
 * own `ad[]`/`sd[]` arrays: flags, a 16-bit service UUID list, FTMS Service
 * Data, the name with its devnum suffix patched into `data_len` after
 * bt_set_name(), the appearance, and BUILD_ASSERTs doing the 31-byte sums by
 * hand. One builder now does it, and checks the budget itself.
 *
 * IT WRAPS ZEPHYR, IT DOES NOT REPLACE IT. The output is Zephyr's own
 * `struct bt_data` arrays for bt_le_adv_start() (through radiant_ble_adv,
 * which restarts the advertiser), the appearance is CONFIG_BT_DEVICE_APPEARANCE
 * (the GAP service's value), and the name is CONFIG_BT_DEVICE_NAME with the
 * " <devnum>" suffix of CONFIG_RADIANT_BLE_NAME_DEVNUM_SUFFIX, also given to
 * bt_set_name() so GAP's Device Name agrees with the advertisement.
 *
 * What goes where:
 *   advertising data (AD):  flags (LE General Discoverable, BR/EDR not
 *                           supported), the complete list of 16-bit service
 *                           UUIDs, the Service Data, then the appearance and
 *                           the name if the configuration places them here;
 *   scan response (SD):     the appearance and the name if placed here.
 * Each is at most 31 bytes (legacy advertising); every element costs a
 * length and a type byte on top of its data. A payload over 31 bytes is
 * -E2BIG from the builder, never a bt_le_adv_start() that fails with -EINVAL
 * forever while ANT+ keeps transmitting. The RADIANT_BLE_ADV_BYTES_* macros
 * let an application keep a BUILD_ASSERT on its own name budget as well.
 *
 * The builder is pure (radiant_ble_adv_payload.c, no kernel, no Bluetooth
 * host); radiant/tests/ble runs it on native_sim. The Zephyr half is
 * radiant_ble_adv_payload_init() in radiant_ble_adv.c.
 */
#ifndef RADIANT_BLE_ADV_PAYLOAD_H_
#define RADIANT_BLE_ADV_PAYLOAD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Legacy advertising and scan-response data, bytes. */
#define RADIANT_BLE_ADV_DATA_MAX     31u
#define RADIANT_BLE_ADV_UUID16_MAX   4u
#define RADIANT_BLE_ADV_SVC_DATA_MAX 16u /* the 16-bit UUID included */
#define RADIANT_BLE_ADV_NAME_MAX     29u /* the most one element can carry */
#define RADIANT_BLE_ADV_ELEMS_MAX    5u

/* AD types (Core Specification Supplement, Part A), Zephyr's BT_DATA_*. */
#define RADIANT_BLE_AD_FLAGS          0x01u
#define RADIANT_BLE_AD_UUID16_ALL     0x03u
#define RADIANT_BLE_AD_NAME_COMPLETE  0x09u
#define RADIANT_BLE_AD_SVC_DATA16     0x16u
#define RADIANT_BLE_AD_GAP_APPEARANCE 0x19u
/* LE General Discoverable Mode | BR/EDR Not Supported. */
#define RADIANT_BLE_AD_FLAGS_VALUE    0x06u

/* What each element costs, for an application's BUILD_ASSERTs. */
#define RADIANT_BLE_ADV_BYTES_FLAGS          3u
#define RADIANT_BLE_ADV_BYTES_UUID16(n)      (2u + 2u * (n))
#define RADIANT_BLE_ADV_BYTES_SVC_DATA(len)  (2u + (len))
#define RADIANT_BLE_ADV_BYTES_APPEARANCE     4u
#define RADIANT_BLE_ADV_BYTES_NAME(chars)    (2u + (chars))

enum radiant_ble_adv_place {
	RADIANT_BLE_ADV_OMIT = 0,
	RADIANT_BLE_ADV_IN_AD, /* the advertising data */
	RADIANT_BLE_ADV_IN_SD, /* the scan response */
};

struct radiant_ble_adv_payload_cfg {
	/* The complete list of 16-bit service UUIDs, in the AD. 0..4. */
	const uint16_t *uuid16;
	uint8_t uuid16_count;
	/* Service Data - 16-bit UUID, the UUID first (little-endian), as
	 * radiant_ble_ftms_service_data() writes it. NULL / 0 for none;
	 * otherwise 2..RADIANT_BLE_ADV_SVC_DATA_MAX bytes. In the AD. */
	const uint8_t *svc_data;
	uint8_t svc_data_len;
	/* The appearance. radiant_ble_adv_payload_init() takes the value from
	 * CONFIG_BT_DEVICE_APPEARANCE whatever is written here. */
	enum radiant_ble_adv_place appearance_in;
	uint16_t appearance;
	/* The complete local name: `name`, plus " <devnum>" when devnum is not
	 * 0 and the result still fits RADIANT_BLE_ADV_NAME_MAX (else `name`
	 * alone, as radiant_ble_name_with_devnum()). The init glue passes
	 * devnum 0 unless CONFIG_RADIANT_BLE_NAME_DEVNUM_SUFFIX. */
	enum radiant_ble_adv_place name_in;
	const char *name;
	uint16_t devnum;
};

/* One AD structure; the layout of Zephyr's struct bt_data. */
struct radiant_ble_ad_elem {
	uint8_t type;
	uint8_t len;
	const uint8_t *data;
};

/* The built payload. The elements point into it: keep it in static storage
 * for as long as anything advertises from it. */
struct radiant_ble_adv_payload {
	uint8_t flags;
	uint8_t uuid16[2u * RADIANT_BLE_ADV_UUID16_MAX];
	uint8_t appearance[2];
	uint8_t svc_data[RADIANT_BLE_ADV_SVC_DATA_MAX];
	char name[RADIANT_BLE_ADV_NAME_MAX + 1u];
	uint8_t name_len;
	struct radiant_ble_ad_elem ad[RADIANT_BLE_ADV_ELEMS_MAX];
	uint8_t ad_count;
	uint8_t ad_bytes; /* on-air bytes of the AD */
	struct radiant_ble_ad_elem sd[RADIANT_BLE_ADV_ELEMS_MAX];
	uint8_t sd_count;
	uint8_t sd_bytes;
};

/*
 * Build `p` from `cfg`. Returns 0; -EINVAL for a NULL argument, more than
 * RADIANT_BLE_ADV_UUID16_MAX UUIDs (or a NULL list with a count), Service
 * Data shorter than its UUID or longer than RADIANT_BLE_ADV_SVC_DATA_MAX, a
 * placed name that is NULL, empty or longer than RADIANT_BLE_ADV_NAME_MAX, or
 * a place that is not one of the three; -E2BIG when the AD or the SD would
 * exceed RADIANT_BLE_ADV_DATA_MAX. On error `p` holds nothing usable.
 */
int radiant_ble_adv_payload_build(struct radiant_ble_adv_payload *p,
				  const struct radiant_ble_adv_payload_cfg *cfg);

/* ── Zephyr glue (CONFIG_RADIANT_BLE) ─────────────────────────────────────── */

struct bt_data;
struct bt_le_adv_param;

/* Zephyr's struct bt_data array for a built payload's AD (or SD) into
 * out[cap]. Returns the element count, or 0 when cap is too small. */
size_t radiant_ble_adv_payload_ad(const struct radiant_ble_adv_payload *p,
				  struct bt_data *out, size_t cap);
size_t radiant_ble_adv_payload_sd(const struct radiant_ble_adv_payload *p,
				  struct bt_data *out, size_t cap);

/*
 * The usual path: build into the layer's own static payload, with the
 * appearance from CONFIG_BT_DEVICE_APPEARANCE and the devnum suffix only under
 * CONFIG_RADIANT_BLE_NAME_DEVNUM_SUFFIX; give the advertised name to
 * bt_set_name() when it differs from CONFIG_BT_DEVICE_NAME (with
 * CONFIG_BT_DEVICE_NAME_DYNAMIC); and register the arrays with
 * radiant_ble_adv_init(). Call once, after bt_enable() and before
 * radiant_ble_adv_ensure(). Returns 0 or the builder's / radiant_ble_adv_init()'s
 * error; a bt_set_name() failure is logged and not fatal.
 */
int radiant_ble_adv_payload_init(const struct bt_le_adv_param *param,
				 const struct radiant_ble_adv_payload_cfg *cfg);

/* The advertised name after radiant_ble_adv_payload_init() (for logs), or
 * "" before it. */
const char *radiant_ble_adv_payload_name(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_ADV_PAYLOAD_H_ */
