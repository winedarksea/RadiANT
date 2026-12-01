/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Run the production ANT-only node with a fake driver, product record and
 * radio. In the provenance image the node port reports no certificate.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_product.h>
#include <radiant/radiant_wire.h>

#include "trainer_node.h"
#include "trainer_source.h"

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
#include <radiant/radiant_node_provenance.h>

#include "prov_glue.h"
#endif

/* Pinned from the provenance-off build (smart_trainer.node, Bluefin
 * native_sim 2026-11-30); the unprovisioned build must give the same. */
#define TRACE_DIGEST 0x6fa341a2u

static uint32_t digest = 2166136261u;
static unsigned sends;
static unsigned changes;

int smart_trainer_main(void);

static int target_power(uint16_t w)
{
	zassert_equal(w, 200u);
	changes++;
	return 0;
}

const struct trainer_source_ops *trainer_source_get(void)
{
	static const struct trainer_source_ops source = {
		.name = "test",
		.max_resistance_n = 2000u,
		.set_target_power = target_power,
	};

	return &source;
}

void trainer_source_ready(void)
{
}

const struct radiant_product *radiant_product_get(void)
{
	static const struct radiant_product product = { .version = "1.2.3" };

	return &product;
}

int radiant_product_fill_common_id(const struct radiant_product *product, uint32_t serial,
				   struct radiant_profile_common_id *id)
{
	ARG_UNUSED(product);
	*id = (struct radiant_profile_common_id){
		.hw_revision = 1u,
		.manufacturer_id = 255u,
		.model_number = 1u,
		.sw_revision_main = 1u,
		.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8,
		.serial_number = serial,
	};
	return 0;
}

int radiant_product_unit_boot(uint16_t fallback_devnum, struct radiant_product_unit *unit)
{
	unit->devnum = fallback_devnum;
	unit->serial = 1234u;
	return 0;
}

radiant_ant_err_t radiant_ant_init(void)
{
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_network_address_set(uint8_t network, const uint8_t *key)
{
	ARG_UNUSED(network);
	ARG_UNUSED(key);
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_channel_assign(uint8_t ch, uint8_t type, uint8_t net, uint8_t ext)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(type);
	ARG_UNUSED(net);
	ARG_UNUSED(ext);
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_channel_id_set(uint8_t ch, uint16_t dev, uint8_t type, uint8_t trans)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
	ARG_UNUSED(trans);
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_channel_period_set(uint8_t ch, uint16_t period)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(period);
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_channel_radio_freq_set(uint8_t ch, uint8_t freq)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(freq);
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_channel_open_with_offset(uint8_t ch, uint16_t offset)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(offset);
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_broadcast_message_tx(uint8_t ch, uint8_t size, const uint8_t *body)
{
	zassert_equal(ch, 0u);
	zassert_equal(size, 8u);
	for (uint8_t i = 0; i < size; ++i) {
		digest = (digest ^ body[i]) * 16777619u;
	}
	sends++;
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
radiant_ant_err_t radiant_ant_channel_close(uint8_t ch)
{
	ARG_UNUSED(ch);
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_provenance_locked(void (*fn)(void *arg), void *arg)
{
	fn(arg);
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

enum radiant_sec_prov_state radiant_node_provenance_state(void)
{
	return RADIANT_SEC_PROV_UNPROVISIONED;
}

int prov_glue_init(const struct prov_glue_cfg *cfg, struct radiant_profile_energy *energy)
{
	ARG_UNUSED(cfg);
	ARG_UNUSED(energy);
	zassert_unreachable("unprovisioned node initialized the slot client");
	return -EINVAL;
}

int prov_glue_serve(void)
{
	zassert_unreachable("unprovisioned node started serving");
	return -EINVAL;
}

void prov_glue_unserve(void)
{
}

void prov_glue_prefetch(void)
{
	zassert_unreachable("unprovisioned node tried to prefetch a provenance page");
}

void prov_glue_transmit(void)
{
	zassert_unreachable("unprovisioned node tried to latch a provenance transmit");
}

bool prov_glue_intercept(uint8_t ch, const uint8_t *frame, size_t len)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(frame);
	ARG_UNUSED(len);
	return false;
}

void prov_glue_firmware_id(const char *version, uint8_t variant, uint32_t build_id, uint8_t out[8])
{
	ARG_UNUSED(version);
	ARG_UNUSED(variant);
	ARG_UNUSED(build_id);
	ARG_UNUSED(out);
	zassert_unreachable("unprovisioned node built a provenance firmware id");
}

const struct radiant_profile_fec_tx_ext prov_glue_fec_ext;
#endif

ZTEST(smart_trainer_node, test_legacy_fec_trace)
{
	const uint8_t tx_event[] = { 0u, 0x01u, RADIANT_WIRE_EVENT_TX };
	const uint8_t target[] = { 0u, 0x31u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x20u, 0x03u };
	const struct radiant_ant_msg tx = {
		.id = RADIANT_WIRE_MESG_RESPONSE_EVENT_ID, .len = sizeof(tx_event), .data = tx_event,
	};
	const struct radiant_ant_msg ack = {
		.id = RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID, .len = sizeof(target), .data = target,
	};
	struct trainer_report report = {
		.pedalling = true,
		.power_valid = true,
		.cadence_valid = true,
		.cadence_rpm = 90u,
		.speed_valid = true,
		.speed_mm_s = 4000u,
	};

	zassert_ok(smart_trainer_main());
	for (unsigned i = 0; i < 136u; ++i) {
		report.power_w = 100u + i;
		trainer_node_report(&report);
		if (i % 5u == 0u) {
			radiant_ant_on_message(&ack);
		}
		k_sleep(K_MSEC(250));
		radiant_ant_on_message(&tx);
	}
	zassert_equal(changes, 28u);
	zassert_equal(sends, 137u);
	zassert_equal(digest, TRACE_DIGEST, "FE-C digest: 0x%08x", digest);
}

ZTEST_SUITE(smart_trainer_node, NULL, NULL, NULL, NULL, NULL);
