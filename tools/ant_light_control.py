#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Command an ANT+ bike light (device type 0x23) from the host, through a
RadiANT dongle used as a plain ANT stick: the L2 controller of Bike Lights
Rev 2.0, ap.LightController, which mirrors radiant_light_controller.c.

    # Connect, two modes, off, Disconnect; each confirmed by the light's page 1
    python tools/ant_light_control.py --device 12345 \\
        --do connect,mode:6,mode:7,off,disconnect

    # Bench probe 1 (5.6): does the light take page 34 WITHOUT a Connect?
    python tools/ant_light_control.py --device 12345 --do mode:6,off

    # Watch the keep-alive hold a connected light for 3 minutes
    python tools/ant_light_control.py --device 12345 --do connect,wait:180,disconnect

Steps (--do, comma separated):
    connect            page 33, index 1 (the light becomes a main light)
    mode:N             page 34, mode N, low beam
    off                page 34, beam off
    disconnect         page 32, index 0
    wait:S             S seconds of plain tracking (the keep-alive runs)

Every step prints its result (ok / failed / lost) and the time from its first
send to the confirming page 1. Exit status 0 only if every step was ok.

The light's channel ID (device number and transmission type) is read back
from the stick once the slave is tracking: Connect and the keep-alive carry
it (7.17.7, 7.13).
"""

from __future__ import annotations

import argparse
import sys
import time

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])

import ant_pages as ap  # noqa: E402
from ant_wire import (EVENT_CHANNEL_CLOSED, EVENT_RX_SEARCH_TIMEOUT,  # noqa: E402
                      EVENT_TRANSFER_TX_COMPLETED, EVENT_TRANSFER_TX_FAILED,
                      MESG_ACKNOWLEDGED_DATA_ID, MESG_BROADCAST_DATA_ID,
                      MESG_BURST_DATA_ID, MESG_EVENT_ID,
                      MESG_RESPONSE_EVENT_ID)

CHANNEL = 0


def parse_steps(text: str) -> list[tuple[str, int]]:
    """'connect,mode:6,off' -> [('connect', 0), ('mode', 6), ('off', 0)]."""
    steps = []
    for part in filter(None, (p.strip() for p in text.split(","))):
        name, _, arg = part.partition(":")
        if name in ("connect", "off", "disconnect"):
            if arg:
                raise ValueError(f"{name} takes no argument")
            steps.append((name, 0))
        elif name in ("mode", "wait"):
            if not arg.isdigit():
                raise ValueError(f"{name} needs a number: {part}")
            n = int(arg)
            if name == "mode" and not 1 <= n <= 63:
                raise ValueError(f"mode {n}: 1-63 (off for 0)")
            steps.append((name, n))
        else:
            raise ValueError(f"unknown step {part!r}")
    return steps


class LightSession:
    """The host side of one light: frames in (on_frame), acknowledged pages
    out (through `send`), paced like a head unit: at most one frame right
    after each broadcast from the light. No I/O of its own, so the tests
    drive it against ap.LightMaster."""

    def __init__(self, send, controller_id: int, now_ms: int):
        self.send = send
        self.ctl = ap.LightController(controller_id, now_ms)
        self.started_ms = None
        self.lost = False

    def on_frame(self, msg_id: int, body: bytes, now_ms: int) -> None:
        if msg_id in (MESG_BROADCAST_DATA_ID, MESG_ACKNOWLEDGED_DATA_ID,
                      MESG_BURST_DATA_ID) and len(body) >= 9:
            self.ctl.rx(bytes(body[1:9]), now_ms)
            if msg_id == MESG_BROADCAST_DATA_ID:
                frame_ = self.ctl.next(now_ms)
                if frame_ is not None:
                    if self.started_ms is None:
                        self.started_ms = now_ms
                    self.send(frame_)
            return
        if msg_id != MESG_RESPONSE_EVENT_ID or len(body) < 3:
            return
        if body[1] == MESG_ACKNOWLEDGED_DATA_ID and body[2] != 0:
            # Refused by the stick, never on air: a command waits confirm_ms
            # as if unanswered instead of burning a try at once (as
            # apps/dongle_thread/src/light_ctrl.c does).
            self.ctl.tx_result(self.ctl.tx == "cmd", now_ms)
        elif body[1] == MESG_EVENT_ID:
            if body[2] == EVENT_TRANSFER_TX_COMPLETED:
                self.ctl.tx_result(True, now_ms)
            elif body[2] == EVENT_TRANSFER_TX_FAILED:
                self.ctl.tx_result(False, now_ms)
            elif body[2] in (EVENT_RX_SEARCH_TIMEOUT, EVENT_CHANNEL_CLOSED):
                self.lost = True
                self.ctl.lost()

    def begin(self, step: tuple[str, int]) -> None:
        name, n = step
        self.started_ms = None
        # This light: index 1 once it is a main light, else 0 (an
        # unconnected light ignores any other index).
        st = self.ctl.state
        index = ap.LGT_INDEX_MAIN if st and st["light_index"] == ap.LGT_INDEX_MAIN else 0
        if name == "connect":
            self.ctl.connect()
        elif name == "mode":
            self.ctl.settings(index, beam=ap.LGT_BEAM_LOW, mode=n)
        elif name == "off":
            self.ctl.settings(index, beam=ap.LGT_BEAM_OFF)
        elif name == "disconnect":
            self.ctl.disconnect()


def open_light_slave(device: int, serial: str | None, port: str | None,
                     baud: int = 115200):
    """A bidirectional 0x23 slave, tracking; returns (dev, reader, device
    number, transmission type) as the stick paired it."""
    from ant_fec_control import ANT_PLUS_FREQ, ANT_PLUS_KEY, command
    from ant_probe import EP_OUT, FrameReader, frame, open_device, reset_stack
    from ant_wire import (MESG_ASSIGN_CHANNEL_ID, MESG_CHANNEL_ID_ID,
                          MESG_CHANNEL_MESG_PERIOD_ID,
                          MESG_CHANNEL_RADIO_FREQ_ID,
                          MESG_CHANNEL_SEARCH_TIMEOUT_ID, MESG_NETWORK_KEY_ID,
                          MESG_OPEN_CHANNEL_ID, MESG_REQUEST_ID)

    dev = open_device(True, serial=serial, port=port, baud=baud)
    reader = FrameReader(dev)
    if not reset_stack(dev, reader):
        raise RuntimeError("no startup message after reset")
    steps = [
        (MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY, "network key"),
        (MESG_ASSIGN_CHANNEL_ID, bytes([CHANNEL, 0x00, 0x00]), "assign"),
        (MESG_CHANNEL_ID_ID, bytes([CHANNEL, device & 0xFF, device >> 8,
                                    ap.LGT_DEVICE_TYPE, 0]),
         f"channel id #{device}"),
        (MESG_CHANNEL_RADIO_FREQ_ID, bytes([CHANNEL, ap.LGT_RF_FREQ]), "rf"),
        (MESG_CHANNEL_MESG_PERIOD_ID,
         bytes([CHANNEL, ap.LGT_PERIOD & 0xFF, ap.LGT_PERIOD >> 8]), "period"),
        (MESG_CHANNEL_SEARCH_TIMEOUT_ID, bytes([CHANNEL, 12]), "search 30 s"),
        (MESG_OPEN_CHANNEL_ID, bytes([CHANNEL]), "open"),
    ]
    for msg_id, payload, name in steps:
        if not command(dev, reader, msg_id, payload, name):
            raise RuntimeError(f"{name} refused")
    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline:
        r = reader.next_frame(min(deadline, time.monotonic() + 1.0))
        if r and r[0] == MESG_BROADCAST_DATA_ID:
            break
    else:
        raise RuntimeError(f"light #{device} not found in 30 s")
    dev.write(EP_OUT, frame(MESG_REQUEST_ID, bytes([CHANNEL, MESG_CHANNEL_ID_ID])))
    deadline = time.monotonic() + 2.0
    while time.monotonic() < deadline:
        r = reader.next_frame(deadline)
        if r and r[0] == MESG_CHANNEL_ID_ID and len(r[1]) >= 5:
            return dev, reader, r[1][1] | (r[1][2] << 8), r[1][4]
    raise RuntimeError("no channel ID from the stick")


def now_ms() -> int:
    return int(time.monotonic() * 1000) & 0xFFFFFFFF


def run(dev, reader, steps, controller_id: int, device: int, trans: int) -> bool:
    from ant_probe import EP_OUT, frame

    def send(payload: bytes) -> None:
        dev.write(EP_OUT, frame(MESG_ACKNOWLEDGED_DATA_ID, bytes([CHANNEL]) + payload))

    s = LightSession(send, controller_id, now_ms())
    s.ctl.set_light(device, trans)
    print(f"light #{device} tt {trans:#04x}, controller id {controller_id}")
    all_ok = True
    for step in steps:
        if step[0] == "wait":
            end = time.monotonic() + step[1]
            while time.monotonic() < end and not s.lost:
                r = reader.next_frame(min(end, time.monotonic() + 0.25))
                if r:
                    s.on_frame(r[0], r[1], now_ms())
            print(f"  wait {step[1]} s: connected={s.ctl.connected}")
            continue
        while s.ctl.state is None and not s.lost:   # Connect needs page 1
            r = reader.next_frame(time.monotonic() + 0.25)
            if r:
                s.on_frame(r[0], r[1], now_ms())
        n_done = len(s.ctl.done)
        s.begin(step)
        end = time.monotonic() + 30.0
        while len(s.ctl.done) == n_done and time.monotonic() < end:
            r = reader.next_frame(min(end, time.monotonic() + 0.25))
            if r:
                s.on_frame(r[0], r[1], now_ms())
        result = s.ctl.done[-1][1] if len(s.ctl.done) > n_done else "no result"
        took = ((now_ms() - s.started_ms) & 0xFFFFFFFF
                if s.started_ms is not None else -1)
        st = s.ctl.state or {}
        print(f"  {step[0]}{':' + str(step[1]) if step[0] == 'mode' else ''}: "
              f"{result} in {took} ms, {s.ctl.sends} send(s); page 1 index "
              f"{st.get('light_index')} mode {st.get('mode')} seq {st.get('seq')}")
        all_ok &= result == ap.LGT_CTRL_OK
        if s.lost:
            print("  the light was lost")
            return False
    return all_ok


def main(argv=None) -> int:
    ap_ = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap_.add_argument("--device", type=int, required=True,
                     help="the light's device number")
    ap_.add_argument("--do", required=True, help="steps, see the module doc")
    ap_.add_argument("--controller-id", type=int, default=0x52,
                     help="7.17.3: the LSB of a serial; default 0x52")
    ap_.add_argument("--serial", help="USB serial of the stick")
    ap_.add_argument("--port", help="UART port of the stick")
    args = ap_.parse_args(argv)
    try:
        steps = parse_steps(args.do)
    except ValueError as e:
        ap_.error(str(e))
    dev, reader, device, trans = open_light_slave(args.device, args.serial, args.port)
    try:
        return 0 if run(dev, reader, steps, args.controller_id, device, trans) else 1
    finally:
        from ant_probe import close_device
        close_device(dev)


if __name__ == "__main__":
    sys.exit(main())
