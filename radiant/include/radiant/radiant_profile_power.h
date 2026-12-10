/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_power.h - ANT+ Bicycle Power, device type 0x0B.
 *
 * Provenance: docs/device-profiles.md, "Bicycle Power, device type 0x0B" - byte
 * tables for pages 0x10 Standard Power Only, 0x11 Wheel Torque, 0x12 Crank
 * Torque and 0x20 Crank Torque Frequency, and the two power formulae. This
 * project's own clean-room derivation; byte-for-byte reference is
 * tools/ant_pages.py's encode_power_std(), encode_power_torque() and
 * encode_power_torque_freq(), checked against this file by
 * tools/test_compat_capture.py. Permitted under docs/decisions.md#adr-0002 (fact 5 of
 * 0008). No sdk-ant source was consulted and nothing here derives from libant.a.
 *
 * No cryptography here and no call to radiant_sec, same boundary as
 * radiant_profile_hr.c: everything a legacy receiver sees is built here; RadiANT's
 * additions are built in radiant_profile_compat.c and arrive through radiant_profile_sched.c's
 * client seam.
 *
 * Three traps, all in the tables above:
 *   - PAGE 0x20 IS BIG-ENDIAN; every other multi-byte field in this repo is
 *     little-endian.
 *   - PAGES 0x11 AND 0x12 ARE INDEPENDENT ACCUMULATOR SERIES sharing a
 *     channel, so this module keeps one struct per series, not per node.
 *   - EVERY ACCUMULATOR IS MEANT TO WRAP.
 *
 * ---------------------------------------------------------------------------
 * The page 0x10 DECODER (added later than the encoders above)
 * ---------------------------------------------------------------------------
 */

#ifndef RADIANT_PROFILE_POWER_H_
#define RADIANT_PROFILE_POWER_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_compat.h>
#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_sched.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_PROFILE_POWER_DEVICE_TYPE 0x0Bu

/* The permitted channel period, in counts of 1/32768 s: 8182, ~4.005 Hz. The
 * only rate; no reduced-rate variant is registered because none is verified. */
#define RADIANT_PROFILE_POWER_PERIOD 8182u

#define RADIANT_PROFILE_POWER_PAGE_STANDARD     0x10u
#define RADIANT_PROFILE_POWER_PAGE_WHEEL_TORQUE 0x11u
#define RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE 0x12u
#define RADIANT_PROFILE_POWER_PAGE_TORQUE_FREQ  0x20u

/* Up to four data pages in the rotation - every page this profile defines. */
#define RADIANT_PROFILE_POWER_MAX_PAGES 4u

/*
 * Page 0x01, calibration (docs/device-profiles.md section 3.1, "Page 0x01 -
 * Calibration"; Rev 5.1 section 14). A display sends a request as
 * acknowledged data; the sensor answers in broadcast data only, with a
 * general calibration response: byte [1] 0xAC success or 0xAF failure, byte
 * [2] the auto zero status, bytes [3..5] 0xFF, bytes [6..7] a signed LE
 * value whose meaning is the manufacturer's.
 */
#define RADIANT_PROFILE_POWER_PAGE_CALIBRATION   0x01u
#define RADIANT_PROFILE_POWER_CAL_MANUAL_ZERO    0xAAu /* request: manual zero */
#define RADIANT_PROFILE_POWER_CAL_AUTO_ZERO_CFG  0xABu /* request: auto zero on/off */
#define RADIANT_PROFILE_POWER_CAL_SUCCESS        0xACu /* response */
#define RADIANT_PROFILE_POWER_CAL_FAILED         0xAFu /* response */
#define RADIANT_PROFILE_POWER_AUTO_ZERO_OFF      0x00u
#define RADIANT_PROFILE_POWER_AUTO_ZERO_ON       0x01u
#define RADIANT_PROFILE_POWER_AUTO_ZERO_NONE     0xFFu /* not supported */

