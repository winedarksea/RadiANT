#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Reference scorer: scored watts from forwarded legacy ANT+ pages.

The race server compares two streams that must come from components written
and run apart: the verifier's authenticated energy, and the scored watts a
game would have credited. This is the second one. It reads the relay's
forwarded legacy pages (docs/radiant-provenance-spec.md 12.4.3), derives watts from
them the way a game does, and writes the scored feed (12.4.4) the race server
takes over a server-side input it configures and authenticates.

    python tools/ant_race_scorer.py --channel 4660,11,5 \\
        --method instantaneous --entrant E17 --issued tokens.json \\
        < pages.jsonl > feed.jsonl

INDEPENDENCE. This module shares no code path with the verifier, the device
model, the race server, the relay or any provenance codec. It imports nothing
named `ant_provenance*`, `ant_race_server`, `ant_race_relay` or `prov_spike`,
directly or through any module in tools/. tools/test_ant_race_scorer.py
holds every module the scorer can reach to a fixed per-file list of imports
and fails on dynamic loading, both from the source and at run time; it guards
against accidental coupling to verifier code, not against an adversarial
author. The only tools/ modules reached are ant_pages.py, the generic ANT+
page codec, and radiant_crypto.py, which ant_pages loads for an unrelated
telemetry check: the one module the scorer shares with other tools,
allow-listed by name in that test.

THE FINISH LINE (R167 (d)). The accumulated method may average over a
relay silence of up to its 20 s horizon, but never across the entrant's
finish line, where it keeps only the hold horizon: an average spanning the
line would back-fill effort from beyond it into the race. The scorer cannot
see the line, so this works only if the platform tells it: call
`Scorer.finish_line(t)` with the crossing on the server clock as soon as it
is known (the simulator does, at the finish). The command line takes it as
`--finish-ms` for scoring a recorded ride offline; a live command-line feed
has no input for it yet (TODO.md). Without the call the 20 s horizon applies
across the line as well.

WHAT IS SCORED, AND WHO DECIDES. The channel to score is configuration
(`--channel dev,type,tt`), never stream content: the relay's pages are
unjudged and the channel each one names is whatever the relay says. The feed
always declares itself "reference live scoring feed"; the origin fields of a
receipt are set by the server's configuration of the input, and this scorer
neither reads nor writes them.

- Bicycle Power (device type 0x0B): page 0x10, Standard Power Only.
- FE-C (device type 0x11): page 25 (0x19), Specific Trainer Data. A page whose
  instantaneous power is 0x0FFF (invalid, which condemns the accumulator too)
  is a lost page, and in accumulated mode it also discards the accumulator
  baseline; the next valid page is the new baseline even if its event count
  repeats.

Every other page on the scored channel, and every page on another channel, is
ignored and counted.

A FRESH VALUE is a power page whose update event count differs from the
previous power page's on the channel (R29). A page repeating its event count
carries nothing new (a crank-event meter repeats its last page while
coasting), so the scorer keeps holding, however long the coast lasts.

HOLDING (12.4.4; rulings R27, R36: reference behaviour, not an allowance). A
value is fresh for one channel period after its arrival (`--fresh-ms`,
default 250 ms). A next fresh value arriving within that period plus a jitter
tolerance (`--jitter-ms`, provisional policy, default 25 % of the period)
continues the fresh span with no held sample between. Otherwise the scorer
holds the value from the end of its fresh period, marked `fresh: false`, for
at most the hold limit (`--hold-ms`, 2,000 ms), and then scores 0 W, still
`fresh: false`. On FE-C instantaneous the scheduled slot-3 gaps are therefore
held samples, as expected.

TWO METHODS (`--method`), stated in the feed record:

- instantaneous (what most games do): each fresh value is scored from its
  arrival onward, fresh, then held, then 0 W, as above.
- accumulated (R28): each fresh value's average since the previous fresh
  value, (delta accumulated power) / (delta event count), modulo 65536 and
  256, rounded to the nearest watt, is scored back over the span between the
  two arrivals, marked fresh: the accumulator carries what was lost inside the
  span. A span longer than one period plus the hold limit, or one whose
  baseline was lost, gets the same hold as instantaneous mode, from the
  baseline's arrival: the last average fresh for one period, then held for at
  most the hold limit, then 0 W. The horizon also keeps the deltas
  unambiguous: a few events pass in 2.25 s, far from either counter's wrap.

