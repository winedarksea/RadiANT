#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""A bike light network's main light on a Garmin (or RadiANT) ANT stick, for
the flash-timing bench, plus a frame-loss counter.

This is a SECOND implementation of the main light. It was written from
docs/device-profiles.md 3.21 and the ANT+ Bike Lights Rev 2.0 text (D00001621)
that section cites, so it does not use tools/ant_pages.py, its LightMaster or
LightController, or radiant_light_master. It is not another maker's product.
Two details 3.21 does not spell out were read from the C codec to agree with
it: the position of the signature (byte 2) and version (byte 3) in the
RadiANT network clock page 0xF8, and nothing else.

The stick has no LED: it is the main light of the network, and the lights under
test are its secondaries. As the controller of each light it also sends the
Disconnect and Connect pages, on that light's own 0x23 channel.

    # three secondaries, modes 6, 7 and 63, five minutes each
    python tools/flash_timing_light.py run --lights 111,222,333 \\
        --schedule 6:300,7:300,63:300 --log build/main.jsonl

    # "silence:20" in a schedule closes the shared channel for 20 s

    # frame loss of one light's 0x23 channel in blocks
    python tools/flash_timing_light.py loss --device 111 --blocks 16 --block 60

Channels: 0 the main's own 0x23 (master), 1 the 0x24 shared master, 2.. one
slave per secondary's 0x23. All 4084 counts, RF 57.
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

ANT_PLUS_KEY = bytes([0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45])
RF_FREQ = 57
PERIOD = 4084                       # 1/32768 s
PERIOD_S = PERIOD / 32768.0
TYPE_LIGHT, TYPE_SHARED = 0x23, 0x24
TRANS_LIGHT, TRANS_SHARED = 0x05, 0x06
CH_OWN, CH_SHARED, CH_FIRST_SLAVE = 0, 1, 2
ASSIGN_SLAVE, ASSIGN_MASTER, ASSIGN_SHARED_MASTER = 0x00, 0x10, 0x30
EVENT_RX_FAIL, EVENT_TX, EVENT_CHANNEL_CLOSED = 0x02, 0x03, 0x07

