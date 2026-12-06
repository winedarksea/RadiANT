/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * meter_idle.h - when the power meter goes to sleep, and what its one button
 * does. Pure: no kernel, no clock, no radio. main.c feeds it the uptime and
 * the rider; tests/idle runs it on native_sim.
 *
 * IDLE. The meter is idle while nothing is being measured: power 0, or, in
 * CRANK mode, cadence 0 (a crank torque sensor sends no update while the
 * crank stands still, whatever the power). A TIME-mode (power-only) meter
 * with power and no cadence is moving: it still has watts to report.
 *
 * SLEEP. Once the meter has been idle CONTINUOUSLY for sleep_s seconds, the
 * verdict is METER_IDLE_SLEEP - unless provenance still has frames to send
 * (radiant_node_provenance_tx_pending()), which holds the meter awake
 * (METER_IDLE_HELD) until they are out. Any motion restarts the count.
 * sleep_s 0 never sleeps.
 *
 * The clock is a 32-bit millisecond uptime and every comparison is a
 * difference, so the 49.7-day wrap is harmless as long as the meter is looked
 * at more often than that (every 250 ms awake; asleep, wake restarts it).
 */

#ifndef POWER_METER_IDLE_H_
#define POWER_METER_IDLE_H_

#include <stdbool.h>
#include <stdint.h>

/* What the button resumes when nothing better is known (the boot rider). */
#define METER_IDLE_DEFAULT_POWER_W     200u
#define METER_IDLE_DEFAULT_CADENCE_RPM 90u

struct meter_idle {
	uint32_t sleep_ms;       /* 0: never sleep */
	uint32_t last_motion_ms; /* uptime of the last moving observation */
};

enum meter_idle_verdict {
	METER_IDLE_AWAKE = 0, /* moving, or not idle for long enough */
	METER_IDLE_HELD,      /* idle long enough, provenance still sending */
	METER_IDLE_SLEEP,     /* close the channel and sleep */
};

/* The rider the button stops and resumes. */
struct meter_ride {
	uint16_t power_w;
	uint8_t  cadence_rpm;
};

/* Is anything being measured? */
bool meter_idle_moving(bool crank_mode, uint16_t power_w, uint8_t cadence_rpm);

/* Start (or restart, at a wake) the idle count at now_ms. */
void meter_idle_init(struct meter_idle *s, uint32_t sleep_s, uint32_t now_ms);

/* One look: records motion, then decides. */
enum meter_idle_verdict meter_idle_step(struct meter_idle *s, uint32_t now_ms, bool moving,
					bool prov_busy);

/*
 * The rider is about to change (sw0 or the shell). A rider that was moving
 * was moving until this instant, however long ago the last look was (one a
 * minute at 1 rpm in CRANK mode): count idle from here, not from that look.
 */
void meter_idle_rider_changed(struct meter_idle *s, uint32_t now_ms, bool was_moving);

/*
 * sw0: stop a moving rider (remembering what it was doing in *ride), or
 * resume the remembered rider - the boot rider if what was remembered would
 * itself be idle. Writes the new rider to *power_w / *cadence_rpm and
 * returns true if the rider is now moving.
 */
bool meter_idle_toggle(bool crank_mode, uint16_t *power_w, uint8_t *cadence_rpm,
		       struct meter_ride *ride);

#endif /* POWER_METER_IDLE_H_ */
