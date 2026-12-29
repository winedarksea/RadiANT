/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_beacon_radio.h - the two channels of group sync across riders, set up
 * the same way in apps/bike_light and radiant/port/light: the beacon this
 * light sends (radiant_light_beacon.h) and the background scan that hears the
 * others', on one channel ID. Neither is opened here.
 */

#ifndef LIGHT_BEACON_RADIO_H_
#define LIGHT_BEACON_RADIO_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_light_beacon.h>
#include <radiant/radiant_wire.h>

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

#endif /* LIGHT_BEACON_RADIO_H_ */
