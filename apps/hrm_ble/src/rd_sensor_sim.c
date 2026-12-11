/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * A simulated running-dynamics source: an easy run with a slow wander, so a
 * display shows plausible, changing numbers. Cadence 85-90 strides/min,
 * ground contact time ~240 ms, vertical oscillation ~90 mm, stance ~35 %,
 * balance ~50 %, running (not walking). Step length and vertical ratio are
 * left 0 so the node derives them from the leader's speed, and falls back to
 * 1000 mm / 9 % without one.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include "rd_sensor.h"

static int sim_start(void)
{
	return 0;
}

/* A triangle wave in [0, span] with the given period, so the figures move
 * without a maths library. */
static uint32_t tri(uint32_t now_ms, uint32_t period_ms, uint32_t span)
{
	uint32_t ph = now_ms % period_ms;
	uint32_t half = period_ms / 2u;

	return (ph < half) ? (ph * span / half) : ((period_ms - ph) * span / half);
}

static int sim_read(uint32_t now_ms, struct rd_sensor_reading *out)
{
	if (out == NULL) {
		return -EINVAL;
	}
	out->cadence_x100 = (uint16_t)(8500u + tri(now_ms, 40000u, 500u));
	out->gct_ms = (uint16_t)(235u + tri(now_ms, 27000u, 12u));
	out->vert_osc_x10_mm = (uint16_t)(880u + tri(now_ms, 33000u, 40u));
	out->stance_x100 = (uint16_t)(3450u + tri(now_ms, 31000u, 100u));
	out->balance_x100 = (uint16_t)(4950u + tri(now_ms, 23000u, 100u));
	out->step_length_mm = 0u;
	out->vert_ratio_x100 = 0u;
	out->walking = false;
	return 0;
}

static const struct rd_sensor_api sim_api = {
	.start = sim_start,
	.read = sim_read,
};

const struct rd_sensor_api *rd_sensor_get(void)
{
	return &sim_api;
}