/*
 * How the master broadcasts one response (this module's choice; the profile
 * sets no count). Each response is sent RADIANT_PROFILE_POWER_CAL_REPEATS
 * times, at least RADIANT_PROFILE_POWER_CAL_SPACING slots apart, each copy in
 * a data slot that is not beside the 80/81 pair (m = 117, 118, 0, 1) and not
 * within three slots of a page 82: so a window of four slots never holds two
 * copies, nor a copy and pages 80 or 81 or 82 together, and page 0x10 stays
 * at least twice in every four (Table 7-2's power-only rate) whatever else
 * that window carries. Two copies, because one lost broadcast would otherwise
 * cost the rider a repeated calibration; the second lands at most 1.25 s
 * after the first.
 */
#define RADIANT_PROFILE_POWER_CAL_REPEATS 2u
#define RADIANT_PROFILE_POWER_CAL_SPACING 4u

/* The quiet slots, where neither a calibration copy nor a provenance client
 * page goes (12.3.12 C2): m = 117 and 118 before the 80/81 pair, m = 0 and 1
 * after it, and within this many slots of a page 82. */
#define RADIANT_PROFILE_POWER_PAIR_GUARD 2u
#define RADIANT_PROFILE_POWER_82_GUARD   3u

/*
 * Page 0x10's two optional-field sentinels and byte 2's bit split (Table 8-1,
 * sections 8.2.1 and 8.3). Both sentinels are 0xFF, which is also
 * RADIANT_PROFILE_COMMON_INVALID_U8 - spelled out here anyway, because "the pedal
 * power byte is invalid" and "the cadence byte is invalid" are two independent
 * facts and a reader should not have to infer that they share a value.
 *
 * ZERO IS NOT A SENTINEL FOR EITHER. 0 rpm is a real reading (rider stopped)
 * and 0 % is a real pedal balance; radiant_profile_power_init() sets both to 0xFF for
 * this reason and a decoder must apply the same rule in reverse.
 */
#define RADIANT_PROFILE_POWER_INVALID_PEDAL_POWER 0xFFu
#define RADIANT_PROFILE_POWER_INVALID_CADENCE     0xFFu
#define RADIANT_PROFILE_POWER_PEDAL_RIGHT_BIT     0x80u /* section 8.2.1, bit 7 */
#define RADIANT_PROFILE_POWER_PEDAL_PERCENT_MASK  0x7Fu /* section 8.2.2, bits 0-6 */

/* The torque series, one per page. `ticks` counts wheel or crank ticks; the
 * other three are the accumulators the two power formulae difference. */
struct radiant_profile_power_torque {
	uint8_t  event_count;
	uint8_t  ticks;
	uint16_t acc_period; /* 1/2048 s */
	uint16_t acc_torque; /* 1/32 N.m */
};

struct radiant_profile_power_cfg {
	struct radiant_profile_common_id id;

	/* The data pages this node emits, in rotation order. */
	uint8_t pages[RADIANT_PROFILE_POWER_MAX_PAGES];
	uint8_t n_pages;

	/* Page 0x20's slope, 1/10 N.m/Hz. Ignored unless that page is in the
	 * rotation. */
	uint16_t slope_tenth_nm_hz;

	uint16_t common_82_every;
	struct radiant_profile_common_battery battery;
};

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

