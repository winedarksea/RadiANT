#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Provenance verifier session rules (docs/radiant-provenance-spec.md 12.1.9 to
12.1.11, 12.2.1 to 12.2.5; package 4b-verifier).

    python -m unittest tools.test_ant_provenance_verifier   (from the repo root)
    python tools/gen_provenance_set2.py [--check]          vector set 2

The reference VERIFIER side of a provenance session, written from section 12
apart from the device model (it never imports tools/ant_provenance_model.py,
the device stand-in or any key-publishing module; a test keeps it so):

  * 12.2.1  the pinned candidate generator for checkpoints (T outermost,
            then the tick, the epoch and the accumulator; at most
            C = 2 x 2 x 2 = 8 evaluations per page) and the resolution of
            every notice: state, T change, start, terminal, time echo and
            final page;
  * 12.2.2  the failure budgets: `F` per session and the race-wide `R` per
            entrant (EntrantBudget), each page charged at most once, the
            pages that cost nothing;
  * 12.2.3  re-anchoring (two wholly failed pages in a row, the index span,
            two accumulator wraps), buffering from the open and from every
            re-anchor, replay in arrival order with the start notice first,
            "a wide mapping is not a reason to re-anchor" (tighten with a
            keepalive, else "resolution not met");
  * 12.2.4  statement fetches, coalesced (one in flight, one queued), for a
            state notice and for an epoch seen without its notice;
  * 12.2.5  the time mapping as an interval (TimeMapping): the opening and
            re-anchor brackets, echoes, checkpoints and final pages as
            observations, the drift bound, "clock out of policy" when empty;
  * 12.1.10 the server's counter rules: at most six ahead of the last
            confirmed counter, one set T at a time and none before the first
            checkpoint verifies, the three events that clear "unconfirmed",
            the close and its release;
  * 12.1.11 the signed close checked against the opening statement, the
            verified echo and the final page.

The verifier core is PASSIVE (VerifierSession): it is told what the server
sent and when (`open_sent`, `control`, `fetch_sent`) and what arrived and
when (`on_opening_statement`, `on_page`, `on_statement`, `on_close_object`),
and it says what it wants next (`wants`). Deciding when to send (keepalive
cadence, retries, the close at the line) is the server's (package
4c-server); the test rig in tools/ant_provenance_rig.py has a minimal
driver.

Server time is an integer count of MICROSECONDS on the server's monotonic
clock. Device time is C64 (1/64 s) and ticks are 2 s, as in 12.1.8.

PROVISIONAL VALUES (ADR 0026, section 12.5) live only in VerifierPolicy: F,
R, the reconstruction bound, the drift bound and the buffer size. A vector
in set 2 carries the VerifierPolicy it ran with.

Where section 12 left a choice this module takes the reading that fails
closed (a cheat can be denied verification, never given it) and marks it
"(V<n>)". V1 to V12 are ratified (rulings round 4) and written into section
12; V13 extends R75. Rulings R74 to R82 and R84 to R87 are cited "(R<n>)"
where they are implemented. tools/vectors/provenance/set2/README.md lists each.

Standard library only, plus the sibling modules. Development-only: not
constant time.
"""

from __future__ import annotations

import collections
import os
import sys
from dataclasses import dataclass, field

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_trust as trust  # noqa: E402

US = 1_000_000
US_PER_C64 = 15625                      # 1/64 s
C64_PER_TICK = 128
US_PER_TICK = US_PER_C64 * C64_PER_TICK  # 2 s
U16 = 1 << 16
U32 = 1 << 32
LOG_MAX = 20000                         # the session log keeps the newest
UNRESOLVED_MAX = 4096                   # unresolved pages kept (R87)
CLOSE_HOLD_US = 300 * US                # the device holds a close 5 min


# ── Carriage parameters (12.2, 12.3.7) ─────────────────────────────────────


@dataclass(frozen=True)
class Carriage:
    """How many low bits of each field a carriage delivers (12.2) and the
    early-side widening of an opening or re-anchor bracket (12.2.5: one tick
    plus one channel period). Not provisional: section 12 states them."""

    k_i: int = pv.K_I
    k_e: int = pv.K_E
    k_a: int = pv.K_A
    k_f: int = pv.K_F
    k_n: int = pv.K_N
    k_s: int = pv.K_S
    k_d: int = pv.K_D
    k_c: int = pv.K_C
    k_t: int = pv.K_T
    c64_per_tick: int = C64_PER_TICK
    bracket_widen_us: int = US_PER_TICK + 250_000      # 2 s + 0.25 s on ANT
    full_checkpoints: bool = False

    def to_obj(self) -> dict:
        obj = {k: getattr(self, k) for k in self.__dataclass_fields__
               if k not in ("c64_per_tick", "full_checkpoints")}
        if self.c64_per_tick != C64_PER_TICK or self.full_checkpoints:
            obj.update(c64_per_tick=self.c64_per_tick,
                       full_checkpoints=self.full_checkpoints)
        return obj


ANT = Carriage()
BLE = Carriage(c64_per_tick=64, full_checkpoints=True,
               bracket_widen_us=US_PER_C64 * 64 + 250_000)


# ── Provisional verifier policy (12.5) ─────────────────────────────────────


@dataclass(frozen=True)
class VerifierPolicy:
    """Every provisional verifier value (12.5): none is a wire field. A
    platform's policy may change a value; it may not drop a rule.

    `power_bound` is the reconstruction bound for the power classes as
    (longest gap in seconds, watts) rows, the last row open-ended (None);
    `td_bound` is the time-and-distance class's, in cm/s (10 m/s). The bound
    only prunes the wrap candidate A2 and is never tightened for policy
    reasons (12.2.1). `drift_ppm` widens every mapping bound as it ages
    (12.2.5; "set at the bench"). `buffer_pages` is "a few dozen" (12.2.3);
    it also caps the final pages held for the close's echo. `fetch_timeout_s`
    gives up an unanswered statement fetch (its purposes are queued again)."""

    F: int = 16
    R: int = 64
    power_bound: tuple = ((60, 2000), (300, 1500), (None, 1000))
    td_bound: int = 1000
    drift_ppm: int = 500
    buffer_pages: int = 64
    fetch_timeout_s: int = 150

    def __post_init__(self):
        if self.F < 1 or self.R < 1:
            raise ValueError("F and R are at least 1")
        if self.power_bound[-1][0] is not None:
            raise ValueError("the last reconstruction-bound row is open-ended")

    def bound(self, cls: int, gap_c64: int) -> int:
        """The reconstruction bound (units per second) for a gap of
        `gap_c64` device units: power classes fall with gap length
        (12.2.1), the time-and-distance class is flat."""
        if cls == pv.CLASS_TREADMILL:
            return self.td_bound
        for limit, watts in self.power_bound:
            if limit is None or gap_c64 <= limit * 64:
                return watts
        raise AssertionError("unreachable")

    def to_obj(self) -> dict:
        return {"F": self.F, "R": self.R,
                "power_bound": [list(r) for r in self.power_bound],
                "td_bound": self.td_bound, "drift_ppm": self.drift_ppm,
                "buffer_pages": self.buffer_pages,
                "fetch_timeout_s": self.fetch_timeout_s}

    @classmethod
    def from_obj(cls, obj) -> "VerifierPolicy":
        return cls(F=obj["F"], R=obj["R"],
                   power_bound=tuple(tuple(r) for r in obj["power_bound"]),
                   td_bound=obj["td_bound"], drift_ppm=obj["drift_ppm"],
                   buffer_pages=obj["buffer_pages"],
                   fetch_timeout_s=obj["fetch_timeout_s"])


def below_bound(policy: VerifierPolicy, cls: int, increase: int,
                gap_c64: int) -> bool:
    """`increase / (gap_c64 / 64 s)` is strictly below the reconstruction
    bound for that gap (12.2.1 step 4). A gap of zero or less never admits
    the wrap candidate."""
    if gap_c64 <= 0:
        return False
    return increase * 64 < policy.bound(cls, gap_c64) * gap_c64


def holds_two_wraps(policy: VerifierPolicy, carriage: Carriage, cls: int,
                    gap_c64: int) -> bool:
    """12.2.3's two-wrap test on the real accumulator span: the gap times
    the bound for that gap reaches two accumulator wraps (131,072 J on
    ANT)."""
    if gap_c64 <= 0:
        return False
    return policy.bound(cls, gap_c64) * gap_c64 >= 2 * (1 << carriage.k_a) * 64


# ── Modular helpers ────────────────────────────────────────────────────────


def epoch_at_or_after(base: int, bits: int, k: int) -> int:
    """The smallest e >= base (modulo 2^16) with e mod 2^k == bits."""
    return (base + ((bits - base) % (1 << k))) % U16


def epoch_in_window(lo: int, bits: int, k: int) -> int:
    """The unique value congruent to `bits` modulo 2^k in
    [lo, lo + 2^k - 1] (modulo 2^16)."""
    return (lo + ((bits - lo) % (1 << k))) % U16


def epoch_above(a: int, b: int) -> bool:
    """a is later than b in the 16-bit epoch's circle."""
    return 0 < (a - b) % U16 < (1 << 15)


def latest_congruent(hi: int, bits: int, k: int) -> int:
    """The unique value congruent to `bits` modulo 2^k in (hi - 2^k, hi]."""
    return hi - ((hi - bits) % (1 << k))


