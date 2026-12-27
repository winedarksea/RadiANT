/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ack.c - the control byte of an acknowledged exchange, in both directions.
 *
 * Provenance: clean-room. Written from docs/evidence/spike-b-results.md - the
 * six-field control byte, its eleven measured values, the four measured
 * data/acknowledgement pairs and the 1.55 ms turnaround - together with
 * docs/ant-radio-link.md, radiant/include/radiant/radiant_frame.h and
 * radiant/include/radiant/radiant_radio_hal.h. Nothing here derives from sdk-ant, from
 * libant.a, from disassembly of any binary, or from any ANT+
 * device profile document. See docs/decisions.md#adr-0002.
 *
 * This file includes no Zephyr header and nothing from the application, on
 * purpose - same reasoning as radiant_frame.c. The gate is
 *
 *   arm-zephyr-eabi-gcc -c -std=c11 -Wall -Wextra -Werror \
 *       -I radiant/include -I radiant/tests -fsyntax-only radiant/src/radiant_ack.c
 *
 * Split by direction, not message type (acknowledged data and a one-packet
 * burst are the same bytes on the air): this file holds the control byte
 * itself and the ACKNOWLEDGER's path (1.55 ms to reply); radiant_burst.c holds
 * the ORIGINATOR's state machine.
 */

#include <string.h>

#include <radiant/radiant_transfer.h>

/* ---------------------------------------------------------------------------
 * The encoder
 * ---------------------------------------------------------------------------
 */

int radiant_transfer_ctrl_fields(uint32_t index, bool last, bool slot_opener,
			     struct radiant_ctrl_fields *out)
{
	if (out == NULL) {
		return RADIANT_TRANSFER_EINVAL;
	}

	out->exchange = true;   /* b7: acknowledged data and burst alike */
	out->ack = false;       /* b6: this is the data packet, not the reply */
	out->last = last;       /* b5: echoed by the acknowledgement */
	/* b4: one bit, alternates per on-air packet (measured on 17- and
	 * 51-packet bursts; bits 7:6 hold still while this toggles). */
	out->seq = ((index & 1u) != 0u);
	/* b3: only the first packet of a transfer opens the slot. `[inferred]`
	 * - see the gap list in radiant_transfer.h. */
	out->slot_opener = slot_opener && (index == 0u);

	return RADIANT_TRANSFER_OK;
}

int radiant_transfer_ctrl(uint32_t index, bool last, bool slot_opener, uint8_t *out)
{
	struct radiant_ctrl_fields f;
	uint8_t ctrl;
	int rc;

	if (out == NULL) {
		return RADIANT_TRANSFER_EINVAL;
	}

	rc = radiant_transfer_ctrl_fields(index, last, slot_opener, &f);
	if (rc != RADIANT_TRANSFER_OK) {
		return rc;
	}

	ctrl = radiant_ctrl_encode(&f);

	/* All six reachable bytes are in the measured eleven, so this can never
	 * fire today; it guards against a future edit inventing a seventh. */
	if (!radiant_ctrl_observed(ctrl)) {
		return RADIANT_TRANSFER_EINVAL;
	}

	*out = ctrl;
	return RADIANT_TRANSFER_OK;
}

uint8_t radiant_transfer_reply_ctrl(uint8_t data_ctrl)
{
	/* radiant_frame.c holds the four measured pairs as a table and returns 0
	 * (never a legal control byte) for anything else, including slot
	 * openers; reproducing that arithmetic here would risk a second,
	 * disagreeing implementation. */
	return radiant_ctrl_reply_for(data_ctrl);
}

bool radiant_transfer_ack_matches(uint8_t data_ctrl, uint8_t ack_ctrl)
{
	/* data_ctrl is what WE sent (strict); ack_ctrl came off the air. */
	if (!radiant_ctrl_low_ok(data_ctrl) || !radiant_ctrl_low_ok_rx(ack_ctrl)) {
		return false;
	}
	if (!radiant_ctrl_is_exchange(data_ctrl) || !radiant_ctrl_is_exchange(ack_ctrl)) {
		return false;
	}
	if (radiant_ctrl_is_ack(data_ctrl) || !radiant_ctrl_is_ack(ack_ctrl)) {
		return false;
	}
	/* b5 echoed. Confusing final vs non-final acks reports completion one
	 * packet early. */
	if (radiant_ctrl_is_last(data_ctrl) != radiant_ctrl_is_last(ack_ctrl)) {
		return false;
	}
	/* b4 complemented: "the sequence bit I expect next". */
	if (radiant_ctrl_seq(data_ctrl) == radiant_ctrl_seq(ack_ctrl)) {
		return false;
	}

	/* b3 is NOT compared: no acknowledgement of a slot opener has ever been
	 * captured, so checking it would risk rejecting real traffic. See gap 2
	 * in radiant_transfer.h. */
	return true;
}

