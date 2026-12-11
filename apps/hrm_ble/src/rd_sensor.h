/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The running-dynamics source seam (CONFIG_HRM_RUNNING_DYNAMICS): what a
 * manufacturer implements to put real running dynamics on the RD channel.
 *
 * PULL, NOT PUSH - the opposite of hrm_sensor.h, and for the reason that
 * header gives in reverse. A heartbeat is an edge whose instant matters, so
 * the driver pushes it. Running dynamics are filtered per-stride figures
 * (cadence, ground contact time, vertical oscillation...) that an IMU
 * pipeline refreshes every step. Nothing is lost by sampling them: the
 * profile's own pages carry instantaneous filtered values, at ~2 Hz each.
 * So the node tick asks for the current figures.
 *
 * CONTEXT. read() is called only from the system workqueue (the node tick),
 * which is also the only context that writes struct radiant_profile_rd. The
 * radiant event thread reads that struct in radiant_profile_rd_next() under
 * k_sched_lock(), the same two-context rule hrm_sensor.h states for heart
 * rate. A source that fills its figures from an ISR keeps its own snapshot
 * and copies it out here.
 *
 * Step length and vertical ratio depend on speed. The node derives them from
 * the session leader's page 0x10 speed when it has one (step length = speed /
 * step rate, vertical ratio = vertical oscillation / step length), and uses
 * the source's own values otherwise - so a source without a speed estimate
 * may leave them 0.
 */

#ifndef RD_SENSOR_H_
#define RD_SENSOR_H_

#include <stdbool.h>
#include <stdint.h>

/* Physical units, not wire scale: the node converts once, in one place. */
struct rd_sensor_reading {
	uint16_t cadence_x100;     /* strides/min * 100; 0 = no motion */
	uint16_t gct_ms;           /* ground contact time; 0 = no motion */
	uint16_t vert_osc_x10_mm;  /* vertical oscillation, mm * 10 */
	uint16_t stance_x100;      /* stance time, % * 100 */
	uint16_t balance_x100;     /* ground contact balance, left %, * 100 */
	uint16_t step_length_mm;   /* 0 = derive from leader speed */
	uint16_t vert_ratio_x100;  /* % * 100; 0 = derive */
	bool     walking;
};

struct rd_sensor_api {
	/* Bring the source up. Called once from main(). 0 or -errno. */
	int (*start)(void);
	/* The current figures at `now_ms`. 0, or -EAGAIN for "nothing yet"
	 * (the node then sends every field as invalid/no motion). */
	int (*read)(uint32_t now_ms, struct rd_sensor_reading *out);
};

/* The one registered source (a Kconfig choice picks the arm, as for heart
 * rate). Today only the simulator exists: src/rd_sensor_sim.c. */
const struct rd_sensor_api *rd_sensor_get(void);

#endif /* RD_SENSOR_H_ */