/* ---------------------------------------------------------------------------
 * The capped client seam (radiant_profile_power_set_ext())
 * ---------------------------------------------------------------------------
 *
 * The client seam this channel offers to provenance (the design's Bicycle
 * Power glue), and the rules it enforces: docs/radiant-provenance-spec.md 12.3.12,
 * C1 to C5, and ADR 0026's decision gate. Enforced here, never trusted to the
 * client: the client is not even asked about a slot the rules do not permit.
 *
 * A slot is one channel period, counted by calls to radiant_profile_power_next()
 * (one per transmitted broadcast); m = 0..120 is the engine's cycle, page 80
 * at m = 119 and page 81 at m = 120.
 *
 *   C1  A client page in slot s means none in s+1, s+2 and s+3: at most one
 *       in any four consecutive slots, never two back to back. A SLIDING
 *       rule, not blocks of four, which would let two sit two slots apart.
 *   C2  A client page never leaves a window of four slots with fewer than
 *       two page 0x10 where the provenance-off device has two: no client
 *       page at m = 117, 118, 0 or 1 (beside pages 80 and 81), nor within
 *       three slots before or after a page 82.
 *   C3  Every other page keeps its provenance-off slot: pages 80 and 81 at
 *       m = 119 and 120 (the engine never offers them), page 82 on the same
 *       schedule (its count advances over client slots too), calibration
 *       responses (C4). A client page only ever replaces a page 0x10.
 *   C4  No client page during a calibration exchange: from the request
 *       until three slots after the last response page, and at most 2 s
 *       after the request; a request within 10 s of the previous
 *       exchange's start opens none (radiant_profile_power_set_cal_pending()).
 *       The response is this master's own page 0x01, produced through
 *       radiant_profile_power_next(), and radiant_profile_power_cal_request()
 *       and the last response copy bracket the exchange themselves. The slot
 *       a copy is due in is never offered to the client, inside an exchange
 *       or outside one, so every copy lands in its provenance-off slot
 *       (test_profile_power.c asserts it against the same run with no
 *       client): provenance adds zero slots of delay to a response
 *       (12.3.12 proof 5).
 *   C5  A slot the client declines, or may not have, carries what it
 *       carries with provenance off.
 *
 * What follows, with the only rotation the seam accepts (page 0x10 alone; a
 * torque rotation is refused at radiant_profile_power_set_ext(), 12.3.12): no
 * run of three slots without page 0x10 that the provenance-off device does
 * not have, so the worst gap is that device's own: three slots, the 80/81
 * pair, 3 x 8182 / 32768 s = 0.749 s, under the decision gate's 1.00 s
 * ceiling - or four (0.999 s) when page 82 lands beside the pair, which
 * master's page 82 placement already does with provenance off (12.3.12's
 * known issue; C3 keeps it). At most 29 client pages a cycle
 * (m = 2, 6, ..., 114), fewer with page 82; page 0x10 at >= 2.979 Hz over a
 * cycle without page 82, >= 2.913 Hz with it once every 61 messages.
 *
 * These are decisions, not tunables: no Kconfig.
 *
 * THREADING. radiant_profile_power_next(), _tx_result(), _set_ext(),
 * _set_compat(), _set_cal_pending(), _cal_request(), _cal_respond(),
 * radiant_profile_power_event() and _init() are called from one serialised
 * context, or all under one caller lock. The in_next flag guards
 * re-entry from a client callback only; it is not a lock.
 *
 * ORDERING. _tx_result() reports the slot handed out by the most recent
 * _next(), before the following _next(). The reporting is load-bearing for
 * the cap ON THE AIR: the radio repeats its last page in a slot with no new
 * write or a refused one, and only a reported refusal lets the cap count a
 * repeated client page against C1.
 *
 * LIFECYCLE. _init() only with the channel closed and no client installed
 * (it cannot check: it is called on uninitialised memory). Compat and
 * provenance are excluded only through _set_compat() and _set_ext(), and
 * there is no runtime switch between them: once either has been installed,
 * the other is refused until the next _init().
 */

/* C1: slots from one client page to the earliest next one. */
#define RADIANT_PROFILE_POWER_EXT_SPACING 4u

/* C2: no client page this close to the 80/81 pair - m = 117 and 118 before
 * it, m = 0 and 1 after it. */
#define RADIANT_PROFILE_POWER_EXT_PAIR_GUARD RADIANT_PROFILE_POWER_PAIR_GUARD

/* C2: no client page within this many slots of a page 82. */
#define RADIANT_PROFILE_POWER_EXT_82_GUARD RADIANT_PROFILE_POWER_82_GUARD

/* C4: slots after a calibration response in which no client page goes out. */
#define RADIANT_PROFILE_POWER_EXT_CAL_HOLD 3u

/* C4: an exchange ends at most 2 s after its request: 8 slots (1.998 s),
 * the most whole channel periods inside 2 s. */
#define RADIANT_PROFILE_POWER_EXT_CAL_MAX_SLOTS \
	((2u * 32768u) / RADIANT_PROFILE_POWER_PERIOD)

