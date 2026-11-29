#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Reference scorer: scored watts from forwarded legacy ANT+ pages.

The race server compares two streams that must come from components written
and run apart: the verifier's authenticated energy, and the scored watts a
game would have credited. This is the second one. It reads the relay's
forwarded legacy pages (docs/radiant-security.md 12.4.3), derives watts from
them the way a game does, and writes the scored feed (12.4.4) the race server
takes over a server-side input it configures and authenticates.

    python tools/ant_race_scorer.py --channel 4660,11,5 \\
        --method instantaneous --entrant E17 --issued tokens.json \\
        < pages.jsonl > feed.jsonl

INDEPENDENCE. This module shares no code path with the verifier, the device
model, the race server, the relay or any provenance codec. It imports nothing
named `ant_provenance*`, `ant_race_server`, `ant_race_relay` or `prov_spike`,
directly or through any module in tools/, and
tools/test_ant_race_scorer.py fails if it ever does. Its only tools/ imports
are ant_pages.py, the generic ANT+ page codec, and what that loads.

WHAT IS SCORED, AND WHO DECIDES. The channel to score is configuration
(`--channel dev,type,tt`), never stream content: the relay's pages are
unjudged and the channel each one names is whatever the relay says. The feed
always declares itself "reference live scoring feed"; the origin fields of a
receipt are set by the server's configuration of the input, and this scorer
neither reads nor writes them.

- Bicycle Power (device type 0x0B): page 0x10, Standard Power Only.
- FE-C (device type 0x11): page 25 (0x19), Specific Trainer Data. A page whose
  instantaneous power is 0x0FFF (invalid, which condemns the accumulator too)
  is not a value: it is treated like a lost page, and in accumulated mode it
  also discards the accumulator baseline.

Every other page on the scored channel, and every page on another channel, is
ignored and counted.

A FRESH VALUE is a power page whose update event count differs from the
previous power page's on the channel. A page repeating its event count carries
nothing new (a crank-event meter repeats its last page while coasting), so it
neither refreshes nor extends anything: the scorer keeps holding.

HOLDING (12.4.4, reference scorer behaviour, not an allowance). A value is
marked fresh for one channel period after its arrival (`--fresh-ms`, default
250 ms: the time until the channel's next message). From then on the scorer is
holding it: the value, marked `fresh: false`, until the next fresh value, for
at most the hold limit (`--hold-ms`, 2,000 ms), and then 0 W, still
`fresh: false`. 12.4.4 does not say where "fresh" ends; one channel period is
this scorer's reading (it matches 12.2.7 case 9, where a 2 s dropout's held
samples carry the full 2 s), so an FE-C trainer's scheduled slot-3 gaps are
held samples even with nothing lost, as a game holding instantaneous watts
there is holding.

TWO METHODS (`--method`), stated in the feed record:

- instantaneous (what most games do): each fresh value is scored from its
  arrival onward, fresh, then held, then 0 W, as above.
- accumulated: each fresh value's average since the previous fresh value,
  (delta accumulated power) / (delta event count), modulo 65536 and 256, is
  scored back over the span between the two arrivals, marked fresh: the
  accumulator carries what was lost inside the span. A span that cannot be
  averaged, because it is longer than the fresh period plus the hold limit (an
  instantaneous scorer would be scoring 0 W by then) or because the baseline
  was lost (an invalid FE-C page), is scored as a hold instead: the last
  average, `fresh: false`, until that same horizon after the baseline's
  arrival, then 0 W, `fresh: false`. The horizon also keeps the deltas
  unambiguous: a few events pass in 2.25 s, far from either counter's wrap.

Samples cover the server's time line contiguously from the first fresh value
on, so the scored energy is the sum of w * dt. A sample is written once its
end is known; the open 0 W tail of a dropout is written when the next fresh
value arrives, or at the end of the input.

