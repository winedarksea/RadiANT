/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The bridge's burst-buffer ledger (apps/common/ant_serial_bridge.c), compiled
 * into this image by bridge_burst_bufs.c and driven from the real RadiANT
 * core's events. Only when the rest of the repository is present
 * (RADIANT_TESTS_HAVE_BRIDGE, CMakeLists.txt).
 */

#ifndef RADIANT_TESTS_API_BRIDGE_BURST_BUFS_H_
#define RADIANT_TESTS_API_BRIDGE_BURST_BUFS_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_ant.h>

/* Every buffer free, as after a stack reset (burst_buf_reset()). */
void bridge_burst_reset(void);

/*
 * One host burst packet, as handle_burst() takes it up to the response: a
 * free buffer (without the 1000 ms wait), claimed for `ch`, the eight bytes
 * copied in, and radiant_ant_burst_tx() called on the buffer. A refused block
 * gives its buffer straight back, as handle_burst() does. Returns
 * radiant_ant_burst_tx()'s answer, or RADIANT_WIRE_TRANSFER_IN_PROGRESS with no
 * buffer free; *idx is the buffer used, or -1.
 */
radiant_ant_err_t bridge_burst_packet(uint8_t ch, const uint8_t data[8],
				      uint8_t segment, int *idx);

/* What radiant_ant_on_message() does with `msg` before the host sees it
 * (burst_buf_handover()). True for an event the host never sees. */
bool bridge_burst_handover(const struct radiant_ant_msg *msg);

/* Buffers free: the count of the semaphore handle_burst() takes. */
unsigned int bridge_burst_free(void);

/* Whether buffer `idx` is held for channel `ch`. */
bool bridge_burst_owned_by(int idx, uint8_t ch);

/* Buffer `idx`'s bytes: what the engine reads while it holds the block. */
const uint8_t *bridge_burst_block(int idx);

/* How many buffers the bridge has (BURST_BUFS). */
int bridge_burst_bufs(void);

#endif /* RADIANT_TESTS_API_BRIDGE_BURST_BUFS_H_ */
