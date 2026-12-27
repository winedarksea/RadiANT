#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Measure an ANT+ sensor: loss, jitter, decoded accuracy, accumulator sanity.

ant_scan.py answers "did anything arrive". This answers "was it right", which
is the question a closed loop needs. It opens a slave channel, decodes what it
hears, and reports numbers rather than adjectives:

    python tools/ant_verify.py --profile power --expect-watts 100 \
        --expect-rpm 80 --seconds 60 --json

Several channels at once, each pinned to its own sensor - the shape a fitness
app runs, and the only shape in which a multi-channel scheduling fault is
visible at all:

    python tools/ant_verify.py --seconds 300 \
        --channel 0 --device-number 4660 \
        --channel 1 --device-number 4661 \
        --channel 2 --device-number 4662

`derived.per_channel` then carries a `loss_exact_pct` per channel beside the
pooled figure: a scheduler dropping the later of two nearby windows costs one
channel of a pair, which pooling only halves and the spread shows outright.

It is told nothing about the transmitter - every expectation is reconstructed
from the stream itself (period gives packet count, accumulators give power,
page numbers give rotation), because the transmitter is sdk-ant firmware this
script has no inside knowledge of. An identical pass against tools/ant_sim.py
and sim/ is the evidence the two agree.

Three ways to use it:

    --replay FILE   analyse a capture instead of a radio; no hardware at all
    --record FILE   save what was heard, for replay here and in
                    zephyr_aerosense's host tests
    --json          machine-readable results, following ant_bench.py

