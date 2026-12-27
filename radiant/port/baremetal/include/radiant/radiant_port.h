/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_port.h - what a bare-metal chip port gives RadiANT.
 *
 * RadiANT's core (scheduler, channels, frames, bursts, acknowledgements,
 * search) has no Zephyr includes. Only the radiant_ant_* API layer
 * (src/ant_api/radiant_ant.c) uses a handful of kernel calls: a lock, a
 * doorbell, an uptime and a log. A bare-metal build compiles that file
 * unchanged against the small headers next to this one
 * (port/baremetal/include/zephyr/...), which map those calls onto the hooks
 * below. Nothing here knows a chip.
 *
 * The model is one main loop plus interrupts:
 *
 *   - the radio backend's interrupts deliver radio events, as on Zephyr;
 *   - the main loop calls radiant_ant_poll() (radiant_ant.h) as often as it
 *     can, which does what the event thread does on Zephyr: deliver queued
 *     messages to radiant_ant_on_message() and run housekeeping;
 *   - nothing blocks. A mutex is a counter, a semaphore is a flag.
 *
 * A chip port defines RADIANT_PORT_CORTEX_M (any Cortex-M) to get inline
 * interrupt masking, or implements radiant_port_irq_lock(),
 * radiant_port_irq_unlock() and radiant_port_in_isr() itself (a host build,
 * a RISC-V part). It always implements radiant_port_uptime_ms(); the rest
 * have weak defaults in radiant_port.c.
 */

#ifndef RADIANT_PORT_H_
#define RADIANT_PORT_H_

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(RADIANT_PORT_CORTEX_M)
/* PRIMASK: masks every interrupt but NMI and HardFault. Nests: the key is
 * the previous PRIMASK. */
static inline unsigned int radiant_port_irq_lock(void)
{
	unsigned int key;

	__asm volatile("mrs %0, primask\n\tcpsid i" : "=r"(key)::"memory");
	return key;
}

static inline void radiant_port_irq_unlock(unsigned int key)
{
	__asm volatile("msr primask, %0" ::"r"(key) : "memory");
}

static inline bool radiant_port_in_isr(void)
{
	unsigned int ipsr;

	__asm volatile("mrs %0, ipsr" : "=r"(ipsr));
	return (ipsr & 0x1FFu) != 0u;
}
#else
unsigned int radiant_port_irq_lock(void);
void radiant_port_irq_unlock(unsigned int key);
bool radiant_port_in_isr(void);
#endif

/* Milliseconds since start, wrapping at 2^32. Required. */
uint32_t radiant_port_uptime_ms(void);

/* Spin for about `us` microseconds. Weak default: spins on
 * radiant_port_uptime_ms(), so a port with a finer clock should override it. */
void radiant_port_busy_wait_us(uint32_t us);

/* A unique id for this chip, for radiant_ant_serial_number_get() and for a
 * light's device number. Returns the bytes written, or a negative number if
 * there is none. Weak default: none. */
int radiant_port_device_id(uint8_t *buf, size_t len);

/* Log levels, as Zephyr numbers them. */
#define RADIANT_PORT_LOG_ERR 1
#define RADIANT_PORT_LOG_WRN 2
#define RADIANT_PORT_LOG_INF 3
#define RADIANT_PORT_LOG_DBG 4

/* One log line, printf-style, without its newline. Weak default: dropped.
 * Called from thread context only (the API layer logs from there). */
void radiant_port_vlog(int level, const char *fmt, va_list ap);

/* A failed assertion or a fatal error. Weak default: spins with interrupts
 * masked, so a watchdog resets the chip. */
void radiant_port_fatal(const char *what);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PORT_H_ */
