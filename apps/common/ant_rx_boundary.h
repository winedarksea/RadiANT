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
 * Each is published as one entry in a small FIFO: a stream index (the
 * transport's running count of bytes put into ant_rx_ring_buf since boot, at
 * the moment of the event) and its kind. The bridge counts its own gets the
 * same way and consumes the entries in order, each immediately before the
 * byte with its index - see rx_cursor_step() and bridge_thread_fn() in
 * ant_serial_bridge.c. A FIFO, not a latest-value slot: a bridge blocked for
 * up to a second (handle_burst()'s wait) can fall behind several boundaries,
 * and the EARLIEST is the one that matters - it is where a dead tool's
 * partial frame ends and the next tool's first command begins. When the FIFO
 * is full a new entry is dropped (and counted in overflow), never an old
 * one; a boundary behind a full FIFO is almost always between whole frames,
 * where the parser is idle and a reset would change nothing.
 *
 * What the bridge does at each kind (rx_cursor_step()):
 *
 *   session  always resets the parser.
 *   gap      resets it only if the byte at the boundary is SYNC (0xA4). A new
 *            host's first frame always starts with SYNC; a frame's
 *            continuation byte is 0xA4 only by chance (1 in 256). The filter
 *            is what covers a stamp taken late - see below.
 *
 * WHEN silence is measured. The stamp is k_uptime_get_32() at the moment the
 * transport's receive callback or ISR runs - not when the bytes reached the
 * USB controller or the UART pins, and not when the bridge gets round to
 * them. The last part is what matters most: a bridge that is busy (a burst
 * wait, a reset's fences) and later drains bytes that queued up meanwhile
 * never mistakes them for silence. And silence runs from the later of the
 * last chunk and the last re-arm of reception (ant_rx_boundary_ready()), so
 * time the dongle spends refusing data under backpressure - the host's
 * fault-free retries NAKed - never counts as the host going quiet.
 *
 * The first part is a real limit. A CPU stall longer than the gap between two
 * chunks of ONE frame - a flash page erase of ~85 ms on a build without MPSL,
 * a long interrupts-off region, a callback context starved by higher
 * priorities - delays the second chunk's callback, and its stamp then shows a
 * gap the host never left. That publishes a gap boundary in the middle of a
 * healthy frame; the SYNC filter above keeps it from cutting the frame unless
 * the continuation byte happens to be 0xA4.
 *
 * Uncovered: re-arming after backpressure stamps ready, so a host that died
 * mid-frame while the ring was nearly full (a bridge blocked in a burst wait)
 * has its silence erased by the re-arm that follows the drain. The next
 * tool's first command is then still eaten, as before this rule existed.
 *
 * Wrap: the stamps are 32-bit milliseconds and compared by unsigned
 * difference, which is safe across the 49.7-day wrap with one exception: a
 * host silent for a multiple of 2^32 ms, give or take gap_ms, reads as not
 * silent at all. One window of 2 x gap_ms every 49.7 days; not handled.
 *
 * Single producer per transport, single consumer (the bridge thread), lock
 * free. The publisher side (publish, chunk) must run in one context per
 * transport, the same one that bumps put_total, so the index it publishes is
 * exact and the FIFO head has one writer: usbd_workq for usb_ant_class.c (the
 * SET_CONFIGURATION status callback and the bulk-OUT completion both run
 * there), the USBD thread for usb_ant_class_next.c, the UART ISR for
 * ant_uart_transport.c. ready may be stamped from any context; it is a single
 * atomic store. The consumer side (peek, pop) is the bridge thread's alone.
 */

#ifndef ANT_RX_BOUNDARY_H_
#define ANT_RX_BOUNDARY_H_

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/sys/atomic.h>

/* FIFO depth; a power of two so the running counters index it by mask. */
#define ANT_RX_BOUNDARY_FIFO 8u

enum ant_rx_boundary_kind {
	ANT_RX_BOUNDARY_SESSION = 1,
	ANT_RX_BOUNDARY_GAP = 2,
};

struct ant_rx_boundary {
	atomic_t head;		/* entries published; producer writes */
	atomic_t tail;		/* entries consumed; bridge writes */
	atomic_t at[ANT_RX_BOUNDARY_FIFO];	/* stream index of each */
	atomic_t kind[ANT_RX_BOUNDARY_FIFO];	/* enum ant_rx_boundary_kind */
	atomic_t overflow;	/* entries dropped on a full FIFO */
	atomic_t ready;		/* uptime ms of the last chunk or re-arm */
};

/*
 * A new boundary of @p kind at stream index @p put_total: the next byte put
 * is the first of a fresh frame. The entry is written before head moves, so
 * a consumer that sees the new head reads a complete entry. Full FIFO: the
 * new entry is dropped and counted; the earlier ones stay.
 */
static inline void ant_rx_boundary_publish(struct ant_rx_boundary *b,
					   uint32_t put_total,
					   enum ant_rx_boundary_kind kind)
{
	uint32_t head = (uint32_t)atomic_get(&b->head);
	uint32_t tail = (uint32_t)atomic_get(&b->tail);
	uint32_t slot = head & (ANT_RX_BOUNDARY_FIFO - 1u);

	if (head - tail >= ANT_RX_BOUNDARY_FIFO) {
		atomic_inc(&b->overflow);
		return;
	}
	atomic_set(&b->at[slot], (atomic_val_t)put_total);
	atomic_set(&b->kind[slot], (atomic_val_t)kind);
	atomic_set(&b->head, (atomic_val_t)(head + 1u));
}

/* Reception (re-)armed at @p now: silence is measured from here. */
static inline void ant_rx_boundary_ready(struct ant_rx_boundary *b,
					 uint32_t now)
{
	atomic_set(&b->ready, (atomic_val_t)now);
}

/*
 * A chunk of host bytes whose callback/ISR runs at @p now, about to be put at
 * stream index @p put_total. Call BEFORE the put, so the boundary is visible
 * before any byte at or past it can be got. If nothing was received or
 * re-armed for more than @p gap_ms (0 disables), a gap boundary is published
 * at the chunk's first byte. Restamps ready either way, which is what
 * measures silence on a transport with no per-chunk re-arm (a UART).
 *
 * Returns true if it published (or tried to, on a full FIFO).
 */
static inline bool ant_rx_boundary_chunk(struct ant_rx_boundary *b,
					 uint32_t now, uint32_t put_total,
					 uint32_t gap_ms)
{
	uint32_t last = (uint32_t)atomic_get(&b->ready);
	bool gap = (gap_ms != 0u) && (now - last > gap_ms);

	if (gap) {
		ant_rx_boundary_publish(b, put_total, ANT_RX_BOUNDARY_GAP);
	}
	atomic_set(&b->ready, (atomic_val_t)now);
	return gap;
}

/* The oldest unconsumed entry, left in place. False when there is none. */
static inline bool ant_rx_boundary_peek(struct ant_rx_boundary *b,
					uint32_t *at,
					enum ant_rx_boundary_kind *kind)
{
	uint32_t tail = (uint32_t)atomic_get(&b->tail);
	uint32_t slot = tail & (ANT_RX_BOUNDARY_FIFO - 1u);

	if ((uint32_t)atomic_get(&b->head) == tail) {
		return false;
	}
	*at = (uint32_t)atomic_get(&b->at[slot]);
	*kind = (enum ant_rx_boundary_kind)atomic_get(&b->kind[slot]);
	return true;
}

/* Consume the entry peek returned. */
static inline void ant_rx_boundary_pop(struct ant_rx_boundary *b)
{
	atomic_inc(&b->tail);
}

#endif /* ANT_RX_BOUNDARY_H_ */
