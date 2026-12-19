/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_tx.h - one controller slot's transmit buffer and who owns it
 * (CONFIG_ANT_DONGLE_ECOMP_CONTROL). Kernel-free, so tests/act_ctrl covers
 * it on native_sim; act_ctrl.c makes the radio calls through `act_tx_io`.
 *
 * radiant_ant_burst_tx() takes a caller's block and keeps it (the burst
 * ownership contract in radiant/include/radiant/radiant_ant.h, B1-B5) until
 * NEXT_DATA_BLOCK (that block), or TX_COMPLETED / TX_FAILED (the blocks the
 * terminal says it hands back; 0 from a backend that does not count: every
 * block). An acknowledged frame is copied by the call, but its terminal
 * still comes later on the channel. So a slot is never reused, and its
 * blocks never rewritten, while the radio holds a block or a terminal is
 * still owed: dropping a busy slot marks it dropped and it drains -
 * the rest of a started burst is still fed, so the transfer ends the
 * ordinary way, and the terminal frees the slot without reaching the link.
 */
#ifndef ACT_TX_H_
#define ACT_TX_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct act_tx_io {
	void *user;
	/* radiant_ant_burst_tx() of block `index` (0 first, 2 last): 0 the
	 * radio took it (and owns it). */
	int (*burst)(void *user, uint8_t *block, uint8_t index);
	/* radiant_ant_acknowledge_message_tx(): 0 sent (the data is copied). */
	int (*frame)(void *user, const uint8_t frame[8]);
};

struct act_tx {
	uint8_t blk[3][8];
	uint8_t frame[8];
	uint8_t next;          /* the next block to hand over, 3 none */
	uint8_t held;          /* blocks the radio holds */
	bool busy;             /* a transfer whose terminal is owed */
	bool dropped;          /* the slot let go: drain, then free */
	int64_t dropped_at;
};

/* A dropped slot whose blocks are all back but whose terminal never came
 * (a core event queue that overflowed returns the blocks as
 * NEXT_DATA_BLOCK and the terminal is lost, B4) is free after this long:
 * its buffers are no longer the radio's, only a stale terminal could
 * follow, and no transfer outlives it. */
#define ACT_TX_DRAIN_MS 5000

void act_tx_init(struct act_tx *t);

/* A 3-block burst: 0, or -EBUSY (a transfer owed its terminal, or the
 * radio refused the first block). Later blocks go as the radio takes them
 * (act_tx_feed()). */
int act_tx_burst(struct act_tx *t, const struct act_tx_io *io, const uint8_t burst[24]);
/* An acknowledged frame: 0, or -EBUSY. */
int act_tx_frame(struct act_tx *t, const struct act_tx_io *io, const uint8_t frame[8]);
/* Hand over the blocks not yet taken, as far as the radio takes them. */
void act_tx_feed(struct act_tx *t, const struct act_tx_io *io);

/* NEXT_DATA_BLOCK: one block back. */
void act_tx_next_block(struct act_tx *t);
/* TX_COMPLETED / TX_FAILED with its blocks_released (0: all). True when
 * the result is the link's: the slot was not dropped. */
bool act_tx_terminal(struct act_tx *t, uint8_t released);

/* The slot lets go. True when it is free at once; false: it drains until
 * act_tx_drained(). */
bool act_tx_drop(struct act_tx *t, int64_t now);
/* A dropped slot may be reused: the radio has handed everything back and
 * the terminal came, or ACT_TX_DRAIN_MS passed with every block back. */
bool act_tx_drained(const struct act_tx *t, int64_t now);
/* Nothing held and no terminal owed: the buffers may be reused. */
bool act_tx_free(const struct act_tx *t);
/* A started burst has blocks left to hand over. */
bool act_tx_feeding(const struct act_tx *t);

#ifdef __cplusplus
}
#endif

#endif /* ACT_TX_H_ */
