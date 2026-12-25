/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_crc_repair.h - turn a frame that failed its CRC by one bit into a
 * frame that did not.
 *
 * Provenance: clean-room. Arithmetic is the standard CRC-over-GF(2) linearity
 * property; polynomial and frame geometry come from radiant_frame.h.
 *
 * At the sensitivity knee, essentially every CRC failure is one flipped bit
 * (~1e-4 bit error rate at 1% PER over 136 covered bits puts two-bit failures
 * two orders of magnitude below one-bit ones), so recovering single-bit cases
 * recovers nearly all failures for the cost of a small table - roughly 1-3 dB
 * of effective sensitivity.
 *
 * TRACKED WINDOWS ONLY, not negotiable from the call site. A frame with more
 * than one bit error can land on a valid single-bit syndrome by chance and
 * get "repaired" into something still wrong. Two-bit errors are excluded
 * outright by the polynomial (x^16+x^12+x^5+1 is divisible by x+1, so
 * syndrome parity matches error weight parity - no two-bit error can collide
 * with a one-bit entry). What remains is 3+-bit odd-weight errors. For a
 * standard 10-byte body there are 96 reachable entries (80 body bits + 16 CRC
 * bits; address-bit positions are refused since a flipped address bit wouldn't
 * match the filter). Three wrong bits look like one of them 1 time in 138,
 * counted over every pattern (1 in 220 also passes the control byte and
 * transmission type below). The 1 in 341 this comment used to give is 96 over
 * the 32768 odd-popcount syndromes, which three-bit errors do not hit evenly;
 * it is about right for five bits and more.
 *
 * On a TRACKED window that's acceptable - the hardware already matched a
 * full 5-byte address, so a mis-repair produces one bad payload in an
 * otherwise-cumulative ANT+ stream. On a SEARCH window the same odds would
 * promote noise-triggered 3-byte address matches (19-27 per 15s,
 * radiant_search.c) into fabricated sensors, so RADIANT_FRAME_CFG_SEARCH is
 * refused rather than served.
 *
 * Residual false accepts are undetectable here but not elsewhere: radiant_api.c
 * refutes repaired frames (only) against two structural checks - the control
 * byte (11 of 256 values ever transmitted, already enforced by
 * radiant_frame_decode()) and the transmission type (known from the channel
 * when not a wildcard) - covering 16 of the 80 body bits
 * (api_stats.crc_repair_refuted). The other 64 bits are payload, outside this
 * layer's business; radiant_profile_sanity.c is the third refutation, a
 * separate profile-layer plausibility check (bounded power/heart-rate ranges)
 * applied to repaired frames only - never to clean data, since real athletes
 * do exceed "typical" ranges - counted in api_stats.crc_repair_implausible.
 * The fourth is the payload history at the end of this file: a repaired frame
 * must agree with what the channel's clean frames held still
 * (api_stats.crc_repair_unproven).
 * That's also why crc_repaired is counted apart from a clean receive: the
 * label is what makes the profile-level check safe to apply at all.
 */

#ifndef RADIANT_CRC_REPAIR_H_
#define RADIANT_CRC_REPAIR_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_frame.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * Return codes
 * ---------------------------------------------------------------------------
 */

/* A bit in the body was flipped back. The body has been modified in place and
 * now produces the CRC that was received. */
#define RADIANT_CRC_REPAIR_BODY      0

/* The flipped bit was in the CRC field itself, so the body is untouched.
 * Counted as a repair, not a pass - the same gamble, since three wrong payload
 * bits can look like one bit of the CRC, and the caller must be able to tell
 * the two apart. */
#define RADIANT_CRC_REPAIR_IN_CRC    1

/* No single flipped bit explains the difference. Two or more bits, or a burst.
 * The frame is unrecoverable and must be discarded, exactly as it would have
 * been without this module. */
#define RADIANT_CRC_REPAIR_ENONE   (-1)

/* A null pointer, an over-long body, or RADIANT_FRAME_CFG_SEARCH. */
#define RADIANT_CRC_REPAIR_EINVAL  (-2)

/* The syndrome table was never built, or was built and found to collide.
 * Never transient - this build can't repair anything, ever. */
#define RADIANT_CRC_REPAIR_ESTATE  (-3)

/* The received CRC and the computed one agree - nothing to repair. A
 * CRC_FAIL event producing this means the backend disagrees with
 * radiant_crc16(), a configuration fault distinct from an unrepairable frame. */
#define RADIANT_CRC_REPAIR_EAGREE  (-4)

/* ---------------------------------------------------------------------------
 * The table
 * ---------------------------------------------------------------------------
 */

/*
 * Entries: every bit of the largest body, plus every bit of the CRC. The
 * address is deliberately absent - a matched address never reaches RAM, and
 * a frame with a flipped address bit doesn't match in the first place, so
 * there's no event to repair and nothing to correct.
 */
#define RADIANT_CRC_REPAIR_ENTRIES \
	(((size_t)RADIANT_FRAME_BODY_MAX * 8u) + (RADIANT_FRAME_CRC_BYTES * 8u))

