#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""An ANT+ Running Dynamics display (device type 0x1E) on a RadiANT dongle.

Three ways to listen, from the least to the most intrusive:

    # receive only: follow a strap's heart-rate page 4 byte [1] to its RD
    # channel, and hunt the four RD frequencies with the strap's device
    # number while byte [1] says nothing (a Garmin HRM-Pro sends page 4
    # rarely while a watch leads). Never transmits.
    python tools/rd_display.py --serial EE6986854FD72803 --passive --secs 120

    # HR-RD display, active: ask the strap for running dynamics with page
    # 0x4A on its heart-rate channel, then lead the session with 1 Hz page
    # 0x10 pings. Do not run this beside a watch that is leading.
    python tools/rd_display.py --serial ... --hrrd --device 42347 --speed 3.0

    # standalone pod (period 4096, RF 57): receive; --lead also asks to be
    # its session leader with page 0x20 and answers with page 0x10.
    python tools/rd_display.py --serial ... --pod [--lead --speed 3.0]

The session-leader decisions are pure classes (HrrdDisplay, PodDisplay,
PassiveHunt) mirroring radiant/src/profiles/radiant_profile_rd_session.c,
tested without hardware by tools/test_rd_display.py. Pages come from
tools/ant_pages.py. Profile: D00001679 Rev 1.1 (deprecated) section 4.4.