/* C4: a request less than 10 s after the previous exchange's start opens
 * none: 41 slots (10.24 s) is the first count of whole periods not inside
 * 10 s. */
#define RADIANT_PROFILE_POWER_EXT_CAL_REOPEN_SLOTS \
	((10u * 32768u + RADIANT_PROFILE_POWER_PERIOD - 1u) / RADIANT_PROFILE_POWER_PERIOD)

/* The worst slot gap between pages 0x10 with every permitted slot claimed,
 * the same as with no client; times RADIANT_PROFILE_POWER_PERIOD it is under
 * the 1.00 s ceiling. */
#define RADIANT_PROFILE_POWER_EXT_MAX_GAP_STD 3u

/* At most this many client pages in one 121-message cycle. */
#define RADIANT_PROFILE_POWER_EXT_MAX_PER_CYCLE 29u

/* A client page's byte [0] must lie in the manufacturer-specific range of a
 * non-toggle device type (docs/device-profiles.md section 3.5). A claim
 * outside it is refused: the seam never puts on the air a page a legacy
 * receiver would read as power, as a common page or as a compat page
 * (0x70-0x72). */
#define RADIANT_PROFILE_POWER_EXT_PAGE_FIRST 0xE0u

/*
 * The client.
 *
 * claim(): asked only on a slot C1, C2 and C4 permit, and only on a slot the
 * engine offers a client at all (never page 80 or 81). Return true and fill
 * body[8] to claim it; false gives the slot back to the rotation at no cost.
 * `m` is the engine's message index within the 121-message cycle. Runs inside
 * radiant_profile_power_next(), so it must not call back into this module:
 * a nested radiant_profile_power_next() returns RADIANT_PROFILE_SLOT_IDLE and
 * a nested set_ext()/set_compat() returns -EBUSY.
 *
 * sent(): called EXACTLY ONCE for every claim() that returned true, with
 * `transmitted` saying whether the page went to the radio:
 *   - false at once, from inside radiant_profile_power_next(), when the seam
 *     refused the body (byte [0] below RADIANT_PROFILE_POWER_EXT_PAGE_FIRST):
 *     the rotation had the slot;
 *   - otherwise from radiant_profile_power_tx_result(), with the caller's
 *     verdict;
 *   - or, if the caller reported nothing, from the next
 *     radiant_profile_power_next(), with true. An unreported slot counts as
 *     transmitted because its bytes may be on the air; counting it as
 *     refused would let a caller that never reports defeat the cap.
 * A refused transmit costs the client nothing: the claim is not counted
 * against the cap, so the client may claim again in the very next slot.
 *
 * Both callbacks are required. A client cannot learn of a refusal any other
 * way, and one that could not would either resend blindly or wait for a page
 * that never went out.
 */
struct radiant_profile_power_ext {
	bool (*claim)(uint32_t m, uint8_t *body, void *user);
	void (*sent)(bool transmitted, void *user);
	void *user;
};

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

struct radiant_profile_power {
	struct radiant_profile_power_cfg cfg;
	struct radiant_profile_sched     sched;

	/* NULL is a plain ANT+ power meter, and that is the default. */
	struct radiant_profile_compat *compat;

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/*
	 * The capped client seam. Mutually exclusive with `compat` (the
	 * engine has one client seam). The cap state survives removing and
	 * reinstalling a client, so swapping clients cannot reset the spacing.
	 */
	struct radiant_profile_power_ext ext;
	bool    have_ext;
	bool    ext_used;     /* a capped client was installed since init */
	bool    compat_used;  /* a compat layer was installed since init */
	bool    ext_offer;    /* inside next(): the cap permits this slot */
	bool    ext_claimed;  /* inside next(): the client took this slot */
	bool    ext_rejected; /* inside next(): the seam refused its body */
	bool    in_next;      /* inside next(): the re-entry guard */
	/* The slot handed out by the last next(), until its result is in. */
	bool    slot_open;
	bool    slot_ext;     /* ... it carried a client page */
	bool    slot_notify;  /* ... and that client is still installed */
	/* The radio's broadcast buffer holds a client page: the last accepted
	 * write was one. A refused write leaves the buffer as it was, so the
	 * slot carries that page again, and the cap counts it again. */
	bool    ext_on_air;
	/* Settled slots since the last one with a client page on the air,
	 * saturating; UINT8_MAX is "never". */
	uint8_t ext_age;
	/* C4: an exchange is open, its response is still pending, the slots
	 * still held after the last response page, the slots since the
	 * request, and the slots since the last exchange started (saturating;
	 * UINT16_MAX is "never"). */
	bool     cal_active;
	bool     cal_pending;
	uint8_t  cal_hold;
	uint8_t  cal_slots;
	uint16_t cal_since_start;
#endif
	/* C2, and the calibration response's placement: slots since the last
	 * page 82, saturating. */
	uint8_t p82_age;