PAGE_STATE, PAGE_CAPS, PAGE_DISCONNECT, PAGE_CONNECT, PAGE_SETTINGS = 1, 2, 0x20, 0x21, 0x22
PAGE_REQUEST, PAGE_PHASE = 0x46, 0xF8
MARKER_EVERY = 8
STATE_STEADY = 3                    # Connect, Table 7-36
CMD_TYPE_ANY = 15                   # page 34 light type, Table 7-41
RETRY_S = 2.0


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
    messages so far; the network clock marker carries it (3.21)."""

    def __init__(self, device: int, indices, controller_id: int = 0x52, mode: int = 1):
        self.device = device
        self.indices = list(indices)
        self.cid = controller_id
        self.mode = mode
        self.count = 0
        self.seq = 0
        self.commands = 0             # copies of the current command to send
        self.marker_due = False
        self.poll = 0                 # polls made, two per light
        self.events = 0               # page 1 repeats on 0x23
        self.slot = 0
        self.missed = 0               # EVENT_TX the host did not see
        self._last_tx = None

    def set_mode(self, mode: int) -> None:
        self.mode = mode
        self.seq = (self.seq + 1) % 255
        self.commands = 2             # two broadcasts at address 0
        self.events = 3

    def tx_event(self, now: float) -> bytes:
        """A shared message went out: the next one."""
        step = 1
        if self._last_tx is not None:
            step = max(1, round((now - self._last_tx) / PERIOD_S))
        self._last_tx = now
        self.missed += step - 1
        before = self.count
        self.count += step
        if before // MARKER_EVERY != self.count // MARKER_EVERY:
            self.marker_due = True
        return self.shared_body()

    def shared_body(self) -> bytes:
        if self.commands:
            self.commands -= 1
            return shared(settings_page(0, self.seq, self.cid, self.mode))
        if self.marker_due:
            self.marker_due = False
            n = (self.count + 1) & 0xFFFF     # the message it goes out in
            return bytes([0, PAGE_PHASE, 0x52, 1, self.mode, n & 0xFF, n >> 8, 0])
        k = (self.poll // 2) % len(self.indices)
        self.poll += 1
        return request_page(self.indices[k])

    def own_body(self) -> bytes:
        """The 0x23 rotation: page 1 (three times after a change), 2, 80, 81."""
        page1 = bytes([PAGE_STATE, 1, 3 << 5, 0, self.seq if self.seq else 0xFF, 0xFF,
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
        body = rotation[self.slot]
        self.slot = (self.slot + 1) % 4
        return body


class Member:
    """The controller's side of one secondary, on its own 0x23 channel: leave
    any network, connect to ours as `index`, then watch its page 1."""

    def __init__(self, index: int, main: MainLight):
        self.index = index
        self.main = main
        self.state = None             # last page 1
        self.fresh = False            # it has shown index 0 since we started
        self.sent_at = -1e9
        self.mode_seen = None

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


def command(dev, reader, msg_id: int, payload: bytes) -> None:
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


def open_stick(serial, port):
    dev = open_device(True, serial=serial, port=port, baud=115200)
    reader = FrameReader(dev)
    if not reset_stack(dev, reader):
        raise RuntimeError("no startup message after reset")
    command(dev, reader, MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY)
    return dev, reader


def open_channel(dev, reader, ch: int, kind: int, device: int, dtype: int,
                 trans: int) -> None:
    command(dev, reader, MESG_ASSIGN_CHANNEL_ID, bytes([ch, kind, 0]))
    command(dev, reader, MESG_CHANNEL_ID_ID,
            bytes([ch, device & 0xFF, device >> 8, dtype, trans]))
    command(dev, reader, MESG_CHANNEL_RADIO_FREQ_ID, bytes([ch, RF_FREQ]))
    command(dev, reader, MESG_CHANNEL_MESG_PERIOD_ID, bytes([ch, PERIOD & 0xFF, PERIOD >> 8]))
    if kind == ASSIGN_SLAVE:
        command(dev, reader, MESG_CHANNEL_SEARCH_TIMEOUT_ID, bytes([ch, 255]))
    command(dev, reader, MESG_OPEN_CHANNEL_ID, bytes([ch]))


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

    def send(msg_id, ch, body):
        dev.write(EP_OUT, frame(msg_id, bytes([ch]) + body))

    def open_shared():
        open_channel(dev, reader, CH_SHARED, ASSIGN_SHARED_MASTER, args.device,
                     TYPE_SHARED, TRANS_SHARED)
        # No marker in this first message: its count is stale after a silence.
        main.marker_due = False
        send(MESG_BROADCAST_DATA_ID, CH_SHARED, main.shared_body())

    def close_shared():
        command(dev, reader, MESG_CLOSE_CHANNEL_ID, bytes([CH_SHARED]))
        end = time.monotonic() + 2.0
        while time.monotonic() < end:
            r = reader.next_frame(end)
            if r and r[0] == MESG_RESPONSE_EVENT_ID and r[1][:3] == bytes(
                    [CH_SHARED, MESG_EVENT_ID, EVENT_CHANNEL_CLOSED]):
                break
        command(dev, reader, MESG_UNASSIGN_CHANNEL_ID, bytes([CH_SHARED]))

    def pump(until: float) -> None:
        r = reader.next_frame(min(until, time.monotonic() + 0.25))
        if not r:
            return
        msg_id, body = r
        now = time.monotonic()
        if msg_id == MESG_RESPONSE_EVENT_ID and len(body) >= 3 and body[1] == MESG_EVENT_ID \
                and body[2] == EVENT_TX:
            if body[0] == CH_SHARED:
                send(MESG_BROADCAST_DATA_ID, CH_SHARED, main.tx_event(now))
            elif body[0] == CH_OWN:
                send(MESG_BROADCAST_DATA_ID, CH_OWN, main.own_body())
        elif msg_id in (MESG_BROADCAST_DATA_ID, MESG_ACKNOWLEDGED_DATA_ID) and len(body) >= 9:
            ch, data = body[0], bytes(body[1:9])
            if ch == CH_SHARED and data[1] == PAGE_STATE:
                for m in members:
                    if m.index == data[0]:
                        m.mode_seen = state_fields(shared(data))["mode"]
            elif CH_FIRST_SLAVE <= ch < CH_FIRST_SLAVE + len(members) \
                    and msg_id == MESG_BROADCAST_DATA_ID:
                m = members[ch - CH_FIRST_SLAVE]
                was = m.connected
                page = m.on_page(data, now)
                if page is not None:
                    send(MESG_ACKNOWLEDGED_DATA_ID, ch, page)
                if was != m.connected:
                    log("connected" if m.connected else "left", index=m.index,
                        device=lights[ch - CH_FIRST_SLAVE])

    try:
        open_channel(dev, reader, CH_OWN, ASSIGN_MASTER, args.device, TYPE_LIGHT, TRANS_LIGHT)
        send(MESG_BROADCAST_DATA_ID, CH_OWN, main.own_body())
        open_shared()
        for k, device in enumerate(lights):
            open_channel(dev, reader, CH_FIRST_SLAVE + k, ASSIGN_SLAVE, device, TYPE_LIGHT, 0)
        log("start", main=args.device, lights=lights, schedule=args.schedule)
        end = time.monotonic() + 60.0
        while not all(m.connected for m in members):
            if time.monotonic() > end:
                log("failed", reason="not every light connected in 60 s",
                    connected=[m.connected for m in members])
                return 1
            pump(end)

        for kind, mode, seconds in steps:
            end = time.monotonic() + seconds
            if kind == "silence":
                log("silence", seconds=seconds)
                close_shared()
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
                behind = [m.index for m in members if m.mode_seen != mode]
                if behind and time.monotonic() - resent >= RETRY_S:
                    resent = time.monotonic()
                    main.set_mode(mode)
                    log("resend", mode=mode, behind=behind)
        log("end", missed_tx_events=main.missed)
        return 0
    finally:
        try:
            # 7.16.1: the main forwards an index 0 Disconnect four times.
            for _ in range(4):
                send(MESG_BROADCAST_DATA_ID, CH_SHARED, shared(disconnect_page(main.cid)))
                time.sleep(PERIOD_S)
        finally:
            close_device(dev)


# ── Frame loss ──────────────────────────────────────────────────────────


# One-sided 95 % t, by degrees of freedom.
T95 = (6.31, 2.92, 2.35, 2.13, 2.02, 1.94, 1.89, 1.86, 1.83, 1.81, 1.80, 1.78,
       1.77, 1.76, 1.75)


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


def loss(args) -> int:
    """Count a light's 0x23 broadcasts and the stick's missed ones per block.
    With --switch, at each block's start a line goes to a serial port."""
    switches = args.switch or [""]
    order = block_order(len(switches), args.blocks, args.seed)
    log = Log(args.log)
    port = None
    if args.switch:
        import serial
        port = serial.Serial(args.switch_port, 115200, timeout=0.1)
        port.dtr = True
    dev, reader = open_stick(args.serial, args.port)
    totals = [[0, 0] for _ in switches]
    losses = [[] for _ in switches]     # per block, in percent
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
                port.write((switches[arm] + "\r\n").encode("ascii"))
            start = time.monotonic()
            got = missed = 0
            while time.monotonic() < start + args.settle + args.block:
                r = reader.next_frame(start + args.settle + args.block)
                if not r or time.monotonic() < start + args.settle:
                    continue
                if r[0] == MESG_BROADCAST_DATA_ID:
                    got += 1
                elif r[0] == MESG_RESPONSE_EVENT_ID and r[1][1:3] == bytes(
                        [MESG_EVENT_ID, EVENT_RX_FAIL]):
                    missed += 1
            totals[arm][0] += got
            totals[arm][1] += missed
            losses[arm].append(100.0 * missed / max(1, got + missed))
            # got + missed falls short if the channel dropped to search.
            log("block", n=n, arm=arm, switch=switches[arm], got=got, missed=missed,
                expected=round(args.block / PERIOD_S))
        for arm, (got, missed) in enumerate(totals):
            seen = got + missed
            log("total", arm=arm, switch=switches[arm], got=got, missed=missed,
                loss_pct=round(100.0 * missed / seen, 2) if seen else None)
        if len(switches) == 2 and (bound := paired_bound(*losses)):
            log("difference", second_minus_first_points=round(bound[0], 2),
                upper_95=round(bound[1], 2))
        return 0
    finally:
        close_device(dev)
        if port:
            port.close()


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("run", "loss"):
        p = sub.add_parser(name)
        p.add_argument("--serial", help="USB serial of the stick")
        p.add_argument("--port", help="UART port of the stick")
        p.add_argument("--log", help="append events here as JSON lines")
        if name == "run":
            p.add_argument("--lights", required=True, help="device numbers of the secondaries")
            p.add_argument("--schedule", required=True, help="mode:seconds,...")
            p.add_argument("--device", type=int, default=4242, help="the main's device number")
            p.add_argument("--controller-id", type=int, default=0x52)
        else:
            p.add_argument("--device", type=int, required=True)
            p.add_argument("--blocks", type=int, default=16)
            p.add_argument("--block", type=float, default=60.0, help="seconds counted")
            p.add_argument("--settle", type=float, default=2.0)
            p.add_argument("--switch", action="append", help="text sent at a block's start; "
                                                            "give one per arm")
            p.add_argument("--switch-port")
            p.add_argument("--seed", type=int, default=1)
    args = ap.parse_args(argv)
    if args.cmd == "loss" and args.switch and not args.switch_port:
        ap.error("--switch needs --switch-port")
    return run(args) if args.cmd == "run" else loss(args)


if __name__ == "__main__":
    sys.exit(main())