**Two boards are required for a live run.** This one receives; something else
has to transmit.
"""

from __future__ import annotations

import argparse
import contextlib
import json
import math
import statistics
import sys
import time
from collections import Counter

try:
    import usb.core  # noqa: F401 - import-guard, verifies pyusb is installed
except ImportError:  # pragma: no cover - user-facing guidance
    sys.exit("pyusb is not installed. Run: pip install pyusb")

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])

import ant_pages as ap  # noqa: E402
import radiant_crypto as rc  # noqa: E402
from ant_probe import (  # noqa: E402
    FrameReader,
    close_device,
    open_device,
    read_root_key,
    reset_stack,
)
from ant_scan import (  # noqa: E402
    ANT_PLUS_FREQ,
    ANT_PLUS_KEY,
    command,
)
from ant_session import wait_for_close  # noqa: E402

# Protocol constants come from the generated module, never a second copy here
# (tools/ant_wire.py, protocol/ant_wire.yaml) - including the extended-field
# flags below, once bare 0x80/0x40/0x20 literals inside extended_fields()
# (see its docstring for why that was dangerous).
from ant_wire import (  # noqa: E402
    CHANNEL_TYPE_SLAVE,
    EVENT_CODES_BY_VALUE,
    EVENT_RX_FAIL,
    EVENT_RX_FAIL_GO_TO_SEARCH,
    EXT_FLAG_CHANNEL_ID,
    EXT_FLAG_RSSI,
    EXT_FLAG_RX_TIMESTAMP,
    LIB_CONFIG_ALL_EXT_FIELDS,
    MESG_ACKNOWLEDGED_DATA_ID,
    MESG_ANTLIB_CONFIG_ID,
    MESG_ASSIGN_CHANNEL_ID,
    MESG_BROADCAST_DATA_ID,
    MESG_CHANNEL_ID_ID,
    MESG_CHANNEL_MESG_PERIOD_ID,
    MESG_CHANNEL_RADIO_FREQ_ID,
    MESG_CHANNEL_SEARCH_TIMEOUT_ID,
    MESG_CLOSE_CHANNEL_ID,
    MESG_EVENT_ID,
    MESG_NETWORK_KEY_ID,
    MESG_OPEN_CHANNEL_ID,
    MESG_RESPONSE_EVENT_ID,
    MESG_STARTUP_MESG_ID,
    MESG_UNASSIGN_CHANNEL_ID,
    RSSI_MEASUREMENT_TYPE_DBM,
    STARTUP_REASONS_BY_VALUE,
)

ANT_TICKS_PER_S = 32768.0
TICK_WRAP_S = 65536 / ANT_TICKS_PER_S   # the receive timestamp is 16 bits

# How many messages a sensor may go between common pages. 121, not the
# generic ANT+ guidance of 65: sdk-ant's own bicycle power profile
# (lib/ant_profiles/ant_bpwr/ant_bpwr.c) interleaves pages 80/81 every 121
# messages (Garmin's certified implementation); at 65 this check failed a
# worst gap of 118 against it.
COMMON_PAGE_LIMIT = 121

# Default acceptance thresholds, exposed as arguments since the right numbers
# depend on the transmitter's noise band. 1.5 was set after fixing a
# FrameReader read-timeout bug (250 ms against a 249.7 ms channel period,
# losing whatever packet it was waiting for): with that gone, four 300 s
# bench runs measure 0.26-0.60 % loss, all RX_FAIL-accounted, so 1.5 is ~3x
# the worst of those (a wrong-sensor pairing reads ~25 %). loss_accounting()
# is the real check now - a threshold alone can't tell air loss from a bug.
DEFAULT_MAX_LOSS_PCT = 1.5
DEFAULT_JITTER_FACTOR = 0.5      # of one channel period, on the stddev


# ── The four things a receiver can say about a compat stream ────────────────
# docs/radiant-security-compat.md section 11.4:
#
#   CLEAR       no key here. Not "unprotected" - a receiver holding no key has
#               no opinion, and CLEAR must keep meaning exactly that.
#   VERIFIED    a tag arrived and checked out.
#   UNVERIFIED  something arrived and did NOT check out (forged tag, wrong
#               key, replayed counter), OR a key is installed, attestation is
#               expected, and nothing came - this is what stops a naive
#               receiver falling back to clear when the beacon is stripped.
#   LOST        a page that never arrived. Not the same as UNVERIFIED -
#               conflating them reports the ~0.4 % loss floor as an attack.
ATTEST_CLEAR = "clear"
ATTEST_VERIFIED = "verified"
ATTEST_UNVERIFIED = "unverified"
ATTEST_LOST = "lost"

#: Evidence older than this many intervals no longer counts: Tier I's
#: interval T, or Tier II's window of N messages. As
#: RADIANT_SEC_COMPAT_STALE_INTERVALS in radiant_sec_compat.h.
STALE_INTERVALS = 2

# Why a keyed stream is not VERIFIED (CompatVerifier.reason()). Explicit
# failures first, then a wildcard that never learned who it heard, then the
# freshness rules of radiant_sec_compat_stream_verdict().
REASON_SENDER_CHANGED = "sender changed"
REASON_SENDER_UNRESOLVED = "sender never resolved"
REASON_FAILED = "failed"
REASON_NO_TIER_I = "no tier I"
REASON_STALE = "stale"
REASON_NO_TIER_II = "tier II never verified"

#: A keyed wildcard whose every payload arrived without the extended channel
#: id: the receiver is not sending it (or refused LIB_CONFIG), so no sender
#: can ever be resolved. Said plainly, since "never resolved" alone reads
#: like a quiet sensor.
NO_CHANNEL_ID_TEXT = ("receiver delivered no extended channel id (sender "
                      "unresolvable)")

# A 0x60 node's descriptor authentication frame (docs/radiant-telemetry.md
# section 6), judged only when the node announces X_CONF or X_AUTH. "no key"
# is this run having nothing to check with, the same distinction CLEAR draws
# above - not a verdict on the node.
DESC_AUTHENTICATED = "authenticated"
DESC_FAILED = "FAILED"
DESC_NO_KEY = "no key"
# A wholly plain set while this run holds the key: refused, as
# radiant_profile_desc_rx_take_auth() refuses it (security review 2026-11-22).
# A keyed receiver takes nothing it could not verify - otherwise a peer
# without the key lays its own schema over the node's genuine data pages.
DESC_PLAIN = "PLAIN under a key"


#: Tier I's counter is two bytes on the air; a wrap advances the epoch.
TIER1_SPAN = 0x10000
#: The top of the epoch space 0xF3 refuses, so a wrap always has room
#: (RADIANT_SEC_EPOCH_HEADROOM; ant_sec.EPOCH_HEADROOM).
EPOCH_HEADROOM = 0x1000
#: A Tier II window holds N-1 covered messages, and up to this many more when
#: its tag is owed past the common-page seam (radiant_sec_compat.c
#: COMPAT_WIN_EXTRA). The receive buffer stops there, as rx_absorb()'s does.
COMPAT_WIN_EXTRA = 2


#: Allowed between this host's clock and the sensor's when an announcement's
#: Tier I interval is worked out from the time it arrived.
ANNOUNCE_SLACK_S = 1.0
#: How old, in messages, a frame A may be when frame B arrives. The sensor
#: sends one frame of its four-frame beacon set every 8 messages
#: (radiant_profile_compat.c compat_claim()), 9 across the end of the
#: 121-message cycle, and an attestation page can push a frame back by one or
#: two. So a frame A's own B is at most 11 messages behind it and the next
#: copy's B at least 38; 24 is between the two.
ANNOUNCE_A_MAX_MESSAGES = 3 * ap.COMPAT_BEACON_PROMOTED_INTERVAL


def resolve_low(expected: int, low: int, span: int) -> int:
    """The full counter nearest `expected` whose low bits are `low`.

    As radiant_sec_compat.c resolve_low(): base + low is the starting answer
    and only a strictly nearer rollover replaces it, the lower one tried
    first, so a tie keeps base + low.
    """
    base = expected & ~(span - 1)
    best = base + low
    if base >= span:
        cand = base - span + low
        if abs(cand - expected) < abs(best - expected):
            best = cand
    cand = base + span + low
    if abs(cand - expected) < abs(best - expected):
        best = cand
    return best


class CompatVerifier:
    """The receiver half of docs/radiant-security-compat.md section 11.4.

    Holds a key and answers "is this stream from the holder of it, now". Fed
    every payload the channel delivers, because Tier II's window is N
    consecutive TRANSMITTED messages rather than N data ones - the common
    pages, the beacon and the Tier I page are all inside it.

    Tier I's loss independence is the claim worth reading the counters for:
    its tag covers no payload, so its verification rate equals its page
    delivery rate no matter what else is lost. Tier II's does not.
    """

    def __init__(self, root: bytes, epoch: int, devnum: int | None,
                 window: int | None = None,
                 interval_s: float = ap.COMPAT_DEFAULT_TIER_I_INTERVAL_S,
                 period_s: float | None = None):
        # The root too: a 0x60 node's descriptor authentication frame derives
        # its own K_auth per trial epoch (ChannelAnalyzer._tlm_take()).
        self.root = root
        self.epoch = epoch
        self.wraps = 0
        self.window = window
        # Tier I's interval T: not in the beacon, so the run states it
        # (--attest-interval). Tier II's horizon needs the channel period,
        # which the analyser fills in (ChannelAnalyzer.__init__).
        self.interval_s = interval_s
        self.period_s = period_s

        # devnum None is a KEYED WILDCARD: the device number is inside every
        # nonce, so nothing can be checked until the sender is known. The
        # analyser binds it from the extended channel id on the first payload
        # that carries one (bind()); until then the stream is pending, and a
        # pending stream is UNVERIFIED - never CLEAR.
        self.wildcard = devnum is None
        self.devnum: int | None = None
        self.k_auth: bytes | None = None
        self.k_id: bytes | None = None
        self.expected_hint: int | None = None
        # Payloads a keyed wildcard could not attribute to a sender (no
        # extended channel id, or the wrong device type): not accepted.
        self.unattributed = 0
        # The part of `unattributed` that carried no channel id at all.
        self.no_channel_id = 0
        # Payloads from a second sender after the bind: the wildcard
        # reacquired another sensor. Fatal to the verdict.
        self.sender_changes = 0
        self.other_senders: set[int] = set()
        if devnum is not None:
            self.bind(devnum)

        # When a page last VERIFIED, on the caller's clock: the freshness
        # half of the verdict (radiant_sec_compat.c rx_t1_us / rx_t2_us).
        self.last_t: float | None = None
        self.t1_last_ok_t: float | None = None
        self.t2_last_ok_t: float | None = None

        self.tier1 = Counter()
        self.tier2 = Counter()
        self.beacon_frames = 0
        self.beacon_malformed = 0
        self.hint_matches = 0
        self.announce_verified = 0
        self.announce_unverified = 0
        # Announcement tags with nothing to check them against: no Tier I
        # page verified yet, so the counter is unknown, or their own frame A
        # was lost.
        self.announce_unchecked = 0
        # The sender claimed compat: a beacon frame 0 with this key's hint,
        # or a page that verified (radiant_sec_compat.c `claimed`). Until
        # then a failed attestation page is FOREIGN - another vendor's page
        # on the same number, as a Garmin HRM-Pro's own 0x71/0x72 - and is
        # counted in `foreign` only, never as a failure
        # (docs/radiant-security-compat.md section 11.8).
        self.claimed = False
        self.foreign = 0

        # The last VERIFIED Tier I counter, in full (wraps << 16 | on-air
        # bits): the replay floor, as rx_t1_last in radiant_sec_compat.c,
        # what an announcement's counter is reckoned from (the firmware's
        # anchor moves only on a VERIFIED page), and the base of the loss
        # count. A rejected page never moves it (review 2026-11-17 item 6).
        self.t1_floor: int | None = None
        self.last_window_index: int | None = None
        # Tier II keeps three window indices apart:
        # - t2_floor, the last VERIFIED window: the replay floor, as
        #   rx_t2_last in radiant_sec_compat.c.
        # - t2_next, the window after the last VERIFIED one (0, the
        #   first-contact seed, before any): the baseline the full index is
        #   reconstructed from (_t2_expected()). Only a VERIFIED window moves
        #   it, so a forged or incomplete page cannot steer it.
        # - last_window_index, every non-replay tag page: an observation for
        #   the loss count and, until the first window verifies, a second
        #   reconstruction candidate (_feed_tier2()) whose tag must match
        #   before it counts. After the lock it is trusted for nothing else.
        self.t2_floor: int | None = None
        self.t2_next = 0
        self.t2_last_seen_t: float | None = None
        # The open Tier II window's covered messages, kept only with a window
        # configured and never more than N-1+COMPAT_WIN_EXTRA of them; past
        # that the window is over-long (rx_absorb()'s rx_overflow).
        self.pending: list[bytes] = []
        self.pending_overflow = False
        self.announce_frame_a: bytes | None = None
        self.announce_a_t = 0.0
        self.beacon: ap.CompatBeacon | None = None
        self._frames: dict = {}

    # -- ingestion --------------------------------------------------------

    def bind(self, devnum: int) -> None:
        """Derive the keys for one sender. Once only: a sender is not
        swapped under a running verifier (see sender_changed())."""
        if self.devnum is not None:
            raise ValueError("verifier already bound to a sender")
        keys = rc.derive_keys(self.root, self.epoch, devnum)
        # K_auth for the epoch now: base epoch + Tier I counter wraps, as
        # compat_ctx's base_epoch/wraps/epoch. `epoch` stays the one given.
        self.k_auth = keys[rc.LABEL_AUTH]
        self.k_id = keys[rc.LABEL_ID]
        self.devnum = devnum
        self.expected_hint = rc.compat_key_group_hint(self.k_id, self.epoch)

    @property
    def resolved(self) -> bool:
        return self.devnum is not None

    def sender_changed(self, devnum: int) -> str:
        """A payload from another sender than the one bound: refused, and
        the stream can no longer verify."""
        self.sender_changes += 1
        self.other_senders.add(devnum)
        return ATTEST_UNVERIFIED

    def feed(self, payload: bytes, t: float = 0.0) -> str | None:
        """One delivered message at time `t`. Returns its attestation
        outcome, or None. Only a bound verifier is fed."""
        if self.devnum is None:
            raise ValueError("a keyed wildcard is fed only after bind()")
        self.last_t = t
        page = payload[0] & ap.HR_PAGE_NUMBER_MASK

        if page == ap.COMPAT_PAGE_ATTEST_TIER_II:
            # The tag page is the N-th message of its own window, not the first
            # of the next one.
            outcome = self._feed_tier2(payload, t)
            if outcome == ATTEST_VERIFIED:
                self.t2_last_ok_t = t
            return outcome

        # Everything else is covered by whatever Tier II window is open (see
        # the class docstring). With no window configured nothing is ever
        # checked against it, so nothing is kept.
        if self.window is not None:
            if len(self.pending) < self.window - 1 + COMPAT_WIN_EXTRA:
                self.pending.append(bytes(payload))
            else:
                self.pending_overflow = True
        if page == ap.COMPAT_PAGE_ATTEST_TIER_I:
            outcome = self._feed_tier1(payload)
            if outcome == ATTEST_VERIFIED:
                self.t1_last_ok_t = t
            return outcome
        if page == ap.COMPAT_PAGE_BEACON:
            return self._feed_beacon(payload, t)
        return None

    def _feed_beacon(self, payload: bytes, t: float) -> str | None:
        self.beacon_frames += 1
        try:
            got = ap.decode_compat_beacon_frame(payload)
        except ValueError:
            self.beacon_malformed += 1
            return ATTEST_UNVERIFIED

        index = got["frame_index"]
        if index == ap.COMPAT_FRAME_ANNOUNCE_A:
            self.announce_frame_a = bytes(payload)
            self.announce_a_t = t
            return None
        if index == ap.COMPAT_FRAME_ANNOUNCE_B:
            return self._feed_announce_b(got["tag"], t)

        self._frames[index] = bytes(payload)
        # The hint (24 bits, resolved by the 40- or 48-bit tag) is not a
        # security claim - it lets a receiver with several roots skip ones
        # that can't match, and one with a stale epoch search forward.
        if (index == ap.COMPAT_FRAME_BEACON_0
                and got["key_group_hint"] == self.expected_hint):
            self.hint_matches += 1
            self.claimed = True
        if (ap.COMPAT_FRAME_BEACON_0 in self._frames
                and ap.COMPAT_FRAME_BEACON_1 in self._frames):
            try:
                self.beacon = ap.decode_compat_beacon(
                    [self._frames[ap.COMPAT_FRAME_BEACON_0],
                     self._frames[ap.COMPAT_FRAME_BEACON_1]])
            except ValueError:
                # private-available disagreeing with the policy, a reserved
                # bit set, a `never`-node locator: all malformed - say so.
                self.beacon_malformed += 1
                return ATTEST_UNVERIFIED
        return None

    def _feed_announce_b(self, tag: bytes, t: float) -> str | None:
        """A SWITCH/RETURN frame is acted on only after its tag verifies.

        The firmware tags it at the Tier I interval it is sent in, which may
        be later than the last page that verified: that interval's own page
        may be lost, or not sent yet. The time since the last verified page
        gives the interval to within one, since the page may have been sent
        anywhere in its own.
        """
        frame_a, self.announce_frame_a = self.announce_frame_a, None
        if self.period_s and (t - self.announce_a_t
                              > ANNOUNCE_A_MAX_MESSAGES * self.period_s):
            frame_a = None      # an earlier copy's: this tag is not over it
        if self.t1_floor is None or frame_a is None:
            self.announce_unchecked += 1
            return None
        since = t - self.t1_last_ok_t
        first = max(0, int((since - ANNOUNCE_SLACK_S) / self.interval_s))
        last = int((since + ANNOUNCE_SLACK_S) / self.interval_s) + 1
        for ahead in range(first, last + 1):
            counter = self.t1_floor + ahead
            k_auth = self._auth_key(counter >> 16)
            if k_auth is not None and tag == rc.compat_announce_tag(
                    k_auth, self.epoch + (counter >> 16), self.devnum,
                    counter & 0xFFFF, frame_a):
                self.announce_verified += 1
                return ATTEST_VERIFIED
        self.announce_unverified += 1
        return ATTEST_UNVERIFIED

    @property
    def epoch_now(self) -> int:
        """The epoch tags are made under: base epoch + counter wraps."""
        return self.epoch + self.wraps

    def _auth_key(self, wraps: int) -> bytes | None:
        """K_auth for `wraps` counter wraps past the base epoch, or None past
        the headroom (radiant_sec_compat.c wraps_allowed(): EINVAL there)."""
        if wraps == self.wraps:
            return self.k_auth
        epoch = self.epoch + wraps
        if epoch > 0xFFFFFFFF - EPOCH_HEADROOM:
            return None
        return rc.kdf(self.root, rc.LABEL_AUTH, epoch, self.devnum)

    def _feed_tier1(self, payload: bytes) -> str:
        got = ap.decode_compat_attest_tier1(payload)
        low = got["att_counter"]

        if self.t1_floor is None:
            # First contact, as rx_tier1()'s first try: the on-air bits are
            # the counter within the epoch the receiver holds (a wrap
            # advances the epoch, so it is below 65536 by definition).
            counter = low
        else:
            # Locked: the rollover nearest the expected counter. The firmware
            # expects the clock's interval index; this host has no clock
            # shared with the sensor, so it expects its own last VERIFIED
            # counter, as Tier II expects its last verified window. They agree
            # while fewer than 32768 intervals pass between verified pages.
            counter = resolve_low(self.t1_floor, low, TIER1_SPAN)
            if counter <= self.t1_floor:
                # Replay, compared in full so a page from before a wrap is
                # one after it. Closed by the counter rather than by payload
                # coverage, which is what lets the tag cover nothing at all.
                # Checked before the tag against the last VERIFIED counter,
                # as the firmware does.
                self.tier1["replay"] += 1
                self.tier1[ATTEST_UNVERIFIED] += 1
                return ATTEST_UNVERIFIED

        # A counter with more wraps is checked under the next epoch's K_auth
        # and nonce, and moved in only if its tag matches (rx_tier1()), so a
        # forged page cannot advance the epoch.
        wraps = counter >> 16
        k_auth = self._auth_key(wraps)
        expected = None if k_auth is None else rc.compat_tier1_tag(
            k_auth, self.epoch + wraps, self.devnum, low)
        if expected == got["tag"]:
            self.k_auth, self.wraps = k_auth, wraps
            # Loss is counted between VERIFIED pages only, so a page without
            # a valid tag cannot add to it, move it back, or make a gap count
            # twice. Counters skipped between two verified pages are lost,
            # whether they never arrived or arrived without a valid tag
            # (those are also in `unverified`).
            if self.t1_floor is not None:
                missing = counter - self.t1_floor - 1
                if missing > 0:
                    self.tier1[ATTEST_LOST] += missing
            self.t1_floor = counter
            self.claimed = True
            self.tier1[ATTEST_VERIFIED] += 1
            return ATTEST_VERIFIED
        if not self.claimed:
            self.foreign += 1
            return None
        self.tier1[ATTEST_UNVERIFIED] += 1
        return ATTEST_UNVERIFIED

    def _t2_expected(self, t: float) -> int:
        """The window index a tag page at `t` is expected to carry: the one
        after the last VERIFIED window, plus the windows the time since then
        holds (_t2_ahead()). The host's stand-in for rx_tier2()'s msg_index(c, t_sync) / n,
        which it cannot compute without the sensor's anchored clock. Without
        the time term an outage of 128 windows or more (about 4 min at N = 8,
        4 Hz) would lose the lock for good. Late windows (+1 or +2 messages a
        121-message cycle) drift it far less than the +-128 the low byte
        resolves."""
        return self._t2_ahead(self.t2_next, self.t2_last_ok_t, t)

    def _t2_ahead(self, nxt: int, since: float | None, t: float) -> int:
        """`nxt`, the window after one heard at `since`, moved on by the
        windows the time from `since` to `t` holds."""
        if since is None or not self.window or not self.period_s:
            return nxt
        elapsed = round((t - since) / (self.window * self.period_s))
        return nxt + max(0, elapsed - 1)

    def _feed_tier2(self, payload: bytes, t: float = 0.0) -> str:
        got = ap.decode_compat_attest_tier2(payload)
        # Every tag page closes the window - replay, unconfigured, lost or
        # verified - as rx_tier2() resets the buffer and rx_overflow.
        covered, self.pending = self.pending, []
        overflow, self.pending_overflow = self.pending_overflow, False

        # The page carries the window index's LOW 8 BITS; the nonce takes all
        # 32, so the rest is reconstructed from the last VERIFIED window plus
        # the time since then (_t2_expected()), never from an unverified page
        # (rx_tier2() takes it from the anchored clock). Skip this and the
        # tags agree for 256 windows - about nine minutes at 4 Hz with N = 8 -
        # then every one of them fails, which looks exactly like an attack;
        # let a rejected page move the baseline and one forged low byte does
        # the same.
        def full(expected: int) -> int:
            low, high = rc.resolve_counter(expected, got["window_index"])
            return low | (high << 16)

        index = full(self._t2_expected(t))
        # Before ANY window has verified there is no verified baseline, only
        # the first-contact seed 0, which a capture that starts past window
        # 128 has already left behind: an incomplete window 255 and then
        # genuine window 256 would resolve to 0, fail, and - the seed moving
        # only on a verified window - every window after would fail too
        # (review 2026-12-04). So until the lock, the window after the last
        # one OBSERVED is the first candidate and the seed the second; only a
        # matching tag picks one, so neither an unverified page nor the seed
        # is trusted. After the lock this path is closed, and a forged or
        # incomplete page steers nothing, as before.
        candidates = [index]
        if self.t2_floor is None and self.last_window_index is not None:
            observed = full(self._t2_ahead(self.last_window_index + 1,
                                           self.t2_last_seen_t, t))
            if observed != index:
                candidates.insert(0, observed)
                index = observed
        if self.t2_floor is not None and index <= self.t2_floor:
            # A window already verified: refused before the tag, as the
            # firmware does, and counted apart from a forgery.
            self.tier2["replay"] += 1
            self.tier2[ATTEST_UNVERIFIED] += 1
            return ATTEST_UNVERIFIED
        if not self.claimed and (self.window is None or not (
                overflow or len(covered) < self.window - 1)) \
                and self._t2_match(candidates, covered, got["tag"]) is None:
            # Classified first, as rx_tier2() does: a page whose tag can be
            # checked (or that has no window to check against) and does not
            # verify, before the sender claimed compat, is another vendor's.
            # It is counted in `foreign` and touches nothing else - not the
            # loss count, not the window observation the next page is
            # resolved against (docs/radiant-security-compat.md section
            # 11.8). A short window has nothing to check: LOST, below.
            self.foreign += 1
            return None
        if self.last_window_index is not None:
            missing = index - self.last_window_index - 1
            if missing > 0:
                self.tier2[ATTEST_LOST] += missing
        self.last_window_index = index
        self.t2_last_seen_t = t

        if self.window is None:
            self.tier2["unconfigured"] += 1
            return ATTEST_UNVERIFIED
        if overflow or len(covered) < self.window - 1:
            # NOT a failed tag - the window's messages didn't all arrive, so
            # there's nothing to check against: the honest regression a
            # window CMAC has and Tier I does not. A window may hold up to
            # COMPAT_WIN_EXTRA MORE than N-1: a tag due on message 119 or
            # 120, which the firmware seam never offers, is owed past them
            # and they join the window. Past that the buffer overflowed and
            # the window is over-long: the firmware calls it unverified, the
            # host nothing to check against, as for a short one.
            self.tier2[ATTEST_LOST] += 1
            return ATTEST_LOST

        # Under the epoch Tier I's wraps have reached: rx_tier2() tags under
        # c->epoch, which the same counter wraps advance.
        index = self._t2_match(candidates, covered, got["tag"])
        if index is None:
            self.tier2[ATTEST_UNVERIFIED] += 1
            return ATTEST_UNVERIFIED
        if index != self.last_window_index:
            # The seed matched where the observation was the guess: the loss
            # count followed the wrong one, so it is re-based on the right one.
            self.last_window_index = index
        self.t2_floor = index
        self.t2_next = index + 1
        self.claimed = True
        self.tier2[ATTEST_VERIFIED] += 1
        return ATTEST_VERIFIED

    def _t2_match(self, candidates, covered, tag: bytes):
        """The candidate window index whose tag over `covered` is `tag`, else
        None (also None with no window configured). Reads state only."""
        if self.window is None:
            return None
        for index in candidates:
            expected = rc.compat_tier2_tag(self.k_auth, self.epoch_now,
                                           self.devnum, index, covered,
                                           late=True)
            if expected == tag:
                return index
        return None

    # -- results ----------------------------------------------------------

    def _now(self, now: float | None) -> float:
        """The instant freshness is judged at: the caller's, else the time
        of the last message fed (the end of the stream)."""
        if now is not None:
            return now
        return self.last_t if self.last_t is not None else 0.0

    def tier1_horizon_s(self) -> float:
        return STALE_INTERVALS * self.interval_s

    def tier2_horizon_s(self) -> float | None:
        """None without a window; 0 without a period, which then can never
        be fresh - an unknown period proves nothing recent."""
        if self.window is None:
            return None
        return STALE_INTERVALS * self.window * (self.period_s or 0.0)

    @staticmethod
    def _fresh(last_ok_t: float | None, horizon_s: float, now: float) -> bool:
        # As the firmware: stale once now >= last + horizon.
        return last_ok_t is not None and now < last_ok_t + horizon_s

    @property
    def tier1_seen(self) -> bool:
        """Any Tier I page delivered, verified or not. A sender with Tier I
        off sends none, and is then judged on Tier II alone."""
        return bool(self.tier1[ATTEST_VERIFIED]
                    or self.tier1[ATTEST_UNVERIFIED])

    def fresh(self, now: float | None = None) -> bool:
        """The freshness half of the verdict only, as the firmware's: a Tier
        I page verified within STALE_INTERVALS * T, or - for a Tier II-only
        sender under --attest-window - a window within STALE_INTERVALS * N *
        period. Failures, the sender and the requested tier are reason()'s."""
        now = self._now(now)
        if not self.resolved:
            return False
        if self.tier1_seen:
            return self._fresh(self.t1_last_ok_t, self.tier1_horizon_s(), now)
        if self.window is not None:
            return self._fresh(self.t2_last_ok_t, self.tier2_horizon_s(), now)
        return False

    def tier_verdict(self, tier: int, now: float | None = None) -> str:
        """One tier on its own: any explicit failure is UNVERIFIED. Tier I
        then needs a fresh verified page. Tier II without a window was not
        asked for (CLEAR); with one it needs a verified window - fresh only
        for a Tier II-only sender, as in reason()."""
        now = self._now(now)
        if tier == 1:
            if self.tier1[ATTEST_UNVERIFIED]:
                return ATTEST_UNVERIFIED
            return (ATTEST_VERIFIED if self._fresh(
                self.t1_last_ok_t, self.tier1_horizon_s(), now)
                else ATTEST_UNVERIFIED)
        if self.window is None:
            return ATTEST_CLEAR
        if self.tier2[ATTEST_UNVERIFIED] or self.t2_last_ok_t is None:
            return ATTEST_UNVERIFIED
        if self.tier1_seen:
            return ATTEST_VERIFIED
        return (ATTEST_VERIFIED if self._fresh(
            self.t2_last_ok_t, self.tier2_horizon_s(), now)
            else ATTEST_UNVERIFIED)

    def reason(self, now: float | None = None) -> str | None:
        """Why the stream is not VERIFIED, or None when it is.

        Mirrors radiant_sec_compat_stream_verdict() (radiant_sec_compat.c):
        UNVERIFIED unless a Tier I page verified within STALE_INTERVALS * T
        of `now`. Freshness is Tier I's alone when both tiers are on, as the
        firmware's: a window verifies only if at most one of its N messages
        is lost, so at bench loss the last windows of an honest run are often
        LOST, and requiring a recent one would fail it. The host adds one
        rule: given --attest-window N, the user asked for Tier II, so at
        least one window must have verified during the run.

        A Tier II-only sender (no Tier I page ever seen) under
        --attest-window is judged on Tier II alone, as the firmware's Tier
        II-only branch: its last verified window within STALE_INTERVALS * N
        * period. Without --attest-window it stays "no tier I".
        """
        now = self._now(now)
        if self.sender_changes:
            return REASON_SENDER_CHANGED
        if not self.resolved:
            return REASON_SENDER_UNRESOLVED
        if (self.tier1[ATTEST_UNVERIFIED] or self.tier2[ATTEST_UNVERIFIED]
                or self.beacon_malformed or self.announce_unverified):
            return REASON_FAILED
        # A key is installed and attestation was expected. Nothing arrived,
        # or nothing recent did: a downgrade, not a clear stream.
        if not self.tier1_seen:
            if self.window is None:
                return REASON_NO_TIER_I
            # Tier II only: its own last window, and only while the next one
            # could still be on its way (radiant_sec_compat.c, D2-2).
            if self.t2_last_ok_t is None:
                return REASON_NO_TIER_II
            return None if self.fresh(now) else REASON_STALE
        if self.t1_last_ok_t is None:
            return REASON_NO_TIER_I
        if not self.fresh(now):
            return REASON_STALE
        if self.window is not None and self.t2_last_ok_t is None:
            return REASON_NO_TIER_II
        return None

    def verdict(self, now: float | None = None) -> str:
        return ATTEST_VERIFIED if self.reason(now) is None \
            else ATTEST_UNVERIFIED

    def summary(self, now: float | None = None) -> dict:
        delivered = self.tier1[ATTEST_VERIFIED] + self.tier1[ATTEST_UNVERIFIED]
        now = self._now(now)
        reason = self.reason(now)
        return {
            "verdict": ATTEST_VERIFIED if reason is None
            else ATTEST_UNVERIFIED,
            # The counters below are cumulative and historical. `fresh` is
            # the freshness rule alone at `now`; `reason` is the whole
            # verdict's (failures, sender, requested tier, freshness).
            "fresh": self.fresh(now),
            "reason": reason,
            "now_s": now,
            "interval_s": self.interval_s,
            "sender": {
                "wildcard": self.wildcard,
                "device_number": self.devnum,
                "unattributed": self.unattributed,
                "no_channel_id": self.no_channel_id,
                "changes": self.sender_changes,
                "other_senders": sorted(self.other_senders),
            },
            "epoch": self.epoch,
            "epoch_wraps": self.wraps,
            "beacon_frames": self.beacon_frames,
            "beacon_malformed": self.beacon_malformed,
            "key_group_hint_matches": self.hint_matches,
            # Attestation page numbers that failed before the sender claimed
            # compat: another vendor's pages, not failures.
            "claimed": self.claimed,
            "foreign": self.foreign,
            "beacon": None if self.beacon is None else {
                "version": self.beacon.version,
                "attest_available": self.beacon.attest_available,
                "private_available": self.beacon.private_available,
                "policy": self.beacon.policy,
                "window": self.beacon.window,
                "pending_switch": self.beacon.pending_switch,
                "target_device_type": self.beacon.target_device_type,
                "target_device_number": self.beacon.target_device_number,
                "target_period": self.beacon.target_period,
            },
            "tier_i": {
                "verdict": self.tier_verdict(1, now),
                "last_verified_s": self.t1_last_ok_t,
                "verified": self.tier1[ATTEST_VERIFIED],
                "unverified": self.tier1[ATTEST_UNVERIFIED],
                "lost": self.tier1[ATTEST_LOST],
                "replays": self.tier1["replay"],
                # The claim the tier exists for, as a number: of pages
                # DELIVERED, how many verified. Loss must not move this one.
                "verified_of_delivered": (
                    self.tier1[ATTEST_VERIFIED] / delivered
                    if delivered else None),
            },
            "tier_ii": {
                "verdict": self.tier_verdict(2, now),
                "last_verified_s": self.t2_last_ok_t,
                "window": self.window,
                "verified": self.tier2[ATTEST_VERIFIED],
                "unverified": self.tier2[ATTEST_UNVERIFIED],
                "lost": self.tier2[ATTEST_LOST],
                "replays": self.tier2["replay"],
            },
            "announce": {
                "verified": self.announce_verified,
                "unverified": self.announce_unverified,
                "unchecked": self.announce_unchecked,
            },
        }