	/* Page 0x01: a request is being serviced (no result yet, or its
	 * response copies not all out), the result is in, copies still to
	 * send, settled slots since the last copy (saturating), and the
	 * response's body. */
	bool    cal_busy;
	bool    cal_ready;
	uint8_t cal_left;
	uint8_t cal_gap;
	bool    cal_offer;   /* inside next(): a copy may go in this slot */
	bool    cal_sent;    /* inside next(): one did */
	uint8_t cal_body[8];

	/* Page 0x10. */
	uint8_t  event_count;
	uint16_t acc_power;
	uint16_t inst_power;
	uint8_t  cadence;      /* RADIANT_PROFILE_COMMON_INVALID_U8 when not reported */
	uint8_t  pedal_power;  /* RADIANT_PROFILE_COMMON_INVALID_U8 when not reported */

	/* Pages 0x11 and 0x12, kept apart on purpose. */
	struct radiant_profile_power_torque wheel;
	struct radiant_profile_power_torque crank;

	/* Page 0x20. */
	uint8_t  freq_event_count;
	uint16_t time_stamp;   /* 1/2000 s */
	uint16_t torque_ticks;
};

/* ---------------------------------------------------------------------------
 * The page encoders. Pure, public, and each writes eight bytes.
 * ---------------------------------------------------------------------------
 */

int radiant_profile_power_encode_std(uint8_t event_count, uint8_t pedal_power,
			     uint8_t cadence, uint16_t acc_power,
			     uint16_t inst_power, uint8_t *out);

int radiant_profile_power_encode_torque(uint8_t page,
				const struct radiant_profile_power_torque *t,
				uint8_t cadence, uint8_t *out);

int radiant_profile_power_encode_torque_freq(uint8_t event_count,
				     uint16_t slope_tenth_nm_hz,
				     uint16_t time_stamp, uint16_t torque_ticks,
				     uint8_t *out);

/* ---------------------------------------------------------------------------
 * The page 0x10 decoder. Pure: no state, no radiant header, out-param only.
 * ---------------------------------------------------------------------------
 */

/*
 * One decoded page 0x10 (Rev 5.1 Table 8-1), every value still in its wire
 * scale. The two power fields are 1-watt resolution already, so there is no
 * conversion to get wrong; the two optional bytes carry an explicit valid flag
 * rather than a magic value, so a caller cannot forget which sentinel this
 * page uses.
 */
struct radiant_profile_power_std {
	uint8_t  event_count;   /* byte 1, rolls at 256 (Table 8-1) */
	uint16_t acc_power_w;   /* bytes 4-5 LE, running sum of watts, rolls at 65536 */
	uint16_t inst_power_w;  /* bytes 6-7 LE, watts */

	uint8_t  cadence_rpm;   /* byte 3; meaningless unless cadence_valid */
	bool     cadence_valid; /* byte 3 != 0xFF (section 8.3) */

	/* Byte 2, both as read and split. `pedal_percent` is the RIGHT pedal's
	 * share when pedal_right_known, and an undifferentiated single-pedal
	 * share when not (section 8.2.1) - the bit does not merely label the
	 * number, it changes what the number means. */
	uint8_t  pedal_percent;
	bool     pedal_right_known;
	bool     pedal_valid;   /* byte 2 != 0xFF */
};