bool radiant_transfer_ack_is_stale(uint8_t data_ctrl, uint8_t ack_ctrl)
{
	if (!radiant_ctrl_low_ok(data_ctrl) || !radiant_ctrl_low_ok_rx(ack_ctrl)) {
		return false;
	}
	if (!radiant_ctrl_is_exchange(data_ctrl) || !radiant_ctrl_is_exchange(ack_ctrl)) {
		return false;
	}
	if (radiant_ctrl_is_ack(data_ctrl) || !radiant_ctrl_is_ack(ack_ctrl)) {
		return false;
	}
	/* The receiver's acknowledgement of the PREVIOUS packet: never final,
	 * since nothing follows a final one, and b4 still names the packet in
	 * flight as the one it expects. */
	if (radiant_ctrl_is_last(ack_ctrl)) {
		return false;
	}
	return radiant_ctrl_seq(data_ctrl) == radiant_ctrl_seq(ack_ctrl);
}

uint8_t radiant_transfer_packets_in_block(uint8_t block_len)
{
	if (block_len == 0u || block_len > RADIANT_TRANSFER_BLOCK_MAX) {
		return 0u;
	}
	if ((block_len % RADIANT_TRANSFER_PKT_BYTES) != 0u) {
		return 0u;
	}
	return (uint8_t)(block_len / RADIANT_TRANSFER_PKT_BYTES);
}

int radiant_transfer_build_body(const struct radiant_transfer_cfg *cfg, uint8_t ctrl,
			    const uint8_t *payload, uint8_t payload_len,
			    uint8_t *body, size_t body_cap)
{
	struct radiant_ctrl_fields fields;
	struct radiant_frame f;
	struct radiant_frame_wire w;

	if (cfg == NULL || payload == NULL || body == NULL) {
		return RADIANT_TRANSFER_EINVAL;
	}
	if (payload_len != RADIANT_TRANSFER_PKT_BYTES) {
		return RADIANT_TRANSFER_EINVAL;
	}

	/* Byte -> fields -> radiant_frame_make() -> bytes, not radiant_frame_encode()
	 * directly: radiant_frame_make() refuses a control byte nothing has ever
	 * transmitted, while radiant_frame_encode() deliberately lets a bench
	 * experiment carry a hand-set byte untouched. Taking that second path
	 * from production code would disable the only check against the 245
	 * control bytes that don't exist. */
	if (radiant_ctrl_decode(ctrl, &fields) != RADIANT_FRAME_OK) {
		return RADIANT_TRANSFER_EINVAL;
	}
	if (radiant_frame_make(&f, &cfg->id, &fields, payload, payload_len) !=
	    RADIANT_FRAME_OK) {
		return RADIANT_TRANSFER_EINVAL;
	}
	if (radiant_frame_encode(RADIANT_FRAME_CFG_TRACKING, cfg->net_addr, &f, &w) !=
	    RADIANT_FRAME_OK) {
		return RADIANT_TRANSFER_EINVAL;
	}
	if (body_cap < (size_t)w.body_len) {
		return RADIANT_TRANSFER_EINVAL;
	}

	memcpy(body, w.body, w.body_len);
	return (int)w.body_len;
}

/* ---------------------------------------------------------------------------
 * Acknowledged data - a one-packet burst, and nothing more than that
 * ---------------------------------------------------------------------------
 */

int radiant_transfer_ack_data(struct radiant_transfer *t, const uint8_t *payload,
			  uint8_t len, radiant_time_t t_sync_at)
{
	if (t == NULL || payload == NULL) {
		return RADIANT_TRANSFER_EINVAL;
	}
	if (len != RADIANT_TRANSFER_PKT_BYTES) {
		return RADIANT_TRANSFER_EINVAL;
	}

	/* Copied per <radiant/radiant_ant.h>'s radiant_ant_acknowledge_message_tx() contract (no
	 * ownership transfer), then run through the ordinary burst path as one
	 * START|END block so there's a single sequencer, not two. */
	memcpy(t->ack_payload, payload, RADIANT_TRANSFER_PKT_BYTES);

	return radiant_transfer_submit(t, t->ack_payload, RADIANT_TRANSFER_PKT_BYTES,
				   RADIANT_TRANSFER_SEG_START | RADIANT_TRANSFER_SEG_END,
				   false, t_sync_at);
}