Samples cover the server's time line contiguously from the first fresh value
on, so the scored energy is the sum of w * dt. Fresh samples are written once
their end is known. Held and 0 W samples are written as the scorer's own clock
passes them, in pieces of at most one period, so they flow during a relay
silence (R36); the command line wakes on an idle timeout to do this.

TIME. Every record is stamped on arrival with the race server's monotonic
clock in milliseconds: this host's monotonic clock plus `--clock-offset-ms`
(0 on the server's own host; 12.4.3). An offset that would put a stamp below
0 is refused. The relay's `rt` is never read.

CONNECTIONS (12.4.1, 12.4.3; R30, R35). The scorer serves one entrant; its
scoring and hold state belong to the entrant. `--issued` is the race server's
issued set, a JSON object mapping each connection token (hex, at least 128
bits) to its entrant. Records arrive on numbered connections. A `hello` is
accepted only with `v` 1, role `legacy`, and a token issued to this scorer's
entrant; it binds its connection, replacing any previously bound one, and
starts a new sequence space. A refused hello (unknown token, another
entrant's, wrong role or version) changes nothing: an existing binding and its
sequence space stay as they were. Pages on a connection that is not bound are
dropped. A reconnect writes no second feed record. The token is a secret: the
transport that delivers this stream (stdin here, a single connection) must be
the TLS connection's plaintext side, terminated by whatever launches the
scorer.

INPUT HANDLING. Records are processed in arrival order. A page whose `seq` is
not above the last processed on the bound connection is dropped and counted
out of order; a jump is counted as relay-side loss. Malformed records (bad
JSON or UTF-8, a duplicate key at any level, nesting too deep to parse, a
missing or ill-typed field, `p` not 16 hex digits, a field out of range, an
unknown `rec`, a line over 4,096 bytes) are dropped and counted; they do not
advance `seq`. Unknown keys are ignored at every level (R34). The counts go to
stderr at the end; the feed schema has no record for them.

Standard library only.
"""

from __future__ import annotations

import argparse
import dataclasses
import hmac
import json
import os
import queue
import re
import sys
import threading
import time
from typing import Callable, Hashable, Mapping, Optional

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

import ant_pages  # noqa: E402

DECLARED = "reference live scoring feed"
FEED_VERSION = 1
HELLO_VERSION = 1
HELLO_ROLE = "legacy"
DEFAULT_HOLD_MS = 2000
DEFAULT_FRESH_MS = 250          # one channel period (8182 or 8192 / 32768 s)
DEFAULT_JITTER_PCT = 25         # provisional policy (R36)
MIN_TOKEN_HEX = 32              # 128 bits
MIN_FRESH_MS = 10               # configuration bounds: a period of 10 ms to
MAX_FRESH_MS = 60_000           # 60 s, a hold of at most one hour
MAX_HOLD_MS = 3_600_000

METHOD_INSTANTANEOUS = "instantaneous"
METHOD_ACCUMULATED = "accumulated"
METHODS = (METHOD_INSTANTANEOUS, METHOD_ACCUMULATED)

TYPE_BPWR = ant_pages.BPWR_DEVICE_TYPE     # 0x0B
TYPE_FEC = ant_pages.FEC_DEVICE_TYPE       # 0x11

# The power page scored on each device type.
POWER_PAGE = {
    TYPE_BPWR: ant_pages.PAGE_POWER_STANDARD,   # 0x10
    TYPE_FEC: ant_pages.PAGE_FEC_TRAINER,       # 0x19
}

MAX_LINE_BYTES = 4096
# Lines waiting for the scorer: past this the reader stops reading and the
# relay's connection holds the pages back. About 17 minutes at 4 Hz, so a
# slow consumer does not delay an arrival stamp. A consumer of the scored
# feed that stalls for longer also stops the relay feeding this scorer: its
# send blocks, and with it its radio and its pages to the race server.
LINES_MAX = 4096
U32_MAX = 0xFFFFFFFF
INF = float("inf")
_HEX16 = re.compile(r"[0-9A-Fa-f]{16}")
_HEX = re.compile(r"(?:[0-9A-Fa-f]{2})+")


@dataclasses.dataclass(frozen=True)
class Channel:
    """A channel as 12.4 writes it: device number, device type without the
    pairing bit, transmission type."""

    dev: int
    type: int
    tt: int

    def to_json(self) -> dict:
        return {"dev": self.dev, "type": self.type, "tt": self.tt}


def _is_int(x) -> bool:
    return isinstance(x, int) and not isinstance(x, bool)


def parse_channel_obj(obj) -> Optional[Channel]:
    """A 12.4 channel object, or None when it is not one. Unknown keys are
    ignored (R34)."""
    if not isinstance(obj, dict):
        return None
    dev, typ, tt = obj.get("dev"), obj.get("type"), obj.get("tt")
    if not (_is_int(dev) and _is_int(typ) and _is_int(tt)):
        return None
    if not (0 <= dev <= 0xFFFF and 0 <= typ <= 0x7F and 0 <= tt <= 0xFF):
        return None
    return Channel(dev, typ, tt)


def parse_channel_arg(text: str) -> Channel:
    """`dev,type,tt` from the command line, decimal or 0x-prefixed."""
    parts = text.split(",")
    if len(parts) != 3:
        raise ValueError("channel is dev,type,tt")
    ch = parse_channel_obj({k: int(v.strip(), 0)
                            for k, v in zip(("dev", "type", "tt"), parts)})
    if ch is None:
        raise ValueError("channel field out of range (type without the "
                         "pairing bit)")
    return ch


# Equipment class values from the verifier's platform interface (§12.1.4).
METHOD_BY_CLASS = {1: METHOD_ACCUMULATED, 2: METHOD_INSTANTANEOUS}
DEFAULT_ACCUMULATED_HORIZON_MS = 20_000


@dataclasses.dataclass(frozen=True)
class ScorerConfig:
    channel: Channel
    method: str
    entrant: str
    issued: Mapping[str, str]           # token hex -> entrant
    hold_ms: int = DEFAULT_HOLD_MS
    fresh_ms: int = DEFAULT_FRESH_MS
    jitter_ms: Optional[int] = None     # None: DEFAULT_JITTER_PCT of fresh_ms
    clock_offset_ms: int = 0
    accumulated_horizon_ms: Optional[int] = DEFAULT_ACCUMULATED_HORIZON_MS

    @classmethod
    def for_source(cls, channel, equipment_class, entrant, issued, **kwargs):
        """Use the class from an authenticated opening or certificate."""
        if equipment_class not in METHOD_BY_CLASS:
            raise ValueError("scoring requires an authenticated power device class")
        return cls(channel, METHOD_BY_CLASS[equipment_class], entrant,
                   issued, **kwargs)

    def __post_init__(self):
        if self.channel.type not in POWER_PAGE:
            raise ValueError(f"cannot score device type {self.channel.type}: "
                             "only Bicycle Power (11) and FE-C (17)")
        if self.method not in METHODS:
            raise ValueError(f"method must be one of {METHODS}")
        if not isinstance(self.entrant, str) or not self.entrant:
            raise ValueError("entrant must be a non-empty string")
        if not _is_int(self.hold_ms) or \
                not 0 < self.hold_ms <= MAX_HOLD_MS:
            raise ValueError(f"hold_ms must be 1..{MAX_HOLD_MS}")
        if not _is_int(self.fresh_ms) or \
                not MIN_FRESH_MS <= self.fresh_ms <= MAX_FRESH_MS:
            raise ValueError(
                f"fresh_ms must be {MIN_FRESH_MS}..{MAX_FRESH_MS}")
        if self.jitter_ms is not None and (
                not _is_int(self.jitter_ms) or
                not 0 <= self.jitter_ms <= self.hold_ms):
            raise ValueError("jitter_ms must be 0..hold_ms")
        if not _is_int(self.clock_offset_ms):
            raise ValueError("clock_offset_ms must be an integer")
        if self.accumulated_horizon_ms is not None and (
                not _is_int(self.accumulated_horizon_ms) or
                self.accumulated_horizon_ms <= 0):
            raise ValueError("accumulated_horizon_ms must be positive")
        if not isinstance(self.issued, Mapping):
            raise ValueError("issued must map token to entrant")
        for tok, ent in self.issued.items():
            if not isinstance(tok, str) or not _HEX.fullmatch(tok) or \
                    len(tok) < MIN_TOKEN_HEX or not isinstance(ent, str):
                raise ValueError("issued tokens are hex of at least 128 bits, "
                                 "each mapped to an entrant id")
        if self.entrant not in self.issued.values():
            raise ValueError(f"no token issued to entrant {self.entrant!r}")
        if len({t.lower() for t in self.issued}) != len(self.issued):
            raise ValueError("a token appears twice in the issued set")

    @property
    def tolerance_ms(self) -> int:
        if self.jitter_ms is not None:
            return self.jitter_ms
        return self.fresh_ms * DEFAULT_JITTER_PCT // 100

    @property
    def horizon_ms(self) -> int:
        """From a value's arrival to the start of 0 W."""
        return self.fresh_ms + self.hold_ms

    @property
    def accumulator_span_ms(self) -> int:
        return self.accumulated_horizon_ms or self.horizon_ms


class _Malformed(ValueError):
    pass


def _reject_constant(name):
    raise _Malformed(f"non-finite number {name}")


def _no_duplicate_keys(pairs):
    out = {}
    for k, v in pairs:
        if k in out:
            raise _Malformed(f"duplicate key {k!r}")
        out[k] = v
    return out


def _loads(line) -> object:
    """Parse one record; every failure, whatever its kind (a RecursionError
    from deep nesting included), is a malformed record."""
    try:
        if isinstance(line, (bytes, bytearray)):
            if len(line) > MAX_LINE_BYTES:
                raise _Malformed("line too long")
            line = bytes(line).decode("utf-8")
        elif len(line.encode("utf-8", "surrogatepass")) > MAX_LINE_BYTES:
            raise _Malformed("line too long")
        return json.loads(line, parse_constant=_reject_constant,
                          object_pairs_hook=_no_duplicate_keys)
    except _Malformed:
        raise
    except Exception as e:      # noqa: BLE001 - any parse failure
        raise _Malformed(type(e).__name__) from None


def monotonic_ms() -> int:
    return time.monotonic_ns() // 1_000_000


class Scorer:
    """One entrant's scorer: records in on numbered connections, feed records
    out through `emit`.

    `clock` returns this host's monotonic milliseconds; the configured clock
    offset is added to place records on the race server's clock. Callers that
    already hold a server-clock stamp pass it as `now` instead.
    """

    def __init__(self, config: ScorerConfig, emit: Callable[[dict], None],
                 clock: Callable[[], int] = monotonic_ms):
        self.cfg = config
        self._emit_record = emit
        self._clock = clock
        if clock() + config.clock_offset_ms < 0:
            raise ValueError("clock offset puts the server clock below 0")
        self._started = False
        self._sample_seq = 0
        self._last_now: Optional[int] = None

        # Connection state (12.4.1, 12.4.3, R35): the bound connection and
        # its sequence space.
        self._bound: Optional[Hashable] = None
        self._last_seq = -1

        # Scoring state, the entrant's: survives reconnects.
        self._last_evt: Optional[int] = None
        self._emitted_to: Optional[int] = None
        # instantaneous: arrival and watts of the current value
        self._t_f: Optional[int] = None
        self._w_f = 0
        # accumulated: baseline arrival, (event, accumulator) or None when
        # lost, last average, whether the horizon passed, a pending rebase
        self._t_b: Optional[int] = None
        self._base: Optional[tuple] = None
        self._last_avg: Optional[int] = None
        self._expired = False
        self._rebase = False
        self._finish_ms: Optional[int] = None

        self.stats = {
            "records": 0, "hellos": 0, "hello_refused": 0,
            "token_unknown": 0, "token_other_entrant": 0, "pages": 0,
            "malformed": 0, "no_connection": 0, "out_of_order": 0,
            "relay_lost": 0, "other_channel": 0, "other_page": 0,
            "invalid_power": 0, "repeated_event": 0, "fresh_values": 0,
            "samples": 0,
        }

    # --- output -----------------------------------------------------------

    def feed_record(self) -> dict:
        return {"rec": "feed", "v": FEED_VERSION, "declared": DECLARED,
                "method": self.cfg.method, "entrant": self.cfg.entrant,
                "clock_offset_ms": self.cfg.clock_offset_ms}

    def start(self) -> None:
        if not self._started:
            self._started = True
            self._emit_record(self.feed_record())

    def _sample(self, t0: int, t1: int, w: int, fresh: bool) -> None:
        if t1 <= t0:
            return
        assert t0 == self._emitted_to, "samples must be contiguous"
        self.start()
        self._emit_record({"rec": "sample", "seq": self._sample_seq,
                           "t0": t0, "dt": t1 - t0, "w": int(w),
                           "fresh": bool(fresh),
                           "ch": self.cfg.channel.to_json()})
        self._sample_seq += 1
        self.stats["samples"] += 1
        self._emitted_to = t1

    def _emit_piece(self, start, end, w, fresh, limit, final) -> None:
        """Write the part of [start, end) up to `limit`. A fresh piece goes
        out whole once `limit` reaches its end; a held or 0 W piece goes out
        in one-period pieces on a grid from its start. `final` also writes
        the partial remainder up to `limit`."""
        chunk = INF if fresh else self.cfg.fresh_ms
        s = max(start, self._emitted_to)
        stop = min(end, limit)
        while s < stop:
            e = min(start + ((s - start) // chunk + 1) * chunk, end) \
                if chunk != INF else end
            if e > limit:
                if not final:
                    return
                e = limit
            self._sample(s, int(e), w, fresh)
            s = self._emitted_to

    # --- time -------------------------------------------------------------

    def server_now(self) -> int:
        """The race server's clock now; a transport stamps arrivals with
        it."""
        return self._clock() + self.cfg.clock_offset_ms

    def _stamp(self, now: Optional[int]) -> int:
        if now is None:
            now = self._clock() + self.cfg.clock_offset_ms
        if now < 0:
            raise ValueError("server clock below 0")
        if self._last_now is not None and now < self._last_now:
            now = self._last_now        # a monotonic clock never steps back
        self._last_now = now
        return now

    # --- input ------------------------------------------------------------

    def handle_line(self, line, now: Optional[int] = None,
                    conn: Hashable = 0) -> None:
        """One JSON Lines record from connection `conn`, stamped on
        arrival."""
        now = self._stamp(now)
        self.stats["records"] += 1
        self.start()
        self._advance(now)
        try:
            obj = _loads(line)
            self._handle(obj, now, conn)
        except _Malformed:
            self.stats["malformed"] += 1
        self._advance(now)

    def handle_record(self, obj, now: Optional[int] = None,
                      conn: Hashable = 0) -> None:
        """An already-parsed record (tests, an in-process transport)."""
        now = self._stamp(now)
        self.stats["records"] += 1
        self.start()
        self._advance(now)
        try:
            self._handle(obj, now, conn)
        except _Malformed:
            self.stats["malformed"] += 1
        self._advance(now)

    def malformed(self) -> None:
        """Count a record the transport already knows is malformed."""
        self.stats["records"] += 1
        self.stats["malformed"] += 1

    def _handle(self, obj, now: int, conn: Hashable) -> None:
        if not isinstance(obj, dict):
            raise _Malformed("not an object")
        rec = obj.get("rec")
        if rec == "hello":
            self._hello(obj, conn)
        elif rec == "page":
            self._page(obj, now, conn)
        else:
            raise _Malformed(f"unknown rec {rec!r}")

    def _token_entrant(self, token: str) -> Optional[str]:
        """The entrant the token was issued to, or None. Every issued token
        is compared, in constant time each."""
        found = None
        tok = token.lower().encode()
        for issued, entrant in self.cfg.issued.items():
            if hmac.compare_digest(tok, issued.lower().encode()):
                found = entrant
        return found

    def _hello(self, obj: dict, conn: Hashable) -> None:
        v, role = obj.get("v"), obj.get("role")
        token, relay = obj.get("token"), obj.get("relay")
        if not _is_int(v) or not isinstance(role, str) or \
                not isinstance(token, str) or not isinstance(relay, str) or \
                not _HEX.fullmatch(token):
            raise _Malformed("hello fields")
        entrant = self._token_entrant(token)
        if entrant is None:
            self.stats["token_unknown"] += 1
        elif entrant != self.cfg.entrant:
            self.stats["token_other_entrant"] += 1
        if v != HELLO_VERSION or role != HELLO_ROLE or \
                entrant != self.cfg.entrant:
            self.stats["hello_refused"] += 1
            return                      # the existing binding is untouched
        # The holder of the secret binds this connection, replacing the old
        # one; a new sequence space starts.
        self._bound = conn
        self._last_seq = -1
        self.stats["hellos"] += 1

    def _page(self, obj: dict, now: int, conn: Hashable) -> None:
        seq, p = obj.get("seq"), obj.get("p")
        ch = parse_channel_obj(obj.get("ch"))
        if not _is_int(seq) or not 0 <= seq <= U32_MAX or ch is None or \
                not isinstance(p, str) or not _HEX16.fullmatch(p):
            raise _Malformed("page fields")
        if "rt" in obj:
            rt = obj["rt"]
            if not _is_int(rt) or not 0 <= rt <= U32_MAX:
                raise _Malformed("rt")
        if self._bound is None or conn != self._bound:
            self.stats["no_connection"] += 1
            return
        if seq <= self._last_seq:
            self.stats["out_of_order"] += 1
            return
        self.stats["relay_lost"] += seq - self._last_seq - 1
        self._last_seq = seq
        self.stats["pages"] += 1

        if ch != self.cfg.channel:
            self.stats["other_channel"] += 1
            return
        payload = bytes.fromhex(p)
        if payload[0] != POWER_PAGE[ch.type]:
            self.stats["other_page"] += 1
            return
        if ch.type == TYPE_BPWR:
            d = ant_pages.decode_power_std(payload)
            valid = True
        else:
            d = ant_pages.decode_fec_trainer(payload)
            valid = d["power_valid"]
        accumulated = self.cfg.method == METHOD_ACCUMULATED
        if not valid:
            self.stats["invalid_power"] += 1
            if accumulated:
                self._base = None
                self._rebase = True
            return
        evt = d["event_count"]
        if evt == self._last_evt and not (accumulated and self._rebase):
            self.stats["repeated_event"] += 1
            return
        self._last_evt = evt
        self._rebase = False
        self.stats["fresh_values"] += 1
        if accumulated:
            self._fresh_accumulated(now, evt, d["acc_power"], d["inst_power"])
        else:
            self._fresh_instantaneous(now, d["inst_power"])

    # --- the hold, shared by both methods ---------------------------------

    def _hold_pieces(self, t: int, w: Optional[int]):
        """Fresh for one period from `t`, held for the hold limit, then 0 W.
        With no value at all, the whole of it is 0 W, held."""
        g, h = self.cfg.fresh_ms, self.cfg.horizon_ms
        if w is None:
            return ((t, INF, 0, False),)
        return ((t, t + g, w, True), (t + g, t + h, w, False),
                (t + h, INF, 0, False))

    def _emit_hold(self, t: int, w: Optional[int], limit: int,
                   final: bool) -> None:
        for start, end, pw, fresh in self._hold_pieces(t, w):
            self._emit_piece(start, end, pw, fresh, limit, final)
            if self._emitted_to < min(end, limit):
                return                  # this piece is not finished yet

    # --- instantaneous ----------------------------------------------------

    def _fresh_instantaneous(self, now: int, watts: int) -> None:
        if self._t_f is not None:
            if self._emitted_to == self._t_f and \
                    now <= self._t_f + self.cfg.fresh_ms + \
                    self.cfg.tolerance_ms:
                self._sample(self._t_f, now, self._w_f, True)
            else:
                self._emit_hold(self._t_f, self._w_f, now, final=True)
        self._t_f, self._w_f, self._emitted_to = now, watts, now

    # --- accumulated ------------------------------------------------------

    def _acc_holding(self) -> bool:
        return self._expired or self._base is None

    def _fresh_accumulated(self, now: int, evt: int, acc: int,
                           watts: int) -> None:
        if self._t_b is not None:
            d_evt = None if self._acc_holding() else \
                (evt - self._base[0]) & 0xFF
            if d_evt and self._emitted_to == self._t_b and \
                    now - self._t_b <= self._acc_span(now):
                d_acc = (acc - self._base[1]) & 0xFFFF
                avg = (2 * d_acc + d_evt) // (2 * d_evt)
                self._sample(self._t_b, now, avg, True)
                self._last_avg = avg
            else:                       # no average: hold instead
                self._emit_hold(self._t_b, self._last_avg, now, final=True)
                self._last_avg = watts
        else:
            self._last_avg = watts
        self._t_b, self._base, self._expired = now, (evt, acc), False
        self._emitted_to = now

    def _acc_span(self, now: int) -> int:
        """The longest span an average may cover: the accumulated horizon,
        but only the hold horizon across the finish line (R167d), so a
        relay silence there never back-fills effort from beyond the line
        into the race."""
        line = self._finish_ms
        if line is not None and self._t_b is not None and \
                self._t_b < line <= now:
            return self.cfg.horizon_ms
        return self.cfg.accumulator_span_ms

    def finish_line(self, t: Optional[int] = None) -> None:
        """The entrant crossed the finish line at server time `t` (ms; now
        when None). R167d: no accumulated average spans the line beyond
        the hold horizon. The gun needs no call (R167 (d))."""
        self._finish_ms = self.server_now() if t is None else t

    # --- the clock moving on ----------------------------------------------

    def advance(self, now: Optional[int] = None) -> None:
        """Write every sample whose end the scorer's clock has passed: call
        it during a relay silence (R36)."""
        self._advance(self._stamp(now))

    def _advance(self, now: int) -> None:
        if self.cfg.method == METHOD_INSTANTANEOUS:
            if self._t_f is None:
                return
            if self._emitted_to == self._t_f and now <= \
                    self._t_f + self.cfg.fresh_ms + self.cfg.tolerance_ms:
                return                  # a next value may still continue it
            self._emit_hold(self._t_f, self._w_f, now, final=False)
        elif self._t_b is not None:
            if not self._expired and \
                    now > self._t_b + self._acc_span(now):
                self._expired = True
            if self._acc_holding():
                self._emit_hold(self._t_b, self._last_avg, now, final=False)

    def finish(self, now: Optional[int] = None) -> None:
        """End of input: score up to `now`, the open tail included."""
        now = self._stamp(now)
        self.start()
        self._advance(now)
        if self.cfg.method == METHOD_INSTANTANEOUS:
            if self._t_f is not None:
                self._emit_hold(self._t_f, self._w_f, now, final=True)
        elif self._t_b is not None:
            self._emit_hold(self._t_b, self._last_avg, now, final=True)


def load_issued(path: str) -> dict:
    """The race server's issued set: a JSON object, token hex -> entrant."""
    with open(path, encoding="utf-8") as f:
        obj = json.load(f, object_pairs_hook=_no_duplicate_keys)
    if not isinstance(obj, dict):
        raise ValueError("issued set must be a JSON object")
    return obj


def _write_jsonl(stream) -> Callable[[dict], None]:
    def emit(rec: dict) -> None:
        stream.write(json.dumps(rec, separators=(",", ":")) + "\n")
        stream.flush()
    return emit


_TOO_LONG = object()
_EOF = object()


def read_lines(stream, put, clock: Callable[[], int] = lambda: 0) -> None:
    """Read lines of at most MAX_LINE_BYTES without ever holding a longer
    one, and `put` each as (line, arrival stamp from `clock`), stamped here
    on arrival rather than when it is dequeued. An over-long line is skipped
    to its newline and reported as _TOO_LONG."""
    while True:
        line = stream.readline(MAX_LINE_BYTES + 1)
        if not line:
            break
        if len(line) > MAX_LINE_BYTES and not line.endswith(b"\n"):
            stamp = clock()
            while line and not line.endswith(b"\n"):
                line = stream.readline(MAX_LINE_BYTES)
            put((_TOO_LONG, stamp))
            continue
        stamp = clock()
        line = line.rstrip(b"\r\n")
        if line:
            put((line, stamp))
    put((_EOF, clock()))


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(
        description="Reference scorer: relay pages (12.4.3) in on stdin, "
                    "scored feed (12.4.4) out on stdout.")
    ap.add_argument("--channel", required=True, type=parse_channel_arg,
                    help="channel to score: dev,type,tt (type 11 or 17)")
    method = ap.add_mutually_exclusive_group(required=True)
    method.add_argument("--equipment-class", type=int, choices=METHOD_BY_CLASS,
                        help="equipment_type from the server receipt's "
                             "accepted trust record")
    method.add_argument("--method", choices=METHODS,
                        help="explicit scoring method")
    ap.add_argument("--entrant", required=True)
    ap.add_argument("--issued", required=True,
                    help="the race server's issued set: JSON object mapping "
                         "token hex to entrant")
    ap.add_argument("--hold-ms", type=int, default=DEFAULT_HOLD_MS,
                    help="longest hold before 0 W (reference 2000)")
    ap.add_argument("--accumulated-horizon-ms", type=int,
                    default=DEFAULT_ACCUMULATED_HORIZON_MS,
                    help="longest span scored using counter deltas")
    ap.add_argument("--fresh-ms", type=int, default=DEFAULT_FRESH_MS,
                    help="how long a value is fresh after its arrival "
                         "(one channel period)")
    ap.add_argument("--jitter-ms", type=int, default=None,
                    help="arrival jitter that still continues a fresh span "
                         "(default 25%% of the period)")
    ap.add_argument("--clock-offset-ms", type=int, default=0,
                    help="race server clock minus this host's monotonic "
                         "clock (0 on the server's host)")
    ap.add_argument("--finish-ms", type=int, default=None,
                    help="the entrant's finish crossing on the race server "
                         "clock, when known in advance (offline scoring): "
                         "no accumulated average spans it (R167 (d))")
    args = ap.parse_args(argv)
    if args.finish_ms is not None and args.finish_ms < 0:
        ap.error("--finish-ms must be at least 0")
    try:
        timing = dict(hold_ms=args.hold_ms, fresh_ms=args.fresh_ms,
                      accumulated_horizon_ms=args.accumulated_horizon_ms,
                      jitter_ms=args.jitter_ms,
                      clock_offset_ms=args.clock_offset_ms)
        issued = load_issued(args.issued)
        if args.equipment_class is None:
            cfg = ScorerConfig(args.channel, args.method, args.entrant,
                               issued, **timing)
        else:
            cfg = ScorerConfig.for_source(args.channel, args.equipment_class,
                                          args.entrant, issued, **timing)
        scorer = Scorer(cfg, _write_jsonl(sys.stdout))
    except (ValueError, OSError) as e:
        ap.error(str(e))
    if args.finish_ms is not None:
        scorer.finish_line(args.finish_ms)
    scorer.start()
    lines: queue.Queue = queue.Queue(maxsize=LINES_MAX)
    threading.Thread(target=read_lines,
                     args=(sys.stdin.buffer, lines.put, scorer.server_now),
                     daemon=True).start()
    idle_s = cfg.fresh_ms / 1000.0
    errors = 0
    while True:
        try:
            item, stamp = lines.get(timeout=idle_s)
        except queue.Empty:
            scorer.advance()
            continue
        if item is _EOF:
            break
        try:
            if item is _TOO_LONG:
                scorer.malformed()
            else:
                scorer.handle_line(item, now=stamp)
        except Exception as e:      # noqa: BLE001 - one bad record never
            errors += 1             # stops the feed
            print(f"ant_race_scorer: record failed: {e!r}", file=sys.stderr)
    scorer.finish(stamp)
    stats = dict(scorer.stats, errors=errors)
    print(json.dumps(stats, separators=(",", ":")), file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
