/* SPDX-License-Identifier: Apache-2.0 */
/* peer.h - what the three suites share: a server that is the FTMS and a few
 * readable values, and random numbers that are the same in every run. */

#ifndef PEER_H_
#define PEER_H_

#include <stdint.h>

#include <radiant/radiant_ble_ftms.h>

#include "ble_att.h"

/* The table in test_att.c, by handle. */
enum {
	H_GAP = 1,
	H_NAME = 3,
	H_LONG = 5,
	H_DIS = 6,
	H_FTMS = 7,
	H_FEATURE = 9,
	H_BIKE = 11,
	H_BIKE_CFG = 12,
	H_TRAINING = 14,
	H_TRAINING_CFG = 15,
	H_CP = 21,
	H_CP_CFG = 22,
	H_STATUS = 24,
	H_STATUS_CFG = 25,
	H_LAST = 25,
};

extern const struct ble_att_server peer_server;

/* A fresh server and machine, nobody in control. */
void peer_reset(void);

/* The machine behind the service: what it was told, and what it answers. */
extern struct peer_machine {
	enum radiant_ble_ftms_run run;
	uint32_t epoch;
	int answer;
	unsigned int targets, workouts, resets, reset_views;
	struct radiant_ble_ftms_target last;
	uint8_t data_len;
} peer_machine;

/* Write to handle h; returns the ATT error, 0 for a Write Response. */
uint8_t peer_write(uint16_t h, const uint8_t *v, uint8_t len);
/* The next packet the server sends by itself. */
uint8_t peer_next(uint8_t *out);

uint32_t peer_random(void);

#endif /* PEER_H_ */