def no_channel_id_at_all(attestation: dict) -> bool:
    """A keyed wildcard that never resolved because not one payload carried
    the extended channel id (as opposed to a wrong device type)."""
    sender = attestation.get("sender") or {}
    return bool(sender.get("wildcard")
                and sender.get("device_number") is None
                and sender.get("unattributed")
                and sender.get("no_channel_id") == sender.get("unattributed"))


def enable_extended_messages(dev, reader) -> bool:
    """0x6E LIB_CONFIG for every extended field; warns if refused.

    0x80 ENABLE_CHANNEL_ID, 0x40 ENABLE_RSSI, 0x20 ENABLE_RX_TIMESTAMP.
    Without the channel id, broadcasts arrive anonymous - and a keyed
    wildcard can never learn its sender. The other two cost this project a
    lot by not being asked for: RSSI tells a collision from a fade, and the
    receive timestamp is the radio's own 32 kHz clock, the only one here
    that isn't Windows'. Not worth aborting over - every measurement has a
    host-clock fallback, and a keyed wildcard fails closed on its own.
    """
    ok = command(dev, reader, MESG_ANTLIB_CONFIG_ID,
                 bytes([0x00, LIB_CONFIG_ALL_EXT_FIELDS]),
                 "extended messages")
    if not ok:
        print("  ! receiver refused extended messages: broadcasts will "
              "arrive without a channel id, so a --compat-key wildcard "
              "channel cannot resolve its sender and will be UNVERIFIED")
    return ok


def reacquire_from_intervals(intervals: list[float],
                             dropout_s: float) -> float | None:
    """Time to re-acquire after a staged dropout: the worst gap, minus the
    dropout itself.

    `intervals` is `ChannelAnalyzer.intervals`. A staged --expect-dropout
    SECONDS closes the channel for exactly `dropout_s`, so the widest gap in
    the run is that dropout plus however long the receiver took to notice the
    channel reopened; every other gap is ordinary jitter and far smaller.
    Taking the max rather than searching for "the" dropout gap keeps this
    correct with no knowledge of when the dropout happened, only that it did.

    None with no intervals (a channel that heard at most one packet has no
    gap at all).
    """
    if not intervals:
        return None
    return max(intervals) - dropout_s