/*
 * Decodes an 8-byte page 0x10 body into *out. Returns 0, or -EINVAL for a NULL
 * argument or a byte [0] that is not RADIANT_PROFILE_POWER_PAGE_STANDARD.
 *
 * *out is fully written on success (no field is left at whatever the caller
 * had there), so a caller may reuse one struct across a stream without
 * clearing it between messages.
 */
int radiant_profile_power_decode_std(const uint8_t *body, struct radiant_profile_power_std *out);

/* ---------------------------------------------------------------------------
 * The master
 * ---------------------------------------------------------------------------
 */

int radiant_profile_power_init(struct radiant_profile_power *pw,
		       const struct radiant_profile_power_cfg *cfg);

/*
 * Turn the RadiANT compat layer on. NULL turns it off (the default). Device
 * type 0x0B has no page-change toggle, so this installs none.
 *
 * -EBUSY when a compat layer is already installed: the engine has one client
 * seam, and nothing is replaced silently; remove the first with NULL. With
 * CONFIG_RADIANT_SEC_PROVENANCE, also -EBUSY once a capped client
 * (radiant_profile_power_set_ext()) has been installed since init: in v1
 * provenance and compat on one channel are mutually exclusive (the design's
 * "Code structure" table), with no runtime switch. NULL removes only a compat
 * layer, never a capped client. A compat layer the attach refuses (not armed:
 * -ENOTSUP) is not installed.
 */
int radiant_profile_power_set_compat(struct radiant_profile_power *pw,
			     struct radiant_profile_compat *compat);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

/*
 * Install the capped client (struct radiant_profile_power_ext); NULL removes
 * it. The provenance glue's entry point.
 *
 * -EINVAL without both callbacks; -EBUSY when a client or a compat layer is
 * installed, or a compat layer has been since init (the init-time rejection
 * of provenance and compat together), or when called from inside a claim()
 * or sent(); -ENOTSUP when the rotation
 * is not page 0x10 alone (12.3.12: no derivation covers a torque rotation). A
 * claim granted to a removed client still counts against the cap, but its
 * sent() is not called.
 */
int radiant_profile_power_set_ext(struct radiant_profile_power *pw,
				  const struct radiant_profile_power_ext *ext);

/*
 * The caller's verdict on the slot the last radiant_profile_power_next()
 * handed out: true when the radio took the body (radiant_ant_broadcast_message_tx()
 * returned success), false when it refused it.
 *
 * Call it once per non-idle slot when a capped client is installed. With none
 * it changes nothing the module transmits. A second call for the same slot,
 * or a call after an idle slot, does nothing.
 *
 * Report it after the most recent radiant_profile_power_next() and before the
 * following one.
 *
 * THE CALLER'S TWO OBLIGATIONS, load-bearing for the cap on the air (without
 * them it holds only for the pages the seam hands out): call
 * radiant_profile_power_next() once per transmit slot (a slot with no new
 * write repeats the radio's last page, which may be a client page), and
 * report every refusal here (the cap then counts the repeat of a client page
 * left in the buffer, as 12.3.12 requires).
 */
void radiant_profile_power_tx_result(struct radiant_profile_power *pw, bool transmitted);

/*
 * C4, the calibration exchange. True when a calibration request arrives: an
 * exchange opens and no client page goes out, so the response takes the slot
 * it would take with no client. False after each response page has been
 * handed out: the client stays held RADIANT_PROFILE_POWER_EXT_CAL_HOLD more
 * slots. The exchange ends then, or RADIANT_PROFILE_POWER_EXT_CAL_MAX_SLOTS
 * (2 s) after the request, whichever is first. A request within
 * RADIANT_PROFILE_POWER_EXT_CAL_REOPEN_SLOTS (10 s) of the last exchange's
 * start opens none, so unauthenticated requests deny provenance at most 2 s
 * in every 10 s. Time is counted in slots (calls to next()).
 *
 * The master's own calibration response (radiant_profile_power_cal_request()
 * and _cal_respond()) calls this itself: true at the request, false once
 * its last copy has been handed out, so the exchange covers every copy
 * within the 2 s bound. A caller with no page 0x01 of its own never needs it.
 */
