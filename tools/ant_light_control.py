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

    # Page 34's brake and auto intensity: force, cancel, force and let it
    # time out, then auto on and off
    python tools/ant_light_control.py --device 12345 \\
        --do mode:6,brake:force,wait:2,brake:cancel,brake:force,wait:6,auto:on,auto:off

    # Watch the keep-alive hold a connected light for 3 minutes
    python tools/ant_light_control.py --device 12345 --do connect,wait:180,disconnect

    # A network (L3, 5.2.3): the first light is the main light, the others
    # its secondaries 2, 3, ...; then light 2 alone, then every light
    python tools/ant_light_control.py --device 25738,59429 \
        --do connect,mode:6@2,mode:7,off,disconnect

Steps (--do, comma separated):
    connect            page 33. One light: index 1 (it becomes a main light).
                       Several: the first gets index 1 and the number of
                       others, then each other light, on its own channel,
                       index 2, 3, ... and the main light's channel ID. Only
                       when every light shows index 0 (5.2.2); otherwise
                       disconnect first (recreating is the user's call).
    mode:N[@I]         page 34, mode N, low beam
    off[@I]            page 34, beam off
    brake:force[@I]    page 34 Brake Override 1: force a brake event (a
                       light with Synchronous Brake Light shows it until a
                       cancel or its own timeout, 5 s on RadiANT)
    brake:cancel[@I]   page 34 Brake Override 2: cancel it
    auto:on[@I]        page 34 Auto Intensity 2: enable
    auto:off[@I]       page 34 Auto Intensity 1: disable
    intensity:N[@I]    page 34 Adjust Intensity, N % (0-100): a light that
                       is intensity capable and on takes it until its next
                       mode change
                       The brake, auto and intensity steps change nothing
                       else: mode 0 and beam 0, no change.
                       One light: to itself. Several: through the main
                       light, to light index I (default 0, every light).
    disconnect         page 32, index 0, to the main light (every light)
    sync:on[@I]        RadiANT page 0xFA: group sync across riders on or off,
    sync:off[@I]       confirmed by the light's page 1 echoing its sequence
                       number (a light without group sync never echoes: the
                       step fails). One light: to itself. Several: to the
                       main light (its whole network), or with @I to the
                       light showing index I, on its own channel.
    wait:S             S seconds of plain tracking (the keep-alive runs)

Every step prints its result (ok / failed / lost) and the time from its first
send to the confirming page 1. Exit status 0 only if every step was ok.

The light's channel ID (device number and transmission type) is read back
from the stick once the slave is tracking: Connect and the keep-alive carry
it (7.17.7, 7.13). Each light gets its own slave channel, 0, 1, ...; the
secondaries' channels stay open after the network formed, to watch each
light's own page 1 (only the main light's controller sends the keep-alive).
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

STEADY = 3      # Connect light state (7.17.5)
READY_TIMEOUT_S = 30.0   # every light's first page 1, after the slaves opened


def parse_steps(text: str) -> list[tuple[str, int, int | None]]:
    """'connect,mode:6@2,off' -> [('connect', 0, None), ('mode', 6, 2),
    ('off', 0, None)]: (step, number, light index or None). For brake and
    auto the number is page 34's field: brake:force 1, brake:cancel 2,
    auto:on 2, auto:off 1."""
    steps = []
    for part in filter(None, (p.strip() for p in text.split(","))):
        part, at, where = part.partition("@")
        index = None
        name, _, arg = part.partition(":")
        if at:
            if name not in ("mode", "off", "sync", "brake", "auto", "intensity") \
                    or not where.isdigit() or not 0 <= int(where) <= ap.LGT_INDEX_MAX:
                raise ValueError(
                    f"@index 0-63 on mode/off/sync/brake/auto/intensity only: "
                    f"{part}@{where}")
            index = int(where)
        if name in ("connect", "off", "disconnect"):
            if arg:
                raise ValueError(f"{name} takes no argument")
            steps.append((name, 0, index))
        elif name in ("mode", "wait", "intensity"):
            if not arg.isdigit():
                raise ValueError(f"{name} needs a number: {part}")
            n = int(arg)
            if name == "mode" and not 1 <= n <= 63:
                raise ValueError(f"mode {n}: 1-63 (off for 0)")
            if name == "intensity" and n > 100:
                raise ValueError(f"intensity {n}: 0-100 %")
            steps.append((name, n, index))
        elif name == "sync":
            if arg not in ("on", "off"):
                raise ValueError(f"sync:on or sync:off: {part}")
            steps.append((name, 1 if arg == "on" else 0, index))
        elif name == "brake":
            if arg not in ("force", "cancel"):
                raise ValueError(f"brake:force or brake:cancel: {part}")
            steps.append((name, 1 if arg == "force" else 2, index))
        elif name == "auto":
            if arg not in ("on", "off"):
                raise ValueError(f"auto:on or auto:off: {part}")
            steps.append((name, 2 if arg == "on" else 1, index))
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
        self.changed_ms = now_ms      # when its own light index last changed

    def on_frame(self, msg_id: int, body: bytes, now_ms: int) -> None:
        if msg_id in (MESG_BROADCAST_DATA_ID, MESG_ACKNOWLEDGED_DATA_ID,
                      MESG_BURST_DATA_ID) and len(body) >= 9:
            before = self.ctl.state["light_index"] if self.ctl.state else None
            self.ctl.rx(bytes(body[1:9]), now_ms)
            after = self.ctl.state["light_index"] if self.ctl.state else None
            if before is not None and after != before:
                self.changed_ms = now_ms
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