class ChannelAnalyzer:
    """Decodes one channel's stream and accumulates evidence about it.

    Live capture and replay both go through here, so a bug found on the bench
    can be reproduced from a saved file and vice versa - the point of --record.
    """

    def __init__(self, name: str, device_type: int, period: int,
                 expect_watts: float | None, expect_rpm: float | None,
                 wheel_circ_m: float, compat: CompatVerifier | None = None,
                 expect_bpm: float | None = None, channel: int | None = None,
                 device_number: int = 0, dropout_s: float | None = None):
        self.name = name
        self.device_type = device_type
        self.period = period

        # Receive channel and sensor this stream came from - unused by the
        # analysis, needed only to LABEL derive()'s per-channel figures. None
        # on --replay unless paired via --channel/--device-number.
        self.channel = channel
        self.device_number = device_number
        self.period_s = period / ANT_TICKS_PER_S
        self.expect_watts = expect_watts
        self.expect_rpm = expect_rpm
        self.expect_bpm = expect_bpm
        self.wheel_circ_m = wheel_circ_m

        # --expect-dropout SECONDS: a staged close/reopen (apps/sim's
        # ANT_SIM_DROPOUT_EVERY_S/_S). None normally; set, it's subtracted from
        # summary()'s expected-packet count, excludes the reopen's retransmit
        # from _feed_power_std()'s disqualifier, and is the D below.
        self.dropout_s = dropout_s

        # Set by main() after listen() returns. None on --replay and under
        # --expect-dropout (which measures re-acquisition, not this).
        self.time_to_first_packet_s: float | None = None

        # None means no key, which is the state that must keep reporting CLEAR.
        self.compat = compat
        if compat is not None and compat.period_s is None:
            # Tier II's freshness horizon is N messages at this period.
            compat.period_s = self.period_s
        self.attest_outcomes = Counter()

        # Device type 0x78 byte 0's high bit is the page-change toggle, not
        # part of the page number, or every page histograms under two.
        self.page_mask = (ap.HR_PAGE_NUMBER_MASK
                          if device_type == ap.HRM_DEVICE_TYPE else 0xFF)
        self.hr_baseline: dict | None = None
        self.bpm_samples: list[float] = []

        self.packets = 0
        self.first_t: float | None = None
        self.last_t: float | None = None
        self.intervals: list[float] = []

        # Same two quantities, measured by the radio not the host. Empty on
        # --replay and on any dongle refusing ENABLE_RSSI/ENABLE_RX_TIMESTAMP.
        self.rssi_samples: list[int] = []
        self.radio_intervals: list[float] = []
        self._last_rx_ticks: int | None = None

        self.pages = Counter()
        self.messages_since_common: int | None = None
        self.common_gaps: list[int] = []
        self.common_pages_seen = Counter()

        self.violations: list[str] = []
        self.violation_count = 0
        self.wraps = Counter()

        # A transmitter can be alive on the air and dead as a sensor: every
        # packet identical, counter frozen. Only this notices.
        self.event_comparisons = 0
        self.event_advances = 0

        # Loss measured against the transmitter's own counter, not the wall
        # clock (only an estimate). Valid only where the counter steps once
        # per message, not per pedal stroke - summary() requires proof it
        # never stood still. Even two per-message transmitters disagree what
        # "a message" means (sdk-ant: only page 0x10; ant_sim.py: every
        # transmission), so the convention is inferred, not assumed, by
        # counting common pages between page 0x10 packets.
        self.std_event_pairs = 0
        self.std_event_span = 0
        self.std_event_still = 0
        self.std_votes_per_page = 0
        self.std_votes_per_message = 0
        self.std_common_seen = 0
        self._common_since_std = 0

        self.power_samples: list[float] = []
        self.cadence_samples: list[float] = []
        self.speed_samples: list[float] = []

        # One baseline per page, not per channel: 0x11/0x12 are independent
        # series sharing a channel; differencing them is plausible garbage.
        self.torque_baseline: dict[int, dict] = {}
        self.std_baseline: dict | None = None
        self.tq_freq_baseline: dict | None = None
        self.csc_baseline: dict | None = None

        # Device type 0x60: schema not known in advance - learned from the
        # node's page 0x00. Until complete, data pages are counted, not decoded.
        self.tlm_rx = ap.TlmDescriptorRx()
        self.tlm_desc: ap.TlmDescriptor | None = None
        self.tlm_schema_changes = 0
        # The descriptor authentication frame's verdict, for a set announcing
        # X_CONF/X_AUTH: DESC_AUTHENTICATED, DESC_FAILED, or DESC_NO_KEY when
        # this run holds no key. For a plain descriptor, DESC_PLAIN when this
        # run holds the key (refused) and None when it does not.
        self.tlm_auth: str | None = None
        self.tlm_auth_epoch: int | None = None
        self.tlm_data_before_schema = 0
        self.tlm_data_decoded = 0
        # Data pages under a sealed (X_CONF/X_AUTH) schema: counted, never
        # decoded. Without the secured receive path they are ciphertext or
        # unauthenticated bytes, and decoding them reports forged data as clean.
        self.tlm_data_sealed = 0
        self.tlm_baseline: dict[int, dict] = {}   # per data page; see above

        # Device type 0x60's exact loss. A data page's byte [1] is the SLOT
        # index (docs/radiant-telemetry.md section 6), advanced every slot
        # whatever it carried, so between two data pages the counter delta is
        # the slots that passed: delta - 1 - (packets heard in between) of
        # them were lost. A pair that heard MORE than the delta allows means
        # the counter is not a slot index (a node from before the rule, which
        # counted data pages only), and withholds the figure.
        self.tlm_slot_pairs = 0
        self.tlm_slot_span = 0
        self.tlm_slot_missed = 0
        self.tlm_slot_overheard = 0
        # Pairs whose counter advanced by MORE slots than the wall clock
        # allows between the two packets: a host-driven master that refills
        # twice advances the counter for a slot that never goes out. Those
        # slots read as lost, so the figure is then an upper bound.
        self.tlm_slot_inflated = 0
        self._tlm_last_counter: int | None = None
        self._tlm_last_packet = 0
        self._tlm_last_t: float | None = None

    # -- helpers ---------------------------------------------------------

    def _violation(self, message: str) -> None:
        self.violation_count += 1
        if len(self.violations) < 20:
            self.violations.append(message)

    def _note_wrap(self, field: str, now: int, before: int) -> None:
        if now < before:
            self.wraps[field] += 1

    def _note_event(self, advanced: bool) -> None:
        self.event_comparisons += 1
        if advanced:
            self.event_advances += 1

    # -- ingestion -------------------------------------------------------

    def _offgrid(self, intervals: list[float]) -> float | None:
        """How far packets land from the slot grid, ignoring how many slots.

        The plain stddev of the intervals is not a timing measurement: one
        lost packet turns a 250 ms interval into a 500 ms one, and that single
        outlier dwarfs everything the clock is doing - six losses in 1200
        packets put the stddev at 17 ms by themselves, which is why the
        jitter figure has always moved in lockstep with the loss figure.

        Subtracting the nearest whole number of periods removes the count and
        leaves the error. Measuring it on both clocks shows the difference is
        entirely this host: the radio's own answer here is under a tick.
        """
        if len(intervals) < 2 or self.period_s <= 0:
            return None
        return statistics.pstdev(
            d - round(d / self.period_s) * self.period_s for d in intervals)

    def _feed_radio(self, radio: dict | None) -> None:
        """Record what the radio said about a packet, if it said anything.

        The receive timestamp is 16 bits of a 32768 Hz counter, so it rolls
        every two seconds. Nothing here reconstructs the high bits: a masked
        subtraction is right whenever the real gap is under two seconds, and
        the host clock - crude as it is - is easily good enough to say when it
        is not. A gap that long is eight consecutive lost slots, which belongs
        in the loss figure and not in a jitter sample taken across a counter
        that wrapped an unknown number of times.
        """
        if not radio:
            self._last_rx_ticks = None
            return

        if "rssi_dbm" in radio:
            self.rssi_samples.append(radio["rssi_dbm"])

        ticks = radio.get("rx_ticks")
        if ticks is None:
            self._last_rx_ticks = None
            return
        if (self._last_rx_ticks is not None and self.intervals
                and self.intervals[-1] < 0.95 * TICK_WRAP_S):
            self.radio_intervals.append(
                ((ticks - self._last_rx_ticks) & 0xFFFF) / ANT_TICKS_PER_S)
        self._last_rx_ticks = ticks

    def feed(self, t: float, payload: bytes, radio: dict | None = None) -> None:
        if len(payload) < 8:
            self._violation(f"payload of {len(payload)} bytes, expected 8")
            return
        payload = bytes(payload[:8])

        self.packets += 1
        if self.first_t is None:
            self.first_t = t
        else:
            self.intervals.append(t - self.last_t)
        self.last_t = t

        self._feed_radio(radio)

        if self.device_type == ap.BSC_COMBINED_DEVICE_TYPE:
            # No page number in this page at all, so there is nothing to
            # histogram and no common pages to expect.
            self._feed_csc(payload)
            return

        if self.compat is not None and not self._compat_feed(t, payload,
                                                             radio):
            # Not attributable to the keyed sender: counted as a packet
            # above, and nothing more - no schema, no samples.
            return

        page = payload[0] & self.page_mask
        self.pages[page] += 1

        if page in (ap.PAGE_COMMON_MANUFACTURER, ap.PAGE_COMMON_PRODUCT):
            self.common_pages_seen[page] += 1
            self._common_since_std += 1
            if self.messages_since_common is not None:
                self.common_gaps.append(self.messages_since_common)
            self.messages_since_common = 0
            return

        if page in ap.COMPAT_PAGES:
            # Interleaved rather than data, landing between two data pages
            # like a common page. The exact-loss heuristic must count it: a
            # transmitter whose counter steps once per MESSAGE steps it here
            # too, and not counting it reads the step as a lost data page -
            # a 1.2 % phantom loss, the compat layer's own airtime cost
            # reported as a fault. Does not reset the common-page cycle.
            self._common_since_std += 1

        if self.messages_since_common is not None:
            self.messages_since_common += 1
        elif self.packets > COMMON_PAGE_LIMIT:
            # Nothing common has arrived yet and the limit is already past.
            # Start counting so the gap is reported once one does show up.
            self.messages_since_common = 0

        # Device type first, page second - the rule ap.decode_page() states.
        # FE-C's and SDM's page 0x10 (and FE-C's 0x11/0x12) collide with
        # bicycle power's, and routing them by page alone read a treadmill's
        # constant equipment-type byte as the power event count: a false
        # liveness FAIL, a false continuity FAIL and a 13843 W "reading".
        # Any other device type is histogrammed above and decoded no further.
        if self.device_type == ap.HRM_DEVICE_TYPE:
            self._feed_hr(payload)
        elif self.device_type == ap.RADIANT_TLM_DEVICE_TYPE:
            self._feed_telemetry(t, payload)
        elif self.device_type == ap.FEC_DEVICE_TYPE:
            self._feed_fec(payload)
        elif self.device_type == ap.BPWR_DEVICE_TYPE:
            if page == ap.PAGE_POWER_STANDARD:
                self._feed_power_std(payload)
            elif page in (ap.PAGE_POWER_WHEEL_TORQUE,
                          ap.PAGE_POWER_CRANK_TORQUE):
                self._feed_power_torque(payload)
            elif page == ap.PAGE_POWER_TORQUE_FREQ:
                self._feed_power_torque_freq(payload)

    def _compat_feed(self, t: float, payload: bytes,
                     radio: dict | None) -> bool:
        """Feed the verifier; False when the payload is not accepted.

        A keyed wildcard learns its sender from the extended channel id that
        arrives with each payload (listen() asks for it with
        LIB_CONFIG_ALL_EXT_FIELDS). It binds to the first payload carrying
        one of this channel's device type, and from then on accepts only that
        sender. A payload with no channel id cannot be attributed, so it is
        refused rather than guessed at; one from a second sender (the
        wildcard reacquired another sensor) is refused and fails the stream.
        A pinned channel's verifier is bound from the start.
        """
        compat = self.compat
        if compat.wildcard:
            radio = radio or {}
            if "device_number" not in radio:
                compat.no_channel_id += 1
            sender = radio.get("device_number")
            if (not sender
                    or radio.get("device_type") != (self.device_type & 0x7F)):
                compat.unattributed += 1
                return False
            if not compat.resolved:
                compat.bind(sender)
            elif sender != compat.devnum:
                self.attest_outcomes[compat.sender_changed(sender)] += 1
                return False
        outcome = compat.feed(payload, t)
        if outcome is not None:
            self.attest_outcomes[outcome] += 1
        return True

    # -- the RadiANT telemetry envelope, device type 0x60 -----------------

    def _tlm_take(self) -> ap.TlmDescriptor:
        """Decode the assembled set and judge its authentication frame.

        A sealed set (X_CONF/X_AUTH) decodes without a key - identity, period
        and schema are learned either way - and is verified only when this run
        holds the compat key: the root, this channel's device number for both
        the on-air and provisioned numbers (as CompatVerifier derives), and a
        forward search from --epoch. Without the key the verdict is "no key",
        which is not the same as unauthenticated.

        With the key, a wholly plain set is refused (DESC_PLAIN, a violation,
        no data decoded against it): it is nothing the key can verify, and
        the firmware's keyed take refuses it the same way.
        """
        if self.compat is None:
            schema = self.tlm_rx.take()
            self.tlm_auth = (None if not schema.flags
                             & (ap.TLM_FLAG_X_CONF | ap.TLM_FLAG_X_AUTH)
                             else DESC_NO_KEY)
            return schema
        auth = ap.TlmDescAuth(k_root=self.compat.root,
                              devnum=self.compat.devnum,
                              base_devnum=self.compat.devnum)
        schema, epoch = self.tlm_rx.take(auth, from_epoch=self.compat.epoch)
        if not schema.flags & ap.TLM_FLAG_TRANSFORM_MASK:
            # take(auth) came back keyed and unauthenticated, so
            # may_decode_data already refuses its data; say why.
            self.tlm_auth = DESC_PLAIN
            self._violation("descriptor set is PLAIN while this run holds "
                            "the node's key: refused - a keyed receiver "
                            "takes no schema it cannot verify, or a peer "
                            "without the key could relabel the node's "
                            "genuine data pages. (--compat-key applies to "
                            "every telemetry channel in this run, so a "
                            "genuinely plain node is flagged too: analyse "
                            "it in a run without the key)")
        elif not schema.flags & (ap.TLM_FLAG_X_CONF | ap.TLM_FLAG_X_AUTH):
            # Reserved transform bits only: may_decode_data refuses the
            # data, and the data path says so.
            self.tlm_auth = None
        elif schema.authenticated:
            self.tlm_auth = DESC_AUTHENTICATED
            self.tlm_auth_epoch = epoch
        else:
            self.tlm_auth = DESC_FAILED
            self._violation("descriptor authentication frame FAILED: no "
                            f"epoch from {self.compat.epoch} to "
                            f"{self.compat.epoch + ap.TLM_AUTH_EPOCH_SPAN} "
                            "verifies under this key - a forged or replayed "
                            "schema, a wrong key, or a stale --epoch")
        return schema

    def _feed_telemetry(self, t: float, payload: bytes) -> None:
        """Learn the schema from the node, then check its accumulators.

        Nothing about this node is known in advance - not its fields, widths,
        or pages used. Everything below decodes against a descriptor that
        arrived on the air, so this assembles one first and declines to
        decode until it has one.
        """
        page = payload[0]

        if page == ap.PAGE_TLM_DESCRIPTOR:
            try:
                complete = self.tlm_rx.feed(payload)
            except ValueError as error:
                self._violation(f"descriptor frame: {error}")
                return
            if not complete:
                return
            try:
                schema = self._tlm_take()
            except ValueError as error:
                self._violation(f"descriptor set: {error}")
                return
            if (self.tlm_desc is not None
                    and schema.schema_id != self.tlm_desc.schema_id):
                # A new schema renumbers every field offset, so baselines held
                # against the old one now compare two layouts - drop them.
                self.tlm_schema_changes += 1
                self.tlm_baseline = {}
            self.tlm_desc = schema
            return

        if not ap.PAGE_TLM_DATA_FIRST <= page <= ap.PAGE_TLM_DATA_LAST:
            # A command, reserved, or vendor-private page - ignored, not guessed.
            return

        # Byte [1] is in the clear and in the same place on every data page,
        # schema or not, so slots are counted before the schema is known.
        self._count_tlm_slots(payload[1], t)

        if self.tlm_desc is None:
            # Counted, not decoded: a receiver joining mid-stream may see
            # data before a schema; inventing one is the failure this
            # envelope exists to prevent.
            self.tlm_data_before_schema += 1
            return

        sealed = bool(self.tlm_desc.flags
                      & (ap.TLM_FLAG_X_CONF | ap.TLM_FLAG_X_AUTH))
        if sealed:
            self.tlm_data_sealed += 1

        if not self.tlm_desc.may_decode_data:
            # Fail closed: a reserved transform bit, or a sealed schema whose
            # authentication frame did not verify (or could not be checked).
            if self.tlm_auth == DESC_PLAIN:
                self._violation("the node's schema arrived plain under a "
                                "key; its data pages must not be decoded "
                                "against it")
            elif self.tlm_auth in (DESC_NO_KEY, DESC_FAILED):
                self._violation(f"the node's schema is sealed and its "
                                f"descriptor is {self.tlm_auth}; its data "
                                "pages must not be decoded against it")
            else:
                self._violation("the node announced a transform this "
                                "receiver does not implement; its data "
                                "pages are not decodable and must not be "
                                "decoded")
            return

        if sealed:
            # may_decode_data vouches for the schema only; the per-packet gate
            # (decrypt, verify) is the secured receive path's job and this tool
            # has none. Slots were counted above (byte [1] is in the clear).
            return

        try:
            got = ap.decode_tlm_data(self.tlm_desc, payload)
        except ValueError as error:
            self._violation(f"data page 0x{page:02X}: {error}")
            return
        self.tlm_data_decoded += 1

        before = self.tlm_baseline.get(page)
        self.tlm_baseline[page] = {"t": t, "counter": got["counter"],
                                   "values": got["values"]}
        if before is None:
            return

        d_counter = ap.delta_u8(got["counter"], before["counter"])
        self._note_wrap(f"counter(0x{page:02X})", got["counter"],
                        before["counter"])
        self._note_event(d_counter != 0)

        if d_counter == 0:
            # The counter is the slot index, so two packets sharing one are
            # one slot's body sent twice - a host-driven master resending its
            # buffer when a refill missed a slot - and must be identical. (A
            # sparse node's repeats are consecutive slots: consecutive
            # counters, not equal ones.)
            if got["values"] != before["values"]:
                self._violation(
                    f"page 0x{page:02X}: two packets share counter "
                    f"{got['counter']} and carry different values")
            return

        for field in self.tlm_desc.fields:
            if field.page != page or not field.accumulate:
                continue
            name = f"field {field.id} (0x{field.type:02X})"
            now = got["values"][field.id]
            was = before["values"][field.id]
            span = 1 << field.width
            delta = (now - was) % span
            self._note_wrap(name, now, was)

            # An accumulator differenced IN ITS OWN WIDTH can never be
            # negative, so the only thing a delta can be wrong about is size -
            # and a delta past half the field's range is what a reset, a
            # restart, or a subtraction done after widening to int looks like.
            # That last one is the failure section 5 warns about: correct for
            # hours, then one absurd sample per wrap, easy to dismiss as noise.
            if delta > span // 2:
                self._violation(
                    f"page 0x{page:02X} {name}: accumulator advanced by "
                    f"{delta} in {field.width} bits over {d_counter} slot(s), "
                    "which is more than half its range")

        self._check_tlm_integral(t, page, got, before, d_counter)

    def _count_tlm_slots(self, counter: int, t: float) -> None:
        """One data page's share of 0x60's exact loss; see __init__."""
        last = self._tlm_last_counter
        last_t = self._tlm_last_t
        heard_between = self.packets - self._tlm_last_packet - 1
        self._tlm_last_counter = counter
        self._tlm_last_packet = self.packets
        self._tlm_last_t = t
        if last is None:
            return
        d_slots = ap.delta_u8(counter, last)
        if d_slots == 0:
            # One slot heard twice (a resent buffer), not a slot that passed.
            return
        missed = d_slots - 1 - heard_between
        if missed < 0:
            self.tlm_slot_overheard += 1
            return
        if (missed > 0 and last_t is not None and self.period_s > 0
                and d_slots > (t - last_t) / self.period_s + 0.5):
            # More counter steps than slots that elapsed, and the surplus read
            # as loss. Only a pair that counts something lost can inflate the
            # figure, so a late or doubled-up frame (host stall, two frames
            # with one timestamp) that makes dt look short is ignored when
            # nothing was counted lost. Half a slot of margin; a stall of more
            # than half a period on a pair that also lost a slot can still
            # false-label it, which only makes the label conservative.
            self.tlm_slot_inflated += 1
        self.tlm_slot_pairs += 1
        self.tlm_slot_span += d_slots
        self.tlm_slot_missed += missed

    def _check_tlm_integral(self, t: float, page: int, got: dict, before: dict,
                            d_counter: int) -> None:
        """Check an accumulator against its instantaneous partner.

        Section 5's rule - "anything integrable is published as an
        accumulating field ... the accumulator is authoritative" - makes this
        possible without knowing anything about the node: section 7 fixes
        which accumulating type is which instantaneous type's integral, so a
        receiver looks the pair up in the vocabulary. This is the generic form
        of what _feed_power_std does for page 0x10's acc_power/inst_power.

        Only pairs on the SAME page are checked (only those share a
        timestamp), and only where the accumulator is literally the time
        integral in canonical SI units - the rest would need a constant this
        receiver would have to invent.
        """
        dt = t - before["t"]
        if dt <= 0.0:
            return

        for inst in self.tlm_desc.fields:
            partner_type = ap.TLM_TIME_INTEGRAL_PARTNER.get(inst.type)
            if partner_type is None or inst.page != page or inst.accumulate:
                continue
            for acc in self.tlm_desc.fields:
                if (acc.page != page or acc.type != partner_type
                        or not acc.accumulate):
                    continue
                span = 1 << acc.width
                delta = (got["values"][acc.id] - before["values"][acc.id]) % span
                implied = (delta * (10.0 ** acc.exponent)) / dt
                actual = ap.tlm_value_si(inst, got["values"][inst.id])
                tolerance = max(15.0, 0.35 * abs(actual))
                if abs(implied - actual) > tolerance:
                    self._violation(
                        f"page 0x{page:02X}: field {acc.id} accumulated "
                        f"{implied:.1f} per second over {dt:.3f} s, while "
                        f"field {inst.id} reports {actual:.1f} - the "
                        "accumulator and its instantaneous partner disagree")

    def _feed_power_std(self, payload: bytes) -> None:
        got = ap.decode_power_std(payload)
        if got["inst_power"] != ap.INVALID_U16:
            self.power_samples.append(float(got["inst_power"]))
        if got["cadence"] is not None:
            self.cadence_samples.append(float(got["cadence"]))

        before = self.std_baseline
        self.std_baseline = got
        if before is None:
            # Common pages that arrived before the first page 0x10 sit outside
            # every pair, so they are not evidence about the counter.
            self._common_since_std = 0
            return

        d_event = ap.delta_u8(got["event_count"], before["event_count"])
        d_acc = ap.delta_u16(got["acc_power"], before["acc_power"])
        self._note_wrap("event_count", got["event_count"],
                        before["event_count"])
        self._note_wrap("acc_power", got["acc_power"], before["acc_power"])
        self._note_event(d_event != 0)

        # The transmitter's convention is voted pair by pair: a clean pair
        # with c common pages between its two page 0x10 packets shows
        # d_event == 1 if the counter ignores common pages, or 1 + c if it
        # counts every message; a pair with loss abstains. Run totals instead
        # would be wrong - counter-over-packets conflates common pages with
        # lost ones, and at a few hundred packets they're the same size (a
        # 300 s run here flipped its verdict once loss crossed 20 packets).
        c = self._common_since_std
        if c > 0:
            if d_event == 1:
                self.std_votes_per_page += 1
            elif d_event == 1 + c:
                self.std_votes_per_message += 1

        self.std_event_pairs += 1
        self.std_event_span += d_event
        self.std_common_seen += c
        self._common_since_std = 0
        if d_event == 0:
            # A reopen after a staged dropout retransmits the held state on
            # purpose, not from a stuck sensor. The tell is the gap before
            # this pair: an ordinary still packet arrives a period apart, a
            # reopen's not until the dropout has elapsed. Excluding it keeps
            # one staged dropout from disqualifying "loss (exact)".
            gap = self.intervals[-1] if self.intervals else 0.0
            reopen_retransmit = (self.dropout_s is not None
                                 and gap >= 0.5 * self.dropout_s)
            if not reopen_retransmit:
                self.std_event_still += 1

        if d_event == 0:
            if d_acc != 0:
                self._violation(
                    f"page 0x10: accumulated power advanced by {d_acc} with no "
                    "new event")
            return

        # The accumulator sums the instantaneous values, so its delta over the
        # event count is average power - it must agree or a field is wrong.
        implied = d_acc / d_event
        inst = got["inst_power"]
        tolerance = max(15.0, 0.35 * max(inst, 1))
        if abs(implied - inst) > tolerance:
            self._violation(
                f"page 0x10: accumulated power implies {implied:.0f} W over "
                f"{d_event} event(s), instantaneous says {inst} W")

    def _feed_power_torque(self, payload: bytes) -> None:
        got = ap.decode_power_torque(payload)
        page = got["page"]
        if got["cadence"] is not None:
            self.cadence_samples.append(float(got["cadence"]))

        before = self.torque_baseline.get(page)
        self.torque_baseline[page] = got
        if before is None:
            return

        d_event = ap.delta_u8(got["event_count"], before["event_count"])
        d_period = ap.delta_u16(got["acc_period"], before["acc_period"])
        d_torque = ap.delta_u16(got["acc_torque"], before["acc_torque"])
        self._note_wrap(f"acc_period(0x{page:02X})", got["acc_period"],
                        before["acc_period"])
        self._note_wrap(f"acc_torque(0x{page:02X})", got["acc_torque"],
                        before["acc_torque"])
        self._note_wrap(f"event_count(0x{page:02X})", got["event_count"],
                        before["event_count"])
        self._note_event(d_event != 0)

        if d_event == 0:
            if d_period != 0 or d_torque != 0:
                self._violation(
                    f"page 0x{page:02X}: accumulators advanced "
                    f"(period +{d_period}, torque +{d_torque}) with no new "
                    "event")
            return

        if d_period == 0:
            self._violation(
                f"page 0x{page:02X}: {d_event} new event(s) with no elapsed "
                "period - power is not recoverable from this pair")
            return

        watts = ap.power_from_torque(d_torque, d_period)
        if watts > 3000.0:
            self._violation(
                f"page 0x{page:02X}: {watts:.0f} W is not a bicycle - a delta "
                "was taken in the wrong width or against the wrong series")
            return
        self.power_samples.append(watts)

    def _feed_power_torque_freq(self, payload: bytes) -> None:
        got = ap.decode_power_torque_freq(payload)
        before = self.tq_freq_baseline
        self.tq_freq_baseline = got
        if before is None:
            return

        d_event = ap.delta_u8(got["event_count"], before["event_count"])
        d_time = ap.delta_u16(got["time_stamp"], before["time_stamp"])
        d_ticks = ap.delta_u16(got["torque_ticks"], before["torque_ticks"])
        self._note_wrap("time_stamp", got["time_stamp"], before["time_stamp"])
        self._note_wrap("torque_ticks", got["torque_ticks"],
                        before["torque_ticks"])
        self._note_event(d_event != 0)

        if d_event == 0:
            if d_time != 0 or d_ticks != 0:
                self._violation(
                    "page 0x20: time or ticks advanced with no new event")
            return
        if d_time == 0:
            self._violation("page 0x20: new event with no elapsed time stamp")
            return
        if got["slope_tenth_nm_hz"] == 0:
            self._violation("page 0x20: slope of zero, torque is undefined")
            return

        watts = ap.power_from_torque_freq(d_event, d_time, d_ticks,
                                          got["slope_tenth_nm_hz"])
        if 0.0 <= watts <= 3000.0:
            self.power_samples.append(watts)
        else:
            self._violation(f"page 0x20: {watts:.0f} W is not a bicycle")

    def _feed_fec(self, payload: bytes) -> None:
        """Fitness equipment, device type 0x11: what the pages carry, no more.

        Speed from page 0x10 and power/cadence from page 0x19 (a trainer; a
        treadmill sends 0x13 instead and so reports no power at all). No
        liveness, continuity or exact-loss evidence is collected: those are
        tuned to bicycle power's counters, and page 0x19's own event count
        would need its own rules before it could feed them.
        """
        page = payload[0]
        if page == ap.PAGE_FEC_GENERAL:
            got = ap.decode_fec_general(payload)
            if got["speed_valid"]:
                self.speed_samples.append(got["speed_mm_s"] / 1000.0)
        elif page == ap.PAGE_FEC_TRAINER:
            got = ap.decode_fec_trainer(payload)
            if got["power_valid"]:
                self.power_samples.append(float(got["inst_power"]))
            if got["cadence"] is not None:
                self.cadence_samples.append(float(got["cadence"]))

    def _feed_hr(self, payload: bytes) -> None:
        """Heart rate, device type 0x78.

        Bytes [4..7] are the same on every page, so the accumulator pair is
        checked without caring which page arrived - the property that lets a
        background rotation and an inserted RadiANT page cost a receiver
        nothing. An unknown page number is skipped here exactly as a legacy
        receiver skips one - the additive-page mechanism, seen from the
        receiving end.
        """
        page = payload[0] & ap.HR_PAGE_NUMBER_MASK
        if page not in ap._HR_DECODERS:
            return
        got = ap.decode_hr(payload)

        before = self.hr_baseline
        self.hr_baseline = got
        if before is None:
            return

        d_beats = ap.delta_u8(got["beat_count"], before["beat_count"])
        d_time = ap.delta_u16(got["event_time"], before["event_time"])
        self._note_wrap("beat_count", got["beat_count"], before["beat_count"])
        self._note_wrap("hr_event_time", got["event_time"],
                        before["event_time"])
        self._note_event(d_beats != 0)

        if d_beats == 0:
            if d_time != 0:
                self._violation(f"0x78: event time advanced by {d_time} with "
                                "no new heartbeat")
            return
        if d_time == 0:
            self._violation(f"0x78: {d_beats} heartbeat(s) with no elapsed "
                            "event time")
            return
        self.bpm_samples.append(ap.heart_rate_bpm_from(d_beats, d_time))

    def _feed_csc(self, payload: bytes) -> None:
        got = ap.decode_bsc_combined(payload)
        before = self.csc_baseline
        self.csc_baseline = got
        if before is None:
            return

        d_cad_t = ap.delta_u16(got["cad_event_time"], before["cad_event_time"])
        d_cad_r = ap.delta_u16(got["cad_revs"], before["cad_revs"])
        d_spd_t = ap.delta_u16(got["spd_event_time"], before["spd_event_time"])
        d_spd_r = ap.delta_u16(got["spd_revs"], before["spd_revs"])
        self._note_wrap("cad_event_time", got["cad_event_time"],
                        before["cad_event_time"])
        self._note_wrap("cad_revs", got["cad_revs"], before["cad_revs"])
        self._note_wrap("spd_event_time", got["spd_event_time"],
                        before["spd_event_time"])
        self._note_wrap("spd_revs", got["spd_revs"], before["spd_revs"])
        self._note_event(d_cad_r != 0 or d_spd_r != 0)

        for what, d_t, d_r in (("cadence", d_cad_t, d_cad_r),
                               ("speed", d_spd_t, d_spd_r)):
            if d_r == 0:
                if d_t != 0:
                    self._violation(
                        f"0x79 {what}: event time advanced by {d_t} with no "
                        "new revolution")
                continue
            if d_t == 0:
                self._violation(
                    f"0x79 {what}: {d_r} revolution(s) with no elapsed event "
                    "time")
                continue
            if what == "cadence":
                self.cadence_samples.append(ap.cadence_rpm_from(d_r, d_t))
            else:
                self.speed_samples.append(
                    ap.speed_mps_from(d_r, d_t, self.wheel_circ_m))

    # -- results ---------------------------------------------------------

    def summary(self, max_loss_pct: float, jitter_factor: float,
                max_error: float | None, now: float | None = None) -> dict:
        """`now` is when the run ended, on the feed clock: the end of the
        listen window or of the capture. Attestation freshness is judged
        there, so a sensor that fell silent goes stale; without it, at this
        channel's last packet."""
        elapsed = ((self.last_t - self.first_t)
                   if self.first_t is not None and self.last_t is not None
                   else 0.0)
        # elapsed/period + 1, not elapsed/period: both the first and last
        # packet received are inside the window. A period of zero means an
        # unknown device type - no count to expect, so say so.
        expected = ((elapsed / self.period_s) + 1.0
                    if elapsed > 0 and self.period_s > 0 else 0.0)
        if self.dropout_s is not None and expected > 0 and self.period_s > 0:
            # A staged dropout's slots don't belong in the denominator - that
            # would be exactly the inflation loss_accounting() exists to
            # catch, applied to a hole this run dug on purpose.
            expected = max(0.0, expected - self.dropout_s / self.period_s)
        loss_pct = (100.0 * (1.0 - self.packets / expected)
                    if expected > 0 else float("nan"))

        reacquire_s = (reacquire_from_intervals(self.intervals, self.dropout_s)
                       if self.dropout_s is not None else None)

        jitter = {
            "n": len(self.intervals),
            "mean_s": statistics.fmean(self.intervals) if self.intervals else None,
            "stdev_s": (statistics.pstdev(self.intervals)
                        if len(self.intervals) > 1 else None),
            "max_s": max(self.intervals) if self.intervals else None,
            "period_s": self.period_s,
            "radio_n": len(self.radio_intervals),
            "offgrid_host_s": self._offgrid(self.intervals),
            "offgrid_radio_s": self._offgrid(self.radio_intervals),
        }

        signal = ({"n": len(self.rssi_samples),
                   "mean_dbm": statistics.fmean(self.rssi_samples),
                   "min_dbm": min(self.rssi_samples),
                   "max_dbm": max(self.rssi_samples)}
                  if self.rssi_samples else None)

        def accuracy(samples, expected_value):
            if not samples:
                return None
            mean = statistics.fmean(samples)
            result = {
                "n": len(samples),
                "mean": mean,
                "min": min(samples),
                "max": max(samples),
            }
            if expected_value is not None:
                result["expected"] = expected_value
                result["mean_abs_error"] = statistics.fmean(
                    abs(s - expected_value) for s in samples)
                result["mean_error"] = mean - expected_value
            return result

        power = accuracy(self.power_samples, self.expect_watts)
        cadence = accuracy(self.cadence_samples, self.expect_rpm)
        speed = accuracy(self.speed_samples, None)
        heart_rate = accuracy(self.bpm_samples, self.expect_bpm)

        # CLEAR means "no key here" and nothing else. A channel with a key
        # installed never reports it, however clean the stream looks.
        # Freshness is judged at the end of the run (`now`), so a sensor
        # that stopped attesting - or stopped altogether - is stale.
        attestation = ({"verdict": ATTEST_CLEAR} if self.compat is None
                       else dict(self.compat.summary(
                           self.last_t if now is None else now),
                                 outcomes=dict(self.attest_outcomes)))

        checks = []

        def check(name: str, ok: bool, detail: str) -> None:
            checks.append({"name": name, "pass": bool(ok), "detail": detail})

        # A SPARSE NODE HAS NO PACKET RATE, so measuring one against a period
        # is the mistake docs/radiant-telemetry.md section 8 warns about: a
        # node sending forty messages a day at a 4 Hz configured period would
        # score 99.9 % loss while working perfectly. The sparse flag is in the
        # descriptor so this is a decision made from data.
        sparse_node = (self.tlm_desc is not None
                       and bool(self.tlm_desc.flags & ap.TLM_FLAG_SPARSE))

        check("packets", self.packets > 0,
              f"{self.packets} received, {expected:.0f} expected over "
              f"{elapsed:.1f} s")
        if sparse_node:
            check("sparse cadence", True,
                  f"{self.packets} transmission(s) in {elapsed:.1f} s from a "
                  f"node announcing sparse mode with a "
                  f"{self.tlm_desc.heartbeat_s} s heartbeat - loss and jitter "
                  "are not measured against a period this node never claimed "
                  "to fill")
        elif self.packets and expected > 0:
            # Resolution matters more than the number on a short run: at ~4 Hz
            # a minute is only 240 packets, so one dropped packet is 0.4 % and
            # two put an otherwise perfect link over a 1 % limit. Judged on the
            # rounded figure that's printed - more precision produces a line
            # reading "2.50 % (limit 2.50 %)" next to FAIL, a broken-looking tool.
            check("loss", round(loss_pct, 2) <= max_loss_pct,
                  f"{loss_pct:.2f} % (limit {max_loss_pct:.2f} %, "
                  f"one packet = {100.0 / expected:.2f} %)")
        if jitter["stdev_s"] is not None and self.period_s > 0 and not sparse_node:
            # On the host clock, deliberately (the USB path is part of what a
            # dongle is) - not a measurement of the link's timing; see _offgrid.
            limit = jitter_factor * self.period_s
            check("jitter", jitter["stdev_s"] <= limit,
                  f"stddev {jitter['stdev_s'] * 1000:.1f} ms, max "
                  f"{jitter['max_s'] * 1000:.1f} ms "
                  f"(limit {limit * 1000:.1f} ms, period "
                  f"{self.period_s * 1000:.1f} ms)")

        check("accumulator continuity", self.violation_count == 0,
              f"{self.violation_count} violation(s)")

        # Exact loss, where the counter allows it. Requiring it to have never
        # stood still proves it steps per message, not per pedal stroke; a
        # real power meter fails that on its first coast and is reported on
        # the wall clock alone.
        exact = None
        if self.std_event_pairs >= 30 and self.std_event_still == 0:
            # The counter stepped std_event_span times; every step that
            # didn't arrive as a packet was lost. What "a packet" means is
            # the vote above; with no votes either way, the readings coincide.
            per_message = self.std_votes_per_message > self.std_votes_per_page
            received = (self.std_event_pairs + self.std_common_seen
                        if per_message else self.std_event_pairs)
            missed = max(0, self.std_event_span - received)
            sent = self.std_event_span
            scope = "message" if per_message else "page 0x10"
            exact = {
                "scope": scope,
                "missed": missed,
                "sent": sent,
                "loss_pct": 100.0 * missed / sent if sent else 0.0,
            }
            check("loss (exact)", round(exact["loss_pct"], 2) <= max_loss_pct,
                  f"{exact['loss_pct']:.2f} % - {missed} of {sent} "
                  f"{scope} message(s) missing, counted from the "
                  f"transmitter's own event counter rather than a clock")
        elif (self.device_type == ap.RADIANT_TLM_DEVICE_TYPE
              and not sparse_node and self.tlm_slot_pairs >= 30
              and self.tlm_slot_overheard == 0):
            # 0x60's counter is the slot index, so this needs no vote: every
            # slot between two data pages that was not heard was lost.
            missed = self.tlm_slot_missed
            sent = self.tlm_slot_span
            upper = self.tlm_slot_inflated > 0
            exact = {
                "scope": (f"slot {ap.LOSS_UPPER_BOUND_SUFFIX}" if upper
                          else "slot"),
                "missed": missed,
                "sent": sent,
                "loss_pct": 100.0 * missed / sent if sent else 0.0,
            }
            check("loss (exact)", round(exact["loss_pct"], 2) <= max_loss_pct,
                  f"{'UPPER BOUND ' if upper else ''}"
                  f"{exact['loss_pct']:.2f} % - {missed} of {sent} slot(s) "
                  "missing, counted from the node's slot counter (byte [1] "
                  "of its data pages) rather than a clock"
                  + (f"; the counter advanced faster than the clock allows "
                     f"on {self.tlm_slot_inflated} pair(s) (a host-driven "
                     "master refilling twice), and those slots are counted "
                     "lost although none was due" if upper else ""))

        if self.event_comparisons:
            # Not a rate threshold - a real sensor at low cadence can go many
            # messages between events; never advancing at all cannot happen.
            check("sensor liveness", self.event_advances > 0,
                  f"the event counter advanced on {self.event_advances} of "
                  f"{self.event_comparisons} packet pairs")

        for label, result, expected_value in (("power", power, self.expect_watts),
                                              ("cadence", cadence, self.expect_rpm)):
            if result is None or expected_value is None:
                continue
            limit = (max_error if max_error is not None
                     else max(5.0, 0.10 * expected_value))
            check(f"{label} accuracy",
                  result["mean_abs_error"] <= limit,
                  f"mean abs error {result['mean_abs_error']:.2f} against "
                  f"{expected_value:.0f} (limit {limit:.2f})")

        if self.device_type == ap.RADIANT_TLM_DEVICE_TYPE:
            # Whether this node is decodable at all: a receiver that never
            # assembled a descriptor set has learned nothing, however clean
            # the stream.
            check("descriptor decoded", self.tlm_desc is not None,
                  "no descriptor set assembled" if self.tlm_desc is None else
                  f"schema 0x{self.tlm_desc.schema_id:02X}, "
                  f"{len(self.tlm_desc.fields)} field(s), period "
                  f"{self.tlm_desc.period}, "
                  f"{self.tlm_data_decoded} data page(s) decoded against it "
                  f"({self.tlm_data_before_schema} seen before it arrived"
                  + (f", {self.tlm_data_sealed} sealed page(s) counted, not "
                     "decoded" if self.tlm_data_sealed else "") + ")")
            # A schema with a key in hand must verify - and a plain one
            # cannot. Without a key there is nothing to judge, so no check -
            # the summary says "no key" instead.
            if self.tlm_auth == DESC_PLAIN:
                check("descriptor authenticated", False,
                      "the set is plain, nothing to verify under the key")
            elif self.tlm_auth in (DESC_AUTHENTICATED, DESC_FAILED):
                check("descriptor authenticated",
                      self.tlm_auth == DESC_AUTHENTICATED,
                      f"epoch {self.tlm_auth_epoch}"
                      if self.tlm_auth == DESC_AUTHENTICATED else
                      f"no epoch in {self.compat.epoch}.."
                      f"{self.compat.epoch + ap.TLM_AUTH_EPOCH_SPAN} "
                      "verifies")

        if self.compat is not None:
            tier1 = attestation["tier_i"]
            tier2 = attestation["tier_ii"]
            sender = attestation["sender"]
            why = (f" ({attestation['reason']})" if attestation["reason"]
                   else "")
            heard = ("" if not sender["wildcard"] else
                     f"; wildcard bound to #{sender['device_number']}"
                     if sender["device_number"] is not None else
                     "; wildcard, sender never resolved")
            if sender["unattributed"]:
                heard += f", {sender['unattributed']} unattributed"
            if no_channel_id_at_all(attestation):
                heard += f"; {NO_CHANNEL_ID_TEXT}"
            if sender["changes"]:
                heard += (f", {sender['changes']} from other sender(s) "
                          + ", ".join(f"#{n}"
                                      for n in sender["other_senders"]))
            check("attestation", attestation["verdict"] == ATTEST_VERIFIED,
                  f"{attestation['verdict']}{why}{heard}; Tier I "
                  f"{tier1['verified']} verified, {tier1['unverified']} "
                  f"unverified, {tier1['lost']} lost, {tier1['replays']} "
                  f"replay(s); Tier II ({tier2['verdict']}) "
                  f"{tier2['verified']} verified, {tier2['unverified']} "
                  f"unverified, {tier2['lost']} lost; beacon "
                  f"{attestation['beacon_frames']} frame(s), "
                  f"{attestation['key_group_hint_matches']} hint match(es)")

        # Sparse nodes: see the packets check above. 0x79 (BSC combined) has
        # no common pages defined for it either.
        if self.device_type != ap.BSC_COMBINED_DEVICE_TYPE and not sparse_node:
            worst_gap = max(self.common_gaps) if self.common_gaps else None
            saw_both = (self.common_pages_seen[ap.PAGE_COMMON_MANUFACTURER] > 0
                        and self.common_pages_seen[ap.PAGE_COMMON_PRODUCT] > 0)
            if self.packets > 2 * COMMON_PAGE_LIMIT:
                check("common pages",
                      saw_both and worst_gap is not None
                      and worst_gap <= COMMON_PAGE_LIMIT,
                      f"80 x{self.common_pages_seen[ap.PAGE_COMMON_MANUFACTURER]}, "
                      f"81 x{self.common_pages_seen[ap.PAGE_COMMON_PRODUCT]}, "
                      f"worst gap {worst_gap} (limit {COMMON_PAGE_LIMIT})")

        return {
            "profile": self.name,
            # For derive()'s per-channel block. Both nullable, never invented:
            # a wildcard has no device number until heard, a replay no channel.
            "channel": self.channel,
            "device_number": self.device_number or None,
            "device_type": self.device_type,
            # What the standard-power exact-loss source saw, so a missing
            # figure can say why (too few pairs, a frozen counter, no page 0x10).
            "exact_basis": {"pairs": self.std_event_pairs,
                            "still": self.std_event_still},
            "period_ticks": self.period,
            "packets": self.packets,
            "elapsed_s": elapsed,
            "expected_packets": expected,
            "loss_pct": loss_pct,
            # T1: from t_open/t_listen and first_t - None on --replay and
            # under --expect-dropout (see reacquire_s below).
            "time_to_first_packet_s": self.time_to_first_packet_s,
            # T2: only under --expect-dropout SECONDS, else None.
            "reacquire_s": reacquire_s,
            "jitter": jitter,
            "signal": signal,
            "pages": {f"0x{page:02X}": count
                      for page, count in sorted(self.pages.items())},
            "common_page_gaps": {
                "count": len(self.common_gaps),
                "max": max(self.common_gaps) if self.common_gaps else None,
            },
            "power": power,
            "cadence": cadence,
            "speed_mps": speed,
            "heart_rate_bpm": heart_rate,
            "attestation": attestation,
            "accumulator_wraps": dict(self.wraps),
            # What was learned from the node's own descriptor, and nothing
            # else. None for every device type but 0x60.
            "telemetry": None if self.tlm_desc is None else {
                "schema_id": self.tlm_desc.schema_id,
                "period_ticks": self.tlm_desc.period,
                "rf_index": self.tlm_desc.rf_index,
                "flags": self.tlm_desc.flags,
                "sparse": bool(self.tlm_desc.flags & ap.TLM_FLAG_SPARSE),
                "heartbeat_s": self.tlm_desc.heartbeat_s,
                # "authenticated" / "FAILED" / "no key", or None when the
                # node announces no transform and sends no auth frame.
                "descriptor_auth": self.tlm_auth,
                "descriptor_epoch": self.tlm_auth_epoch,
                "descriptor_frames_heard": self.tlm_rx.frames_fed,
                "schema_changes": self.tlm_schema_changes,
                "data_pages_decoded": self.tlm_data_decoded,
                "data_pages_before_schema": self.tlm_data_before_schema,
                "data_pages_sealed": self.tlm_data_sealed,
                # The slot-counter pairs behind 0x60's "loss (exact)";
                # overheard > 0 is a counter that is not a slot index.
                "slot_pairs": self.tlm_slot_pairs,
                "slot_overheard": self.tlm_slot_overheard,
                "slot_inflated": self.tlm_slot_inflated,
                "fields": [
                    {
                        "id": f.id,
                        "type": f"0x{f.type:02X}",
                        "quantity": ap.TLM_TYPES.get(f.type, ("unknown", "?"))[0],
                        "unit": ap.TLM_TYPES.get(f.type, ("unknown", "?"))[1],
                        "bits": f.width,
                        "exponent": f.exponent,
                        "accumulate": f.accumulate,
                        "signed": f.signed,
                        "page": f"0x{f.page:02X}",
                        "bit_offset": f.bit_offset,
                    }
                    for f in self.tlm_desc.fields
                ],
            },
            "event_advances": self.event_advances,
            "event_comparisons": self.event_comparisons,
            "exact_loss": exact,
            "violations": {
                "count": self.violation_count,
                "first": self.violations,
            },
            "checks": checks,
            "pass": all(c["pass"] for c in checks),
        }