TIME. Every record is stamped on arrival with the race server's monotonic
clock in milliseconds: this host's monotonic clock plus `--clock-offset-ms`
(0 on the server's own host; 12.4.3). The relay's `rt` is never read.

CONNECTIONS (12.4.1, 12.4.3). The scorer serves one entrant. `--issued` is
the race server's issued set, a JSON object mapping each connection token
(hex, at least 128 bits) to its entrant. A `hello` is accepted only with
`v` 1, role `legacy`, and a token issued to this scorer's entrant; an unknown
token, or one issued to another entrant, is refused, and pages are dropped
until a hello is accepted. Every hello is a new connection that replaces the
previous one and starts a new sequence space (it does not reset the scoring
time line). The token is a secret: the transport that delivers this stream
(stdin here) must be the TLS connection's plaintext side, terminated by
whatever launches the scorer.

INPUT HANDLING. Records are processed in arrival order. A page whose `seq` is
not above the last processed is dropped and counted out of order; a jump is
counted as relay-side loss. Malformed records (bad JSON or UTF-8, a duplicate
key, a missing or ill-typed field, `p` not 16 hex digits, a field out of
range, an unknown `rec`) are dropped and counted; they do not advance `seq`.
The counts go to stderr at the end; the feed schema has no record for them.

Standard library only.
"""

from __future__ import annotations

import argparse
import dataclasses
import hmac
import json
import math
import re
import sys
import time
from typing import Callable, Mapping, Optional

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])

import ant_pages  # noqa: E402

DECLARED = "reference live scoring feed"
FEED_VERSION = 1
HELLO_VERSION = 1
HELLO_ROLE = "legacy"
DEFAULT_HOLD_MS = 2000
DEFAULT_FRESH_MS = 250          # one channel period (8182 or 8192 / 32768 s)
MIN_TOKEN_HEX = 32              # 128 bits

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
U32_MAX = 0xFFFFFFFF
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
    """A 12.4 channel object, or None when it is not one."""
    if not isinstance(obj, dict) or set(obj) != {"dev", "type", "tt"}:
        return None
    dev, typ, tt = obj["dev"], obj["type"], obj["tt"]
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


@dataclasses.dataclass(frozen=True)
class ScorerConfig:
    channel: Channel
    method: str
    entrant: str
    issued: Mapping[str, str]           # token hex -> entrant
    hold_ms: int = DEFAULT_HOLD_MS
    fresh_ms: int = DEFAULT_FRESH_MS
    clock_offset_ms: int = 0

    def __post_init__(self):
        if self.channel.type not in POWER_PAGE:
            raise ValueError(f"cannot score device type {self.channel.type}: "
                             "only Bicycle Power (11) and FE-C (17)")
        if self.method not in METHODS:
            raise ValueError(f"method must be one of {METHODS}")
        if not isinstance(self.entrant, str) or not self.entrant:
            raise ValueError("entrant must be a non-empty string")
        if not _is_int(self.hold_ms) or not 0 < self.hold_ms <= U32_MAX:
            raise ValueError("hold_ms must be a positive u32")
        if not _is_int(self.fresh_ms) or not 0 < self.fresh_ms <= U32_MAX:
            raise ValueError("fresh_ms must be a positive u32")
        if not _is_int(self.clock_offset_ms):
            raise ValueError("clock_offset_ms must be an integer")
        if not isinstance(self.issued, Mapping):
            raise ValueError("issued must map token to entrant")
        for tok, ent in self.issued.items():
            if not isinstance(tok, str) or not _HEX.fullmatch(tok) or \
                    len(tok) < MIN_TOKEN_HEX or not isinstance(ent, str):
                raise ValueError("issued tokens are hex of at least 128 bits, "
                                 "each mapped to an entrant id")
        own = [t.lower() for t, e in self.issued.items() if e == self.entrant]
        if not own:
            raise ValueError(f"no token issued to entrant {self.entrant!r}")
        if len({t.lower() for t in self.issued}) != len(self.issued):
            raise ValueError("a token appears twice in the issued set")

    @property
    def horizon_ms(self) -> int:
        """From a value's arrival to the start of 0 W."""
        return self.fresh_ms + self.hold_ms


class _Malformed(Exception):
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
    if isinstance(line, (bytes, bytearray)):
        if len(line) > MAX_LINE_BYTES:
            raise _Malformed("line too long")
        try:
            line = bytes(line).decode("utf-8")
        except UnicodeDecodeError as e:
            raise _Malformed("not UTF-8") from e
    elif len(line.encode("utf-8", "surrogatepass")) > MAX_LINE_BYTES:
        raise _Malformed("line too long")
    try:
        return json.loads(line, parse_constant=_reject_constant,
                          object_pairs_hook=_no_duplicate_keys)
    except ValueError as e:
        raise _Malformed(str(e)) from e


def monotonic_ms() -> int:
    return time.monotonic_ns() // 1_000_000


class Scorer:
    """One entrant's scorer: records in, feed records out through `emit`.

    `clock` returns this host's monotonic milliseconds; the configured clock
    offset is added to place records on the race server's clock. Callers that
    already hold a server-clock stamp pass it as `now` instead.
    """

    def __init__(self, config: ScorerConfig, emit: Callable[[dict], None],
                 clock: Callable[[], int] = monotonic_ms):
        self.cfg = config
        self._emit_record = emit
        self._clock = clock
        self._started = False
        self._sample_seq = 0
        self._last_now: Optional[int] = None

        # Connection state (12.4.1, 12.4.3).
        self._connected = False
        self._last_seq = -1

        # Scoring state.
        self._last_evt: Optional[int] = None
        self._emitted_to: Optional[int] = None
        # instantaneous: arrival and watts of the current value
        self._t_f: Optional[int] = None
        self._w_f = 0
        # accumulated: baseline arrival, (event, accumulator) or None when
        # the baseline is lost, last average, whether the hold was written
        self._t_b: Optional[int] = None
        self._base: Optional[tuple] = None
        self._last_avg: Optional[int] = None
        self._expired = False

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

    # --- time -------------------------------------------------------------

    def _stamp(self, now: Optional[int]) -> int:
        if now is None:
            now = self._clock() + self.cfg.clock_offset_ms
        if self._last_now is not None and now < self._last_now:
            now = self._last_now        # a monotonic clock never steps back
        self._last_now = now
        return now

    # --- input ------------------------------------------------------------

    def handle_line(self, line, now: Optional[int] = None) -> None:
        """One JSON Lines record, stamped on arrival."""
        now = self._stamp(now)
        self.stats["records"] += 1
        self.start()
        try:
            obj = _loads(line)
            self._handle(obj, now)
        except _Malformed:
            self.stats["malformed"] += 1
        self.advance(now)

    def handle_record(self, obj, now: Optional[int] = None) -> None:
        """An already-parsed record (tests, an in-process transport)."""
        now = self._stamp(now)
        self.stats["records"] += 1
        self.start()
        try:
            self._handle(obj, now)
        except _Malformed:
            self.stats["malformed"] += 1
        self.advance(now)

    def _handle(self, obj, now: int) -> None:
        if not isinstance(obj, dict):
            raise _Malformed("not an object")
        rec = obj.get("rec")
        if rec == "hello":
            self._hello(obj)
        elif rec == "page":
            self._page(obj, now)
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

    def _hello(self, obj: dict) -> None:
        v, role = obj.get("v"), obj.get("role")
        token, relay = obj.get("token"), obj.get("relay")
        if not _is_int(v) or not isinstance(role, str) or \
                not isinstance(token, str) or not isinstance(relay, str) or \
                not _HEX.fullmatch(token):
            raise _Malformed("hello fields")
        # Whatever happens next, this is a new connection: it replaces the
        # old one, and the old sequence space is gone.
        self._connected = False
        self._last_seq = -1
        entrant = self._token_entrant(token)
        if entrant is None:
            self.stats["token_unknown"] += 1
        elif entrant != self.cfg.entrant:
            self.stats["token_other_entrant"] += 1
        if v != HELLO_VERSION or role != HELLO_ROLE or \
                entrant != self.cfg.entrant:
            self.stats["hello_refused"] += 1
            return
        self._connected = True
        self.stats["hellos"] += 1

    def _page(self, obj: dict, now: int) -> None:
        seq, p = obj.get("seq"), obj.get("p")
        ch = parse_channel_obj(obj.get("ch"))
        if not _is_int(seq) or not 0 <= seq <= U32_MAX or ch is None or \
                not isinstance(p, str) or not _HEX16.fullmatch(p):
            raise _Malformed("page fields")
        if "rt" in obj:
            rt = obj["rt"]
            if not _is_int(rt) or not 0 <= rt <= U32_MAX:
                raise _Malformed("rt")
        if not self._connected:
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
        self.advance(now)
        if not valid:
            self.stats["invalid_power"] += 1
            if self.cfg.method == METHOD_ACCUMULATED:
                self._base = None
            return
        evt = d["event_count"]
        if evt == self._last_evt:
            self.stats["repeated_event"] += 1
            return
        self._last_evt = evt
        self.stats["fresh_values"] += 1
        if self.cfg.method == METHOD_INSTANTANEOUS:
            self._fresh_instantaneous(now, d["inst_power"])
        else:
            self._fresh_accumulated(now, evt, d["acc_power"])

    # --- instantaneous ----------------------------------------------------

    def _inst_pieces(self):
        t_f, g, h = self._t_f, self.cfg.fresh_ms, self.cfg.horizon_ms
        return ((t_f, t_f + g, self._w_f, True),
                (t_f + g, t_f + h, self._w_f, False),
                (t_f + h, math.inf, 0, False))

    def _emit_inst_until(self, limit: int, partial: bool) -> None:
        for start, end, w, fresh in self._inst_pieces():
            if end > limit and not partial:
                return
            s, e = max(start, self._emitted_to), min(end, limit)
            if e > s:
                self._sample(s, e, w, fresh)
            if end >= limit:
                return

    def _fresh_instantaneous(self, now: int, watts: int) -> None:
        if self._t_f is not None:
            self._emit_inst_until(now, partial=True)
        self._t_f, self._w_f, self._emitted_to = now, watts, now

    # --- accumulated ------------------------------------------------------

    def _acc_hold_until(self, limit: int) -> None:
        """Score [emitted_to, limit) of a span that cannot be averaged."""
        held = self._last_avg if self._last_avg is not None else 0
        cap = self._t_b + self.cfg.horizon_ms
        if self._emitted_to < cap:
            self._sample(self._emitted_to, min(cap, limit), held, False)
        if limit > cap:
            self._sample(self._emitted_to, limit, 0, False)

    def _fresh_accumulated(self, now: int, evt: int, acc: int) -> None:
        if self._t_b is not None:
            if self._base is not None and not self._expired and \
                    now - self._t_b <= self.cfg.horizon_ms:
                d_evt = (evt - self._base[0]) & 0xFF
                d_acc = (acc - self._base[1]) & 0xFFFF
                avg = (2 * d_acc + d_evt) // (2 * d_evt)
                self._sample(self._t_b, now, avg, True)
                self._last_avg = avg
            else:
                self._acc_hold_until(now)
        self._t_b, self._base, self._expired = now, (evt, acc), False
        self._emitted_to = now

    # --- the clock moving on ----------------------------------------------

    def advance(self, now: int) -> None:
        """Write every sample whose end is known by `now`."""
        if self.cfg.method == METHOD_INSTANTANEOUS:
            if self._t_f is not None:
                self._emit_inst_until(now, partial=False)
        elif self._t_b is not None and not self._expired and \
                now > self._t_b + self.cfg.horizon_ms:
            self._acc_hold_until(self._t_b + self.cfg.horizon_ms)
            self._expired = True

    def finish(self, now: Optional[int] = None) -> None:
        """End of input: score up to `now`, the open tail included."""
        now = self._stamp(now)
        self.start()
        self.advance(now)
        if self.cfg.method == METHOD_INSTANTANEOUS:
            if self._t_f is not None:
                self._emit_inst_until(now, partial=True)
        elif self._t_b is not None:
            self._acc_hold_until(now)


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


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(
        description="Reference scorer: relay pages (12.4.3) in on stdin, "
                    "scored feed (12.4.4) out on stdout.")
    ap.add_argument("--channel", required=True, type=parse_channel_arg,
                    help="channel to score: dev,type,tt (type 11 or 17)")
    ap.add_argument("--method", required=True, choices=METHODS)
    ap.add_argument("--entrant", required=True)
    ap.add_argument("--issued", required=True,
                    help="the race server's issued set: JSON object mapping "
                         "token hex to entrant")
    ap.add_argument("--hold-ms", type=int, default=DEFAULT_HOLD_MS,
                    help="longest hold before 0 W (reference 2000)")
    ap.add_argument("--fresh-ms", type=int, default=DEFAULT_FRESH_MS,
                    help="how long a value is fresh after its arrival "
                         "(one channel period)")
    ap.add_argument("--clock-offset-ms", type=int, default=0,
                    help="race server clock minus this host's monotonic "
                         "clock (0 on the server's host)")
    args = ap.parse_args(argv)
    try:
        cfg = ScorerConfig(channel=args.channel, method=args.method,
                           entrant=args.entrant,
                           issued=load_issued(args.issued),
                           hold_ms=args.hold_ms, fresh_ms=args.fresh_ms,
                           clock_offset_ms=args.clock_offset_ms)
    except (ValueError, OSError) as e:
        ap.error(str(e))
    scorer = Scorer(cfg, _write_jsonl(sys.stdout))
    scorer.start()
    for line in sys.stdin.buffer:
        line = line.rstrip(b"\r\n")
        if line:
            scorer.handle_line(line)
    scorer.finish()
    print(json.dumps(scorer.stats, separators=(",", ":")), file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
