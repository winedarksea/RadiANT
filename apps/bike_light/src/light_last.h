/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_last.h - the mode a light wakes up in: the last one it was lit in.
 * Kernel-free and radiant-free like light_button.h; the flash write is the
 * caller's. 8 bytes of state.
 *
 * Mode 0 and mode 61 (dark except when braking) are never kept, so a light
 * that a controller switched off does not wake up dark. The write is due 5 s
 * after the last change, and at off if light_last_changed().
 */
#ifndef LIGHT_LAST_H_
#define LIGHT_LAST_H_

#include <stdbool.h>
#include <stdint.h>

#define LIGHT_LAST_WRITE_MS 5000u

struct light_last {
	uint32_t since;    /* `mode` was new */
	uint8_t mode;      /* the last lit mode, 0 none yet */
	uint8_t stored;    /* what the flash has, 0 nothing */
};

/* A mode to wake up in (1-63 without 61). */
static inline bool light_last_lit(uint8_t mode)
{
	return mode != 0u && mode <= 63u && mode != 61u;
}

/* `stored`: what was read back, 0 if nothing was. */
static inline void light_last_init(struct light_last *l, uint8_t stored)
{
	l->since = 0u;
	l->mode = light_last_lit(stored) ? stored : 0u;
	l->stored = l->mode;
}

/* The mode the light shows, on every look or change. */
static inline void light_last_note(struct light_last *l, uint8_t mode, uint32_t now_ms)
{
	if (light_last_lit(mode) && mode != l->mode) {
		l->mode = mode;
		l->since = now_ms;
	}
}

static inline bool light_last_changed(const struct light_last *l)
{
	return l->mode != l->stored;
}

static inline bool light_last_due(const struct light_last *l, uint32_t now_ms)
{
	return light_last_changed(l) && (uint32_t)(now_ms - l->since) >= LIGHT_LAST_WRITE_MS;
}

/* `mode` was written. After a failed write: light_last_retry(). */
static inline void light_last_written(struct light_last *l, uint8_t mode)
{
	l->stored = mode;
}

static inline void light_last_retry(struct light_last *l, uint32_t now_ms)
{
	l->since = now_ms;
}

#endif /* LIGHT_LAST_H_ */