--json writes the run's summary (pages per channel id, the last figures,
the session events) for docs/evidence/.
"""

from __future__ import annotations

import argparse
import collections
import json
import sys
import time

import ant_pages as ap

HR_DEVICE_TYPE = 0x78
HR_PERIOD = 8070
ANT_PLUS_RF = 57

# The dongle's channels for this tool.
CH_A = 0   # heart rate (--hrrd/--passive) or the pod (--pod)
CH_RD = 1  # the HR-RD strap's RD channel

# How long the passive hunt listens on each RD frequency. At period 8070
# (~4 Hz) a strap on that frequency is heard within a second; 2.5 s covers
# a missed acquisition or two.
HUNT_DWELL_MS = 2500
# RD channel heard nothing for this long: lost, hunt again.
HUNT_LOST_MS = 5000
# All four heard nothing: rest this long before the next sweep.
HUNT_PAUSE_MS = 60000


# ── Pure session machines (mirrors of radiant_profile_rd_session.c) ─────

def _elapsed(now_ms: int, then_ms: int, limit_ms: int) -> bool:
    return ((now_ms - then_ms) & 0xFFFFFFFF) >= limit_ms


class Action:
    """One thing for the caller to do. kind is one of NONE, SEND_OPEN_CMD,
    OPEN_RD_SLAVE, REQUEST_4A, PING, CLOSE_RD_SLAVE (HR-RD display) or
    SEND_LEADER_REQUEST, SEND_SPEED (pod display)."""

    def __init__(self, kind: str = "NONE", body: bytes = b"", rf_freq: int = 0):
        self.kind = kind
        self.body = body
        self.rf_freq = rf_freq

    def __repr__(self) -> str:
        return f"Action({self.kind}, rf={self.rf_freq}, {self.body.hex(' ')})"


NONE = Action()


class HrrdDisplay:
    """Fig 4-6, the HR-RD display. passive: never sends anything."""

    WAIT, SENDING, WAIT_ENUM, VERIFY, LEADER, FOLLOW, NOT_RD = (
        "WAIT", "SENDING", "WAIT_ENUM", "VERIFY", "LEADER", "FOLLOW", "NOT_RD")

    def __init__(self, passive: bool, leader_24: int = 0, rf_freq: int = 39):
        if not passive:
            if not 0 < leader_24 <= 0xFFFFFF:
                raise ValueError("leader id: 1..0xFFFFFF")
            if rf_freq not in ap.RD_RF_FREQS:
                raise ValueError(f"RF {rf_freq} is not one of {ap.RD_RF_FREQS}")
        self.passive = passive
        self.leader_24 = leader_24
        self.rf_freq = rf_freq
        self.state = self.WAIT
        self.open_tries = 0
        self.request_tries = 0
        self.rd_freq = 0
        self.last_ms = 0
        self.speed_256: int | None = None

    def _close(self) -> Action | None:
        if self.rd_freq == 0:
            return None
        self.rd_freq = 0
        self.open_tries = 0
        self.request_tries = 0
        return Action("CLOSE_RD_SLAVE")

    def on_page4(self, byte1: int, now_ms: int) -> Action:
        freq = ap.rd_rf_from_hr_page4(byte1) or 0
        if freq:
            if self.rd_freq == freq:
                return NONE
            if self.rd_freq:
                act = self._close()
                self.state = self.WAIT
                return act
            self.rd_freq = freq
            if self.passive:
                self.state = self.FOLLOW
            else:
                self.state = self.VERIFY
                self.request_tries = 0
                self.last_ms = now_ms - ap.RD_PING_INTERVAL_MS
            return Action("OPEN_RD_SLAVE", rf_freq=freq)
        if byte1 != 0:
            act = self._close()
            self.state = self.NOT_RD
            return act or NONE
        act = self._close()
        if act:
            self.state = self.WAIT
            return act
        if self.passive:
            self.state = self.WAIT
            return NONE
        if self.state not in (self.WAIT, self.NOT_RD):
            return NONE
        self.state = self.WAIT
        if self.open_tries >= ap.RD_OPEN_CMD_TRIES:
            if not _elapsed(now_ms, self.last_ms, ap.RD_OPEN_ROUND_MS):
                return NONE
            self.open_tries = 0
        body = ap.encode_rd_open_channel(self.leader_24, self.rf_freq)
        self.open_tries += 1
        self.state = self.SENDING
        self.last_ms = now_ms
        return Action("SEND_OPEN_CMD", body)

    def on_open_cmd_result(self, acked: bool, now_ms: int) -> None:
        if self.state != self.SENDING:
            return
        if acked:
            self.state = self.WAIT_ENUM
            self.last_ms = now_ms
        else:
            self.state = self.WAIT

    def on_open_cmd_reply(self, body: bytes) -> None:
        if self.state not in (self.VERIFY, self.FOLLOW):
            return
        page = bytes([body[0] & 0x7F]) + bytes(body[1:8])
        if page[0] != ap.PAGE_RD_OPEN_CHANNEL or page[4] != ap.RD_DEVICE_TYPE:
            return
        leader = ap.decode_rd_open_channel(page)["leader_id_24"]
        if not self.passive and leader == self.leader_24:
            self.state = self.LEADER
        else:
            self.state = self.FOLLOW

    def on_rd_closed(self) -> None:
        self.rd_freq = 0
        self.state = self.WAIT

    def tick(self, now_ms: int) -> Action:
        if self.passive:
            return NONE
        if self.state == self.SENDING:
            if _elapsed(now_ms, self.last_ms, ap.RD_OPEN_WAIT_MS):
                self.state = self.WAIT
            return NONE
        if self.state == self.WAIT_ENUM:
            if _elapsed(now_ms, self.last_ms, ap.RD_OPEN_WAIT_MS):
                self.state = self.WAIT
            return NONE
        if self.state == self.VERIFY:
            if not _elapsed(now_ms, self.last_ms, ap.RD_PING_INTERVAL_MS):
                return NONE
            if self.request_tries >= ap.RD_REQUEST_4A_TRIES:
                self.state = self.FOLLOW
                return NONE
            self.request_tries += 1
            self.last_ms = now_ms
            return Action("REQUEST_4A", ap.encode_common_70(ap.PAGE_RD_OPEN_CHANNEL, 1))
        if self.state == self.LEADER:
            if not _elapsed(now_ms, self.last_ms, ap.RD_PING_INTERVAL_MS):
                return NONE
            self.last_ms = now_ms
            return Action("PING", ap.encode_rd_speed(self.speed_256))
        return NONE


class PodDisplay:
    """Fig 4-4, the standalone pod display. request False: receive only."""

    HOLD_MESSAGES = 8

    def __init__(self, request: bool, my_id: int = 0):
        if request and not 0 < my_id <= 0xFFFF:
            raise ValueError("leader id: 1..0xFFFF")
        self.request = request
        self.my_id = my_id
        self.bidirectional = False
        self.in_flight = False
        self.leader = False
        self.tries = 0
        self.hold = 0
        self.rx_count = 0
        self.speed_256: int | None = None

    def on_page(self, body: bytes) -> Action:
        leader = ap.RD_LEADER_NONE
        leader_heard = False
        if body[0] == ap.PAGE_RD_A:
            self.bidirectional = ap.decode_rd_a(body)["bidirectional"]
        elif body[0] == ap.PAGE_RD_B:
            leader = ap.decode_rd_b(body)["session_leader"]
            leader_heard = True
            self.leader = self.request and leader == self.my_id
            if self.leader:
                self.tries = 0
        if self.hold:
            self.hold -= 1
        if self.leader:
            self.rx_count += 1
            if self.rx_count % 2 == 0:
                return Action("SEND_SPEED", ap.encode_rd_speed(self.speed_256))
            return NONE
        self.rx_count = 0
        if (not self.request or not self.bidirectional or not leader_heard
                or leader != ap.RD_LEADER_NONE or self.in_flight or self.hold
                or self.tries >= ap.RD_LEADER_REQ_TRIES):
            return NONE
        self.tries += 1
        self.in_flight = True
        return Action("SEND_LEADER_REQUEST", ap.encode_rd_leader_request(self.my_id))

    def on_ack_result(self, acked: bool) -> None:
        if not self.in_flight:
            return
        self.in_flight = False
        if acked:
            self.hold = self.HOLD_MESSAGES


class PassiveHunt:
    """Where the passive RD slave should listen: a mirror of
    radiant_profile_rd_hunt (radiant_profile_rd_session.h).

    Page 4 byte [1] wins whenever it names a frequency, and a byte [1] that
    is not an RD value closes the hunt. Otherwise step through the four RD
    frequencies every HUNT_DWELL_MS, stay while the strap is heard, and
    after all four unheard close for HUNT_PAUSE_MS. The HRM-Pro moves its RD
    channel and may go minutes without a page 4 (docs/evidence/
    device-profiles/rd-hrm-pro-onair-2026-12-11.md). The tool only starts
    hunting once it knows the strap's device number."""

    def __init__(self):
        self.freq = 0
        self.byte1_freq = 0
        self.not_rd = False
        self.index = len(ap.RD_RF_FREQS) - 1
        self.misses = 0
        self.paused = False
        self.heard = False
        self.since_ms = 0
        self.heard_ms = 0

    def on_byte1(self, byte1: int) -> None:
        self.byte1_freq = ap.rd_rf_from_hr_page4(byte1) or 0
        self.not_rd = self.byte1_freq == 0 and byte1 != 0

    def on_rd_heard(self, now_ms: int) -> None:
        self.heard = True
        self.heard_ms = now_ms
        self.misses = 0

    def _tune(self, freq: int, now_ms: int) -> None:
        self.freq = freq
        self.since_ms = now_ms
        self.heard = False

    def step(self, now_ms: int) -> int:
        """radiant_profile_rd_hunt_tick(): where to listen, 0 = closed."""
        if self.byte1_freq:
            self.paused = False
            if self.freq != self.byte1_freq:
                self._tune(self.byte1_freq, now_ms)
            return self.freq
        if self.not_rd:
            self.freq = 0
            return 0
        if self.freq and self.heard and not _elapsed(now_ms, self.heard_ms, HUNT_LOST_MS):
            return self.freq
        if self.paused:
            if not _elapsed(now_ms, self.since_ms, HUNT_PAUSE_MS):
                return 0
            self.paused = False
            self.misses = 0
        elif self.freq:
            if not self.heard and not _elapsed(now_ms, self.since_ms, HUNT_DWELL_MS):
                return self.freq
            self.misses += 1
            if self.misses >= len(ap.RD_RF_FREQS):
                self.paused = True
                self.since_ms = now_ms
                self.freq = 0
                return 0
        self.index = (self.index + 1) % len(ap.RD_RF_FREQS)
        self._tune(ap.RD_RF_FREQS[self.index], now_ms)
        return self.freq

    def tick(self, now_ms: int, devnum_known: bool) -> int | None:
        """A frequency to retune to (0 = close), or None to stay."""
        if not devnum_known and not self.byte1_freq:
            return None
        before = self.freq
        after = self.step(now_ms)
        return None if after == before else after


