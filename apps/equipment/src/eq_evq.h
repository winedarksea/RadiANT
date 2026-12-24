/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_evq.h - the queue from radiant's event thread to a consumer that can be busy:
 * a write to flash or a reset holds the system work queue for longer than the queue
 * lasts at 120 messages a second.
 *
 * Two classes. Data (a page, a burst packet, a slot that went by) may be lost: the
 * next one says the same. A state event (closed, lost, the end of a transfer) comes
 * once, and whoever misses it waits for ever: into a full queue it goes in place of
 * the oldest data. When all is state, the older of two of one type goes. So with more
 * places than types of state event none is ever lost, and the order is kept.
 *
 * The first byte of an event is its type.
 */
#ifndef EQ_EVQ_H_
#define EQ_EVQ_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EQ_EVQ_MAX 32            /* one bit of `state` each */

struct eq_evq {
	struct k_spinlock lock;
	struct k_sem have;       /* as many as there are events */
	uint8_t *buf;            /* the oldest first */
	uint8_t size;
	uint8_t cap;
	uint8_t n;
	uint32_t state;          /* bit k: event k is a state event */
	uint32_t dropped;        /* data, or a state event with a newer one of its type */
};

#define EQ_EVQ_DEFINE(name, type, places)                                                 \
	BUILD_ASSERT((places) <= EQ_EVQ_MAX && sizeof(type) <= UINT8_MAX);                \
	static uint8_t name##_buf[(places) * sizeof(type)];                               \
	static struct eq_evq name = {                                                     \
		.have = Z_SEM_INITIALIZER(name.have, 0, (places)),                        \
		.buf = name##_buf, .size = sizeof(type), .cap = (places),                 \
	}

/* From any context. False: something was dropped, never a `state` event that is the
 * newest of its type. */
bool eq_evq_put(struct eq_evq *q, const void *ev, bool state);
/* The oldest one: 0, or -EAGAIN or -EBUSY after `timeout`. One consumer. */
int eq_evq_get(struct eq_evq *q, void *ev, k_timeout_t timeout);

#ifdef __cplusplus
}
#endif

#endif /* EQ_EVQ_H_ */