class Lights:
    """The sessions of one run, one per light and channel (session k on
    channel k). A step becomes a queue of commands, each to one session,
    run in order: begin(step), then poll() after every frame until it
    returns a result. The network steps follow 5.2.3 as the Edge forms one:
    Connect index 1 with the count to the first light, then index 2, 3, ...
    with the main light's channel ID to the others, each confirmed before
    the next."""

    def __init__(self, sessions):
        self.sessions = sessions
        self.queue = []
        self.cur = None               # (session, len(done) before)
        self.plan = None

    def on_frame(self, msg_id: int, body: bytes, now_ms: int) -> None:
        if body and body[0] < len(self.sessions):
            self.sessions[body[0]].on_frame(msg_id, body, now_ms)

    def ready(self) -> bool:
        """Every light's page 1 heard (Connect carries its type back)."""
        return all(s.ctl.state is not None for s in self.sessions)

    def lost(self) -> bool:
        return any(s.lost for s in self.sessions)

    def main(self):
        """The session whose light shows index 1, else the first."""
        for s in self.sessions:
            if s.ctl.state and s.ctl.state["light_index"] == ap.LGT_INDEX_MAIN:
                return s
        return self.sessions[0]

    def begin(self, step, now_ms: int) -> None:
        name, n, index = step
        self.queue, self.cur, self.plan = [], None, None
        for s in self.sessions:
            s.started_ms = None
        if name == "connect" and len(self.sessions) > 1:
            seen = [dict(light_index=s.ctl.state["light_index"], rssi=ap.LGT_RSSI_NONE,
                         max_secondaries=0, changed_ms=s.changed_ms)
                    for s in self.sessions]
            self.plan = ap.lgt_net_plan(seen, now_ms)
            if self.plan["kind"] != ap.LGT_PLAN_FORM:
                return                    # poll() reports it
            if len(self.plan["secondary"]) != len(self.sessions) - 1:
                self.plan["kind"] = "too many lights"
                return
            # State "steady" in every Connect, as the Edge sends it (0x58).
            m = self.sessions[self.plan["main"]]
            self.queue.append((m, lambda: m.ctl.connect_main(STEADY, len(seen) - 1)))
            for k, i in enumerate(self.plan["secondary"]):
                sec = self.sessions[i]
                self.queue.append((sec, lambda sec=sec, k=k: sec.ctl.connect_secondary(
                    STEADY, 2 + k, m.ctl.device_number, m.ctl.trans_type)))
        elif name == "connect":
            s = self.sessions[0]
            self.queue.append((s, s.ctl.connect))
        elif name in ("mode", "off", "brake", "auto", "intensity"):
            # brake/auto/intensity: mode 0 and beam 0 (keep), only their
            # own field.
            kw = (dict(beam=ap.LGT_BEAM_LOW, mode=n) if name == "mode"
                  else dict(beam=ap.LGT_BEAM_OFF) if name == "off"
                  else dict(brake_setting=n) if name == "brake"
                  else dict(adjust_intensity=True, adjustment=n) if name == "intensity"
                  else dict(auto_setting=n))
            if len(self.sessions) > 1:
                s = self.main()
                li = 0 if index is None else index
            else:
                s = self.sessions[0]
                # This light: index 1 once it is a main light, else 0 (an
                # unconnected light ignores any other index).
                st = s.ctl.state
                main = st and st["light_index"] == ap.LGT_INDEX_MAIN
                li = index if index is not None else (ap.LGT_INDEX_MAIN if main else 0)
            self.queue.append((s, lambda: s.ctl.settings(li, **kw)))
        elif name == "disconnect":
            s = self.main()
            self.queue.append((s, s.ctl.disconnect))
        elif name == "sync":
            # 0xFA goes to one light under its own index (0 unconnected):
            # the main light takes it for its network and is not asked to
            # forward it, so @I names the light, on its own channel.
            if index is None:
                s = self.main() if len(self.sessions) > 1 else self.sessions[0]
            else:
                s = next((x for x in self.sessions if x.ctl.state
                          and x.ctl.state["light_index"] == index), None)
            if s is None:
                def nobody():
                    raise ValueError(f"no light shows index {index}")
                self.queue.append((self.sessions[0], nobody))
            else:
                self.queue.append((s, lambda: s.ctl.group_sync(bool(n))))

    def poll(self):
        """None while running, else the step's result: ap.LGT_CTRL_OK, the
        first command result that was not, or the plan that stopped it."""
        while True:
            if self.cur is not None:
                s, n = self.cur
                if len(s.ctl.done) == n:
                    return None
                result = s.ctl.done[-1][1]
                self.cur = None
                if result != ap.LGT_CTRL_OK:
                    self.queue = []
                    return result
            if not self.queue:
                if self.plan is not None and self.plan["kind"] != ap.LGT_PLAN_FORM:
                    return f"not formed: {self.plan['kind']}"
                return ap.LGT_CTRL_OK
            s, start = self.queue.pop(0)
            self.cur = (s, len(s.ctl.done))
            try:
                start()
            except (ValueError, RuntimeError) as e:
                self.queue, self.cur = [], None
                return f"refused: {e}"