def profile_for(device_type: int, pages: Counter) -> str:
    """Name the profile a stream belongs to, from the stream alone.

    A capture carries no channel numbers and no --profile flag: the channel a
    packet arrived on is a fact about the receiver, not the sensor. Device
    type and pages name the profile instead, keeping the analysis
    transmitter-agnostic - what lets one run judge ant_sim.py and sim/ alike.
    """
    if device_type == ap.BSC_COMBINED_DEVICE_TYPE:
        return "csc"
    if device_type == ap.HRM_DEVICE_TYPE:
        return "heart-rate"
    if device_type == ap.FEC_DEVICE_TYPE:
        return "fec-treadmill" if pages[ap.PAGE_FEC_TREADMILL] else "fec-bike"
    if device_type == ap.RADIANT_TLM_DEVICE_TYPE:
        # Both 0x60 profiles share a decoder; the difference is announced in
        # the descriptor, not guessable from the page histogram. A node with
        # data pages is publishing something; one with only page 0x00 is a tag.
        data = sum(count for page, count in pages.items()
                   if ap.PAGE_TLM_DATA_FIRST <= page <= ap.PAGE_TLM_DATA_LAST)
        return "telemetry" if data else "asset-tag"
    if pages[ap.PAGE_POWER_TORQUE_FREQ]:
        return "power-torque-freq"
    if pages[ap.PAGE_POWER_WHEEL_TORQUE] or pages[ap.PAGE_POWER_CRANK_TORQUE]:
        return "power-torque"
    return "power"


