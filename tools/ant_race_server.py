#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Reference race server for verified race power (docs/radiant-security.md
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
import json
import math
import os
import secrets
import sys
from dataclasses import dataclass, field

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_trust as trust  # noqa: E402
import ant_provenance_verifier as ver  # noqa: E402

US = 1_000_000
MS = 1_000
US_PER_C64 = ver.US_PER_C64
C64_PER_TICK = ver.C64_PER_TICK
US_PER_TICK = ver.US_PER_TICK
U32 = 1 << 32
RECEIPT_SCHEMA = "radiant-race-receipt/1"

# Response object lengths in frames (12.3.5), for a RESEND whose frame 0 is
# missing.
EXPECTED_FRAMES = {"cert": 21, "plain": 20, "close": 22, "open": 26}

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
V_UNSCORED = "unscored"            # (S5) R42/R44: ineligible, never a pass
V_PENDING = "pending"              # the feed has not reached the window yet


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
    last_frame_wait_s: float = 2.0
    resend_gap_s: float = 3.0                  # a frame gap during a pass
    resend_quiet_s: float = 20.0
    resend_cap: int = 4                        # 12.3.10
    close_resend_cap: int = 12                 # exempt on the device
    object_timeout_s: float = 90.0
    probe_count: int = 6                       # 12.3.13 reference
    probe_gap_s: float = 2.0
    open_retry_s: float = 32.0                 # the open window is 30 s
    idle_s: int = 300                          # normative (12.1.10)
    idle_margin_s: int = 15
    eligibility_threshold_s: int = 300         # 12.2.7, provisional
    tolerance_fraction: float = 0.02           # f
    g_sched_ms: tuple = (((0x11, "instantaneous"), 1250),
                         ((0x11, "accumulated"), 250),
                         ((0x0B, "instantaneous"), 750),
                         ((0x0B, "accumulated"), 750))
    rev_cap_ms: tuple = ((3, 1200), (4, 1200), (5, 1200), (6, 1200),
                         (7, 1200))
    event_power_cap_w: int = 2000
    set_aside_t: int = 2                       # 2 x the granted T
    set_aside_cap_s: int = 2                   # at most 2 s x P_event
    max_gap_s: int = 64
    boundary_ceiling_w: int = 2500
    detect_fraction: float = 0.10
    late_deadline_s: int = 600
    window_extra_s: tuple = (300, 1200)
    window_doubling_max_s: int = 64
    grid_c64: int = 16                         # 0.25 s stretch grid
    max_offsets: int = 1025
    require_verified_start: bool = False
    accept_standing_vouch: bool = False        # bench: accept-negative
    verifier: ver.VerifierPolicy = field(default_factory=ver.VerifierPolicy)
    settings: SettingsPolicy = field(default_factory=SettingsPolicy)

    def g_sched_us(self, devtype: int, method: str) -> int:
        return dict(self.g_sched_ms).get((devtype, method), 1250) * MS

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
    is a kept certificate (a returning device skips the fetch, 12.2.6)."""

    id: str
    token: bytes
    channel: pv.Channel
    feed: FeedInput
    declared: pv.Channel | None = None
    cert: bytes | None = None

    def __post_init__(self):
        if len(self.token) < 16:
            raise ValueError("a connection token has at least 128 bits "
                             "(12.4.1)")

    @property
    def power_channel(self) -> pv.Channel:
        return self.declared or self.channel


@dataclass
class RaceConfig:
    """A race. `gun_us` and `end_us` are server times (None until known);
    `decisive` is [(start us, end us, required T code or None)];
    `lines` intermediate lines in server time; `event` the EventRegistry
    shared by the races of one event (12.2.9)."""

    race: str
    unix_at_zero: int = 1_796_000_000          # unix s at server time 0
    gun_us: int | None = None
    end_us: int | None = None
    decisive: list = field(default_factory=list)
    lines: list = field(default_factory=list)

    def unix_s(self, t_us: int) -> int:
        return self.unix_at_zero + t_us // US

    def unix_ms(self, t_us: int) -> int:
        return self.unix_at_zero * 1000 + t_us // MS


class EventRegistry:
    """One device key, one entrant (12.2.9): every (race, entrant, span) a
    device key served, keyed on its fingerprint, so a superseded and a
    reissued certificate for one key count as one device."""

    def __init__(self):
        self.uses = collections.defaultdict(list)   # fp -> [[race, eid, a, b]]

    def note(self, fingerprint: bytes, race: str, entrant: str, a: int,
             b: int) -> None:
        for u in self.uses[fingerprint]:
            if u[0] == race and u[1] == entrant:
                u[2] = min(u[2], a)
                u[3] = max(u[3], b)
                return
        self.uses[fingerprint].append([race, entrant, a, b])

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
    purpose: str                  # cert, open, fetch, resend, ctl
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
    lost: bool = False
    held_slot: int | None = None   # kind 1 H = 1 guesses, tried in order

    def count(self, expect: int | None) -> int | None:
        if 0 in self.parts:
            length = self.parts[0][0]
            return pv.object_frame_count(length) if length else None
        return expect

    def missing(self, count: int) -> list:
        return [i for i in range(count) if i not in self.parts]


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
    ready_at: int | None = None
    pen_sent: int = 0
    want_t: int | None = None
    set_t_at: int | None = None

    @property
    def live(self) -> bool:
        return self.ended is None and self.vs.state in ("opening", "active")


class EntrantState:
    """Everything the server holds for one entrant."""

    def __init__(self, cfg: EntrantConfig, policy: RacePolicy):
        self.cfg = cfg
        self.budget = ver.EntrantBudget(policy.verifier.R)
        self.dv = ver.DeviceVerifier(self.budget)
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
        self.cert_wanted = cfg.cert is None
        self.partials = {}                    # (kind, toggle) -> Partial
        self.completed = {}                   # (kind, toggle) -> frames
        self.next_open_at = 0
        self.want_sessions = 0
        self.rt_samples = collections.deque(maxlen=8)
        self.stats = collections.Counter()
        self.feed = None                      # FeedState
        self.finished = None                  # crossing time
        self.left = False
        self.fetch_after = 0
        self.refused = None
        self.statements_by_epoch = {}
        self.reboots = []
        self.notes = []

    @property
    def rt_us(self) -> int:
        """The relay round trip: the least of the recent send-to-sent
        times (queueing behind other frames only adds to it)."""
        return min(self.rt_samples) if self.rt_samples else 0

    def note(self, at, what, detail=None):
        if len(self.notes) < 5000:
            self.notes.append((at, what, detail))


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
        self.by_token = {}
        self.by_feed = {}
        for cfg in entrants:
            if cfg.id in self.entrants:
                raise ValueError("entrant %r twice" % cfg.id)
            st = EntrantState(cfg, self.p)
            st.feed = FeedState(cfg.feed)
            self.entrants[cfg.id] = st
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
            rec = pv.parse_record(line)
        except (pv.MalformedError, UnicodeDecodeError, ValueError,
                RecursionError):
            self.stats["malformed"] += 1
            return
        self.handle_record(conn, rec, now)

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
        if isinstance(rec, pv.Rx):
            self._rx(st, rec, now)
        elif isinstance(rec, pv.Sent):
            self._sent(st, rec, now)
        else:
            self.stats["ignored"] += 1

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
        self._lost_sends(st, now)
        if st.outages and st.outages[-1][1] is None:
            st.outages[-1][1] = now
        elif old is not None and old != conn:
            st.outages.append([now, now])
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
            st.outages.append([now, None])
            self._lost_sends(st, now)
            st.note(now, "relay disconnected", conn)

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
        if rec.ch != st.cfg.channel:
            st.stats["rx_other_channel"] += 1
            return
        if rec.p[0] == pv.PAGE_SESSION:
            if self._predecessor_terminal(st, rec.p):
                st.stats["terminal_before_open"] += 1
                return
            st.dv.on_page(rec.p, now)
        else:
            self._response(st, rec.p, now)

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
        else:
            req.failed[idx] = req.failed.get(idx, 0) + 1

    # ── issuing frames ───────────────────────────────────────────────────

    def _send(self, st: EntrantState, frame: bytes, req: Request, idx: int,
              now: int) -> bool:
        if st.conn is None:
            return False
        sid = st.next_id
        st.next_id = (st.next_id + 1) % U32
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
        if purpose in ("cert", "open", "fetch") or (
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

    # ── the timers ───────────────────────────────────────────────────────

    def poll(self, now: int) -> None:
        self._clock(now)
        for st in self.entrants.values():
            self._poll_entrant(st, now)

    def _poll_entrant(self, st: EntrantState, now: int) -> None:
        for r in st.sessions:
            r.vs.poll(now)
            self._session_progress(st, r, now)
        if st.conn is None:
            return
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
                            r.want_t = t_code

    # ── certificate and probe (12.3.13) ──────────────────────────────────

    def _maybe_probe(self, st: EntrantState, now: int) -> None:
        if not st.cert_wanted or st.no_provenance or st.left:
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
        if st.probes >= self.p.probe_count:
            st.no_provenance = True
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
        chain = self.trust.check_chain(obj, self.race.unix_s(now),
                                       serving=st.cfg.channel.channel_id())
        st.certs_seen.append((now, obj, chain))
        st.note(now, "certificate", (chain.accepted, chain.verdict))
        if st.obj_req is not None and st.obj_req.purpose == "cert":
            st.obj_req.done = True
            st.obj_req = None
        st.probes = 0
        if not chain.accepted:
            st.cert_wanted = False
            st.refused = "certificate rejected: " + ",".join(chain.reasons)
            return
        old = st.cert
        st.cert, st.cert_bytes, st.chain = cert, obj, chain
        st.cert_wanted = False
        if old is not None and old.public_key != cert.public_key:
            st.note(now, "device key changed", pv.key_fingerprint(
                cert.public_key).hex())
        # A kept certificate the opening statement did not verify under:
        # verify the statement again under the fetched one (12.2.6).
        for r in st.sessions:
            if r.vs.state == "opening" and r.opening_obj is not None:
                self._reverify_opening(st, r, now)

    def _reverify_opening(self, st, r: SessionRecord, now: int) -> None:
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
        if any(r.vs.state == "opening" and r.ended is None
               for r in st.sessions):
            return
        if len(self._live_sessions(st)) >= st.want_sessions:
            return
        if any(r.release_sent_at is None and r.close_sent_at is not None and
               r.vs.release_counter is None and r.ended is None and
               now - r.close_sent_at < 60 * US for r in st.sessions):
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
        t_code = self.p.default_t_code
        vs = ver.VerifierSession(cert=st.cert,
                                 serving=st.cfg.channel.channel_id(),
                                 verifier_d=d, context_hash=chash,
                                 requested_t=t_code, policy=self.p.verifier,
                                 budget=st.budget)
        st.dv.add(vs)
        r = SessionRecord(vs, len(st.sessions), nonce, preimage, chash,
                          t_code, now)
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
        r = next((x for x in st.sessions if x.vs.state == "opening" and
                  x.ended is None), None)
        if r is None:
            st.stats["opening_unwanted"] += 1
            return
        r.opening_obj = obj
        r.opening_arrival = now
        r.vs.on_opening_statement(obj, now)
        if r.vs.state == "active":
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
        fp = pv.key_fingerprint(st.cert.public_key)
        self.event.note(fp, self.race.race, st.cfg.id, now, now)
        # 12.1.4, 12.2.6: a standing vouch bit refuses the session in
        # competition mode; the server closes and releases it.
        rules = self.trust.policy.vouch_rules if self.trust.policy \
            else trust.DEFAULT_VOUCH_RULES
        standing = [b for b, rule in rules if rule == trust.VOUCH_REFUSE
                    and m.vouch & (1 << b)]
        if standing and self.trust.competition and \
                not self.p.accept_standing_vouch:
            r.refused = "standing vouch bit %s" % standing
            st.refused = r.refused
            r.close_wanted = now
            st.want_sessions = 0
        st.note(now, "opened", (r.vs.slot, r.vs.opening.t_code))

    def _statement_seen(self, st, r, now, m: pv.Manifest, subtype) -> None:
        e = m.settings.epoch
        st.statements_by_epoch.setdefault((m.boot_counter, e), []).append(
            (now, m, subtype))

    # ── statement fetches (12.2.3, 12.2.4) ───────────────────────────────

    def _maybe_fetch(self, st: EntrantState, now: int) -> None:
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
        key = (f.kind, f.toggle)
        done = st.completed.get(key)
        if done is not None and done.get(f.index) == f.data:
            st.stats["frame_of_completed_object"] += 1
            return                   # a late repeat of an object we hold
        p = st.partials.get(key)
        if p is not None and f.index in p.parts and \
                p.parts[f.index] != f.data:
            # Same kind and toggle, other bytes: a new object.
            p = None
        if p is None or p.lost:
            p = Partial(f.kind, f.toggle, first_seen=now)
            st.partials[key] = p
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
            return
        del st.partials[key]
        st.completed[key] = dict(p.parts)
        self._object(st, kind, subtype, obj, now)

    def _object(self, st, kind, subtype, obj, now) -> None:
        st.stats["objects"] += 1
        if kind == pv.KIND_CERT:
            self._on_cert(st, obj, now)
        elif kind == pv.KIND_STATEMENT and subtype == pv.STATEMENT_OPEN:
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
        wait = max(self.p.resend_gap_s * US, 2 * st.rt_us + 2 * US)
        for key, p in list(st.partials.items()):
            if p.lost:
                continue
            count = p.count(self._expect(st, p))
            missing = p.missing(count)
            if not missing:
                continue
            last = max(p.parts)
            behind = [i for i in missing if i < last]
            cap = self.p.close_resend_cap if p.kind == pv.KIND_CLOSE \
                else self.p.resend_cap
            quiet = now - p.last_seen
            # One early RESEND while the first pass runs (R45 queues the
            # named frames behind it, so the hold restarts after it); then
            # one each time the frames stop coming. Never while frames are
            # still arriving: each RESEND counts toward the device's cap.
            gap = self.p.resend_gap_s * US
            early = p.resends == 0 and behind and last - behind[0] >= 2
            due = early or (quiet >= gap and (behind or last == count - 1)) \
                or quiet >= self.p.resend_quiet_s * US
            if p.last_resend is not None and \
                    now - max(p.last_resend, p.last_seen) < wait:
                continue
            if p.resends >= cap:
                if now - (p.last_resend or p.last_seen) >= max(
                        self.p.object_timeout_s * US, wait):
                    self._object_lost(st, p, now, "RESEND cap")
                continue
            if not due:
                continue
            if quiet >= self.p.object_timeout_s * US + 2 * st.rt_us:
                self._object_lost(st, p, now, "no frame")
                continue
            mask = 0
            for i in missing:
                mask |= 1 << i
            slot, held = 0, 0
            if p.kind == pv.KIND_CLOSE:
                slot = self._close_slot(st, p)
            elif p.kind == pv.KIND_STATEMENT and any(
                    r.vs.state == "opening" and r.ended is None
                    for r in st.sessions):
                held = 1
                slot = self._open_slot_guess(st, p)
            req = self._request(st, pv.OP_RESEND, pv.Resend(
                p.kind, p.toggle, slot, mask, held).payload(), "resend", now)
            req.partial = key
            if self._send(st, req.frames[0], req, 0, now):
                p.resends += 1
                p.last_resend = now
                st.stats["resends"] += 1

    def _close_slot(self, st, p: Partial) -> int:
        if 14 in p.parts or 0 in p.parts:
            pass
        waiting = [r.vs.slot for r in st.sessions
                   if r.vs.close_counter is not None and r.vs.close is None
                   and r.vs.slot is not None]
        if p.held_slot is not None:
            return p.held_slot
        return waiting[0] if waiting else 0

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
                                          "lost (%s)" % why, retry_s=2)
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
        op, tid = s.request_op_byte >> 4, s.request_op_byte & 0x0F
        st.stats["status_%d" % s.status] += 1
        req = st.requests_by_tid.get(tid)
        if req is None or req.op != op:
            return
        wait = s.detail if s.status == pv.STATUS_RATE_LIMITED else None
        if op == pv.OP_OPEN_SESSION and req.purpose == "open":
            for r in st.sessions:
                if r.open_req is req and r.vs.state == "opening":
                    self._abandon_opening(
                        st, r, now, "status %d detail %d" % (s.status,
                                                             s.detail),
                        retry_s=None if wait is None else max(wait, 2))
        elif op == pv.OP_GET_STATEMENT and req.purpose == "fetch":
            f = req.session.fetch_inflight
            if f is not None and f["nonce"] == req.nonce:
                req.session.fetch_failed(req.nonce, now)
            if st.obj_req is req:
                st.obj_req = None
            st.fetch_after = now + (wait if wait is not None else 3) * US
        elif op == pv.OP_GET_CERT and req.purpose == "cert":
            if st.obj_req is req:
                st.obj_req = None
            st.probe_at = now + ((wait or 3) * US) - \
                int(self.p.probe_gap_s * US)
        elif op == pv.OP_RESEND:
            key = getattr(req, "partial", None)
            p = st.partials.get(key)
            if p is None:
                return
            if s.status == pv.STATUS_NOT_SUPPORTED and \
                    s.detail == pv.DETAIL_NOT_HELD:
                if p.kind == pv.KIND_STATEMENT and p.held_slot is not None \
                        and 14 not in p.parts and not \
                        getattr(p, "other_tried", False):
                    p.held_slot ^= 1             # try the other slot once
                    p.other_tried = True
                    p.last_resend = None
                    return
                self._object_lost(st, p, now, "not held")
            elif s.status == pv.STATUS_RATE_LIMITED and s.detail == 255:
                self._object_lost(st, p, now, "RESEND cap")

    # ── sessions: keepalives, set T, close, release ──────────────────────

    def _session_progress(self, st, r: SessionRecord, now: int) -> None:
        vs = r.vs
        if vs.confirmed > r.__dict__.get("confirmed_seen", 0):
            # The device accepted that counter no later than now: its idle
            # timer (12.1.10) restarted by then.
            r.confirmed_seen = vs.confirmed
            r.last_confirm = now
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

    def _drive_session(self, st: EntrantState, r: SessionRecord, now: int):
        vs = r.vs
        if vs.state == "opening":
            if now - r.created > (self.p.object_timeout_s + 120) * US + \
                    4 * st.rt_us and not any(
                        p.kind == pv.KIND_STATEMENT and not p.lost
                        for p in st.partials.values()):
                self._abandon_opening(st, r, now, "no opening statement")
            return
        if r.close_wanted is not None:
            self._drive_close(st, r, now)
            return
        if vs.state != "active":
            return
        # 12.2.6: a session whose device has passed its idle timeout with
        # no terminal notice is ended; the entrant reopens.
        if r.last_confirm is not None and now - r.last_confirm > \
                (self.p.idle_s + self.p.idle_margin_s) * US + st.rt_us:
            vs.end("idle timeout passed with no echo", now)
            r.ended = "lost: idle timeout"
            st.note(now, "session lost", r.index)
            return
        w = vs.wants()
        if r.ka_wait is not None:
            counter, at, n = r.ka_wait
            if vs.confirmed >= counter:
                r.ka_wait = None
            elif now - at > max(self.p.echo_retry_s * US,
                                2 * st.rt_us + 2 * US):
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
        if r.want_t is None:
            return
        if vs.pending_t is not None:
            p = vs.pending_frame()
            if p is not None and p.kind == "set_t" and r.set_t_at is not None \
                    and now - r.set_t_at > max(self.p.echo_retry_s * US,
                                               2 * st.rt_us + 2 * US):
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
                p = vs.pending_frame()
                if p is not None and (r.close_repeat_at is None or now -
                                      r.close_repeat_at > 3 * US):
                    self._ctl(st, r, vs.repeat(p.counter, now), "ctl", now)
                    r.close_repeat_at = now
            return
        closed = vs.close is not None or vs.close_signed
        if closed:
            echo = vs.close_counter in vs.echo_time
            if not (echo and vs.final is not None) and \
                    now - r.close_repeat_at > max(self.p.close_retry_s * US,
                                                  2 * st.rt_us + 2 * US) and \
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
                                              2 * st.rt_us + 2 * US):
            self._ctl(st, r, vs.repeat(vs.close_counter, now), "ctl", now)
            r.close_repeat_at = now

    def _on_close(self, st: EntrantState, obj: bytes, now: int) -> None:
        try:
            slot = pv.CloseStatement.decode(obj).tail.slot
        except pv.MalformedError:
            st.stats["close_malformed"] += 1
            return
        for r in st.sessions:
            vs = r.vs
            if vs.slot == slot and vs.close_counter is not None and \
                    vs.close is None and not vs.close_signed and \
                    vs.release_counter is None:
                vs.on_close_object(obj, now)
                if vs.close is not None or vs.close_signed:
                    r.close_obj = obj
                    r.close_verified_at = now
                    m = vs.close.statement.manifest if vs.close else None
                    if m is not None:
                        self._statement_seen(st, r, now, m,
                                             pv.STATEMENT_CLOSE)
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
            rec = pv.parse_record(line)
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
        # The scorer stamps on the race server's clock (12.4.3); the offset
        # it states was checked against this input's at the header.
        t0 = rec.t0 * MS
        fs.samples.append((t0, t0 + rec.dt * MS, rec.w, rec.fresh, rec.ch))
        fs.stats["samples"] += 1

    def close_feed(self, input_name: str) -> None:
        """The feed input ended: time it never scored is unscored."""
        self.entrants[self.by_feed[input_name]].feed.closed = True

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

    def place(self, which="mid"):
        """Server time of this point: earliest, latest or midpoint."""
        if self.lo is None or self.hi is None:
            return None
        base = self.d * US_PER_C64
        if which == "lo":
            return base + self.lo
        if which == "hi":
            return base + self.hi
        return base + (self.lo + self.hi) // 2


def _ceil_div(a, b):
    return -(-a // b)


def _sample(js: list, cap: int) -> list:
    if len(js) <= cap:
        return js
    step = (len(js) - 1) / (cap - 1)
    return sorted({js[round(i * step)] for i in range(cap)})


class _Judge:
    """One entrant's receipt, built fresh on every call: a pure function of
    what the server holds."""

    def __init__(self, server: "RaceServer", st: EntrantState, now: int):
        self.s = server
        self.p = server.p
        self.st = st
        self.now = now
        fs = st.feed
        self.trace = ScoredTrace(fs.samples, fs.closed) \
            if fs.header is not None and fs.refused is None else None

    # ── points ───────────────────────────────────────────────────────────

    def session_points(self, r: SessionRecord) -> list:
        vs = r.vs
        if vs.opening is None:
            return []
        om = vs.opening.manifest
        raw = [("open", om.tick * C64_PER_TICK, om.accumulator,
                om.settings.epoch, r.opened_at, vs.opening.t_code)]
        for cp in vs.checkpoints:
            raw.append(("cp", cp.tick * C64_PER_TICK, cp.accumulator,
                        cp.epoch, cp.arrival, cp.t_code))
        for arrival, stmt in r.statements:
            m = stmt.manifest
            raw.append(("stmt", m.tick * C64_PER_TICK, m.accumulator,
                        m.settings.epoch, arrival, None))
        if vs.final is not None:
            f = vs.final
            raw.append(("final", f["device_time"], f["accumulator"],
                        f["epoch"], f["arrival"], None))
        elif vs.close is not None:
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
                             vs.mapping.hi(arrival)))
        return out

    def chains(self) -> list:
        """Covered runs per boot (12.2.6). (S2) Coverage starts at the
        first verified checkpoint of the boot's first session; a later
        session of the same boot joins through its opening statement (one
        merged interval: total verified, placement "resolution not met").
        (S3) A denied session, or one whose clock is out of policy,
        contributes nothing verified. A reboot starts a new chain."""
        by_boot = collections.OrderedDict()
        for r in sorted(self.st.sessions, key=lambda x: x.created):
            vs = r.vs
            if vs.opening is None or vs.verdict() in (ver.VERDICT_DENIED,
                                                      ver.VERDICT_CLOCK):
                continue
            pts = self.session_points(r)
            chain = by_boot.setdefault(vs.opening.manifest.boot_counter, [])
            if not chain:
                cps = [i for i, q in enumerate(pts) if q.kind == "cp"]
                if not cps:
                    continue
                pts = pts[cps[0]:]
            else:
                last = chain[-1]
                pts = [q for q in pts if q.d > last.d]
                if not pts:
                    continue
                un = last.acc
                for q in pts:
                    q.acc = un + ((q.acc - un) % U32)
                    un = q.acc
                pts[0].kind = "bridge"
            chain.extend(pts)
        return [c for c in by_boot.values() if c]

    # ── race span, settings, boundaries ──────────────────────────────────

    def race_span(self):
        return self.s.race.gun_us, self.st.finished or self.s.race.end_us

    def settings_view(self, chain: list) -> dict:
        """12.2.4, 12.2.7: per epoch, reported by a statement or not; the
        excluded spans (unreported epochs, recoverable vouch bits) in
        device time, from the last point verified under the clean epoch
        before to the first affected tick a positive statement reports
        after; the fields out of policy at any reported epoch."""
        boot = chain[0].boot
        epochs = sorted({q.epoch for q in chain})
        rep = {}
        for (b, e), rows in self.st.statements_by_epoch.items():
            if b == boot:
                rep[e] = rows[-1][1]
        status, fields_out = {}, []
        for e in range(epochs[0], epochs[-1] + 1):
            m = rep.get(e % 65536)
            if m is None:
                status[e] = "unknown"
                continue
            for f in self.p.settings.check(m):
                fields_out.append({"epoch": e, "field": f[0], "value": f[1],
                                   "permitted": f[2]})
            status[e] = "clean" if m.vouch == 0 else "not vouched"
        spans = []
        e = epochs[0]
        while e <= epochs[-1]:
            if status[e] == "clean":
                e += 1
                continue
            e1 = e
            while e <= epochs[-1] and status[e] != "clean":
                e += 1
            before = [q.d for q in chain if q.epoch < e1]
            start = max(before) if before else chain[0].d
            if e <= epochs[-1]:
                end = rep[e].settings.first_affected_tick * C64_PER_TICK
            else:
                end = chain[-1].d
            kinds = {status[x] for x in range(e1, e)}
            spans.append({"from_d": start, "to_d": max(start, end),
                          "epochs": [e1, e - 1],
                          "verdict": V_SETTINGS if "unknown" in kinds
                          else V_NOT_VOUCHED})
        return {"status": status, "spans": spans, "fields": fields_out}

    def boundary_gaps(self, chain: list) -> dict:
        """12.2.7 boundary intervals: race-side energy in the interval that
        holds a line is a range whose width (the gap) is the time on the
        far side of the line, at its latest allowed placement, times the
        boundary ceiling, never more than the interval's own energy. Keyed
        by the interval's end index."""
        out = {}
        a, _b = self.race_span()
        lines = [] if a is None else [("start", a)]
        lines += [("line", t) for t in self.s.race.lines]
        if self.st.finished is not None:
            lines.append(("finish", self.st.finished))
        for name, t in lines:
            for k in range(1, len(chain)):
                pa, pb = chain[k - 1], chain[k]
                ma, mb = pa.place(), pb.place()
                if ma is None or mb is None or not ma <= t < mb:
                    continue
                e = pb.acc - pa.acc
                side = max(0, t - pa.place("lo")) if name == "start" \
                    else max(0, pb.place("hi") - t)
                gap = min(e, self.p.boundary_ceiling_w * side / US)
                if k not in out or out[k]["gap_j"] < gap:
                    out[k] = {"line": name, "at": t, "gap_j": round(gap, 1),
                              "side_s": side / US, "energy_j": e}
        return out

    # ── windows and the one alignment (12.2.7) ───────────────────────────

    def window_lengths(self, t_s: float) -> list:
        out, L = [], t_s
        while L <= self.p.window_doubling_max_s:
            out.append(L)
            L *= 2
        out += [x for x in self.p.window_extra_s if x > t_s and x not in out]
        return out

    def judge_windows(self, chain, gaps, settings, revoked_after) -> dict:
        """Sliding windows bounded by verified points and ONE alignment per
        chain: the feasible offsets, widened by the drift bound from point
        to point and intersected with the mapping interval there, lose
        every offset at which a window ending there fails; an empty set is
        the mismatch, reported at the window that emptied it."""
        p, trace = self.p, self.trace
        res = {"windows": [], "mismatch_at": [], "detectable": {},
               "eligibility": []}
        if trace is None or len(chain) < 2:
            return res
        a, b = self.race_span()
        lo_i, hi_i = 0, len(chain) - 1
        if a is not None:
            before = [i for i, q in enumerate(chain)
                      if q.place() is not None and q.place() <= a]
            lo_i = before[-1] if before else 0
        if b is not None:
            after = [i for i, q in enumerate(chain)
                     if q.place() is not None and q.place() >= b]
            hi_i = after[0] if after else len(chain) - 1
        pts = chain[lo_i:hi_i + 1]
        if len(pts) < 2:
            return res
        gaps = {k - lo_i: g for k, g in gaps.items() if lo_i < k <= hi_i}
        g_event = max(p.g_sched_us(self.scored_type(),
                                   self.st.feed.header.method),
                      p.g_rev_us(self.session_source()))
        excl = [(sp["from_d"], sp["to_d"], sp["verdict"])
                for sp in settings["spans"]]
        power = []
        for k in range(1, len(pts)):
            dt = (pts[k].d - pts[k - 1].d) / 64.0
            power.append((pts[k].acc - pts[k - 1].acc) / dt if dt > 0
                         else 0.0)
        thr = p.eligibility_threshold_s
        feasible, prev_arr = None, None
        for k in range(1, len(pts)):
            q = pts[k]
            if q.lo is None or q.hi is None:
                continue
            J = list(range(_ceil_div(q.lo, US_PER_C64),
                           q.hi // US_PER_C64 + 1))
            if not J:
                continue
            if feasible is None:
                feasible = J
            else:
                w = _ceil_div(p.verifier.drift_ppm *
                              max(0, q.arrival - prev_arr), US * US_PER_C64)
                lo_j, hi_j = J[0], J[-1]
                wide = set()
                for j in feasible:
                    wide.update(range(max(lo_j, j - w), min(hi_j, j + w) + 1))
                feasible = sorted(wide) or J
            prev_arr = q.arrival
            offs = _sample(feasible, p.max_offsets)
            t_code = next((x.t_code for x in reversed(pts[:k + 1])
                           if x.t_code is not None), p.default_t_code)
            t_s = pv.T_CODE_SECONDS[t_code]
            starts = []
            for L in self.window_lengths(t_s):
                cand = [i for i in range(k) if (q.d - pts[i].d) / 64.0 >= L]
                if cand:
                    starts.append((L, cand[-1]))
            if k == len(pts) - 1:
                starts.append(("ride", 0))
            seen, alive = set(), set(offs)
            for L, i in starts:
                if i in seen:
                    continue
                seen.add(i)
                win = self.window(pts, i, k, offs, power, gaps, g_event,
                                  excl, revoked_after)
                win["length"] = L
                passing = win.pop("_pass")
                if win["verdict"] != V_PENDING and alive:
                    alive &= passing
                    if not alive:
                        if win["verdict"] in (V_VERIFIED, V_LATE,
                                              V_UNVERIFIED_SOURCE,
                                              V_RESOLUTION, V_UNDER):
                            win["verdict"] = V_MISMATCH
                        win["emptied"] = True
                        res["mismatch_at"].append([pts[i].d, q.d])
                long_ = L == "ride" or L >= thr
                win["consequence"] = self.consequence(win, long_)
                if long_ and win["verdict"] not in (V_PENDING,):
                    sus = self.sustained(pts, i, k, offs, win, t_s)
                    win["sustained"] = sus
                    if sus["ineligible"]:
                        res["eligibility"].append(
                            "sustained excess over a %s window ending at "
                            "device time %d" % (L, q.d))
                det = win["allowance_j"] + win["absorb_j"] + win["gap_j"]
                res["detectable"][str(L)] = max(
                    res["detectable"].get(str(L), 0), round(det, 1))
                res["windows"].append(win)
            # (S6) After the mismatch the alignment is judged afresh from
            # the mapping interval here, so later windows are still judged.
            feasible = sorted(alive) if alive else J
        return res

    def window(self, pts, i, k, offs, power, gaps, g_event, excl,
               revoked_after) -> dict:
        p, trace = self.p, self.trace
        pa, pb = pts[i], pts[k]
        ev = pb.acc - pa.acc
        p_event = min(p.event_power_cap_w, max(power[i:k]))
        gap = sum(gaps[x]["gap_j"] for x in gaps if i < x <= k)
        allowance = g_event / US * p_event + p.tolerance_fraction * ev
        scored, passing = {}, set()
        unscored_us, pending = 0, False
        for o in offs:
            j = o * US_PER_C64
            a0, b0 = pa.d * US_PER_C64 + j, pb.d * US_PER_C64 + j
            sc = trace.energy(a0, b0)
            scored[o] = sc
            un, pend = trace.unscored(a0, b0)
            unscored_us = max(unscored_us, un)
            pending = pending or pend
            if sc - ev <= allowance + gap:
                passing.add(o)
        smin, smax = min(scored.values()), max(scored.values())
        best = min(scored, key=lambda o: scored[o])
        excess = scored[best] - ev
        j = best * US_PER_C64
        held_s, held_j = trace.held(pa.d * US_PER_C64 + j,
                                    pb.d * US_PER_C64 + j)
        fresh_j = scored[best] - held_j
        win = {"from_d": pa.d, "to_d": pb.d, "seconds": (pb.d - pa.d) / 64,
               "verified_j": ev,
               "scored_j": [round(smin, 1), round(smax, 1)],
               "allowance_j": round(allowance, 1),
               "absorb_j": round(smax - smin, 1), "gap_j": round(gap, 1),
               "excess_j": round(excess, 1), "p_event_w": round(p_event, 1),
               "held": {"seconds": round(held_s, 3),
                        "joules": round(held_j, 1),
                        "range_j": [round(max(0.0, excess - fresh_j), 1),
                                    round(min(max(excess, 0.0), held_j), 1)]},
               "_pass": passing}
        lo_t, hi_t = pa.place("lo"), pb.place("hi")
        win["source"] = self.source_check(trace.channels(lo_t, hi_t))
        if pending and unscored_us == 0:
            win["verdict"] = V_PENDING
            return win
        if unscored_us > 0:
            win["verdict"] = V_UNSCORED
            win["unscored_s"] = unscored_us / US
            return win
        if revoked_after is not None and pb.place() >= revoked_after:
            win["verdict"] = V_REVOKED
            return win
        for f, t, v in excl:
            if f < pb.d and pa.d < t:
                win["verdict"] = v
                return win
        late = self.late(pb)
        if not passing:
            over = excess - allowance - gap
            win["verdict"] = V_HELD if held_j >= over else V_MISMATCH
            win["over_allowance_j"] = round(over, 1)
            if late:
                win["late"] = True
            return win
        if all(ev - sc > allowance for sc in scored.values()):
            win["verdict"] = V_UNDER
            return win
        reasons = []
        for x in range(i, k):
            if (pts[x + 1].d - pts[x].d) / 64 > p.max_gap_s:
                reasons.append("gap")
            if pts[x + 1].kind == "bridge":
                reasons.append("placement")
        if allowance + (smax - smin) + gap > p.detect_fraction * ev:
            # The allowance, what the offset can absorb and any boundary gap
            # together exceed the inflation policy must detect (12.2.7).
            reasons.append("boundary" if gap > 0 and
                           allowance + (smax - smin) <=
                           p.detect_fraction * ev else "timing")
        if reasons:
            win["verdict"] = V_RESOLUTION
            win["cause"] = sorted(set(reasons))
            return win
        if win["source"] == V_UNVERIFIED_SOURCE:
            win["verdict"] = V_UNVERIFIED_SOURCE
            return win
        win["verdict"] = V_LATE if late else V_VERIFIED
        return win

    def consequence(self, win, long_) -> str:
        v = win["verdict"]
        if v in (V_MISMATCH, V_HELD):
            return "judged on sustained excess" if long_ else V_EFFORT
        if v == V_UNSCORED:
            return "ineligible"
        return "none"

    def sustained(self, pts, i, k, offs, win, t_s) -> dict:
        """12.2.7 eligibility over a window at or above the threshold: its
        excess less the set-aside amount (the largest excess in any stretch
        no longer than 2 x the granted T, at most 2 s x P_event), against
        its allowance, at every feasible offset."""
        p = self.p
        ev = pts[k].acc - pts[i].acc
        allowance = win["allowance_j"] + win["gap_j"]
        cap = p.set_aside_cap_s * win["p_event_w"]
        span = int(p.set_aside_t * t_s * 64)
        best = None
        for o in offs:
            j = o * US_PER_C64
            excess = self.trace.energy(pts[i].d * US_PER_C64 + j,
                                       pts[k].d * US_PER_C64 + j) - ev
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

    def coverage(self, chains) -> dict:
        """12.2.6: race time with no verified session is "not covered"; at
        the eligibility threshold the ride is "not verified: coverage
        insufficient", which is not a finding against the rider."""
        a, b = self.race_span()
        spans = []
        for c in chains:
            x, y = c[0].place(), c[-1].place()
            if x is not None and y is not None and y > x:
                spans.append([x, y])
        if a is None:
            return {"race_s": None, "spans": spans}
        end = b if b is not None else self.now
        cov, cur = 0, a
        for x, y in sorted(spans):
            x, y = max(x, cur), min(y, end)
            if y > x:
                cov += y - x
                cur = y
        race_us = max(0, end - a)
        nc = max(0, race_us - cov)
        return {"race_s": race_us / US, "covered_s": cov / US,
                "not_covered_s": nc / US, "spans": spans,
                "insufficient": nc >= self.p.eligibility_threshold_s * US}

    def power_curve(self, chains, settings_by_chain) -> dict:
        """12.2.8: lower and upper bounds per duration from verified energy
        alone, over runs that cross no long gap, settings span, bridge or
        session boundary."""
        out, excluded, runs = {}, False, []
        for c, sv in zip(chains, settings_by_chain):
            cur = [c[0]]
            for q in c[1:]:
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
                for x in range(len(run) - 1):
                    if (run[x + 1].d - run[x].d) / 64 > D:
                        continue
                    for y in range(x + 1, len(run)):
                        L = (run[y].d - run[x].d) / 64
                        e = run[y].acc - run[x].acc
                        if L <= D:
                            lo = max(lo or 0.0, e / D)
                        step = (run[y].d - run[y - 1].d) / 64
                        if D <= L <= D + 2 * step:
                            hi = max(hi or 0.0, e / D)
                        if L > D + 2 * step:
                            break
            if lo is not None or hi is not None:
                out[str(D)] = [None if lo is None else round(lo, 1),
                               None if hi is None else round(hi, 1)]
        return {"curve": out, "span_excluded": excluded,
                "label": "verified energy per T-second device interval; a "
                         "property of the authenticated device trace"}

    def calibration(self) -> dict:
        """12.2.4, 12.2.6 missing close: the close gives the exact dev_norm
        range; without it the checkpoints bound dev_norm to each epoch's
        signed reference plus or minus the threshold, and a policy limit
        inside that band leaves calibration unknown for the session."""
        rng = self.p.settings.dev_norm_range
        out = []
        for r in self.st.sessions:
            vs = r.vs
            if vs.opening is None:
                continue
            if vs.close is not None:
                t = vs.close.statement.tail
                if rng is None:
                    v = "eligible"
                elif t.dev_norm_low == pv.DEV_NORM_UNAVAILABLE:
                    v = "unknown"
                else:
                    v = "eligible" if rng[0] <= t.dev_norm_low and \
                        t.dev_norm_high <= rng[1] else "ineligible"
                out.append({"session": r.index, "close": True,
                            "range": [t.dev_norm_low, t.dev_norm_high],
                            "negative_occurred": bool(vs.close.negative),
                            "eligibility": v})
                continue
            v = "eligible"
            if rng is not None:
                for m in [vs.opening.manifest] + [x.manifest for _, x in
                                                  r.statements]:
                    s = m.settings
                    if s.dev_norm == pv.DEV_NORM_UNAVAILABLE:
                        v = "unknown"
                        continue
                    band = (s.epoch_ref_dev_norm - s.dev_norm_threshold,
                            s.epoch_ref_dev_norm + s.dev_norm_threshold)
                    if band[1] < rng[0] or band[0] > rng[1]:
                        v = "ineligible"
                        break
                    if band[0] < rng[0] or band[1] > rng[1]:
                        v = "unknown"
            out.append({"session": r.index, "close": False,
                        "eligibility": v})
        return {"sessions": out}

    # ── the receipt ──────────────────────────────────────────────────────

    def receipt(self) -> dict:
        s, st, p = self.s, self.st, self.p
        chains = self.chains()
        settings = [self.settings_view(c) for c in chains]
        revoked_after = self.revoked_after()
        windows, mism, det, elig_energy, intervals = [], [], {}, [], []
        for c, sv in zip(chains, settings):
            gaps = self.boundary_gaps(c)
            res = self.judge_windows(c, gaps, sv, revoked_after)
            windows += res["windows"]
            mism += res["mismatch_at"]
            for k2, v in res["detectable"].items():
                det[k2] = max(det.get(k2, 0), v)
            elig_energy += res["eligibility"]
            for k in range(1, len(c)):
                iv = {"from_d": c[k - 1].d, "to_d": c[k].d,
                      "energy_j": c[k].acc - c[k - 1].acc,
                      "t0_us": c[k - 1].place(), "t1_us": c[k].place(),
                      "session": c[k].session, "verdict": V_VERIFIED}
                if c[k].kind == "bridge":
                    iv["verdict"] = V_RESOLUTION
                    iv["cause"] = "placement (a session reopened in the " \
                        "same boot)"
                elif (c[k].d - c[k - 1].d) / 64 > p.max_gap_s:
                    iv["verdict"] = V_RESOLUTION
                    iv["cause"] = "gap"
                for sp in sv["spans"]:
                    if sp["from_d"] < c[k].d and c[k - 1].d < sp["to_d"]:
                        iv["verdict"] = sp["verdict"]
                if k in gaps:
                    iv["boundary"] = gaps[k]
                intervals.append(iv)
        cov = self.coverage(chains)
        a, b = self.race_span()
        excluded_s = sum(self._clip(c, sp, a, b)
                         for c, sv in zip(chains, settings)
                         for sp in sv["spans"])
        fields_out = [f for sv in settings for f in sv["fields"]]
        chain_reasons = self.chain_reasons(revoked_after)
        settings_reasons = []
        if fields_out:
            settings_reasons.append("energy agrees, settings ineligible")
        if excluded_s >= p.eligibility_threshold_s:
            settings_reasons.append("settings ineligible: excluded time")
        if st.refused:
            settings_reasons.append("refused: %s" % st.refused)
        ready = self.ready()
        start_reasons = []
        if p.require_verified_start and not ready.get("before_gun"):
            start_reasons.append("verified start required")
        feed = st.feed
        energy_reasons = list(dict.fromkeys(elig_energy))
        if self.trace is None:
            energy_reasons.append("no accepted scored feed" + (
                ": " + feed.refused if feed.refused else ""))
        unscored = sum(1 for w in windows if w["verdict"] == V_UNSCORED)
        flags = self.flags()
        eligible = not (chain_reasons or settings_reasons or energy_reasons
                        or unscored or start_reasons or flags["one_key"]
                        or cov.get("insufficient") or not chains)
        return {
            "receipt": RECEIPT_SCHEMA, "race": s.race.race,
            "entrant": st.cfg.id, "mode": s.trust.mode,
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
                       "scored_power_verified": eligible},
            "challenge": [{"session": r.index,
                           "preimage": r.preimage.decode("utf-8"),
                           "context_hash": r.context_hash.hex(),
                           "channel": st.cfg.power_channel.to_obj()}
                          for r in st.sessions],
            "trust": None if st.chain is None else st.chain.to_obj(),
            "sessions": [self.session_summary(r) for r in st.sessions],
            "ready": ready,
            "coverage": cov,
            "energy_coverage": self.energy_coverage(),
            "calibration": self.calibration(),
            "settings": {"spans": [sp for sv in settings
                                   for sp in sv["spans"]],
                         "excluded_s": round(excluded_s, 3),
                         "fields": fields_out},
            "intervals": intervals,
            "windows": windows,
            "mismatch_at": mism,
            "detectable_j": det,
            "power_curve": self.power_curve(chains, settings),
            "finish": self.finish_view(chains),
            "reboots": list(st.reboots),
            "outages": [list(x) for x in st.outages],
            "flags": flags,
            "eligibility": {"eligible": eligible, "chain": chain_reasons,
                            "settings": settings_reasons,
                            "energy": energy_reasons, "unscored": unscored,
                            "coverage": None if cov.get("race_s") is None
                            else "not verified: coverage insufficient"
                            if cov["insufficient"] else "sufficient",
                            "start": start_reasons,
                            "one_key": flags["one_key"]},
            "counts": dict(st.stats),
            "feed_counts": dict(feed.stats),
            "evidence": self.evidence(),
        }

    def _clip(self, c, sp, a, b) -> float:
        q = c[0]
        if q.lo is None:
            return (sp["to_d"] - sp["from_d"]) / 64
        o = (q.lo + q.hi) // 2
        t0 = sp["from_d"] * US_PER_C64 + o
        t1 = sp["to_d"] * US_PER_C64 + o
        if a is not None:
            t0 = max(t0, a)
        if b is not None:
            t1 = min(t1, b)
        return max(0, t1 - t0) / US

    def revoked_after(self):
        """12.2.9: revocations and root validity are judged on race time,
        per interval. The server time from which the chain is rejected, or
        None: it is checked at the gun and at every revocation entry's
        effective time inside the race."""
        st = self.st
        a, b = self.race_span()
        if st.cert_bytes is None or a is None:
            return None
        b = b if b is not None else self.now
        race = self.s.race
        times = [a]
        for _k, eff, _i, _ap in self.s.trust.revocations.entries_for(
                st.cert.manufacturer_id):
            t = (eff - race.unix_at_zero) * US
            if a < t <= b:
                times.append(t)
        for t in sorted(times):
            ch = self.s.trust.check_chain(st.cert_bytes, race.unix_s(t),
                                          serving=st.cfg.channel.channel_id())
            if not ch.accepted:
                return t
        return None

    def chain_reasons(self, revoked_after) -> list:
        """The trust layer's eligibility (12.2.9) for the chain and the
        opening statement. A recoverable vouch bit costs its span, not the
        ride (12.2.7), so the trust layer's "exclude" reason is not one."""
        st = self.st
        if st.chain is None:
            return ["no accepted certificate"]
        r = next((x for x in st.sessions if x.vs.opening is not None), None)
        stmt = None
        if r is not None and r.opening_obj is not None:
            stmt = trust.check_statement(
                st.cert, st.cfg.channel.channel_id(), pv.STATEMENT_OPEN,
                r.opening_obj, verifier_pub_xy=r.vs.verifier_xy,
                context_hash=r.vs.context_hash)
        out = [x for x in self.s.trust.eligibility(st.chain, stmt)
               if not x.endswith("-" + trust.VOUCH_EXCLUDE) and
               not (self.p.accept_standing_vouch and
                    x.endswith("-" + trust.VOUCH_REFUSE))]
        if revoked_after is not None:
            out.append(V_REVOKED)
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
        page, or a checkpoint if the close never arrives (12.2.7)."""
        t = self.st.finished
        if t is None:
            return {"crossing": None}
        sent = {r.index: r.close_sent_at for r in self.st.sessions}
        # The close latches at its acceptance, after the server sent it,
        # so its final page (or the close itself) is a latch after the line
        # whenever the close was sent at or after the crossing; any other
        # point must lie after the line at its earliest placement.
        after = [q for c in chains for q in c
                 if (q.kind in ("final", "close") and
                     sent.get(q.session) is not None and
                     sent[q.session] >= t) or
                 (q.place("lo") is not None and q.place("lo") >= t)]
        finishes = [r.vs.finish() for r in self.st.sessions
                    if r.vs.close is not None]
        if after:
            # With the final page unverified, the signed close itself bounds
            # the finish (its device time and accumulator at acceptance):
            # the loss costs resolution, never the total.
            return {"crossing": t, "bounded_by": after[0].kind,
                    "finish": finishes[-1] if finishes else None}
        t_s = pv.T_CODE_SECONDS[self.p.default_t_code]
        tc = [q.t_code for c in chains for q in c if q.t_code is not None]
        if tc:
            t_s = pv.T_CODE_SECONDS[tc[-1]]
        return {"crossing": t, "bounded_by": None, "unverified_s": t_s,
                "max_hidden_j": self.p.boundary_ceiling_w * t_s}

    def flags(self) -> dict:
        """12.2.9 one device key, one entrant; the reboot flag (12.2.6)."""
        st = self.st
        out = {"one_key": [], "reboot": bool(st.reboots)}
        keys = set()
        for _at, cert, _ch in st.certs_seen:
            keys.add(pv.Certificate.decode(cert).public_key)
        if st.cert is not None:
            keys.add(st.cert.public_key)
        for r in st.sessions:
            if r.vs.opening is None or st.cert is None:
                continue
            last = max([r.opened_at] + [c.arrival for c in r.vs.checkpoints]
                       + [r.close_verified_at or 0, self.now
                          if r.live else 0])
            self.s.event.note(pv.key_fingerprint(st.cert.public_key),
                              self.s.race.race, st.cfg.id, r.opened_at, last)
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
                else V_NO_CLOSURE,
                "opened_at": r.opened_at, "ready_at": r.ready_at,
                "checkpoints": len(vs.checkpoints), "f_used": vs.f_used,
                "r_used": vs.budget.used,
                "close_verified_at": r.close_verified_at,
                "finish": vs.finish(),
                "release_sent_at": r.release_sent_at,
                "refused": r.refused,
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
                "sessions": [{"opening": None if r.opening_obj is None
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


def _receipt(self, eid: str, now: int | None = None) -> dict:
    """The receipt for one entrant (12.2.8): a pure function of what the
    server holds."""
    return _Judge(self, self.entrants[eid],
                  self.now if now is None else now).receipt()


RaceServer.receipt = _receipt