# ── Figures ──────────────────────────────────────────────────────────────

def figures(page_a: dict | None, page_b: dict | None) -> dict:
    """Pages 0x00/0x01 in physical units; None for an invalid field."""
    out: dict = {}
    if page_a:
        out["cadence_strides_min"] = (page_a["cadence_32"] / ap.RD_CADENCE_PER_STRIDE_MIN
                              if page_a["cadence_32"] else None)
        out["gct_ms"] = page_a["gct_ms"] or None
        out["vert_osc_mm"] = (page_a["vert_osc_quarter_mm"] / ap.RD_VERT_OSC_PER_MM
                              if page_a["vert_osc_quarter_mm"] else None)
        out["stance_pct"] = (page_a["stance_quarter"] / ap.RD_STANCE_PER_PERCENT
                             if page_a["stance_quarter"] else None)
        out["walking"] = page_a["walking"]
        out["bidirectional"] = page_a["bidirectional"]
        out["step_count"] = page_a["step_count"]
    if page_b:
        out["balance_left_pct"] = (page_b["balance_32"] / ap.RD_BALANCE_PER_PERCENT
                                   if page_b["balance_32"] else None)
        out["vert_ratio_pct"] = page_b["vert_ratio_32"] / ap.RD_VERT_RATIO_PER_PERCENT
        out["step_length_mm"] = page_b["step_length_mm"]
        out["upside_down"] = page_b["upside_down"]
        out["session_leader"] = page_b["session_leader"]
    return out


