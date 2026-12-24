/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_evq.c - see eq_evq.h.
 */
#include <errno.h>
#include <string.h>

#include "eq_evq.h"

static uint8_t *at(const struct eq_evq *q, uint8_t k)
{
	return &q->buf[(size_t)k * q->size];
}

static void take_out(struct eq_evq *q, uint8_t k)
{
	uint32_t below = BIT(k) - 1u;

	memmove(at(q, k), at(q, k + 1u), (size_t)(q->n - k - 1u) * q->size);
	q->state = (q->state & below) | ((q->state >> 1) & ~below);
	q->n--;
}

/* Which one goes from a full queue for a state event of `type`: the oldest data,
 * else the older of two of one type; `cap` when there is none. */
static uint8_t victim(const struct eq_evq *q, uint8_t type)
{
	for (uint8_t k = 0; k < q->n; k++) {
		if ((q->state & BIT(k)) == 0u) {
			return k;
		}
	}
	for (uint8_t k = 0; k < q->n; k++) {
		if (*at(q, k) == type) {
			return k;
		}
		for (uint8_t j = k + 1u; j < q->n; j++) {
			if (*at(q, k) == *at(q, j)) {
				return k;
			}
		}
	}
	return q->cap;
}

bool eq_evq_put(struct eq_evq *q, const void *ev, bool state)
{
	k_spinlock_key_t key = k_spin_lock(&q->lock);
	bool full = q->n == q->cap;

	if (full) {
		uint8_t k = state ? victim(q, *(const uint8_t *)ev) : q->cap;

		q->dropped++;
		if (k == q->cap) {
			k_spin_unlock(&q->lock, key);
			return false;
		}
		take_out(q, k);
	}
	memcpy(at(q, q->n), ev, q->size);
	WRITE_BIT(q->state, q->n, state);
	q->n++;
	k_spin_unlock(&q->lock, key);
	if (!full) {
		k_sem_give(&q->have);
	}
	return !full;
}

int eq_evq_get(struct eq_evq *q, void *ev, k_timeout_t timeout)
{
	k_spinlock_key_t key;
	int rc = k_sem_take(&q->have, timeout);

	if (rc != 0) {
		return rc;
	}
	key = k_spin_lock(&q->lock);
	memcpy(ev, q->buf, q->size);
	take_out(q, 0u);
	k_spin_unlock(&q->lock, key);
	return 0;
}