def open_stick(serial: str | None, port: str | None, baud: int = 115200):
    """The stick, reset, with the ANT+ key on network 0: (dev, reader)."""
    from ant_fec_control import ANT_PLUS_KEY, command
    from ant_probe import FrameReader, open_device, reset_stack
    from ant_wire import MESG_NETWORK_KEY_ID

    dev = open_device(True, serial=serial, port=port, baud=baud)
    reader = FrameReader(dev)
    if not reset_stack(dev, reader):
        raise RuntimeError("no startup message after reset")
    if not command(dev, reader, MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY,
                   "network key"):
        raise RuntimeError("network key refused")
    return dev, reader


def open_light_slave(dev, reader, channel: int, device: int):
    """A bidirectional 0x23 slave on `channel`, tracking; returns the light's
    (device number, transmission type) as the stick paired it."""
    from ant_fec_control import command
    from ant_probe import EP_OUT, frame
    from ant_wire import (MESG_ASSIGN_CHANNEL_ID, MESG_CHANNEL_ID_ID,
                          MESG_CHANNEL_MESG_PERIOD_ID,
                          MESG_CHANNEL_RADIO_FREQ_ID,
                          MESG_CHANNEL_SEARCH_TIMEOUT_ID,
                          MESG_OPEN_CHANNEL_ID, MESG_REQUEST_ID)

    steps = [
        (MESG_ASSIGN_CHANNEL_ID, bytes([channel, 0x00, 0x00]), "assign"),
        (MESG_CHANNEL_ID_ID, bytes([channel, device & 0xFF, device >> 8,
                                    ap.LGT_DEVICE_TYPE, 0]),
         f"channel id #{device}"),
        (MESG_CHANNEL_RADIO_FREQ_ID, bytes([channel, ap.LGT_RF_FREQ]), "rf"),
        (MESG_CHANNEL_MESG_PERIOD_ID,
         bytes([channel, ap.LGT_PERIOD & 0xFF, ap.LGT_PERIOD >> 8]), "period"),
        (MESG_CHANNEL_SEARCH_TIMEOUT_ID, bytes([channel, 12]), "search 30 s"),
        (MESG_OPEN_CHANNEL_ID, bytes([channel]), "open"),
    ]
    for msg_id, payload, name in steps:
        if not command(dev, reader, msg_id, payload, name):
            raise RuntimeError(f"{name} refused")
    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline:
        r = reader.next_frame(min(deadline, time.monotonic() + 1.0))
        if r and r[0] == MESG_BROADCAST_DATA_ID and r[1][:1] == bytes([channel]):
            break
    else:
        raise RuntimeError(f"light #{device} not found in 30 s")
    dev.write(EP_OUT, frame(MESG_REQUEST_ID, bytes([channel, MESG_CHANNEL_ID_ID])))
    deadline = time.monotonic() + 2.0
    while time.monotonic() < deadline:
        r = reader.next_frame(deadline)
        if (r and r[0] == MESG_CHANNEL_ID_ID and len(r[1]) >= 5
                and r[1][0] == channel):
            return r[1][1] | (r[1][2] << 8), r[1][4]
    raise RuntimeError("no channel ID from the stick")