def period_for(device_type: int, profile: str) -> int:
    spec = ap.PROFILES.get(profile)
    if spec is not None and spec["device_type"] == device_type:
        return spec["period"]
    for spec in ap.PROFILES.values():
        if spec["device_type"] == device_type:
            return spec["period"]
    # An unknown device type is still worth analysing for continuity; only the
    # loss figure needs a period, so say so rather than inventing one.
    return 0


def open_slave(dev, reader, channel: int, device_type: int, period: int,
               device_number: int, trans_type: int,
               rf_freq: int = ANT_PLUS_FREQ) -> bool:
    """Assign, configure and open one slave channel on the ANT+ network."""
    steps = [
        (MESG_ASSIGN_CHANNEL_ID,
         bytes([channel, CHANNEL_TYPE_SLAVE, ap.ANT_PLUS_NETWORK_NUM]),
         "assign slave"),
        (MESG_CHANNEL_ID_ID,
         bytes([channel, device_number & 0xFF, (device_number >> 8) & 0xFF,
                device_type, trans_type]), "channel id"),
        (MESG_CHANNEL_RADIO_FREQ_ID, bytes([channel, rf_freq]),
         "radio frequency"),
        (MESG_CHANNEL_MESG_PERIOD_ID,
         bytes([channel, period & 0xFF, period >> 8]), "message period"),
        # 0xFF is infinite search. A verifier that gives up and closes its own
        # channel would report the resulting silence as loss.
        (MESG_CHANNEL_SEARCH_TIMEOUT_ID, bytes([channel, 0xFF]),
         "search timeout"),
        (MESG_OPEN_CHANNEL_ID, bytes([channel]), "open"),
    ]
    for msg_id, payload, what in steps:
        if not command(dev, reader, msg_id, payload, f"ch{channel} {what}"):
            return False
    return True


def extended_fields(body: bytes) -> dict:
    """Decode whatever the flag byte says was appended to a broadcast.

    The fields come in a fixed order - channel id, RSSI, receive timestamp -
    but each is present only if its flag bit is set, so an offset is only
    correct relative to which of the earlier ones turned up. Reading RSSI at a
    fixed offset works right up until a run is made without the channel id and
    then quietly reports the device number as a signal strength.
    """
    fields: dict = {}
    if len(body) < 10:
        return fields
    flags = body[9]
    at = 10

    if flags & EXT_FLAG_CHANNEL_ID:
        if len(body) < at + 4:
            return fields
        fields["device_number"] = body[at] | (body[at + 1] << 8)
        fields["device_type"] = body[at + 2] & 0x7F
        at += 4

    if flags & EXT_FLAG_RSSI:
        # AN16's dBm form is type 0x20 in three bytes; Garmin's ANTUSB-m
        # sends type 0x10 in FOUR, so a fixed 3 put rx_ticks a byte early
        # there (ant_record.py's RSSI_FIELD_LEN, the same table).
        n = 4 if len(body) > at and body[at] == 0x10 else 3
        if len(body) < at + n:
            return fields
        # The one RSSI measurement type that carries dBm - anything else is a
        # proprietary scale, worse than no number at all.
        if body[at] == RSSI_MEASUREMENT_TYPE_DBM:
            fields["rssi_dbm"] = body[at + 1] - 256 if body[at + 1] > 127 \
                else body[at + 1]
        at += n

    if flags & EXT_FLAG_RX_TIMESTAMP:
        if len(body) < at + 2:
            return fields
        fields["rx_ticks"] = body[at] | (body[at + 1] << 8)

    return fields


def listen(dev, reader, analyzers: dict, seconds: float, verbose: bool,
           records: list) -> dict:
    """Collect broadcasts for `seconds`, timestamping each on arrival.

    Arrival time is the host's, so the jitter figure includes the USB path -
    honest, since that path is part of what's validated, but not the whole
    story: with ENABLE_RX_TIMESTAMP the radio also stamps each packet on its
    own 32 kHz clock. On this bench, host-clock jitter is 3.3 ms vs. 0.01 ms
    on the radio clock - most of what this tool used to print was Windows'
    USB scheduling, not the link. Both are measured now.
    """
    events = Counter()
    identities = {}
    reboots = []
    port_death = None
    start = time.monotonic()
    end = start + seconds
    last_report = start

    while time.monotonic() < end:
        try:
            result = reader.next_frame(min(end, time.monotonic() + 0.25))
        except OSError as exc:
            # pyserial's SerialException and pyusb's USBError are both
            # OSErrors. A port that dies mid-window (the 54L15 DK's J-Link OB
            # VCOM, 2026-11-07: PermissionError 13 at ~245 s of 300) used to
            # take the whole run down with no JSON at all, so nothing could
            # say how far it got. Stop here and report what was heard, with
            # the time of death; the caller skips the close sequence.
            port_death = {"t_s": round(time.monotonic() - start, 3),
                          "at_unix": round(time.time(), 3),
                          "error": f"{type(exc).__name__}: {exc}"}
            break
        if result is None:
            continue
        msg_id, body = result
        now = time.monotonic() - start

        if msg_id == MESG_STARTUP_MESG_ID:
            # Nothing in this window asked for a reset, so a startup message
            # here is the receiver announcing that it rebooted (UART builds
            # send one at boot, with the hardware reset cause), and every
            # channel this tool opened is gone with it. Recorded, not fatal:
            # the loss that follows is real, and its cause is now named.
            reason = body[0] if body else None
            reboots.append({
                "t_s": round(now, 3), "at_unix": round(time.time(), 3),
                "reason": reason,
                "reason_name": (STARTUP_REASONS_BY_VALUE.get(reason)
                                if reason is not None else None)})
            continue

        if msg_id in (MESG_BROADCAST_DATA_ID, MESG_ACKNOWLEDGED_DATA_ID):
            if not body:
                continue
            channel = body[0]
            analyzer = analyzers.get(channel)
            if analyzer is None:
                continue
            payload = body[1:9]
            fields = extended_fields(body)
            analyzer.feed(now, payload, fields)
            # The sender's device number as heard with THIS payload, 0 when it
            # came without one. A wildcard can reacquire another sensor, so
            # no later payload may name this one's sender.
            records.append([now, analyzer.device_type, channel, payload,
                            fields.get("device_number", 0)])
            # The channel id after the payload is the only way to know which
            # sensor was actually heard, versus which one was asked for.
            if "device_number" in fields:
                identities[channel] = (fields["device_number"],
                                       fields["device_type"])
        elif msg_id == MESG_RESPONSE_EVENT_ID and len(body) >= 3:
            if body[1] == MESG_EVENT_ID:
                events[body[2]] += 1

        if verbose and time.monotonic() - last_report >= 5.0:
            last_report = time.monotonic()
            print("  " + ", ".join(
                f"ch{ch} {a.packets} pkts" for ch, a in analyzers.items()))

    # When listening actually stopped, on the clock the packets were
    # stamped with: the window's end, or the port's death. Attestation
    # freshness is judged here, not at a channel's last packet.
    listen_s = time.monotonic() - start
    out = {"listen_s": listen_s,
           "events": {EVENT_CODES_BY_VALUE.get(code, str(code)): count
                      for code, count in sorted(events.items())},
           "identities": {str(ch): {"device_number": ident[0],
                                    "device_type": ident[1]}
                          for ch, ident in identities.items()},
           "receiver_reboots": reboots}
    if port_death is not None:
        out["port_death"] = port_death
    return out


def window_faults(result: dict) -> list[str]:
    """What, beyond the per-channel checks, makes this window fail: a receiver
    that rebooted mid-window, or a port that died. Both are named here so the
    summary says which happened rather than reporting bare loss."""
    faults = []
    for reboot in result.get("receiver_reboots") or []:
        name = reboot.get("reason_name") or f"0x{reboot.get('reason') or 0:02X}"
        faults.append(f"receiver rebooted at {reboot['t_s']:.1f} s "
                      f"(startup reason {name})")
    death = result.get("port_death")
    if death:
        faults.append(f"port died at {death['t_s']:.1f} s: {death['error']}")
    return faults


# The two events by which the radio owns up to an empty slot, in both spellings
# this tool has ever written into a result document. The names now come from
# tools/ant_wire.py and carry the protocol's EVENT_ prefix; results recorded
# before that - the baselines in archive/benchmarks/ that ant_ab.py diffs
# against - carry the bare form. Reading an old document and concluding the
# radio reported nothing would blame the host for loss the air ate, which is
# exactly the misdiagnosis this function exists to prevent.
RADIO_FAIL_EVENTS = frozenset((
    EVENT_CODES_BY_VALUE[EVENT_RX_FAIL],
    EVENT_CODES_BY_VALUE[EVENT_RX_FAIL_GO_TO_SEARCH],
    "RX_FAIL",
    "RX_FAIL_GO_TO_SEARCH",
))

# The stack owning up to a slot it did not listen in: two of its own
# channels wanted the radio at once and one lost, or (RadiANT under an
# arbiter, e.g. MPSL with BLE, since 2026-11-21) another radio stack took the
# slot. That is loss in the receiver's own scheduling - neither the air's nor
# the host's - and a retail
# 8-channel stick reports it by the hundred on four mixed-period channels
# (the Garmin USB-m, 2026-11-07: 156 in 300 s). Filed as "after the radio"
# it read as a USB fault on a receiver whose host path was fine.
COLLISION_EVENTS = frozenset(("EVENT_CHANNEL_COLLISION", "CHANNEL_COLLISION"))


def loss_accounting(result: dict) -> dict | None:
    """Decide whether the radio can account for the packets that went missing.

    Loss on its own does not say whose fault it is. RX_FAIL is the stack
    reporting that a message was expected in a timeslot and did not arrive
    intact, so loss it accounts for happened on the air and is the room's
    business. Loss it does not account for happened *after* the radio had the
    packet - USB path, bridge, or this tool - and is somebody's bug: the
    difference between "move the boards apart" and "we are dropping packets
    we already received".

    Worth failing on rather than only printing: a 250 ms libusb read timeout
    against a 249.7 ms channel period hid here for as long as it did,
    inventing packet loss identical to the on-air kind, until the radio's
    silence about it gave it away.

    Returns None on --replay: a capture records payloads, not channel events,
    so there are no RX_FAILs to find, and blaming the host would be wrong.
    """
    events = result.get("events")
    if events is None:
        return None

    radio_fails = sum(count for name, count in events.items()
                      if name in RADIO_FAIL_EVENTS)
    collisions = sum(count for name, count in events.items()
                     if name in COLLISION_EVENTS)
    missing = sum(max(0, round(c["expected_packets"]) - c["packets"])
                  for c in result["channels"])
    if missing <= 0:
        return None

    unaccounted = max(0, missing - radio_fails - collisions)

    # Not zero tolerance: `missing` carries a packet of rounding either way,
    # and a boundary event can land in one column and not the other. A
    # quarter of the loss, or two packets, covers that - nothing like the
    # half the read-timeout bug produced.
    allowed = max(2, round(0.25 * missing))

    if collisions:
        verdict = (f"{radio_fails} reported as RX_FAIL (on the air) and "
                   f"{collisions} as CHANNEL_COLLISION (the receiver's own "
                   f"scheduling: its channels, or another radio stack, "
                   f"took the slot)")
        if unaccounted:
            verdict += (f"; the other {unaccounted} went missing without "
                        f"the radio noticing")
    elif unaccounted == 0:
        verdict = ("all of it reported by the radio as RX_FAIL, so it "
                   "happened on the air")
    elif radio_fails > 0:
        verdict = (f"{radio_fails} of it reported as RX_FAIL; the other "
                   f"{unaccounted} went missing without the radio noticing")
    else:
        verdict = ("none of it reported as RX_FAIL - the radio thinks it "
                   "delivered everything, so look at the USB path")

    return {
        "missing": missing,
        "radio_fails": radio_fails,
        "collisions": collisions,
        "unaccounted": unaccounted,
        "allowed_unaccounted": allowed,
        "verdict": verdict,
        "pass": unaccounted <= allowed,
    }


# One place for the "(upper bound)" scope rule; ant_pages so that readers
# without pyusb can share it.
is_upper_bound = ap.is_upper_bound


def _number(value) -> float | None:
    """A JSON number, or None where the tool has no answer.

    `loss_pct` is a genuine NaN when there is no denominator to divide by (an
    unknown device type has no period, so no packet count to expect). NaN is
    not JSON, and a reader that gets one has to guess whether it means zero or
    unknown - so the derived block says None instead, which the schema's
    ["number", "null"] already allows.
    """
    if value is None:
        return None
    if isinstance(value, float) and math.isnan(value):
        return None
    return value


def _ms(seconds) -> float | None:
    """Seconds to milliseconds, keeping None as None.

    The derived block is milliseconds throughout because that is the unit the
    gate thresholds in tools/ab_gates.toml are written in, and a unit
    conversion between the two files is a place for a factor of 1000 to hide.
    """
    value = _number(seconds)
    return None if value is None else value * 1000.0


