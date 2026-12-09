/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_adv_payload.c - the advertising payload builder, pure: no
 * kernel, no Bluetooth host. Compiled into an image by CONFIG_RADIANT_BLE and,
 * unmodified, by radiant/tests/ble on native_sim. See
 * <radiant/radiant_ble_adv_payload.h>.
 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_ble_adv.h>
#include <radiant/radiant_ble_adv_payload.h>

static bool place_ok(enum radiant_ble_adv_place pl)
{
	return pl == RADIANT_BLE_ADV_OMIT || pl == RADIANT_BLE_ADV_IN_AD ||
	       pl == RADIANT_BLE_ADV_IN_SD;
}

/* Append one element to the AD or the SD. -E2BIG past 31 bytes. */
static int add(struct radiant_ble_adv_payload *p, enum radiant_ble_adv_place where,
	       uint8_t type, const uint8_t *data, uint8_t len)
{
	struct radiant_ble_ad_elem *v = (where == RADIANT_BLE_ADV_IN_SD) ? p->sd : p->ad;
	uint8_t *count = (where == RADIANT_BLE_ADV_IN_SD) ? &p->sd_count : &p->ad_count;
	uint8_t *bytes = (where == RADIANT_BLE_ADV_IN_SD) ? &p->sd_bytes : &p->ad_bytes;
	uint32_t cost = 2u + (uint32_t)len;

	if (*count >= RADIANT_BLE_ADV_ELEMS_MAX || *bytes + cost > RADIANT_BLE_ADV_DATA_MAX) {
		return -E2BIG;
	}
	v[*count].type = type;
	v[*count].len = len;
	v[*count].data = data;
	(*count)++;
	*bytes = (uint8_t)(*bytes + cost);
	return 0;
}

int radiant_ble_adv_payload_build(struct radiant_ble_adv_payload *p,
				  const struct radiant_ble_adv_payload_cfg *cfg)
{
	int rc;

	if (p == NULL || cfg == NULL) {
		return -EINVAL;
	}
	memset(p, 0, sizeof(*p));

	if (cfg->uuid16_count > RADIANT_BLE_ADV_UUID16_MAX ||
	    (cfg->uuid16 == NULL && cfg->uuid16_count > 0u)) {
		return -EINVAL;
	}
	if (cfg->svc_data != NULL &&
	    (cfg->svc_data_len < 2u || cfg->svc_data_len > RADIANT_BLE_ADV_SVC_DATA_MAX)) {
		return -EINVAL;
	}
	if (cfg->svc_data == NULL && cfg->svc_data_len != 0u) {
		return -EINVAL;
	}
	if (!place_ok(cfg->appearance_in) || !place_ok(cfg->name_in)) {
		return -EINVAL;
	}
	if (cfg->name_in != RADIANT_BLE_ADV_OMIT) {
		size_t base_len;

		if (cfg->name == NULL) {
			return -EINVAL;
		}
		base_len = strlen(cfg->name);
		if (base_len == 0u || base_len > RADIANT_BLE_ADV_NAME_MAX) {
			return -EINVAL;
		}
		if (cfg->devnum != 0u &&
		    radiant_ble_name_with_devnum(p->name, sizeof(p->name), cfg->name,
						 cfg->devnum) > 0) {
			p->name_len = (uint8_t)strlen(p->name);
		} else {
			memcpy(p->name, cfg->name, base_len + 1u);
			p->name_len = (uint8_t)base_len;
		}
	}

	/* The AD, in its fixed order. */
	p->flags = RADIANT_BLE_AD_FLAGS_VALUE;
	rc = add(p, RADIANT_BLE_ADV_IN_AD, RADIANT_BLE_AD_FLAGS, &p->flags, 1u);
	if (rc == 0 && cfg->uuid16_count > 0u) {
		for (uint8_t i = 0u; i < cfg->uuid16_count; i++) {
			p->uuid16[2u * i] = (uint8_t)(cfg->uuid16[i] & 0xFFu);
			p->uuid16[2u * i + 1u] = (uint8_t)(cfg->uuid16[i] >> 8);
		}
		rc = add(p, RADIANT_BLE_ADV_IN_AD, RADIANT_BLE_AD_UUID16_ALL, p->uuid16,
			 (uint8_t)(2u * cfg->uuid16_count));
	}
	if (rc == 0 && cfg->svc_data != NULL) {
		memcpy(p->svc_data, cfg->svc_data, cfg->svc_data_len);
		rc = add(p, RADIANT_BLE_ADV_IN_AD, RADIANT_BLE_AD_SVC_DATA16, p->svc_data,
			 cfg->svc_data_len);
	}
	if (rc == 0 && cfg->appearance_in != RADIANT_BLE_ADV_OMIT) {
		p->appearance[0] = (uint8_t)(cfg->appearance & 0xFFu);
		p->appearance[1] = (uint8_t)(cfg->appearance >> 8);
		rc = add(p, cfg->appearance_in, RADIANT_BLE_AD_GAP_APPEARANCE, p->appearance, 2u);
	}
	if (rc == 0 && cfg->name_in != RADIANT_BLE_ADV_OMIT) {
		rc = add(p, cfg->name_in, RADIANT_BLE_AD_NAME_COMPLETE, (const uint8_t *)p->name,
			 p->name_len);
	}
	if (rc != 0) {
		memset(p, 0, sizeof(*p));
	}
	return rc;
}
