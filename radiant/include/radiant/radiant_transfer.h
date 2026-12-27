/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_transfer.h - acknowledged data and burst: the one engine both of them are.
 *
 * Provenance: clean-room, from docs/evidence/spike-b-results.md (control byte,
 * the four measured data/ack pairs, every us figure below),
 * docs/evidence/spike-b-results.md, docs/ant-radio-link.md, radiant_frame.h,
 * radiant_radio_hal.h, and the buffer-ownership obligations B1-B5 in
 * <radiant/radiant_ant.h>. Nothing here derives from sdk-ant, libant.a, or any
 * ANT+ device profile document. See docs/decisions.md#adr-0002.
 *
 * Why one module, not two: acknowledged data is a one-packet burst byte for
 * byte - 0xAA decomposes as exchange + not-ack + LAST + sequence 0 +
 * slot-opener, exactly what "last packet, sequence 0" means. A receiver
 * dispatching on the control byte cannot and must not tell the two apart, so
 * radiant_ack.c and radiant_burst.c share one encoder and one state machine;
 * radiant_transfer_ack_data() is radiant_transfer_submit() with a copied
 * eight-byte block carrying START|END.
 *
 * The sequence is ONE BIT, so this is stop-and-wait: no three-bit burst
 * sequence exists in an ANT frame. Bit 4 alternates per on-air packet and
 * nothing else moves until the final packet sets bit 5 (docs/evidence/spike-b-results.md:
 * 19 bursts, sequence bit never disagreed with packet index). A
 * one-bit sequence cannot express a window; a future design assuming a
 * sliding window (including the serial protocol's own two-bit burst-header
 * sequence) is a serial-side concept to translate here, not forward. THE BIT
 * ALTERNATES PER ON-AIR PACKET, NOT PER HOST BLOCK: a 24-byte advanced-burst
 * block fragments into three 8-byte packets, each flipping the bit.
 *
 * The acknowledgement is a full frame, not a short ack: same channel ID and
 * eight payload bytes, carrying whatever is in the acknowledger's broadcast
 * buffer at that moment. Relative to the packet it answers: bit 6 set, bit 5
 * echoed, bit 4 COMPLEMENTED (165 adjacent CRC-valid pairs, no
 * counterexamples: 82->D2, 92->C2, A2->F2, B2->E2) - read as "the sequence
 * bit I expect next" this is exactly right for stop-and-wait; read as "an
 * echo of what I just received" it is exactly wrong.
 *
 * The receive path must TRANSMIT - the tightest deadline in the link: a
 * channel that hears acknowledged data or a burst packet has ~1.55 ms
 * (RADIANT_TRANSFER_REPLY_US) to reply, which is why
 * radiant_transfer_on_data() arms the transmit BEFORE handing the payload to
 * its caller. EVERY MICROSECOND FIGURE BELOW IS A SOFTWARE TIMESTAMP
 * (ADDRESS-interrupt to ADDRESS-interrupt; hardware (D)PPI timestamps are
 * unmeasured) - treat these as accurate to tens of microseconds and no
 * better, and the guard band below is sized on that basis, not on sample
 * standard deviations.
 *
 * Buffer ownership - the expensive part. <radiant/radiant_ant.h> states obligations
 * B1-B5; short form: the bridge holds ONE 24-byte block behind a binary
 * semaphore, released only on
 * EVENT_TRANSFER_NEXT_DATA_BLOCK/_TX_COMPLETED/_TX_FAILED. (Since 2026-11-12
 * the bridge holds TWO: the engine accepts one continuation staged behind the
 * block in flight - see radiant_transfer_submit() - so a block boundary no
 * longer waits for the host's round trip.) Miss the first
 * once and a host burst stalls 1000 ms per packet before a plausible-looking
 * error. This module expresses those three events as radiant_transfer_event
 * and guarantees: EXACTLY ONE radiant_transfer_ops::done() CALL CARRIES ANY
 * GIVEN BLOCK POINTER, AND EXACTLY ONE TERMINAL EVENT ENDS ANY TRANSFER. A
 * block is released with RADIANT_TRANSFER_EV_NEXT_BLOCK when its final
 * packet's acknowledgement arrives - the last moment the old block could
 * still be needed; releasing earlier (at copy-into-frame-buffer time) would
 * buy one turnaround of pipelining. The pipelining the 600 us cc26xx arm lead
 * turned out to need is had instead by STAGING the next block (the engine
 * holds two, each released exactly once), not by releasing early. A failed submit call releases nothing and raises
 * no event (B2) - why radiant_transfer_submit() arms the radio before
 * recording the block as accepted, not after.
 *
 * What is NOT here, because it was not measured (marked again at the code
 * that would have used each):
 *   1. SENDER-SIDE RETRY - now implemented from the public spec, not from a
 *      capture: Rev 5.1 sec 5.4.3 / 9.5.5.3 retry each burst packet up to
 *      RADIANT_TRANSFER_TX_RETRIES_MAX times before EVENT_TRANSFER_TX_FAILED,
 *      and a single-packet burst (acknowledged data included) not at all.
 *      See RADIANT_TRANSFER_TX_RETRIES_MAX for what is and is not retried.
 *   2. ACKNOWLEDGING A SLOT OPENER. radiant_ctrl_reply_for() answers
 *      0x8A/0xAA with 0xD2/0xF2 (bit 3 clear), so radiant_transfer_on_data()
 *      acknowledges them like any other data packet. stats.unackable_openers
 *      counts anything still unmapped. See radiant_frame.c.
 *   3. AN ACKNOWLEDGEMENT CARRYING ANYTHING BUT THE BROADCAST BUFFER. Every
 *      one observed carried it, so ops->broadcast_payload is required.
 *   4. BIT 3 AS "SLOT OPENER" IS `[inferred]` - measured only that it isn't
 *      master-vs-slave. cfg.slot_opener follows the reading that fits every
 *      captured frame; a master-originated multi-packet burst to a real
 *      slave would settle it.
 *   5. ANY PAYLOAD OTHER THAN EIGHT BYTES. Never observed; a 16/24-byte
 *      block fragments into 8-byte packets instead, and
 *      RADIANT_TRANSFER_PKT_BYTES is not a tunable.
 */

#ifndef RADIANT_TRANSFER_H_
#define RADIANT_TRANSFER_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_count.h>
#include <radiant/radiant_frame.h>
#include <radiant/radiant_radio_hal.h>
/*
 * The arming authority. This module posts intents; it does not call
 * radiant_radio_tx() or radiant_radio_rx(). See "One radio, one arming authority"
 * below.
 */
#include <radiant/radiant_sched.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * One radio, one arming authority
 * ---------------------------------------------------------------------------
 * This module was written before radiant_sched.c existed and armed the radio
 * directly, at two sites: radiant_transfer_arm_tx() called radiant_radio_tx() and
 * arm_ack_window() in radiant_burst.c called radiant_radio_rx(). Both now post to
 * radiant_sched.c instead.
 *
 * That is not tidiness. The HAL permits exactly one operation in flight and
 * radiant_sched.h says in its first paragraph that it "is the only place in
 * radiant that calls radiant_radio_tx() or radiant_radio_rx()". Two schedulers racing
 * for one operation slot is a real bug with a specific shape: the transfer
 * engine's arm would take the slot from a merged receive window that several
 * tracked channels were sharing, or lose to it with RADIANT_RADIO_EBUSY and fail a
 * transfer for a reason the scheduler could have avoided by preempting the
 * window it owns. Nothing above either module could see it happen.
 *
 * Two consequences are visible in this header:
 *
 *   - struct radiant_transfer_cfg carries a CHANNEL NUMBER. The scheduler's slots
 *     are per channel and the engine has to name its own.
 *   - the engine no longer holds a HAL operation id, because radiant_sched.c does
 *     not expose one: it merges several channels' requests into one hardware
 *     operation and hands each channel back only its own events. So t->op holds
 *     RADIANT_TRANSFER_OP_EXTERNAL and the engine trusts its caller's routing,
 *     which is correct precisely because the caller is the thing that did the
 *     routing. radiant_search.h reached the same conclusion first and spells it
 *     RADIANT_SEARCH_OP_EXTERNAL.
 *
 * radiant_transfer_abort() still calls radiant_radio_abort() directly and is
 * deliberately left doing so - see the note there.
 */

/*
 * "The events routed to me are mine." Stored in t->op by an arm that went
 * through an authority with no HAL operation id to report; with this token
 * radiant_transfer_on_tx/rx_event() stop filtering by op id. Every other
 * value keeps the original filtering behaviour.
 *
 * 0xFFFFFFFF rather than a small number because the HAL's ids are
 * monotonically increasing and non-zero; a small sentinel could collide with
 * a real one on a long-running image.
 */
#define RADIANT_TRANSFER_OP_EXTERNAL ((uint32_t)0xFFFFFFFFu)

/* ---------------------------------------------------------------------------
 * Return codes
 *
 * This module's own, negative, and distinct from both the HAL's and the frame
 * layer's - the three are mixed freely inside one call and a shared numbering
 * would make a propagated error unattributable.
 *
 * radiant_api.c maps them onto the serial protocol's wire codes, which is where the
 * RADIANT_WIRE_* names belong. The intended mapping, stated here because it is the
 * reason these particular distinctions exist and nowhere else records it:
 *
 *   RADIANT_TRANSFER_EINVAL  -> RADIANT_WIRE_INVALID_MESSAGE
 *   RADIANT_TRANSFER_EBUSY   -> RADIANT_WIRE_TRANSFER_IN_PROGRESS
 *   RADIANT_TRANSFER_ESTATE  -> RADIANT_WIRE_CHANNEL_IN_WRONG_STATE
 *   RADIANT_TRANSFER_ESEQ    -> RADIANT_WIRE_TRANSFER_SEQUENCE_NUMBER_ERROR
 *   RADIANT_TRANSFER_ENOTSUP -> RADIANT_WIRE_INVALID_PARAMETER_PROVIDED
 *   RADIANT_TRANSFER_EIO     -> RADIANT_WIRE_TRANSFER_IN_ERROR
 * ---------------------------------------------------------------------------
 */
#define RADIANT_TRANSFER_OK        0
#define RADIANT_TRANSFER_EINVAL  (-1)  /* null pointer, bad block size, bad flags */
#define RADIANT_TRANSFER_EBUSY   (-2)  /* a transfer already owns this engine */
#define RADIANT_TRANSFER_ESTATE  (-3)  /* not initialised, or wrong state for this */
#define RADIANT_TRANSFER_ESEQ    (-4)  /* a segment flag that does not follow */
#define RADIANT_TRANSFER_ENOTSUP (-5)  /* well formed, but not measured / not
				    * reachable on this backend's timings */
#define RADIANT_TRANSFER_EIO     (-6)  /* the radio refused the operation */

/* ---------------------------------------------------------------------------
 * Geometry
 * ---------------------------------------------------------------------------
 */

/* Eight, and not a tunable. Every ANT frame across three spikes and 5,268
 * CRC-valid frames carried exactly eight payload bytes; advanced burst was
 * enabled twice and the stack fragmented rather than lengthening the frame. */
#define RADIANT_TRANSFER_PKT_BYTES  RADIANT_FRAME_PAYLOAD_STD

/* The largest host block. Plain burst carries 8; advanced burst carries 8, 16
 * or 24, which are 1, 2 and 3 on-air packets. Anything else is refused - a
 * dongle that accepts a block size it can never fragment cleanly is worse than
 * one that says no. */
#define RADIANT_TRANSFER_BLOCK_MAX  24u
#define RADIANT_TRANSFER_PKTS_MAX   (RADIANT_TRANSFER_BLOCK_MAX / RADIANT_TRANSFER_PKT_BYTES)

/*
 * Segment flags, marking the first and last block of a transfer. Chosen to
 * equal <radiant/radiant_ant.h>'s RADIANT_ANT_BURST_SEGMENT_CONTINUE / _START / _END so that
 * radiant_api.c forwards the byte untouched instead of remapping it.
 *
 * Two constants for one concept is how the END bit ends up wrong - which
 * already happened once, in <radiant/radiant_ant.h>, where END was 0x04 until a shim
 * checked it. radiant_api.c must therefore carry a BUILD_ASSERT that the three
 * pairs agree, exactly as the sdk-ant shim does; this header cannot carry it
 * because it must compile with no application header in scope.
 */
#define RADIANT_TRANSFER_SEG_CONTINUE 0x00u
#define RADIANT_TRANSFER_SEG_START    0x01u
#define RADIANT_TRANSFER_SEG_END      0x02u
#define RADIANT_TRANSFER_SEG_MASK     (RADIANT_TRANSFER_SEG_START | RADIANT_TRANSFER_SEG_END)

/* ---------------------------------------------------------------------------
 * Timing - all `[measured]`, all software timestamps
 *
 * From docs/evidence/spike-b-results.md, runs A and B, ADDRESS interrupt to
 * ADDRESS interrupt:
 *
 *   master broadcast -> slave's reply      n=7  2186 us sd 8   / n=12 2191 sd 8
 *   data packet -> its acknowledgement     n=33 1567 us sd 21  / n=128 1559 sd 19
 *   acknowledgement -> next data packet    n=26 1546 us sd 26  / n=116 1550 sd 21
 *
 * The first packet of a burst costs the full slot turnaround; every packet
 * after it costs the shorter one. They are visibly different populations - sd 8
 * against sd 21 - and averaging them, as an earlier draft of the analyser did,
 * produces a number that describes neither.
 *
 * Read the header note above before arming a hardware timer from these.
 * ---------------------------------------------------------------------------
 */

/* Data packet's t_sync -> its acknowledgement's t_sync. The rounded midpoint of
 * 1567 and 1559. This is the deadline the receive path has to hit. */
#define RADIANT_TRANSFER_REPLY_US        1560u

/* Acknowledgement's t_sync -> the next data packet's t_sync. 1546 / 1550. */
#define RADIANT_TRANSFER_NEXT_PACKET_US  1550u

/* Master's broadcast t_sync -> a slave's reply t_sync. 2186 / 2191. Exported
 * because radiant_sched.c needs it to place the first packet of a slave-originated
 * exchange, which this module does not choose for itself. */
#define RADIANT_TRANSFER_SLOT_REPLY_US   2190u

/*
 * And the same turnaround answers a SLOT-OPENING data packet (0x8A, 0xAA - a
 * master's packet 0), measured 2026-11-11 with a Garmin USB-m slave: 0x8A ->
 * its 0xD2 at +2209 and +2218 us, never at +1560
 * (archive/captures/radio/2026-11-11-master-burst-garmin-ack.log). A slave
 * answers a frame on its slot the way it answers a broadcast. Once in a
 * burst it answers at RADIANT_TRANSFER_REPLY_US like any receiver, so the
 * acknowledgement window of an opener's FIRST attempt spans both offsets
 * (radiant_burst.c arm_ack_window()). A repeated opener gets the burst
 * window only: all eleven repeats in the 2026-11-11 A/B were answered at
 * +1534..+1584 us, by a receiver that had heard the first attempt
 * (archive/benchmarks/2026-11-11-burst-retry-ab/).
 *
 * As the ACKNOWLEDGER (radiant_ack.c) we answer a master's 0x8A and 0xAA here
 * too. 0xAA was answered at +1560 until 2026-11-13, when a Garmin master
 * reported FAILED for all 50 of the acknowledged messages that our slave had
 * received and answered at +1535..+1573 us
 * (archive/captures/radio/2026-11-13-master-acked-garmin-to-radiant.log).
 */
#define RADIANT_TRANSFER_OPENER_REPLY_US RADIANT_TRANSFER_SLOT_REPLY_US

/* One burst packet, end to end: 1560 + 1550 = 3110, against the 3113 us the
 * analyser reports for a running burst. Eight payload bytes per 3.11 ms is
 * about 20.6 kbit/s, which is what an ANT burst is worth on this link. */
#define RADIANT_TRANSFER_PACKET_US \
	(RADIANT_TRANSFER_REPLY_US + RADIANT_TRANSFER_NEXT_PACKET_US)

/*
 * Half-width of the receive window opened for an acknowledgement.
 *
 * Sized on the *observed range*, not on the standard deviation: data -> ack ran
 * 1515..1599 across 161 intervals, so 1560 +/- 250 covers it with about 155 us
 * of margin at each edge. Widening it further is not free - the window has to
 * open before its lower edge, and every microsecond of it is receive current
 * and another chance for an unrelated frame to close a STOP_ON_FIRST window.
 */
#define RADIANT_TRANSFER_ACK_GUARD_US    250u

/*
 * What a receiver does when a burst stops, `[measured, n=2]`: the master
 * answered 0xD2 then retransmitted that identical frame 20 more times at
 * 3143 us, spanning 66 ms, before giving up (21 attempts, twice). 3143 vs.
 * the 3113 a running burst takes is close enough to be the same timer and
 * far enough apart (1%) to record as two numbers.
 *
 * Used inside an inbound multi-packet burst (RADIANT_TRANSFER_STATE_WAIT_NEXT):
 * when the window at ack t_sync + NEXT_PACKET_US closes empty, the saved
 * acknowledgement goes out again this long after the previous one. The
 * peer reads it as a stale acknowledgement (radiant_transfer_ack_is_stale())
 * and retries into the window that follows it. The same limits bound it as
 * bound radiant_transfer_reply_retransmit(). The timer is the window's own
 * terminal event, so this module still owns no timer.
 *
 * Run 0 measured a NON-FINAL 0xD2 repeat, never a final acknowledgement, so
 * a burst whose LAST was acknowledged ends on its first empty window rather
 * than repeating the final acknowledgement.
 *
 * How MANY repeats inside a burst is struct radiant_transfer_cfg's
 * in_ack_repeats, by default RADIANT_TRANSFER_IN_ACK_REPEATS_DEFAULT (5), not
 * the measured 20: a peer gives up after its own five retries, so repeats
 * past five only hold the radio (~66 ms at 20) for a burst that is over.
 * RADIANT_TRANSFER_REPLY_ATTEMPTS_MAX stays the outer ceiling.
 */
#define RADIANT_TRANSFER_REPLY_RETRY_US  3143u
/* ATTEMPTS, not retransmissions: the measured 21 is one original plus twenty
 * repeats, and counting it the other way is how a limit ends up one off.
 * Still the limit of radiant_transfer_reply_retransmit() (an idle engine's
 * repeat of acknowledged data), and the ceiling in_ack_repeats is clamped to. */
#define RADIANT_TRANSFER_REPLY_ATTEMPTS_MAX 21u

/*
 * Repeats of our acknowledgement inside a stalled inbound burst (empty
 * continuation windows in a row, after the original) before the burst is
 * declared failed. Named after the peer's limit: an originator retries a
 * packet RADIANT_TRANSFER_TX_RETRIES_MAX times and then fails its transfer,
 * so one repeat per retry it can still make is enough. Used when
 * cfg.in_ack_repeats is 0.
 */
#define RADIANT_TRANSFER_IN_ACK_REPEATS_DEFAULT RADIANT_TRANSFER_TX_RETRIES_MAX
/* cfg.in_ack_repeats value for "no repeats": the burst ends on its first
 * empty window. Not 0, which a zeroed cfg means as "the default". */
#define RADIANT_TRANSFER_IN_ACK_REPEATS_NONE 0xFFu

/*
 * How long after the original acknowledgement a retransmission may still be
 * armed - a SECOND limit, not a restatement of the first. The attempt
 * counter alone isn't enough: TX_REPLY returns to IDLE without going through
 * finish(), so reply_ctrl stays loaded for the channel's life, and an
 * attempt count under 21 would say "repeat this" just as readily an hour
 * later as 3 ms later.
 *
 * 21 x 3143 us: the 21st attempt lands at 20 x 3143 = 62.9 ms, so this is
 * that plus one retry interval of slack, derived from the same two measured
 * numbers rather than picked.
 */
#define RADIANT_TRANSFER_REPLY_VALID_US \
	((uint32_t)RADIANT_TRANSFER_REPLY_ATTEMPTS_MAX * \
	 (uint32_t)RADIANT_TRANSFER_REPLY_RETRY_US)

/*
 * Retries of one outbound burst packet whose acknowledgement did not arrive,
 * not counting the first attempt (Rev 5.1 sec 5.4.3 and 9.5.5.3: "up to 5
 * times", then EVENT_TRANSFER_TX_FAILED). Only a transfer of more than one
 * packet whose blocks the engine owns is retried: a single-packet burst has
 * no retries by the same text, and acknowledged data is one packet. The
 * retry reuses the packet's control byte, so the sequence bit does not move,
 * and goes where the next packet would have gone had the acknowledgement
 * arrived: RADIANT_TRANSFER_PACKET_US after the attempt it repeats, or, for
 * the first attempt of a master's slot opener, OPENER_REPLY_US + 1550 us. A
 * slave's packet 0 waits for the master's next reply window instead
 * (ops->retry_t_sync). A stale acknowledgement - the receiver repeating its
 * answer to the previous packet (radiant_transfer_ack_is_stale()) - counts as
 * a miss and is retried the same way; both of A2's failures in
 * archive/benchmarks/2026-11-11-burst-retry-ab/ were one of these, ended as
 * BAD_ACK. Any other wrong reply is BAD_ACK and never retried.
 *
 * MPSL builds: a retry is a fresh transmit 3110 us after the missed one,
 * outside any grant the data packet reserved (its follow-on covers only the
 * acknowledgement window), the same reason multi-packet bursts do not run
 * on MPSL at all yet (TODO.md). There a retry that cannot be armed fails the
 * transfer with NO_ACK, as before retries existed.
 */
#define RADIANT_TRANSFER_TX_RETRIES_MAX  5u

/*
 * ADR 0021 decision 14. As t_sync_at, or as retry_t_sync()'s answer: a slave's
 * packet 0 goes in its master's reply window, once the master's frame in that slot
 * has been heard. Until then the engine waits (RADIANT_TRANSFER_STATE_WAIT_SLOT)
 * with nothing armed, and the owner keeps its tracked window and says what came
 * of it with radiant_transfer_slot(). Armed ahead instead, packet 0 took that
 * window's place: a master that opened an exchange in the slot was not heard, and
 * got packet 0 where its acknowledgement was due.
 */
#define RADIANT_TRANSFER_AT_SLOT  (RADIANT_TIME_NEVER - 1u)

/*
 * Slots a packet 0 lets pass unsent before its transfer fails: the master opened an
 * exchange in them, or our own radio had no time. Not retries, which are attempts
 * on the air (Rev 5.1 sec 5.4.3), but bounded, or a master that opens in every
 * slot would hold the transfer for ever. 133 ms at 120 Hz, 4 s at 4 Hz.
 */
#define RADIANT_TRANSFER_SLOT_WAITS_MAX  16u

/* Added to caps.min_arm_lead_us when a caller says "as soon as possible"
 * (RADIANT_TIME_NEVER). Small, because the point of the arm-lead figure is that it
 * is already the whole cost of getting a frame out. */
#define RADIANT_TRANSFER_ARM_SLACK_US    50u

/* ---------------------------------------------------------------------------
 * The pure encoder - the shared half of radiant_ack.c and radiant_burst.c
 * ---------------------------------------------------------------------------
 */

/*
 * The five control-byte fields for on-air packet `index` of a transfer.
 *
 *   exchange    always true - an acknowledged exchange either way
 *   ack         always false - these are data packets, not replies
 *   last        the caller's `last` (final packet of the final block)
 *   seq         index & 1, no wider form
 *   slot_opener slot_opener_role && index == 0
 *
 * The slot rule is the `[inferred]` one (gap 4): changing only channel role
 * moved 0x82->0x8A and 0xA2->0xAA, so the bit follows the frame that opens
 * the slot rather than the master transmitter - packet 0 of a master's burst
 * carries it, packets 1..N don't.
 *
 * Returns RADIANT_TRANSFER_OK, or RADIANT_TRANSFER_EINVAL for a null argument.
 */
int radiant_transfer_ctrl_fields(uint32_t index, bool last, bool slot_opener,
			     struct radiant_ctrl_fields *out);

/*
 * The same thing as the on-air byte, checked against the eleven values that
 * have actually been transmitted.
 *
 * Over every (index, last, slot_opener) this can produce exactly six bytes -
 * 0x82, 0x92, 0xA2, 0xB2 in slot, and 0x8A, 0xAA opening one - and all six are
 * measured, so the radiant_ctrl_observed() check can never fire. It is here anyway:
 * it is the assertion that a future edit to the field rules did not invent a
 * seventh.
 *
 * Returns RADIANT_TRANSFER_OK, or RADIANT_TRANSFER_EINVAL.
 */
int radiant_transfer_ctrl(uint32_t index, bool last, bool slot_opener, uint8_t *out);

/*
 * The acknowledgement this module puts on the air for a received data packet.
 *
 * Thin over radiant_ctrl_reply_for(), and named here so that the transfer layer's
 * two directions read symmetrically. Returns 0 - never a legal control byte -
 * for anything that is not one of the four measured pairs, INCLUDING the slot
 * openers 0x8A and 0xAA. See gap 2.
 */
uint8_t radiant_transfer_reply_ctrl(uint8_t data_ctrl);

/*
 * Is `ack_ctrl` an acknowledgement of `data_ctrl`?
 *
 * Bit 7 set on both, bit 6 clear on the data and set on the acknowledgement,
 * bit 5 equal, bit 4 complemented, bits 2:0 legal on both.
 *
 * BIT 3 IS DELIBERATELY NOT COMPARED. All four measured pairs are in-slot
 * frames answered by in-slot frames; what bit 3 of an acknowledgement to a slot
 * opener would be has never been captured, so a check on it would be a guess
 * that rejects real traffic. Everything else is checked, and for the four
 * measured pairs this predicate is exactly radiant_ctrl_reply_for().
 */
bool radiant_transfer_ack_matches(uint8_t data_ctrl, uint8_t ack_ctrl);

/*
 * Is `ack_ctrl` the receiver repeating its acknowledgement of the PREVIOUS
 * packet - "I still expect the packet you just sent"? A legal non-final
 * exchange acknowledgement whose bit 4 EQUALS the data's, where a real
 * acknowledgement complements it. Seen on air 2026-11-11 from a Garmin USB-m
 * slave that missed a burst packet: 0x82 answered by 0xC2, 0x92 by 0xD2, each
 * then repeated about every 3140 us
 * (archive/benchmarks/2026-11-11-burst-retry-ab/, A2's two failures). The
 * sender treats it as a missed acknowledgement and retries.
 */
bool radiant_transfer_ack_is_stale(uint8_t data_ctrl, uint8_t ack_ctrl);

/* On-air packets in a host block: 1, 2 or 3. Returns 0 for any length that is
 * not 8, 16 or 24. */
uint8_t radiant_transfer_packets_in_block(uint8_t block_len);

/*
 * Build the tracking-geometry body [ttype][ctrl][d0..d7] for one exchange
 * frame.
 *
 * Goes through radiant_frame_make(), which refuses any field combination outside
 * the measured eleven, and then radiant_frame_encode(). It does NOT hand-set
 * ctrl_byte and pass it to radiant_frame_encode() directly: that path exists so a
 * bench experiment can put a candidate encoding on the air without editing the
 * frame module, and using it from production code would silently disable the
 * only check that stands between a field model and the 245 bytes nothing has
 * ever transmitted.
 *
 * Returns the body length written, or RADIANT_TRANSFER_EINVAL.
 */
struct radiant_transfer_cfg;
int radiant_transfer_build_body(const struct radiant_transfer_cfg *cfg, uint8_t ctrl,
			    const uint8_t *payload, uint8_t payload_len,
			    uint8_t *body, size_t body_cap);

/* ---------------------------------------------------------------------------
 * What the engine tells its owner
 * ---------------------------------------------------------------------------
 */

/*
 * The three events that carry buffer-ownership meaning, in the same order and
 * with the same meaning as the RADIANT_WIRE_EVENT_TRANSFER_* codes radiant_api.c turns them
 * into. There is no fourth: an event that does not release something has no
 * business on this path.
 */
enum radiant_transfer_event {
	/* This block is finished with and the engine wants the next one. Raised
	 * exactly once per accepted block that is not the last of the transfer,
	 * and never for a block that was not accepted (B3, B5). */
	RADIANT_TRANSFER_EV_NEXT_BLOCK = 0,
	/* The whole transfer succeeded. Releases the END block. */
	RADIANT_TRANSFER_EV_TX_COMPLETED,
	/* The whole transfer failed. Releases whatever block the engine still
	 * held, which may be none. */
	RADIANT_TRANSFER_EV_TX_FAILED
};

enum radiant_transfer_fail {
	RADIANT_TRANSFER_FAIL_NONE = 0,
	/* The reply window closed with nothing in it, after the retries a
	 * multi-packet burst gets (none for a single packet) - see
	 * RADIANT_TRANSFER_TX_RETRIES_MAX. */
	RADIANT_TRANSFER_FAIL_NO_ACK,
	/* Something CRC-valid answered inside the window and it was not an
	 * acknowledgement of the packet we sent. */
	RADIANT_TRANSFER_FAIL_BAD_ACK,
	/* The radio refused an arm call or reported a failed operation. */
	RADIANT_TRANSFER_FAIL_RADIO,
	/* radiant_transfer_abort(). */
	RADIANT_TRANSFER_FAIL_ABORTED
};

struct radiant_transfer_result {
	enum radiant_transfer_event ev;
	/*
	 * The block being released, or NULL.
	 *
	 * NULL on every event of an acknowledged-data transfer, because
	 * radiant_ant_acknowledge_message_tx() copies its payload and transfers no
	 * ownership; NULL on a TX_FAILED raised while the engine held nothing.
	 * Never NULL on RADIANT_TRANSFER_EV_NEXT_BLOCK.
	 *
	 * Exactly one done() call in the whole transfer carries any given
	 * pointer. That single sentence is obligations B1 through B5.
	 */
	uint8_t *block;
	uint8_t  block_len;
	/*
	 * A second block released by the same event: the continuation staged
	 * behind the block in flight (radiant_transfer_submit()). Only ever
	 * non-NULL on RADIANT_TRANSFER_EV_TX_FAILED, since nothing is staged
	 * behind an END block. Counts toward the one-done()-per-pointer rule
	 * exactly as `block` does.
	 */
	uint8_t *staged_block;
	uint8_t  staged_len;
	enum radiant_transfer_fail fail;   /* NONE unless ev is TX_FAILED */
	uint32_t packets;              /* on-air packets acknowledged */
};

#if defined(CONFIG_RADIANT_ACK_FAULTS)
/*
 * What the acknowledger does with one received data packet, when a reply_plan
 * op is installed. Test instrument only - see CONFIG_RADIANT_ACK_FAULTS.
 */
enum radiant_reply_action {
	/* Acknowledge at t_sync + RADIANT_TRANSFER_REPLY_US + offset_us. */
	RADIANT_REPLY_ACK = 0,
	/* Deliver the payload (rx_data) and arm nothing: the command was
	 * applied and its acknowledgement was lost. Inside an inbound burst
	 * the engine still records the packet and opens the next window, as
	 * after a sent acknowledgement, so the peer's retry is re-acknowledged
	 * and not delivered twice. */
	RADIANT_REPLY_MUTE,
	/* Neither: the command was never heard. Inside an inbound burst the
	 * continuation window carries on as if it had stayed empty (its
	 * terminal repeats the last acknowledgement). */
	RADIANT_REPLY_DEAF
};

struct radiant_reply_plan {
	enum radiant_reply_action action;
	int32_t                   offset_us; /* ACK only; signed */
};
#endif

/*
 * The engine's calls back into its owner.
 *
 * ALL THREE MAY RUN IN RADIO INTERRUPT CONTEXT. The HAL delivers completion
 * callbacks at the backend's highest interrupt priority, this module re-arms
 * from inside them because at a 1.55 ms turnaround that is the only path that
 * meets the deadline, and these callbacks are reached from there. So: no
 * blocking, no mutex, no lifecycle call, and no work proportional to anything.
 * Signalling an ISR-safe object - which is exactly what the bridge's
 * k_sem_give() on the burst block is - is the intended shape.
 */
struct radiant_transfer_ops {
	/* Required. See struct radiant_transfer_result. */
	void (*done)(void *ctx, const struct radiant_transfer_result *r);

	/* Optional. One received data packet of an inbound acknowledged
	 * message or burst, already acknowledged on the air by the time this
	 * runs (never acknowledged at all on a cfg.rx_only engine). `last` is bit 5, which is what tells an inbound burst apart
	 * from acknowledged data at the layer that cares. */
	void (*rx_data)(void *ctx, const uint8_t *payload, uint8_t len,
			bool last);

	/*
	 * Required to acknowledge anything. The channel's current broadcast
	 * payload, eight bytes, which is what every acknowledgement ever
	 * captured carried. Returning false means the channel has nothing to
	 * broadcast and the engine refuses to acknowledge rather than sending
	 * something no measurement supports - see gap 3.
	 */
	bool (*broadcast_payload)(void *ctx,
				  uint8_t out[RADIANT_TRANSFER_PKT_BYTES]);

	/*
	 * Optional. Where a retry of a SLAVE's packet 0 goes: the master only
	 * listens in the reply window of its own next slot (slot + 2190 us),
	 * not 3110 us after the missed attempt. Returns RADIANT_TIME_NEVER if
	 * there is no slot to project, and then packet 0 is not retried. NULL
	 * means the same. RADIANT_TRANSFER_AT_SLOT waits for the master's frame.
	 * Radio interrupt context.
	 *
	 * With CONFIG_RADIANT_BURST_GIVE_WAY an attempt can end unsent, with its
	 * slot still ahead: `after` is that attempt's instant, and the answer is
	 * later than it.
	 */
#if defined(CONFIG_RADIANT_BURST_GIVE_WAY)
	radiant_time_t (*retry_t_sync)(void *ctx, radiant_time_t after);
#else
	radiant_time_t (*retry_t_sync)(void *ctx);
#endif

	/*
	 * Optional. An inbound multi-packet burst ended before its LAST packet
	 * was acknowledged: the peer stopped, broadcast instead, the
	 * acknowledgement repeats ran out, or radiant_transfer_abort() closed
	 * it. Called once per such burst, never for acknowledged data and never
	 * for a burst that completed. The owner's EVENT_TRANSFER_RX_FAILED.
	 * Radio interrupt context, O(1).
	 */
	void (*rx_failed)(void *ctx);

	/*
	 * Optional. An inbound multi-packet burst ended, completed or not, and
	 * the engine is IDLE again: the owner's tracked work, which the engine
	 * displaced for the whole burst, may be posted again. Not called by
	 * radiant_transfer_abort(), whose caller is tearing the channel down.
	 * Radio interrupt context, O(1).
	 */
	void (*inbound_ended)(void *ctx);

	/*
	 * Optional. The air, in microseconds, a SLAVE's burst needs past its
	 * packet 0's acknowledgement window (struct radiant_sched_tx::
	 * burst_tail_us): what the owner asks each tracked window to hold
	 * for a burst. Asked when packet 0 of a multi-packet burst is armed,
	 * since that transmit takes the window's slot. NULL or 0: none, as
	 * before. Thread or radio interrupt context, O(1).
	 */
	uint16_t (*burst_air_us)(void *ctx);

#if defined(CONFIG_RADIANT_ACK_FAULTS)
	/*
	 * Optional, and a TEST INSTRUMENT ONLY - see CONFIG_RADIANT_ACK_FAULTS.
	 * Asked once per received data packet, after the packet is known to be
	 * acknowledgeable and before anything is armed or delivered. NULL is
	 * exactly the unhooked path. Radio interrupt context, like the rest of
	 * this struct: O(1), no blocking.
	 */
	void (*reply_plan)(void *ctx, const struct radiant_frame *f,
			   radiant_time_t t_sync,
			   struct radiant_reply_plan *out);
#endif
};

/* ---------------------------------------------------------------------------
 * Configuration
 * ---------------------------------------------------------------------------
 */
struct radiant_transfer_cfg {
	struct radiant_channel_id id;
	uint8_t               net_addr[RADIANT_NET_ADDR_LEN];
	uint8_t               rf_index;   /* 57 for ANT+ */
	struct radiant_tx_power   power;

	/*
	 * The ANT channel this engine belongs to,
	 * 0 .. RADIANT_SCHED_MAX_CHANNELS-1. Needed because radiant_sched.c's
	 * slots are per channel; no default - zero is a real channel, and
	 * silently defaulting to it would cancel channel 0's window on every
	 * other channel's acknowledged message.
	 */
	uint8_t               channel;

	/*
	 * True if this end's frames open the channel slot (the `[inferred]`
	 * reading of bit 3 - the channel master). Only the FIRST packet of a
	 * transfer carries it. No safe default: getting it wrong either
	 * misdirects 0x82 where 0x8A belongs or claims a slot not owned, and
	 * neither is visible without a sniffer.
	 */
	bool slot_opener;

	/*
	 * True for a SLAVE_RX_ONLY channel (type 0x40), which must never
	 * transmit. Inbound acknowledged and burst data is still delivered
	 * through ops->rx_data, but no acknowledgement is armed: the peer sees
	 * a missed ACK, exactly as it would from a receiver out of range.
	 * Defaults to false (zeroed cfg), which is every other channel type.
	 */
	bool rx_only;

	/*
	 * Repeats of our acknowledgement inside a stalled inbound burst before
	 * it fails, RADIANT_TRANSFER_REPLY_RETRY_US apart. 0 means
	 * RADIANT_TRANSFER_IN_ACK_REPEATS_DEFAULT; RADIANT_TRANSFER_IN_ACK_
	 * REPEATS_NONE means none; anything above
	 * RADIANT_TRANSFER_REPLY_ATTEMPTS_MAX - 1 is clamped to that.
	 */
	uint8_t in_ack_repeats;

	const struct radiant_transfer_ops *ops;
	void                          *ctx;
};

/* ---------------------------------------------------------------------------
 * State
 * ---------------------------------------------------------------------------
 */
enum radiant_transfer_state {
	RADIANT_TRANSFER_STATE_IDLE = 0,
	/* A data packet of an outbound transfer is armed or on the air. */
	RADIANT_TRANSFER_STATE_TX_DATA,
	/* The reply window is open. */
	RADIANT_TRANSFER_STATE_WAIT_ACK,
	/* The last packet of a block was acknowledged and the transfer
	 * continues, but the next host block has not been submitted yet. The
	 * radio is idle in this state, deliberately: the engine has nothing to
	 * send and holding a window open for a block that may never come is how
	 * a stalled host turns into wasted receive current. */
	RADIANT_TRANSFER_STATE_WAIT_BLOCK,
	/* We are the acknowledger and our reply is armed or on the air. Inside
	 * an inbound multi-packet burst it is followed by WAIT_NEXT; for
	 * acknowledged data (a LAST packet with no burst open) by IDLE. */
	RADIANT_TRANSFER_STATE_TX_REPLY,
	/* radiant_transfer_abort() has been called and the terminal event of the
	 * cancelled operation has not arrived yet. It always arrives - the HAL
	 * guarantees it, and K5 measured the mock doing it without any fault
	 * injection - so this state always ends. */
	RADIANT_TRANSFER_STATE_ABORTING,
	/* An inbound multi-packet burst is open and our acknowledgement has
	 * gone out: the window for the peer's next packet (or its retry of the
	 * one just acknowledged) is armed at ack t_sync + NEXT_PACKET_US
	 * +/- ACK_GUARD_US. Only reached once a non-LAST packet has been heard;
	 * acknowledged data never enters it. A window also follows the LAST
	 * packet's acknowledgement, once, for the peer's retry of LAST. */
	RADIANT_TRANSFER_STATE_WAIT_NEXT,
	/* Packet 0 of our own transfer waits for the master's next frame
	 * (RADIANT_TRANSFER_AT_SLOT). Nothing of the engine's is armed, and it
	 * answers an exchange the master opens (TX_REPLY, WAIT_NEXT), then waits
	 * on. */
	RADIANT_TRANSFER_STATE_WAIT_SLOT
};

struct radiant_transfer_stats {
	uint32_t packets_sent;       /* data packets acknowledged */
	uint32_t blocks_accepted;    /* submit calls that returned OK */
	uint32_t blocks_released;    /* block pointers handed back by done() */
	uint32_t blocks_staged;      /* of the accepted, staged behind another */
	uint32_t transfers_ok;
	uint32_t transfers_failed;
	uint32_t acks_sent;          /* acknowledgements put on the air */
	uint32_t ack_retransmits;
	/* Events whose op id was not the engine's: a late terminal from a
	 * cancelled operation, or an event for somebody else's window. Counted
	 * rather than ignored silently, because "the frame was already in the
	 * receiver's pipeline when abort() ran" is a real race and a scheduler
	 * trace with no number for it is very hard to read. */
	uint32_t late_events;
	/* Inbound slot-opening data packets that could not be acknowledged,
	 * because no acknowledgement of one has ever been captured. Gap 2. */
	uint32_t unackable_openers;
	/* Inbound data packets refused because the channel had no broadcast
	 * payload to answer with. Gap 3. */
	uint32_t no_broadcast;
	/* Retransmissions refused because the saved acknowledgement was older
	 * than RADIANT_TRANSFER_REPLY_VALID_US. Non-zero means somebody is
	 * driving the retransmission off a timer that is not the measured one. */
	uint32_t stale_replies;
	/* Inbound data packets delivered on a SLAVE_RX_ONLY channel and left
	 * unacknowledged, because that channel type never transmits. */
	uint32_t rx_only_unacked;
	/* Burst packets retransmitted after a missed acknowledgement. */
	uint32_t retries;
	/* Acknowledgements of the previous packet heard in place of one for the
	 * packet in flight (radiant_transfer_ack_is_stale()), each handled as a
	 * missed acknowledgement. */
	uint32_t stale_acks;
	/* Inbound burst packets heard again with the sequence bit of the packet
	 * last delivered: the peer missed our acknowledgement. Re-acknowledged,
	 * not delivered twice. */
	uint32_t rx_duplicates;
	/* Inbound multi-packet bursts that ended before LAST was acknowledged
	 * (one per ops->rx_failed call). */
	uint32_t rx_failed;
#if defined(CONFIG_RADIANT_ACK_FAULTS)
	/* A reply_plan offset that put the acknowledgement before the radio
	 * could arm it. No ACK went out - an early one would be a fault the
	 * plan never asked for - and this is how the sweep sees that. */
	uint32_t reply_plan_too_early;
#endif
};

/*
 * One channel's transfer engine. Embed one per channel in radiant_channel.c; there
 * is no allocation anywhere in radiant.
 *
 * THE FIELDS ARE PRIVATE. They are in the header because the struct has to be
 * embeddable by value, not because anything outside radiant_ack.c and radiant_burst.c
 * may read them. Use radiant_transfer_state(), radiant_transfer_op(),
 * radiant_transfer_is_idle() and radiant_transfer_stats().
 *
 * One per channel, so the order of the fields leaves no padding between them.
 */
struct radiant_transfer {
	struct radiant_transfer_cfg cfg;
	const struct radiant_pkt_format *fmt;
	uint32_t op;          /* the HAL operation in flight, or 0 */
	enum radiant_transfer_state state;
	bool     ready;
	uint16_t min_lead_us;

	/* The block in hand. */
	uint8_t *block;
	uint8_t  block_len;
	uint8_t  block_seg;
	uint8_t  n_pkt_in_block;
	uint8_t  pkt_in_block;
	bool     block_released;
	bool     own_block;   /* false for acknowledged data, which is copied */

	/* The next burst block, accepted while the block above is still on the
	 * air and chained by advance() from the acknowledgement's callback.
	 * NULL when none is staged. Never behind an END block. */
	uint8_t  staged_len;
	uint8_t  staged_seg;
	uint8_t *staged;

	/* Acknowledged data lives here, so that "a one-packet burst" is
	 * literally what the engine runs and not a second code path. */
	uint8_t ack_payload[RADIANT_TRANSFER_PKT_BYTES];

	uint32_t   pkt_index;      /* on-air packet index; bit 0 is the sequence */
	uint32_t   pkt_acked;      /* packets of THIS transfer acknowledged */
	radiant_time_t next_t_sync;    /* when the next packet is due */
	/* The t_sync the packet in flight actually achieved, from its TX event:
	 * the anchor a retry is placed from. Not the TIMEOUT's time, which is
	 * "now", ~1.8 ms later. */
	radiant_time_t data_t_sync;
#if defined(CONFIG_RADIANT_BURST_GIVE_WAY)
	/* The instant the packet in flight was asked for, sent or not. */
	radiant_time_t tx_at;
#endif
	uint8_t    cur_ctrl;       /* control byte of the packet in flight */
	uint8_t    retries;        /* of the packet in flight; 0 on a new one */
	uint8_t    waits;          /* slots packet 0 let pass; see SLOT_WAITS_MAX */

	/* The acknowledger's side. */
	uint8_t reply_ctrl;
	uint8_t reply_payload[RADIANT_TRANSFER_PKT_BYTES];
	uint8_t reply_attempts;   /* including the original; see _ATTEMPTS_MAX */

	/* An inbound multi-packet burst: open (a non-LAST packet was heard and
	 * acknowledged), and whether its LAST packet has been acknowledged.
	 * Both false for acknowledged data, which therefore runs exactly the
	 * path it ran before inbound bursts existed. */
	bool       in_burst;
	bool       in_last_acked;
	/* Control byte of the last inbound packet DELIVERED: its sequence bit
	 * is what tells a duplicate from the next packet. */
	uint8_t    in_data_ctrl;

	/* When the last acknowledgement of this exchange left, so that a
	 * retransmission can be refused for being ancient rather than merely
	 * over the attempt limit. See RADIANT_TRANSFER_REPLY_VALID_US. */
	radiant_time_t reply_t_sync;
	/* The t_sync our acknowledgement in flight was armed for, used to place
	 * the next window when the transmit reports no achieved t_sync (a
	 * missed or denied reply). */
	radiant_time_t in_ack_at;

	/* The frame currently on the air. The HAL DMAs out of this, so it must
	 * outlive the arm call and must not be a stack buffer. */
	uint8_t tx_body[RADIANT_FRAME_BODY_MAX];
	uint8_t tx_body_len;

	/* Likewise: the HAL says the filter array must stay valid until the
	 * terminal event. */
	struct radiant_rx_filter filter;

#if RADIANT_COUNTERS
	struct radiant_transfer_stats stats;
#endif
};

/* ---------------------------------------------------------------------------
 * Lifecycle
 * ---------------------------------------------------------------------------
 */

/*
 * Wipe and configure one engine. Must be called with the radio initialised,
 * because it reads radiant_radio_caps_get() and refuses a backend that cannot meet
 * the turnaround:
 *
 *   caps.min_arm_lead_us + RADIANT_TRANSFER_ACK_GUARD_US must be <=
 *   RADIANT_TRANSFER_REPLY_US, or the reply window cannot be armed in time;
 *   caps.rx_to_tx_us must be <= RADIANT_TRANSFER_REPLY_US, which is the check the
 *   HAL's own comment on that field asks for.
 *
 * Returns RADIANT_TRANSFER_OK, RADIANT_TRANSFER_EINVAL, or RADIANT_TRANSFER_ENOTSUP for a
 * backend too slow to acknowledge. Failing loudly here is the point: a backend
 * that cannot turn a frame round in 1.55 ms cannot do acknowledged data at all,
 * and discovering that as "ERG mode does not work" is months too late.
 */
int radiant_transfer_init(struct radiant_transfer *t, const struct radiant_transfer_cfg *cfg);

/* ---------------------------------------------------------------------------
 * Sending
 * ---------------------------------------------------------------------------
 */

/*
 * Submit one block. The shared entry point: acknowledged data and burst are the
 * same call with different arguments, which is the whole finding of Spike B
 * part 2 expressed as code.
 *
 * @param block      8, 16 or 24 bytes. Fragmented into 1, 2 or 3 on-air packets.
 * @param segment    RADIANT_TRANSFER_SEG_* flags. A single-block transfer carries
 *                   START|END.
 * @param owned      true if the caller is transferring ownership under B1-B5
 *                   and expects the block back through done(); false if the
 *                   caller's buffer is already a copy this engine may keep for
 *                   the life of the transfer (which is what acknowledged data
 *                   is, and nothing else should pass false).
 * @param t_sync_at  Absolute t_sync for the first packet, or RADIANT_TIME_NEVER for
 *                   "as soon as the backend can". A slave answering its master
 *                   passes master_t_sync + RADIANT_TRANSFER_SLOT_REPLY_US; a master
 *                   passes its own slot instant. A slave that has not heard
 *                   its master's frame yet passes RADIANT_TRANSFER_AT_SLOT.
 *                   Ignored on a continuation
 *                   block, which is already scheduled at
 *                   ack_t_sync + RADIANT_TRANSFER_NEXT_PACKET_US.
 *
 * ON ANY NON-ZERO RETURN THE ENGINE OWNS NOTHING AND RAISES NO EVENT FOR THIS
 * BLOCK (B2). That is why the radio is armed before the block is recorded as
 * accepted, and it is the difference between a rejected block and a released
 * one: releasing a block the bridge still holds hands back a semaphore that
 * belongs to a different block, and the next host packet overwrites a buffer
 * the radio is transmitting from (B5).
 *
 * Returns RADIANT_TRANSFER_OK, or:
 *   EINVAL   null, a block length that is not 8/16/24, unknown segment bits
 *   ESTATE   radiant_transfer_init() has not run
 *   EBUSY    a transfer is mid-packet and already holds a staged block, or
 *            the block in flight is the transfer's END; the host must wait
 *            for NEXT_BLOCK
 *
 * A continuation submitted while the block before it is still on the air is
 * STAGED, not refused: the engine then holds two blocks, and advance() sends
 * the staged one's first packet from the acknowledgement callback at
 * ack t_sync + RADIANT_TRANSFER_NEXT_PACKET_US. A staged block is released by
 * its own NEXT_BLOCK, or by the terminal event as result.staged_block.
 *   ESEQ     START on a continuation, or a continuation with no transfer open
 *   EIO      the radio refused the transmit
 */
int radiant_transfer_submit(struct radiant_transfer *t, uint8_t *block, uint8_t len,
			uint8_t segment, bool owned, radiant_time_t t_sync_at);

/* Burst: ownership transfers, per B1-B5. */
static inline int radiant_transfer_burst_block(struct radiant_transfer *t,
					   uint8_t *block, uint8_t len,
					   uint8_t segment,
					   radiant_time_t t_sync_at)
{
	return radiant_transfer_submit(t, block, len, segment, true, t_sync_at);
}

/*
 * Acknowledged data: one packet, START|END, payload copied.
 *
 * On air this is byte for byte a one-packet burst - 0xAA opening a slot, 0xA2
 * inside one - and it runs through radiant_transfer_submit() precisely so that
 * nothing can drift between the two. `len` must be RADIANT_TRANSFER_PKT_BYTES.
 *
 * Exactly one of TX_COMPLETED or TX_FAILED follows an accepted call, with a
 * NULL block. This is how Zwift learns a trainer took a resistance change, so a
 * missing event is a stuck ERG session rather than a cosmetic gap.
 */
int radiant_transfer_ack_data(struct radiant_transfer *t, const uint8_t *payload,
			  uint8_t len, radiant_time_t t_sync_at);

/*
 * Cancel whatever is in flight. The cancelled operation's terminal event
 * STILL ARRIVES (the HAL guarantees it), so this may complete synchronously
 * from thread context or on the deferred terminal from inside a callback.
 * Either way exactly one TX_FAILED with RADIANT_TRANSFER_FAIL_ABORTED ends
 * the transfer, releasing any block still held.
 *
 * A transfer that waits for its slot has nothing armed and ends at once.
 *
 * An engine only acknowledging a peer (TX_REPLY) has no transfer to end: it
 * returns to IDLE and raises nothing, and the armed reply is the caller's to
 * cancel (its scheduler slot).
 *
 * Returns RADIANT_TRANSFER_OK, including when there was nothing to cancel.
 */
int radiant_transfer_abort(struct radiant_transfer *t);

/*
 * For a packet 0 that waits; both do nothing unless the engine is in
 * RADIANT_TRANSFER_STATE_WAIT_SLOT. Radio interrupt context.
 *
 * _slot_heard(): the master listens for it at `at` (its frame's t_sync +
 * RADIANT_TRANSFER_SLOT_REPLY_US). Arms nothing.
 * _slot(): the slot's window is over. Packet 0 goes at the instant heard, or else
 * at `at`; with neither (RADIANT_TIME_NEVER), or too late, the slot passes unsent.
 */
void radiant_transfer_slot_heard(struct radiant_transfer *t, radiant_time_t at);
void radiant_transfer_slot(struct radiant_transfer *t, radiant_time_t at);

/* ---------------------------------------------------------------------------
 * Receiving - the path that has to transmit
 * ---------------------------------------------------------------------------
 */

/*
 * One inbound acknowledged-data or burst packet, already decoded by
 * radiant_frame_decode() and delivered from the channel's tracked window.
 *
 * Arms the acknowledgement first and calls ops->rx_data afterwards. That order
 * is the whole point: there are about 1.55 ms between this packet's t_sync and
 * the instant the peer expects a reply, and spending any of them in the
 * caller's payload handling is the one way to miss a deadline that has no error
 * code attached to it.
 *
 * Accepted in IDLE and, for the burst's own continuation window, in
 * WAIT_NEXT (reached through radiant_transfer_on_rx_event()). A non-LAST
 * packet opens an inbound burst; a LAST packet with no burst open is
 * acknowledged data and leaves the engine IDLE after its reply, exactly as
 * before inbound bursts existed. While a burst is open, a packet with the
 * sequence bit of the one last delivered is a duplicate: re-acknowledged with
 * the saved reply, not delivered (stats.rx_duplicates). A slave's retry of
 * packet 0 a period later cannot be told from a new message and is not
 * deduplicated.
 *
 * Returns RADIANT_TRANSFER_OK, or:
 *   EINVAL   null, or a control byte that is not a data packet
 *   ESTATE   not initialised, engine busy, or no broadcast payload (gap 3)
 *   ENOTSUP  the packet opened a slot, and no acknowledgement of one has ever
 *            been captured, so there is no measured reply to send (gap 2)
 *   EIO      the radio refused the transmit - which at this deadline usually
 *            means the frame arrived later than the scheduler predicted
 */
int radiant_transfer_on_data(struct radiant_transfer *t, const struct radiant_frame *f,
			 radiant_time_t t_sync);

/*
 * Send the last acknowledgement again, per RADIANT_TRANSFER_REPLY_RETRY_US
 * and RADIANT_TRANSFER_REPLY_ATTEMPTS_MAX (see those constants for the
 * measurement); this function enforces the limit.
 *
 * The TIMER IS NOT HERE - radiant_sched.c decides when a channel can spend a
 * slot on a repeat; a timer inside this engine would be a second scheduler.
 *
 * Returns RADIANT_TRANSFER_OK, RADIANT_TRANSFER_ESTATE (nothing to repeat,
 * engine busy, or limit reached) or RADIANT_TRANSFER_EIO.
 *
 * IDLE only. Inside an inbound burst the engine repeats its acknowledgement
 * itself, from WAIT_NEXT, up to cfg.in_ack_repeats times and never past these
 * limits.
 */
int radiant_transfer_reply_retransmit(struct radiant_transfer *t, radiant_time_t t_sync_at);

/* ---------------------------------------------------------------------------
 * Radio events
 *
 * The HAL has one global callback pair for the whole image; radiant_sched.c
 * owns it and routes each event to the CHANNEL that posted the request.
 *
 * ROUTING MUST BE EXACT: a conservative fan-out (hand every event to every
 * engine, let each filter by op id) stopped being safe once the arming
 * authority moved to the scheduler, which has no HAL op id to report - the
 * engine stores RADIANT_TRANSFER_OP_EXTERNAL and stops filtering, so handing
 * engine B's completion to engine A would make A act on it.
 *
 * Both functions still ignore an event whose op is a real id that isn't
 * theirs (counted in stats.late_events) - the path that catches an event for
 * an operation already retired (after an abort, t->op is 0).
 *
 * Both run in radio interrupt context and may re-arm the radio before
 * returning - the only path that meets a 1.55 ms deadline.
 * ---------------------------------------------------------------------------
 */
void radiant_transfer_on_tx_event(struct radiant_transfer *t,
			      const struct radiant_tx_event *e);
/*
 * Returns true when the engine consumed the event. False only in WAIT_NEXT,
 * for a CRC-valid BROADCAST in the continuation window: the peer abandoned
 * the burst (ops->rx_failed unless LAST was acknowledged), the engine is
 * IDLE again, and the frame is the owner's to handle as an ordinary tracked
 * frame. Every other caller may ignore the value.
 */
bool radiant_transfer_on_rx_event(struct radiant_transfer *t,
			      const struct radiant_rx_event *e);

/* ---------------------------------------------------------------------------
 * Shared between radiant_ack.c and radiant_burst.c
 *
 * Not part of the module's outward API and not to be called from anywhere else.
 * It is declared here rather than in a private header because there are exactly
 * two translation units, one function, and the alternative - a third file whose
 * only job is to let two files see one prototype - costs more than it explains.
 * ---------------------------------------------------------------------------
 */

/*
 * Build one exchange frame and post it to the scheduler.
 *
 * Writes t->tx_body, which is where the backend DMAs from, and sets t->op to
 * RADIANT_TRANSFER_OP_EXTERNAL. Does NOT touch t->state: the caller knows whether
 * it just armed a data packet or an acknowledgement and this function does not
 * guess.
 *
 * POSTING IS NOT COMMITTING. From inside a radio callback - which is where
 * every arm after the first happens, because at a 1.55 ms turnaround it is the
 * only path that works - radiant_sched.c runs its commit on the way out and the
 * frame is armed with no thread wakeup in between. From thread context the
 * caller owes one radiant_sched_tick(); radiant_api.c does that at the end of the
 * radiant_ant_* call that provoked the submit.
 *
 * t_sync_at is taken literally. A caller that means "as soon as possible"
 * resolves that itself before calling, because a backend never silently
 * transmits late - a late frame lands in the next slot and is worse than no
 * frame - and quietly sliding a reply past its 1.55 ms deadline in here would
 * turn a loud RADIANT_RADIO_ETIME into a silent one.
 *
 * Returns RADIANT_TRANSFER_OK, RADIANT_TRANSFER_EINVAL or RADIANT_TRANSFER_EIO.
 */
int radiant_transfer_arm_tx(struct radiant_transfer *t, uint8_t ctrl,
			const uint8_t *payload, uint8_t payload_len,
			radiant_time_t t_sync_at);

/*
 * Arm the saved acknowledgement again at t_sync_at, under
 * RADIANT_TRANSFER_REPLY_ATTEMPTS_MAX and RADIANT_TRANSFER_REPLY_VALID_US, and
 * move to TX_REPLY. The core of radiant_transfer_reply_retransmit() without
 * its IDLE check, so that WAIT_NEXT (radiant_burst.c) can repeat from inside
 * the burst. Returns RADIANT_TRANSFER_OK, ESTATE (nothing saved, limit
 * reached, or stale - the saved reply is then dropped) or EIO.
 */
int radiant_transfer_reply_repeat(struct radiant_transfer *t,
				  radiant_time_t t_sync_at);

/*
 * Inside an inbound burst, after our acknowledgement went out (or should have,
 * at `anchor`): arm the window for the peer's next packet and move to
 * WAIT_NEXT. On failure the burst is ended (ops->rx_failed if unfinished,
 * ops->inbound_ended) and EIO returned, so the caller has nothing to undo.
 * Shared by the TX_REPLY completion (radiant_burst.c) and the fault seam's
 * MUTE (radiant_ack.c, CONFIG_RADIANT_ACK_FAULTS).
 */
int radiant_transfer_follow_reply(struct radiant_transfer *t,
				  radiant_time_t anchor);

/*
 * Change the transmit power of every packet this engine sends from its next
 * arm on: data, burst and acknowledgement packets alike. The owner calls it
 * when the host changes an open channel's power. Without it the engine kept
 * the power it read at init, so a host that set level 0 after open sent its
 * broadcasts at level 0 and its acknowledged data, bursts and acks ~25 dB
 * hotter (sniffed 2026-11-12). Safe against an arm from the radio interrupt;
 * a packet already posted to the scheduler keeps the power it was armed with.
 *
 * Returns RADIANT_TRANSFER_OK or RADIANT_TRANSFER_EINVAL.
 */
int radiant_transfer_set_power(struct radiant_transfer *t,
			       struct radiant_tx_power power);

/* ---------------------------------------------------------------------------
 * Inspection
 * ---------------------------------------------------------------------------
 */
enum radiant_transfer_state radiant_transfer_state(const struct radiant_transfer *t);
uint32_t                radiant_transfer_op(const struct radiant_transfer *t);
bool                    radiant_transfer_is_idle(const struct radiant_transfer *t);
/* Does the engine need its channel's scheduler slot? Not when idle, and not in
 * WAIT_SLOT: the channel's tracked window runs then, and its frames are the
 * owner's. */
bool                    radiant_transfer_busy(const struct radiant_transfer *t);
/* Never NULL for a non-NULL engine. */
const struct radiant_transfer_stats *radiant_transfer_stats(const struct radiant_transfer *t);
/*
 * The 8-byte plaintext payload of the outbound data packet in flight, or NULL
 * unless the engine is in RADIANT_TRANSFER_STATE_TX_DATA. Points into the
 * block the engine holds (or its own acknowledged-data copy), so it is only
 * valid until the next engine call; copy it out. The owner uses it to repeat
 * the last packet sent in the master's next broadcast (Rev 5.1 p.109).
 */
const uint8_t *radiant_transfer_cur_payload(const struct radiant_transfer *t);
/*
 * True when the outbound packet in flight is the first attempt of a
 * slot-opening packet (a master's packet 0) - the only data transmit that
 * occupies the channel's slot. Continuation packets and retries go out
 * thousands of microseconds after the slot, and a master that re-anchored
 * its period on them walked its whole grid by the burst's length: measured
 * 2026-11-11, +6.87 ms after one 3-packet burst, and the Garmin slave
 * tracking it dropped to search.
 */
bool radiant_transfer_cur_is_slot(const struct radiant_transfer *t);
/*
 * True when the outbound packet in flight is the first attempt of packet 0
 * of a MULTI-packet burst whose blocks the engine owns - the transmit the
 * owner reports as EVENT_TRANSFER_TX_START. False for acknowledged data, a
 * one-packet burst (docs/ant-radio-link.md: no TX_START for those), a retry
 * of packet 0, and any later packet, so it holds for exactly one transmit
 * per burst.
 */
bool radiant_transfer_cur_starts_burst(const struct radiant_transfer *t);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_TRANSFER_H_ */
