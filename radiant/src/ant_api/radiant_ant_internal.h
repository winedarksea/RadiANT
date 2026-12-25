/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ant_internal.h (was radiant/include/radiant/radiant_api.h) -
 * what radiant_ant.c presents to the rest of the image, now that it is
 * the application's own adapter rather than a module header. See
 * src/Kconfig.ant_api's CONFIG_RADIANT_ANT_API for why it moved.
 *
 * Provenance: clean-room, from <radiant/radiant_ant.h>, docs/sdk-ant-contract.md and
 * the six radiant module headers it composes.
 * See docs/decisions.md#adr-0002.
 *
 * radiant_ant.c's real interface is <radiant/radiant_ant.h> (the radiant_ant_* entry
 * points), plus a few symbols the core modules leave undefined on purpose so
 * a build that forgets one fails at link time: radiant_channel_event_out()
 * (adapts to radiant_event_post_channel_event()), radiant_event_crit_enter/exit()
 * (irq_lock(), since the producer is a radio ISR and a mutex would be wrong),
 * radiant_event_wakeup() (semaphore give, O(1), ISR-safe), and
 * radiant_on_message() (the one-line forward onto radiant_ant_on_message()). None
 * belong in a public header; what's left here is the event thread's identity
 * and the integration counters.
 *
 * Hard rule: radiant_event_drain() is THREAD CONTEXT ONLY and must never run
 * inside an radiant_ant_* call the bridge made (docs/sdk-ant-contract.md forbids
 * re-entering radiant_ant_on_message()). radiant_ant.c owns a thread that
 * takes the semaphore, drains, and runs housekeeping.
 */

#ifndef RADIANT_ANT_INTERNAL_H_
#define RADIANT_ANT_INTERNAL_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * How often the event thread wakes, with nothing posted, while it has
 * recovery work only a pass can do.
 *
 * radiant_sched.c arms for absolute instants only, so a request that lost an
 * arm race (RADIANT_RADIO_EBUSY/ESTATE) has nothing scheduled to retry it;
 * radiant_sched_tick() is the recovery path, driven from here (channel and
 * search ticks ride along on the same wake). 50 ms is well inside the
 * shortest schedulable period (8.3 ms floor, 249.7 ms real ANT+ slot), so a
 * stalled request waits at most one of these. Recovery interval, not a
 * scheduling tick.
 *
 * Only while it is needed (battery plan, Stream A): a channel searching or
 * closing, a request the scheduler holds unarmed (radiant_sched_recheck_at()),
 * or a post the pump owes and could not make. Otherwise the thread sleeps to
 * the next deadline, or CONFIG_RADIANT_API_IDLE_WAKE_MS with none: a tracked
 * channel's windows and slots are re-posted from the completion chain, and
 * every completion wakes the thread. See api_wait_locked() in radiant_ant.c.
 */
#define RADIANT_API_HOUSEKEEP_MS 50u

/*
 * How long a transfer may sit non-idle with nothing armed, or an inbound
 * transfer go without a packet, before housekeeping terminates it: "the peer
 * or the radio stopped, and no completion is coming".
 *
 * Real recovery, not hardening: a transfer wedged in TX_REPLY with no op
 * armed had no route back to IDLE (api_feed_xfer_terminal() is reachable only
 * from api_sched_done(), which needs an armed op) and silently killed the
 * channel for the process lifetime. This is what bounds that to 500 ms.
 *
 * 500 ms is two channel periods: longer than any op this stack arms or any
 * gap in one inbound burst (~3.1 ms measured), short enough to recover within
 * a screen refresh. WAIT_BLOCK is deliberately not watched - it waits on the
 * host's own longer timeout, and terminating it here would break the B1-B5
 * buffer-ownership contract.
 */
#define RADIANT_API_XFER_WATCHDOG_MS 500u

