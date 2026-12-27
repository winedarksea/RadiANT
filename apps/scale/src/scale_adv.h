/* SPDX-License-Identifier: Apache-2.0 */
/*
 * scale_adv.h - when the scale advertises over Bluetooth.
 *
 * It advertises while somebody may want it: while it is awake, while a new
 * phone may pair, and while it still holds a reading for a collector that has
 * not connected yet. Then it stops, and starts again at the next weigh-in. The
 * Weight Scale Profile (section 5.1.2) expects this: a bonded collector waits
 * for a scale that is ready, and a scale without a connection may stop
 * advertising after 30 s.
 *
 * Pure, so that apps/scale/tests/wss can test it. scale_ble.c asks once a second.
 */
#ifndef SCALE_ADV_H
#define SCALE_ADV_H

#include <stdbool.h>
#include <stdint.h>

struct scale_adv {
	bool on;             /* advertising was last asked for */
	bool reading;        /* a stable reading is held */
	uint32_t reading_ms; /* and was taken then */
};

static inline void scale_adv_reading(struct scale_adv *a, uint32_t now_ms)
{
	a->reading_ms = now_ms;
	a->reading = true;
}

static inline void scale_adv_clear(struct scale_adv *a)
{
	a->reading = false;
}

/* `hold_s` is how long a reading waits for a collector
 * (CONFIG_RADIANT_BLE_WSS_HOLD_S); 0 is for ever. */
static inline bool scale_adv_wanted(struct scale_adv *a, bool awake, bool pairing_open,
				    uint32_t now_ms, uint32_t hold_s)
{
	if (a->reading && hold_s != 0u &&
	    (uint32_t)(now_ms - a->reading_ms) >= hold_s * 1000u) {
		a->reading = false;
	}
	return awake || pairing_open || a->reading;
}

#endif
