/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The ANT+ half: one Bike Speed and Cadence master channel, fed by the
 * radiant_profile_bsc_tx page rotation. The channel set-up is
 * samples/hr_transmitter's; the profile decides what each message carries.
 */

#include <zephyr/kernel.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_profile_bsc_tx.h>

#include "csc.h"

#define CSC_CHANNEL 0u
#define CSC_NETWORK 0u
#define CSC_RF_FREQ 57u   /* 2457 MHz, the ANT+ frequency */
/* ANT+ transmission type: independent channel, no extended device number. */
#define CSC_TX_TYPE 0x01u

/* The ANT+ network key. Without it nothing can hear this channel. */
static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

static struct radiant_profile_bsc_tx tx;

/*
 * The setters below run on the system workqueue and next() on the RadiANT
 * event thread. They must not preempt each other half-way through a 4-byte
 * event (radiant_profile_bsc_tx.h, THREADING), so both sides hold the
 * scheduler lock: each call is a few dozen instructions.
 */
void csc_ant_update(const struct radiant_sensor_csc *csc, uint32_t uptime_s)
{
	struct radiant_profile_bsc_event wheel;
	struct radiant_profile_bsc_event crank;

	radiant_sensor_csc_bsc_wheel(csc, &wheel);
	radiant_sensor_csc_bsc_crank(csc, &crank);
	k_sched_lock();
	radiant_profile_bsc_tx_set_wheel(&tx, &wheel);
	radiant_profile_bsc_tx_set_crank(&tx, &crank);
	radiant_profile_bsc_tx_set_operating_time(&tx, uptime_s);
	k_sched_unlock();
}

/* EVENT_TX: a message has just gone out, so queue the next one. */
void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	uint8_t body[8];

	if (msg->id != RADIANT_WIRE_MESG_RESPONSE_EVENT_ID ||
	    msg->len < RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE ||
	    msg->data[0] != CSC_CHANNEL || msg->data[2] != RADIANT_WIRE_EVENT_TX) {
		return;
	}
	k_sched_lock();
	(void)radiant_profile_bsc_tx_next(&tx, body);
	k_sched_unlock();
	(void)radiant_ant_broadcast_message_tx(CSC_CHANNEL, sizeof(body), body);
}

#define TRY(call)                                                    \
	do {                                                         \
		radiant_ant_err_t rc_ = (call);                      \
		if (rc_ != RADIANT_WIRE_RESPONSE_NO_ERROR) {         \
			printk("%s failed: 0x%02x\n", #call, rc_);   \
			return -EIO;                                 \
		}                                                    \
	} while (0)

int csc_ant_start(uint16_t devnum, uint32_t serial)
{
	const uint8_t type = CONFIG_CSC_SENSOR_DEVICE_TYPE;
	const struct radiant_profile_bsc_tx_cfg cfg = {
		.device_type = type,
		/* 255 is the development manufacturer id: set your own. */
		.manufacturer_id_8 = 255u,
		.serial_upper16 = (uint16_t)(serial >> 16),
		.hw_version = 1u,
		.sw_version = 1u,
		.model_number_8 = 1u,
	};
	int err = radiant_profile_bsc_tx_init(&tx, &cfg);

	if (err != 0) {
		return err;
	}
	TRY(radiant_ant_init());
	TRY(radiant_ant_network_address_set(CSC_NETWORK, ant_plus_key));
	TRY(radiant_ant_channel_assign(CSC_CHANNEL, RADIANT_WIRE_CHANNEL_TYPE_MASTER,
				       CSC_NETWORK, 0u));
	TRY(radiant_ant_channel_id_set(CSC_CHANNEL, devnum, type, CSC_TX_TYPE));
	TRY(radiant_ant_channel_period_set(CSC_CHANNEL, radiant_profile_bsc_tx_period(type)));
	TRY(radiant_ant_channel_radio_freq_set(CSC_CHANNEL, CSC_RF_FREQ));
	/* The first message goes out empty; EVENT_TX after it starts the data. */
	TRY(radiant_ant_channel_open(CSC_CHANNEL));
	return 0;
}