def format_figures(f: dict) -> str:
    def v(key, fmt):
        x = f.get(key)
        return "--" if x is None else format(x, fmt)
    return (f"cad {v('cadence_strides_min', '.1f')} str/min  gct {v('gct_ms', 'd')} ms  "
            f"vo {v('vert_osc_mm', '.1f')} mm  stance {v('stance_pct', '.2f')} %  "
            f"bal {v('balance_left_pct', '.2f')} %L  vr {v('vert_ratio_pct', '.2f')} %  "
            f"step {v('step_length_mm', 'd')} mm  steps {v('step_count', 'd')}  "
            f"leader {v('session_leader', '#06x')}")


# ── The radio ────────────────────────────────────────────────────────────

class Radio:
    """The dongle, through tools/ant_probe.py. Imported lazily so the pure
    classes above test without pyusb."""

    def __init__(self, serial: str | None, verbose: bool, port: str | None = None):
        from ant_probe import FrameReader, open_device, reset_stack, EP_OUT
        import ant_wire as w
        from ant_fec_control import ANT_PLUS_KEY, command

        self.w = w
        self.ep_out = EP_OUT
        self._command = command
        self.dev = open_device(verbose, serial=serial, port=port)
        self.reader = FrameReader(self.dev)
        if not reset_stack(self.dev, self.reader):
            raise RuntimeError("the dongle did not answer a reset")
        self.cmd(w.MESG_ANTLIB_CONFIG_ID, bytes([0, w.LIB_CONFIG_ALL_EXT_FIELDS]), "ext fields")
        self.cmd(w.MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY, "network key")
        self.pending: collections.deque = collections.deque()

    def cmd(self, mid: int, payload: bytes, name: str) -> None:
        if not self._command(self.dev, self.reader, mid, payload, name):
            raise RuntimeError(f"{name} refused")

    def open_slave(self, ch: int, devnum: int, dtype: int, tt: int, freq: int,
                   period: int, low_priority: bool = False) -> None:
        w = self.w
        self.cmd(w.MESG_ASSIGN_CHANNEL_ID, bytes([ch, 0x00, 0]), f"ch{ch} assign slave")
        self.cmd(w.MESG_CHANNEL_ID_ID, bytes([ch, devnum & 0xFF, devnum >> 8, dtype, tt]),
                 f"ch{ch} id")
        self.cmd(w.MESG_CHANNEL_RADIO_FREQ_ID, bytes([ch, freq]), f"ch{ch} rf {freq}")
        self.cmd(w.MESG_CHANNEL_MESG_PERIOD_ID, bytes([ch, period & 0xFF, period >> 8]),
                 f"ch{ch} period")
        if low_priority:
            # Search for ever without interrupting the other channel: on a
            # stock ANT stick high-priority search can cost the heart-rate
            # channel the very page 4s the hunt follows.
            self.cmd(w.MESG_SET_LP_SEARCH_TIMEOUT_ID, bytes([ch, 0xFF]), f"ch{ch} lp search")
            self.cmd(w.MESG_CHANNEL_SEARCH_TIMEOUT_ID, bytes([ch, 0x00]), f"ch{ch} search")
        else:
            self.cmd(w.MESG_CHANNEL_SEARCH_TIMEOUT_ID, bytes([ch, 0xFF]), f"ch{ch} search")
        self.cmd(w.MESG_OPEN_CHANNEL_ID, bytes([ch]), f"ch{ch} open")

    def close_and_unassign(self, ch: int) -> None:
        """Close, wait for EVENT_CHANNEL_CLOSED (keeping any data frames
        for the caller), unassign. Quiet if it was not open."""
        w = self.w
        self.dev.write(self.ep_out, w.frame(w.MESG_CLOSE_CHANNEL_ID, bytes([ch])))
        deadline = time.monotonic() + 1.5
        while time.monotonic() < deadline:
            r = self.reader.next_frame(deadline)
            if r is None:
                break
            mid, b = r
            if (mid == w.MESG_RESPONSE_EVENT_ID and len(b) >= 3 and b[0] == ch
                    and b[1] == 0x01 and b[2] == w.EVENT_CHANNEL_CLOSED):
                break
            if mid == w.MESG_RESPONSE_EVENT_ID and len(b) >= 3 and b[0] == ch \
                    and b[1] == w.MESG_CLOSE_CHANNEL_ID and b[2] != 0:
                break  # not open
            if mid in (w.MESG_BROADCAST_DATA_ID, w.MESG_ACKNOWLEDGED_DATA_ID) \
                    and len(b) >= 1 and b[0] == ch:
                continue  # the old frequency's frames: not for the new one
            self.pending.append(r)
        if not self._command(self.dev, self.reader, w.MESG_UNASSIGN_CHANNEL_ID,
                             bytes([ch]), f"ch{ch} unassign"):
            raise RuntimeError(f"ch{ch} did not close and unassign; reset the dongle")

    def send(self, ch: int, body: bytes, acked: bool) -> None:
        w = self.w
        mid = w.MESG_ACKNOWLEDGED_DATA_ID if acked else w.MESG_BROADCAST_DATA_ID
        self.dev.write(self.ep_out, w.frame(mid, bytes([ch]) + body))

    def next(self, timeout_s: float):
        if self.pending:
            return self.pending.popleft()
        return self.reader.next_frame(time.monotonic() + timeout_s)