/*
 * Build the syndrome table and check it. Idempotent.
 *
 * Returns true if usable. False means two single-bit errors produced the
 * same syndrome (a "repair" would be a coin toss, so this module refuses to
 * do any) - shouldn't happen for CRC-16/CCITT over a frame this short, so a
 * false here means the polynomial or geometry changed. Checked, not assumed.
 */
bool radiant_crc_repair_init(void);

/* Whether radiant_crc_repair() can do anything at all in this build. */
bool radiant_crc_repair_ready(void);

/*
 * Attempt one single-bit correction.
 *
 * `addr`/`body` are the frame as struct radiant_frame_wire holds it (address
 * regenerated, since hardware never hands it over; body as DMA'd). `crc_rx`
 * is the CRC as received (radiant_rx_event.crc_rx) - not recomputed here,
 * which would make the syndrome identically zero.
 *
 * Body modified in place only on RADIANT_CRC_REPAIR_BODY.
 * `cfg` must be RADIANT_FRAME_CFG_TRACKING - see the header comment.
 */
int radiant_crc_repair(enum radiant_frame_cfg cfg, const uint8_t *addr,
		       uint8_t addr_len, uint8_t *body, uint8_t body_len,
		       uint32_t crc_rx);

/* ---------------------------------------------------------------------------
 * The payload history: does a repaired payload agree with the clean ones?
 * ---------------------------------------------------------------------------
 *
 * A wrong repair leaves four wrong bits, usually over three bytes in a row
 * (archive/benchmarks/2026-12-25-phy62xx-crc-repair). Most payloads have bytes
 * that do not change from one message to the next, so a wrong repair usually
 * changes one of those. No profile is known here; the only thing assumed is
 * that byte 0 is a page number, whose top bit some profiles toggle.
 *
 * What is kept, from CLEAN frames only: for each of the last few pages of a
 * channel, the last payload and how many of that page's frames in a row each
 * byte has held its value. Byte 0 is compared without its top bit.
 *
 * A repaired payload is accepted if
 *   - it is the last clean payload of its page over again, or
 *   - every byte that has held its value RADIANT_CRC_REPAIR_STILL_FRAMES times
 *     still does, and there are at least RADIANT_CRC_REPAIR_STILL_BYTES of
 *     them (byte 0 is one).
 * The whole payload is compared, not only the byte the repair changed: the
 * other three wrong bits are elsewhere. So a repaired bit in the CRC or the
 * control byte is checked the same way.
 *
 * So nothing is repaired on a page not heard yet, nor, once its data moves on,
 * in a payload with too little to compare: a page heard only a few times,
 * encrypted or random data, or one with no page number in byte 0 (combined
 * speed and cadence, 0x79). Refusing is the safe direction: the frame is lost,
 * as it is without repair.
 *
 * What the settings below keep and refuse, on recorded rides:
 * archive/benchmarks/2026-12-25-dongle-crc-repair-check.
 *
 * One table serves every channel, because few channels track at once and each
 * uses few pages: the least recently heard page gives way, and a channel takes
 * at most RADIANT_CRC_REPAIR_CHAN_PAGES, so one whose byte 0 is random cannot
 * push out the others. A page pushed out is a page not heard yet.
 *
 * The caller serialises the calls (radiant_ant.c: the radio callback, and its
 * event critical section when a channel opens, acquires or closes).
 */
#ifndef RADIANT_CRC_REPAIR_STILL_FRAMES
#define RADIANT_CRC_REPAIR_STILL_FRAMES 8u /* at most 15 */
#endif
#ifndef RADIANT_CRC_REPAIR_STILL_BYTES
#define RADIANT_CRC_REPAIR_STILL_BYTES  3u
#endif
#ifndef RADIANT_CRC_REPAIR_CHAN_PAGES
#define RADIANT_CRC_REPAIR_CHAN_PAGES   6u
#endif
#ifndef RADIANT_CRC_REPAIR_PAGES
#define RADIANT_CRC_REPAIR_PAGES        32u
#endif

#define RADIANT_CRC_REPAIR_PAYLOAD_LEN 8u

struct radiant_crc_repair_page {
	uint8_t  last[RADIANT_CRC_REPAIR_PAYLOAD_LEN];
	uint32_t held;    /* a nibble a byte: frames in a row with this value */
	uint16_t heard;   /* the table's clock when this page was last heard */
	uint8_t  owner;   /* channel + 1; 0: free */
};

struct radiant_crc_repair_history {
	struct radiant_crc_repair_page page[RADIANT_CRC_REPAIR_PAGES];
	uint16_t clock;
};

/* Learn from one CLEAN payload of `channel`. Never call it with a repaired one.
 * Any length but 8 is ignored. */
void radiant_crc_repair_note(struct radiant_crc_repair_history *h, uint8_t channel,
			     const uint8_t *payload, uint8_t len);

/* Whether a repaired payload may be accepted, by the rule above. */
bool radiant_crc_repair_agrees(const struct radiant_crc_repair_history *h,
			       uint8_t channel, const uint8_t *payload, uint8_t len);

/* Forget `channel`: closed, another sensor, or the same one after a loss. */
void radiant_crc_repair_forget(struct radiant_crc_repair_history *h, uint8_t channel);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_CRC_REPAIR_H_ */
