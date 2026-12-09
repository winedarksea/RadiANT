/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The bridge's burst-buffer ledger, compiled from
 * apps/common/ant_serial_bridge.c itself (ANT_BRIDGE_PARSER_ONLY plus
 * ANT_BRIDGE_BURST_BUFS), so test_api.c can run the real RadiANT core's
 * transfer events through the code the dongle frees its buffers with. The
 * parser comes along; dispatch() is a stub here, nothing feeds it.
 */

#include <stdint.h>
#include <string.h>

#define ANT_BRIDGE_PARSER_ONLY 1
#define ANT_BRIDGE_BURST_BUFS  1

static void dispatch(uint8_t msg_id, const uint8_t *body, uint8_t len);

#include "../../../../apps/common/ant_serial_bridge.c"

#include "bridge_burst_bufs.h"

static void dispatch(uint8_t msg_id, const uint8_t *body, uint8_t len)
{
	ARG_UNUSED(msg_id);
	ARG_UNUSED(body);
	ARG_UNUSED(len);
}

/* The parser comes with the include; nothing here feeds it. Kept referenced
 * so an unused-function warning cannot fail the image. */
static void (*const parser_entry)(uint8_t) __used = process_byte;

void bridge_burst_reset(void)
{
	burst_buf_reset();
}

radiant_ant_err_t bridge_burst_packet(uint8_t ch, const uint8_t data[8],
				      uint8_t segment, int *idx)
{
	radiant_ant_err_t err;

	*idx = -1;
	if (k_sem_take(&burst_block_free, K_NO_WAIT) != 0) {
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_PROGRESS;
	}
	*idx = burst_buf_claim(ch);
	if (*idx < 0) {
		k_sem_give(&burst_block_free);
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_PROGRESS;
	}
	memcpy(burst_block[*idx], data, 8u);
	err = radiant_ant_burst_tx(ch, 8u, burst_block[*idx], segment);
	if (err != 0u) {
		burst_buf_drop(*idx);
	}
	return err;
}

bool bridge_burst_handover(const struct radiant_ant_msg *msg)
{
	return burst_buf_handover(msg);
}

unsigned int bridge_burst_free(void)
{
	return k_sem_count_get(&burst_block_free);
}

bool bridge_burst_owned_by(int idx, uint8_t ch)
{
	return idx >= 0 && idx < BURST_BUFS &&
	       burst_owner[idx] == (uint8_t)(ch + 1u);
}

const uint8_t *bridge_burst_block(int idx)
{
	return burst_block[idx];
}

int bridge_burst_bufs(void)
{
	return BURST_BUFS;
}
