/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_beacon_radio.h - the two channels of group sync across riders, set up
 * the same way in apps/bike_light and radiant/port/light: the beacon this
 * light sends (radiant_light_beacon.h) and the background scan that hears the
 * others', on one channel ID.
 */

#ifndef LIGHT_BEACON_RADIO_H_
#define LIGHT_BEACON_RADIO_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_light_beacon.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_wire.h>

#include "light_beacon.h"

static inline bool light_beacon_channel(uint8_t ch, uint8_t type, uint8_t net, uint8_t ext)
{
	return radiant_ant_channel_assign(ch, type, net, ext) == RADIANT_WIRE_RESPONSE_NO_ERROR &&
	       radiant_ant_channel_id_set(ch, RADIANT_LIGHT_BEACON_DEVICE_NUMBER,
					  RADIANT_LIGHT_BEACON_DEVICE_TYPE,
					  RADIANT_LIGHT_BEACON_TRANS_TYPE) ==
		       RADIANT_WIRE_RESPONSE_NO_ERROR &&
	       radiant_ant_channel_period_set(ch, RADIANT_LIGHT_BEACON_PERIOD) ==
		       RADIANT_WIRE_RESPONSE_NO_ERROR &&
	       radiant_ant_channel_radio_freq_set(ch, RADIANT_LIGHT_BEACON_RF_FREQ) ==
		       RADIANT_WIRE_RESPONSE_NO_ERROR;
}

/* The scan is the lowest-priority thing on the radio, so it does not cost the
 * light a frame of its own channels; its frames carry the RX timestamp. The
 * beacon asks for no answer, so it is transmit-only. */
static inline bool light_beacon_channels(uint8_t beacon_ch, uint8_t scan_ch, uint8_t net,
					 uint8_t tx_power)
{
	return radiant_ant_lib_config_set(RADIANT_WIRE_LIB_CONFIG_MESG_OUT_INC_TIME_STAMP) ==
		       RADIANT_WIRE_RESPONSE_NO_ERROR &&
	       light_beacon_channel(beacon_ch, RADIANT_WIRE_CHANNEL_TYPE_MASTER_TX_ONLY, net, 0u) &&
	       radiant_ant_channel_radio_tx_power_set(beacon_ch, tx_power, 0u) ==
		       RADIANT_WIRE_RESPONSE_NO_ERROR &&
	       light_beacon_channel(scan_ch, RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY, net,
				    RADIANT_WIRE_EXT_PARAM_ALWAYS_SEARCH) &&
	       radiant_ant_search_channel_priority_set(scan_ch, 0u) ==
		       RADIANT_WIRE_RESPONSE_NO_ERROR;
}

/* Opens the closed beacon channel so that `page` goes out at `slot_us`. False:
 * refused, or too late for that slot, and the channel is closed.
 *
 * radiant books a master's first frame as the channel opens, with the page
 * written last, and refuses a page for a closed channel. So the channel is
 * opened twice: once to write the page, and closed long before its first slot. */
static inline bool light_beacon_send(uint8_t ch, uint32_t slot_us, const uint8_t *page)
{
	uint32_t wait;
	bool ok;

	if (radiant_ant_channel_open_with_offset(ch, 1u) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		return false;
	}
	ok = radiant_ant_broadcast_message_tx(ch, 8u, page) == RADIANT_WIRE_RESPONSE_NO_ERROR;
	(void)radiant_ant_channel_close(ch);
	wait = slot_us - LIGHT_BEACON_PERIOD_US - (uint32_t)radiant_radio_now();
	/* Offset 0 would leave the place to radiant. */
	return ok && wait >= 31u && wait < 2u * LIGHT_CLOCK_PERIOD_US &&
	       radiant_ant_channel_open_with_offset(ch, light_slot_offset_counts(wait)) ==
		       RADIANT_WIRE_RESPONSE_NO_ERROR;
}

#endif /* LIGHT_BEACON_RADIO_H_ */
