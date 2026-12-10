/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_bsc_tx.h - ANT+ Bike Speed and Cadence, TRANSMIT side: the
 * master for a combined sensor (device type 0x79), a cadence-only sensor
 * (0x7A) or a speed-only sensor (0x7B).
 *
 * A separate translation unit from radiant_profile_bsc.c, the same split
 * radiant_profile_fec.c / radiant_profile_fec_tx.c make: a receiver links the
 * decoder and calculator, which reach no other radiant header, and a sensor
 * links this master, which reuses that file's encoders and drives
 * radiant_profile_sched.
 *
 * Provenance: docs/device-profiles.md section 3.3 (layouts, periods and the
 * background rotation, read from Dynastream's ANT+ Embedded Reference Design
 * antplus_bike_speed_and_cadence v1.3.0 under docs/decisions.md#adr-0002), and
 * page 4 as radiant_profile_bsc.h records it. No code, identifier or comment
 * copied. No sdk-ant source consulted; nothing derives from libant.a.
 *
 * THE ROTATION.
 *   0x79  every message is the combined page (no page byte, no toggle, no
 *         background page).
 *   0x7A  page 0 every message, except one background page every 65th
 *   0x7B  message, rotating 1, 2, 3 (and 4 when cfg.battery_page is set).
 *         Byte 0 bit 7 toggles every 4 MESSAGES, background ones included.
 * No common pages: the profile carries its own manufacturer (2) and product
 * (3) pages, so the scheduler's page 80/81 slots fall through to data.
 *
 * Pure: no Zephyr header, no float, no lock.
 *
 * THREADING: the setters and radiant_profile_bsc_tx_next() must not preempt
 * each other - a setter preempted half-way through its 4-byte copy, or a
 * next() preempted between reading time and revs, puts a torn time/revs pair
 * on the air. In a node the setters run on the system workqueue (where
 * radiant_sensor_csc is driven) and next() in the ANT transmit path on the
 * radiant event thread, which is preemptible. Either wrap next() in
 * k_sched_lock()/k_sched_unlock() there (apps/treadmill does this around
 * radiant_profile_fec_tx_next() against its workqueue publisher; the call is
 * short), or hop next() onto the workqueue. Never call a setter from an ISR.
 */

#ifndef RADIANT_PROFILE_BSC_TX_H_
#define RADIANT_PROFILE_BSC_TX_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_bsc.h>
#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_sched.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One background page every this many messages (0x7A/0x7B). */
#define RADIANT_PROFILE_BSC_TX_BACKGROUND_INTERVAL 65u
/* The page toggle flips every this many messages. */
#define RADIANT_PROFILE_BSC_TX_TOGGLE_INTERVAL 4u

struct radiant_profile_bsc_tx_cfg {
	/* RADIANT_PROFILE_BSC_DEVICE_TYPE_COMBINED, _CADENCE or _SPEED. */
	uint8_t  device_type;
	/* Page 2: the 8-bit manufacturer id and the UPPER 16 bits of the
	 * serial number (the device number is the lower 16). */
	uint8_t  manufacturer_id_8;
	uint16_t serial_upper16;
	/* Page 3. */
	uint8_t  hw_version;
	uint8_t  sw_version;
	uint8_t  model_number_8;
	/* Add page 4 (battery status) to the background rotation. Off by
	 * default: a sensor that cannot measure its battery sends pages 1..3
	 * only. Ignored on 0x79. */
	bool     battery_page;
};

struct radiant_profile_bsc_tx {
	struct radiant_profile_bsc_tx_cfg cfg;
	struct radiant_profile_sched      sched;

	uint32_t messages;   /* transmitted: what the toggle counts */
	uint32_t data_pages; /* what the background interval counts */
	uint8_t  background_next;

	struct radiant_profile_bsc_event crank; /* 0x79 cadence half, 0x7A */
	struct radiant_profile_bsc_event wheel; /* 0x79 speed half, 0x7B */
	uint32_t oper_time_s;
	struct radiant_profile_common_battery battery; /* page 4's fields */

	uint8_t rotation[1];
};

/* The channel period for a device type, in 1/32768 s; 0 for anything else. */
uint16_t radiant_profile_bsc_tx_period(uint8_t device_type);

/* -EINVAL for NULL or a device type outside 0x79..0x7B. */
int radiant_profile_bsc_tx_init(struct radiant_profile_bsc_tx *tx,
				const struct radiant_profile_bsc_tx_cfg *cfg);

/* The newest crank / wheel event (time of the last revolution in 1/1024 s,
 * cumulative revolutions, both u16 and wrapping). radiant_sensor_csc gives
 * them. A crank event on 0x7B, or a wheel event on 0x7A, is stored and never
 * sent. */
void radiant_profile_bsc_tx_set_crank(struct radiant_profile_bsc_tx *tx,
				      const struct radiant_profile_bsc_event *ev);
void radiant_profile_bsc_tx_set_wheel(struct radiant_profile_bsc_tx *tx,
				      const struct radiant_profile_bsc_event *ev);

/* Page 1's cumulative operating time, seconds (sent in 2 s units, 24 bits;
 * a value past the field wraps). */
void radiant_profile_bsc_tx_set_operating_time(struct radiant_profile_bsc_tx *tx,
					       uint32_t seconds);

/* Page 4's voltage and status from now on (copied; operating time, count and
 * index are not used by page 4). radiant_battery_get_ant82() fills `b`. */
void radiant_profile_bsc_tx_set_battery(struct radiant_profile_bsc_tx *tx,
					const struct radiant_profile_common_battery *b);

/* The toggle for the message about to go out (always false on 0x79). */
bool radiant_profile_bsc_tx_toggle(const struct radiant_profile_bsc_tx *tx);

/* Fill `body` with the next message. RADIANT_PROFILE_SLOT_DATA normally;
 * RADIANT_PROFILE_SLOT_IDLE only for a NULL argument. */
enum radiant_profile_slot_kind radiant_profile_bsc_tx_next(struct radiant_profile_bsc_tx *tx,
							   uint8_t *body);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_BSC_TX_H_ */