/* ---------------------------------------------------------------------------
 * The acknowledger - the path that has 1.55 ms to transmit
 * ---------------------------------------------------------------------------
 */

#if defined(CONFIG_RADIANT_ACK_FAULTS)
/*
 * MUTE inside an inbound burst: "our acknowledgement was lost on the air".
 * Everything a sent acknowledgement does except the transmit - the burst
 * state, the saved reply a duplicate is answered with, delivery - and then
 * the continuation window, anchored where the acknowledgement would have
 * gone (the TX_REPLY branch's rule for a reply that never went out). Until
 * this existed MUTE left a burst with nothing armed and no sequence bit
 * recorded, so the peer's retry was delivered twice into silence. Standalone
 * acknowledged data never comes here: it keeps "deliver, arm nothing".
 */
static int mute_in_burst(struct radiant_transfer *t, const struct radiant_frame *f,
			 uint8_t reply, const uint8_t *payload, radiant_time_t reply_at)
{
	t->reply_ctrl = reply;
	t->reply_attempts = 1u;
	memcpy(t->reply_payload, payload, RADIANT_TRANSFER_PKT_BYTES);
	t->in_ack_at = reply_at;
	if (!radiant_ctrl_is_last(f->ctrl_byte)) {
		t->in_burst = true;
		t->in_last_acked = false;
	} else {
		t->in_last_acked = true;
	}
	t->in_data_ctrl = f->ctrl_byte;

	/* Arms or ends the burst itself; either way nothing is left for the
	 * caller to undo, so this is OK to it. */
	(void)radiant_transfer_follow_reply(t, reply_at);

	if (t->cfg.ops->rx_data != NULL) {
		t->cfg.ops->rx_data(t->cfg.ctx, f->payload, f->payload_len,
				    radiant_ctrl_is_last(f->ctrl_byte));
	}
	return RADIANT_TRANSFER_OK;
}
#endif