# ── The run ──────────────────────────────────────────────────────────────

class Run:
    def __init__(self, args):
        self.args = args
        self.t0 = time.monotonic()
        self.pages = collections.Counter()
        self.events: list = []
        self.last_a: dict | None = None
        self.last_b: dict | None = None
        self.hr_dev: int | None = args.device or None
        self.hr_tt = 0
        self.byte1_seen = collections.Counter()
        self.last_print = -1.0

    def now_ms(self) -> int:
        return int((time.monotonic() - self.t0) * 1000) & 0xFFFFFFFF

    def note(self, what: str) -> None:
        t = time.monotonic() - self.t0
        self.events.append((round(t, 2), what))
        print(f"{t:7.2f}  {what}")

    def show(self, force: bool = False) -> None:
        t = time.monotonic() - self.t0
        if (force or t - self.last_print >= 1.0) and (self.last_a or self.last_b):
            self.last_print = t
            print(f"{t:7.2f}  {format_figures(figures(self.last_a, self.last_b))}")

    def on_rd_page(self, body: bytes, key) -> None:
        self.pages[(key, body[0])] += 1
        if body[0] == ap.PAGE_RD_A:
            self.last_a = ap.decode_rd_a(body)
        elif body[0] == ap.PAGE_RD_B:
            self.last_b = ap.decode_rd_b(body)
        self.show()

    def summary(self) -> dict:
        return {
            "mode": self.args.mode,
            "secs": round(time.monotonic() - self.t0, 1),
            "hr_device": self.hr_dev,
            "page4_byte1": {str(k): v for k, v in sorted(self.byte1_seen.items())},
            "pages": {f"ch{k[0]} #{k[1]} type 0x{k[2]:02X} tt 0x{k[3]:02X} page 0x{p:02X}": n
                      for (k, p), n in sorted(self.pages.items())},
            "figures": figures(self.last_a, self.last_b),
            "events": self.events,
        }


def _data(radio, r):
    """(channel, body, (ch, devnum, type, tt)) for a data frame, else None."""
    w = radio.w
    mid, b = r
    if mid not in (w.MESG_BROADCAST_DATA_ID, w.MESG_ACKNOWLEDGED_DATA_ID) or len(b) < 9:
        return None
    key = (b[0], 0, 0, 0)
    if len(b) >= 14:
        key = (b[0], b[10] | (b[11] << 8), b[12], b[13])
    return b[0], bytes(b[1:9]), key


