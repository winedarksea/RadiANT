#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Reference race server for verified race power (docs/radiant-provenance-spec.md
12.1.10 server rules, 12.2, 12.4; provenance package 4c-server).

    python -m unittest tools.test_ant_race_server        (from the repo root)
    python tools/ant_race_server.py --config race.json   (TCP/TLS service)

The server holds the verifier side of every provenance session. It talks to
each entrant's UNTRUSTED relay (tools/ant_race_relay.py) in 12.4.2 records,
takes the scored feed (12.4.4) from the reference scorer
(tools/ant_race_scorer.py) over an input it configures, and writes one
receipt per entrant. What it does, by section:

  * 12.4.1  entrant binding: one connection token per entrant, one
            connection per (token, role), a new hello replaces the old one,
            an unknown token or another entrant's is refused and changes
            nothing; the server stamps every `rx` and `sent` record with its
            own monotonic clock at arrival; `seq` not above the last is
            dropped and counted, a jump is relay-side loss;
  * 12.1.10 the server's counter rules, through the verifier (at most six
            ahead, repeat only the most recently sent frame, one set T at a
            time; R81: a set T is repeated only while it is that frame); a
            close at the line; the RELEASE (R86) once the close echo and the
            final page have verified, or `settle_s` (10 s) after the close
            verified, whichever is first; every abandoned session closed and
            released;
  * 12.2.3-12.2.5 driving the verifier (tools/ant_provenance_verifier.py,
            whose API this file uses and never changes): opens with a fresh
            verifier key per session (never reused), statement fetches it
            wants (coalesced by the verifier), keepalives (several in the
            pen, then every 120 s, once before a decisive window, at once
            when a relay returns, and whenever the verifier asks to tighten);
  * 12.3    the transport around objects: GET_CERT as the probe (six probes,
            "no provenance"), reassembly of response frames, RESEND of
            missing frames (early, during the first pass, R45), and recovery
            when a RESEND cannot arrive inside the device's hold (a slow
            relay): the object is requested again, never charged;
  * 12.2.6  sessions, coverage and recovery: ready for verified start,
            "not covered", outages inside the idle timeout, a session lost
            in the same boot reopened as one merged interval, a reboot
            flagged, a standing vouch bit refused in competition mode;
  * 12.2.7  scored-stream rules: origin fields from configuration, sliding
            windows with the allowance, ONE alignment per ride, resolution
            not met, held values, sustained excess and eligibility, unscored
            time failing closed, boundary intervals at the lines, the close
            checks (the verifier's);
  * 12.2.8  verdicts, the verified power curve and the receipt;
  * 12.2.9  one device key, one entrant (EventRegistry), revocations judged
            on race time per interval, demo and competition mode.

INDEPENDENCE. This module never imports the reference scorer, the device
model, the session layer or the rig; tools/test_ant_race_server.py keeps it
so. The scored feed is parsed with the 12.4 record codec in
tools/ant_provenance.py.

TIME. The server's clock is an integer count of MICROSECONDS on its
monotonic clock (the verifier's unit); feed records are milliseconds on the
same clock. `RaceConfig.unix_at_zero` anchors it to wall time once
(12.2.5), for the context hash and for revocations.

PROVISIONAL VALUES (ADR 0026, section 12.5) live only in RacePolicy,
SettingsPolicy and the verifier's VerifierPolicy. None is a wire field.

Where section 12 left a choice the code takes the reading that fails closed
and marks it "(S<n>)"; the module's test file lists them.

Standard library only, plus the sibling provenance modules.
"""

from __future__ import annotations

import argparse
import bisect
import collections
import copy
import hashlib
import json
import logging
import math
import os
import secrets
import sys
from dataclasses import dataclass, field, replace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_trust as trust  # noqa: E402
import ant_provenance_verifier as ver  # noqa: E402
from ant_provenance_weight import WeightPolicy  # noqa: E402
from ant_provenance_weight_verify import (  # noqa: E402
    WeighInReceipt,
    WeightReplayState,
    verify_weigh_in,
)

US = 1_000_000
MS = 1_000
IDLE_S = 300            # normative device idle timeout (12.1.10), not policy
US_PER_C64 = ver.US_PER_C64
C64_PER_TICK = ver.C64_PER_TICK
US_PER_TICK = ver.US_PER_TICK
U32 = 1 << 32
RECEIPT_SCHEMA = "radiant-race-receipt/1"
SCALE_TYPE = 0x77
WKG_UNVERIFIED = "not verified W/kg"
WKG_CALCULATED = "W/kg calculated from the signed weigh-in"
WKG_BELOW = "in-game weight below weigh-in"
WKG_VERIFIED = "verified W/kg"

# Response object lengths in frames (12.3.5), for a RESEND whose frame 0 is
# missing.
EXPECTED_FRAMES = {"cert": 21, "plain": 20, "close": 22, "open": 26}
SCALE_CERT_FIRST_PASS_S = 15
SCALE_EXCHANGE_TIMEOUT_S = 60
# Distinct statement objects that may fail one weigh-in challenge; past
# this no more are checked until the next challenge. A statement is 20 pages
# and a 4 Hz channel carries about 240 in the 60 s of a challenge, so a
# stranger sending forged ones there fails about 12, short of the limit.
SCALE_FAILED_MAX = 32

# R175: the most frames any defined object of a kind has, and the frames a
# RESEND mask can name (a u32).
MAX_FRAMES = {k: max(pv.object_frame_count(n)
                     for (kk, _sub), n in pv.OBJECT_SHAPES.items() if kk == k)
              for k in {kk for kk, _sub in pv.OBJECT_SHAPES}}
RESEND_MASK_FRAMES = 32

# The longest record taken, as in the relay and the scorer (12.4).
MAX_LINE_BYTES = 4096

# The relay outages a receipt lists: the latest. The number of older ones left
# out is `outages_omitted` in its counts.
OUTAGES_MAX = 100

# The scored samples kept per entrant. A 4 Hz sensor gives four a second, and
# the scorer adds a held one for each page that arrives late: 404,000 in 24
# hours with pages up to 150 ms late. At the limit a feed holds about 310 MB
# and adds under a second to each of that entrant's receipts.
FEED_SAMPLES_MAX = 1_000_000

LOG = logging.getLogger("ant_race_server")
# The settings reason when energy agrees (12.2.4); R184.
AGREES = "energy agrees, settings ineligible"


def parse_line(line):
    """One record, its length checked before any decoding."""
    if len(line) > MAX_LINE_BYTES:
        raise pv.MalformedError("line too long")
    return pv.parse_record(line)


def header_count(kind: int, data: bytes) -> int | None:
    """R175: the frame count a frame 0 header gives, or None unless its
    kind, subtype and length are a defined object (12.3.5)."""
    length, subtype = data[0], data[1]
    if pv.OBJECT_SHAPES.get((kind, subtype)) != length:
        return None
    return pv.object_frame_count(length)

# Production methods of a scored stream (12.2.7). Only the first is scored in
# Milestone 1; every other is refused by name.
PRODUCED_LIVE = "live scoring feed"
PRODUCED_EXPORT = "confirmed export"
PRODUCED_RECORDING = "client recording"
PRODUCED_AGGREGATES = "aggregates"
PRODUCED_UNKNOWN = "unknown"
PRODUCTION_METHODS = (PRODUCED_LIVE, PRODUCED_EXPORT, PRODUCED_RECORDING,
                      PRODUCED_AGGREGATES, PRODUCED_UNKNOWN)
OBTAINED_PLATFORM = "platform"
OBTAINED_RIDER = "rider"

# Interval and window verdicts (12.2.8).
V_VERIFIED = "verified"
V_UNVERIFIED_SOURCE = "unverified source"
V_MISMATCH = "mismatch"
V_UNDER = "under-scored"
V_SETTINGS = "changed or unknown settings"
V_NOT_VOUCHED = "settings not vouched"
V_NOT_COVERED = "not covered"
V_RESOLUTION = "resolution not met"
V_HELD = "held-value over-credit"
V_EFFORT = "effort not verified"
V_LATE = "late"
V_DENIED = "verification denied"
V_REVOKED = "revoked"
V_CLOCK = "clock out of policy"
V_NO_CLOSURE = "no closure"
# R150: classes that carry no dev_norm (class 3, time and distance, always
# reports it unavailable); a dev_norm limit does not apply to them.
NO_DEV_NORM_CLASSES = (pv.CLASS_TREADMILL,)
V_LATE_CLOSE = "late close"     # R148 (f): after the device-hold bound
V_UNSCORED = "unscored"            # (S5) R42/R44: ineligible, never a pass
V_PENDING = "pending"              # the feed has not reached the window yet
V_NO_PROVENANCE = "no provenance"  # 12.3.13: six probes went unanswered
# R117: a timing shortfall outside a decisive window, reported only
V_TIMING_INFO = "resolution not met: timing (informational)"


# ── Policy (provisional, 12.5) ─────────────────────────────────────────────


@dataclass(frozen=True)
class SettingsPolicy:
    """The signed settings fields a race permits (12.2.4). None means the
    field is not constrained. Ranges are inclusive. Every value here is a
    policy value, never a wire field. `sources` maps a class to the
    measurement sources it permits; `required` names fields that may not be
    marked unavailable."""

    gain_range: tuple | None = None            # (lo, hi), 10000 = unity
    crank_range: tuple | None = None
    sources: tuple | None = None               # ((class, (source, ...)), ...)
    reported_kinds: tuple = (0, 1)
    cal_methods: tuple | None = None
    cal_max_age: int | None = None             # raw age field, if limited
    cal_over_air: bool = True
    dev_norm_range: tuple | None = None        # (lo, hi)
    required: tuple = ()                       # "left_gain", "right_gain",
    #                                            "crank_length", "dev_norm"

    def check(self, m: pv.Manifest) -> list:
        """[(field, value, permitted)] for every field out of policy."""
        s = m.settings
        out = []
        avail = {"left_gain": s.left_gain != pv.GAIN_UNAVAILABLE,
                 "right_gain": s.right_gain != pv.GAIN_UNAVAILABLE,
                 "crank_length": s.crank_length != pv.CRANK_UNAVAILABLE,
                 "dev_norm": s.dev_norm != pv.DEV_NORM_UNAVAILABLE}
        for name in self.required:
            if not avail.get(name, True):
                out.append((name, "unavailable", "required"))
        if self.gain_range is not None:
            lo, hi = self.gain_range
            for name in ("left_gain", "right_gain"):
                v = getattr(s, name)
                if avail[name] and not lo <= v <= hi:
                    out.append((name, v, [lo, hi]))
        if self.crank_range is not None and avail["crank_length"]:
            lo, hi = self.crank_range
            if not lo <= s.crank_length <= hi:
                out.append(("crank_length", s.crank_length, [lo, hi]))
        if self.sources is not None:
            allowed = dict(self.sources).get(m.cls, ())
            if m.source not in allowed:
                out.append(("source", m.source, list(allowed)))
        if s.reported_kind not in self.reported_kinds:
            out.append(("reported_kind", s.reported_kind,
                        list(self.reported_kinds)))
        if self.cal_methods is not None and \
                s.cal_method not in self.cal_methods:
            out.append(("cal_method", s.cal_method, list(self.cal_methods)))
        if self.cal_max_age is not None and \
                (s.cal_age == pv.CAL_AGE_UNAVAILABLE or
                 (s.cal_age & 0x7FFF) > self.cal_max_age):
            out.append(("cal_age", s.cal_age, self.cal_max_age))
        if not self.cal_over_air and s.cal_over_air:
            out.append(("cal_over_air", 1, 0))
        if self.dev_norm_range is not None and avail["dev_norm"]:
            lo, hi = self.dev_norm_range
            if not lo <= s.dev_norm <= hi:
                out.append(("dev_norm", s.dev_norm, [lo, hi]))
        return out

    def to_obj(self) -> dict:
        return {"gain_range": self.gain_range,
                "crank_range": self.crank_range,
                "sources": None if self.sources is None else
                {str(c): list(v) for c, v in self.sources},
                "reported_kinds": list(self.reported_kinds),
                "cal_methods": self.cal_methods,
                "cal_max_age": self.cal_max_age,
                "cal_over_air": self.cal_over_air,
                "dev_norm_range": self.dev_norm_range,
                "required": list(self.required)}


# The device's checkpoint budget by carriage (serving channel type): the
# floor T code and the budget in sixteenths of a page per second, where one
# session at T code c loads 8 >> c (12.3.11 FE-C, 12.3.12 Bicycle Power).
# Spec values the device enforces, not policy: R169 asks for a T the device
# can grant instead of one it will refuse.
CARRIAGE_T_BUDGET = {0x11: (1, 4), 0x0B: (0, 9)}

# R160, R171: the reference scoring method each authenticated class implies
# (tools/ant_race_scorer.py METHOD_BY_CLASS); a class with none (class 3,
# time and distance) is never scored power verified.
SCORING_METHOD_BY_CLASS = {pv.CLASS_TRAINER: "accumulated",
                           pv.CLASS_POWER_METER: "instantaneous"}


@dataclass(frozen=True)
class RacePolicy:
    """Every provisional race-server value (12.5, ADR 0026). A platform's
    policy may change a value; it may not drop a rule.

    Times are seconds unless named otherwise; energies joules; powers
    watts. `g_sched_ms` is keyed by (channel type, scorer method);
    `rev_cap_ms` by measurement source (0 for a trainer: no revolution
    term). `detect_fraction` is the inflation each window must be able to
    detect, as a fraction of its verified energy (12.2.7 "resolution not
    met")."""

    name: str = "reference"
    version: str = "m1-provisional"
    default_t_code: int = 3                    # T = 16 s (12.2.7)
    line_t_code: int = 1                       # R161, T = 4 s
    line_lead_s: float = 40.0
    gun_dense_tail_s: float = 40.0
    # F5: a line window is not densified while the relay has been silent
    # for over 2 x the session's T + this.
    line_silence_margin_s: float = 4.0
    line_silence_t_multiple: int = 2           # the 2 in "2 x T + margin"
    sessions_per_entrant: int = 1
    keepalive_s: int = 120                     # 12.2.5 reference
    pen_keepalives: int = 3
    pen_keepalive_gap_s: int = 5
    decisive_lead_s: int = 20
    settle_s: int = 10                         # R86
    echo_retry_s: int = 3
    echo_retries: int = 2
    close_retry_s: int = 4
    release_repeats: int = 3                   # only after a failed result
    frame_retries: int = 3                     # a request frame not acked
    # A retry or RESEND waits at least this many relay round trips plus
    # this margin (the relay's own latency never reads as a loss).
    retry_round_trips: int = 2
    retry_margin_s: int = 2
    last_frame_wait_s: float = 2.0
    resend_gap_s: float = 3.0                  # a frame gap during a pass
    resend_quiet_s: float = 20.0              # minimum wait for a tail
    resend_interval_min_s: float = 0.5         # R159 pacing estimate bounds
    resend_interval_max_s: float = 8.0
    resend_gap_intervals: float = 2.0
    resend_tail_intervals: float = 3.0
    # R159: advancing first-pass frames before their interval is trusted
    # (two intervals), and how far a gap must lie behind the last frame
    # received before the early RESEND names it.
    resend_estimate_frames: int = 3
    resend_early_lead_frames: int = 2
    # R159: round trips added to a RESEND's drain time, and to the object
    # timeout before an object with no frame is taken as lost.
    resend_drain_round_trips: int = 2
    resend_cap: int = 4                        # 12.3.10
    close_resend_cap: int = 12                 # exempt on the device
    object_timeout_s: float = 90.0
    probe_count: int = 6                       # 12.3.13 reference
    probe_gap_s: float = 2.0
    open_retry_s: float = 32.0                 # the open window is 30 s
    open_lost_retry_s: float = 2.0             # opening statement lost
    open_timeout_extra_s: float = 120.0        # an opening statement late
    open_timeout_round_trips: int = 4
    opens_in_flight_max: int = 3               # concurrent opens
    open_after_close_s: float = 60.0           # a settling close first
    ctl_repeat_s: float = 3.0                  # a pending frame repeated
    status_wait_cap_s: int = 60                # R97: RATE_LIMITED honoured
    cert_checks_per_fetch: int = 8             # R182: chain checks a window
    # R97 pacing after a status: an open waits at least this (with a
    # RATE_LIMITED detail); a fetch or a certificate probe waits this
    # without one.
    status_open_wait_min_s: int = 2
    status_fetch_wait_s: int = 3
    status_cert_wait_s: int = 3
    reprobe_s: float = 60.0                    # R98: "no provenance" again
    resolution_u_s: float = 1.5                # R92: placement u bound
    boundary_resolution_s: float = 32.0        # R94: straddling interval
    # R168: where the R161 schedule was in effect at the finish, the SPV
    # finish straddle bound is 2 x the line T granted + this (12 s at 4 s).
    dense_finish_margin_s: float = 4.0
    dense_finish_t_multiple: int = 2           # the 2 in "2 x T + margin"
    # R139: a straddle at a decisive window over this many x T is
    # "resolution not met".
    decisive_straddle_t_multiple: int = 2
    eligibility_straddle_s: float = 64.0       # R166
    idle_margin_s: int = 15
    eligibility_threshold_s: int = 300         # 12.2.7, provisional
    tolerance_fraction: float = 0.02           # f
    g_sched_default_ms: int = 1250             # a type the table lacks
    g_sched_ms: tuple = (((0x11, "instantaneous"), 1250),
                         ((0x11, "accumulated"), 1250),
                         ((0x0B, "instantaneous"), 750),
                         ((0x0B, "accumulated"), 750))
    rev_cap_ms: tuple = ((3, 1200), (4, 1200), (5, 1200), (6, 1200),
                         (7, 1200))
    event_power_cap_w: int = 2000
    set_aside_t: int = 2                       # 2 x the granted T
    set_aside_cap_s: int = 2                   # at most 2 s x P_event
    max_gap_s: int = 64
    accumulated_horizon_ms: int = 20_000       # R160 reference scorer
    crank_hold_window_j: float = 1_000.0       # R164
    crank_hold_window_s: float = 2.5
    crank_hold_j_per_hour: float = 2_000.0
    boundary_ceiling_w: int = 2500
    detect_fraction: float = 0.10
    late_deadline_s: int = 600
    window_extra_s: tuple = (300, 1200)
    window_doubling_max_s: int = 64
    grid_c64: int = 16                         # 0.25 s stretch grid
    consistency_slack_s: int = 1               # a chain link's tick slack
    max_offsets: int = 1025
    require_verified_start: bool = False
    accept_standing_vouch: bool = False        # bench: accept-negative
    verifier: ver.VerifierPolicy = field(
        default_factory=lambda: ver.VerifierPolicy(fetch_timeout_s=330))
    settings: SettingsPolicy = field(default_factory=SettingsPolicy)

    def g_sched_us(self, devtype: int, method: str) -> int:
        return dict(self.g_sched_ms).get((devtype, method),
                                         self.g_sched_default_ms) * MS

    def retry_floor_us(self, rt_us: int) -> int:
        """The least wait before a retry or RESEND: `retry_round_trips`
        relay round trips plus `retry_margin_s`."""
        return self.retry_round_trips * rt_us + self.retry_margin_s * US

    def g_rev_us(self, source: int) -> int:
        return dict(self.rev_cap_ms).get(source, 0) * MS

    def to_obj(self) -> dict:
        obj = {}
        for k in self.__dataclass_fields__:
            v = getattr(self, k)
            if k == "verifier":
                v = v.to_obj()
            elif k == "settings":
                v = v.to_obj()
            elif k in ("g_sched_ms", "rev_cap_ms"):
                v = [[list(a) if isinstance(a, tuple) else a, b]
                     for a, b in v]
            elif isinstance(v, tuple):
                v = list(v)
            obj[k] = v
        return obj


# ── Configuration ──────────────────────────────────────────────────────────


@dataclass(frozen=True)
class FeedInput:
    """A server-side input for one entrant's scored stream. The origin
    fields are THIS configuration, never read from the stream (12.2.7)."""

    name: str
    obtained_from: str = OBTAINED_PLATFORM
    produced_as: str = PRODUCED_LIVE
    declared: str = pv.REFERENCE_FEED        # what a feed on it must declare
    clock_offset_ms: int = 0

    def __post_init__(self):
        if self.obtained_from not in (OBTAINED_PLATFORM, OBTAINED_RIDER):
            raise ValueError("obtained_from is platform or rider")
        if self.produced_as not in PRODUCTION_METHODS:
            raise ValueError("produced_as is one of %s"
                             % (PRODUCTION_METHODS,))


@dataclass(frozen=True)
class EntrantConfig:
    """One entrant. `channel` is the provenance serving channel the relay
    sends requests on; `declared` the power-source channel bound into the
    challenge (12.4.5) and scored (default: the serving channel). `cert`
    is a kept certificate (a returning device skips the fetch, 12.2.6).
    `scale_channel` and `scale_cert` configure the separate weigh-in link."""

    id: str
    token: bytes
    channel: pv.Channel
    feed: FeedInput
    declared: pv.Channel | None = None
    cert: bytes | None = None
    scale_channel: pv.Channel | None = None
    scale_cert: bytes | None = None
    provenance_carriage: str = "ant"

    def __post_init__(self):
        if len(self.token) < 16:
            raise ValueError("a connection token has at least 128 bits "
                             "(12.4.1)")
        if self.scale_channel is not None and self.scale_channel.type != SCALE_TYPE:
            raise ValueError("scale_channel must be a weight scale")
        if self.scale_cert is not None and self.scale_channel is None:
            raise ValueError("scale_cert requires a scale channel")
        if self.provenance_carriage not in ("ant", "ble"):
            raise ValueError("provenance_carriage is ant or ble")

    @property
    def power_channel(self) -> pv.Channel:
        return self.declared or self.channel


@dataclass
class RaceConfig:
    """A race. `gun_us` and `end_us` are server times (None until known);
    platforms supply the planned gun and per-entrant finish estimates as
    `scheduled_gun_us` and `expected_finish_us` before their lead windows.
    They guide checkpoint requests only. Actual crossings still come from
    `RaceServer.gun()` and `RaceServer.finish()`.
    `decisive` is [(start us, end us, required T code or None)];
    `lines` intermediate lines in server time; `event` the EventRegistry
    shared by the races of one event (12.2.9). `weigh_in_window_us` is the
    league's inclusive window on the same server clock."""

    race: str
    unix_at_zero: int = 1_796_000_000          # unix s at server time 0
    gun_us: int | None = None
    end_us: int | None = None
    decisive: list = field(default_factory=list)
    lines: list = field(default_factory=list)
    weigh_in_window_us: tuple[int, int] | None = None
    weight_tolerance_centi_kg: int = 0
    scheduled_gun_us: int | None = None
    expected_finish_us: dict[str, int] = field(default_factory=dict)

    def __post_init__(self):
        if self.weigh_in_window_us is not None:
            start, end = self.weigh_in_window_us
            if start >= end:
                raise ValueError("weigh-in window must have increasing bounds")
        if self.weight_tolerance_centi_kg < 0:
            raise ValueError("weight tolerance must be non-negative")

    def unix_s(self, t_us: int) -> int:
        return self.unix_at_zero + t_us // US

    def unix_ms(self, t_us: int) -> int:
        return self.unix_at_zero * 1000 + t_us // MS


class EventRegistry:
    """One device key, one entrant (12.2.9): every (race, entrant, span) a
    device key served, keyed on its fingerprint, so a superseded and a
    reissued certificate for one key count as one device."""

    def __init__(self):
        self.weight_replay = WeightReplayState()
        # fp -> [[race, eid, a, b, session]]
        self.uses = collections.defaultdict(list)

    def note(self, fingerprint: bytes, race: str, entrant: str, a: int,
             b: int, session=None) -> None:
        """The span one session served, replacing what that session noted
        before (its race span changes when the gun or the finish comes,
        R111, R121)."""
        for u in self.uses[fingerprint]:
            if u[0] == race and u[1] == entrant and u[4] == session:
                u[2], u[3] = a, b
                return
        self.uses[fingerprint].append([race, entrant, a, b, session])

    def forget(self, fingerprint: bytes, race: str, entrant: str,
               session) -> None:
        self.uses[fingerprint] = [
            u for u in self.uses[fingerprint]
            if not (u[0] == race and u[1] == entrant and u[4] == session)]

    def flags(self, fingerprint: bytes, race: str, entrant: str) -> list:
        """The other entrants this key served in overlapping race time in
        this event (spans are server time, one clock per event)."""
        mine = [u for u in self.uses.get(fingerprint, ())
                if u[0] == race and u[1] == entrant]
        out = []
        for u in self.uses.get(fingerprint, ()):
            if u[1] == entrant:
                continue
            for m in mine:
                if u[2] <= m[3] and m[2] <= u[3]:
                    out.append({"entrant": u[1], "race": u[0],
                                "fingerprint": fingerprint.hex()})
                    break
        return out


# ── Requests and objects (12.3) ────────────────────────────────────────────


@dataclass
class Request:
    """One request the server issued: a probe, an open, a fetch, a RESEND
    or a control frame. `frames` are the request frames in order."""

    op: int
    tid: int
    frames: list
    purpose: str                  # cert, open, fetch, weigh-in, resend, ctl
    issued: int
    session: object = None
    nonce: bytes | None = None
    sent_ids: dict = field(default_factory=dict)   # index -> [ids]
    acked: set = field(default_factory=set)
    failed: dict = field(default_factory=dict)     # index -> count
    next_index: int = 0
    last_issued_at: int | None = None
    result_at: int | None = None
    done: bool = False


@dataclass
class Partial:
    """A response object being reassembled."""

    kind: int
    toggle: int
    parts: dict = field(default_factory=dict)
    first_seen: int = 0
    last_seen: int = 0
    resends: int = 0
    last_resend: int | None = None
    resend_queued: int = 0
    resend_interval_us: float = 0
    first_pass_frames: int = 0
    first_pass_at: int = 0
    lost: bool = False
    held_slot: int | None = None   # kind 1 H = 1 guesses, tried in order
    not_held: set = field(default_factory=set)  # R156: close slots refused
    refetches: int = 0             # R156: refetched after a bad signature

    def count(self, expect: int | None) -> int | None:
        """R175: frame 0's count when it is a defined header (one that is
        not was dropped on receipt), else the expected count."""
        if 0 in self.parts:
            n = header_count(self.kind, self.parts[0])
            if n is not None:
                return n
        return expect

    def missing(self, count: int) -> list:
        return [i for i in range(count) if i not in self.parts]


# R185: the distinct opening objects an entrant keeps with their first
# arrival (EntrantState.opening_objs), and the cheap-check results it keeps
# (EntrantState.stmt_checks).
OPENING_OBJS_MAX = 16
OPEN_FIRSTS_MAX = 256       # per open in flight: digest -> first arrival
STMT_CHECKS_MAX = 1024


def _digest(b: bytes) -> bytes:
    return hashlib.sha256(bytes(b)).digest()


@dataclass
class SessionRecord:
    """The server's side of one verifier session."""

    vs: ver.VerifierSession
    index: int
    nonce: bytes
    preimage: bytes
    context_hash: bytes
    requested_t: int
    created: int
    open_req: Request | None = None
    opened_at: int | None = None
    opening_obj: bytes | None = None
    opening_ok: bool = False        # opening_obj passed check_statement
    # R185, while the open is in flight: digest -> the first arrival of
    # each distinct object offered (kept even when the entrant's object
    # store is full, so a replay never moves an arrival that matters).
    opening_firsts: dict = field(default_factory=dict)
    statements: list = field(default_factory=list)  # [(arrival, result)]
    close_obj: bytes | None = None
    ka_due: int | None = None
    ka_wait: list | None = None   # [counter, sent at, repeats]
    last_confirm: int | None = None
    close_wanted: int | None = None
    crossing: int | None = None
    close_sent_at: int | None = None
    close_repeat_at: int | None = None
    close_verified_at: int | None = None
    release_sent_at: int | None = None
    release_failed: int = 0
    ended: str | None = None
    refused: str | None = None
    late_close_at: int | None = None
    ready_at: int | None = None
    pen_sent: int = 0
    want_t: int | None = None
    set_t_at: int | None = None
    reboot_end: int | None = None   # R155: a later boot's boot_hi (R185)
    boot_hi: int | None = None      # R185: this boot started no later
    latched: tuple | None = None    # R157: (life, close) once one passed
    confirmed_seen: int = 0         # the confirmed counter last_confirm saw
    line_t_target: int | None = None
    # R169: the line or decisive window in effect at the last poll, the set
    # T last sent as (counter, T code, window), and per window the T codes
    # the device refused there (never requested again in that window).
    t_window: tuple | None = None
    set_t_sent: tuple | None = None
    t_refused: dict = field(default_factory=dict)

    @property
    def live(self) -> bool:
        return self.ended is None and self.vs.state in ("opening", "active")


def device_hold_bounds(r: SessionRecord, policy, rt_us: int) -> tuple:
    """R148 clarified (d), (e): (life, close), the latest server times the
    device could still hold the session, and could still hold a signed
    close, anchored on device-accept evidence, never on the server's own
    repeats. The anchor is the arrival of the last confirmed accept (no
    earlier than the accept itself; the opening before any). The server
    may be up to six counters ahead (12.1.10): a relay holding each
    unconfirmed command until just before the idle timeout lets the
    device accept the n-th one IDLE_S x n after the anchor. So the
    session lives to anchor + (ahead + 1) x IDLE_S, and a close (counter
    c) is signed by anchor + (c - confirmed) x IDLE_S and held 5 min.
    Both add the idle margin and the larger of the round trip and
    close_retry_s. `close` is None until a close has been sent.

    R155, R185: a verified opening under the same key with a higher boot
    counter proves the device no longer holds this session once that boot
    began: both bounds end at that later boot's latest possible start
    (`reboot_end`, the later opening's boot_hi: its arrival less its
    signed tick's span plus the drift bound), never at the later session's
    creation. The cap applies also once latched: it only shortens the
    bounds, and it must, because the old session usually latches (at its
    idle end, which is when the entrant reopens) before the later opening
    verifies. R157: once the bound has passed it is latched (`latched`):
    no later echo, close or reconnection re-anchors or lengthens it. The
    latched pair is the uncapped one, so a cap that is later withdrawn
    (R185: the later boot's clock went out of policy, or the earlier boot
    proved alive after it) gives the uncapped bound back."""
    life, close = uncapped_hold_bounds(r, policy, rt_us)
    cap = getattr(r, "reboot_end", None)
    if cap is not None:
        life = min(life, cap)
        close = None if close is None else min(close, cap)
    return life, close


def uncapped_hold_bounds(r: SessionRecord, policy, rt_us: int) -> tuple:
    """device_hold_bounds without the R155/R185 reboot cap: the latched
    pair once latched, else the pair from the accept anchor."""
    latched = getattr(r, "latched", None)
    if latched is not None:
        return latched
    vs = r.vs
    anchor = r.last_confirm if r.last_confirm is not None else \
        r.opened_at if r.opened_at is not None else r.created
    slack = policy.idle_margin_s * US + max(policy.close_retry_s * US, rt_us)
    # The confirmed counter the anchor belongs to: one confirmed since the
    # last poll has not moved the anchor yet (R157 tests the bound first).
    confirmed = getattr(r, "confirmed_seen", vs.confirmed)
    ahead = max(0, vs.next_counter - 1 - confirmed)
    life = anchor + (ahead + 1) * IDLE_S * US + slack
    close = None
    if vs.close_counter is not None:
        n = max(0, vs.close_counter - confirmed)
        close = anchor + n * IDLE_S * US + ver.CLOSE_HOLD_US + slack
    return life, close


def proven_alive(r: SessionRecord):
    """R185: the latest server time at which this session's device was
    certainly running, from its own verified points (checkpoints, plain
    statements, the final page): each point's device time placed at the
    mapping's lower offset bound at its arrival. None without one, and
    None when the session's clock is out of policy or its mapping is
    empty (no placement is then proof of anything). An arrival alone
    proves nothing (a relay can hold a page)."""
    vs = r.vs
    if getattr(vs, "clock_fault", False) or vs.mapping.empty:
        return None
    best = None
    cands = []
    if vs.checkpoints:
        cp = vs.checkpoints[-1]
        cands.append((cp.tick * vs.c64_per_tick, cp.arrival))
    if r.statements:
        arrival, stmt = r.statements[-1]
        cands.append((stmt.manifest.tick * vs.c64_per_tick, arrival))
    if vs.final is not None:
        cands.append((vs.final["device_time"], vs.final["arrival"]))
    for d, arrival in cands:
        lo, hi = vs.mapping.lo(arrival), vs.mapping.hi(arrival)
        if lo is not None and (hi is None or lo <= hi):
            t = d * US_PER_C64 + lo
            best = t if best is None else max(best, t)
    return best


def bound_of(bounds: tuple) -> int:
    """The device-hold bound that ends a session with no signed close: the
    close bound once a close was sent, else the life bound."""
    life, close = bounds
    return life if close is None else close


class EntrantState:
    """Everything the server holds for one entrant."""

    def __init__(self, cfg: EntrantConfig, policy: RacePolicy):
        self.cfg = cfg
        self.budget = ver.EntrantBudget(policy.verifier.R)
        self.dv = ver.DeviceVerifier(
            self.budget, ver.BLE if cfg.provenance_carriage == "ble" else ver.ANT)
        self.sessions: list = []
        self.cert = None if cfg.cert is None else pv.Certificate.decode(
            cfg.cert)
        self.cert_bytes = cfg.cert
        self.chain = None                     # trust.ChainResult at fetch
        self.certs_seen = []                  # [(at, cert bytes, chain)]
        self.conn = None                      # provenance connection
        self.rx_last_seq = -1
        self.conn_seen = None
        self.outages = []                     # [[start, end or None]]
        self.next_id = 1
        self.issues = {}                      # send id -> (Request, index)
        self.tid = 0
        self.requests_by_tid = {}
        self.obj_req = None                   # the one object request
        self.probes = 0
        self.probe_at = None
        self.no_provenance = False
        self.no_provenance_at = 0
        self.no_provenance_standing = False   # R116: the receipt's verdict
        self.probe_failures = 0               # R116: failed probe results
        self.probe_failed_at = None
        self.cert_wanted = cfg.cert is None
        self.cert_failed_since = None         # R177: a failed fetch's start
        self.refused_after_verified = False   # R177: verified sessions kept
        self.partials = {}                    # (kind, toggle) -> Partial
        self.completed = {}                   # (kind, toggle) -> frames
        self.next_open_at = 0
        self.want_sessions = 0
        self.rt_samples = collections.deque(maxlen=8)
        self.stats = collections.Counter()
        self.feed = None                      # FeedState
        self.finished = None                  # crossing time
        self.final_at = None                  # first final receipt served
        # R157: the first final receipt, and the first final W/kg receipt
        # of each interval ((kind, index) -> [at, receipt, trust state]),
        # served from then on; the trust state (revocations) each was last
        # served under, so a later revocation is noted once.
        self.final_receipt = None
        self.final_end = None                 # the race end it latched at
        self.final_trust = None
        self.final_wkg = {}
        # R185: digest -> [opening object, first arrival, the opens in
        # flight it was offered to], and (object, certificate, verifier
        # key, context hash) -> cheap check.
        self.opening_objs = {}
        self.stmt_checks = {}
        self.rx_at = None                     # the last relay record (F5)
        self.left = False
        self.fetch_after = 0
        # R182: a certificate refusal and a standing-vouch refusal are kept
        # apart (`refused` is either, for the open gate).
        self.cert_refused = None
        self.vouch_refused = None
        self.cert_refused_unproven = None     # R181: not final, re-probed
        self.cert_checks = 0                  # R182: in this fetch window
        self.faults = 0                       # R175: exceptions contained
        self.statements_by_epoch = {}
        self.reboots = []
        self.notes = []

    @property
    def refused(self) -> str | None:
        """A final refusal of either kind: no new session opens."""
        return self.cert_refused or self.vouch_refused

    @property
    def rt_us(self) -> int:
        """The relay round trip: the least of the recent send-to-sent
        times (queueing behind other frames only adds to it)."""
        return min(self.rt_samples) if self.rt_samples else 0

    def outage(self, start: int, end: int | None) -> None:
        self.outages.append([start, end])
        if len(self.outages) > OUTAGES_MAX:
            del self.outages[0]
            self.stats["outages_omitted"] += 1

    def note(self, at, what, detail=None):
        if len(self.notes) < 5000:
            self.notes.append((at, what, detail))


class ScaleState(EntrantState):
    """Independent object-transfer state on the entrant's scale channel."""

    def __init__(self, cfg: EntrantConfig, policy: RacePolicy):
        super().__init__(replace(cfg, channel=cfg.scale_channel, declared=None,
                                 cert=cfg.scale_cert, scale_channel=None,
                                 scale_cert=None), policy)
        self.challenge: bytes | None = None
        self.deadline_us = 0
        self.policy: WeightPolicy | None = None
        self.latest: WeighInReceipt | None = None
        self.accepted: WeighInReceipt | None = None
        # The latest authenticated reading, kept across later requests
        # (`latest` is the current request's only), and the latest
        # request's server time: what the W/kg receipt's reasons and
        # latch time follow (wkg_receipt).
        self.reading: WeighInReceipt | None = None
        self.requested_at_us: int | None = None
        self.platform_weight_centi_kg: int | None = None
        # Digests of the statements that failed this challenge: each costs
        # its signature check once.
        self.failed_statements: set[bytes] = set()


# ── The scored feed (12.4.4) ───────────────────────────────────────────────


class FeedState:
    """One entrant's scored feed on its configured input."""

    def __init__(self, inp: FeedInput):
        self.input = inp
        self.header = None
        self.refused = None
        self.samples = []                     # (t0 us, t1 us, w, fresh, ch)
        self.last_seq = -1
        self.closed = False
        self.closed_at = None                 # server time of close_feed
        self.stats = collections.Counter()


# ── The server ─────────────────────────────────────────────────────────────


class RaceServer:
    """The reference race server. Transport-free: records come in through
    `handle_line` (relay connections) and `handle_feed_line` (feed inputs)
    with the server's arrival time, and `emit(conn, line)` sends a JSON
    Lines record to a relay connection. `poll(now)` runs the timers.

    `trust_ctx` is the trust context (tools/ant_provenance_trust.py):
    demo or competition mode, the policy file, revocations."""

    def __init__(self, race: RaceConfig, entrants, *, trust_ctx,
                 policy: RacePolicy | None = None, emit=None,
                 event: EventRegistry | None = None, rng=None):
        self.race = race
        self.p = policy or RacePolicy()
        self.trust = trust_ctx
        self.emit = emit or (lambda conn, line: None)
        self.event = event or EventRegistry()
        self.rng = rng or secrets.SystemRandom()
        self.entrants = {}
        self.scales: dict[str, ScaleState] = {}
        self.by_token = {}
        self.by_feed = {}
        for cfg in entrants:
            if cfg.id in self.entrants:
                raise ValueError("entrant %r twice" % cfg.id)
            if cfg.channel.type == SCALE_TYPE or cfg.power_channel.type == SCALE_TYPE:
                raise ValueError("a weight scale cannot supply race power")
            st = EntrantState(cfg, self.p)
            st.feed = FeedState(cfg.feed)
            self.entrants[cfg.id] = st
            if cfg.scale_channel is not None:
                self.scales[cfg.id] = ScaleState(cfg, self.p)
            key = cfg.token.hex()
            if key in self.by_token:
                raise ValueError("a token is issued twice")
            self.by_token[key] = cfg.id
            if cfg.feed.name in self.by_feed:
                raise ValueError("feed input %r twice" % cfg.feed.name)
            self.by_feed[cfg.feed.name] = cfg.id
        self.conns = {}                       # conn -> (eid, role)
        self.used_keys = set()                # verifier keys never reused
        self.now = 0
        self.stats = collections.Counter()

    # ── 12.4.1 connections ───────────────────────────────────────────────

    def issued(self) -> dict:
        """The issued set the scorer checks tokens against: token hex ->
        entrant (12.4.1)."""
        return dict(self.by_token)

    def handle_line(self, conn, line, now: int) -> None:
        """One JSON Lines record on relay connection `conn`, stamped with
        the server's monotonic clock at arrival (12.4.2)."""
        self._clock(now)
        self.stats["records"] += 1
        try:
            rec = parse_line(line)
        except (pv.MalformedError, UnicodeDecodeError, ValueError,
                RecursionError):
            self.stats["malformed"] += 1
            return
        self.handle_record(conn, rec, now)

    def handle_ble_page(self, conn, payload: bytes, now: int) -> None:
        """Trusted transport adapter for one reassembled BLE page payload.

        The relay connection remains untrusted and is bound exactly as the
        ANT JSON-line relay is. Payload subtype 1 plus 20 bytes is the full
        BLE semantic checkpoint; the four notice subtypes carry the existing
        compact 7-byte ANT notice body and are reconstructed before dispatch.
        """
        self._clock(now)
        bound = self.conns.get(conn)
        if bound is None or bound[1] != "provenance":
            self.stats["unbound"] += 1
            return
        st = self.entrants[bound[0]]
        if st.cfg.provenance_carriage != "ble":
            st.stats["rx_other_carriage"] += 1
            return
        page = bytes(payload)
        if len(page) == 8 and page[0] < 4 and page[1] & 0x80 and \
                ((page[1] >> 4) & 3) == page[0]:
            page = bytes((pv.PAGE_SESSION,)) + page[1:]
        elif len(page) != 21 or page[0] != 1:
            st.stats["rx_ble_malformed"] += 1
            return
        st.stats["rx"] += 1
        st.rx_at = now
        try:
            self._session_page(st, page, now)
        except Exception as exc:  # noqa: BLE001
            self._fault(st, now, "ble-page", exc)

    def handle_ble_checkpoint(self, conn, body: bytes, now: int) -> None:
        """Deliver the checkpoint semantic tuple (without subtype byte)."""
        self.handle_ble_page(conn, b"\x01" + bytes(body), now)

    def handle_record(self, conn, rec, now: int) -> None:
        self._clock(now)
        if isinstance(rec, pv.Hello):
            self._hello(conn, rec, now)
            return
        bound = self.conns.get(conn)
        if bound is None:
            self.stats["unbound"] += 1
            return
        st = self.entrants[bound[0]]
        try:
            if isinstance(rec, pv.Rx):
                self._rx(st, rec, now)
            elif isinstance(rec, pv.Sent):
                scale = self.scales.get(st.cfg.id)
                dest = (scale if scale is not None and rec.id in scale.issues
                        else st)
                self._sent(dest, rec, now)
            else:
                self.stats["ignored"] += 1
        except Exception as exc:          # noqa: BLE001 (R175)
            self._fault(st, now, "record", exc)

    def _fault(self, st: EntrantState, now: int, where: str,
               exc: BaseException) -> None:
        """R175: an exception while handling one entrant fails closed for
        that entrant only (its receipt is not eligible) and is logged; the
        other entrants are still served."""
        st.faults += 1
        st.stats["fault_" + where] += 1
        self.stats["faults"] += 1
        st.note(now, "fault", (where, type(exc).__name__, str(exc)[:200]))
        if st.faults == 1:
            LOG.warning("entrant %s: %s while handling a %s; the entrant "
                        "fails closed", st.cfg.id, type(exc).__name__, where,
                        exc_info=exc)

    def _clock(self, now: int) -> None:
        if now < self.now:
            raise ValueError("the server clock is monotonic")
        self.now = now

    def _hello(self, conn, h: pv.Hello, now: int) -> None:
        eid = None
        tok = h.token.hex()
        for issued, e in self.by_token.items():
            if secrets.compare_digest(issued, tok):
                eid = e
        if eid is None or h.role != "provenance":
            # Refused: an existing binding and its sequence space stay
            # untouched (12.4.1, R35).
            self.stats["hello_refused"] += 1
            return
        st = self.entrants[eid]
        old = st.conn
        if old is not None and old != conn:
            self.conns.pop(old, None)
            self.stats["replaced"] += 1
        self.conns[conn] = (eid, "provenance")
        st.conn = conn
        st.rx_last_seq = -1
        # R98: "no provenance" clears on a new hello.
        st.no_provenance = False
        st.no_provenance_standing = False
        st.probes = 0
        st.probe_at = None
        st.probe_failures = 0
        st.probe_failed_at = None
        self._lost_sends(st, now)
        scale = self.scales.get(eid)
        if scale is not None:
            scale.conn = conn
            self._lost_sends(scale, now)
        if st.outages and st.outages[-1][1] is None:
            st.outages[-1][1] = now
        elif old is not None and old != conn:
            st.outage(now, now)
        st.note(now, "relay connected", conn)
        # 12.2.6: a keepalive as soon as the relay returns.
        for r in st.sessions:
            if r.live and r.vs.state == "active":
                r.ka_due = now
        if st.want_sessions == 0 and not st.left:
            st.want_sessions = self.p.sessions_per_entrant

    def disconnect(self, conn, now: int) -> None:
        """The relay connection closed: a relay outage starts (12.2.6)."""
        self._clock(now)
        bound = self.conns.pop(conn, None)
        if bound is None:
            return
        st = self.entrants[bound[0]]
        if st.conn == conn:
            st.conn = None
            st.outage(now, None)
            self._lost_sends(st, now)
            st.note(now, "relay disconnected", conn)
            scale = self.scales.get(bound[0])
            if scale is not None:
                scale.conn = None
                self._lost_sends(scale, now)

    def _lost_sends(self, st: EntrantState, now: int) -> None:
        """Sends whose result will never come back count as failed."""
        for sid, (req, idx) in list(st.issues.items()):
            st.issues.pop(sid)
            if not req.done and idx not in req.acked:
                req.failed[idx] = req.failed.get(idx, 0) + 1
                req.sent_ids.get(idx, []).clear()

    def _rx(self, st: EntrantState, rec: pv.Rx, now: int) -> None:
        if rec.seq <= st.rx_last_seq:
            st.stats["rx_out_of_order"] += 1
            return
        st.stats["rx_relay_lost"] += rec.seq - st.rx_last_seq - 1
        st.rx_last_seq = rec.seq
        st.stats["rx"] += 1
        st.rx_at = now
        scale = self.scales.get(st.cfg.id)
        if scale is not None and rec.ch == scale.cfg.channel:
            if scale.challenge is not None and now <= scale.deadline_us and \
                    rec.p[0] == pv.PAGE_TRANSFER:
                self._response(scale, rec.p, now)
            return
        if rec.ch != st.cfg.channel:
            st.stats["rx_other_channel"] += 1
            return
        if rec.p[0] == pv.PAGE_SESSION:
            self._session_page(st, rec.p, now)
        else:
            self._response(st, rec.p, now)

    def _session_page(self, st: EntrantState, page: bytes, now: int) -> None:
        if self._predecessor_terminal(st, page):
            st.stats["terminal_before_open"] += 1
            return
        st.dv.on_page(page, now)

    def _predecessor_terminal(self, st: EntrantState, page: bytes) -> bool:
        """(S4) A terminal notice that would reach only a session still
        opening belongs to the slot's previous occupant: a session the
        device ended (idle timeout) whose opening statement the server never
        received. The device sends its last copy before it admits a
        successor in that slot (12.1.10), but the verifier buffers from the
        server's send of the open, which can precede that admission, and
        would charge the copy to the new session on replay. A session still
        opening has accepted no control frame, so no terminal notice of its
        own can exist; such a page is not passed on and costs nothing."""
        if len(page) != 8 or not page[1] & 0x80 or \
                (page[1] >> 4) & 3 != pv.NOTICE_T_CHANGE:
            return False
        value = ((page[1] & 0x0F) << 16) | page[2] | (page[3] << 8)
        if (value >> 14) & 7 == 0:
            return False
        slot = (page[1] >> 6) & 1
        for r in st.sessions:
            vs = r.vs
            if vs.slot == slot and vs.state in ("active", "closed"):
                return False
        return any(r.vs.state == "opening" for r in st.sessions)

    def _sent(self, st: EntrantState, rec: pv.Sent, now: int) -> None:
        item = st.issues.pop(rec.id, None)
        if item is None:
            st.stats["sent_unknown"] += 1
            return
        req, idx = item
        req.result_at = now
        st.rt_samples.append(now - req.last_issued_at
                             if req.op == pv.OP_SESSION_CTL
                             else now - req.issued)
        if rec.result == "acked":
            req.acked.add(idx)
            if req.purpose == "cert":
                st.probe_failures = 0
        else:
            req.failed[idx] = req.failed.get(idx, 0) + 1
            if req.purpose == "cert" and st.probes > 0 and \
                    not getattr(req, "uncounted", False):
                # R98: a probe the link layer never delivered is not
                # silence from the device. R116: it is paced, though.
                req.uncounted = True
                st.probes -= 1
                st.probe_failures += 1
                st.probe_failed_at = now

    # ── issuing frames ───────────────────────────────────────────────────

    def _send(self, st: EntrantState, frame: bytes, req: Request, idx: int,
              now: int) -> bool:
        if st.conn is None:
            return False
        owner = self.entrants[st.cfg.id]
        sid = owner.next_id
        owner.next_id = (owner.next_id + 1) % U32
        st.issues[sid] = (req, idx)
        req.sent_ids.setdefault(idx, []).append(sid)
        req.last_issued_at = now
        self.emit(st.conn, pv.format_record(pv.Send(sid, st.cfg.channel,
                                                    frame)))
        st.stats["sends"] += 1
        return True

    def _new_tid(self, st: EntrantState) -> int:
        st.tid = (st.tid + 1) % 16
        return st.tid

    def _request(self, st, op, payload, purpose, now, session=None,
                 nonce=None) -> Request:
        tid = self._new_tid(st)
        frames = pv.split_request(op, tid, payload)
        req = Request(op, tid, frames, purpose, now, session, nonce)
        st.requests_by_tid[tid] = req
        if purpose in ("cert", "open", "fetch", "weigh-in") or (
                op == pv.OP_SESSION_CTL and payload and
                (payload[0] >> 5) & 3 == pv.SUBOP_CLOSE):
            # A new object is coming: the transfer toggle repeats every two
            # objects, so a completed object no longer marks late repeats.
            st.completed.clear()
        return req

    def _pump_request(self, st: EntrantState, req: Request, now: int):
        """Issue a multi-frame request: every frame but the last at once,
        then the last once the others are acked or `last_frame_wait_s`
        after, so its first send (the bracket anchor, 12.2.5) is close to
        when the device can take it. Failed frames are re-issued with the
        same bytes. Returns the time the last frame was first issued, the
        first time that happens."""
        n = len(req.frames)
        first_last = None
        while req.next_index < n - 1:
            if not self._send(st, req.frames[req.next_index], req,
                              req.next_index, now):
                return None
            req.next_index += 1
        if req.next_index == n - 1:
            earlier = set(range(n - 1))
            if earlier <= req.acked or req.last_issued_at is None or \
                    now - req.last_issued_at >= self.p.last_frame_wait_s * US:
                if self._send(st, req.frames[-1], req, n - 1, now):
                    req.next_index = n
                    first_last = now
        for idx, count in list(req.failed.items()):
            if idx in req.acked or idx >= req.next_index:
                continue
            if req.sent_ids.get(idx) and any(s in st.issues
                                             for s in req.sent_ids[idx]):
                continue                     # a result is still on its way
            if count > self.p.frame_retries:
                continue
            self._send(st, req.frames[idx], req, idx, now)
        return first_last

    def _ctl(self, st: EntrantState, r: SessionRecord, payload: bytes,
             purpose: str, now: int) -> Request:
        req = self._request(st, pv.OP_SESSION_CTL, payload, purpose, now,
                            r.vs)
        self._send(st, req.frames[0], req, 0, now)
        return req

    # ── public race control ──────────────────────────────────────────────

    def gun(self, now: int) -> None:
        self._clock(now)
        if self.race.gun_us is None:
            self.race.gun_us = now

    def end_race(self, now: int) -> None:
        """The race is over: every open session is closed and released
        (12.1.10: a server closes every session it abandons)."""
        self._clock(now)
        if self.race.end_us is None:
            self.race.end_us = now
        for st in self.entrants.values():
            self.close_entrant(st.cfg.id, now)

    def finish(self, eid: str, crossing_us: int, now: int) -> None:
        """The scored crossing of the finish line (12.2.6 close at the
        line): the close is sent at once."""
        self._clock(now)
        st = self.entrants[eid]
        if st.final_receipt is not None:
            # R157: the race span of a final receipt never moves.
            st.note(now, "finish not applied: the receipt is final (R157)",
                    crossing_us)
        else:
            st.finished = crossing_us
        self.close_entrant(eid, now, crossing_us)

    def close_entrant(self, eid: str, now: int, crossing=None) -> None:
        """Close every live session of the entrant (the rider leaves)."""
        st = self.entrants[eid]
        st.left = True
        st.want_sessions = 0
        for r in st.sessions:
            if r.ended is None and r.close_wanted is None:
                r.close_wanted = now
                r.crossing = crossing
            if r.vs.state == "opening":
                self._abandon_opening(st, r, now, "the rider left")

    def rejoin(self, eid: str, now: int, sessions: int | None = None):
        """The entrant comes back (a reopen after a close)."""
        self._clock(now)
        st = self.entrants[eid]
        st.left = False
        st.want_sessions = sessions or self.p.sessions_per_entrant

    def request_sessions(self, eid: str, count: int) -> None:
        """Ask for `count` concurrent sessions (two slots)."""
        self.entrants[eid].want_sessions = count

    def request_t(self, eid: str, t_code: int) -> None:
        """Ask every active session of the entrant for T code `t_code`."""
        for r in self.entrants[eid].sessions:
            if r.live:
                r.want_t = t_code

    def _line_window(self, st, now: int) -> tuple | None:
        """R161, R169: the line window `now` lies in, ("gun",) or
        ("finish",), else None. The finish window opens `line_lead_s`
        before the expected finish and lasts until the rider's finish is
        recorded (L4), not only to the expected time."""
        p, race = self.p, self.race
        if p.line_t_code >= p.default_t_code:
            return None
        gun = race.gun_us if race.gun_us is not None else race.scheduled_gun_us
        if gun is not None and \
                gun - p.line_lead_s * US <= now < gun + p.gun_dense_tail_s * US:
            return ("gun",)
        finish = race.expected_finish_us.get(st.cfg.id)
        if finish is not None and st.finished is None and \
                race.end_us is None and finish - p.line_lead_s * US <= now:
            return ("finish",)
        return None

    def _line_dense(self, st, now: int) -> bool:
        return self._line_window(st, now) is not None

    def _line_code(self, st) -> int:
        """R169: the finest T code, from the line T up to the race's own,
        whose checkpoint load the device budget admits for every session
        the entrant holds or wants (12.3.11, 12.3.12): T = 4 s for one FE-C
        slot, T = 8 s for two."""
        p = self.p
        floor, budget16 = (0, 16) if getattr(
            st.cfg, "provenance_carriage", "ant") == "ble" else \
            CARRIAGE_T_BUDGET.get(st.cfg.channel.type, (0, 16))
        n = max(st.want_sessions, len(self._live_sessions(st)), 1)
        code = max(p.line_t_code, floor)
        while code < p.default_t_code and n * (8 >> code) > budget16:
            code += 1
        return min(code, p.default_t_code)

    def _t_window(self, st, now: int) -> tuple | None:
        """The window a set T belongs to for R169: the line window, else the
        decisive window whose lead `now` is in."""
        window = self._line_window(st, now)
        if window is not None:
            return window
        return min((("decisive", start) for start, end, code
                    in self.race.decisive if code is not None and
                    start - self.p.decisive_lead_s * US <= now < end),
                   default=None)

    def _line_schedule(self, st, now: int) -> None:
        window = self._line_window(st, now)
        decisive_t = self._decisive_t(now)
        t_window = self._t_window(st, now)
        for r in self._live_sessions(st):
            r.t_window = t_window
            if window is None and r.line_t_target is None:
                continue
            if window is not None and r.line_t_target is None and (
                    self._uplink_silent(st, r, now) or any(
                        x.vs.state == "opening"
                        for x in self._live_sessions(st))):
                # Densifying waits (the T in effect stays, as before R161;
                # never coarser than the race's T, so never looser):
                # F5: while nothing has come from the relay for over 2 T. A
                # finer T granted into a stall shortens the index span and
                # the stalled checkpoints are lost to a re-anchor.
                # H1: while another of the entrant's sessions is opening.
                # Its opening statement ranks below the T-change notices
                # (R146), and on FE-C the extra notices pushed a second
                # slot's opening statement past its RESEND cap.
                continue
            line_t = self._line_code(st) if window else self.p.default_t_code
            target = line_t if decisive_t is None else min(line_t, decisive_t)
            # R169: a T the device refused in this window is never asked
            # for again here; the next coarser one is.
            refused = r.t_refused.get(t_window, ()) if t_window else ()
            while target in refused and target < self.p.default_t_code:
                target += 1
            if r.line_t_target != target:
                r.want_t = target
            elif r.want_t is not None:
                r.want_t = min(r.want_t, target)
            r.line_t_target = target if window or decisive_t is not None \
                else None

    def _uplink_silent(self, st, r: SessionRecord, now: int) -> bool:
        code = r.vs.t_at(r.vs.b) if r.vs.state == "active" and \
            r.vs.b is not None else r.requested_t
        t_seconds = (1 << code) * (
            getattr(r.vs, "c64_per_tick", 128) / 64)
        quiet = self.p.line_silence_t_multiple * t_seconds + \
            self.p.line_silence_margin_s
        return st.rx_at is None or now - st.rx_at > quiet * US

    def _decisive_t(self, now: int) -> int | None:
        return min((code for start, end, code in self.race.decisive
                    if code is not None and
                    start - self.p.decisive_lead_s * US <= now < end),
                   default=None)

    # ── the timers ───────────────────────────────────────────────────────

    def poll(self, now: int) -> None:
        self._clock(now)
        for st in self.entrants.values():
            # R175: one entrant's exception never stops the others' timers.
            try:
                self._poll_entrant(st, now)
            except Exception as exc:      # noqa: BLE001 (R175)
                self._fault(st, now, "poll", exc)
        for eid, scale in self.scales.items():
            # R175 for scales too: one scale's exception fails its
            # entrant closed and never stops the others.
            try:
                self._poll_scale(scale, now)
            except Exception as exc:      # noqa: BLE001 (R175)
                self._fault(self.entrants[eid], now, "scale_poll", exc)

    def request_weigh_in(self, eid: str, now: int, *,
                         policy: WeightPolicy | None = None) -> bytes:
        """Start a server-authorized weigh-in on this entrant's scale."""
        self._clock(now)
        scale = self.scales[eid]
        window = self.race.weigh_in_window_us
        if window is None or not window[0] <= now < window[1]:
            raise ValueError("weigh-in is outside the league window")
        if scale.challenge is not None and now <= scale.deadline_us:
            raise ValueError("a weigh-in is already in progress")
        self._clear_weigh_in(scale)
        context = json.dumps([self.race.race, eid, now], ensure_ascii=True,
                             separators=(",", ":")).encode("ascii")
        random = bytes(self.rng.randrange(256) for _ in range(32))
        scale.challenge = hashlib.sha256(b"radiant-weigh-in/1\0" +
                                         random + context).digest()[:16]
        scale.deadline_us = min(window[1], now + SCALE_EXCHANGE_TIMEOUT_S * US)
        scale.policy = policy
        scale.latest = None
        scale.requested_at_us = now
        scale.no_provenance = False
        scale.probes = scale.probe_failures = 0
        scale.probe_at = None
        # A new challenge starts with fresh check budgets.
        scale.failed_statements.clear()
        scale.cert_checks = 0
        scale.cert_failed_since = None
        scale.cert_wanted = scale.cert is None
        return scale.challenge

    @staticmethod
    def _clear_weigh_in(scale: ScaleState) -> None:
        scale.challenge = None
        scale.obj_req = None
        scale.issues.clear()
        scale.partials.clear()
        scale.completed.clear()
        scale.requests_by_tid.clear()

    def _poll_scale(self, scale: ScaleState, now: int) -> None:
        if scale.challenge is None:
            return
        if now > scale.deadline_us:
            self._clear_weigh_in(scale)
            return
        if scale.conn is None:
            return
        self._objects(scale, now)
        if scale.cert_wanted:
            if scale.obj_req is not None:
                if now - scale.obj_req.issued < SCALE_CERT_FIRST_PASS_S * US or any(
                        not partial.lost for partial in scale.partials.values()):
                    return
                scale.obj_req = None
            self._maybe_probe(scale, now)
            return
        if scale.cert is None:
            return
        if scale.obj_req is None:
            scale.obj_req = self._request(
                scale, pv.OP_GET_STATEMENT,
                pv.get_statement_payload(scale.challenge), "weigh-in", now,
                nonce=scale.challenge)
        self._pump_request(scale, scale.obj_req, now)

    def weigh_in_receipt(self, eid: str) -> dict | None:
        """Return the latest authenticated weigh-in result for the entrant."""
        scale = self.scales[eid]
        return None if scale.latest is None else scale.latest.to_obj()

    def record_platform_weight(self, eid: str, effective_centi_kg: int) -> None:
        """Record the effective weight reported by this race's platform.

        A platform that applies the accepted weigh-in can report that same
        value here after applying it. This is a server-side input.
        """
        if type(effective_centi_kg) is not int or not 0 < effective_centi_kg < 0xFFFE:
            raise ValueError("effective weight must be positive centi-kg")
        self.scales[eid].platform_weight_centi_kg = effective_centi_kg

    def wkg_receipt(self, eid: str, *, kind: str = "decisive", index: int = 0,
                    now: int | None = None) -> dict:
        """Combine an accepted weigh-in with one race receipt interval."""
        if kind not in ("windows", "segments", "decisive") or index < 0:
            raise ValueError("select a race window, segment or decisive interval")
        at = self.now if now is None else now
        st = self.entrants[eid]
        race = self.receipt(eid, at)
        held = st.final_wkg.get((kind, index))
        if held is not None and at >= held[0]:
            # R157: the first final W/kg receipt is served for every time at
            # or after the race end it latched at (held[0]); a revocation
            # learned after it is noted, not applied.
            trust_held = [held[2]]
            _trust_changed_note(self, st, trust_held, self.now,
                                "revocation learned after final W/kg "
                                "receipt; not applied (R157)", (kind, index))
            held[2] = trust_held[0]
            return copy.deepcopy(held[1])
        scale = self.scales.get(eid)
        weigh_in = None if scale is None else scale.accepted
        # `issued_at_us` is the weigh-in's time: its request (_on_weigh_in).
        if weigh_in is not None and weigh_in.issued_at_us > at:
            weigh_in = None
        scale_chain = None
        if weigh_in is not None and weigh_in.verified:
            scale_chain = self._weigh_in_trust(scale, weigh_in)
        rows = race[kind]
        result = _combine_wkg(race, rows[index] if index < len(rows) else None,
                              weigh_in,
                              self.race.weigh_in_window_us,
                              None if scale is None else scale.platform_weight_centi_kg,
                              self.race.weight_tolerance_centi_kg,
                              scale_chain)
        latest = None if scale is None else scale.reading
        if scale_chain is not None and not scale_chain.accepted:
            # Why the accepted weigh-in no longer counts.
            result["weigh_in_reasons"] = list(scale_chain.reasons)
        elif weigh_in is None and latest is not None and \
                not latest.verified and latest.issued_at_us <= at:
            # Why the latest weigh-in by `at` did not count.
            result["weigh_in_reasons"] = list(latest.reasons)
        # Preliminary as the race receipt is, and also while the weigh-in
        # input is open: the league may still accept a weigh-in that
        # would count (_weigh_in_open).
        result["preliminary"] = bool(race["preliminary"]) or \
            self._weigh_in_open(scale)
        # Final as the race receipt is (_receipt): not preliminary, for a
        # time at or after the entrant's race end and not after the clock,
        # and only once no weigh-in can still change it. It latches from
        # the race end, or from the latest weigh-in request if later: the
        # weigh-in requested (request_weigh_in), or the reading's own
        # statement request (`issued_at_us`, after any certificate fetch),
        # so a time before it (which leaves it out) is still computed. A
        # latch is never replaced (held is None here only if none).
        end = st.finished or self.race.end_us
        if end is not None and scale is not None:
            end = max([end] + [t for t in (
                scale.requested_at_us,
                *(w.issued_at_us for w in (scale.accepted, latest)
                  if w is not None)) if t is not None])
        if held is None and not result["preliminary"] and at <= self.now \
                and end is not None and at >= end:
            st.final_wkg[(kind, index)] = [end, copy.deepcopy(result),
                                           _trust_state(self)]
        return result

    def _weigh_in_open(self, scale: ScaleState | None) -> bool:
        """True while a weigh-in that would count can still be accepted
        for this entrant (12.4.6): the league window has not closed by
        the server clock (request_weigh_in takes requests while now <
        its end), or a request issued inside it is still in flight (its
        reading is taken while now <= `deadline_us`, which the window
        end caps). With no window configured, or no scale, no weigh-in
        can be requested or count (request_weigh_in, _combine_wkg), so
        the input is closed and the receipt is final with the race's."""
        window = self.race.weigh_in_window_us
        if scale is None or window is None:
            return False
        if self.now < window[1]:
            return True
        return scale.challenge is not None and self.now <= scale.deadline_us

    def _weigh_in_trust(self, scale: ScaleState, weigh_in: WeighInReceipt):
        """The scale's chain rechecked with every revocation the server
        holds now, at the time of the weigh-in (12.2.9, as revoked_after
        does for the power device): a revocation learned after intake but
        effective by the weigh-in withdraws the reading. The weigh-in's
        time is its request's (`issued_at_us`). Every accepted (verified)
        reading carries its certificate."""
        return self.trust.check_chain(
            weigh_in.cert_bytes,
            max(0, self.race.unix_s(weigh_in.issued_at_us)),
            serving=scale.cfg.channel.channel_id())

    def _poll_entrant(self, st: EntrantState, now: int) -> None:
        # R185: the reboot caps are recomputed first, so no session is
        # ended this poll under a cap that this poll withdraws.
        self._prune_openings(st)
        self._caps(st, now)
        for r in st.sessions:
            r.vs.poll(now)
            self._session_progress(st, r, now)
            self._note_key_use(st, r)
            # R157: the device-hold bounds are evaluated on every poll,
            # whether or not the relay is connected.
            self._expire(st, r, now)
        if st.conn is None:
            return
        self._line_schedule(st, now)
        self._decisive(st, now)
        self._objects(st, now)
        if st.obj_req is not None and st.obj_req.purpose != "resend":
            first_last = self._pump_request(st, st.obj_req, now)
            if first_last is not None:
                self._last_frame_issued(st, st.obj_req, first_last)
        for r in list(st.sessions):
            if r.ended is None:
                self._drive_session(st, r, now)
        self._maybe_probe(st, now)
        self._maybe_open(st, now)
        self._maybe_fetch(st, now)

    def _caps(self, st, now: int) -> None:
        """R185, every poll and at every opening: the reboot caps
        recomputed from what the server holds now (_reboot_ends), then the
        end reason made to match them: a session ended "lost: the device
        rebooted" that its current cap no longer ends (no cap, or one no
        earlier than its uncapped bound) is "lost: reboot cap withdrawn"."""
        self._reboot_ends(st, None, now)
        for r in st.sessions:
            if r.ended == "lost: the device rebooted" and (
                    r.reboot_end is None or r.reboot_end >= bound_of(
                        uncapped_hold_bounds(r, self.p, st.rt_us))):
                r.ended = "lost: reboot cap withdrawn"

    @staticmethod
    def _inflight(st) -> list:
        return [x for x in st.sessions
                if x.vs.state == "opening" and x.ended is None]

    def _prune_openings(self, st) -> None:
        """R185: an open that became active or ended gives up its objects:
        its first arrivals, and every stored object no open in flight was
        offered."""
        live = {x.index for x in self._inflight(st)}
        for x in st.sessions:
            if x.index not in live and x.opening_firsts:
                x.opening_firsts = {}
        for dg, ent in list(st.opening_objs.items()):
            if not ent[2] & live:
                del st.opening_objs[dg]

    def _store_opening(self, st, dg: bytes, obj: bytes, now: int,
                       owners: set) -> None:
        """Keep an opening object (by digest, with its first arrival and
        the opens in flight it was offered to). When the store is full the
        oldest object no open in flight was offered makes room; if every
        one belongs to an open in flight, the new object is not kept (its
        first arrival still is, per open: opening_firsts)."""
        ent = st.opening_objs.get(dg)
        if ent is not None:
            ent[2] |= owners
            return
        if len(st.opening_objs) >= OPENING_OBJS_MAX:
            live = {x.index for x in self._inflight(st)}
            victim = next((k for k, e in st.opening_objs.items()
                           if not e[2] & live), None)
            if victim is None:
                return
            del st.opening_objs[victim]
        st.opening_objs[dg] = [obj, now, set(owners)]

    def _last_frame_issued(self, st, req: Request, at: int) -> None:
        if req.purpose == "open":
            req.session.open_sent(at)
        elif req.purpose == "fetch":
            try:
                req.session.fetch_sent(req.nonce, at)
            except ver.SessionError:
                req.done = True

    def _decisive(self, st, now) -> None:
        """A keepalive (and the required T) shortly before each decisive
        window (12.2.5, 12.2.7)."""
        for start, end, t_code in self.race.decisive:
            if start - self.p.decisive_lead_s * US <= now < start:
                for r in st.sessions:
                    if not (r.live and r.vs.state == "active"):
                        continue
                    key = ("decisive", start)
                    if key not in r.__dict__.setdefault("_marks", set()):
                        r._marks.add(key)
                        r.ka_due = now
                        if t_code is not None:
                            r.want_t = min(t_code, r.line_t_target) \
                                if r.line_t_target is not None else t_code

    # ── certificate and probe (12.3.13) ──────────────────────────────────

    def _maybe_probe(self, st: EntrantState, now: int) -> None:
        if st.no_provenance and not st.left and \
                now - st.no_provenance_at >= self.p.reprobe_s * US:
            # R98: re-probed while the rider is in the pen or the race.
            st.no_provenance = False
            st.probes = 0
            st.probe_at = None
            st.cert_checks = 0                # R182: a new fetch window
        if not st.cert_wanted or st.no_provenance or st.left:
            return
        if st.cert_failed_since is not None and \
                now - st.cert_failed_since >= self.p.object_timeout_s * US:
            self._cert_unavailable(st, now)
            return
        if st.obj_req is not None and st.obj_req.purpose != "cert":
            return
        if any(p.kind == pv.KIND_CERT and not p.lost
               for p in st.partials.values()):
            return                           # a certificate is arriving
        last = st.obj_req if st.obj_req is not None and \
            st.obj_req.purpose == "cert" else None
        if last is not None and last.result_at is None and \
                now - last.issued < self.p.object_timeout_s * US:
            return                  # its link-layer result is still coming
        # Six probes 2 s apart (12.3.13), each counted from its own result,
        # so a slow relay is not taken for a silent device.
        since = st.probe_at if last is None or last.result_at is None \
            else max(st.probe_at or 0, last.result_at)
        if since is not None and now - since < self.p.probe_gap_s * US:
            return
        if st.probe_failures >= self.p.probe_count:
            # R116: a round of probes the relay reports failed waits the
            # policy's re-probe time, as a silent round does; never every
            # 2 s.
            if now - st.probe_failed_at < self.p.reprobe_s * US:
                return
            st.probe_failures = 0
        if st.probes >= self.p.probe_count:
            st.no_provenance = True
            st.no_provenance_standing = True
            st.no_provenance_at = now
            st.note(now, "no provenance", st.probes)
            return
        req = self._request(st, pv.OP_GET_CERT, pv.get_cert_payload(),
                            "cert", now)
        if self._send(st, req.frames[0], req, 0, now):
            st.obj_req = req
            st.probes += 1
            st.probe_at = now

    def _on_cert(self, st: EntrantState, obj: bytes, now: int) -> None:
        if not st.cert_wanted:
            # Nobody asked: a certificate the server did not request never
            # replaces the kept one (a relay could inject another device's).
            st.stats["cert_unwanted"] += 1
            return
        try:
            cert = pv.Certificate.decode(obj)
        except pv.MalformedError:
            st.stats["cert_malformed"] += 1
            return
        if st.cert_checks >= self.p.cert_checks_per_fetch:
            # R182: at most this many chain checks per fetch window; later
            # objects are dropped unchecked (the fetch timeout ends it).
            st.stats["cert_unchecked"] += 1
            return
        st.cert_checks += 1
        chain = self.trust.check_chain(obj, self.race.unix_s(now),
                                       serving=st.cfg.channel.channel_id())
        st.certs_seen.append((now, obj, chain))
        st.no_provenance_standing = False
        st.probe_failures = 0
        st.note(now, "certificate", (chain.accepted, chain.verdict))
        if st.obj_req is not None and st.obj_req.purpose == "cert":
            st.obj_req.done = True
            st.obj_req = None
        st.probes = 0
        if not chain.accepted and not self._cert_genuine(cert):
            # R177: a certificate that is not the genuine object (no batch
            # we hold for its claimed issuer verifies it: a forgery, a
            # corrupted or mixed frame) is a failed fetch: discarded and
            # fetched again, given up only on the fetch timeout.
            st.stats["cert_failed"] += 1
            if st.cert_failed_since is None:
                st.cert_failed_since = now
            return
        st.cert_failed_since = None
        if not chain.accepted:
            why = "certificate rejected: " + ",".join(chain.reasons)
            if not self._cert_proven(st, cert):
                # R181: a genuine refusal is final only once an opening
                # statement has verified under that certificate's key (a
                # recorded certificate of another device proves nothing
                # about this channel). Until then: as a failed fetch, the
                # kept certificate if there is one, else re-probed under
                # R98.
                st.cert_refused_unproven = why
                st.stats["cert_refused_unproven"] += 1
                st.note(now, "certificate refused, not proven", why)
                if st.cert is not None:
                    st.cert_wanted = False
                else:
                    st.no_provenance = True
                    st.no_provenance_at = now
                return
            # R177, R181: final. It stops new sessions; it never marks
            # sessions already verified.
            st.cert_wanted = False
            st.cert_refused = why
            st.refused_after_verified = any(
                r.vs.opening is not None for r in st.sessions)
            return
        old = st.cert
        st.cert, st.cert_bytes, st.chain = cert, obj, chain
        st.cert_wanted = False
        st.cert_refused_unproven = None
        st.cert_checks = 0
        if old is not None and old.public_key != cert.public_key:
            st.note(now, "device key changed", pv.key_fingerprint(
                cert.public_key).hex())
        # A kept certificate the opening statement did not verify under:
        # verify the statement again under the fetched one (12.2.6).
        for r in st.sessions:
            if r.vs.state == "opening" and r.ended is None and (
                    r.opening_obj is not None or st.opening_objs):
                self._reverify_opening(st, r, now)
        # Objects that pass for no open still in flight are known to fail
        # under the fetched certificate (or are done with): evicted, so
        # forged objects cannot fill the store for good.
        inflight = self._inflight(st)
        for dg, ent in list(st.opening_objs.items()):
            if not any(self._open_ok(st, st.cert, ent[0], r)
                       for r in inflight):
                del st.opening_objs[dg]

    def _open_ok(self, st: EntrantState, cert: pv.Certificate, obj: bytes,
                 r: SessionRecord) -> bool:
        """The cheap check of an opening object for one open under `cert`
        (its signature, bound to the open's verifier key and context
        hash), cached per (object, certificate, open) so forged objects
        cost one check each, not one per look."""
        key = (_digest(obj), _digest(cert.encode()), bytes(r.vs.verifier_xy),
               bytes(r.vs.context_hash))
        ok = st.stmt_checks.get(key)
        if ok is None:
            ok = trust.check_statement(
                cert, st.cfg.channel.channel_id(), pv.STATEMENT_OPEN, obj,
                verifier_pub_xy=r.vs.verifier_xy,
                context_hash=r.vs.context_hash).valid
            if len(st.stmt_checks) >= STMT_CHECKS_MAX:
                st.stmt_checks.clear()
            st.stmt_checks[key] = ok
        return ok

    @staticmethod
    def _opening_candidates(st, r: SessionRecord) -> list:
        """[(object, first arrival)]: the open's kept object first, then
        every other object the entrant was offered, in arrival order (an
        object that failed every open's cheap check was filed under the
        newest open, not necessarily the one it answers)."""
        out = []
        if r.opening_obj is not None:
            out.append((r.opening_obj, r.__dict__.get("opening_arrival")))
        out += [(o, r.opening_firsts.get(dg, a))
                for dg, (o, a, _) in st.opening_objs.items()
                if o != r.opening_obj]
        return out

    def _cert_proven(self, st: EntrantState, cert: pv.Certificate) -> bool:
        """R181: an opening statement of one of our sessions verifies under
        this certificate's key (bound to that open's verifier key and
        context hash)."""
        objs = [ent[0] for ent in st.opening_objs.values()]
        objs += [r.opening_obj for r in st.sessions
                 if r.opening_obj is not None and r.opening_obj not in objs]
        return any(self._open_ok(st, cert, o, r)
                   for r in st.sessions for o in objs)

    def _cert_genuine(self, cert: pv.Certificate) -> bool:
        """R177: a decodable certificate whose signature verifies under a
        batch certificate we hold for its claimed issuer."""
        return any(pv.key_id(b.public_key) == cert.issuer_key_id and
                   cert.verify(b.public_key)
                   for b in getattr(self.trust, "batches", ()))

    def _cert_unavailable(self, st: EntrantState, now: int) -> None:
        """R177: a certificate fetch that only ever failed, given up at
        the fetch timeout: "certificate unavailable", as an absent
        certificate. With no kept certificate that is "no provenance"
        (re-probed under R98); with a kept one, its sessions go on under
        it (a new open is verified under it again)."""
        st.cert_failed_since = None
        st.cert_wanted = False
        st.probes = 0
        st.probe_at = None
        if st.obj_req is not None and st.obj_req.purpose == "cert":
            st.obj_req = None
        st.stats["cert_unavailable"] += 1
        st.note(now, "certificate unavailable")
        if st.cert is None:
            st.cert_wanted = True
            st.no_provenance = True
            st.no_provenance_standing = True
            st.no_provenance_at = now

    def _reverify_opening(self, st, r: SessionRecord, now: int) -> None:
        """Verify the open again under the fetched certificate, with the
        first offered object that passes the cheap check under it, at that
        object's first arrival (so boot_hi, R185, is the same whenever the
        opening verifies)."""
        found = False
        for obj, arrival in self._opening_candidates(st, r):
            if self._open_ok(st, st.cert, obj, r):
                r.opening_obj, r.opening_arrival = obj, arrival
                r.opening_ok = found = True
                break
        if not found:
            return              # nothing passes: the open keeps waiting
        old = r.vs
        vs = ver.VerifierSession(cert=st.cert,
                                 serving=st.cfg.channel.channel_id(),
                                 verifier_d=old.verifier_d,
                                 context_hash=old.context_hash,
                                 requested_t=old.requested_t,
                                 policy=self.p.verifier, budget=st.budget)
        old.state = "ended"
        st.dv.add(vs)
        vs.open_sent(old.open_send)
        r.vs = vs
        vs.on_opening_statement(r.opening_obj, r.__dict__.get(
            "opening_arrival", now))
        if vs.state == "active":
            self._opened(st, r, now)

    # ── opening a session (12.1.6, 12.4.5) ───────────────────────────────

    def _live_sessions(self, st) -> list:
        return [r for r in st.sessions if r.live]

    def _maybe_open(self, st: EntrantState, now: int) -> None:
        if st.left or st.refused or st.no_provenance or st.cert_wanted or \
                st.cert is None or st.budget.exhausted:
            return
        if st.obj_req is not None or now < st.next_open_at:
            return
        opening = [r for r in st.sessions
                   if r.vs.state == "opening" and r.ended is None]
        if opening and (len(opening) >= self.p.opens_in_flight_max or any(
                now < r.__dict__.get("open_paced_until", U32 * US)
                for r in opening)):
            return              # an open still runs, or its retry is paced
        if any(p.kind == pv.KIND_STATEMENT and not p.lost
               for p in st.partials.values()) and opening:
            return
        if len([r for r in self._live_sessions(st)
                if r.vs.state != "opening"]) >= st.want_sessions:
            return
        if any(r.release_sent_at is None and r.close_sent_at is not None and
               r.vs.release_counter is None and r.ended is None and
               now - r.close_sent_at < self.p.open_after_close_s * US
               for r in st.sessions):
            return                # a close is settling: open after release
        self._open(st, now)

    def _fresh_key(self) -> int:
        while True:
            d = self.rng.randrange(1, pv.p256.N)
            if d not in self.used_keys:
                self.used_keys.add(d)
                return d

    def _open(self, st: EntrantState, now: int) -> SessionRecord:
        d = self._fresh_key()
        nonce = bytes(self.rng.randrange(256) for _ in range(16))
        preimage = pv.context_preimage(st.cfg.power_channel, st.cfg.id, nonce,
                                       self.race.race, self.race.unix_ms(now))
        chash = pv.context_hash(st.cfg.power_channel, st.cfg.id, nonce,
                                self.race.race, self.race.unix_ms(now))
        dense = self._line_dense(st, now)
        t_code = self._line_code(st) if dense else self.p.default_t_code
        decisive_t = self._decisive_t(now)
        if dense and decisive_t is not None:
            t_code = min(t_code, decisive_t)
        vs = ver.VerifierSession(cert=st.cert,
                                 serving=st.cfg.channel.channel_id(),
                                 verifier_d=d, context_hash=chash,
                                 requested_t=t_code, policy=self.p.verifier,
                                 budget=st.budget)
        st.dv.add(vs)
        r = SessionRecord(vs, len(st.sessions), nonce, preimage, chash,
                          t_code, now)
        r.line_t_target = t_code if dense else None
        st.sessions.append(r)
        req = self._request(st, pv.OP_OPEN_SESSION,
                            pv.OpenSession(pv.raw_of(d), t_code,
                                           chash).payload(), "open", now, vs)
        r.open_req = req
        st.obj_req = req
        first_last = self._pump_request(st, req, now)
        if first_last is not None:
            self._last_frame_issued(st, req, first_last)
        st.note(now, "open", r.index)
        return r

    def _abandon_opening(self, st, r: SessionRecord, now: int, why: str,
                         retry_s: float | None = None) -> None:
        if r.vs.state == "opening":
            r.vs.state = "ended"
        r.ended = "open failed: " + why
        if st.obj_req is r.open_req and st.obj_req is not None:
            st.obj_req.done = True
            st.obj_req = None
        st.next_open_at = now + int((retry_s if retry_s is not None
                                     else self.p.open_retry_s) * US)
        st.note(now, "open abandoned", why)

    def _on_opening(self, st: EntrantState, obj: bytes, now: int) -> None:
        opening = [x for x in st.sessions if x.vs.state == "opening" and
                   x.ended is None]
        if not opening:
            st.stats["opening_unwanted"] += 1
            return
        # Each distinct object keeps its first arrival per open in flight
        # (a replay never moves it) and, room permitting, its bytes in the
        # entrant's store for a re-verification.
        dg = _digest(obj)
        for x in opening:
            if dg not in x.opening_firsts and \
                    len(x.opening_firsts) < OPEN_FIRSTS_MAX:
                x.opening_firsts[dg] = now
        self._store_opening(st, dg, obj, now, {x.index for x in opening})
        # The statement is bound to one open's key and context hash:
        # offer it to the open it answers (a cheap check first).
        r = next((x for x in reversed(opening)
                  if self._open_ok(st, x.vs.cert, obj, x)), None)
        valid = r is not None
        if r is None and st.cert is not None:
            # An open left waiting under an older certificate (nothing
            # passed at its re-verification): an object that passes under
            # the entrant's current one re-verifies it now, at the
            # object's first arrival for that open.
            x = next((x for x in reversed(opening)
                      if x.vs.cert is not None and
                      x.vs.cert.encode() != st.cert.encode() and
                      self._open_ok(st, st.cert, obj, x)), None)
            if x is not None:
                if x.opening_obj != obj:
                    x.opening_obj = obj
                    x.opening_arrival = x.opening_firsts.get(dg, now)
                x.opening_ok = True
                self._reverify_opening(st, x, now)
                return
        if r is None:
            r = opening[-1]
        # The earliest arrival known for this object: the server held it
        # then, so a later copy (a replay) never moves it.
        ent = st.opening_objs.get(dg)
        arrival = min(a for a in (now, r.opening_firsts.get(dg),
                                  None if ent is None else ent[1])
                      if a is not None)
        if r.opening_obj == obj:
            arrival = r.opening_arrival
        # The open's object is the first that passes the cheap check (at
        # its first arrival); until one does, the first offered. A failing
        # or replayed object never replaces it, so a re-verification and
        # boot_hi (R185) always use the same object and arrival.
        if r.opening_obj is None or (valid and not r.opening_ok):
            r.opening_obj, r.opening_arrival = obj, arrival
            r.opening_ok = valid
        r.vs.on_opening_statement(obj, arrival)
        if r.vs.state == "active":
            if r.opening_obj != obj:
                r.opening_obj, r.opening_arrival = obj, arrival
            r.opening_ok = True
            self._opened(st, r, now)
            return
        if r.vs.state == "ended":
            r.ended = "R exhausted"
            if st.obj_req is r.open_req:
                st.obj_req = None
            return
        # Not verified under the kept certificate: fetch the certificate
        # and verify again (12.2.6). A forged object buys nothing.
        res = trust.check_statement(st.cert, st.cfg.channel.channel_id(),
                                    pv.STATEMENT_OPEN, obj,
                                    verifier_pub_xy=r.vs.verifier_xy,
                                    context_hash=r.vs.context_hash)
        if trust.R_SIGNATURE in res.reasons and not st.cert_wanted:
            st.cert_wanted = True
            st.cert_checks = 0                # R182: a new fetch window
            st.probes = 0
            st.probe_at = None
            if st.obj_req is r.open_req:
                st.obj_req = None
            st.note(now, "opening statement refused: fetch the certificate")

    def _opened(self, st: EntrantState, r: SessionRecord, now: int) -> None:
        r.opened_at = now
        if st.obj_req is r.open_req:
            st.obj_req.done = True
            st.obj_req = None
        r.ka_due = now
        m = r.vs.opening.manifest
        self._statement_seen(st, r, now, m, pv.STATEMENT_OPEN)
        # 12.2.6: a session lost in the same boot is reopened; a reboot is
        # flagged when the boot counter rose between two sessions.
        prev = [x for x in st.sessions if x is not r and x.vs.opening]
        if prev and prev[-1].vs.opening.manifest.boot_counter != \
                m.boot_counter:
            st.reboots.append({"at": now, "from": prev[-1].vs.opening.manifest
                               .boot_counter, "to": m.boot_counter})
        # R185: from the original arrival, so a re-verification under a
        # fetched certificate gives the same bound.
        r.boot_hi = r.vs.boot_hi()
        self._caps(st, now)
        self._note_key_use(st, r)                       # R111: race time
        # 12.1.4, 12.2.6: a standing vouch bit refuses the session in
        # competition mode; the server closes and releases it.
        rules = self.trust.policy.vouch_rules if self.trust.policy \
            else trust.DEFAULT_VOUCH_RULES
        standing = [b for b, rule in rules if rule == trust.VOUCH_REFUSE
                    and m.vouch & (1 << b)]
        if standing and self.trust.competition and \
                not self.p.accept_standing_vouch:
            r.refused = "standing vouch bit %s" % standing
            st.vouch_refused = r.refused
            r.close_wanted = now
            st.want_sessions = 0
        st.note(now, "opened", (r.vs.slot, r.vs.opening.t_code))

    @staticmethod
    def _reboot_ends(st, r: SessionRecord | None = None,
                     now: int | None = None) -> None:
        """R155, R185: a verified opening under the same device key with a
        higher boot counter proves that every earlier boot's session is
        over by the time that boot began: its life and close bounds end at
        the later boot's latest possible start, `boot_hi` (the later
        opening's arrival less its signed tick's span plus the drift
        bound; VerifierSession.boot_hi). The device holds one boot at a
        time and keeps no session across a reboot, so nothing of the
        earlier boot is held after that instant.

        Never the later session's creation: that can land well after the
        reboot (the entrant reopens only at the old session's idle end),
        so it carried a closeless old session into race time, and the
        device can reboot while an open request is in flight, so creation
        is not even an upper bound on the reboot (the in-flight inversion:
        an earlier boot's session created after the later boot's open).

        Applied whichever of the two openings verifies last, to every
        session of a lower boot counter under the same key that was
        created before the cap (one created after it cannot be the earlier
        boot's); with several later boots, the earliest cap wins. Not
        applied while any session of the earlier boot (same key, same boot
        counter) has a verified point placed after the cap (proven_alive):
        the earlier boot was then still running, so two devices share the
        key (R111), not a reboot. A later boot whose clock is out of policy
        gives no cap (boot_hi trusts the drift bound).

        A pure recompute of every session's cap from what the server holds
        now (`r` is unused), run at every opening and every poll before any
        session is ended, so a cap comes and goes with its evidence: a
        later boot's clock fault, a mapping that tightens or faults, a
        re-verified session. R157: once the entrant's receipt has gone
        final (`final_at`) no cap changes, so a reboot proof that verifies
        later never changes it (noted once per would-be cap)."""
        opened = [x for x in st.sessions if x.vs.opening is not None]
        fps = [pv.key_fingerprint(x.vs.cert.public_key) for x in opened]
        boots = [x.vs.opening.manifest.boot_counter for x in opened]
        final_at = getattr(st, "final_at", None)
        for i, old in enumerate(opened):
            caps = [x.boot_hi for j, x in enumerate(opened)
                    if fps[j] == fps[i] and boots[j] > boots[i] and
                    x.boot_hi is not None and
                    not getattr(x.vs, "clock_fault", False) and
                    old.created < x.boot_hi]
            if caps:
                alive = [a for a in (proven_alive(x)
                                     for j, x in enumerate(opened)
                                     if fps[j] == fps[i] and
                                     boots[j] == boots[i])
                         if a is not None]
                caps = [c for c in caps if not alive or max(alive) <= c]
            cap = min(caps) if caps else None
            if cap == old.reboot_end:
                continue
            if final_at is not None:
                if old.__dict__.get("frozen_cap_noted", -1) != cap:
                    old.frozen_cap_noted = cap
                    st.note(now, "reboot cap not applied: the receipt is "
                            "final (R157)", (old.index, cap))
                continue
            old.reboot_end = cap

    def _statement_seen(self, st, r, now, m: pv.Manifest, subtype) -> None:
        e = m.settings.epoch
        fp = pv.key_fingerprint(r.vs.cert.public_key)
        st.statements_by_epoch.setdefault((fp, m.boot_counter, e),
                                          []).append((now, m, subtype))

    # ── statement fetches (12.2.3, 12.2.4) ───────────────────────────────

    def _maybe_fetch(self, st: EntrantState, now: int) -> None:
        req = st.obj_req
        if req is not None and req.purpose == "fetch" and \
                req.session.fetch_inflight is None and \
                req.next_index >= len(req.frames):
            st.obj_req = None        # the verifier gave the fetch up
        if st.obj_req is not None or now < st.fetch_after:
            return
        for r in st.sessions:
            if r.ended is not None or r.vs.state != "active":
                continue
            if r.vs.wants()["fetch"] and r.close_wanted is None:
                nonce = bytes(self.rng.randrange(256) for _ in range(16))
                req = self._request(st, pv.OP_GET_STATEMENT,
                                    pv.get_statement_payload(nonce), "fetch",
                                    now, r.vs, nonce)
                st.obj_req = req
                first_last = self._pump_request(st, req, now)
                if first_last is not None:
                    self._last_frame_issued(st, req, first_last)
                return

    def _on_plain(self, st: EntrantState, obj: bytes, now: int) -> None:
        if isinstance(st, ScaleState):
            self._on_weigh_in(st, obj, now)
            return
        for r in st.sessions:
            f = r.vs.fetch_inflight
            if f is None:
                continue
            before = r.vs.last_statement
            r.vs.on_statement(obj, now)
            if r.vs.last_statement is not before:
                m = r.vs.last_statement.manifest
                r.statements.append((now, r.vs.last_statement))
                self._statement_seen(st, r, now, m, pv.STATEMENT_PLAIN)
                if st.obj_req is not None and st.obj_req.purpose == "fetch":
                    st.obj_req.done = True
                    st.obj_req = None
                return
        st.stats["statement_unwanted"] += 1

    def _on_weigh_in(self, scale: ScaleState, obj: bytes, now: int) -> None:
        req = scale.obj_req
        if (req is None or req.purpose != "weigh-in" or
                req.next_index < len(req.frames)):
            return
        digest = _digest(obj)
        if digest in scale.failed_statements or \
                len(scale.failed_statements) >= SCALE_FAILED_MAX:
            scale.stats["weigh_in_unchecked"] += 1
            scale.completed.clear()
            return
        # The weigh-in's time is its request's, on the server clock: trust
        # is judged there, at intake and again at adjudication
        # (_weigh_in_trust), never at the (later) arrival.
        receipt = verify_weigh_in(
            scale.cert_bytes, obj, trust=self.trust, nonce=req.nonce,
            serving=scale.cfg.channel.channel_id(), policy=scale.policy,
            now_us=req.issued, unix_s=self.race.unix_s(req.issued),
            replay=self.event.weight_replay)
        if not receipt.authenticated:
            scale.failed_statements.add(digest)
            scale.completed.clear()
            return
        receipt = replace(receipt, received_at_us=now)
        scale.latest = scale.reading = receipt
        if receipt.verified:
            age = receipt.signed_age_c64
            before_sending_us = (age + 1) * US_PER_C64 if age >= 0 else 0
            if req.issued - before_sending_us >= self.race.weigh_in_window_us[0]:
                scale.accepted = receipt
        self._clear_weigh_in(scale)

    # ── response frames, objects and RESEND (12.3.5, 12.3.6) ─────────────

    def _response(self, st: EntrantState, page: bytes, now: int) -> None:
        try:
            f = pv.decode_response_frame(page)
        except pv.MalformedError:
            st.stats["response_malformed"] += 1
            return
        if f.kind == pv.KIND_STATUS:
            try:
                status = pv.StatusFrame.decode(page)
            except pv.MalformedError:
                st.stats["status_malformed"] += 1
                return
            self._status(st, status, now)
            return
        # R175: a frame no defined object can hold (an index past the
        # kind's largest object, or a frame 0 whose kind, subtype and
        # length are not a defined object) is dropped like any
        # unauthenticated frame, never kept in a partial.
        if f.index >= MAX_FRAMES.get(f.kind, 0) or \
                (f.index == 0 and header_count(f.kind, f.data) is None):
            st.stats["response_frame_undefined"] += 1
            return
        if isinstance(st, ScaleState):
            req = st.obj_req
            if req is None or f.kind != (pv.KIND_CERT if st.cert_wanted else
                                        pv.KIND_STATEMENT):
                return
        key = (f.kind, f.toggle)
        done = st.completed.get(key)
        if done is not None and done.get(f.index) == f.data:
            st.stats["frame_of_completed_object"] += 1
            return                   # a late repeat of an object we hold
        p = st.partials.get(key)
        if p is None or p.lost:
            p = Partial(f.kind, f.toggle)
            st.partials[key] = p
        elif f.index in p.parts and p.parts[f.index] != f.data:
            # A reused kind and toggle starts a fresh object. A RESEND
            # already on the wire can still generate frames during its
            # drain interval, so carry the cooldown across the change.
            p = Partial(f.kind, f.toggle, last_resend=p.last_resend,
                        resend_queued=p.resend_queued,
                        resend_interval_us=p.resend_interval_us)
            st.partials[key] = p
        if not p.parts:
            p.first_seen = now
        if f.index > max(p.parts, default=-1):
            p.first_pass_frames += 1
            p.first_pass_at = now
        p.parts[f.index] = f.data
        p.last_seen = now
        count = p.count(None)
        if count is None or any(i not in p.parts for i in range(count)):
            return
        try:
            kind, toggle, subtype, obj = pv.join_object(
                [pv.ResponseFrame(kind=p.kind, toggle=p.toggle, index=i,
                                  data=p.parts[i]) for i in range(count)])
        except pv.MalformedError:
            st.stats["object_malformed"] += 1
            del st.partials[key]
            if p.kind == pv.KIND_CLOSE:
                self._refetch_close(st, key, p, now, "malformed")
            return
        del st.partials[key]
        st.completed[key] = dict(p.parts)
        if kind == pv.KIND_CLOSE:
            st.stats["objects"] += 1
            self._on_close(st, obj, now, key, p)
            return
        self._object(st, kind, subtype, obj, now)

    def _object(self, st, kind, subtype, obj, now) -> None:
        st.stats["objects"] += 1
        if kind == pv.KIND_CERT:
            self._on_cert(st, obj, now)
        elif kind == pv.KIND_STATEMENT and subtype == pv.STATEMENT_OPEN:
            if not isinstance(st, ScaleState):
                self._on_opening(st, obj, now)
        elif kind == pv.KIND_STATEMENT and subtype == pv.STATEMENT_PLAIN:
            self._on_plain(st, obj, now)
        elif kind == pv.KIND_CLOSE:
            self._on_close(st, obj, now)

    def _expect(self, st, p: Partial) -> int | None:
        if p.kind == pv.KIND_CERT:
            return EXPECTED_FRAMES["cert"]
        if p.kind == pv.KIND_CLOSE:
            return EXPECTED_FRAMES["close"]
        if any(r.vs.state == "opening" and r.ended is None
               for r in st.sessions):
            return EXPECTED_FRAMES["open"]
        return EXPECTED_FRAMES["plain"]

    def _objects(self, st: EntrantState, now: int) -> None:
        """RESEND what an object is missing (12.3.5): early, when a gap
        appears behind later frames (R45 queues it behind the first pass),
        when the last frame was seen, or after a quiet spell; at most the
        RESEND cap. An object the device no longer holds is requested again
        (a slow relay: the RESEND came back after the hold)."""
        min_wait = max(self.p.resend_gap_s * US,
                       self.p.retry_floor_us(st.rt_us))
        for key, p in list(st.partials.items()):
            if p.lost:
                continue
            count = p.count(self._expect(st, p))
            if count is None or count > RESEND_MASK_FRAMES:
                # R175: never a RESEND naming a frame the mask cannot hold.
                st.stats["object_malformed"] += 1
                del st.partials[key]
                continue
            missing = p.missing(count)
            if not missing:
                continue
            # R156: a close refetched after a bad signature holds no frame.
            last = max(p.parts, default=-1)
            behind = [i for i in missing if i < last]
            cap = self.p.close_resend_cap if p.kind == pv.KIND_CLOSE \
                else self.p.resend_cap
            quiet = now - p.last_seen
            # Repair frames can arrive much later and below the highest
            # index already seen. Exclude them from the first-pass estimate.
            # Use the 1a provisional bounds and fall back to the gap floor
            # until three advancing frames give at least two intervals.
            interval = self.p.resend_gap_s * US
            if p.first_pass_frames >= self.p.resend_estimate_frames:
                interval = (p.first_pass_at - p.first_seen) / (
                    p.first_pass_frames - 1)
            interval = min(max(interval, self.p.resend_interval_min_s * US),
                           self.p.resend_interval_max_s * US)
            gap = max(self.p.resend_gap_s * US,
                      self.p.resend_gap_intervals * interval)
            tail_floor = self.p.resend_gap_s if isinstance(st, ScaleState) else \
                self.p.resend_quiet_s
            tail = max(tail_floor * US,
                       self.p.resend_tail_intervals * interval)
            if p.last_resend is not None:
                drain_interval = max(interval, p.resend_interval_us)
                drain = (p.resend_queued + 1) * drain_interval + \
                    self.p.resend_drain_round_trips * st.rt_us
                if now - p.last_resend < drain or \
                        now - max(p.last_resend, p.last_seen) < min_wait:
                    continue
            early = p.resends == 0 and behind and \
                last - behind[0] >= self.p.resend_early_lead_frames
            tail_due = quiet >= tail
            gap_due = quiet >= gap and (behind or last == count - 1
                                        or not p.parts)
            if p.kind == pv.KIND_CLOSE and self._close_fetch_open(st, now):
                # R148(g): continue while the device could hold the close.
                # Past the normal cap, use the tail pacing even for gaps.
                if p.resends >= cap:
                    if now - (p.last_resend or p.last_seen) < tail:
                        continue
                    gap_due = True
            elif p.resends >= cap:
                if now - (p.last_resend or p.last_seen) >= max(
                        self.p.object_timeout_s * US, min_wait):
                    self._object_lost(st, p, now, "RESEND cap")
                continue
            if not (early or gap_due or tail_due):
                continue
            if quiet >= self.p.object_timeout_s * US + \
                    self.p.resend_drain_round_trips * st.rt_us and \
                    not (p.kind == pv.KIND_CLOSE and
                         self._close_fetch_open(st, now)):
                self._object_lost(st, p, now, "no frame")
                continue
            # The tail may still be on its first pass. R159: before a
            # tail timeout, spend the RESEND budget on confirmed gaps only.
            named = behind if early or (behind and not tail_due) else missing
            mask = sum(1 << i for i in named)
            slot, held = 0, 0
            if p.kind == pv.KIND_CLOSE:
                slot = self._close_slot(st, p, now)
            elif p.kind == pv.KIND_STATEMENT and any(
                    r.vs.state == "opening" and r.ended is None
                    for r in st.sessions):
                held = 1
                slot = self._open_slot_guess(st, p)
            req = self._request(st, pv.OP_RESEND, pv.Resend(
                p.kind, p.toggle, slot, mask, held).payload(), "resend", now)
            req.partial = key
            req.resend_slot = slot
            if self._send(st, req.frames[0], req, 0, now):
                p.resends += 1
                p.last_resend = now
                p.resend_queued = len(named)
                p.resend_interval_us = interval
                st.stats["resends"] += 1

    def _closes_due(self, st, now) -> list:
        """R148 clarified (g), R156: our sessions waiting for a close that
        the device could still hold: a close was sent, none has verified
        and none arrived late, and the device-hold bound has not passed.
        Oldest first."""
        out = []
        for r in st.sessions:
            vs = r.vs
            if vs.close_counter is None or vs.close is not None or \
                    vs.close_signed or r.late_close_at is not None:
                continue
            if now >= bound_of(device_hold_bounds(r, self.p, st.rt_us)):
                continue
            out.append(r)
        return out

    def _close_waiting(self, st, now=None) -> list:
        """The slots of the sessions whose close is due (_closes_due)."""
        return [r.vs.slot for r in self._closes_due(
            st, self.now if now is None else now) if r.vs.slot is not None]

    def _close_fetch_open(self, st, now) -> bool:
        """R148 clarified (g): some session waiting for its close could
        still hold it (inside its device-hold bound)."""
        return bool(self._closes_due(st, now))

    def _close_slot(self, st, p: Partial, now=None) -> int:
        """R148 clarified (g), R156: the slot that holds this close. Its
        session byte is close-object byte 54, frame 9 byte 2 (12.3.5),
        named first when that slot is waiting; then the other waiting
        slots, oldest first. A slot that answered NOT_HELD for this object
        is skipped (the next RESEND names the other waiting slot), and
        once every one has, the order starts again: an unauthenticated
        frame 9 or status never pins the fetch to one slot."""
        waiting = self._close_waiting(st, now)
        order = []
        if 9 in p.parts:
            s9 = p.parts[9][2] & 1
            if s9 in waiting or not waiting:
                order.append(s9)
        order += [x for x in dict.fromkeys(waiting) if x not in order]
        if not order:
            return 0
        fresh = [x for x in order if x not in p.not_held]
        if not fresh:
            p.not_held.clear()
            fresh = order
        return fresh[0]

    def _open_slot_guess(self, st, p: Partial) -> int:
        """The slot of a held opening statement: its session byte is object
        byte 87, frame 14 (12.3.5); else the lowest slot no live session of
        ours holds, then the other one."""
        if 14 in p.parts:
            return p.parts[14][87 - 4 - 6 * 13] & 1
        if p.held_slot is None:
            used = {r.vs.slot for r in st.sessions if r.vs.slot is not None
                    and (r.live or (r.vs.close_counter is not None and
                                    r.vs.release_counter is None))}
            p.held_slot = 0 if 0 not in used else 1
        return p.held_slot

    def _object_lost(self, st: EntrantState, p: Partial, now: int,
                     why: str) -> None:
        """The device no longer holds the object: request it again. Never a
        charge and never a verdict (a status is advisory, 12.3.5)."""
        p.lost = True
        st.note(now, "object lost", (p.kind, p.toggle, why))
        st.stats["objects_lost"] += 1
        if p.kind == pv.KIND_CERT:
            if st.obj_req is not None and st.obj_req.purpose == "cert":
                st.obj_req = None
            st.probes = 0
            st.probe_at = None
        elif p.kind == pv.KIND_STATEMENT:
            for r in st.sessions:
                if r.vs.state == "opening" and r.ended is None:
                    self._abandon_opening(st, r, now, "opening statement "
                                          "lost (%s)" % why,
                                          retry_s=self.p.open_lost_retry_s)
                    return
                f = r.vs.fetch_inflight
                if f is not None:
                    r.vs.fetch_failed(f["nonce"], now)
                    if st.obj_req is not None and \
                            st.obj_req.purpose == "fetch":
                        st.obj_req = None
                    return
        # A close that cannot be fetched: the session ends without a
        # signed close ("no closure"); its slot frees on the device's hold.

    def _status(self, st: EntrantState, s: pv.StatusFrame, now: int) -> None:
        """R97: a status is unauthenticated and advisory (12.3.5). It never
        ends or abandons an opening, a fetch or a session; it only paces
        retries, a RATE_LIMITED detail being honoured up to the policy cap.
        Only timeouts abandon."""
        op, tid = s.request_op_byte >> 4, s.request_op_byte & 0x0F
        st.stats["status_%d" % s.status] += 1
        if isinstance(st, ScaleState):
            return
        req = st.requests_by_tid.get(tid)
        if req is None or req.op != op:
            return
        cap = self.p.status_wait_cap_s
        wait = min(s.detail, cap) if s.status == pv.STATUS_RATE_LIMITED \
            else None
        if op == pv.OP_OPEN_SESSION and req.purpose == "open":
            for r in st.sessions:
                if r.open_req is req and r.vs.state == "opening":
                    # Another open may go after the paced wait; this one
                    # stays open until its own timeout.
                    r.open_paced_until = now + int(
                        (self.p.open_retry_s if wait is None
                         else max(wait, self.p.status_open_wait_min_s))
                        * US)
                    if st.obj_req is req:
                        st.obj_req = None
        elif op == pv.OP_GET_STATEMENT and req.purpose == "fetch":
            st.fetch_after = now + (wait if wait is not None
                                    else self.p.status_fetch_wait_s) * US
        elif op == pv.OP_GET_CERT and req.purpose == "cert":
            if st.obj_req is req:
                st.obj_req = None
            st.probe_at = now + ((wait or self.p.status_cert_wait_s) * US) - \
                int(self.p.probe_gap_s * US)
        elif op == pv.OP_RESEND:
            key = getattr(req, "partial", None)
            p = st.partials.get(key)
            if p is None:
                return
            if p.kind == pv.KIND_CLOSE and self._close_fetch_open(st, now):
                # R148 clarified (g), R97, R156: never given up on a status
                # before the bound. NOT_HELD for the slot that RESEND named
                # makes the next RESEND name the other waiting slot (frame
                # 9's session byte included: it is unauthenticated). The
                # pacing is never shortened by a status.
                if s.status == pv.STATUS_NOT_SUPPORTED and \
                        s.detail == pv.DETAIL_NOT_HELD:
                    named = getattr(req, "resend_slot", None)
                    if named is None:
                        named = self._close_slot(st, p, now)
                    p.not_held.add(named)
                return
            if s.status == pv.STATUS_NOT_SUPPORTED and \
                    s.detail == pv.DETAIL_NOT_HELD:
                if p.kind == pv.KIND_STATEMENT and p.held_slot is not None \
                        and 14 not in p.parts and not \
                        getattr(p, "other_tried", False):
                    p.held_slot ^= 1             # try the other slot once
                    p.other_tried = True
                    return
            # Phase B audit LOW: a status is unauthenticated (12.3.5, R97),
            # so for a certificate or statement it never jumps the partial
            # to its RESEND cap (a forged status would end the repair
            # early); the cap and the object timeout still bound it. A
            # close past its device-hold bound keeps the jump.
            if p.kind != pv.KIND_CLOSE:
                return
            if s.status == pv.STATUS_NOT_SUPPORTED and \
                    s.detail == pv.DETAIL_NOT_HELD:
                p.resends = max(p.resends, self._cap(p))
            elif s.status == pv.STATUS_RATE_LIMITED and s.detail == 255:
                p.resends = max(p.resends, self._cap(p))

    def _cap(self, p) -> int:
        return self.p.close_resend_cap if p.kind == pv.KIND_CLOSE \
            else self.p.resend_cap

    # ── sessions: keepalives, set T, close, release ──────────────────────

    def _session_progress(self, st, r: SessionRecord, now: int) -> None:
        vs = r.vs
        if vs.confirmed > r.confirmed_seen:
            # The device accepted that counter no later than now: its idle
            # timer (12.1.10) restarted by then. R157: the bound is tested
            # on the old anchor first; an echo arriving past it (a relay
            # that held it) re-anchors nothing.
            if not self._latch(st, r, now):
                r.last_confirm = now
            r.confirmed_seen = vs.confirmed
        elif r.last_confirm is None and r.opened_at is not None:
            r.last_confirm = r.opened_at
        if r.ready_at is None and self._ready(st, r):
            r.ready_at = now
        if vs.close is not None or vs.close_signed:
            if r.close_verified_at is None:
                r.close_verified_at = now
        if r.ended is None and vs.state == "ended" and \
                vs.release_counter is None and vs.close is None and \
                not vs.close_signed and vs.opening is not None:
            r.ended = vs.verdict() or "ended"
            st.note(now, "session ended", r.ended)
        if vs.denied or vs.clock_fault:
            if r.ended is None and r.close_wanted is None:
                # A denied session is closed and released like any other
                # it abandons (12.1.10); the verifier judges nothing more.
                r.close_wanted = now

    def _note_key_use(self, st, r: SessionRecord) -> None:
        """12.2.9: the race time a device key served this entrant, recorded
        as the session's pages verify, so the one-key check never depends
        on the order receipts are asked for. R111: in race time only, from
        the gun to this entrant's finish (or the race end); a session used
        only in the pen or after the finish records nothing. R121: with no
        gun the span is the whole ride (fails closed); with no finish and no
        race end it runs to the last verified point. Until the gun the
        span is the whole ride so far; when the gun comes the session's
        entry is replaced by its race span, or removed if it has none."""
        vs = r.vs
        gun = self.race.gun_us
        if vs.opening is None or r.opened_at is None:
            return
        last = r.opened_at
        if vs.checkpoints:
            last = max(last, vs.checkpoints[-1].arrival)
        if r.close_verified_at is not None:
            last = max(last, r.close_verified_at)
        end = st.finished if st.finished is not None else self.race.end_us
        a = r.opened_at if gun is None else max(r.opened_at, gun)
        b = last if end is None else min(last, end)
        span = (a, b) if b >= a else None
        if r.__dict__.get("key_noted", False) == span:
            return
        r.key_noted = span
        fp = pv.key_fingerprint(vs.cert.public_key)
        if span is None:
            self.event.forget(fp, self.race.race, st.cfg.id, r.index)
        else:
            self.event.note(fp, self.race.race, st.cfg.id, a, b, r.index)

    def _ready(self, st, r: SessionRecord) -> bool:
        """Ready for verified start (12.2.6): the opening statement verified
        under an accepted certificate; its settings in policy and no vouch
        bit (or a later positive statement); a checkpoint verified; and a
        keepalive echo gave a tight bracket. (S1) "Tight" is read as a
        verified echo of a keepalive: the first one closes the coarse
        opening bracket; its half-width u is recorded beside it."""
        vs = r.vs
        if vs.opening is None or vs.denied or vs.clock_fault:
            return False
        if st.chain is None and st.cert_bytes is not None:
            st.chain = self.trust.check_chain(
                st.cert_bytes, self.race.unix_s(self.now),
                serving=st.cfg.channel.channel_id())
        if st.chain is None or not st.chain.accepted:
            return False
        latest = vs.last_statement or vs.opening
        m = latest.manifest
        if m.vouch or self.p.settings.check(m):
            return False
        if not vs.checkpoints:
            return False
        return any(vs.sent[c].kind == "keepalive" for c in vs.echo_time)

    def _latch(self, st, r: SessionRecord, now: int) -> bool:
        """R157: True once the session's device-hold bound has passed with
        no signed close; the bounds are then latched (device_hold_bounds
        returns them from then on), so no later echo, close or
        reconnection re-anchors them."""
        vs = r.vs
        if vs.close is not None or vs.close_signed:
            return False
        if r.latched is not None:
            return True
        bounds = device_hold_bounds(r, self.p, st.rt_us)
        if now >= bound_of(bounds):
            # Latch the uncapped pair: the cap is applied on top, and a cap
            # withdrawn later (R185) must not stay frozen into it.
            r.latched = uncapped_hold_bounds(r, self.p, st.rt_us)
            st.note(now, "device-hold bound latched", r.index)
            return True
        return False

    def _expire(self, st, r: SessionRecord, now: int) -> None:
        """Every poll, connected or not (R157). R148 clarified (e): past the
        device-hold bound a closing session ends; no endless repeat keeps
        it open (before its close is sent, the life bound applies). An
        active session past its life bound ends too; R155, R185: that
        bound is capped at a later boot's boot_hi once that boot's opening
        verifies, so a rebooted device's earlier session ends at the poll
        after that opening ("the device rebooted") and covers no race time
        past the reboot. 12.2.6: an active session whose device has passed
        its idle timeout with no terminal notice is ended; the entrant
        reopens (a power-cycle sends no terminal notice, so this idle end
        is also when the server first opens the later boot's session)."""
        vs = r.vs
        if vs.opening is None:
            return
        passed = self._latch(st, r, now)
        if r.ended is not None or vs.state == "opening":
            return
        if r.close_wanted is not None:
            if passed and vs.state != "ended":
                hold = device_hold_bounds(r, self.p, st.rt_us)[1]
                vs.end("past the device-hold bound with no signed close",
                       now)
                r.ended = "lost: no signed close by the device-hold bound" \
                    if hold is not None else "lost: idle timeout"
                st.note(now, "session lost", r.index)
            return
        if vs.state == "active" and passed:
            # Past the life bound; "rebooted" only when the R155/R185 cap is
            # what ended it (earlier than the uncapped life bound).
            vs.end("past the device-hold bound", now)
            rebooted = r.reboot_end is not None and r.reboot_end < \
                bound_of(uncapped_hold_bounds(r, self.p, st.rt_us))
            r.ended = "lost: the device rebooted" if rebooted else \
                "lost: past the device-hold bound"
            st.note(now, "session lost", r.index)
            return
        if vs.state == "active" and r.last_confirm is not None and \
                now - r.last_confirm > (IDLE_S + self.p.idle_margin_s) * US \
                + st.rt_us:
            vs.end("idle timeout passed with no echo", now)
            r.ended = "lost: idle timeout"
            st.note(now, "session lost", r.index)

    def _drive_session(self, st: EntrantState, r: SessionRecord, now: int):
        vs = r.vs
        if vs.state == "opening":
            if now - r.created > (self.p.object_timeout_s +
                                  self.p.open_timeout_extra_s) * US + \
                    self.p.open_timeout_round_trips * st.rt_us and not any(
                        p.kind == pv.KIND_STATEMENT and not p.lost
                        for p in st.partials.values()):
                self._abandon_opening(st, r, now, "no opening statement")
            return
        # The device-hold bound and the idle end are applied by _expire on
        # every poll (R157), before this.
        if r.close_wanted is not None:
            self._drive_close(st, r, now)
            return
        if vs.state != "active":
            return
        w = vs.wants()
        if r.ka_wait is not None:
            counter, at, n = r.ka_wait
            if vs.confirmed >= counter:
                r.ka_wait = None
            elif now - at > max(self.p.echo_retry_s * US,
                                self.p.retry_floor_us(st.rt_us)):
                p = vs.pending_frame()
                if n < self.p.echo_retries and p is not None and \
                        p.counter == counter:
                    self._ctl(st, r, vs.repeat(counter, now), "ctl", now)
                    r.ka_wait = [counter, now, n + 1]
                else:
                    r.ka_wait = None
                    self._keepalive(st, r, now)
                return
        if r.ka_wait is None and (w["keepalive"] or (
                r.ka_due is not None and now >= r.ka_due)):
            self._keepalive(st, r, now)
            if r.ka_due is not None and now >= r.ka_due:
                r.pen_sent += 1
                gap = self.p.pen_keepalive_gap_s if \
                    r.pen_sent < self.p.pen_keepalives else self.p.keepalive_s
                r.ka_due = now + gap * US
            return
        self._drive_set_t(st, r, now)

    def _keepalive(self, st, r: SessionRecord, now: int) -> None:
        """A new keepalive when the counter rules allow, else a repeat of
        the most recently sent frame (12.1.10)."""
        vs = r.vs
        if vs.can_advance():
            s = vs.control(pv.SUBOP_KEEPALIVE, 0, now)
            self._ctl(st, r, s.payload, "ctl", now)
            r.ka_wait = [s.counter, now, 0]
        else:
            p = vs.pending_frame()
            if p is not None:
                self._ctl(st, r, vs.repeat(p.counter, now), "ctl", now)
                r.ka_wait = [p.counter, now, 0]

    def _drive_set_t(self, st, r: SessionRecord, now: int) -> None:
        """One set T at a time (12.1.10). R81: while it is unconfirmed the
        same set T is repeated only while it is the most recently sent
        frame; keepalives continue."""
        vs = r.vs
        sent = r.set_t_sent
        if sent is not None and (vs.pending_t is None or
                                 vs.pending_t[0] != sent[0]):
            r.set_t_sent = None
            if sent[0] in vs.t_refused and sent[2] is not None:
                # R169: remembered for the rest of that window.
                r.t_refused.setdefault(sent[2], set()).add(sent[1])
        if r.want_t is None:
            return
        if r.t_window is not None and \
                r.want_t in r.t_refused.get(r.t_window, ()):
            r.want_t = None
            return
        if vs.pending_t is not None:
            p = vs.pending_frame()
            if p is not None and p.kind == "set_t" and r.set_t_at is not None \
                    and now - r.set_t_at > max(self.p.echo_retry_s * US,
                                               self.p.retry_floor_us(
                                                   st.rt_us)):
                self._ctl(st, r, vs.repeat(p.counter, now), "ctl", now)
                r.set_t_at = now
            return
        if vs.t_at(vs.b) == r.want_t:
            r.want_t = None
            return
        if vs.may_set_t():
            s = vs.control(pv.SUBOP_SET_T, r.want_t, now)
            self._ctl(st, r, s.payload, "ctl", now)
            r.set_t_at = now
            r.set_t_sent = (s.counter, r.want_t, r.t_window)

    def _drive_close(self, st, r: SessionRecord, now: int) -> None:
        """Close at once (12.2.6), repeat the close while its echo has not
        come, then the release (R86): once the close echo and the final
        page have verified, or `settle_s` after the close verified,
        whichever is first. A release has no reply: it is repeated only
        after the relay reports it failed."""
        vs = r.vs
        if vs.keys is None:
            r.ended = "closed before it opened"
            return
        if vs.release_counter is not None:
            req = r.__dict__.get("release_req")
            if req is not None and req.failed.get(0) and 0 not in req.acked \
                    and not any(s in st.issues for s in req.sent_ids[0]) \
                    and r.release_failed < self.p.release_repeats:
                # Not acknowledged at the link layer: the same bytes again.
                # Never on a timer, so a repeat cannot reach a successor
                # session in the slot unasked (12.1.10 rule 7).
                r.release_failed += 1
                req.failed[0] = 0
                self._send(st, req.frames[0], req, 0, now)
            return
        if vs.state == "ended" and vs.close_counter is None:
            r.ended = vs.verdict() or "ended"
            return
        if vs.close_counter is None:
            if vs.can_advance():
                s = vs.control(pv.SUBOP_CLOSE, 0, now)
                self._ctl(st, r, s.payload, "ctl", now)
                r.close_sent_at = r.close_repeat_at = now
            else:
                # The pending keepalive repeated until the close can go:
                # paced on its own clock, never counted as a close send.
                p = vs.pending_frame()
                at = r.__dict__.get("pre_close_repeat_at")
                if p is not None and (at is None or now - at >
                                      self.p.ctl_repeat_s * US):
                    self._ctl(st, r, vs.repeat(p.counter, now), "ctl", now)
                    r.pre_close_repeat_at = now
            return
        closed = vs.close is not None or vs.close_signed
        if closed:
            echo = vs.close_counter in vs.echo_time
            if not (echo and vs.final is not None) and \
                    now - r.close_repeat_at > max(self.p.close_retry_s * US,
                                                  self.p.retry_floor_us(
                                                      st.rt_us)) and \
                    now - r.close_verified_at < self.p.settle_s * US:
                # A duplicate close re-sends the stored echo and final page
                # (12.1.10 rule 3): pull a lost one inside the R86 wait.
                self._ctl(st, r, vs.repeat(vs.close_counter, now), "ctl", now)
                r.close_repeat_at = now
            if (echo and vs.final is not None) or \
                    now - r.close_verified_at >= self.p.settle_s * US:
                s = vs.control(pv.SUBOP_CLOSE, 0, now)      # the release
                r.release_req = self._ctl(st, r, s.payload, "release", now)
                r.release_sent_at = now
                r.ended = "released"
                st.note(now, "release", (r.index, now - r.close_verified_at))
            return
        if vs.close_counter not in vs.echo_time and vs.final is None and \
                vs.pending_frame() is not None and \
                vs.pending_frame().counter == vs.close_counter and \
                now - r.close_repeat_at > max(self.p.close_retry_s * US,
                                              self.p.retry_floor_us(
                                                  st.rt_us)):
            self._ctl(st, r, vs.repeat(vs.close_counter, now), "ctl", now)
            r.close_repeat_at = now

    @staticmethod
    def _close_signed_for(r: SessionRecord, obj: bytes) -> bool:
        """R156: the close's signature verifies under the session's device
        key with that session's opening hash (12.1.11). Only then is the
        object this session's close."""
        vs = r.vs
        if vs.opening is None or getattr(vs, "open_hash", None) is None:
            return False
        res = trust.check_statement(vs.cert, vs.serving, pv.STATEMENT_CLOSE,
                                    obj, open_hash=vs.open_hash)
        return not (trust.R_SIGNATURE in res.reasons or
                    trust.R_MALFORMED in res.reasons)

    def _refetch_close(self, st, key, old: Partial | None, now: int,
                       why: str) -> bool:
        """R156: a close object that fails its signature (or does not
        decode) is discarded and its frames fetched again while some close
        is still due inside its bound: a forged frame cannot end the fetch.
        The pacing and RESEND count carry over (never shortened)."""
        if key is None or not self._close_fetch_open(st, now):
            return False
        st.completed.pop(key, None)
        p = Partial(key[0], key[1], last_seen=now)
        if old is not None:
            p.resends, p.last_resend = old.resends, old.last_resend
            p.resend_queued = old.resend_queued
            p.resend_interval_us = old.resend_interval_us
            p.not_held = set(old.not_held)
            p.refetches = old.refetches + 1
        st.partials[key] = p
        st.stats["close_refetched"] += 1
        st.note(now, "close refetched", (key, why))
        return True

    def _on_close(self, st: EntrantState, obj: bytes, now: int, key=None,
                  part: Partial | None = None) -> None:
        """The signed close. R156: attributed to a session only once its
        signature verifies against that session's opening hash, so a stale
        session of the slot never takes a newer session's close; a late
        close (R148 f) is likewise recorded only when it verifies, against
        its own session. An object no session's key and opening hash
        verify is discarded and refetched inside the bound."""
        try:
            slot = pv.CloseStatement.decode(obj).tail.slot
        except pv.MalformedError:
            st.stats["close_malformed"] += 1
            self._refetch_close(st, key, part, now, "malformed")
            return
        for r in st.sessions:
            vs = r.vs
            if not (vs.slot == slot and vs.close_counter is not None and
                    vs.close is None and not vs.close_signed and
                    vs.release_counter is None):
                continue
            if not self._close_signed_for(r, obj):
                continue                    # R156: not this session's close
            if now >= bound_of(device_hold_bounds(r, self.p, st.rt_us)):
                # R148 clarified (f), R157: a final receipt never changes.
                # A close arriving after the device-hold bound (a relay
                # that recorded it) is kept as evidence and reported late;
                # it is not evaluated, so it lifts nothing.
                self._latch(st, r, now)
                if r.late_close_at is None:
                    r.late_close_at = now
                    r.close_obj = obj
                    st.note(now, "late close", r.index)
                st.stats["close_late"] += 1
                return
            vs.on_close_object(obj, now)
            if vs.close is not None or vs.close_signed:
                r.close_obj = obj
                r.close_verified_at = now
                m = vs.close.statement.manifest if vs.close else None
                if m is not None:
                    self._statement_seen(st, r, now, m, pv.STATEMENT_CLOSE)
            else:
                # Signed by the device for this session but refused (its
                # checks against the opening, echo or final page).
                st.stats["close_refused"] += 1
            return
        if not any(self._close_signed_for(r, obj) for r in st.sessions) and                 self._refetch_close(st, key, part, now, "signature"):
            return
        st.stats["close_unwanted"] += 1

    # ── the scored feed (12.4.4) ─────────────────────────────────────────

    def handle_feed_line(self, input_name: str, line, now: int) -> None:
        """One record of the scored feed on the configured input."""
        self._clock(now)
        eid = self.by_feed.get(input_name)
        if eid is None:
            self.stats["feed_unknown_input"] += 1
            return
        fs = self.entrants[eid].feed
        try:
            rec = parse_line(line)
        except (pv.MalformedError, UnicodeDecodeError, ValueError,
                RecursionError):
            fs.stats["malformed"] += 1
            return
        self.feed_record(input_name, rec, now)

    def feed_record(self, input_name: str, rec, now: int) -> None:
        eid = self.by_feed[input_name]
        st = self.entrants[eid]
        fs = st.feed
        inp = fs.input
        # A closed feed takes nothing more: a delayed or retried record can
        # never fill time a final verdict judged (an open feed keeps the
        # receipt preliminary, so no receipt is final before the close).
        if fs.closed:
            fs.stats["after_close"] += 1
            return
        if isinstance(rec, pv.Feed):
            if fs.header is not None:
                fs.stats["feed_repeated"] += 1
                return
            fs.header = rec
            fs.refused = self._feed_refusal(st, rec)
            return
        if not isinstance(rec, pv.Sample):
            fs.stats["ignored"] += 1
            return
        if fs.header is None or fs.refused:
            fs.stats["unaccepted"] += 1
            return
        if rec.seq <= fs.last_seq:
            fs.stats["out_of_order"] += 1
            return
        fs.stats["feed_lost"] += rec.seq - fs.last_seq - 1
        fs.last_seq = rec.seq
        if len(fs.samples) >= FEED_SAMPLES_MAX:
            fs.stats["over_limit"] += 1      # its time stays unscored
            return
        # The scorer stamps on the race server's clock (12.4.3); the offset
        # it states was checked against this input's at the header.
        t0 = rec.t0 * MS
        fs.samples.append((t0, t0 + rec.dt * MS, rec.w, rec.fresh, rec.ch))
        fs.stats["samples"] += 1

    def close_feed(self, input_name: str) -> None:
        """The feed input ended: time it never scored is unscored, and no
        later record is accepted (`after_close`)."""
        fs = self.entrants[self.by_feed[input_name]].feed
        if not fs.closed:
            fs.closed = True
            fs.closed_at = self.now

    def _feed_refusal(self, st, rec: pv.Feed):
        """12.2.7, 12.4.4: origin is configuration. Only the reference live
        scoring feed, obtained from the platform, is scored in M1."""
        inp = st.feed.input
        if rec.entrant != st.cfg.id:
            return "the feed names another entrant"
        if rec.clock_offset_ms != inp.clock_offset_ms:
            return "the feed states a clock offset the server did not give"
        if rec.declared == pv.REFERENCE_FEED and \
                inp.obtained_from == OBTAINED_RIDER:
            return "a stream labelled the reference feed on a rider-side " \
                "input"
        if inp.produced_as != PRODUCED_LIVE:
            return "production method %r is not scored in milestone 1" \
                % inp.produced_as
        if rec.declared != inp.declared:
            return "declared %r, configured %r" % (rec.declared, inp.declared)
        if inp.obtained_from == OBTAINED_RIDER and self.trust.competition:
            return "obtained through the rider (competition mode)"
        if inp.obtained_from == OBTAINED_RIDER:
            return "obtained through the rider: not evidence"
        return None


# ── Receipt: the scored trace (12.4.4) ─────────────────────────────────────


class ScoredTrace:
    """The accepted samples of one feed as piecewise-constant power on the
    server's clock: cumulative scored and held energy by time, the spans
    with no valid sample (unscored, R42), and the reported channels."""

    def __init__(self, samples, closed: bool):
        rows = sorted(samples, key=lambda x: x[0])
        self.t0, self.t1, self.w, self.fresh, self.ch = [], [], [], [], []
        last = None
        for t0, t1, w, fresh, ch in rows:
            if last is not None and t0 < last:
                t0 = last                    # overlap: never counted twice
            if t1 <= t0:
                continue
            self.t0.append(t0)
            self.t1.append(t1)
            self.w.append(w)
            self.fresh.append(fresh)
            self.ch.append(ch)
            last = t1
        self.cum_e = [0.0]
        self.cum_h = [0.0]
        self.cum_hs = [0.0]
        self.cum_t = [0]
        for i in range(len(self.t0)):
            d = self.t1[i] - self.t0[i]
            self.cum_t.append(self.cum_t[-1] + d)
            held = not self.fresh[i] and self.w[i] > 0
            self.cum_e.append(self.cum_e[-1] + self.w[i] * d / US)
            self.cum_h.append(self.cum_h[-1] + (self.w[i] * d / US
                                                if held else 0.0))
            self.cum_hs.append(self.cum_hs[-1] + (d if held else 0))
        self.closed = closed
        self.end = self.t1[-1] if self.t1 else None

    def _at(self, cum, per, t: int) -> float:
        i = bisect.bisect_right(self.t0, t) - 1
        if i < 0:
            return 0.0
        return cum[i] + per(i) * (min(t, self.t1[i]) - self.t0[i])

    def e_at(self, t: int) -> float:
        return self._at(self.cum_e, lambda i: self.w[i] / US, t)

    def energy(self, a: int, b: int) -> float:
        return self.e_at(b) - self.e_at(a)

    def _held(self, i) -> bool:
        return not self.fresh[i] and self.w[i] > 0

    def held(self, a: int, b: int) -> tuple:
        """(held seconds, held joules) in [a, b): samples marked held that
        carry a value; 0 W after the hold limit carries nothing."""
        pj = lambda i: self.w[i] / US if self._held(i) else 0.0
        ps = lambda i: 1.0 if self._held(i) else 0.0
        hj = self._at(self.cum_h, pj, b) - self._at(self.cum_h, pj, a)
        hs = self._at(self.cum_hs, ps, b) - self._at(self.cum_hs, ps, a)
        return hs / US, hj

    def unscored(self, a: int, b: int) -> tuple:
        """(unscored us in [a, b), pending): pending when the feed is still
        open and has not reached b yet."""
        pending = not self.closed and (self.end is None or b > self.end)
        if pending:
            b = a if self.end is None else min(b, max(a, self.end))
        if b <= a:
            return 0, pending
        one = lambda i: 1
        covered = self._at(self.cum_t, one, b) - self._at(self.cum_t, one, a)
        return (b - a) - covered, pending

    def channels(self, a: int, b: int) -> set:
        out = set()
        i = max(0, bisect.bisect_right(self.t0, a) - 1)
        while i < len(self.t0) and self.t0[i] < b:
            if self.t1[i] > a:
                out.add(self.ch[i])
            i += 1
        return out


# ── Receipt: verified points and chains (12.2.6) ───────────────────────────


@dataclass
class Point:
    """A verified energy observation on the device clock: an opening or
    plain statement's tick, a checkpoint, the final page or the close."""

    kind: str
    session: int
    boot: int
    d: int                 # device time, C64
    acc: int               # accumulator, unwrapped in its boot
    epoch: int
    arrival: int
    t_code: int | None
    lo: int | None = None  # offset bounds (server us - device us)
    hi: int | None = None
    after: int | None = None   # server time it certainly follows

    def place(self, which="mid"):
        """Server time of this point: earliest, latest or midpoint."""
        if self.lo is None or self.hi is None:
            return None
        base = self.d * US_PER_C64
        if which == "lo":
            # A close latches at acceptance, after the server's send.
            return max(base + self.lo, self.after or 0)
        if which == "hi":
            return base + self.hi
        return base + (self.lo + self.hi) // 2


def _ceil_div(a, b):
    return -(-a // b)


def _public(row: dict) -> dict:
    """Drop the judge's working fields (keys starting "_") from a row."""
    for k in [k for k in row if k.startswith("_")]:
        del row[k]
    return row


def _sample(js: list, cap: int) -> list:
    if len(js) <= cap:
        return js
    step = (len(js) - 1) / (cap - 1)
    return sorted({js[round(i * step)] for i in range(cap)})


class Chain:
    """Verified points that one device key served in one boot, joined
    across sessions only where the tick advanced consistently with the
    mapping (R93)."""

    def __init__(self, fingerprint: bytes, boot: int, cert: bytes):
        self.fp = fingerprint
        self.boot = boot
        self.cert = cert
        self.points = []
        self.notes = []

    def __len__(self):
        return len(self.points)


class _Judge:
    """One entrant's receipt, built fresh on every call: a pure function of
    what the server holds."""

    c64_per_tick = C64_PER_TICK

    def __init__(self, server: "RaceServer", st: EntrantState, now: int):
        self.s = server
        self.p = server.p
        self.st = st
        self.c64_per_tick = st.dv.carriage.c64_per_tick
        self.now = now
        fs = st.feed
        self.trace = ScoredTrace(fs.samples, fs.closed) \
            if fs.header is not None and fs.refused is None else None
        self.notes = []

    def t_seconds(self, code: int) -> float:
        """T duration from the trusted carriage fixed for this entrant."""
        return (1 << code) * (self.c64_per_tick / 64)

    # ── points ───────────────────────────────────────────────────────────

    def session_points(self, r: SessionRecord) -> list:
        vs = r.vs
        if vs.opening is None:
            return []
        om = vs.opening.manifest
        raw = [("open", om.tick * vs.c64_per_tick, om.accumulator,
                om.settings.epoch, r.opened_at, vs.opening.t_code)]
        for cp in vs.checkpoints:
            raw.append(("cp", cp.tick * vs.c64_per_tick, cp.accumulator,
                        cp.epoch, cp.arrival, cp.t_code))
        for arrival, stmt in r.statements:
            m = stmt.manifest
            raw.append(("stmt", m.tick * vs.c64_per_tick, m.accumulator,
                        m.settings.epoch, arrival, None))
        if vs.final is not None:
            f = vs.final
            raw.append(("final", f["device_time"], f["accumulator"],
                        f["epoch"], f["arrival"], None))
        elif vs.close is not None:
            # R91: the signed close is latched at acceptance, the same
            # instant as the final page, and bounds the finish without it.
            m, tail = vs.close.statement.manifest, vs.close.statement.tail
            raw.append(("close", tail.close_device_time, m.accumulator,
                        m.settings.epoch, r.close_verified_at, None))
        raw.sort(key=lambda x: (x[1], x[0] != "open"))
        out, prev = [], None
        for kind, d, acc, epoch, arrival, t_code in raw:
            if out and out[-1].d == d:
                continue
            un = acc if prev is None else prev + ((acc - prev) % U32)
            prev = un
            out.append(Point(kind, r.index, om.boot_counter, d, un, epoch,
                             arrival, t_code, vs.mapping.lo(arrival),
                             vs.mapping.hi(arrival),
                             r.close_sent_at if kind in ("final", "close")
                             else None))
        return out

    def consistent(self, last: Point, first: Point, cls: int) -> str:
        """R93: the tick advanced consistently with the mapping, and the
        energy between the two by no more than the reconstruction bound
        allows. '' when consistent, else why not."""
        if None in (last.lo, last.hi, first.lo, first.hi):
            return "no mapping"
        dev = (first.d - last.d) * US_PER_C64
        lo_gap = first.place("lo") - last.place("hi")
        hi_gap = first.place("hi") - last.place("lo")
        slack = _ceil_div(self.p.verifier.drift_ppm * max(abs(hi_gap), dev),
                          US) + self.p.consistency_slack_s * US
        if not lo_gap - slack <= dev <= hi_gap + slack:
            return "tick inconsistent with the mapping"
        gap_c64 = first.d - last.d
        # `last.acc` is unwrapped along the chain, `first.acc` only in its
        # own session: unwrap it onto the chain before comparing.
        de = (first.acc - last.acc) % U32
        if gap_c64 > 0 and de * 64 > \
                self.p.verifier.bound(cls, gap_c64) * gap_c64:
            return "energy above the reconstruction bound"
        return ""

    def chains(self) -> list:
        """Covered runs (12.2.6, R93). A chain holds one device key and one
        boot counter. (S2) It starts at the first verified checkpoint of its
        first session; a later session of the same key and boot joins
        through its opening statement (one merged interval, placement
        "resolution not met") only when the tick advanced consistently with
        the mapping. Otherwise, or under another key, a new chain starts:
        an accumulator is never unwrapped across a key change. (S3) A denied
        session, or one whose clock is out of policy, contributes nothing."""
        chains = []
        for r in sorted(self.st.sessions, key=lambda x: x.created):
            vs = r.vs
            if vs.opening is None or vs.verdict() in (ver.VERDICT_DENIED,
                                                      ver.VERDICT_CLOCK):
                continue
            pts = self.session_points(r)
            fp = pv.key_fingerprint(vs.cert.public_key)
            boot = vs.opening.manifest.boot_counter
            joined = None
            for c in reversed(chains):
                if c.fp == fp and c.boot == boot:
                    joined = c
                    break
            if joined is not None:
                last = joined.points[-1]
                rest = [q for q in pts if q.d > last.d]
                why = "no later point" if not rest else \
                    self.consistent(last, rest[0], vs.opening.manifest.cls)
                if not why:
                    un = last.acc
                    for q in rest:
                        q.acc = un + ((q.acc - un) % U32)
                        un = q.acc
                    rest[0].kind = "bridge"
                    joined.points.extend(rest)
                    continue
                joined.notes.append("session %d not joined: %s"
                                    % (r.index, why))
            cps = [i for i, q in enumerate(pts) if q.kind == "cp"]
            if not cps:
                continue
            c = Chain(fp, boot, vs.cert.encode())
            c.points = pts[cps[0]:]
            chains.append(c)
        return chains

    # ── race span and lines (R90, R92, R94) ──────────────────────────────

    def race_span(self):
        return self.s.race.gun_us, self.st.finished or self.s.race.end_us

    def u_us(self, q: Point):
        return None if q.lo is None or q.hi is None else (q.hi - q.lo) // 2

    def last_before(self, pts, t) -> int | None:
        """The last point certainly at or before t: its interval's high
        side is (R92)."""
        out = None
        for i, q in enumerate(pts):
            hi = q.place("hi")
            if hi is not None and hi <= t:
                out = i
        return out

    def first_after(self, pts, t) -> int | None:
        """The first point certainly at or after t: its low side is."""
        for i, q in enumerate(pts):
            lo = q.place("lo")
            if lo is not None and lo >= t:
                return i
        return None

    def start_before(self, pts, t, y) -> int | None:
        """The near point of the interval holding line t whose far point
        is y (first_after): the last point certainly before t, or (R180)
        when there is none, the placed point just before y, which is
        ambiguous about t (lo < t < hi). Its interval to y is the line's
        straddle, never race time left unjudged."""
        x = self.last_before(pts, t)
        if x is None and y is not None and y > 0:
            q = pts[y - 1]
            if q.place("lo") is not None and q.place("hi") is not None:
                return y - 1
        return x

    # ── settings (12.2.4, 12.2.7, R54) ───────────────────────────────────

    def _boot_sessions(self, chain: Chain) -> list:
        """Indices of the sessions whose opening is this chain's key and
        boot counter."""
        return [r.index for r in self.st.sessions
                if r.vs.opening is not None and
                r.vs.opening.manifest.boot_counter == chain.boot and
                pv.key_fingerprint(r.vs.cert.public_key) == chain.fp]

    def settings_view(self, chain: Chain) -> dict:
        """Per epoch, reported by a statement or not; the excluded spans
        (unreported epochs, recoverable vouch bits) in device time, from
        the last point verified under the clean epoch before to the first
        affected tick a positive statement reports after; the fields out of
        policy in EVERY statement of the chain's boot (dev_norm and the
        calibration age move inside an epoch, R54)."""
        pts = chain.points
        epochs = sorted({q.epoch for q in pts})
        rep = collections.defaultdict(list)
        for (fp, b, e), rows in self.st.statements_by_epoch.items():
            if fp == chain.fp and b == chain.boot:
                rep[e].extend(m for _at, m, _sub in rows)
        status, fields_out = {}, []
        for e in sorted(rep):
            for m in rep[e]:
                for f in self.p.settings.check(m):
                    row = {"epoch": e, "field": f[0], "value": f[1],
                           "permitted": f[2]}
                    if row not in fields_out:
                        fields_out.append(row)
                if self.s.trust.firmware_blocked(m):
                    # 12.2.4: every statement, not only the first opening;
                    # a reboot into a blocklisted build under the same key
                    row = {"epoch": e, "field": "firmware",
                           "value": m.firmware.encode().hex(),
                           "permitted": "not blocklisted",
                           "sessions": self._boot_sessions(chain)}
                    if row not in fields_out:
                        fields_out.append(row)
        for e in range(epochs[0], epochs[-1] + 1):
            ms = rep.get(e % 65536)
            if not ms:
                status[e] = "unknown"
                continue
            status[e] = "clean" if all(m.vouch == 0 for m in ms) \
                else "not vouched"
        spans = []
        e = epochs[0]
        while e <= epochs[-1]:
            if status[e] == "clean":
                e += 1
                continue
            e1 = e
            while e <= epochs[-1] and status[e] != "clean":
                e += 1
            before = [q.d for q in pts if q.epoch < e1]
            start = max(before) if before else pts[0].d
            if e <= epochs[-1]:
                end = min(m.settings.first_affected_tick for m in rep[e]) \
                    * self.c64_per_tick
            else:
                end = pts[-1].d
            kinds = {status[x] for x in range(e1, e)}
            spans.append({"from_d": start, "to_d": max(start, end),
                          "epochs": [e1, e - 1],
                          "verdict": V_SETTINGS if "unknown" in kinds
                          else V_NOT_VOUCHED})
        return {"status": status, "spans": spans, "fields": fields_out}

    # ── windows and the one alignment (12.2.7) ───────────────────────────

    def window_lengths(self, t_s: float) -> list:
        out, L = [], t_s
        while L <= self.p.window_doubling_max_s:
            out.append(L)
            L *= 2
        out += [x for x in self.p.window_extra_s if x > t_s and x not in out]
        return out

    def window_plan(self, pts) -> tuple:
        """R124: the windows judged over the race points `pts`, anchored at
        every point. Interval j (from pts[j] to pts[j+1]) takes the lengths
        of the T in effect at its end. For each point and each of those
        lengths L: the window STARTING there, to the first point at least L
        later, and the window ENDING there, from the latest point at least
        L earlier; at the last point, the windows ending there for every
        length used on the chain, and the whole ride. Returns ({k: {i:
        classes}}, the lengths per interval end, their union)."""
        last = len(pts) - 1
        ds = [q.d for q in pts]
        lens = [()] + [tuple(self.window_lengths(
            self.t_seconds(self.t_code_at(pts, k))))
            for k in range(1, last + 1)]
        union = sorted({L for ls in lens for L in ls})
        plan = collections.defaultdict(dict)

        def add(i, k, L):
            plan[k].setdefault(i, set()).add(L)

        def end_at(k, L):
            i = bisect.bisect_right(ds, ds[k] - L * 64, 0, k) - 1
            if i >= 0:
                add(i, k, L)

        for k in range(1, last + 1):
            for L in lens[k]:
                end_at(k, L)
        for i in range(last):
            for L in lens[i + 1]:
                k = bisect.bisect_left(ds, ds[i] + L * 64, i + 1)
                if k <= last:
                    add(i, k, L)
        for L in union:
            end_at(last, L)
        add(0, last, "ride")
        return plan, lens, union

    def window_coverage(self, pts, judged, lens, union, bds) -> list:
        """R124, asserted on the windows actually judged (never on the
        plan): for each window length L no longer than the race points'
        span, every interval between consecutive race points lies inside a
        judged window of length L, and the race side of each straddle is
        judged with a window of length L that meets its line (starting at
        the first race point for the gun, ending at the last for the
        finish). An empty list when it holds."""
        last = len(pts) - 1
        span = (pts[-1].d - pts[0].d) / 64.0
        by_len = collections.defaultdict(list)
        for i, k, classes in judged:
            for L in classes:
                by_len[L].append((i, k))
        lines = {bd["line"] for bd in bds}
        out = []
        for L in union:
            if L > span:
                continue                  # the ride window is the longest
            mark = [0] * (last + 2)
            for i, k in by_len[L]:
                mark[i] += 1
                mark[k] -= 1
            run = 0
            for j in range(last):
                run += mark[j]
                if run <= 0 and L in lens[j + 1]:
                    out.append({"length": L, "from_d": pts[j].d,
                                "to_d": pts[j + 1].d})
            if "start" in lines and L in lens[1] and \
                    not any(i == 0 for i, _k in by_len[L]):
                out.append({"length": L, "line": "start"})
            if "finish" in lines and \
                    not any(k == last for _i, k in by_len[L]):
                out.append({"length": L, "line": "finish"})
        return out

    def drift_c64(self, d0: int, d1: int) -> int:
        """The drift bound over the device time between two points, in
        offset units (1/64 s), rounded up."""
        return _ceil_div(self.p.verifier.drift_ppm *
                         max(0, abs(d1 - d0) * US_PER_C64),
                         US * US_PER_C64)

    @staticmethod
    def widen(offs, w: int, within=None) -> set:
        out = set()
        for o in offs:
            out.update(range(o - w, o + w + 1))
        return out if within is None else out & set(within)

    def own_range(self, q: Point) -> list:
        if q.lo is None or q.hi is None:
            return []
        return list(range(_ceil_div(q.lo, US_PER_C64),
                          q.hi // US_PER_C64 + 1))

    def judge_chain(self, chain: Chain, settings, revoked_after, *,
                    hold_for_spv=True) -> dict:
        """Sliding windows bounded by verified points and ONE alignment per
        chain: the feasible offsets, widened by the drift bound over the
        device time between points and intersected with the mapping
        interval there, lose every offset at which a window ending there
        fails; an empty set is the mismatch, reported at the window that
        emptied it. Which points are inside the race, and where a line
        falls, is decided on the certain side of each point's mapping
        interval (R92). A window that starts or ends at a line counts only
        race-side scored energy, takes no boundary gap, and its straddling
        interval is checked on its own (R90, R94) at the same alignment
        offsets as the windows that meet its line (R113). Windows are
        anchored at every race point, starting and ending there, and the
        coverage that gives is asserted (R124)."""
        res = {"windows": [], "mismatch_at": [], "detectable": {},
               "boundary_detectable": {}, "eligibility": [],
               "alignment_resets": [], "segments": [], "decisive": [],
               "boundaries": [], "coverage_violations": [],
               "used_hold_alignment": False}
        full = self._judge_windows(chain, settings, revoked_after, res,
                                   hold_for_spv)
        for bd in res["boundaries"]:
            if "verdict" not in bd:
                # No race window meets the line: its own point's offsets.
                self.judge_straddle(full, bd, None)
            _public(bd)
        return res

    def _judge_windows(self, chain, settings, revoked_after, res,
                       hold_for_spv):
        p, trace = self.p, self.trace
        pts_all = chain.points
        if trace is None or len(pts_all) < 2:
            return None
        a, b = self.race_span()
        full = self.context(chain, pts_all, settings, revoked_after)
        full["allow_hold"] = hold_for_spv
        s0, e0 = 0, len(pts_all) - 1
        if a is not None:
            y = self.first_after(pts_all, a)
            x = self.start_before(pts_all, a, y)
            if y is None:
                return full
            s0 = y
            if x is not None and x < y:
                res["boundaries"].append(self.straddle(full, pts_all, x, y,
                                                       a, "start"))
        if b is not None:
            x, y = self.last_before(pts_all, b), self.first_after(pts_all, b)
            if x is None:
                return full
            e0 = x
            if y is not None and x < y:
                res["boundaries"].append(self.straddle(full, pts_all, x, y,
                                                       b, "finish"))
        for bd in res["boundaries"]:
            res["boundary_detectable"][bd["line"]] = bd.get("detectable_j")
        # Sliding windows run over the points certainly inside the race;
        # the interval that holds a line is judged on its own (R94).
        pts = pts_all[s0:e0 + 1]
        if len(pts) < 2:
            res["segments"] = self.segments(full, pts_all)
            res["decisive"] = self.decisive(full, pts_all)
            return full
        ctx = self.context(chain, pts, settings, revoked_after)
        ctx["prior_power"] = full["power"][s0 - 1] if s0 else 0.0
        thr = p.eligibility_threshold_s
        last = len(pts) - 1
        plan, lens, union = self.window_plan(pts)
        judged = []
        # F[k]: the alignment after the windows ending at point k; `breaks`
        # the points where it restarted from the mapping interval (S6).
        F, breaks = {}, set()
        # R120 (amended): the offsets surviving every window STARTING at
        # the first race point, each widened for drift back to it.
        start_pass = None
        feasible, prev = None, None
        J0 = self.own_range(pts[0])
        if J0:
            F[0], feasible, prev = J0, J0, pts[0]
        for k in range(1, len(pts)):
            q = pts[k]
            J = self.own_range(q)
            if not J:
                continue
            if feasible is None:
                feasible = J
            else:
                # Widened over the device time between the two points.
                wide = self.widen(feasible, self.drift_c64(prev.d, q.d), J)
                if not wide:
                    res["alignment_resets"].append(
                        {"at_d": q.d, "why": "the drift-widened feasible "
                         "set does not meet the mapping interval"})
                    breaks.add(k)
                feasible = sorted(wide) or J
            prev = q
            offs = _sample(feasible, p.max_offsets)
            ctx["offs"] = offs
            t_s = self.t_seconds(self.t_code_at(pts, k))
            alive = set(offs)
            for i in sorted(plan.get(k, {}), reverse=True):
                classes = plan[k][i]
                nums = [c for c in classes if c != "ride"]
                L = min(nums) if nums else "ride"
                # R113, R124: a window meeting a line carries, at each
                # offset, that line's straddle race-side excess at the same
                # offset, so the straddle's race side is judged inside a
                # window of every length.
                extra = self.line_excess(res["boundaries"], offs, i == 0,
                                         k == last)
                ctx["allow_hold"] = hold_for_spv or i == 0
                win = self.window(ctx, pts, i, k, extra)
                win["length"] = L
                passing = win.pop("_pass")
                held_passing = win.pop("_hold_pass", set())
                if i == 0 and win["verdict"] != V_PENDING:
                    ok = self.widen(passing | held_passing,
                                    self.drift_c64(pts[0].d, q.d))
                    start_pass = ok if start_pass is None \
                        else start_pass & ok
                if hold_for_spv and held_passing:
                    res["used_hold_alignment"] = True
                    passing |= held_passing
                if win["verdict"] != V_PENDING and alive:
                    alive &= passing
                    if not alive:
                        win.pop("_hold_forgiven", None)
                        if win["verdict"] in (V_VERIFIED, V_LATE,
                                              V_UNVERIFIED_SOURCE,
                                              V_RESOLUTION, V_UNDER):
                            win["verdict"] = V_MISMATCH
                        win["emptied"] = True
                        res["mismatch_at"].append([pts[i].d, q.d])
                long_ = L == "ride" or win["seconds"] >= thr
                win["consequence"] = self.consequence(win, long_)
                if long_ and win["verdict"] != V_PENDING:
                    sus = self.sustained(ctx, pts, i, k, win, t_s, extra)
                    win["sustained"] = sus
                    if sus["ineligible"]:
                        res["eligibility"].append(
                            "sustained excess over a %s window ending at "
                            "device time %d" % (L, q.d))
                det = round(win["allowance_j"] + win["absorb_j"], 1)
                # Integral lengths key as "16", not "16.0", so the
                # receipt reads alike whatever type T arrived as.
                key = L if L == "ride" else "%g" % L
                res["detectable"][key] = max(res["detectable"].get(key, 0),
                                             det)
                res["windows"].append(win)
                judged.append((i, k, classes))
            # (S6) After the mismatch the alignment is judged afresh from
            # the mapping interval here, so later windows are still judged.
            if not alive:
                res["alignment_resets"].append({"at_d": q.d,
                                                "why": "mismatch"})
                breaks.add(k + 0.5)
            feasible = sorted(alive) if alive else J
            F[k] = feasible
        # R124: asserted on what was judged; a violation fails closed in
        # the receipt ("window coverage").
        res["coverage_violations"] = self.window_coverage(
            pts, judged, lens, union, res["boundaries"])
        R = self.joint_alignment(pts, F, breaks, res["boundaries"], full,
                                 start_pass, (last + 0.5) in breaks)
        offs_at = {}
        for k in range(len(pts)):
            near = min(R, key=lambda x: abs(x - k)) if R else None
            offs_at[s0 + k] = R[near] if near is not None else None
        full["offs_at"] = offs_at
        full["offs"] = R[max(R)] if R else (feasible or ctx.get("offs"))
        res["segments"] = self.segments(full, pts_all)
        res["decisive"] = self.decisive(full, pts_all)
        return full

    def joint_alignment(self, pts, F, breaks, bds, full, start_pass,
                        finish_emptied) -> dict:
        """One alignment per chain (12.2.7, R113, R120 amended), with no
        seam at a line: the forward sets F are smoothed backward, so the
        set at each point holds only offsets some drift-bounded path through
        EVERY window keeps (S); the gun straddle is judged at the first race
        point's set; the offsets it passes at are carried forward through S
        (R), and the finish straddle is judged at the last point's. A
        straddle failing at every offset it is judged at is the mismatch,
        and so is one with no offset left: the gun's when the windows
        starting at the first race point leave none (`start_pass`), the
        finish's when the windows ending at the last point emptied the
        alignment (R120 amended). R141: the finish straddle's narrowing is
        then carried backward through R by the same drift-bounded
        smoothing (stopping at a break or where it would empty a set), so
        a segment or decisive span ending at an intermediate line is
        judged at the fully constrained set. Returns R, the per-point sets
        segment and decisive spans are judged at."""
        K = sorted(F)
        if not K:
            return {}
        S = {K[-1]: F[K[-1]]}
        for a_, b_ in zip(reversed(K[:-1]), reversed(K[1:])):
            if b_ in breaks or (a_ + 0.5) in breaks:
                S[a_] = F[a_]
                continue
            cand = self.widen(S[b_], self.drift_c64(pts[a_].d, pts[b_].d),
                              F[a_])
            S[a_] = sorted(cand) or F[a_]
        start = next((bd for bd in bds if bd["line"] == "start"), None)
        finish = next((bd for bd in bds if bd["line"] == "finish"), None)
        first = S[K[0]]
        if K[0] != 0:
            first = sorted(self.widen(first, self.drift_c64(pts[0].d,
                                                            pts[K[0]].d)))
        if start_pass is not None:
            first = sorted(set(first) & start_pass)
        R = {}
        passing = set()
        if start is not None:
            passing = self.judge_straddle(full, start,
                                          _sample(first, self.p.max_offsets))
        R[K[0]] = sorted(passing & set(S[K[0]])) or S[K[0]]
        for a_, b_ in zip(K, K[1:]):
            if b_ in breaks or (a_ + 0.5) in breaks:
                R[b_] = S[b_]
                continue
            cand = self.widen(R[a_], self.drift_c64(pts[a_].d, pts[b_].d),
                              S[b_])
            R[b_] = sorted(cand) or S[b_]
        if finish is not None:
            last = len(pts) - 1
            offs = R[K[-1]]
            if K[-1] != last:
                offs = sorted(self.widen(offs, self.drift_c64(
                    pts[K[-1]].d, pts[last].d)))
            if finish_emptied:
                offs = []
            fp = self.judge_straddle(full, finish,
                                     _sample(offs, self.p.max_offsets))
            narrowed = sorted(fp & set(R[K[-1]]))
            if narrowed:
                # R141: carried back through the joint sets, so a span
                # ending anywhere sees the finish straddle's constraint.
                R[K[-1]] = narrowed
                for a_, b_ in zip(reversed(K[:-1]), reversed(K[1:])):
                    if b_ in breaks or (a_ + 0.5) in breaks:
                        break
                    cand = self.widen(R[b_], self.drift_c64(pts[a_].d,
                                                            pts[b_].d),
                                      R[a_])
                    if not cand:
                        break
                    R[a_] = sorted(cand)
        return R

    def line_excess(self, bds, offs, at_start, at_finish) -> dict:
        """Per offset, the race-side excess of the straddles a window meets
        (the gun's when it starts at the first race point, the finish's
        when it ends at the last), at that same offset (R94, R113)."""
        extra = {}
        for bd in bds:
            if (bd["line"] == "start" and at_start) or \
                    (bd["line"] == "finish" and at_finish):
                for o, v in self.side_excess(bd, offs).items():
                    extra[o] = extra.get(o, 0.0) + v
        return extra

    def context(self, chain, pts, settings, revoked_after) -> dict:
        p = self.p
        power = []
        for k in range(1, len(pts)):
            dt = (pts[k].d - pts[k - 1].d) / 64.0
            power.append((pts[k].acc - pts[k - 1].acc) / dt if dt > 0
                         else 0.0)
        return {"g_event": max(p.g_sched_us(self.scored_type(),
                                            self.st.feed.header.method),
                               p.g_rev_us(self.session_source())),
                "excl": [(sp["from_d"], sp["to_d"], sp["verdict"])
                         for sp in settings["spans"]],
                "revoked_after": revoked_after, "power": power,
                "pts": pts, "boundaries": [],
                "crank": all(
                    self.st.sessions[n].vs.opening.manifest.cls ==
                    pv.CLASS_POWER_METER for n in {q.session for q in pts}),
                "hold_excess": {}}

    def t_code_at(self, pts, k) -> int:
        return next((x.t_code for x in reversed(pts[:k + 1])
                     if x.t_code is not None), self.p.default_t_code)

    def p_event(self, ctx, i, k) -> float:
        """12.2.7 P_event over the span's intervals and, R162, the one on
        each side. R167c: never raised from the interval holding the finish
        line (the rider's effort beyond the line); the gun's interval may
        raise it (R167 (c))."""
        if ctx["pts"] is None:
            return 0.0
        power = ctx["power"]
        fin = self.finish_intervals(ctx)
        peak = max((power[n] for n in range(max(0, i - 1),
                                            min(k + 1, len(power)))
                    if i <= n < k or n not in fin), default=0.0)
        if i == 0:
            peak = max(peak, ctx.get("prior_power", 0.0))
        return min(self.p.event_power_cap_w, peak)

    def finish_intervals(self, ctx) -> range:
        """R167c: the indices of ctx's intervals that hold the finish line
        (between the last point certainly before it and the first point
        certainly after it); empty when ctx has none."""
        if "finish_iv" not in ctx:
            b, pts, out = self.race_span()[1], ctx["pts"], range(0)
            if b is not None and pts:
                x, y = self.last_before(pts, b), self.first_after(pts, b)
                if x is not None and y is not None and x < y:
                    out = range(x, y)
            ctx["finish_iv"] = out
        return ctx["finish_iv"]

    def held_excess(self, ctx, i, k, offset, a, b) -> list:
        """Positive held excess fragments, split at verified point edges."""
        trace, pts = self.trace, ctx["pts"]
        shift = offset * US_PER_C64
        fragments = []
        for n in range(i, k):
            lo = max(a, pts[n].d * US_PER_C64 + shift)
            hi = min(b, pts[n + 1].d * US_PER_C64 + shift)
            if hi <= lo:
                continue
            key = (n, lo, hi)
            if key not in ctx["hold_excess"]:
                parts = []
                h = max(0, bisect.bisect_right(trace.t1, lo))
                while h < len(trace.t0) and trace.t0[h] < hi:
                    watts = trace.w[h] - ctx["power"][n]
                    if trace._held(h) and watts > 0:
                        parts.append((max(lo, trace.t0[h]),
                                      min(hi, trace.t1[h]), watts))
                    h += 1
                ctx["hold_excess"][key] = parts
            fragments.extend(ctx["hold_excess"][key])
        return fragments

    def straddle(self, ctx, pts, i, k, line, name) -> dict:
        """R94: the interval [i, k] that holds a line. Race-side scored
        energy inside it may not exceed its verified total plus the
        ordinary tolerance (a mismatch otherwise); a straddling interval
        longer than the boundary resolution, or a placement u above the
        resolution bound, is "resolution not met". Prepared here and judged
        by judge_straddle at the chain's alignment offsets (R113): its
        race-side excess at each offset is carried into the eligibility
        windows that meet this line at that same offset."""
        p = self.p
        pa, pb = pts[i], pts[k]
        e = pb.acc - pa.acc
        if line == self.race_span()[1] and ctx["pts"] is not None:
            # R167c: no neighbour beyond the line raises it. The race-side
            # neighbour counts (R174): on a short straddle a crank's event
            # accumulator under-reads its own interval, and an honest
            # finish just after a checkpoint went "straddle mismatch".
            pe = min(p.event_power_cap_w,
                     max(ctx["power"][max(0, i - 1):k], default=0.0))
        else:
            pe = self.p_event(ctx, i, k)
        tol = ctx["g_event"] / US * pe + p.tolerance_fraction * e
        if name == "start":
            side = line - pa.place("lo")
        else:
            side = pb.place("hi") - line
        us = [self.u_us(pa), self.u_us(pb)]
        return {"line": name, "at": line, "from_d": pa.d, "to_d": pb.d,
                "seconds": (pb.d - pa.d) / 64, "energy_j": e,
                "tolerance_j": round(tol, 1),
                # The most verified energy that can lie on the far side of
                # the line: the bottom of the race-side range (12.2.7).
                "far_max_j": round(min(e, p.boundary_ceiling_w *
                                       max(0, side) / US), 1),
                "detectable_j": round(tol + min(e, p.boundary_ceiling_w *
                                                max(0, side) / US), 1),
                "_pa": pa, "_pb": pb, "_e": e, "_tol": tol, "_sc": {},
                "bound_s": self.straddle_bound(line, self.t_code_at(pts, k)),
                "_bridge": any(q.kind == "bridge" for q in pts[i + 1:k + 1]),
                # R180: a start straddle whose near point is not certainly
                # before the gun (R183: its race side starts at that point).
                "_ambiguous": name == "start" and
                pa.place("hi") is not None and pa.place("hi") > line,
                "_wide": None in us or max(us) > p.resolution_u_s * US}

    def straddle_bound(self, line, t_code) -> float:
        """The SPV straddle bound (R94 `boundary_resolution_s`). R168 as
        amended by R173 (a): at the finish, always 2 x the T in effect at
        the far point + `dense_finish_margin_s` (12 s at T = 4 s), never
        above the old bound (32 s at the race default T = 16 s, as before),
        whether or not the finish window ran: a relay that keeps an earlier
        fine T in effect gets the fine T's bound. The gun keeps the old
        bound (R167 (b))."""
        p = self.p
        if line != self.race_span()[1]:
            return p.boundary_resolution_s
        return min(p.boundary_resolution_s,
                   p.dense_finish_t_multiple * self.t_seconds(t_code) +
                   p.dense_finish_margin_s)

    def own_offsets(self, bd) -> list:
        """The line-side point's own mapping offsets: used only when the
        chain holds no alignment that meets the line."""
        q = bd["_pb"] if bd["line"] == "start" else bd["_pa"]
        if q.lo is None or q.hi is None:
            return []
        return _sample(list(range(_ceil_div(q.lo, US_PER_C64),
                                  q.hi // US_PER_C64 + 1)), self.p.max_offsets)

    def side_span(self, bd, o) -> tuple:
        """The straddle's race side at offset o: from the line to the first
        point inside the race (start), or from the last point inside the
        race to the line (finish). A window meeting the line at the same
        offset starts or ends exactly there (R113). R183: when the near
        point is ambiguous about the gun (R180), the race side starts at
        max(gun, the near point placed at o); the time before it is
        already uncovered (R180 coverage)."""
        j = o * US_PER_C64
        if bd["line"] == "start":
            a0, b0 = bd["at"], bd["_pb"].d * US_PER_C64 + j
            if bd.get("_ambiguous"):
                a0 = max(a0, bd["_pa"].d * US_PER_C64 + j)
        else:
            a0, b0 = bd["_pa"].d * US_PER_C64 + j, bd["at"]
        return a0, max(a0, b0)

    def side_scored(self, bd, o) -> float:
        sc = bd["_sc"]
        if o not in sc:
            sc[o] = self.trace.energy(*self.side_span(bd, o))
        return sc[o]

    def side_cap(self, bd, o) -> float:
        """R179: the most scored energy the race side can hold at offset o,
        `boundary_ceiling_w` over its seconds (a physical ceiling, far
        above an honest start spike)."""
        a0, b0 = self.side_span(bd, o)
        return self.p.boundary_ceiling_w * (b0 - a0) / US

    def side_excess(self, bd, offs) -> dict:
        """R113: per offset, the race-side scored energy above the
        straddle's verified total (far-side energy is never counted, R94),
        or above the R179 ceiling where that is lower. R101: with u above
        the bound, the largest over the offsets, at every offset (fails
        closed on a rider-controlled u)."""
        ex = {o: max(0.0, self.side_scored(bd, o) -
                     min(bd["_e"], self.side_cap(bd, o))) for o in offs}
        if bd["_wide"] and ex:
            top = max(ex.values())
            ex = {o: top for o in ex}
        return ex

    def judge_straddle(self, ctx, bd, offs) -> set:
        """R113: the straddle judged at the chain's alignment offsets that
        meet its line (the line-side point's own offsets only when the
        chain has none there). A mismatch when it fails at every one; the
        offsets at which it passes are returned for a joint judgement.
        R120: an empty alignment (the windows meeting the line left no
        offset) is a mismatch; the remaining checks then run at the
        line-side point's own offsets."""
        p = self.p
        src = "chain alignment"
        emptied = offs is not None and not offs
        if not offs:
            offs, src = self.own_offsets(bd), "line-side point"
        if emptied:
            src = "none survive the windows meeting the line"
        bd["offsets"] = src
        if not offs:
            bd["verdict"] = V_RESOLUTION
            bd["cause"] = "no mapping"
            return set()
        e, tol = bd["_e"], bd["_tol"]
        sc = {o: self.side_scored(bd, o) for o in offs}
        # R179: race-side scored energy above the ceiling over the race
        # side's seconds is a mismatch at that offset.
        passing = set() if emptied else \
            {o for o, v in sc.items()
             if v <= e + tol and v <= self.side_cap(bd, o)}
        ex = self.side_excess(bd, offs)
        bd["race_side_scored_j"] = round(min(sc.values()), 1)
        bd["race_side_scored_range_j"] = [round(min(sc.values()), 1),
                                          round(max(sc.values()), 1)]
        bd["excess_j"] = round(min(ex.values()), 1)
        bd["excess_at"] = ("largest offset (R101)" if bd["_wide"]
                           else "least offset")
        # R110: the race side takes the same unscored, pending, revoked,
        # excluded-settings and late checks as a window.
        pa, pb = bd["_pa"], bd["_pb"]
        unscored_us, pending = 0, False
        chs = set()
        for o in offs:
            un, pend = self.trace.unscored(*self.side_span(bd, o))
            unscored_us = max(unscored_us, un)
            pending = pending or pend
            chs |= self.trace.channels(*self.side_span(bd, o))
        # R141: the race side's reported channel takes a window's source
        # check (only the authenticated channel or its signed sibling).
        bd["source"] = self.source_check(chs)
        excl = [v for f, t, v in ctx["excl"] if f < pb.d and pa.d < t]
        ra = ctx["revoked_after"]
        late = self.late(pb)
        if late:
            bd["late"] = True
        if pending and unscored_us == 0:
            bd["verdict"] = V_PENDING
        elif unscored_us > 0:
            bd["verdict"] = V_UNSCORED
            bd["unscored_s"] = unscored_us / US
        elif ra is not None and pb.place("hi") is not None and \
                pb.place("hi") >= ra:
            bd["verdict"] = V_REVOKED
        elif excl:
            bd["verdict"] = excl[0]
        elif not passing:
            bd["verdict"] = V_MISMATCH
        elif bd["seconds"] > bd["bound_s"]:
            bd["verdict"] = V_RESOLUTION
            bd["cause"] = "a straddling interval of %.0f s" % bd["seconds"]
        elif bd["_bridge"]:
            # 12.2.6: a merged interval's placement is "resolution not met".
            bd["verdict"] = V_RESOLUTION
            bd["cause"] = "placement (a session reopened in the same boot)"
        elif bd["_wide"]:
            bd["verdict"] = V_RESOLUTION
            bd["cause"] = "placement u"
        elif bd["source"] == V_UNVERIFIED_SOURCE:
            bd["verdict"] = V_UNVERIFIED_SOURCE
        else:
            bd["verdict"] = V_LATE if late else V_VERIFIED
        return passing

    def window(self, ctx, pts, i, k, extra=None) -> dict:
        p = self.p
        pa, pb = pts[i], pts[k]
        ev = pb.acc - pa.acc
        pe = self.p_event(ctx, i, k)
        allowance = ctx["g_event"] / US * pe + p.tolerance_fraction * ev
        return self._judge_span(ctx, pts, i, k, ev, pe, allowance, None,
                                None, extra=extra)

    def _judge_span(self, ctx, pts, i, k, ev, pe, allowance, clip_a,
                    clip_b, decisive=False, extra=None,
                    boundary_gap=0.0) -> dict:
        """`extra`: per offset, the race-side excess of the straddles this
        window meets at that offset (R113, R124), counted as scored.
        `boundary_gap`: a decisive window's straddles' far-side bound,
        which its timing test adds (R139)."""
        p, trace = self.p, self.trace
        offs = ctx["offs"]
        pa, pb = pts[i], pts[k]
        extra = extra or {}
        scored, passing = {}, set()
        unscored_us, pending = 0, False
        spans = {}
        for o in offs:
            j = o * US_PER_C64
            a0, b0 = pa.d * US_PER_C64 + j, pb.d * US_PER_C64 + j
            if clip_a is not None:
                a0 = max(a0, clip_a)
            if clip_b is not None:
                b0 = min(b0, clip_b)
            b0 = max(a0, b0)
            spans[o] = (a0, b0)
            sc = trace.energy(a0, b0) + extra.get(o, 0.0)
            scored[o] = sc
            un, pend = trace.unscored(a0, b0)
            unscored_us = max(unscored_us, un)
            pending = pending or pend
            if sc - ev <= allowance:
                passing.add(o)
        smin, smax = min(scored.values()), max(scored.values())
        best = min(scored, key=lambda o: scored[o])
        excess = scored[best] - ev
        held_s, held_j = trace.held(*spans[best])
        fresh_j = scored[best] - held_j
        win = {"from_d": pa.d, "to_d": pb.d, "seconds": (pb.d - pa.d) / 64,
               "verified_j": ev,
               "scored_j": [round(smin, 1), round(smax, 1)],
               "allowance_j": round(allowance, 1),
               "absorb_j": round(smax - smin, 1),
               "excess_j": round(excess, 1), "p_event_w": round(pe, 1),
               "held": {"seconds": round(held_s, 3),
                        "joules": round(held_j, 1),
                        "range_j": [round(max(0.0, excess - fresh_j), 1),
                                    round(min(max(excess, 0.0), held_j), 1)]},
               "_pass": passing}
        if any(extra.values()):
            win["straddle_excess_j"] = round(extra.get(best, 0.0), 1)
        lo_t, hi_t = pa.place("lo"), pb.place("hi")
        win["source"] = self.source_check(trace.channels(lo_t, hi_t))
        if pending and unscored_us == 0:
            win["verdict"] = V_PENDING
            return win
        if unscored_us > 0:
            win["verdict"] = V_UNSCORED
            win["unscored_s"] = unscored_us / US
            return win
        ra = ctx["revoked_after"]
        if ra is not None and pb.place("hi") is not None and \
                pb.place("hi") >= ra:
            win["verdict"] = V_REVOKED
            return win
        for f, t, v in ctx["excl"]:
            if f < pb.d and pa.d < t:
                win["verdict"] = v
                return win
        late = self.late(pb)
        reasons = []
        for x in range(i, k):
            if (pts[x + 1].d - pts[x].d) / 64 > p.max_gap_s:
                reasons.append("gap")
            if pts[x + 1].kind == "bridge":
                reasons.append("placement")
        us = [self.u_us(pa), self.u_us(pb)]
        if None in us or max(us) > p.resolution_u_s * US:
            reasons.append("placement u")                       # R92
        if boundary_gap:
            win["boundary_gap_j"] = round(boundary_gap, 1)
        if allowance + (smax - smin) + boundary_gap > \
                p.detect_fraction * ev:
            # R117: the inflation policy must be able to detect is stated
            # for decisive windows only; elsewhere a timing shortfall is
            # reported and decides nothing.
            if decisive:
                reasons.append("timing")
            else:
                win["timing"] = V_TIMING_INFO
        if not passing:
            over = excess - allowance
            win["verdict"] = V_HELD if held_j >= over else V_MISMATCH
            win["over_allowance_j"] = round(over, 1)
            if late:
                win["late"] = True
            if win["verdict"] == V_HELD and ctx.get("crank") and \
                    ctx.get("allow_hold", True) and \
                    not (late or reasons or win["source"] == V_UNVERIFIED_SOURCE):
                cap = min(p.crank_hold_window_j, p.crank_hold_window_s * pe)
                forgiven, held_passing = [], set()
                for o, sc in scored.items():
                    needed = sc - ev - allowance
                    if needed > cap:
                        continue
                    parts = self.held_excess(ctx, i, k, o, *spans[o])
                    if needed <= sum((b - a) * w / US for a, b, w in parts):
                        held_passing.add(o)
                        forgiven.append(needed)
                if forgiven:
                    win["_hold_forgiven"] = max(forgiven)
                    win["_hold_pass"] = held_passing
            return win
        if all(ev - sc > allowance for sc in scored.values()):
            win["verdict"] = V_UNDER
            win["_under_scored"] = ev - smax
            win["_spv_under"] = not (late or reasons or
                                     win["source"] == V_UNVERIFIED_SOURCE)
            return win
        if reasons:
            win["verdict"] = V_RESOLUTION
            win["cause"] = sorted(set(reasons))
            return win
        if win["source"] == V_UNVERIFIED_SOURCE:
            win["verdict"] = V_UNVERIFIED_SOURCE
            if late:
                win["late"] = True           # a secondary field
            return win
        win["verdict"] = V_LATE if late else V_VERIFIED
        return win

    def segments(self, ctx, pts) -> list:
        """R90: an intermediate line bounds the segments on either side of
        it; each segment is judged with its straddling intervals (R94).
        A window that merely contains a line takes nothing from it."""
        a, b = self.race_span()
        lines = sorted(self.s.race.lines)
        if not lines or a is None or not ctx.get("offs"):
            return []
        edges = [a] + lines + ([b] if b is not None else [])
        out = []
        for x, y in zip(edges, edges[1:]):
            row = self.span_between(ctx, pts, x, y, "segment")
            row.pop("_t_span", None)
            out.append(row)
        return out

    def decisive(self, ctx, pts) -> list:
        """R96: a decisive window is judged in the receipt: an undelivered
        or refused required T change, or u above the bound, is "resolution
        not met"."""
        out = []
        if not ctx.get("offs"):
            return out
        for start, end, t_code in self.s.race.decisive:
            row = self.span_between(ctx, pts, start, end, "decisive", t_code)
            row["required_t_code"] = t_code
            lo_, hi_ = row.pop("_t_span", (None, None))
            if t_code is not None and lo_ is not None:
                # R139: the required T holds over the two straddle
                # intervals as well as the points inside.
                codes = {q.t_code for q in pts[lo_ + 1:hi_ + 1]
                         if q.t_code is not None}
                if codes != {t_code}:
                    row.pop("_hold_forgiven", None)
                    row.pop("_spv_under", None)
                    # Never relabels a worse verdict (a mismatch, unscored,
                    # pending, revoked or excluded row keeps it); the
                    # cause is added either way.
                    if row["verdict"] in (V_VERIFIED, V_LATE,
                                          V_UNVERIFIED_SOURCE, V_UNDER,
                                          V_RESOLUTION):
                        row["verdict"] = V_RESOLUTION
                    row.setdefault("cause", []).append(
                        "required T not in effect (%s)" % sorted(codes))
            out.append(row)
        return out

    def span_between(self, ctx, pts, x, y, kind, t_code=None) -> dict:
        """A span between two lines (a segment, a decisive window): judged
        over the points certainly inside it, with the intervals holding its
        two lines judged on their own (R90, R94) and their race-side excess
        carried into the span at each offset (R135). The span reports its
        straddles' far-side bound, far_max_j (R140). A decisive window's
        timing test adds that bound, and a decisive straddle longer than
        2 x the required T (the T in effect when none is required) is
        "resolution not met" (R139)."""
        i, k = self.first_after(pts, x), self.last_before(pts, y)
        row = {"kind": kind, "from_us": x, "to_us": y}
        if i is None or k is None or k <= i:
            row.update({"verdict": V_NOT_COVERED, "i": None})
            return row
        ib, ka = self.start_before(pts, x, i), self.first_after(pts, y)
        sub = dict(ctx)
        sub["boundaries"] = []
        # R113, R120: the span and its straddles are judged at the chain's
        # one alignment where the span ends (the per-point sets carried
        # through every window and both race straddles), never at another
        # point's offsets.
        offs = (ctx.get("offs_at") or {}).get(k) or ctx["offs"]
        sub["offs"] = offs
        ev = pts[k].acc - pts[i].acc
        pe = self.p_event(sub, i, k)
        allowance = ctx["g_event"] / US * pe + self.p.tolerance_fraction * ev
        dec = kind == "decisive"
        raw = []
        for lo_, hi_, line, name in ((ib, i, x, "start"),
                                     (k, ka, y, "finish")):
            if lo_ is None or hi_ is None or lo_ >= hi_:
                raw.append((None, {"line": name, "at": line,
                                   "verdict": V_RESOLUTION,
                                   "cause": "no verified point beyond the "
                                   "line"}, hi_))
            else:
                raw.append((self.straddle(ctx, pts, lo_, hi_, line, name),
                            None, hi_))
        live = [bd for bd, _f, _h in raw if bd is not None]
        far = sum(bd["far_max_j"] for bd in live)
        # R135 (conformance LOW-2): the span carries its straddles'
        # race-side excess at each offset, as a window meeting a line does.
        extra = self.line_excess(live, offs, True, True)
        win = self._judge_span(sub, pts, i, k, ev, pe, allowance, None, None,
                               decisive=dec, extra=extra,
                               boundary_gap=far if dec else 0.0)
        # R113: the span and its two straddles are judged at the same
        # alignment offsets; it passes only at an offset where all three do.
        joint = win.pop("_pass")
        joint |= win.pop("_hold_pass", set())
        bds = []
        for bd, fixed, hi_ in raw:
            if bd is None:
                bds.append(fixed)
                continue
            joint = joint & self.judge_straddle(ctx, bd, offs)
            if dec:
                t_s = self.t_seconds(t_code if t_code is not None
                                     else self.t_code_at(pts, hi_))
                mult = self.p.decisive_straddle_t_multiple
                if bd["seconds"] > mult * t_s and bd["verdict"] in (
                        V_VERIFIED, V_LATE, V_UNVERIFIED_SOURCE):
                    bd["verdict"] = V_RESOLUTION
                    bd["cause"] = ("boundary: a %.0f s straddle, over %g x "
                                   "T (%g s)" % (bd["seconds"], mult, t_s))
            bds.append(_public(bd))
        win.update(row)
        win["i"], win["k"] = i, k
        win["_t_span"] = (ib if ib is not None else i,
                          ka if ka is not None else k)
        win["straddles"] = bds
        win["far_max_j"] = round(far, 1)
        # The joint alignment the span was judged at (R137), in 1/64 s.
        win["offsets_c64"] = [min(offs), max(offs)] if offs else None
        vs = [b_["verdict"] for b_ in bds]
        judged = (V_VERIFIED, V_LATE, V_UNVERIFIED_SOURCE, V_UNDER,
                  V_RESOLUTION)
        # R110: a straddle's unscored, pending, revoked or excluded race
        # side is the span's own.
        if win["verdict"] in judged + (V_PENDING,) and V_UNSCORED in vs:
            win["verdict"] = V_UNSCORED
            win["cause"] = ["straddle"]
            win["unscored_s"] = max(b_.get("unscored_s", 0) for b_ in bds)
        elif win["verdict"] in judged and V_PENDING in vs:
            win["verdict"] = V_PENDING
        elif win["verdict"] in judged and V_REVOKED in vs:
            win["verdict"] = V_REVOKED
        elif win["verdict"] in judged and \
                {V_SETTINGS, V_NOT_VOUCHED} & set(vs):
            win["verdict"] = next(v for v in vs
                                  if v in (V_SETTINGS, V_NOT_VOUCHED))
        elif win["verdict"] in judged:
            if V_MISMATCH in vs or not joint:
                win["verdict"] = V_MISMATCH
                win["cause"] = ["straddle"]
            elif V_RESOLUTION in vs:
                win["verdict"] = V_RESOLUTION
                win["cause"] = sorted(set(win.get("cause", []) +
                                          ["boundary"]))
            elif V_UNVERIFIED_SOURCE in vs and \
                    win["verdict"] in (V_VERIFIED, V_LATE):
                win["verdict"] = V_UNVERIFIED_SOURCE        # R141
            elif V_LATE in vs and win["verdict"] == V_VERIFIED:
                win["verdict"] = V_LATE
        # Secondary fields: a straddle's source problem or lateness shows
        # on the span whatever its verdict.
        if any(b_.get("source") == V_UNVERIFIED_SOURCE for b_ in bds):
            win["source"] = V_UNVERIFIED_SOURCE
        if V_LATE in vs or any(b_.get("late") for b_ in bds):
            win["late"] = True
        if not joint or any(v != V_VERIFIED for v in vs):
            win.pop("_hold_forgiven", None)
            win.pop("_spv_under", None)
        return win

    def consequence(self, win, long_) -> str:
        v = win["verdict"]
        if v in (V_MISMATCH, V_HELD):
            return "judged on sustained excess" if long_ else V_EFFORT
        if v == V_UNSCORED:
            return "ineligible"
        return "none"

    def sustained(self, ctx, pts, i, k, win, t_s, extra=None) -> dict:
        """12.2.7 eligibility over a window at or above the threshold (its
        actual length): its excess less the set-aside amount (the largest
        excess in any stretch no longer than 2 x the granted T, at most
        2 s x P_event), against its allowance, which never takes a
        boundary gap (R90), at every feasible offset."""
        p = self.p
        ev = pts[k].acc - pts[i].acc
        allowance = win["allowance_j"]
        cap = p.set_aside_cap_s * win["p_event_w"]
        span = int(p.set_aside_t * t_s * 64)
        extra = extra or {}
        best = None
        for o in ctx["offs"]:
            j = o * US_PER_C64
            a0, b0 = pts[i].d * US_PER_C64 + j, pts[k].d * US_PER_C64 + j
            # `extra`: per offset, race-side scored energy above the
            # verified total in the straddling intervals this window meets,
            # at this same offset (R94, R113).
            excess = self.trace.energy(a0, b0) - ev + extra.get(o, 0.0)
            if excess <= allowance:
                return {"ineligible": False, "sustained_j": 0.0}
            if excess - cap > allowance:
                sus = excess - cap          # fails whatever the stretch
            else:
                sus = max(0.0, excess - min(cap, self.stretch(pts, i, k, j,
                                                              span)))
            if sus <= allowance:
                return {"ineligible": False, "sustained_j": round(sus, 1)}
            best = sus if best is None else min(best, sus)
        return {"ineligible": True, "sustained_j": round(best, 1)}

    def stretch(self, pts, i, k, j, span) -> float:
        """The largest excess in a stretch of at most `span` device units
        inside the window, verified energy spread evenly inside each
        checkpoint interval (12.2.4: power is energy over the interval)."""
        g = self.p.grid_c64
        xs = list(range(pts[i].d, pts[k].d, g)) + [pts[k].d]
        ds = [q.d for q in pts[i:k + 1]]
        accs = [q.acc for q in pts[i:k + 1]]

        def v(x):
            n = min(max(bisect.bisect_right(ds, x) - 1, 0), len(ds) - 2)
            return accs[n] + (accs[n + 1] - accs[n]) * (x - ds[n]) / \
                (ds[n + 1] - ds[n])
        X = [self.trace.e_at(x * US_PER_C64 + j) - v(x) for x in xs]
        m = max(1, span // g)
        dq, best = collections.deque(), 0.0
        for c in range(len(X)):
            while dq and dq[0] < c - m:
                dq.popleft()
            if dq:
                best = max(best, X[c] - X[dq[0]])
            while dq and X[dq[-1]] >= X[c]:
                dq.pop()
            dq.append(c)
        return best

    def late(self, q: Point) -> bool:
        """12.2.7: data arriving after the policy deadline is late."""
        end = self.st.finished or self.s.race.end_us
        return end is not None and \
            q.arrival > end + self.p.late_deadline_s * US

    def scored_type(self) -> int:
        """(S7) g_sched follows the authenticated session: the configured
        power channel's type when the session authenticates it (serving
        channel or signed sibling), else the serving channel's; never a
        sample's reported channel."""
        cfg = self.st.cfg
        pc = cfg.power_channel
        if pc == cfg.channel:
            return pc.type
        for r in self.st.sessions:
            if r.vs.opening is not None and \
                    r.vs.opening.manifest.sibling == pc.channel_id():
                return pc.type
        return cfg.channel.type

    def session_source(self) -> int:
        for r in self.st.sessions:
            if r.vs.opening is not None:
                return r.vs.opening.manifest.source
        return 0

    def source_check(self, chs: set) -> str:
        """12.2.7: three source fields; the reported channel is never
        evidence of origin."""
        ok = {self.st.cfg.channel}
        for r in self.st.sessions:
            if r.vs.opening is not None:
                sib = r.vs.opening.manifest.sibling
                if not sib.is_zero():
                    ok.add(pv.Channel(sib.devnum, sib.devtype, sib.txtype))
        if not chs:
            return "no samples"
        return "reported source matches" if chs <= ok \
            else V_UNVERIFIED_SOURCE

    # ── coverage, curve, calibration ─────────────────────────────────────

    def race_points(self, chain: Chain) -> int:
        """The chain's judged race points: those certainly inside the race
        span (R92), as the sliding windows take them."""
        a, b = self.race_span()
        pts = chain.points
        s0, e0 = 0, len(pts) - 1
        if a is not None:
            s0 = self.first_after(pts, a)
            if s0 is None:
                return 0
        if b is not None:
            e0 = self.last_before(pts, b)
            if e0 is None:
                return 0
        return max(0, e0 - s0 + 1)

    def overlaps_race(self, chain: Chain) -> bool:
        """The chain's points reach into the race span (on the generous
        side of their placement, so a chain that might cover race time
        counts)."""
        a, b = self.race_span()
        q0, q1 = chain.points[0], chain.points[-1]
        lo = q0.place("lo") if q0.place("lo") is not None else q0.arrival
        hi = q1.place("hi") if q1.place("hi") is not None else q1.arrival
        return (a is None or hi > a) and (b is None or lo < b)

    def session_cover(self) -> dict:
        """R154: race time covered by sessions. A session (verified opening,
        not denied, clock in policy) exists, for certain, from its first
        point's latest placement to its last point's earliest, or to now
        while it is live. Time with no session at all, including between a
        close and a rejoin, is not covered whatever a bridge credits."""
        a, b = self.race_span()
        if a is None:
            return {"not_covered_s": None, "spans": []}
        end = b if b is not None else self.now
        spans = []
        for r in self.st.sessions:
            vs = r.vs
            if vs.opening is None or vs.verdict() in (ver.VERDICT_DENIED,
                                                      ver.VERDICT_CLOCK):
                continue
            pts = self.session_points(r)
            x = pts[0].place("hi") if pts else None
            x = r.opened_at if x is None else x
            y = pts[-1].place("lo") if pts else None
            y = x if y is None else y
            if vs.close is None and r.ended is None and vs.state != "ended":
                y = max(y, self.now)
            if x is not None and y > x:
                spans.append([x, y])
        cov, cur = 0, a
        for x, y in sorted(spans):
            x, y = max(x, cur), min(y, end)
            if y > x:
                cov += y - x
                cur = y
        nc = max(0, end - a - cov)
        return {"not_covered_s": nc / US, "spans": spans,
                "insufficient": nc >= self.p.eligibility_threshold_s * US}

    def coverage(self, chains) -> dict:
        """12.2.6: race time with no verified session is "not covered"; at
        the eligibility threshold the ride is "not verified: coverage
        insufficient". A chain covers only what it covers for certain:
        from its first point's latest placement to its last point's
        earliest (R92). R180: a chain with no point certainly before the
        gun covers from the first point certainly after it (an ambiguous
        first point covers nothing in the race), so that time counts in
        the R176 budget."""
        a, b = self.race_span()
        spans = []
        for c in chains:
            first = c.points[0]
            if a is not None and self.last_before(c.points, a) is None:
                y0 = self.first_after(c.points, a)
                first = None if y0 is None else c.points[y0]
            x = None if first is None else first.place("hi")
            y = c.points[-1].place("lo")
            if x is not None and y is not None and y > x:
                spans.append([x, y])
        if a is None:
            return {"race_s": None, "spans": spans}
        end = b if b is not None else self.now
        cov, cur, uncovered = 0, a, []
        for x, y in sorted(spans):
            x, y = max(x, cur), min(y, end)
            if y > x:
                if x > cur:
                    uncovered.append([cur, x])
                cov += y - x
                cur = y
        if end > cur:
            uncovered.append([cur, end])
        race_us = max(0, end - a)
        nc = max(0, race_us - cov)
        return {"race_s": race_us / US, "covered_s": cov / US,
                "not_covered_s": nc / US, "spans": spans,
                "uncovered": uncovered,
                "insufficient": nc >= self.p.eligibility_threshold_s * US}

    def power_curve(self, chains, settings_by_chain) -> dict:
        """12.2.8: lower and upper bounds per duration from verified energy
        alone, over runs that cross no long gap, settings span, bridge or
        session boundary. The upper bound takes runs from D to D plus the
        run's two largest intervals."""
        out, excluded, runs = {}, False, []
        for c, sv in zip(chains, settings_by_chain):
            cur = [c.points[0]]
            for q in c.points[1:]:
                prev = cur[-1]
                bad = (q.d - prev.d) / 64 > self.p.max_gap_s or \
                    q.kind == "bridge" or q.session != prev.session or \
                    any(sp["from_d"] < q.d and prev.d < sp["to_d"]
                        for sp in sv["spans"])
                if bad:
                    excluded = True
                    runs.append(cur)
                    cur = [q]
                else:
                    cur.append(q)
            runs.append(cur)
        for D in (5, 15, 60, 300, 1200):
            lo = hi = None
            for run in runs:
                if len(run) < 2:
                    continue
                ivs = sorted(((run[x + 1].d - run[x].d) / 64
                              for x in range(len(run) - 1)), reverse=True)
                if min(ivs) > D:
                    continue                 # shorter than one interval
                top = D + sum(ivs[:2])
                for x in range(len(run) - 1):
                    for y in range(x + 1, len(run)):
                        L = (run[y].d - run[x].d) / 64
                        e = run[y].acc - run[x].acc
                        if L <= D:
                            lo = max(lo or 0.0, e / D)
                        if D <= L <= top:
                            hi = max(hi or 0.0, e / D)
                        if L > top:
                            break
            if lo is not None or hi is not None:
                out[str(D)] = [None if lo is None else round(lo, 1),
                               None if hi is None else round(hi, 1)]
        return {"curve": out, "span_excluded": excluded,
                "label": "verified energy per T-second device interval; a "
                         "property of the authenticated device trace"}

    def race_cover(self) -> dict:
        """R148 (clarified a, d): {index: the session covers race time} for
        every session with a verified opening statement. A session's
        coverage is its own life: from the earliest placement of its own
        verified points (its creation when none is placed) to the latest
        (or the latest arrival, which is no earlier). Without a verified
        close it runs on to now while the session is live, and otherwise
        to the latest moment the device could still hold it (the life
        bound of device_hold_bounds); a closed session ends with its own
        points. Race time a chain credits through a bridge belongs to the
        session before the bridge, up to the bridge point. Coverage is
        never cut at another session's creation, so a concurrent slot, an
        abandoned or decoy opening or a paced re-opening cannot shorten
        it. With no gun the race starts with the ride; with no finish or
        end it runs on (R121)."""
        a, b = self.race_span()
        span = {}
        for r in self.st.sessions:
            vs = r.vs
            if vs.opening is None:
                continue
            pts = self.session_points(r)
            los = [q.place("lo") for q in pts]
            los = [x for x in los if x is not None]
            start = min(los) if los else r.created
            ends = [x for q in pts for x in (q.place("hi"), q.arrival)
                    if x is not None]
            end = max(ends + [start])
            if vs.close is None:
                if r.ended is None and vs.state != "ended":
                    end = max(end, self.now)
                else:
                    end = max(end, device_hold_bounds(r, self.p,
                                                      self.st.rt_us)[0])
            span[r.index] = [start, end]
        for c in self.chains():
            for q0, q in zip(c.points, c.points[1:]):
                if q.kind == "bridge" and q0.session in span:
                    hi = q.place("hi")
                    at = max(x for x in (hi, q.arrival) if x is not None)
                    span[q0.session][1] = max(span[q0.session][1], at)
        return {i: not ((b is not None and start >= b) or
                        (a is not None and end < a))
                for i, (start, end) in span.items()}

    def unclosed(self) -> dict:
        """R148: the sessions with a verified opening statement and no
        verified signed close that cover race time (race_cover), as
        {index: a close is still due}. R148 (clarified c, e): a close is
        due while the session is live and either has not been sent its
        close, or the device could still hold a signed close: the bound of
        device_hold_bounds, anchored on the last confirmed accept, never
        on the server's latest repeat, so endless repeats cannot keep the
        receipt preliminary."""
        st = self.st
        cover = self.race_cover()
        out = {}
        for r in st.sessions:
            vs = r.vs
            if vs.opening is None or vs.close is not None or \
                    not cover.get(r.index):
                continue
            live = r.ended is None and vs.state != "ended"
            _life, hold_end = device_hold_bounds(r, self.p, st.rt_us)
            out[r.index] = live and (hold_end is None or
                                     self.now < hold_end)
        return out

    def calibration(self) -> dict:
        """12.2.4: the close gives the exact dev_norm range. R148: without
        a verified signed close the session's calibration is "unknown"
        (the close manifest is the only record of its dev_norm range and
        last-statement fields), unless its statements already show it
        ineligible (each epoch's signed reference plus or minus the
        threshold wholly outside the policy limit). `race`: the session
        covers race time, so its unknown calibration makes the ride
        ineligible; `close_due`: its close may still come (preliminary)."""
        rng = self.p.settings.dev_norm_range
        unclosed = self.unclosed()
        cover = self.race_cover()
        out = []
        for r in self.st.sessions:
            vs = r.vs
            if vs.opening is None:
                continue
            if vs.close is not None:
                t = vs.close.statement.tail
                cls = vs.close.statement.manifest.cls
                if rng is None or cls in NO_DEV_NORM_CLASSES:
                    # R150: a dev_norm limit applies only to classes that
                    # carry dev_norm.
                    v = "eligible"
                elif t.dev_norm_low != pv.DEV_NORM_UNAVAILABLE and \
                        not (rng[0] <= t.dev_norm_low and
                             t.dev_norm_high <= rng[1]):
                    v = "ineligible"
                elif t.dev_norm_low == pv.DEV_NORM_UNAVAILABLE or \
                        t.dev_norm_was_unavailable:
                    # R148 (clarified b): the policy needs the value and
                    # the close does not give it for the whole session.
                    v = "unknown"
                else:
                    v = "eligible"
                out.append({"session": r.index, "close": True,
                            "range": [t.dev_norm_low, t.dev_norm_high],
                            "negative_occurred": bool(vs.close.negative),
                            "eligibility": v,
                            "race": cover.get(r.index, False)})
                continue
            v = "unknown"
            if rng is not None:
                for m in [vs.opening.manifest] + [x.manifest for _, x in
                                                  r.statements]:
                    s = m.settings
                    if s.dev_norm == pv.DEV_NORM_UNAVAILABLE:
                        continue
                    band = (s.epoch_ref_dev_norm - s.dev_norm_threshold,
                            s.epoch_ref_dev_norm + s.dev_norm_threshold)
                    if band[1] < rng[0] or band[0] > rng[1]:
                        v = "ineligible"
                        break
            out.append({"session": r.index, "close": False,
                        "eligibility": v, "reason": "no signed close",
                        "race": r.index in unclosed,
                        "close_due": unclosed.get(r.index, False)})
        return {"sessions": out}

    # ── the receipt ──────────────────────────────────────────────────────

    @staticmethod
    def disjoint_energy(rows, field) -> float:
        """Largest total over disjoint device intervals in one chain."""
        spans = sorted((w["to_d"], w["from_d"], w[field]) for w in rows
                       if field in w)
        ends = [end for end, _, _ in spans]
        totals = [0.0]
        for n, (_, start, energy) in enumerate(spans):
            before = bisect.bisect_right(ends, start, hi=n)
            totals.append(max(totals[-1], totals[before] + energy))
        return totals[-1]

    def method_mismatch(self, chains, feed) -> str | None:
        """R171: the scoring method the authenticated class implies (R160:
        a trainer accumulated, a power meter instantaneous) must be the
        feed's. A class with no power method (class 3), sessions of
        different classes, or no feed header fail closed."""
        classes = {self.st.sessions[q.session].vs.opening.manifest.cls
                   for c in chains for q in c.points
                   if self.st.sessions[q.session].vs.opening is not None}
        want = {SCORING_METHOD_BY_CLASS.get(c) for c in classes}
        got = None if feed is None or feed.header is None \
            else feed.header.method
        if not classes or got is None or want != {got}:
            return "scoring method %s, the device class (%s) implies %s" % (
                got, ", ".join(str(c) for c in sorted(classes)) or "none",
                ", ".join(sorted(str(m) for m in want)) or "none")
        return None

    def hold_charge(self, rows) -> float:
        """R170 as amended by R173 (b): the forgiven joules R164's hourly
        cap is charged in one chain: the largest total of the over-credit
        beyond each window's normal allowance (`over_allowance_j`) over
        forgiven windows of ANY length (segments and decisive windows
        included) that are disjoint in device time. No device time is
        counted twice, and holds that are over the allowance only at
        different lengths in different places are all charged."""
        return self.disjoint_energy(
            [row for row in rows
             if row["verdict"] == V_HELD and "_hold_forgiven" in row],
            "over_allowance_j")

    def long_gap_spans(self, chains, start, end) -> list:
        """R166: certainly interior gaps, with at least their signed time."""
        if start is None:
            return []
        end = self.now if end is None else end
        spans = []
        for c in chains:
            for p, q in zip(c.points, c.points[1:]):
                if q.d - p.d <= self.p.max_gap_s * 64:
                    continue
                a, b = p.place("lo"), q.place("hi")
                if a is not None and b is not None and start <= a < b <= end:
                    spans.append((a, max(b, a + (q.d - p.d) * US_PER_C64)))
        return spans

    @staticmethod
    def excluded_seconds(spans) -> float:
        total_us, cursor = 0, None
        for start, end in sorted(spans):
            start = max(start, cursor) if cursor is not None else start
            if end > start:
                total_us += end - start
                cursor = end
        return total_us / US

    def receipt(self) -> dict:
        s, st, p = self.s, self.st, self.p
        chains = self.chains()
        settings = [self.settings_view(c) for c in chains]
        windows, mism, det, bdet, elig_energy, intervals = \
            [], [], {}, {}, [], []
        segments, decisive, boundaries, resets = [], [], [], []
        eligibility_rows, eligibility_boundaries = [], []
        coverage_violations = []
        revoked = {}
        under_scored_j = 0.0
        hold_forgiven_j = 0.0
        for c, sv in zip(chains, settings):
            ra = self.revoked_after(c)
            revoked[c.fp.hex()] = ra
            res = self.judge_chain(c, sv, ra)
            chain_rows = res["windows"] + res["segments"] + res["decisive"]
            eligibility = res
            if res["used_hold_alignment"]:
                eligibility = self.judge_chain(c, sv, ra, hold_for_spv=False)
                sustained = {(w["from_d"], w["to_d"]): w["sustained"]
                             for w in eligibility["windows"]
                             if "sustained" in w}
                for w in res["windows"]:
                    if (w["from_d"], w["to_d"]) in sustained:
                        w["sustained"] = sustained[w["from_d"], w["to_d"]]
            eligibility_boundaries += eligibility["boundaries"]
            eligibility_rows += eligibility["windows"] + eligibility["segments"] \
                + eligibility["decisive"] + eligibility["boundaries"]
            under_scored_j += self.disjoint_energy(
                [w for w in chain_rows if w["verdict"] == V_UNDER],
                "_under_scored")
            hold_forgiven_j += self.hold_charge(chain_rows)
            windows += res["windows"]
            mism += res["mismatch_at"]
            for k2, v in res["detectable"].items():
                det[k2] = max(det.get(k2, 0), v)
            for k2, v in res["boundary_detectable"].items():
                if v is not None:
                    bdet[k2] = max(bdet.get(k2, 0), v)
            elig_energy += eligibility["eligibility"]
            segments += res["segments"]
            decisive += res["decisive"]
            boundaries += res["boundaries"]
            resets += res["alignment_resets"]
            coverage_violations += [dict(v, key=c.fp.hex()[:16])
                                    for v in res["coverage_violations"]]
            pts = c.points
            for k in range(1, len(pts)):
                iv = {"from_d": pts[k - 1].d, "to_d": pts[k].d,
                      "energy_j": pts[k].acc - pts[k - 1].acc,
                      "t0_us": pts[k - 1].place(), "t1_us": pts[k].place(),
                      "session": pts[k].session, "key": c.fp.hex()[:16],
                      "verdict": V_VERIFIED}
                if pts[k].kind == "bridge":
                    iv["verdict"] = V_RESOLUTION
                    iv["cause"] = "placement (a session reopened in the " \
                        "same boot)"
                elif (pts[k].d - pts[k - 1].d) / 64 > p.max_gap_s:
                    iv["verdict"] = V_RESOLUTION
                    iv["cause"] = "gap"
                for sp in sv["spans"]:
                    if sp["from_d"] < pts[k].d and pts[k - 1].d < sp["to_d"]:
                        iv["verdict"] = sp["verdict"]
                if ra is not None and pts[k].place("hi") is not None and \
                        pts[k].place("hi") >= ra:
                    iv["verdict"] = V_REVOKED
                intervals.append(iv)
        cov = self.coverage(chains)
        a, b = self.race_span()
        # R154: thin race evidence fails closed. A chain reaching into the
        # race with fewer than two judged race points has no window judged
        # (so neither the energy nor the R124 invariant was checked), and
        # race time with no session at all is not covered whatever a bridge
        # credits: both make the ride not eligible ("race not covered").
        thin = [c.fp.hex()[:16] for c in chains
                if self.overlaps_race(c) and self.race_points(c) < 2]
        scov = self.session_cover()
        cov["session_not_covered_s"] = scov["not_covered_s"]
        cov["thin_chains"] = thin
        race_reasons = []
        if thin or scov.get("insufficient"):
            race_reasons.append("race not covered")
        settings_spans, unplaced_s = [], 0.0
        for chain, view in zip(chains, settings):
            for sp in view["spans"]:
                placed = self.settings_span(chain, sp, a, b)
                if placed is None:
                    unplaced_s += (sp["to_d"] - sp["from_d"]) / 64
                else:
                    settings_spans.append(placed)
        excluded_s = unplaced_s + sum((hi - lo) / US
                                      for lo, hi in settings_spans)
        gap_spans = self.long_gap_spans(chains, a, b)
        long_gap_s = self.excluded_seconds(gap_spans)
        # R176: uncovered race time, settings-excluded time and long-gap
        # excluded time share ONE budget against the eligibility
        # threshold, as a union in race time (no time counted twice).
        uncovered_spans = [tuple(x) for x in cov.get("uncovered", ())]
        combined_excluded_s = unplaced_s + self.excluded_seconds(
            settings_spans + gap_spans + uncovered_spans)
        cov["long_gap_excluded_s"] = round(long_gap_s, 3)
        over = combined_excluded_s >= p.eligibility_threshold_s
        if over and long_gap_s:
            race_reasons.append("long gaps: excluded time")
        elif over and not cov.get("insufficient") and \
                excluded_s < p.eligibility_threshold_s:
            race_reasons.append("excluded time: not covered and settings")
        fields_out = [f for sv in settings for f in sv["fields"]]
        flags = self.flags(chains)
        chain_reasons = self.chain_reasons(chains, revoked, flags)
        if not chains:
            # R183: a ride with no verified session names why, never an
            # empty reason list; an unproven certificate refusal (R181)
            # is named when it is the blocker.
            if st.cert_refused_unproven:
                chain_reasons.append("certificate refused (unproven)")
            race_reasons.append("no verified session")
        cal = self.calibration()
        settings_reasons = []
        if fields_out:
            settings_reasons.append(AGREES)
        if excluded_s >= p.eligibility_threshold_s:
            settings_reasons.append("settings ineligible: excluded time")
        if st.cert_refused and not st.refused_after_verified:
            # R177: a later refusal stops new sessions; it never marks
            # sessions already verified.
            settings_reasons.append("refused: %s" % st.cert_refused)
        if st.vouch_refused:
            # R182: shown beside a certificate refusal, never masked by it.
            settings_reasons.append("refused: %s" % st.vouch_refused)
        if st.faults:
            # R175: an exception while serving this entrant fails closed.
            race_reasons.append("server fault while serving this entrant")
        if any(x["eligibility"] == "ineligible" for x in cal["sessions"]):
            settings_reasons.append("calibration ineligible")
        # R148: a session covering race time with no verified signed close
        # has unknown calibration, which makes the ride ineligible.
        no_close = [x["session"] for x in cal["sessions"]
                    if not x["close"] and x["race"]]
        close_due = any(x.get("close_due") for x in cal["sessions"])
        if no_close:
            settings_reasons.append("calibration unknown: no signed close")
        # R148 (clarified b): unknown is never eligible where the policy
        # needs the value.
        if any(x["close"] and x["race"] and x["eligibility"] == "unknown"
               for x in cal["sessions"]):
            settings_reasons.append("calibration unknown: dev_norm "
                                    "unavailable")
        ready = self.ready()
        start_reasons = []
        if p.require_verified_start and not ready.get("before_gun"):
            start_reasons.append("verified start required")
        feed = st.feed
        if windows:
            # R124: every segment and decisive window the race defines is
            # judged (a row with a verdict), or the judge has a hole.
            want = []
            if s.race.lines and a is not None:
                edges = [a] + sorted(s.race.lines) + \
                    ([b] if b is not None else [])
                want = [(x, y, "segment") for x, y in zip(edges, edges[1:])]
            want += [(x, y, "decisive") for x, y, _t in s.race.decisive]
            have = {(w["from_us"], w["to_us"], w["kind"])
                    for w in segments + decisive}
            coverage_violations += [{"kind": k3, "from_us": x, "to_us": y}
                                    for x, y, k3 in want
                                    if (x, y, k3) not in have]
        energy_reasons = list(dict.fromkeys(elig_energy))
        if coverage_violations:
            # R124: an internal error that fails closed.
            energy_reasons.append("window coverage")
        if self.trace is None:
            energy_reasons.append("no accepted scored feed" + (
                ": " + feed.refused if feed.refused else ""))
        # R154: a straddle "mismatch" (race-side scored energy above the
        # straddle's verified total at every offset) is an eligibility
        # reason.
        for bd in eligibility_boundaries:
            if bd["verdict"] == V_MISMATCH:
                energy_reasons.append("straddle mismatch at the %s line"
                                      % bd["line"])
            if bd["seconds"] > p.eligibility_straddle_s:
                energy_reasons.append("straddle too long at the %s line"
                                      % bd["line"])
        energy_reasons = list(dict.fromkeys(energy_reasons))
        if energy_reasons and AGREES in settings_reasons:
            # R184: "energy agrees" (12.2.4) only when it does; beside an
            # energy reason the settings reason is named alone.
            settings_reasons[settings_reasons.index(AGREES)] = \
                "settings ineligible"
        # R110: a straddle counts toward `unscored` and `preliminary` like
        # any window.
        rows = windows + segments + decisive + boundaries
        unscored = sum(w["verdict"] == V_UNSCORED for w in eligibility_rows)
        eligible = not (chain_reasons or settings_reasons or energy_reasons
                        or unscored or start_reasons or flags["one_key"]
                        or cov.get("insufficient") or race_reasons
                        or not chains)
        judged = [w for w in windows + segments + decisive
                  if w["verdict"] != V_PENDING]
        # R148: preliminary, not final, while a close is still due; and
        # while the scored feed input is open (12.4.4: records may still
        # come, so time it has not scored is not yet unscored for good).
        pending = close_due or any(w["verdict"] == V_PENDING
                                   for w in rows + eligibility_rows) or \
            (feed is not None and not feed.closed)
        finish = self.finish_view(chains)
        # R95, R102, R103, R110, R114: claimed only when every judged
        # window and straddle is verified, at least one window was judged,
        # the settings satisfy policy, the chain and the feed are accepted
        # with no one-key or key-change flag, both lines are bounded by a
        # verified point on their far side, and no race time is uncovered.
        # R123: an ineligible ride never claims it.
        spv_why = []
        if not eligible:
            spv_why.append("not eligible")
        if not judged:
            spv_why.append("no judged window")
        if pending:
            spv_why.append("pending")
        if no_close:
            spv_why.append("no signed close")
        if coverage_violations:
            spv_why.append("window coverage")
        method_why = self.method_mismatch(chains, feed)
        if method_why:
            spv_why.append(method_why)
        if any(w["verdict"] != V_VERIFIED and
               not (w["verdict"] == V_UNDER and w.get("_spv_under") or
                    w["verdict"] == V_HELD and "_hold_forgiven" in w)
               for w in judged) or \
                any(bd["verdict"] != V_VERIFIED for bd in boundaries):
            spv_why.append("a window or straddle not verified")
        race_hours = (b - a) / US / 3600 if a is not None and b is not None \
            and b > a else None
        hold_rate = hold_forgiven_j / race_hours if race_hours else None
        if hold_forgiven_j and (hold_rate is None or
                                 hold_rate > p.crank_hold_j_per_hour):
            spv_why.append("crank hold allowance exceeded")
        for w in judged:
            if "_hold_forgiven" in w:
                w["hold_forgiven_j"] = round(w.pop("_hold_forgiven"), 1)
            w.pop("_under_scored", None)
            w.pop("_spv_under", None)
        if settings_reasons:
            spv_why.append("settings")
        if chain_reasons:
            spv_why.append("chain")
        if self.trace is None:
            spv_why.append("no accepted scored feed")
        if flags["one_key"] or flags["key_change"]:
            spv_why.append("device key")
        if cov.get("race_s") is None or cov.get("insufficient") or \
                cov.get("not_covered_s"):
            spv_why.append("not covered")
        if race_reasons:
            spv_why.append("race not covered")
        lines = {bd["line"] for bd in boundaries}
        if "start" not in lines:
            spv_why.append("start unbounded")
        if "finish" not in lines or finish.get("finish") == "unbounded":
            spv_why.append("finish unbounded")
        spv = not spv_why
        return {
            "receipt": RECEIPT_SCHEMA, "race": s.race.race,
            "entrant": st.cfg.id, "mode": s.trust.mode,
            "preliminary": pending,
            "policy": {"race": {"name": p.name, "version": p.version},
                       "trust": None if s.trust.policy is None else
                       {"name": s.trust.policy.name,
                        "version": s.trust.policy.version,
                        "digest": s.trust.policy.digest().hex()},
                       "values": p.to_obj()},
            "origin": {"obtained_from": feed.input.obtained_from,
                       "produced_as": feed.input.produced_as,
                       "accepted": self.trace is not None,
                       "refused": feed.refused,
                       "method": None if feed.header is None
                       else feed.header.method,
                       "scored_power_verified": spv,
                       # R163, R170/R173 (b): disjoint windows, any length.
                       "under_scored_j": round(under_scored_j, 1),
                       "hold_forgiven_j": round(hold_forgiven_j, 1),
                       "hold_forgiven_j_per_hour": None if hold_rate is None
                       else round(hold_rate, 1),
                       "not_scored_power_verified": spv_why},
            "challenge": [{"session": r.index,
                           "preimage": r.preimage.decode("utf-8"),
                           "context_hash": r.context_hash.hex(),
                           "channel": st.cfg.power_channel.to_obj()}
                          for r in st.sessions],
            "trust": None if st.chain is None else st.chain.to_obj(),
            "sessions": [self.session_summary(r) for r in st.sessions],
            "chains": [{"key": c.fp.hex(), "boot": c.boot,
                        "points": len(c.points), "notes": c.notes,
                        "revoked_after": revoked[c.fp.hex()]}
                       for c in chains],
            "ready": ready,
            # R116: the "no provenance" verdict (12.3.13) while it stands.
            "provenance": {"verdict": V_NO_PROVENANCE
                           if st.no_provenance_standing else None,
                           "at": st.no_provenance_at
                           if st.no_provenance_standing else None,
                           # R181, R182: refusals, kept apart.
                           "certificate_refused": st.cert_refused,
                           "certificate_refused_unproven":
                           st.cert_refused_unproven,
                           "vouch_refused": st.vouch_refused},
            "coverage": cov,
            "energy_coverage": self.energy_coverage(),
            "calibration": cal,
            "settings": {"spans": [sp for sv in settings
                                   for sp in sv["spans"]],
                         "excluded_s": round(excluded_s, 3),
                         "fields": fields_out},
            "intervals": intervals,
            "windows": windows,
            "boundaries": boundaries,
            "segments": segments,
            "decisive": decisive,
            "mismatch_at": mism,
            "alignment_resets": resets,
            "window_coverage": {"holds": not coverage_violations,
                                "violations": coverage_violations},
            "line_residuals": self.line_residuals(boundaries, segments),
            "detectable_j": {"windows": det, "boundary_windows": bdet},
            "power_curve": self.power_curve(chains, settings),
            "finish": finish,
            "reboots": list(st.reboots),
            "outages": [list(x) for x in st.outages],
            "flags": flags,
            "eligibility": {"eligible": eligible, "chain": chain_reasons,
                            "settings": settings_reasons,
                            "energy": energy_reasons, "unscored": unscored,
                            "excluded_s": round(combined_excluded_s, 3),
                            "coverage": None if cov.get("race_s") is None
                            else "not verified: coverage insufficient"
                            if cov["insufficient"] else "sufficient",
                            "start": start_reasons,
                            "race": race_reasons,
                            "one_key": flags["one_key"]},
            "counts": dict(st.stats),
            "feed_counts": dict(feed.stats),
            "scale_counts": dict(self.s.scales[st.cfg.id].stats)
            if st.cfg.id in self.s.scales else {},
            "evidence": self.evidence(),
        }

    def line_residuals(self, boundaries, segments) -> list:
        """R140 (accepted residual for M1): per line (gun, each
        intermediate line, finish), the most verified energy that can lie
        on its far side (far_max_j), which a scored stream may move across
        it unseen; per segment the sum is on the segment row. Every line
        the race defines is listed: one with no judged straddle is
        unbounded (null); a line judged in more than one chain takes the
        largest."""
        a, b = self.race_span()
        out = {}
        if a is not None:
            out[("start", a)] = None
        for x in self.s.race.lines:
            out[("intermediate", x)] = None
        if b is not None:
            out[("finish", b)] = None

        def put(key, v):
            if v is not None:
                out[key] = v if out.get(key) is None else max(out[key], v)
            else:
                out.setdefault(key, None)
        for bd in boundaries:
            put((bd["line"], bd["at"]), bd.get("far_max_j"))
        lines = set(self.s.race.lines)
        for row in segments:
            for bd in row.get("straddles", []):
                if bd["at"] in lines:
                    put(("intermediate", bd["at"]), bd.get("far_max_j"))
        return [{"line": k[0], "at": k[1], "far_max_j": v}
                for k, v in sorted(out.items(), key=lambda x: x[0][1])]

    def settings_span(self, c, sp, a, b) -> tuple | None:
        """Excluded time in race time, at its widest placement (fails
        closed: more excluded time, never less)."""
        q = c.points[0]
        if q.lo is None:
            return None
        t0 = sp["from_d"] * US_PER_C64 + q.lo
        t1 = sp["to_d"] * US_PER_C64 + q.hi
        if a is not None:
            t0 = max(t0, a)
        if b is not None:
            t1 = min(t1, b)
        return t0, max(t0, t1)

    def revoked_after(self, chain: Chain):
        """12.2.9, R93: revocations and root validity judged on race time,
        per certificate, for the intervals that certificate served. The
        chain is checked at the start of what it served and at every
        revocation effective time and root validity edge inside it; the
        server time from which it is rejected, or None. With no gun the
        span is the chain's own."""
        race = self.s.race
        a, b = self.race_span()
        pts = chain.points
        a = a if a is not None else pts[0].place("lo")
        b = b if b is not None else pts[-1].place("hi") or self.now
        if a is None:
            return None
        try:
            cert = pv.Certificate.decode(chain.cert)
        except pv.MalformedError:
            return a
        times = [a]
        tr = self.s.trust
        for _k, eff, _i, _ap in tr.revocations.entries_for(
                cert.manufacturer_id):
            times.append((eff - race.unix_at_zero) * US)
        for pin in tr.pins:
            times.append((pin.not_before - race.unix_at_zero) * US)
            times.append((pin.not_after + 1 - race.unix_at_zero) * US)
        for t in sorted(set(times)):
            if not a <= t <= b:
                continue
            ch = tr.check_chain(chain.cert, max(0, race.unix_s(t)),
                                serving=self.st.cfg.channel.channel_id())
            if not ch.accepted:
                return t
        return None

    def chain_reasons(self, chains, revoked, flags) -> list:
        """The trust layer's eligibility (12.2.9) for the chain and the
        opening statement. A recoverable vouch bit costs its span, not the
        ride (12.2.7), so the trust layer's "exclude" reason is not one.
        R93: a device key change is ineligible in competition mode."""
        st = self.st
        if st.chain is None:
            return ["no accepted certificate"]
        r = next((x for x in st.sessions if x.vs.opening is not None), None)
        stmt = None
        if r is not None and r.opening_obj is not None:
            stmt = trust.check_statement(
                r.vs.cert, st.cfg.channel.channel_id(), pv.STATEMENT_OPEN,
                r.opening_obj, verifier_pub_xy=r.vs.verifier_xy,
                context_hash=r.vs.context_hash)
        out = [x for x in self.s.trust.eligibility(st.chain, stmt)
               if not x.endswith("-" + trust.VOUCH_EXCLUDE) and
               not (self.p.accept_standing_vouch and
                    x.endswith("-" + trust.VOUCH_REFUSE))]
        if any(v is not None for v in revoked.values()):
            out.append(V_REVOKED)
        if flags["key_change"] and self.s.trust.competition:
            out.append("device key changed")
        return out

    def ready(self) -> dict:
        at = [r.ready_at for r in self.st.sessions if r.ready_at is not None]
        gun = self.s.race.gun_us
        if not at:
            return {"ready": False, "at": None,
                    "before_gun": None if gun is None else False}
        first = min(at)
        r = next(x for x in self.st.sessions if x.ready_at == first)
        return {"ready": True, "at": first,
                "u_us": r.vs.mapping.u_us(first),
                "before_gun": None if gun is None else first <= gun}

    def energy_coverage(self) -> list:
        """12.2.6 missing close: energy verified up to the last valid
        checkpoint, the tail unverified."""
        out = []
        for r in self.st.sessions:
            vs = r.vs
            if vs.opening is None:
                continue
            out.append({"session": r.index,
                        "verified_to_tick": vs.checkpoints[-1].tick
                        if vs.checkpoints else None,
                        "close": vs.close is not None,
                        "tail_unverified": vs.close is None,
                        "ride_total_j": vs.ride_total()})
        return out

    def finish_view(self, chains) -> dict:
        """A finish is bounded only by a latch after the line: the final
        page, or a checkpoint if the close never arrives (12.2.7). R91: a
        verified close bounds the finish; the final page's own status is a
        separate field."""
        t = self.st.finished
        if t is None:
            return {"crossing": None}
        sent = {r.index: r.close_sent_at for r in self.st.sessions}
        closes = [r for r in self.st.sessions if r.vs.close is not None]
        final = closes[-1].vs.finish() if closes else None
        after = [q for c in chains for q in c.points
                 if (q.kind in ("final", "close") and
                     sent.get(q.session) is not None and
                     sent[q.session] >= t) or
                 (q.place("lo") is not None and q.place("lo") >= t)]
        if after:
            q = after[0]
            if q.kind == "final":
                fin = "verified"
            elif q.kind == "close":
                fin = "verified (bounded by close)"
            else:
                fin = "bounded by a checkpoint"
            return {"crossing": t, "bounded_by": q.kind, "finish": fin,
                    "final_page": final}
        # R115 (amended, fail closed): unverified from the last point not
        # certainly after the line, at its LOW placement (the longest span
        # it allows), to the line, however long, never just T; with no
        # such point, from the gun.
        ls = [q.place("lo") for c in chains for q in c.points]
        ls = [x for x in ls if x is not None and x < t]
        frm = max(ls) if ls else self.s.race.gun_us
        span_s = 0.0 if frm is None else max(0, t - frm) / US
        return {"crossing": t, "bounded_by": None, "finish": "unbounded",
                "final_page": final, "unverified_from": frm,
                "unverified_s": round(span_s, 3),
                "max_hidden_j": round(self.p.boundary_ceiling_w * span_s,
                                      1)}

    def flags(self, chains) -> dict:
        """12.2.9 one device key, one entrant, from the key usage the server
        recorded as checkpoints arrived (never from receipt order); R93 a
        device key change; the reboot flag (12.2.6)."""
        st = self.st
        keys = []
        for r in st.sessions:
            if r.vs.opening is not None:
                k = r.vs.cert.public_key
                if k not in keys:
                    keys.append(k)
        out = {"one_key": [], "reboot": bool(st.reboots),
               "key_change": [pv.key_fingerprint(k).hex() for k in keys]
               if len(keys) > 1 else []}
        for key in keys:
            for f in self.s.event.flags(pv.key_fingerprint(key),
                                        self.s.race.race, st.cfg.id):
                if f not in out["one_key"]:
                    out["one_key"].append(f)
        return out

    def session_summary(self, r: SessionRecord) -> dict:
        vs = r.vs
        return {"index": r.index, "slot": vs.slot, "state": vs.state,
                "ended": r.ended, "verdict": vs.verdict(),
                "closure": "closed" if vs.close is not None
                else V_LATE_CLOSE if r.late_close_at is not None
                else V_NO_CLOSURE,
                "late_close_at": r.late_close_at,
                "opened_at": r.opened_at, "ready_at": r.ready_at,
                "checkpoints": len(vs.checkpoints), "f_used": vs.f_used,
                "r_used": vs.budget.used,
                "close_verified_at": r.close_verified_at,
                "final_page": vs.finish(),
                "release_sent_at": r.release_sent_at,
                "refused": r.refused,
                "key": None if vs.cert is None else
                pv.key_fingerprint(vs.cert.public_key).hex(),
                "boot_counter": None if vs.opening is None
                else vs.opening.manifest.boot_counter,
                "unresolved": vs.unresolved_pages}

    def evidence(self) -> dict:
        """12.2.9: what was signed but never sent, for a third party."""
        st = self.st
        return {"certificate": None if st.cert_bytes is None
                else st.cert_bytes.hex(),
                "batch": None if st.chain is None or st.chain.batch is None
                else st.chain.batch.encode().hex(),
                "sessions": [{"certificate": None if r.vs.cert is None
                              else r.vs.cert.encode().hex(),
                              "opening": None if r.opening_obj is None
                              else r.opening_obj.hex(),
                              "close": None if r.close_obj is None
                              else r.close_obj.hex(),
                              "verifier_pub": r.vs.verifier_xy.hex(),
                              "context_hash": r.context_hash.hex(),
                              "preimage": r.preimage.decode("utf-8"),
                              "serving": st.cfg.channel.to_obj(),
                              "sibling": None if r.vs.opening is None
                              else r.vs.opening.manifest.sibling.encode()
                              .hex()}
                             for r in st.sessions]}


def _trust_state(self):
    """What the trust layer has applied that can change a verdict: the
    revocation set and the lists that failed (12.1.12)."""
    rv = getattr(self.trust, "revocations", None)
    if rv is None:
        return None
    return rv.snapshot(), len(rv.failures)


def _trust_changed_note(self, st, held: list, at, what: str, detail=None):
    """R157: a revocation learned after a final receipt is not applied; it
    is noted once per change of the trust state. `held[0]` is the state
    the latched receipt was last served under."""
    now_state = _trust_state(self)
    if now_state != held[0]:
        held[0] = now_state
        st.note(at, what, detail)


def _receipt(self, eid: str, now: int | None = None) -> dict:
    """The receipt for one entrant (12.2.8): a pure function of what the
    server holds until it goes final. R157: the first one served final
    (not preliminary, which needs the scored feed closed, for a time at or
    after the entrant's race end, its finish or the race's end, and not
    after the server clock) is latched (`final_at`, `final_end`,
    `final_receipt`) and served, as a copy, for every time at or after
    that race end: no later record, finish, reboot proof, fault or
    revocation changes it (a revocation learned after it is noted, not
    applied). A receipt for a time before the race end is not final and
    is still computed."""
    st = self.entrants[eid]
    at = self.now if now is None else now
    if st.final_receipt is not None and at >= st.final_end:
        held = [st.final_trust]
        _trust_changed_note(self, st, held, self.now,
                            "revocation learned after final receipt; not "
                            "applied (R157)")
        st.final_trust = held[0]
        return copy.deepcopy(st.final_receipt)
    judge = _Judge(self, st, at)
    rc = judge.receipt()
    end = judge.race_span()[1]
    # A preview at a future time freezes nothing.
    if not rc["preliminary"] and st.final_at is None and at <= self.now \
            and end is not None and at >= end:
        st.final_at = at
        st.final_end = end
        st.final_receipt = copy.deepcopy(rc)
        st.final_trust = _trust_state(self)
    return rc


def _combine_wkg(race: dict, interval: dict | None,
                 weigh_in: WeighInReceipt | None,
                 league_window: tuple[int, int] | None,
                 platform_weight: int | None, tolerance: int,
                 scale_chain=None) -> dict:
    result = {"verdict": WKG_UNVERIFIED,
              "race": race["race"], "entrant": race["entrant"],
              "weight_kg": None,
              "platform_weight_kg": None if platform_weight is None
              else platform_weight / 100,
              "w_per_kg": None, "platform_w_per_kg": None}
    if (weigh_in is None or not weigh_in.verified or league_window is None or
            not league_window[0] <= weigh_in.issued_at_us <= league_window[1]):
        result["reason"] = "no verified weigh-in within the league window"
        return result
    if scale_chain is not None and not scale_chain.accepted:
        # The scale's trust rechecked at adjudication (12.2.9).
        result["reason"] = "weigh-in scale revoked" if any(
            r.startswith("revoked-") for r in scale_chain.reasons) \
            else "weigh-in scale no longer trusted"
        return result
    result["weight_kg"] = weigh_in.weight_kg
    result["weigh_in_at_us"] = weigh_in.issued_at_us
    if (race["preliminary"] or not race["eligibility"]["eligible"] or
            not race["origin"]["scored_power_verified"] or interval is None or
            interval["verdict"] != V_VERIFIED or interval["seconds"] <= 0):
        result["reason"] = "race interval power is not verified"
        return result
    watts = interval["verified_j"] / interval["seconds"]
    result["w_per_kg"] = watts / weigh_in.weight_kg
    result["verified_j"] = interval["verified_j"]
    result["device_seconds"] = interval["seconds"]
    if platform_weight is None:
        result["verdict"] = WKG_CALCULATED
    else:
        result["platform_w_per_kg"] = watts * 100 / platform_weight
        result["verdict"] = WKG_BELOW if platform_weight + tolerance < \
            weigh_in.weight_centi_kg else WKG_VERIFIED
    return result


RaceServer.receipt = _receipt