int radiant_transfer_on_data(struct radiant_transfer *t, const struct radiant_frame *f,
			 radiant_time_t t_sync)
{
	enum radiant_msg_type mt;
	uint8_t reply;
	uint8_t payload[RADIANT_TRANSFER_PKT_BYTES];
	radiant_time_t reply_at;
	int rc;

	if (t == NULL || f == NULL) {
		return RADIANT_TRANSFER_EINVAL;
	}
	if (!t->ready) {
		return RADIANT_TRANSFER_ESTATE;
	}
	if (t->state != RADIANT_TRANSFER_STATE_WAIT_NEXT &&
	    radiant_transfer_busy(t)) {
		/* Either we are mid-transfer as the originator, or the previous
		 * acknowledgement has not left yet. Neither can be answered
		 * with the radio we do not have. WAIT_NEXT is the inbound
		 * burst's own continuation window, routed here by
		 * radiant_transfer_on_rx_event(). */
		return RADIANT_TRANSFER_ESTATE;
	}
	if (f->payload_len != RADIANT_TRANSFER_PKT_BYTES) {
		return RADIANT_TRANSFER_EINVAL;
	}

	/* The control byte cannot distinguish acknowledged data from a
	 * one-packet burst; BURST_LAST is both. */
	mt = radiant_frame_msg_type(f->ctrl_byte);
	if (mt != RADIANT_MSG_BURST_DATA && mt != RADIANT_MSG_BURST_LAST) {
		return RADIANT_TRANSFER_EINVAL;
	}

	reply = radiant_transfer_reply_ctrl(f->ctrl_byte);
	if (reply == 0u) {
		/* A data byte with no reply mapping at all. The slot openers
		 * 0x8A/0xAA used to land here and no longer do (gap 2 in
		 * radiant_transfer.h), which is what unblocked master-originated
		 * acknowledged data; the counter stays for whatever is left. */
		RADIANT_COUNT(t->stats.unackable_openers++);
		return RADIANT_TRANSFER_ENOTSUP;
	}

	/* A SLAVE_RX_ONLY channel never transmits: deliver, arm nothing. The
	 * same shape as the MUTE arm of the fault seam below, and ahead of the
	 * broadcast-buffer check because a receive-only channel has no reason
	 * to hold one. */
	if (t->cfg.rx_only) {
		RADIANT_COUNT(t->stats.rx_only_unacked++);
		if (t->cfg.ops != NULL && t->cfg.ops->rx_data != NULL) {
			t->cfg.ops->rx_data(t->cfg.ctx, f->payload,
					    f->payload_len,
					    radiant_ctrl_is_last(f->ctrl_byte));
		}
		return RADIANT_TRANSFER_OK;
	}

	/* A DUPLICATE: the peer missed our acknowledgement and sent the same
	 * packet again, so the sequence bit has not moved. Answer it with the
	 * acknowledgement it missed - the saved one, byte for byte - and do not
	 * deliver it a second time. Only inside an open burst: a LAST packet
	 * with no burst open is acknowledged data, and a slave's retry of
	 * packet 0 a period later is indistinguishable on air from a new
	 * message, so neither is deduplicated. No time test: the burst's own
	 * state machine ends the burst, and with it this comparison. */
	if (t->in_burst && t->reply_ctrl != 0u &&
	    radiant_ctrl_seq(f->ctrl_byte) == radiant_ctrl_seq(t->in_data_ctrl)) {
		reply_at = t_sync + (radiant_time_t)RADIANT_TRANSFER_REPLY_US;
		rc = radiant_transfer_arm_tx(t, t->reply_ctrl, t->reply_payload,
					     RADIANT_TRANSFER_PKT_BYTES, reply_at);
		if (rc != RADIANT_TRANSFER_OK) {
			return rc;
		}
		t->state = RADIANT_TRANSFER_STATE_TX_REPLY;
		t->in_ack_at = reply_at;
		RADIANT_COUNT(t->stats.rx_duplicates++);
		return RADIANT_TRANSFER_OK;
	}

	/* Every observed acknowledgement carried the acknowledger's own
	 * broadcast buffer, unchanged; whether it may carry something else is
	 * untested item 4, so no substitute is invented here. */
	if (t->cfg.ops == NULL || t->cfg.ops->broadcast_payload == NULL ||
	    !t->cfg.ops->broadcast_payload(t->cfg.ctx, payload)) {
		RADIANT_COUNT(t->stats.no_broadcast++);
		return RADIANT_TRANSFER_ESTATE;
	}

	reply_at = t_sync + (radiant_time_t)RADIANT_TRANSFER_REPLY_US;
	/* A master's slot-opening packet - 0x8A (packet 0 of a burst) or 0xAA
	 * (acknowledged data) - is answered on the slave's slot-reply
	 * turnaround, the way a Garmin slave answers 0x8A (+2209/+2218 us,
	 * 2026-11-11 capture; see RADIANT_TRANSFER_OPENER_REPLY_US). Every
	 * later packet, and a repeat of packet 0 (the duplicate path above),
	 * is answered at REPLY_US. 0xAA kept REPLY_US until 2026-11-13: a
	 * Garmin master was told FAILED for 50/50 acknowledged messages that
	 * this slave received and answered at +1535..+1573 us
	 * (archive/captures/radio/2026-11-13-master-acked-garmin-to-radiant.log). */
	if (radiant_ctrl_is_slot_opener(f->ctrl_byte)) {
		reply_at = t_sync + (radiant_time_t)RADIANT_TRANSFER_OPENER_REPLY_US;
	}

#if defined(CONFIG_RADIANT_ACK_FAULTS)
	/* The test instrument's seam (CONFIG_RADIANT_ACK_FAULTS). Asked only
	 * once the packet is known to be acknowledgeable, so a planned MUTE or
	 * DEAF never hides one of the refusals above. */
	if (t->cfg.ops->reply_plan != NULL) {
		struct radiant_reply_plan plan = {
			.action = RADIANT_REPLY_ACK,
			.offset_us = 0,
		};

		t->cfg.ops->reply_plan(t->cfg.ctx, f, t_sync, &plan);

		if (plan.action == RADIANT_REPLY_DEAF) {
			return RADIANT_TRANSFER_OK;
		}
		if (plan.action == RADIANT_REPLY_ACK) {
			/* Signed: a negative offset pulls the reply earlier. */
			reply_at = (radiant_time_t)((int64_t)reply_at +
						    (int64_t)plan.offset_us);
			/* An instant the radio cannot reach any more is a
			 * missed ACK, counted - never an early one, which would
			 * be a different fault from the one asked for. */
			if (reply_at < radiant_radio_now() +
					       (radiant_time_t)t->min_lead_us) {
				RADIANT_COUNT(t->stats.reply_plan_too_early++);
				plan.action = RADIANT_REPLY_MUTE;
			}
		}
		if (plan.action == RADIANT_REPLY_MUTE &&
		    (!radiant_ctrl_is_last(f->ctrl_byte) || t->in_burst)) {
			return mute_in_burst(t, f, reply, payload, reply_at);
		}
		if (plan.action != RADIANT_REPLY_ACK) {
			if (t->cfg.ops->rx_data != NULL) {
				t->cfg.ops->rx_data(t->cfg.ctx, f->payload,
						    f->payload_len,
						    radiant_ctrl_is_last(
							    f->ctrl_byte));
			}
			return RADIANT_TRANSFER_OK;
		}
	}
#endif

	/* Arm FIRST: the measured budget is 1567/1559 us, the tightest deadline
	 * in the link layer. Missing it raises no error - the peer just
	 * retransmits and eventually abandons the transfer. */
	rc = radiant_transfer_arm_tx(t, reply, payload, RADIANT_TRANSFER_PKT_BYTES,
				 reply_at);
	if (rc != RADIANT_TRANSFER_OK) {
		return rc;
	}

	t->state = RADIANT_TRANSFER_STATE_TX_REPLY;
	t->reply_ctrl = reply;
	t->reply_attempts = 1u; /* attempt one of at most REPLY_ATTEMPTS_MAX */
	memcpy(t->reply_payload, payload, RADIANT_TRANSFER_PKT_BYTES);
	t->in_ack_at = reply_at;

	/* A non-LAST packet opens (or continues) an inbound burst, and its
	 * acknowledgement will be followed by a window for the next packet. A
	 * LAST packet closes an open burst; with none open it is acknowledged
	 * data and none of this applies - the design rule that keeps that path
	 * exactly as it was. */
	if (!radiant_ctrl_is_last(f->ctrl_byte)) {
		t->in_burst = true;
		t->in_last_acked = false;
	} else if (t->in_burst) {
		t->in_last_acked = true;
	}
	t->in_data_ctrl = f->ctrl_byte;

	if (t->cfg.ops->rx_data != NULL) {
		t->cfg.ops->rx_data(t->cfg.ctx, f->payload, f->payload_len,
				    radiant_ctrl_is_last(f->ctrl_byte));
	}

	return RADIANT_TRANSFER_OK;
}

