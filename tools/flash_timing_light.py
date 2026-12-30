#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""A bike light network's main light on a Garmin (or RadiANT) ANT stick, for
the flash-timing bench, plus a frame-loss counter.

This is a second implementation of the main light, written from
docs/device-profiles.md 3.21 and the ANT+ Bike Lights Rev 2.0 text (D00001621)
that section cites. It imports no page codec or light state machine of this
project. How independent it is, plainly: it is by the same project, in the same
repository, with the C sources at hand; the byte positions of the RadiANT page
0xF8 were not in 3.21 and were added to it from the C codec before this was
written from them; and its tests also drive ant_pages' secondary. It is not
another maker's product, and agreeing with it shows nothing about other makers.

The stick has no LED: it is the main light of the network, and the lights under
test are its secondaries. As the controller of each light it also sends the
Disconnect and Connect pages, on that light's own 0x23 channel.

    # three secondaries, modes 6, 7 and 63, five minutes each
    python tools/flash_timing_light.py run --lights 111,222,333 \\
        --schedule 6:300,7:300,63:300 --log build/main.jsonl

    # "silence:20" in a schedule closes the shared channel for 20 s

    # frame loss of one light's 0x23 channel in blocks (exit 0 pass, 1 fail,
    # 2 the run does not count, 3 one arm only: a pilot, no verdict)
    python tools/flash_timing_light.py loss --device 111 --blocks 16 --block 60

    # free a stick another tool left with channels open
    python tools/flash_timing_light.py reset

Channels: 0 the main's own 0x23 (master), 1 the 0x24 shared master, 2 a slave
to the 0x23 of the one light that is joining, closed again once it has joined:
with a slave per light open all the time, the Garmin stick loses most slots to
collisions between channels of one period. A light that stops answering the
polls on 0x24 for 5 s is looked up on its own channel again. It is logged as
left, and joined again, only if its page 1 no longer shows its index; else it
is logged as quiet and left alone. A light that does not show a step's mode at
the step's end is logged as stuck and fails the run. All 4084 counts, RF 57.