def _ceil_div(a: int, b: int) -> int:
    return -(-a // b)


# ── 12.2.5 The time mapping ────────────────────────────────────────────────


class ClockOutOfPolicy(Exception):
    """The mapping interval is empty (12.2.5)."""


class TimeMapping:
    """The mapping from device time to server time as an interval of offsets
    `o = server_us - device_c64 x 15625`. Each bound is (value, reference
    server time) and widens by the drift bound as it ages, in either
    direction (an offset can drift as much before an observation as after
    it). Bounds that another bound dominates at every time are dropped, so
    the sets stay small; the interval at time S is
    [max lower(S), min upper(S)].

    Lower bounds come from the server's first sends (the opening and
    re-anchor brackets, echoes); upper bounds from arrivals of observations
    of device time (checkpoints, echoes, final pages and, V1, the statements
    that open a bracket). A notice's effective tick never bounds it
    (12.2.5)."""

    def __init__(self, drift_ppm: int):
        self.ppm = drift_ppm
        self.lowers = []                 # (value, ref)
        self.uppers = []
        self.empty = False
        self.empty_at = None

    def widen(self, dt: int) -> int:
        return _ceil_div(abs(dt) * self.ppm, US)

    def lo(self, s: int):
        if not self.lowers:
            return None
        return max(v - self.widen(s - r) for v, r in self.lowers)

    def hi(self, s: int):
        if not self.uppers:
            return None
        return min(v + self.widen(s - r) for v, r in self.uppers)

    def _insert(self, mine: list, v: int, ref: int, sign: int) -> None:
        # sign +1 for lowers (larger is tighter), -1 for uppers.
        for ov, orf in mine:
            if sign * (ov - v) >= self.widen(ref - orf):
                return                           # dominated by an old bound
        mine[:] = [(ov, orf) for ov, orf in mine
                   if sign * (v - ov) < self.widen(ref - orf)]
        mine.append((v, ref))

    def add_lower(self, v: int, ref: int) -> bool:
        """o >= v at server time `ref`. False (and `empty`) when that
        contradicts an upper bound."""
        for u, ur in self.uppers:
            if v > u + self.widen(ref - ur):
                self._fault(ref)
                return False
        self._insert(self.lowers, v, ref, +1)
        return True

    def add_upper(self, v: int, ref: int) -> bool:
        for lo, lr in self.lowers:
            if lo - self.widen(ref - lr) > v:
                self._fault(ref)
                return False
        self._insert(self.uppers, v, ref, -1)
        return True

    def _fault(self, ref: int) -> None:
        if not self.empty:
            self.empty = True
            self.empty_at = ref

    def d_hi(self, s: int):
        """The latest device time (C64) the device can have at server time
        `s`: the upper edge of the mapping, D_hi (12.2.1)."""
        lo = self.lo(s)
        return None if lo is None else (s - lo) // US_PER_C64

    def d_lo(self, s: int):
        hi = self.hi(s)
        return None if hi is None else _ceil_div(s - hi, US_PER_C64)

    def width_us(self, s: int):
        lo, hi = self.lo(s), self.hi(s)
        if lo is None or hi is None:
            return None
        return hi - lo

    def u_us(self, s: int):
        """The half-width u at `s` (12.2.5)."""
        w = self.width_us(s)
        return None if w is None else _ceil_div(w, 2)

    def to_obj(self, s: int) -> dict:
        return {"lo": self.lo(s), "hi": self.hi(s), "d_hi": self.d_hi(s),
                "empty": self.empty}


# ── 12.2.2 Budgets ─────────────────────────────────────────────────────────


class EntrantBudget:
    """The race-wide cap R per entrant (12.2.2): shared by every session of
    the entrant in one race, so reopening buys nothing."""

    def __init__(self, R: int):
        self.R = R
        self.used = 0

    @property
    def exhausted(self) -> bool:
        return self.used >= self.R


# ── Outcomes ───────────────────────────────────────────────────────────────

VERIFIED = "verified"
FAILED = "failed"                    # failed every candidate: charged
NO_CANDIDATE = "no_candidate"        # not evaluated, costs nothing
DUPLICATE = "duplicate"              # byte-identical repeat: costs nothing
BUFFERED = "buffered"
DROPPED = "dropped"                  # older than a new base, or overflow
HELD = "held"                        # a final page waiting for its echo
NOT_EVALUATED = "not_evaluated"      # reserved value, no candidate counter
IGNORED = "ignored"                  # session over, or not this session's

VERDICT_DENIED = "verification denied"
VERDICT_CLOCK = "clock out of policy"
VERDICT_RESOLUTION = "resolution not met"
VERDICT_ENDED = "ended"              # terminal notice 2 or 3: no finding
VERDICT_CLOSED = "closed"
VERDICT_OPEN_FAILED = "open failed"
# R79: a session's verdict is the worst it reached, in this order.
VERDICT_ORDER = (VERDICT_DENIED, VERDICT_CLOCK, VERDICT_OPEN_FAILED,
                 VERDICT_ENDED, VERDICT_CLOSED)


@dataclass
class Outcome:
    kind: str                         # checkpoint, state, t_change, start,
    #                                   terminal, echo, final, reserved, ...
    result: str
    evaluations: int = 0
    charged: bool = False
    tried: list = field(default_factory=list)
    detail: dict = field(default_factory=dict)
    reason: str = ""

    def to_obj(self) -> dict:
        obj = {"kind": self.kind, "result": self.result,
               "evaluations": self.evaluations, "charged": self.charged}
        if self.tried:
            obj["tried"] = self.tried
        if self.detail:
            obj["detail"] = self.detail
        if self.reason:
            obj["reason"] = self.reason
        return obj


@dataclass
class Checkpoint:
    """A verified checkpoint: the device's latched tick, accumulator (full
    32 bits) and epoch, under T code `t_code`, and its arrival."""

    tick: int
    accumulator: int
    epoch: int
    t_code: int
    arrival: int

    def to_obj(self) -> list:
        return [self.tick, self.accumulator, self.epoch, self.t_code,
                self.arrival]


@dataclass
class Sent:
    """One control frame the server sent: its counter's first send."""

    counter: int
    sub_op: int
    t_code: int
    payload: bytes
    first_send: int
    kind: str                         # keepalive, close, set_t, release


@dataclass(frozen=True)
class RestoredKeys:
    k_d2v: bytes
    k_v2d: bytes


class SessionError(ValueError):
    """The caller broke a server rule (12.1.10): six ahead, a second set T,
    a set T before the first checkpoint, a close under a new counter other
    than the release."""


# ── The session ────────────────────────────────────────────────────────────


@dataclass(frozen=True)
class BLECheckpoint:
    slot: int
    t_code: int
    tick: int
    epoch: int
    accumulator: int
    tag: bytes


class VerifierSession:
    """One verifier session with one device slot. See the module docstring.

    `cert` is the device certificate whose chain the caller has already
    judged (tools/ant_provenance_trust.py); `verifier_d` the server's fresh
    ephemeral private key for this open (12.1.6), `context_hash` the 15
    bytes it sent, `requested_t` its requested T code. `budget` is the
    entrant's EntrantBudget (R)."""

    def __init__(self, *, cert: pv.Certificate, serving: pv.ChannelId,
                 verifier_d: int, context_hash: bytes, requested_t: int,
                 policy: VerifierPolicy | None = None,
                 budget: EntrantBudget | None = None,
                 carriage: Carriage = ANT):
        self.cert = cert
        self.serving = serving
        self.verifier_d = verifier_d
        self.verifier_xy = pv.raw_of(verifier_d)
        self.context_hash = bytes(context_hash)
        self.requested_t = requested_t
        self.p = policy or VerifierPolicy()
        self.budget = budget or EntrantBudget(self.p.R)
        self.k = carriage
        self.c64_per_tick = carriage.c64_per_tick
        self.us_per_tick = US_PER_C64 * self.c64_per_tick
        self.mapping = TimeMapping(self.p.drift_ppm)

        self.state = "new"            # new, opening, active, ended
        self.verdicts = []            # [(server time, verdict, why)]
        self.log = collections.deque(maxlen=LOG_MAX)  # (at, event, detail)
        self.open_send = None
        self.open_arrival = None      # the verified opening's arrival
        self.slot = None
        self.keys = None
        self.opening = None           # OpeningStatement
        self.open_hash = None
        self.cls = None if cert is None else cert.equipment_type

        # 12.2.1 state
        self.b = None                 # tick base
        self.t_a = None               # accumulator base tick
        self.a_b = None               # accumulator base (unwrapped)
        self.e_b = None               # epoch base
        self.t_sched = []             # [(from tick, T code)]: confirmed
        self.state_notices = []       # [(epoch, effective tick)]
        self.start_verified = False
        self.any_checkpoint = False
        self.checkpoints = []         # [Checkpoint]
        self.last_statement_epoch = None
        self.statement_counter = None
        self.last_statement = None    # the latest verified plain statement

        # 12.2.2
        self.f_used = 0
        self.consecutive_failed = 0
        self.seen_verified = set()
        self.seen_failed = set()

        # 12.2.3 buffering, re-anchor, tighten
        self.buffer = []              # [(arrival, page)]
        self.buffering = "open"
        self.tighten = None           # server time a tighten began
        self.tighten_failed = False
        self.verified_echoes = 0
        self.unresolved_pages = 0
        self.unresolved = []          # [(arrival, why)]: per page, V8, R87
        self.unresolved_seen = set()  # the pages behind `unresolved`
        self.unresolved_overflow = False  # R87: a page was not recorded
        self.stale_before = -1
        self.dropped_pages = 0

        # 12.2.4 fetches
        self.fetch_inflight = None    # {"nonce", "purposes", "sent"}
        self.fetch_queued = None      # set of purposes

        # 12.1.10 server counter rules
        self.next_counter = 1
        self.sent = {}                # counter -> Sent
        self.confirmed = 0
        self.pending_t = None         # (counter, T code) unconfirmed set T
        self.t_refused = set()        # counters of set T frames refused
        self.confirmed_wo_notice = None   # counter (12.2.1 notices)
        self.echo_time = {}           # counter -> unwrapped device time
        self.close_counter = None
        self.release_counter = None
        self.held_finals = []         # [(arrival, page)], capped
        self.held_final_set = set()
        self.released_finals = []
        self.final = None             # dict once the final page verified
        self.close = None             # trust.StatementResult once verified
        self.close_problems = []
        self.close_signed = False     # L7: its signature verified
        self.close_hold_until = None  # R85: server time the hold surely ended

    @classmethod
    def restored(cls, *, k_d2v: bytes, k_v2d: bytes = bytes(16), slot: int,
                 equipment: int, b: int, t_a: int, a_b: int, e_b: int,
                 t_sched, pending_t=None, confirmed_wo_notice=None,
                 state_notices=(), start_verified=True, any_checkpoint=True,
                 sent=(), next_counter=1, close_counter=None,
                 echo_time=None, policy: VerifierPolicy | None = None,
                 carriage: Carriage = ANT) -> "VerifierSession":
        """A session restored at a stated 12.2.1 state, with no certificate
        or opening statement: what vector set 2's candidate and notice cases
        start from. `sent` lists the control frames the server sent as
        (counter, kind, first send); `t_sched` the confirmed T schedule as
        [(from tick, T code)]. Give it a mapping with `set_d_hi`."""
        s = cls(cert=None, serving=pv.NO_SIBLING, verifier_d=1,
                context_hash=bytes(15), requested_t=t_sched[0][1],
                policy=policy, carriage=carriage)
        s.cls = equipment
        s.keys = RestoredKeys(bytes(k_d2v), bytes(k_v2d))
        s.slot = slot
        s.state = "active"
        s.buffering = None
        s.b, s.t_a, s.a_b, s.e_b = b, t_a, a_b, e_b
        s.last_statement_epoch = e_b
        s.t_sched = [tuple(x) for x in t_sched]
        s.pending_t = None if pending_t is None else tuple(pending_t)
        s.confirmed_wo_notice = confirmed_wo_notice
        s.state_notices = [tuple(x) for x in state_notices]
        s.start_verified = start_verified
        s.any_checkpoint = any_checkpoint
        for counter, kind, first in sent:
            sub = {"keepalive": pv.SUBOP_KEEPALIVE, "close": pv.SUBOP_CLOSE,
                   "release": pv.SUBOP_CLOSE, "set_t": pv.SUBOP_SET_T}[kind]
            s.sent[counter] = Sent(counter, sub, 0, b"", first, kind)
        s.next_counter = next_counter
        s.close_counter = close_counter
        s.echo_time = {int(k): v for k, v in (echo_time or {}).items()}
        return s

    def set_d_hi(self, arrival: int, d_hi: int) -> None:
        """Give the mapping one lower bound so that D_hi(arrival) is exactly
        `d_hi` (vectors state D_hi, not the bounds behind it)."""
        self.mapping.add_lower(arrival - d_hi * US_PER_C64, arrival)

    # ── bookkeeping ───────────────────────────────────────────────────────

    def _note(self, at, what, detail=None):
        self.log.append((at, what, detail))

    def _verdict(self, at, verdict, why=""):
        if not any(v[1] == verdict for v in self.verdicts):
            self.verdicts.append((at, verdict, why))
            self._note(at, "verdict", (verdict, why))

    def _r_check(self, at) -> bool:
        """R74: an exhausted race-wide R denies every session of the
        entrant at once, the other slot and later opens included, and no
        page of theirs is evaluated again. R84: a session whose close had
        already verified keeps its verdict and ride total; it only stops
        judging (its finish, if still pending, is "resolution not met")."""
        if not self.budget.exhausted:
            return False
        if self._r_exempt:
            self.end("race-wide budget R exhausted", at)
            return True
        self._verdict(at, VERDICT_DENIED, "race-wide budget R exhausted")
        return True

    @property
    def _r_exempt(self) -> bool:
        """R84: the close verified before R was exhausted. A close is never
        verified on a denied session (R79), so a verified close always
        predates the exhaustion."""
        return self.close is not None

    @property
    def denied(self) -> bool:
        return (self.budget.exhausted and not self._r_exempt) or \
            any(v[1] == VERDICT_DENIED for v in self.verdicts)

    @property
    def clock_fault(self) -> bool:
        return any(v[1] == VERDICT_CLOCK for v in self.verdicts)

    @property
    def evaluating(self) -> bool:
        return self.state == "active" and not self.denied and \
            not self.clock_fault

    @property
    def judging(self) -> bool:
        """Pages may still be judged: an active session, or a closed one
        whose echo or final page is still pending (L3)."""
        return self.state in ("active", "closed") and not self.denied and \
            not self.clock_fault

    def verdict(self):
        """R79: the worst verdict the session reached, or None. R74: an
        exhausted race-wide R is "verification denied" for every session of
        the entrant, whether or not that session saw it happen, except (R84)
        one whose close had already verified."""
        names = [v[1] for v in self.verdicts]
        if self.budget.exhausted and not self._r_exempt:
            names.append(VERDICT_DENIED)
        for v in VERDICT_ORDER:
            if v in names:
                return v
        return None

    def poll(self, now: int) -> None:
        """Timers: an unanswered fetch is given up after the policy's
        timeout and its purposes queued again (security L5)."""
        f = self.fetch_inflight
        if f is not None and now - f["sent"] > self.p.fetch_timeout_s * US:
            self.fetch_failed(f["nonce"], now)
        self._hold_check(now)

    def finish(self):
        """The finish of a verified close (R82, R85): None without a verified
        close; "verified" once the close's echo and final page verified;
        "pending" while the closed session may still judge them; otherwise
        "resolution not met" (a charge after the close, R exhausted, the
        release, a successor or the end of the close hold came first, or the
        final page was past two wraps)."""
        if self.close is None:
            return None
        if self.final is not None and self.close_counter in self.echo_time:
            return "verified"
        if self.state == "closed" and not self.budget.exhausted:
            # R84: once R is exhausted nothing is judged again, so the
            # finish is settled now, before the next page or poll ends it.
            return "pending"
        return VERDICT_RESOLUTION

    def wants(self) -> dict:
        """What the verifier asks the server to do next: `fetch` (a fresh
        plain statement: re-anchor or settings, 12.2.3, 12.2.4) and
        `keepalive` (tighten the mapping, 12.2.3)."""
        return {"fetch": self.fetch_inflight is None and
                bool(self.fetch_queued) and self.state == "active",
                "keepalive": self.tighten is not None and
                self.state == "active"}

    # ── the open (12.1.6, 12.2.5) ─────────────────────────────────────────

    def open_sent(self, first_send_last_frame: int) -> None:
        """The server's first send of the open's last request frame: the
        opening bracket's anchor. Buffering starts here (12.2.3). A retry
        of the last frame never moves the anchor."""
        if self.open_send is None:
            self.open_send = first_send_last_frame
            self.state = "opening"
            self._note(first_send_last_frame, "open sent")

    def on_opening_statement(self, obj: bytes, arrival: int) -> list:
        """The opening statement, complete. Verified under the certificate
        with the verifier's own key and context hash (never received). On
        success the session's keys, slot, T and bases exist and the buffer
        is replayed."""
        if self.state != "opening":
            return []
        res = trust.check_statement(self.cert, self.serving,
                                    pv.STATEMENT_OPEN, obj,
                                    verifier_pub_xy=self.verifier_xy,
                                    context_hash=self.context_hash)
        if not res.valid:
            # Not this open's statement, or forged: the open stays pending
            # (a relay's object buys nothing and ends nothing).
            self._note(arrival, "opening statement refused", res.reasons)
            return []
        st = res.statement
        m = st.manifest
        if self._r_check(arrival):
            self.state = "ended"
            self.buffer = []
            return []
        self.opening = st
        self.open_arrival = arrival
        self.open_hash = res.statement_hash
        self.cls = m.cls
        self.keys = pv.derive_session_keys(
            pv.ecdh_verifier(self.verifier_d, st.device_eph_pub),
            res.statement_hash)
        self.slot = st.slot
        self.b = self.t_a = m.tick
        self.a_b = m.accumulator
        self.e_b = m.settings.epoch
        self.last_statement_epoch = m.settings.epoch
        self.statement_counter = m.statement_counter
        self.t_sched = [(0, st.t_code)]
        self.state = "active"
        self._note(arrival, "opened", (st.slot, st.t_code, m.tick,
                                       m.accumulator, m.settings.epoch))
        self._bracket(self.open_send, arrival, m.tick)
        return self._end_buffering(arrival)

    def boot_hi(self):
        """R185: the latest server time at which the device's current boot
        can have started, from the verified opening alone; None before it.

        The tick restarts at 0 at boot (12.1.8). On the RadiANT nodes
        node_clock scales Zephyr's kernel uptime, which starts at 0 on every
        boot: the kernel's tick count lives in zeroed RAM, the nRF52 RTC
        driver clears the RTC at init, and the nRF54L GRTC driver takes the
        running SYSCOUNTER (which software does not clear at startup) as
        its zero at init. The opening's signed tick t says the device had
        counted D = t x us_per_tick of its own time when it signed. The
        statement arrived at A = `open_arrival` (the server's own clock),
        so at least D of device time passed between the boot B and A.
        Device time runs at most drift_ppm faster than server time, so
        (A - B)(1 + ppm / 1e6) >= D, that is
        B <= A - D + D x ppm / (1e6 + ppm) <= A - D + widen(D).
        That is the bound returned: the opening bracket's upper offset
        bound (12.2.5) carried back to device time 0.

        A relay that delays the opening only moves A, and with it the
        bound, later (never before the true boot). The tick is signed, so
        nobody but the device chooses D. A wrapped tick (32 bits of ticks:
        decades) would only give a later bound. BLE's 1 s ticks come in
        through us_per_tick. Never the session's creation: the device can
        reboot while the open request is in flight, so a later boot's
        opening can answer an open created before that boot started.

        None once the session's clock is out of policy (VERDICT_CLOCK): the
        derivation trusts the drift bound, and a mapping that went empty
        shows this device's clock broke it."""
        if self.opening is None or self.open_arrival is None or \
                self.clock_fault:
            return None
        d = self.opening.manifest.tick * self.us_per_tick
        return self.open_arrival - d + self.mapping.widen(d)

    def _bracket(self, first_send: int, arrival: int, tick: int) -> None:
        """An opening or re-anchor bracket (12.2.5): the tick's boundary at
        server time no earlier than the first send less one tick plus one
        channel period, and (V1) no later than the statement's arrival."""
        d = tick * self.c64_per_tick
        self.mapping.add_lower(first_send - self.k.bracket_widen_us
                               - d * US_PER_C64, first_send)
        self.mapping.add_upper(arrival - d * US_PER_C64, arrival)
        self._check_mapping(arrival)

    def _check_mapping(self, at: int) -> None:
        if self.mapping.empty and not self.clock_fault:
            self._verdict(at, VERDICT_CLOCK, "the mapping interval is empty")

    # ── control frames (12.1.10, server rules) ────────────────────────────

    def can_advance(self) -> bool:
        """A new counter may be sent: at most six ahead of the last one the
        device confirmed (echo, T-change notice, close)."""
        return self.next_counter - self.confirmed <= 6

    def may_set_t(self) -> bool:
        """12.1.10: no set T before the first checkpoint verifies, none
        while one is unconfirmed, and (V3) none while a granted change has
        not yet been seen in effect, so T never has more than two
        candidates."""
        return (self.evaluating and self.any_checkpoint
                and self.pending_t is None and len(self._live_sched()) == 1
                and self.close_counter is None and self.can_advance())

    def control(self, sub_op: int, t_code: int, now: int) -> Sent:
        """The server sends a NEW control frame now (its first send). A
        close after the session's close is the release (counter + 1, rule
        7). Raises SessionError when a server rule forbids it; repeats use
        `repeat`."""
        if self.keys is None:
            raise SessionError("no session keys yet")
        if sub_op == pv.SUBOP_SPARE:
            raise SessionError("sub-op 3 is reserved")
        kind = {pv.SUBOP_KEEPALIVE: "keepalive", pv.SUBOP_CLOSE: "close",
                pv.SUBOP_SET_T: "set_t"}[sub_op]
        if sub_op != pv.SUBOP_SET_T:
            t_code = 0
        if self.release_counter is not None:
            raise SessionError("the session is released")
        if self.close_counter is not None:
            if sub_op != pv.SUBOP_CLOSE:
                raise SessionError("nothing follows a close but its release")
            if self.close is None and not self.close_signed:
                raise SessionError("the release follows the close's "
                                   "complete receipt")
            counter = self.close_counter + 1
            kind = "release"
        else:
            if not self.can_advance():
                raise SessionError("six counters ahead of the last confirmed "
                                   "(%d); repeat the pending frame"
                                   % self.confirmed)
            if sub_op == pv.SUBOP_SET_T and not self.may_set_t():
                raise SessionError("set T not allowed now")
            counter = self.next_counter
        ctl = pv.SessionCtl.build(self.keys.k_v2d, pv.ControlInput(
            sub_op, self.slot, t_code, counter))
        s = Sent(counter, sub_op, t_code, ctl.payload(), now, kind)
        self.sent[counter] = s
        self.next_counter = counter + 1
        if kind == "close":
            self.close_counter = counter
            # R80: a close cancels only the grants not yet in effect; one
            # already in effect stays for the tail, so an unconfirmed set T
            # stays a candidate for the checkpoints still in flight.
        elif kind == "release":
            self.release_counter = counter
            self.end("released", now)
        elif kind == "set_t":
            self.pending_t = (counter, t_code)
        self._note(now, "control", (kind, counter, t_code))
        return s

    def repeat(self, counter: int, now: int) -> bytes:
        """A repeat of a sent frame: same bytes, first send unchanged, so a
        repeat never moves the lower bound (12.2.5). Only the most recently
        sent frame is ever repeated (65cbc230): anything older raises."""
        if counter != self.next_counter - 1:
            raise SessionError("only the most recently sent frame (%d) is "
                               "repeated, not %d"
                               % (self.next_counter - 1, counter))
        self._note(now, "repeat", counter)
        return self.sent[counter].payload

    def pending_frame(self):
        """What the server repeats when it may not advance (12.1.10 server
        rules, master 65cbc230): its MOST RECENTLY SENT frame, never an
        older unconfirmed one, which would fail its MAC on a device that
        already accepted a later counter and be charged to F_dev."""
        if self.next_counter - 1 > self.confirmed:
            return self.sent.get(self.next_counter - 1)
        return None

    def _confirm(self, counter: int) -> None:
        if counter > self.confirmed:
            self.confirmed = counter

    def _last_eight(self) -> list:
        lo = max(1, self.next_counter - 8)
        return [c for c in range(lo, self.next_counter) if c in self.sent]

    # ── statement fetches (12.2.3, 12.2.4) ────────────────────────────────

    def _request_fetch(self, purpose: str, at: int) -> None:
        """At most one fetch in flight and one queued; a request while one
        is in flight joins the queued one (or, for a re-anchor, rides the
        in-flight statement, which becomes the new base, V2)."""
        if self.fetch_inflight is not None and purpose == "reanchor":
            self.fetch_inflight["purposes"].add(purpose)
        elif self.fetch_queued is None:
            self.fetch_queued = {purpose}
        else:
            self.fetch_queued.add(purpose)
        self._note(at, "fetch requested", purpose)

    def fetch_sent(self, nonce: bytes, first_send_last_frame: int) -> None:
        """The server sent the queued GET_STATEMENT (first send of its last
        frame: the re-anchor bracket's anchor)."""
        if self.fetch_inflight is not None:
            if self.fetch_inflight["nonce"] == bytes(nonce):
                return                       # a retry never moves the anchor
            raise SessionError("a fetch is already in flight")
        purposes = self.fetch_queued or {"settings"}
        self.fetch_queued = None
        self.fetch_inflight = {"nonce": bytes(nonce), "purposes": purposes,
                               "sent": first_send_last_frame}
        self._note(first_send_last_frame, "fetch sent", sorted(purposes))

    def fetch_failed(self, nonce: bytes, at: int) -> None:
        """The fetch will not complete (refused, given up): its purposes are
        queued again."""
        f = self.fetch_inflight
        if f is None or f["nonce"] != bytes(nonce):
            return
        self.fetch_inflight = None
        self.fetch_queued = (self.fetch_queued or set()) | f["purposes"]
        self._note(at, "fetch failed", sorted(f["purposes"]))

    def on_statement(self, obj: bytes, arrival: int) -> list:
        """A plain statement answering the in-flight fetch."""
        f = self.fetch_inflight
        if f is None or self.state != "active":
            return []
        res = trust.check_statement(self.cert, self.serving,
                                    pv.STATEMENT_PLAIN, obj, nonce=f["nonce"])
        if not res.valid:
            self._note(arrival, "statement refused", res.reasons)
            return []                        # not ours, or forged: keep waiting
        self.fetch_inflight = None
        m = res.statement.manifest
        om = self.opening.manifest
        if m.boot_counter != om.boot_counter:
            # 12.2.6: a reboot restarts the accumulator; this session is over.
            self._note(arrival, "reboot", (om.boot_counter, m.boot_counter))
            self.state = "ended"
            self._verdict(arrival, VERDICT_ENDED, "reboot")
            return []
        if m.statement_counter <= self.statement_counter:
            self._note(arrival, "stale statement counter",
                       m.statement_counter)
            return []
        self.statement_counter = m.statement_counter
        self.last_statement = res.statement
        self._bracket(f["sent"], arrival, m.tick)
        if not self.evaluating:
            return []
        self.last_statement_epoch = m.settings.epoch
        moved = m.tick > self.b and m.tick >= self.t_a
        if moved:
            # V2: every verified statement later than the bases becomes the
            # new base for the tick, the accumulator and the epoch.
            self.b = self.t_a = m.tick
            self.a_b = self.a_b + ((m.accumulator - self.a_b) % U32)
            self.e_b = m.settings.epoch
            self.consecutive_failed = 0
            self._drop_old_sched()
            # V9: a page that arrived more than one tick plus one channel
            # period before this fetch's first send was latched before the
            # statement's tick (causality, no mapping needed): it is older
            # than the new base.
            self.stale_before = f["sent"] - self.k.bracket_widen_us
        self._note(arrival, "statement", (m.tick, m.accumulator,
                                          m.settings.epoch, moved,
                                          sorted(f["purposes"])))
        if self.buffering == "reanchor":
            return self._end_buffering(arrival)
        return []

    # ── pages ─────────────────────────────────────────────────────────────

    def on_page(self, page: bytes, arrival: int) -> list:
        """A page 0xF5 for this session's slot, with its arrival. Returns
        the outcomes of every page judged now (a replay can judge several)."""
        page = bytes(page)
        ble_cp = len(page) == 21 and page[0] == 1
        if _is_checkpoint_page(page) and ble_cp != self.k.full_checkpoints:
            reason = ("BLE requires full semantic checkpoint" if self.k.full_checkpoints
                      else "ANT requires compact checkpoint")
            return [Outcome("checkpoint", NO_CANDIDATE, reason=reason)]
        if self.state in ("active", "closed", "opening"):
            self._r_check(arrival)
        if self.state in ("new", "ended") or self.denied or self.clock_fault:
            return [Outcome("page", IGNORED)]
        if self.state == "closed":
            # L3, fix round 2: after the close verified, only the close's own
            # echo (while unverified) and the final page (while none has
            # verified) are judged. Anything else is ignored at no cost, so
            # junk after a close never moves its verdict (R85: a charge ends
            # the judging; DeviceVerifier passes the other pages on).
            if self._hold_check(arrival):
                return [Outcome(_page_kind(page), IGNORED,
                                reason="the close hold has passed")]
            if not ble_cp and self._closed_wants(page):
                out = self._judge(page, arrival)
                self._maybe_end_closed(arrival)
                return out
            return [Outcome(_page_kind(page), IGNORED,
                            reason="the session is closed")]
        if self.buffering is not None:
            if self.keys is not None and _is_echo_page(page):
                # V7: an echo needs no base, and tightening waits for one:
                # while re-anchoring or tightening it is judged at once.
                return self._judge(page, arrival)
            return [self._buffer(page, arrival)]
        return self._judge(page, arrival)

    def _buffer(self, page: bytes, arrival: int) -> Outcome:
        if len(self.buffer) >= self.p.buffer_pages:
            self.buffer.pop(0)
            self.dropped_pages += 1
        self.buffer.append((arrival, page))
        return Outcome("page", BUFFERED, detail={"reason": self.buffering})

    def _start_buffering(self, why: str, at: int) -> None:
        if self.buffering is None:
            self.buffering = why
            self._note(at, "buffering", why)

    def _end_buffering(self, at: int) -> list:
        """Replay the buffer in arrival order, start notice first (12.2.3,
        L6): while the start notice has not verified, the buffered type-1
        notices that are not terminal are judged first, in arrival order,
        until one verifies as the start notice; each is an ordinary
        evaluation within the budget. Then the rest in arrival order.
        Stops if a replayed page starts buffering again; the rest stays
        buffered."""
        self.buffering = None
        pending, self.buffer = self.buffer, []
        out = []
        if not self.start_verified and self.keys is not None:
            while not self.start_verified and self.judging and \
                    self.buffering is None:
                nxt = next((x for x in pending if _is_t_change_page(x[1])),
                           None)
                if nxt is None:
                    break
                pending.remove(nxt)
                out.extend(self._judge(nxt[1], nxt[0]))
        queue = pending
        while queue:
            arrival, page = queue.pop(0)
            if self.buffering is not None:
                self.buffer.append((arrival, page))
                continue
            if self.state != "active" or self.denied or self.clock_fault:
                break
            if self.b is not None and _is_checkpoint_page(page):
                d_hi = self.mapping.d_hi(arrival)
                if (d_hi is not None and d_hi // self.c64_per_tick <= self.b) or \
                        arrival < self.stale_before:
                    self.dropped_pages += 1
                    out.append(Outcome("checkpoint", DROPPED,
                                       reason="older than the new base"))
                    continue
            out.extend(self._judge(page, arrival))
        return out

    def closed_wants(self, page: bytes) -> bool:
        """A closed session still judges `page`: its close's echo while that
        is unverified, or a final page while none has verified (R85: any
        other page belongs to the slot's opening or active session)."""
        return self.state == "closed" and self._closed_wants(page)

    def _hold_check(self, at) -> bool:
        """R85: a closed session ends once the close hold (5 min from the
        signing) has surely passed. The signing precedes the complete close
        object's arrival, so that arrival plus 5 min is the latest the hold
        can end. True when the session ended here."""
        if self.state == "closed" and self.close_hold_until is not None \
                and at >= self.close_hold_until:
            self.end("the close hold has passed", at)
            return True
        return False

    def _closed_wants(self, page: bytes) -> bool:
        cc = self.close_counter
        if _is_echo_page(page):
            bits = (((page[1] & 0x0F) << 16) | page[2] | (page[3] << 8)) >> 17
            return cc is not None and cc not in self.echo_time and \
                bits == cc % (1 << self.k.k_c)
        return _is_final_page(page) and self.final is None

    def _unresolved(self, page, at, why) -> bool:
        """R87: one entry per distinct page, on every path; at most
        UNRESOLVED_MAX pages are kept (and remembered), and a page that no
        longer fits sets `unresolved_overflow`. False when `page` was
        already recorded or did not fit."""
        if page in self.unresolved_seen:
            return False
        if len(self.unresolved_seen) >= UNRESOLVED_MAX:
            self.unresolved_overflow = True
            return False
        self.unresolved_seen.add(page)
        self.unresolved.append((at, why))
        return True

    def _maybe_end_closed(self, at) -> None:
        """A closed session ends once its close's echo and final page have
        verified (fix round 2); the release and a successor in the slot
        end it too."""
        if self.state == "closed" and self.final is not None and \
                self.close_counter in self.echo_time:
            self.end("echo and final page verified", at)

    def end(self, why: str, at) -> None:
        """Leave the closed state for good: no page is judged again."""
        if self.state in ("closed", "active"):
            self.state = "ended"
            self._note(at, "ended", why)

    def _judge(self, page: bytes, arrival: int) -> list:
        """Judge one page, then any final page the close's echo released
        (a final page is evaluated only after that echo verifies). Security
        M1: the drain stops the moment the session stops judging (F or R
        reached), so released pages are never evaluated past a budget."""
        out = self._judge_one(page, arrival)
        while self.released_finals and self.judging:
            a, p = self.released_finals.pop(0)
            out.extend(self._judge_one(p, a))
        if not self.judging:
            self.released_finals = []
        return out

    def _judge_one(self, page: bytes, arrival: int) -> list:
        if page in self.seen_verified or page in self.seen_failed:
            return [Outcome(_page_kind(page), DUPLICATE)]
        try:
            if len(page) == 21 and page[0] == 1:
                dec = BLECheckpoint(page[1], page[2],
                                    int.from_bytes(page[3:7], "little"),
                                    int.from_bytes(page[7:9], "little"),
                                    int.from_bytes(page[9:13], "little"),
                                    page[13:21])
            else:
                dec = pv.decode_session_page(page)
        except pv.ReservedNoticeError:
            self._note(arrival, "reserved end_reason", page.hex())
            return [Outcome("reserved", NOT_EVALUATED,
                            reason="reserved end_reason")]
        except pv.MalformedError:
            return [Outcome("malformed", NOT_EVALUATED)]
        if dec.slot != self.slot:
            return [Outcome(_page_kind(page), IGNORED,
                            reason="another slot's page")]
        if isinstance(dec, (pv.CheckpointPage, BLECheckpoint)):
            out = self._checkpoint(page, dec, arrival)
        elif dec.type == pv.NOTICE_STATE:
            out = self._state_notice(page, dec, arrival)
        elif dec.type == pv.NOTICE_T_CHANGE:
            out = self._t_change_notice(page, dec, arrival)
        elif dec.type == pv.NOTICE_ECHO:
            out = self._echo(page, dec, arrival)
        else:
            out = self._final(page, dec, arrival)
        extra = []
        if out.result == VERIFIED:
            self.seen_verified.add(page)
            self.consecutive_failed = 0
            extra = self._after_verified(out, arrival)
        elif out.result == FAILED:
            self.seen_failed.add(page)
            self._charge(arrival)
        return [out] + extra

    def _charge(self, at: int) -> None:
        """One wholly failed page (12.2.2): F for the session, R for the
        entrant. Two in a row re-anchor (12.2.3). R85: in the closed state a
        charge ends the session's judging and leaves its verdict as it was
        (the finish is then "resolution not met")."""
        self.f_used += 1
        self.budget.used += 1
        self.consecutive_failed += 1
        self._note(at, "charged", (self.f_used, self.budget.used))
        if self.state == "closed":
            self.end("a page was charged after the close", at)
            return
        if self.f_used >= self.p.F:
            self._verdict(at, VERDICT_DENIED, "failure budget F exhausted")
            return
        if self._r_check(at):
            return
        if self.consecutive_failed >= 2:
            self._reanchor(at, "two wholly failed pages")

    def _reanchor(self, at: int, why: str) -> None:
        self._note(at, "re-anchor", why)
        self._request_fetch("reanchor", at)
        self._start_buffering("reanchor", at)

    def _after_verified(self, out: Outcome, at: int) -> list:
        """A tighten finishes on a verified echo for a keepalive sent after
        it began (12.2.3)."""
        if out.kind == "echo" and self.tighten is not None and \
                self.sent[out.detail["counter"]].first_send >= self.tighten:
            self.tighten = None
            # One attempt: still as wide as the span means it cannot be
            # tightened; evaluation resumes when the mapping narrows.
            self.tighten_failed = self.wide(at)
            self._note(at, "mapping tightened", self.mapping.u_us(at))
            if self.buffering == "tighten":
                return self._end_buffering(at)
        return []

    # ── 12.2.1 checkpoints ────────────────────────────────────────────────

    def _live_sched(self) -> list:
        """The confirmed T schedule entries that can still apply to a tick
        after b: the one in force at b and any later one."""
        live = []
        for start, code in self.t_sched:
            if start <= self.b:
                live = [(start, code)]
            else:
                live.append((start, code))
        return live

    def _drop_old_sched(self) -> None:
        self.t_sched = self._live_sched()

    def t_at(self, tick: int):
        if not self.t_sched:
            return None
        code = self.t_sched[0][1]
        for start, c in self.t_sched:
            if start <= tick:
                code = c
        return code

    def epoch_base_at(self, tick: int) -> int:
        """e_b, raised by every verified state notice whose effective tick is
        at or before `tick` (12.2.1 notices)."""
        e = self.e_b
        for epoch, eff in self.state_notices:
            if eff <= tick and epoch_above(epoch, e):
                e = epoch
        return e

    def latest_tick(self, arrival: int):
        d = self.mapping.d_hi(arrival)
        return None if d is None else d // self.c64_per_tick

    def t_candidates(self) -> list:
        """12.2.1 step 1: the T codes, outermost, in order. The confirmed
        schedule's codes (old before new while a granted change is ahead of
        b, each limited to its own ticks, V4), then the unconfirmed set T's,
        each code once."""
        out = []
        live = self._live_sched()
        for i, (start, code) in enumerate(live):
            end = live[i + 1][0] if i + 1 < len(live) else None
            out.append((code, start, end))
        if self.pending_t is not None:
            code = self.pending_t[1]
            if all(code != c for c, _, _ in out):
                out.append((code, None, None))
        return out

    def candidate_tick(self, code: int, index_bits: int, latest: int):
        """12.2.1 step 2 for one T: (tick or None, reason)."""
        k_i = self.k.k_i
        n = (latest >> code) - (self.b >> code)
        if n >= (1 << k_i):
            return None, "span"
        step = 1 << code
        t = (self.b // step + 1) * step               # smallest grid tick > b
        idx = t >> code
        t += (((index_bits - idx) % (1 << k_i)) << code)
        if t > latest:
            return None, "late"
        return t, ""

    def checkpoint_candidates(self, dec, arrival: int):
        """Every candidate the pinned generator tries for a checkpoint page,
        in order: [(T code, tick, epoch, accumulator unwrapped)], and the
        reasons the T codes that gave no tick gave none."""
        latest = self.latest_tick(arrival)
        reasons = []
        ticks = []
        for code, start, end in self.t_candidates():
            t, why = self.candidate_tick(code, dec.index_bits, latest)
            if t is not None and ((start is not None and t < start) or
                                  (end is not None and t >= end)):
                t, why = None, "outside its schedule"
            if t is None:
                reasons.append(why)
            else:
                ticks.append((code, t))
        cands = []
        for code, t in ticks:
            e1 = epoch_at_or_after(self.epoch_base_at(t), dec.epoch_bits,
                                   self.k.k_e)
            e2 = (e1 + (1 << self.k.k_e)) % U16
            a1 = self.a_b + ((dec.accumulator_bits - self.a_b)
                             % (1 << self.k.k_a))
            a2 = a1 + (1 << self.k.k_a)
            gap = (t - self.t_a) * self.c64_per_tick
            accs = [a1]
            if below_bound(self.p, self.cls, a2 - self.a_b, gap):
                accs.append(a2)
            for e in (e1, e2):
                for a in accs:
                    cands.append((code, t, e, a))
        return cands, reasons, ticks, latest

    def ble_checkpoint_candidates(self, dec: BLECheckpoint, arrival: int):
        """Exact-field BLE carriage makes the pinned candidate set a singleton."""
        latest = self.latest_tick(arrival)
        if latest is None or dec.tick > latest:
            return [], ["late"], [], latest
        if dec.tick <= self.b or dec.tick % (1 << dec.t_code):
            return [], ["outside its schedule"], [], latest
        if not any(c == dec.t_code and (start is None or dec.tick >= start)
                   and (end is None or dec.tick < end)
                   for c, start, end in self.t_candidates()):
            return [], ["outside its schedule"], [], latest
        accum = self.a_b + ((dec.accumulator - self.a_b) % U32)
        return [(dec.t_code, dec.tick, dec.epoch, accum)], [], [
            (dec.t_code, dec.tick)], latest

    def _checkpoint(self, page, dec, arrival) -> Outcome:
        ble_cp = isinstance(dec, BLECheckpoint)
        if not ble_cp and self.wide(arrival):
            return self._wide(page, arrival)
        self.tighten_failed = False
        if ble_cp:
            cands, reasons, ticks, latest = self.ble_checkpoint_candidates(
                dec, arrival)
        else:
            cands, reasons, ticks, latest = self.checkpoint_candidates(dec,
                                                                       arrival)
        if "span" in reasons:
            # R75: no candidate T yields a tick and at least one candidate T
            # has reached its span: re-anchor. V13: also when another T does
            # yield a tick, so that a dropout across a set T whose notices
            # were lost never evaluates (and charges) a genuine new-T page
            # under the old T alone.
            return self._span(page, arrival, latest)
        if not ticks:
            return Outcome("checkpoint", NO_CANDIDATE,
                           reason=",".join(reasons))
        # 12.2.3 two-wrap test on the real accumulator span (V5: the gap is
        # the candidate's own tick less t_A, the largest over the T codes).
        gap = max(t for _, t in ticks) - self.t_a
        gap_c64 = gap * self.c64_per_tick
        if (self.p.bound(self.cls, gap_c64) * gap_c64 >= 2 * U32 * 64 if ble_cp
                else holds_two_wraps(self.p, self.k, self.cls, gap_c64)):
            self._reanchor(arrival, "the gap could hold two wraps")
            return self._buffer(page, arrival)
        tag = dec.tag
        tried = []
        for code, t, e, a in cands:
            mi = pv.CheckpointInput(self.slot, t, code, a % U32, e)
            tried.append([code, t, e, a % U32])
            if ((pv.full_tag(self.keys.k_d2v, mi)[:8] == tag)
                    if ble_cp
                    else pv.ant_tag(self.keys.k_d2v, mi) == tag):
                return self._checkpoint_verified(code, t, e, a, arrival,
                                                 tried)
        return Outcome("checkpoint", FAILED, len(tried), True, tried)

    def wide(self, arrival: int) -> bool:
        """12.2.3: the mapping interval alone is as wide as the index span
        (for the shortest T a candidate could have). V8: then no checkpoint
        is evaluated at all, not only one whose gap reached the span: with
        D_hi that far ahead, a page older than the base resolves one index
        wrap late and would fail, charging an honest page."""
        width = self.mapping.width_us(arrival)
        if width is None:
            return False
        code = min(c for c, _, _ in self.t_candidates())
        return width >= ((1 << self.k.k_i) << code) * self.us_per_tick

    def _wide(self, page, arrival) -> Outcome:
        """A fresh statement changes nothing and would loop: tighten with a
        keepalive (once per newly verified echo, buffering meanwhile), else
        the page is not evaluated and the interval is "resolution not
        met"."""
        if self.tighten is None and not self.tighten_failed:
            self.tighten = arrival
            self._note(arrival, "tighten", self.mapping.width_us(arrival))
            self._start_buffering("tighten", arrival)
            return self._buffer(page, arrival)
        if self.tighten is not None:
            return self._buffer(page, arrival)
        # V8, L5: "resolution not met" applies to the intervals this page
        # would have closed, never to the whole ride.
        if self._unresolved(page, arrival, "mapping as wide as the span"):
            self.unresolved_pages += 1
        return Outcome("checkpoint", NO_CANDIDATE,
                       reason=VERDICT_RESOLUTION)

    def _span(self, page, arrival, latest) -> Outcome:
        """No T yields a tick because the gap reached the index span, with
        a mapping narrower than the span: re-anchor and buffer (12.2.3)."""
        self._reanchor(arrival, "the gap reached the index span")
        return self._buffer(page, arrival)

    def _checkpoint_verified(self, code, t, e, a, arrival, tried) -> Outcome:
        self.b = self.t_a = t
        self.a_b = a
        self.e_b = e
        self.any_checkpoint = True
        cp = Checkpoint(t, a % U32, e, code, arrival)
        self.checkpoints.append(cp)
        # 12.2.5: the tick's boundary was latched no earlier than B(t) and
        # sent after; its arrival bounds the mapping from above.
        self.mapping.add_upper(arrival - t * self.us_per_tick, arrival)
        self._check_mapping(arrival)
        if self.pending_t is not None:
            counter, new = self.pending_t
            if code == new and new != self.t_at(t):
                # Cleared by event 2: a checkpoint under the new T.
                self.pending_t = None
                self.confirmed_wo_notice = counter
                self.t_sched = [(t, new)]
                self._note(arrival, "set T confirmed by a checkpoint", counter)
            elif code != new and self._old_t_proves(counter, new, t):
                self.pending_t = None
                self._note(arrival, "set T unconfirmed cleared (event 3)",
                           counter)
        self._drop_old_sched()
        if self.last_statement_epoch is not None and \
                epoch_above(e, self.last_statement_epoch) and \
                not any(not epoch_above(e, ep) for ep, _ in
                        self.state_notices if epoch_above(
                            ep, self.last_statement_epoch)):
            # 12.2.3: a new epoch seen without its notice is fetched for.
            self._request_fetch("settings", arrival)
            self._note(arrival, "epoch without a notice", e)
        return Outcome("checkpoint", VERIFIED, len(tried), False, tried,
                       {"tick": t, "accumulator": a % U32, "epoch": e,
                        "t_code": code})

    def _old_t_proves(self, counter: int, new: int, tick: int) -> bool:
        """12.1.10 event 3: an old-T checkpoint at a tick more than one
        new-T interval after the device time in a verified echo for a
        keepalive sent after the set T."""
        for c, d in self.echo_time.items():
            if c > counter and self.sent[c].kind == "keepalive" and \
                    tick * self.c64_per_tick > d + (self.c64_per_tick << new):
                return True
        return False

    # ── 12.2.1 notices ────────────────────────────────────────────────────

    def notice_tick(self, bits: int, arrival: int) -> int:
        """The unique full tick congruent to the k_n bits in
        (L + 8 - 2^k_n, L + 8]."""
        return latest_congruent(self.latest_tick(arrival) + 8, bits,
                                self.k.k_n)

    def _state_notice(self, page, dec, arrival) -> Outcome:
        f = dec.fields
        eff = self.notice_tick(f["eff_tick_bits"], arrival)
        if not 0 <= eff < U32:  # V12
            return Outcome("state", NOT_EVALUATED, reason="no such tick")
        # R78 (c5d8ae09): a notice effective at or before t_A resolves in
        # [e_b - 63, e_b] (a late copy is never 64 too high); otherwise in
        # [e_b - 32, e_b + 31].
        lo = self.e_b - 63 if eff <= self.t_a else self.e_b - 32
        epoch = epoch_in_window(lo % U16, f["epoch_bits"], self.k.k_s)
        mi = pv.StateInput(self.slot, eff, epoch)
        tried = [[eff, epoch]]
        if pv.ant_tag(self.keys.k_d2v, mi) != dec.tag:
            return Outcome("state", FAILED, 1, True, tried)
        if (epoch, eff) not in self.state_notices:
            self.state_notices.append((epoch, eff))
        # 12.2.4: after a verified state notice the server fetches a fresh
        # statement; until one verifies the span is "changed, settings
        # pending".
        self._request_fetch("settings", arrival)
        return Outcome("state", VERIFIED, 1, False, tried,
                       {"epoch": epoch, "eff_tick": eff})

    def t_change_counters(self) -> list:
        """12.2.1: the pending set T's counter; the counter of the most
        recent set T a checkpoint confirmed while its notice never verified;
        0 while the start notice has not verified."""
        out = []
        if self.pending_t is not None:
            out.append(self.pending_t[0])
        if self.confirmed_wo_notice is not None:
            out.append(self.confirmed_wo_notice)
        if not self.start_verified:
            out.append(0)
        return out

    def _t_change_notice(self, page, dec, arrival) -> Outcome:
        f = dec.fields
        eff = self.notice_tick(f["eff_tick_bits"], arrival)
        if not 0 <= eff < U32:
            return Outcome("t_change", NOT_EVALUATED, reason="no such tick")
        if f["end_reason"]:
            counters = [pv.COUNTER_TERMINAL]
            kind = "terminal"
        else:
            counters = self.t_change_counters()
            kind = "t_change"
        tried = []
        for counter in counters:
            try:
                mi = pv.TChangeInput(self.slot, eff, f["granted_t_code"],
                                     f["refused"], f["end_reason"], counter)
            except pv.MalformedError:
                continue                     # V12: no such notice exists
            tried.append([eff, counter])
            if pv.ant_tag(self.keys.k_d2v, mi) == dec.tag:
                return self._t_change_verified(mi, arrival, tried)
        if not tried:
            return Outcome(kind, NOT_EVALUATED,
                           reason="no candidate counter")
        return Outcome(kind, FAILED, len(tried), True, tried)

    def _t_change_verified(self, mi, arrival, tried) -> Outcome:
        detail = {"eff_tick": mi.eff_tick, "counter": mi.counter,
                  "granted_t_code": mi.granted_t_code,
                  "refused": mi.refused, "end_reason": mi.end_reason}
        if mi.end_reason:
            self.state = "ended"
            if mi.end_reason == pv.END_F_DEV:
                self._verdict(arrival, VERDICT_DENIED,
                              "terminal notice: F_dev reached")
            else:
                self._verdict(arrival, VERDICT_ENDED,
                              "terminal notice %d" % mi.end_reason)
            return Outcome("terminal", VERIFIED, len(tried), False, tried,
                           detail)
        if mi.counter == 0:
            self.start_verified = True
            c = self.t_sched[0][1] if len(self.t_sched) == 1 else None
            if mi.granted_t_code != c:
                # V6: a start notice whose T differs from the signed one
                # moves nothing.
                self._note(arrival, "start notice T differs",
                           mi.granted_t_code)
            elif not self.any_checkpoint:
                nb = mi.eff_tick - (1 << c)
                if nb > self.b:
                    self.b = nb
            return Outcome("start", VERIFIED, len(tried), False, tried,
                           detail)
        if self.confirmed_wo_notice is not None:
            # "until a later T-change notice verifies"
            self.confirmed_wo_notice = None
        self._confirm(mi.counter)
        if self.pending_t is not None and mi.counter == self.pending_t[0]:
            self.pending_t = None
            if mi.refused:
                self.t_refused.add(mi.counter)
            else:
                # V4: the code the device granted, from its effective tick.
                self.t_sched = [x for x in self._live_sched()
                                if x[0] < mi.eff_tick]
                if not self.t_sched:
                    self.t_sched = [(0, self.t_at(self.b))]
                self.t_sched.append((mi.eff_tick, mi.granted_t_code))
        return Outcome("t_change", VERIFIED, len(tried), False, tried, detail)

    def _echo(self, page, dec, arrival) -> Outcome:
        f = dec.fields
        counters = [c for c in self._last_eight()
                    if c % (1 << self.k.k_c) == f["counter_bits"]]
        if not counters:
            return Outcome("echo", NOT_EVALUATED, reason="no such counter")
        counter = counters[-1]
        sent = self.sent[counter]
        if sent.kind not in ("keepalive", "close"):    # V11: not a release
            return Outcome("echo", NOT_EVALUATED,
                           reason="counter is a %s" % sent.kind)
        d = latest_congruent(self.mapping.d_hi(arrival),
                             f["device_time_bits"], self.k.k_d)
        mi = pv.EchoInput(self.slot, counter, d % U32)
        tried = [[counter, d % U32]]
        if pv.ant_tag(self.keys.k_d2v, mi) != dec.tag:
            return Outcome("echo", FAILED, 1, True, tried)
        self.verified_echoes += 1
        self.echo_time[counter] = d
        self._confirm(counter)
        # 12.2.5: the echoed time lies between the counter's first send and
        # the echo's arrival.
        self.mapping.add_lower(sent.first_send - d * US_PER_C64,
                               sent.first_send)
        self.mapping.add_upper(arrival - d * US_PER_C64, arrival)
        self._check_mapping(arrival)
        out = Outcome("echo", VERIFIED, 1, False, tried,
                      {"counter": counter, "device_time": d % U32})
        if sent.kind == "close":
            if self.held_finals:
                self.released_finals.extend(self.held_finals)
                self.held_finals = []
                self.held_final_set = set()
            self._recheck_close(arrival)
        return out

    def _final(self, page, dec, arrival) -> Outcome:
        if self.close_counter is None:
            return Outcome("final", NOT_EVALUATED, reason="no close sent")
        d = self.echo_time.get(self.close_counter)
        if d is None:
            # Security M1: held pages are capped like the buffer and found
            # by a set, so a flood of forged finals costs O(1) each.
            if page not in self.held_final_set:
                if len(self.held_finals) >= self.p.buffer_pages:
                    old = self.held_finals.pop(0)
                    self.held_final_set.discard(old[1])
                    self.dropped_pages += 1
                self.held_finals.append((arrival, page))
                self.held_final_set.add(page)
            return Outcome("final", HELD,
                           reason="waits for the close's echo")
        if holds_two_wraps(self.p, self.k, self.cls,
                           d - self.t_a * self.c64_per_tick):
            # R82: more than two wraps after t_A neither A1 nor A2 can be
            # the device's value: "resolution not met" for the finish,
            # never a charge.
            self._unresolved(page, arrival, "finish beyond two wraps")
            return Outcome("final", NOT_EVALUATED,
                           reason=VERDICT_RESOLUTION)
        f = dec.fields
        close_tick = d // self.c64_per_tick
        epoch = epoch_in_window(self.epoch_base_at(close_tick),
                                f["epoch_bits"], self.k.k_f)
        a1 = self.a_b + ((f["accumulator_bits"] - self.a_b)
                         % (1 << self.k.k_a))
        a2 = a1 + (1 << self.k.k_a)
        accs = [a1]
        if below_bound(self.p, self.cls, a2 - self.a_b,
                       d - self.t_a * self.c64_per_tick):
            accs.append(a2)
        tried = []
        for a in accs:
            mi = pv.FinalInput(self.slot, self.close_counter, d % U32,
                               a % U32, epoch)
            tried.append([self.close_counter, d % U32, a % U32, epoch])
            if pv.ant_tag(self.keys.k_d2v, mi) == dec.tag:
                self.final = {"device_time": d, "accumulator": a % U32,
                              "accumulator_unwrapped": a, "epoch": epoch,
                              "arrival": arrival}
                self.mapping.add_upper(arrival - d * US_PER_C64, arrival)
                self._check_mapping(arrival)
                self._recheck_close(arrival)
                return Outcome("final", VERIFIED, len(tried), False, tried,
                               dict(self.final))
        return Outcome("final", FAILED, len(tried), True, tried)

    # ── 12.1.11 the close ─────────────────────────────────────────────────

    def on_close_object(self, obj: bytes, arrival: int) -> trust.StatementResult:
        """The signed close, complete: verified under the device key with
        the opening-statement hash, then checked against the opening
        statement, the close's verified echo and the final page (12.1.11,
        R79). Not evaluated before the opening statement verified (L2), on
        a session already denied or with a clock fault (R79), or once
        verified."""
        if self.opening is None:
            return trust.StatementResult(False, ("no-opening-statement",))
        if self.denied or self.clock_fault:
            # R79: not evaluated, so it takes no verdict. L7: its signature
            # alone is checked so that the server may still release the
            # slot (the device frees it only on the release).
            res = trust.check_statement(self.cert, self.serving,
                                        pv.STATEMENT_CLOSE, obj,
                                        open_hash=self.open_hash)
            if res.valid and self.close_counter is not None:
                self.close_signed = True
            return trust.StatementResult(False, ("session-denied",))
        if self.close is not None:
            return trust.StatementResult(False, ("close-already-verified",))
        res = trust.check_statement(self.cert, self.serving,
                                    pv.STATEMENT_CLOSE, obj,
                                    open_hash=self.open_hash)
        problems = list(res.reasons)
        if res.valid:
            problems += self.close_problems_of(res.statement, arrival)
        self.close_problems = problems
        if problems:
            self._note(arrival, "close refused", problems)
            return trust.StatementResult(False, tuple(problems), (),
                                         res.subtype, res.negative,
                                         res.statement, res.statement_hash)
        self.close = res
        self.close_signed = True
        self.state = "closed"
        self.close_hold_until = arrival + CLOSE_HOLD_US
        self._verdict(arrival, VERDICT_CLOSED, "")
        self._maybe_end_closed(arrival)
        self._note(arrival, "close verified",
                   (res.statement.manifest.tick,
                    res.statement.manifest.accumulator))
        return res

    def _recheck_close(self, at) -> None:
        """A close verified before its echo or final page: when they verify,
        they must agree with it; a disagreement denies (a genuine device
        never produces one)."""
        if self.close is None:
            return
        problems = self.close_problems_of(self.close.statement, None)
        if problems:
            self.close_problems = problems
            self._note(at, "close disagrees", problems)
            self._verdict(at, VERDICT_DENIED, "close disagrees: %s"
                          % ", ".join(problems))

    def close_problems_of(self, st: pv.CloseStatement, arrival) -> list:
        m, tail = st.manifest, st.tail
        om = self.opening.manifest
        out = []
        if self.close_counter is None:
            out.append("no close was sent")                         # R79
        if tail.slot != self.slot:
            out.append("close slot")
        if m.boot_counter != om.boot_counter:
            out.append("close boot counter")
        if m.statement_counter <= om.statement_counter or \
                m.statement_counter <= (self.statement_counter or 0):
            out.append("close statement counter")                   # R79
        if m.settings.first_affected_tick > m.tick + 1:
            out.append("close first affected tick")
        if om.vouch & ~tail.vouch_since_open:
            out.append("close vouch since open")
        if tail.close_device_time // self.c64_per_tick != \
                m.tick % (U32 // self.c64_per_tick):
            out.append("close tick and device time")
        d = self.echo_time.get(self.close_counter) \
            if self.close_counter is not None else None
        if d is not None and tail.close_device_time != d % U32:
            out.append("close device time differs from its echo")
        if self.final is not None:
            if m.accumulator != self.final["accumulator"]:
                out.append("close accumulator differs from the final page")
            if m.settings.epoch != self.final["epoch"]:
                out.append("close epoch differs from the final page")
        if self.checkpoints and \
                (m.tick - self.checkpoints[-1].tick) % U32 >= (1 << 31):
            out.append("close tick before the last checkpoint")
        if self.checkpoints and (m.accumulator - self.checkpoints[-1]
                                 .accumulator) % U32 >= (1 << 31):
            out.append("close accumulator below the last checkpoint")  # R79
        if arrival is not None:
            d_hi = self.mapping.d_hi(arrival)
            if d_hi is not None and m.tick * self.c64_per_tick > d_hi:
                out.append("close tick past D_hi")                  # R79
        low, high = tail.dev_norm_low, tail.dev_norm_high
        for dn in (om.settings.dev_norm, m.settings.dev_norm):      # R79
            if dn != pv.DEV_NORM_UNAVAILABLE and \
                    (low == pv.DEV_NORM_UNAVAILABLE or not low <= dn <= high):
                out.append("close dev_norm range excludes %d" % dn)
        return out

    # ── results ───────────────────────────────────────────────────────────

    def ride_total(self):
        """Energy from the opening statement to the close (12.1.11: the
        ECDSA-anchored ride total), modulo 2^32; None without a close."""
        if self.close is None:
            return None
        return (self.close.statement.manifest.accumulator
                - self.opening.manifest.accumulator) % U32

    def summary(self, now: int) -> dict:
        return {
            "state": self.state, "slot": self.slot,
            "verdicts": [[v[0], v[1]] for v in self.verdicts],
            "checkpoints": [c.to_obj() for c in self.checkpoints],
            "f_used": self.f_used, "r_used": self.budget.used,
            "confirmed": self.confirmed, "next_counter": self.next_counter,
            "final": None if self.final is None else
            [self.final["device_time"] % U32, self.final["accumulator"],
             self.final["epoch"]],
            "close_verified": self.close is not None,
            "dropped": self.dropped_pages,
            "unresolved": self.unresolved_pages,
            "unresolved_intervals": [[a, w] for a, w in self.unresolved],
            "unresolved_overflow": self.unresolved_overflow,
            "finish": self.finish(),
            "verdict": self.verdict(),
            "mapping": self.mapping.to_obj(now),
        }


def _is_checkpoint_page(page: bytes) -> bool:
    return ((len(page) == 8 and page[0] == pv.PAGE_SESSION and
             not page[1] & 0x80) or (len(page) == 21 and page[0] == 1))


def _is_t_change_page(page: bytes) -> bool:
    """A type-1 notice that is not terminal: only these can be the start
    notice (end_reason bits 16..14 of V are zero)."""
    if len(page) != 8 or page[0] != pv.PAGE_SESSION or not page[1] & 0x80:
        return False
    if (page[1] >> 4) & 3 != pv.NOTICE_T_CHANGE:
        return False
    value = ((page[1] & 0x0F) << 16) | page[2] | (page[3] << 8)
    return (value >> 14) & 7 == 0


def _is_echo_page(page: bytes) -> bool:
    return len(page) == 8 and page[0] == pv.PAGE_SESSION and \
            bool(page[1] & 0x80) and (page[1] >> 4) & 3 == pv.NOTICE_ECHO


def _is_final_page(page: bytes) -> bool:
    return len(page) == 8 and page[0] == pv.PAGE_SESSION and \
        bool(page[1] & 0x80) and (page[1] >> 4) & 3 == pv.NOTICE_FINAL


def _page_kind(page: bytes) -> str:
    if len(page) == 21 and page[0] == 1:
        return "checkpoint"
    if _is_checkpoint_page(page):
        return "checkpoint"
    if len(page) == 8 and page[0] == pv.PAGE_SESSION:
        return ("state", "t_change", "echo", "final")[(page[1] >> 4) & 3]
    return "page"


# ── One device: sessions by slot ───────────────────────────────────────────


class DeviceVerifier:
    """Routes a device's pages to its sessions by the slot bit. Before an
    opening statement names its slot, pages go to every opening session's
    buffer; on replay a session ignores another slot's pages at no cost."""

    def __init__(self, budget: EntrantBudget, carriage: Carriage | None = None):
        self.budget = budget
        self.carriage = carriage
        self.sessions = []

    def add(self, session: VerifierSession) -> VerifierSession:
        session.budget = self.budget
        # An explicit carriage is trusted verifier configuration, fixed for
        # the session. Otherwise preserve the session's constructor choice.
        if self.carriage is not None:
            session.k = self.carriage
            session.c64_per_tick = self.carriage.c64_per_tick
            session.us_per_tick = US_PER_C64 * session.c64_per_tick
        self.sessions.append(session)
        return session

    def on_page(self, page: bytes, arrival: int) -> list:
        page = bytes(page)
        ble_cp = len(page) == 21 and page[0] == 1
        if not ble_cp and (len(page) != 8 or page[0] != pv.PAGE_SESSION):
            return []
        slot = page[1] if ble_cp else (page[1] >> 6) & 1
        live = [s for s in self.sessions
                if s.state in ("opening", "active", "closed")
                and not s.denied and not s.clock_fault]
        active = [s for s in live if s.state == "active" and s.slot == slot]
        for s in live:
            if active and s.state == "closed" and s.slot == slot:
                # Fix round 2: a successor in the slot ends a closed session.
                s.end("a successor opened in its slot", arrival)
            elif s.state == "closed":
                s._hold_check(arrival)                 # R85
        if active:
            return active[-1].on_page(page, arrival)
        for s in live:
            if s.slot == slot and s.closed_wants(page):
                return s.on_page(page, arrival)
        # R85: a page the closed session does not want falls through to the
        # opening sessions, so a successor's start notice is not swallowed.
        out = []
        for s in live:
            if s.state == "opening":
                out.extend(s.on_page(page, arrival))
        return out
