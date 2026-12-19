/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_tx.c - see act_tx.h.
 *
 * Provenance: this project's own burst ownership contract
 * (radiant/include/radiant/radiant_ant.h, B1-B5).
 */
#include <errno.h>
#include <string.h>

#include "act_tx.h"

void act_tx_init(struct act_tx *t)
{
	memset(t, 0, sizeof(*t));
	t->next = 3u;
}

void act_tx_feed(struct act_tx *t, const struct act_tx_io *io)
{
	while (t->next < 3u) {
		if (io->burst(io->user, t->blk[t->next], t->next) != 0) {
			return; /* the rest after NEXT_DATA_BLOCK */
		}
		t->held++;
		t->next++;
	}
}

int act_tx_burst(struct act_tx *t, const struct act_tx_io *io, const uint8_t burst[24])
{
	if (!act_tx_free(t) || t->dropped) {
		return -EBUSY;
	}
	memcpy(t->blk, burst, sizeof(t->blk));
	if (io->burst(io->user, t->blk[0], 0u) != 0) {
		return -EBUSY; /* B2: the radio holds nothing */
	}
	t->held = 1u;
	t->busy = true;
	t->next = 1u;
	act_tx_feed(t, io);
	return 0;
}

int act_tx_frame(struct act_tx *t, const struct act_tx_io *io, const uint8_t frame[8])
{
	if (!act_tx_free(t) || t->dropped) {
		return -EBUSY;
	}
	memcpy(t->frame, frame, sizeof(t->frame));
	if (io->frame(io->user, t->frame) != 0) {
		return -EBUSY;
	}
	t->busy = true;
	t->next = 3u;
	return 0;
}

void act_tx_next_block(struct act_tx *t)
{
	if (t->held > 0u) {
		t->held--;
	}
}

bool act_tx_terminal(struct act_tx *t, uint8_t released)
{
	bool linked = t->busy && !t->dropped;

	/* 0: a backend that does not count hands back every block. A core
	 * terminal that lost its event returns its blocks as NEXT_DATA_BLOCK
	 * instead (B4), which act_tx_next_block() counts. */
	if (released == 0u || released >= t->held) {
		t->held = 0u;
	} else {
		t->held -= released;
	}
	t->busy = false;
	t->next = 3u;
	return linked; /* a dropped slot stays dropped until act_tx_init() */
}

bool act_tx_drop(struct act_tx *t, int64_t now)
{
	if (act_tx_free(t)) {
		act_tx_init(t);
		return true;
	}
	t->dropped = true;
	t->dropped_at = now;
	return false;
}

bool act_tx_drained(const struct act_tx *t, int64_t now)
{
	return act_tx_free(t) ||
	       (t->dropped && t->held == 0u && now - t->dropped_at >= ACT_TX_DRAIN_MS);
}

bool act_tx_free(const struct act_tx *t)
{
	return !t->busy && t->held == 0u;
}

bool act_tx_feeding(const struct act_tx *t)
{
	return t->busy && t->next < 3u;
}