def _event(radio, r):
    w = radio.w
    mid, b = r
    if mid == w.MESG_RESPONSE_EVENT_ID and len(b) >= 3 and b[1] == 0x01:
        return b[0], b[2]
    return None


def run_strap(radio: Radio, run: Run, args) -> None:
    """--hrrd and --passive: the heart-rate channel plus the RD channel."""
    passive = args.mode == "passive"
    disp = HrrdDisplay(passive, args.leader_id, args.rf)
    hunt = PassiveHunt() if passive else None
    disp.speed_256 = None if args.speed is None else round(args.speed * 256)
    radio.open_slave(CH_A, args.device or 0, HR_DEVICE_TYPE, 0, ANT_PLUS_RF, HR_PERIOD)
    rd_freq = 0

    def retune(freq: int) -> None:
        nonlocal rd_freq
        if rd_freq:
            radio.close_and_unassign(CH_RD)
        rd_freq = freq
        if freq:
            if not run.hr_dev:
                # Never a wildcard RD search: it would take any strap's.
                rd_freq = 0
                return
            # The strap's device number, type 0x1E, any transmission type
            # (the HRM-Pro reuses its heart-rate tt; the profile says 1).
            radio.open_slave(CH_RD, run.hr_dev, ap.RD_DEVICE_TYPE, 0, freq,
                             ap.RD_PERIOD_HR_RD, low_priority=True)
            run.note(f"RD slave on RF {freq}")

    def do(act: Action) -> None:
        if act.kind == "NONE":
            return
        run.note(f"display: {act.kind} {act.body.hex(' ')}".rstrip())
        if passive and act.kind in ("SEND_OPEN_CMD", "REQUEST_4A", "PING"):
            raise AssertionError("a passive display transmitted")
        if act.kind == "SEND_OPEN_CMD":
            radio.send(CH_A, act.body, acked=True)
        elif act.kind == "REQUEST_4A":
            # D00001679 6.10.1: the display sends page 70 acknowledged;
            # only the strap's reply is a broadcast. Its transfer result
            # arrives in VERIFY, where on_open_cmd_result ignores it.
            radio.send(CH_A, act.body, acked=True)
        elif act.kind == "PING":
            radio.send(CH_RD, act.body, acked=False)
        elif act.kind == "OPEN_RD_SLAVE":
            retune(act.rf_freq)
        elif act.kind == "CLOSE_RD_SLAVE":
            retune(0)

    end = time.monotonic() + args.secs
    while time.monotonic() < end:
        r = radio.next(0.1)
        now = run.now_ms()
        if r is not None:
            d = _data(radio, r)
            ev = _event(radio, r)
            if d:
                ch, body, key = d
                if ch == CH_A:
                    if run.hr_dev is None and key[1]:
                        run.hr_dev, run.hr_tt = key[1], key[3]
                        run.note(f"heart rate strap #{run.hr_dev} tt 0x{run.hr_tt:02X}")
                    page = body[0] & 0x7F
                    run.pages[(key, page)] += 1
                    if page == 0x04:
                        run.byte1_seen[body[1]] += 1
                        if hunt:
                            hunt.on_byte1(body[1])
                        else:
                            do(disp.on_page4(body[1], now))
                    elif page == ap.PAGE_RD_OPEN_CHANNEL:
                        run.note(f"strap page 0x4A: {body.hex(' ')}")
                        disp.on_open_cmd_reply(body)
                elif ch == CH_RD:
                    if hunt:
                        hunt.on_rd_heard(now)
                    run.on_rd_page(body, key)
            elif ev:
                ch, code = ev
                if ch == CH_A and code in (radio.w.EVENT_TRANSFER_TX_COMPLETED,
                                           radio.w.EVENT_TRANSFER_TX_FAILED):
                    ok = code == radio.w.EVENT_TRANSFER_TX_COMPLETED
                    run.note(f"page 0x4A {'acknowledged' if ok else 'not acknowledged'}")
                    disp.on_open_cmd_result(ok, now)
                elif ch == CH_RD and code == radio.w.EVENT_CHANNEL_CLOSED:
                    run.note("RD slave closed")
                    rd_freq = 0
                    if hunt:
                        hunt.freq = 0  # reopen on the next tick, byte 1 or not
                    radio.dev.write(radio.ep_out,
                                    radio.w.frame(radio.w.MESG_UNASSIGN_CHANNEL_ID,
                                                  bytes([CH_RD])))
                    disp.on_rd_closed()
        if hunt:
            f = hunt.tick(now, run.hr_dev is not None)
            if f is not None:
                retune(f)
        else:
            do(disp.tick(now))


