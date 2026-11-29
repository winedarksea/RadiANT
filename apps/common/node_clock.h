/* SPDX-License-Identifier: Apache-2.0 */
/*
 * node_clock.h - a power node's device clock, in counts of 1/32768 s.
 *
 * docs/radiant-security.md 12.1.8: a device keeps ONE clock. Its measurement
 * updates are timed on it (the energy accumulator's dt,
 * radiant_profile_energy.h) and its 64 Hz counter C64 is divided from it, so
 * the energy and the tick grid can never drift apart. This is that clock for
 * apps/trainer and apps/power_meter: the kernel's uptime, which on the nRF
 * targets is the low-frequency timer, scaled to 32,768 Hz.
 *
 * The conversion scales the ABSOLUTE count, never a difference, so the
 * differences of successive readings telescope: no rounding accumulates
 * however many updates are taken. Exact (a plain copy) where the kernel
 * already ticks at 32,768 Hz. 64 bits of 32,768 Hz counts last 17 million
 * years; the scaling product stays inside 64 bits for 17 years at a 1 MHz
 * kernel tick.
 *
 * Header-only and included by nothing but the power nodes, so no other image
 * carries it.
 */

#ifndef NODE_CLOCK_H_
#define NODE_CLOCK_H_

#include <stdint.h>

#include <zephyr/kernel.h>

#define NODE_CLOCK_HZ 32768u

static inline uint64_t node_clock_now(void)
{
	uint64_t t = (uint64_t)k_uptime_ticks();

#if CONFIG_SYS_CLOCK_TICKS_PER_SEC == 32768
	return t;
#else
	return (t * NODE_CLOCK_HZ) / (uint64_t)CONFIG_SYS_CLOCK_TICKS_PER_SEC;
#endif
}

/* Milliseconds on the same clock, for a model that counts in them. */
static inline uint64_t node_clock_ms(uint64_t now)
{
	return (now * 1000u) / NODE_CLOCK_HZ;
}

#endif /* NODE_CLOCK_H_ */
