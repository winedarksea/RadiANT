/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Bare-metal stand-in for the part of <zephyr/kernel.h> that RadiANT's API
 * layer uses. Not Zephyr's file, and not a kernel: one main loop and
 * interrupts (radiant_port.h). Every call here completes at once:
 *
 *   k_mutex   a nesting counter. Only the main loop takes it.
 *   k_sem     a counter with a limit, given from interrupts. A take with a
 *             timeout does not wait: it is either free or it fails.
 *   k_thread  not supported. radiant_ant.c creates no thread in a bare-metal
 *             build (CONFIG_RADIANT_PORT_BAREMETAL); the main loop calls
 *             radiant_ant_poll() instead.
 *   time      milliseconds from radiant_port_uptime_ms(); k_timeout_t holds
 *             microseconds.
 */

#ifndef RADIANT_PORT_ZEPHYR_KERNEL_H_
#define RADIANT_PORT_ZEPHYR_KERNEL_H_

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <radiant/radiant_port.h>
#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Interrupts ─────────────────────────────────────────────────────────── */

static inline unsigned int irq_lock(void)
{
	return radiant_port_irq_lock();
}

static inline void irq_unlock(unsigned int key)
{
	radiant_port_irq_unlock(key);
}

static inline bool k_is_in_isr(void)
{
	return radiant_port_in_isr();
}

/* ── Assertions ─────────────────────────────────────────────────────────── */

#if defined(CONFIG_ASSERT)
#define __ASSERT(test, ...)                                                                \
	do {                                                                               \
		if (!(test)) {                                                             \
			radiant_port_fatal(#test);                                         \
		}                                                                          \
	} while (0)
#else
#define __ASSERT(test, ...) do { } while (0)
#endif
#define __ASSERT_NO_MSG(test) __ASSERT(test, "")

/* ── Time ───────────────────────────────────────────────────────────────── */

typedef struct {
	int64_t us; /* < 0: forever */
} k_timeout_t;

#define K_NO_WAIT     ((k_timeout_t){.us = 0})
#define K_FOREVER     ((k_timeout_t){.us = -1})
#define K_USEC(t)     ((k_timeout_t){.us = (int64_t)(t)})
#define K_MSEC(t)     ((k_timeout_t){.us = (int64_t)(t) * 1000})
#define K_SECONDS(t)  ((k_timeout_t){.us = (int64_t)(t) * 1000000})
/* One "tick" is a microsecond here. */
#define K_TICKS(t)    ((k_timeout_t){.us = (int64_t)(t)})
#define K_TIMEOUT_EQ(a, b) ((a).us == (b).us)

static inline int64_t k_uptime_get(void)
{
	return (int64_t)radiant_port_uptime_ms();
}

static inline uint32_t k_uptime_get_32(void)
{
	return radiant_port_uptime_ms();
}

static inline void k_busy_wait(uint32_t us)
{
	radiant_port_busy_wait_us(us);
}

static inline int32_t k_sleep(k_timeout_t t)
{
	if (t.us > 0) {
		radiant_port_busy_wait_us((uint32_t)t.us);
	}
	return 0;
}

static inline int32_t k_msleep(int32_t ms)
{
	return k_sleep(K_MSEC(ms));
}

typedef struct {
	uint32_t end_ms;
	bool     never;
} k_timepoint_t;

static inline k_timepoint_t sys_timepoint_calc(k_timeout_t t)
{
	k_timepoint_t p;

	p.never = t.us < 0;
	p.end_ms = radiant_port_uptime_ms() + (uint32_t)((t.us + 999) / 1000);
	return p;
}

static inline bool sys_timepoint_expired(k_timepoint_t p)
{
	return !p.never && (int32_t)(radiant_port_uptime_ms() - p.end_ms) >= 0;
}

/* ── Threads: one, the main loop ────────────────────────────────────────── */

struct k_thread {
	int unused;
};
typedef struct k_thread *k_tid_t;

static inline k_tid_t k_current_get(void)
{
	static struct k_thread main_loop;

	return &main_loop;
}

/* ── Mutex: a nesting counter ───────────────────────────────────────────── */

struct k_mutex {
	uint32_t lock_count;
	k_tid_t  owner;
};

#define K_MUTEX_DEFINE(name) struct k_mutex name = {0u, NULL}

static inline int k_mutex_init(struct k_mutex *m)
{
	m->lock_count = 0u;
	m->owner = NULL;
	return 0;
}

static inline int k_mutex_lock(struct k_mutex *m, k_timeout_t t)
{
	ARG_UNUSED(t);
	m->lock_count++;
	m->owner = k_current_get();
	return 0;
}

static inline int k_mutex_unlock(struct k_mutex *m)
{
	if (m->lock_count == 0u) {
		return -EINVAL;
	}
	if (--m->lock_count == 0u) {
		m->owner = NULL;
	}
	return 0;
}

/* ── Semaphore: a counter, given from anywhere ──────────────────────────── */

struct k_sem {
	volatile uint32_t count;
	uint32_t          limit;
};

#define K_SEM_DEFINE(name, initial, max) struct k_sem name = {(initial), (max)}

static inline int k_sem_init(struct k_sem *s, unsigned int initial, unsigned int limit)
{
	s->count = initial;
	s->limit = limit;
	return 0;
}

static inline void k_sem_give(struct k_sem *s)
{
	unsigned int key = radiant_port_irq_lock();

	if (s->count < s->limit) {
		s->count++;
	}
	radiant_port_irq_unlock(key);
}

/* Never waits: 0 if it was available, -EBUSY if not. */
static inline int k_sem_take(struct k_sem *s, k_timeout_t t)
{
	unsigned int key = radiant_port_irq_lock();
	int rc = -EBUSY;

	ARG_UNUSED(t);
	if (s->count > 0u) {
		s->count--;
		rc = 0;
	}
	radiant_port_irq_unlock(key);
	return rc;
}

static inline unsigned int k_sem_count_get(struct k_sem *s)
{
	return s->count;
}

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PORT_ZEPHYR_KERNEL_H_ */