When the stick skips a shared slot, what was loaded goes out a period later. A
network clock marker is loaded again with that message's count, and each such
skip is logged as marker_skipped (--no-marker-reload only logs it).
"""

from __future__ import annotations

import argparse
import json
import random
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

# Framing and USB access only.
from ant_probe import (  # noqa: E402
    EP_OUT,
    FrameReader,
    close_device,
    frame,
    open_device,
    reset_stack,
)
from ant_wire import (  # noqa: E402
    MESG_ACKNOWLEDGED_DATA_ID,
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
    MESG_UNASSIGN_CHANNEL_ID,
)
from usb.core import USBError  # noqa: E402

ANT_PLUS_KEY = bytes([0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45])
RF_FREQ = 57
PERIOD = 4084                       # 1/32768 s
PERIOD_S = PERIOD / 32768.0
CRYSTALS = 300e-6                    # the stick's and the PC's, together
LOST_AFTER_S = 1.0                   # TX events late for this long: one was lost
TYPE_LIGHT, TYPE_SHARED = 0x23, 0x24
TRANS_LIGHT, TRANS_SHARED = 0x05, 0x06
CH_OWN, CH_SHARED, CH_JOIN = 0, 1, 2
ASSIGN_SLAVE, ASSIGN_MASTER, ASSIGN_SHARED_MASTER = 0x00, 0x10, 0x30
EVENT_RX_FAIL, EVENT_TX, EVENT_CHANNEL_CLOSED = 0x02, 0x03, 0x07
EVENT_GO_TO_SEARCH, EVENT_COLLISION = 0x08, 0x09

PAGE_STATE, PAGE_CAPS, PAGE_DISCONNECT, PAGE_CONNECT, PAGE_SETTINGS = 1, 2, 0x20, 0x21, 0x22
PAGE_REQUEST, PAGE_PHASE = 0x46, 0xF8
MARKER_EVERY = 8
STATE_STEADY = 3                    # Connect, Table 7-36
CMD_TYPE_ANY = 15                   # page 34 light type, Table 7-41
RETRY_S = 2.0
LOST_S = 5.0                        # no poll answer for this long: left
MISSED_ROUNDS = 4                   # 3.21: then no longer relayed
JOIN_S = 90.0                       # every light joined at the start
LOSS_BAND = (10.0, 30.0)            # % loss in each arm, else the run does not count
LOSS_MARGIN = 3.0                   # points, one-sided 95 % upper bound


def shared(body: bytes) -> bytes:
    """Broadcast layout to shared layout: bytes 0 and 1 swap (3.21)."""
    return bytes([body[1], body[0]]) + body[2:]


def settings_page(index: int, seq: int, controller_id: int, mode: int) -> bytes:
    """Page 34, Table 7-39: low beam, `mode`, nothing else changed (byte 5
    0x10: no focus or intensity adjustment)."""
    return bytes([PAGE_SETTINGS, index, CMD_TYPE_ANY << 4, seq, controller_id,
                  0x10, 2 | (mode << 2), 0xFF])


def disconnect_page(controller_id: int) -> bytes:
    """Page 32, Table 7-32, index 0: whichever light hears it leaves."""
    return bytes([PAGE_DISCONNECT, 0, controller_id, 0, 0, 0, 0, 0])


def connect_page(index: int, controller_id: int, light_type: int, main_device: int) -> bytes:
    """Page 33, Table 7-34: state steady, the light's own type, and the main
    light's channel ID with the shared channel's transmission type."""
    return bytes([PAGE_CONNECT, index, 0xFF, controller_id,
                  (STATE_STEADY << 3) | (light_type << 5),
                  main_device & 0xFF, main_device >> 8, TRANS_SHARED])


def request_page(index: int) -> bytes:
    """Page 70, shared layout (Table 7-46): ask light `index` for page 1."""
    return bytes([index, PAGE_REQUEST, 0xFF, 0xFF, 0xFF, 2, PAGE_STATE, 1])


def state_fields(body: bytes) -> dict:
    """Page 1 (Table 7-3) in broadcast layout."""
    return {"index": body[1], "type": (body[2] >> 2) & 7, "seq": body[4],
            "mode": body[6] >> 2}


class MainLight:
    """The pages the main sends, with no I/O. `count` is the number of shared
    slots so far, sent or skipped; the network clock marker carries it (3.21)."""

    def __init__(self, device: int, indices, controller_id: int = 0x52, mode: int = 1):
        self.device = device
        self.indices = list(indices)
        self.cid = controller_id
        self.mode = mode
        self.count = 0
        self.seq = 0
        self.commanded = False        # page 1 byte 4 is 0xFF until then
        self.answers = {}             # index -> a secondary's page 1, to relay
        self.unanswered = {}          # index -> poll rounds since its last one
        self.commands = 0             # copies of the current command to send
        self.marker_due = False
        self.poll = 0                 # polls made, two per light
        self.events = 0               # page 1 repeats on 0x23
        self.slot = 0
        self.missed = 0               # slots with no EVENT_TX: skipped or lost
        self._due = None              # when the last TX event was due
        self._late = None             # since when they come a period late, least
        self._gap = False
        self.loaded = None            # the last shared frame built
        self.skips = 0                # collision events since the last TX event

    def restart(self) -> None:
        """The shared channel was closed: the next TX event counts the time
        that passed, but none of it as missed."""
        self.skips = 0
        self._late = None
        self._gap = self._due is not None

    def answered(self, body: bytes) -> None:
        """A secondary's page 1, in broadcast layout."""
        self.answers[body[1]] = body
        self.unanswered[body[1]] = 0

    def set_mode(self, mode: int) -> None:
        self.mode = mode
        self.commanded = True
        self.seq = (self.seq + 1) % 255
        self.commands = 2             # two broadcasts at address 0
        self.events = 3

    def tx_event(self, now: float) -> bytes:
        """A shared message went out: the next one."""
        if self._due is None:
            step, self._due = 1, now
        elif self._gap:
            step = max(1, round((now - self._due) / PERIOD_S))
            self._due = now
        else:
            # The stick gives one event per slot, TX or collision. The PC may
            # read one late, so the clock does not count: it only finds an
            # event that was lost, when all are late for LOST_AFTER_S (those
            # that waited out a stall of the PC are read at once, not over 1 s).
            step = 1 + self.skips
            self._due += step * PERIOD_S
            lost = round((now - self._due) / PERIOD_S)
            since, least = self._late or (now, lost)
            self._late = (since, min(least, lost)) if lost > 0 else None
            if lost > 0 and now - since >= LOST_AFTER_S:
                lost = self._late[1]
                self._late = None
            elif lost > 0:
                lost = 0
            # Early by a slot: an event read late was taken for a lost one.
            step += lost
            self._due += lost * PERIOD_S
            # The two crystals differ by CRYSTALS at most.
            pull = max(1, step) * PERIOD_S * CRYSTALS
            self._due += max(-pull, min(pull, now - self._due))
            self.missed += step - 1
        self.skips = 0
        self._gap = False
        before = self.count
        self.count += step
        if before // MARKER_EVERY != self.count // MARKER_EVERY:
            self.marker_due = True
        return self.shared_body()

    def slot_skipped(self, reload: bool = True):
        """A collision event on the shared channel. If the loaded frame is a
        marker, give it the count of the message it now goes out in (`reload`
        False: leave it) and return (count it had, that count), else None.
        `count` is not moved: the next TX event counts the skipped slots."""
        if self._due is None or self._gap:
            return None
        self.skips += 1
        if self.loaded[1] != PAGE_PHASE:
            return None
        old = int.from_bytes(self.loaded[5:7], "little")
        new = (self.count + self.skips + 1) & 0xFFFF
        if reload:
            self.loaded = self.loaded[:5] + new.to_bytes(2, "little") + self.loaded[7:]
        return old, new

    def shared_body(self) -> bytes:
        self.loaded = self._next_shared()
        return self.loaded

    def _next_shared(self) -> bytes:
        if self.commands:
            self.commands -= 1
            return shared(settings_page(0, self.seq, self.cid, self.mode))
        if self.marker_due:
            self.marker_due = False
            n = (self.count + 1) & 0xFFFF     # the message it goes out in
            return bytes([0, PAGE_PHASE, 0x52, 1, self.mode, n & 0xFF, n >> 8, 0])
        k = (self.poll // 2) % len(self.indices)
        index = self.indices[k]
        if self.poll % 2 == 0:
            self.unanswered[index] = self.unanswered.get(index, 0) + 1
        self.poll += 1
        return request_page(index)

    def own_body(self) -> bytes:
        """The 0x23 rotation (3.21): page 1 (three times after a change), 2,
        80, 81, then one secondary's page 1, relayed as it answered."""
        # Light type 0, headlight, as page 2 byte 7 says; battery level 3.
        page1 = bytes([PAGE_STATE, 1, 3 << 5, 0, self.seq if self.commanded else 0xFF, 0xFF,
                       self.mode << 2, 100])
        if self.events:
            self.events -= 1
            return page1
        rotation = (
            page1,
            # 3 modes (1, 6, 7), capacity unknown, 8 secondaries, focus incapable.
            bytes([PAGE_CAPS, 1, 3 << 2, 0xFF, 8 | 0x40, 0xC2, 0, 0x01]),
            bytes([80, 0xFF, 0xFF, 1, 0xFF, 0, 1, 0]),
            bytes([81, 0xFF, 0xFF, 1]) + self.device.to_bytes(4, "little"),
        )
        if self.slot == 4:
            relay = [i for i in self.indices if i in self.answers
                     and self.unanswered.get(i, 0) <= MISSED_ROUNDS]
            if relay:
                self.slot = 0
                self.relayed = getattr(self, "relayed", -1) + 1
                return self.answers[relay[self.relayed % len(relay)]]
            self.slot = 0
        body = rotation[self.slot]
        self.slot += 1
        return body


class Member:
    """The controller's side of one secondary: on its own 0x23 channel, leave
    any network and connect to ours as `index`; after that, watched by its
    answers to the polls on 0x24."""

    def __init__(self, index: int, main: MainLight):
        self.index = index
        self.main = main
        self.sent_at = -1e9
        self.mode_seen = None
        self.heard_at = None          # last poll answer, or when it connected
        self.state = None             # last page 1
        self.fresh = False            # it has shown index 0 since we started
        self.joined = False           # it has been ours in this run
        self.silent_since = None      # being looked up: its last answer
        self.left = False             # and its page 1 no longer shows our index

    def look_up(self) -> None:
        """No poll answer: read its page 1 again. `fresh` is kept, so a light
        that still shows our index is not told to leave."""
        self.silent_since = self.heard_at
        self.state = None

    def found(self) -> str:
        """It shows our index again: the event to log."""
        was_quiet = self.silent_since is not None and not self.left
        self.joined, self.left, self.silent_since = True, False, None
        return "quiet" if was_quiet else "connected"

    @property
    def connected(self) -> bool:
        return self.fresh and self.state is not None and self.state["index"] == self.index

    def on_page(self, body: bytes, now: float):
        """A page from the light's own channel; returns a page to send
        acknowledged, or None."""
        if body[0] == PAGE_STATE:
            self.state = state_fields(body)
            self.mode_seen = self.state["mode"]
            if self.state["index"] == 0:
                self.fresh = True
        if self.state is None or self.connected or now - self.sent_at < RETRY_S:
            return None
        self.sent_at = now
        if self.state["index"] != 0:
            return disconnect_page(self.main.cid)
        return connect_page(self.index, self.main.cid, self.state["type"], self.main.device)


def parse_schedule(text: str) -> list[tuple[str, int, float]]:
    """'6:300,silence:20,63:300' -> [('mode', 6, 300.0), ('silence', 0, 20.0), ...]"""
    steps = []
    for part in filter(None, (p.strip() for p in text.split(","))):
        name, _, dur = part.partition(":")
        if not dur:
            raise ValueError(f"step needs a duration: {part}")
        seconds = float(dur)
        if name == "silence":
            steps.append(("silence", 0, seconds))
            continue
        mode = int(name)
        if not 1 <= mode <= 63:
            raise ValueError(f"mode {mode}: 1-63")
        steps.append(("mode", mode, seconds))
    return steps


# ── The stick ───────────────────────────────────────────────────────────


def command(dev, reader, msg_id: int, payload: bytes, other=None) -> None:
    """Send and await the answer; `other` gets every frame that is not it."""
    dev.write(EP_OUT, frame(msg_id, payload))
    deadline = time.monotonic() + 2.0
    while True:
        r = reader.next_frame(deadline)
        if r is None:
            raise RuntimeError(f"message {msg_id:#04x} was not answered")
        if r[0] == MESG_RESPONSE_EVENT_ID and len(r[1]) >= 3 and r[1][1] == msg_id:
            if r[1][2] != 0:
                raise RuntimeError(f"message {msg_id:#04x} refused, code {r[1][2]}")
            return
        if other:
            other(r)


class Stick:
    """The stick stops taking writes while what it has to say is not read
    (Garmin USB-m, measured 2026-12-29): a write that times out reads what is
    waiting into the reader's buffer and is made again."""

    def __init__(self, dev, reader):
        self.dev = dev
        self.reader = reader
        self.stalls = 0               # writes that had to be made again

    def __getattr__(self, name):
        return getattr(self.dev, name)

    def drain(self, reads: int = 64) -> None:
        timeout, self.reader.timeout_ms = self.reader.timeout_ms, 100
        try:
            for _ in range(reads):
                if not self.reader._fill():
                    break
        finally:
            self.reader.timeout_ms = timeout

    def write(self, ep, data):
        for _ in range(4):
            try:
                return self.dev.write(ep, data)
            except USBError as exc:
                if "timeout" not in str(exc).lower() \
                        and getattr(exc, "errno", None) != 110:
                    raise
                self.stalls += 1
                self.drain()
        return self.dev.write(ep, data)


def open_stick(serial, port):
    raw = open_device(True, serial=serial, port=port, baud=115200)
    reader = FrameReader(raw)
    dev = Stick(raw, reader)
    # A stick left with channels open is full of events and takes no write.
    dev.drain()
    reader.buf.clear()
    if not reset_stack(dev, reader):
        raise RuntimeError("no startup message after reset")
    command(dev, reader, MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY)
    return dev, reader


def close_stick(dev, reader) -> None:
    """Reset, so the stick is left with no channel open."""
    try:
        reset_stack(dev, reader)
    finally:
        close_device(dev.dev)


def open_channel(dev, reader, ch: int, kind: int, device: int, dtype: int,
                 trans: int, other=None) -> None:
    command(dev, reader, MESG_ASSIGN_CHANNEL_ID, bytes([ch, kind, 0]), other)
    command(dev, reader, MESG_CHANNEL_ID_ID,
            bytes([ch, device & 0xFF, device >> 8, dtype, trans]), other)
    command(dev, reader, MESG_CHANNEL_RADIO_FREQ_ID, bytes([ch, RF_FREQ]), other)
    command(dev, reader, MESG_CHANNEL_MESG_PERIOD_ID,
            bytes([ch, PERIOD & 0xFF, PERIOD >> 8]), other)
    if kind == ASSIGN_SLAVE:
        command(dev, reader, MESG_CHANNEL_SEARCH_TIMEOUT_ID, bytes([ch, 255]), other)
    command(dev, reader, MESG_OPEN_CHANNEL_ID, bytes([ch]), other)


def close_channel(dev, reader, ch: int, other=None) -> None:
    command(dev, reader, MESG_CLOSE_CHANNEL_ID, bytes([ch]), other)
    end = time.monotonic() + 2.0
    while time.monotonic() < end:
        r = reader.next_frame(end)
        if r and r[0] == MESG_RESPONSE_EVENT_ID and r[1][:3] == bytes(
                [ch, MESG_EVENT_ID, EVENT_CHANNEL_CLOSED]):
            break
        if r and other:
            other(r)
    command(dev, reader, MESG_UNASSIGN_CHANNEL_ID, bytes([ch]), other)


class Log:
    def __init__(self, path):
        self.f = open(path, "a", encoding="utf-8") if path else None  # noqa: SIM115

    def __call__(self, event: str, **kw) -> None:
        rec = {"t": round(time.time(), 3), "event": event, **kw}
        line = json.dumps(rec)
        print(line, flush=True)
        if self.f:
            self.f.write(line + "\n")
            self.f.flush()


def run(args) -> int:
    lights = [int(d) for d in args.lights.split(",")]
    if not 1 <= len(lights) <= 6 or len(set(lights)) != len(lights) \
            or any(not 1 <= d <= 0xFFFF for d in lights):
        raise SystemExit("--lights: 1-6 distinct device numbers")
    steps = parse_schedule(args.schedule)
    log = Log(args.log)
    main = MainLight(args.device, range(2, 2 + len(lights)), args.controller_id,
                     steps[0][1] or 1)
    members = [Member(2 + k, main) for k in range(len(lights))]
    dev, reader = open_stick(args.serial, args.port)
    joining = [None]                # the member on CH_JOIN
    waiting = list(members)         # to be joined, in order
    shared_open = [False]
    collisions = {}
    markers_skipped = [0]

    def send(msg_id, ch, body):
        dev.write(EP_OUT, frame(msg_id, bytes([ch]) + body))

    def device_of(m):
        return lights[m.index - 2]

    def handle(r) -> None:
        msg_id, body = r
        now = time.monotonic()
        if msg_id == MESG_RESPONSE_EVENT_ID and len(body) >= 3 and body[1] == MESG_EVENT_ID:
            if body[2] == EVENT_COLLISION:
                collisions[body[0]] = collisions.get(body[0], 0) + 1
                if body[0] == CH_SHARED and shared_open[0]:
                    skip = main.slot_skipped(args.marker_reload)
                    if skip:
                        if args.marker_reload:
                            send(MESG_BROADCAST_DATA_ID, CH_SHARED, main.loaded)
                        markers_skipped[0] += 1
                        log("marker_skipped", old=skip[0], new=skip[1],
                            reloaded=args.marker_reload)
            elif body[2] == EVENT_TX and body[0] == CH_SHARED and shared_open[0]:
                send(MESG_BROADCAST_DATA_ID, CH_SHARED, main.tx_event(now))
            elif body[2] == EVENT_TX and body[0] == CH_OWN:
                send(MESG_BROADCAST_DATA_ID, CH_OWN, main.own_body())
        elif msg_id in (MESG_BROADCAST_DATA_ID, MESG_ACKNOWLEDGED_DATA_ID) and len(body) >= 9:
            ch, data = body[0], bytes(body[1:9])
            m = joining[0]
            if ch == CH_SHARED and data[1] == PAGE_STATE:
                page1 = shared(data)        # back to the broadcast layout
                for x in members:
                    if x.index == data[0] and x.joined and not x.left:
                        main.answered(page1)
                        x.mode_seen = state_fields(page1)["mode"]
                        x.heard_at = now
            elif ch == CH_JOIN and m and msg_id == MESG_BROADCAST_DATA_ID:
                page = m.on_page(data, now)
                if m.silent_since is not None and not m.left and m.state \
                        and m.state["index"] != m.index:
                    m.left = True
                    main.answers.pop(m.index, None)
                    log("left", index=m.index, device=device_of(m),
                        silent_s=round(now - m.silent_since, 3))
                if page is not None:
                    send(MESG_ACKNOWLEDGED_DATA_ID, ch, page)

    def watch() -> None:
        """Join the next light; notice one that has left."""
        now = time.monotonic()
        m = joining[0]
        if m is None and waiting:
            m = waiting.pop(0)
            open_channel(dev, reader, CH_JOIN, ASSIGN_SLAVE, device_of(m), TYPE_LIGHT, 0,
                         handle)
            joining[0] = m
        elif m is not None and m.connected:
            close_channel(dev, reader, CH_JOIN, handle)
            joining[0] = None
            m.heard_at = time.monotonic()
            silent = m.silent_since
            event = m.found()
            log(event, index=m.index, device=device_of(m),
                **({"silent_s": round(m.heard_at - silent, 3)} if event == "quiet" else {}))
        if not shared_open[0]:
            return
        for x in members:
            if x.joined and x is not joining[0] and x not in waiting \
                    and x.silent_since is None and now - x.heard_at > LOST_S:
                x.look_up()
                waiting.append(x)

    def open_shared():
        open_channel(dev, reader, CH_SHARED, ASSIGN_SHARED_MASTER, args.device,
                     TYPE_SHARED, TRANS_SHARED, handle)
        # No marker in this first message: its count is stale after a silence.
        main.marker_due = False
        send(MESG_BROADCAST_DATA_ID, CH_SHARED, main.shared_body())
        shared_open[0] = True
        main.restart()              # the gap is not missed events
        for x in members:
            x.heard_at = time.monotonic()

    def pump(until: float) -> None:
        r = reader.next_frame(min(until, time.monotonic() + 0.25))
        if r:
            handle(r)
        watch()

    try:
        open_channel(dev, reader, CH_OWN, ASSIGN_MASTER, args.device, TYPE_LIGHT, TRANS_LIGHT)
        send(MESG_BROADCAST_DATA_ID, CH_OWN, main.own_body())
        open_shared()
        log("start", main=args.device, lights=lights, schedule=args.schedule)
        end = time.monotonic() + JOIN_S
        while not all(m.joined for m in members) or joining[0] is not None:
            if time.monotonic() > end:
                log("failed", reason=f"not every light connected in {JOIN_S:.0f} s",
                    connected=[m.joined for m in members])
                return 1
            pump(end)

        stuck = False
        for kind, mode, seconds in steps:
            end = time.monotonic() + seconds
            if kind == "silence":
                log("silence", seconds=seconds)
                shared_open[0] = False
                close_channel(dev, reader, CH_SHARED, handle)
                while time.monotonic() < end:
                    pump(end)
                open_shared()
                log("silence_end")
                continue
            main.set_mode(mode)
            log("mode", mode=mode)
            resent = time.monotonic()
            while time.monotonic() < end:
                pump(end)
                behind = [m.index for m in members
                          if m.joined and not m.left and m.mode_seen != mode]
                if behind and time.monotonic() - resent >= RETRY_S:
                    resent = time.monotonic()
                    main.set_mode(mode)
                    log("resend", mode=mode, behind=behind)
            behind = [m.index for m in members
                      if m.joined and not m.left and m.mode_seen != mode]
            if behind:
                stuck = True
                log("stuck", mode=mode, behind=behind)
        log("end", missed_tx_events=main.missed, collisions=collisions,
            write_stalls=dev.stalls, markers_skipped=markers_skipped[0],
            not_connected=[m.index for m in members if not m.joined or m.left])
        return 0 if all(m.joined and not m.left for m in members) and not stuck else 1
    finally:
        try:
            # 7.16.1: the main forwards an index 0 Disconnect four times.
            sent, stop = 0, time.monotonic() + 3.0
            while shared_open[0] and sent < 5 and time.monotonic() < stop:
                r = reader.next_frame(stop)
                if r and r[0] == MESG_RESPONSE_EVENT_ID \
                        and r[1][:3] == bytes([CH_SHARED, MESG_EVENT_ID, EVENT_TX]):
                    send(MESG_BROADCAST_DATA_ID, CH_SHARED, shared(disconnect_page(main.cid)))
                    sent += 1
        finally:
            close_stick(dev, reader)


# ── Frame loss ──────────────────────────────────────────────────────────


# One-sided 95 % t, by degrees of freedom, rounded up.
T95 = (6.32, 2.92, 2.36, 2.14, 2.02, 1.95, 1.90, 1.86, 1.84, 1.82, 1.80, 1.79,
       1.78, 1.77, 1.76)


def paired_bound(first: list, second: list):
    """(mean of second - first over blocks paired in order, its one-sided 95 %
    upper bound), or None under two pairs."""
    d = [b - a for a, b in zip(first, second, strict=True)]
    if len(d) < 2:
        return None
    mean = sum(d) / len(d)
    sd = (sum((x - mean) ** 2 for x in d) / (len(d) - 1)) ** 0.5
    return mean, mean + T95[min(len(d), 16) - 2] * sd / len(d) ** 0.5


def block_order(arms: int, blocks: int, seed: int) -> list[int]:
    """Shuffled in groups of `arms`, so each arm has equal blocks and no long
    run: the same seed gives the same order."""
    rng = random.Random(seed)
    order = []
    while len(order) < blocks:
        group = list(range(arms))
        rng.shuffle(group)
        order += group
    return order[:blocks]


def block_loss(got: int, seconds: float):
    """(expected, missed, % loss) of a block: the light sends one broadcast a
    period, so a frame the stick never reported is lost too. More frames than
    were sent give a negative loss, which is shown as it is."""
    expected = round(seconds / PERIOD_S)
    missed = expected - got
    return expected, missed, 100.0 * missed / expected


def verdict(arm_loss: list, difference):
    """(exit status, text) of a two-arm run. `arm_loss`: % per arm.
    `difference`: paired_bound() of the blocks' losses."""
    lo, hi = LOSS_BAND
    outside = [round(x, 2) for x in arm_loss if not lo <= x <= hi]
    if outside or difference is None:
        return 2, (f"does not count: loss {outside} % outside {lo:g}-{hi:g} %"
                   if outside else "does not count: under two block pairs")
    if difference[1] <= LOSS_MARGIN:
        return 0, f"pass: upper bound {difference[1]:.2f} points, at most {LOSS_MARGIN:g}"
    return 1, f"fail: upper bound {difference[1]:.2f} points, over {LOSS_MARGIN:g}"


def switch_confirmed(port, said: str, switch: str, query: str) -> tuple:
    """Whether the console answered `switch` at the block's start and, asked
    with `query`, still answers it at the block's end: (confirmed, what it
    said then)."""
    port.write((query + "\r\n").encode("ascii"))
    now = ""
    for _ in range(10):               # the port's timeout: 1 s at most
        now += port.read(port.in_waiting or 1).decode("ascii", "replace")
        if switch in (x.strip() for x in now.split("\n")[:-1]):
            break
    # Only a line that ended counts: "h 2" may be the start of "h 20".
    def ended(text):
        return [x.strip() for x in text.split("\n")[:-1]]

    return switch in ended(said) and switch in ended(now), now.strip()


def loss(args) -> int:
    """Count a light's 0x23 broadcasts per block against the number sent.
    With --switch, at each block's start a line goes to a serial port. The
    console must answer with that line, and again to --switch-query at the
    block's end, or the run does not count."""
    switches = args.switch or [""]
    order = block_order(len(switches), args.blocks, args.seed)
    log = Log(args.log)
    port = None
    if args.switch:
        import serial
        port = serial.Serial(args.switch_port, 115200, timeout=0.1)
        port.dtr = True
    dev, reader = open_stick(args.serial, args.port)
    totals = [[0, 0] for _ in switches]     # got, expected
    losses = [[] for _ in switches]         # per block, in percent
    unconfirmed = []                        # blocks whose switch is not known
    try:
        open_channel(dev, reader, 0, ASSIGN_SLAVE, args.device, TYPE_LIGHT, 0)
        end = time.monotonic() + 60.0
        while True:                       # count nothing before it tracks
            r = reader.next_frame(min(end, time.monotonic() + 0.5))
            if r and r[0] == MESG_BROADCAST_DATA_ID:
                break
            if time.monotonic() > end:
                raise RuntimeError("the light was not found in 60 s")
        for n, arm in enumerate(order):
            if port:
                port.reset_input_buffer()
                port.write((switches[arm] + "\r\n").encode("ascii"))
            start = time.monotonic() + args.settle
            got = rx_fail = searches = 0
            while time.monotonic() < start + args.block:
                r = reader.next_frame(start + args.block)
                if not r or not start <= time.monotonic() < start + args.block:
                    continue
                if r[0] == MESG_BROADCAST_DATA_ID:
                    got += 1
                elif r[0] == MESG_RESPONSE_EVENT_ID and r[1][1:2] == bytes([MESG_EVENT_ID]):
                    rx_fail += r[1][2] == EVENT_RX_FAIL
                    searches += r[1][2] == EVENT_GO_TO_SEARCH
            expected, missed, pct = block_loss(got, args.block)
            totals[arm][0] += got
            totals[arm][1] += expected
            losses[arm].append(pct)
            extra = {}
            if port:
                said = port.read(port.in_waiting).decode("ascii", "replace")
                ok, then = switch_confirmed(port, said, switches[arm], args.switch_query)
                extra = {"console": said.strip(), "console_end": then, "confirmed": ok}
                if not ok:
                    unconfirmed.append(n)
            log("block", n=n, arm=arm, switch=switches[arm], got=got, expected=expected,
                loss_pct=round(pct, 2), rx_fail=rx_fail, went_to_search=searches,
                **extra)
        arm_loss = []
        for arm, (got, expected) in enumerate(totals):
            arm_loss.append(100.0 * (expected - got) / expected)
            log("total", arm=arm, switch=switches[arm], got=got, expected=expected,
                loss_pct=round(arm_loss[-1], 2))
        if len(switches) != 2:
            log("verdict", exit=3, result="no verdict, pilot: one arm only")
            return 3
        bound = paired_bound(*losses)
        if bound:
            log("difference", second_minus_first_points=round(bound[0], 2),
                upper_95=round(bound[1], 2))
        status, text = verdict(arm_loss, bound)
        if unconfirmed:
            status, text = 2, f"does not count: switch not confirmed in blocks {unconfirmed}"
        log("verdict", exit=status, result=text)
        return status
    finally:
        close_stick(dev, reader)
        if port:
            port.close()


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("run", "loss", "reset"):
        p = sub.add_parser(name)
        p.add_argument("--serial", help="USB serial of the stick")
        p.add_argument("--port", help="UART port of the stick")
        p.add_argument("--log", help="append events here as JSON lines")
        if name == "reset":
            continue
        if name == "run":
            p.add_argument("--lights", required=True, help="device numbers of the secondaries")
            p.add_argument("--schedule", required=True, help="mode:seconds,...")
            p.add_argument("--device", type=int, default=4242, help="the main's device number")
            p.add_argument("--controller-id", type=int, default=0x52)
            p.add_argument("--no-marker-reload", dest="marker_reload", action="store_false",
                           help="leave a skipped marker's old count (shows the fault)")
        else:
            p.add_argument("--device", type=int, required=True)
            p.add_argument("--blocks", type=int, default=16)
            p.add_argument("--block", type=float, default=60.0, help="seconds counted")
            p.add_argument("--settle", type=float, default=2.0)
            p.add_argument("--switch", action="append", help="text sent at a block's start; "
                                                            "give one per arm")
            p.add_argument("--switch-port")
            p.add_argument("--switch-query", default="h",
                           help="what makes the console answer with the switch it has")
            p.add_argument("--seed", type=int, default=1)
    args = ap.parse_args(argv)
    if args.cmd == "loss" and args.switch and not args.switch_port:
        ap.error("--switch needs --switch-port")
    if args.cmd == "loss" and args.block < 1.0:
        ap.error("--block: at least 1 s")
    if args.cmd == "loss" and args.switch and (
            len(args.switch) != 2 or args.blocks % 2 or args.blocks < 4):
        ap.error("--switch: give two, with an even --blocks of at least 4")
    if args.cmd == "reset":
        close_stick(*open_stick(args.serial, args.port))
        return 0
    return run(args) if args.cmd == "run" else loss(args)


if __name__ == "__main__":
    sys.exit(main())
