#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Reference relay for verified race power and weigh-ins (docs/radiant-provenance-spec.md 12.4.1
to 12.4.3; provenance package 4c-server).

    # the trainer's 0x0B channel carries provenance; its pages are also
    # forwarded, unjudged, to the scorer
    python tools/ant_race_relay.py --token-file entrant.token \\
        --server race.example:47100 --scorer race.example:47101 \\
        --chan 0x0B:9029:5 --serial 006

The relay runs on the RIDER's side and is untrusted.

  * carries the race server's request frames to the device: each `send`
    record (12.4.2) becomes one acknowledged ANT frame on the named channel,
    and the link layer's result comes back as a `sent` record;
  * forwards every received broadcast page `0xF5` or `0xF6` to the race
    server as an `rx` record (12.4.2), numbered from 0 after `hello`;
  * forwards other broadcasts from power channels to the scorer as `page`
    records (12.4.3), numbered from 0 after its own `hello`;
  * answers a scale's profile exchange with a weight-only display profile
    and forwards the scale's `0xF6` frames to the server.

Both connections open with the entrant's connection token and a role
(12.4.1). The token is a secret: the transports must be confidential and
server-authenticated (`--tls`, with `--cafile` for a private CA). `rt` is
the relay's own millisecond clock, a u32; the server and the scorer never
place anything by it.

The relay core (`Relay`) is transport-free: a radio `Link` below it and two
line sinks above it. `UsbLink` drives a real dongle (pinned bidirectional
slave channels, one acknowledged transfer in flight per channel, every
terminal event read); tools/ant_race_sim.py has the simulated link the
tests use. Nothing here is trusted by the server: everything a relay can do
(drop, reorder, duplicate, delay, inject) is what the server's tests throw at
it.