/*
 * How many of the master's slots a slave's queued acknowledged command waits
 * for an opener (a received master frame) before it fails with no-opener. The
 * budget is max(RADIANT_API_XFER_WATCHDOG_MS, this many channel periods).
 *
 * Three, measured from a Zwift capture against a trainer losing ~53% of its
 * packets (captures/zwift-20261103-174817.pcap): at two (500 ms at FE-C's
 * 8192 counts) 38 of 146 grade commands (26%) expired unsent, which is 0.53^2.
 * Three slots expects ~15%. Zwift streams an absolute grade every ~1.01 s and
 * never retries, so an expired command costs ~1 s of resistance lag, not a
 * wrong state - and a fourth slot (1000 ms) would land on top of the next
 * command, so three (750 ms < 1010 ms) is the ceiling.
 */
#define RADIANT_API_ACK_OPENER_PERIODS 3u

/* Counters. Each distinguishes two outcomes that look the same from outside. */
struct radiant_api_stats {
	uint32_t drains;          /* radiant_event_drain() calls that delivered */
	uint32_t delivered;       /* messages handed to radiant_ant_on_message() */
	uint32_t housekeeps;      /* event-thread passes (one per wake) */
	uint32_t pumps;           /* scheduling passes posted from thread ctx */
	uint32_t rx_posted;       /* received data messages queued for the host */
	uint32_t rx_dropped;      /* received frames the event queue refused */
	/*
	 * THE RECEIVE PATH, STAGE BY STAGE. A dongle receiving acknowledged data
	 * posts it to the host ~600 times a second (measured 2026-08-17: 21,234
	 * host messages for 16 exchanges) while the originator's own log accounts
	 * for 169 transmits in 34 s - so the amplification is in software on this
	 * path, and these are the four places it can be. Each counts entries to
	 * one stage, so consecutive ratios say which hop multiplies:
	 *
	 *   rx_sched_events -> rx_tracked_frames -> rx_on_data -> rx_data_up
	 *                                                      -> rx_posted
	 *
	 * A jump at the first means the backend is delivering one frame more than
	 * once; at the last, the engine is re-reporting one delivery.
	 */
	uint32_t rx_sched_events;   /* api_sched_rx() entries, any slot kind */
	uint32_t rx_to_xfer;        /* routed to a non-idle transfer engine */
	uint32_t rx_tracked_frames; /* api_tracked_frame() entries */
	uint32_t rx_on_data;        /* radiant_transfer_on_data() calls */
	uint32_t rx_data_up;        /* api_xfer_rx_data() entries */
	/*
	 * Scheduler completions of every kind. Separates "the window ran" from
	 * "it ran and its completion was swallowed" - posting a master's
	 * turnaround from inside its own TX callback once reused a slot the
	 * scheduler still held in flight, silently losing done() four times a
	 * second. Count against HAL-terminated operations to catch that.
	 */
	uint32_t sched_dones;
	uint32_t sched_missed;    /* RADIANT_SCHED_DONE_MISSED reports */
	uint32_t sched_failed;    /* RADIANT_SCHED_DONE_FAILED reports */
	/*
	 * RADIANT_SCHED_DONE_DENIED reports: the radio lent to another protocol
	 * stack. Zero on a backend that owns the radio. Kept separate from
	 * sched_failed for attribution: downstream a denial is reported to the
	 * transfer engine as a plain failure, so this counter is the only way
	 * to tell "air was bad" from "arbiter took the slot".
	 */
	uint32_t sched_denied;
	/* Tracked windows that ran and heard nothing, and master transmit slots
	 * that did not go out for any reason but a denial. A master slot our own
	 * scheduling skipped (MISSED or ABORTED) is also reported to the host as
	 * EVENT_CHANNEL_COLLISION (ADR 0024 amendment 2026-12-07). */
	uint32_t slots_missed;
	/* Tracked or master slots lost to the arbiter. Against slots_missed:
	 * loss that is ours versus loss that is the air's. A tracked denial is
	 * reported to the host as EVENT_CHANNEL_COLLISION (ADR 0024 amendment);
	 * a master's denied transmit is not receive loss and is not reported. */
	uint32_t slots_denied;
	/* Tracked slots the scheduler itself dropped (never armed, expired behind
	 * another window, or cut short): reported as EVENT_CHANNEL_COLLISION and
	 * never counted toward search. Against slots_missed: loss that is our
	 * scheduling versus loss that is the air's. */
	uint32_t slots_collided;
	uint32_t acquired;       /* search acquisitions accepted onto a channel */
	uint32_t id_list_rejects; /* acquisitions refused by a device ID list */
	uint32_t key_rejects;     /* malformed network-key requests (ADR 0029:
				   * every well-formed key is accepted) */
	uint32_t native_keys;     /* keys given a RadiANT-native address */
	/* Sweep re-inits owed to a key install (immediate or deferred). Only
	 * a change of the sweep's address owes one. */
	uint32_t search_reinits;
	/* Transfers the watchdog terminated (non-idle, nothing armed, no
	 * completion coming). Must never be the normal case. */
	uint32_t xfer_watchdogs;
	/* Transfers refused at submit: the channel's clock is too far behind to
	 * reach a slot of its grid (a long search). Nothing was posted. */
	uint32_t xfer_no_slot;
	uint32_t xfer_no_opener;    /* pending slave command expired before a slot */
	/* Pending slave command failed because its channel dropped to search
	 * (RX_FAIL_GO_TO_SEARCH) before an opener came. Apart from
	 * xfer_no_opener, which is expiry at the deadline: while tracking, or
	 * while still searching for a command accepted on a searching channel. */
	uint32_t xfer_pending_lost_track;
	/* Pending slave command sent from the frame that reacquired its
	 * channel, rather than from a tracked frame. */
	uint32_t xfer_pending_reacquired;
	/* Acquiring frames whose reply slot the ordinary lead could not make
	 * but the in-grant lead could, because the backend still held the scan
	 * chunk's air for the whole exchange (api_acquire_reply_armable(); the
	 * MPSL gate). Counted at that decision, before the carrier release. */
	uint32_t xfer_reply_in_grant;
	/* An acknowledged-data or burst opener (0x8A/0xAA) that acquired a
	 * bidirectional channel when its acknowledgement could no longer be
	 * armed (late callback, inexact timestamp, busy engine, or a carrier
	 * that could not be released): the channel acquired, the message was
	 * dropped unacknowledged, as a missed packet is (api_search_acquired()). */
	uint32_t acq_exchange_dropped;
#if defined(CONFIG_RADIANT_SEARCH_PAST_UNANSWERED)
	/* The same openers, not taken: the search went on (api_search_takes()). */
	uint32_t acq_exchange_passed;
#endif
	/* Frames a background scan heard and did not post: an acknowledgement
	 * or an unknown control byte, which carry no message of their own. */
	uint32_t scan_unposted;
	/* Clean tracked frames not counted as heard because they did not decode
	 * or decoded to RADIANT_MSG_UNKNOWN (api_tracked_frame()): not posted,
	 * no re-anchor. */
	uint32_t rx_undecoded;
	uint32_t xfer_no_ack;
	uint32_t xfer_bad_ack;
	uint32_t xfer_radio_failed;
	/*
	 * CRC failures on a tracked window recovered by flipping one bit back
	 * (CONFIG_RADIANT_CRC_REPAIR). Kept apart from a clean receive:
	 * three wrong bits hit a valid syndrome by chance 1 time in 138 and
	 * get "repaired" wrong, unless a check below refuses it, so at full
	 * signal this must be zero.
	 * Counted only when the repaired frame reaches the host queue: one the
	 * security policy guard holds or drops, or a full queue refuses, is not.
	 */
	uint32_t crc_repaired;
	/* Tracked-window CRC failures no single flipped bit explains. Against
	 * crc_repaired, shows the error distribution at the bench's signal level. */
	uint32_t crc_unrepairable;
	/*
	 * Repairs whose syndrome-valid result was refuted on evidence outside
	 * the CRC (a control byte never seen on air, or wrong transmission
	 * type) - caught mis-repairs, so non-zero here is the feature working.
	 */
	uint32_t crc_repair_refuted;
	/*
	 * Repairs refuted by radiant_profile_sanity.c
	 * (CONFIG_RADIANT_PROFILE_SANITY): passed the CRC/control/type
	 * checks but the payload is a physically impossible reading. Kept
	 * separate from crc_repair_refuted since the two catch mis-repairs on
	 * different evidence (frame structure vs. payload meaning).
	 */
	uint32_t crc_repair_implausible;
	/*
	 * Repairs refused because the payload does not agree with what the
	 * channel's clean frames held still, or there is too little to compare
	 * (radiant_crc_repair_agrees()). Mostly good repairs that nothing could
	 * vouch for, and the few wrong ones among them.
	 */
	uint32_t crc_repair_unproven;
	/*
	 * Clean tracked frames dropped because body byte 0 (the transmission
	 * type) differs from the channel's non-zero configured or acquired one:
	 * another sensor sharing the device number's low 16 bits and the device
	 * type (ANT+ puts bits 16-19 in that byte's upper nibble). Not posted,
	 * not ACKed, no re-anchor, and the slot is not counted as heard. Not
	 * carried by 0xF6 or 0xF7 (page 10 is full); read in tests and the
	 * debug log.
	 */
	uint32_t rx_ttype_mismatch;
	/*
	 * Acknowledgements sent from a broadcast buffer the host never wrote,
	 * i.e. carrying zeros. Normal and expected on a SLAVE, which has no
	 * reason to own a broadcast buffer at all; on a master it means the
	 * host acknowledged something before it ever sent a page. Counted
	 * because the alternative - refusing to acknowledge - is what this
	 * used to do, and it made a slave unable to acknowledge anything,
	 * permanently and silently. See api_xfer_broadcast().
	 */
	uint32_t acks_from_unwritten_buffer;
	/* A slave's broadcast back to its master (control byte 0x02): posted
	 * into the reply window of a master frame, and actually transmitted.
	 * See api_post_slave_bcast(). */
	uint32_t slave_bcast_posted;
	uint32_t slave_bcast_sent;
	/* Inbound bursts reported to the host as EVENT_TRANSFER_RX_FAILED. */
	uint32_t rx_bursts_failed;
	/*
	 * Event-thread wakes by reason. The sum is the thread's wake count, and
	 * each one runs a housekeeping pass (housekeeps). event: the semaphore
	 * (a message, a completion, a deferred frame, a host call's kick). The
	 * rest are waits that ran out, by the mode api_wait_locked() chose:
	 * tick (50 ms recovery), deadline, idle (CONFIG_RADIANT_API_IDLE_WAKE_MS).
	 * On a healthy tracked link only event moves: a deadline wake means a
	 * deadline really fell due (a held command, a watchdog, a lost terminal),
	 * and tick should be zero with nothing searching.
	 */
	uint32_t wakes_event;
	uint32_t wakes_tick;
	uint32_t wakes_deadline;
	uint32_t wakes_idle;
	/*
	 * Shared slave (channel type 0x20, MP Rev 5.1 sec 5.6): master frames
	 * the slave neither releases nor answers - addressed to another slave,
	 * or to this one before its host has written an address, plus a burst
	 * not addressed to it (packet 0 and every continuation) and a burst for
	 * all slaves (sec 5.6: none acknowledges it, so it never gets past
	 * packet 0). They still sync the channel. Debug log and tests only.
	 */
	uint32_t shared_rx_other;
	/* Acknowledged data a master addressed to all slaves (address 0):
	 * delivered to the host, never acknowledged (sec 5.6 p.27). */
	uint32_t shared_ack_to_all;
#if defined(CONFIG_RADIANT_ANT_ANSWER_FILTER)
	/* Packets of a master's acknowledged messages and bursts that the app's
	 * filter left to another slave (radiant_ant_answer_filter_set()). */
	uint32_t answer_filtered;
#endif
};

const struct radiant_api_stats *radiant_api_stats_get(void);

/* True once radiant_ant_init() has returned 0. The bridge has no business asking, but
 * a diagnostic line does, and so does a test double. */
bool radiant_api_ready(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ANT_INTERNAL_H_ */