def run_pod(radio: Radio, run: Run, args) -> None:
    pod = PodDisplay(args.lead, args.leader_id & 0xFFFF if args.lead else 0)
    pod.speed_256 = None if args.speed is None else round(args.speed * 256)
    radio.open_slave(CH_A, args.device or 0, ap.RD_DEVICE_TYPE, 0, ap.RD_RF_FREQ,
                     ap.RD_PERIOD)
    end = time.monotonic() + args.secs
    while time.monotonic() < end:
        r = radio.next(0.1)
        if r is None:
            continue
        d = _data(radio, r)
        ev = _event(radio, r)
        if d and d[0] == CH_A:
            _, body, key = d
            run.on_rd_page(body, key)
            act = pod.on_page(body)
            if act.kind == "SEND_LEADER_REQUEST":
                run.note(f"display: page 0x20 {act.body.hex(' ')}")
                radio.send(CH_A, act.body, acked=True)
            elif act.kind == "SEND_SPEED":
                radio.send(CH_A, act.body, acked=False)
        elif ev and ev[0] == CH_A and ev[1] in (radio.w.EVENT_TRANSFER_TX_COMPLETED,
                                                radio.w.EVENT_TRANSFER_TX_FAILED):
            ok = ev[1] == radio.w.EVENT_TRANSFER_TX_COMPLETED
            run.note(f"page 0x20 {'acknowledged' if ok else 'not acknowledged'}")
            pod.on_ack_result(ok)


def parse(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    mode = p.add_mutually_exclusive_group(required=True)
    mode.add_argument("--passive", dest="mode", action="store_const", const="passive",
                      help="HR-RD strap, receive only (never transmits)")
    mode.add_argument("--hrrd", dest="mode", action="store_const", const="hrrd",
                      help="HR-RD strap, active: page 0x4A, then lead with pings")
    mode.add_argument("--pod", dest="mode", action="store_const", const="pod",
                      help="standalone RD pod (period 4096, RF 57)")
    p.add_argument("--serial", help="the dongle's USB serial")
    p.add_argument("--device", type=int, default=0, help="sensor device number (0 = any)")
    p.add_argument("--secs", type=float, default=60.0)
    p.add_argument("--leader-id", type=lambda s: int(s, 0), default=0x00A5D1,
                   help="our session-leader id (24 bits for --hrrd, 16 for --pod --lead)")
    p.add_argument("--rf", type=int, default=39,
                   choices=ap.RD_RF_FREQS, help="--hrrd: the RD frequency to ask for")
    p.add_argument("--speed", type=float, default=None, help="m/s reported in page 0x10")
    p.add_argument("--lead", action="store_true", help="--pod: ask to lead (page 0x20)")
    p.add_argument("--json", help="write the summary here")
    p.add_argument("-v", "--verbose", action="store_true")
    args = p.parse_args(argv)
    if args.lead and args.mode != "pod":
        p.error("--lead is for --pod")
    if args.mode == "hrrd" and not args.device:
        p.error("--hrrd needs --device: never ask a strap you did not pick")
    if args.lead and not args.device:
        p.error("--lead needs --device: never ask a pod you did not pick")
    if args.speed is not None and not 0.0 <= args.speed < ap.RD_SPEED_INVALID_INT:
        p.error(f"--speed: 0 to {ap.RD_SPEED_INVALID_INT - 1}.996 m/s")
    return args


def main(argv=None) -> int:
    args = parse(argv)
    radio = Radio(args.serial, args.verbose)
    run = Run(args)
    try:
        if args.mode == "pod":
            run_pod(radio, run, args)
        else:
            run_strap(radio, run, args)
    except KeyboardInterrupt:
        pass
    finally:
        run.show(force=True)
        s = run.summary()
        print(json.dumps({k: s[k] for k in ("hr_device", "page4_byte1", "figures")}, indent=1))
        if args.json:
            with open(args.json, "w", encoding="utf-8") as fh:
                json.dump(s, fh, indent=1)
        try:
            from ant_probe import close_device
            close_device(radio.dev)
        except Exception:  # noqa: BLE001 - best effort on the way out
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