Standard library only (plus pyusb for `UsbLink`, imported on use).
"""

from __future__ import annotations

import argparse
import collections
import os
import queue
import socket
import ssl
import sys
import threading
import time
from dataclasses import dataclass

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402

RELAY_NAME = "ant_race_relay/1"
ACKED = "acked"
FAILED = "failed"
U32 = 1 << 32
PROVENANCE_PAGES = (pv.PAGE_SESSION, pv.PAGE_TRANSFER)     # 0xF5, 0xF6
SCALE_TYPE = 0x77
SCALE_PROFILE_EXCHANGE = 0x02
SCALE_NO_PROFILE = bytes.fromhex("3a ff ff 80 ff 00 00 00")
# Page 1 arrives at least once a second while the scale is broadcasting.
SCALE_WAKE_GAP_MS = 3_000
SCALE_PROFILE_RETRY_MS = 1_000
# The longest server line the relay holds (a `send` record is far shorter);
# a longer or unterminated one is discarded to its newline, as the
# scorer's reader does (phase B audit LOW).
MAX_LINE_BYTES = 4096
# Server lines waiting for the main loop: past this the reader stops reading
# and the transport holds the server back.
LINES_MAX = 256
# Per radio pump at most this many server lines are handled, and none while
# this many frames still wait for the radio. An honest server has a few
# requests out at a time, the longest of 16 frames.
LINES_PER_PUMP = 16
PENDING_MAX = 64
LINK_ATTEMPTS = 3          # a transfer is written at most this many times
TERMINAL_TIMEOUT_S = 2.0   # eight 4 Hz periods with no terminal event


def relay_ms() -> int:
    return time.monotonic_ns() // 1_000_000


# ── The radio side ────────────────────────────────────────────────────────


class Link:
    """What the relay needs from a radio. `send_acked` queues one
    acknowledged frame on a channel and calls `done(result)` once, with
    "acked" or "failed"; received broadcast pages go to `on_broadcast(ch,
    page)`, which the relay installs."""

    def __init__(self):
        self.on_broadcast = lambda ch, page: None

    def send_acked(self, ch: pv.Channel, frame: bytes, done) -> None:
        raise NotImplementedError

    def pending(self) -> int:
        """Frames handed to `send_acked` whose result is not in yet."""
        raise NotImplementedError


# ── The relay core ────────────────────────────────────────────────────────


@dataclass
class RelayStats:
    server_records: int = 0
    malformed: int = 0          # a server line that is not a valid record
    ignored: int = 0            # a valid record the relay has no use for
    sends: int = 0
    acked: int = 0
    failed: int = 0
    rx: int = 0                 # provenance pages forwarded to the server
    pages: int = 0              # legacy pages forwarded to the scorer


class Relay:
    """One entrant's relay. `server_out(line)` and `scorer_out(line)` take
    JSON Lines records ('\\n' terminated); `clock` is the relay's own
    millisecond clock."""

    def __init__(self, token: bytes, link: Link, server_out, scorer_out=None,
                 clock=relay_ms, name: str = RELAY_NAME):
        if len(token) < 16:
            raise ValueError("a connection token has at least 128 bits")
        self.token = bytes(token)
        self.link = link
        self.server_out = server_out
        self.scorer_out = scorer_out
        self.clock = clock
        self.name = name
        self.rx_seq = 0
        self.page_seq = 0
        self.stats = RelayStats()
        self.scale_seen: dict[pv.Channel, int] = {}
        self.scale_profile_after: dict[pv.Channel, int | None] = {}
        link.on_broadcast = self.on_broadcast

    def rt(self) -> int:
        return self.clock() % U32

    # 12.4.1: each hello starts a new connection and sequence space.

    def hello_server(self) -> None:
        self.rx_seq = 0
        self.server_out(pv.format_record(pv.Hello("provenance", self.token,
                                                  self.name)))

    def hello_scorer(self) -> None:
        self.page_seq = 0
        if self.scorer_out is not None:
            self.scorer_out(pv.format_record(pv.Hello("legacy", self.token,
                                                      self.name)))

    # server -> relay

    def handle_server_line(self, line) -> None:
        """One record from the race server. Only `send` is acted on; a
        malformed line is dropped and counted (12.4)."""
        self.stats.server_records += 1
        if len(line) > MAX_LINE_BYTES:
            self.stats.malformed += 1
            return
        try:
            rec = pv.parse_record(line)
        except (pv.MalformedError, UnicodeDecodeError, ValueError,
                RecursionError):
            # A deeply nested line raises RecursionError in the JSON
            # decoder: dropped like any malformed line (audit LOW).
            self.stats.malformed += 1
            return
        if not isinstance(rec, pv.Send):
            self.stats.ignored += 1
            return
        self.stats.sends += 1
        self.link.send_acked(rec.ch, rec.p,
                             lambda result, rid=rec.id: self._sent(rid,
                                                                   result))

    def _sent(self, rid: int, result: str) -> None:
        if result == ACKED:
            self.stats.acked += 1
        else:
            self.stats.failed += 1
            result = FAILED
        self.server_out(pv.format_record(pv.Sent(rid, result, self.rt())))

    # radio -> relay

    def on_broadcast(self, ch: pv.Channel, page: bytes) -> None:
        page = bytes(page)
        if len(page) != 8:
            return
        if ch.type == SCALE_TYPE:
            if page[0] == 1:
                self._scale_page(ch, page)
            if page[0] != pv.PAGE_TRANSFER:
                return
        if page[0] in PROVENANCE_PAGES:
            self.server_out(pv.format_record(pv.Rx(self.rx_seq % U32, ch,
                                                   page, self.rt())))
            self.rx_seq += 1
            self.stats.rx += 1
        elif self.scorer_out is not None:
            self.scorer_out(pv.format_record(pv.Page(self.page_seq % U32, ch,
                                                     page, self.rt())))
            self.page_seq += 1
            self.stats.pages += 1

    def _scale_page(self, ch: pv.Channel, page: bytes) -> None:
        now = self.clock()
        last = self.scale_seen.get(ch)
        self.scale_seen[ch] = now
        if last is None or now - last >= SCALE_WAKE_GAP_MS:
            self.scale_profile_after[ch] = now
        retry_at = self.scale_profile_after[ch]
        if not page[3] & SCALE_PROFILE_EXCHANGE or retry_at is None or now < retry_at:
            return
        self.scale_profile_after[ch] = None

        def done(result):
            if result != ACKED:
                self.scale_profile_after[ch] = self.clock() + SCALE_PROFILE_RETRY_MS

        self.link.send_acked(ch, SCALE_NO_PROFILE, done)


# ── A real dongle ─────────────────────────────────────────────────────────


@dataclass
class ChanSpec:
    ch: int                  # ANT channel number on the dongle
    channel: pv.Channel      # the device's channel ID
    period: int


PERIODS = {0x0B: 8182, 0x11: 8192, SCALE_TYPE: 8192}


def parse_chan(spec: str, ch: int) -> ChanSpec:
    """'TYPE:DEVNUM[:TT[:PERIOD]]', numbers in any Python base
    ('0x0B:9029:5')."""
    parts = [int(x, 0) for x in spec.split(":")]
    if len(parts) < 2:
        raise ValueError("a channel is TYPE:DEVNUM[:TT[:PERIOD]]")
    dtype, devnum = parts[0], parts[1]
    tt = parts[2] if len(parts) > 2 else 5
    period = parts[3] if len(parts) > 3 else PERIODS.get(dtype, 8192)
    if devnum == 0:
        raise ValueError("pin the device number: a wildcard slave latches "
                         "onto the first sensor it hears")
    return ChanSpec(ch, pv.Channel(devnum, dtype & 0x7F, tt), period)


class UsbLink(Link):
    """A dongle with pinned bidirectional slave channels. One acknowledged
    transfer is in flight per channel; a failed one is written again (same
    bytes) up to LINK_ATTEMPTS times, which the protocol makes harmless (a
    duplicate request repeats its stored reply). Ported from the spike's
    tools/prov_spike/antlink.py; not exercised by the host tests (no
    hardware in phase A)."""

    def __init__(self, specs, serial=None, port=None, baud=57600):
        super().__init__()
        from ant_probe import FrameReader, open_device  # needs pyusb
        self.specs = {s.ch: s for s in specs}
        self.by_channel = {s.channel: s.ch for s in specs}
        self.dev = open_device(False, serial=serial, port=port, baud=baud)
        self.reader = FrameReader(self.dev)
        self.q = queue.Queue()
        self.stop = threading.Event()
        self.queues = collections.defaultdict(collections.deque)
        self.inflight = {}           # ch -> [frame, done, writes, deadline]

    def setup(self) -> None:
        from ant_fec_control import command
        from ant_probe import reset_stack
        import ant_wire as w
        if not reset_stack(self.dev, self.reader):
            raise RuntimeError("no startup message after reset")
        key = bytes([0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45])
        if not command(self.dev, self.reader, w.MESG_NETWORK_KEY_ID,
                       bytes([0]) + key, "network key"):
            raise RuntimeError("network key refused")
        for s in self.specs.values():
            c = s.channel
            steps = [
                (w.MESG_ASSIGN_CHANNEL_ID, bytes([s.ch, 0x00, 0x00])),
                (w.MESG_CHANNEL_ID_ID, bytes([s.ch, c.dev & 0xFF, c.dev >> 8,
                                              c.type, c.tt])),
                (w.MESG_CHANNEL_RADIO_FREQ_ID, bytes([s.ch, 57])),
                (w.MESG_CHANNEL_MESG_PERIOD_ID,
                 bytes([s.ch, s.period & 0xFF, s.period >> 8])),
                (w.MESG_CHANNEL_SEARCH_TIMEOUT_ID, bytes([s.ch, 0xFF])),
                (w.MESG_OPEN_CHANNEL_ID, bytes([s.ch])),
            ]
            for msg_id, payload in steps:
                if not command(self.dev, self.reader, msg_id, payload,
                               "channel %d setup" % s.ch):
                    raise RuntimeError("channel %d setup refused" % s.ch)
        threading.Thread(target=self._read_loop, daemon=True).start()

    def _read_loop(self) -> None:
        while not self.stop.is_set():
            r = self.reader.next_frame(time.monotonic() + 1.0)
            if r is not None:
                self.q.put((r[0], bytes(r[1])))

    def post(self, fn) -> None:
        self.q.put((None, fn))

    def send_acked(self, ch: pv.Channel, frame: bytes, done) -> None:
        num = self.by_channel.get(ch)
        if num is None:
            done(FAILED)                 # not a channel this relay opened
            return
        self.queues[num].append([bytes(frame), done, 0, 0.0])
        self._kick(num)

    def pending(self) -> int:
        return len(self.inflight) + sum(map(len, self.queues.values()))

    def _kick(self, num: int) -> None:
        if num in self.inflight or not self.queues[num]:
            return
        self.inflight[num] = self.queues[num].popleft()
        self._write(num)

    def _write(self, num: int) -> None:
        from ant_probe import EP_OUT
        import ant_wire as w
        tr = self.inflight[num]
        self.dev.write(EP_OUT, w.frame(w.MESG_ACKNOWLEDGED_DATA_ID,
                                       bytes([num]) + tr[0]))
        tr[2] += 1
        tr[3] = time.monotonic() + TERMINAL_TIMEOUT_S

    def _finish(self, num: int, result: str) -> None:
        tr = self.inflight.pop(num, None)
        if tr is not None:
            tr[1](result)
        self._kick(num)

    def pump(self, timeout: float) -> None:
        import ant_wire as w
        end = time.monotonic() + timeout
        while True:
            left = end - time.monotonic()
            try:
                msg_id, body = self.q.get(timeout=left) if left > 0 \
                    else self.q.get_nowait()
            except queue.Empty:
                break
            if msg_id is None:
                body()
            elif msg_id in (w.MESG_BROADCAST_DATA_ID,
                            w.MESG_ACKNOWLEDGED_DATA_ID) and len(body) >= 9:
                spec = self.specs.get(body[0])
                if spec is not None:
                    self.on_broadcast(spec.channel, body[1:9])
            elif msg_id == w.MESG_RESPONSE_EVENT_ID and len(body) >= 3:
                num = body[0]
                if body[1] == w.MESG_ACKNOWLEDGED_DATA_ID and body[2] != 0:
                    self._finish(num, FAILED)          # refused at once
                elif body[1] == w.MESG_EVENT_ID:
                    if body[2] == w.EVENT_TRANSFER_TX_COMPLETED:
                        self._finish(num, ACKED)
                    elif body[2] == w.EVENT_TRANSFER_TX_FAILED:
                        tr = self.inflight.get(num)
                        if tr is not None and tr[2] < LINK_ATTEMPTS:
                            self._write(num)
                        else:
                            self._finish(num, FAILED)
        now = time.monotonic()
        for num, tr in list(self.inflight.items()):
            if now > tr[3]:
                self._finish(num, FAILED)

    def close(self) -> None:
        from ant_probe import EP_OUT, close_device
        import ant_wire as w
        self.stop.set()
        try:
            self.dev.write(EP_OUT, w.frame(w.MESG_SYSTEM_RESET_ID, b"\x00"))
        except Exception:        # noqa: BLE001 - best effort on the way out
            pass
        close_device(self.dev)


# ── Command line ──────────────────────────────────────────────────────────


def _ip_loopback(ip: str) -> bool | None:
    """True or False for an IP address literal, None for a name."""
    import ipaddress
    try:
        return ipaddress.ip_address(ip.split("%", 1)[0]).is_loopback
    except ValueError:
        return None


def is_loopback(addr: str) -> bool:
    """host:port names a loopback address (127.0.0.0/8, ::1). R112: a name
    (even "localhost") is resolved and every address it resolves to must
    be loopback; a name that does not resolve is not."""
    host, port = addr.rsplit(":", 1)
    host = host.strip("[]")
    literal = _ip_loopback(host)
    if literal is not None:
        return literal
    try:
        infos = socket.getaddrinfo(host, int(port), type=socket.SOCK_STREAM)
    except (OSError, ValueError):
        return False
    return bool(infos) and all(_ip_loopback(i[4][0]) is True for i in infos)


def _connect(addr: str, use_tls: bool, cafile):
    host, port = addr.rsplit(":", 1)
    host = host.strip("[]")
    sock = socket.create_connection((host, int(port)))
    if not use_tls:
        # R112: plaintext carries the token only to a loopback peer, checked
        # on the connection itself (the name may resolve differently now).
        peer = sock.getpeername()[0]
        if _ip_loopback(peer) is not True:
            sock.close()
            raise ConnectionError("plaintext refused: %s connected to %s, "
                                  "not a loopback address" % (addr, peer))
    if use_tls:
        ctx = ssl.create_default_context(cafile=cafile)
        sock = ctx.wrap_socket(sock, server_hostname=host)
    return sock


def _reader(sock, put) -> None:
    """Lines from the server socket to `put` (None at the end). Never holds
    more than MAX_LINE_BYTES of one line: a longer one is discarded to its
    newline (phase B audit LOW: an unterminated line grew without bound)."""
    buf, skipping = b"", False
    while True:
        try:
            data = sock.recv(4096)
        except OSError:
            data = b""
        if not data:
            put(None)
            return
        buf += data
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            if skipping:
                skipping = False
            elif line and len(line) <= MAX_LINE_BYTES:
                put(line)
        if len(buf) > MAX_LINE_BYTES:
            buf, skipping = b"", True


def run(relay: Relay, server, end=None) -> None:
    """Serve the radio and the server's lines until the server closes its
    connection `server` or the monotonic time `end`."""
    lines = queue.Queue(maxsize=LINES_MAX)
    threading.Thread(target=_reader, args=(server, lines.put),
                     daemon=True).start()
    while end is None or time.monotonic() < end:
        relay.link.pump(0.01)
        for _ in range(LINES_PER_PUMP):
            if relay.link.pending() >= PENDING_MAX:
                break
            try:
                line = lines.get_nowait()
            except queue.Empty:
                break
            if line is None:
                return
            relay.handle_server_line(line)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--token-file", required=True,
                    help="file holding the entrant's connection token (hex)")
    ap.add_argument("--server", required=True, help="race server host:port")
    ap.add_argument("--scorer", help="scorer host:port (legacy pages)")
    ap.add_argument("--tls", action="store_true",
                    help="TLS to both (required: the token is a secret)")
    ap.add_argument("--insecure-plaintext", action="store_true",
                    help="allow a plaintext transport (bench loopback only)")
    ap.add_argument("--cafile", help="CA bundle for the server certificates")
    ap.add_argument("--chan", action="append", required=True,
                    help="TYPE:DEVNUM[:TT[:PERIOD]], repeatable")
    ap.add_argument("--serial", help="USB dongle serial")
    ap.add_argument("--port", help="UART dongle port")
    ap.add_argument("--baud", type=int, default=57600)
    ap.add_argument("--seconds", type=float, default=0,
                    help="stop after this long (0: run until the server "
                         "closes)")
    args = ap.parse_args(argv)
    if not args.tls and not args.insecure_plaintext:
        ap.error("the connection token is a secret: use --tls (12.4.1), or "
                 "--insecure-plaintext on a bench loopback")
    if not args.tls and not all(is_loopback(a) for a in
                                (args.server, args.scorer) if a):
        # R99: plaintext carries the secret token only over loopback.
        ap.error("--insecure-plaintext is accepted for a loopback address "
                 "only")
    with open(args.token_file, encoding="ascii") as f:
        token = bytes.fromhex(f.read().strip())
    specs = [parse_chan(c, i) for i, c in enumerate(args.chan)]
    link = UsbLink(specs, serial=args.serial, port=args.port, baud=args.baud)
    link.setup()
    server = _connect(args.server, args.tls, args.cafile)
    scorer = _connect(args.scorer, args.tls, args.cafile) \
        if args.scorer else None
    lock = threading.Lock()

    def out(sock):
        def emit(line: str) -> None:
            with lock:
                sock.sendall(line.encode("utf-8"))
        return emit

    relay = Relay(token, link, out(server), out(scorer) if scorer else None)
    relay.hello_server()
    relay.hello_scorer()
    end = time.monotonic() + args.seconds if args.seconds else None
    try:
        run(relay, server, end)
    finally:
        link.close()
        print(relay.stats, file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