def derive(result: dict) -> dict:
    """Lift out the handful of numbers `tools/ab_gates.toml`'s gates read.

    archive/benchmarks/README.md keeps a `derived` block beside every recorded
    run so "a gate runner does not need to know the tool's object shape" -
    emitted here rather than typed by hand, since the likeliest transcription
    slip is `loss_pct`, the wall-clock figure the gates must not read.

    THE AGGREGATE FIELDS KEEP THEIR SINGLE-CHANNEL MEANING EXACTLY. Every
    baseline in archive/benchmarks/ is a one-channel run, and `ant_ab.py`'s
    gate_loss() reads `derived.loss_exact_pct` from those files; with one
    channel each expression below reduces, term for term, to that channel's
    own figure. Multi-channel is where they choose how the quantity composes:

      * loss_exact_pct - one ratio over the pooled counters
        (sum missed / sum sent), not a mean of ratios. A mean of ratios gives
        a channel that heard forty packets the same weight as one that heard
        four hundred.
      * loss_pct - the same pooling on the wall-clock estimate.
      * accumulator_violations - a sum. Any violation anywhere is a decoder or
        wrap-handling bug, and burying one channel's in an average would be
        the whole point of the gate lost.
      * timing_offgrid_*_ms - the WORST channel, not the mean, for the reason
        Baseline.worst() gives: averaging away one bad run is how a regression
        ships.

    per_channel is the block this exists for: a scheduler exclusion radius
    dropping the later of two nearby windows costs whole slots on one channel
    of a pair while leaving the other untouched - invisible pooled (half a
    small number), a step per channel.

    Not emitted here: `sched_missed`. It lives in the dongle
    (MESG_RADIANT_HEALTH, tools/ant_health.py), not on this tool's wire.
    ant_ab.py gates on it, but a run reads it from the firmware separately;
    a zero here would be worse than absent.
    """
    channels = result.get("channels", [])

    per_channel: dict[str, dict] = {}
    missed_total = 0
    sent_total = 0
    upper_bound = False
    packets_total = 0
    expected_total = 0.0
    violations_total = 0
    offgrid_host: list[float] = []
    offgrid_radio: list[float] = []
    rssi_weighted = 0.0
    rssi_n = 0
    ttfp_values: list[float] = []
    reacquire_values: list[float] = []

    for index, channel in enumerate(channels):
        exact = channel.get("exact_loss")
        jitter = channel.get("jitter", {})
        signal = channel.get("signal")

        # The key is the receive channel where known, else the stream's own
        # name (a replay carries no channel number). `channel` inside the
        # entry is the machine-readable form, null in that case.
        number = channel.get("channel")
        key = str(number) if number is not None else channel.get(
            "profile", f"stream {index}")

        entry = {
            "channel": number,
            "profile": channel.get("profile"),
            "device_number": channel.get("device_number"),
            "device_type": channel.get("device_type"),
            "exact_pairs": channel.get("exact_basis", {}).get("pairs"),
            "exact_still": channel.get("exact_basis", {}).get("still"),
            "packets": channel.get("packets", 0),
            "loss_pct": _number(channel.get("loss_pct")),
            "loss_exact_pct": None,
            "exact_missed": None,
            "exact_sent": None,
            "exact_scope": None,
            "accumulator_violations": channel.get("violations", {}).get(
                "count", 0),
            "timing_offgrid_host_ms": _ms(jitter.get("offgrid_host_s")),
            "timing_offgrid_radio_ms": _ms(jitter.get("offgrid_radio_s")),
            "rssi_dbm_mean": signal["mean_dbm"] if signal else None,
            # T1/T2, both None on most runs - see ChannelAnalyzer's docstrings.
            "time_to_first_packet_s": _number(
                channel.get("time_to_first_packet_s")),
            "reacquire_s": _number(channel.get("reacquire_s")),
        }

        # A wildcard channel's only device number is the one actually heard -
        # the reason lib config 0xE0 asks for the channel id at all.
        if entry["device_number"] is None and number is not None:
            heard = result.get("identities", {}).get(str(number))
            if heard:
                entry["device_number"] = heard.get("device_number")

        if exact is not None:
            entry["loss_exact_pct"] = exact["loss_pct"]
            entry["exact_missed"] = exact["missed"]
            entry["exact_sent"] = exact["sent"]
            entry["exact_scope"] = exact["scope"]
            if is_upper_bound(exact["scope"]):
                upper_bound = True
            missed_total += exact["missed"]
            sent_total += exact["sent"]

        per_channel[key] = entry

        packets_total += channel.get("packets", 0)
        expected = _number(channel.get("expected_packets"))
        if expected:
            expected_total += expected
        violations_total += entry["accumulator_violations"]
        if entry["timing_offgrid_host_ms"] is not None:
            offgrid_host.append(entry["timing_offgrid_host_ms"])
        if entry["timing_offgrid_radio_ms"] is not None:
            offgrid_radio.append(entry["timing_offgrid_radio_ms"])
        if signal:
            rssi_weighted += signal["mean_dbm"] * signal["n"]
            rssi_n += signal["n"]
        if entry["time_to_first_packet_s"] is not None:
            ttfp_values.append(entry["time_to_first_packet_s"])
        if entry["reacquire_s"] is not None:
            reacquire_values.append(entry["reacquire_s"])

    accounting = result.get("accounting")

    return {
        # The wall-clock figure, recorded because the baselines record it -
        # never the one to gate on, since it assumes an exact crystal and
        # rounds its denominator.
        "loss_pct": (100.0 * (1.0 - packets_total / expected_total)
                     if expected_total > 0 else None),
        # THE gate. None, not 0.0, when no channel could produce one - "the
        # counter couldn't be trusted" differs from "nothing was lost", and
        # ant_ab.py fails a gate whose field is missing, where 0.0 would pass.
        # Also None when any channel's figure is only an upper bound (0x60
        # slots a host refill advanced without sending): pooled, it would be a
        # number the gate treats as a measurement. Withheld rather than flagged
        # because the baseline schema takes no extra field and ant_ab.py already
        # fails a missing one; the per-channel entries still carry each figure
        # with its "(upper bound)" scope.
        "loss_exact_pct": (100.0 * missed_total / sent_total
                           if sent_total and not upper_bound else None),
        # None on --replay: a capture records payloads, not channel events,
        # so there are no RX_FAILs to account with.
        "unexplained_loss": (accounting["unaccounted"]
                             if accounting is not None else None),
        "accumulator_violations": violations_total,
        "timing_offgrid_host_ms": max(offgrid_host) if offgrid_host else None,
        "timing_offgrid_radio_ms": (max(offgrid_radio) if offgrid_radio
                                    else None),
        "rssi_dbm_mean": rssi_weighted / rssi_n if rssi_n else None,
        # T1/T2: run-level is the worst channel, as with timing_offgrid above.
        "time_to_first_packet_s": max(ttfp_values) if ttfp_values else None,
        "reacquire_s": max(reacquire_values) if reacquire_values else None,
        "per_channel": per_channel,
    }


def exact_loss_text(entry: dict) -> str:
    """The per-channel exact-loss column, with the reason when there is none.

    Only standard power (event counter on page 0x10) and the 0x60 envelope
    (slot index) have an exact-loss source. Every other device type, FE-C
    included since the routing fix (7ddbb45), has none, and blaming a frozen
    counter there is false.
    """
    exact = entry["loss_exact_pct"]
    if exact is not None:
        return (f"{exact:.2f} % ({entry['exact_missed']} of "
                f"{entry['exact_sent']} {entry['exact_scope']} "
                f"message(s) missing)")
    device_type = entry.get("device_type")
    if device_type not in (ap.BPWR_DEVICE_TYPE, ap.RADIANT_TLM_DEVICE_TYPE):
        return "no exact-loss source for this profile"
    if device_type == ap.RADIANT_TLM_DEVICE_TYPE:
        return ("no exact figure - too few slot pairs, a sparse node, or a "
                "counter that is not a slot index")
    pairs, still = entry.get("exact_pairs"), entry.get("exact_still")
    if still:
        return ("no exact figure - the event counter stood still, so it "
                "is not stepped per message")
    if pairs:
        return (f"no exact figure - only {pairs} event-counter pair(s), "
                "30 needed")
    return ("no exact figure - no standard-power event counter was seen "
            "(a torque-only meter, or no page 0x10)")


def report(result: dict) -> None:
    for channel in result["channels"]:
        print(f"\n=== {channel['profile']} "
              f"(device type 0x{channel['device_type']:02X}, "
              f"{channel['period_ticks']} ticks) ===")
        for check in channel["checks"]:
            mark = "OK  " if check["pass"] else "FAIL"
            print(f"  {mark} {check['name']:22} {check['detail']}")

        if channel["pages"]:
            print("  pages: " + ", ".join(
                f"{page} x{count}" for page, count in channel["pages"].items()))
        jitter = channel["jitter"]
        if jitter.get("offgrid_host_s") is not None:
            # The jitter check is dominated by each lost packet's gap; this
            # is the same packets with the slot count taken out.
            line = (f"  timing: {jitter['offgrid_host_s'] * 1000:.2f} ms off "
                    f"the {jitter['period_s'] * 1000:.1f} ms slot grid by the "
                    f"host clock")
            if jitter.get("offgrid_radio_s") is not None:
                line += (f", {jitter['offgrid_radio_s'] * 1000:.3f} ms by the "
                         f"radio's")
            print(line)

        signal = channel.get("signal")
        if signal:
            # Printed rather than judged: an ANT slave tracks down to about
            # -90 dBm, so a desk pair near -30 has 60 dB in hand, and loss at
            # 60 dB of margin isn't the link running out of signal. A limit
            # here would just encode how far apart the boards happen to be.
            print(f"  signal: mean {signal['mean_dbm']:.1f} dBm "
                  f"(min {signal['min_dbm']}, max {signal['max_dbm']}, "
                  f"n={signal['n']}) - ANT tracks to about -90")
        if channel["accumulator_wraps"]:
            # A run that never wrapped hasn't tested the wrap - say so.
            print("  wraps observed: " + ", ".join(
                f"{field} x{count}"
                for field, count in sorted(channel["accumulator_wraps"].items())))
        else:
            print("  wraps observed: none - this run did not reach a 16-bit "
                  "accumulator wrap")

        attestation = channel.get("attestation")
        if attestation and attestation["verdict"] != ATTEST_CLEAR:
            tier1 = attestation["tier_i"]
            rate = tier1["verified_of_delivered"]
            # "of delivered", not "of expected": Tier I's rate equals its page
            # DELIVERY rate, independent of loss - mixing loss in would hide it.
            print(f"  attestation: {attestation['verdict']}"
                  + (f" ({attestation['reason']})"
                     if attestation.get("reason") else "")
                  + (f" - Tier I {rate * 100:.1f}% of delivered pages verified"
                     if rate is not None else " - no Tier I page delivered")
                  + f", {tier1['lost']} never arrived")
            unchecked = attestation["announce"]["unchecked"]
            if unchecked:
                print(f"  announcements: {unchecked} not checked - no Tier I "
                      "page had verified yet, or the first frame was lost")
            if no_channel_id_at_all(attestation):
                print(f"  ! {NO_CHANNEL_ID_TEXT}")
            if attestation["tier_ii"]["verdict"] != ATTEST_CLEAR:
                tier2 = attestation["tier_ii"]
                print(f"  Tier II (N={tier2['window']}): "
                      f"{tier2['verified']} window(s) verified, "
                      f"{tier2['unverified']} failed the tag, "
                      f"{tier2['lost']} unverifiable through loss")
        elif attestation:
            print("  attestation: clear - no key here, which is not the same "
                  "as unprotected")

        telemetry = channel.get("telemetry")
        if telemetry and telemetry.get("descriptor_auth"):
            verdict = telemetry["descriptor_auth"]
            print(f"  descriptor: {verdict}"
                  + (f" (epoch {telemetry['descriptor_epoch']})"
                     if verdict == DESC_AUTHENTICATED else "")
                  + (" - pass --compat-key to verify it"
                     if verdict == DESC_NO_KEY else ""))

        for label in ("power", "cadence", "speed_mps", "heart_rate_bpm"):
            stats = channel[label]
            if not stats:
                continue
            line = (f"  {label}: mean {stats['mean']:.2f} "
                    f"(min {stats['min']:.2f}, max {stats['max']:.2f}, "
                    f"n={stats['n']})")
            if "mean_abs_error" in stats:
                line += f", mean abs error {stats['mean_abs_error']:.2f}"
            print(line)

        for violation in channel["violations"]["first"]:
            print(f"  ! {violation}")
        extra = channel["violations"]["count"] - len(channel["violations"]["first"])
        if extra > 0:
            print(f"  ! ... and {extra} more")

    if result.get("events"):
        print("\nchannel events: " + ", ".join(
            f"{name} x{count}" for name, count in result["events"].items()))

    accounting = result.get("accounting")
    if accounting:
        print(f"{accounting['missing']} packet(s) missing, "
              f"{accounting['verdict']}.")
        if not accounting["pass"]:
            print("  FAIL loss accounting - loss the radio never reported is "
                  "loss that happened after the radio, on this host or in the "
                  "dongle, and it is not a property of the link")
    for channel, ident in result.get("identities", {}).items():
        print(f"heard on channel {channel}: device #{ident['device_number']}, "
              f"type 0x{ident['device_type']:02X}")

    if any(is_upper_bound(e.get("exact_scope"))
           for e in result.get("derived", {}).get("per_channel", {}).values()):
        print("\nNOTE: loss (exact) is an UPPER BOUND for at least one "
              "channel (its slot counter outran the clock); the pooled "
              "loss_exact_pct is withheld")

    # Printed only for more than one channel - on one it would just restate
    # the `loss (exact)` check line above.
    per_channel = result.get("derived", {}).get("per_channel", {})
    if len(per_channel) > 1:
        print("\nper channel (exact loss, from the transmitters' own "
              "counters):")
        for key, entry in per_channel.items():
            exact = entry["loss_exact_pct"]
            figure = exact_loss_text(entry)
            label = f"channel {key}" if entry["channel"] is not None else key
            print(f"  {label:12} {entry['profile']:24} {figure}")
        # Spread, not mean: a scheduler dropping the later of two nearby
        # windows costs one channel of a pair, a difference no aggregate shows.
        values = [entry["loss_exact_pct"] for entry in per_channel.values()
                  if entry["loss_exact_pct"] is not None]
        if len(values) > 1:
            print(f"  spread: {min(values):.2f} % to {max(values):.2f} % "
                  f"across {len(values)} channel(s) - a per-channel spread on "
                  f"one link is a scheduling effect, not a room effect")