void radiant_profile_power_set_cal_pending(struct radiant_profile_power *pw, bool pending);

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

/*
 * One measurement update, for page 0x10: COPIES the update event count, the
 * accumulated power and the instantaneous power from the device's one energy
 * accumulator (radiant_profile_energy.h), so this channel and every other
 * profile fed from the same accumulator carry the same legacy pair and
 * nothing here accumulates a second time. Call it after each
 * radiant_profile_energy_update() the device makes. `cadence` is rpm, or
 * RADIANT_PROFILE_POWER_INVALID_CADENCE.
 */
void radiant_profile_power_event(struct radiant_profile_power *pw,
				 const struct radiant_profile_energy *e, uint8_t cadence);

/*
 * The general calibration response, page 0x01 (Table 14-5 in
 * docs/device-profiles.md section 3.1). Pure.
 */
int radiant_profile_power_encode_cal_response(bool success, uint8_t auto_zero,
					      int16_t data, uint8_t *out);

/*
 * A page 0x01 request, as received in acknowledged data. Returns its
 * calibration id (byte [1]) and, for an auto zero configuration request, the
 * requested state (byte [2]); -EINVAL for NULL or a body that is not page
 * 0x01. Pure: the caller decides which ids it services.
 */
int radiant_profile_power_decode_cal_request(const uint8_t *body, uint8_t *cal_id,
					     uint8_t *auto_zero);

/*
 * A calibration request arrived (the display repeats it until it is
 * acknowledged, so the same request can arrive more than once). Returns 0
 * when it starts a calibration: the caller performs it and reports the result
 * with radiant_profile_power_cal_respond(). Returns -EALREADY while a
 * calibration is still being serviced (no result yet, or its response copies
 * not all out): a repeat, to be ignored. With CONFIG_RADIANT_SEC_PROVENANCE
 * it also opens the calibration exchange (C4), whatever it returns.
 */
int radiant_profile_power_cal_request(struct radiant_profile_power *pw);

/*
 * The calibration's result: the response (`success` picks 0xAC or 0xAF) goes
 * out RADIANT_PROFILE_POWER_CAL_REPEATS times through
 * radiant_profile_power_next(), each copy replacing one data page in the
 * first slot its placement rule allows. -EINVAL for NULL; -EALREADY when no
 * calibration is being serviced or its result is already in.
 */
int radiant_profile_power_cal_respond(struct radiant_profile_power *pw, bool success,
				      uint8_t auto_zero, int16_t data);

/* One revolution, for page 0x11 or 0x12. `crank` picks the series. */
void radiant_profile_power_torque_event(struct radiant_profile_power *pw, bool crank,
				uint16_t period_2048, uint16_t torque_32nm);

/* One event for page 0x20, in that page's own units. */
void radiant_profile_power_freq_event(struct radiant_profile_power *pw, uint16_t d_time_2000,
			      uint16_t d_ticks);

void radiant_profile_power_set_pedal_balance(struct radiant_profile_power *pw, uint8_t percent);

/*
 * The next slot's eight bytes. One call per transmit slot. With a capped
 * client installed, follow each non-idle slot with
 * radiant_profile_power_tx_result(); with no client installed, or without
 * CONFIG_RADIANT_SEC_PROVENANCE, the bytes are exactly those of the engine
 * alone (test_profile_power.c asserts them in both builds).
 */
enum radiant_profile_slot_kind radiant_profile_power_next(struct radiant_profile_power *pw,
					  uint64_t now_us, uint8_t *body);

/*
 * Page 82 from now on carries `b` (copied). The runtime path for a battery
 * that changes: radiant_battery_ant82() fills `b` from <radiant/radiant_battery.h>.
 * cfg.battery is only the value at init. Call from the context that drives
 * radiant_profile_power_next(). Page 82 is on the air only when the master has it
 * in its schedule (common_82_every, or the profile's own rotation).
 */
void radiant_profile_power_set_battery(struct radiant_profile_power *pw,
				  const struct radiant_profile_common_battery *b);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_POWER_H_ */