def now_ms() -> int:
    return int(time.monotonic() * 1000) & 0xFFFFFFFF


def run(dev, reader, steps, controller_id: int, lights,
        ready_timeout: float = READY_TIMEOUT_S) -> bool:
    """`lights`: (device number, trans type) per channel 0, 1, ...
    False if any step failed, a light was lost (also during a wait), or a
    light's page 1 did not come within `ready_timeout` seconds."""
    from ant_probe import EP_OUT, frame

    def sender(channel):
        def send(payload: bytes) -> None:
            dev.write(EP_OUT, frame(MESG_ACKNOWLEDGED_DATA_ID, bytes([channel]) + payload))
        return send

    sessions = []
    for ch, (device, trans) in enumerate(lights):
        s = LightSession(sender(ch), controller_id, now_ms())
        s.ctl.set_light(device, trans)
        sessions.append(s)
        print(f"channel {ch}: light #{device} tt {trans:#04x}")
    print(f"controller id {controller_id}")
    net = Lights(sessions)

    def pump(until) -> None:
        r = reader.next_frame(min(until, time.monotonic() + 0.25))
        if r:
            net.on_frame(r[0], r[1], now_ms())

    all_ok = True
    for step in steps:
        if step[0] == "wait":
            end = time.monotonic() + step[1]
            while time.monotonic() < end and not net.lost():
                pump(end)
            print(f"  wait {step[1]} s: connected="
                  f"{[s.ctl.connected for s in sessions]}")
            if net.lost():
                print("  a light was lost")
                return False
            continue
        ready_end = time.monotonic() + ready_timeout
        while not net.ready() and not net.lost() \
                and time.monotonic() < ready_end:   # Connect needs page 1
            pump(min(ready_end, time.monotonic() + 0.25))
        if not net.ready():
            print("  a light was lost" if net.lost() else
                  f"  no page 1 from every light in {ready_timeout:g} s")
            return False
        net.begin(step, now_ms())
        end = time.monotonic() + 30.0 * max(1, len(net.queue))
        result = net.poll()
        while result is None and time.monotonic() < end and not net.lost():
            pump(end)
            result = net.poll()
        if result is None:
            result = "no result"
        label = step[0] + (f":{step[1]}" if step[0] in ("mode", "intensity") else "") \
            + ((":on" if step[1] else ":off") if step[0] == "sync" else "") \
            + (f"@{step[2]}" if step[2] is not None else "")
        print(f"  {label}: {result}")
        for ch, s in enumerate(sessions):
            took = ((now_ms() - s.started_ms) & 0xFFFFFFFF
                    if s.started_ms is not None else -1)
            st = s.ctl.state or {}
            print(f"    ch {ch}: first send {took} ms ago, {s.ctl.sends} send(s); "
                  f"page 1 index {st.get('light_index')} mode {st.get('mode')} "
                  f"intensity {st.get('intensity')} seq {st.get('seq')}")
        all_ok &= result == ap.LGT_CTRL_OK
        if net.lost():
            print("  a light was lost")
            return False
    return all_ok


def main(argv=None) -> int:
    ap_ = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap_.add_argument("--device", required=True,
                     help="the light's device number; several, comma "
                          "separated, form a network (the first is the main)")
    ap_.add_argument("--do", required=True, help="steps, see the module doc")
    ap_.add_argument("--controller-id", type=int, default=0x52,
                     help="7.17.3: the LSB of a serial; default 0x52")
    ap_.add_argument("--serial", help="USB serial of the stick")
    ap_.add_argument("--port", help="UART port of the stick")
    args = ap_.parse_args(argv)
    try:
        steps = parse_steps(args.do)
        devices = [int(d) for d in args.device.split(",")]
        if not devices or any(not 1 <= d <= 0xFFFF for d in devices) \
                or len(set(devices)) != len(devices) or len(devices) > 8:
            raise ValueError("--device: 1-8 distinct device numbers 1-65535")
    except ValueError as e:
        ap_.error(str(e))
    dev, reader = open_stick(args.serial, args.port)
    try:
        lights = [open_light_slave(dev, reader, ch, d) for ch, d in enumerate(devices)]
        return 0 if run(dev, reader, steps, args.controller_id, lights) else 1
    finally:
        from ant_probe import close_device
        close_device(dev)


if __name__ == "__main__":
    sys.exit(main())