def per_channel_args(values: list[int] | None, count: int, name: str, *,
                     default: int, ramp: bool = False,
                     wildcard: int | None = None) -> list[int]:
    """Expand one repeatable per-channel argument to one value per channel.

    Three forms:

      * absent      - the default, on every channel.
      * given once  - one value for every channel, except `ramp` ones count
                      up from it (channel N, N+1, ... device #N, #N+1, ...) -
                      several bench scripts rely on this to keep channels
                      from colliding.
      * repeated    - one value per channel, positionally - how two receive
                      windows are placed close together to measure a
                      scheduler's exclusion radius.

    `wildcard` is never ramped: 0 pairs with any device, and ramping it to 1
    would silently pin channel 1 to a real device number nobody asked for.

    A wrong count is refused rather than zipped short - silent truncation
    would attribute one channel's setting to another as a measurement.
    """
    if not values:
        return [default] * count
    if len(values) == 1:
        one = values[0]
        if ramp and one != wildcard:
            return [one + index for index in range(count)]
        return [one] * count
    if len(values) != count:
        raise SystemExit(
            f"{name} was given {len(values)} times but this run has {count} "
            f"channel(s). Give it once (for all of them) or exactly {count} "
            f"times, in channel order - a partial pairing would attribute one "
            f"channel's setting to another and report the result as a "
            f"measurement.")
    return list(values)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--profile", action="append", choices=sorted(ap.PROFILES),
        help="profile to verify; repeat for several channels at once "
             "(default: power)",
    )
    parser.add_argument("--seconds", type=float, default=60.0,
                        help="how long to listen (default: 60)")
    parser.add_argument("--expect-watts", type=float,
                        help="power the transmitter was told to produce")
    parser.add_argument("--expect-rpm", type=float,
                        help="cadence the transmitter was told to produce")
    parser.add_argument("--expect-bpm", type=float,
                        help="heart rate the transmitter was told to produce")
    parser.add_argument("--compat-key", metavar="HEX",
                        help="16-byte root key as hex, or - to type it unseen "
                             "or pipe it in, as a private key should be: the "
                             "command line is kept in the shell history and "
                             "shown to other programs. In Git Bash's own "
                             "window a typed key is visible. "
                             "WITHOUT IT EVERY CHANNEL "
                             "REPORTS 'clear', which means 'no key here' and "
                             "not 'unprotected'. With it, a channel that "
                             "delivers no attestation at all reports "
                             "'unverified' rather than falling back to clear - "
                             "which is the whole of receiver-side downgrade "
                             "protection. A wildcard channel (device number "
                             "0) binds to the first sender whose channel id "
                             "it hears and fails if the sender changes or "
                             "is never resolved. It applies to EVERY channel, so a "
                             "0x60 telemetry node sending a plain descriptor "
                             "set is refused and flagged (PLAIN under a key); "
                             "analyse a plain node in a run without it")
    parser.add_argument("--epoch", type=int, default=1,
                        help="epoch the keys and nonces are derived under "
                             "(default: 1). It is not on the air; a receiver "
                             "recovers it by searching forward against the "
                             "beacon's key-group hint")
    parser.add_argument("--attest-window", type=int, metavar="N",
                        choices=ap.COMPAT_WINDOW_SIZES, default=None,
                        help="expect Tier II data attestation with this "
                             "window. Announced in the beacon; give it here to "
                             "check a stream before a beacon has arrived. "
                             "Given, the verdict also needs at least one "
                             "Tier II window verified during the run "
                             "(asking for Tier II means a stream with none is "
                             "not what was asked for). Freshness stays Tier "
                             "I's, as the firmware's "
                             "radiant_sec_compat_stream_verdict(): a window "
                             "verifies only if at most one of its N messages "
                             "is lost, so at bench loss the last windows of "
                             "an honest run are often lost. A Tier II-only "
                             "sender (no Tier I page ever seen) is judged on "
                             "Tier II alone - a window verified within 2 x N "
                             "channel periods of the end - as the firmware's "
                             "Tier II-only branch; without this option such "
                             "a stream is UNVERIFIED (no tier I)")
    parser.add_argument("--attest-interval", type=float, metavar="T",
                        default=ap.COMPAT_DEFAULT_TIER_I_INTERVAL_S,
                        help="the sensor's Tier I interval in SECONDS, as "
                             "ant_sim.py --attest-interval. Not in the "
                             "beacon. The verdict needs a Tier I page "
                             "verified within 2 x T of the stream's end, as "
                             "the firmware's; older evidence is stale "
                             f"(default: "
                             f"{ap.COMPAT_DEFAULT_TIER_I_INTERVAL_S:.0f})")
    parser.add_argument("--max-error", type=float,
                        help="mean absolute error allowed against those "
                             "expectations (default: 10 %% of the expected "
                             "value, at least 5)")
    parser.add_argument("--max-loss", type=float, default=DEFAULT_MAX_LOSS_PCT,
                        help=f"packet loss allowed, in percent "
                             f"(default: {DEFAULT_MAX_LOSS_PCT})")
    parser.add_argument("--jitter-factor", type=float,
                        default=DEFAULT_JITTER_FACTOR,
                        help="interval stddev allowed, as a fraction of one "
                             f"channel period (default: {DEFAULT_JITTER_FACTOR})")
    parser.add_argument("--wheel-circ", type=float, default=2.105,
                        help="wheel circumference in metres, for speed "
                             "(default: 2.105)")
    parser.add_argument("--expect-dropout", type=float, metavar="SECONDS",
                        help="a deliberate dropout of this many seconds was "
                             "staged during the run - e.g. apps/sim's "
                             "ANT_SIM_DROPOUT_EVERY_S/ANT_SIM_DROPOUT_S knobs. "
                             "Produces reacquire_s per channel (the worst gap "
                             "minus this duration), subtracts the dropout "
                             "from expected_packets so loss_accounting() "
                             "stays honest, excludes the reopen's "
                             "still-counter retransmit from the exact-loss "
                             "disqualifier, and forces "
                             "time_to_first_packet_s to None - acquisition "
                             "timing and a staged dropout are not the same "
                             "measurement")
    # ── The four per-channel arguments ──────────────────────────────────────
    # All four repeat, switching this tool from "one sensor, measured well"
    # to "several sensors, measured separately" - the shape the multi-channel
    # scheduling defect needs, invisible at one channel by construction.
    # Given once, each keeps its old meaning, including the two ramps below.
    parser.add_argument("--device-number", type=int, action="append",
                        metavar="N",
                        help="device number to pair with; 0 is a wildcard, "
                             "which is what a fitness app uses (default: 0). "
                             "Given once with several profiles it ramps "
                             "(N, N+1, ...); repeat it to pair each channel "
                             "with a device of your own choosing")
    parser.add_argument("--trans-type", type=int, action="append",
                        metavar="N",
                        help="transmission type to pair with; 0 is a wildcard "
                             "(default: 0). Give it once for every channel, "
                             "or repeat it per channel")
    parser.add_argument("--channel", type=int, action="append", metavar="N",
                        help="ANT channel to use (default: 0). Given once it "
                             "is the FIRST channel and the rest follow it "
                             "(N, N+1, ...); repeat it to place each channel "
                             "explicitly, which is what puts two receive "
                             "windows where you want them")
    parser.add_argument("--rf-freq", type=int, action="append",
                        metavar="N",
                        help="RF frequency as MHz above 2400; 57 is the ANT+ "
                             "public network and the only value a real sensor "
                             "uses. Set it, and CONFIG_ANT_SIM_RF_FREQ to "
                             "match, only to find out whether bench loss is "
                             "the room rather than the dongle: 2457 MHz sits "
                             "inside Wi-Fi channel 11 and carries every other "
                             "ANT+ device in range, and somewhere quiet like "
                             "2 or 78 does not (default: 57)")
    parser.add_argument("--record", metavar="FILE",
                        help="write every payload heard to a capture file, "
                             "for --replay and for the replay tests in "
                             "zephyr_aerosense")
    parser.add_argument("--replay", metavar="FILE",
                        help="analyse a capture file instead of opening a "
                             "radio; needs no hardware")
    parser.add_argument("--json", metavar="FILE", nargs="?", const="-",
                        help="write results as JSON (to stdout if no file)")
    parser.add_argument("--serial",
                        help="match a device whose serial ends with this")
    parser.add_argument(
        "--port",
        help="talk to a UART build over this serial port (e.g. COM8, "
             "/dev/ttyACM1) instead of over USB",
    )
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("-q", "--quiet", action="store_true")
    args = parser.parse_args()
    if not args.attest_interval > 0:
        # NaN too: a horizon that compares false makes every page stale.
        parser.error("--attest-interval must be a positive number of seconds")

    # How many channels: the most-repeated of the two arguments that can name
    # one. --profile alone (several sensor kinds, the Zwift shape) and
    # --channel alone (several of the SAME kind, the shape the scheduling
    # defect needs) both work; one profile spread across every channel is the
    # multi-master bench - eight identical power masters, deliberately phased.
    profiles = args.profile or ["power"]
    count = max(len(profiles), len(args.channel or []), 1)
    if len(profiles) not in (1, count):
        raise SystemExit(
            f"--profile was given {len(profiles)} times and --channel "
            f"{len(args.channel or [])}; give one profile for all channels or "
            f"one per channel.")
    if len(profiles) == 1:
        profiles = profiles * count

    # Absent means 0, 1, 2, ... - not 0 on every channel, which the repeat
    # check below refuses: that made the --profile-alone form documented
    # above fail on every multi-profile run that did not also pass --channel.
    channels = per_channel_args(args.channel or [0], count, "--channel",
                                default=0, ramp=True)
    device_numbers = per_channel_args(args.device_number, count,
                                      "--device-number", default=0, ramp=True,
                                      wildcard=0)
    trans_types = per_channel_args(args.trans_type, count, "--trans-type",
                                   default=0)
    rf_freqs = per_channel_args(args.rf_freq, count, "--rf-freq",
                                default=ANT_PLUS_FREQ)
    if len(set(channels)) != len(channels):
        raise SystemExit(
            f"--channel repeats a channel number: {channels}. Two streams on "
            f"one channel cannot be told apart, and the per-channel figures "
            f"would silently be a merge of both.")

    root = None if args.compat_key is None else read_root_key(args.compat_key)

    json_to_stdout = args.json == "-"
    verbose = not args.quiet and not json_to_stdout

    # Everything up to the result is narration; with --json the caller wants
    # a parseable document on stdout, nothing else. Redirecting also catches
    # ant_scan's command() bring-up chatter, which this file does not own.
    stack = contextlib.ExitStack()
    if json_to_stdout:
        stack.enter_context(contextlib.redirect_stdout(sys.stderr))

    def make_verifier(device_number: int) -> CompatVerifier | None:
        """A verifier per stream, or None - which is what CLEAR means, and
        only ever without a key.

        The device number is inside the nonce, so a wildcard (0) cannot check
        a tag until it knows whom it heard: it gets a PENDING verifier, which
        ChannelAnalyzer binds from the sender's extended channel id. One that
        never resolves is UNVERIFIED, never clear.
        """
        if root is None:
            return None
        return CompatVerifier(root, args.epoch,
                              device_number or None,
                              window=args.attest_window,
                              interval_s=args.attest_interval)

    def make_analyzer(name: str, channel: int,
                      device_number: int) -> ChannelAnalyzer:
        """One analyser per channel: every piece of per-stream state (baselines,
        the exact-loss event-counter pairs, the Tier II window) is already an
        attribute rather than a global, so several channels need no new
        bookkeeping - one object each, dispatched on the channel byte."""
        spec = ap.PROFILES[name]
        return ChannelAnalyzer(name, spec["device_type"], spec["period"],
                               args.expect_watts, args.expect_rpm,
                               args.wheel_circ,
                               compat=make_verifier(device_number),
                               expect_bpm=args.expect_bpm,
                               channel=channel, device_number=device_number,
                               dropout_s=args.expect_dropout)

    extra: dict = {}
    records: list = []
    # The end of the run on the feed clock, where attestation freshness is
    # judged: the listen window's actual stop, or the capture's last packet.
    judge_at: float | None = None
    # Faults the run itself establishes, joined to window_faults() below.
    run_faults: list[str] = []

    if args.replay:
        # WHICH CHANNEL A REPLAYED STREAM WAS HEARD ON IS NOT IN THE FILE - the
        # channel is a fact about the receiver, not the sensor, and .antcap
        # has no column for it. So the paired --channel/--device-number
        # arguments label it instead; unpaired streams keep a null channel.
        # strict=True on both zips: per_channel_args() already refused a
        # mismatched count, so dropping a channel silently would report three
        # sensors' loss as two.
        channel_of_device = {number: channel
                             for number, channel in zip(device_numbers,
                                                        channels, strict=True)
                             if number}

        # One analyser per sensor. Grouping by device type alone would merge
        # a standard-page power meter and a torque-page one into one stream
        # and report the merge as loss, so device number is part of the key.
        streams: dict = {}
        for t, device_type, device_number, payload in ap.read_capture(args.replay):
            streams.setdefault((device_type, device_number), []).append(
                (t, payload))
            # .antcap records no duration: the last packet of ANY stream is
            # the latest the capture is known to have been listening.
            judge_at = t if judge_at is None else max(judge_at, t)

        ordered = []
        for (device_type, device_number), packets in sorted(streams.items()):
            mask = (ap.HR_PAGE_NUMBER_MASK
                    if device_type == ap.HRM_DEVICE_TYPE else 0xFF)
            pages = Counter(payload[0] & mask for _, payload in packets)
            name = profile_for(device_type, pages)
            analyzer = ChannelAnalyzer(
                f"{name} #{device_number}", device_type,
                period_for(device_type, name), args.expect_watts,
                args.expect_rpm, args.wheel_circ,
                compat=make_verifier(device_number),
                expect_bpm=args.expect_bpm,
                channel=channel_of_device.get(device_number),
                device_number=device_number)
            for t, payload in packets:
                analyzer.feed(t, payload)
            ordered.append(analyzer)
            if root is not None and not device_number:
                # A capture carries no per-packet sender, so a stream
                # recorded as #0 (a wildcard that never resolved) cannot be
                # attributed to anyone: its verifier stays pending and
                # UNVERIFIED, and the run says why rather than passing it.
                run_faults.append(
                    f"{analyzer.name}: recorded as #0 (sender unresolved), so "
                    f"--compat-key cannot attribute it - nothing in it can "
                    f"be verified")

        # A capture with no packets in it would otherwise pass: every check
        # below is "all channels pass", and all() of nothing is true. An empty
        # replay measures nothing, so it is a failure, not a clean result.
        if not ordered:
            run_faults.append("replay holds no sensor streams")

        if verbose:
            print(f"replayed {args.replay}: {len(ordered)} sensor stream(s)")
    else:
        dev = open_device(verbose, serial=args.serial, port=args.port,
                          baud=args.baud)
        reader = FrameReader(dev)

        print("\nOpening ANT+ receive channels")
        if not reset_stack(dev, reader):
            print("  FAIL: no startup message after reset")
            return 1

        enable_extended_messages(dev, reader)
        if not command(dev, reader, MESG_NETWORK_KEY_ID,
                       bytes([ap.ANT_PLUS_NETWORK_NUM]) + ANT_PLUS_KEY,
                       "ANT+ network key"):
            return 1

        analyzers = {}
        # T1: when each channel's OPEN completed - the moment a real receiver
        # would start expecting packets, relative to t_listen below.
        t_open: dict[int, float] = {}
        for name, channel, device_number, trans_type, rf_freq in zip(
                profiles, channels, device_numbers, trans_types, rf_freqs,
                strict=True):
            spec = ap.PROFILES[name]
            if not open_slave(dev, reader, channel, spec["device_type"],
                              spec["period"], device_number, trans_type,
                              rf_freq):
                print(f"  FAIL: channel {channel} ({name}) did not open")
                return 1
            t_open[channel] = time.monotonic()
            pinned = (f", pinned to #{device_number}" if device_number
                      else ", wildcard")
            print(f"  OK: channel {channel} - {spec['label']}{pinned}")
            analyzers[channel] = make_analyzer(name, channel, device_number)

        print(f"\nListening for {args.seconds:.0f} s")
        t_listen = time.monotonic()
        # The capture's times are relative to here. Its wall-clock value is
        # what lets captures from receivers in different processes be laid
        # on one time axis (ant_multi_verify.py --record-dir).
        t_listen_unix = time.time()
        extra = listen(dev, reader, analyzers, args.seconds, verbose, records)
        judge_at = extra.pop("listen_s", None)

        if "port_death" in extra:
            # Nothing to close on a port that is gone; trying would raise
            # again and lose the partial result this exists to keep.
            print(f"\n  ! port died at {extra['port_death']['t_s']:.1f} s: "
                  f"{extra['port_death']['error']}")
            with contextlib.suppress(Exception):
                close_device(dev)
        else:
            print("\nClosing")
            for channel in analyzers:
                command(dev, reader, MESG_CLOSE_CHANNEL_ID, bytes([channel]),
                        f"close ch{channel}")
                if not wait_for_close(reader, channel):
                    print(f"  ! channel {channel} never reported closed")
                command(dev, reader, MESG_UNASSIGN_CHANNEL_ID,
                        bytes([channel]), f"unassign ch{channel}")
            close_device(dev)
        ordered = list(analyzers.values())

        # T1: (t_listen - t_open[ch]) + the analyser's own first_t. Left at
        # None under --expect-dropout, which measures re-acquisition, not
        # initial acquisition.
        if args.expect_dropout is None:
            for analyzer in ordered:
                if (analyzer.first_t is not None
                        and analyzer.channel in t_open):
                    analyzer.time_to_first_packet_s = (
                        (t_listen - t_open[analyzer.channel])
                        + analyzer.first_t)

    if args.record and not args.replay:
        # The device number splits a capture back into per-sensor streams on
        # replay; sensors all #0 can't be split, and the merge reports as
        # loss. So: the identity heard with each payload, then the PINNED
        # device number. Zero is a wildcard's payload that came without one.
        pinned = dict(zip(channels, device_numbers, strict=True))
        resolved = [
            (t, device_type, sender or pinned.get(channel, 0), payload)
            for t, device_type, channel, payload, sender in records
        ]
        ap.write_capture(args.record, resolved, comments=[
            f"ant_verify.py, {args.seconds:.0f} s, profiles: "
            f"{', '.join(profiles)}",
            "channels: " + ", ".join(
                f"ch{channel}=#{number}" if number else f"ch{channel}=wildcard"
                for channel, number in zip(channels, device_numbers,
                                           strict=True)),
            f"expected {args.expect_watts} W, {args.expect_rpm} rpm",
            f"listen_start_unix={t_listen_unix:.6f}",
        ])
        print(f"\nwrote {args.record} ({len(records)} packets)")

    result = {
        "channels": [a.summary(args.max_loss, args.jitter_factor,
                               args.max_error, now=judge_at)
                     for a in ordered],
    }
    result.update(extra)
    accounting = loss_accounting(result)
    if accounting is not None:
        result["accounting"] = accounting
    # After accounting (unexplained_loss comes from it), before report()
    # (which prints derive()'s per-channel table).
    result["derived"] = derive(result)
    faults = run_faults + window_faults(result)
    if faults:
        result["window_faults"] = faults
    result["pass"] = (all(c["pass"] for c in result["channels"])
                      and (accounting is None or accounting["pass"])
                      and not faults)

    stack.close()

    if json_to_stdout:
        json.dump(result, sys.stdout, indent=2)
        sys.stdout.write("\n")
        return 0 if result["pass"] else 1

    report(result)
    for fault in faults:
        print(f"\n  ! {fault}")
    if args.json:
        with open(args.json, "w") as handle:
            json.dump(result, handle, indent=2)
        print(f"\nwrote {args.json}")

    print("\nPASS" if result["pass"] else "\nFAILED")
    return 0 if result["pass"] else 1


if __name__ == "__main__":
    sys.exit(main())
