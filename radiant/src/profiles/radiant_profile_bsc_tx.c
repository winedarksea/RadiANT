/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_bsc_tx.c - the Bike Speed and Cadence master (0x79, 0x7A,
 * 0x7B). See <radiant/radiant_profile_bsc_tx.h>. The page bytes come from
 * radiant_profile_bsc.c's encoders; the slot decision from
 * radiant_profile_sched.
 *
 * Provenance: docs/device-profiles.md section 3.3; no code, identifier or
 * comment copied. No sdk-ant source consulted; nothing derives from libant.a.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_bsc.h>
#include <radiant/radiant_profile_bsc_tx.h>
#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_sched.h>

static bool is_separate(const struct radiant_profile_bsc_tx *tx)
{
	return tx->cfg.device_type != RADIANT_PROFILE_BSC_DEVICE_TYPE_COMBINED;
}

uint16_t radiant_profile_bsc_tx_period(uint8_t device_type)
{
	switch (device_type) {
	case RADIANT_PROFILE_BSC_DEVICE_TYPE_COMBINED:
		return RADIANT_PROFILE_BSC_PERIOD_COMBINED;
	case RADIANT_PROFILE_BSC_DEVICE_TYPE_CADENCE:
		return RADIANT_PROFILE_BSC_PERIOD_CADENCE;
	case RADIANT_PROFILE_BSC_DEVICE_TYPE_SPEED:
		return RADIANT_PROFILE_BSC_PERIOD_SPEED;
	default:
		return 0u;
	}
}

bool radiant_profile_bsc_tx_toggle(const struct radiant_profile_bsc_tx *tx)
{
	if (tx == NULL || !is_separate(tx)) {
		return false;
	}
	/* Messages, not data pages: a background page is a message too. */
	return ((tx->messages / RADIANT_PROFILE_BSC_TX_TOGGLE_INTERVAL) & 1u) != 0u;
}

/* The event a separate sensor carries in bytes 4..7. */
static const struct radiant_profile_bsc_event *own_event(const struct radiant_profile_bsc_tx *tx)
{
	return (tx->cfg.device_type == RADIANT_PROFILE_BSC_DEVICE_TYPE_CADENCE) ? &tx->crank
										 : &tx->wheel;
}

static int bsc_data_page(uint8_t page, uint8_t counter, uint8_t *body, void *user)
{
	struct radiant_profile_bsc_tx *tx = (struct radiant_profile_bsc_tx *)user;
	const struct radiant_profile_bsc_event *ev;
	uint8_t n_background;
	uint8_t background;
	bool toggle;

	(void)page;    /* one-entry rotation; this profile picks its own page */
	(void)counter; /* no event-counter byte on this device type */

	if (tx == NULL) {
		return -EINVAL;
	}
	if (!is_separate(tx)) {
		return radiant_profile_bsc_encode_combined(&tx->crank, &tx->wheel, body);
	}

	toggle = radiant_profile_bsc_tx_toggle(tx);
	ev = own_event(tx);
	tx->data_pages++;

	if ((tx->data_pages % RADIANT_PROFILE_BSC_TX_BACKGROUND_INTERVAL) != 0u) {
		return radiant_profile_bsc_encode_page0(toggle, ev, body);
	}

	n_background = tx->cfg.battery_page ? 4u : 3u;
	background = (uint8_t)(RADIANT_PROFILE_BSC_PAGE_OPER_TIME + tx->background_next);
	tx->background_next = (uint8_t)((tx->background_next + 1u) % n_background);

	switch (background) {
	case RADIANT_PROFILE_BSC_PAGE_OPER_TIME:
		return radiant_profile_bsc_encode_page1(toggle, tx->oper_time_s, ev, body);
	case RADIANT_PROFILE_BSC_PAGE_MFR:
		return radiant_profile_bsc_encode_page2(toggle, tx->cfg.manufacturer_id_8,
							tx->cfg.serial_upper16, ev, body);
	case RADIANT_PROFILE_BSC_PAGE_PRODUCT:
		return radiant_profile_bsc_encode_page3(toggle, tx->cfg.hw_version,
							tx->cfg.sw_version,
							tx->cfg.model_number_8, ev, body);
	default:
		return radiant_profile_bsc_encode_page4(toggle, tx->battery.fractional_voltage,
							tx->battery.coarse_voltage,
							tx->battery.status, ev, body);
	}
}

int radiant_profile_bsc_tx_init(struct radiant_profile_bsc_tx *tx,
				const struct radiant_profile_bsc_tx_cfg *cfg)
{
	struct radiant_profile_sched_cfg sc;

	if (tx == NULL || cfg == NULL || radiant_profile_bsc_tx_period(cfg->device_type) == 0u) {
		return -EINVAL;
	}

	memset(tx, 0, sizeof(*tx));
	tx->cfg = *cfg;
	tx->rotation[0] = RADIANT_PROFILE_BSC_PAGE_DEFAULT;
	/* Until told otherwise: voltage invalid (coarse 0x0F), status invalid. */
	tx->battery.fractional_voltage = 0xFFu;
	tx->battery.coarse_voltage = 0x0Fu;
	tx->battery.status = 0x07u;

	memset(&sc, 0, sizeof(sc));
	sc.desc = NULL; /* pages fixed by the ANT+ profile */
	sc.pages = tx->rotation;
	sc.n_pages = (uint8_t)sizeof(tx->rotation);
	sc.data_page = bsc_data_page;
	/* No common pages: slots 119/120 fall through to data. */
	sc.user = tx;
	return radiant_profile_sched_init(&tx->sched, &sc);
}

void radiant_profile_bsc_tx_set_crank(struct radiant_profile_bsc_tx *tx,
				      const struct radiant_profile_bsc_event *ev)
{
	if (tx != NULL && ev != NULL) {
		tx->crank = *ev;
	}
}

void radiant_profile_bsc_tx_set_wheel(struct radiant_profile_bsc_tx *tx,
				      const struct radiant_profile_bsc_event *ev)
{
	if (tx != NULL && ev != NULL) {
		tx->wheel = *ev;
	}
}

void radiant_profile_bsc_tx_set_operating_time(struct radiant_profile_bsc_tx *tx,
					       uint32_t seconds)
{
	if (tx != NULL) {
		/* Kept in 2 s units' range so page 1's encoder never refuses. */
		tx->oper_time_s = ((seconds / RADIANT_PROFILE_BSC_OPER_TIME_UNIT_S) &
				   RADIANT_PROFILE_BSC_OPER_TIME_MAX) *
				  RADIANT_PROFILE_BSC_OPER_TIME_UNIT_S;
	}
}

void radiant_profile_bsc_tx_set_battery(struct radiant_profile_bsc_tx *tx,
					const struct radiant_profile_common_battery *b)
{
	if (tx != NULL && b != NULL) {
		tx->battery = *b;
	}
}

enum radiant_profile_slot_kind radiant_profile_bsc_tx_next(struct radiant_profile_bsc_tx *tx,
							   uint8_t *body)
{
	enum radiant_profile_slot_kind kind;

	if (tx == NULL || body == NULL) {
		return RADIANT_PROFILE_SLOT_IDLE;
	}
	kind = radiant_profile_sched_next(&tx->sched, body);
	/* After the build: message k's toggle is (k / 4) & 1. */
	if (kind != RADIANT_PROFILE_SLOT_IDLE) {
		tx->messages++;
	}
	return kind;
}