int radiant_transfer_reply_retransmit(struct radiant_transfer *t, radiant_time_t t_sync_at)
{
	if (t == NULL) {
		return RADIANT_TRANSFER_EINVAL;
	}
	if (!t->ready || t->state != RADIANT_TRANSFER_STATE_IDLE) {
		return RADIANT_TRANSFER_ESTATE;
	}
	return radiant_transfer_reply_repeat(t, t_sync_at);
}

int radiant_transfer_reply_repeat(struct radiant_transfer *t,
				  radiant_time_t t_sync_at)
{
	int rc;

	if (t == NULL) {
		return RADIANT_TRANSFER_EINVAL;
	}
	if (t->reply_ctrl == 0u) {
		return RADIANT_TRANSFER_ESTATE;
	}
	/* 21 attempts (original + 20 repeats), measured twice at 3143 us
	 * `[measured, n=2]` on one stack - hence a named constant to update
	 * when a second stack is measured. */
	if (t->reply_attempts >= (uint8_t)RADIANT_TRANSFER_REPLY_ATTEMPTS_MAX) {
		return RADIANT_TRANSFER_ESTATE;
	}
	/* AND it must not be ancient: nothing clears the saved reply when an
	 * exchange ends (TX_REPLY -> IDLE skips finish()), so without this
	 * staleness check the attempt counter alone would authorise repeating
	 * an ack from minutes ago. The saved reply is dropped below too, so a
	 * caller that keeps asking can't keep retrying it. */
	if (t_sync_at < t->reply_t_sync ||
	    (t_sync_at - t->reply_t_sync) >
		    (radiant_time_t)RADIANT_TRANSFER_REPLY_VALID_US) {
		t->reply_ctrl = 0u;
		t->reply_attempts = 0u;
		RADIANT_COUNT(t->stats.stale_replies++);
		return RADIANT_TRANSFER_ESTATE;
	}

	rc = radiant_transfer_arm_tx(t, t->reply_ctrl, t->reply_payload,
				 RADIANT_TRANSFER_PKT_BYTES, t_sync_at);
	if (rc != RADIANT_TRANSFER_OK) {
		return rc;
	}

	t->reply_attempts++;
	RADIANT_COUNT(t->stats.ack_retransmits++);
	t->state = RADIANT_TRANSFER_STATE_TX_REPLY;
	t->in_ack_at = t_sync_at;
	return RADIANT_TRANSFER_OK;
}
