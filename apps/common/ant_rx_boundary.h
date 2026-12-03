/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Where in the host -> device byte stream the bridge's parser must start
 * clean, published by a transport for the bridge thread to act on.
 *
 * Two events end whatever frame the host was part way through:
 *
 *   a host session boundary   a USB SET_CONFIGURATION after a bus reset,
 *                             re-plug or driver reload (USB transports only);
 *   an idle gap               no host byte for longer than
 *                             CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS. A host
 *                             program that died mid-frame leaves a partial
 *                             frame in the parser; the next program to open
 *                             the port starts with a fresh SYNC, which the
 *                             parser would otherwise take as the old frame's
 *                             next body byte, swallowing the new program's
 *                             first command whole.
 *
 * Both are published the same way: a stream index (the transport's running
 * count of bytes put into ant_rx_ring_buf since boot, at the moment of the
 * event) and a counter that changes each time a new index is published. The
 * bridge counts its own gets the same way and resets its parser immediately
 * before the byte with that index - see ant_transport_rx_boundary() in
 * ant_transport.h and bridge_thread_fn() in ant_serial_bridge.c.
 *
 * WHEN silence is measured matters. A chunk is stamped at the moment the
 * transport receives it, not when the bridge gets round to it, so a bridge
 * that is busy (a burst wait, a reset's fences) and later drains bytes that
 * queued up meanwhile never mistakes them for silence. And silence runs from
 * the later of the last chunk and the last re-arm of reception
 * (ant_rx_boundary_ready()), so time the dongle spends refusing data under
 * backpressure - the host's fault-free retries NAKed - never counts as the
 * host going quiet.
 *
 * Atomics only, no locks and no kernel calls: every function here is safe
 * from an ISR, a work queue or a thread. The publisher side (publish, chunk)
 * must run in one context per transport, the same one that bumps put_total,
 * so the index it publishes is exact; ready may be called from any context.
 * The times are 32-bit milliseconds (k_uptime_get_32()), so a read never
 * tears and every comparison is by unsigned difference, safe across the
 * 49.7-day wrap.
 */

#ifndef ANT_RX_BOUNDARY_H_
#define ANT_RX_BOUNDARY_H_

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/sys/atomic.h>

struct ant_rx_boundary {
	atomic_t seq;	/* bumped after each new boundary is stored */
	atomic_t at;	/* stream index of the boundary byte */
	atomic_t ready;	/* uptime ms of the last chunk or re-arm */
};

/*
 * A new boundary at stream index @p put_total: the next byte put is the first
 * of a clean frame. Boundary first, counter second, so a reader that sees
 * the new counter (it reads the counter first, ant_rx_boundary_read()) gets
 * a boundary at least this new.
 */
static inline void ant_rx_boundary_publish(struct ant_rx_boundary *b,
					   uint32_t put_total)
{
	atomic_set(&b->at, (atomic_val_t)put_total);
	atomic_inc(&b->seq);
}

/* Reception (re-)armed at @p now: silence is measured from here. */
static inline void ant_rx_boundary_ready(struct ant_rx_boundary *b,
					 uint32_t now)
{
	atomic_set(&b->ready, (atomic_val_t)now);
}

/*
 * A chunk of host bytes received at @p now, about to be put at stream index
 * @p put_total. Call BEFORE the put, so the boundary is visible before any
 * byte at or past it can be got. If the host had been silent for more than
 * @p gap_ms (0 disables), the chunk starts a new frame and a boundary is
 * published at its first byte. Restamps ready either way, which is what
 * measures silence on a transport with no per-chunk re-arm (a UART).
 *
 * Returns true if it published.
 */
static inline bool ant_rx_boundary_chunk(struct ant_rx_boundary *b,
					 uint32_t now, uint32_t put_total,
					 uint32_t gap_ms)
{
	uint32_t last = (uint32_t)atomic_get(&b->ready);
	bool gap = (gap_ms != 0u) && (now - last > gap_ms);

	if (gap) {
		ant_rx_boundary_publish(b, put_total);
	}
	atomic_set(&b->ready, (atomic_val_t)now);
	return gap;
}

/* The counter, and *at the latest boundary. Counter first, boundary second:
 * the reverse of ant_rx_boundary_publish(). */
static inline uint32_t ant_rx_boundary_read(struct ant_rx_boundary *b,
					    uint32_t *at)
{
	uint32_t s = (uint32_t)atomic_get(&b->seq);

	*at = (uint32_t)atomic_get(&b->at);
	return s;
}

#endif /* ANT_RX_BOUNDARY_H_ */
